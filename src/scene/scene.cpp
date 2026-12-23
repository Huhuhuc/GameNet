#include "scene/scene.hpp"

#include <algorithm>
#include <chrono>
#include <stdexcept>

namespace game {

Scene::Scene(const GameConfig& cfg, const std::string& aoi_impl) : cfg_(cfg) {
    aoi_cfg_.width = cfg.width;
    aoi_cfg_.height = cfg.height;
    aoi_cfg_.view_radius = cfg.view_radius;
    aoi_ = aoi::make_named(aoi_impl, aoi_cfg_);
    if (!aoi_) throw std::invalid_argument("unknown AOI implementation");
    if (cfg.monsters < 0 || cfg.monsters > 64) throw std::invalid_argument("monsters must be 0..64");
    for (int i = 0; i < cfg.monsters; ++i)
        add_player(monster_base + i, (cfg.width / 2 + 13 * i) % cfg.width,
                   (cfg.height / 2 + 7 * i) % cfg.height);
}

DeltaEntity Scene::to_delta(const PlayerState& s) {
    return DeltaEntity{s.id, s.x, s.y, s.hp, s.mp, s.score};
}

bool Scene::add_player(EntityId id, std::int32_t x, std::int32_t y) {
    if (players_.find(id) != players_.end()) return false;
    Player p;
    p.state.id = id;
    p.state.x = x;
    p.state.y = y;
    p.state.hp = cfg_.max_hp;
    p.state.mp = cfg_.max_mp;
    p.state.score = 0;
    if (!aoi_->add(id, aoi::Pos{x, y})) return false;
    // 新玩家的客户端此时还没有任何实体：下一帧 tick 会以 enter+upd 形式把
    // 可见集合全量下发（known 初始为空）。已经有客户端的玩家会因新玩家的加入
    // 在下一帧看到自己的 enter 增量（由 AOI 的可见集差得到）。
    players_.emplace(id, std::move(p));
    return true;
}

bool Scene::remove_player(EntityId id) {
    auto it = players_.find(id);
    if (it == players_.end()) return false;
    aoi_->remove(id);
    for (auto& kv : players_) kv.second.threat.erase(id);
    players_.erase(it);
    return true;
}

bool Scene::submit_input(EntityId id, const InputCmd& cmd) {
    auto it = players_.find(id);
    if (it == players_.end() || id >= monster_base) return false;
    Player& p = it->second;
    // 输入合法性校验（服务器不信任客户端）。
    if (cmd.dx < -1 || cmd.dx > 1 || cmd.dy < -1 || cmd.dy > 1) {
        ++stats_.invalid_inputs;
        return false;
    }
    if (cmd.action != static_cast<std::uint8_t>(Action::kNone) &&
        cmd.action != static_cast<std::uint8_t>(Action::kSkill) &&
        cmd.action != static_cast<std::uint8_t>(Action::kRespawn)) {
        ++stats_.invalid_inputs;
        return false;
    }
    if (cmd.action == static_cast<std::uint8_t>(Action::kSkill) && !cfg_.skill(cmd.skill_id)) {
        ++stats_.invalid_inputs;
        return false;
    }
    if (!p.state.alive() && cmd.action != static_cast<std::uint8_t>(Action::kRespawn)) {
        ++stats_.dead_inputs;
        ++stats_.invalid_inputs;
        return false;
    }
    // 防止单个玩家刷输入：每 tick 每人最多缓存 8 条。
    const std::uint32_t distance = cmd.seq - p.sequence;
    if (cmd.seq == 0 || (p.sequence && (distance == 0 || distance >= 0x80000000u)) ||
        p.pending.size() >= 8) {
        if (p.pending.size() >= 8) ++stats_.full_inputs;
        else ++stats_.stale_inputs;
        ++stats_.invalid_inputs;
        return false;
    }
    p.sequence = cmd.seq;
    p.pending.push_back(cmd);
    ++stats_.inputs;
    return true;
}

void Scene::move(Player& p, const InputCmd& c, EntityId id) {
    if (c.action == static_cast<std::uint8_t>(Action::kRespawn)) {
        if (!p.state.alive()) {
            p.focus = 0;
            p.state.hp = cfg_.max_hp;
            p.state.mp = cfg_.max_mp;
            ++stats_.respawns;
        }
        return;
    }
    // 移动：每 tick 每方向最多 move_speed 格；先移动再钳制到地图内。
    if (c.dx != 0 || c.dy != 0) {
        int nx = p.state.x + static_cast<int>(c.dx) * cfg_.move_speed;
        int ny = p.state.y + static_cast<int>(c.dy) * cfg_.move_speed;
        nx = std::max(0, std::min(cfg_.width - 1, nx));
        ny = std::max(0, std::min(cfg_.height - 1, ny));
        if (nx != p.state.x || ny != p.state.y) {
            aoi_->move(id, aoi::Pos{nx, ny});
            p.state.x = nx;
            p.state.y = ny;
            ++stats_.moves;
        }
    }
}

void Scene::cast(Player& p, const InputCmd& c, EntityId id) {
    if (!p.state.alive()) return;
    // 技能：冷却按 tick 计算；目标取“视野内最近的存活玩家”，无目标则空放（仍扣蓝）。
    if (c.action == static_cast<std::uint8_t>(Action::kSkill)) {
        const SkillConfig* sk = cfg_.skill(c.skill_id);
        if (!sk) return;
        std::uint32_t cd_ticks = (sk->cooldown_ms * static_cast<std::uint64_t>(cfg_.tick_hz) + 999) / 1000;
        if (cd_ticks == 0) cd_ticks = 1;
        auto cit = p.cast_tick.find(c.skill_id);
        const bool ready = cit == p.cast_tick.end() || (tick_ - cit->second) >= cd_ticks;
        if (!ready || p.state.mp < sk->cost_mp) return;

        const long long range = std::min<unsigned>(sk->range, cfg_.view_radius);
        const long long r2 = range * range;
        EntityId target = 0;
        long long best = r2 + 1;
        for (EntityId other : aoi_->visible(id)) {
            const PlayerState& o = players_.at(other).state;
            if (o.id == id || !o.alive()) continue;
            if (cfg_.team_size && id < monster_base && o.id < monster_base &&
                (id-1)/cfg_.team_size == (o.id-1)/cfg_.team_size) continue;
            long long dx = o.x - p.state.x, dy = o.y - p.state.y;
            long long d2 = dx * dx + dy * dy;
            if (d2 <= r2 && (d2 < best || (d2 == best && o.id < target))) {
                best = d2;
                target = o.id;
            }
        }
        p.state.mp -= sk->cost_mp;
        p.cast_tick[c.skill_id] = tick_;
        ++stats_.skills_cast;
        if (sk->name == "focus") {
            p.focus = cfg_.rules.duration;
            return;
        }
        if (target != 0) {
            Player& t = players_.find(target)->second;
            hit(p, t, sk->damage);
        }
    }
}

std::vector<std::pair<EntityId, PlayerDelta>> Scene::tick() {
    ++tick_;
    ++stats_.ticks;
    const auto t0 = std::chrono::steady_clock::now();

    // 1. 依 id 升序依次执行输入（确定性：相同输入序列产生相同状态）。
    std::vector<EntityId> ids;
    ids.reserve(players_.size());
    for (const auto& kv : players_) ids.push_back(kv.first);
    std::sort(ids.begin(), ids.end());

    for (EntityId id : ids) {
        auto it = players_.find(id);
        if (it == players_.end()) continue;
        Player& p = it->second;
        if (p.focus) --p.focus;
        if (id >= monster_base) {
            think(p);
            continue;
        }
        // 移动是方向状态，取最后一次采样。技能是事件，仍按到达顺序结算。
        if (!p.pending.empty()) move(p, p.pending.back(), id);
    }

    // 所有玩家移动完再更新视野，战斗和同步共享同一份空间索引。
    aoi_->tick();
    for (EntityId id : ids) {
        Player& p = players_.at(id);
        for (const auto& cmd : p.pending) cast(p, cmd, id);
        if (p.state.alive()) p.state.mp = std::min<std::uint32_t>(cfg_.max_mp, p.state.mp + cfg_.mp_regen);
    }

    // 3. 为每个玩家计算增量：与“客户端已知集合”比较。
    std::vector<std::pair<EntityId, PlayerDelta>> out;
    out.reserve(players_.size());
    for (EntityId id : ids) {
        auto it = players_.find(id);
        if (it == players_.end()) continue;
        Player& p = it->second;
        if (id >= monster_base) continue;
        PlayerDelta d;
        d.tick = tick_;

        std::vector<EntityId> now = aoi_->visible(id);
        if (p.resynced_pending) {
            // 重连后把整个可见集合重新“进入”一遍，避免依赖客户端残留状态。
            p.known.clear();
            p.sent_state.clear();
            p.resynced_pending = false;
        }
        // enter = now - known；leave = known - now。两者均升序。
        const std::vector<EntityId>& known = p.known;
        std::size_t i = 0, j = 0;
        while (i < known.size() && j < now.size()) {
            if (known[i] < now[j]) d.leave.push_back(known[i++]);
            else if (now[j] < known[i]) d.enter.push_back(now[j++]);
            else { ++i; ++j; }
        }
        while (i < known.size()) d.leave.push_back(known[i++]);
        while (j < now.size()) d.enter.push_back(now[j++]);

        // upd 候选：自己 + 当前可见（升序、去重）。
        std::vector<EntityId> cand{id};
        cand.insert(cand.end(), now.begin(), now.end());
        std::sort(cand.begin(), cand.end());
        cand.erase(std::unique(cand.begin(), cand.end()), cand.end());
        std::vector<EntityId> entered = d.enter;
        for (EntityId e : cand) {
            auto pit = players_.find(e);
            if (pit == players_.end()) continue;
            DeltaEntity cur = to_delta(pit->second.state);
            auto sit = p.sent_state.find(e);
            bool newly = std::binary_search(entered.begin(), entered.end(), e);
            if (newly || sit == p.sent_state.end()) {
                // 新进入视野 / 首次下发：需要完整状态（客户端还不知道该实体）。
                d.upd.push_back(cur);
                p.sent_state[e] = cur;
            } else {
                const DeltaEntity& old = sit->second;
                if (old.x != cur.x || old.y != cur.y || old.hp != cur.hp || old.mp != cur.mp || old.score != cur.score) {
                    d.upd.push_back(cur);
                    p.sent_state[e] = cur;
                }
            }
        }
        // 离开视野的实体从已知状态中移除（客户端会删除这些对象）。
        for (EntityId e : d.leave) p.sent_state.erase(e);
        p.known = std::move(now);

        // 静止输入也要有确认，每个批次仅确认一次。
        if (!p.pending.empty()) {
            d.ack_seq = p.sequence;
            d.ack_wait_ms = p.pending.back().ms;
            p.pending.clear();
        }
        if (d.ack_seq || !d.enter.empty() || !d.leave.empty() || !d.upd.empty()) out.emplace_back(id, std::move(d));
    }

    for (auto& kv : out) {
        stats_.enter_events += kv.second.enter.size();
        stats_.leave_events += kv.second.leave.size();
        ++stats_.delta_messages;
    }
    const auto t1 = std::chrono::steady_clock::now();
    stats_.tick_work_us += static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count());
    return out;
}

std::vector<DeltaEntity> Scene::resync(EntityId id) {
    auto it = players_.find(id);
    std::vector<DeltaEntity> out;
    if (it == players_.end()) return out;
    Player& p = it->second;
    std::vector<EntityId> ids{id};
    std::vector<EntityId> vis = aoi_->visible(id);
    ids.insert(ids.end(), vis.begin(), vis.end());
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    out.reserve(ids.size());
    for (EntityId e : ids) {
        auto pit = players_.find(e);
        if (pit == players_.end()) continue;
        out.push_back(to_delta(pit->second.state));
    }
    // 下一帧起，以“客户端刚刚收到完整视图”为基准继续下发增量。
    p.known = vis;
    p.sent_state.clear();
    for (const auto& d : out) p.sent_state[d.id] = d;
    p.resynced_pending = false;
    return out;
}

const PlayerState* Scene::player(EntityId id) const {
    auto it = players_.find(id);
    return it == players_.end() ? nullptr : &it->second.state;
}

} // namespace game

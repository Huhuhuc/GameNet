#include "scene/gameplay.hpp"
#include "scene/scene.hpp"
#include <lua.hpp>
#include <algorithm>
#include <queue>
#include <stdexcept>
#include <unordered_set>

namespace game {
Rules lua_rules(const std::string& script) {
    std::unique_ptr<lua_State, decltype(&lua_close)> state(luaL_newstate(), lua_close);
    auto L = state.get();
    if (!L) throw std::bad_alloc();
    lua_sethook(L, [](lua_State* l, lua_Debug*) { luaL_error(l, "instruction limit"); },
                LUA_MASKCOUNT, 50000);
    if (luaL_loadbufferx(L, script.data(), script.size(), "balance", "t") ||
        lua_pcall(L, 0, 1, 0) || !lua_istable(L, -1))
        throw std::runtime_error("Lua must return a balance table");
    auto field = [&](const char* name, int max) {
        lua_getfield(L, -1, name);
        auto n = lua_tointeger(L, -1);
        if (!lua_isinteger(L, -1) || n < 0 || n > max)
            throw std::runtime_error(std::string("invalid Lua field: ") + name);
        lua_pop(L, 1);
        return int(n);
    };
    return {field("power", 500), field("armor", 500), field("boost", 500), field("duration", 600)};
}

// Manhattan A*, deterministic ties by cell index. Bound work for crowded rooms.
int next_step(int w, int h, int start, int goal, const std::vector<int>& blocked) {
    using Item = std::pair<int,int>;
    std::priority_queue<Item, std::vector<Item>, std::greater<Item>> open;
    std::unordered_set<int> walls(blocked.begin(), blocked.end());
    std::unordered_map<int, Item> route; // cost, first step
    route[start] = {0,start};
    open.push({0,start});
    for (int budget = 512; budget && !open.empty(); --budget) {
        int at = open.top().second;
        open.pop();
        if (at == goal) return route.at(at).second;
        auto [cost,first] = route.at(at);
        for (int n : {at-w,at-1,at+1,at+w}) {
            if (n < 0 || n >= w*h || (walls.count(n) && n != goal)) continue;
            if (std::abs(at%w-n%w)+std::abs(at/w-n/w) != 1) continue;
            if (route.count(n) && route.at(n).first <= cost+1) continue;
            route[n] = {cost+1, at == start ? n : first};
            open.push({cost+1+std::abs(goal%w-n%w)+std::abs(goal/w-n/w),n});
        }
    }
    return start;
}

void Scene::hit(Player& source, Player& target, unsigned raw) {
    const auto& r = cfg_.rules;
    auto amount = std::max<long long>(0, 1LL * raw * (r.power + (source.focus ? r.boost : 0))/100 - r.armor);
    unsigned damage = static_cast<unsigned>(std::min<long long>(amount, target.state.hp));
    target.state.hp -= damage;
    if (target.state.id >= monster_base) target.threat[source.state.id] += damage;
    ++stats_.damage_events;
    if (!target.state.alive()) {
        ++source.state.score;
        ++stats_.deaths;
        target.focus = 0;
        target.respawn = cfg_.tick_hz * 3;
        target.threat.clear();
    }
}

void Scene::think(Player& p) {
    auto& me = p.state;
    if (!me.alive()) {
        if (p.respawn && --p.respawn == 0) {
            me.hp = cfg_.max_hp;
            ++stats_.respawns;
        }
        return;
    }
    if (tick_ % std::max(1,cfg_.tick_hz/4)) return;
    EntityId chosen = 0;
    unsigned highest = 0;
    int best = 0, w = cfg_.width;
    std::vector<int> occupied;
    for (auto& kv : players_) {
        const auto& s = kv.second.state;
        if (s.id == me.id || !s.alive()) continue;
        occupied.push_back(s.y*w + s.x);
        int dx = s.x-me.x, dy = s.y-me.y;
        if (s.id >= monster_base || dx*dx+dy*dy > cfg_.view_radius*cfg_.view_radius) continue;
        unsigned threat = p.threat.count(s.id) ? p.threat.at(s.id) : 0;
        int distance = std::abs(dx)+std::abs(dy);
        if (!chosen || threat > highest || (threat == highest &&
            (distance < best || (distance == best && s.id < chosen)))) {
            highest = threat;
            chosen = s.id;
            best = distance;
        }
    }
    if (!chosen) return;
    auto& target = players_.at(chosen);
    if (best <= 1) {
        if (!p.cast_tick.count(0) || tick_-p.cast_tick.at(0) >= unsigned(cfg_.tick_hz)) {
            hit(p, target, 12);
            p.cast_tick[0] = tick_;
        }
        return;
    }
    int cell = next_step(w,cfg_.height,me.y*w+me.x,target.state.y*w+target.state.x,occupied);
    if (me.x != cell%w || me.y != cell/w) {
        me.x = cell%w;
        me.y = cell/w;
        aoi_->move(me.id, {me.x,me.y});
        ++stats_.moves;
    }
}

std::vector<PlayerState> Scene::states() const {
    std::vector<PlayerState> result;
    for (const auto& kv : players_) result.push_back(kv.second.state);
    std::sort(result.begin(),result.end(),[](const auto& a,const auto& b){return a.id < b.id;});
    return result;
}

bool Scene::restore(const PlayerState& s) {
    if (!s.id || s.id >= monster_base || s.x < 0 || s.y < 0 || s.x >= cfg_.width || s.y >= cfg_.height ||
        s.hp > unsigned(cfg_.max_hp) || s.mp > unsigned(cfg_.max_mp) || !add_player(s.id,s.x,s.y)) return false;
    players_.at(s.id).state = s;
    return true;
}
} // namespace game

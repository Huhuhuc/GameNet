#pragma once
// 场景服内核：一个 Scene 对应一个房间 / 一张地图。
//
// 职责：
//   1. 维护玩家实体状态（位置、HP/MP、分数）与 AOI 索引；
//   2. 接收客户端输入（移动、施放技能、复活），在 Tick 中按固定顺序执行；
//   3. 产出增量（enter/leave/upd）与快照，供网关层广播或重连时下发。
//
// 并发模型：Scene 由调用方（网关的事件循环）串行调用，内部不加锁；
// 一局游戏 = 一个场景 = 一个执行单元，避免跨场景竞争。

#include "aoi/aoi.hpp"
#include "game/model.hpp"
#include "scene/protocol.hpp"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace game {

struct SceneStats {
    std::uint64_t ticks = 0;
    std::uint64_t inputs = 0;
    std::uint64_t moves = 0;
    std::uint64_t skills_cast = 0;
    std::uint64_t damage_events = 0;
    std::uint64_t deaths = 0;
    std::uint64_t respawns = 0;
    std::uint64_t invalid_inputs = 0;
    std::uint64_t dead_inputs = 0;
    std::uint64_t stale_inputs = 0;
    std::uint64_t full_inputs = 0;
    std::uint64_t enter_events = 0;
    std::uint64_t leave_events = 0;
    std::uint64_t delta_messages = 0;
    std::uint64_t tick_work_us = 0; // tick 实际工作量耗时（不含定时等待）
};

// 每个玩家在某一帧要收到的增量。
struct PlayerDelta {
    std::uint32_t tick = 0;
    std::vector<EntityId> enter;    // 新增可见：id 升序；客户端按 enter 创建对象，状态见 upd
    std::vector<EntityId> leave;    // 离开可见/被移除：id 升序
    std::vector<DeltaEntity> upd;   // 自己 + 已进入视野且本帧状态变化的实体（id 升序）
    std::uint32_t ack_seq = 0;      // 最近一次成功处理的输入序号
    std::uint32_t ack_wait_ms = 0;  // 客户端 ms 字段回显，不用于计时
};

class Scene {
  public:
    Scene(const GameConfig& cfg, const std::string& aoi_impl);

    static constexpr EntityId monster_base = 1000000000;
    void apply_rules(Rules r) { cfg_.rules = r; }
    std::vector<PlayerState> states() const;
    bool restore(const PlayerState& state);
    const GameConfig& config() const { return cfg_; }
    const char* aoi_name() const { return aoi_->name(); }
    const SceneStats& stats() const { return stats_; }
    std::uint32_t current_tick() const { return tick_; }
    std::size_t player_count() const { return players_.size(); }

    // 添加玩家；id 由调用方分配。坐标越界或 id 重复返回 false。
    bool add_player(EntityId id, std::int32_t x, std::int32_t y);
    // 移除玩家（掉线/离开）。下次 tick 起对其他玩家表现为“离开视野”。
    bool remove_player(EntityId id);

    // 提交一条输入。返回 false 表示输入非法（方向越界/动作未知/技能不存在/
    // 死亡状态下移动/待处理队列过满），不计入有效输入。
    bool submit_input(EntityId id, const InputCmd& cmd);

    // 执行一个逻辑帧。返回本帧有内容要下发的玩家及其增量（按 EntityId 升序）。
    // 没有新确认、可见性或状态变化的玩家不会出现在结果里。
    std::vector<std::pair<EntityId, PlayerDelta>> tick();

    // “重新同步自己”：返回该玩家当前的完整可见状态（含自身），用于重连/纠偏。
    // 同时把该玩家的增量基准重置为当前状态：下一帧 tick 对它只产生状态变化增量。
    std::vector<DeltaEntity> resync(EntityId id);
    // 该玩家当前视野内、且彼此也在视野内（互相可见）的实体数。仅供测试/观察。
    std::size_t visible_count(EntityId id) const { return aoi_->visible(id).size(); }

    std::uint32_t last_sequence(EntityId id) const { return players_.at(id).sequence; }

    // 查询。
    bool has_player(EntityId id) const { return players_.find(id) != players_.end(); }
    const PlayerState* player(EntityId id) const;
    std::vector<EntityId> visible_of(EntityId id) const { return aoi_->visible(id); }

  private:
    struct Player {
        PlayerState state;
        unsigned focus = 0;
        unsigned respawn = 0;
        std::unordered_map<EntityId, unsigned> threat;
        std::vector<InputCmd> pending;          // 本 tick 待执行的输入，按到达顺序
        std::vector<EntityId> known;            // 客户端已知可见集合（= 上一帧已下发的 enter/leave 结果）
        std::unordered_map<EntityId, DeltaEntity> sent_state; // 客户端已知的各实体状态
        std::uint32_t sequence = 0; // 最近接收的有效序号，0 保留给无确认
        bool resynced_pending = false;          // 下一帧需要把整个可见集合以 enter 下发
        std::unordered_map<std::uint32_t, std::uint32_t> cast_tick; // skill_id -> 上次施放 tick
    };

    void think(Player& p);
    void hit(Player& source, Player& target, unsigned raw);
    void move(Player& p, const InputCmd& c, EntityId id);
    void cast(Player& p, const InputCmd& c, EntityId id);
    static DeltaEntity to_delta(const PlayerState& s);

    GameConfig cfg_;
    aoi::Config aoi_cfg_;
    std::unique_ptr<aoi::Aoi> aoi_;
    std::unordered_map<EntityId, Player> players_;
    std::uint32_t tick_ = 0;
    SceneStats stats_;
};

} // namespace game

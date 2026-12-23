#pragma once
// 游戏数据模型：配置表与实体状态。
// 注意：PlayerState 的字段顺序与 protocol.hpp 的 SNAPSHOT 编码一一对应，改动需同步。

#include <cstdint>
#include <string>
#include <vector>

namespace game {

// 配置表的一行（Excel 导出）。
struct SkillConfig {
    std::uint32_t id = 0;
    std::string name;
    std::uint32_t damage = 0;
    std::uint32_t cost_mp = 0;
    std::uint32_t cooldown_ms = 0;
    std::uint32_t range = 0; // 释放距离（格点）
};

struct Rules {
    int power = 100;   // damage percent
    int armor = 0;     // flat damage reduction
    int boost = 50;    // extra damage percent during focus
    int duration = 40; // focus duration in ticks
};

struct GameConfig {
    Rules rules;
    int monsters = 0;
    int team_size = 0; // Optional two-team match, seats assigned in JOIN order
    int width = 128;
    int height = 128;
    int view_radius = 8;     // AOI 视野半径
    int tick_hz = 20;        // 逻辑帧率
    int max_hp = 100;
    int max_mp = 50;
    int move_speed = 2;      // 每 tick 每方向移动格数
    int mp_regen = 1;        // 每 tick 自动回蓝
    std::vector<SkillConfig> skills;

    const SkillConfig* skill(std::uint32_t id) const {
        for (const auto& s : skills) if (s.id == id) return &s;
        return nullptr;
    }
};

// 实体状态。坐标是整数格点；id 在房间内唯一，由服务器分配。
struct PlayerState {
    std::uint64_t id = 0;
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::uint32_t hp = 100;
    std::uint32_t mp = 50;
    std::uint32_t score = 0;

    bool alive() const { return hp > 0; }
};

} // namespace game

#pragma once
#include "scene/scene.hpp"
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace game {
inline std::string state_row(int room, const PlayerState& p) {
    std::ostringstream out;
    out << "S " << room << ' ' << p.id << ' ' << p.x << ' ' << p.y << ' '
        << p.hp << ' ' << p.mp << ' ' << p.score;
    return out.str();
}

inline std::string frame_rows(const std::vector<Scene>& rooms) {
    std::ostringstream out;
    out << "T " << rooms.front().current_tick() << '\n';
    for (std::size_t i = 0; i < rooms.size(); ++i)
        for (const auto& s : rooms[i].states()) out << state_row(int(i), s) << '\n';
    out << "E\n";
    return out.str();
}

inline void write_config(std::ostream& out, const GameConfig& c, int rooms) {
    if (c.team_size) out << "GN2 " << c.team_size << ' ';
    else out << "GN1 ";
    out << rooms << ' ' << c.width << ' ' << c.height << ' ' << c.view_radius
        << ' ' << c.tick_hz << ' ' << c.max_hp << ' ' << c.max_mp << ' ' << c.move_speed
        << ' ' << c.mp_regen << ' ' << c.monsters << ' ' << c.skills.size() << '\n';
    for (auto& sk : c.skills)
        out << sk.id << ' ' << (sk.name == "focus" ? "focus" : "attack") << ' '
            << sk.damage << ' ' << sk.cost_mp << ' ' << sk.cooldown_ms << ' ' << sk.range << '\n';
}

inline bool read_state(std::istream& in, PlayerState& s) {
    return bool(in >> s.id >> s.x >> s.y >> s.hp >> s.mp >> s.score);
}
} // namespace game

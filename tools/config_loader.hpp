#pragma once
// game_config.bin 读取器（与 scripts/export_tables.py 的格式对应）。
// 只在服务端启动时读一次；校验失败时抛出 std::runtime_error。

#include "game/model.hpp"

#include <cstdint>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace game {

struct LoadedConfig {
    GameConfig cfg;
    std::uint32_t version = 0;
    bool has_file = false;
};

inline LoadedConfig load_config_file(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw std::runtime_error("cannot open config file: " + path);
    std::vector<unsigned char> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    auto need = [&](std::size_t n, std::size_t pos) {
        if (pos + n > b.size()) throw std::runtime_error("config file truncated");
    };
    need(8, 0);
    if (std::memcmp(b.data(), "GNCF", 4) != 0) throw std::runtime_error("config file bad magic");
    auto u32 = [&](std::size_t& pos) {
        need(4, pos);
        std::uint32_t v;
        std::memcpy(&v, b.data() + pos, 4);
        pos += 4;
        return v;
    };
    std::size_t pos = 4;
    LoadedConfig lc;
    lc.version = u32(pos);
    if (lc.version != 1) throw std::runtime_error("config file unsupported version");
    lc.cfg.width = static_cast<int>(u32(pos));
    lc.cfg.height = static_cast<int>(u32(pos));
    lc.cfg.view_radius = static_cast<int>(u32(pos));
    lc.cfg.tick_hz = static_cast<int>(u32(pos));
    lc.cfg.max_hp = static_cast<int>(u32(pos));
    lc.cfg.max_mp = static_cast<int>(u32(pos));
    lc.cfg.move_speed = static_cast<int>(u32(pos));
    lc.cfg.mp_regen = static_cast<int>(u32(pos));
    const std::uint32_t n = u32(pos);
    for (std::uint32_t i = 0; i < n; ++i) {
        SkillConfig s;
        s.id = u32(pos);
        s.damage = u32(pos);
        s.cost_mp = u32(pos);
        s.cooldown_ms = u32(pos);
        s.range = u32(pos);
        need(2, pos);
        std::uint16_t len;
        std::memcpy(&len, b.data() + pos, 2);
        pos += 2;
        need(len, pos);
        s.name.assign(reinterpret_cast<const char*>(b.data() + pos), len);
        pos += len;
        lc.cfg.skills.push_back(std::move(s));
    }
    if (pos != b.size()) throw std::runtime_error("config file trailing garbage");
    lc.has_file = true;
    return lc;
}

} // namespace game

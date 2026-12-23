// scene_server：场景服可执行文件（AOI + tick + 增量同步 + 重连）。
//
// 用法：
//   scene_server [--port 0] [--tick-hz 20] [--width 128 --height 128]
//                [--radius 8] [--aoi grid|quadtree|bruteforce]
//                [--idle 120] [--grace-ms 5000] [--max-clients 512]
//
// 启动后第一行 stdout 输出 "LISTEN 127.0.0.1 <port>"，之后进入事件循环。
// stderr 在退出时输出 SUMMARY 统计（测试脚本据此校验）。

#include "scene/server.hpp"

#include "config_loader.hpp"

#include <cstdlib>
#include <iostream>
#include <string>

namespace {

int arg_int(int& i, int argc, char** argv, const char* def) {
    if (i + 1 < argc) return std::atoi(argv[++i]);
    std::cerr << "missing value, using " << def << '\n';
    return std::atoi(def);
}

} // namespace

int main(int argc, char** argv) {
    game::ServerOptions o;
    std::string config_path;
    try {
        // 先读取整份配置，再应用显式命令行覆盖，避免参数顺序影响结果。
        for (int i = 1; i < argc; ++i) {
            if (std::string(argv[i]) != "--config") continue;
            if (++i == argc) throw std::invalid_argument("missing config path");
            config_path = argv[i];
            o.gameplay = game::load_config_file(config_path).cfg;
            o.loaded = true;
            o.width = o.gameplay.width;
            o.height = o.gameplay.height;
            o.view_radius = o.gameplay.view_radius;
            o.tick_hz = o.gameplay.tick_hz;
        }
        for (int i = 1; i < argc; ++i) {
            std::string a = argv[i];
            if (a == "--port") o.port = static_cast<std::uint16_t>(arg_int(i, argc, argv, "0"));
            else if (a == "--tick-hz") o.tick_hz = arg_int(i, argc, argv, "20");
            else if (a == "--width") o.width = arg_int(i, argc, argv, "128");
            else if (a == "--height") o.height = arg_int(i, argc, argv, "128");
            else if (a == "--radius") o.view_radius = arg_int(i, argc, argv, "8");
            else if (a == "--idle") o.idle_seconds = arg_int(i, argc, argv, "120");
            else if (a == "--grace-ms") o.reconnect_grace_ms = arg_int(i, argc, argv, "5000");
            else if (a == "--team-size") {
                o.gameplay.team_size = arg_int(i,argc,argv,"0");
                if (o.gameplay.team_size < 1 || o.gameplay.team_size > 5)
                    throw std::invalid_argument("team size must be 1..5");
                o.max_clients = 2 * o.gameplay.team_size;
            }
            else if (a == "--monsters") o.gameplay.monsters = arg_int(i, argc, argv, "0");
            else if (a == "--lua" || a == "--record" || a == "--restore") {
                if (++i == argc) throw std::invalid_argument("missing file path");
                (a == "--lua" ? o.script : a == "--record" ? o.record : o.restore) = argv[i];
            }
            else if (a == "--rooms") o.rooms = arg_int(i, argc, argv, "1");
            else if (a == "--workers") o.workers = arg_int(i, argc, argv, "1");
            else if (a == "--max-clients") o.max_clients = arg_int(i, argc, argv, "512");
            else if (a == "--aoi") {
                if (i + 1 < argc) o.aoi_impl = argv[++i];
            } else if (a == "--config") {
                if (i + 1 < argc) config_path = argv[++i];
            } else if (a == "--log-ticks") o.print_tick_log = true;
            else {
                std::cerr << "unknown option " << a << '\n';
                return 2;
            }
        }
        game::Server server(o);
        server.run();
    } catch (const std::exception& e) {
        std::cerr << "fatal: " << e.what() << '\n';
        return 1;
    }
    return 0;
}

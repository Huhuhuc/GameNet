#pragma once
// 场景服：单线程事件循环 + 固定 tick 逻辑帧。
//
// 职责边界：
//   * 网络层：accept 连接、帧解析（4 字节大端长度 + 正文）、非阻塞读写缓冲；
//   * 业务层：全部委托给 Scene（scene.hpp）：AOI、移动、技能、结算；
//   * 连接生命周期：JOIN 后绑定玩家 id；掉线后保留一段宽限期，客户端可用
//     原玩家 id 和票据发送 RESUME 并拿到快照（重连）；
//   * 每 tick 对每个玩家只下发其视野内的增量（DELTA）。
//
// 并发模型：事件循环独占连接；并行 tick 期间每个场景只交给一个线程。

#include "game/model.hpp"
#include "scene/protocol.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace game {

struct ServerOptions {
    std::uint16_t port = 0;          // 0 = OS 分配
    int tick_hz = 20;
    int width = 128;
    int height = 128;
    int view_radius = 8;
    std::string aoi_impl = "grid";
    int idle_seconds = 120;          // 无成功收发则断开
    int reconnect_grace_ms = 5000;   // 掉线后保留玩家实体的时间
    int max_clients = 512;
    int rooms = 1;
    int workers = 1;
    std::string script, record, restore;
    GameConfig gameplay;
    bool loaded = false;
    std::uint64_t seed = 42;
    bool print_tick_log = false;     // 调试：每 tick 打印一行到 stderr
};

// 服务端事件循环。阻塞运行，直到进程被杀或收到退出信号（测试通过终止进程结束）。
// 启动成功后向 stdout 打印一行 "LISTEN 127.0.0.1 <port>" 并 flush。
class Server {
  public:
    explicit Server(ServerOptions opts);
    ~Server();
    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    void run();

  private:
    struct Impl;
    Impl* impl_;
};

} // namespace game

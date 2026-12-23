// 场景服实现：单线程 WSAPoll（Windows）/ epoll（Linux）事件循环 + 固定 tick。
//
// 设计要点：
//   1. 网络与逻辑分离：事件循环只做“收完整帧 -> 交给 Scene”和“把 Scene 的
//      增量编码后写出”；业务逻辑（AOI、战斗、结算）都在 Scene 里。
//   2. 单线程执行，一局 = 一个 Scene = 一个串行执行单元，无锁、无竞态。
//   3. 固定 tick：用单调时钟累加 1/tick_hz 的周期，每周期调用一次 scene.tick()；
//      网络事件随时处理，但逻辑只在 tick 点推进（服务器权威）。
//   4. 广播走 AOI 差量：Scene 只产出生效玩家的增量，连接层按 id 找到并发送。
//   5. 重连：断线玩家不立即移除，保留 grace 毫秒；校验 RESUME 票据 时恢复并补快照。
//   6. 限流/防御：非法输入计数，单帧超长断开，空闲超时断开。

// 注意：_WIN32_WINNT 必须在任何系统头文件之前定义（scene.hpp 会间接包含标准头）。
#if defined(_WIN32) && !defined(_WIN32_WINNT)
#define _WIN32_WINNT 0x0600
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include "scene/server.hpp"

#include "scene/room_scheduler.hpp"
#include "scene/gameplay.hpp"
#include "scene/journal.hpp"
#include <deque>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <cstdio>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/epoll.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace game {
namespace {

using Clock = std::chrono::steady_clock;

#ifdef _WIN32
using Socket = SOCKET;
constexpr Socket kInvalid = INVALID_SOCKET;
int last_error() { return WSAGetLastError(); }
bool would_block(int e) { return e == WSAEWOULDBLOCK || e == WSAEINTR; }
bool set_nonblocking(Socket s) {
    u_long on = 1;
    return ioctlsocket(s, FIONBIO, &on) == 0;
}
void close_socket(Socket s) { closesocket(s); }
struct WsaInit {
    WsaInit() {
        WSADATA d;
        int r = WSAStartup(MAKEWORD(2, 2), &d);
        if (r != 0) throw std::runtime_error("WSAStartup failed");
    }
    ~WsaInit() { WSACleanup(); }
};
#else
using Socket = int;
constexpr Socket kInvalid = -1;
int last_error() { return errno; }
bool would_block(int e) { return e == EAGAIN || e == EWOULDBLOCK || e == EINTR; }
bool set_nonblocking(Socket s) {
    int flags = fcntl(s, F_GETFL, 0);
    return flags >= 0 && fcntl(s, F_SETFL, flags | O_NONBLOCK) == 0;
}
void close_socket(Socket s) { ::close(s); }
#endif

// 只在进程内持有，成功恢复后立即换发。
bool issue_ticket(std::string& ticket) {
    ticket.resize(16);
#ifdef _WIN32
    return BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(ticket.data()), 16,
                           BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
#else
    std::size_t done = 0;
    while (done < ticket.size()) {
        auto n = getrandom(ticket.data() + done, ticket.size() - done, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        done += static_cast<std::size_t>(n);
    }
    return true;
#endif
}

std::atomic<bool> g_stop{false};
void on_signal(int) { g_stop = true; }

} // namespace

struct Server::Impl {
    ServerOptions opts;
    GameConfig cfg;
    RoomScheduler scheduler;
    std::ofstream journal;
    std::string previous_script;
    std::unordered_map<std::string, PlayerState> profiles;
    std::unordered_map<EntityId, std::string> names;
    bool persistent() const { return !opts.record.empty() || !opts.restore.empty(); }

    void reload(bool first) {
        if (opts.script.empty()) return;
        std::ifstream in(opts.script);
        std::string text((std::istreambuf_iterator<char>(in)), {});
        if (!first && text == previous_script) return;
        previous_script = text;
        try {
            const auto r = lua_rules(text);
            for (auto& room : scheduler.rooms) room.apply_rules(r);
            if (journal.is_open()) journal << "B " << r.power << ' ' << r.armor << ' '
                                           << r.boost << ' ' << r.duration << '\n';
        } catch (const std::runtime_error& e) {
            if (first) throw;
            std::cerr << "retained previous rules: " << e.what() << '\n';
        }
    }
    std::unordered_map<EntityId, std::uint32_t> room_of;

    struct Conn {
        Socket fd = kInvalid;
        std::string in;       // 收缓冲
        std::string out;      // 发缓冲
        std::size_t out_pos = 0;
        EntityId player = 0;  // 0 = 尚未 JOIN
        bool overflow = false;
        bool joined = false;
        Clock::time_point active = Clock::now();
        Clock::time_point joined_at = Clock::now();
    };

    std::unordered_map<Socket, Conn> conns;
    // 玩家 id -> 断线宽限到期时间（重连窗口）
    std::unordered_map<EntityId, Clock::time_point> ghosts;
    std::unordered_map<EntityId, Socket> online_fd;
    std::unordered_map<EntityId, std::string> tickets;
    EntityId next_id = 1;
    std::uint32_t last_delivered_tick = 0;
    std::size_t last_update_count = 0;

    // ---- 统计（测试用，输出到 stderr）----
    std::uint64_t stat_connections = 0;
    std::uint64_t stat_disconnects = 0;
    std::uint64_t stat_frames_in = 0;
    std::uint64_t stat_frames_out = 0;
    std::uint64_t stat_bad_frames = 0;
    std::uint64_t stat_joins = 0;
    std::uint64_t stat_reconnects = 0;
    std::uint64_t stat_inputs_accepted = 0;
    std::uint64_t stat_inputs_rejected = 0;
    std::uint64_t stat_bytes_in = 0;
    std::uint64_t stat_bytes_out = 0;
    std::uint64_t stat_online_peak = 0;
    std::deque<double> tick_us_samples; // 每 tick 实际逻辑耗时（microseconds）

    static GameConfig make_config(const ServerOptions& o) {
        GameConfig c = o.gameplay;
        c.width = o.width;
        c.height = o.height;
        c.view_radius = o.view_radius;
        c.tick_hz = o.tick_hz;
        if (o.loaded) return c;
        c.max_hp = 100;
        c.max_mp = 50;
        c.move_speed = 2;
        c.mp_regen = 1;
        c.skills = {
            SkillConfig{1, "slash", 25, 5, 800, 12},
            SkillConfig{2, "bolt", 40, 12, 1500, 20},
            SkillConfig{3, "focus", 0, 10, 5000, 0},
        };
        return c;
    }

    explicit Impl(const ServerOptions& o)
        : opts(o), cfg(make_config(o)), scheduler(cfg, o.aoi_impl, o.rooms, o.workers) {
        if (!opts.restore.empty()) {
            std::ifstream in(opts.restore);
            if (!in) throw std::runtime_error("missing profile export");
            std::string name;
            while (in >> name) {
                PlayerState p;
                if (!(in >> p.x >> p.y >> p.hp >> p.mp >> p.score))
                    throw std::runtime_error("bad profile export");
                profiles.emplace(name,p);
            }
        }
        if (!opts.record.empty()) {
            if (std::ifstream(opts.record)) throw std::runtime_error("record file already exists");
            journal.exceptions(std::ios::failbit | std::ios::badbit);
            journal.open(opts.record, std::ios::binary);
            write_config(journal,cfg,o.rooms);
        }
        reload(true);
    }

    void close_conn(Socket fd, bool graceful) {
        auto it = conns.find(fd);
        if (it == conns.end()) return;
        Conn& c = it->second;
        if (c.joined && c.player != 0) {
            online_fd.erase(c.player);
            ghosts[c.player] = Clock::now() + std::chrono::milliseconds(opts.reconnect_grace_ms);
        }
        (void)graceful;
        close_socket(fd);
        conns.erase(it);
        ++stat_disconnects;
    }

    // 写尽可能多；返回 false 表示连接出错。
    bool flush(Conn& c) {
        if (c.overflow) return false;
        while (c.out_pos < c.out.size()) {
            int n = send(c.fd, c.out.data() + c.out_pos, static_cast<int>(c.out.size() - c.out_pos), 0);
            if (n < 0) {
                if (would_block(last_error())) return true;
                return false;
            }
            if (n == 0) return false;
            c.out_pos += static_cast<std::size_t>(n);
            stat_bytes_out += static_cast<std::uint64_t>(n);
            c.active = Clock::now();
        }
        c.out.clear();
        c.out_pos = 0;
        return true;
    }

    void send_frame(Conn& c, const std::string& body) {
        if (c.overflow) return;
        const std::string framed = frame_encode(body);
        constexpr std::size_t limit = 4u * 1024u * 1024u;
        if (body.size() > 65536 || c.out.size() - c.out_pos + framed.size() > limit) {
            c.overflow = true; // 延迟到 flush 统一关闭，不能丢弃半帧后继续发
            return;
        }
        if (c.out.size() + framed.size() > limit) {
            c.out.erase(0, c.out_pos);
            c.out_pos = 0;
        }
        c.out.append(framed);
    }

    bool send_to_player(EntityId id, const std::string& body) {
        auto it = online_fd.find(id);
        if (it == online_fd.end()) return false;
        send_frame(conns.at(it->second), body);
        return true;
    }

    void handle_message(Conn& c, const std::string& body) {
        if (body.empty()) return;
        const auto type = static_cast<MsgType>(static_cast<std::uint8_t>(body[0]));
        if (type == MsgType::kJoin || type == MsgType::kResume) {
            if (c.joined) { send_frame(c, encode_error(409, "already joined")); return; }
            EntityId id = 0;
            std::string fresh;
            if (!issue_ticket(fresh)) { send_frame(c, encode_error(503, "retry later")); return; }
            const bool reconnected = type == MsgType::kResume;
            if (reconnected) {
                ProtoReader reader(std::string_view(body).substr(1));
                std::string presented;
                if (!reader.u64(id) || !reader.str(presented) || !reader.at_end() ||
                    !ghosts.count(id) || Clock::now() >= ghosts.at(id) ||
                    !tickets.count(id) || tickets.at(id) != presented) {
                    send_frame(c, encode_error(403, "resume denied"));
                    return;
                }
            } else {
                std::string name;
                std::uint32_t room;
                if (!decode_join(body, name, room) || name.size() > 31 || name.rfind("id:", 0) == 0) {
                    send_frame(c, encode_error(400, "invalid join"));
                    return;
                }
                if (room >= scheduler.rooms.size()) {
                    send_frame(c, encode_error(404, "room unavailable"));
                    return;
                }
                if (persistent()) {
                    if (name.empty() || name.find_first_not_of(
                        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != std::string::npos) {
                        send_frame(c, encode_error(400,"use ASCII profile name"));
                        return;
                    }
                    for (const auto& active : names) if (active.second == name) {
                        send_frame(c, encode_error(409,"profile in use"));
                        return;
                    }
                }
                id = next_id++;
                // 随机出生点（在场景内）。
                const int x = static_cast<int>((id * 7919ULL) % static_cast<std::uint64_t>(cfg.width));
                const int y = static_cast<int>((id * 104729ULL) % static_cast<std::uint64_t>(cfg.height));
                PlayerState initial{id,x,y,unsigned(cfg.max_hp),unsigned(cfg.max_mp),0};
                if (profiles.count(name)) {
                    initial = profiles.at(name);
                    initial.id = id;
                }
                if (!scheduler.rooms[room].restore(initial)) {
                    send_frame(c, encode_error(503, "spawn failed"));
                    return;
                }
                room_of.emplace(id, room);
                if (persistent()) names[id] = name;
                if (journal.is_open()) {
                    journal << "J" << state_row(room,initial).substr(1) << '\n';
                    journal << "N " << id << ' ' << name << '\n';
                }
            }
            if (reconnected) ghosts.erase(id);
            tickets[id] = fresh;
            online_fd[id] = c.fd;
            c.joined = true;
            c.player = id;
            c.joined_at = Clock::now();
            ++stat_joins;
            if (reconnected) ++stat_reconnects;

            Welcome w;
            w.id = id;
            w.tick_hz = cfg.tick_hz;
            w.width = cfg.width;
            w.height = cfg.height;
            w.view_radius = cfg.view_radius;
            w.seed = opts.seed;
            w.ticket = fresh;
            auto& scene = scheduler.rooms[room_of.at(id)];
            w.last_sequence = scene.last_sequence(id);
            send_frame(c, encode_welcome(w));
            // 快照：该玩家视野内的全部实体（含自身）。重连也走这里，客户端据此重建。
            std::vector<DeltaEntity> snap = scene.resync(id);
            send_frame(c, encode_snapshot(last_delivered_tick, snap));
            return;
        }
        if (type == MsgType::kInput) {
            if (!c.joined) { ++stat_bad_frames; return; }
            InputCmd cmd;
            if (!decode_input(body, cmd)) { ++stat_bad_frames; return; }
            if (scheduler.rooms[room_of.at(c.player)].submit_input(c.player, cmd)) {
                ++stat_inputs_accepted;
                if (journal.is_open()) journal << "I " << room_of.at(c.player) << ' ' << c.player
                    << ' ' << cmd.seq << ' ' << int(cmd.dx) << ' ' << int(cmd.dy) << ' '
                    << int(cmd.action) << ' ' << cmd.skill_id << '\n';
            }
            else ++stat_inputs_rejected;
            return;
        }
        if (type == MsgType::kPong) {
            ++stat_frames_in;
            return;
        }
        ++stat_bad_frames;
    }

    void on_readable(Conn& c) {
        char buf[16384];
        for (int iter = 0; iter < 4; ++iter) {
            const int n = recv(c.fd, buf, sizeof buf, 0);
            if (n < 0) {
                if (would_block(last_error())) break;
                close_conn(c.fd, false);
                return;
            }
            if (n == 0) { close_conn(c.fd, true); return; }
            stat_bytes_in += static_cast<std::uint64_t>(n);
            c.in.append(buf, static_cast<std::size_t>(n));
            c.active = Clock::now();
        }
        // 解析完整帧
        std::size_t consumed = 0;
        while (c.in.size() - consumed >= 4) {
            // 长度合法性检查
            const std::size_t total = c.in.size() - consumed;
            const auto* p = reinterpret_cast<const unsigned char*>(c.in.data() + consumed);
            const std::uint32_t len = (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
                                      (static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]);
            if (len > 65536) { ++stat_bad_frames; close_conn(c.fd, false); return; }
            if (total < 4 + len) break;
            const std::string body(c.in.data() + consumed + 4, len);
            consumed += 4 + len;
            ++stat_frames_in;
            handle_message(c, body);
            if (c.overflow) break;
        }
        c.in.erase(0, consumed);
    }

    void deliver_tick() {
        if (last_delivered_tick % cfg.tick_hz == 0) reload(false);
        const auto t0 = Clock::now();
        scheduler.advance();
        last_delivered_tick = scheduler.rooms.front().current_tick();
        last_update_count = 0;
        const auto t1 = Clock::now();
        if (journal.is_open()) {
            journal << frame_rows(scheduler.rooms);
            if (last_delivered_tick % cfg.tick_hz == 0) journal.flush();
        }
        if (tick_us_samples.size() == 12000) tick_us_samples.pop_front();
        tick_us_samples.push_back(std::chrono::duration<double, std::micro>(t1 - t0).count());
        for (auto& updates : scheduler.results) for (auto& kv : updates) {
            ++last_update_count;
            DeltaMsg msg;
            msg.tick = kv.second.tick;
            msg.enter = std::move(kv.second.enter);
            msg.leave = std::move(kv.second.leave);
            msg.upd = std::move(kv.second.upd);
            msg.ack_seq = kv.second.ack_seq;
            msg.ack_wait_ms = kv.second.ack_wait_ms;
            if (send_to_player(kv.first, encode_delta(msg))) ++stat_frames_out;
        }
        // 宽限期过期的鬼魂实体：移除。
        const auto now = Clock::now();
        for (auto it = ghosts.begin(); it != ghosts.end();) {
            if (now >= it->second) {
                const auto id = it->first;
                const auto room = room_of.at(id);
                if (persistent()) {
                    profiles[names.at(id)] = *scheduler.rooms[room].player(id);
                    names.erase(id);
                }
                if (journal.is_open()) journal << "D " << room << ' ' << id << '\n';
                tickets.erase(it->first);
                scheduler.rooms[room_of.at(it->first)].remove_player(it->first);
                room_of.erase(it->first);
                it = ghosts.erase(it);
            } else ++it;
        }
        if (opts.print_tick_log) {
            std::cerr << "TICK " << last_delivered_tick << " players=" << room_of.size() << " updates=" << last_update_count
                      << " us=" << static_cast<long long>(std::chrono::duration<double, std::micro>(t1 - t0).count())
                      << '\n';
        }
    }

    void print_summary() {
        SceneStats s;
        s.ticks = last_delivered_tick;
        for (const auto& room : scheduler.rooms) {
            const auto& r = room.stats();
            s.inputs += r.inputs;
            s.invalid_inputs += r.invalid_inputs;
            s.dead_inputs += r.dead_inputs;
            s.stale_inputs += r.stale_inputs;
            s.full_inputs += r.full_inputs;
            s.moves += r.moves;
            s.skills_cast += r.skills_cast;
            s.damage_events += r.damage_events;
            s.deaths += r.deaths;
            s.respawns += r.respawns;
            s.enter_events += r.enter_events;
            s.leave_events += r.leave_events;
            s.delta_messages += r.delta_messages;
        }
        std::cerr << "SUMMARY"
                  << " tick=" << s.ticks << " inputs=" << s.inputs << " invalid=" << s.invalid_inputs
                  << " rejected_dead=" << s.dead_inputs << " rejected_stale=" << s.stale_inputs
                  << " rejected_full=" << s.full_inputs
                  << " rejected_fields=" << s.invalid_inputs-s.dead_inputs-s.stale_inputs-s.full_inputs
                  << " moves=" << s.moves << " skills=" << s.skills_cast << " damage=" << s.damage_events
                  << " deaths=" << s.deaths << " respawns=" << s.respawns << " joins=" << stat_joins
                  << " reconnects=" << stat_reconnects << " disconnects=" << stat_disconnects
                  << " frames_in=" << stat_frames_in << " frames_out=" << stat_frames_out
                  << " bytes_in=" << stat_bytes_in << " bytes_out=" << stat_bytes_out
                  << " enter=" << s.enter_events << " leave=" << s.leave_events
                  << " delta_messages=" << s.delta_messages << " online_peak=" << stat_online_peak << '\n';
        if (!tick_us_samples.empty()) {
            // TICK_US: 逻辑 tick 的工作耗时（不含等待），单位微秒。
            std::vector<double> v(tick_us_samples.begin(), tick_us_samples.end());
            std::sort(v.begin(), v.end());
            double sum = 0;
            for (double x : v) sum += x;
            const double avg = sum / static_cast<double>(v.size());
            const double p50 = v[(v.size() * 50 - 1) / 100];
            const double p99 = v[(v.size() * 99 - 1) / 100];
            std::cerr << "TICK_US avg=" << static_cast<long long>(avg) << " p50=" << static_cast<long long>(p50)
                      << " p99=" << static_cast<long long>(p99) << " max=" << static_cast<long long>(v.back()) << '\n';
        }
        std::cerr.flush();
    }

    void run() {
#ifdef _WIN32
        WsaInit wsa;
#endif
        std::signal(SIGINT, on_signal);
        std::signal(SIGTERM, on_signal);
#ifdef _WIN32
        // Windows 上 SIGTERM 对控制台进程不可靠；用控制台事件回调置位退出标志。
        auto ctrl_handler = [](DWORD event) -> BOOL {
            if (event == CTRL_C_EVENT || event == CTRL_CLOSE_EVENT || event == CTRL_BREAK_EVENT) {
                g_stop = true;
                return TRUE;
            }
            return FALSE;
        };
        SetConsoleCtrlHandler(ctrl_handler, TRUE);
#else
#ifdef SIGPIPE
        std::signal(SIGPIPE, SIG_IGN);
#endif
#endif
        Socket listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listener == kInvalid) throw std::runtime_error("socket failed");
        int one = 1;
        setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&one), sizeof one);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(opts.port);
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0 ||
            listen(listener, SOMAXCONN) != 0 || !set_nonblocking(listener)) {
            close_socket(listener);
            throw std::runtime_error("listen setup failed: " + std::to_string(last_error()));
        }
#ifdef _WIN32
        int slen = sizeof addr;
#else
        socklen_t slen = sizeof addr;
#endif
        getsockname(listener, reinterpret_cast<sockaddr*>(&addr), &slen);
        const std::uint16_t actual_port = ntohs(addr.sin_port);
        std::cout << "LISTEN 127.0.0.1 " << actual_port << std::endl;

        // Windows: 优雅退出信号。测试用命名事件 "Global\\GameNetQuit_<port>" 通知，
        // 或由进程被终止前写入的文件触发（便于跨进程、无控制台场景）。
        std::string quit_file;
#ifdef _WIN32
        {
            char exe[MAX_PATH] = {0};
            GetModuleFileNameA(nullptr, exe, MAX_PATH);
            std::string p(exe);
            auto slash = p.find_last_of("\\/");
            quit_file = (slash == std::string::npos ? std::string(".") : p.substr(0, slash)) + "\\scene_server_" +
                        std::to_string(actual_port) + ".quit";
            DeleteFileA(quit_file.c_str());
        }
#else
        (void)quit_file;
#endif

        const auto tick_period = std::chrono::microseconds(1000000 / std::max(1, opts.tick_hz));
        auto next_tick = Clock::now() + tick_period;
        auto next_housekeeping = Clock::now();

#ifndef _WIN32
        const int ep = epoll_create1(EPOLL_CLOEXEC);
        epoll_event listen_event{};
        listen_event.events = EPOLLIN;
        listen_event.data.fd = listener;
        if (ep < 0 || epoll_ctl(ep, EPOLL_CTL_ADD, listener, &listen_event) != 0) {
            if (ep >= 0) ::close(ep);
            close_socket(listener);
            throw std::runtime_error("epoll setup failed");
        }
#endif
        while (!g_stop.load()) {
#ifdef _WIN32
            if (!quit_file.empty() && GetFileAttributesA(quit_file.c_str()) != INVALID_FILE_ATTRIBUTES) {
                g_stop = true;
                break;
            }
#endif
            // ---- 1. 等事件（有超时，便于周期 tick）----
            const auto now0 = Clock::now();
            const auto wait_ms = std::max<std::int64_t>(
                0, std::chrono::duration_cast<std::chrono::milliseconds>(next_tick - now0).count());
            const int timeout = static_cast<int>(std::min<std::int64_t>(wait_ms, 50));

#ifdef _WIN32
            std::vector<WSAPOLLFD> fds;
            std::vector<Socket> order;
            fds.push_back(WSAPOLLFD{listener, POLLRDNORM, 0});
            order.push_back(listener);
            for (auto& kv : conns) {
                short ev = POLLRDNORM;
                if (kv.second.out_pos < kv.second.out.size()) ev |= POLLWRNORM;
                fds.push_back(WSAPOLLFD{kv.first, ev, 0});
                order.push_back(kv.first);
            }
            const int rc = WSAPoll(fds.data(), static_cast<ULONG>(fds.size()), timeout);
            if (rc > 0) {
                for (std::size_t i = 0; i < fds.size(); ++i) {
                    const short re = fds[i].revents;
                    if (!re) continue;
                    const Socket fd = order[i];
                    if (fd == listener) {
                        for (int k = 0; k < 64; ++k) {
                            Socket cl = accept(listener, nullptr, nullptr);
                            if (cl == kInvalid) break;
                            if (conns.size() >= static_cast<std::size_t>(opts.max_clients) || !set_nonblocking(cl)) {
                                close_socket(cl);
                                continue;
                            }
                            Conn c;
                            c.fd = cl;
                            conns.emplace(cl, std::move(c));
                            ++stat_connections;
                        }
                        continue;
                    }
                    auto it = conns.find(fd);
                    if (it == conns.end()) continue;
                    if (re & (POLLERR | POLLNVAL)) { close_conn(fd, false); continue; }
                    if (re & (POLLRDNORM | POLLHUP)) on_readable(it->second);
                    if (conns.find(fd) == conns.end()) continue;
                    if (!flush(it->second)) close_conn(fd, false);
                }
            }
#else
            // Linux: 使用 epoll 水平触发（与 Windows 分支语义一致）。
            struct epoll_event evs[256];
            const int rc = epoll_wait(ep, evs, 256, timeout);
            if (rc > 0) {
                for (int i = 0; i < rc; ++i) {
                    const Socket fd = evs[i].data.fd;
                    if (fd == listener) {
                        for (int k = 0; k < 64; ++k) {
                            Socket cl = accept(listener, nullptr, nullptr);
                            if (cl == kInvalid) break;
                            if (conns.size() >= static_cast<std::size_t>(opts.max_clients) || !set_nonblocking(cl)) {
                                close_socket(cl);
                                continue;
                            }
                            Conn c;
                            c.fd = cl;
                            conns.emplace(cl, std::move(c));
                            epoll_event e{};
                            e.events = EPOLLIN;
                            e.data.fd = cl;
                            if (epoll_ctl(ep, EPOLL_CTL_ADD, cl, &e) != 0) {
                                conns.erase(cl);
                                close_socket(cl);
                                continue;
                            }
                            ++stat_connections;
                        }
                        continue;
                    }
                    auto it = conns.find(fd);
                    if (it == conns.end()) continue;
                    if (evs[i].events & (EPOLLERR | EPOLLHUP)) { close_conn(fd, false); continue; }
                    if (evs[i].events & EPOLLIN) on_readable(it->second);
                    if (conns.find(fd) == conns.end()) continue;
                    if (!flush(it->second)) close_conn(fd, false);
                }
            }
#endif
            // ---- 2. 固定 tick 推进 ----
            auto now = Clock::now();
            int guard = 0;
            while (now >= next_tick && guard++ < 5) {
                deliver_tick();
                next_tick += tick_period;
            }
            if (guard >= 5) next_tick = now + tick_period; // 落后太多则放弃补帧

            // ---- 3. 清理空闲/死亡连接 + 输出 flush ----
            const bool sweep = now >= next_housekeeping;
            for (auto it = conns.begin(); it != conns.end();) {
                Conn& c = (it++)->second;
                if (c.overflow || (c.out_pos < c.out.size() && !flush(c)) ||
                    (sweep && now - c.active >= std::chrono::seconds(opts.idle_seconds))) {
                    close_conn(c.fd, false);
                }
            }
            if (sweep) next_housekeeping = now + std::chrono::milliseconds(250);
            // 在线峰值
            const auto online = online_fd.size();
            if (online > stat_online_peak) stat_online_peak = online;
        }
#ifndef _WIN32
        ::close(ep);
#endif
        if (journal.is_open()) { journal << "END\n"; journal.close(); }
        print_summary();
        for (auto& kv : conns) close_socket(kv.first);
        close_socket(listener);
    }
};

Server::Server(ServerOptions opts) : impl_(new Impl(opts)) {}
Server::~Server() { delete impl_; }
void Server::run() { impl_->run(); }

} // namespace game

#if defined(_WIN32) && !defined(_WIN32_WINNT)
#define _WIN32_WINNT 0x0600
#endif
#include "gamenet.hpp"
#include <chrono>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <unordered_map>
#include <vector>
#ifdef _WIN32
#include <winsock2.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <sys/epoll.h>
#include <unistd.h>
#endif

namespace {
#ifdef _WIN32
using FD = SOCKET;
constexpr FD invalid = INVALID_SOCKET;
constexpr int send_flags = 0;
int error_code() { return WSAGetLastError(); }
bool retry(int e) { return e == WSAEWOULDBLOCK || e == WSAEINTR; }
bool nonblocking(FD fd) { u_long on = 1; return ioctlsocket(fd, FIONBIO, &on) == 0; }
struct Network {
    Network() {
        WSADATA data;
        if (WSAStartup(MAKEWORD(2,2), &data)) throw std::runtime_error("WSAStartup failed");
    }
    ~Network() { WSACleanup(); }
};
#else
using FD = int;
constexpr FD invalid = -1;
constexpr int send_flags = MSG_NOSIGNAL;
int error_code() { return errno; }
bool retry(int e) { return e == EAGAIN || e == EWOULDBLOCK || e == EINTR; }
bool nonblocking(FD fd) {
    int flags = fcntl(fd, F_GETFL);
    return flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}
#endif

struct Handle {
    FD fd;
    explicit Handle(FD value) : fd(value) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() {
        if (fd == invalid) return;
#ifdef _WIN32
        closesocket(fd);
#else
        close(fd);
#endif
    }
};

using Clock = std::chrono::steady_clock;
struct Peer {
    Handle socket;
    std::string input, output;
    std::size_t sent = 0;
    bool eof = false;
    Clock::time_point active = Clock::now();
    explicit Peer(FD fd) : socket(fd) {}

    // One read per event keeps a busy connection from monopolizing the loop.
    bool read_frames(const gamenet::Handler& handler) {
        char bytes[16384];
        int n = recv(socket.fd, bytes, sizeof bytes, 0);
        if (n < 0) return retry(error_code());
        if (!n) { eof = true; return true; }
        active = Clock::now();
        input.append(bytes, n);
        std::size_t pos = 0;
        while (input.size() - pos >= 4) {
            std::uint32_t len;
            std::memcpy(&len, input.data() + pos, 4);
            len = ntohl(len);
            if (len > gamenet::max_payload) return false;
            if (input.size() - pos < 4 + len) break;
            auto reply = handler(std::string_view(input.data() + pos + 4, len));
            if (reply.size() > gamenet::max_payload ||
                output.size() + 4 + reply.size() > 1024 * 1024) return false;
            auto header = htonl(static_cast<std::uint32_t>(reply.size()));
            output.append(reinterpret_cast<const char*>(&header), 4);
            output.append(reply);
            pos += 4 + len;
        }
        input.erase(0, pos);
        return true;
    }

    bool flush() {
        int n = send(socket.fd, output.data() + sent,
                     static_cast<int>(output.size() - sent), send_flags);
        if (n < 0) return retry(error_code());
        if (!n) return false;
        active = Clock::now();
        sent += n;
        if (sent == output.size()) { output.clear(); sent = 0; }
        return true;
    }
};

using Peers = std::unordered_map<FD, Peer>;
struct Event { FD fd; bool read, write, error; };
struct Poller {
#ifndef _WIN32
    Handle queue{epoll_create1(EPOLL_CLOEXEC)};
#endif
    void watch(FD fd, bool add, bool read, bool write) {
#ifdef _WIN32
        (void)fd; (void)add; (void)read; (void)write;
#else
        epoll_event event{};
        event.data.fd = fd;
        if (read) event.events |= EPOLLIN;
        if (write) event.events |= EPOLLOUT;
        if (epoll_ctl(queue.fd, add ? EPOLL_CTL_ADD : EPOLL_CTL_MOD, fd, &event))
            throw std::runtime_error("epoll_ctl failed " + std::to_string(errno));
#endif
    }

    std::vector<Event> wait([[maybe_unused]] FD listener, [[maybe_unused]] const Peers& peers) {
        std::vector<Event> ready;
#ifdef _WIN32
        std::vector<WSAPOLLFD> list{{listener, POLLRDNORM, 0}};
        for (auto& [fd, p] : peers) {
            short flags = p.eof ? 0 : POLLRDNORM;
            if (!p.output.empty()) flags |= POLLWRNORM;
            list.push_back({fd, flags, 0});
        }
        if (WSAPoll(list.data(), static_cast<ULONG>(list.size()), 250) < 0)
            throw std::runtime_error("WSAPoll failed " + std::to_string(error_code()));
        for (auto& e : list) if (auto f = e.revents)
            ready.push_back({e.fd, bool(f & (POLLRDNORM | POLLHUP)),
                             bool(f & POLLWRNORM), bool(f & (POLLERR | POLLNVAL))});
#else
        epoll_event events[256];
        int count = epoll_wait(queue.fd, events, 256, 250);
        if (count < 0 && errno != EINTR) throw std::runtime_error("epoll_wait failed");
        for (int i = 0; i < count; ++i) {
            auto f = events[i].events;
            ready.push_back({events[i].data.fd, bool(f & (EPOLLIN | EPOLLHUP)),
                             bool(f & EPOLLOUT), bool(f & EPOLLERR)});
        }
#endif
        return ready;
    }
};
}

void gamenet::serve(std::uint16_t port, Handler handler, unsigned idle_seconds) {
#ifdef _WIN32
    Network network;
#endif
    Handle listener(socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
    FD server = listener.fd;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
#ifdef _WIN32
    int size = sizeof addr;
#else
    socklen_t size = sizeof addr;
#endif
    auto address = reinterpret_cast<sockaddr*>(&addr);
    if (server == invalid || !nonblocking(server) || bind(server, address, size) ||
        listen(server, SOMAXCONN) || getsockname(server, address, &size))
        throw std::runtime_error("listen setup failed " + std::to_string(error_code()));

    Poller poller;
    Peers peers;
    poller.watch(server, true, true, false);
    std::cout << "LISTEN 127.0.0.1 " << ntohs(addr.sin_port) << std::endl;
    auto next_scan = Clock::now();
    for (;;) {
        for (auto event : poller.wait(server, peers)) {
            FD fd = event.fd;
            if (fd == server) {
                if (event.error) throw std::runtime_error("listener error");
                for (int i = 0; i < 64; ++i) {
                    FD client = accept(server, nullptr, nullptr);
                    if (client == invalid) {
                        int error = error_code();
                        if (retry(error)) break;
                        std::cerr << "accept error " << error << '\n';
                        break;
                    }
                    if (peers.size() >= 4096 || !nonblocking(client)) {
                        Handle rejected(client);
                        continue;
                    }
                    peers.try_emplace(client, client);
                    poller.watch(client, true, true, false);
                }
                continue;
            }
            Peer& p = peers.at(fd);
            bool writing = !p.output.empty(), eof = p.eof;
            if (event.error || (event.read && !p.eof && !p.read_frames(handler)) ||
                (!p.output.empty() && (event.write || !writing) && !p.flush()) ||
                (p.eof && p.output.empty())) {
                peers.erase(fd);
                continue;
            }
            if (writing != !p.output.empty() || eof != p.eof)
                poller.watch(fd, false, !p.eof, !p.output.empty());
        }
        auto now = Clock::now();
        if (now >= next_scan) {
            for (auto it = peers.begin(); it != peers.end(); ) {
                if (now - it->second.active >= std::chrono::seconds(idle_seconds))
                    it = peers.erase(it);
                else ++it;
            }
            next_scan = now + std::chrono::milliseconds(500);
        }
    }
}


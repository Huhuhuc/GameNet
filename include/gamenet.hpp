#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

namespace gamenet {
constexpr std::size_t max_payload = 65536;
// Input is valid only during the callback. Keep handlers nonblocking.
using Handler = std::function<std::string(std::string_view)>;
// Bind to loopback. Port zero lets the OS choose a free port.
void serve(std::uint16_t port, Handler handler, unsigned idle_seconds = 60);
}

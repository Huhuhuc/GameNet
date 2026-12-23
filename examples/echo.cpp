#include "gamenet.hpp"
#include <iostream>
#include <stdexcept>

static unsigned number(std::string s) {
    if (s.empty() || s.find_first_not_of("0123456789") != std::string::npos ||
        std::stoul(s) > 65535) throw std::invalid_argument("expected 0..65535");
    return static_cast<unsigned>(std::stoul(s));
}

int main(int argc, char** argv) {
    try {
        auto port = argc > 1 ? number(argv[1]) : 9000;
        auto idle = argc > 2 ? number(argv[2]) : 60;
        if (argc > 3 || !idle) throw std::invalid_argument("echo_server [port] [idle_seconds>0]");
        gamenet::serve(port, [](std::string_view body) { return std::string(body); }, idle);
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}

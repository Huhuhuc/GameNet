#include "aoi/aoi.hpp"

#include <algorithm>
#include <sstream>

namespace aoi {

std::string Update::to_string() const {
    std::ostringstream os;
    os << id << " +" << enter.size() << " -" << leave.size();
    return os.str();
}

std::vector<std::string> aoi_names() { return {"grid", "quadtree", "bruteforce"}; }

AoiPtr make_named(const std::string& name, const Config& cfg) {
    if (name == "grid") return make_grid(cfg);
    if (name == "quadtree") return make_quadtree(cfg);
    if (name == "bruteforce") return make_bruteforce(cfg);
    return nullptr;
}

} // namespace aoi

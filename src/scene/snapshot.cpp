#include "scene/snapshot.hpp"

#include <cstdio>
#include <fstream>
#include <sstream>

namespace game {
namespace {

bool find_u64(const std::string& doc, const std::string& key, std::size_t from, std::uint64_t& out, std::size_t& endpos) {
    std::string pat = "\"" + key + "\"";
    std::size_t p = doc.find(pat, from);
    if (p == std::string::npos) return false;
    p = doc.find(':', p + pat.size());
    if (p == std::string::npos) return false;
    ++p;
    while (p < doc.size() && (doc[p] == ' ' || doc[p] == '\t' || doc[p] == '\n' || doc[p] == '\r')) ++p;
    std::size_t q = p;
    while (q < doc.size() && ((doc[q] >= '0' && doc[q] <= '9') || doc[q] == '-')) ++q;
    if (q == p) return false;
    out = std::strtoull(doc.substr(p, q - p).c_str(), nullptr, 10);
    endpos = q;
    return true;
}

} // namespace

bool snapshot_write(const std::string& path, const SnapshotFile& snap, std::string* err) {
    std::ostringstream os;
    os << "{\n  \"version\": 1,\n  \"tick\": " << snap.tick << ",\n  \"next_entity_id\": " << snap.next_entity_id
       << ",\n  \"entities\": [\n";
    for (std::size_t i = 0; i < snap.entities.size(); ++i) {
        const auto& e = snap.entities[i];
        os << "    {\"id\": " << e.id << ", \"x\": " << e.x << ", \"y\": " << e.y << ", \"hp\": " << e.hp
           << ", \"mp\": " << e.mp << ", \"score\": " << e.score << "}";
        if (i + 1 < snap.entities.size()) os << ',';
        os << '\n';
    }
    os << "  ]\n}\n";
    const std::string tmp = path + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) { if (err) *err = "cannot open " + tmp + " for write"; return false; }
        const std::string data = os.str();
        f.write(data.data(), static_cast<std::streamsize>(data.size()));
        f.flush();
        if (!f) { if (err) *err = "write failed: " + tmp; return false; }
    }
    std::remove(path.c_str());
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        if (err) *err = "rename failed";
        return false;
    }
    return true;
}

bool snapshot_read(const std::string& path, SnapshotFile& snap, std::string* err) {
    std::ifstream f(path, std::ios::binary);
    if (!f) { if (err) *err = "cannot open " + path; return false; }
    std::stringstream ss;
    ss << f.rdbuf();
    const std::string doc = ss.str();
    snap = SnapshotFile{};
    std::size_t pos = 0;
    std::uint64_t v = 0;
    if (!find_u64(doc, "tick", 0, v, pos)) { if (err) *err = "missing tick"; return false; }
    snap.tick = static_cast<std::uint32_t>(v);
    std::size_t p2 = pos;
    if (!find_u64(doc, "next_entity_id", p2, v, pos)) { if (err) *err = "missing next_entity_id"; return false; }
    snap.next_entity_id = v;
    std::size_t at = doc.find("\"entities\"");
    if (at == std::string::npos) { if (err) *err = "missing entities"; return false; }
    at = doc.find('[', at);
    if (at == std::string::npos) { if (err) *err = "missing ["; return false; }
    while (true) {
        at = doc.find('{', at + 1);
        if (at == std::string::npos) break;
        std::size_t end = doc.find('}', at);
        if (end == std::string::npos) { if (err) *err = "truncated object"; return false; }
        const std::string obj = doc.substr(at, end - at + 1);
        DeltaEntity e;
        std::size_t q = 0;
        std::uint64_t n = 0;
        if (!find_u64(obj, "id", 0, e.id, q) || !find_u64(obj, "x", q, n, q)) { if (err) *err = "bad entity"; return false; }
        e.x = static_cast<std::int32_t>(n);
        if (!find_u64(obj, "y", q, n, q)) { if (err) *err = "bad entity"; return false; }
        e.y = static_cast<std::int32_t>(n);
        if (!find_u64(obj, "hp", q, n, q)) { if (err) *err = "bad entity"; return false; }
        e.hp = static_cast<std::uint32_t>(n);
        if (!find_u64(obj, "mp", q, n, q)) { if (err) *err = "bad entity"; return false; }
        e.mp = static_cast<std::uint32_t>(n);
        if (!find_u64(obj, "score", q, n, q)) { if (err) *err = "bad entity"; return false; }
        e.score = static_cast<std::uint32_t>(n);
        snap.entities.push_back(e);
        const std::size_t next = doc.find('{', end);
        const std::size_t close = doc.find(']', end);
        if (next == std::string::npos || (close != std::string::npos && close < next)) break;
        at = end;
    }
    return true;
}

} // namespace game

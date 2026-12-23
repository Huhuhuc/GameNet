#include "scene/protocol.hpp"

#include <cstring>

namespace game {

// ---- ProtoWriter / ProtoReader：小端整数 ----

void ProtoWriter::u8(std::uint8_t v) { buf.push_back(static_cast<char>(v)); }
void ProtoWriter::u32(std::uint32_t v) {
    char b[4] = {static_cast<char>(v), static_cast<char>(v >> 8), static_cast<char>(v >> 16), static_cast<char>(v >> 24)};
    buf.append(b, 4);
}
void ProtoWriter::i32(std::int32_t v) { u32(static_cast<std::uint32_t>(v)); }
void ProtoWriter::u64(std::uint64_t v) {
    for (int i = 0; i < 8; ++i) buf.push_back(static_cast<char>(v >> (i * 8)));
}
void ProtoWriter::str(std::string_view s) {
    u8(static_cast<std::uint8_t>(s.size()));
    buf.append(s.data(), s.size());
}

bool ProtoReader::need(std::size_t k) {
    if (!ok_ || pos_ + k > n_) { ok_ = false; return false; }
    return true;
}
bool ProtoReader::u8(std::uint8_t& v) {
    if (!need(1)) return false;
    v = static_cast<std::uint8_t>(p_[pos_++]);
    return true;
}
bool ProtoReader::u32(std::uint32_t& v) {
    if (!need(4)) return false;
    const auto* q = reinterpret_cast<const unsigned char*>(p_ + pos_);
    v = static_cast<std::uint32_t>(q[0]) | (static_cast<std::uint32_t>(q[1]) << 8) |
        (static_cast<std::uint32_t>(q[2]) << 16) | (static_cast<std::uint32_t>(q[3]) << 24);
    pos_ += 4;
    return true;
}
bool ProtoReader::i32(std::int32_t& v) {
    std::uint32_t u;
    if (!u32(u)) return false;
    v = static_cast<std::int32_t>(u);
    return true;
}
bool ProtoReader::u64(std::uint64_t& v) {
    if (!need(8)) return false;
    v = 0;
    for (int i = 0; i < 8; ++i) v |= static_cast<std::uint64_t>(static_cast<unsigned char>(p_[pos_ + i])) << (i * 8);
    pos_ += 8;
    return true;
}
bool ProtoReader::str(std::string& s) {
    std::uint8_t len;
    if (!u8(len)) return false;
    if (!need(len)) return false;
    s.assign(p_ + pos_, len);
    pos_ += len;
    return true;
}

// ---- 帧封装 ----

std::string frame_encode(std::string_view body) {
    const std::uint32_t len = static_cast<std::uint32_t>(body.size());
    std::string out;
    out.resize(4 + body.size());
    out[0] = static_cast<char>(len >> 24);
    out[1] = static_cast<char>(len >> 16);
    out[2] = static_cast<char>(len >> 8);
    out[3] = static_cast<char>(len);
    if (!body.empty()) std::memcpy(&out[4], body.data(), body.size());
    return out;
}

bool frame_decode(std::string_view buffer, std::string& body, std::size_t& consumed) {
    if (buffer.size() < 4) return false;
    const auto* p = reinterpret_cast<const unsigned char*>(buffer.data());
    const std::uint32_t len = (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
                              (static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]);
    if (buffer.size() < 4 + static_cast<std::size_t>(len)) return false;
    body.assign(buffer.data() + 4, len);
    consumed = 4 + static_cast<std::size_t>(len);
    return true;
}

// ---- 客户端 -> 服务端 ----

std::string encode_join(std::string_view name, std::uint32_t room) {
    ProtoWriter w;
    w.u8(static_cast<std::uint8_t>(MsgType::kJoin));
    w.str(name.substr(0, 31));
    if (room) w.u32(room);
    return w.buf;
}

bool decode_join(std::string_view body, std::string& name, std::uint32_t& room) {
    ProtoReader r(body);
    std::uint8_t type;
    if (!r.u8(type) || type != static_cast<std::uint8_t>(MsgType::kJoin)) return false;
    room = 0;
    return r.str(name) && (r.at_end() || (r.u32(room) && r.at_end()));
}

std::string encode_input(const InputCmd& c) {
    ProtoWriter w;
    w.u8(static_cast<std::uint8_t>(MsgType::kInput));
    w.u32(c.seq);
    w.u32(c.ms);
    w.u8(static_cast<std::uint8_t>(c.dx));
    w.u8(static_cast<std::uint8_t>(c.dy));
    w.u8(c.action);
    w.u32(c.skill_id);
    return w.buf;
}

bool decode_input(std::string_view body, InputCmd& c) {
    ProtoReader r(body);
    std::uint8_t type;
    std::uint8_t dx, dy;
    if (!r.u8(type) || type != static_cast<std::uint8_t>(MsgType::kInput)) return false;
    if (!r.u32(c.seq) || !r.u32(c.ms) || !r.u8(dx) || !r.u8(dy) || !r.u8(c.action) || !r.u32(c.skill_id)) return false;
    if (!r.at_end()) return false;
    c.dx = static_cast<std::int8_t>(dx);
    c.dy = static_cast<std::int8_t>(dy);
    return true;
}

// ---- 服务端 -> 客户端 ----

static void write_entity(ProtoWriter& w, const FrameEntity& e) {
    w.u64(e.id);
    w.i32(e.x);
    w.i32(e.y);
    w.u32(e.hp);
    w.u32(e.mp);
    w.u32(e.score);
}

static bool read_entity(ProtoReader& r, FrameEntity& e) {
    return r.u64(e.id) && r.i32(e.x) && r.i32(e.y) && r.u32(e.hp) && r.u32(e.mp) && r.u32(e.score);
}

std::string encode_welcome(const Welcome& w) {
    ProtoWriter p;
    p.u8(static_cast<std::uint8_t>(MsgType::kWelcome));
    p.u64(w.id);
    p.u32(static_cast<std::uint32_t>(w.tick_hz));
    p.u32(static_cast<std::uint32_t>(w.width));
    p.u32(static_cast<std::uint32_t>(w.height));
    p.u32(static_cast<std::uint32_t>(w.view_radius));
    p.u64(w.seed);
    p.str(w.ticket);
    p.u32(w.last_sequence);
    return p.buf;
}

bool decode_welcome(std::string_view body, Welcome& w) {
    ProtoReader r(body);
    std::uint8_t type;
    std::uint32_t hz, width, height, radius;
    if (!r.u8(type) || type != static_cast<std::uint8_t>(MsgType::kWelcome)) return false;
    if (!r.u64(w.id) || !r.u32(hz) || !r.u32(width) || !r.u32(height) || !r.u32(radius) || !r.u64(w.seed)) return false;
    if (!r.str(w.ticket) || w.ticket.size() != 16 || !r.u32(w.last_sequence) || !r.at_end()) return false;
    w.tick_hz = static_cast<int>(hz);
    w.width = static_cast<int>(width);
    w.height = static_cast<int>(height);
    w.view_radius = static_cast<int>(radius);
    return true;
}

std::string encode_frame(const ServerFrame& f) {
    ProtoWriter p;
    p.u8(static_cast<std::uint8_t>(MsgType::kFrame));
    p.u32(f.tick);
    p.u32(static_cast<std::uint32_t>(f.entities.size()));
    for (const auto& e : f.entities) {
        FrameEntity fe;
        fe.id = e.id; fe.x = e.x; fe.y = e.y; fe.hp = e.hp; fe.mp = e.mp; fe.score = e.score;
        write_entity(p, fe);
    }
    p.u32(f.ack_seq);
    p.u32(f.ack_wait_ms);
    p.u32(f.server_time_ms);
    return p.buf;
}

bool decode_frame(std::string_view body, ServerFrame& f) {
    ProtoReader r(body);
    std::uint8_t type;
    std::uint32_t n;
    if (!r.u8(type) || type != static_cast<std::uint8_t>(MsgType::kFrame)) return false;
    if (!r.u32(f.tick) || !r.u32(n) || n > 65536) return false;
    f.entities.resize(n);
    for (std::uint32_t i = 0; i < n; ++i) {
        FrameEntity fe;
        FrameEntity& e = fe;
        if (!read_entity(r, e)) return false;
        f.entities[i] = e;
    }
    return r.u32(f.ack_seq) && r.u32(f.ack_wait_ms) && r.u32(f.server_time_ms) && r.at_end();
}

std::string encode_delta(const DeltaMsg& d) {
    ProtoWriter p;
    p.u8(static_cast<std::uint8_t>(MsgType::kDelta));
    p.u32(d.tick);
    p.u32(static_cast<std::uint32_t>(d.enter.size()));
    for (auto id : d.enter) p.u64(id);
    p.u32(static_cast<std::uint32_t>(d.leave.size()));
    for (auto id : d.leave) p.u64(id);
    p.u32(static_cast<std::uint32_t>(d.upd.size()));
    for (const auto& u : d.upd) {
        FrameEntity fe;
        fe.id = u.id; fe.x = u.x; fe.y = u.y; fe.hp = u.hp; fe.mp = u.mp; fe.score = u.score;
        write_entity(p, fe);
    }
    p.u32(d.ack_seq);
    p.u32(d.ack_wait_ms);
    return p.buf;
}

bool decode_delta(std::string_view body, DeltaMsg& d) {
    ProtoReader r(body);
    std::uint8_t type;
    std::uint32_t n;
    if (!r.u8(type) || type != static_cast<std::uint8_t>(MsgType::kDelta)) return false;
    if (!r.u32(d.tick) || !r.u32(n) || n > 65536) return false;
    d.enter.resize(n);
    for (std::uint32_t i = 0; i < n; ++i) if (!r.u64(d.enter[i])) return false;
    if (!r.u32(n) || n > 65536) return false;
    d.leave.resize(n);
    for (std::uint32_t i = 0; i < n; ++i) if (!r.u64(d.leave[i])) return false;
    if (!r.u32(n) || n > 65536) return false;
    d.upd.resize(n);
    for (std::uint32_t i = 0; i < n; ++i) {
        FrameEntity fe;
        FrameEntity& e = fe;
        if (!read_entity(r, e)) return false;
        DeltaEntity u;
        u.id = e.id; u.x = e.x; u.y = e.y; u.hp = e.hp; u.mp = e.mp; u.score = e.score;
        d.upd[i] = u;
    }
    return r.u32(d.ack_seq) && r.u32(d.ack_wait_ms);
}

std::string encode_error(std::uint32_t code, std::string_view msg) {
    ProtoWriter p;
    p.u8(static_cast<std::uint8_t>(MsgType::kError));
    p.u32(code);
    p.str(msg.substr(0, 200));
    return p.buf;
}

bool decode_error(std::string_view body, std::uint32_t& code, std::string& msg) {
    ProtoReader r(body);
    std::uint8_t type;
    return r.u8(type) && type == static_cast<std::uint8_t>(MsgType::kError) && r.u32(code) && r.str(msg);
}

std::string encode_pong(std::uint32_t nonce) {
    ProtoWriter p;
    p.u8(static_cast<std::uint8_t>(MsgType::kPong));
    p.u32(nonce);
    return p.buf;
}

std::string encode_snapshot(std::uint32_t tick, const std::vector<DeltaEntity>& entities) {
    ProtoWriter p;
    p.u8(static_cast<std::uint8_t>(MsgType::kSnapshot));
    p.u32(tick);
    p.u32(static_cast<std::uint32_t>(entities.size()));
    for (const auto& u : entities) {
        FrameEntity fe;
        fe.id = u.id; fe.x = u.x; fe.y = u.y; fe.hp = u.hp; fe.mp = u.mp; fe.score = u.score;
        write_entity(p, fe);
    }
    return p.buf;
}

bool decode_snapshot(std::string_view body, std::uint32_t& tick, std::vector<DeltaEntity>& entities) {
    ProtoReader r(body);
    std::uint8_t type;
    std::uint32_t n;
    if (!r.u8(type) || type != static_cast<std::uint8_t>(MsgType::kSnapshot)) return false;
    if (!r.u32(tick) || !r.u32(n) || n > 1000000) return false;
    entities.resize(n);
    for (std::uint32_t i = 0; i < n; ++i) {
        FrameEntity fe;
        if (!read_entity(r, fe)) return false;
        DeltaEntity u;
        u.id = fe.id; u.x = fe.x; u.y = fe.y; u.hp = fe.hp; u.mp = fe.mp; u.score = fe.score;
        entities[i] = u;
    }
    return r.at_end();
}

} // namespace game

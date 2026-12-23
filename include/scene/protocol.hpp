#pragma once
// 帧协议：编码（encode_*）与解码（decode_*）。
// 帧格式（沿用第一阶段）：4 字节大端长度 + 正文。
// 消息正文：1 字节类型 + 负载。
//   客户端 -> 服务端：JOIN=1 (str name) RESUME=3 (id, str ticket)      INPUT=2 (seq, ms, dx, dy, action, skill_id)
//   服务端 -> 客户端：WELCOME=10 (id, cfg, ticket, last_sequence) SNAPSHOT=11 (tick, players[])
//                     FRAME=12 (tick, entities[], you{...})
//                     DELTA=13 (tick, enter[], leave[], upd[])
//                     ERROR=14 (code, msg)  PONG=15 (nonce)
//
// DELTA 语义（HTTP 风格分层）：leave 的 id 先注销，enter/add 再创建，upd 仅对已存在实体修改。
// SNAPSHOT 只发给连接后的客户端（以及重连的客户端）。

#include "game/model.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace game {

using EntityId = std::uint64_t;

enum class MsgType : std::uint8_t {
    kJoin = 1,
    kInput = 2,
    kResume = 3,
    kWelcome = 10,
    kSnapshot = 11,
    kFrame = 12,
    kDelta = 13,
    kError =14,
    kPong = 15,
};

// 操作类型：客户端输入里的 action 字段。
enum class Action : std::uint8_t {
    kNone = 0,
    kSkill = 1,
    kRespawn = 2,
};

struct InputCmd {
    std::uint32_t seq = 0;    // 客户端序号（服务端在 ack 中回显）
    std::uint32_t ms = 0;     // 客户端附加字段，原样回显
    std::int8_t dx = 0;       // -1 / 0 / 1
    std::int8_t dy = 0;       // -1 / 0 / 1
    std::uint8_t action = 0;  // Action
    std::uint32_t skill_id = 0;
};

struct ProtoWriter {
    std::string buf;
    void u8(std::uint8_t v);
    void u32(std::uint32_t v);
    void i32(std::int32_t v);
    void u64(std::uint64_t v);
    void str(std::string_view s);
};

class ProtoReader {
  public:
    ProtoReader(const char* data, std::size_t size) : p_(data), n_(size) {}
    explicit ProtoReader(std::string_view sv) : p_(sv.data()), n_(sv.size()) {}
    bool u8(std::uint8_t& v);
    bool u32(std::uint32_t& v);
    bool i32(std::int32_t& v);
    bool u64(std::uint64_t& v);
    bool str(std::string& s);
    bool at_end() const { return pos_ == n_; }
    bool ok() const { return ok_; }

  private:
    const char* p_;
    std::size_t n_;
    std::size_t pos_ = 0;
    bool ok_ = true;
    bool need(std::size_t k);
};

// ---- 基础帧封装 ----
std::string frame_encode(std::string_view body);
// 从缓冲区解析一条帧：成功返回 true 并推进 consumed；数据不足返回 false 且不消费。
bool frame_decode(std::string_view buffer, std::string& body, std::size_t& consumed);

// ---- 客户端 -> 服务端 ----
std::string encode_join(std::string_view name, std::uint32_t room = 0);
bool decode_join(std::string_view body, std::string& name, std::uint32_t& room);
// body 包含类型字节
std::string encode_input(const InputCmd& c);
bool decode_input(std::string_view body, InputCmd& c);

// ---- 服务端 -> 客户端 ----
struct Welcome {
    EntityId id = 0;
    int tick_hz = 20;
    int width = 0, height = 0, view_radius = 0;
    std::uint64_t seed = 0;
    std::string ticket;
    std::uint32_t last_sequence = 0;
};
std::string encode_welcome(const Welcome& w);
bool decode_welcome(std::string_view body, Welcome& w);

struct FrameEntity {
    EntityId id = 0;
    std::int32_t x = 0, y = 0;
    std::uint32_t hp = 0, mp = 0, score = 0;
};

struct ServerFrame {
    std::uint32_t tick = 0;
    std::vector<FrameEntity> entities;
    std::uint32_t ack_seq = 0;
    std::uint32_t ack_wait_ms = 0;
    std::uint32_t server_time_ms = 0;
};
std::string encode_frame(const ServerFrame& f);
bool decode_frame(std::string_view body, ServerFrame& f);

struct DeltaEntity {
    EntityId id = 0;
    std::int32_t x = 0, y = 0;
    std::uint32_t hp = 0, mp = 0, score = 0;
};
struct DeltaMsg {
    std::uint32_t tick = 0;
    std::vector<EntityId> enter;  // 新增可见（id 升序）
    std::vector<EntityId> leave;  // 离开可见（id 升序）
    std::vector<DeltaEntity> upd; // 已存在实体的字段变化（只含变化的字段位）
    std::uint32_t ack_seq = 0;
    std::uint32_t ack_wait_ms = 0;
};
std::string encode_delta(const DeltaMsg& d);
bool decode_delta(std::string_view body, DeltaMsg& d);

std::string encode_error(std::uint32_t code, std::string_view msg);
bool decode_error(std::string_view body, std::uint32_t& code, std::string& msg);
std::string encode_pong(std::uint32_t nonce);

// SNAPSHOT 负载：tick + 可见实体的全量状态（含自己）。重连/首连都走这里。
std::string encode_snapshot(std::uint32_t tick, const std::vector<DeltaEntity>& entities);
bool decode_snapshot(std::string_view body, std::uint32_t& tick, std::vector<DeltaEntity>& entities);

// 便捷：查询某帧的 ack 字段（Delta 已包含，占位一致性）。
// 说明：DELTA 消息定义在 protocol.hpp 的 DeltaMsg；其 upd 中的实体为“本帧有变化”的
// 可见实体，enter 中的实体状态也在 upd 中给出（首次出现时给全量）。

} // namespace game

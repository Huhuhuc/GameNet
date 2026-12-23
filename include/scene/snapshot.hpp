#pragma once
// 快照存储：把玩家/场景状态落盘（JSON），用于重启恢复与“重连”。

#include "game/model.hpp"
#include "scene/protocol.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace game {

struct SnapshotFile {
    std::uint32_t tick = 0;
    std::uint64_t next_entity_id = 1;
    std::vector<DeltaEntity> entities;
};

// 写入原子快照（先写临时文件再 rename）。
bool snapshot_write(const std::string& path, const SnapshotFile& snap, std::string* err = nullptr);
bool snapshot_read(const std::string& path, SnapshotFile& snap, std::string* err = nullptr);

} // namespace game

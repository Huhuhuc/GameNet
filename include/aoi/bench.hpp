#pragma once
// AOI 性能对比基准与结果结构。

#include "aoi/aoi.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace aoi {

struct BenchResult {
    std::string impl;
    int entities = 0;
    int ticks = 0;
    double tick_avg_us = 0;  // 每个 tick 的平均耗时（微秒）
    double tick_p99_us = 0;  // tick 耗时的 P99（微秒）
    double total_ms = 0;
    std::uint64_t total_enter = 0; // 累计“进入视野”事件数
    std::uint64_t total_leave = 0;
    double avg_visible = 0;        // 平均每实体视野内实体数（抽样）

    static std::string header();
    std::string to_csv_row() const;
};

// 确定性伪随机场景：n 个实体在场景内随机游走（有界），共 ticks 帧。
// seed 固定时不同实现面对完全相同的 add/move 序列，可直接对拍 enter/leave。
BenchResult run_bench(const std::string& impl_name, const Config& cfg, int entities, int ticks,
                      std::uint64_t seed = 42);

} // namespace aoi

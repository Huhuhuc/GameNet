// AOI 对比基准：确定性随机游走场景。
//
// 为了公平，三个实现面对完全相同的 add/move 序列；
// 计时只统计 add、move、tick 的耗时（tick 含可见性计算与增量生成）。
// 结果用于相对比较与发现异常，不代表公网/生产性能。

#include "aoi/bench.hpp"

#include <algorithm>
#include <chrono>
#include <iomanip>
#include <random>
#include <sstream>

namespace aoi {
namespace {

using Clock = std::chrono::steady_clock;

class Rng {
  public:
    explicit Rng(std::uint64_t seed) : s_(seed ? seed : 1) {}
    std::uint32_t next() {
        s_ ^= s_ << 13;
        s_ ^= s_ >> 7;
        s_ ^= s_ << 17;
        return static_cast<std::uint32_t>(s_ >> 16);
    }
    int range(int n) { return static_cast<int>(next() % static_cast<std::uint32_t>(n)); }

  private:
    std::uint64_t s_;
};

double percentile(const std::vector<double>& sorted_us, double p) {
    if (sorted_us.empty()) return 0;
    std::size_t idx = static_cast<std::size_t>(sorted_us.size() * p / 100.0);
    if (idx >= sorted_us.size()) idx = sorted_us.size() - 1;
    return sorted_us[idx];
}

} // namespace

std::string BenchResult::header() {
    return "impl,entities,ticks,tick_avg_us,tick_p99_us,total_ms,total_enter,total_leave,avg_visible";
}

std::string BenchResult::to_csv_row() const {
    std::ostringstream os;
    os << impl << ',' << entities << ',' << ticks << ',' << std::fixed << std::setprecision(2) << tick_avg_us
       << ',' << tick_p99_us << ',' << total_ms << ',' << total_enter << ',' << total_leave << ',' << avg_visible;
    return os.str();
}

BenchResult run_bench(const std::string& impl_name, const Config& cfg, int entities, int ticks,
                      std::uint64_t seed) {
    BenchResult res;
    res.impl = impl_name;
    res.entities = entities;
    res.ticks = ticks;

    AoiPtr a = make_named(impl_name, cfg);
    if (!a) return res;

    Rng rng(seed);
    std::vector<Pos> pos(static_cast<std::size_t>(entities));
    std::vector<EntityId> ids(static_cast<std::size_t>(entities));
    for (int i = 0; i < entities; ++i) {
        ids[static_cast<std::size_t>(i)] = static_cast<EntityId>(i + 1);
        pos[static_cast<std::size_t>(i)] = {rng.range(cfg.width), rng.range(cfg.height)};
    }

    const auto t_begin = Clock::now();
    for (int i = 0; i < entities; ++i) a->add(ids[static_cast<std::size_t>(i)], pos[static_cast<std::size_t>(i)]);

    std::vector<double> tick_us;
    tick_us.reserve(static_cast<std::size_t>(ticks));
    for (int t = 0; t < ticks; ++t) {
        // 每 tick 约 10% 的实体移动一步（±1，边界夹住），模拟真实稀疏移动。
        int moves = std::max(1, entities / 10);
        for (int m = 0; m < moves; ++m) {
            int i = rng.range(entities);
            Pos p = pos[static_cast<std::size_t>(i)];
            int d = rng.range(5);
            if (d == 0) p.x = std::min(p.x + 1, cfg.width - 1);
            else if (d == 1) p.x = std::max(p.x - 1, 0);
            else if (d == 2) p.y = std::min(p.y + 1, cfg.height - 1);
            else if (d == 3) p.y = std::max(p.y - 1, 0);
            pos[static_cast<std::size_t>(i)] = p;
            a->move(ids[static_cast<std::size_t>(i)], p);
        }
        const auto t0 = Clock::now();
        std::vector<Update> updates = a->tick();
        const auto t1 = Clock::now();
        tick_us.push_back(std::chrono::duration<double, std::micro>(t1 - t0).count());
        for (const auto& u : updates) {
            res.total_enter += u.enter.size();
            res.total_leave += u.leave.size();
        }
    }
    const auto t_end = Clock::now();
    res.total_ms = std::chrono::duration<double, std::milli>(t_end - t_begin).count();

    double sum = 0;
    for (double v : tick_us) sum += v;
    res.tick_avg_us = tick_us.empty() ? 0 : sum / static_cast<double>(tick_us.size());
    std::sort(tick_us.begin(), tick_us.end());
    res.tick_p99_us = percentile(tick_us, 99);

    // 抽样统计平均视野人数
    std::uint64_t visible_total = 0;
    int sample = std::min(entities, 256);
    for (int i = 0; i < sample; ++i) visible_total += a->visible(ids[static_cast<std::size_t>(i)]).size();
    res.avg_visible = sample ? static_cast<double>(visible_total) / sample : 0;
    return res;
}

} // namespace aoi

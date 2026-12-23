#pragma once
#include "scene/scene.hpp"
#include <condition_variable>
#include <exception>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace game {

// Only the event loop calls advance(). Worker 0 runs on that thread.
// Each stripe owns disjoint scenes until the frame barrier completes.
class RoomScheduler {
    std::mutex mutex_;
    std::condition_variable start_, done_;
    std::vector<std::thread> threads_;
    const std::size_t count_;
    std::size_t generation_ = 0, remaining_ = 0;
    bool stopping_ = false;
    std::exception_ptr error_;

    void stripe(std::size_t index) {
        try {
            for (auto i = index; i < rooms.size(); i += count_)
                results[i] = rooms[i].tick();
        } catch (...) {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!error_) error_ = std::current_exception();
        }
    }

    void worker(std::size_t index) {
        std::size_t seen = 0;
        std::unique_lock<std::mutex> lock(mutex_);
        for (;;) {
            start_.wait(lock, [&] { return stopping_ || generation_ != seen; });
            if (stopping_) return;
            seen = generation_;
            lock.unlock();
            stripe(index);
            lock.lock();
            if (--remaining_ == 0) done_.notify_one();
        }
    }

    void stop() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
        }
        start_.notify_all();
        for (auto& t : threads_) t.join();
    }

public:
    using Batch = std::vector<std::pair<EntityId, PlayerDelta>>;
    std::vector<Scene> rooms;
    std::vector<Batch> results;

    RoomScheduler(const GameConfig& cfg, const std::string& impl, int n, int workers)
        : count_(workers) {
        if (n < 1 || n > 32 || workers < 1 || workers > n)
            throw std::invalid_argument("expected 1 <= workers <= rooms <= 32");
        if (cfg.width <= 0 || cfg.height <= 0 || cfg.view_radius <= 0 ||
            cfg.tick_hz <= 0 || cfg.tick_hz > 1000)
            throw std::invalid_argument("invalid scene dimensions or tick rate");
        if (cfg.width > 8192 || cfg.height > 8192 || cfg.view_radius > 8192 ||
            cfg.max_hp <= 0 || cfg.max_mp < 0 || cfg.move_speed < 0 || cfg.move_speed > 8192 ||
            cfg.mp_regen < 0) throw std::invalid_argument("invalid game configuration");
        rooms.reserve(n);
        results.resize(n);
        for (int i = 0; i < n; ++i) rooms.emplace_back(cfg, impl);
        try {
            for (int i = 1; i < workers; ++i) threads_.emplace_back(&RoomScheduler::worker, this, i);
        } catch (...) {
            stop();
            throw;
        }
    }
    ~RoomScheduler() { stop(); }

    void advance() {
        if (threads_.empty()) {
            for (std::size_t i = 0; i < rooms.size(); ++i) results[i] = rooms[i].tick();
            return;
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            remaining_ = threads_.size();
            ++generation_;
        }
        start_.notify_all();
        stripe(0);
        std::unique_lock<std::mutex> lock(mutex_);
        done_.wait(lock, [&] { return remaining_ == 0; });
        if (error_) std::rethrow_exception(error_);
    }
};
} // namespace game

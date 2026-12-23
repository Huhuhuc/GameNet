// Brute-force AOI baseline: O(n) per query, used for equivalence oracles and as a
// performance lower bound. Not intended for production.

#include "aoi/aoi.hpp"

#include <algorithm>
#include <cstddef>
#include <unordered_map>

namespace aoi {
namespace {

class BruteForceAoi : public Aoi {
  public:
    explicit BruteForceAoi(const Config& cfg) : cfg_(cfg) {}

    const char* name() const override { return "bruteforce"; }
    const Config& config() const override { return cfg_; }
    std::size_t size() const override { return entities_.size(); }
    bool contains(EntityId id) const override { return entities_.find(id) != entities_.end(); }
    bool dirty() const override { return !dirty_.empty() || !pending_new_.empty() || !removed_.empty(); }

    bool add(EntityId id, Pos pos) override {
        if (!in_bounds(pos) || entities_.find(id) != entities_.end()) return false;
        Entity e;
        e.id = id;
        e.pos = pos;
        entities_.emplace(id, std::move(e));
        pending_new_.push_back(id);
        return true;
    }

    bool remove(EntityId id) override {
        auto it = entities_.find(id);
        if (it == entities_.end()) return false;
        removed_.push_back(Removed{id, it->second.visible});
        entities_.erase(it);
        // Every remaining entity could have seen it.
        for (const auto& kv : entities_) dirty_.push_back(kv.first);
        return true;
    }

    bool move(EntityId id, Pos pos) override {
        auto it = entities_.find(id);
        if (it == entities_.end() || !in_bounds(pos)) return false;
        if (it->second.pos == pos) return true;
        it->second.pos = pos;
        dirty_.push_back(id);
        // Visibility is bidirectional: any entity within view radius of the new position
        // may gain/lose this entity (old-position observers are already in dirty_ if
        // they were within radius; checking all is simpler for the baseline).
        for (const auto& kv : entities_) {
            if (kv.first == id) continue;
            dirty_.push_back(kv.first);
        }
        return true;
    }

    std::vector<Update> tick() override {
        std::vector<EntityId> pending;
        pending.swap(dirty_);
        for (const Removed& r : removed_) {
            if (!r.visible.empty()) {
                Update u;
                u.id = r.id;
                u.leave = r.visible;
                out_removed_.push_back(std::move(u));
            }
        }
        removed_.clear();
        if (!pending_new_.empty()) {
            // Additions can change any entity's visible set; recompute all.
            for (const auto& kv : entities_) pending.push_back(kv.first);
            pending_new_.clear();
        }
        std::sort(pending.begin(), pending.end());
        pending.erase(std::unique(pending.begin(), pending.end()), pending.end());

        std::vector<Update> out;
        for (Update& u : out_removed_) out.push_back(std::move(u));
        out_removed_.clear();
        for (EntityId id : pending) {
            auto it = entities_.find(id);
            if (it == entities_.end()) continue;
            Entity& e = it->second;
            std::vector<EntityId> now = collect(e.pos, id);
            Update u;
            u.id = e.id;
            diff(e.visible, now, u);
            if (!u.enter.empty() || !u.leave.empty()) out.push_back(std::move(u));
            e.visible.swap(now);
        }
        std::sort(out.begin(), out.end(), [](const Update& a, const Update& b) { return a.id < b.id; });
        std::vector<Update> merged;
        for (Update& u : out) {
            if (!merged.empty() && merged.back().id == u.id) {
                Update& m = merged.back();
                for (EntityId e : u.leave) m.leave.push_back(e);
                for (EntityId e : u.enter) m.enter.push_back(e);
                std::sort(m.leave.begin(), m.leave.end());
                std::sort(m.enter.begin(), m.enter.end());
                m.leave.erase(std::unique(m.leave.begin(), m.leave.end()), m.leave.end());
                m.enter.erase(std::unique(m.enter.begin(), m.enter.end()), m.enter.end());
                std::vector<EntityId> common;
                std::set_intersection(m.leave.begin(), m.leave.end(), m.enter.begin(), m.enter.end(),
                                      std::back_inserter(common));
                for (EntityId e : common) {
                    m.leave.erase(std::remove(m.leave.begin(), m.leave.end(), e), m.leave.end());
                    m.enter.erase(std::remove(m.enter.begin(), m.enter.end(), e), m.enter.end());
                }
            } else {
                merged.push_back(std::move(u));
            }
        }
        return merged;
    }

    std::vector<EntityId> visible(EntityId id) const override {
        auto it = entities_.find(id);
        return it == entities_.end() ? std::vector<EntityId>{} : it->second.visible;
    }
    std::vector<EntityId> rebuild_visible(EntityId id) const override {
        auto it = entities_.find(id);
        return it == entities_.end() ? std::vector<EntityId>{} : collect(it->second.pos, id);
    }

  private:
    struct Entity {
        EntityId id = 0;
        Pos pos;
        std::vector<EntityId> visible;
    };
    struct Removed {
        EntityId id = 0;
        std::vector<EntityId> visible;
    };

    bool in_bounds(Pos p) const { return p.x >= 0 && p.y >= 0 && p.x < cfg_.width && p.y < cfg_.height; }

    std::vector<EntityId> collect(Pos center, EntityId self) const {
        std::vector<EntityId> out;
        const long long r2 = 1LL * cfg_.view_radius * cfg_.view_radius;
        for (const auto& kv : entities_) {
            const Entity& e = kv.second;
            if (e.id == self) continue;
            const long long dx = e.pos.x - center.x, dy = e.pos.y - center.y;
            if (dx * dx + dy * dy <= r2) out.push_back(e.id);
        }
        std::sort(out.begin(), out.end());
        return out;
    }

    static void diff(const std::vector<EntityId>& oldv, const std::vector<EntityId>& now, Update& u) {
        std::size_t i = 0, j = 0;
        while (i < oldv.size() && j < now.size()) {
            if (oldv[i] < now[j]) u.leave.push_back(oldv[i++]);
            else if (now[j] < oldv[i]) u.enter.push_back(now[j++]);
            else { ++i; ++j; }
        }
        while (i < oldv.size()) u.leave.push_back(oldv[i++]);
        while (j < now.size()) u.enter.push_back(now[j++]);
    }

    Config cfg_;
    std::unordered_map<EntityId, Entity> entities_;
    std::vector<EntityId> dirty_;
    std::vector<EntityId> pending_new_;
    std::vector<Removed> removed_;
    std::vector<Update> out_removed_;
};

} // namespace

AoiPtr make_bruteforce(const Config& cfg) { return std::make_unique<BruteForceAoi>(cfg); }

} // namespace aoi

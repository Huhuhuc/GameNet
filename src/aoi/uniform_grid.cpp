// Uniform-grid (9-grid) AOI.
//
// Reference: disenone/AoiTesting (MIT) "squares" implementation -- 3D coordinates,
// per-sensor radius, double-buffered visible sets, full recompute per tick with
// khash/boost containers. This is an independent simplification for C++17:
//   * 2D integer lattice, one shared view radius;
//   * flat vector of cells, cell size = 2r+1 so any entity's view circle lies in
//     its own cell plus the 8 neighbours;
//   * dirty tracking: only entities whose position changed, plus entities whose
//     visibility changed because of add/remove, are recomputed at tick();
//   * enter/leave are produced from the difference between the previous committed
//     visible set and the freshly collected one; outputs are sorted by id.
//
// Semantics invariants (enforced by aoi_bench equivalence check):
//   * `visible(id)` is the last committed visible set (what a client knows).
//   * add(id,pos) / move(id,pos) / remove(id) only stage state changes; they do not
//     emit events. tick() commits everything accumulated since the previous tick and
//     returns, for every entity whose visible set changed, the exact enter/leave diff.
//   * an entity added and then moved within the same tick is settled once at tick().

#include "aoi/aoi.hpp"

#include <algorithm>
#include <cstddef>
#include <unordered_map>

namespace aoi {
namespace {

class UniformGridAoi : public Aoi {
  public:
    explicit UniformGridAoi(const Config& cfg) : cfg_(cfg) {
        cell_ = cfg_.view_radius * 2 + 1;
        cols_ = (cfg_.width + cell_ - 1) / cell_;
        rows_ = (cfg_.height + cell_ - 1) / cell_;
        cells_.resize(static_cast<std::size_t>(cols_) * static_cast<std::size_t>(rows_));
    }

    const char* name() const override { return "grid"; }
    const Config& config() const override { return cfg_; }
    std::size_t size() const override { return entities_.size(); }
    bool contains(EntityId id) const override { return entities_.find(id) != entities_.end(); }
    bool dirty() const override { return !dirty_ids_.empty() || !pending_new_.empty() || !removed_.empty(); }

    bool add(EntityId id, Pos pos) override {
        if (!in_bounds(pos) || entities_.find(id) != entities_.end()) return false;
        Entity e;
        e.id = id;
        e.pos = pos;
        e.cell = cell_index(pos);
        entities_.emplace(id, std::move(e));
        cells_[cell_index(pos)].push_back(id);
        pending_new_.push_back(id);
        return true;
    }

    bool remove(EntityId id) override {
        auto it = entities_.find(id);
        if (it == entities_.end()) return false;
        const Pos pos = it->second.pos;
        removed_.push_back(Removed{id, it->second.visible});
        erase_from_cell(it->second);
        entities_.erase(it);
        // Neighbours that could see it must be recomputed: probe the 3x3 cells around
        // its last position.
        const int cx = pos.x / cell_, cy = pos.y / cell_;
        for (int gy = std::max(0, cy - 1); gy <= std::min(rows_ - 1, cy + 1); ++gy)
            for (int gx = std::max(0, cx - 1); gx <= std::min(cols_ - 1, cx + 1); ++gx)
                for (EntityId other : cells_[static_cast<std::size_t>(gx) + static_cast<std::size_t>(gy) * cols_])
                    dirty_ids_.push_back(other);
        return true;
    }

    bool move(EntityId id, Pos pos) override {
        auto it = entities_.find(id);
        if (it == entities_.end() || !in_bounds(pos)) return false;
        Entity& e = it->second;
        if (e.pos == pos) return true;
        // Visibility is bidirectional: besides the moved entity itself, every entity
        // that could see it at its old position and every entity that can see it at
        // its new position must be recomputed at tick().
        const Pos old = e.pos;
        std::vector<EntityId> around_old = around(old);
        const std::size_t c = cell_index(pos);
        if (c != e.cell) {
            erase_from_cell(e);
            e.cell = c;
            cells_[c].push_back(id);
        }
        e.pos = pos;
        dirty_ids_.push_back(id);
        for (EntityId other : around_old) dirty_ids_.push_back(other);
        for (EntityId other : around(pos)) dirty_ids_.push_back(other);
        return true;
    }

    std::vector<Update> tick() override {
        // Entities to recompute: moved entities, neighbours of additions/removals,
        // and the newly added entities themselves.
        std::vector<EntityId> recompute;
        recompute.swap(dirty_ids_);

        for (const Removed& r : removed_) {
            // The removed entity reports all its old visible neighbours as leaving,
            // and every entity that could see it must be recomputed (its neighbours may
            // also have changed for other reasons during this tick).
            recompute.push_back(r.id);
            for (EntityId other : r.visible) recompute.push_back(other);
            if (!r.visible.empty()) {
                Update u;
                u.id = r.id;
                u.leave = r.visible;
                out_removed_.push_back(std::move(u));
            }
        }
        removed_.clear();

        for (EntityId nid : pending_new_) {
            auto it = entities_.find(nid);
            if (it == entities_.end()) continue;
            recompute.push_back(nid);
            for (EntityId other : around(it->second.pos)) recompute.push_back(other);
        }
        pending_new_.clear();

        std::sort(recompute.begin(), recompute.end());
        recompute.erase(std::unique(recompute.begin(), recompute.end()), recompute.end());

        // Note: an entity removed and re-added within the same tick keeps its old
        // committed visible set as the basis (a client sees leave then enter in one
        // diff), so the recompute loop's diff covers both; the pre-staged "leave" for
        // the removed entity is skipped if the id still exists (it is merged into the
        // single diff computed here).
        // A real client applies messages sequentially: leave old neighbours, enter new
        // ones. Our Update is one flat diff, so for a removed-and-re-added id we merge
        // the staged "leave old view" and the fresh diff into one Update.
        std::vector<Update> out;
        for (Update& u : out_removed_) out.push_back(std::move(u));
        out_removed_.clear();
        for (EntityId id : recompute) {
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
        // Merge duplicate ids: for a same-tick remove+add the pre-staged leave and the
        // fresh diff need to become one message (leave old, enter new; cancel overlaps).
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
                // cancel ids that appear in both (no net change)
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
        if (it == entities_.end()) return {};
        return it->second.visible;
    }

    std::vector<EntityId> rebuild_visible(EntityId id) const override {
        auto it = entities_.find(id);
        if (it == entities_.end()) return {};
        return collect(it->second.pos, id);
    }

  private:
    // Entities in the 3x3 cells around `p` (excluding the cell of p? no: including).
    std::vector<EntityId> around(Pos p) const {
        std::vector<EntityId> out;
        const int cx = p.x / cell_, cy = p.y / cell_;
        const int minx = std::max(0, cx - 1), maxx = std::min(cols_ - 1, cx + 1);
        const int miny = std::max(0, cy - 1), maxy = std::min(rows_ - 1, cy + 1);
        for (int gy = miny; gy <= maxy; ++gy)
            for (int gx = minx; gx <= maxx; ++gx)
                for (EntityId other : cells_[static_cast<std::size_t>(gx) + static_cast<std::size_t>(gy) * cols_])
                    out.push_back(other);
        return out;
    }

    struct Entity {
        EntityId id = 0;
        Pos pos;
        std::size_t cell = 0;
        std::vector<EntityId> visible;
    };
    struct Removed {
        EntityId id = 0;
        std::vector<EntityId> visible;
    };

    bool in_bounds(Pos p) const { return p.x >= 0 && p.y >= 0 && p.x < cfg_.width && p.y < cfg_.height; }
    std::size_t cell_index(Pos p) const {
        return static_cast<std::size_t>(p.x / cell_) + static_cast<std::size_t>(p.y / cell_) * cols_;
    }
    void erase_from_cell(const Entity& e) {
        auto& v = cells_[e.cell];
        auto p = std::find(v.begin(), v.end(), e.id);
        if (p != v.end()) {
            *p = v.back();
            v.pop_back();
        }
    }

    std::vector<EntityId> collect(Pos center, EntityId self) const {
        std::vector<EntityId> out;
        const int cx = center.x / cell_, cy = center.y / cell_;
        const int minx = std::max(0, cx - 1), maxx = std::min(cols_ - 1, cx + 1);
        const int miny = std::max(0, cy - 1), maxy = std::min(rows_ - 1, cy + 1);
        const long long r2 = 1LL * cfg_.view_radius * cfg_.view_radius;
        for (int gy = miny; gy <= maxy; ++gy) {
            for (int gx = minx; gx <= maxx; ++gx) {
                for (EntityId other : cells_[static_cast<std::size_t>(gx) + static_cast<std::size_t>(gy) * cols_]) {
                    if (other == self) continue;
                    auto it = entities_.find(other);
                    if (it == entities_.end()) continue;
                    const long long dx = it->second.pos.x - center.x;
                    const long long dy = it->second.pos.y - center.y;
                    if (dx * dx + dy * dy <= r2) out.push_back(other);
                }
            }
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
    int cell_ = 0, cols_ = 0, rows_ = 0;
    std::vector<std::vector<EntityId>> cells_;
    std::unordered_map<EntityId, Entity> entities_;
    std::vector<EntityId> dirty_ids_;    // moved entities
    std::vector<EntityId> pending_new_;  // entities added since last tick
    std::vector<Removed> removed_;       // entities removed since last tick
    std::vector<Update> out_removed_;
};

} // namespace

AoiPtr make_grid(const Config& cfg) { return std::make_unique<UniformGridAoi>(cfg); }

} // namespace aoi

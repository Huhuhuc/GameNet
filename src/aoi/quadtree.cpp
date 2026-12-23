// Quadtree AOI.
//
// Reference: fananchong/aoi (MIT) impl/QuadTree: fixed NodeCapacity / LevelLimit leaf
// splitting, Insert/Remove/Update and Rect Query. This is an independent C++17
// adaptation with 2D integer lattice and vector-backed leaves:
//   * leaves hold vector<EntityId>, split when exceeding kNodeCapacity up to kLevelLimit;
//   * queries do integer AABB rejection plus exact Euclidean distance filter;
//   * dirty tracking identical to the grid implementation (see uniform_grid.cpp);
//   * same tick semantics: add/move/remove stage changes; tick() emits enter/leave
//     diffs for every entity whose visible set changed.

#include "aoi/aoi.hpp"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <unordered_map>

namespace aoi {
namespace {

class QuadTreeAoi : public Aoi {
  public:
    static constexpr int kNodeCapacity = 8;
    static constexpr int kLevelLimit = 8;

    explicit QuadTreeAoi(const Config& cfg) : cfg_(cfg) { root_ = new_node(0, 0, 0, cfg_.width, cfg_.height); }

    const char* name() const override { return "quadtree"; }
    const Config& config() const override { return cfg_; }
    std::size_t size() const override { return entities_.size(); }
    bool contains(EntityId id) const override { return entities_.find(id) != entities_.end(); }
    bool dirty() const override { return !dirty_ids_.empty() || !pending_new_.empty() || !removed_.empty(); }

    bool add(EntityId id, Pos pos) override {
        if (!in_bounds(pos) || entities_.find(id) != entities_.end()) return false;
        Entity e;
        e.id = id;
        e.pos = pos;
        auto [it, ok] = entities_.emplace(id, std::move(e));
        (void)ok;
        insert_entity(entities_.find(id)->second, root_);
        pending_new_.push_back(id);
        // Entities within view of the new one may now see it (or it may see them).
        probe_near(pos, id);
        return true;
    }

    bool remove(EntityId id) override {
        auto it = entities_.find(id);
        if (it == entities_.end()) return false;
        remove_from_node(it->second.node, id);
        removed_.push_back(Removed{id, it->second.pos, it->second.visible});
        entities_.erase(it);
        return true;
    }

    bool move(EntityId id, Pos pos) override {
        auto it = entities_.find(id);
        if (it == entities_.end() || !in_bounds(pos)) return false;
        Entity& e = it->second;
        if (e.pos == pos) return true;
        // Visibility is bidirectional: recompute the moved entity plus every entity
        // that could see it at the old position and at the new position.
        const Pos old = e.pos;
        probe_near(old, id);
        e.pos = pos;
        probe_near(pos, id);
        dirty_ids_.push_back(id);
        return true;
    }

    std::vector<Update> tick() override {
        // 1. Migrate moved entities that left their leaf box.
        std::vector<EntityId> moved(dirty_ids_.begin(), dirty_ids_.end());
        dirty_ids_.clear();
        std::sort(moved.begin(), moved.end());
        moved.erase(std::unique(moved.begin(), moved.end()), moved.end());
        for (EntityId id : moved) {
            auto it = entities_.find(id);
            if (it == entities_.end()) continue;
            Entity& e = it->second;
            if (e.node && e.node->holds_pos(e.pos)) continue;
            if (e.node) remove_from_node(e.node, id);
            insert_entity(e, root_);
        }

        // 2. Entities to recompute: moved + neighbourhoods of additions/removals + added.
        std::vector<EntityId> recompute = moved;
        for (const Removed& r : removed_) {
            if (!r.visible.empty()) {
                Update u;
                u.id = r.id;
                u.leave = r.visible;
                out_removed_.push_back(std::move(u));
            }
            const int lx = r.pos.x - cfg_.view_radius, lx2 = r.pos.x + cfg_.view_radius;
            const int ly = r.pos.y - cfg_.view_radius, ly2 = r.pos.y + cfg_.view_radius;
            query(root_, lx, ly, lx2, ly2, [&](EntityId other) { recompute.push_back(other); });
        }
        removed_.clear();
        for (EntityId nid : pending_new_) {
            auto it = entities_.find(nid);
            if (it == entities_.end()) continue;
            recompute.push_back(nid);
            // neighbours were already dirtied at add() time via probe_near
        }
        pending_new_.clear();
        std::sort(recompute.begin(), recompute.end());
        recompute.erase(std::unique(recompute.begin(), recompute.end()), recompute.end());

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
    struct Node {
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0; // [x0,x1) x [y0,y1)
        int level = 0;
        std::vector<EntityId> items;
        Node* child[4] = {nullptr, nullptr, nullptr, nullptr};
        bool leaf() const { return child[0] == nullptr; }
        bool holds_pos(Pos p) const { return p.x >= x0 && p.x < x1 && p.y >= y0 && p.y < y1; }
    };
    struct Entity {
        EntityId id = 0;
        Pos pos;
        Node* node = nullptr;
        std::vector<EntityId> visible;
    };
    struct Removed {
        EntityId id = 0;
        Pos pos;
        std::vector<EntityId> visible;
    };

    bool in_bounds(Pos p) const { return p.x >= 0 && p.y >= 0 && p.x < cfg_.width && p.y < cfg_.height; }

    // Probe the view square around `p` and mark every entity found as dirty (they
    // could have this entity enter/leave their visible sets).
    void probe_near(Pos p, EntityId self) {
        const int lx = p.x - cfg_.view_radius, lx2 = p.x + cfg_.view_radius;
        const int ly = p.y - cfg_.view_radius, ly2 = p.y + cfg_.view_radius;
        query(root_, lx, ly, lx2, ly2, [&](EntityId other) {
            if (other != self) dirty_ids_.push_back(other);
        });
    }

    Node* new_node(int level, int x0, int y0, int x1, int y1) {
        Node* n = new Node;
        n->x0 = x0; n->y0 = y0; n->x1 = x1; n->y1 = y1; n->level = level;
        nodes_.emplace_back(n);
        return n;
    }

    void split(Node* n) {
        const int midx = (n->x0 + n->x1) / 2, midy = (n->y0 + n->y1) / 2, lv = n->level + 1;
        n->child[0] = new_node(lv, n->x0, n->y0, midx, midy);
        n->child[1] = new_node(lv, midx, n->y0, n->x1, midy);
        n->child[2] = new_node(lv, n->x0, midy, midx, n->y1);
        n->child[3] = new_node(lv, midx, midy, n->x1, n->y1);
        std::vector<EntityId> old = std::move(n->items);
        n->items.clear();
        for (EntityId id : old) {
            auto it = entities_.find(id);
            if (it != entities_.end()) insert_entity(it->second, n);
        }
    }

    // Insert e into the subtree rooted at n; split overfull leaves lazily.
    void insert_entity(Entity& e, Node* n) {
        Node* cur = n;
        for (;;) {
            while (!cur->leaf()) {
                const int midx = (cur->x0 + cur->x1) / 2, midy = (cur->y0 + cur->y1) / 2;
                const int q = (e.pos.x >= midx ? 1 : 0) + (e.pos.y >= midy ? 2 : 0);
                cur = cur->child[q];
            }
            cur->items.push_back(e.id);
            e.node = cur;
            if (static_cast<int>(cur->items.size()) <= kNodeCapacity || cur->level >= kLevelLimit) return;
            split(cur);
            // e has been redistributed into a child leaf.
            cur = e.node;
            if (static_cast<int>(cur->items.size()) <= kNodeCapacity || cur->level >= kLevelLimit) return;
        }
    }

    void remove_from_node(Node* n, EntityId id) {
        auto& v = n->items;
        auto p = std::find(v.begin(), v.end(), id);
        if (p != v.end()) {
            *p = v.back();
            v.pop_back();
        }
    }

    std::vector<EntityId> collect(Pos center, EntityId self) const {
        std::vector<EntityId> out;
        const int lx = center.x - cfg_.view_radius, lx2 = center.x + cfg_.view_radius;
        const int ly = center.y - cfg_.view_radius, ly2 = center.y + cfg_.view_radius;
        const long long r2 = 1LL * cfg_.view_radius * cfg_.view_radius;
        query(root_, lx, ly, lx2, ly2, [&](EntityId id) {
            if (id == self) return;
            auto it = entities_.find(id);
            if (it == entities_.end()) return;
            const long long dx = it->second.pos.x - center.x;
            const long long dy = it->second.pos.y - center.y;
            if (dx * dx + dy * dy <= r2) out.push_back(id);
        });
        std::sort(out.begin(), out.end());
        return out;
    }

    template <class Fn>
    void query(const Node* n, int lx, int ly, int lx2, int ly2, Fn&& fn) const {
        if (n->x1 <= lx || n->x0 > lx2 || n->y1 <= ly || n->y0 > ly2) return;
        if (n->leaf()) {
            for (EntityId id : n->items) fn(id);
            return;
        }
        for (int q = 0; q < 4; ++q) query(n->child[q], lx, ly, lx2, ly2, fn);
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
    std::vector<std::unique_ptr<Node>> nodes_;
    Node* root_ = nullptr;
    std::unordered_map<EntityId, Entity> entities_;
    std::vector<EntityId> dirty_ids_;
    std::vector<EntityId> pending_new_;
    std::vector<Removed> removed_;
    std::vector<Update> out_removed_;
};

} // namespace

AoiPtr make_quadtree(const Config& cfg) { return std::make_unique<QuadTreeAoi>(cfg); }

} // namespace aoi

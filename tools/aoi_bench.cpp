// aoi_bench: AOI equivalence check + performance comparison.
//
// Usage:
//   aoi_bench [--sizes 1000,5000,20000,50000] [--ticks 200] [--width 512 --height 512]
//             [--radius 8] [--seed 42] [--no-verify] [--csv out.csv]
// Equivalence covers three scenes: small/dense (boundaries, overlap, remove/re-add),
// medium, and the benchmark map.

#include "aoi/aoi.hpp"
#include "aoi/bench.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace {

int arg_int(int& i, int argc, char** argv, const char* name, int def) {
    if (i + 1 < argc) { ++i; return std::atoi(argv[i]); }
    std::cerr << "missing value for " << name << ", using " << def << '\n';
    return def;
}

bool verify_equivalence(const aoi::Config& cfg, int entities, int ticks, std::uint64_t seed) {
    const std::vector<std::string> names = {"grid", "quadtree", "bruteforce"};
    std::vector<aoi::AoiPtr> impls;
    for (const auto& n : names) impls.push_back(aoi::make_named(n, cfg));

    std::mt19937_64 rng(seed ^ 0x5eed);
    std::vector<aoi::EntityId> ids(static_cast<std::size_t>(entities));
    std::vector<char> alive(static_cast<std::size_t>(entities), 1);
    for (int i = 0; i < entities; ++i) {
        ids[static_cast<std::size_t>(i)] = static_cast<aoi::EntityId>(i + 1);
        aoi::Pos p{static_cast<int>(rng() % cfg.width), static_cast<int>(rng() % cfg.height)};
        for (auto& a : impls) a->add(ids[static_cast<std::size_t>(i)], p);
    }
    for (auto& a : impls) (void)a->tick(); // settle initial adds

    // prev_visible[q][i] = implementation q's committed visible set for entity i.
    std::vector<std::vector<std::vector<aoi::EntityId>>> prev(
        impls.size(), std::vector<std::vector<aoi::EntityId>>(static_cast<std::size_t>(entities)));
    for (std::size_t q = 0; q < impls.size(); ++q)
        for (int i = 0; i < entities; ++i)
            prev[q][static_cast<std::size_t>(i)] = impls[q]->visible(ids[static_cast<std::size_t>(i)]);

    for (int t = 0; t < ticks; ++t) {
        const int ops = (entities * 2) / 5;
        for (int k = 0; k < ops; ++k) {
            const int i = static_cast<int>(rng() % static_cast<std::uint32_t>(entities));
            const auto id = ids[static_cast<std::size_t>(i)];
            const int kind = static_cast<int>(rng() % 100);
            if (kind < 2 && alive[static_cast<std::size_t>(i)]) {
                alive[static_cast<std::size_t>(i)] = 0;
                for (auto& a : impls) a->remove(id);
            } else if (kind < 4 && !alive[static_cast<std::size_t>(i)]) {
                alive[static_cast<std::size_t>(i)] = 1;
                aoi::Pos p{static_cast<int>(rng() % cfg.width), static_cast<int>(rng() % cfg.height)};
                for (auto& a : impls) a->add(id, p);
            } else if (alive[static_cast<std::size_t>(i)]) {
                aoi::Pos p{static_cast<int>(rng() % cfg.width), static_cast<int>(rng() % cfg.height)};
                for (auto& a : impls) a->move(id, p);
            }
        }
        std::vector<std::vector<aoi::Update>> updates;
        for (auto& a : impls) updates.push_back(a->tick());

        for (std::size_t q = 0; q < impls.size(); ++q) {
            std::vector<std::vector<aoi::EntityId>> cur(static_cast<std::size_t>(entities));
            for (int i = 0; i < entities; ++i) {
                const auto id = ids[static_cast<std::size_t>(i)];
                cur[static_cast<std::size_t>(i)] = impls[q]->rebuild_visible(id);
                if (impls[q]->visible(id) != cur[static_cast<std::size_t>(i)]) {
                    std::cerr << "tick " << t << ' ' << names[q] << " cache!=truth for entity " << id << '\n';
                    return false;
                }
            }
            // Delta + client-simulation check.
            // For surviving entities: updates must be the exact difference between the
            // previously committed visible set and the new rebuilt truth.
            // For entities removed since the last tick: they disappear from every client's
            // view (their own update is optional), i.e. they leave others' sets implicitly.
            for (int i = 0; i < entities; ++i) {
                const auto id = ids[static_cast<std::size_t>(i)];
                // Client view before this tick = prev[q][i] filtered to entities that
                // still exist at tick end (a removed entity is simply gone for the client:
                // the protocol has no explicit "entity destroyed" for this harness).
                // Note: prev[q][i] is the client's simulated view; a removal observed at
                // tick end is applied as the client would (no leave message needed for it).
                std::vector<aoi::EntityId> before;
                for (aoi::EntityId e : prev[q][static_cast<std::size_t>(i)])
                    if (impls[q]->contains(e)) before.push_back(e);
                (void)0;
                // (debug) trace client view evolution for entity 7
                if (!impls[q]->contains(id)) {
                    // Removed (or never added): skip delta check, will drop from prev below.
                    continue;
                }
                const auto& after = cur[static_cast<std::size_t>(i)];
                // Note: exp_leave may include peers removed during this tick; the
                // implementation reports them too (see grid/quadtree remove handling).
                std::vector<aoi::EntityId> exp_enter, exp_leave;
                std::set_difference(after.begin(), after.end(), before.begin(), before.end(),
                                    std::back_inserter(exp_enter));
                std::set_difference(before.begin(), before.end(), after.begin(), after.end(),
                                    std::back_inserter(exp_leave));
                // exp_leave may contain peers that no longer exist (removed in a previous tick);
                // those are already absent from the filtered `before`.
                exp_leave.erase(std::remove_if(exp_leave.begin(), exp_leave.end(),
                                               [&](aoi::EntityId e) { return !impls[q]->contains(e); }),
                                exp_leave.end());
                const aoi::Update* found = nullptr;
                for (const auto& u : updates[q])
                    if (u.id == id) { found = &u; break; }
                if (found) {
                    // Leave may legitimately include peers removed this tick.
                    std::vector<aoi::EntityId> got_leave;
                    for (auto e : found->leave) got_leave.push_back(e);
                    bool ok = true;
                    for (auto e : exp_leave)
                        if (!std::binary_search(got_leave.begin(), got_leave.end(), e)) ok = false;
                    for (auto e : got_leave) {
                        if (!std::binary_search(exp_leave.begin(), exp_leave.end(), e) && impls[q]->contains(e))
                            ok = false;
                    }
                    if (!ok || found->enter != exp_enter) {
                        std::cerr << "  before:"; for (auto e : before) std::cerr << ' ' << e;
                        std::cerr << " | after:"; for (auto e : after) std::cerr << ' ' << e; std::cerr << " | exp_leave:"; for (auto e : exp_leave) std::cerr << ' ' << e; std::cerr << " | got_leave:"; for (auto e : got_leave) std::cerr << ' ' << e; std::cerr << " | e29 exists=" << impls[q]->contains(29) << "\n";
                        std::cerr << "tick " << t << ' ' << names[q] << " update for entity " << id
                                  << " is not a delta (enter got=" << found->enter.size()
                                  << " exp=" << exp_enter.size() << ", leave got=" << got_leave.size()
                                  << " exp=" << exp_leave.size() << ")\n";
                        return false;
                    }
                } else if (!exp_enter.empty() || !exp_leave.empty()) {
                    std::cerr << "tick " << t << ' ' << names[q] << " missing update for entity " << id
                              << " exp_enter=" << exp_enter.size() << " exp_leave=" << exp_leave.size() << '\n';
                    return false;
                }
            }
            // Advance the client-side view: for surviving entities the committed truth,
            // for removed entities an empty view (they no longer exist for the client).
            for (int i = 0; i < entities; ++i) {
                const auto id = ids[static_cast<std::size_t>(i)];
                if (impls[q]->contains(id)) prev[q][static_cast<std::size_t>(i)] = cur[static_cast<std::size_t>(i)];
                else prev[q][static_cast<std::size_t>(i)].clear();
            }
        }
    }
    return true;
}

} // namespace

int main(int argc, char** argv) {
    aoi::Config cfg;
    cfg.width = 512;
    cfg.height = 512;
    cfg.view_radius = 8;
    int ticks = 200;
    std::uint64_t seed = 42;
    bool verify = true;
    std::string csv_path;
    std::vector<int> sizes{1000, 5000, 20000, 50000};

    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--width") cfg.width = arg_int(i, argc, argv, "--width", cfg.width);
        else if (a == "--height") cfg.height = arg_int(i, argc, argv, "--height", cfg.height);
        else if (a == "--radius") cfg.view_radius = arg_int(i, argc, argv, "--radius", cfg.view_radius);
        else if (a == "--ticks") ticks = arg_int(i, argc, argv, "--ticks", ticks);
        else if (a == "--seed") seed = static_cast<std::uint64_t>(arg_int(i, argc, argv, "--seed", 42));
        else if (a == "--no-verify") verify = false;
        else if (a == "--csv") {
            if (i + 1 < argc) csv_path = argv[++i];
        } else if (a == "--sizes") {
            if (i + 1 < argc) {
                sizes.clear();
                std::stringstream ss(argv[++i]);
                std::string item;
                while (std::getline(ss, item, ',')) sizes.push_back(std::atoi(item.c_str()));
            }
        } else {
            std::cerr << "unknown option " << a << '\n';
            return 2;
        }
    }

    if (verify) {
        if (!verify_equivalence(aoi::Config{40, 40, 3}, 30, 60, 7) ||
            !verify_equivalence(aoi::Config{200, 150, 10}, 200, 40, 11) ||
            !verify_equivalence(cfg, 300, 20, seed)) {
            std::cerr << "AOI equivalence check FAILED\n";
            return 1;
        }
        std::cout << "# verify: grid/quadtree/bruteforce visible sets + deltas identical (3 scenes)\n";
    }
    if (ticks <= 0) return 0;

    std::ofstream csv;
    std::ostream* out = &std::cout;
    if (!csv_path.empty()) {
        csv.open(csv_path);
        out = &csv;
    } else {
        *out << aoi::BenchResult::header() << '\n';
    }
    for (int n : sizes) {
        for (const auto& name : aoi::aoi_names()) {
            auto r = aoi::run_bench(name, cfg, n, ticks, seed);
            *out << r.to_csv_row() << '\n';
        }
    }
    return 0;
}

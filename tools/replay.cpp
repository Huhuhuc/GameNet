#include "scene/journal.hpp"
#include "scene/room_scheduler.hpp"
#include <iostream>

using namespace game;
int main(int argc, char** argv) try {
    if (argc < 2) throw std::runtime_error("usage: replay file [grid|quadtree|bruteforce]");
    std::ifstream in(argv[1]);
    std::string tag;
    GameConfig c;
    int n, count;
    in >> tag;
    if (tag == "GN2") {
        if (!(in >> c.team_size) || c.team_size < 1 || c.team_size > 5)
            throw std::runtime_error("invalid team size");
    } else if (tag != "GN1") throw std::runtime_error("unknown format");
    if (!(in >> n >> c.width >> c.height >> c.view_radius >> c.tick_hz >> c.max_hp
          >> c.max_mp >> c.move_speed >> c.mp_regen >> c.monsters >> count)
        || count < 0 || count > 4096) throw std::runtime_error("bad header");
    for (int i=0; i<count; ++i) {
        SkillConfig sk;
        if (!(in >> sk.id >> sk.name >> sk.damage >> sk.cost_mp >> sk.cooldown_ms >> sk.range))
            throw std::runtime_error("bad skill");
        c.skills.push_back(sk);
    }
    RoomScheduler sim(c, argc > 2 ? argv[2] : "grid", n, 1);
    unsigned ticks = 0;
    bool complete = false;
    while (in >> tag) {
        if (tag == "END") { complete = true; break; }
        if (tag == "N") {
            std::string name;
            EntityId id;
            if (!(in >> id >> name)) throw std::runtime_error("bad name");
        } else if (tag == "T") {
            sim.advance();
            std::istringstream expected(frame_rows(sim.rooms));
            expected >> tag;
            std::string word, actual;
            ++ticks;
            while (expected >> word)
                if (!(in >> actual) || actual != word)
                    throw std::runtime_error("state mismatch at tick " + std::to_string(ticks));
        } else if (tag == "B") {
            Rules r;
            if (!(in >> r.power >> r.armor >> r.boost >> r.duration)) throw std::runtime_error("rules");
            for (auto& s : sim.rooms) s.apply_rules(r);
        } else {
            unsigned room;
            if (!(in >> room)) throw std::runtime_error("room");
            auto& scene = sim.rooms.at(room);
            if (tag == "J") {
                PlayerState p;
                if (!read_state(in,p) || !scene.restore(p)) throw std::runtime_error("spawn");
            } else {
                EntityId id;
                if (!(in >> id)) throw std::runtime_error("entity");
                if (tag == "D" && scene.remove_player(id)) continue;
                InputCmd cmd;
                int dx,dy,action;
                if (tag != "I" || !(in >> cmd.seq >> dx >> dy >> action >> cmd.skill_id))
                    throw std::runtime_error("bad command");
                cmd.dx = dx; cmd.dy = dy; cmd.action = action;
                if (!scene.submit_input(id,cmd)) throw std::runtime_error("input rejected");
            }
        }
    }
    if (!complete || !ticks || (in >> tag)) throw std::runtime_error("recording incomplete");
    std::cout << "PASS replay " << ticks << " ticks, " << n << " rooms\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}

#include "scene/scene.hpp"
#include <iostream>
#include "scene/gameplay.hpp"
#include <stdexcept>

using namespace game;
#define CHECK(expr) do { if (!(expr)) throw std::runtime_error(#expr); } while (false)

static void movement(const char* impl) {
    Scene s(GameConfig{}, impl);
    CHECK(s.add_player(1, 10, 10));
    s.resync(1);
    CHECK(!s.submit_input(1, {0}));
    CHECK(!s.submit_input(1, {1, 0, 2, 0}));
    for (unsigned i = 1; i <= 8; ++i)
        CHECK(s.submit_input(1, {i, 0, 1, 0}));
    CHECK(!s.submit_input(1, {9}));
    auto d = s.tick();
    CHECK(d.size() == 1 && d.front().second.ack_seq == 8);
    CHECK(s.player(1)->x == 12 && s.stats().moves == 1);
    CHECK(!s.submit_input(1, {8}));
    CHECK(!s.submit_input(1, {7}));
    CHECK(s.submit_input(1, {9, 0, -1, 0}));
    CHECK(s.submit_input(1, {10}));
    d = s.tick();
    CHECK(s.player(1)->x == 12 && d.size() == 1);
    CHECK(d.front().second.ack_seq == 10 && d.front().second.upd.empty());
    CHECK(s.tick().empty());
    CHECK(s.add_player(2, 100, 100));
    CHECK(s.submit_input(2, {0xffffffffu}));
    CHECK(s.submit_input(2, {1}));
}

static void combat(const char* impl) {
    GameConfig cfg;
    cfg.view_radius = 4;
    cfg.skills = {{1, "bolt", 25, 5, 1000, 12}};
    Scene s(cfg, impl);
    CHECK(s.add_player(1, 10, 10));
    CHECK(s.add_player(3, 14, 10));
    CHECK(s.add_player(2, 4, 10));
    CHECK(s.submit_input(1, {1, 0, 0, 0, 1, 1}));
    CHECK(s.submit_input(2, {1, 0, 1, 0}));
    s.tick(); // 2 号本帧移入视野，和 3 号等距，选较小 id。
    CHECK(s.player(2)->hp == 75 && s.player(3)->hp == 100);
    CHECK(s.submit_input(1, {2, 0, 0, 0, 1, 1}));
    s.tick();
    CHECK(s.stats().skills_cast == 1);
    CHECK(s.remove_player(3));
    CHECK(s.submit_input(2, {2, 0, -1, 0}));
    for (int i = 0; i < 20; ++i) s.tick();
    CHECK(s.submit_input(1, {3, 0, 0, 0, 1, 1}));
    s.tick(); // 在技能射程内但已离开视野。
    CHECK(s.stats().skills_cast == 2 && s.player(2)->hp == 75);
}

static void monsters(const char* impl) {
    CHECK(next_step(5,3,5,9,{6,7,8}) == 0);
    CHECK(next_step(5,3,5,9,{0,6,10}) == 5);
    GameConfig cfg;
    cfg.monsters=1;
    cfg.width=cfg.height=16;
    cfg.tick_hz=4;
    cfg.skills={{1,"slash",25,0,0,12},{3,"focus",0,0,0,0}};
    cfg.rules={100, 2, 50, 2};
    Scene s(cfg,impl);
    CHECK(s.add_player(1,13,8));
    CHECK(s.submit_input(1,{1,0,0,0,1,3}));
    CHECK(s.submit_input(1,{2,0,0,0,1,1}));
    s.tick();
    CHECK(s.player(Scene::monster_base)->hp==65);
    CHECK(s.add_player(2,9,9));
    s.tick();
    CHECK(s.player(Scene::monster_base)->x==10);
    CHECK(s.submit_input(1,{3,0,0,0,1,1}));
    s.tick();
    CHECK(s.player(Scene::monster_base)->hp==42);
    s.tick();
    s.tick();
    CHECK(s.player(1)->hp==90);
    for (int i=4; i<=5; ++i) {
        CHECK(s.submit_input(1,{unsigned(i),0,0,0,1,1}));
        s.tick();
    }
    CHECK(!s.player(Scene::monster_base)->alive());
    CHECK(s.player(1)->score==1);
    for (int i=0;i<12;++i) s.tick();
    CHECK(s.player(Scene::monster_base)->hp==100);
}

int main() {
    for (auto impl : {"grid", "quadtree", "bruteforce"}) {
        movement(impl);
        combat(impl);
        monsters(impl);
        std::cout << "PASS " << impl << '\n';
    }
}

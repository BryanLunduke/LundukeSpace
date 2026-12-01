// SPDX-License-Identifier: GPL-3.0-or-later
// Wrap-around and collision rules.
#include "check.hpp"
#include "game.hpp"

using namespace space;

TEST(wrap_coord_basics)
{
    CHECK_NEAR(wrap_coord(5, 100), 5, 1e-9);
    CHECK_NEAR(wrap_coord(105, 100), 5, 1e-9);
    CHECK_NEAR(wrap_coord(-5, 100), 95, 1e-9);
    CHECK_NEAR(wrap_coord(-205, 100), 95, 1e-9);
    CHECK(wrap_coord(100, 100) < 100);
    CHECK(wrap_coord(-1e-18, 100) < 100);
}

TEST(torus_delta_takes_short_way)
{
    const Vec2 d = torus_delta({5, 5}, {95, 95}, 100, 100);
    CHECK_NEAR(d.x, -10, 1e-9);
    CHECK_NEAR(d.y, -10, 1e-9);
    CHECK_NEAR(torus_distance({1, 50}, {99, 50}, 100, 100), 2, 1e-9);
}

TEST(circles_touch_across_edge)
{
    CHECK(circles_touch({2, 50}, 5, {98, 50}, 5, 100, 100));
    CHECK(!circles_touch({20, 50}, 5, {80, 50}, 5, 100, 100));
    CHECK(circles_touch({50, 1}, 3, {50, 99}, 3, 100, 100));
}

TEST(swept_hit_catches_fast_bullet)
{
    // A bullet stepping 40 units passes straight through a radius-5 target.
    CHECK(swept_hit({0, 0}, {40, 0}, {20, 3}, 5, 1000, 1000));
    CHECK(!swept_hit({0, 0}, {40, 0}, {20, 9}, 5, 1000, 1000));
    CHECK(!swept_hit({0, 0}, {40, 0}, {60, 0}, 5, 1000, 1000));
    // Across the wrap seam.
    CHECK(swept_hit({995, 500}, {10, 0}, {2, 500}, 4, 1000, 500 * 2));
}

TEST(ship_wraps_around_screen)
{
    Game g(1440, 900, Mode::Solo, 1);
    g.clear_enemies();
    Ship &s = g.ship_mut(0);
    s.pos = {1435, 450};
    s.vel = {300, 0};
    s.angle = 0;
    for (int i = 0; i < 10; ++i) g.step(Input{});
    CHECK(g.ship(0).pos.x >= 0 && g.ship(0).pos.x < 100);
    s.pos = {700, 2};
    s.vel = {0, -300};
    for (int i = 0; i < 10; ++i) g.step(Input{});
    CHECK(g.ship(0).pos.y > 800 && g.ship(0).pos.y < 900);
}

TEST(thrust_inertia_and_drag)
{
    Game g(1440, 900, Mode::Solo, 2);
    g.clear_enemies();
    Input in;
    in.thrust = true;
    for (int i = 0; i < 30; ++i) g.step(in);
    const double v1 = length(g.ship(0).vel);
    CHECK(v1 > 100);
    // Coasting keeps most of the speed (inertia), but drag slowly bleeds it.
    for (int i = 0; i < 30; ++i) g.step(Input{});
    const double v2 = length(g.ship(0).vel);
    CHECK(v2 < v1 && v2 > v1 * 0.7);
    // Speed is capped.
    for (int i = 0; i < 600; ++i) g.step(in);
    CHECK(length(g.ship(0).vel) <= 540.0 + 1e-6);
}

TEST(rotation)
{
    Game g(1440, 900, Mode::Solo, 3);
    const double a0 = g.ship(0).angle;
    Input in;
    in.turn = 1;
    for (int i = 0; i < 60; ++i) g.step(in);
    CHECK_NEAR(g.ship(0).angle - a0, 4.6, 0.01);
}

TEST(bullet_hits_enemy)
{
    Game g(1440, 900, Mode::Solo, 4);
    g.set_phase(Phase::Playing);
    g.clear_enemies();
    Ship &s = g.ship_mut(0);
    s.pos = {200, 450};
    s.angle = 0;
    g.add_enemy(g.make_enemy(Kind::Cube, 1, {400, 450}, {0, 0}));
    g.add_enemy(g.make_enemy(Kind::Cube, 3, {1200, 100}, {0, 0}));  // keeps the wave from ending
    Input fire;
    fire.fire = true;
    g.step(fire);
    CHECK(g.bullets().size() == 1);
    for (int i = 0; i < 40; ++i) g.step(Input{});
    CHECK(g.enemies().size() == 1);
    CHECK(g.score() == 100);
    CHECK(g.bullets().empty());
}

TEST(bullet_limit_and_lifetime)
{
    Game g(1440, 900, Mode::Solo, 5);
    g.clear_enemies();
    Input fire;
    fire.fire = true;
    for (int i = 0; i < 40; ++i) {
        g.step(fire);
        g.step(Input{});
        g.step(Input{});
        g.step(Input{});
        g.step(Input{});
        g.step(Input{});
        g.step(Input{});
        g.step(Input{});
        g.step(Input{});
    }
    CHECK(g.bullets().size() <= size_t(kMaxPlayerBullets));
    for (int i = 0; i < 120; ++i) g.step(Input{});
    CHECK(g.bullets().empty());
}

TEST(enemy_contact_costs_a_ship)
{
    Game g(1440, 900, Mode::Solo, 6);
    g.set_phase(Phase::Playing);
    g.clear_enemies();
    const Vec2 p = g.ship(0).pos;
    g.add_enemy(g.make_enemy(Kind::Cube, 3, {p.x + 40, p.y}, {0, 0}));
    g.add_enemy(g.make_enemy(Kind::Cube, 3, {100, 100}, {0, 0}));
    g.step(Input{});
    CHECK(g.lives() == kStartLives - 1);
    CHECK(g.phase() == Phase::Dying);
    CHECK(!g.ship(0).alive);
}

TEST(shield_bounces_instead)
{
    Game g(1440, 900, Mode::Solo, 7);
    g.set_phase(Phase::Playing);
    g.clear_enemies();
    const Vec2 p = g.ship(0).pos;
    g.add_enemy(g.make_enemy(Kind::Cube, 3, {p.x + 50, p.y}, {-60, 0}));
    Input in;
    in.shield = true;
    g.step(in);
    CHECK(g.lives() == kStartLives);
    CHECK(g.ship(0).alive);
    CHECK(g.enemies()[0].vel.x > 0);  // pushed away
    CHECK(g.shield() < 1.0);
}

TEST(invulnerable_after_respawn)
{
    Game g(1440, 900, Mode::Solo, 8);
    g.set_phase(Phase::Playing);
    g.clear_enemies();
    g.add_enemy(g.make_enemy(Kind::Cube, 3, {100, 100}, {0, 0}));
    g.lose_ship();
    int guard = 0;
    while (g.phase() != Phase::Playing && guard++ < 600) g.step(Input{});
    CHECK(g.phase() == Phase::Playing);
    CHECK(g.invulnerable() > 2.0);
    CHECK(g.ship(0).alive);
    const Vec2 p = g.ship(0).pos;
    CHECK_NEAR(p.x, 720, 1e-6);
    g.add_enemy(g.make_enemy(Kind::Cube, 1, p, {0, 0}));
    g.step(Input{});
    CHECK(g.lives() == kStartLives - 1);  // no second loss while blinking
}

TEST(hostile_bullet_and_shield)
{
    Game g(1440, 900, Mode::Solo, 9);
    g.set_phase(Phase::Playing);
    g.clear_enemies();
    g.add_enemy(g.make_enemy(Kind::Cube, 3, {100, 100}, {0, 0}));
    // A Prism right next to the ship fires once its timer runs out.
    const Vec2 p = g.ship(0).pos;
    Enemy pr = g.make_enemy(Kind::Prism, 2, {p.x + 200, p.y}, {0, 0});
    pr.timer = 0.01;
    g.add_enemy(pr);
    Input in;
    in.shield = true;
    for (int i = 0; i < 70; ++i) g.step(in);
    CHECK(g.lives() == kStartLives);
    Game g2(1440, 900, Mode::Solo, 9);
    g2.set_phase(Phase::Playing);
    g2.clear_enemies();
    g2.add_enemy(g2.make_enemy(Kind::Cube, 3, {100, 100}, {0, 0}));
    Enemy pr2 = g2.make_enemy(Kind::Prism, 2, {p.x + 200, p.y}, {0, 0});
    pr2.timer = 0.01;
    g2.add_enemy(pr2);
    for (int i = 0; i < 70; ++i) g2.step(Input{});
    CHECK(g2.lives() == kStartLives - 1);
}

TEST(linked_pair_geometry)
{
    Game g(1440, 900, Mode::Linked, 10);
    g.clear_enemies();
    CHECK(g.ship_count() == 2);
    CHECK_NEAR(torus_distance(g.ship(0).pos, g.ship(1).pos, 1440, 900), kTetherLength, 1e-6);
    Input in;
    in.turn = 1;
    in.thrust = true;
    for (int i = 0; i < 200; ++i) g.step(in);
    CHECK_NEAR(torus_distance(g.ship(0).pos, g.ship(1).pos, 1440, 900), kTetherLength, 1e-6);
    // Ships face away from each other.
    CHECK_NEAR(std::cos(g.ship(0).angle - g.ship(1).angle), -1.0, 1e-9);
    Input fire;
    fire.fire = true;
    g.step(fire);
    int own0 = 0, own1 = 0;
    for (const auto &b : g.bullets()) (b.owner == 0 ? own0 : own1)++;
    CHECK(own0 == 1 && own1 == 1);
}

TEST(linked_either_ship_hit_loses_pair)
{
    Game g(1440, 900, Mode::Linked, 11);
    g.set_phase(Phase::Playing);
    g.clear_enemies();
    const Vec2 red = g.ship(1).pos;
    g.add_enemy(g.make_enemy(Kind::Cube, 1, red, {0, 0}));
    g.add_enemy(g.make_enemy(Kind::Cube, 3, {100, 100}, {0, 0}));
    g.step(Input{});
    CHECK(g.lives() == kStartLives - 1);
    CHECK(!g.ship(0).alive && !g.ship(1).alive);
}

TEST_MAIN()

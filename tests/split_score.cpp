// SPDX-License-Identifier: GPL-3.0-or-later
// Splitting and scoring rules.
#include "check.hpp"

#include <algorithm>
#include "game.hpp"

using namespace space;

static int count(const Game &g, Kind k, int size = -1)
{
    int n = 0;
    for (const auto &e : g.enemies()) {
        if (e.alive && e.kind == k && (size < 0 || e.size == size)) ++n;
    }
    return n;
}

static Game playing(uint64_t seed)
{
    Game g(1440, 900, seed);
    g.set_phase(Phase::Playing);
    g.clear_enemies();
    return g;
}

TEST(cube_splits_three_sizes)
{
    Game g = playing(1);
    g.add_enemy(g.make_enemy(Kind::Cube, 3, {300, 300}, {50, 0}));
    g.destroy_enemy(0);
    CHECK(count(g, Kind::Cube, 2) == 2);
    CHECK(g.score() == 20);
    // Children are faster than the parent and fly apart.
    const auto &e = g.enemies();
    CHECK(length(e[1].vel) > 50);
    CHECK(dot(e[1].vel, e[2].vel) < length(e[1].vel) * length(e[2].vel));
    g.destroy_enemy(1);
    CHECK(count(g, Kind::Cube, 1) == 2);
    CHECK(count(g, Kind::Cube, 2) == 1);
    CHECK(g.score() == 70);
    // Smallest size does not split.
    const size_t before = g.enemies().size();
    for (size_t i = 0; i < g.enemies().size(); ++i) {
        if (g.enemies()[i].alive && g.enemies()[i].size == 1) {
            g.destroy_enemy(i);
            break;
        }
    }
    CHECK(g.enemies().size() == before);
    CHECK(g.score() == 170);
}

TEST(frame_splits_like_cube)
{
    Game g = playing(2);
    g.add_enemy(g.make_enemy(Kind::Frame, 3, {300, 300}, {50, 0}));
    g.destroy_enemy(0);
    CHECK(count(g, Kind::Frame, 2) == 2);
    CHECK(g.score() == 30);
}

TEST(spiker_shatters_into_three_shards)
{
    Game g = playing(3);
    g.add_enemy(g.make_enemy(Kind::Spiker, 2, {300, 300}, {0, 40}));
    g.destroy_enemy(0);
    CHECK(count(g, Kind::Shard) == 3);
    CHECK(g.score() == 60);
}

TEST(hex_releases_darts_that_hunt)
{
    Game g = playing(4);
    g.add_enemy(g.make_enemy(Kind::Hex, 2, {300, 450}, {0, 0}));
    g.destroy_enemy(0);
    CHECK(count(g, Kind::Dart) == 2);
    CHECK(g.score() == 100);
    double d0 = 0;
    for (const auto &e : g.enemies()) {
        if (e.alive) d0 += torus_distance(e.pos, g.ship().pos, 1440, 900);
    }
    for (int i = 0; i < 60; ++i) g.step(Input{});
    double d1 = 0;
    for (const auto &e : g.enemies()) {
        if (e.alive) d1 += torus_distance(e.pos, g.ship().pos, 1440, 900);
    }
    CHECK(d1 < d0);
}

TEST(gyro_and_prism_do_not_split)
{
    Game g = playing(5);
    g.add_enemy(g.make_enemy(Kind::Gyro, 2, {300, 300}, {100, 0}));
    g.add_enemy(g.make_enemy(Kind::Prism, 2, {600, 300}, {0, 0}));
    g.destroy_enemy(0);
    g.destroy_enemy(1);
    CHECK(g.enemies_left() == 0);
    CHECK(g.score() == 450);
}

TEST(crate_gives_points_and_shield)
{
    Game g = playing(6);
    g.add_enemy(g.make_enemy(Kind::Cube, 3, {100, 100}, {0, 0}));
    Input in;
    in.shield = true;
    for (int i = 0; i < 60; ++i) g.step(in);
    CHECK(g.shield() < 0.6);
    g.add_enemy(g.make_enemy(Kind::Crate, 1, {600, 600}, {0, 0}));
    CHECK(g.enemies_left() == 1);  // the crate is not needed to clear a wave
    g.destroy_enemy(1);
    CHECK(g.score() == 500);
    CHECK_NEAR(g.shield(), 1.0, 1e-9);
}

TEST(points_table_grows_as_targets_shrink)
{
    CHECK(kind_points(Kind::Cube, 1) > kind_points(Kind::Cube, 2));
    CHECK(kind_points(Kind::Cube, 2) > kind_points(Kind::Cube, 3));
    CHECK(kind_points(Kind::Frame, 1) > kind_points(Kind::Frame, 3));
    CHECK(kind_points(Kind::Shard, 1) > kind_points(Kind::Spiker, 2));
    CHECK(kind_points(Kind::Dart, 1) > kind_points(Kind::Hex, 2));
    CHECK(kind_radius(Kind::Cube, 1) < kind_radius(Kind::Cube, 2));
    CHECK(kind_radius(Kind::Cube, 2) < kind_radius(Kind::Cube, 3));
}

TEST(extra_life_schedule)
{
    // Ships at kExtraLifeFirst (30k, 80k, 150k), then every kExtraLifeEvery, up to
    // kMaxLives; past the cap each one pays kLifeAtCapPoints instead (Dec 2026).
    Game g = playing(7);
    CHECK(g.lives() == 3);
    g.add_score(kExtraLifeFirst[0] - 10);
    CHECK(g.lives() == 3);
    g.add_score(10);
    CHECK(g.lives() == 4);
    g.add_score(kExtraLifeFirst[1] - kExtraLifeFirst[0] - 1);
    CHECK(g.lives() == 4);
    g.add_score(1);
    CHECK(g.lives() == 5);
    g.add_score(kExtraLifeFirst[2] - kExtraLifeFirst[1]);
    CHECK(g.lives() == 6);
    CHECK(kMaxLives == 6);
    CHECK(g.score() == kExtraLifeFirst[2]);
    g.set_lives(5);
    g.add_score(kExtraLifeEvery - 1);
    CHECK(g.lives() == 5);
    g.add_score(1);
    CHECK(g.lives() == 6);
    // Ten more thresholds with every slot full: each is paid as points.
    g.add_score(10 * kExtraLifeEvery);
    CHECK(g.lives() == kMaxLives);
    CHECK(std::count(g.events().begin(), g.events().end(), Event::LifeBanked) == 10);
    g.add_score(-50);
    CHECK(g.score() == kExtraLifeFirst[2] + 11 * kExtraLifeEvery + 10 * kLifeAtCapPoints);
    // The counter stops at nine digits.
    g.add_score(kMaxScore);
    CHECK(g.score() == kMaxScore);
}

TEST(game_over_after_last_ship)
{
    Game g = playing(8);
    g.add_enemy(g.make_enemy(Kind::Cube, 3, {100, 100}, {0, 0}));
    for (int life = 0; life < kStartLives; ++life) {
        int guard = 0;
        while (g.phase() != Phase::Playing && guard++ < 1000) g.step(Input{});
        g.set_invulnerable(0);
        g.lose_ship();
    }
    for (int i = 0; i < 200; ++i) g.step(Input{});
    CHECK(g.lives() == 0);
    CHECK(g.phase() == Phase::GameOver);
}

TEST(shot_accounting)
{
    // A shot that lands is a hit; a ram is not (Dec 2026).
    Game g = playing(9);
    const Vec2 c = g.ship().pos;
    g.add_enemy(g.make_enemy(Kind::Cube, 1, c + Vec2{0, -120}, {0, 0}));
    g.add_enemy(g.make_enemy(Kind::Cube, 3, {100, 100}, {0, 0}));  // keeps the wave going
    Input fire;
    fire.fire = true;
    g.step(fire);
    CHECK(g.shots() == 1);
    for (int i = 0; i < 30 && g.hits() == 0; ++i) g.step(Input{});
    CHECK(g.hits() == 1);
    g.clear_enemies();
    g.add_enemy(g.make_enemy(Kind::Cube, 3, {100, 100}, {0, 0}));
    g.add_enemy(g.make_enemy(Kind::Cube, 1, c, {0, 0}));
    g.set_invulnerable(0);
    g.step(Input{});
    CHECK(g.phase() == Phase::Dying);
    CHECK(g.hits() == 1);
}

TEST(explosions_leave_shards_and_rings_that_fade)
{
    Game g = playing(10);
    g.add_enemy(g.make_enemy(Kind::Cube, 3, {300, 300}, {0, 0}));
    g.add_enemy(g.make_enemy(Kind::Cube, 3, {900, 600}, {0, 0}));
    g.destroy_enemy(0);
    CHECK(!g.shards().empty());
    CHECK(g.rings().size() == 1);
    g.lose_ship();
    CHECK(g.rings().size() == 3);
    for (int i = 0; i < 60 * 4; ++i) g.step(Input{});
    CHECK(g.shards().empty());
    CHECK(g.rings().empty());
}

TEST_MAIN()

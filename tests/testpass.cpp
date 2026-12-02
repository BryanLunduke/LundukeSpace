// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Bryan Lunduke
// See COPYING.
//
// Regression tests for the December 2026 test pass (notes LS-01 .. LS-33):
// one case (or a few) per fixed finding, named after it.
#include "app.hpp"
#include "check.hpp"
#include "draw.hpp"

#include <algorithm>
#include <cairo.h>
#include <cmath>

using namespace space;

static bool has_event(const Game &g, Event e) { return std::find(g.events().begin(), g.events().end(), e) != g.events().end(); }

static Game boss_game(int wave, uint64_t seed)
{
    Game g(1440, 900, seed);
    g.start_wave(wave);
    for (int i = 0; i < 400 && g.phase() == Phase::WaveIntro; ++i) g.step(Input{});
    return g;
}

static long index_of(const Game &g, Kind k)
{
    for (size_t i = 0; i < g.enemies().size(); ++i) {
        if (g.enemies()[i].alive && g.enemies()[i].kind == k) return long(i);
    }
    return -1;
}

// LS-01: the killing shot on the core clears every hostile bullet from inside
// update_bullets(); the loop must keep walking the real (unchanged) vector, so
// the player shots after the killing one still move exactly once.
TEST(ls01_core_kill_inside_bullet_loop)
{
    Game g = boss_game(5, 11);
    g.set_invulnerable(100);
    for (long i; (i = index_of(g, Kind::Pod)) >= 0;) g.destroy_enemy(size_t(i));
    g.step(Input{});
    const long ci = index_of(g, Kind::Core);
    CHECK(ci >= 0);
    if (ci < 0) return;
    const Enemy core = g.enemies()[size_t(ci)];
    // Wear the core down to its last hit.
    for (int k = 0; k < 200 && g.enemies()[size_t(ci)].hp > 1; ++k) {
        Bullet b;
        b.pos = core.pos + Vec2{-(core.radius + 12), 0};
        b.vel = {900, 0};
        b.life = 0.5;
        g.add_bullet(b);
        g.step(Input{});
        if (index_of(g, Kind::Core) != ci) break;
    }
    const long cj = index_of(g, Kind::Core);
    CHECK(cj >= 0);
    if (cj < 0) return;
    const Enemy &c = g.enemies()[size_t(cj)];
    // Order in bullets_: hostile, hostile, the killing shot, then two far player shots.
    std::vector<Bullet> keep;
    for (int i = 0; i < 2; ++i) {
        Bullet h;
        h.pos = {40.0 + 30 * i, 40.0};
        h.vel = {0, 50};
        h.life = 2.0;
        h.hostile = true;
        g.add_bullet(h);
    }
    Bullet kill;
    kill.pos = c.pos + Vec2{-(c.radius + 12), 0};
    kill.vel = {900, 0};
    kill.life = 0.5;
    g.add_bullet(kill);
    for (int i = 0; i < 2; ++i) {
        Bullet p;
        p.pos = {g.world_w() - 60.0, 60.0 + 100 * i};
        p.vel = {0, 300.0 + 50 * i};
        p.life = 1.0;
        g.add_bullet(p);
        keep.push_back(p);
    }
    const size_t before = g.bullets().size();
    g.step(Input{});
    CHECK(index_of(g, Kind::Core) < 0);  // the core went
    int hostile = 0, mine = 0;
    for (const auto &b : g.bullets()) (b.hostile ? hostile : mine) += 1;
    CHECK(hostile == 0);
    CHECK(int(before) > mine);
    // The two far shots are there once each and moved by exactly one step.
    for (const auto &p : keep) {
        int found = 0;
        for (const auto &b : g.bullets()) {
            if (!b.hostile && std::fabs(b.pos.x - p.pos.x) < 1e-6 && std::fabs(b.pos.y - (p.pos.y + p.vel.y * kStep)) < 1e-6) ++found;
        }
        CHECK(found == 1);
    }
}

// LS-11: shots that glance off the shielded core are not hits.
TEST(ls11_glances_do_not_count_as_hits)
{
    Game g = boss_game(5, 42);
    g.set_invulnerable(1000);
    Ship &s = g.ship_mut();
    int fired = 0, glances = 0;
    for (int t = 0; t < 60 * 6; ++t) {
        const Enemy *c = g.core();
        if (!c) break;
        s.pos = wrap_point(c->pos + Vec2{-(c->radius + 140), 0}, g.world_w(), g.world_h());
        s.vel = c->vel;
        s.angle = 0;
        Input in;
        in.fire = (t % 2) == 0;
        g.step(in);
        for (Event e : g.events()) {
            fired += e == Event::PlayerShot;
            glances += e == Event::BossShield;
        }
    }
    CHECK(fired >= 8);
    CHECK(glances * 2 > fired);  // most shots glanced off the shield
    g.clear_enemies();
    for (int t = 0; t < 5 && g.phase() == Phase::Playing; ++t) g.step(Input{});
    CHECK(g.phase() == Phase::Rest);
    // Only the shots that hit a pod (or an escort) on the way count.
    CHECK(g.tally().hits <= fired - glances);
    CHECK(g.tally().hits < glances);
}

// LS-11: a kill during the WAVE intro does not pad the wave's hit rate.
TEST(ls11_intro_hits_do_not_count)
{
    Game g(1440, kWorldH, 77);
    g.start_wave(2);
    g.add_enemy(g.make_enemy(Kind::Cube, 1, g.ship().pos + Vec2{0, -90}, {0, 0}));
    for (int t = 0; t < 30 && g.phase() == Phase::WaveIntro; ++t) {
        Input in;
        in.fire = t % 2 == 0;
        g.step(in);
    }
    CHECK(g.hits() >= 1);  // the cube did die
    for (int t = 0; t < 400 && g.phase() == Phase::WaveIntro; ++t) g.step(Input{});
    g.clear_enemies();
    for (int t = 0; t < 5 && g.phase() == Phase::Playing; ++t) g.step(Input{});
    CHECK(g.tally().hits == 0);
    CHECK(g.tally().shots == 0);
}

// LS-12: the score attack clock does not run in the WAVE intro.
TEST(ls12_attack_clock_stops_in_intro)
{
    Game g(1440, kWorldH, 3);
    g.begin(GameMode::ScoreAttack);
    const double a0 = g.attack_left();
    int n = 0;
    while (g.phase() == Phase::WaveIntro && n < 1000) {
        g.step(Input{});
        ++n;
    }
    CHECK(n > 60);
    CHECK_NEAR(g.attack_left(), a0, 1e-9);
    for (int i = 0; i < 60; ++i) g.step(Input{});
    CHECK(g.attack_left() < a0 - 0.9);  // and it runs in play
}

// LS-26: gold crates still come at the ship cap, and pay 1000 there.
TEST(ls26_gold_crate_at_ship_cap)
{
    Game g(1440, kWorldH, 5);
    g.start_wave(12);
    g.set_lives(kMaxLives);
    int gold = 0;
    for (int i = 0; i < 2000; ++i) {
        g.clear_enemies();
        g.spawn_crate();
        for (auto &e : g.enemies()) gold += e.kind == Kind::Crate && e.size >= 2;
    }
    CHECK(gold > 50);
    g.clear_enemies();
    for (int i = 0; i < 4000; ++i) {
        g.clear_enemies();
        g.spawn_crate();
        if (g.enemies().back().size >= 2) break;
    }
    const long s0 = g.score();
    g.destroy_enemy(g.enemies().size() - 1);
    CHECK(g.lives() == kMaxLives);
    CHECK(g.score() - s0 == kind_points(Kind::Crate, 2) + 1000);
}

// LS-27: the first wave of a new game reports WaveStart like every other wave.
TEST(ls27_wave_start_on_first_tick)
{
    App app("", 1.6);
    app.start_game();
    app.tick(Pad{});
    bool ws = false;
    for (Event e : app.events()) ws |= e == Event::WaveStart;
    CHECK(ws);
    Game g(1440, kWorldH, 1);
    g.step(Input{});
    CHECK(has_event(g, Event::WaveStart));
    g.step(Input{});
    CHECK(!has_event(g, Event::WaveStart));  // once
}

// LS-28: resize carries gates, rings, split flashes and the punch focus along.
TEST(ls28_resize_moves_effects)
{
    Game g(2000, kWorldH, 9);
    g.start_wave(9);
    for (int i = 0; i < 60 * 10 && g.gates().empty(); ++i) g.step(Input{});
    CHECK(!g.gates().empty());
    g.punch({1800, 450}, 0.2);
    const long ci = index_of(g, Kind::Cube) >= 0 ? index_of(g, Kind::Cube) : index_of(g, Kind::Frame);
    if (ci >= 0) g.destroy_enemy(size_t(ci));
    const Vec2 pf = g.punch_focus();
    std::vector<double> gx, rx, fx;
    for (auto &x : g.gates()) gx.push_back(x.pos.x);
    for (auto &x : g.rings()) rx.push_back(x.pos.x);
    for (auto &x : g.split_flashes()) fx.push_back(x.pos.x);
    g.resize(1000, kWorldH);
    for (size_t i = 0; i < gx.size(); ++i) CHECK_NEAR(g.gates()[i].pos.x, gx[i] * 0.5, 1e-6);
    for (size_t i = 0; i < rx.size(); ++i) CHECK_NEAR(g.rings()[i].pos.x, rx[i] * 0.5, 1e-6);
    for (size_t i = 0; i < fx.size(); ++i) CHECK_NEAR(g.split_flashes()[i].pos.x, fx[i] * 0.5, 1e-6);
    CHECK_NEAR(g.punch_focus().x, pf.x * 0.5, 1e-6);
    CHECK(!rx.empty());
}

TEST_MAIN()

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

TEST_MAIN()

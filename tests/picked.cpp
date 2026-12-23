// SPDX-License-Identifier: GPL-3.0-or-later
// Five picked ideas: run debrief stats, gravity-well waves, micro hit-stop,
// tethered twins, and the apex mothership past sector 6.
#include "app.hpp"
#include "check.hpp"
#include "draw.hpp"
#include "game.hpp"
#include "models.hpp"

#include <algorithm>
#include <cairo.h>
#include <cmath>

using namespace space;

static Game playing_wave(int wave, uint64_t seed = 21)
{
    Game g(1440, 900, seed);
    g.start_wave(wave);
    for (int i = 0; i < 200 && g.phase() == Phase::WaveIntro; ++i) g.step(Input{});
    g.set_invulnerable(1e6);
    return g;
}

static int count_kind(const Game &g, Kind k)
{
    int n = 0;
    for (const auto &e : g.enemies()) n += e.alive && e.kind == k;
    return n;
}

static void shoot_at(Game &g, size_t i)
{
    const Enemy &e = g.enemies()[i];
    Bullet b;
    b.pos = e.pos + Vec2{-(e.radius + 12), 0};
    b.vel = {900, 0};
    b.life = 0.5;
    g.add_bullet(b);
    g.step(Input{});
}

TEST(debrief_stats_are_tracked_for_the_card)
{
    Game g(1440, 900, 4);
    CHECK(g.best_chain() == 0);
    CHECK(g.graze_total() == 0);
    CHECK(g.play_time() >= 0.0);
    g.add_score(1200);
    CHECK(accuracy_percent(10, 6) == 60);
    CHECK(accuracy_percent(0, 0) == 0);
}

TEST(game_over_still_reaches_initials)
{
    App app("", 1.6);
    app.start_game();
    Game *g = app.game_mut();
    for (int i = 0; i < 130; ++i) app.tick(Pad{});
    g->add_score(2500);
    for (int life = 0; life < kStartLives; ++life) {
        int guard = 0;
        while (g->phase() != Phase::Playing && guard++ < 1000) app.tick(Pad{});
        g->set_invulnerable(0);
        g->lose_ship();
    }
    int guard = 0;
    while (app.screen() == Screen::Play && guard++ < 1000) app.tick(Pad{});
    CHECK(app.screen() == Screen::GameOver);
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1280, 800);
    cairo_t *cr = cairo_create(s);
    DrawOptions o;
    o.time = 1.0;
    draw_app(cr, 1280, 800, app, o);
    CHECK(cairo_status(cr) == CAIRO_STATUS_SUCCESS);
    cairo_destroy(cr);
    cairo_surface_destroy(s);
    for (int i = 0; i < 200; ++i) app.tick(Pad{});
    CHECK(app.screen() == Screen::Entry);
}

TEST(gravity_well_only_on_some_late_waves)
{
    CHECK(!wave_plan(1).well);
    CHECK(!wave_plan(8).well);
    CHECK(!wave_plan(12).well);
    CHECK(wave_plan(13).well);   // sector 3, wave 3
    CHECK(wave_plan(18).well);
    CHECK(!wave_plan(15).well);  // boss wave
    Game g = playing_wave(13);
    CHECK(g.well_active());
    CHECK(torus_distance(g.well_pos(), g.ship().pos, g.world_w(), g.world_h()) > 200);
    const Vec2 a = g.well_accel(g.well_pos() + Vec2{160, 0});
    CHECK(length(a) <= kWellMaxAccel + 1e-6);
    CHECK(a.x < 0);  // pull back toward the well
    const Vec2 core = g.well_accel(g.well_pos());
    CHECK(length(core) > 1.0);  // the centre itself pushes out
    CHECK(length(core) <= kWellMaxAccel + 1e-6);
}

TEST(idle_ship_does_not_park_at_the_well_centre)
{
    Game g = playing_wave(13, 21);
    g.clear_enemies();
    g.add_enemy(g.make_enemy(Kind::Cube, 3, {80, 80}, {0, 0}));
    g.ship_mut().pos = g.well_pos();
    g.ship_mut().vel = {0, 0};
    for (int i = 0; i < 180; ++i) g.step(Input{});
    const double dist = torus_distance(g.ship().pos, g.well_pos(), g.world_w(), g.world_h());
    CHECK(dist > 40.0);  // pushed off the centre instead of settling there
    CHECK(length(g.well_accel(g.well_pos() + Vec2{160, 0})) <= kWellMaxAccel + 1e-6);
}

TEST(gravity_well_bends_a_shot_and_stays_escapable)
{
    Game g = playing_wave(13, 9);
    g.clear_enemies();
    g.add_enemy(g.make_enemy(Kind::Cube, 3, {80, 80}, {0, 0}));  // keep the wave open
    const Vec2 well = g.well_pos();
    Bullet b;
    b.pos = well + Vec2{-180, 40};
    b.vel = {660, 0};
    b.life = 0.9;
    g.add_bullet(b);
    const double vy0 = g.bullets().back().vel.y;
    for (int i = 0; i < 8; ++i) g.step(Input{});
    CHECK(!g.bullets().empty());
    CHECK(std::fabs(g.bullets().back().vel.y - vy0) > 1.0);

    Game ship = playing_wave(13, 11);
    ship.ship_mut().pos = ship.well_pos() + Vec2{120, 0};
    ship.ship_mut().vel = {0, 0};
    Input thrust;
    thrust.thrust = true;
    ship.ship_mut().angle = 0;  // thrust away from the well (well is to the left)
    for (int i = 0; i < 45; ++i) ship.step(thrust);
    CHECK(ship.ship().pos.x > ship.well_pos().x + 120);  // thrust still beats the well
}

TEST(hit_stop_is_draw_only_and_short)
{
    Game g = playing_wave(3, 5);
    g.clear_enemies();
    Enemy big = g.make_enemy(Kind::Cube, 3, {400, 300}, {0, 0});
    g.add_enemy(big);
    g.add_enemy(g.make_enemy(Kind::Cube, 1, {900, 200}, {0, 0}));
    const double t0 = g.play_time();
    const double angle0 = g.ship().angle;
    g.destroy_enemy(0);
    CHECK(g.hit_hold() == kHitHoldSteps);
    Input turn;
    turn.turn = 1.0;
    g.step(turn);
    CHECK(g.play_time() > t0);          // simulation clock still runs
    CHECK(g.ship().angle != angle0);    // input still turns the ship
    CHECK(g.hit_hold() > 0);
    g.step(Input{});
    g.step(Input{});
    CHECK(g.hit_hold() == 0);

    Game small = playing_wave(3, 6);
    small.clear_enemies();
    small.add_enemy(small.make_enemy(Kind::Cube, 1, {400, 300}, {0, 0}));
    small.destroy_enemy(0);
    CHECK(small.hit_hold() == 0);

    Game pod = playing_wave(5, 7);
    long pi = -1;
    for (size_t i = 0; i < pod.enemies().size(); ++i) {
        if (pod.enemies()[i].alive && pod.enemies()[i].kind == Kind::Pod) pi = long(i);
    }
    CHECK(pi >= 0);
    pod.destroy_enemy(size_t(pi));
    CHECK(pod.hit_hold() == kHitHoldSteps);
}

TEST(tethered_twins_spin_faster_when_one_is_shot)
{
    CHECK(wave_plan(12).twins == 1);
    CHECK(wave_plan(1).twins == 0);
    CHECK(wave_plan(11).twins == 0);
    Game g = playing_wave(12, 13);
    CHECK(count_kind(g, Kind::Tether) == 2);
    for (int n = 0; n < 80; ++n) {
        bool extra = false;
        for (size_t i = 0; i < g.enemies().size(); ++i) {
            if (g.enemies()[i].alive && g.enemies()[i].kind != Kind::Tether) {
                g.destroy_enemy(i);
                extra = true;
                break;
            }
        }
        if (!extra) break;
    }
    g.step(Input{});
    CHECK(count_kind(g, Kind::Tether) == 2);
    size_t a = g.enemies().size(), b = g.enemies().size();
    for (size_t i = 0; i < g.enemies().size(); ++i) {
        if (!g.enemies()[i].alive || g.enemies()[i].kind != Kind::Tether) continue;
        if (a == g.enemies().size()) a = i;
        else b = i;
    }
    CHECK(a < g.enemies().size() && b < g.enemies().size());
    CHECK(g.enemies()[a].pair == g.enemies()[b].pair && g.enemies()[a].pair != 0);
    CHECK(g.enemies()[a].hp == kTetherHp);
    const double spin0 = g.enemies()[b].orbit_w;
    shoot_at(g, a);
    for (int i = 0; i < 8; ++i) {
        bool hurt_now = false;
        for (const auto &e : g.enemies()) hurt_now = hurt_now || (e.alive && e.kind == Kind::Tether && e.hp < kTetherHp);
        if (hurt_now) break;
        g.step(Input{});
    }
    CHECK(count_kind(g, Kind::Tether) == 2);  // first shot does not kill
    double spin1 = 0;
    int hurt = 0;
    for (const auto &e : g.enemies()) {
        if (e.alive && e.kind == Kind::Tether) {
            spin1 = std::max(spin1, e.orbit_w);
            hurt += e.hp < kTetherHp;
        }
    }
    CHECK(hurt == 1);
    CHECK(spin1 > spin0);
    CHECK(enemy_model(Kind::Tether).edges.size() >= 4);
    CHECK(kind_radius(Kind::Tether, 1) > 10);
}

TEST(apex_mothership_past_sector_six)
{
    CHECK(!apex_boss(6));
    CHECK(apex_boss(7));
    CHECK(boss_name(6) != "THE APEX");
    CHECK(boss_name(7) == "THE APEX");
    CHECK(boss_trait(7) != BossTrait::Plain);
    CHECK(boss_trait_b(7) != BossTrait::Plain);
    CHECK(boss_trait(7) != boss_trait_b(7));
    Game g = playing_wave(35, 17);  // sector 7 boss
    CHECK(g.boss_active());
    CHECK(g.has_trait(BossTrait::Reverse));
    CHECK(g.has_trait(BossTrait::Seekers));
    bool saw_a = false, saw_b = false;
    for (int i = 0; i < 60 * 20; ++i) {
        g.step(Input{});
        saw_a = saw_a || g.trait_charge() > 0.0;
        saw_b = saw_b || g.trait_charge_b() > 0.0;
        if (saw_a && saw_b) break;
    }
    CHECK(saw_a);
    CHECK(saw_b);
}

TEST(early_bosses_keep_a_single_signature)
{
    CHECK(boss_trait_b(1) == BossTrait::Plain);
    CHECK(boss_trait_b(6) == BossTrait::Plain);
    CHECK(boss_trait(2) == BossTrait::Reverse);
    CHECK(boss_name(1) == "CARRIER ARGUS");
}

TEST_MAIN()

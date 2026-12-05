// SPDX-License-Identifier: GPL-3.0-or-later
// Stage B: the mothership boss at each sector's end, the camera punch-in,
// slow motion on the last blow, attack telegraphs, warp-in reinforcements
// and the last-ship red alert.
#include "app.hpp"
#include "check.hpp"
#include "draw.hpp"

#include <algorithm>
#include <cairo.h>
#include <cmath>

using namespace space;
static constexpr double kPi = 3.14159265358979323846;

static bool has_event(const Game &g, Event e) { return std::find(g.events().begin(), g.events().end(), e) != g.events().end(); }

static int count_kind(const Game &g, Kind k)
{
    int n = 0;
    for (const auto &e : g.enemies()) n += e.alive && e.kind == k;
    return n;
}

static Game boss_game(int wave, uint64_t seed)
{
    Game g(1440, 900, seed);
    g.start_wave(wave);
    for (int i = 0; i < 200 && g.phase() == Phase::WaveIntro; ++i) g.step(Input{});
    return g;
}

static long index_of(const Game &g, Kind k)
{
    for (size_t i = 0; i < g.enemies().size(); ++i) {
        if (g.enemies()[i].alive && g.enemies()[i].kind == k) return long(i);
    }
    return -1;
}

// Shoot one bullet straight at enemy i from just outside it.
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

TEST(boss_waves_are_sector_ends)
{
    CHECK(boss_wave(5) && boss_wave(10) && boss_wave(15));
    CHECK(!boss_wave(4) && !boss_wave(6) && !boss_wave(1));
    CHECK(boss_pods(1) == 3 && boss_pods(2) == 5 && boss_pods(3) == 6);
    CHECK(boss_pods(20) == 8);
    CHECK(core_hp(2) > core_hp(1));
    CHECK(pod_hp(1) >= 3);
    CHECK(pod_peel(0) == Kind::Frame && pod_peel(1) == Kind::Hex && pod_peel(2) == Kind::Spiker);
    CHECK(pod_fires(0) && pod_fires(1) && !pod_fires(2));
    CHECK(boss_name(1) != boss_name(2));
}

TEST(boss_spawns_with_pods_and_light_escort)
{
    Game g = boss_game(5, 21);
    CHECK(g.phase() == Phase::Playing);
    CHECK(count_kind(g, Kind::Core) == 1);
    CHECK(count_kind(g, Kind::Pod) == boss_pods(1));
    CHECK(count_kind(g, Kind::Cube) == 2);
    CHECK(g.boss_active());
    CHECK(g.core()->hp == core_hp(1));
    CHECK(g.reserve() == 0);  // no warp-ins on a boss wave
    // Well clear of the ship, and fully inside the screen when it arrives.
    const Enemy &c = *g.core();
    CHECK(torus_distance(c.pos, g.ship().pos, g.world_w(), g.world_h()) > 250);
    CHECK(c.pos.x - kPodOrbit - kPodRadius > 0 && c.pos.x + kPodOrbit + kPodRadius < g.world_w());
    // The whole mothership spans about a third of the screen height at most.
    CHECK(2 * (kPodOrbit + kPodRadius) < g.world_h() * 0.34);
}

TEST(pods_ride_the_core_and_wrap_with_it)
{
    Game g = boss_game(5, 22);
    for (int i = 0; i < 600; ++i) {
        g.step(Input{});
        const Enemy *c = g.core();
        if (!c) break;
        for (const auto &e : g.enemies()) {
            if (e.alive && e.kind == Kind::Pod) {
                const double d = torus_distance(e.pos, c->pos, g.world_w(), g.world_h());
                if (std::fabs(d - kPodOrbit) > 1e-6) CHECK(false);
            }
        }
    }
    CHECK(g.boss_active() || g.phase() != Phase::Playing);
}

TEST(core_is_shielded_until_the_pods_fall)
{
    Game g = boss_game(5, 23);
    g.set_invulnerable(1000);
    const long ci = index_of(g, Kind::Core);
    CHECK(ci >= 0);
    const int hp0 = g.core()->hp;
    shoot_at(g, size_t(ci));
    CHECK(has_event(g, Event::BossShield));
    CHECK(g.core()->hp == hp0);
    // Each pod takes several hits, then peels off into a known enemy.
    const int frames0 = count_kind(g, Kind::Frame) + count_kind(g, Kind::Hex) + count_kind(g, Kind::Spiker);
    long pi = index_of(g, Kind::Pod);
    const int slot = g.enemies()[size_t(pi)].slot;
    int hits = 0;
    while (g.enemies()[size_t(pi)].alive && g.enemies()[size_t(pi)].kind == Kind::Pod && hits < 20) {
        shoot_at(g, size_t(pi));
        ++hits;
        pi = -1;
        for (size_t i = 0; i < g.enemies().size(); ++i) {
            if (g.enemies()[i].kind == Kind::Pod && g.enemies()[i].slot == slot) pi = long(i);
        }
        if (pi < 0) break;
    }
    CHECK(hits == pod_hp(1));
    CHECK(count_kind(g, Kind::Pod) == boss_pods(1) - 1);
    CHECK(count_kind(g, Kind::Frame) + count_kind(g, Kind::Hex) + count_kind(g, Kind::Spiker) == frames0 + 1);
    // Take the rest of the pods: the shield is down and shots now hurt the core.
    while (index_of(g, Kind::Pod) >= 0) g.destroy_enemy(size_t(index_of(g, Kind::Pod)));
    CHECK(g.pods_left() == 0);
    shoot_at(g, size_t(index_of(g, Kind::Core)));
    CHECK(!has_event(g, Event::BossShield));
    CHECK(g.core()->hp == hp0 - 1);
    CHECK(g.core()->flash > 0);
}

TEST(boss_down_pays_out_and_needs_the_core)
{
    Game g = boss_game(10, 24);
    g.set_invulnerable(1000);
    while (index_of(g, Kind::Pod) >= 0) g.destroy_enemy(size_t(index_of(g, Kind::Pod)));
    g.step(Input{});
    CHECK(g.phase() == Phase::Playing);  // the core still stands
    // Clear the escort and peeled pieces, leaving only the core.
    for (size_t i = 0; i < g.enemies().size(); ++i) {
        if (g.enemies()[i].alive && g.enemies()[i].kind != Kind::Core) g.destroy_enemy(i);
    }
    for (int k = 0; k < 4; ++k) {
        for (size_t i = 0; i < g.enemies().size(); ++i) {
            if (g.enemies()[i].alive && g.enemies()[i].kind != Kind::Core) g.destroy_enemy(i);
        }
    }
    g.step(Input{});
    CHECK(g.phase() == Phase::Playing);
    const long before = g.score();
    g.destroy_enemy(size_t(index_of(g, Kind::Core)));
    CHECK(has_event(g, Event::BossDown));
    // Sector 2: the core's points grow with the sector, plus the mothership bonus.
    CHECK(g.score() - before == long(std::lround(kind_points(Kind::Core, 1) * (1.0 + kSectorPointsStep))) + kind_points(Kind::Core, 1));
    for (const auto &b : g.bullets()) CHECK(!b.hostile);
    g.step(Input{});
    CHECK(g.phase() == Phase::Rest);
    CHECK(g.tally().sector_bonus == sector_bonus(2));
}

TEST(touching_the_mothership_costs_a_ship_and_shield_bounces)
{
    Game g = boss_game(5, 25);
    const Enemy c = *g.core();
    g.ship_mut().pos = c.pos + Vec2{c.radius * 0.5, 0};
    g.ship_mut().vel = {-100, 0};
    const int lives = g.lives();
    g.step(Input{});
    CHECK(g.lives() == lives - 1);
    CHECK(g.boss_active());  // the core does not die from a ram
    Game h = boss_game(5, 26);
    const Enemy c2 = *h.core();
    // Come in between two pods, straight at the core.
    const Vec2 dir = from_angle(c2.rz + kPi / boss_pods(1));
    h.ship_mut().pos = c2.pos + dir * (c2.radius + 2);
    h.ship_mut().vel = dir * -200.0;
    Input sh;
    sh.shield = true;
    h.step(sh);
    CHECK(h.lives() == kStartLives);
    CHECK(has_event(h, Event::ShieldBump));
    CHECK(dot(h.ship().vel, dir) > 0);  // bounced away
}

TEST(core_and_prism_telegraph_before_firing)
{
    Game g = boss_game(5, 27);
    g.set_invulnerable(1000);
    // Watch the core: charge rises to ~1 then the spread fires along the locked aim.
    double peak = 0;
    bool charged_before_shot = false, charge_event = false;
    for (int i = 0; i < 60 * 8; ++i) {
        const size_t hostile0 = size_t(std::count_if(g.bullets().begin(), g.bullets().end(), [](const Bullet &b) { return b.hostile; }));
        const double c = g.core() ? attack_charge(*g.core()) : 0.0;
        g.step(Input{});
        charge_event = charge_event || has_event(g, Event::Charge);
        const size_t hostile1 = size_t(std::count_if(g.bullets().begin(), g.bullets().end(), [](const Bullet &b) { return b.hostile; }));
        peak = std::max(peak, c);
        if (hostile1 >= hostile0 + 3 && g.core() && std::count_if(g.events().begin(), g.events().end(), [](Event e) { return e == Event::EnemyShot; })) {
            if (c > 0.9) charged_before_shot = true;
            break;
        }
    }
    CHECK(charge_event);
    CHECK(peak > 0.9);
    CHECK(charged_before_shot);

    // A Prism locks its aim when the telegraph starts and fires where it showed.
    Game p(1440, 900, 28);
    p.set_phase(Phase::Playing);
    p.clear_enemies();
    Enemy pr = p.make_enemy(Kind::Prism, 2, {p.ship().pos.x + 300, p.ship().pos.y}, {0, 0});
    pr.timer = kTelegraph + 0.05;
    p.add_enemy(pr);
    CHECK(attack_charge(p.enemies()[0]) == 0.0);
    for (int i = 0; i < 6; ++i) p.step(Input{});
    CHECK(attack_charge(p.enemies()[0]) > 0.0);
    CHECK(!std::isnan(p.enemies()[0].aim));
    CHECK(std::fabs(std::remainder(p.enemies()[0].aim - kPi, 2 * kPi)) < 0.05);  // pointing left, at the ship
    int shots = 0;
    for (int i = 0; i < 60 && shots == 0; ++i) {
        p.step(Input{});
        for (const auto &b : p.bullets()) shots += b.hostile;
    }
    CHECK(shots == 1);
    for (const auto &b : p.bullets()) {
        if (b.hostile) CHECK(b.vel.x < 0 && std::fabs(std::atan2(b.vel.y, b.vel.x)) > kPi - 0.2);
    }
    CHECK(std::isnan(p.enemies()[0].aim));  // re-locks next time
}

TEST(reinforcements_warp_in_through_gates)
{
    CHECK(held_back(3) == 0);
    CHECK(held_back(5) == 0);  // boss wave
    CHECK(held_back(4) >= 1);
    CHECK(held_back(9) == wave_plan(9).total() / 4);
    Game g(1440, 900, 29);
    g.start_wave(9);
    for (int i = 0; i < 200 && g.phase() == Phase::WaveIntro; ++i) g.step(Input{});
    const int total = wave_plan(9).total();
    CHECK(g.reserve() == held_back(9));
    CHECK(g.enemies_left() == total);  // held and gated enemies still count
    g.set_invulnerable(1000);
    bool warp_event = false;
    int seen_gates = 0;
    for (int i = 0; i < 60 * 40 && g.reserve() + int(g.gates().size()) > 0; ++i) {
        g.step(Input{});
        warp_event = warp_event || has_event(g, Event::WarpIn);
        if (!g.gates().empty()) {
            ++seen_gates;
            for (const auto &gt : g.gates()) CHECK(torus_distance(gt.pos, g.ship().pos, g.world_w(), g.world_h()) > 150);
        }
    }
    CHECK(warp_event);
    CHECK(seen_gates > int(kGateTime * 60) - 2);
    CHECK(g.reserve() == 0 && g.gates().empty());
    // Clearing the field early calls the rest in at once, so a wave never stalls.
    Game h(1440, 900, 30);
    h.start_wave(8);
    for (int i = 0; i < 200 && h.phase() == Phase::WaveIntro; ++i) h.step(Input{});
    for (size_t i = 0; i < h.enemies().size(); ++i) h.destroy_enemy(i);
    int n = 0;
    while (h.phase() == Phase::Playing && n < 60 * 20) {
        h.step(Input{});
        for (size_t i = 0; i < h.enemies().size(); ++i) {
            if (h.enemies()[i].alive && kind_counts_for_wave(h.enemies()[i].kind)) h.destroy_enemy(i);
        }
        ++n;
    }
    CHECK(h.phase() == Phase::Rest);
    CHECK(n < 60 * 12);
}

TEST(punch_in_on_big_kills)
{
    Game g(1440, 900, 31);
    g.set_phase(Phase::Playing);
    g.clear_enemies();
    CHECK(g.punch_zoom() == 0.0);
    g.add_enemy(g.make_enemy(Kind::Cube, 1, {300, 300}, {0, 0}));
    g.destroy_enemy(0);
    g.step(Input{});
    CHECK(g.punch_zoom() == 0.0);  // small kills do not punch
    g.add_enemy(g.make_enemy(Kind::Cube, 3, {500, 300}, {0, 0}));
    g.destroy_enemy(g.enemies().size() - 1);
    double peak = 0;
    for (int i = 0; i < 70; ++i) {
        g.step(Input{});
        peak = std::max(peak, g.punch_zoom());
    }
    CHECK(peak > 0.03 && peak < 0.06);
    CHECK(g.punch_focus().x == 500);
    CHECK(g.punch_zoom() == 0.0);  // gone within a second
}

TEST(slow_motion_on_the_last_blow_only_when_cinematic)
{
    for (bool cine : {true, false}) {
        Game g = boss_game(5, 32);
        g.set_cinematic(cine);
        g.set_invulnerable(1000);
        while (index_of(g, Kind::Pod) >= 0) g.destroy_enemy(size_t(index_of(g, Kind::Pod)));
        g.destroy_enemy(size_t(index_of(g, Kind::Core)));
        g.step(Input{});
        CHECK(g.slow_motion() == cine);
        CHECK_NEAR(g.time_scale(), cine ? kSlowFactor : 1.0, 1e-9);
        int n = 0;
        while (g.slow_motion() && n < 200) {
            g.step(Input{});
            ++n;
        }
        if (cine) CHECK(std::abs(n * kStep - kSlowTime) < 3 * kStep);
        g.step(Input{});
        CHECK_NEAR(g.time_scale(), 1.0, 1e-9);
    }
    // Losing the last ship slows the wreck down too.
    Game d(1440, 900, 33);
    d.set_cinematic(true);
    d.set_phase(Phase::Playing);
    d.set_lives(1);
    d.lose_ship();
    d.step(Input{});
    CHECK(d.slow_motion());
    CHECK(d.punch_zoom() > 0.0);
}

TEST(red_alert_on_the_last_ship)
{
    Game g(1440, 900, 34);
    g.set_phase(Phase::Playing);
    g.clear_enemies();
    g.add_enemy(g.make_enemy(Kind::Cube, 3, {100, 100}, {0, 0}));
    g.step(Input{});
    CHECK(!g.red_alert());
    g.set_lives(1);
    g.step(Input{});
    CHECK(g.red_alert());
    CHECK(has_event(g, Event::RedAlert));
    g.step(Input{});
    CHECK(!has_event(g, Event::RedAlert));  // announced once
    g.set_lives(2);
    g.step(Input{});
    CHECK(!g.red_alert());
}

static double lit(cairo_surface_t *s, double *red_bias = nullptr)
{
    const int w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s), st = cairo_image_surface_get_stride(s);
    const unsigned char *d = cairo_image_surface_get_data(s);
    double n = 0, r = 0, b = 0;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const unsigned char *p = d + y * st + x * 4;
            n += (p[0] + p[1] + p[2]) > 60;
            r += p[2];
            b += p[0];
        }
    }
    if (red_bias) *red_bias = r / std::max(1.0, b);
    return n;
}

static cairo_surface_t *paint(const App &app, int w, int h, double t)
{
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    cairo_t *cr = cairo_create(s);
    DrawOptions o;
    o.time = t;
    o.frame = int(t * 60);
    draw_app(cr, w, h, app, o);
    cairo_destroy(cr);
    cairo_surface_flush(s);
    return s;
}

TEST(boss_fight_and_alert_draw_in_every_display_mode)
{
    for (DisplayMode m : {DisplayMode::Vector, DisplayMode::CrtColor, DisplayMode::CrtBw}) {
        App app("", 16.0 / 10.0);
        app.set_display(m);
        app.start_game();
        Game *g = app.game_mut();
        g->start_wave(5);
        for (int i = 0; i < 200; ++i) app.tick(Pad{});
        CHECK(g->boss_active());
        cairo_surface_t *s = paint(app, 640, 400, 3.0);
        CHECK(lit(s) > 1500);
        cairo_surface_destroy(s);
    }
    // Red alert warms the picture.
    double bias[2];
    for (int i = 0; i < 2; ++i) {
        App app("", 16.0 / 10.0);
        app.set_motion_fx(false);  // steady tint, no pulse
        app.start_game();
        Game *g = app.game_mut();
        g->start_wave(2);
        g->set_phase(Phase::Playing);
        g->clear_enemies();
        for (int k = 0; k < 6; ++k) g->add_enemy(g->make_enemy(Kind::Cube, 3, {200.0 + k * 200, 450}, {0, 0}));
        if (i == 1) g->set_lives(1);
        cairo_surface_t *s = paint(app, 640, 400, 1.0);
        lit(s, &bias[i]);
        cairo_surface_destroy(s);
    }
    CHECK(bias[1] > bias[0] * 1.08);
}

TEST(punch_in_moves_the_picture_but_not_the_hud)
{
    // Same frame with and without motion effects: the punch only applies with them on.
    cairo_surface_t *s[2];
    for (int i = 0; i < 2; ++i) {
        App app("", 16.0 / 10.0);
        app.set_motion_fx(i == 0);
        app.start_game();
        Game *g = app.game_mut();
        g->set_phase(Phase::Playing);
        g->clear_enemies();
        g->add_enemy(g->make_enemy(Kind::Cube, 2, {300, 300}, {0, 0}));
        g->add_enemy(g->make_enemy(Kind::Cube, 3, {1000, 600}, {0, 0}));
        g->destroy_enemy(1);
        for (int k = 0; k < 6; ++k) g->step(Input{});
        s[i] = paint(app, 640, 400, 1.0);
    }
    const int st = cairo_image_surface_get_stride(s[0]);
    const unsigned char *a = cairo_image_surface_get_data(s[0]), *b = cairo_image_surface_get_data(s[1]);
    long hud_diff = 0, field_diff = 0;
    for (int y = 0; y < 400; ++y) {
        for (int x = 0; x < 640 * 4; ++x) {
            const int d = std::abs(int(a[y * st + x]) - int(b[y * st + x]));
            if (y < 40 && x > 280 * 4 && x < 360 * 4) hud_diff += d;  // the score
            else if (y > 80) field_diff += d;
        }
    }
    CHECK(field_diff > 20000);
    CHECK(hud_diff < 2000);
    cairo_surface_destroy(s[0]);
    cairo_surface_destroy(s[1]);
}

TEST_MAIN()

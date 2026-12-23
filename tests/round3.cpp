// SPDX-License-Identifier: GPL-3.0-or-later
// Round 3: the early-boss balance (B1), the demo's shield (B2), point-to-steer
// (C1), the threat HUD and new looks (L1-L8) and each mothership's signature
// move (A2): every move is signalled for at least kTraitTelegraph seconds.
#include "app.hpp"
#include "check.hpp"
#include "draw.hpp"
#include "input.hpp"

#include <algorithm>
#include <cairo.h>
#include <cmath>
#include <filesystem>

using namespace space;
static constexpr double kPi = 3.14159265358979323846;

static int count_kind(const Game &g, Kind k)
{
    int n = 0;
    for (const auto &e : g.enemies()) n += e.alive && e.kind == k;
    return n;
}

static Game boss_game(int sector, uint64_t seed)
{
    Game g(1440, 900, seed);
    g.start_wave(sector * 5);
    for (int i = 0; i < 200 && g.phase() == Phase::WaveIntro; ++i) g.step(Input{});
    g.set_invulnerable(1e6);
    return g;
}

static void kill_pods(Game &g)
{
    for (size_t i = 0; i < g.enemies().size(); ++i) {
        if (g.enemies()[i].alive && g.enemies()[i].kind == Kind::Pod) g.destroy_enemy(i);
    }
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

TEST(b1_first_mothership_is_lighter)
{
    CHECK(boss_pods(1) == 3);
    CHECK(boss_pods(2) == 5);  // unchanged from sector 2 on
    Game g = boss_game(1, 3);
    CHECK(count_kind(g, Kind::Pod) == 3);
    CHECK_NEAR(kEarlyPrismShot, 0.8, 1e-12);
}

TEST(b2_demo_raises_its_shield_for_a_shot_about_to_land)
{
    Game g(1440, 900, 9);
    g.start_wave(1);
    for (int i = 0; i < 200 && g.phase() == Phase::WaveIntro; ++i) g.step(Input{});
    g.set_shield(1.0);
    Bullet b;
    b.hostile = true;
    b.owner = 1;
    b.pos = g.ship().pos + Vec2{140, 0};
    b.vel = {-600, 0};  // 0.2 s out
    b.life = 2.0;
    g.add_bullet(b);
    CHECK(autopilot(g, 1.0).shield);
    g.set_shield(0.05);  // nothing left to raise
    CHECK(!autopilot(g, 1.0).shield);
}

TEST(c1_point_steer_turns_at_the_same_top_rate)
{
    // Rotate at full lock against point-to-steer at a heading behind the ship.
    Game a(1440, 900, 5), b(1440, 900, 5);
    for (Game *g : {&a, &b}) {
        g->start_wave(1);
        for (int i = 0; i < 200 && g->phase() == Phase::WaveIntro; ++i) g->step(Input{});
    }
    const double a0 = a.ship().angle;
    Input rot;
    rot.turn = 1.0;
    Input pt;
    pt.steer = a0 + 3.0;
    a.step(rot);
    b.step(pt);
    const double da = std::fabs(std::remainder(a.ship().angle - a0, 2 * kPi));
    const double db = std::fabs(std::remainder(b.ship().angle - a0, 2 * kPi));
    CHECK(da > 0.0);
    CHECK_NEAR(da, db, 1e-9);  // same top speed
    // And it settles on the heading without overshooting back and forth.
    for (int i = 0; i < 120; ++i) b.step(pt);
    CHECK(std::fabs(std::remainder(b.ship().angle - pt.steer, 2 * kPi)) < 0.01);
}

TEST(c1_merge_pads_point_mode)
{
    RawPad p;
    p.rx = 1.0;  // right stick (the Deck's right trackpad) points right
    std::vector<RawPad> pads{p};
    const Input rot = merge_pads(pads, Input{}, false);
    CHECK(std::isnan(rot.steer));
    const Input pt = merge_pads(pads, Input{}, true);
    CHECK_NEAR(pt.steer, 0.0, 1e-9);
    CHECK(pt.turn == 0.0);
    RawPad up;
    up.ly = -1.0;  // stick straight up: a heading, not thrust, in point mode
    const Input u = merge_pads({up}, Input{}, true);
    CHECK(!u.thrust);
    CHECK_NEAR(u.steer, -kPi / 2, 1e-9);
    CHECK(merge_pads({up}, Input{}, false).thrust);  // rotate keeps stick-up thrust
    CHECK(std::isnan(stick_heading(0.1, 0.1)));      // inside the dead zone
    // The controls screen names the steering in use.
    bool named = false;
    for (const auto &r : control_rows(PadKind::SteamDeck, true)) named |= std::string(r.pad).find("RIGHT PAD") != std::string::npos;
    CHECK(named);
}

TEST(options_threat_and_steering_persist)
{
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "lunduke-space-test-round3";
    fs::remove_all(dir);
    fs::create_directories(dir);
    {
        App app(dir.string(), 1.6);
        CHECK(app.threat_hud());       // default on
        CHECK(!app.steer_point());     // rotate stays the default
        CHECK(std::string(app.label(TitleItem::Threat)) == "THREAT HUD: ON");
        CHECK(std::string(app.label(TitleItem::Steering)) == "STEERING: ROTATE");
        app.toggle_threat_hud();
        app.toggle_steering();
    }
    {
        App app(dir.string(), 1.6);
        CHECK(!app.threat_hud());
        CHECK(app.steer_point());
        CHECK(std::string(app.label(TitleItem::Steering)) == "STEERING: POINT");
    }
    fs::remove_all(dir);
}

TEST(a2_each_boss_has_its_own_trait)
{
    CHECK(boss_trait(1) == BossTrait::Plain);
    CHECK(boss_trait(2) == BossTrait::Reverse);
    CHECK(boss_trait(3) == BossTrait::Split);
    CHECK(boss_trait(4) == BossTrait::Twin);
    CHECK(boss_trait(5) == BossTrait::Seekers);
    CHECK(boss_trait(6) == BossTrait::Jump);
    CHECK(boss_trait(8) == BossTrait::Split);     // sector 8 is an apex: Split + Jump
    CHECK(boss_trait_b(8) == BossTrait::Jump);
    CHECK(!apex_boss(6) && apex_boss(7));
    CHECK(boss_trait(7) == BossTrait::Reverse && boss_trait_b(7) == BossTrait::Seekers);
    CHECK(boss_name(7) == "THE APEX");
}

// Steps until pred() holds; returns the seconds the telegraph showed before it.
template <class F> static double warned_before(Game &g, F pred, double limit, bool *happened)
{
    double since = -1.0;
    *happened = false;
    for (int i = 0; i < int(limit * 60); ++i) {
        const bool was = g.trait_charge() > 0.0;
        if (was) since = since < 0 ? kStep : since + kStep;
        else if (!pred()) since = -1.0;
        g.step(Input{});
        if (pred()) {
            *happened = true;
            return since;
        }
    }
    return since;
}

TEST(a2_reverse_ring_is_signalled)
{
    Game g = boss_game(2, 11);
    double dir0 = g.ring_spin() > 0 ? 1 : -1;
    bool ok = false;
    const double warn = warned_before(g, [&] { return g.ring_spin() * dir0 < 0; }, 30, &ok);
    CHECK(ok);
    CHECK(warn >= kTraitTelegraph - 2 * kStep);
}

TEST(a2_split_core_is_signalled_and_pays_once)
{
    Game g = boss_game(3, 12);
    kill_pods(g);
    for (int i = 0; i < 400 && g.core() && g.trait_charge() == 0.0; ++i) {
        for (size_t k = 0; k < g.enemies().size(); ++k) {
            if (g.enemies()[k].alive && g.enemies()[k].kind == Kind::Core) {
                shoot_at(g, k);
                break;
            }
        }
    }
    CHECK(g.trait_charge() > 0.0);
    CHECK(g.core()->hp >= 2);
    double warn = 0;
    while (count_kind(g, Kind::Core) < 2 && warn < 5) {
        g.step(Input{});
        warn += kStep;
    }
    CHECK(count_kind(g, Kind::Core) == 2);
    CHECK(warn >= kTraitTelegraph - 2 * kStep);
    // Both halves must fall; the boss pays out only on the second.
    int downs = 0;
    for (int n = 0; n < 2; ++n) {
        for (size_t k = 0; k < g.enemies().size(); ++k) {
            if (g.enemies()[k].alive && g.enemies()[k].kind == Kind::Core) {
                g.destroy_enemy(k);
                break;
            }
        }
        downs += int(std::count(g.events().begin(), g.events().end(), Event::BossDown));
        g.step(Input{});
        downs += int(std::count(g.events().begin(), g.events().end(), Event::BossDown));
        if (n == 0) CHECK(downs == 0);
    }
    CHECK(downs == 1);
    CHECK(!g.core());
}

TEST(a2_twin_mirror_fires_every_other_volley)
{
    Game g = boss_game(4, 13);
    CHECK(g.twin_active());
    const Vec2 d = torus_delta(g.core()->pos, g.twin_pos(), g.world_w(), g.world_h());
    CHECK_NEAR(std::fabs(d.x), g.world_w() * 0.5, 1.0);
    CHECK_NEAR(std::fabs(d.y), g.world_h() * 0.5, 1.0);
    CHECK(!g.twin_fires_next() || kTwinEvery == 1);
}

TEST(a2_seekers_are_signalled_and_capped)
{
    Game g = boss_game(5, 14);
    bool ok = false;
    auto detached = [&] {
        int n = 0;
        for (const auto &e : g.enemies()) n += e.alive && e.kind == Kind::Pod && e.detached;
        return n;
    };
    const double warn = warned_before(g, [&] { return detached() > 0; }, 30, &ok);
    CHECK(ok);
    CHECK(warn >= kTraitTelegraph - 2 * kStep);
    int most = 0;
    for (int i = 0; i < 60 * 60; ++i) {
        g.step(Input{});
        most = std::max(most, detached());
    }
    CHECK(most <= kMaxSeekers);
}

TEST(a2_jump_is_signalled_and_lands_clear)
{
    Game g = boss_game(6, 15);
    Vec2 last = g.core()->pos;
    bool ok = false;
    const double warn = warned_before(
        g,
        [&] {
            const bool j = g.core() && torus_distance(g.core()->pos, last, g.world_w(), g.world_h()) > 100;
            if (g.core()) last = g.core()->pos;
            return j;
        },
        30, &ok);
    CHECK(ok);
    CHECK(warn >= kTraitTelegraph - 2 * kStep);
    CHECK(torus_distance(g.core()->pos, g.ship().pos, g.world_w(), g.world_h()) >= kJumpClear);
}

TEST(l2_scorch_marks_are_capped_and_cleared_by_the_jump)
{
    Game g(1440, 900, 16);
    g.start_wave(1);
    for (int i = 0; i < 200 && g.phase() == Phase::WaveIntro; ++i) g.step(Input{});
    for (int n = 0; n < 40; ++n) {
        Enemy e = g.make_enemy(Kind::Hex, 0, {100.0 + n * 20, 100}, {0, 0});
        g.add_enemy(e);
        g.destroy_enemy(g.enemies().size() - 1);
    }
    CHECK(int(g.scorches().size()) <= kMaxScorch);
    CHECK(!g.scorches().empty());
    g.set_invulnerable(1e6);
    for (int i = 0; i < int((kScorchLife + 1) * 60); ++i) g.step(Input{});
    for (const auto &sc : g.scorches()) CHECK(sc.age < kScorchLife);  // the first batch has aged out
    // The hyperspace jump wipes the slate.
    Game t(1440, 900, 18);
    t.start_wave(5);
    for (int i = 0; i < 200 && t.phase() == Phase::WaveIntro; ++i) t.step(Input{});
    t.set_invulnerable(1e6);
    for (int n = 0; n < 4; ++n) {
        t.add_enemy(t.make_enemy(Kind::Hex, 0, {100.0 + n * 20, 100}, {0, 0}));
        t.destroy_enemy(t.enemies().size() - 1);
    }
    CHECK(!t.scorches().empty());
    for (int i = 0; i < 60 * 30 && t.phase() != Phase::Tunnel; ++i) {
        for (size_t k = 0; k < t.enemies().size(); ++k) {
            if (t.enemies()[k].alive) t.destroy_enemy(k);
        }
        t.step(Input{});
    }
    CHECK(t.phase() == Phase::Tunnel);
    t.step(Input{});
    CHECK(t.scorches().empty());
}

TEST(l3_threats_and_lock)
{
    Game g(1440, 900, 17);
    g.start_wave(1);
    for (int i = 0; i < 200 && g.phase() == Phase::WaveIntro; ++i) g.step(Input{});
    Bullet b;
    b.hostile = true;
    b.owner = 1;
    b.pos = g.ship().pos + Vec2{0, -200};
    b.vel = {0, 400};
    b.life = 3;
    g.add_bullet(b);
    const auto th = incoming_threats(g);
    CHECK(th.size() == 1);
    if (!th.empty()) {
        CHECK_NEAR(th[0].bearing, -kPi / 2, 0.05);
        CHECK_NEAR(th[0].t, 0.5, 0.06);
    }
    Bullet miss = b;
    miss.pos = g.ship().pos + Vec2{300, -200};
    g.add_bullet(miss);
    CHECK(incoming_threats(g).size() == 1);  // a shot that passes wide is not a threat
}

TEST(round3_draws_in_every_mode_and_resolution)
{
    for (int sector = 1; sector <= 6; ++sector) {
        Game g(1440, 900, 20 + uint64_t(sector));
        g.start_wave(sector * 5);
        for (int sz = 0; sz < 2; ++sz) {
            const int w = sz ? 1280 : 1920, h = sz ? 800 : 1080;
            cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
            cairo_t *cr = cairo_create(s);
            for (bool motion : {true, false}) {
                DrawOptions o;
                o.motion = motion;
                o.time = 1.0;
                draw_game(cr, w, h, g, o, true);
            }
            cairo_destroy(cr);
            cairo_surface_destroy(s);
        }
        for (int i = 0; i < 400; ++i) g.step(Input{});
    }
    CHECK(true);
}

TEST_MAIN()

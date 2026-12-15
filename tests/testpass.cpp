// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Bryan Lunduke
// See COPYING.
//
// Regression tests for the December 2026 test pass (notes LS-01 .. LS-33):
// one case (or a few) per fixed finding, named after it.
#include "app.hpp"
#include "check.hpp"
#include "draw.hpp"
#include "input.hpp"
#include "stroke_font.hpp"
#include "synth.hpp"
#include "crt.hpp"

#include <algorithm>
#include <cairo.h>
#include <cmath>
#include <filesystem>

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
    // Dec 2026: the intro's shots count as well as their hits, so the rate is honest.
    CHECK(g.tally().hits >= 1);
    CHECK(g.tally().shots >= g.tally().hits);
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

// LS-26: gold crates still come at the ship cap, and pay kLifeAtCapPoints there (was 1000).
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
    CHECK(g.score() - s0 == kind_points(Kind::Crate, 2) + kLifeAtCapPoints);
    CHECK(has_event(g, Event::LifeBanked));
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

static Pad press(bool Pad::*f)
{
    Pad p;
    p.*f = true;
    return p;
}

// End a run on the spot with a qualifying score and wait for the given screen.
static void die_with(App &app, long score, Screen until)
{
    app.game_mut()->add_score(score);
    app.game_mut()->set_lives(1);
    app.game_mut()->set_invulnerable(0);
    app.game_mut()->lose_ship();
    for (int i = 0; i < 60 * 10 && app.screen() != until; ++i) {
        Pad held;
        held.game.fire = true;  // the player is still holding fire
        app.tick(held);
    }
}

// LS-02: fire held through the death (key repeat or a held button) does not
// sign "AAA" and skip the table: entry waits for a release and its first second.
TEST(ls02_held_fire_does_not_sign_initials)
{
    App app("", 1.6);
    app.start_game();
    for (int i = 0; i < 130; ++i) app.tick(Pad{});
    die_with(app, 4321, Screen::Entry);
    CHECK(app.screen() == Screen::Entry);
    // Key repeat: confirm presses keep arriving while fire is held.
    for (int i = 0; i < 120; ++i) {
        Pad p;
        p.game.fire = true;
        p.confirm = i % 2 == 0;
        p.any = p.confirm;
        app.tick(p);
    }
    CHECK(app.screen() == Screen::Entry);
    CHECK(app.entry_pos() == 0);
    CHECK(app.scores().entries().empty());
    // Mashed straight after letting go: still the first second.
    App b("", 1.6);
    b.start_game();
    for (int i = 0; i < 130; ++i) b.tick(Pad{});
    die_with(b, 4321, Screen::Entry);
    for (int i = 0; i < 50; ++i) b.tick(i % 4 == 0 ? press(&Pad::confirm) : Pad{});
    CHECK(b.entry_pos() == 0);
    // After that, a deliberate signing works.
    for (int i = 0; i < 20; ++i) b.tick(Pad{});
    for (int i = 0; i < 3; ++i) b.tick(press(&Pad::confirm));
    CHECK(b.screen() == Screen::Scores);
    CHECK(b.scores().entries().size() == 1);
}

// LS-10: RESTART or QUIT TO TITLE from the pause menu still records a qualifying score.
TEST(ls10_pause_quit_and_restart_keep_the_score)
{
    for (int which = 0; which < 2; ++which) {
        App app("", 1.6);
        app.start_game();
        for (int i = 0; i < 10; ++i) app.tick(Pad{});
        app.game_mut()->add_score(25000);
        app.tick(press(&Pad::pause));
        const int downs = which == 0 ? 3 : 1;  // QUIT TO TITLE, RESTART
        for (int i = 0; i < downs; ++i) app.tick(press(&Pad::down));
        app.tick(press(&Pad::confirm));
        CHECK(app.screen() == Screen::Entry);
        for (int i = 0; i < 70; ++i) app.tick(Pad{});
        for (int i = 0; i < 3; ++i) app.tick(press(&Pad::confirm));
        CHECK(app.scores().entries().size() == 1 && app.scores().entries()[0].score == 25000);
        if (which == 0) {
            CHECK(app.screen() == Screen::Scores);
        } else {
            CHECK(app.screen() == Screen::Play);
            CHECK(app.game()->score() == 0);  // a fresh run
        }
    }
    // A zero score quits straight to the title as before.
    App z("", 1.6);
    z.start_game();
    z.tick(press(&Pad::pause));
    for (int i = 0; i < 3; ++i) z.tick(press(&Pad::down));
    z.tick(press(&Pad::confirm));
    CHECK(z.screen() == Screen::Title);
}

// LS-22: the pause menu has OPTIONS; BACK returns to the paused run.
TEST(ls22_pause_options_and_back)
{
    App app("", 1.6);
    app.start_game();
    for (int i = 0; i < 30; ++i) app.tick(Pad{});
    const double t = app.game()->play_time();
    app.tick(press(&Pad::pause));
    app.tick(press(&Pad::down));
    app.tick(press(&Pad::down));
    CHECK(app.pause_index() == int(PauseItem::Options));
    app.tick(press(&Pad::confirm));
    CHECK(app.screen() == Screen::Options);
    CHECK(app.options_from_pause());
    for (int i = 0; i < 30; ++i) app.tick(Pad{});
    app.tick(press(&Pad::back));
    CHECK(app.screen() == Screen::Pause);
    CHECK(app.game()->play_time() == t);  // still frozen
    // The BACK row does the same.
    app.tick(press(&Pad::confirm));
    CHECK(app.screen() == Screen::Options);
    for (int i = 0; i < int(app.option_items().size()) - 1; ++i) app.tick(press(&Pad::down));
    CHECK(app.option_items()[size_t(app.option_index())] == TitleItem::Back);
    app.tick(press(&Pad::confirm));
    CHECK(app.screen() == Screen::Pause);
    // Pause panel draws.
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1280, 800);
    cairo_t *cr = cairo_create(s);
    DrawOptions o;
    draw_app(cr, 1280, 800, app, o);
    cairo_destroy(cr);
    cairo_surface_destroy(s);
}

// LS-20: fullscreen is reachable from a gamepad (OPTIONS), not only F11.
TEST(ls20_fullscreen_option)
{
    App app("", 1.6);
    const auto &it = app.option_items();
    const auto f = std::find(it.begin(), it.end(), TitleItem::Fullscreen);
    CHECK(f != it.end());
    app.tick(press(&Pad::down));
    app.tick(press(&Pad::down));
    app.tick(press(&Pad::down));
    app.tick(press(&Pad::confirm));
    CHECK(app.screen() == Screen::Options);
    for (int i = 0; i < int(f - it.begin()); ++i) app.tick(press(&Pad::down));
    CHECK(app.label(TitleItem::Fullscreen) == "FULLSCREEN: OFF");
    app.tick(press(&Pad::confirm));
    CHECK(app.take_fullscreen_request());
    CHECK(!app.take_fullscreen_request());
    app.set_fullscreen_state(true);
    CHECK(app.label(TitleItem::Fullscreen) == "FULLSCREEN: ON");
    // The controls rows mention the D-pad for thrust and shield.
    const auto rows = control_rows(PadKind::Xbox);
    CHECK(rows[1].pad.find("D-PAD UP") != std::string::npos);
    CHECK(rows[3].pad.find("D-PAD DOWN") != std::string::npos);
    CHECK(rows.back().pad == "IN OPTIONS");
}

// LS-14: the story is per session: it is not saved in the settings.
TEST(ls14_story_once_per_session)
{
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "lunduke-space-test-story";
    fs::remove_all(dir);
    fs::create_directories(dir);
    {
        App app(dir.string(), 1.6);
        app.tick(press(&Pad::confirm));
        CHECK(app.screen() == Screen::Story);
        app.tick(press(&Pad::confirm));
        CHECK(app.screen() == Screen::Play);
        CHECK(app.story_seen());
    }
    {
        App app(dir.string(), 1.6);  // the next launch
        CHECK(!app.story_seen());
        app.tick(press(&Pad::confirm));
        CHECK(app.screen() == Screen::Story);
    }
    fs::remove_all(dir);
}

// LS-32: after the first epilogue of a session, a run that only downed
// motherships gets it again only for a new best.
TEST(ls32_ending_once_per_session)
{
    App app("", 1.6);
    auto run = [&](long score) {
        app.start_game();
        app.game_mut()->add_score(score);
        // Down a mothership.
        Game *g = app.game_mut();
        g->start_wave(5);
        for (int i = 0; i < 300 && g->phase() == Phase::WaveIntro; ++i) app.tick(Pad{});
        for (int k = 0; k < 400 && g->core(); ++k) {
            for (size_t i = 0; i < g->enemies().size(); ++i) {
                if (g->enemies()[i].kind == Kind::Pod || g->enemies()[i].kind == Kind::Core) {
                    g->destroy_enemy(i);
                    break;
                }
            }
        }
        CHECK(g->bosses_down() == 1);
        g->set_lives(1);
        g->set_invulnerable(0);
        g->lose_ship();
        bool ending = false;
        for (int i = 0; i < 60 * 10 && app.screen() != Screen::Entry && app.screen() != Screen::Scores; ++i) {
            app.tick(Pad{});
            ending |= app.screen() == Screen::Ending;
            if (app.screen() == Screen::Ending && app.screen_time() > 1.0) app.tick(press(&Pad::confirm));
        }
        if (app.screen() == Screen::Entry) {
            for (int i = 0; i < 70; ++i) app.tick(Pad{});
            for (int i = 0; i < 3; ++i) app.tick(press(&Pad::confirm));
        }
        return ending;
    };
    CHECK(run(5000));     // the first one this session
    CHECK(app.ending_shown());
    CHECK(!run(1000));    // not a new best: straight on
    CHECK(run(90000));    // a new best gets it again
}

// LS-23: a stick push (a menu direction) leaves the attract demo.
TEST(ls23_stick_leaves_the_demo)
{
    App app("", 1.6);
    for (int i = 0; i < 60 * 40 && app.screen() != Screen::Demo; ++i) app.tick(Pad{});
    CHECK(app.screen() == Screen::Demo);
    app.tick(press(&Pad::left));
    CHECK(app.screen() == Screen::Title);
}

// LS-08: a round stick dead zone, and no thrust from a diagonal push.
TEST(ls08_stick_deadzone_and_thrust_cone)
{
    CHECK(stick_turn(0.2, 0.0) == 0.0);
    CHECK(stick_turn(0.15, 0.15) == 0.0);  // inside the round zone
    CHECK_NEAR(stick_turn(1.0, 0.0), 1.0, 1e-9);
    CHECK_NEAR(stick_turn(-1.0, 0.0), -1.0, 1e-9);
    // Turn is continuous across the dead-zone edge.
    // Response curve (C3): small but not zero just past the edge, rises faster early.
    CHECK(stick_turn(0.26, 0.0) > 0.02 && stick_turn(0.26, 0.0) < 0.08);
    CHECK(stick_turn(0.30, 0.0) > 0.12);              // was 0.07
    CHECK(stick_turn(0.5, 0.0) > 0.45 && stick_turn(0.5, 0.0) < 0.53);  // was 0.33
    CHECK(stick_turn(0.4, 0.0) > stick_turn(0.3, 0.0));  // still monotonic
    CHECK(!stick_thrust(-0.71, -0.71));  // 45 degrees: turning, not thrusting
    CHECK(stick_thrust(0.0, -0.9));
    CHECK(stick_thrust(-0.3, -0.9));     // ~18 degrees off up
    CHECK(!stick_thrust(0.0, -0.5));     // not pushed far enough
    const Input in = merge_pads({RawPad{-0.71, -0.71}}, Input{});
    CHECK(!in.thrust && in.turn < -0.5);
}

// LS-03 / LS-31: every pad drives the game; the strongest stick wins.
TEST(ls03_all_pads_drive_the_game)
{
    RawPad a, b;
    b.south = true;
    b.rt = 1.0;
    b.lx = -1.0;
    Input in = merge_pads({a, b}, Input{});
    CHECK(in.fire && in.thrust && in.turn < -0.99);
    RawPad c;
    c.east = true;
    in = merge_pads({a, b, c}, Input{});
    CHECK(in.shield);
    RawPad d;
    d.lx = 0.3;  // a lightly drifting stick does not cancel a full push on another pad
    in = merge_pads({d, b}, Input{});
    CHECK(in.turn < -0.99);
    Input kb;
    kb.turn = 1.0;
    in = merge_pads({}, kb);
    CHECK(in.turn == 1.0);
    CHECK(stick_menu_dir(0, -0.9) == -1 && stick_menu_dir(0.9, 0.1) == 2 && stick_menu_dir(0.3, 0.3) == 0);
}

// LS-21: prompts name the buttons of the pad in use.
TEST(ls21_button_names_by_pad)
{
    CHECK(std::string(button_label(PadKind::Xbox, PadButton::South)) == "A");
    CHECK(std::string(button_label(PadKind::PlayStation, PadButton::South)) == "CROSS");
    CHECK(std::string(button_label(PadKind::PlayStation, PadButton::West)) == "SQUARE");
    CHECK(std::string(button_label(PadKind::PlayStation, PadButton::Start)) == "OPTIONS");
    CHECK(std::string(button_label(PadKind::SteamDeck, PadButton::RightTrigger)) == "R2");
    CHECK(std::string(button_label(PadKind::SteamDeck, PadButton::Start)) == "MENU");
    CHECK(std::string(button_label(PadKind::Switch, PadButton::South)) == "B");
    CHECK(control_rows(PadKind::PlayStation)[2].pad == "CROSS / SQUARE");
    CHECK(control_rows(PadKind::Xbox)[2].pad == "A / X");
    CHECK(control_rows(PadKind::SteamDeck)[1].pad.rfind("R2 / R1", 0) == 0);
    // Every row fits the controls screen at the narrowest world width.
    for (int k = 0; k < 5; ++k)
        for (const auto &r : control_rows(PadKind(k))) CHECK(text_units(r.pad) * 16 / kGlyphH < App::world_width_for(1.0) * 0.5 - 20);
    App app("", 1.6);
    app.set_pad_kind(PadKind::PlayStation);
    CHECK(app.pad_kind() == PadKind::PlayStation);
}

// LS-06 / LS-17: frame pacing. A long gap (suspend) runs no catch-up and
// reports a stall; normal frames run the right steps and expose alpha.
TEST(ls06_pacer_stall_and_alpha)
{
    FramePacer p;
    CHECK(p.advance(kStep) == 1);
    CHECK(p.advance(600.0) == 0);  // ten minutes asleep
    CHECK(p.stalled());
    CHECK(p.advance(kStep) == 1);
    CHECK(!p.stalled());
    int total = 0;
    for (int i = 0; i < 120; ++i) total += p.advance(1.0 / 120.0);  // 120 Hz
    CHECK(total == 60);
    CHECK(p.alpha() >= 0.0 && p.alpha() < 1.0);
    FramePacer q;
    CHECK(q.advance(0.2) == 8);  // a heavy hitch below the stall gap: capped, backlog dropped
    CHECK(q.alpha() < 1.0);
}

static cairo_surface_t *paint_game(const Game &g, int w, int h, double t, bool motion)
{
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    cairo_t *cr = cairo_create(s);
    DrawOptions o;
    o.time = t;
    o.motion = motion;
    o.glow = false;
    draw_game(cr, w, h, g, o, true);
    cairo_destroy(cr);
    cairo_surface_flush(s);
    return s;
}

static double lit_box(cairo_surface_t *s, int x0, int y0, int x1, int y1, int *top = nullptr, int *bottom = nullptr)
{
    const int st = cairo_image_surface_get_stride(s);
    const unsigned char *d = cairo_image_surface_get_data(s);
    double n = 0;
    int lo = 1 << 30, hi = -1;
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) {
            if (d[y * st + x * 4] + d[y * st + x * 4 + 1] + d[y * st + x * 4 + 2] > 60) {
                ++n;
                lo = std::min(lo, y);
                hi = std::max(hi, y);
            }
        }
    if (top) *top = lo;
    if (bottom) *bottom = hi;
    return n;
}

// LS-13: with shake/flicker off nothing blinks: the respawning ship stays drawn.
TEST(ls13_no_blink_with_motion_off)
{
    Game g(1440, kWorldH, 3);
    for (int i = 0; i < 200 && g.phase() == Phase::WaveIntro; ++i) g.step(Input{});
    g.clear_enemies();
    g.set_invulnerable(2.0);
    const Vec2 p = g.ship().pos;
    const int x0 = int(p.x / 1440 * 1280) - 22, y0 = int(p.y / 900 * 800) - 22;
    double off_min = 1e9, off_max = 0, on_min = 1e9;
    for (int k = 0; k < 12; ++k) {
        const double t = 2.0 + k / 60.0;
        cairo_surface_t *a = paint_game(g, 1280, 800, t, false);
        const double n = lit_box(a, x0, y0, x0 + 44, y0 + 44);
        off_min = std::min(off_min, n);
        off_max = std::max(off_max, n);
        cairo_surface_destroy(a);
        cairo_surface_t *b = paint_game(g, 1280, 800, t, true);
        on_min = std::min(on_min, lit_box(b, x0, y0, x0 + 44, y0 + 44));
        cairo_surface_destroy(b);
    }
    CHECK(off_min > 40);              // always drawn
    CHECK(off_max - off_min < off_max * 0.25);
    CHECK(on_min < off_min * 0.5);    // with motion on it still blinks
}

// LS-24: the mission strip text is at least ~14 px tall at 1280x800, and the
// score attack clock is shown by the score.
TEST(ls24_strip_readable_and_clock_by_score)
{
    Game g(1440, kWorldH, 3);
    for (int i = 0; i < 200 && g.phase() == Phase::WaveIntro; ++i) g.step(Input{});
    cairo_surface_t *s = paint_game(g, 1280, 800, 1.0, false);
    int top = 0, bottom = 0;
    lit_box(s, 250, 650, 1030, 800, &top, &bottom);
    CHECK(bottom - top >= 56);  // the strip frame and its rows (was ~40 px)
    cairo_surface_destroy(s);
    Game a(1440, kWorldH, 3);
    a.begin(GameMode::ScoreAttack);
    for (int i = 0; i < 200 && a.phase() == Phase::WaveIntro; ++i) a.step(Input{});
    cairo_surface_t *sa = paint_game(a, 1280, 800, 1.0, false);
    cairo_surface_t *se = paint_game(g, 1280, 800, 1.0, false);
    const double clock = lit_box(sa, 640 + 110, 0, 640 + 330, 80), none = lit_box(se, 640 + 110, 0, 640 + 330, 80);
    CHECK(clock > none + 150);
    cairo_surface_destroy(sa);
    cairo_surface_destroy(se);
}

// LS-25: a burst of the same award at one spot is one growing popup.
TEST(ls25_popups_merge_and_stack)
{
    Game g(1440, kWorldH, 3);
    g.start_wave(4);
    for (int i = 0; i < 200 && g.phase() == Phase::WaveIntro; ++i) g.step(Input{});
    g.clear_enemies();
    for (int i = 0; i < 3; ++i) {
        g.add_enemy(g.make_enemy(Kind::Crate, 1, {600.0 + 10 * i, 400}, {0, 0}));
        g.destroy_enemy(g.enemies().size() - 1);
    }
    int crates = 0;
    long value = 0;
    for (const auto &p : g.popups())
        if (p.kind == PopupKind::Crate) {
            ++crates;
            value = p.value;
        }
    CHECK(crates == 1);
    CHECK(value == 3 * kind_points(Kind::Crate, 1));
    // Different awards at one spot stack a text height apart.
    g.add_enemy(g.make_enemy(Kind::Crate, 2, {600, 400}, {0, 0}));
    g.destroy_enemy(g.enemies().size() - 1);
    const auto &ps = g.popups();
    CHECK(ps.size() == 2);
    if (ps.size() == 2) CHECK(std::fabs(ps[0].pos.y - ps[1].pos.y) >= 29.0);
}

// LS-29: with every effect voice busy, a cue that must be heard (1UP, the
// last-ship alarm) takes over a finished-most shot instead of being dropped,
// and later shots never push it out.
TEST(ls29_cues_steal_voices)
{
    Synth s;
    for (int i = 0; i < 40; ++i) s.trigger(Event::PlayerShot);
    CHECK(s.active() == Synth::kMaxEffectVoices);
    float buf[64];
    s.render_stereo(buf, 32);  // the shots are under way
    s.trigger(Event::ExtraLife);
    const size_t cues = s.active_with_prio(2);
    CHECK(cues > 0);
    for (int i = 0; i < 40; ++i) s.trigger(Event::HitSmall);
    CHECK(s.active_with_prio(2) == cues);
    CHECK(s.active() == Synth::kMaxEffectVoices);
}

// LS-15: a data folder with a non-ASCII name (a Windows profile like
// C:\Users\Zoë) keeps settings and scores, without relying on the manifest.
TEST(ls15_non_ascii_data_dir)
{
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / fs::u8path(u8"lunduke-space-t\u00ebst-\u00f1");
    fs::remove_all(dir);
    fs::create_directories(dir);
    const std::string u8 = dir.u8string();
    {
        App app(u8, 1.6);
        app.set_display(DisplayMode::CrtBw);
        app.set_mode(GameMode::Gauntlet);
        app.start_game();
        app.game_mut()->add_score(4242);
        die_with(app, 0, Screen::Entry);
        for (int i = 0; i < 70; ++i) app.tick(Pad{});
        for (int i = 0; i < 3; ++i) app.tick(press(&Pad::confirm));
        CHECK(app.screen() == Screen::Scores);
    }
    CHECK(fs::exists(dir / "settings.txt"));
    CHECK(fs::exists(dir / "highscores-gauntlet.txt"));
    {
        App app(u8, 1.6);
        CHECK(app.display() == DisplayMode::CrtBw);
        CHECK(app.mode() == GameMode::Gauntlet);
        CHECK(!app.scores().entries().empty() && app.scores().entries()[0].score == 4242);
    }
    fs::remove_all(dir);
}

// LS-17: between fixed steps the game is drawn posed between the last two
// steps, smoothly across a wrap, and never past where things are.
TEST(ls17_interpolated_pose)
{
    Game g(1600, 1000, 7);
    g.start_wave(1);
    for (int i = 0; i < 200; ++i) {
        Input in;
        in.thrust = true;
        in.turn = 0.4;
        in.fire = i % 2 == 0;
        g.step(in);
    }
    const Game a = g.interpolated(1.0), z = g.interpolated(0.0), h = g.interpolated(0.5);
    CHECK_NEAR(a.ship().pos.x, g.ship().pos.x, 1e-9);
    CHECK_NEAR(z.ship().pos.x, g.ship().prev_pos.x, 1e-6);
    CHECK_NEAR(z.ship().angle, g.ship().prev_angle, 1e-9);
    CHECK_NEAR(h.ship().angle, (g.ship().prev_angle + g.ship().angle) / 2, 1e-9);
    CHECK(!g.bullets().empty());
    for (size_t i = 0; i < g.bullets().size(); ++i) {
        const auto &b = g.bullets()[i];
        if (!b.has_prev) continue;
        const Vec2 d = torus_delta(z.bullets()[i].pos, b.pos, 1600, 1000);
        CHECK(length(d) < 30.0);  // one step of shot travel, not across the field
    }
    for (size_t i = 0; i < g.enemies().size(); ++i) CHECK(length(torus_delta(h.enemies()[i].pos, g.enemies()[i].pos, 1600, 1000)) < 20.0);
    // Across the right edge: halfway is by the edge, not mid-screen.
    Game w(1600, 1000, 3);
    w.start_wave(1);
    w.ship_mut().pos = {1598, 500};
    w.ship_mut().vel = {240, 0};
    w.step(Input{});
    CHECK(w.ship().pos.x < 10);
    const double hx = w.interpolated(0.5).ship().pos.x;
    CHECK(hx > 1595 || hx < 5);
    // The rules are untouched: same score, phase and counts.
    CHECK(h.score() == g.score() && h.phase() == g.phase() && h.bullets().size() == g.bullets().size());
}

// LS-18: CRT modes paint 4K and larger at an integer fraction, vector never.
TEST(ls18_render_size)
{
    const RenderSize v = render_size(3840, 2160, DisplayMode::Vector);
    CHECK(v.w == 3840 && v.h == 2160 && v.div == 1);
    const RenderSize c = render_size(3840, 2160, DisplayMode::CrtColor);
    CHECK(c.w == 1920 && c.h == 1080 && c.div == 2);
    const RenderSize q = render_size(2560, 1600, DisplayMode::CrtBw);
    CHECK(q.div == 1 && q.w == 2560);
    const RenderSize k = render_size(5120, 2880, DisplayMode::CrtBw);
    CHECK(k.div == 2 && long(k.w) * k.h <= kCrtMaxPixels);
    const RenderSize d = render_size(1280, 800, DisplayMode::CrtColor);
    CHECK(d.div == 1);
    CHECK(render_size(3840, 2160, DisplayMode::CrtColor, true).div == 1);
}

// LS-19: an enemy you keep shaving pays a graze again after kGrazeRearm.
TEST(ls19_graze_rearms)
{
    Game g(1440, 900, 21);
    g.set_phase(Phase::Playing);
    g.clear_enemies();
    const Vec2 c = g.ship().pos;
    const double touch = kShipRadius * 0.85 + kind_radius(Kind::Cube, 1) * 0.85;
    g.add_enemy(g.make_enemy(Kind::Cube, 1, {c.x + touch + kGrazeBand * 0.5, c.y}, {0, 0}));
    g.add_enemy(g.make_enemy(Kind::Cube, 3, {100, 100}, {0, 0}));  // keeps the wave going
    g.step(Input{});
    CHECK(g.graze_total() == kGrazePoints);
    for (int i = 0; i < int(kGrazeRearm / kStep) - 5; ++i) g.step(Input{});
    CHECK(g.graze_total() == kGrazePoints);
    for (int i = 0; i < 10; ++i) g.step(Input{});
    CHECK(g.graze_total() == kGrazePoints + kGrazePoints / 2);  // a repeat pays half (Dec 2026)
}

// LS-04 / LS-05: a crate tops the shield up by half; Boss Rush starts with
// more ships; the first mothership's pods fire slowest.
TEST(ls04_ls05_rules)
{
    Game g(1440, 900, 5);
    g.set_phase(Phase::Playing);
    g.clear_enemies();
    g.set_shield(0.2);
    g.add_enemy(g.make_enemy(Kind::Crate, 1, {600, 600}, {0, 0}));
    g.destroy_enemy(0);
    CHECK_NEAR(g.shield(), 0.7, 1e-9);
    Game r(1440, 900, 6);
    r.begin(GameMode::BossRush);
    CHECK(r.lives() == kBossRushLives);
    Game e(1440, 900, 6);
    e.begin(GameMode::Endless);
    CHECK(e.lives() == kStartLives);
    // Motherships 2-4 were eased (B1): their pods fire no more often than the first ones.
    CHECK(pod_fire_gap(2) >= pod_fire_gap(1) && pod_fire_gap(3) >= pod_fire_gap(1));
    CHECK(pod_fire_gap(30) >= 3.2 - 1e-9);
    CHECK(enemy_shot_speed(1) == 300.0 && enemy_shot_speed(30) <= 400.0);  // keeps rising past sector 5 (B4)
}

// LS-19: mothership parts pay a graze once, so circling a boss is no farm.
TEST(ls19_boss_parts_graze_once)
{
    Game g(1440, 900, 22);
    g.set_phase(Phase::Playing);
    g.clear_enemies();
    const Vec2 c = g.ship().pos;
    const double touch = kShipRadius * 0.85 + kPodRadius * 0.85;
    g.add_enemy(g.make_enemy(Kind::Pod, 1, {c.x + touch + kGrazeBand * 0.5, c.y}, {0, 0}));
    g.add_enemy(g.make_enemy(Kind::Cube, 3, {100, 100}, {0, 0}));
    for (int i = 0; i < int(3 * kGrazeRearm / kStep); ++i) g.step(Input{});
    CHECK(g.graze_total() == kGrazePoints);
}

TEST_MAIN()

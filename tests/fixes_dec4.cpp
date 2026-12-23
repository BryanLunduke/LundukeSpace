// SPDX-License-Identifier: GPL-3.0-or-later
// Regression tests for the December 4 test-pass fixes: outline hits, the fire
// buffer, safe respawns, the graze farm, unwrapped enemy shots, life banking,
// mothership fire, settings and score-file safety, frame pacing and the font.
#include "app.hpp"
#include "check.hpp"
#include "game.hpp"
#include "highscores.hpp"
#include "hitshape.hpp"
#include "input.hpp"
#include "models.hpp"
#include "stroke_font.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>
#include <string>

using namespace space;
namespace fs = std::filesystem;
constexpr double kPi = 3.14159265358979323846;

namespace {

Game playing(uint64_t seed)
{
    Game g(1440, 900, seed);
    g.set_phase(Phase::Playing);
    g.clear_enemies();
    g.set_invulnerable(0.0);
    return g;
}

bool has_event(const Game &g, Event e) { return std::find(g.events().begin(), g.events().end(), e) != g.events().end(); }

Enemy still(Game &g, Kind k, int size, Vec2 at, double rz = 0.0)
{
    Enemy e = g.make_enemy(k, size, at, {0, 0});
    e.vel = {0, 0};
    e.rx = e.ry = 0.0;
    e.vrx = e.vry = e.vrz = 0.0;
    e.rz = rz;
    e.timer = 1e9;  // never fires
    return e;
}

int player_shots(const Game &g)
{
    int n = 0;
    for (const auto &b : g.bullets()) n += b.hostile ? 0 : 1;
    return n;
}

std::string temp_dir(const char *name)
{
    const fs::path p = fs::temp_directory_path() / (std::string("lspace-fixes-") + name + "-" + std::to_string(std::random_device{}()));
    fs::remove_all(p);
    fs::create_directories(p);
    return p.string();
}

std::string slurp(const std::string &path)
{
    std::ifstream f(path);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

}  // namespace

// ---- Hit shapes match the drawn shapes ------------------------------------

TEST(ship_survives_a_near_pass_that_the_old_circle_called_a_hit)
{
    // Along the line between two of a Spiker's points the old circles touched
    // well before the drawn shapes did. Now only the outlines count.
    Game probe = playing(1);
    const Vec2 c = probe.ship().pos;
    const Enemy base = still(probe, Kind::Spiker, 2, c);
    const double old_touch = kShipRadius * 0.85 + base.radius * 0.85;
    // Find a direction and distance inside the old circle but clear of the outline.
    bool found = false;
    for (int a = 0; a < 360 && !found; a += 3) {
        const double ang = a * kPi / 180.0;
        for (double d = old_touch - 1.0; d > old_touch - 10.0 && !found; d -= 0.5) {
            const Vec2 at = c + from_angle(ang) * d;
            Enemy e = base;
            e.pos = at;
            if (ship_enemy_gap(probe.ship().angle, e, at - c) < 2.0) continue;
            found = true;
            Game g = playing(1);
            g.add_enemy(e);
            for (int i = 0; i < 3; ++i) g.step(Input{});
            CHECK(g.ship().alive);
            CHECK(g.phase() == Phase::Playing);
        }
    }
    CHECK(found);
}

TEST(ship_dies_when_the_drawn_outlines_meet)
{
    Game g = playing(2);
    const Vec2 c = g.ship().pos;
    g.add_enemy(still(g, Kind::Cube, 3, c + Vec2{30, 0}));
    g.step(Input{});
    CHECK(!g.ship().alive);
    CHECK(has_event(g, Event::ShipLost));
}

TEST(hit_shape_uses_the_drawn_pose)
{
    // The convex outline used for hits contains every drawn vertex and no
    // drawn vertex is farther than shape_bound().
    Game g = playing(3);
    const Kind kinds[] = {Kind::Cube, Kind::Frame, Kind::Spiker, Kind::Shard, Kind::Hex, Kind::Dart, Kind::Gyro, Kind::Prism, Kind::Tether};
    for (Kind k : kinds) {
        for (int t = 0; t < 40; ++t) {
            Enemy e = still(g, k, 3, {0, 0}, t * 0.37);
            e.rx = t * 0.71;
            e.ry = t * 1.13;
            double rx, ry, px[kMaxModelVerts], py[kMaxModelVerts];
            enemy_pose(e, &rx, &ry);
            const int n = project_points(enemy_model(k), rx, ry, e.rz, e.radius, 0.0, 0.0, px, py, kMaxModelVerts);
            for (int i = 0; i < n; ++i) {
                CHECK(std::hypot(px[i], py[i]) <= shape_bound(e) + 1e-6);
                CHECK(enemy_point_distance(e, {px[i], py[i]}) < 1e-6);  // on or inside the outline
            }
        }
    }
}

TEST(player_shot_through_the_empty_part_of_the_circle_misses)
{
    // A shot crossing a Prism's old hit circle outside its drawn outline flies on.
    Game g = playing(4);
    const Vec2 c{300, 450};
    Enemy e = still(g, Kind::Prism, 2, c);
    double off = -1;
    for (int r = 0; r < 64 && off < 0; ++r) {
        e.rz = r * kPi / 32.0;
        for (double o = e.radius * 0.95; o > e.radius * 0.5; o -= 0.5) {
            if (enemy_segment_distance(e, Vec2{-200, o}, Vec2{200, o}) > 3.0) {
                off = o;
                break;
            }
        }
    }
    CHECK(off > 0 && off < e.radius);  // the old hit circle (the full radius) took it
    g.add_enemy(e);
    g.ship_mut().pos = {1100, 450};
    Bullet b;
    b.pos = c + Vec2{-60, off};
    b.vel = {700, 0};
    b.life = 0.5;
    g.add_bullet(b);
    for (int i = 0; i < 12; ++i) g.step(Input{});
    CHECK(g.enemies().size() == 1 && g.enemies()[0].alive && g.enemies()[0].hp == e.hp);
}

TEST(every_model_fits_the_projection_buffer)
{
    for (int k = 0; k < kKindCount; ++k) CHECK(int(enemy_model(Kind(k)).verts.size()) <= kMaxModelVerts);
    CHECK(int(ship_model(ShipModel::Kestrel).verts.size()) <= kMaxModelVerts);
}

// ---- Fire buffer ----------------------------------------------------------

TEST(a_press_with_every_shot_out_fires_when_a_slot_frees)
{
    Game g = playing(5);
    g.ship_mut().angle = 0;
    Input fire, none;
    fire.fire = true;
    // Tap five shots out.
    for (int i = 0; i < kMaxPlayerBullets; ++i) {
        g.step(fire);
        for (int k = 0; k < 7; ++k) g.step(none);
    }
    CHECK(player_shots(g) == kMaxPlayerBullets);
    const long shots = g.shots();
    // Wait until the oldest shot is about to expire, then tap once.
    int guard = 0;
    while (player_shots(g) == kMaxPlayerBullets && guard++ < 200) {
        bool soon = false;
        for (const auto &b : g.bullets()) soon = soon || (!b.hostile && b.life < kFireBuffer * 0.5);
        if (soon) break;
        g.step(none);
    }
    g.step(fire);
    CHECK(has_event(g, Event::DryFire));
    CHECK(g.shots() == shots);  // not yet
    for (int i = 0; i < int(kFireBuffer * 60) + 1; ++i) g.step(none);
    CHECK(g.shots() == shots + 1);  // the press was kept, not eaten
}

TEST(an_old_press_is_dropped_after_the_buffer)
{
    Game g = playing(6);
    Input fire, none;
    fire.fire = true;
    for (int i = 0; i < kMaxPlayerBullets; ++i) {
        g.step(fire);
        for (int k = 0; k < 7; ++k) g.step(none);
    }
    CHECK(player_shots(g) == kMaxPlayerBullets);
    g.step(fire);  // the oldest shot has ~0.25 s left: nothing frees within kFireBuffer
    const long shots = g.shots();
    for (int i = 0; i < 60; ++i) g.step(none);
    CHECK(g.shots() == shots);  // a press is not stored forever
}

TEST(intro_shots_count_and_rams_do_not)
{
    Game g(1440, 900, 7);
    g.start_wave(3);
    CHECK(g.phase() == Phase::WaveIntro);
    Input fire;
    fire.fire = true;
    g.step(fire);
    CHECK(g.shots() == 1);
    Game h = playing(8);
    const long hits = h.hits();
    h.set_shield(1.0);
    Input sh;
    sh.shield = true;
    h.add_enemy(still(h, Kind::Cube, 1, h.ship().pos + Vec2{20, 0}));
    for (int i = 0; i < 3; ++i) h.step(sh);
    CHECK(h.hits() == hits);  // a shield ram is not a hit
}

// ---- Safe respawn ---------------------------------------------------------

TEST(respawn_waits_for_a_clear_centre_then_picks_a_clear_spot)
{
    Game g = playing(9);
    const Vec2 c{720, 450};
    Enemy block = still(g, Kind::Cube, 3, c);
    g.add_enemy(block);
    g.set_invulnerable(0.0);
    g.lose_ship();
    int steps = 0;
    while (g.phase() != Phase::Playing && steps < 60 * 10) {
        g.step(Input{});
        ++steps;
    }
    CHECK(g.phase() == Phase::Playing);
    CHECK(g.ship().alive);
    // It did not drop the ship into the Cube parked on the centre.
    CHECK(ship_enemy_gap(g.ship().angle, g.enemies()[0], torus_delta(g.ship().pos, g.enemies()[0].pos, 1440, 900)) > 20.0);
    CHECK(g.invulnerable() > 0.0);
    for (int i = 0; i < 60 * 4; ++i) g.step(Input{});
    CHECK(g.ship().alive);  // the Cube stayed put; the ship was never on it
}

TEST(protection_holds_while_the_ship_still_overlaps)
{
    Game g = playing(10);
    g.set_invulnerable(0.05);
    g.add_enemy(still(g, Kind::Cube, 3, g.ship().pos + Vec2{25, 0}));
    for (int i = 0; i < 30; ++i) g.step(Input{});
    CHECK(g.ship().alive);  // protection did not lapse on top of an enemy
    CHECK(g.invulnerable() > 0.0);
    // ...but only up to kInvulnHoldMax.
    for (int i = 0; i < int((kInvulnHoldMax + 0.5) * 60); ++i) g.step(Input{});
    CHECK(!g.ship().alive);
}

// ---- Graze farm -----------------------------------------------------------

TEST(graze_repeats_pay_less_and_stop)
{
    Game g = playing(11);
    const Vec2 c = g.ship().pos;
    // A parked Cube just outside touching range.
    Enemy e = still(g, Kind::Cube, 3, c);
    double d = 30;
    for (; d < 140; d += 0.5) {
        e.pos = c + Vec2{d, 0};
        const double gap = ship_enemy_gap(g.ship().angle, e, e.pos - c);
        if (gap > kGrazeClear + 2.0) break;
    }
    g.add_enemy(e);
    long total = 0, last = 1 << 30;
    int pays = 0;
    for (int i = 0; i < 60 * 12; ++i) {
        const long before = g.graze_total();
        g.step(Input{});
        if (!g.ship().alive) break;
        const long got = g.graze_total() - before;
        if (got > 0) {
            CHECK(got <= last);
            last = got;
            total += got;
            ++pays;
        }
    }
    CHECK(pays == kGrazeRepeats);
    CHECK(total == kGrazePoints + kGrazePoints / 2 + kGrazePoints / 4);
}

TEST(lurking_stops_grazes_and_crates_and_sends_hunters)
{
    Game g = playing(12);
    g.add_enemy(still(g, Kind::Cube, 3, {150, 150}));  // keeps the wave open
    for (int i = 0; i < int(kLurkTime * 60) + 2; ++i) g.step(Input{});
    CHECK(g.lurking());
    int darts = 0;
    for (const auto &e : g.enemies()) darts += e.alive && e.kind == Kind::Dart;
    for (const auto &gt : g.gates()) darts += gt.kind == Kind::Dart;
    darts += g.reserve();
    CHECK(darts >= 1);  // a hunter is on its way
    // A kill resets the clock.
    g.add_enemy(still(g, Kind::Cube, 1, {100, 100}));
    for (size_t i = 0; i < g.enemies().size(); ++i)
        if (g.enemies()[i].alive && g.enemies()[i].kind == Kind::Cube) g.destroy_enemy(i);
    CHECK(!g.lurking());
}

// ---- Enemy shots do not wrap ----------------------------------------------

TEST(enemy_shot_leaving_the_screen_is_gone)
{
    Game g = playing(13);
    g.ship_mut().pos = {720, 450};
    Bullet b;
    b.hostile = true;
    b.pos = {1430, 100};
    b.vel = {300, 0};
    b.life = 2.0;
    g.add_bullet(b);
    for (int i = 0; i < 10; ++i) g.step(Input{});
    for (const auto &x : g.bullets()) CHECK(!x.hostile);
}

// ---- Mothership fire ------------------------------------------------------

TEST(pods_fire_one_at_a_time)
{
    for (int sector = 1; sector <= 4; ++sector) {
        Game g(1440, 900, 40 + sector);
        g.start_wave(sector * kWavesPerSector);
        for (int i = 0; i < 400 && g.phase() != Phase::Playing; ++i) g.step(Input{});
        g.set_invulnerable(1e9);
        int worst = 0, total = 0;
        for (int i = 0; i < 60 * 15; ++i) {
            const std::vector<Bullet> before = g.bullets();
            g.step(Input{});
            int pod_shots = 0;
            for (const Bullet &b : g.bullets()) {
                if (!b.hostile || b.launch > 0.0) continue;  // core shots start with a launch
                bool old = false;
                for (const Bullet &o : before) old = old || (o.hostile && o.vel.x == b.vel.x && o.vel.y == b.vel.y);
                if (!old) ++pod_shots;
            }
            worst = std::max(worst, pod_shots);
            total += pod_shots;
        }
        CHECK(total >= 2);   // the pods do fire
        CHECK(worst <= 1);   // but never two in the same moment
    }
}

TEST(core_shots_start_slow)
{
    Game g(1440, 900, 50);
    g.start_wave(kWavesPerSector);
    for (int i = 0; i < 400 && g.phase() != Phase::Playing; ++i) g.step(Input{});
    g.set_invulnerable(1e9);
    bool seen = false;
    for (int i = 0; i < 60 * 8 && !seen; ++i) {
        g.step(Input{});
        for (const auto &b : g.bullets()) {
            if (b.hostile && b.launch > 0.0) {
                seen = true;
                const Vec2 p0 = b.pos;
                const Vec2 v = b.vel;
                Game h = g;
                h.step(Input{});
                for (const auto &c : h.bullets()) {
                    if (c.hostile && c.vel.x == v.x && c.vel.y == v.y) CHECK(length(c.pos - p0) < length(v) * kStep * 0.8);
                }
                break;
            }
        }
    }
    CHECK(seen);
}

TEST(open_core_fan_is_capped)
{
    Game g(1440, 900, 51);
    for (int s = 1; s <= 12; ++s) {
        g.start_wave(s * kWavesPerSector);
        Enemy core = g.make_enemy(Kind::Core, 1, {500, 400}, {0, 0});
        CHECK(core_fan_shots(g, core) <= kCoreFanMax);
    }
}

// ---- Gates do not open on the ship ----------------------------------------

TEST(a_gate_waits_while_the_ship_sits_on_it)
{
    Game g(1440, 900, 60);
    g.start_wave(8);
    for (int i = 0; i < 400 && g.phase() != Phase::Playing; ++i) g.step(Input{});
    g.set_invulnerable(1e9);
    int guard = 0;
    while (g.gates().empty() && guard++ < 60 * 20) g.step(Input{});
    CHECK(!g.gates().empty());
    const Vec2 at = g.gates()[0].pos;
    const size_t enemies = g.enemies().size();
    int held = 0;
    for (int i = 0; i < int((kGateTime + 0.9) * 60); ++i) {
        g.ship_mut().pos = at;
        g.ship_mut().vel = {0, 0};
        g.step(Input{});
        bool open = false;
        for (const auto &gt : g.gates()) open = open || (gt.pos.x == at.x && gt.pos.y == at.y);
        if (open && i > int(kGateTime * 60) + 1) ++held;
    }
    CHECK(held > 30);  // still open past kGateTime with the ship on it
    (void)enemies;
}

// ---- Score cap and banked ships -------------------------------------------

TEST(score_stops_at_the_cap)
{
    Game g = playing(61);
    g.add_score(kMaxScore - 10);
    g.add_score(1000);
    CHECK(g.score() == kMaxScore);
}

TEST(gauntlet_gives_no_score_ships)
{
    Game g(1440, 900, 62);
    g.begin(GameMode::Gauntlet);
    const int lives = g.lives();
    g.add_score(kExtraLifeFirst[1] + 1);
    CHECK(g.lives() == lives || kGauntletScoreLives);
}

// ---- Settings and the score table -----------------------------------------

TEST(settings_save_atomically_and_remember_fullscreen)
{
    const std::string dir = temp_dir("settings");
    {
        App app(dir, 16.0 / 10);
        app.set_fullscreen_state(false);  // the state the window opened in: not a choice
        CHECK(!fs::exists(dir + "/settings.txt") || slurp(dir + "/settings.txt").find("fullscreen") == std::string::npos);
        app.set_fullscreen_state(true);  // the player went fullscreen
        CHECK(fs::exists(dir + "/settings.txt"));
        CHECK(!fs::exists(dir + "/settings.txt.tmp"));
        CHECK(slurp(dir + "/settings.txt") == app.settings_text());
    }
    {
        App app(dir, 16.0 / 10);
        CHECK(app.has_fullscreen_pref());
        CHECK(app.fullscreen_pref());
    }
    fs::remove_all(dir);
}

TEST(damaged_score_file_is_set_aside_not_lost)
{
    const std::string dir = temp_dir("scores");
    const std::string path = dir + "/scores.txt";
    {
        std::ofstream f(path, std::ios::binary);
        f << "\x7f\x45\x4c\x46 garbage \x01\x02\n\xff\xfe";
    }
    HighScores h = HighScores::defaults();
    const long best = h.best();
    CHECK(!h.load(path));
    CHECK(h.best() == best);  // the defaults stay
    CHECK(fs::exists(path + ".bad"));
    CHECK(!fs::exists(path));
    // A too-big file is not read into memory.
    {
        std::ofstream f(path, std::ios::binary);
        f << std::string(size_t(HighScores::kMaxFileBytes) + 10, 'A');
    }
    HighScores g = HighScores::defaults();
    CHECK(!g.load(path));
    CHECK(g.best() == best);
    // A good table still round-trips.
    CHECK(h.save(path));
    HighScores r;
    CHECK(r.load(path));
    CHECK(r.serialize() == h.serialize());
    fs::remove_all(dir);
}

// ---- Frame pacing ---------------------------------------------------------

TEST(pacer_locks_to_a_steady_display_and_lets_go_on_a_hitch)
{
    for (double hz : {59.94, 60.0, 30.0}) {
        FramePacer p;
        const int per = int(std::lround(60.0 / hz));
        int locked_frames = 0;
        for (int i = 0; i < 120; ++i) {
            const int n = p.advance(1.0 / hz);
            if (i >= 20) {
                CHECK(n == per);  // no 0 / 2 step stutter from a 0.1% rate difference
                CHECK(p.locked());
                CHECK_NEAR(p.alpha(), 1.0, 1e-12);  // no blend, no added frame of lag
                ++locked_frames;
            }
        }
        CHECK(locked_frames == 100);
        p.advance(1.0 / hz + 0.02);  // a hitch
        CHECK(!p.locked());
    }
    FramePacer q;
    for (int i = 0; i < 120; ++i) q.advance(1.0 / 144.0);
    CHECK(!q.locked());  // a fast display keeps interpolating
}

// ---- Font -----------------------------------------------------------------

TEST(every_menu_label_has_glyphs_including_the_ampersand)
{
    CHECK(has_glyph('&'));
    for (DisplayMode m : {DisplayMode::Vector, DisplayMode::CrtColor, DisplayMode::CrtBw}) {
        for (int it = 0; it <= int(TitleItem::Steering); ++it) {
            const std::string s = App::item_label(TitleItem(it), true, m);
            for (char c : s) CHECK(c == ' ' || has_glyph(c));
        }
    }
    CHECK(std::string(App::item_label(TitleItem::Display, true, DisplayMode::CrtBw)).find('&') != std::string::npos);
}

// ---- Resume grace ---------------------------------------------------------

TEST(resume_holds_the_field_for_a_moment)
{
    App app(temp_dir("resume"), 16.0 / 10);
    app.start_game();
    Pad none;
    for (int i = 0; i < 200; ++i) app.tick(none);
    Pad pause;
    pause.pause = true;
    app.tick(pause);
    CHECK(app.screen() == Screen::Pause);
    app.tick(none);
    Pad ok;
    ok.confirm = true;  // RESUME is the first item
    app.tick(ok);
    CHECK(app.screen() == Screen::Play);
    CHECK(app.resume_hold() > 0.0);
    const double t = app.game()->play_time();
    app.tick(none);
    CHECK(app.game()->play_time() == t);  // frozen under READY
    for (int i = 0; i < int(kResumeGrace * 60) + 2; ++i) app.tick(none);
    CHECK(app.resume_hold() == 0.0);
    app.tick(none);
    CHECK(app.game()->play_time() > t);
}

// ---- Drawing between steps reuses its buffer ------------------------------

TEST(interpolate_into_matches_interpolated)
{
    Game g(1440, 900, 70);
    for (int i = 0; i < 300; ++i) g.step(autopilot(g, i * kStep));
    Game a = g.interpolated(0.37);
    Game b(1440, 900, 1);
    g.interpolate_into(b, 0.37);
    CHECK(a.ship().pos.x == b.ship().pos.x && a.ship().pos.y == b.ship().pos.y);
    CHECK(a.enemies().size() == b.enemies().size());
    for (size_t i = 0; i < a.enemies().size(); ++i) CHECK(a.enemies()[i].pos.x == b.enemies()[i].pos.x);
}

TEST_MAIN()

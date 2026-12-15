// SPDX-License-Identifier: GPL-3.0-or-later
// The retro-arcade rules: graze, accuracy bonus, split-family combo, rare
// extra-life crate, rest beat, new-enemy callouts, shake, debris and the
// effects (afterglow, calm mode) on top of the drawing.
#include "app.hpp"
#include "check.hpp"
#include "draw.hpp"

#include <algorithm>
#include <cairo.h>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <vector>

using namespace space;

static Game playing(uint64_t seed)
{
    Game g(1440, 900, seed);
    g.set_phase(Phase::Playing);
    g.clear_enemies();
    return g;
}

static bool has_event(const Game &g, Event e) { return std::find(g.events().begin(), g.events().end(), e) != g.events().end(); }

static std::vector<size_t> alive_indices(const Game &g)
{
    std::vector<size_t> v;
    for (size_t i = 0; i < g.enemies().size(); ++i) {
        if (g.enemies()[i].alive) v.push_back(i);
    }
    return v;
}

// ---- scoring and bonus logic ----

TEST(accuracy_bonus_tiers)
{
    CHECK(accuracy_percent(0, 0) == 0);
    CHECK(accuracy_percent(10, 9) == 90);
    CHECK(accuracy_percent(10, 15) == 100);  // never above 100
    CHECK(accuracy_bonus(7, 7) == 0);        // too few shots to judge
    CHECK(accuracy_bonus(10, 4) == 0);
    CHECK(accuracy_bonus(20, 9) == 250);   // 45% now pays (was 50%, B5)
    CHECK(accuracy_bonus(10, 5) == 250);
    CHECK(accuracy_bonus(20, 13) == 500);
    CHECK(accuracy_bonus(20, 16) == 1000);
    CHECK(accuracy_bonus(100, 100) == 1000);
}

TEST(wave_clear_pays_wave_and_accuracy_bonus)
{
    Game g = playing(11);
    g.set_wave_tally(20, 17);  // 85%
    const long before = g.score();
    g.step(Input{});  // no enemies left: the wave is cleared
    CHECK(g.phase() == Phase::Rest);
    CHECK(g.tally().wave == 1);
    CHECK(g.tally().percent == 85);
    CHECK(g.tally().wave_bonus == 100);
    CHECK(g.tally().accuracy_bonus == 1000);
    CHECK(g.score() == before + 100 + 1000);
    CHECK(has_event(g, Event::WaveClear));
    CHECK(has_event(g, Event::Bonus));
}

TEST(sloppy_wave_gets_no_accuracy_bonus)
{
    Game g = playing(12);
    g.set_wave_tally(30, 9);
    const long before = g.score();
    g.step(Input{});
    CHECK(g.tally().accuracy_bonus == 0);
    CHECK(g.score() == before + 100);
    CHECK(!has_event(g, Event::Bonus));
}

TEST(shots_are_counted_per_wave_while_playing)
{
    Game g = playing(13);
    g.add_enemy(g.make_enemy(Kind::Cube, 3, {100, 100}, {0, 0}));
    Input fire;
    fire.fire = true;
    g.step(fire);
    CHECK(g.shots() == 1);
    g.clear_enemies();
    g.step(Input{});  // clear: the tally records that one shot, none landed
    CHECK(g.tally().shots == 1);
    CHECK(g.tally().hits == 0);
    CHECK(g.tally().percent == 0);
}

// ---- graze ----

TEST(graze_pays_once_for_a_close_pass)
{
    Game g = playing(21);
    const Vec2 c = g.ship().pos;
    const double touch = kShipRadius * 0.85 + kind_radius(Kind::Cube, 1) * 0.85;
    g.add_enemy(g.make_enemy(Kind::Cube, 1, {c.x + touch + kGrazeBand * 0.5, c.y}, {0, 0}));
    const long before = g.score();
    g.step(Input{});
    CHECK(g.score() == before + kGrazePoints);
    CHECK(has_event(g, Event::Graze));
    CHECK(g.popups().size() == 1);
    CHECK(g.popups()[0].kind == PopupKind::Graze);
    for (int i = 0; i < 30; ++i) g.step(Input{});
    CHECK(g.score() == before + kGrazePoints);  // not again for the same enemy
    CHECK(g.graze_total() == kGrazePoints);
}

TEST(graze_needs_a_near_miss_not_a_touch_or_a_far_pass)
{
    Game g = playing(22);
    const Vec2 c = g.ship().pos;
    g.add_enemy(g.make_enemy(Kind::Cube, 1, {c.x + 200, c.y}, {0, 0}));  // distant
    g.step(Input{});
    CHECK(g.score() == 0);
    Game h = playing(23);
    h.add_enemy(h.make_enemy(Kind::Cube, 3, {c.x + 20, c.y}, {0, 0}));  // touching: that is a collision
    h.step(Input{});
    CHECK(h.graze_total() == 0);
    CHECK(h.phase() == Phase::Dying);
}

TEST(graze_ignores_shield_respawn_hunters_crates_and_split_pieces)
{
    const double touch = kShipRadius * 0.85 + kind_radius(Kind::Cube, 1) * 0.85;
    {
        Game g = playing(24);
        const Vec2 c = g.ship().pos;
        g.add_enemy(g.make_enemy(Kind::Cube, 1, {c.x + touch + 8, c.y}, {0, 0}));
        Input sh;
        sh.shield = true;
        g.step(sh);
        CHECK(g.graze_total() == 0);  // shielding is safe, no bonus
    }
    {
        Game g = playing(25);
        const Vec2 c = g.ship().pos;
        g.set_invulnerable(2.0);
        g.add_enemy(g.make_enemy(Kind::Cube, 1, {c.x + touch + 8, c.y}, {0, 0}));
        g.step(Input{});
        CHECK(g.graze_total() == 0);  // respawn protection cannot be farmed
    }
    {
        Game g = playing(26);
        const Vec2 c = g.ship().pos;
        g.add_enemy(g.make_enemy(Kind::Dart, 1, {c.x + kind_radius(Kind::Dart, 1) * 0.85 + 12 + 14 * 0.85, c.y}, {0, 0}));
        g.add_enemy(g.make_enemy(Kind::Crate, 1, {c.x - 40, c.y}, {0, 0}));
        g.step(Input{});
        CHECK(g.graze_total() == 0);  // hunters and crates do not graze
    }
    {
        Game g = playing(27);
        g.add_enemy(g.make_enemy(Kind::Cube, 3, {g.ship().pos.x + 90, g.ship().pos.y}, {0, 0}));
        g.destroy_enemy(0);
        for (const auto &e : g.enemies()) {
            if (e.alive) CHECK(e.grazed);
        }
    }
}

TEST(hostile_bullet_graze)
{
    Game g = playing(28);
    g.add_enemy(g.make_enemy(Kind::Cube, 3, {100, 100}, {0, 0}));  // keeps the wave going
    const Vec2 c = g.ship().pos;
    auto bullet = [&](double dy) {
        Bullet b;
        b.pos = {c.x + 40, c.y + dy};
        b.vel = {-300, 0};  // flies across, just under or over the ship
        b.life = 2.0;
        b.hostile = true;
        return b;
    };
    g.add_bullet(bullet(kShipRadius * 0.8 + kGrazeBand * 0.6));  // close but clear
    const long before = g.score();
    for (int i = 0; i < 40; ++i) g.step(Input{});
    CHECK(g.score() == before + kGrazePoints);  // paid once, not per frame
    CHECK(g.phase() == Phase::Playing);
    g.add_bullet(bullet(120));  // distant: nothing
    for (int i = 0; i < 40; ++i) g.step(Input{});
    CHECK(g.score() == before + kGrazePoints);
    Game h = playing(29);
    h.add_enemy(h.make_enemy(Kind::Cube, 3, {100, 100}, {0, 0}));
    Input sh;
    sh.shield = true;
    Bullet b = bullet(kShipRadius * 0.8 + kGrazeBand * 0.6);
    h.add_bullet(b);
    for (int i = 0; i < 40; ++i) h.step(sh);
    CHECK(h.graze_total() == 0);  // behind the shield: no bonus
}

// ---- split-family combo ----

TEST(combo_pays_when_both_pieces_die_together)
{
    Game g = playing(31);
    g.add_enemy(g.make_enemy(Kind::Cube, 3, {300, 300}, {50, 0}));
    g.destroy_enemy(0);
    CHECK(g.score() == 20);
    g.destroy_enemy(1);
    CHECK(g.score() == 20 + 50);
    g.destroy_enemy(2);
    CHECK(g.score() == 20 + 50 + 50 + kComboBase);  // both halves: chain 1
    CHECK(g.chain() == 1);
    CHECK(has_event(g, Event::Combo));
    CHECK(!g.popups().empty());
    CHECK(g.popups().back().kind == PopupKind::Combo);
    CHECK(g.popups().back().value == kComboBase);
}

TEST(combo_chain_climbs_and_caps)
{
    Game g = playing(32);
    g.add_enemy(g.make_enemy(Kind::Frame, 3, {300, 300}, {30, 0}));
    g.destroy_enemy(0);
    long expect = kind_points(Kind::Frame, 3);
    // Kill the whole family tree, always both halves together.
    int pairs = 0;
    for (int guard = 0; guard < 50; ++guard) {
        auto idx = alive_indices(g);
        if (idx.size() < 2) break;
        const Enemy a = g.enemies()[idx[0]], b = g.enemies()[idx[1]];
        if (a.family != b.family || a.family == 0) break;
        g.destroy_enemy(idx[0]);
        expect += kind_points(a.kind, a.size);
        g.destroy_enemy(idx[1]);
        expect += kind_points(b.kind, b.size);
        ++pairs;
        expect += kComboBase * std::min(pairs, kMaxChain);
        CHECK(g.chain() == std::min(pairs, kMaxChain));
    }
    CHECK(pairs >= 2);
    CHECK(g.score() >= expect);
}

TEST(combo_needs_the_second_piece_in_time)
{
    Game g = playing(33);
    g.add_enemy(g.make_enemy(Kind::Cube, 3, {200, 200}, {20, 0}));
    g.destroy_enemy(0);
    const long after_parent = g.score();
    auto idx = alive_indices(g);
    CHECK(idx.size() == 2);
    g.destroy_enemy(idx[0]);
    for (int i = 0; i < int((kComboWindow + 0.3) / kStep); ++i) g.step(Input{});
    idx = alive_indices(g);
    // The other half may have split further; find its sibling by family.
    size_t sibling = size_t(-1);
    for (size_t i : idx) {
        if (g.enemies()[i].size == 2) sibling = i;
    }
    CHECK(sibling != size_t(-1));
    const long before = g.score();
    g.destroy_enemy(sibling);
    CHECK(g.score() == before + 50);  // just the points, no bonus
    CHECK(g.chain() == 0);
    (void)after_parent;
}

TEST(combo_chain_resets_after_a_pause)
{
    Game g = playing(34);
    g.add_enemy(g.make_enemy(Kind::Spiker, 2, {300, 300}, {0, 0}));
    g.destroy_enemy(0);  // three shards
    auto idx = alive_indices(g);
    CHECK(idx.size() == 3);
    for (size_t i : idx) g.destroy_enemy(i);
    CHECK(g.chain() == 1);
    CHECK(g.score() == 60 + 3 * 120 + kComboBase);
    for (int i = 0; i < int((kChainWindow + 0.5) / kStep); ++i) g.step(Input{});
    g.clear_enemies();
    g.add_enemy(g.make_enemy(Kind::Hex, 2, {300, 300}, {0, 0}));
    g.destroy_enemy(0);
    for (size_t i : alive_indices(g)) g.destroy_enemy(i);
    CHECK(g.chain() == 1);  // fresh chain, not 2
}

// ---- rare extra-life crate ----

TEST(life_crate_chance_is_rare_and_waits_for_wave_three)
{
    CHECK(life_crate_chance(1) == 0.0);
    CHECK(life_crate_chance(2) == 0.0);
    CHECK(life_crate_chance(3) > 0.0);
    CHECK(life_crate_chance(3) <= 0.1);
    CHECK(life_crate_chance(50) <= 0.15);
    CHECK(life_crate_chance(10) > life_crate_chance(3));
}

TEST(crate_odds_match_the_chance)
{
    Game g(1440, 900, 77);
    g.start_wave(5);
    int gold = 0;
    const int n = 4000;
    for (int i = 0; i < n; ++i) {
        g.clear_enemies();
        g.spawn_crate();
        CHECK(g.enemies().size() == 1);
        if (g.enemies()[0].size >= 2) ++gold;
    }
    const double p = life_crate_chance(5);
    CHECK(gold > n * p * 0.75);
    CHECK(gold < n * p * 1.25);

    Game early(1440, 900, 78);
    early.start_wave(2);
    int gold2 = 0;
    for (int i = 0; i < 1500; ++i) {
        early.clear_enemies();
        early.spawn_crate();
        if (early.enemies()[0].size >= 2) ++gold2;
    }
    CHECK(gold2 == 0);
}

TEST(gold_crate_gives_a_ship_but_not_past_the_cap)
{
    Game g = playing(41);
    g.add_enemy(g.make_enemy(Kind::Crate, 2, {600, 600}, {0, 0}));
    CHECK(g.enemies_left() == 0);
    const int lives = g.lives();
    g.destroy_enemy(0);
    CHECK(g.lives() == lives + 1);
    CHECK(has_event(g, Event::ExtraLife));
    CHECK(g.score() == 500);
    CHECK(g.popups().back().kind == PopupKind::Life);
    // Full of ships: the crate pays points instead (and gold ones still come).
    Game f = playing(42);
    for (int i = 0; i < 12; ++i) f.add_score(kExtraLifeEvery);
    CHECK(f.lives() == kMaxLives);
    f.clear_enemies();
    f.add_enemy(f.make_enemy(Kind::Crate, 2, {600, 600}, {0, 0}));
    const long before = f.score();
    f.destroy_enemy(0);
    CHECK(f.lives() == kMaxLives);
    // 500 for the crate and the ship paid as points (which can itself cross a
    // threshold and bank another one).
    CHECK(f.score() - before - 500 >= kLifeAtCapPoints && (f.score() - before - 500) % kLifeAtCapPoints == 0);
    CHECK(has_event(f, Event::LifeBanked));
    f.start_wave(8);
    int gold = 0;
    for (int i = 0; i < 300; ++i) {
        f.clear_enemies();
        f.spawn_crate();
        gold += f.enemies()[0].size >= 2;
    }
    CHECK(gold > 0 && gold < 100);
}

TEST(first_crate_shows_a_tip_once)
{
    Game g(1440, 900, 79);
    g.start_wave(2);
    g.clear_enemies();
    g.spawn_crate();
    CHECK(g.tip() == 1 || g.tip() == 2);
    for (int i = 0; i < int((kCrateTip + 0.2) / kStep); ++i) g.step(Input{});
    CHECK(g.tip() == 0);
    g.clear_enemies();
    g.spawn_crate();
    CHECK(g.tip() == 0 || g.tip() == 2);  // only a first gold crate can raise it again
}

// ---- rest beat, warp, callouts ----

TEST(rest_beat_timing_and_safety)
{
    Game g = playing(51);
    g.step(Input{});
    CHECK(g.phase() == Phase::Rest);
    CHECK(g.wave() == 1);
    CHECK(g.enemies().empty());
    // No hostile fire carries over, and nothing can hurt the ship during the beat.
    for (const auto &b : g.bullets()) CHECK(!b.hostile);
    int steps = 0;
    while (g.phase() == Phase::Rest && steps < 600) {
        g.step(Input{});
        ++steps;
    }
    CHECK(std::abs(steps * kStep - kRestTime) < 3 * kStep);
    CHECK(g.phase() == Phase::WaveIntro);
    CHECK(g.wave() == 2);
    CHECK(g.lives() == kStartLives);
}

TEST(rest_beat_does_not_stop_the_ship)
{
    Game g = playing(52);
    g.step(Input{});
    CHECK(g.phase() == Phase::Rest);
    Input in;
    in.thrust = true;
    in.turn = 1.0;
    const double a0 = g.ship().angle;
    for (int i = 0; i < 20; ++i) g.step(in);
    CHECK(g.ship().angle > a0 + 0.5);
    CHECK(length(g.ship().vel) > 10);
}

TEST(warp_builds_in_the_rest_and_fades_in_the_intro)
{
    Game g = playing(53);
    CHECK(g.warp() == 0.0);
    g.step(Input{});
    CHECK(g.phase() == Phase::Rest);
    double peak_rest = 0;
    while (g.phase() == Phase::Rest) {
        peak_rest = std::max(peak_rest, g.warp());
        g.step(Input{});
    }
    CHECK(peak_rest > 0.8);
    CHECK(g.phase() == Phase::WaveIntro);
    CHECK(g.warp() > 0.8);  // continuous across the boundary
    for (int i = 0; i < 90; ++i) g.step(Input{});
    CHECK(g.warp() == 0.0);
    Game first(1440, 900, 54);  // the very first wave has no warp
    CHECK(first.warp() == 0.0);
    for (int i = 0; i < 125; ++i) first.step(Input{});
    CHECK(first.phase() == Phase::Playing);
    CHECK(first.warp() == 0.0);
}

TEST(new_enemy_callouts_name_each_kind_once)
{
    Game g(1440, 900, 61);
    CHECK(g.new_kinds().empty());  // wave 1: only the cubes you already know
    g.start_wave(2);
    // Frame, and the first slow-firing Prism (kFirstPrismWave: a shooter well before the first boss).
    static_assert(kFirstPrismWave == 2, "update this callout test with the prism wave");
    CHECK(g.new_kinds().size() == 2);
    CHECK(g.new_kinds()[0] == Kind::Frame && g.new_kinds()[1] == Kind::Prism);
    g.start_wave(2);
    CHECK(g.new_kinds().empty());  // seen already
    g.start_wave(3);
    CHECK(g.new_kinds().size() == 1 && g.new_kinds()[0] == Kind::Spiker);
    g.start_wave(6);
    CHECK(g.new_kinds().size() == 2);  // Hex and Gyro arrive together
    CHECK(g.new_kinds()[0] == Kind::Hex && g.new_kinds()[1] == Kind::Gyro);
    g.start_wave(7);
    CHECK(g.new_kinds().empty());
}

// ---- shake, debris, sparks ----

TEST(shake_kicks_on_hits_and_decays_on_its_own)
{
    Game g = playing(71);
    CHECK(g.shake() == 0.0);
    g.add_enemy(g.make_enemy(Kind::Cube, 3, {300, 300}, {0, 0}));
    g.destroy_enemy(0);
    const double hit = g.shake();
    CHECK(hit > 0.2 && hit < 0.6);
    g.lose_ship();
    CHECK(g.shake() > 0.9);
    CHECK(g.shake() <= 1.0);  // capped
    for (int i = 0; i < int(1.2 / kStep); ++i) g.step(Input{});
    CHECK(g.shake() == 0.0);
}

TEST(smaller_hits_shake_less)
{
    Game g = playing(72);
    g.add_enemy(g.make_enemy(Kind::Cube, 1, {300, 300}, {0, 0}));
    g.destroy_enemy(0);
    const double small = g.shake();
    Game h = playing(73);
    h.add_enemy(h.make_enemy(Kind::Cube, 3, {300, 300}, {0, 0}));
    h.destroy_enemy(0);
    CHECK(small > 0.0);
    CHECK(small < h.shake());
}

TEST(explosions_throw_long_line_debris_that_fades)
{
    Game g = playing(74);
    g.add_enemy(g.make_enemy(Kind::Cube, 3, {300, 300}, {0, 0}));
    g.destroy_enemy(0);
    CHECK(g.debris().size() >= 5);
    for (const auto &d : g.debris()) CHECK(d.len > 20);  // longer than the short sparks
    const size_t n = g.debris().size();
    g.lose_ship();
    CHECK(g.debris().size() > n + 8);
    for (int i = 0; i < 60 * 4; ++i) g.step(Input{});
    CHECK(g.debris().empty());
}

TEST(shot_hits_make_sparks_that_end)
{
    Game g = playing(75);
    g.add_enemy(g.make_enemy(Kind::Cube, 3, {g.ship().pos.x, g.ship().pos.y - 120}, {0, 0}));
    Input fire;
    fire.fire = true;
    bool saw = false;
    for (int i = 0; i < 90 && !saw; ++i) {
        g.step(i == 0 ? fire : Input{});
        saw = !g.sparks().empty();
    }
    CHECK(saw);
    for (int i = 0; i < 30; ++i) g.step(Input{});
    CHECK(g.sparks().empty());
}

TEST(popups_rise_and_expire)
{
    Game g = playing(76);
    const Vec2 c = g.ship().pos;
    g.add_enemy(g.make_enemy(Kind::Cube, 1, {c.x + 36, c.y}, {0, 0}));
    g.step(Input{});
    CHECK(g.popups().size() == 1);
    const double y0 = g.popups()[0].pos.y;
    for (int i = 0; i < 10; ++i) g.step(Input{});
    CHECK(g.popups()[0].pos.y < y0);
    for (int i = 0; i < 70; ++i) g.step(Input{});
    CHECK(g.popups().empty());
}

TEST(respawn_gives_a_safe_window)
{
    Game g = playing(77);
    g.add_enemy(g.make_enemy(Kind::Cube, 3, {100, 100}, {0, 0}));
    g.set_invulnerable(0);
    g.lose_ship();
    int guard = 0;
    while (g.phase() != Phase::Playing && guard++ < 1000) g.step(Input{});
    CHECK(g.phase() == Phase::Playing);
    CHECK(g.invulnerable() > 2.0);
    for (int i = 0; i < int(3.0 / kStep); ++i) g.step(Input{});
    CHECK(g.invulnerable() == 0.0);
}

// ---- accessibility toggle ----

TEST(motion_fx_setting_defaults_on_toggles_and_persists)
{
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "lunduke-space-test-fx";
    fs::remove_all(dir);
    fs::create_directories(dir);
    {
        App app(dir.string(), 1.6);
        CHECK(app.motion_fx());
        app.set_motion_fx(false);
    }
    {
        App app(dir.string(), 1.6);
        CHECK(!app.motion_fx());
        CHECK(std::string(App::item_label(TitleItem::Effects, false, DisplayMode::Vector, app.motion_fx())) == "SHAKE/FLICKER: OFF");
        app.toggle_motion_fx();
    }
    {
        App app(dir.string(), 1.6);
        CHECK(app.motion_fx());
        CHECK(std::string(App::item_label(TitleItem::Effects, false, DisplayMode::Vector, true)) == "SHAKE/FLICKER: ON");
    }
    fs::remove_all(dir);
}

TEST(title_menu_toggles_motion_fx)
{
    App app("", 1.6);
    Pad down;
    down.down = true;
    for (int i = 0; i < 3; ++i) app.tick(down);
    Pad ok;
    ok.confirm = true;
    app.tick(ok);  // OPTIONS
    app.tick(down);
    CHECK(app.option_items()[size_t(app.option_index())] == TitleItem::Effects);
    app.tick(ok);
    CHECK(!app.motion_fx());
    Pad right;
    right.right = true;
    app.tick(right);
    CHECK(app.motion_fx());
}

// ---- drawing: calm mode, flicker, afterglow, CRT on top ----

static cairo_surface_t *paint_game(const App &app, int w, int h, int frame, double t, Afterglow *ag = nullptr)
{
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    cairo_t *cr = cairo_create(s);
    DrawOptions o;
    o.time = t;
    o.frame = frame;
    o.afterglow = ag;
    draw_app(cr, w, h, app, o);
    cairo_destroy(cr);
    cairo_surface_flush(s);
    return s;
}

static bool same_pixels(cairo_surface_t *a, cairo_surface_t *b)
{
    const int h = cairo_image_surface_get_height(a), stride = cairo_image_surface_get_stride(a);
    return std::memcmp(cairo_image_surface_get_data(a), cairo_image_surface_get_data(b), size_t(stride) * size_t(h)) == 0;
}

static App busy_app(bool fx)
{
    App app("", 16.0 / 9.0);
    app.set_motion_fx(fx);
    app.start_game();
    Game *g = app.game_mut();
    g->start_wave(6);
    for (int i = 0; i < 60 * 3; ++i) {
        Pad p;
        p.game = autopilot(*app.game(), i * kStep);
        app.tick(p);
    }
    return app;
}

TEST(calm_mode_holds_every_frame_steady)
{
    App calm = busy_app(false);
    // Same game state, same time, only the frame counter differs: no flicker, no jitter.
    cairo_surface_t *a = paint_game(calm, 640, 360, 10, 5.0);
    cairo_surface_t *b = paint_game(calm, 640, 360, 11, 5.0);
    cairo_surface_t *c = paint_game(calm, 640, 360, 200, 5.0);
    CHECK(same_pixels(a, b));
    CHECK(same_pixels(a, c));
    cairo_surface_destroy(a);
    cairo_surface_destroy(b);
    cairo_surface_destroy(c);
    // With motion effects on, the picture shimmers between frames (at 30 Hz).
    App lively = busy_app(true);
    cairo_surface_t *d = paint_game(lively, 640, 360, 10, 5.0);
    cairo_surface_t *e = paint_game(lively, 640, 360, 12, 5.0);
    cairo_surface_t *f = paint_game(lively, 640, 360, 10, 5.0);
    CHECK(!same_pixels(d, e));
    CHECK(same_pixels(d, f));  // deterministic for a given frame
    cairo_surface_destroy(d);
    cairo_surface_destroy(e);
    cairo_surface_destroy(f);
}

TEST(calm_mode_stops_screen_shake)
{
    for (int fx = 0; fx < 2; ++fx) {
        App app("", 16.0 / 9.0);
        app.set_motion_fx(fx != 0);
        app.start_game();
        Game *g = app.game_mut();
        g->add_shake(1.0);
        // Two paints at different times of the same shaking state.
        cairo_surface_t *a = paint_game(app, 400, 225, 4, 5.00);
        cairo_surface_t *b = paint_game(app, 400, 225, 4, 5.07);
        // Stars twinkle with time, so compare only that shake is the difference we expect: with
        // shake off the two frames differ by twinkle only (tiny); with it on they differ a lot more.
        long diff = 0;
        const int n = cairo_image_surface_get_stride(a) * 225;
        for (int i = 0; i < n; ++i) diff += std::abs(int(cairo_image_surface_get_data(a)[i]) - int(cairo_image_surface_get_data(b)[i]));
        if (fx == 0) CHECK(diff < 20000);
        else CHECK(diff > 20000);
        cairo_surface_destroy(a);
        cairo_surface_destroy(b);
    }
}

TEST(crt_flicker_off_is_steady_across_frames)
{
    const int w = 96, h = 72;
    std::vector<uint32_t> a(size_t(w) * h, 0xFF406080u), b = a, c = a;
    crt_apply(reinterpret_cast<uint8_t *>(a.data()), w * 4, w, h, DisplayMode::CrtColor, 10, false);
    crt_apply(reinterpret_cast<uint8_t *>(b.data()), w * 4, w, h, DisplayMode::CrtColor, 11, false);
    CHECK(a == b);
    std::vector<uint32_t> d(size_t(w) * h, 0xFF406080u), e = d;
    crt_apply(reinterpret_cast<uint8_t *>(d.data()), w * 4, w, h, DisplayMode::CrtColor, 10, true);
    crt_apply(reinterpret_cast<uint8_t *>(e.data()), w * 4, w, h, DisplayMode::CrtColor, 11, true);
    CHECK(d != e);
    (void)c;
}

TEST(afterglow_fades_a_trail_and_never_brightens)
{
    const int w = 64, h = 32;
    Afterglow ag(0.055);
    std::vector<uint32_t> frame(size_t(w) * h, 0xFF000000u);
    frame[10 * w + 20] = 0xFFFFFFFFu;
    auto apply = [&](std::vector<uint32_t> &f) { ag.apply(reinterpret_cast<uint8_t *>(f.data()), w * 4, w, h, 1.0 / 60.0); };
    auto first = frame;
    apply(first);  // the first frame primes the buffer unchanged
    CHECK(first == frame);
    std::vector<uint32_t> blank(size_t(w) * h, 0xFF000000u);
    auto next = blank;
    apply(next);
    const unsigned g1 = (next[10 * w + 20] >> 8) & 255;
    CHECK(g1 > 100 && g1 < 220);  // a fading ghost of the bright pixel
    auto next2 = blank;
    apply(next2);
    const unsigned g2 = (next2[10 * w + 20] >> 8) & 255;
    CHECK(g2 < g1);
    for (int i = 0; i < 40; ++i) {
        auto f = blank;
        apply(f);
    }
    auto last = blank;
    apply(last);
    CHECK(last[10 * w + 20] == 0xFF000000u);  // gone for good
    // A brighter new pixel is never dimmed by the old one.
    auto bright = blank;
    bright[10 * w + 20] = 0xFF808080u;
    apply(bright);
    CHECK(((bright[10 * w + 20] >> 8) & 255) == 0x80);
    // A different size starts fresh.
    Afterglow other;
    std::vector<uint32_t> small(size_t(16) * 16, 0xFF00FF00u);
    other.apply(reinterpret_cast<uint8_t *>(small.data()), 64, 16, 16, 1.0 / 60.0);
    std::vector<uint32_t> big(size_t(32) * 16, 0xFF000000u);
    other.apply(reinterpret_cast<uint8_t *>(big.data()), 128, 32, 16, 1.0 / 60.0);
    CHECK(big[0] == 0xFF000000u);
}

TEST(effects_draw_on_top_of_the_crt_modes)
{
    for (int mode = 0; mode < 3; ++mode) {
        App app = busy_app(true);
        app.set_display(DisplayMode(mode));
        Afterglow ag;
        cairo_surface_t *a = paint_game(app, 640, 360, 20, 5.0, &ag);
        cairo_surface_t *b = paint_game(app, 640, 360, 21, 5.02, &ag);
        long lit = 0;
        const uint32_t *px = reinterpret_cast<const uint32_t *>(cairo_image_surface_get_data(b));
        for (int i = 0; i < 640 * 360; ++i) lit += (px[i] & 0xffffff) != 0;
        CHECK(lit > 1000);
        cairo_surface_destroy(a);
        cairo_surface_destroy(b);
    }
}

TEST(every_new_visual_draws_without_error)
{
    // Rest tally, wave intro with callouts, gold crate, crackle, popups: all paint.
    App app("", 16.0 / 9.0);
    app.start_game();
    Game *g = app.game_mut();
    g->start_wave(6);
    g->set_wave_tally(20, 18);
    for (int i = 0; i < 90; ++i) app.tick(Pad{});  // through the intro (callouts)
    g->clear_enemies();
    g->spawn_crate();
    g->add_enemy(g->make_enemy(Kind::Crate, 2, {900, 300}, {0, 0}));
    Pad shield;
    shield.game.shield = true;
    for (int i = 0; i < 60; ++i) app.tick(shield);
    for (int i = 0; i < 20; ++i) {
        cairo_surface_t *s = paint_game(app, 800, 450, i, 3.0 + i * 0.016);
        CHECK(cairo_surface_status(s) == CAIRO_STATUS_SUCCESS);
        cairo_surface_destroy(s);
    }
    g->clear_enemies();
    for (int i = 0; i < 6; ++i) app.tick(Pad{});  // rest beat
    for (int i = 0; i < 40; ++i) {
        cairo_surface_t *s = paint_game(app, 800, 450, i, 4.0 + i * 0.016);
        CHECK(cairo_surface_status(s) == CAIRO_STATUS_SUCCESS);
        cairo_surface_destroy(s);
    }
    CHECK(g->phase() == Phase::Rest || g->phase() == Phase::WaveIntro);
}

// Dec 14 test pass, group 5 (G1, G2).
static long count_shots(Game &g, bool held, double secs, long *dry)
{
    long shots = 0;
    for (int i = 0; i < int(secs * 60 + 0.5); ++i) {
        g.set_invulnerable(5);
        Input in;
        in.fire = held || i % 2 == 0;  // held, or a tap every other step
        g.step(in);
        for (Event e : g.events()) {
            if (e == Event::PlayerShot) ++shots;
            if (e == Event::DryFire && dry) ++*dry;
        }
    }
    return shots;
}

TEST(tap_and_hold_share_one_fire_gap)
{
    Game a = playing(5), b = playing(5);
    const long held = count_shots(a, true, 0.6, nullptr);
    const long tapped = count_shots(b, false, 0.6, nullptr);
    CHECK(held == tapped);
    CHECK(held >= 4);
}

TEST(dry_fire_click_only_on_a_fresh_press)
{
    Game h = playing(6);
    long dry_held = 0;
    count_shots(h, true, 2.0, &dry_held);
    CHECK(dry_held <= 1);  // only the press that started the hold
    Game t = playing(6);
    long dry_taps = 0;
    count_shots(t, false, 2.0, &dry_taps);
    CHECK(dry_taps > dry_held);  // each fresh press with every shot out clicks
}

TEST_MAIN()

TEST(afterglow_block_skip_matches_the_plain_formula)
{
    // Width 70 is not a multiple of 16 pixels, so the tail loop runs too; rows have
    // blank stretches (skipped blocks) and busy stretches.
    const int w = 70, h = 9;
    Afterglow ag(0.055);
    std::vector<uint32_t> ref(size_t(w) * h, 0xFF000000u);  // what the buffer should hold
    uint32_t seed = 12345;
    auto rnd = [&]() { seed = seed * 1664525u + 1013904223u; return seed >> 8; };
    const unsigned k = unsigned(std::exp(-(1.0 / 60.0) / 0.055) * 256.0);
    for (int frame = 0; frame < 30; ++frame) {
        std::vector<uint32_t> f(size_t(w) * h, 0xFF000000u);
        if (frame % 5 != 4) {
            for (int n = 0; n < 12; ++n) {
                const int x = int(rnd() % unsigned(w)), y = int(rnd() % unsigned(h));
                f[size_t(y) * w + x] = 0xFF000000u | (rnd() & 0xFFFFFFu);
            }
        }
        auto out = f;
        ag.apply(reinterpret_cast<uint8_t *>(out.data()), w * 4, w, h, 1.0 / 60.0);
        if (frame == 0) {
            ref = f;
            CHECK(out == f);
            continue;
        }
        for (size_t i = 0; i < f.size(); ++i) {
            uint32_t want = 0xFF000000u;
            for (int c = 0; c < 3; ++c) {
                const unsigned shift = unsigned(c) * 8;
                const unsigned decayed = (((ref[i] >> shift) & 255u) * k) >> 8;
                const unsigned cur = (f[i] >> shift) & 255u;
                want |= std::max(cur, decayed) << shift;
            }
            ref[i] = want;
            CHECK(out[i] == want);
        }
    }
}

TEST(popups_born_together_do_not_overlap)
{
    Game g = playing(31);
    g.add_enemy(g.make_enemy(Kind::Cube, 3, {900, 100}, {0, 0}));
    g.add_enemy(g.make_enemy(Kind::Frame, 2, {300, 600}, {0, 0}));
    g.destroy_enemy(1);
    const size_t first = g.enemies().size() - 2;
    g.destroy_enemy(first);
    g.destroy_enemy(first + 1);
    // A second combo right where the first one popped up must sit higher.
    g.add_enemy(g.make_enemy(Kind::Frame, 2, {300, 600}, {0, 0}));
    const size_t again = g.enemies().size() - 1;
    g.destroy_enemy(again);
    g.destroy_enemy(again + 1);
    g.destroy_enemy(again + 2);
    double lo = 1e9, hi = -1e9;
    int combos = 0;
    for (const auto &p : g.popups()) {
        if (p.kind != PopupKind::Combo) continue;
        ++combos;
        lo = std::min(lo, p.pos.y);
        hi = std::max(hi, p.pos.y);
    }
    CHECK(combos == 2);
    CHECK(hi - lo >= 20.0);
}

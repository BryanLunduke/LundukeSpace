// SPDX-License-Identifier: GPL-3.0-or-later
// Stage C: the engine plume and release flare, the shield lattice, the
// split-core flash, the XY beam renderer and the HUD spot-killer.
#include "app.hpp"
#include "check.hpp"
#include "draw.hpp"
#include "models.hpp"

#include <algorithm>
#include <cairo.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

using namespace space;

static bool has_event(const Game &g, Event e) { return std::find(g.events().begin(), g.events().end(), e) != g.events().end(); }

static Game playing(int wave = 3)
{
    Game g(1440, 900, 4242);
    g.start_wave(wave);
    g.set_phase(Phase::Playing);
    g.clear_enemies();
    g.set_invulnerable(0);
    // Keep one far-away target so the wave does not end.
    g.add_enemy(g.make_enemy(Kind::Cube, 3, {g.ship().pos.x + 600, g.ship().pos.y + 300}, {0, 0}));
    return g;
}

struct Frame {
    cairo_surface_t *s;
    Frame(int w, int h) : s(cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h)) {}
    ~Frame() { cairo_surface_destroy(s); }
    const unsigned char *data() const { return cairo_image_surface_get_data(s); }
    size_t bytes() const { return size_t(cairo_image_surface_get_stride(s)) * size_t(cairo_image_surface_get_height(s)); }
};

static void paint(Frame &f, const Game &g, DrawOptions o)
{
    cairo_t *cr = cairo_create(f.s);
    cairo_set_source_rgb(cr, 0, 0, 0);
    cairo_paint(cr);
    draw_game(cr, cairo_image_surface_get_width(f.s), cairo_image_surface_get_height(f.s), g, o, true);
    cairo_destroy(cr);
    cairo_surface_flush(f.s);
}

// Summed brightness in a box (pixels).
static double glow_in(const Frame &f, int x0, int y0, int x1, int y1)
{
    const int st = cairo_image_surface_get_stride(f.s);
    const int w = cairo_image_surface_get_width(f.s), h = cairo_image_surface_get_height(f.s);
    double n = 0;
    for (int y = std::max(0, y0); y < std::min(h, y1); ++y)
        for (int x = std::max(0, x0); x < std::min(w, x1); ++x) {
            const unsigned char *p = f.data() + y * st + x * 4;
            n += p[0] + p[1] + p[2];
        }
    return n;
}

static bool same(const Frame &a, const Frame &b) { return std::memcmp(a.data(), b.data(), a.bytes()) == 0; }

TEST(plume_eases_in_and_out_with_thrust)
{
    Game g = playing();
    CHECK(g.ship().plume == 0.0);
    Input in;
    in.thrust = true;
    g.step(in);
    CHECK(g.ship().plume > 0.0 && g.ship().plume < 1.0);
    for (int i = 0; i < 20; ++i) g.step(in);
    CHECK(g.ship().plume == 1.0);
    CHECK(g.ship().flare == 0.0);
    g.step(Input{});
    CHECK(g.ship().flare > 0.0 && g.ship().flare <= kFlareTime);  // release flare
    CHECK(g.ship().plume < 1.0);
    for (int i = 0; i < 30; ++i) g.step(Input{});
    CHECK(g.ship().plume == 0.0);
    CHECK(g.ship().flare == 0.0);
}

TEST(no_flare_from_a_tap)
{
    Game g = playing();
    Input in;
    in.thrust = true;
    g.step(in);  // one frame: the plume has barely lit
    g.step(Input{});
    CHECK(g.ship().flare == 0.0);
}

TEST(plume_and_flare_clear_when_the_ship_is_lost)
{
    Game g = playing();
    Input in;
    in.thrust = true;
    for (int i = 0; i < 20; ++i) g.step(in);
    g.lose_ship();
    g.step(in);
    CHECK(g.ship().plume == 0.0 && g.ship().flare == 0.0 && !g.ship().thrusting);
}

TEST(plume_draws_behind_the_ship_and_is_steady_without_motion)
{
    Game g = playing();
    Input in;
    in.thrust = true;
    for (int i = 0; i < 12; ++i) g.step(in);
    // Hold it still for a clean picture (the plume is drawn from the level, not the speed alone).
    Frame a(1280, 800), b(1280, 800), off(1280, 800);
    DrawOptions o;
    o.motion = false;
    o.time = 1.0;
    paint(a, g, o);
    o.time = 1.033;
    o.frame = 2;
    paint(b, g, o);
    {
        const double sc0 = 800.0 / 900.0;
        const int x0 = int(g.ship().pos.x * sc0 + (1280 - 1440 * sc0) / 2), y0 = int(g.ship().pos.y * sc0);
        CHECK(glow_in(a, x0 - 30, y0 - 30, x0 + 30, y0 + 50) == glow_in(b, x0 - 30, y0 - 30, x0 + 30, y0 + 50));  // calm: no flicker
    }
    // Behind the ship (nose up => the plume is below it).
    const double sc = 800.0 / 900.0;
    const int sx = int(g.ship().pos.x * sc + (1280 - 1440 * sc) / 2), sy = int(g.ship().pos.y * sc);
    const double lit_on = glow_in(a, sx - 12, sy + 17, sx + 12, sy + 42);
    Game g2 = playing();
    paint(off, g2, o);
    const int sx2 = int(g2.ship().pos.x * sc + (1280 - 1440 * sc) / 2), sy2 = int(g2.ship().pos.y * sc);
    const double lit_off = glow_in(off, sx2 - 12, sy2 + 17, sx2 + 12, sy2 + 42);
    CHECK(lit_on > lit_off * 1.5 + 1000);
    // With motion on the plume flickers frame to frame.
    o.motion = true;
    int differ = 0;
    Frame c(1280, 800), d(1280, 800);
    for (int k = 0; k < 6; ++k) {
        o.time = 1.0 + k * 0.033;
        o.frame = 10 + k;
        paint(c, g, o);
        o.time += 0.034;
        o.frame += 1;
        paint(d, g, o);
        const double sc1 = 800.0 / 900.0;
        const int x1 = int(g.ship().pos.x * sc1 + (1280 - 1440 * sc1) / 2), y1 = int(g.ship().pos.y * sc1);
        differ += glow_in(c, x1 - 30, y1 - 30, x1 + 30, y1 + 50) != glow_in(d, x1 - 30, y1 - 30, x1 + 30, y1 + 50);
    }
    CHECK(differ > 0);
}

TEST(shield_flash_on_a_hit_then_fades)
{
    Game g = playing();
    Input in;
    in.shield = true;
    g.step(in);
    CHECK(g.shield_on());
    CHECK(g.shield_flash() == 0.0);
    Bullet b;
    b.pos = g.ship().pos + Vec2{-40, 0};
    b.vel = {600, 0};
    b.life = 1.0;
    b.hostile = true;
    g.add_bullet(b);
    bool bumped = false;
    for (int i = 0; i < 10 && !bumped; ++i) {
        g.step(in);
        bumped = has_event(g, Event::ShieldBump);
    }
    CHECK(bumped);
    CHECK(g.shield_flash() == 1.0);
    for (int i = 0; i < 30; ++i) g.step(in);
    CHECK(g.shield_flash() == 0.0);
}

TEST(shield_lattice_is_drawn_while_the_shield_is_held)
{
    Game g = playing();
    Frame a(1280, 800), b(1280, 800);
    DrawOptions o;
    o.motion = false;
    paint(a, g, o);
    Input in;
    in.shield = true;
    g.step(in);
    paint(b, g, o);
    const double sc = 800.0 / 900.0;
    const int sx = int(g.ship().pos.x * sc + (1280 - 1440 * sc) / 2), sy = int(g.ship().pos.y * sc);
    // Inside the ring (radius 27 world) but off the ship's own lines: the cage.
    CHECK(glow_in(b, sx - 22, sy - 22, sx + 22, sy + 22) > glow_in(a, sx - 22, sy - 22, sx + 22, sy + 22) * 1.3);
    CHECK(lattice_model().edges.size() == 30);
}

TEST(split_flash_follows_the_children)
{
    Game g = playing();
    const Vec2 at = g.ship().pos + Vec2{250, -150};
    g.add_enemy(g.make_enemy(Kind::Cube, 3, at, {0, 0}));
    g.destroy_enemy(g.enemies().size() - 1);
    CHECK(g.split_flashes().size() == 1);
    const SplitFlash f = g.split_flashes()[0];
    CHECK(std::abs(length(f.dir[0]) - 1.0) < 1e-6 && std::abs(length(f.dir[1]) - 1.0) < 1e-6);
    CHECK(dot(f.dir[0], f.dir[1]) < 0.5);  // the halves fly apart
    // Small pieces do not split, so they make no flash.
    g.add_enemy(g.make_enemy(Kind::Cube, 1, at, {0, 0}));
    g.destroy_enemy(g.enemies().size() - 1);
    CHECK(g.split_flashes().size() == 1);
    Frame a(1280, 800);
    DrawOptions o;
    o.motion = false;
    g.step(Input{});
    paint(a, g, o);
    const double sc = 800.0 / 900.0;
    const int px = int(at.x * sc + (1280 - 1440 * sc) / 2), py = int(at.y * sc);
    CHECK(glow_in(a, px - 30, py - 30, px + 30, py + 30) > 20000);
    for (int i = 0; i < 20; ++i) g.step(Input{});
    CHECK(g.split_flashes().empty());
}

TEST(beam_classes_by_length)
{
    CHECK(beam_class(3, 4, 1.0) == 0);
    CHECK(beam_class(40, 0, 1.0) == 1);
    CHECK(beam_class(0, 200, 1.0) == 2);
    CHECK(beam_class(40, 0, 5.0) == 0);  // scales with the line unit
    CHECK(beam_class(200, 0, 2.0) == 1);
}

TEST(beam_brightens_corners_and_dims_long_spans)
{
    // One long horizontal span with a short stub at one end.
    App on("", 1.6), off("", 1.6);
    CHECK(on.beam());
    off.toggle_beam();
    CHECK(!off.beam());
    Game g = playing();
    g.clear_enemies();
    g.add_enemy(g.make_enemy(Kind::Cube, 3, g.ship().pos + Vec2{300, 0}, {0, 0}));
    Frame a(1280, 800), b(1280, 800);
    DrawOptions o;
    o.motion = false;
    o.beam = true;
    paint(a, g, o);
    o.beam = false;
    paint(b, g, o);
    CHECK(!same(a, b));
    // The SCORE digits are short strokes with many end points: hotter with the beam.
    CHECK(glow_in(a, 560, 20, 720, 70) > glow_in(b, 560, 20, 720, 70) * 1.03);
}

TEST(beam_setting_is_saved_and_in_the_menu)
{
    namespace fs = std::filesystem;
    const fs::path dirp = fs::temp_directory_path() / "lunduke-space-test-look";
    fs::remove_all(dirp);
    fs::create_directories(dirp);
    const std::string dir = dirp.string();
    {
        App app(dir, 1.6);
        CHECK(app.beam());
        CHECK(std::find(app.option_items().begin(), app.option_items().end(), TitleItem::Beam) != app.option_items().end());
        CHECK(std::string(App::item_label(TitleItem::Beam, false, DisplayMode::Vector, true, true)) == "BEAM: XY");
        CHECK(app.label(TitleItem::Beam) == "BEAM: XY");
        Pad down;
        down.down = true;
        while (app.title_items()[size_t(app.menu_index())] != TitleItem::Options) app.tick(down);
        Pad ok;
        ok.confirm = true;
        app.tick(ok);
        while (app.option_items()[size_t(app.option_index())] != TitleItem::Beam) app.tick(down);
        app.tick(ok);
        CHECK(!app.beam());
        CHECK(std::string(App::item_label(TitleItem::Beam, false, DisplayMode::Vector, true, false)) == "BEAM: FLAT");
    }
    {
        App app(dir, 1.6);
        CHECK(!app.beam());
        Pad right;
        right.right = true;
        Pad d;
        d.down = true;
        while (app.title_items()[size_t(app.menu_index())] != TitleItem::Options) app.tick(d);
        Pad ok;
        ok.confirm = true;
        app.tick(ok);
        while (app.option_items()[size_t(app.option_index())] != TitleItem::Beam) app.tick(d);
        app.tick(right);
        CHECK(app.beam());
    }
    fs::remove_all(dirp);
}

TEST(spot_killer_dims_stale_readouts)
{
    CHECK(spot_killer(0.0, 0.0, false) == 1.0);
    CHECK(spot_killer(1.9, 3.0, true) == 1.0);
    CHECK(std::abs(spot_killer(60.0, 0.0, false) - 0.55) < 1e-9);
    double prev = 1.0;
    for (double a = 0; a < 10; a += 0.25) {
        const double v = spot_killer(a, 0.0, false);
        CHECK(v <= prev + 1e-12);
        prev = v;
    }
    // Breathing stays gentle and only with motion.
    double lo = 1, hi = 0;
    for (double t = 0; t < 10; t += 0.1) {
        lo = std::min(lo, spot_killer(30.0, t, true));
        hi = std::max(hi, spot_killer(30.0, t, true));
        CHECK(spot_killer(30.0, t, false) == spot_killer(30.0, 0.0, false));
    }
    CHECK(hi - lo > 0.01 && hi - lo < 0.1);
    CHECK(lo > 0.45);
}

TEST(readout_ages_reset_on_change)
{
    Game g = playing();
    for (int i = 0; i < 300; ++i) g.step(Input{});
    CHECK(g.score_age() > 4.9);
    CHECK(g.lives_age() > 4.9);
    g.add_score(100);
    g.step(Input{});
    CHECK(g.score_age() < 0.05);
    CHECK(g.lives_age() > 4.9);
    g.lose_ship();
    g.step(Input{});
    CHECK(g.lives_age() < 0.05);
}

TEST(spot_killer_dims_the_hud_score)
{
    Game g = playing();
    g.add_score(1234);
    g.step(Input{});
    Frame fresh(1280, 800), stale(1280, 800);
    DrawOptions o;
    o.motion = false;
    paint(fresh, g, o);
    Game old = g;
    for (int i = 0; i < 600; ++i) old.step(Input{});
    if (old.score() == g.score()) {
        paint(stale, old, o);
        CHECK(glow_in(stale, 520, 0, 760, 75) < glow_in(fresh, 520, 0, 760, 75) * 0.8);
    } else {
        CHECK(false);
    }
}

TEST_MAIN()

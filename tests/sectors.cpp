// SPDX-License-Identifier: GPL-3.0-or-later
// Sectors: five-wave sectors with names, colour themes, a sector bonus,
// the letterboxed sector card and the skippable hyperspace tunnel.
#include "app.hpp"
#include "check.hpp"
#include "draw.hpp"

#include <algorithm>
#include <cairo.h>
#include <set>
#include <string>

using namespace space;

static bool has_event(const Game &g, Event e) { return std::find(g.events().begin(), g.events().end(), e) != g.events().end(); }

// Clear the current wave at once (Playing with no enemies) and step into the Rest.
static void clear_now(Game &g)
{
    g.set_phase(Phase::Playing);
    g.clear_enemies();
    g.step(Input{});
}

static void step_until(Game &g, Phase p, int limit = 2000)
{
    for (int i = 0; i < limit && g.phase() != p; ++i) g.step(Input{});
}

TEST(sector_numbering)
{
    CHECK(sector_of(1) == 1);
    CHECK(sector_of(5) == 1);
    CHECK(sector_of(6) == 2);
    CHECK(sector_of(10) == 2);
    CHECK(sector_of(11) == 3);
    CHECK(sector_of(0) == 1);  // defensive
    CHECK(wave_in_sector(1) == 1);
    CHECK(wave_in_sector(5) == 5);
    CHECK(wave_in_sector(6) == 1);
    CHECK(sector_start(1) && sector_start(6) && sector_start(11));
    CHECK(!sector_start(2) && !sector_start(5));
    CHECK(sector_end(5) && sector_end(10) && !sector_end(6) && !sector_end(4));
}

TEST(sector_names_and_themes)
{
    std::set<std::string> names;
    std::set<int> themes;
    for (int s = 1; s <= kThemeCount; ++s) {
        names.insert(sector_name(s));
        themes.insert(sector_theme(s));
        CHECK(!sector_name(s).empty());
    }
    CHECK(int(names.size()) == kThemeCount);
    CHECK(int(themes.size()) == kThemeCount);
    CHECK(sector_theme(1) == 0);  // sector 1 keeps the classic palette
    // A second lap reuses the theme but not the name.
    CHECK(sector_theme(kThemeCount + 1) == sector_theme(1));
    CHECK(sector_name(kThemeCount + 1) != sector_name(1));
    CHECK(sector_name(kThemeCount + 1).find(sector_name(1)) == 0);
    CHECK(sector_bonus(1) == 1000);
    CHECK(sector_bonus(3) == 3000);
}

TEST(sector_bonus_only_on_the_last_wave)
{
    Game g(1440, 900, 3);
    g.start_wave(4);
    long before = g.score();
    clear_now(g);
    CHECK(g.phase() == Phase::Rest);
    CHECK(g.tally().sector_bonus == 0);
    CHECK(g.score() - before == 400);  // wave bonus only (no shots fired)
    step_until(g, Phase::WaveIntro);
    CHECK(g.wave() == 5);

    before = g.score();
    clear_now(g);
    CHECK(g.phase() == Phase::Rest);
    CHECK(g.tally().sector == 1);
    CHECK(g.tally().sector_bonus == 1000);
    CHECK(g.score() - before == 500 + 1000);
    CHECK(has_event(g, Event::Bonus));
}

TEST(tunnel_follows_a_sector_clear)
{
    Game g(1440, 900, 4);
    g.start_wave(5);
    clear_now(g);
    int rest = 0;
    while (g.phase() == Phase::Rest && rest < 600) {
        g.step(Input{});
        ++rest;
    }
    CHECK(g.phase() == Phase::Tunnel);
    CHECK(has_event(g, Event::TunnelStart));
    CHECK(g.wave() == 5);
    CHECK(g.bullets().empty());
    CHECK(g.tunnel() >= 0.0 && g.tunnel() < 0.05);
    int n = 0;
    double last = -1;
    bool rising = true;
    while (g.phase() == Phase::Tunnel && n < 1000) {
        rising = rising && g.tunnel() >= last;
        last = g.tunnel();
        g.step(Input{});
        ++n;
    }
    CHECK(rising);
    CHECK(std::abs(n * kStep - kTunnelTime) < 3 * kStep);
    CHECK(g.phase() == Phase::WaveIntro);
    CHECK(g.wave() == 6);
    CHECK(g.sector() == 2);
    CHECK(!g.tunnel_skipped());
    CHECK(g.warp() > 0.8);  // the streaks carry on into the new sector's intro
}

TEST(ordinary_rest_has_no_tunnel)
{
    Game g(1440, 900, 5);
    g.start_wave(3);
    clear_now(g);
    for (int i = 0; i < int(kRestTime * 60) + 3; ++i) {
        CHECK(g.phase() != Phase::Tunnel);
        g.step(Input{});
    }
    CHECK(g.phase() == Phase::WaveIntro);
    CHECK(g.wave() == 4);
}

TEST(tunnel_is_skippable_with_fire_and_safe)
{
    Game g(1440, 900, 6);
    g.start_wave(10);
    clear_now(g);
    step_until(g, Phase::Tunnel);
    CHECK(g.phase() == Phase::Tunnel);
    const int lives = g.lives();
    Input fire;
    fire.fire = true;
    // A press straight away is ignored (it may be the held fire from the last wave).
    g.step(fire);
    g.step(Input{});
    CHECK(g.phase() == Phase::Tunnel);
    for (int i = 0; i < int(kTunnelSkipAfter * 60) + 2; ++i) g.step(Input{});
    CHECK(g.phase() == Phase::Tunnel);
    // A fresh press after the grace period skips straight to the next sector.
    Game h = g;
    g.step(fire);
    CHECK(g.phase() == Phase::WaveIntro);
    CHECK(g.tunnel_skipped());
    CHECK(g.wave() == 11);
    CHECK(g.lives() == lives);
    // The ship holds the centre and ignores thrust during the jump.
    Input push;
    push.thrust = true;
    push.turn = 1.0;
    for (int i = 0; i < 30; ++i) h.step(push);
    CHECK(h.phase() == Phase::Tunnel);
    CHECK_NEAR(h.ship().pos.x, h.world_w() * 0.5, 1e-6);
    CHECK_NEAR(h.ship().pos.y, h.world_h() * 0.5, 1e-6);
    CHECK(h.tunnel_lean() > 0.5);  // the stick bends the tunnel instead
    CHECK(!h.shield_on());
}

// ---- drawing ----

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

struct Avg {
    double r = 0, g = 0, b = 0, lit = 0;
};
static Avg average(cairo_surface_t *s, int y0 = 0, int y1 = -1)
{
    const int w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s), st = cairo_image_surface_get_stride(s);
    if (y1 < 0) y1 = h;
    const unsigned char *d = cairo_image_surface_get_data(s);
    Avg a;
    for (int y = y0; y < y1; ++y) {
        for (int x = 0; x < w; ++x) {
            const unsigned char *p = d + y * st + x * 4;
            a.b += p[0];
            a.g += p[1];
            a.r += p[2];
            if (p[0] + p[1] + p[2] > 60) a.lit += 1;
        }
    }
    return a;
}

TEST(sector_palettes_change_the_colours)
{
    // The same scene drawn in sector 1 (classic) and sector 3 (rust) differs in hue.
    Avg a[2];
    for (int i = 0; i < 2; ++i) {
        App app("", 16.0 / 10.0);
        app.start_game();
        Game *g = app.game_mut();
        g->start_wave(i == 0 ? 2 : 12);
        g->set_phase(Phase::Playing);
        g->clear_enemies();
        for (int k = 0; k < 6; ++k) g->add_enemy(g->make_enemy(Kind::Cube, 3, {200.0 + k * 200, 300}, {0, 0}));
        cairo_surface_t *s = paint(app, 640, 400, 1.0);
        a[i] = average(s, 100, 300);
        cairo_surface_destroy(s);
    }
    CHECK(a[0].lit > 200 && a[1].lit > 200);
    // White cubes turn warm in the rust nebula: more red than blue.
    CHECK(a[0].b >= a[0].r * 0.95);
    CHECK(a[1].r > a[1].b * 1.15);
}

TEST(sector_card_draws_letterbox_bars)
{
    App app("", 16.0 / 10.0);
    app.start_game();
    Game *g = app.game_mut();
    g->start_wave(6);
    for (int i = 0; i < 50; ++i) app.tick(Pad{});
    CHECK(g->phase() == Phase::WaveIntro);
    cairo_surface_t *s = paint(app, 640, 400, 1.0);
    // The top bar sits under the HUD: below the HUD text and above the card the
    // bar is black except for its bright bottom edge.
    const Avg bar = average(s, 0, 8);
    const Avg card = average(s, 40, 90);
    CHECK(card.lit > 150);  // "SECTOR 2" / "THE CYAN DRIFT"
    CHECK(bar.lit < card.lit);
    cairo_surface_destroy(s);
    // A wave that does not start a sector has no card and no bars.
    App plain("", 16.0 / 10.0);
    plain.start_game();
    plain.game_mut()->start_wave(7);
    for (int i = 0; i < 50; ++i) plain.tick(Pad{});
    cairo_surface_t *q = paint(plain, 640, 400, 1.0);
    CHECK(average(q, 40, 90).lit < card.lit * 0.5);
    cairo_surface_destroy(q);
}

TEST(tunnel_draws_and_is_lit)
{
    for (bool motion : {true, false}) {
        App app("", 16.0 / 10.0);
        app.set_motion_fx(motion);
        app.start_game();
        Game *g = app.game_mut();
        g->start_wave(5);
        g->set_phase(Phase::Playing);
        g->clear_enemies();
        for (int i = 0; i < 2000 && g->phase() != Phase::Tunnel; ++i) app.tick(Pad{});
        for (int i = 0; i < 90; ++i) app.tick(Pad{});
        CHECK(g->phase() == Phase::Tunnel);
        cairo_surface_t *s = paint(app, 640, 400, 2.0);
        CHECK(average(s).lit > 4000);  // rings and streaks fill the screen
        cairo_surface_destroy(s);
    }
}

TEST_MAIN()

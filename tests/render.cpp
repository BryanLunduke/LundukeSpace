// SPDX-License-Identifier: GPL-3.0-or-later
// Every screen paints something at 1920x1080 and 1280x800.
#include "app.hpp"
#include "check.hpp"
#include "draw.hpp"

#include <cairo.h>

using namespace space;

static long lit_pixels(cairo_surface_t *s)
{
    cairo_surface_flush(s);
    const int w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s);
    const int stride = cairo_image_surface_get_stride(s);
    const unsigned char *d = cairo_image_surface_get_data(s);
    long n = 0;
    for (int y = 0; y < h; ++y) {
        const uint32_t *row = reinterpret_cast<const uint32_t *>(d + y * stride);
        for (int x = 0; x < w; ++x) {
            if ((row[x] & 0xffffff) != 0) ++n;
        }
    }
    return n;
}

static long paint(const App &app, int w, int h)
{
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    cairo_t *cr = cairo_create(s);
    DrawOptions o;
    o.time = 1.0;
    draw_app(cr, w, h, app, o);
    CHECK(cairo_status(cr) == CAIRO_STATUS_SUCCESS);
    cairo_destroy(cr);
    const long n = lit_pixels(s);
    cairo_surface_destroy(s);
    return n;
}

TEST(all_screens_draw_at_both_sizes)
{
    const int sizes[2][2] = {{1920, 1080}, {1280, 800}};
    for (auto &sz : sizes) {
        App app("", double(sz[0]) / sz[1]);
        for (int i = 0; i < 40; ++i) app.tick(Pad{});  // past the fade-in
        const long title = paint(app, sz[0], sz[1]);
        CHECK(title > 2000);
        app.start_game();
        for (int i = 0; i < 200; ++i) {
            Pad p;
            p.game = autopilot(*app.game(), i * kStep);
            app.tick(p);
        }
        const long play = paint(app, sz[0], sz[1]);
        CHECK(play > 1000);
        Pad pause;
        pause.pause = true;
        app.tick(pause);
        CHECK(paint(app, sz[0], sz[1]) > 1000);
    }
}

TEST(black_field_mostly_empty)
{
    // The look is lines on black: during play most of the screen stays dark.
    App app("", 1.6);
    app.start_game();
    for (int i = 0; i < 150; ++i) app.tick(Pad{});
    const long n = paint(app, 1280, 800);
    CHECK(n < 1280L * 800L / 4);
}

TEST(icon_draws)
{
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 64, 64);
    cairo_t *cr = cairo_create(s);
    draw_icon(cr, 64);
    cairo_destroy(cr);
    CHECK(lit_pixels(s) > 50);
    cairo_surface_destroy(s);
}

TEST_MAIN()

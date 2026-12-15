// SPDX-License-Identifier: GPL-3.0-or-later
// CRT display-mode labels, cycling, settings ids, and the post-process itself.
#include "app.hpp"
#include "check.hpp"
#include "crt.hpp"
#include "crt_reference.hpp"
#include "draw.hpp"

#include <algorithm>
#include <cairo.h>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

using namespace space;

TEST(display_labels_and_ids)
{
    CHECK(std::string(display_label(DisplayMode::Vector)) == "Vector");
    CHECK(std::string(display_label(DisplayMode::CrtColor)) == "CRT Color TV");
    CHECK(std::string(display_label(DisplayMode::CrtBw)) == "CRT B&W TV");
    CHECK(std::string(display_id(DisplayMode::Vector)) == "vector");
    CHECK(std::string(display_id(DisplayMode::CrtColor)) == "crt-color");
    CHECK(std::string(display_id(DisplayMode::CrtBw)) == "crt-bw");
    CHECK(parse_display("vector") == DisplayMode::Vector);
    CHECK(parse_display("none") == DisplayMode::Vector);
    CHECK(parse_display("crt-color") == DisplayMode::CrtColor);
    CHECK(parse_display("color") == DisplayMode::CrtColor);
    CHECK(parse_display("crt-bw") == DisplayMode::CrtBw);
    CHECK(parse_display("bw") == DisplayMode::CrtBw);
    CHECK(parse_display(display_id(DisplayMode::CrtColor)) == DisplayMode::CrtColor);
}

TEST(display_cycle_wraps)
{
    DisplayMode m = DisplayMode::Vector;
    m = cycle_display_mode(m, 1);
    CHECK(m == DisplayMode::CrtColor);
    m = cycle_display_mode(m, 1);
    CHECK(m == DisplayMode::CrtBw);
    m = cycle_display_mode(m, 1);
    CHECK(m == DisplayMode::Vector);
    m = cycle_display_mode(m, -1);
    CHECK(m == DisplayMode::CrtBw);
    m = cycle_display_mode(m, -1);
    CHECK(m == DisplayMode::CrtColor);
}

TEST(app_defaults_to_vector)
{
    App app("", 1.6);
    CHECK(app.display() == DisplayMode::Vector);
    CHECK(std::string(App::item_label(TitleItem::Display, false, app.display())) == "DISPLAY: VECTOR");
    app.cycle_display(1);
    CHECK(app.display() == DisplayMode::CrtColor);
    CHECK(std::string(App::item_label(TitleItem::Display, false, app.display())) == "DISPLAY: CRT COLOR TV");
    app.cycle_display(1);
    CHECK(app.display() == DisplayMode::CrtBw);
    CHECK(std::string(App::item_label(TitleItem::Display, false, app.display())) == "DISPLAY: CRT B&W TV");
}

TEST(title_menu_cycles_display)
{
    App app("", 1.6);
    CHECK(app.title_items()[3] == TitleItem::Options);
    Pad down;
    down.down = true;
    for (int i = 0; i < 3; ++i) app.tick(down);
    Pad confirm;
    confirm.confirm = true;
    app.tick(confirm);
    CHECK(app.screen() == Screen::Options);
    CHECK(app.option_items()[size_t(app.option_index())] == TitleItem::Display);
    app.tick(confirm);
    CHECK(app.display() == DisplayMode::CrtColor);
    Pad left;
    left.left = true;
    app.tick(left);
    CHECK(app.display() == DisplayMode::Vector);
    Pad right;
    right.right = true;
    app.tick(right);
    CHECK(app.display() == DisplayMode::CrtColor);
}

TEST(display_setting_persists)
{
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "lunduke-space-test-crt";
    fs::remove_all(dir);
    fs::create_directories(dir);
    {
        App app(dir.string(), 1.6);
        CHECK(app.display() == DisplayMode::Vector);
        app.set_display(DisplayMode::CrtBw);
        app.toggle_sound();  // default on -> off
    }
    {
        App app(dir.string(), 1.6);
        CHECK(app.display() == DisplayMode::CrtBw);
        CHECK(!app.sound_on());  // the saved "off" is kept
        app.set_display(DisplayMode::CrtColor);
    }
    {
        App app(dir.string(), 1.6);
        CHECK(app.display() == DisplayMode::CrtColor);
        CHECK(!app.sound_on());
    }
    fs::remove_all(dir);
}

static void fill_rgb(std::vector<std::uint32_t> &buf, int w, int h, std::uint32_t px)
{
    buf.assign(size_t(w) * size_t(h), px);
}

static void center_rgb(const std::vector<std::uint32_t> &buf, int w, int h, int *r, int *g, int *b)
{
    const std::uint32_t p = buf[size_t(h / 2) * size_t(w) + size_t(w / 2)];
    *r = int((p >> 16) & 255);
    *g = int((p >> 8) & 255);
    *b = int(p & 255);
}

TEST(vector_filter_is_noop)
{
    const int w = 64, h = 48;
    std::vector<std::uint32_t> buf;
    fill_rgb(buf, w, h, 0xFF224466u);
    auto before = buf;
    crt_apply(reinterpret_cast<std::uint8_t *>(buf.data()), w * 4, w, h, DisplayMode::Vector, 12);
    CHECK(buf == before);
}

TEST(color_filter_curves_and_keeps_chroma)
{
    const int w = 160, h = 120;
    std::vector<std::uint32_t> buf;
    fill_rgb(buf, w, h, 0xFFCC2020u);  // strong red field
    crt_apply(reinterpret_cast<std::uint8_t *>(buf.data()), w * 4, w, h, DisplayMode::CrtColor, 0);
    int r, g, b;
    center_rgb(buf, w, h, &r, &g, &b);
    CHECK(r > 40);
    CHECK(r > g + 20);
    CHECK(r > b + 20);
    // Rounded bezel: the very corner is black.
    CHECK((buf[0] & 0x00FFFFFFu) == 0);
    // The filter changed the picture.
    int same = 0;
    for (auto p : buf)
        if (p == 0xFFCC2020u) ++same;
    CHECK(same < w * h / 2);
}

TEST(bw_filter_desaturates_with_warm_tint)
{
    const int w = 160, h = 120;
    std::vector<std::uint32_t> buf;
    fill_rgb(buf, w, h, 0xFF2020CCu);  // strong blue field
    crt_apply(reinterpret_cast<std::uint8_t *>(buf.data()), w * 4, w, h, DisplayMode::CrtBw, 4);
    int r, g, b;
    center_rgb(buf, w, h, &r, &g, &b);
    // Grey + warm phosphor (1.0, 0.96, 0.90): R >= G >= B in the centre.
    CHECK(r > 5 && g > 5 && b > 5);
    CHECK(r >= g - 2);
    CHECK(g >= b - 2);
    // Not still pure blue.
    CHECK(r + g > b);
    CHECK((buf[0] & 0x00FFFFFFu) == 0);
}

TEST(crt_on_drawn_title_still_has_lit_pixels)
{
    App app("", 16.0 / 9.0);
    app.set_display(DisplayMode::CrtColor);
    for (int i = 0; i < 40; ++i) app.tick(Pad{});  // past the fade-in
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 640, 360);
    cairo_t *cr = cairo_create(s);
    DrawOptions o;
    o.time = 1.0;
    o.frame = 8;
    draw_app(cr, 640, 360, app, o);
    CHECK(cairo_status(cr) == CAIRO_STATUS_SUCCESS);
    cairo_destroy(cr);
    cairo_surface_flush(s);
    const int w = cairo_image_surface_get_width(s);
    const int h = cairo_image_surface_get_height(s);
    const int stride = cairo_image_surface_get_stride(s);
    const unsigned char *d = cairo_image_surface_get_data(s);
    long lit = 0;
    for (int y = 0; y < h; ++y) {
        const std::uint32_t *row = reinterpret_cast<const std::uint32_t *>(d + y * stride);
        for (int x = 0; x < w; ++x) {
            if ((row[x] & 0xffffff) != 0) ++lit;
        }
    }
    cairo_surface_destroy(s);
    CHECK(lit > 500);
}


// ---- the sped-up filter against the straight-line original ----

namespace {

using Frame = std::vector<std::uint8_t>;  // ARGB32 rows, stride bytes each

// A real busy vector frame (wave 9, ship shielding) drawn with the game's own renderer.
Frame vector_frame(int w, int h, int stride)
{
    App app("", double(w) / double(h));
    app.start_game();
    app.game_mut()->start_wave(9);
    for (int i = 0; i < 120; ++i) {
        Pad p;
        p.game = autopilot(*app.game(), i * kStep);
        p.game.shield = i % 90 < 30;
        app.tick(p);
    }
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    cairo_t *cr = cairo_create(s);
    DrawOptions o;
    o.time = 2.0;
    o.frame = 120;
    draw_app(cr, w, h, app, o);
    cairo_destroy(cr);
    cairo_surface_flush(s);
    Frame f(size_t(stride) * size_t(h), 0);
    for (int y = 0; y < h; ++y) std::memcpy(f.data() + size_t(y) * size_t(stride), cairo_image_surface_get_data(s) + y * cairo_image_surface_get_stride(s), size_t(w) * 4);
    cairo_surface_destroy(s);
    return f;
}

// A few bright dots and short bars on black, at random places including the edges.
Frame sparse_frame(int w, int h, int stride, unsigned seed)
{
    Frame f(size_t(stride) * size_t(h), 0);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) reinterpret_cast<std::uint32_t *>(f.data() + size_t(y) * size_t(stride))[x] = 0xFF000000u;
    std::srand(seed);
    for (int n = 0; n < 40; ++n) {
        const int x = std::rand() % w, y = std::rand() % h, len = 1 + std::rand() % 6;
        const std::uint32_t col = 0xFF000000u | (std::uint32_t(std::rand()) & 0xFFFFFFu) | 0x00404040u;
        for (int i = 0; i < len; ++i)
            if (x + i < w) reinterpret_cast<std::uint32_t *>(f.data() + size_t(y) * size_t(stride))[x + i] = col;
    }
    return f;
}

Frame solid_frame(int w, int h, int stride, std::uint32_t rgb)
{
    Frame f(size_t(stride) * size_t(h), 0);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) reinterpret_cast<std::uint32_t *>(f.data() + size_t(y) * size_t(stride))[x] = 0xFF000000u | rgb;
    return f;
}

struct Diff {
    int max = 0;
    double mean = 0;
};

Diff compare(const Frame &a, const Frame &b, int w, int h, int stride)
{
    Diff d;
    long sum = 0, n = 0;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w * 4; ++x) {
            if (x % 4 == 3) continue;  // alpha
            const int v = std::abs(int(a[size_t(y) * size_t(stride) + size_t(x)]) - int(b[size_t(y) * size_t(stride) + size_t(x)]));
            d.max = std::max(d.max, v);
            sum += v;
            ++n;
        }
    }
    d.mean = double(sum) / double(n);
    return d;
}

// New filter vs the pre-speed-up reference on the same input.
Diff run_vs_reference(const Frame &src, int w, int h, int stride, DisplayMode mode, int frame, bool flicker)
{
    Frame a = src, b = src;
    crt_apply(a.data(), stride, w, h, mode, frame, flicker);
    space_ref::crt_apply_reference(b.data(), stride, w, h, mode, frame, flicker);
    return compare(a, b, w, h, stride);
}

}  // namespace

TEST(speedup_matches_reference_on_game_frames)
{
    // 8-bit warp weights and the dropped hairline tails may move a level or two; the look is the same.
    const int sizes[][2] = {{640, 360}, {1280, 800}, {480, 270}};
    for (const auto &sz : sizes) {
        const int w = sz[0], h = sz[1], stride = w * 4;
        const Frame f = vector_frame(w, h, stride);
        for (DisplayMode m : {DisplayMode::CrtColor, DisplayMode::CrtBw}) {
            for (int frame : {0, 7, 4095}) {
                const Diff d = run_vs_reference(f, w, h, stride, m, frame, true);
                CHECK(d.max <= 4);
                CHECK(d.mean < 0.2);
            }
            const Diff steady = run_vs_reference(f, w, h, stride, m, 33, false);
            CHECK(steady.max <= 4);
            CHECK(steady.mean < 0.2);
        }
    }
}

TEST(speedup_matches_reference_on_sparse_dots_and_odd_sizes)
{
    // Sizes that are not multiples of the 8-pixel tile, plus a padded stride.
    const int sizes[][3] = {{203, 131, 203 * 4}, {97, 61, 97 * 4 + 40}, {320, 200, 320 * 4}, {64, 48, 64 * 4}};
    unsigned seed = 1;
    for (const auto &sz : sizes) {
        const int w = sz[0], h = sz[1], stride = sz[2];
        for (int rep = 0; rep < 3; ++rep) {
            const Frame f = sparse_frame(w, h, stride, seed++);
            for (DisplayMode m : {DisplayMode::CrtColor, DisplayMode::CrtBw}) {
                const Diff d = run_vs_reference(f, w, h, stride, m, 11 + rep, true);
                CHECK(d.max <= 4);
                CHECK(d.mean < 0.3);
            }
        }
    }
}

TEST(speedup_matches_reference_when_every_tile_is_lit)
{
    const int w = 256, h = 160, stride = w * 4;
    for (std::uint32_t rgb : {0xFFFFFFu, 0x2060C0u, 0x050505u}) {
        const Frame f = solid_frame(w, h, stride, rgb);
        for (DisplayMode m : {DisplayMode::CrtColor, DisplayMode::CrtBw}) {
            const Diff d = run_vs_reference(f, w, h, stride, m, 3, true);
            CHECK(d.max <= 4);
            CHECK(d.mean < 0.3);
        }
    }
}

TEST(crt_output_does_not_depend_on_earlier_frames)
{
    // The filter reuses buffers between frames; a frame must come out the same whatever
    // was drawn (or which mode ran) before it.
    const int w = 320, h = 180, stride = w * 4;
    const Frame a = sparse_frame(w, h, stride, 101), b = vector_frame(w, h, stride);
    for (DisplayMode m : {DisplayMode::CrtColor, DisplayMode::CrtBw}) {
        Frame first = a;
        crt_apply(first.data(), stride, w, h, m, 5, true);
        Frame other = b;
        crt_apply(other.data(), stride, w, h, m, 6, true);
        Frame other_mode = b;
        crt_apply(other_mode.data(), stride, w, h, m == DisplayMode::CrtColor ? DisplayMode::CrtBw : DisplayMode::CrtColor, 7, true);
        Frame again = a;
        crt_apply(again.data(), stride, w, h, m, 5, true);
        CHECK(first == again);
    }
}

TEST(crt_handles_tiny_and_odd_buffers)
{
    for (int w : {2, 3, 7, 9, 17}) {
        for (int h : {2, 5, 8, 11}) {
            Frame f = solid_frame(w, h, w * 4, 0x808080);
            for (DisplayMode m : {DisplayMode::CrtColor, DisplayMode::CrtBw}) {
                Frame g = f;
                crt_apply(g.data(), w * 4, w, h, m, 1, true);
                CHECK(g.size() == f.size());
            }
        }
    }
}

TEST_MAIN()

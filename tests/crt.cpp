// SPDX-License-Identifier: GPL-3.0-or-later
// CRT display-mode labels, cycling, settings ids, and the post-process itself.
#include "app.hpp"
#include "check.hpp"
#include "crt.hpp"
#include "draw.hpp"

#include <cairo.h>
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
    CHECK(app.title_items()[3] == TitleItem::Display);
    Pad down;
    down.down = true;
    for (int i = 0; i < 3; ++i) app.tick(down);
    CHECK(app.title_items()[size_t(app.menu_index())] == TitleItem::Display);
    Pad confirm;
    confirm.confirm = true;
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
        app.toggle_sound();
    }
    {
        App app(dir.string(), 1.6);
        CHECK(app.display() == DisplayMode::CrtBw);
        CHECK(app.sound_on());
        app.set_display(DisplayMode::CrtColor);
    }
    {
        App app(dir.string(), 1.6);
        CHECK(app.display() == DisplayMode::CrtColor);
        CHECK(app.sound_on());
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

TEST_MAIN()

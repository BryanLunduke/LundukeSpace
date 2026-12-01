// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Bryan Lunduke
// See COPYING.

#include "draw.hpp"

#include "models.hpp"
#include "stroke_font.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

namespace space {

namespace {
constexpr double kPi = 3.14159265358979323846;

struct Rgb {
    double r, g, b;
};

const Rgb kPalette[kPalCount] = {
    {0.92, 0.95, 1.00},  // white
    {0.25, 1.00, 0.35},  // green
    {1.00, 0.24, 0.20},  // red
    {0.32, 0.48, 1.00},  // blue
    {0.20, 0.95, 1.00},  // cyan
    {1.00, 0.90, 0.20},  // yellow
    {1.00, 0.55, 0.12},  // orange
};

// Lines grouped by colour and brightness, stroked together with glow.
class Lines {
public:
    void add(double x0, double y0, double x1, double y1, int color, double alpha = 1.0)
    {
        const int a = std::clamp(int(alpha * 8.0 + 0.5), 0, 8);
        if (a == 0) return;
        buckets_[color * 16 + a].push_back({x0, y0, x1, y1, color});
    }
    void add_rgb(double x0, double y0, double x1, double y1, Rgb c, double alpha = 1.0)
    {
        custom_.push_back({{x0, y0, x1, y1, 0}, c, alpha});
    }
    void flush(cairo_t *cr, double unit, bool glow)
    {
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
        cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
        for (auto &kv : buckets_) {
            const int color = kv.first / 16;
            const double alpha = (kv.first % 16) / 8.0;
            const Rgb c = kPalette[color];
            stroke_set(cr, kv.second, c, alpha, unit, glow);
        }
        for (auto &cs : custom_) {
            std::vector<Seg2> one{cs.seg};
            stroke_set(cr, one, cs.c, cs.alpha, unit, glow);
        }
        buckets_.clear();
        custom_.clear();
    }

private:
    struct Custom {
        Seg2 seg;
        Rgb c;
        double alpha;
    };
    static void path(cairo_t *cr, const std::vector<Seg2> &segs)
    {
        cairo_new_path(cr);
        for (const auto &s : segs) {
            cairo_move_to(cr, s.x0, s.y0);
            cairo_line_to(cr, s.x1, s.y1);
        }
    }
    static void stroke_set(cairo_t *cr, const std::vector<Seg2> &segs, Rgb c, double alpha, double unit, bool glow)
    {
        path(cr, segs);
        cairo_set_operator(cr, CAIRO_OPERATOR_ADD);
        if (glow) {
            // Halo: wide and faint. Antialiasing does not show on a blur this
            // soft, so the cheaper rasteriser is used for it.
            cairo_set_antialias(cr, CAIRO_ANTIALIAS_FAST);
            cairo_set_line_cap(cr, CAIRO_LINE_CAP_BUTT);
            cairo_set_line_join(cr, CAIRO_LINE_JOIN_BEVEL);
            cairo_set_source_rgba(cr, c.r, c.g, c.b, 0.09 * alpha);
            cairo_set_line_width(cr, unit * 7.0);
            cairo_stroke_preserve(cr);
            cairo_set_source_rgba(cr, c.r, c.g, c.b, 0.2 * alpha);
            cairo_set_line_width(cr, unit * 3.4);
            cairo_stroke_preserve(cr);
            cairo_set_antialias(cr, CAIRO_ANTIALIAS_DEFAULT);
            cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
            cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
        }
        // Beam: a bright line whose colour is pushed toward white, which
        // reads as the hot centre of a vector beam.
        cairo_set_source_rgba(cr, std::min(1.0, c.r * 0.8 + 0.2), std::min(1.0, c.g * 0.8 + 0.2), std::min(1.0, c.b * 0.8 + 0.2),
                              0.95 * alpha);
        cairo_set_line_width(cr, unit * 1.35);
        cairo_stroke(cr);
        cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    }
    std::map<int, std::vector<Seg2>> buckets_;
    std::vector<Custom> custom_;
};

// World (or layout) units to pixels.
struct View {
    double scale = 1, ox = 0, oy = 0;
    double w = 1600, h = kWorldH;  // units visible
    double unit = 1;               // line width base in pixels
    double X(double x) const { return ox + x * scale; }
    double Y(double y) const { return oy + y * scale; }
};

View make_view(int wpx, int hpx, double world_w, double world_h)
{
    View v;
    v.w = world_w;
    v.h = world_h;
    v.scale = std::min(wpx / world_w, hpx / world_h);
    v.ox = (wpx - world_w * v.scale) * 0.5;
    v.oy = (hpx - world_h * v.scale) * 0.5;
    v.unit = std::max(1.0, v.scale * 1.25);
    return v;
}

void text(Lines &L, const View &v, const std::string &s, double x, double y, double size, int color, double alpha = 1.0)
{
    std::vector<TextSeg> segs;
    text_segments(s, x, y, size, segs);
    for (const auto &t : segs) L.add(v.X(t.x0), v.Y(t.y0), v.X(t.x1), v.Y(t.y1), color, alpha);
}

double text_width(const std::string &s, double size) { return text_units(s) * size / kGlyphH; }

void text_center(Lines &L, const View &v, const std::string &s, double cx, double y, double size, int color, double alpha = 1.0)
{
    text(L, v, s, cx - text_width(s, size) * 0.5, y, size, color, alpha);
}

void model(Lines &L, const View &v, const Model &m, double rx, double ry, double rz, double r, double x, double y, double alpha = 1.0,
           int force_color = -1)
{
    std::vector<Seg2> segs;
    project(m, rx, ry, rz, r * v.scale, v.X(x), v.Y(y), segs);
    for (const auto &s : segs) L.add(s.x0, s.y0, s.x1, s.y1, force_color >= 0 ? force_color : s.color, alpha);
}

// Draw at every wrapped copy that is on screen.
template <class F>
void wrapped(const View &v, double x, double y, double r, F &&f)
{
    for (int dx = -1; dx <= 1; ++dx) {
        for (int dy = -1; dy <= 1; ++dy) {
            const double px = x + dx * v.w, py = y + dy * v.h;
            if (px + r < 0 || px - r > v.w || py + r < 0 || py - r > v.h) continue;
            f(px, py);
        }
    }
}

void stars(cairo_t *cr, const View &v, double t)
{
    static const std::vector<std::array<double, 3>> pts = [] {
        std::vector<std::array<double, 3>> p;
        Rng r(0x57a75ULL);
        for (int i = 0; i < 120; ++i) p.push_back({r.unit(), r.unit(), r.range(0.35, 1.0)});
        return p;
    }();
    cairo_set_operator(cr, CAIRO_OPERATOR_ADD);
    for (size_t i = 0; i < pts.size(); ++i) {
        const auto &p = pts[i];
        const double tw = 0.75 + 0.25 * std::sin(t * (0.6 + 0.07 * double(i % 9)) + double(i));
        const double x = v.X(p[0] * v.w), y = v.Y(p[1] * v.h);
        const double rad = std::max(0.8, v.scale * 1.1) * (p[2] > 0.85 ? 1.4 : 1.0);
        cairo_set_source_rgba(cr, 0.35, 0.5, 1.0, 0.75 * p[2] * tw);
        cairo_new_path(cr);
        cairo_arc(cr, x, y, rad, 0, 2 * kPi);
        cairo_fill(cr);
    }
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
}

void ship(Lines &L, const View &v, const Ship &s, ShipModel which, double t, bool blink)
{
    if (!s.alive) return;
    if (blink && std::fmod(t, 0.2) < 0.08) return;
    wrapped(v, s.pos.x, s.pos.y, 30, [&](double x, double y) {
        model(L, v, ship_model(which), 0, 0, s.angle, kShipRadius * 1.15, x, y);
        if (s.thrusting && std::fmod(t, 0.1) < 0.07) {
            const Vec2 back = from_angle(s.angle + kPi);
            const Vec2 side = from_angle(s.angle + kPi * 0.5);
            const double flick = 0.8 + 0.4 * std::sin(t * 90.0);
            const Vec2 base{x + back.x * 8, y + back.y * 8};
            const Vec2 tip{x + back.x * (8 + 16 * flick), y + back.y * (8 + 16 * flick)};
            const Vec2 l{base.x + side.x * 5, base.y + side.y * 5}, r{base.x - side.x * 5, base.y - side.y * 5};
            L.add(v.X(l.x), v.Y(l.y), v.X(tip.x), v.Y(tip.y), kOrange);
            L.add(v.X(r.x), v.Y(r.y), v.X(tip.x), v.Y(tip.y), kOrange);
            L.add(v.X(l.x), v.Y(l.y), v.X(r.x), v.Y(r.y), kRed, 0.6);
        }
    });
}

void shield_ring(Lines &L, const View &v, Vec2 p, double t, double energy)
{
    wrapped(v, p.x, p.y, 30, [&](double x, double y) {
        const int n = 14;
        for (int i = 0; i < n; ++i) {
            const double a0 = t * 2.0 + 2 * kPi * i / n, a1 = a0 + 2 * kPi / n * 0.6;
            const double r = 27.0;
            L.add(v.X(x + std::cos(a0) * r), v.Y(y + std::sin(a0) * r), v.X(x + std::cos(a1) * r), v.Y(y + std::sin(a1) * r), kCyan,
                  0.5 + 0.5 * energy);
        }
    });
}

std::string score_text(long s)
{
    char buf[32];
    std::snprintf(buf, sizeof buf, "%ld", s);
    return buf;
}

void hud(Lines &L, const View &v, const Game &g, double t)
{
    const bool linked = g.mode() == Mode::Linked;
    text_center(L, v, linked ? "COMBINED SCORE" : "SCORE", v.w * 0.5, 18, 16, kYellow);
    text_center(L, v, score_text(g.score()), v.w * 0.5, 44, 40, kYellow);
    // Lives: one icon per ship left; linked play shows a green and red pair.
    const int lives = g.lives();
    double x = 34;
    for (int i = 0; i < lives; ++i) {
        model(L, v, ship_model(ShipModel::LifeIcon), 0, 0, 0, 11, x, 36, 1.0, kGreen);
        x += 26;
        if (linked) {
            model(L, v, ship_model(ShipModel::LifeIcon), 0, 0, kPi, 11, x, 36, 1.0, kRed);
            x += 34;
        }
    }
    // Shield gauge.
    text(L, v, "SHIELD", 22, 62, 11, kCyan, 0.85);
    const double gx = 22 + text_width("SHIELD", 11) + 10, gy = 62, gw = 120, gh = 11;
    L.add(v.X(gx), v.Y(gy), v.X(gx + gw), v.Y(gy), kCyan, 0.6);
    L.add(v.X(gx), v.Y(gy + gh), v.X(gx + gw), v.Y(gy + gh), kCyan, 0.6);
    L.add(v.X(gx), v.Y(gy), v.X(gx), v.Y(gy + gh), kCyan, 0.6);
    L.add(v.X(gx + gw), v.Y(gy), v.X(gx + gw), v.Y(gy + gh), kCyan, 0.6);
    const int ticks = int(g.shield() * 20 + 0.5);
    for (int i = 0; i < ticks; ++i) {
        const double tx = gx + 4 + i * (gw - 8) / 19.0;
        L.add(v.X(tx), v.Y(gy + 3), v.X(tx), v.Y(gy + gh - 3), g.shield() < 0.25 ? kRed : kCyan, 0.9);
    }
    const std::string wave = "WAVE " + score_text(g.wave());
    text(L, v, wave, v.w - 24 - text_width(wave, 16), 20, 16, kGreen);
    (void)t;
}

void banner(Lines &L, const View &v, const Game &g, double t)
{
    if (g.phase() == Phase::WaveIntro) {
        const double a = std::min(1.0, g.phase_time() * 3.0) * std::min(1.0, (2.0 - g.phase_time()) * 3.0);
        text_center(L, v, "WAVE " + score_text(g.wave()), v.w * 0.5, v.h * 0.5 - 90, 44, kYellow, std::max(0.0, a));
        const WavePlan p = wave_plan(g.wave());
        std::string hint;
        if (g.wave() == 2) hint = "FRAMES INCOMING";
        if (g.wave() == 3) hint = "SPIKERS SHATTER INTO HUNTERS";
        if (g.wave() == 4) hint = "HEXES RELEASE DARTS";
        if (g.wave() == 5) hint = "GYROS CURVE";
        if (g.wave() == 6) hint = "PRISMS SHOOT BACK";
        if (!hint.empty()) text_center(L, v, hint, v.w * 0.5, v.h * 0.5 - 30, 16, kCyan, std::max(0.0, a));
        (void)p;
    } else if (g.phase() == Phase::Respawn) {
        if (std::fmod(t, 0.6) < 0.4) text_center(L, v, "READY", v.w * 0.5, v.h * 0.5 - 70, 30, kGreen);
    }
}
}  // namespace

void draw_game(cairo_t *cr, int wpx, int hpx, const Game &g, const DrawOptions &opt, bool show_hud)
{
    const View v = make_view(wpx, hpx, g.world_w(), g.world_h());
    stars(cr, v, opt.time);
    Lines L;
    for (const auto &e : g.enemies()) {
        wrapped(v, e.pos.x, e.pos.y, e.radius * 1.3, [&](double x, double y) {
            double rx = e.rx, ry = e.ry;
            // Flat shapes rock rather than turn edge-on, so they stay readable.
            if (e.kind == Kind::Hex || e.kind == Kind::Spiker || e.kind == Kind::Shard || e.kind == Kind::Gyro ||
                e.kind == Kind::Dart) {
                rx = std::sin(e.rx) * 0.5;
                ry = std::sin(e.ry) * 0.5;
            } else if (e.kind == Kind::Frame) {
                rx = std::sin(e.rx) * 1.0;
                ry = std::sin(e.ry) * 1.0;
            }
            model(L, v, enemy_model(e.kind), rx, ry, e.rz, e.radius, x, y);
        });
    }
    for (const auto &b : g.bullets()) {
        const double sp = std::max(1.0, length(b.vel));
        const Vec2 d = b.vel * (1.0 / sp);
        if (b.hostile) {
            const double r = 5;
            const double a = opt.time * 12.0;
            for (int i = 0; i < 4; ++i) {
                const double a0 = a + i * kPi / 2, a1 = a0 + kPi / 2;
                L.add(v.X(b.pos.x + std::cos(a0) * r), v.Y(b.pos.y + std::sin(a0) * r), v.X(b.pos.x + std::cos(a1) * r),
                      v.Y(b.pos.y + std::sin(a1) * r), i % 2 ? kOrange : kRed);
            }
        } else {
            L.add(v.X(b.pos.x - d.x * 9), v.Y(b.pos.y - d.y * 9), v.X(b.pos.x), v.Y(b.pos.y), b.owner == 0 ? kGreen : kRed, 0.7);
            L.add(v.X(b.pos.x - d.x * 2), v.Y(b.pos.y - d.y * 2), v.X(b.pos.x + d.x * 1), v.Y(b.pos.y + d.y * 1), kWhite);
        }
    }
    for (const auto &s : g.shards()) {
        const double a = 1.0 - s.life / s.max_life;
        const Vec2 d = from_angle(s.angle) * (s.len * 0.5);
        L.add(v.X(s.pos.x - d.x), v.Y(s.pos.y - d.y), v.X(s.pos.x + d.x), v.Y(s.pos.y + d.y), s.color, a);
    }
    for (const auto &r : g.rings()) {
        if (r.life < 0) continue;
        const double k = r.life / r.max_life;
        const double rad = r.radius * (0.15 + 0.85 * (1.0 - (1.0 - k) * (1.0 - k)));
        const int n = 24;
        wrapped(v, r.pos.x, r.pos.y, rad, [&](double x, double y) {
            for (int i = 0; i < n; i += 1) {
                const double a0 = 2 * kPi * i / n, a1 = a0 + 2 * kPi / n * 0.55;
                L.add(v.X(x + std::cos(a0) * rad), v.Y(y + std::sin(a0) * rad), v.X(x + std::cos(a1) * rad),
                      v.Y(y + std::sin(a1) * rad), r.color, (1.0 - k) * 0.9);
            }
        });
    }
    const bool blink = g.invulnerable() > 0;
    if (g.mode() == Mode::Linked) {
        const Ship &a = g.ship(0), &b = g.ship(1);
        if (a.alive && b.alive && !(blink && std::fmod(opt.time, 0.2) < 0.08)) {
            const Vec2 d = torus_delta(a.pos, b.pos, g.world_w(), g.world_h());
            const Vec2 dir = d * (1.0 / std::max(1.0, length(d)));
            const Vec2 p0 = a.pos + dir * 12.0, p1 = a.pos + d - dir * 12.0;
            wrapped(v, a.pos.x, a.pos.y, kTetherLength + 20, [&](double x, double y) {
                const double ox = x - a.pos.x, oy = y - a.pos.y;
                L.add(v.X(p0.x + ox), v.Y(p0.y + oy), v.X(p1.x + ox), v.Y(p1.y + oy), kWhite, 0.55);
            });
        }
        ship(L, v, a, ShipModel::Kestrel, opt.time, blink);
        ship(L, v, b, ShipModel::Partner, opt.time, blink);
        if (g.shield_on()) {
            shield_ring(L, v, a.pos, opt.time, g.shield());
            shield_ring(L, v, b.pos, opt.time, g.shield());
        }
    } else {
        ship(L, v, g.ship(0), ShipModel::Kestrel, opt.time, blink);
        if (g.shield_on()) shield_ring(L, v, g.ship(0).pos, opt.time, g.shield());
    }
    L.flush(cr, v.unit, opt.glow);
    if (show_hud) {
        hud(L, v, g, opt.time);
        banner(L, v, g, opt.time);
        L.flush(cr, v.unit, opt.glow);
    }
}

namespace {

void dim(cairo_t *cr, int wpx, int hpx, double a)
{
    cairo_set_source_rgba(cr, 0, 0, 0, a);
    cairo_rectangle(cr, 0, 0, wpx, hpx);
    cairo_fill(cr);
}

void menu_row(Lines &L, const View &v, const std::string &label, double cx, double y, double size, bool selected, double t)
{
    text_center(L, v, label, cx, y, size, selected ? kYellow : kCyan, selected ? 1.0 : 0.7);
    if (selected) {
        const double w = text_width(label, size) * 0.5 + 26;
        const double bob = std::sin(t * 6.0) * 3.0;
        text(L, v, ">", cx - w - 8 + bob, y, size, kYellow);
        text(L, v, "<", cx + w + 8 - text_width("<", size) - bob, y, size, kYellow);
    }
}

void logo(Lines &L, const View &v, double cy, double t)
{
    const double size = 92;
    const std::string a = "LUNDUKE", b = "SPACE";
    // Two passes, slightly apart, give the logo a double-beam outline.
    text_center(L, v, a, v.w * 0.5, cy, size * 0.62, kGreen);
    text_center(L, v, b, v.w * 0.5, cy + size * 0.8, size, kYellow);
    text_center(L, v, b, v.w * 0.5 + 3, cy + size * 0.8 + 3, size, kRed, 0.45);
    const double w = text_width(b, size) * 0.5 + 40;
    const double y = cy + size * 0.8 + size + 22;
    for (int i = 0; i < 24; ++i) {
        const double x0 = v.w * 0.5 - w + (2 * w) * i / 24.0, x1 = x0 + (2 * w) / 24.0 * 0.6;
        L.add(v.X(x0), v.Y(y), v.X(x1), v.Y(y), (i + int(t * 8)) % 3 == 0 ? kRed : kBlue, 0.8);
    }
}

struct GalleryItem {
    Kind kind;
    int size;
    const char *name;
    const char *points;
};

const GalleryItem kGallery[] = {
    {Kind::Cube, 3, "CUBE", "20-100"},  {Kind::Frame, 3, "FRAME", "30-140"}, {Kind::Spiker, 2, "SPIKER", "60 + 120"},
    {Kind::Hex, 2, "HEX", "100 + 150"}, {Kind::Gyro, 2, "GYRO", "200"},      {Kind::Prism, 2, "PRISM", "250"},
    {Kind::Crate, 1, "CRATE", "500"},
};

void gallery(Lines &L, const View &v, double x, double y, double t)
{
    double yy = y;
    int i = 0;
    for (const auto &it : kGallery) {
        const double r = it.kind == Kind::Crate ? 14 : 22;
        const bool solid = it.kind == Kind::Cube || it.kind == Kind::Crate || it.kind == Kind::Prism;
        const double rx = solid ? t * 0.7 + i : std::sin(t * 0.7 + i) * 0.5;
        const double ry = solid ? t * 0.9 + i * 0.5 : std::sin(t * 0.9 + i) * 0.5;
        model(L, v, enemy_model(it.kind), rx, ry, t * 0.4 + i, r, x, yy + 18);
        text(L, v, it.name, x + 44, yy + 6, 15, kind_color(it.kind));
        text(L, v, it.points, x + 44, yy + 26, 11, kWhite, 0.7);
        yy += 62;
        ++i;
    }
}

void title(cairo_t *cr, int wpx, int hpx, const App &app, const DrawOptions &opt)
{
    const View v = make_view(wpx, hpx, app.world_w(), kWorldH);
    stars(cr, v, opt.time);
    Lines L;
    logo(L, v, 70, opt.time);
    const auto &items = app.title_items();
    double y = 410;
    for (size_t i = 0; i < items.size(); ++i) {
        menu_row(L, v, App::item_label(items[i], app.sound_on()), v.w * 0.5, y, 24, int(i) == app.menu_index(), opt.time);
        y += 48;
    }
    gallery(L, v, std::max(60.0, v.w * 0.5 - 520), 380, opt.time);
    // Right column: the best score and a ship showcase.
    const double rx = std::min(v.w - 60.0, v.w * 0.5 + 520);
    const auto &top = app.scores().entries();
    text_center(L, v, "BEST", rx - 70, 390, 15, kCyan);
    if (!top.empty()) {
        text_center(L, v, top.front().name, rx - 70, 418, 20, kYellow);
        text_center(L, v, score_text(top.front().score), rx - 70, 450, 20, kYellow);
    }
    model(L, v, ship_model(ShipModel::Kestrel), 0, 0, opt.time * 0.8, 26, rx - 110, 560);
    model(L, v, ship_model(ShipModel::Partner), 0, 0, opt.time * 0.8 + kPi, 26, rx - 30, 560);
    L.add(v.X(rx - 110 + std::cos(opt.time * 0.8) * 0), v.Y(560), v.X(rx - 30), v.Y(560), kWhite, 0.4);
    text_center(L, v, "KESTREL + PARTNER", rx - 70, 600, 11, kWhite, 0.7);
    text_center(L, v, "STICK / ARROWS  MOVE      A / ENTER  SELECT", v.w * 0.5, kWorldH - 74, 12, kWhite, 0.6);
    text_center(L, v, "(C) 2026 LUNDUKE SPACE  -  ONE PLAYER", v.w * 0.5, kWorldH - 44, 11, kBlue, 0.8);
    L.flush(cr, v.unit, opt.glow);
}

void scores_screen(cairo_t *cr, int wpx, int hpx, const App &app, const DrawOptions &opt)
{
    const View v = make_view(wpx, hpx, app.world_w(), kWorldH);
    stars(cr, v, opt.time);
    Lines L;
    text_center(L, v, "HIGH SCORES", v.w * 0.5, 80, 44, kYellow);
    const auto &e = app.scores().entries();
    const double cx = v.w * 0.5;
    double y = 190;
    text(L, v, "RANK", cx - 330, y - 44, 13, kCyan, 0.8);
    text(L, v, "NAME", cx - 200, y - 44, 13, kCyan, 0.8);
    text(L, v, "SCORE", cx - 40, y - 44, 13, kCyan, 0.8);
    text(L, v, "WAVE", cx + 150, y - 44, 13, kCyan, 0.8);
    text(L, v, "MODE", cx + 250, y - 44, 13, kCyan, 0.8);
    for (size_t i = 0; i < HighScores::kSize; ++i) {
        const bool fresh = int(i) == app.last_rank();
        const int col = fresh ? kYellow : (i == 0 ? kGreen : kWhite);
        const double a = fresh && std::fmod(opt.time, 0.5) < 0.2 ? 0.4 : 1.0;
        text(L, v, score_text(long(i + 1)) + ".", cx - 330, y, 22, col, a);
        if (i < e.size()) {
            text(L, v, e[i].name, cx - 200, y, 22, col, a);
            const std::string s = score_text(e[i].score);
            text(L, v, s, cx + 90 - text_width(s, 22), y, 22, col, a);
            text(L, v, score_text(e[i].wave), cx + 160, y, 22, col, a);
            text(L, v, e[i].mode == 'L' ? "LINKED" : "SOLO", cx + 250, y, 16, e[i].mode == 'L' ? kRed : kGreen, a);
        } else {
            text(L, v, "---", cx - 200, y, 22, kBlue, 0.6);
        }
        y += 52;
    }
    text_center(L, v, "PRESS FIRE", v.w * 0.5, kWorldH - 90, 18, kCyan, std::fmod(opt.time, 1.0) < 0.6 ? 1.0 : 0.3);
    L.flush(cr, v.unit, opt.glow);
}

void controls_screen(cairo_t *cr, int wpx, int hpx, const App &app, const DrawOptions &opt)
{
    const View v = make_view(wpx, hpx, app.world_w(), kWorldH);
    stars(cr, v, opt.time);
    Lines L;
    text_center(L, v, "CONTROLS", v.w * 0.5, 70, 44, kYellow);
    struct Row {
        const char *what, *keys, *pad;
    };
    const Row rows[] = {
        {"ROTATE", "LEFT RIGHT / A D", "STICK / D-PAD"},
        {"THRUST", "UP / W", "R2 / RB / STICK UP"},
        {"FIRE", "SPACE / CTRL", "A / X"},
        {"SHIELD", "DOWN / S / SHIFT", "B / L2 / LB"},
        {"PAUSE", "ESC / P", "MENU (START)"},
        {"SOUND", "M", "TITLE MENU"},
        {"FULLSCREEN", "F11", "-"},
    };
    const double cx = v.w * 0.5;
    text(L, v, "KEYBOARD", cx - 170, 170, 15, kCyan);
    text(L, v, "GAMEPAD / STEAM DECK", cx + 170, 170, 15, kCyan);
    double y = 220;
    for (const auto &r : rows) {
        text(L, v, r.what, cx - 450, y, 18, kGreen);
        text(L, v, r.keys, cx - 170, y, 16, kWhite);
        text(L, v, r.pad, cx + 170, y, 16, kWhite);
        y += 56;
    }
    text_center(L, v, "LINKED: ONE PLAYER FLIES THE TETHERED PAIR. BOTH SHIPS FIRE.", cx, y + 20, 13, kRed);
    text_center(L, v, "PRESS FIRE", cx, kWorldH - 90, 18, kCyan, std::fmod(opt.time, 1.0) < 0.6 ? 1.0 : 0.3);
    L.flush(cr, v.unit, opt.glow);
}

void overlay_text(cairo_t *cr, int wpx, int hpx, const App &app, const DrawOptions &opt)
{
    const View v = make_view(wpx, hpx, app.world_w(), kWorldH);
    Lines L;
    const Game *g = app.game();
    switch (app.screen()) {
    case Screen::Pause: {
        text_center(L, v, "PAUSED", v.w * 0.5, 280, 56, kYellow);
        const char *items[3] = {"RESUME", "RESTART", "QUIT TO TITLE"};
        for (int i = 0; i < 3; ++i) menu_row(L, v, items[i], v.w * 0.5, 400 + i * 52, 24, i == app.pause_index(), opt.time);
        break;
    }
    case Screen::GameOver: {
        const double a = std::min(1.0, app.screen_time() * 2.0);
        text_center(L, v, "GAME OVER", v.w * 0.5, 300, 64, kRed, a);
        if (g) {
            text_center(L, v, "FINAL SCORE " + score_text(g->score()), v.w * 0.5, 410, 22, kYellow, a);
            const int acc = g->shots() > 0 ? int(100.0 * double(g->hits()) / double(g->shots()) + 0.5) : 0;
            text_center(L, v, "WAVE " + score_text(g->wave()) + "    HIT RATE " + score_text(std::min(acc, 100)) + "%", v.w * 0.5, 450,
                        16, kCyan, a);
        }
        break;
    }
    case Screen::Entry: {
        text_center(L, v, "NEW HIGH SCORE", v.w * 0.5, 200, 48, kYellow);
        if (g) text_center(L, v, score_text(g->score()), v.w * 0.5, 280, 30, kGreen);
        text_center(L, v, "ENTER YOUR INITIALS", v.w * 0.5, 350, 18, kCyan);
        const std::string &in = app.initials();
        const double size = 70, step = 90;
        const double x0 = v.w * 0.5 - step;
        for (int i = 0; i < 3; ++i) {
            const double cx = x0 + i * step;
            const bool cur = i == app.entry_pos();
            text_center(L, v, std::string(1, in[size_t(i)]), cx, 420, size, cur ? kYellow : kWhite);
            if (cur && std::fmod(opt.time, 0.5) < 0.35) {
                L.add(v.X(cx - 26), v.Y(510), v.X(cx + 26), v.Y(510), kYellow);
                text_center(L, v, "^", cx, 528, 14, kYellow, 0.7);
            }
        }
        text_center(L, v, "UP/DOWN LETTER   LEFT/RIGHT MOVE   FIRE NEXT", v.w * 0.5, 610, 14, kWhite, 0.7);
        break;
    }
    case Screen::Demo:
        text_center(L, v, "DEMO", v.w * 0.5, kWorldH - 130, 22, kCyan, std::fmod(opt.time, 1.0) < 0.6 ? 1.0 : 0.3);
        text_center(L, v, "PRESS ANY BUTTON", v.w * 0.5, kWorldH - 96, 14, kWhite, 0.7);
        break;
    default:
        break;
    }
    if (app.screen() == Screen::Play && app.extra_life_flash() > 0 && std::fmod(opt.time, 0.3) < 0.2) {
        text_center(L, v, "EXTRA SHIP", v.w * 0.5, 110, 20, kGreen);
    }
    L.flush(cr, v.unit, opt.glow);
}

}  // namespace

void draw_app(cairo_t *cr, int wpx, int hpx, const App &app, const DrawOptions &opt)
{
    cairo_save(cr);
    cairo_set_source_rgb(cr, 0, 0, 0);
    cairo_paint(cr);
    switch (app.screen()) {
    case Screen::Title: title(cr, wpx, hpx, app, opt); break;
    case Screen::Scores: scores_screen(cr, wpx, hpx, app, opt); break;
    case Screen::Controls: controls_screen(cr, wpx, hpx, app, opt); break;
    case Screen::Demo:
        if (app.demo()) draw_game(cr, wpx, hpx, *app.demo(), opt, true);
        break;
    case Screen::Play:
    case Screen::Pause:
    case Screen::GameOver:
    case Screen::Entry:
        if (app.game()) draw_game(cr, wpx, hpx, *app.game(), opt, true);
        if (app.screen() == Screen::Pause || app.screen() == Screen::Entry) dim(cr, wpx, hpx, 0.62);
        if (app.screen() == Screen::GameOver) dim(cr, wpx, hpx, std::min(0.5, app.screen_time() * 0.4));
        break;
    }
    overlay_text(cr, wpx, hpx, app, opt);
    cairo_restore(cr);
}

void draw_icon(cairo_t *cr, int size)
{
    cairo_save(cr);
    cairo_set_source_rgb(cr, 0, 0, 0);
    cairo_paint(cr);
    View v;
    v.scale = size / 64.0;
    v.w = v.h = 64;
    v.unit = std::max(1.0, size / 40.0);
    Lines L;
    model(L, v, ship_model(ShipModel::Kestrel), 0, 0, -kPi / 4, 22, 30, 34);
    model(L, v, enemy_model(Kind::Cube), 0.5, 0.6, 0.2, 9, 50, 13);
    L.flush(cr, v.unit, true);
    cairo_restore(cr);
}

}  // namespace space

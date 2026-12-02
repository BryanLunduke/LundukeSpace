// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Bryan Lunduke
// See COPYING.

#include "draw.hpp"

#include "models.hpp"
#include "stroke_font.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <deque>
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

// Sector colour themes. Theme 0 is the classic palette; the others tint every
// slot toward one hue (hostile red keeps most of its colour so it still reads).
struct Theme {
    Rgb pal[kPalCount];
    Rgb star;
};

Theme make_theme(Rgb tint, double amount, Rgb star)
{
    Theme t;
    for (int i = 0; i < kPalCount; ++i) {
        const Rgb c = kPalette[i];
        const double m = std::max({c.r, c.g, c.b});
        const double a = i == kRed ? amount * 0.35 : amount;
        t.pal[i] = {c.r + (tint.r * m - c.r) * a, c.g + (tint.g * m - c.g) * a, c.b + (tint.b * m - c.b) * a};
    }
    t.star = star;
    return t;
}

const Theme *themes()
{
    static const Theme t[kThemeCount] = {
        make_theme({1, 1, 1}, 0.0, {0.35, 0.5, 1.0}),          // the vector belt (classic)
        make_theme({0.45, 0.9, 1.0}, 0.65, {0.45, 0.85, 1.0}), // cyan drift
        make_theme({1.0, 0.55, 0.25}, 0.65, {1.0, 0.5, 0.3}),   // rust nebula
        make_theme({0.8, 0.42, 1.0}, 0.68, {0.7, 0.4, 1.0}),   // violet deep
        make_theme({0.35, 1.0, 0.45}, 0.85, {0.3, 0.9, 0.4}),   // the scope
        make_theme({1.0, 0.84, 0.38}, 0.6, {1.0, 0.72, 0.3}),  // solar gate
    };
    return t;
}

// The palette the next flush uses (draw is single-threaded; set per screen).
const Rgb *g_pal = kPalette;
Rgb g_star = {0.35, 0.5, 1.0};
Rgb g_alert = {0, 0, 0};  // last-ship red alert: added warmth (0 = none)

void use_theme(int theme)
{
    const Theme &t = themes()[std::clamp(theme, 0, kThemeCount - 1)];
    g_pal = t.pal;
    g_star = t.star;
}

// Lines grouped by colour and brightness, stroked together with glow.
bool g_beam = true;  // XY beam modulation (DrawOptions::beam)
const double kBeamAlpha[3] = {1.0, 0.9, 0.6};
const double kBeamWidth[3] = {1.7, 1.35, 1.05};

}  // namespace

int beam_class(double dx, double dy, double unit)
{
    const double l2 = dx * dx + dy * dy;
    if (l2 < 10.0 * 10.0 * unit * unit) return 0;
    if (l2 > 150.0 * 150.0 * unit * unit) return 2;
    return 1;
}

namespace {

class Lines {
public:
    // Per-object flicker gain and beam jitter (pixels) for the lines added next.
    void set_fx(double gain, double jx, double jy)
    {
        gain_ = gain;
        jx_ = jx;
        jy_ = jy;
    }
    void add(double x0, double y0, double x1, double y1, int color, double alpha = 1.0)
    {
        const int a = std::clamp(int(alpha * gain_ * 12.0 + 0.5), 0, 12);
        if (a == 0) return;
        buckets_[color * 16 + a].push_back({x0 + jx_, y0 + jy_, x1 + jx_, y1 + jy_, color});
    }
    void add_rgb(double x0, double y0, double x1, double y1, Rgb c, double alpha = 1.0)
    {
        custom_.push_back({{x0 + jx_, y0 + jy_, x1 + jx_, y1 + jy_, 0}, c, alpha * gain_});
    }
    // Light glow: only the narrow halo (for big full-screen line work like the tunnel).
    void set_light_glow(bool on) { light_ = on; }
    void flush(cairo_t *cr, double unit, bool glow)
    {
        // Gather every stroke set first (colour, alpha, segments), then draw.
        sets_.clear();
        for (auto &kv : buckets_) {
            const int color = kv.first / 16;
            Rgb c = g_pal[color];
            c = {std::min(1.0, c.r + g_alert.r), std::max(0.0, c.g - g_alert.g), std::max(0.0, c.b - g_alert.b)};
            sets_.push_back({&kv.second, c, (kv.first % 16) / 12.0});
        }
        for (auto &cs : custom_) {
            singles_.push_back({cs.seg});
        }
        {
            size_t i = 0;
            for (auto &cs : custom_) sets_.push_back({&singles_[i++], cs.c, cs.alpha});
        }
        const bool beam = g_beam && !light_;
        if (beam) {
            for (const auto &st : sets_) queue_dots(*st.segs, st.c, st.alpha);
        }
        // Big frames are drawn in horizontal bands on the CRT worker pool:
        // each band gets only the segments that can touch it (plus the halo).
        cairo_surface_t *s = cairo_get_target(cr);
        cairo_matrix_t m;
        cairo_get_matrix(cr, &m);
        const bool image = cairo_surface_get_type(s) == CAIRO_SURFACE_TYPE_IMAGE && cairo_image_surface_get_format(s) == CAIRO_FORMAT_ARGB32;
        const int W = image ? cairo_image_surface_get_width(s) : 0, H = image ? cairo_image_surface_get_height(s) : 0;
        const bool plain = m.xx == 1.0 && m.yy == 1.0 && m.xy == 0.0 && m.yx == 0.0;
        const int bands = std::min(parallel_size() * 2, H / 48);
        if (image && plain && bands >= 2 && double(W) * H >= 400000.0 && !sets_.empty()) {
            cairo_surface_flush(s);
            unsigned char *data = cairo_image_surface_get_data(s);
            const int stride = cairo_image_surface_get_stride(s);
            const double pad = unit * (glow && !light_ ? 4.0 : 2.0) + 2.0;
            parallel_for(bands, [&](int b) {
                const int y0 = int(std::lround(double(H) * b / bands)), y1 = int(std::lround(double(H) * (b + 1) / bands));
                cairo_surface_t *bs = cairo_image_surface_create_for_data(data + size_t(y0) * size_t(stride), CAIRO_FORMAT_ARGB32, W, y1 - y0, stride);
                cairo_t *c = cairo_create(bs);
                cairo_translate(c, m.x0, m.y0 - y0);
                const double lo = y0 - m.y0 - pad, hi = y1 - m.y0 + pad;
                std::vector<Seg2> mine;
                for (const auto &st : sets_) {
                    mine.clear();
                    for (const auto &sg : *st.segs) {
                        if (std::max(sg.y0, sg.y1) < lo || std::min(sg.y0, sg.y1) > hi) continue;
                        mine.push_back(sg);
                    }
                    if (!mine.empty()) stroke_set(c, mine, st.c, st.alpha, unit, glow, light_);
                }
                cairo_destroy(c);
                cairo_surface_destroy(bs);
            });
            cairo_surface_mark_dirty(s);
        } else {
            for (const auto &st : sets_) stroke_set(cr, *st.segs, st.c, st.alpha, unit, glow, light_);
        }
        buckets_.clear();
        custom_.clear();
        singles_.clear();
        sets_.clear();
        dwell_dots(cr, unit);
    }

private:
    struct Dot {
        float x, y, r, g, b;
    };
    // XY beam dwell: where a beam stops at a corner or an end point it sits
    // a moment longer and that spot glows hotter. Drawn as a small soft
    // spot added straight into the frame (much cheaper than thousands of
    // round-capped cairo dots).
    void dwell_dots(cairo_t *cr, double unit)
    {
        if (dots_.empty()) return;
        cairo_surface_t *s = cairo_get_target(cr);
        if (cairo_surface_get_type(s) != CAIRO_SURFACE_TYPE_IMAGE || cairo_image_surface_get_format(s) != CAIRO_FORMAT_ARGB32) {
            dots_.clear();
            return;
        }
        cairo_surface_flush(s);
        unsigned char *data = cairo_image_surface_get_data(s);
        const int W = cairo_image_surface_get_width(s), H = cairo_image_surface_get_height(s);
        const int stride = cairo_image_surface_get_stride(s);
        const double R = std::max(1.4, 1.9 * unit);
        const int ri = int(std::ceil(R));
        const float inv = float(1.0 / (R * R));
        for (const Dot &d : dots_) {
            double x = d.x, y = d.y;
            cairo_user_to_device(cr, &x, &y);
            const int cx = int(std::lround(x)), cy = int(std::lround(y));
            if (cx < -ri || cy < -ri || cx >= W + ri || cy >= H + ri) continue;
            for (int py = std::max(0, cy - ri); py <= std::min(H - 1, cy + ri); ++py) {
                uint32_t *row = reinterpret_cast<uint32_t *>(data + size_t(py) * size_t(stride));
                const float fy = float(py + 0.5 - y);
                for (int px = std::max(0, cx - ri); px <= std::min(W - 1, cx + ri); ++px) {
                    const float fx = float(px + 0.5 - x);
                    float w = 1.0f - (fx * fx + fy * fy) * inv;
                    if (w <= 0.0f) continue;
                    w *= w * 255.0f;
                    uint32_t c = row[px];
                    const int r = std::min(255, int((c >> 16) & 255) + int(d.r * w));
                    const int g = std::min(255, int((c >> 8) & 255) + int(d.g * w));
                    const int b = std::min(255, int(c & 255) + int(d.b * w));
                    const int a = std::max(int(c >> 24), std::max(r, std::max(g, b)));
                    row[px] = uint32_t(a) << 24 | uint32_t(r) << 16 | uint32_t(g) << 8 | uint32_t(b);
                }
            }
        }
        cairo_surface_mark_dirty(s);
        dots_.clear();
    }
    void queue_dots(const std::vector<Seg2> &segs, Rgb c, double alpha)
    {
        // The beam's hot centre colour, as stroke_set uses.
        const float da = float(0.5 * alpha);
        const float r = float(std::min(1.0, c.r * 0.8 + 0.2)) * da, g = float(std::min(1.0, c.g * 0.8 + 0.2)) * da,
                    b = float(std::min(1.0, c.b * 0.8 + 0.2)) * da;
        for (const auto &sg : segs) {
            dots_.push_back({float(sg.x0), float(sg.y0), r, g, b});
            dots_.push_back({float(sg.x1), float(sg.y1), r, g, b});
        }
    }
    struct Set {
        const std::vector<Seg2> *segs;
        Rgb c;
        double alpha;
    };
    std::vector<Set> sets_;
    std::deque<std::vector<Seg2>> singles_;
    std::vector<Dot> dots_;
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
    static void stroke_set(cairo_t *cr, const std::vector<Seg2> &segs, Rgb c, double alpha, double unit, bool glow, bool light)
    {
        path(cr, segs);
        cairo_set_operator(cr, CAIRO_OPERATOR_ADD);
        if (glow) {
            // Halo: wide and faint. Antialiasing does not show on a blur this
            // soft, so the cheaper rasteriser is used for it.
            cairo_set_antialias(cr, CAIRO_ANTIALIAS_FAST);
            cairo_set_line_cap(cr, CAIRO_LINE_CAP_BUTT);
            cairo_set_line_join(cr, CAIRO_LINE_JOIN_BEVEL);
            if (!light) {
                cairo_set_source_rgba(cr, c.r, c.g, c.b, 0.09 * alpha);
                cairo_set_line_width(cr, unit * 7.0);
                cairo_stroke_preserve(cr);
            }
            cairo_set_source_rgba(cr, c.r, c.g, c.b, (light ? 0.26 : 0.2) * alpha);
            cairo_set_line_width(cr, unit * 3.4);
            cairo_stroke_preserve(cr);
            cairo_set_antialias(cr, CAIRO_ANTIALIAS_DEFAULT);
            cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
            cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
        }
        // Beam: a bright line whose colour is pushed toward white, which
        // reads as the hot centre of a vector beam.
        const double hr = std::min(1.0, c.r * 0.8 + 0.2), hg = std::min(1.0, c.g * 0.8 + 0.2), hb = std::min(1.0, c.b * 0.8 + 0.2);
        if (!g_beam || light) {
            cairo_set_source_rgba(cr, hr, hg, hb, 0.95 * alpha);
            cairo_set_line_width(cr, unit * 1.35);
            cairo_stroke(cr);
            cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
            return;
        }
        cairo_new_path(cr);
        // XY beam: the beam's speed is roughly constant, so a long span gets
        // less dwell (thinner, dimmer) and a short one more (thicker, hotter).
        // Corners and end points, where the beam stops, get a hot dot.
        std::vector<Seg2> cls[3];
        for (const auto &sg : segs) cls[beam_class(sg.x1 - sg.x0, sg.y1 - sg.y0, unit)].push_back(sg);
        for (int k = 0; k < 3; ++k) {
            if (cls[k].empty()) continue;
            path(cr, cls[k]);
            cairo_set_source_rgba(cr, hr, hg, hb, kBeamAlpha[k] * alpha);
            cairo_set_line_width(cr, unit * kBeamWidth[k]);
            cairo_stroke(cr);
        }
        cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    }
    std::map<int, std::vector<Seg2>> buckets_;
    std::vector<Custom> custom_;
    double gain_ = 1.0, jx_ = 0.0, jy_ = 0.0;
    bool light_ = false;
};

// Retro motion: a subtle brightness flicker and beam jitter, per object, at 30 Hz.
// With `on` false (the accessibility setting) every object draws steady.
struct Fx {
    bool on = true;
    int tick = 0;
    double scale = 1.0;
    static uint32_t mix(uint32_t id, uint32_t tick)
    {
        uint32_t h = id * 0x9E3779B1u ^ tick * 0x85EBCA6Bu;
        h ^= h >> 15;
        h *= 0x2C1B3C6Du;
        h ^= h >> 12;
        h *= 0x297A2D39u;
        h ^= h >> 15;
        return h;
    }
    void obj(Lines &L, uint32_t id) const
    {
        if (!on) {
            L.set_fx(1.0, 0.0, 0.0);
            return;
        }
        const uint32_t h = mix(id + 1, uint32_t(tick));
        const double u = (h & 0xffff) / 65535.0;
        const double gain = u < 0.12 ? 0.84 : (u < 0.40 ? 0.92 : 1.0);
        const double jx = (((h >> 16) & 0xff) / 255.0 - 0.5) * 1.2 * scale;
        const double jy = (((h >> 24) & 0xff) / 255.0 - 0.5) * 1.2 * scale;
        L.set_fx(gain, jx, jy);
    }
    void steady(Lines &L) const { L.set_fx(1.0, 0.0, 0.0); }
};

// World (or layout) units to pixels.
struct View {
    double scale = 1, ox = 0, oy = 0;
    double w = 1600, h = kWorldH;  // units visible
    double unit = 1;               // line width base in pixels
    double bx0 = 0, bx1 = -1, by0 = 0, by1 = -1;  // visible world box when zoomed (bx1 < 0: 0..w, 0..h)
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
    const double x0 = v.bx1 < 0 ? 0.0 : v.bx0, x1 = v.bx1 < 0 ? v.w : v.bx1;
    const double y0 = v.by1 < 0 ? 0.0 : v.by0, y1 = v.by1 < 0 ? v.h : v.by1;
    for (int dx = -1; dx <= 1; ++dx) {
        for (int dy = -1; dy <= 1; ++dy) {
            const double px = x + dx * v.w, py = y + dy * v.h;
            if (px + r < x0 || px - r > x1 || py + r < y0 || py - r > y1) continue;
            f(px, py);
        }
    }
}

void stars(cairo_t *cr, const View &v, double t, double warp = 0.0)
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
        cairo_set_source_rgba(cr, g_star.r, g_star.g, g_star.b, 0.75 * p[2] * tw);
        cairo_new_path(cr);
        if (warp > 0.02) {
            // Starfield warp: each star stretches into a streak away from the centre.
            const double cx = v.X(v.w * 0.5), cy = v.Y(v.h * 0.5);
            const double dx = x - cx, dy = y - cy;
            const double d = std::max(1.0, std::hypot(dx, dy));
            const double len = warp * (14.0 + 110.0 * p[2]) * v.scale;
            cairo_set_line_width(cr, rad * 1.1);
            cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
            cairo_move_to(cr, x, y);
            cairo_line_to(cr, x + dx / d * len, y + dy / d * len);
            cairo_stroke(cr);
        } else {
            cairo_arc(cr, x, y, rad, 0, 2 * kPi);
            cairo_fill(cr);
        }
    }
    if (warp > 0.02) {
        // Extra hyperspace stars that fly outward while the warp is on.
        const double cx = v.X(v.w * 0.5), cy = v.Y(v.h * 0.5);
        const double rmax = std::hypot(v.w, v.h) * 0.5 * v.scale;
        static const std::vector<std::array<double, 2>> fly = [] {
            std::vector<std::array<double, 2>> f;
            Rng r(0xf1e5ULL);
            for (int i = 0; i < 90; ++i) f.push_back({r.range(0, 2 * kPi), r.unit()});
            return f;
        }();
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
        for (const auto &f : fly) {
            const double k = std::fmod(f[1] + t * 0.9, 1.0);
            const double ca = std::cos(f[0]), sa = std::sin(f[0]);
            const double r0 = k * k * rmax;
            const double len = warp * (10.0 + 150.0 * k) * v.scale;
            cairo_set_source_rgba(cr, std::min(1.0, g_star.r + 0.2), std::min(1.0, g_star.g + 0.2), std::min(1.0, g_star.b + 0.2),
                                  warp * (0.2 + 0.7 * k));
            cairo_set_line_width(cr, std::max(0.8, v.scale * (0.8 + 1.0 * k)));
            cairo_move_to(cr, cx + ca * r0, cy + sa * r0);
            cairo_line_to(cr, cx + ca * (r0 + len), cy + sa * (r0 + len));
            cairo_stroke(cr);
        }
    }
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
}

// Moving things burn a little hotter than slow ones (kept subtle).
double speed_alpha(double speed, double floor_alpha, double ref)
{
    return floor_alpha + (1.0 - floor_alpha) * std::min(1.0, speed / ref);
}

// Engine plume: a cone of vectors behind the Kestrel that eases in with
// thrust, runs hotter (longer, whiter core) with speed, and puffs a short
// flare when thrust is let go. Flicker only with motion effects on.
void plume(Lines &L, const View &v, const Ship &s, double x, double y, double t, bool motion)
{
    const Vec2 back = from_angle(s.angle + kPi);
    const Vec2 side = from_angle(s.angle + kPi * 0.5);
    auto P = [&](double b, double sd) { return Vec2{x + back.x * b + side.x * sd, y + back.y * b + side.y * sd}; };
    auto seg = [&](Vec2 a, Vec2 b, int c, double al) { L.add(v.X(a.x), v.Y(a.y), v.X(b.x), v.Y(b.y), c, al); };
    const double heat = std::min(1.0, length(s.vel) / 300.0);
    if (s.plume > 0.02) {
        const double p = s.plume;
        const uint32_t h = Fx::mix(77u, uint32_t(t * 30.0));
        const double flick = motion ? 0.82 + 0.36 * ((h & 0xff) / 255.0) : 1.0;
        const double len = (9.0 + 13.0 * p + 9.0 * heat) * flick;
        const Vec2 tip = P(8 + len, 0), l = P(8, 5), r = P(8, -5);
        seg(l, tip, kOrange, 0.9 * p);
        seg(r, tip, kOrange, 0.9 * p);
        seg(l, r, kRed, 0.6 * p);
        // Hot inner core.
        const Vec2 core = P(8 + len * (0.45 + 0.2 * heat), 0);
        seg(P(8, 2), core, heat > 0.55 ? kWhite : kYellow, p);
        seg(P(8, -2), core, heat > 0.55 ? kWhite : kYellow, p);
        // Side licks, which come and go with the flicker.
        if (!motion || (h >> 8 & 3) != 0) {
            seg(P(8, 4), P(8 + len * 0.55, 8 + 3 * heat), kRed, 0.55 * p);
            seg(P(8, -4), P(8 + len * 0.55, -8 - 3 * heat), kRed, 0.55 * p);
        }
    }
    if (s.flare > 0.0) {
        // Release flare: a ring of short dashes blowing out of the nozzle.
        const double k = s.flare / kFlareTime;
        const Vec2 c = P(10, 0);
        const double r0 = 4 + (1.0 - k) * 12, r1 = r0 + 4 + 3 * heat;
        for (int i = 0; i < 6; ++i) {
            const double a = s.angle + kPi + (i - 2.5) * 0.42;
            const Vec2 d = from_angle(a);
            seg(c + d * r0, c + d * r1, i % 2 ? kYellow : kOrange, k);
        }
        seg(P(8, 5), P(8, -5), kWhite, k);
    }
}

void ship(Lines &L, const View &v, const Ship &s, ShipModel which, double t, bool blink, bool motion = true)
{
    if (!s.alive) return;
    if (blink && std::fmod(t, 0.2) < 0.08) return;
    wrapped(v, s.pos.x, s.pos.y, 60, [&](double x, double y) {
        model(L, v, ship_model(which), 0, 0, s.angle, kShipRadius * 1.15, x, y, speed_alpha(length(s.vel), 0.88, 300.0));
        plume(L, v, s, x, y, t, motion);
    });
}

// Shield lattice: a turning 3D cage (icosahedron) round the ship while the
// shield is held. It flashes bright when the shield takes a hit.
void shield_lattice(Lines &L, const View &v, Vec2 p, double t, double energy, double flash)
{
    const double a = std::min(1.0, 0.16 + 0.16 * energy + 0.7 * flash);
    const double r = 23.0 + 2.0 * flash;
    wrapped(v, p.x, p.y, 30, [&](double x, double y) {
        model(L, v, lattice_model(), t * 0.9, t * 1.3, t * 0.4, r, x, y, a, flash > 0.5 ? int(kWhite) : int(kCyan));
    });
}

// Split-core flash: when a Cube or Frame splits, its glowing inner core
// tears in two and each half flies into one of the children.
void split_flash(Lines &L, const View &v, const SplitFlash &f)
{
    const double k = f.life / f.max_life;
    const double a = 1.0 - k;
    wrapped(v, f.pos.x, f.pos.y, f.radius * 4, [&](double x, double y) {
        auto seg = [&](Vec2 p0, Vec2 p1, int c, double al) { L.add(v.X(p0.x), v.Y(p0.y), v.X(p1.x), v.Y(p1.y), c, al); };
        const Vec2 o{x, y};
        if (k < 0.35) {
            // The core bursting: a bright cross that collapses.
            const double cr = f.radius * (1.0 - k / 0.35) * 0.9;
            seg(o + Vec2{-cr, 0}, o + Vec2{cr, 0}, kWhite, 1.0);
            seg(o + Vec2{0, -cr}, o + Vec2{0, cr}, kWhite, 1.0);
        }
        for (int i = 0; i < 2; ++i) {
            const Vec2 d = f.dir[i];
            const Vec2 c = o + d * (f.radius * (0.3 + 2.4 * k));
            const Vec2 n{-d.y, d.x};
            const double s = f.radius * 0.55 * (1.0 - 0.4 * k);
            seg(c + d * s, c + n * s, kWhite, a);
            seg(c + n * s, c - d * s, kWhite, a);
            seg(c - d * s, c - n * s, kWhite, a);
            seg(c - n * s, c + d * s, kWhite, a);
            seg(o, c - d * s, f.color, 0.8 * a);
        }
    });
}

// Low on shield the ring stutters: dashes drop out, the radius jumps and
// red sparks spit outward. `tick` changes at 20 Hz; steady (no tick) when
// motion effects are off.
void shield_crackle(Lines &L, const View &v, Vec2 p, double t, double energy, int tick)
{
    wrapped(v, p.x, p.y, 36, [&](double x, double y) {
        const int n = 18;
        for (int i = 0; i < n; ++i) {
            const uint32_t h = Fx::mix(uint32_t(i) + 7u, uint32_t(tick));
            if ((h & 0xff) < 70) continue;  // dropped dash
            const double jr = ((h >> 8 & 0xff) / 255.0 - 0.5) * 5.0;
            const double a0 = t * 2.0 * (tick ? 1.0 : 0.0) + 2 * kPi * i / n, a1 = a0 + 2 * kPi / n * 0.7;
            const double r = 27.0 + jr;
            const int col = (h >> 16 & 3) == 0 ? kRed : (h >> 16 & 3) == 1 ? kWhite : kCyan;
            L.add(v.X(x + std::cos(a0) * r), v.Y(y + std::sin(a0) * r), v.X(x + std::cos(a1) * (r + jr * 0.4)),
                  v.Y(y + std::sin(a1) * (r + jr * 0.4)), col, 0.55 + 0.45 * energy + 0.1);
            if ((h >> 20 & 7) == 0) {
                const double am = (a0 + a1) * 0.5;
                L.add(v.X(x + std::cos(am) * (r + 1)), v.Y(y + std::sin(am) * (r + 1)), v.X(x + std::cos(am) * (r + 8 + (h >> 24 & 7))),
                      v.Y(y + std::sin(am) * (r + 8 + (h >> 24 & 7))), kRed, 0.9);
            }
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

void hud(Lines &L, const View &v, const Game &g, double t, bool motion)
{
    if (g.red_alert()) {
        // Last ship: a warning under the lives and red corner brackets round the screen.
        const double a = motion ? 0.55 + 0.45 * (std::fmod(t, 0.8) < 0.5 ? 1.0 : 0.3) : 0.85;
        text(L, v, "LAST SHIP", 22, 82, 12, kRed, a);
        const double k = 46, m = 10;
        auto seg = [&](double ax, double ay, double bx, double by) { L.add(v.X(ax), v.Y(ay), v.X(bx), v.Y(by), kRed, 0.7 * a); };
        seg(m, m, m + k, m); seg(m, m, m, m + k);
        seg(v.w - m, m, v.w - m - k, m); seg(v.w - m, m, v.w - m, m + k);
        seg(m, v.h - m, m + k, v.h - m); seg(m, v.h - m, m, v.h - m - k);
        seg(v.w - m, v.h - m, v.w - m - k, v.h - m); seg(v.w - m, v.h - m, v.w - m, v.h - m - k);
    }
    // Spot-killer: readouts that have not changed for a while dim (and,
    // with motion on, breathe) so they do not sit at full burn; a change
    // brings them straight back to full brightness.
    const double sa = spot_killer(g.score_age(), t, motion), la = spot_killer(g.lives_age(), t + 1.7, motion);
    text_center(L, v, "SCORE", v.w * 0.5, 18, 16, kYellow, sa);
    text_center(L, v, score_text(g.score()), v.w * 0.5, 44, 40, kYellow, sa);
    const int lives = g.lives();
    double x = 34;
    for (int i = 0; i < lives; ++i) {
        model(L, v, ship_model(ShipModel::LifeIcon), 0, 0, 0, 11, x, 36, la, kGreen);
        x += 26;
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
    const std::string sec = sector_name(g.sector());
    text(L, v, sec, v.w - 24 - text_width(sec, 11), 46, 11, kCyan, 0.7);
    if (const Enemy *c = g.core()) {
        // Mothership status: name, a segmented hull bar, and the pods still guarding it.
        const double bw = 380, bx = v.w * 0.5 - bw * 0.5, by = 104;
        const int pods = g.pods_left();
        text_center(L, v, boss_name(g.sector()), v.w * 0.5, 90, 12, kOrange, 0.9);
        L.add(v.X(bx), v.Y(by), v.X(bx + bw), v.Y(by), kOrange, 0.5);
        L.add(v.X(bx), v.Y(by + 9), v.X(bx + bw), v.Y(by + 9), kOrange, 0.5);
        const int segs = core_hp(g.sector());
        const double sw = bw / segs;
        for (int i = 0; i < c->hp && i < segs; ++i) {
            const double x0 = bx + i * sw + 1.5;
            L.add(v.X(x0), v.Y(by + 2.5), v.X(x0 + sw - 3), v.Y(by + 2.5), pods > 0 ? kCyan : kRed, 0.9);
            L.add(v.X(x0), v.Y(by + 6.5), v.X(x0 + sw - 3), v.Y(by + 6.5), pods > 0 ? kCyan : kRed, 0.9);
        }
        if (pods > 0) text_center(L, v, "SHIELDED - " + score_text(pods) + " PODS", v.w * 0.5, by + 16, 10, kCyan, 0.8);
        else text_center(L, v, "CORE EXPOSED", v.w * 0.5, by + 16, 10, kRed, std::fmod(t, 0.5) < 0.32 ? 1.0 : 0.5);
    }
}

const char *kind_name(Kind k)
{
    switch (k) {
    case Kind::Cube: return "CUBE";
    case Kind::Frame: return "FRAME";
    case Kind::Spiker: return "SPIKER";
    case Kind::Shard: return "SHARD";
    case Kind::Hex: return "HEX";
    case Kind::Dart: return "DART";
    case Kind::Gyro: return "GYRO";
    case Kind::Prism: return "PRISM";
    case Kind::Crate: return "CRATE";
    case Kind::Core: return "MOTHERSHIP";
    case Kind::Pod: return "POD";
    }
    return "";
}

const char *kind_hint(Kind k)
{
    switch (k) {
    case Kind::Frame: return "SPLITS IN TWO";
    case Kind::Spiker: return "SHATTERS INTO SHARDS";
    case Kind::Hex: return "RELEASES TWO DARTS";
    case Kind::Gyro: return "CURVES AS IT FLIES";
    case Kind::Prism: return "SHOOTS BACK";
    default: return "";
    }
}

std::string points_label(Kind k)
{
    switch (k) {
    case Kind::Cube: return "20-100";
    case Kind::Frame: return "30-140";
    case Kind::Spiker: return "60 + 120";
    case Kind::Hex: return "100 + 150";
    case Kind::Gyro: return "200";
    case Kind::Prism: return "250";
    default: return score_text(kind_points(k, 1));
    }
}

void spin_model(Lines &L, const View &v, Kind k, double t, double r, double x, double y, double alpha = 1.0)
{
    double rx = t * 0.7, ry = t * 0.9;
    if (k != Kind::Cube && k != Kind::Crate && k != Kind::Prism) {
        rx = std::sin(t * 0.7) * 0.5;
        ry = std::sin(t * 0.9) * 0.5;
    }
    model(L, v, enemy_model(k), rx, ry, t * 0.4, r, x, y, alpha);
}

// "INCOMING": the enemies the next wave will bring.
void preview_row(Lines &L, const View &v, int wave, double cx, double y, double t, double alpha)
{
    const WavePlan p = wave_plan(wave);
    const struct { Kind k; int n; } row[] = {{Kind::Cube, p.cubes},   {Kind::Frame, p.frames}, {Kind::Spiker, p.spikers},
                                             {Kind::Hex, p.hexes},    {Kind::Gyro, p.gyros},   {Kind::Prism, p.prisms}};
    int n = 0;
    for (const auto &r : row) n += r.n > 0;
    if (n == 0) return;
    const double pitch = 92;
    double x = cx - pitch * n * 0.5 + pitch * 0.5 - 12;
    text_center(L, v, "INCOMING", cx, y - 22, 11, kCyan, 0.8 * alpha);
    int i = 0;
    for (const auto &r : row) {
        if (r.n <= 0) continue;
        spin_model(L, v, r.k, t + i, 13, x, y + 8, alpha);
        text(L, v, "X" + score_text(r.n), x + 22, y + 1, 14, kWhite, 0.9 * alpha);
        x += pitch;
        ++i;
    }
}

// Boxed corner brackets, used for the callout panel.
void brackets(Lines &L, const View &v, double x0, double y0, double x1, double y1, int color, double alpha)
{
    const double k = 12;
    auto seg = [&](double ax, double ay, double bx, double by) { L.add(v.X(ax), v.Y(ay), v.X(bx), v.Y(by), color, alpha); };
    seg(x0, y0, x0 + k, y0); seg(x0, y0, x0, y0 + k);
    seg(x1, y0, x1 - k, y0); seg(x1, y0, x1, y0 + k);
    seg(x0, y1, x0 + k, y1); seg(x0, y1, x0, y1 - k);
    seg(x1, y1, x1 - k, y1); seg(x1, y1, x1, y1 - k);
}

void new_enemy_callouts(Lines &L, const View &v, const Game &g, double t, double a)
{
    const auto &ks = g.new_kinds();
    if (ks.empty()) return;
    const int n = int(ks.size());
    const double pitch = std::min(280.0, (v.w - 120.0) / n);
    const double y = 560;
    const bool blink = std::fmod(t, 0.8) < 0.55;
    for (int i = 0; i < n; ++i) {
        const double cx = v.w * 0.5 + (i - (n - 1) * 0.5) * pitch;
        const Kind k = ks[size_t(i)];
        const int col = kind_color(k);
        brackets(L, v, cx - pitch * 0.5 + 14, y - 22, cx + pitch * 0.5 - 14, y + 172, col, 0.55 * a);
        text_center(L, v, "NEW ENEMY", cx, y - 8, 12, kCyan, (blink ? 1.0 : 0.45) * a);
        spin_model(L, v, k, t, 30, cx, y + 52, a);
        text_center(L, v, kind_name(k), cx, y + 92, 20, col, a);
        text_center(L, v, points_label(k) + " PTS", cx, y + 124, 11, kWhite, 0.8 * a);
        text_center(L, v, kind_hint(k), cx, y + 146, 11, kCyan, 0.85 * a);
    }
}

// How much of the screen the letterbox bars cover (0..1): the sector card and the jump.
double letterbox_amount(const Game &g)
{
    auto ease = [](double x) {
        x = std::clamp(x, 0.0, 1.0);
        return x * x * (3.0 - 2.0 * x);
    };
    if (g.phase() == Phase::Tunnel) return ease(g.tunnel() / 0.08) * ease((1.0 - g.tunnel()) / 0.05 + 0.3);
    if (g.phase() == Phase::WaveIntro && sector_start(g.wave())) {
        const double pt = g.phase_time();
        return ease(pt / 0.35) * ease((kIntroTime - pt) / 0.45);
    }
    return 0.0;
}

constexpr double kBarH = 92.0;  // letterbox bar height, layout units

void letterbox(cairo_t *cr, const View &v, double amount)
{
    if (amount <= 0.0) return;
    const double hgt = kBarH * amount * v.scale;
    const double x0 = v.X(0), x1 = v.X(v.w);
    cairo_set_source_rgb(cr, 0, 0, 0);
    cairo_rectangle(cr, x0, v.Y(0), x1 - x0, hgt);
    cairo_rectangle(cr, x0, v.Y(v.h) - hgt, x1 - x0, hgt);
    cairo_fill(cr);
    Lines L;
    L.add(x0, v.Y(0) + hgt, x1, v.Y(0) + hgt, kBlue, 0.55 * amount);
    L.add(x0, v.Y(v.h) - hgt, x1, v.Y(v.h) - hgt, kBlue, 0.55 * amount);
    L.flush(cr, v.unit, true);
}

// "SECTOR 2 / THE CYAN DRIFT": types itself out under the top bar.
void sector_card(Lines &L, const View &v, int sector, double pt, double a)
{
    const double cx = v.w * 0.5;
    const std::string head = "SECTOR " + score_text(sector);
    const std::string name = sector_name(sector);
    const size_t shown = std::min(name.size(), size_t(std::max(0.0, (pt - 0.25) * 28.0)));
    text_center(L, v, head, cx, kBarH + 26, 30, kCyan, a);
    const std::string part = name.substr(0, shown);
    const double w = text_width(name, 20);
    text(L, v, part, cx - w * 0.5, kBarH + 74, 20, kWhite, a);
    const double ly = kBarH + 84, reach = std::min(1.0, pt * 2.0) * 180.0;
    L.add(v.X(cx - w * 0.5 - 20), v.Y(ly), v.X(cx - w * 0.5 - 20 - reach), v.Y(ly), kBlue, 0.7 * a);
    L.add(v.X(cx + w * 0.5 + 20), v.Y(ly), v.X(cx + w * 0.5 + 20 + reach), v.Y(ly), kBlue, 0.7 * a);
}

// Clip a segment to a box (Liang-Barsky); false when nothing is left.
bool clip_seg(double &x0, double &y0, double &x1, double &y1, double bx0, double by0, double bx1, double by1)
{
    double t0 = 0.0, t1 = 1.0;
    const double dx = x1 - x0, dy = y1 - y0;
    const double p[4] = {-dx, dx, -dy, dy}, q[4] = {x0 - bx0, bx1 - x0, y0 - by0, by1 - y0};
    for (int i = 0; i < 4; ++i) {
        if (p[i] == 0.0) {
            if (q[i] < 0.0) return false;
            continue;
        }
        const double r = q[i] / p[i];
        if (p[i] < 0.0) {
            if (r > t1) return false;
            if (r > t0) t0 = r;
        } else {
            if (r < t0) return false;
            if (r < t1) t1 = r;
        }
    }
    const double ax = x0 + dx * t0, ay = y0 + dy * t0;
    x1 = x0 + dx * t1;
    y1 = y0 + dy * t1;
    x0 = ax;
    y0 = ay;
    return true;
}

// The hyperspace jump: rings of a perspective tunnel scroll toward the
// camera; the stick bends the far end. All line segments, no fills; the big
// near rings are clipped to the screen so they cost nothing off it.
void tunnel(Lines &L, const View &v, const Game &g, double t, bool motion)
{
    const double k = g.tunnel();
    const double env = std::min(1.0, k / 0.12) * std::min(1.0, (1.0 - k) / 0.1 + 0.2);
    const double cx = v.w * 0.5, cy = v.h * 0.5;
    constexpr int kRings = 13, kSides = 10;
    const double zmin = 0.4, span = 9.0, spacing = span / kRings;
    const double travel = g.phase_time() * 5.5;  // depth units per second
    const double scroll = travel / spacing;
    const double frac = scroll - std::floor(scroll);
    const long first = long(std::floor(scroll));
    const double radius = 390.0;
    const double lean = g.tunnel_lean();
    auto bend = [&](double z, double *bx, double *by) {
        const double d = (z / span) * (z / span);
        *bx = lean * 420.0 * d;
        *by = (motion ? std::sin(t * 1.3) * 60.0 : 0.0) * d - 40.0 * d;
    };
    double px[kSides], py[kSides], qx[kSides], qy[kSides];
    double prev_a = 0;
    const double m = 12.0;
    auto seg = [&](double ax, double ay, double bx, double by, int col, double a) {
        if (a <= 0.1 || !clip_seg(ax, ay, bx, by, -m, -m, v.w + m, v.h + m)) return;
        L.add(v.X(ax), v.Y(ay), v.X(bx), v.Y(by), col, a);
    };
    for (int i = kRings - 1; i >= 0; --i) {  // back to front
        const double z = zmin + (double(i) + 1.0 - frac) * spacing;
        const long id = first + i;
        const double fog = std::clamp(1.25 - z / span, 0.0, 1.0) * std::clamp((z - zmin) / 0.5, 0.0, 1.0);
        const double a = env * fog;
        const double twist = double(id) * 0.21 + (motion ? t * 0.35 : 0.0);
        double bx, by;
        bend(z, &bx, &by);
        for (int j = 0; j < kSides; ++j) {
            const double ang = twist + 2 * kPi * j / kSides;
            qx[j] = cx + bx + std::cos(ang) * radius / z;
            qy[j] = cy + by + std::sin(ang) * radius * 0.82 / z;
        }
        const int col = id % 3 == 0 ? kCyan : (id % 3 == 1 ? kBlue : kWhite);
        for (int j = 0; j < kSides; ++j) {
            const int n = (j + 1) % kSides;
            seg(qx[j], qy[j], qx[n], qy[n], col, a * (col == kWhite ? 0.6 : 0.9));
        }
        if (i < kRings - 1) {
            for (int j = 0; j < kSides; j += 2) seg(px[j], py[j], qx[j], qy[j], kBlue, 0.45 * std::min(a, prev_a));
        }
        std::copy(qx, qx + kSides, px);
        std::copy(qy, qy + kSides, py);
        prev_a = a;
    }
    // Streaking stars inside the tube.
    static const std::vector<std::array<double, 3>> dust = [] {
        std::vector<std::array<double, 3>> d;
        Rng r(0x7e11ULL);
        for (int i = 0; i < 48; ++i) d.push_back({r.range(0, 2 * kPi), r.range(0.15, 0.9), r.unit()});
        return d;
    }();
    for (const auto &d : dust) {
        const double z = zmin + std::fmod(d[2] * span - travel * 1.6 + 100 * span, span);
        const double z2 = z + 0.55;
        double bx, by, bx2, by2;
        bend(z, &bx, &by);
        bend(z2, &bx2, &by2);
        const double rr = radius * d[1];
        const double ca = std::cos(d[0]), sa = std::sin(d[0]);
        const double a = env * std::clamp(1.2 - z / span, 0.0, 1.0);
        seg(cx + bx + ca * rr / z, cy + by + sa * rr / z, cx + bx2 + ca * rr / z2, cy + by2 + sa * rr / z2, kWhite, a * 0.8);
    }
}

void banner(Lines &L, const View &v, const Game &g, double t, bool tips)
{
    const double cx = v.w * 0.5;
    if (g.phase() == Phase::WaveIntro) {
        const double pt = g.phase_time();
        const double a = std::max(0.0, std::min(1.0, pt * 3.0) * std::min(1.0, (kIntroTime - pt) * 3.0));
        // "WAVE N" punches in large and settles; flanking rules sweep out from it.
        const double pop = std::max(0.0, 1.0 - pt * 4.0);
        const double size = 44 + 24 * pop * pop;
        const std::string w = "WAVE " + score_text(g.wave());
        const double ty = 300 - 12 * pop;
        text_center(L, v, w, cx, ty, size, kYellow, a);
        const double reach = (1.0 - (1.0 - std::min(1.0, pt * 2.2)) * (1.0 - std::min(1.0, pt * 2.2))) * 260.0;
        const double half = text_width(w, size) * 0.5 + 26;
        const double ly = ty + size * 0.5;
        L.add(v.X(cx - half), v.Y(ly), v.X(cx - half - reach), v.Y(ly), kOrange, 0.8 * a);
        L.add(v.X(cx + half), v.Y(ly), v.X(cx + half + reach), v.Y(ly), kOrange, 0.8 * a);
        L.add(v.X(cx - half - 10), v.Y(ly + 5), v.X(cx - half - reach * 0.7), v.Y(ly + 5), kRed, 0.5 * a);
        L.add(v.X(cx + half + 10), v.Y(ly + 5), v.X(cx + half + reach * 0.7), v.Y(ly + 5), kRed, 0.5 * a);
        if (boss_wave(g.wave())) {
            const bool on = std::fmod(t, 0.5) < 0.33;
            text_center(L, v, "WARNING", cx, 372, 34, kRed, on ? a : a * 0.45);
            text_center(L, v, "MOTHERSHIP APPROACHING:  " + boss_name(g.sector()), cx, 424, 16, kOrange, a);
            text_center(L, v, "SHOOT THE PODS TO DROP ITS SHIELD", cx, 456, 12, kCyan, 0.85 * a);
        } else {
            preview_row(L, v, g.wave(), cx, 392, t, a);
        }
        new_enemy_callouts(L, v, g, t, a);
        if (sector_start(g.wave())) sector_card(L, v, g.sector(), pt, a);
    } else if (g.phase() == Phase::Rest) {
        const double rt = g.phase_time();
        const ClearTally &c = g.tally();
        const double a = std::min(1.0, rt * 4.0) * std::min(1.0, (kRestTime - rt) * 3.0 + 0.4);
        text_center(L, v, "WAVE " + score_text(c.wave) + " CLEAR", cx, 262, 34, kGreen, a);
        if (rt > 0.2) text_center(L, v, "WAVE BONUS +" + score_text(c.wave_bonus), cx, 318, 18, kWhite, a);
        if (rt > 0.45 && c.shots > 0) {
            text_center(L, v, "HIT RATE " + score_text(c.percent) + "%", cx, 352, 18, kCyan, a);
        }
        if (rt > 0.7 && c.accuracy_bonus > 0) {
            text_center(L, v, "ACCURACY BONUS +" + score_text(c.accuracy_bonus), cx, 386, 18, kYellow,
                        std::fmod(t, 0.3) < 0.2 ? a : a * 0.55);
        }
        if (rt > 0.9 && c.sector_bonus > 0) {
            text_center(L, v, "SECTOR " + score_text(c.sector) + " SECURED  +" + score_text(c.sector_bonus), cx, 430, 22, kOrange, a);
        }
    } else if (g.phase() == Phase::Tunnel) {
        const double k = g.tunnel();
        const double a = std::min(1.0, k * 8.0) * std::min(1.0, (1.0 - k) * 8.0);
        text_center(L, v, "HYPERSPACE", cx, 128, 26, kCyan, a);
        text_center(L, v, "NEXT: SECTOR " + score_text(g.sector() + 1) + "  -  " + sector_name(g.sector() + 1), cx, 166, 14, kWhite,
                    0.85 * a);
        if (k * kTunnelTime > kTunnelSkipAfter) text_center(L, v, "FIRE TO SKIP", cx, v.h - 60, 12, kBlue, 0.8 * a);
    } else if (g.phase() == Phase::Respawn) {
        if (std::fmod(t, 0.6) < 0.4) text_center(L, v, "READY", cx, v.h * 0.5 - 70, 30, kGreen);
    } else if (g.phase() == Phase::Playing && tips && g.tip() != 0) {
        const double a = std::min(1.0, g.tip_time() * 3.0) * std::min(1.0, (kCrateTip - g.tip_time()) * 2.0);
        if (g.tip() == 2) {
            text_center(L, v, "GOLD CRATE: EXTRA SHIP", cx, v.h - 130, 18, kYellow, a);
        } else {
            text_center(L, v, "BONUS CRATE: +500 AND FULL SHIELD", cx, v.h - 130, 16, kCyan, a);
        }
    }
}

void popups(Lines &L, const View &v, const Game &g)
{
    for (const auto &p : g.popups()) {
        const double k = p.life / p.max_life;
        const double a = std::min(1.0, (1.0 - k) * 2.2);
        const double pop = 1.0 + 0.5 * std::max(0.0, 1.0 - p.life * 7.0);
        switch (p.kind) {
        case PopupKind::Graze: text_center(L, v, "+" + score_text(p.value), p.pos.x, p.pos.y - 26 - 10 * (1.0 - k), 15 * pop, kCyan, a); break;
        case PopupKind::Combo:
            text_center(L, v, "COMBO X" + score_text(p.chain) + "  +" + score_text(p.value), p.pos.x, p.pos.y - 8, 16 * pop, kYellow, a);
            break;
        case PopupKind::Crate: text_center(L, v, "+" + score_text(p.value), p.pos.x, p.pos.y - 6, 15 * pop, kRed, a); break;
        case PopupKind::Life: text_center(L, v, "1UP", p.pos.x, p.pos.y - 8, 24 * pop, kYellow, a); break;
        }
    }
}

// A fuse ring around the ship while it is invulnerable: it burns down clockwise.
void safe_ring(Lines &L, const View &v, const Ship &s, double invuln, double t)
{
    if (!s.alive || invuln <= 0) return;
    const int n = 24;
    const int shown = int(std::ceil(n * std::min(1.0, invuln / 2.5)));
    const bool urgent = invuln < 0.8;
    if (urgent && std::fmod(t, 0.16) < 0.08) return;
    wrapped(v, s.pos.x, s.pos.y, 40, [&](double x, double y) {
        for (int i = 0; i < shown; ++i) {
            const double a0 = -kPi * 0.5 + 2 * kPi * i / n, a1 = a0 + 2 * kPi / n * 0.55;
            const double r = 35.0;
            L.add(v.X(x + std::cos(a0) * r), v.Y(y + std::sin(a0) * r), v.X(x + std::cos(a1) * r), v.Y(y + std::sin(a1) * r), kCyan,
                  urgent ? 0.8 : 0.5);
        }
    });
}

// Where the ship will come back, while the field clears around the centre.
void respawn_marker(Lines &L, const View &v, const Game &g, double t)
{
    const double x = g.world_w() * 0.5, y = g.world_h() * 0.5;
    const double pulse = 0.5 + 0.5 * std::sin(t * 7.0);
    const int n = 20;
    for (int i = 0; i < n; ++i) {
        const double a0 = t * 0.8 + 2 * kPi * i / n, a1 = a0 + 2 * kPi / n * 0.4;
        const double r = 30.0 + 4.0 * pulse;
        L.add(v.X(x + std::cos(a0) * r), v.Y(y + std::sin(a0) * r), v.X(x + std::cos(a1) * r), v.Y(y + std::sin(a1) * r), kGreen,
              0.35 + 0.35 * pulse);
    }
}
}  // namespace

namespace {

void dashed_ring(Lines &L, const View &v, double x, double y, double r, int n, double phase, double fill, int color, double a)
{
    for (int i = 0; i < n; ++i) {
        const double a0 = phase + 2 * kPi * i / n, a1 = a0 + 2 * kPi / n * fill;
        L.add(v.X(x + std::cos(a0) * r), v.Y(y + std::sin(a0) * r), v.X(x + std::cos(a1) * r), v.Y(y + std::sin(a1) * r), color, a);
    }
}

// Attack telegraph: a ring closing in on the shooter and a dashed sight line
// along the locked aim. The mothership core shows every barrel of its spread.
void telegraph(Lines &L, const View &v, const Game &g, const Enemy &e, double x, double y, double t)
{
    const double c = attack_charge(e);
    if (c <= 0.0 || g.phase() != Phase::Playing) return;
    if (e.kind == Kind::Core) {
        const bool exposed = g.pods_left() == 0;
        const int shots = exposed ? 7 : 3;
        const double spread = exposed ? 0.95 : 0.5;
        const double aim = std::isnan(e.aim) ? 0.0 : e.aim;
        for (int i = 0; i < shots; ++i) {
            const double a = aim + spread * (double(i) / (shots - 1) - 0.5);
            const double r0 = e.radius + 8, r1 = r0 + 40 + 170 * c;
            L.add(v.X(x + std::cos(a) * r0), v.Y(y + std::sin(a) * r0), v.X(x + std::cos(a) * r1), v.Y(y + std::sin(a) * r1), kRed,
                  0.25 + 0.6 * c);
        }
        dashed_ring(L, v, x, y, e.radius * (0.42 - 0.2 * c), 8, t * 6.0, 0.6, kWhite, 0.4 + 0.6 * c);
        return;
    }
    dashed_ring(L, v, x, y, e.radius * (2.5 - 1.3 * c), 8, t * 4.0, 0.5, kRed, 0.25 + 0.7 * c);
    if (!std::isnan(e.aim)) {
        const Vec2 d = from_angle(e.aim);
        const double len = 30 + 90 * c;
        for (double k = 0; k < len; k += 14) {
            const double a0 = e.radius + 6 + k, a1 = a0 + 7;
            L.add(v.X(x + d.x * a0), v.Y(y + d.y * a0), v.X(x + d.x * a1), v.Y(y + d.y * a1), kRed, 0.3 + 0.7 * c);
        }
    }
}

// A reinforcement gate: two counter-turning diamonds open up, and the shape
// that is about to arrive fades in at the centre.
void gate(Lines &L, const View &v, const Gate &gt, double t)
{
    const double k = std::clamp(gt.t / kGateTime, 0.0, 1.0);
    const double open = 1.0 - (1.0 - k) * (1.0 - k);
    const double r = 14 + 46 * open;
    wrapped(v, gt.pos.x, gt.pos.y, r + 10, [&](double x, double y) {
        for (int s = 0; s < 2; ++s) {
            const double rot = (s ? -1.0 : 1.0) * t * 3.0 + s * kPi / 4;
            const double rr = r * (s ? 0.72 : 1.0);
            for (int i = 0; i < 4; ++i) {
                const double a0 = rot + i * kPi / 2, a1 = a0 + kPi / 2;
                L.add(v.X(x + std::cos(a0) * rr), v.Y(y + std::sin(a0) * rr), v.X(x + std::cos(a1) * rr), v.Y(y + std::sin(a1) * rr),
                      s ? kWhite : kCyan, 0.4 + 0.5 * k);
            }
        }
        dashed_ring(L, v, x, y, r * 1.25, 16, -t * 1.5, 0.35, kBlue, 0.6 * (1.0 - k) + 0.2);
        model(L, v, enemy_model(gt.kind), t * 0.8, t * 0.6, t, kind_radius(gt.kind, gt.size) * 0.9, x, y, 0.15 + 0.6 * k * k);
    });
}

// Mothership parts. The core turns with its pods; the pods carry the shape
// they peel off into; struts tie each pod to the rim.
void boss_part(Lines &L, const View &v, const Game &g, const Enemy &e, double x, double y, double t, double alpha)
{
    const int flash = e.flash > 0 ? int(kWhite) : -1;
    if (e.kind == Kind::Core) {
        model(L, v, enemy_model(Kind::Core), std::sin(e.rx) * 0.35, std::sin(e.ry) * 0.35, e.rz, e.radius, x, y, alpha, flash);
        if (g.pods_left() > 0) dashed_ring(L, v, x, y, e.radius * 1.2, 20, -t * 0.8, 0.55, kCyan, 0.35 + 0.15 * std::sin(t * 5.0));
        return;
    }
    const Enemy *c = g.core();
    double rz = t;
    if (c) {
        const Vec2 d = torus_delta({x, y}, c->pos, g.world_w(), g.world_h());
        const double len = std::max(1e-6, length(d));
        const Vec2 u = d * (1.0 / len), side{-u.y * 7.0, u.x * 7.0};
        rz = std::atan2(d.y, d.x);
        const double a0 = e.radius * 1.05, a1 = len - c->radius * 0.98;
        for (int s = -1; s <= 1; s += 2) {
            L.add(v.X(x + u.x * a0 + side.x * s), v.Y(y + u.y * a0 + side.y * s), v.X(x + u.x * a1 + side.x * s * 0.6),
                  v.Y(y + u.y * a1 + side.y * s * 0.6), kOrange, 0.55 * alpha);
        }
    }
    model(L, v, enemy_model(Kind::Pod), 0, 0, rz, e.radius, x, y, alpha, flash);
    const Kind inner = pod_peel(e.slot);
    model(L, v, enemy_model(inner), std::sin(t + e.slot) * 0.5, std::cos(t * 0.8 + e.slot) * 0.5, t * 0.9 + e.slot, e.radius * 0.58, x, y,
          alpha, flash);
}

}  // namespace

void draw_game(cairo_t *cr, int wpx, int hpx, const Game &g, const DrawOptions &opt, bool show_hud)
{
    g_alert = {0, 0, 0};
    g_beam = opt.beam;
    use_theme(sector_theme(g.sector()));
    const View v = make_view(wpx, hpx, g.world_w(), g.world_h());
    // Screen shake moves the playfield (not the HUD); trauma decays inside the game.
    View vw = v;
    Fx fx;
    fx.on = opt.motion;
    fx.tick = opt.frame / 2;
    fx.scale = v.scale;
    if (opt.motion && g.punch_zoom() > 0.0) {
        // Camera punch-in: zoom toward the explosion and pull it a little toward the centre.
        const double z = 1.0 + g.punch_zoom();
        const Vec2 f = g.punch_focus();
        const double fx = v.X(f.x), fy = v.Y(f.y);
        const double pull = std::min(1.0, g.punch_zoom() * 1.5);
        const double tx = fx + (wpx * 0.5 - fx) * pull, ty = fy + (hpx * 0.5 - fy) * pull;
        vw.scale = v.scale * z;
        vw.ox = tx - f.x * vw.scale;
        vw.oy = ty - f.y * vw.scale;
        vw.bx0 = (0 - vw.ox) / vw.scale;
        vw.bx1 = (wpx - vw.ox) / vw.scale;
        vw.by0 = (0 - vw.oy) / vw.scale;
        vw.by1 = (hpx - vw.oy) / vw.scale;
    }
    if (g.red_alert() && show_hud) {
        const double pulse = opt.motion ? 0.55 + 0.45 * (0.5 + 0.5 * std::sin(opt.time * 4.5)) : 0.8;
        g_alert = {0.12 * pulse, 0.07 * pulse, 0.07 * pulse};
    }
    if (opt.motion && g.shake() > 0.0) {
        const double amp = 9.0 * std::pow(g.shake(), 1.5) * v.scale;
        const double t = opt.time;
        vw.ox += amp * (std::sin(t * 47.0) + 0.6 * std::sin(t * 91.3 + 1.7)) / 1.6;
        vw.oy += amp * (std::sin(t * 53.1 + 0.9) + 0.6 * std::sin(t * 83.7 + 2.9)) / 1.6;
    }
    Lines L;
    if (g.phase() == Phase::Tunnel) {
        Lines T;
        T.set_light_glow(true);
        tunnel(T, vw, g, opt.time, opt.motion);
        T.flush(cr, v.unit, opt.glow);
    } else {
        stars(cr, vw, opt.time, g.warp());
    }
    uint32_t id = 0;
    for (const auto &e : g.enemies()) {
        fx.obj(L, id++);
        const double alpha = speed_alpha(length(e.vel), 0.84, 130.0);
        const bool life_crate = e.kind == Kind::Crate && e.size >= 2;
        const double reach = e.kind == Kind::Core ? e.radius * 4.0 : (e.kind == Kind::Prism ? e.radius * 4.5 : e.radius * 1.3);
        wrapped(vw, e.pos.x, e.pos.y, reach, [&](double x, double y) {
            if (e.kind == Kind::Core || e.kind == Kind::Pod) {
                boss_part(L, vw, g, e, x, y, opt.time, alpha);
                telegraph(L, vw, g, e, x, y, opt.time);
                return;
            }
            telegraph(L, vw, g, e, x, y, opt.time);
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
            model(L, vw, enemy_model(e.kind), rx, ry, e.rz, e.radius, x, y, alpha, life_crate ? int(kYellow) : (e.flash > 0 ? int(kWhite) : -1));
            if (life_crate) {
                // The rare gold crate: a turning dashed ring and a 1UP tag.
                const int n = 12;
                for (int i = 0; i < n; ++i) {
                    const double a0 = opt.time * 2.4 + 2 * kPi * i / n, a1 = a0 + 2 * kPi / n * 0.5;
                    const double r = e.radius * 1.5;
                    L.add(vw.X(x + std::cos(a0) * r), vw.Y(y + std::sin(a0) * r), vw.X(x + std::cos(a1) * r), vw.Y(y + std::sin(a1) * r),
                          kYellow, 0.85);
                }
                text_center(L, vw, "1UP", x, y - e.radius * 1.5 - 16, 11, kYellow, std::fmod(opt.time, 0.5) < 0.35 ? 1.0 : 0.5);
            }
        });
    }
    fx.steady(L);
    for (const auto &f : g.split_flashes()) split_flash(L, vw, f);
    for (const auto &gt : g.gates()) gate(L, vw, gt, opt.time);
    for (const auto &b : g.bullets()) {
        const double sp = std::max(1.0, length(b.vel));
        const Vec2 d = b.vel * (1.0 / sp);
        if (b.hostile) {
            const double r = 5;
            const double a = opt.time * 12.0;
            for (int i = 0; i < 4; ++i) {
                const double a0 = a + i * kPi / 2, a1 = a0 + kPi / 2;
                L.add(vw.X(b.pos.x + std::cos(a0) * r), vw.Y(b.pos.y + std::sin(a0) * r), vw.X(b.pos.x + std::cos(a1) * r),
                      vw.Y(b.pos.y + std::sin(a1) * r), i % 2 ? kOrange : kRed);
            }
        } else {
            L.add(vw.X(b.pos.x - d.x * 9), vw.Y(b.pos.y - d.y * 9), vw.X(b.pos.x), vw.Y(b.pos.y), b.owner == 0 ? kGreen : kRed, 0.7);
            L.add(vw.X(b.pos.x - d.x * 2), vw.Y(b.pos.y - d.y * 2), vw.X(b.pos.x + d.x * 1), vw.Y(b.pos.y + d.y * 1), kWhite);
        }
    }
    for (const auto &s : g.shards()) {
        const double a = (1.0 - s.life / s.max_life) * speed_alpha(length(s.vel), 0.55, 120.0);
        const Vec2 d = from_angle(s.angle) * (s.len * 0.5);
        L.add(vw.X(s.pos.x - d.x), vw.Y(s.pos.y - d.y), vw.X(s.pos.x + d.x), vw.Y(s.pos.y + d.y), s.color, a);
    }
    for (const auto &db : g.debris()) {
        // Long wire pieces of the wreck; they glow hot and cool as they slow.
        const double k = db.life / db.max_life;
        const double a = std::pow(1.0 - k, 0.8) * speed_alpha(length(db.vel), 0.6, 110.0);
        const Vec2 d = from_angle(db.angle) * (db.len * 0.5);
        L.add(vw.X(db.pos.x - d.x), vw.Y(db.pos.y - d.y), vw.X(db.pos.x + d.x), vw.Y(db.pos.y + d.y), db.color, a);
    }
    for (const auto &sp : g.sparks()) {
        const double k = sp.life / sp.max_life;
        const double reach = 4.0 + sp.reach * (1.0 - (1.0 - k) * (1.0 - k));
        for (int i = 0; i < sp.count; ++i) {
            const double a = sp.angle + 2 * kPi * i / sp.count + (i % 2) * 0.25;
            const double r0 = 2.0 + reach * 0.35;
            L.add(vw.X(sp.pos.x + std::cos(a) * r0), vw.Y(sp.pos.y + std::sin(a) * r0), vw.X(sp.pos.x + std::cos(a) * reach),
                  vw.Y(sp.pos.y + std::sin(a) * reach), sp.color, 1.0 - k);
        }
    }
    for (const auto &r : g.rings()) {
        if (r.life < 0) continue;
        const double k = r.life / r.max_life;
        const double rad = r.radius * (0.15 + 0.85 * (1.0 - (1.0 - k) * (1.0 - k)));
        const int n = 24;
        wrapped(vw, r.pos.x, r.pos.y, rad, [&](double x, double y) {
            for (int i = 0; i < n; i += 1) {
                const double a0 = 2 * kPi * i / n, a1 = a0 + 2 * kPi / n * 0.55;
                L.add(vw.X(x + std::cos(a0) * rad), vw.Y(y + std::sin(a0) * rad), vw.X(x + std::cos(a1) * rad),
                      vw.Y(y + std::sin(a1) * rad), r.color, (1.0 - k) * 0.9);
            }
        });
    }
    const bool blink = g.invulnerable() > 0;
    fx.obj(L, 9001);
    ship(L, vw, g.ship(), ShipModel::Kestrel, opt.time, blink, opt.motion);
    fx.steady(L);
    if (g.shield_on()) {
        shield_lattice(L, vw, g.ship().pos, opt.time, g.shield(), g.shield_flash());
        if (g.shield() < 0.28) {
            // Calm mode keeps the warning but holds the crackle still.
            shield_crackle(L, vw, g.ship().pos, opt.time, g.shield(), opt.motion ? 1 + opt.frame / 3 : 0);
        } else {
            shield_ring(L, vw, g.ship().pos, opt.time, g.shield());
        }
    }
    safe_ring(L, vw, g.ship(), g.invulnerable(), opt.time);
    if (g.phase() == Phase::Respawn) respawn_marker(L, vw, g, opt.time);
    popups(L, vw, g);
    L.flush(cr, v.unit, opt.glow);
    letterbox(cr, v, std::max(letterbox_amount(g), g.slow_motion() && opt.motion ? 0.5 : 0.0));
    if (g.phase() == Phase::Tunnel && opt.motion && g.tunnel() > 0.9 && !g.tunnel_skipped()) {
        // Arrival flash at the end of the jump (a fade, not a strobe).
        const double f = (g.tunnel() - 0.9) / 0.1;
        cairo_set_source_rgba(cr, g_star.r, g_star.g, g_star.b, 0.35 * f * f);
        cairo_set_operator(cr, CAIRO_OPERATOR_ADD);
        cairo_paint(cr);
        cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    }
    if (show_hud) {
        hud(L, v, g, opt.time, opt.motion);
        banner(L, v, g, opt.time, opt.tips);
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

// Each letter takes the next colour in a short palette, and the palette
// steps along with time (an 80s cabinet marquee); one letter flashes white.
void text_cycle(Lines &L, const View &v, const std::string &s, double cx, double y, double size, const int *pal, int pal_n, double t,
                double rate, int flash)
{
    const double x0 = cx - text_width(s, size) * 0.5;
    const double adv = kGlyphAdvance * size / kGlyphH;
    const int step = int(t * rate);
    for (size_t i = 0; i < s.size(); ++i) {
        const int col = i == size_t(flash) ? int(kWhite) : pal[(int(i) + step) % pal_n];
        text(L, v, std::string(1, s[i]), x0 + double(i) * adv, y, size, col);
    }
}

void logo(Lines &L, const View &v, double cy, double t, bool cycle)
{
    const double size = 92;
    const std::string a = "LUNDUKE", b = "SPACE";
    // Two passes, slightly apart, give the logo a double-beam outline.
    if (cycle) {
        static const int top[] = {kGreen, kCyan, kBlue, kCyan};
        static const int bot[] = {kYellow, kOrange, kRed, kOrange, kYellow, kYellow};
        const int sweep = int(t * 7.0) % 16;
        text_cycle(L, v, a, v.w * 0.5, cy, size * 0.62, top, 4, t, 3.0, sweep < 7 ? sweep : -1);
        text_cycle(L, v, b, v.w * 0.5, cy + size * 0.8, size, bot, 6, t, 2.5, (sweep >= 8 && sweep < 13) ? sweep - 8 : -1);
    } else {
        text_center(L, v, a, v.w * 0.5, cy, size * 0.62, kGreen);
        text_center(L, v, b, v.w * 0.5, cy + size * 0.8, size, kYellow);
    }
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

void gallery(Lines &L, const View &v, double x, double y, double t, int spot = -1)
{
    double yy = y;
    int i = 0;
    for (const auto &it : kGallery) {
        const double dimmer = spot < 0 || spot == i ? 1.0 : 0.55;
        const double r = it.kind == Kind::Crate ? 14 : 22;
        const bool solid = it.kind == Kind::Cube || it.kind == Kind::Crate || it.kind == Kind::Prism;
        const double rx = solid ? t * 0.7 + i : std::sin(t * 0.7 + i) * 0.5;
        const double ry = solid ? t * 0.9 + i * 0.5 : std::sin(t * 0.9 + i) * 0.5;
        model(L, v, enemy_model(it.kind), rx, ry, t * 0.4 + i, r, x, yy + 18, dimmer);
        text(L, v, it.name, x + 44, yy + 6, 15, kind_color(it.kind), dimmer);
        text(L, v, it.points, x + 44, yy + 26, 11, kWhite, 0.7 * dimmer);
        if (spot == i) text(L, v, ">", x - 26 + std::sin(t * 6.0) * 3.0, yy + 8, 15, kYellow);
        yy += 62;
        ++i;
    }
}

void title(cairo_t *cr, int wpx, int hpx, const App &app, const DrawOptions &opt)
{
    const View v = make_view(wpx, hpx, app.world_w(), kWorldH);
    stars(cr, v, opt.time);
    Lines L;
    logo(L, v, 70, opt.time, true);
    const auto &items = app.title_items();
    double y = 410;
    for (size_t i = 0; i < items.size(); ++i) {
        menu_row(L, v, app.label(items[i]), v.w * 0.5, y, 24, int(i) == app.menu_index(), opt.time);
        y += 48;
    }
    gallery(L, v, std::max(60.0, v.w * 0.5 - 520), 380, opt.time, int(opt.time / 1.6) % 7);
    // Right column: the best score and a ship showcase.
    const double rx = std::min(v.w - 60.0, v.w * 0.5 + 520);
    const auto &top = app.scores().entries();
    text_center(L, v, "BEST", rx - 70, 390, 15, kCyan);
    if (!top.empty()) {
        text_center(L, v, top.front().name, rx - 70, 418, 20, kYellow);
        text_center(L, v, score_text(top.front().score), rx - 70, 450, 20, kYellow);
    }
    model(L, v, ship_model(ShipModel::Kestrel), 0, 0, opt.time * 0.8, 32, rx - 70, 560);
    text_center(L, v, "KESTREL", rx - 70, 610, 11, kWhite, 0.7);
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
    text(L, v, "WAVE", cx + 200, y - 44, 13, kCyan, 0.8);
    for (size_t i = 0; i < HighScores::kSize; ++i) {
        const bool fresh = int(i) == app.last_rank();
        const int col = fresh ? kYellow : (i == 0 ? kGreen : kWhite);
        // Rows slide in one after another; the leader pulses once settled.
        const double rise = std::clamp((app.screen_time() - 0.12 * double(i)) * 4.0, 0.0, 1.0);
        const double slide = (1.0 - rise) * 80.0;
        const double lead = i == 0 && rise >= 1.0 ? 0.8 + 0.2 * std::sin(opt.time * 4.0) : 1.0;
        const double a = (fresh && std::fmod(opt.time, 0.5) < 0.2 ? 0.4 : 1.0) * rise * lead;
        text(L, v, score_text(long(i + 1)) + ".", cx - 330 - slide, y, 22, col, a);
        if (i < e.size()) {
            text(L, v, e[i].name, cx - 200 - slide, y, 22, col, a);
            const std::string s = score_text(e[i].score);
            text(L, v, s, cx + 90 - text_width(s, 22) - slide, y, 22, col, a);
            text(L, v, score_text(e[i].wave), cx + 210 - slide, y, 22, col, a);
        } else {
            text(L, v, "---", cx - 200 - slide, y, 22, kBlue, 0.6 * rise);
        }
        y += 52;
    }
    {
        // A marquee crawls along the bottom edge.
        const std::string m = "LUNDUKE SPACE  -  ROTATE  THRUST  FIRE  -  SHIELD UP FOR THE BIG ONES  -  BEAT THE HIGH SCORE  -  ";
        const double mw = text_width(m, 12);
        const double x = v.w - std::fmod(opt.time * 110.0, v.w + mw);
        if (x < v.w) text(L, v, m, x, kWorldH - 44, 12, kBlue, 0.9);
    }
    text_center(L, v, "PRESS FIRE", v.w * 0.5, kWorldH - 90, 18, kCyan, std::fmod(opt.time, 1.0) < 0.6 ? 1.0 : 0.3);
    L.flush(cr, v.unit, opt.glow);
}

void options_screen(cairo_t *cr, int wpx, int hpx, const App &app, const DrawOptions &opt)
{
    const View v = make_view(wpx, hpx, app.world_w(), kWorldH);
    stars(cr, v, opt.time);
    Lines L;
    text_center(L, v, "OPTIONS", v.w * 0.5, 70, 44, kYellow);
    const auto &items = app.option_items();
    double y = 200;
    for (size_t i = 0; i < items.size(); ++i) {
        const TitleItem it = items[i];
        const bool sel = int(i) == app.option_index();
        menu_row(L, v, app.label(it), v.w * 0.5, y, 24, sel, opt.time);
        if (it == TitleItem::Music || it == TitleItem::Sfx) {
            // A ten-step level meter under the row.
            const int lv = it == TitleItem::Music ? app.music_volume() : app.sfx_volume();
            const double bw = 240, x0 = v.w * 0.5 - bw * 0.5, by = y + 34;
            for (int k = 0; k < 10; ++k) {
                const double x = x0 + k * bw / 10.0 + 3;
                const bool on = k < lv;
                L.add(v.X(x), v.Y(by), v.X(x + bw / 10.0 - 6), v.Y(by), on ? (k >= 8 ? kOrange : kGreen) : kBlue, on ? 0.9 : 0.35);
                if (on) L.add(v.X(x), v.Y(by - 3), v.X(x + bw / 10.0 - 6), v.Y(by - 3), k >= 8 ? kOrange : kGreen, 0.6);
            }
            y += 20;
        }
        y += 58;
    }
    const char *hint = "";
    switch (items[size_t(app.option_index())]) {
    case TitleItem::Display: hint = "VECTOR, OR A CRT COLOR / B&W TV FILTER ON TOP"; break;
    case TitleItem::Effects: hint = "SCREEN SHAKE, FLICKER, JITTER AND CAMERA PUNCH"; break;
    case TitleItem::Beam: hint = "XY: HOT CORNERS AND DIMMER LONG SPANS   FLAT: EVEN LINES"; break;
    case TitleItem::Sound: hint = "ALL SOUND ON OR OFF"; break;
    case TitleItem::Music: hint = "CHIP MUSIC THAT FOLLOWS THE FIGHT (NEEDS SOUND ON)"; break;
    case TitleItem::Sfx: hint = "EFFECTS, ENGINE AND SHIELD (NEEDS SOUND ON)"; break;
    default: hint = "BACK TO THE TITLE"; break;
    }
    text_center(L, v, hint, v.w * 0.5, kWorldH - 110, 13, kCyan, 0.8);
    text_center(L, v, "UP / DOWN  CHOOSE      LEFT / RIGHT  CHANGE      B / ESC  BACK", v.w * 0.5, kWorldH - 70, 12, kWhite, 0.6);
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
        {"SOUND", "M", "OPTIONS"},
        {"DISPLAY", "C", "Y"},
        {"SHAKE/FLICKER", "F", "OPTIONS"},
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
    default:
        break;
    }
    if (app.screen() == Screen::Play && app.extra_life_flash() > 0 && std::fmod(opt.time, 0.3) < 0.2) {
        text_center(L, v, "EXTRA SHIP", v.w * 0.5, 110, 20, kGreen);
    }
    L.flush(cr, v.unit, opt.glow);
}

}  // namespace

// Attract demo captions: a bracket and tag on the autopilot ship, and a blinking
// prompt along the bottom.
void demo_captions(cairo_t *cr, int wpx, int hpx, const Game &g, const DrawOptions &opt)
{
    const View v = make_view(wpx, hpx, g.world_w(), g.world_h());
    Lines L;
    if (g.ship().alive) {
        const Vec2 p = g.ship().pos;
        const double r = 30, k = 8;
        const int col = kCyan;
        auto seg = [&](double ax, double ay, double bx, double by) { L.add(v.X(ax), v.Y(ay), v.X(bx), v.Y(by), col, 0.7); };
        seg(p.x - r, p.y - r, p.x - r + k, p.y - r); seg(p.x - r, p.y - r, p.x - r, p.y - r + k);
        seg(p.x + r, p.y - r, p.x + r - k, p.y - r); seg(p.x + r, p.y - r, p.x + r, p.y - r + k);
        seg(p.x - r, p.y + r, p.x - r + k, p.y + r); seg(p.x - r, p.y + r, p.x - r, p.y + r - k);
        seg(p.x + r, p.y + r, p.x + r - k, p.y + r); seg(p.x + r, p.y + r, p.x + r, p.y + r - k);
        text_center(L, v, "AUTOPILOT", p.x, p.y + r + 6, 9, kCyan, 0.8);
    }
    text_center(L, v, "DEMO PLAY", v.w * 0.5, kWorldH - 78, 14, kCyan, 0.9);
    text_center(L, v, "PRESS ANY BUTTON TO PLAY", v.w * 0.5, kWorldH - 52, 18, kYellow, std::fmod(opt.time, 1.0) < 0.62 ? 1.0 : 0.25);
    L.flush(cr, v.unit, opt.glow);
}

// d = max(d, prev * k / 256), and prev = d. Most of a vector frame is black (colour channels only; alpha is always 255), so 64-byte
// blocks where both the new frame and the trail are empty are skipped after a read-only
// check; only blocks with something in them are blended and written back.
// Little-endian ARGB32: the alpha byte (always 255) is the top byte of each pixel.
constexpr std::uint64_t kColourMask = 0x00FFFFFF00FFFFFFull;

static void afterglow_blend(std::uint8_t *data, int stride, int w, int h, int k, std::vector<std::uint8_t> &prev)
{
    const size_t row = size_t(w) * 4;
    const std::uint16_t kk = std::uint16_t(k);
    for (int y = 0; y < h; ++y) {
        std::uint8_t *d = data + size_t(y) * size_t(stride);
        std::uint8_t *p = prev.data() + size_t(y) * row;
        size_t i = 0;
        for (; i + 64 <= row; i += 64) {
            std::uint64_t dv[8], pv[8];
            std::memcpy(dv, d + i, 64);
            std::memcpy(pv, p + i, 64);
            std::uint64_t any = 0;
            for (int j = 0; j < 8; ++j) any |= (dv[j] | pv[j]) & kColourMask;
            if (!any) continue;
            for (int j = 0; j < 64; ++j) {
                const std::uint16_t decayed = std::uint16_t((std::uint16_t(p[i + size_t(j)]) * kk) >> 8);
                const std::uint16_t c = d[i + size_t(j)];
                const std::uint8_t m = std::uint8_t(c > decayed ? c : decayed);
                d[i + size_t(j)] = m;
                p[i + size_t(j)] = m;
            }
        }
        for (; i < row; ++i) {
            const std::uint16_t decayed = std::uint16_t((std::uint16_t(p[i]) * kk) >> 8);
            const std::uint16_t c = d[i];
            const std::uint8_t m = std::uint8_t(c > decayed ? c : decayed);
            d[i] = m;
            p[i] = m;
        }
    }
}

void Afterglow::apply(std::uint8_t *data, int stride, int width, int height, double dt)
{
    if (!data || width < 1 || height < 1 || stride < width * 4) return;
    const size_t row = size_t(width) * 4;
    if (w_ != width || h_ != height || prev_.size() != row * size_t(height)) {
        w_ = width;
        h_ = height;
        prev_.resize(row * size_t(height));
        for (int y = 0; y < height; ++y) std::copy(data + size_t(y) * size_t(stride), data + size_t(y) * size_t(stride) + row, prev_.begin() + long(size_t(y) * row));
        return;
    }
    const double decay = std::exp(-std::max(0.0, dt) / std::max(1e-3, tau_));
    const int k = std::clamp(int(decay * 256.0), 0, 255);
    afterglow_blend(data, stride, width, height, k, prev_);
}

void draw_app(cairo_t *cr, int wpx, int hpx, const App &app, const DrawOptions &opt_in)
{
    DrawOptions opt = opt_in;
    opt.motion = app.motion_fx();
    opt.beam = app.beam();
    g_beam = opt.beam;
    use_theme(0);
    opt.tips = app.screen() != Screen::Demo;
    cairo_save(cr);
    cairo_set_source_rgb(cr, 0, 0, 0);
    cairo_paint(cr);
    switch (app.screen()) {
    case Screen::Title: title(cr, wpx, hpx, app, opt); break;
    case Screen::Scores: scores_screen(cr, wpx, hpx, app, opt); break;
    case Screen::Controls: controls_screen(cr, wpx, hpx, app, opt); break;
    case Screen::Options: options_screen(cr, wpx, hpx, app, opt); break;
    case Screen::Demo:
        if (app.demo()) {
            draw_game(cr, wpx, hpx, *app.demo(), opt, true);
            demo_captions(cr, wpx, hpx, *app.demo(), opt);
        }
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
    // Attract and menu screens fade in from black.
    if (app.screen() == Screen::Title || app.screen() == Screen::Scores || app.screen() == Screen::Controls || app.screen() == Screen::Options ||
        app.screen() == Screen::Demo) {
        const double fade = 1.0 - app.screen_time() * (app.screen() == Screen::Demo ? 2.0 : 4.0);
        if (fade > 0.0) dim(cr, wpx, hpx, std::min(1.0, fade));
    }
    overlay_text(cr, wpx, hpx, app, opt);
    cairo_restore(cr);
    cairo_surface_t *s = cairo_get_target(cr);
    const bool image = cairo_surface_get_type(s) == CAIRO_SURFACE_TYPE_IMAGE && cairo_image_surface_get_format(s) == CAIRO_FORMAT_ARGB32;
    if (image && (opt.afterglow || app.display() != DisplayMode::Vector)) {
        cairo_surface_flush(s);
        std::uint8_t *data = cairo_image_surface_get_data(s);
        const int stride = cairo_image_surface_get_stride(s), w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s);
        if (opt.afterglow) opt.afterglow->apply(data, stride, w, h, opt.dt);
        if (app.display() != DisplayMode::Vector) crt_apply(data, stride, w, h, app.display(), opt.frame, app.motion_fx());
        cairo_surface_mark_dirty(s);
    }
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

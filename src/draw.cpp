// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Bryan Lunduke
// See COPYING.

#include "draw.hpp"

#include "hitshape.hpp"
#include "input.hpp"

#include "models.hpp"
#include "stroke_font.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <deque>
#include <map>
#include <memory>
#include <string>
#include <vector>
#if defined(__SSE2__)
#include <emmintrin.h>
#endif

namespace space {

namespace {
constexpr double kPi = 3.14159265358979323846;

// Per-worker line scratch, reused frame to frame. Indexed by the pool's worker
// id (0 is the calling thread); a plain array rather than thread_local, which
// would need __cxa_thread_atexit (missing from the Windows runtime under Wine).
struct LineScratch {
    std::vector<Seg2> mine;     // one band's segments
    std::vector<Seg2> cls[3];   // XY beam dwell classes
};
LineScratch g_line_scratch[kMaxParallel];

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
bool g_motion = true;  // shake / flicker on (DrawOptions::motion); off, nothing blinks
bool g_hit_stop = false;  // brighter beam during the draw-only hit-stop
// The widest, faintest halo stroke. The CRT modes' own bloom already spreads
// every line that far, so they skip it (about a third of a busy frame's paint
// on four cores) and the picture after the CRT pass stays the same to the eye.
bool g_wide_halo = true;
constexpr double kCrtInnerHalo = 0.26;

// A blinking cue: `hi` for the first `on` seconds of every `period`, else `lo`.
// With shake and flicker off it holds steady at `hi` (accessibility).
double blink_a(double t, double period, double on, double lo, double hi = 1.0)
{
    if (!g_motion) return hi;
    return std::fmod(t, period) < on ? hi : lo;
}
bool blink_on(double t, double period, double on) { return !g_motion || std::fmod(t, period) < on; }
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

// The vectors a Lines fills, kept between frames so a frame reuses their
// capacity instead of allocating thousands of times. Draw is single-threaded;
// Lines take a store from the pool and hand it back when they go away.
struct LineStore {
    std::vector<Seg2> buckets[kPalCount * 16];
    std::vector<int> used;  // bucket keys with lines this frame
    struct Custom {
        Seg2 seg;
        Rgb c;
        double alpha;
    };
    std::vector<Custom> custom;
    std::vector<std::vector<Seg2>> singles;
    struct Set {
        const std::vector<Seg2> *segs;
        Rgb c;
        double alpha;
    };
    std::vector<Set> sets;
    struct Dot {
        float x, y, r, g, b;
    };
    std::vector<Dot> dots;
    void reset()
    {
        for (int k : used) buckets[k].clear();
        used.clear();
        custom.clear();
        sets.clear();
        dots.clear();
    }
};

class LinePool {
public:
    LineStore *take()
    {
        if (free_.empty()) {
            all_.push_back(std::make_unique<LineStore>());
            return all_.back().get();
        }
        LineStore *st = free_.back();
        free_.pop_back();
        return st;
    }
    void give(LineStore *st)
    {
        st->reset();
        free_.push_back(st);
    }

private:
    std::vector<std::unique_ptr<LineStore>> all_;
    std::vector<LineStore *> free_;
};

LinePool &line_pool()
{
    static LinePool pool;
    return pool;
}

class Lines {
public:
    Lines() : st_(line_pool().take()) {}
    ~Lines() { line_pool().give(st_); }
    Lines(const Lines &) = delete;
    Lines &operator=(const Lines &) = delete;
    // Per-object flicker gain and beam jitter (pixels) for the lines added next.
    void set_fx(double gain, double jx, double jy)
    {
        gain_ = gain;
        jx_ = jx;
        jy_ = jy;
    }
    // Boss arrival tilt (L8): the playfield plane tips back about a horizontal
    // axis through (cx, cy); everything added while it is set is projected.
    void set_backdrop(bool on) { backdrop_ = on; }  // see stroke_set
    void set_tilt(double cx, double cy, double angle, double focal)
    {
        tilt_ = angle > 1e-4;
        tcx_ = cx;
        tcy_ = cy;
        ts_ = std::sin(angle);
        tc_ = std::cos(angle);
        tf_ = focal;
    }
    void tilt_point(double &x, double &y) const
    {
        const double dx = x - tcx_, dy = y - tcy_;
        const double z = -dy * ts_;  // the top recedes
        const double k = tf_ / std::max(tf_ * 0.2, tf_ + z);
        x = tcx_ + dx * k;
        y = tcy_ + dy * tc_ * k;
    }
    void add(double x0, double y0, double x1, double y1, int color, double alpha = 1.0)
    {
        const double boost = g_hit_stop ? 1.55 : 1.0;
        const int a = std::clamp(int(alpha * gain_ * boost * 12.0 + 0.5), 0, 12);
        if (a == 0) return;
        if (tilt_) {
            tilt_point(x0, y0);
            tilt_point(x1, y1);
        }
        const int key = std::clamp(color, 0, kPalCount - 1) * 16 + a;
        std::vector<Seg2> &b = st_->buckets[key];
        if (b.empty()) st_->used.push_back(key);
        b.push_back({x0 + jx_, y0 + jy_, x1 + jx_, y1 + jy_, color});
    }
    void add_rgb(double x0, double y0, double x1, double y1, Rgb c, double alpha = 1.0)
    {
        st_->custom.push_back({{x0 + jx_, y0 + jy_, x1 + jx_, y1 + jy_, 0}, c, alpha * gain_});
    }
    // Light glow: only the narrow halo (for big full-screen line work like the tunnel).
    void set_light_glow(bool on) { light_ = on; }
    void flush(cairo_t *cr, double unit, bool glow)
    {
        // Gather every stroke set first (colour, alpha, segments), then draw.
        auto &sets_ = st_->sets;
        sets_.clear();
        // Ascending key order, as the old ordered map drew them.
        std::sort(st_->used.begin(), st_->used.end());
        for (int key : st_->used) {
            const int color = key / 16;
            Rgb c = g_pal[color];
            c = {std::min(1.0, c.r + g_alert.r), std::max(0.0, c.g - g_alert.g), std::max(0.0, c.b - g_alert.b)};
            sets_.push_back({&st_->buckets[key], c, (key % 16) / 12.0});
        }
        auto &custom = st_->custom;
        if (st_->singles.size() < custom.size()) st_->singles.resize(custom.size());
        for (size_t i = 0; i < custom.size(); ++i) {
            st_->singles[i].assign(1, custom[i].seg);
            sets_.push_back({&st_->singles[i], custom[i].c, custom[i].alpha});
        }
        const bool beam = g_beam && !light_ && !backdrop_;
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
            parallel_for_worker(bands, [&](int b, int worker) {
                LineScratch &ws = g_line_scratch[worker];
                const int y0 = int(std::lround(double(H) * b / bands)), y1 = int(std::lround(double(H) * (b + 1) / bands));
                cairo_surface_t *bs = cairo_image_surface_create_for_data(data + size_t(y0) * size_t(stride), CAIRO_FORMAT_ARGB32, W, y1 - y0, stride);
                cairo_t *c = cairo_create(bs);
                cairo_translate(c, m.x0, m.y0 - y0);
                const double lo = y0 - m.y0 - pad, hi = y1 - m.y0 + pad;
                std::vector<Seg2> &mine = ws.mine;
                for (const auto &st : sets_) {
                    mine.clear();
                    for (const auto &sg : *st.segs) {
                        if (std::max(sg.y0, sg.y1) < lo || std::min(sg.y0, sg.y1) > hi) continue;
                        mine.push_back(sg);
                    }
                    if (!mine.empty()) stroke_set(c, mine, ws, st.c, st.alpha, unit, glow, light_, backdrop_);
                }
                cairo_destroy(c);
                cairo_surface_destroy(bs);
            });
            cairo_surface_mark_dirty(s);
        } else {
            for (const auto &st : sets_) stroke_set(cr, *st.segs, g_line_scratch[0], st.c, st.alpha, unit, glow, light_, backdrop_);
        }
        for (int key : st_->used) st_->buckets[key].clear();
        st_->used.clear();
        custom.clear();
        sets_.clear();
        dwell_dots(cr, unit);
    }

private:
    using Dot = LineStore::Dot;
    // XY beam dwell: where a beam stops at a corner or an end point it sits
    // a moment longer and that spot glows hotter. Drawn as a small soft
    // spot added straight into the frame (much cheaper than thousands of
    // round-capped cairo dots).
    void dwell_dots(cairo_t *cr, double unit)
    {
        auto &dots_ = st_->dots;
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
        auto &dots_ = st_->dots;
        const float da = float(0.5 * alpha);
        const float r = float(std::min(1.0, c.r * 0.8 + 0.2)) * da, g = float(std::min(1.0, c.g * 0.8 + 0.2)) * da,
                    b = float(std::min(1.0, c.b * 0.8 + 0.2)) * da;
        for (const auto &sg : segs) {
            dots_.push_back({float(sg.x0), float(sg.y0), r, g, b});
            dots_.push_back({float(sg.x1), float(sg.y1), r, g, b});
        }
    }
    LineStore *st_;
    static void path(cairo_t *cr, const std::vector<Seg2> &segs)
    {
        cairo_new_path(cr);
        for (const auto &s : segs) {
            cairo_move_to(cr, s.x0, s.y0);
            cairo_line_to(cr, s.x1, s.y1);
        }
    }
    static void stroke_set(cairo_t *cr, const std::vector<Seg2> &segs, LineScratch &ws, Rgb c, double alpha, double unit, bool glow, bool light,
                           bool backdrop = false)
    {
        path(cr, segs);
        cairo_set_operator(cr, CAIRO_OPERATOR_ADD);
        if (backdrop) {
            // Faint set dressing: one thin stroke, square ends, no halo or
            // dwell (round caps on hundreds of long faint lines cost the most).
            cairo_set_line_cap(cr, CAIRO_LINE_CAP_BUTT);
            cairo_set_line_join(cr, CAIRO_LINE_JOIN_BEVEL);
            cairo_set_source_rgba(cr, c.r, c.g, c.b, alpha);
            cairo_set_line_width(cr, unit * 1.1);
            cairo_stroke(cr);
            cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
            cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
            cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
            return;
        }
        if (glow) {
            // Halo: wide and faint. Antialiasing does not show on a blur this
            // soft, so the cheaper rasteriser is used for it.
            cairo_set_antialias(cr, CAIRO_ANTIALIAS_FAST);
            cairo_set_line_cap(cr, CAIRO_LINE_CAP_BUTT);
            cairo_set_line_join(cr, CAIRO_LINE_JOIN_BEVEL);
            if (!light && g_wide_halo) {
                cairo_set_source_rgba(cr, c.r, c.g, c.b, 0.09 * alpha);
                cairo_set_line_width(cr, unit * 7.0);
                cairo_stroke_preserve(cr);
            }
            // Without the wide halo the narrow one carries a little more, so the
            // overall glow is as bright as before.
            const double inner = light ? 0.26 : (g_wide_halo ? 0.2 : kCrtInnerHalo);
            cairo_set_source_rgba(cr, c.r, c.g, c.b, inner * alpha);
            cairo_set_line_width(cr, unit * 3.4);
            cairo_stroke_preserve(cr);
            cairo_set_antialias(cr, CAIRO_ANTIALIAS_DEFAULT);
            cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
            cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
        }
        // Beam: a bright line whose colour is pushed toward white, which
        // reads as the hot centre of a vector beam.
        const double hot = g_hit_stop ? 0.48 : 0.2;
        const double hr = std::min(1.0, c.r * (1.0 - hot) + hot), hg = std::min(1.0, c.g * (1.0 - hot) + hot),
                     hb = std::min(1.0, c.b * (1.0 - hot) + hot);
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
        std::vector<Seg2> (&cls)[3] = ws.cls;  // this worker's, reused frame to frame
        for (auto &c3 : cls) c3.clear();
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
    double gain_ = 1.0, jx_ = 0.0, jy_ = 0.0;
    bool light_ = false;
    bool backdrop_ = false;
    bool tilt_ = false;
    double tcx_ = 0, tcy_ = 0, ts_ = 0, tc_ = 1, tf_ = 1;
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
    static std::vector<Seg2> segs;  // reused: draw is single-threaded
    segs.clear();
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
    // Respawn protection blinks the ship (with motion effects on; the fuse ring shows it either way).
    if (blink && !blink_on(t, 0.2, 0.12)) return;
    wrapped(v, s.pos.x, s.pos.y, 60, [&](double x, double y) {
        model(L, v, ship_model(which), 0, 0, s.angle, kShipDrawScale, x, y, speed_alpha(length(s.vel), 0.88, 300.0));
        plume(L, v, s, x, y, t, motion);
    });
}

// Shield lattice: a turning 3D cage (icosahedron) round the ship while the
// shield is held. It flashes bright when the shield takes a hit.
// L5: a hit lights the lattice where it landed and the light runs round the
// cage to the far side in about 0.15 s. With motion effects off the light
// holds still on the side that was hit (no travelling flash).
void shield_lattice(Lines &L, const View &v, Vec2 p, double t, double energy, double flash, double hit_angle, bool motion)
{
    const double base = std::min(1.0, 0.16 + 0.16 * energy + 0.25 * flash);
    const double r = 23.0 + 2.0 * flash;
    const double elapsed = (1.0 - flash) / 3.5;  // the game eases the flash 1 -> 0 at 3.5 per second
    const double front = motion ? std::min(kPi, elapsed / 0.15 * kPi) : 0.0;
    std::vector<Seg2> segs;
    wrapped(v, p.x, p.y, 30, [&](double x, double y) {
        segs.clear();
        const double cx = v.X(x), cy = v.Y(y);
        project(lattice_model(), t * 0.9, t * 1.3, t * 0.4, r * v.scale, cx, cy, segs);
        for (const auto &sg : segs) {
            double b = 0.0;
            if (flash > 0.0) {
                const double ma = std::atan2((sg.y0 + sg.y1) * 0.5 - cy, (sg.x0 + sg.x1) * 0.5 - cx);
                double d = std::fabs(std::remainder(ma - hit_angle, 2 * kPi));
                b = flash * std::exp(-((d - front) * (d - front)) / (0.45 * 0.45));
            }
            L.add(sg.x0, sg.y0, sg.x1, sg.y1, b > 0.45 ? int(kWhite) : int(kCyan), std::min(1.0, base + 0.8 * b));
        }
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

std::string clock_text(double seconds)
{
    const int s = std::max(0, int(std::ceil(seconds)));
    char buf[16];
    std::snprintf(buf, sizeof buf, "%d:%02d", s / 60, s % 60);
    return buf;
}

double letterbox_amount(const Game &g);

// Mission computer: a faint wireframe instrument strip along the bottom.
// Sector and wave pips (the mothership pip is a hexagon), threat pips, the
// hostiles still out there and the mode's own readout. Not a radar: it
// never shows where anything is. Pips are filled or hollow so it reads in
// CRT B&W too.
// The strip's smallest text stays at least kStripMinPx tall on screen: on a
// small screen (Steam Deck, 1280x800) the whole strip scales up around its
// bottom centre.
constexpr double kStripMinPx = 14.0;
double strip_scale(const View &v) { return std::max(1.0, kStripMinPx / (11.0 * v.scale)); }

void mission_panel(Lines &L, const View &v0, const Game &g, double t, bool motion)
{
    if (g.phase() == Phase::Tunnel) return;
    View v = v0;
    {
        const double k = strip_scale(v0), ax = v0.w * 0.5, ay = v0.h - 20;
        v.scale = v0.scale * k;
        v.ox = v0.X(ax) - ax * v.scale;
        v.oy = v0.Y(ay) - ay * v.scale;
    }
    const double fade = 1.0 - std::min(1.0, letterbox_amount(g) * 1.5);
    if (fade <= 0.02) return;
    const double cx = v.w * 0.5, y = v.h - 34, hw = 330;
    auto seg = [&](double ax, double ay, double bx, double by, int c, double a) { L.add(v.X(ax), v.Y(ay), v.X(bx), v.Y(by), c, a * fade); };
    // Frame: a top rail with notched ends.
    seg(cx - hw, y - 20, cx - hw + 14, y - 26, kBlue, 0.55);
    seg(cx - hw + 14, y - 26, cx + hw - 14, y - 26, kBlue, 0.4);
    seg(cx + hw - 14, y - 26, cx + hw, y - 20, kBlue, 0.55);
    seg(cx - hw, y - 20, cx - hw, y + 14, kBlue, 0.4);
    seg(cx + hw, y - 20, cx + hw, y + 14, kBlue, 0.4);
    seg(cx - 120, y - 26, cx - 120, y + 10, kBlue, 0.25);
    seg(cx + 110, y - 26, cx + 110, y + 10, kBlue, 0.25);
    // Sector and its five waves.
    const int sec = g.sector(), in = wave_in_sector(g.wave());
    text(L, v, "SECTOR " + score_text(sec), cx - hw + 12, y - 16, 11, kCyan, 0.85 * fade);
    for (int i = 1; i <= kWavesPerSector; ++i) {
        const double px = cx - hw + 22 + (i - 1) * 34, py = y + 4;
        const bool done = i < in || (i == in && g.phase() == Phase::Rest);
        const bool cur = i == in && !done;
        const double pa = cur && motion ? 0.6 + 0.4 * (0.5 + 0.5 * std::sin(t * 5.0)) : (done ? 0.95 : 0.45);
        const int pc = i == kWavesPerSector ? kOrange : kGreen;
        if (i == kWavesPerSector) {
            for (int k = 0; k < 6; ++k) {
                const double a0 = k * kPi / 3, a1 = a0 + kPi / 3;
                seg(px + std::cos(a0) * 9, py + std::sin(a0) * 9, px + std::cos(a1) * 9, py + std::sin(a1) * 9, pc, pa);
            }
        } else {
            seg(px - 7, py, px, py - 7, pc, pa);
            seg(px, py - 7, px + 7, py, pc, pa);
            seg(px + 7, py, px, py + 7, pc, pa);
            seg(px, py + 7, px - 7, py, pc, pa);
        }
        if (done || cur) {
            seg(px - 4, py, px + 4, py, pc, pa);
            seg(px, py - 4, px, py + 4, pc, pa);
        }
    }
    // Threat pips: ten bars that rise in height.
    const double th = threat_level(g);
    const int lit = int(std::lround(th * 10.0));
    text(L, v, "THREAT", cx - 104, y - 16, 11, lit >= 8 ? kRed : kCyan, 0.85 * fade);
    for (int i = 0; i < 10; ++i) {
        const double bx = cx - 100 + i * 20, h = 6 + i * 1.3;
        const bool on = i < lit;
        const int c = i >= 7 ? kRed : (i >= 4 ? kYellow : kGreen);
        seg(bx, y + 12, bx, y + 12 - h, on ? c : kBlue, on ? 0.95 : 0.3);
        if (on) seg(bx + 5, y + 12, bx + 5, y + 12 - h, c, 0.95);
    }
    // Hostiles and the mode readout.
    const int left = g.enemies_left();
    char hb[32];
    std::snprintf(hb, sizeof hb, "HOSTILES %02d", std::min(99, left));
    text(L, v, hb, cx + 124, y - 16, 11, kWhite, 0.85 * fade);
    std::string mode_line;
    int mode_col = kCyan;
    double mode_a = 0.85;
    switch (g.mode()) {
    case GameMode::Endless: {
        const int acc = g.shots() > 0 ? int(100.0 * double(g.hits()) / double(g.shots()) + 0.5) : 0;
        mode_line = "HIT RATE " + score_text(std::min(acc, 100)) + "%";
        break;
    }
    case GameMode::ScoreAttack:
        mode_line = "TIME " + clock_text(g.attack_left());
        if (g.attack_left() < 20.0) {
            mode_col = kRed;
            mode_a = motion ? (std::fmod(t, 0.5) < 0.3 ? 1.0 : 0.5) : 1.0;
        } else {
            mode_col = kYellow;
        }
        break;
    case GameMode::Gauntlet: mode_line = "COURSE " + score_text(std::min(g.wave(), kGauntletWaves)) + "/" + score_text(kGauntletWaves); break;
    case GameMode::BossRush:
        mode_line = "MOTHERSHIP " + score_text(std::min(kBossRushBosses, g.bosses_down() + 1)) + "/" + score_text(kBossRushBosses);
        mode_col = kOrange;
        break;
    }
    text(L, v, mode_line, cx + 124, y + 2, g.mode() == GameMode::ScoreAttack ? 14 : 11, mode_col, mode_a * fade);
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
    if (g.mode() == GameMode::ScoreAttack) {
        // The clock sits by the score, big enough to read at a glance.
        const bool low = g.attack_left() < 20.0;
        const double tx = v.w * 0.5 + std::max(150.0, text_width(score_text(g.score()), 40) * 0.5 + 40);
        text(L, v, "TIME", tx, 18, 12, low ? kRed : kCyan, 0.85);
        text(L, v, clock_text(g.attack_left()), tx, 36, 24, low ? kRed : kYellow, low ? blink_a(t, 0.5, 0.3, 0.55) : 1.0);
    }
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
    // A lattice bar: each tenth of the shield is a crossed cell, so the level
    // reads by shape as well as colour (CRT B&W).
    const double cells = g.shield() * 10.0;
    const int col = g.shield() < 0.25 ? kRed : kCyan;
    for (int i = 0; i < 10; ++i) {
        const double fill = std::clamp(cells - i, 0.0, 1.0);
        if (fill <= 0.0) break;
        const double cx0 = gx + 2 + i * (gw - 4) / 10.0, cw = (gw - 4) / 10.0 * fill;
        L.add(v.X(cx0 + 1), v.Y(gy + 2), v.X(cx0 + cw - 1), v.Y(gy + gh - 2), col, 0.9);
        L.add(v.X(cx0 + 1), v.Y(gy + gh - 2), v.X(cx0 + cw - 1), v.Y(gy + 2), col, 0.9);
        L.add(v.X(cx0 + cw - 1), v.Y(gy + 2), v.X(cx0 + cw - 1), v.Y(gy + gh - 2), col, 0.6);
    }
    const std::string wave = "WAVE " + score_text(g.wave());
    text(L, v, wave, v.w - 24 - text_width(wave, 16), 20, 16, kGreen);
    const std::string sec = sector_name(g.sector());
    text(L, v, sec, v.w - 24 - text_width(sec, 11), 46, 11, kCyan, 0.7);
    if (const Enemy *c = g.core()) {
        // Mothership status: name, a segmented hull bar, and the pods still guarding it.
        const double bw = 380, bx = v.w * 0.5 - bw * 0.5, by = 114;
        const int pods = g.pods_left();
        text_center(L, v, boss_name(g.sector()), v.w * 0.5, 99, 12, kOrange, 0.9);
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
        else text_center(L, v, "CORE EXPOSED", v.w * 0.5, by + 16, 10, kRed, blink_a(t, 0.5, 0.32, 0.5));
    }
    mission_panel(L, v, g, t, motion);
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
    case Kind::Tether: return "TETHERED TWINS";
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
    case Kind::Tether: return "SHOOT ONE, THE OTHER SPINS FASTER";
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
                                             {Kind::Hex, p.hexes},    {Kind::Gyro, p.gyros},   {Kind::Prism, p.prisms},
                                             {Kind::Tether, p.twins * 2}};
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
    const bool blink = blink_on(t, 0.8, 0.55);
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
        return ease(pt / 0.35) * ease((intro_time(g.wave()) - pt) / 0.45);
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
        const double a = std::max(0.0, std::min(1.0, pt * 3.0) * std::min(1.0, (intro_time(g.wave()) - pt) * 3.0));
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
            const bool on = blink_on(t, 0.5, 0.33);
            text_center(L, v, "WARNING", cx, 372, 34, kRed, on ? a : a * 0.45);
            text_center(L, v, "MOTHERSHIP APPROACHING:  " + boss_name(g.sector()), cx, 424, 16, kOrange, a);
            text_center(L, v, "SHOOT THE PODS TO DROP ITS SHIELD", cx, 456, 12, kCyan, 0.85 * a);
            const BossTrait tr = boss_trait(g.sector());
            const BossTrait trb = boss_trait_b(g.sector());
            static const char *kHint[] = {"", "WATCH THE ARROWS: THE RING TURNS BACK", "HURT IT HALFWAY AND IT SPLITS IN TWO",
                                          "ITS MIRROR ACROSS THE EDGE FIRES TOO", "A MARKED POD WILL HUNT YOU",
                                          "IT WARPS TO THE MARKED RING"};
            // Keep the long signature lines off the arriving mothership: below it
            // when it comes in high, above it when it comes in low.
            const bool high_arrival = g.boss_arrival().y < g.world_h() * 0.5;
            const double sig_y = high_arrival ? 758.0 : 118.0;
            const double and_y = high_arrival ? 780.0 : 140.0;
            if (tr != BossTrait::Plain) {
                text_center(L, v, std::string("SIGNATURE: ") + boss_trait_name(tr) + "  -  " + kHint[int(tr)], cx, sig_y, 11, kYellow,
                            0.8 * a);
            }
            if (trb != BossTrait::Plain) {
                text_center(L, v, std::string("AND: ") + boss_trait_name(trb) + "  -  " + kHint[int(trb)], cx, and_y, 11, kOrange,
                            0.8 * a);
            }
        } else {
            preview_row(L, v, g.wave(), cx, 392, t, a);
            // Above the incoming row, clear of the ship and its centre ring.
            if (wave_plan(g.wave()).well) text_center(L, v, "GRAVITY WELL  -  SHOTS AND SHIPS CURVE", cx, 518, 12, kCyan, 0.85 * a);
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
                        blink_a(t, 0.3, 0.2, a * 0.55, a));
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
        if (blink_on(t, 0.6, 0.4)) text_center(L, v, "READY", cx, v.h * 0.5 - 70, 30, kGreen);
    } else if (g.phase() == Phase::Playing && tips && g.tip() != 0) {
        const double a = std::min(1.0, g.tip_time() * 3.0) * std::min(1.0, (kCrateTip - g.tip_time()) * 2.0);
        if (g.tip() == 2) {
            text_center(L, v, "GOLD CRATE: EXTRA SHIP", cx, v.h - 130, 18, kYellow, a);
        } else {
            text_center(L, v, "BONUS CRATE: +500 AND HALF A SHIELD", cx, v.h - 130, 16, kCyan, a);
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
        case PopupKind::Life:
            if (p.value > 0) {
                // An extra ship earned with every slot full: paid as points, and said so.
                text_center(L, v, "SHIPS FULL", p.pos.x, p.pos.y - 26, 13 * pop, kYellow, a);
                text_center(L, v, "+" + score_text(p.value), p.pos.x, p.pos.y - 6, 17 * pop, kYellow, a);
            } else {
                text_center(L, v, "1UP", p.pos.x, p.pos.y - 8, 24 * pop, kYellow, a);
            }
            break;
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
    if (urgent && !blink_on(t, 0.16, 0.08)) return;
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
        // The same fan the core will fire (the count grows with the sector).
        const int shots = core_fan_shots(g, e);
        const double spread = core_fan_spread(g, e);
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
// The game drawn between two steps, built into one kept buffer each frame.
const Game &lerp_frame(const Game &g, double alpha)
{
    static std::unique_ptr<Game> buf;
    if (!buf) buf = std::make_unique<Game>(g);
    g.interpolate_into(*buf, alpha);
    return *buf;
}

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
    if (e.detached) rz = std::atan2(e.vel.y, e.vel.x) + kPi;  // a hunting pod has cut its struts
    if (c && !e.detached) {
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

// ---- Round 3 -------------------------------------------------------------

// L1 sector horizons: faint set dressing under the playfield, one per theme.
// Short segments only (at most ~250), under a quarter of full brightness,
// never in the hostile red, and hidden with motion effects off (the caller
// skips it). The floor rungs scroll with the ship's own travel (scroll, 0..1).
// World units, drawn with the unshaken view.
void horizon(Lines &H, const View &v, int theme, double t, double scroll)
{
    const double W = v.w, Hh = v.h;
    auto seg = [&](double x0, double y0, double x1, double y1, int c, double a) { H.add(v.X(x0), v.Y(y0), v.X(x1), v.Y(y1), c, a); };
    auto arc = [&](double cx, double cy, double rx, double ry, double a0, double a1, int n, int c, double a) {
        for (int i = 0; i < n; ++i) {
            const double p = a0 + (a1 - a0) * i / n, q = a0 + (a1 - a0) * (i + 1) / n;
            seg(cx + rx * std::cos(p), cy + ry * std::sin(p), cx + rx * std::cos(q), cy + ry * std::sin(q), c, a);
        }
    };
    auto floor_grid = [&](int c, double hy) {
        const double vx = W * 0.5, by = Hh + 40;
        // Rays from the vanishing line, cut into dashes so no stroke spans the screen.
        for (int i = -6; i <= 6; ++i) {
            const double x0 = vx + i * W * 0.025, x1 = vx + i * W * 0.24;
            for (int k = 0; k < 4; ++k) {
                const double f0 = (k + 0.15) / 4.0, f1 = (k + 0.85) / 4.0;
                seg(x0 + (x1 - x0) * f0, hy + (by - hy) * f0, x0 + (x1 - x0) * f1, hy + (by - hy) * f1, c, 0.12);
            }
        }
        // Rungs come toward the player, spaced in depth, as dashed rows.
        for (int k = 0; k < 7; ++k) {
            const double z = 1.0 + k - scroll;
            const double y = hy + (by - hy) * (1.1 / z);
            if (y > by || y <= hy + 1) continue;
            const double a = 0.05 + 0.13 * (y - hy) / (Hh - hy);
            for (int d = 0; d < 12; ++d) seg(W * (d + 0.1) / 12.0, y, W * (d + 0.9) / 12.0, y, c, a);
        }
        for (int d = 0; d < 16; ++d) seg(W * (d + 0.05) / 16.0, hy, W * (d + 0.95) / 16.0, hy, c, 0.2);
    };
    switch (theme) {
    case 0:  // THE VECTOR BELT: a perspective floor and a far rock belt on its edge
        floor_grid(kBlue, Hh * 0.7);
        for (int i = 0; i < 12; ++i) {
            const double x = std::fmod(i * 251.0 + t * 6.0, W + 40) - 20, y = Hh * 0.7 - 8 - (i % 3) * 6;
            const double r = 3 + (i % 4);
            arc(x, y, r, r * 0.8, 0, 2 * kPi, 5, kBlue, 0.18);
        }
        break;
    case 1: {  // THE CYAN DRIFT: a ringed gas giant in the corner of the sky
        const double px = W * 0.2, py = Hh * 0.28, pr = 130;
        arc(px, py, pr, pr, 0, 2 * kPi, 24, kCyan, 0.22);
        for (int i = 1; i < 4; ++i) {
            const double yy = -pr + 2 * pr * i / 4.0, rr = std::sqrt(pr * pr - yy * yy);
            arc(px, py + yy, rr, 0.18 * rr, 0, kPi, 8, kCyan, 0.1);
        }
        for (int i = 0; i < 4; ++i) {
            const double k = std::cos(kPi * (i + 0.5) / 4 + t * 0.05);
            arc(px, py, pr * k, pr, -kPi * 0.5, kPi * 0.5, 8, kCyan, 0.09);
        }
        for (int ring = 0; ring < 2; ++ring) {
            const double rx = pr * (1.55 + 0.16 * ring), ry = rx * 0.22;
            const int n = 28;
            for (int i = 0; i < n; ++i) {
                const double a = 2 * kPi * i / n, b = 2 * kPi * (i + 1) / n;
                if (std::sin(a) < -0.05 && std::fabs(std::cos(a)) * rx < pr) continue;  // behind the planet
                seg(px + rx * std::cos(a), py + ry * std::sin(a) - 0.08 * rx * std::cos(a), px + rx * std::cos(b),
                    py + ry * std::sin(b) - 0.08 * rx * std::cos(b), kWhite, 0.1);
            }
        }
        break;
    }
    case 2: {  // RUST NEBULA: the floor, a low scan-cut sun and a wire dune ridge
        const double hy = Hh * 0.68;
        floor_grid(kOrange, hy);
        const double sx = W * 0.7, sr = 110;
        for (int i = 0; i < 6; ++i) {
            const double y = hy - 6 - i * sr / 6.0;
            const double hw = std::sqrt(std::max(0.0, sr * sr - (hy - 6 - y) * (hy - 6 - y)));
            seg(sx - hw, y, sx + hw, y, kYellow, 0.16 - 0.015 * i);
        }
        arc(sx, hy - 6, sr, sr, kPi, 2 * kPi, 14, kOrange, 0.22);
        double px = 0, py = hy;
        for (int i = 1; i <= 28; ++i) {
            const double x = W * i / 28.0, y = hy - (16 + 12 * std::sin(i * 0.84) + 8 * std::sin(i * 2.6 + 1));
            seg(px, py, x, y, kOrange, 0.2);
            px = x;
            py = y;
        }
        break;
    }
    case 3: {  // VIOLET DEEP: the inside of a vast geodesic rim, slowly turning
        const double cx = W * 0.5, cy = Hh * 1.9, r0 = Hh * 1.45, r1 = r0 - 46, r2 = r1 - 40;
        const double rot = t * 0.01;
        const int n = 30;
        const double a0 = -kPi * 0.5 - 0.62, a1 = -kPi * 0.5 + 0.62;
        for (int i = 0; i < n; ++i) {
            const double p = a0 + (a1 - a0) * i / n + rot, q = a0 + (a1 - a0) * (i + 1) / n + rot, m = (p + q) * 0.5;
            const double mq = q + (a1 - a0) / n * 0.5;
            seg(cx + r0 * std::cos(p), cy + r0 * std::sin(p), cx + r0 * std::cos(q), cy + r0 * std::sin(q), kBlue, 0.24);
            seg(cx + r1 * std::cos(m), cy + r1 * std::sin(m), cx + r1 * std::cos(mq), cy + r1 * std::sin(mq), kBlue, 0.14);
            // The triangles between the rim and the inner ring.
            seg(cx + r0 * std::cos(p), cy + r0 * std::sin(p), cx + r1 * std::cos(m), cy + r1 * std::sin(m), kBlue, 0.12);
            seg(cx + r1 * std::cos(m), cy + r1 * std::sin(m), cx + r0 * std::cos(q), cy + r0 * std::sin(q), kBlue, 0.12);
            if (i % 2 == 0) seg(cx + r1 * std::cos(m), cy + r1 * std::sin(m), cx + r2 * std::cos(mq), cy + r2 * std::sin(mq), kBlue, 0.07);
        }
        break;
    }
    case 4: {  // THE SCOPE: an oscilloscope graticule (crosses and axis ticks)
        const int nx = 10, ny = 8;
        const double gx = W / nx, gy = Hh / ny;
        for (int i = 1; i < nx; ++i) {
            for (int j = 1; j < ny; ++j) {
                const double x = i * gx, y = j * gy;
                seg(x - 6, y, x + 6, y, kGreen, 0.14);
                seg(x, y - 6, x, y + 6, kGreen, 0.14);
            }
        }
        for (int i = 0; i < nx * 5; ++i) {
            const double x = i * gx / 5.0;
            seg(x, Hh * 0.5 - 3, x, Hh * 0.5 + 3, kGreen, 0.18);
        }
        for (int j = 0; j < ny * 5; ++j) {
            const double y = j * gy / 5.0;
            seg(W * 0.5 - 3, y, W * 0.5 + 3, y, kGreen, 0.18);
        }
        break;
    }
    default: {  // SOLAR GATE: a vast ring gate turning against a rayed sun
        const double gx = W * 0.72, gy = Hh * 0.36;
        for (int i = 0; i < 20; ++i) {
            const double a = 2 * kPi * i / 20 + t * 0.02;
            seg(gx + std::cos(a) * 80, gy + std::sin(a) * 80, gx + std::cos(a) * 130, gy + std::sin(a) * 130, kYellow, 0.08);
        }
        for (int ring = 0; ring < 3; ++ring) {
            const double r = 190 + ring * 28, rot = (ring % 2 ? -1 : 1) * t * 0.04;
            const int n = 12;
            for (int i = 0; i < n; ++i) {
                const double a = rot + 2 * kPi * i / n, b = rot + 2 * kPi * (i + 1) / n;
                seg(gx + std::cos(a) * r, gy + std::sin(a) * r, gx + std::cos(b) * r, gy + std::sin(b) * r, ring == 1 ? kOrange : kYellow,
                    0.18 - 0.04 * ring);
                if (ring == 0) seg(gx + std::cos(a) * r, gy + std::sin(a) * r, gx + std::cos(a) * (r + 56), gy + std::sin(a) * (r + 56), kYellow, 0.1);
            }
        }
        break;
    }
    }
}

// L2 phosphor scorch: a faint dashed ring and a few spokes where something died.
void scorches(Lines &H, const View &v, const Game &g)
{
    for (const auto &sc : g.scorches()) {
        const double a = 0.22 * std::max(0.0, 1.0 - sc.age / kScorchLife);
        if (a < 0.04) continue;
        wrapped(v, sc.pos.x, sc.pos.y, sc.radius * 1.3, [&](double x, double y) {
            for (int i = 0; i < 16; i += 2) {
                const double a0 = i * kPi / 8, a1 = a0 + kPi / 8;
                H.add(v.X(x + std::cos(a0) * sc.radius), v.Y(y + std::sin(a0) * sc.radius), v.X(x + std::cos(a1) * sc.radius),
                      v.Y(y + std::sin(a1) * sc.radius), sc.color, a);
            }
            for (int i = 0; i < 6; ++i) {
                const double q = i * kPi / 3 + 0.3;
                H.add(v.X(x + std::cos(q) * sc.radius * 0.7), v.Y(y + std::sin(q) * sc.radius * 0.7), v.X(x + std::cos(q) * sc.radius * 1.25),
                      v.Y(y + std::sin(q) * sc.radius * 1.25), sc.color, a * 0.8);
            }
        });
    }
}

// L2 mothership unzip: the dead core's own edges fly apart one by one,
// spinning, with a shock ring. The white flash at the start is a flash
// effect, so it is left out with motion effects off.
void unzips(Lines &L, const View &v, const Game &g, bool motion)
{
    std::vector<Seg2> segs;
    for (const auto &u : g.unzips()) {
        const double fade = std::max(0.0, 1.0 - u.life / u.max_life);
        const double R = u.radius;
        wrapped(v, u.pos.x, u.pos.y, R * 8, [&](double x, double y) {
            segs.clear();
            const double cx = v.X(x), cy = v.Y(y);
            project(enemy_model(Kind::Core), u.rx, u.ry, u.rz, R * v.scale, cx, cy, segs);
            for (size_t e = 0; e < segs.size(); ++e) {
                const Seg2 &sg = segs[e];
                const double te = std::max(0.0, u.life - double(e) * 0.012);
                const double mx = (sg.x0 + sg.x1) * 0.5 - cx, my = (sg.y0 + sg.y1) * 0.5 - cy;
                const double ml = std::max(1e-6, std::hypot(mx, my));
                const double out = R * v.scale * (te * 4.2 + te * te * 2.5);
                const double spin = te * (2.0 + std::fmod(double(e) * 1.37, 3.0)) * ((e % 2) ? 1.0 : -1.0);
                const double shrink = 1.0 - 0.5 * std::min(1.0, te);
                const double hx = (sg.x1 - sg.x0) * 0.5, hy = (sg.y1 - sg.y0) * 0.5;
                const double rx = (hx * std::cos(spin) - hy * std::sin(spin)) * shrink, ry = (hx * std::sin(spin) + hy * std::cos(spin)) * shrink;
                const double ox = cx + mx + mx / ml * out, oy = cy + my + my / ml * out;
                L.add(ox - rx, oy - ry, ox + rx, oy + ry, sg.color, 0.95 * fade);
            }
            const double rr = R * (0.6 + u.life * 3.0);
            const int n = 24;
            for (int i = 0; i < n; ++i) {
                const double a0 = 2 * kPi * i / n, a1 = a0 + 2 * kPi / n * 0.6;
                L.add(v.X(x + std::cos(a0) * rr), v.Y(y + std::sin(a0) * rr), v.X(x + std::cos(a1) * rr), v.Y(y + std::sin(a1) * rr), kOrange,
                      0.5 * fade);
            }
            if (motion && u.life < 0.2) {
                const double k = 1.0 - u.life / 0.2, rf = R * 0.35 * k;
                for (int i = 0; i < 8; ++i) {
                    const double a = i * kPi / 4;
                    L.add(cx, cy, cx + std::cos(a) * rf * v.scale, cy + std::sin(a) * rf * v.scale, kWhite, k);
                }
            }
        });
    }
}

// L3 threat HUD: a chevron on a faint ring round the ship for every hostile
// shot that will pass close within 0.9 s (amber, red under 0.35 s), and
// brackets plus a lead diamond on the enemy the nose already points at.
void threat_hud(Lines &L, const View &v, const Game &g)
{
    const Ship &me = g.ship();
    if (!me.alive || g.phase() != Phase::Playing) return;
    const auto th = incoming_threats(g);
    const double ring = 46.0;
    wrapped(v, me.pos.x, me.pos.y, ring + 20, [&](double x, double y) {
        if (!th.empty()) dashed_ring(L, v, x, y, ring, 24, 0.0, 0.5, kCyan, 0.12);
        for (const auto &t : th) {
            const double heat = 1.0 - t.t / 0.9;
            const int c = t.t < 0.35 ? int(kRed) : int(kYellow);
            const double half = 0.2 + 0.22 * heat, a = 0.5 + 0.5 * heat;
            const int n = 4;
            for (int i = 0; i < n; ++i) {
                const double a0 = t.bearing - half + 2 * half * i / n, a1 = t.bearing - half + 2 * half * (i + 1) / n;
                L.add(v.X(x + std::cos(a0) * ring), v.Y(y + std::sin(a0) * ring), v.X(x + std::cos(a1) * ring), v.Y(y + std::sin(a1) * ring), c, a);
            }
            const double tx = x + std::cos(t.bearing) * (ring + 10), ty = y + std::sin(t.bearing) * (ring + 10);
            for (int s = -1; s <= 1; s += 2) {
                const double b = t.bearing + s * 2.5;
                L.add(v.X(tx + std::cos(b) * 12), v.Y(ty + std::sin(b) * 12), v.X(tx), v.Y(ty), c, std::min(1.0, a + 0.2));
                if (t.t < 0.35) {  // under 0.35 s: a second, inner chevron
                    const double ix = tx - std::cos(t.bearing) * 6, iy = ty - std::sin(t.bearing) * 6;
                    L.add(v.X(ix + std::cos(b) * 9), v.Y(iy + std::sin(b) * 9), v.X(ix), v.Y(iy), c, 0.8);
                }
            }
        }
    });
    if (const Enemy *e = lock_target(g)) {
        const Vec2 d = torus_delta(me.pos, e->pos, g.world_w(), g.world_h());
        const double ex = me.pos.x + d.x, ey = me.pos.y + d.y;
        const double r = e->radius + 10, k = r * 0.45;
        for (int q = 0; q < 4; ++q) {
            const double qx = (q & 1) ? 1 : -1, qy = (q & 2) ? 1 : -1;
            L.add(v.X(ex + qx * r), v.Y(ey + qy * r), v.X(ex + qx * (r - k)), v.Y(ey + qy * r), kGreen, 0.75);
            L.add(v.X(ex + qx * r), v.Y(ey + qy * r), v.X(ex + qx * r), v.Y(ey + qy * (r - k)), kGreen, 0.75);
        }
        const Vec2 lp = lead_point(g, *e);
        const double lx = lp.x, ly = lp.y, dd = 6;
        if (std::hypot(lx - ex, ly - ey) > 8) {
            L.add(v.X(lx), v.Y(ly - dd), v.X(lx + dd), v.Y(ly), kGreen, 0.6);
            L.add(v.X(lx + dd), v.Y(ly), v.X(lx), v.Y(ly + dd), kGreen, 0.6);
            L.add(v.X(lx), v.Y(ly + dd), v.X(lx - dd), v.Y(ly), kGreen, 0.6);
            L.add(v.X(lx - dd), v.Y(ly), v.X(lx), v.Y(ly - dd), kGreen, 0.6);
        }
    }
}

// A2: the mothership's signature moves, always shown before they happen.
void trait_telegraph_one(Lines &L, const View &v, const Game &g, double t, BossTrait tr, double k, int slot, Vec2 jump_to)
{
    const Enemy *c = g.core();
    if (!c) return;
    if (tr == BossTrait::Reverse && k > 0.0) {
        // Arrows round the ring point the way it is about to turn.
        const double dir = -(g.ring_spin() >= 0 ? 1.0 : -1.0);
        wrapped(v, c->pos.x, c->pos.y, kPodOrbit + 40, [&](double x, double y) {
            for (int i = 0; i < 8; ++i) {
                const double a = c->rz + 2 * kPi * (i + 0.5) / 8;
                const double r = kPodOrbit + 26;
                const Vec2 p{x + std::cos(a) * r, y + std::sin(a) * r};
                const Vec2 tang{-std::sin(a) * dir, std::cos(a) * dir};
                const Vec2 rad{std::cos(a), std::sin(a)};
                const Vec2 tip = p + tang * 12.0;
                const Vec2 b0 = p - tang * 2.0 + rad * 8.0, b1 = p - tang * 2.0 - rad * 8.0;
                L.add(v.X(b0.x), v.Y(b0.y), v.X(tip.x), v.Y(tip.y), kYellow, 0.3 + 0.7 * k);
                L.add(v.X(b1.x), v.Y(b1.y), v.X(tip.x), v.Y(tip.y), kYellow, 0.3 + 0.7 * k);
            }
        });
    } else if (tr == BossTrait::Split && k > 0.0) {
        // A crack opens across the core, and the two halves' outlines pull apart.
        const Vec2 d = torus_delta(c->pos, g.ship().pos, g.world_w(), g.world_h());
        const double len = std::max(1e-6, length(d));
        const Vec2 u{d.x / len, d.y / len}, perp{-u.y, u.x};
        wrapped(v, c->pos.x, c->pos.y, c->radius * 2, [&](double x, double y) {
            // Two jagged lips that open wider as the split nears.
            const int n = 7;
            for (int side = -1; side <= 1; side += 2) {
                const double gap = side * (2.0 + 7.0 * k);
                for (int i = 0; i < n; ++i) {
                    const double s0 = -1.0 + 2.0 * i / n, s1 = -1.0 + 2.0 * (i + 1) / n;
                    const double w0 = (i % 2 ? 1 : -1) * 7.0 + gap, w1 = ((i + 1) % 2 ? 1 : -1) * 7.0 + gap;
                    const Vec2 p0 = Vec2{x, y} + u * (s0 * c->radius * 1.3) + perp * w0, p1 = Vec2{x, y} + u * (s1 * c->radius * 1.3) + perp * w1;
                    L.add(v.X(p0.x), v.Y(p0.y), v.X(p1.x), v.Y(p1.y), kWhite, 0.7 + 0.3 * k);
                }
            }
            for (int s = -1; s <= 1; s += 2) {
                const Vec2 hc = Vec2{x, y} + perp * (s * c->radius * 0.6 * k);
                dashed_ring(L, v, hc.x, hc.y, kCoreRadius * 0.72, 12, t * 2.0 * s, 0.5, kYellow, 0.3 + 0.6 * k);
            }
        });
    } else if (tr == BossTrait::Seekers && k > 0.0 && slot >= 0) {
        for (const auto &p : g.enemies()) {
            if (!p.alive || p.kind != Kind::Pod || p.slot != slot) continue;
            wrapped(v, p.pos.x, p.pos.y, p.radius * 3, [&](double x, double y) {
                dashed_ring(L, v, x, y, p.radius * (2.6 - 1.4 * k), 8, t * 5.0, 0.5, kRed, 0.4 + 0.6 * k);
            });
            // A dashed line toward the ship: this pod is coming for you.
            const Vec2 d = torus_delta(p.pos, g.ship().pos, g.world_w(), g.world_h());
            const double len = length(d);
            if (len > 1) {
                const Vec2 u = d * (1.0 / len);
                const double reach = std::min(len - 30, 60 + 160 * k);
                for (double s = p.radius + 8; s < reach; s += 16) {
                    const Vec2 a0 = p.pos + u * s, a1 = p.pos + u * (s + 8);
                    L.add(v.X(a0.x), v.Y(a0.y), v.X(a1.x), v.Y(a1.y), kRed, 0.25 + 0.55 * k);
                }
            }
        }
    } else if (tr == BossTrait::Jump && k > 0.0) {
        const Vec2 to = jump_to;
        wrapped(v, to.x, to.y, kPodOrbit + 60, [&](double x, double y) {
            dashed_ring(L, v, x, y, kCoreRadius + (kPodOrbit + 40 - kCoreRadius) * (1.0 - k), 16, -t * 3.0, 0.5, kCyan, 0.4 + 0.6 * k);
            dashed_ring(L, v, x, y, kPodOrbit + kPodRadius, 24, t * 1.5, 0.35, kCyan, 0.25 + 0.35 * k);
            model(L, v, enemy_model(Kind::Core), 0, 0, c->rz, c->radius, x, y, 0.15 + 0.4 * k, int(kCyan));
        });
        wrapped(v, c->pos.x, c->pos.y, kPodOrbit + 60, [&](double x, double y) {
            dashed_ring(L, v, x, y, kPodOrbit + kPodRadius + 20 * k, 24, -t * 1.5, 0.35, kCyan, 0.2 + 0.4 * k);
        });
    }
}

void trait_telegraphs(Lines &L, const View &v, const Game &g, double t)
{
    const Enemy *c = g.core();
    if (!c || g.phase() == Phase::WaveIntro) return;
    trait_telegraph_one(L, v, g, t, g.trait(), g.trait_charge(), g.trait() == BossTrait::Seekers ? g.trait_slot() : -1,
                        g.trait() == BossTrait::Jump ? g.trait_target() : Vec2{});
    if (g.trait_b() != BossTrait::Plain) {
        trait_telegraph_one(L, v, g, t, g.trait_b(), g.trait_charge_b(), g.trait_b() == BossTrait::Seekers ? g.trait_slot() : -1,
                            g.trait_b() == BossTrait::Jump ? g.trait_target() : Vec2{});
    }
    // Hunting pods carry a turning red ring the whole time they are off the rim.
    for (const auto &p : g.enemies()) {
        if (!p.alive || p.kind != Kind::Pod || !p.detached) continue;
        wrapped(v, p.pos.x, p.pos.y, p.radius * 2, [&](double x, double y) {
            dashed_ring(L, v, x, y, p.radius * 1.55, 10, t * 2.5, 0.5, kRed, 0.55);
        });
    }
}

// A2 WARDEN NOX: the mirror image across the wrap. It cannot be hit or rammed;
// it only fires (signalled with the same fan sight lines as the core).
void twin_image(Lines &L, const View &v, const Game &g, double t)
{
    if (!g.twin_active()) return;
    const Enemy *c = g.core();
    const Vec2 tp = g.twin_pos();
    const Vec2 off = torus_delta(c->pos, tp, g.world_w(), g.world_h());
    wrapped(v, tp.x, tp.y, kPodOrbit + 60, [&](double x, double y) {
        model(L, v, enemy_model(Kind::Core), std::sin(c->rx) * 0.35, std::sin(c->ry) * 0.35, -c->rz, c->radius, x, y, 0.4, int(kBlue));
        dashed_ring(L, v, x, y, c->radius * 1.35, 24, -t * 0.9, 0.3, kBlue, 0.45);
        for (const auto &p : g.enemies()) {
            if (!p.alive || p.kind != Kind::Pod || p.detached) continue;
            const Vec2 d = torus_delta(c->pos, p.pos, g.world_w(), g.world_h());
            // Pods in the reflection are plain hexagons (cheap, and clearly not targets).
            const double px = x + d.x, py = y + d.y, rr = p.radius * 0.9, a0 = std::atan2(-d.y, -d.x);
            for (int q = 0; q < 6; ++q) {
                const double b0 = a0 + q * kPi / 3, b1 = b0 + kPi / 3;
                L.add(v.X(px + std::cos(b0) * rr), v.Y(py + std::sin(b0) * rr), v.X(px + std::cos(b1) * rr), v.Y(py + std::sin(b1) * rr), kBlue, 0.3);
            }
        }
        const double ch = attack_charge(*c);
        if (ch > 0.0 && g.twin_fires_next() && g.phase() == Phase::Playing) {
            const double aim = g.twin_aim();
            for (int i = 0; i < 3; ++i) {
                const double a = aim + 0.5 * (i / 2.0 - 0.5);
                const double r0 = c->radius + 8, r1 = r0 + 40 + 170 * ch;
                L.add(v.X(x + std::cos(a) * r0), v.Y(y + std::sin(a) * r0), v.X(x + std::cos(a) * r1), v.Y(y + std::sin(a) * r1), kRed,
                      0.25 + 0.6 * ch);
            }
        }
    });
    (void)off;
}

// L8: during a mothership's intro the playfield tips back and the mothership's
// shape comes in from the distance to where it will appear. The tilt is a
// camera move, so it stays flat with motion effects off (the arrival still shows).
double boss_tilt(const Game &g, bool motion)
{
    if (!motion || !g.boss_incoming()) return 0.0;
    const double pt = g.phase_time();
    auto ease = [](double x) {
        x = std::clamp(x, 0.0, 1.0);
        return x * x * (3.0 - 2.0 * x);
    };
    // 1.5 s in all (0.3 s to 1.8 s of the 2 s intro): tip back, hold, lie flat again.
    return ease((pt - 0.3) / 0.4) * (1.0 - ease((pt - 1.4) / 0.4));
}

void boss_arrival(Lines &L, const View &v, const Game &g, double t)
{
    if (!g.boss_incoming()) return;
    const double pt = g.phase_time();
    const double k = std::clamp((pt - 0.3) / (intro_time(g.wave()) - 0.3), 0.0, 1.0);
    if (k <= 0.0) return;
    const Vec2 at = g.boss_arrival();
    const double ease = 1.0 - (1.0 - k) * (1.0 - k);
    // Drop in from above so a low arrival never rises through the sector panel.
    // A low arrival starts below the signature band, which sits at the top.
    const bool low_arrival = at.y >= g.world_h() * 0.5;
    const double drop = low_arrival ? std::min(520.0, std::max(0.0, at.y - 230.0)) : 520.0;
    const double y = at.y - (1.0 - ease) * drop;
    const double s = 0.45 + 0.55 * ease;
    const int pods = boss_pods(g.sector());
    const double rz = t * 0.35;
    const double a = 0.2 + 0.6 * k;
    model(L, v, enemy_model(Kind::Core), 0, 0, rz, kCoreRadius * s, at.x, y, a);
    for (int i = 0; i < pods; ++i) {
        const double pa = rz + 2 * kPi * i / pods;
        model(L, v, enemy_model(Kind::Pod), 0, 0, pa, kPodRadius * s, at.x + std::cos(pa) * kPodOrbit * s, y + std::sin(pa) * kPodOrbit * s, a);
    }
    // Where it will be: a closing dashed ring on the arrival point.
    // A low arrival keeps the ring above the sector panel while it closes.
    double ring = kPodOrbit + 40 + 120 * (1.0 - k);
    if (low_arrival) {
        const double panel_top = g.world_h() - 78.0;
        ring = std::min(ring, std::max(kPodOrbit + 40.0, panel_top - at.y - 8.0));
    }
    dashed_ring(L, v, at.x, at.y, ring, 24, t * 1.2, 0.4, kOrange, 0.25 + 0.5 * k);
}

}  // namespace

void draw_game(cairo_t *cr, int wpx, int hpx, const Game &g, const DrawOptions &opt, bool show_hud)
{
    g_alert = {0, 0, 0};
    g_beam = opt.beam;
    g_motion = opt.motion;
    g_hit_stop = opt.hit_stop;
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
    const double tilt = boss_tilt(g, opt.motion);
    if (g.phase() != Phase::Tunnel) {
        // Under the playfield: the sector horizon (fixed to the screen) and
        // the scorch marks (fixed to the world, so they tilt with it).
        Lines H;
        H.set_backdrop(true);
        // Hidden with motion effects off (reduced motion), as the rungs move.
        if (opt.motion) horizon(H, v, sector_theme(g.sector()), opt.time, std::fmod(std::fmod(-g.ship().pos.y / (g.world_h() / 4.0), 1.0) + 1.0, 1.0));
        H.set_tilt(wpx * 0.5, hpx * 0.55, 0.5 * tilt, hpx * 1.6);
        scorches(H, vw, g);
        H.flush(cr, v.unit, false);
    }
    L.set_tilt(wpx * 0.5, hpx * 0.55, 0.5 * tilt, hpx * 1.6);
    boss_arrival(L, vw, g, opt.time);
    if (g.well_active() && g.phase() != Phase::Tunnel) {
        const Vec2 wp = g.well_pos();
        wrapped(vw, wp.x, wp.y, kWellDraw * 1.4, [&](double x, double y) {
            for (int ring = 0; ring < 3; ++ring) {
                const double rad = kWellDraw * (0.38 + 0.28 * ring);
                const int n = 18 + ring * 4;
                for (int i = 0; i < n; ++i) {
                    const double a0 = opt.time * (0.35 + 0.12 * ring) + 2 * kPi * i / n;
                    const double a1 = a0 + 2 * kPi / n * 0.55;
                    L.add(vw.X(x + std::cos(a0) * rad), vw.Y(y + std::sin(a0) * rad), vw.X(x + std::cos(a1) * rad),
                          vw.Y(y + std::sin(a1) * rad), ring == 0 ? kWhite : kCyan, 0.18 + 0.08 * ring);
                }
            }
            const double arm = 10.0;
            L.add(vw.X(x - arm), vw.Y(y), vw.X(x + arm), vw.Y(y), kWhite, 0.35);
            L.add(vw.X(x), vw.Y(y - arm), vw.X(x), vw.Y(y + arm), kWhite, 0.35);
        });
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
            // Flat shapes rock rather than turn edge-on, so they stay readable
            // (the hit shapes use the same pose: hitshape.cpp).
            double rx = e.rx, ry = e.ry;
            enemy_pose(e, &rx, &ry);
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
                text_center(L, vw, "1UP", x, y - e.radius * 1.5 - 16, 11, kYellow, blink_a(opt.time, 0.5, 0.35, 0.5));
            }
        });
    }
    for (size_t i = 0; i < g.enemies().size(); ++i) {
        const Enemy &a = g.enemies()[i];
        if (!a.alive || a.kind != Kind::Tether || a.pair == 0) continue;
        for (size_t j = i + 1; j < g.enemies().size(); ++j) {
            const Enemy &b = g.enemies()[j];
            if (!b.alive || b.kind != Kind::Tether || b.pair != a.pair) continue;
            const Vec2 d = torus_delta(a.pos, b.pos, g.world_w(), g.world_h());
            L.add(vw.X(a.pos.x), vw.Y(a.pos.y), vw.X(a.pos.x + d.x), vw.Y(a.pos.y + d.y), kCyan, 0.85);
            L.add(vw.X(a.pos.x), vw.Y(a.pos.y), vw.X(a.pos.x + d.x), vw.Y(a.pos.y + d.y), kWhite, 0.45);
        }
    }
    fx.steady(L);
    twin_image(L, vw, g, opt.time);
    trait_telegraphs(L, vw, g, opt.time);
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
    unzips(L, vw, g, opt.motion);
    const bool blink = g.invulnerable() > 0;
    fx.obj(L, 9001);
    ship(L, vw, g.ship(), ShipModel::Kestrel, opt.time, blink, opt.motion);
    fx.steady(L);
    if (g.shield_on()) {
        shield_lattice(L, vw, g.ship().pos, opt.time, g.shield(), g.shield_flash(), g.shield_hit_angle(), opt.motion);
        if (g.shield() < 0.28) {
            // Calm mode keeps the warning but holds the crackle still.
            shield_crackle(L, vw, g.ship().pos, opt.time, g.shield(), opt.motion ? 1 + opt.frame / 3 : 0);
        } else {
            shield_ring(L, vw, g.ship().pos, opt.time, g.shield());
        }
    }
    safe_ring(L, vw, g.ship(), g.invulnerable(), opt.time);
    if (opt.threat && show_hud) threat_hud(L, vw, g);
    if (g.phase() == Phase::Respawn) respawn_marker(L, vw, g, opt.time);
    popups(L, vw, g);
    L.flush(cr, v.unit, opt.glow);
    L.set_tilt(0, 0, 0, 1);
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

void menu_row(Lines &L, const View &v, const std::string &label, double cx, double y, double size, bool selected, double t, double dim = 1.0)
{
    text_center(L, v, label, cx, y, size, selected ? kYellow : kCyan, (selected ? 1.0 : 0.7) * dim);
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
    {Kind::Tether, 1, "TETHERED TWINS", "180"}, {Kind::Crate, 1, "CRATE", "500"},
};

void gallery(Lines &L, const View &v, double x, double y, double t, int spot = -1)
{
    double yy = y;
    int i = 0;
    for (const auto &it : kGallery) {
        const double dimmer = spot < 0 || spot == i ? 1.0 : 0.55;
        const double r = it.kind == Kind::Crate ? 14 : (it.kind == Kind::Tether ? 18 : 22);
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

// A view zoomed by z about a layout point (for close-ups in the story).
View zoom_view(const View &v, double z, Vec2 focus, int wpx, int hpx)
{
    View o = v;
    o.scale = v.scale * z;
    o.ox = wpx * 0.5 - focus.x * o.scale;
    o.oy = hpx * 0.5 - focus.y * o.scale;
    o.bx0 = (0 - o.ox) / o.scale;
    o.bx1 = (wpx - o.ox) / o.scale;
    o.by0 = (0 - o.oy) / o.scale;
    o.by1 = (hpx - o.oy) / o.scale;
    return o;
}

// A docking bay seen head-on: an outer and inner frame joined in depth,
// girders, clamps and marker lights.
void dock(Lines &L, const View &v, double cx, double cy, double t, double a, double clamps)
{
    auto seg = [&](double ax, double ay, double bx, double by, int c, double al) { L.add(v.X(ax), v.Y(ay), v.X(bx), v.Y(by), c, al * a); };
    const double ow = 380, oh = 210, iw = 210, ih = 115;
    const double ox[4] = {-ow, ow, ow, -ow}, oy[4] = {-oh, -oh, oh, oh}, ix[4] = {-iw, iw, iw, -iw}, iy[4] = {-ih, -ih, ih, ih};
    for (int i = 0; i < 4; ++i) {
        const int j = (i + 1) % 4;
        seg(cx + ox[i], cy + oy[i], cx + ox[j], cy + oy[j], kBlue, 0.9);
        seg(cx + ix[i], cy + iy[i], cx + ix[j], cy + iy[j], kBlue, 0.6);
        seg(cx + ox[i], cy + oy[i], cx + ix[i], cy + iy[i], kBlue, 0.5);
    }
    // Depth ribs.
    for (int k = 1; k < 4; ++k) {
        const double f = k / 4.0;
        const double w = ow + (iw - ow) * f, h = oh + (ih - oh) * f;
        seg(cx - w, cy + h, cx + w, cy + h, kBlue, 0.25);
        seg(cx - w, cy - h, cx + w, cy - h, kBlue, 0.25);
    }
    // Girders across the mouth.
    for (int k = 0; k < 6; ++k) {
        const double x0 = cx - ow + k * (2 * ow / 6), x1 = x0 + 2 * ow / 6;
        seg(x0, cy - oh - 24, x1, cy - oh, kWhite, 0.35);
        seg(x0, cy - oh, x1, cy - oh - 24, kWhite, 0.35);
    }
    seg(cx - ow, cy - oh - 24, cx + ow, cy - oh - 24, kWhite, 0.45);
    // Clamps: they swing open as `clamps` goes 0 -> 1.
    for (int sd = -1; sd <= 1; sd += 2) {
        const double bx = cx + sd * 62, open = clamps * 46;
        seg(bx + sd * open, cy - 30, bx + sd * open, cy + 30, kOrange, 0.9);
        seg(bx + sd * open, cy - 30, bx + sd * (open + 18), cy - 30, kOrange, 0.9);
        seg(bx + sd * open, cy + 30, bx + sd * (open + 18), cy + 30, kOrange, 0.9);
    }
    // Marker lights blink in turn.
    for (int k = 0; k < 8; ++k) {
        const double lx = cx - ow + 20 + k * ((2 * ow - 40) / 7.0), ly = cy + oh - 14;
        const bool on = int(t * 4.0) % 8 == k;
        seg(lx - 4, ly, lx + 4, ly, on ? kYellow : kRed, on ? 1.0 : 0.35);
        seg(lx, ly - 4, lx, ly + 4, on ? kYellow : kRed, on ? 1.0 : 0.35);
    }
}

// A wire planet: a circle with latitude ellipses and a tilted ring.
void planet(Lines &L, const View &v, double cx, double cy, double r, double t, double a)
{
    const int n = 40;
    auto ell = [&](double rx, double ry, double rot, double y0, int c, double al) {
        for (int i = 0; i < n; ++i) {
            const double a0 = 2 * kPi * i / n, a1 = 2 * kPi * (i + 1) / n;
            auto P = [&](double q) {
                const double x = std::cos(q) * rx, y = std::sin(q) * ry + y0;
                return Vec2{cx + x * std::cos(rot) - y * std::sin(rot), cy + x * std::sin(rot) + y * std::cos(rot)};
            };
            const Vec2 p0 = P(a0), p1 = P(a1);
            L.add(v.X(p0.x), v.Y(p0.y), v.X(p1.x), v.Y(p1.y), c, al * a);
        }
    };
    ell(r, r, 0, 0, kCyan, 0.8);
    for (int k = -2; k <= 2; ++k) {
        const double yy = k * r * 0.33, rr = std::sqrt(std::max(0.0, r * r - yy * yy));
        ell(rr, rr * 0.18, 0, yy, kBlue, 0.45);
    }
    const double sp = std::fmod(t * 0.3, 1.0);
    for (int k = 0; k < 3; ++k) {
        const double ph = (k / 3.0 + sp) * kPi;
        ell(r * std::abs(std::cos(ph)), r, 0, 0, kBlue, 0.35);
    }
    ell(r * 1.7, r * 0.34, -0.32, 0, kOrange, 0.6);
}

// The Kestrel at any size: a close-up through a zoomed view, with its plume.
void hero(Lines &L, const View &v, int wpx, int hpx, Vec2 at, double angle, double size, double t, bool motion, double a, bool lattice = false)
{
    const double z = size / (kShipRadius * 1.15);
    const View zv = zoom_view(v, z, at, wpx, hpx);
    Ship s;
    s.pos = at;
    s.angle = angle;
    s.vel = from_angle(angle) * 260.0;
    s.plume = 1.0;
    s.thrusting = true;
    L.set_fx(a, 0, 0);
    ship(L, zv, s, ShipModel::Kestrel, t, false, motion);
    if (lattice) shield_lattice(L, zv, at, t, 1.0, 0.0, 0.0, true);
    L.set_fx(1.0, 0, 0);
}

std::string fill_caption(const std::string &cap, const App &app)
{
    const Game *g = app.game();
    const int sec = g ? g->sector() : 1;
    auto rep = [](std::string s, const std::string &key, const std::string &val) {
        const size_t i = s.find(key);
        if (i != std::string::npos) s.replace(i, key.size(), val);
        return s;
    };
    std::string c = cap;
    if (c == "%FALL") {
        if (g && g->bosses_down() > 1) return score_text(g->bosses_down()) + " MOTHERSHIPS FALL.";
        if (g && g->bosses_down() == 1) return "THE MOTHERSHIP FALLS.";
        return "THE SWARM PRESSES ON.";
    }
    if (c == "%STATS") return std::string(mode_name(g ? g->mode() : GameMode::Endless)) + " - THE LOG";
    if (c == "%CLOSE") return g && g->won() ? "THE BELT IS QUIET.  FOR NOW." : "THE SWARM WILL BE BACK.  SO WILL YOU.";
    return rep(c, "%N", score_text(sec));
}

// The story: one staged scene per panel, a typed caption between letterbox
// bars, fades between panels. Fire skips it.
void story_screen(cairo_t *cr, int wpx, int hpx, const App &app, const DrawOptions &opt, bool ending)
{
    const View v = make_view(wpx, hpx, app.world_w(), kWorldH);
    const double T = app.screen_time();
    double lt = 0;
    const int idx = story_panel_at(ending, T, &lt);
    const StoryPanel &pn = story_panels(ending)[size_t(idx)];
    const double a = std::clamp(lt / 0.6, 0.0, 1.0) * std::clamp((pn.dur - lt) / 0.6, 0.0, 1.0);
    const double k = std::clamp(lt / pn.dur, 0.0, 1.0);
    const double cx = v.w * 0.5, cy = kWorldH * 0.47;
    const bool jump = !ending && idx == 2;
    stars(cr, v, opt.time, jump ? 1.0 : (!ending && idx == 1 ? 0.5 : 0.0));
    Lines L;
    const Game *g = app.game();
    if (!ending) {
        switch (idx) {
        case 0: {  // the dock; the clamps open and the Kestrel rises out
            dock(L, v, cx, cy, opt.time, a, std::clamp((lt - 1.2) / 1.0, 0.0, 1.0));
            const double rise = std::clamp((lt - 2.4) / 3.0, 0.0, 1.0);
            hero(L, v, wpx, hpx, {cx, cy - rise * rise * 420.0}, -kPi * 0.5, 34 + 40 * rise, opt.time, opt.motion, a);
            break;
        }
        case 1:  // a close pass, left to right
            hero(L, v, wpx, hpx, {v.w * (-0.15 + 1.3 * k), cy + 40 - 80 * k}, -0.06, 120, opt.time, opt.motion, a);
            break;
        case 2: {  // the jump
            for (int i = 0; i < 12; ++i) {
                const double z = std::fmod(i / 12.0 * 6.0 - lt * 2.6 + 60.0, 6.0) + 0.35;
                const double r = 70.0 / z * 4.0;
                const int c = (i % 3 == 0) ? kCyan : (i % 3 == 1 ? kBlue : kWhite);
                const double ra = std::min(1.0, 0.25 + 1.2 / z) * a;
                for (int j = 0; j < 10; ++j) {
                    const double a0 = 2 * kPi * j / 10 + i * 0.11, a1 = a0 + 2 * kPi / 10;
                    L.add(v.X(cx + std::cos(a0) * r), v.Y(cy + std::sin(a0) * r * 0.62), v.X(cx + std::cos(a1) * r), v.Y(cy + std::sin(a1) * r * 0.62),
                          c, ra);
                }
            }
            hero(L, v, wpx, hpx, {cx, cy + 20}, -kPi * 0.5, 44, opt.time, opt.motion, a);
            break;
        }
        case 3: {  // a Cube tumbling in out of the dark
            const double r = 6.0 * std::pow(22.0, k);
            model(L, v, enemy_model(Kind::Cube), opt.time * 0.9, opt.time * 1.3, opt.time * 0.4, r, cx + 160 * (1 - k), cy - 60 * (1 - k),
                  std::min(1.0, 0.3 + k) * a);
            hero(L, v, wpx, hpx, {cx - 260, cy + 190}, -0.9, 30, opt.time, opt.motion, a);
            break;
        }
        case 4: {  // a mothership and its pods
            const double z = 2.2;
            model(L, v, enemy_model(Kind::Core), 0, 0, opt.time * 0.3, kCoreRadius * z * 0.9, cx, cy, a);
            for (int i = 0; i < 5; ++i) {
                const double an = opt.time * 0.5 + 2 * kPi * i / 5;
                const double px = cx + std::cos(an) * kPodOrbit * z * 0.9, py = cy + std::sin(an) * kPodOrbit * z * 0.9 * 0.6;
                model(L, v, enemy_model(Kind::Pod), opt.time, 0.4, an, kPodRadius * z, px, py, a);
                L.add(v.X(cx + std::cos(an) * kCoreRadius * z * 0.9), v.Y(cy + std::sin(an) * kCoreRadius * z * 0.9 * 0.6), v.X(px), v.Y(py),
                      kOrange, 0.5 * a);
            }
            break;
        }
        default: {  // the pilot's moment: logo, the Kestrel with its shield up
            logo(L, v, 150, opt.time, true);
            hero(L, v, wpx, hpx, {cx, cy + 60}, -kPi * 0.5, 54, opt.time, opt.motion, a, true);
            break;
        }
        }
    } else {
        switch (idx) {
        case 0: {  // the fall: shock rings and wreckage, or the swarm still coming
            if (g && g->bosses_down() > 0) {
                for (int i = 0; i < 4; ++i) {
                    const double kk = std::clamp(k * 1.4 - i * 0.18, 0.0, 1.0);
                    if (kk <= 0) continue;
                    const double r = 30 + kk * 380;
                    for (int j = 0; j < 28; ++j) {
                        const double a0 = 2 * kPi * j / 28, a1 = a0 + 2 * kPi / 28 * 0.6;
                        L.add(v.X(cx + std::cos(a0) * r), v.Y(cy + std::sin(a0) * r), v.X(cx + std::cos(a1) * r), v.Y(cy + std::sin(a1) * r),
                              i % 2 ? kYellow : kOrange, (1 - kk) * a);
                    }
                }
                for (int j = 0; j < 26; ++j) {
                    const double an = j * 2.39996, d = 40 + k * (200 + 13 * (j % 7)), len = 26 + j % 5 * 6;
                    const Vec2 dir = from_angle(an), sd = from_angle(an + 1.2 + k * 3);
                    const Vec2 p0 = Vec2{cx, cy} + dir * d;
                    L.add(v.X(p0.x - sd.x * len * 0.5), v.Y(p0.y - sd.y * len * 0.5), v.X(p0.x + sd.x * len * 0.5), v.Y(p0.y + sd.y * len * 0.5),
                          j % 3 ? kOrange : kRed, (1 - k * 0.7) * a);
                }
            } else {
                for (int i = 0; i < 7; ++i)
                    model(L, v, enemy_model(i % 2 ? Kind::Cube : Kind::Frame), opt.time * (0.5 + i * 0.1), opt.time * 0.7, i, 24 + i * 4,
                          v.w * (0.2 + 0.1 * i) - 100 * k, cy + std::sin(i * 1.7) * 160, a);
            }
            break;
        }
        case 1:  // flying home past the belt's planet
            planet(L, v, v.w * 0.28, cy, 150, opt.time, a);
            hero(L, v, wpx, hpx, {v.w * (1.05 - 0.6 * k), cy - 160 + 60 * k}, kPi + 0.1, 70, opt.time, opt.motion, a);
            break;
        case 2: {  // the log
            const int waves = g ? g->waves_cleared() : 0, boss = g ? g->bosses_down() : 0;
            const long score = g ? g->score() : 0;
            const int sec = g ? g->sector() : 1;
            const std::string lines[4] = {"SECTOR REACHED   " + score_text(sec) + "  " + sector_name(sec), "WAVES CLEARED    " + score_text(waves),
                                          "MOTHERSHIPS DOWN " + score_text(boss), "SCORE            " + score_text(score)};
            for (int i = 0; i < 4; ++i) {
                const double la = std::clamp((lt - 0.4 - i * 0.6) * 3.0, 0.0, 1.0) * a;
                text(L, v, lines[i], cx - 300, 250 + i * 70, 24, i == 3 ? kYellow : kGreen, la);
            }
            brackets(L, v, cx - 340, 220, cx + 380, 500, kCyan, 0.6 * a);
            break;
        }
        default: {  // back to the dock
            const double in = std::clamp((lt - 0.5) / 3.2, 0.0, 1.0);
            dock(L, v, cx, cy, opt.time, a, 1.0 - std::clamp((lt - 3.7) / 0.8, 0.0, 1.0));
            hero(L, v, wpx, hpx, {cx, cy - 420 * (1 - in) * (1 - in)}, kPi * 0.5, 74 - 40 * in, opt.time, opt.motion, a);
            break;
        }
        }
    }
    L.flush(cr, v.unit, opt.glow);
    letterbox(cr, v, 1.0);
    // Caption: typed out under the scene, inside the bottom bar.
    const std::string cap = fill_caption(pn.caption, app);
    const size_t shown = std::min(cap.size(), size_t(std::max(0.0, lt - 0.25) * 30.0));
    text_center(L, v, cap.substr(0, shown), cx, kWorldH - 66, 22, kWhite, 0.95);
    // Panel dots and the skip hint in the top bar.
    const int np = int(story_panels(ending).size());
    for (int i = 0; i < np; ++i) {
        const double px = cx - (np - 1) * 14 + i * 28;
        L.add(v.X(px - 5), v.Y(46), v.X(px + 5), v.Y(46), i == idx ? kYellow : kBlue, i == idx ? 1.0 : 0.5);
    }
    text(L, v, app.story_from_attract() && !ending ? "PRESS FIRE" : "FIRE TO SKIP", v.w - 190, 38, 12, kCyan, 0.7);
    if (ending && g) text(L, v, mode_name(g->mode()), 40, 38, 12, kOrange, 0.8);
    L.flush(cr, v.unit, opt.glow);
}

// Theatrical initials entry: the Kestrel parked on a hangar deck under a
// slow starfield, and the three letters on a console in front of it.
void entry_screen(cairo_t *cr, int wpx, int hpx, const App &app, const DrawOptions &opt)
{
    const View v = make_view(wpx, hpx, app.world_w(), kWorldH);
    stars(cr, v, opt.time * 0.3);
    Lines L;
    const double cx = v.w * 0.5;
    const double a = std::min(1.0, app.screen_time() * 2.0);
    // Hangar deck in perspective.
    const double hy = 420, vy = 300;
    for (int i = -9; i <= 9; ++i) {
        const double bx = cx + i * 120;
        const double f = (hy - vy) / (kWorldH - vy);
        L.add(v.X(cx + (bx - cx) * f), v.Y(hy), v.X(bx), v.Y(kWorldH), kBlue, 0.3 * a);
    }
    for (int k = 0; k < 7; ++k) {
        const double y = hy + (kWorldH - hy) * (k * k) / 36.0;
        L.add(v.X(0), v.Y(y), v.X(v.w), v.Y(y), kBlue, (0.15 + 0.03 * k) * a);
    }
    // The Kestrel, parked nose up on its struts.
    {
        const double sx = cx, sy = 360, r = 92;
        model(L, v, ship_model(ShipModel::Kestrel), 0.0, 0.0, -kPi * 0.5 + 0.06 * std::sin(opt.time * 0.4), r, sx, sy, 0.95 * a);
        L.add(v.X(sx - 50), v.Y(sy + 60), v.X(sx - 70), v.Y(sy + 112), kWhite, 0.6 * a);
        L.add(v.X(sx + 50), v.Y(sy + 60), v.X(sx + 70), v.Y(sy + 112), kWhite, 0.6 * a);
        L.add(v.X(sx - 84), v.Y(sy + 112), v.X(sx - 56), v.Y(sy + 112), kWhite, 0.6 * a);
        L.add(v.X(sx + 56), v.Y(sy + 112), v.X(sx + 84), v.Y(sy + 112), kWhite, 0.6 * a);
        // A slow scan line passes over it.
        const double scan = sy - 120 + std::fmod(opt.time * 60.0, 240.0);
        L.add(v.X(sx - 110), v.Y(scan), v.X(sx + 110), v.Y(scan), kCyan, 0.25 * a);
    }
    // Header.
    const Game *g = app.game();
    const long score = g ? g->score() : 0;
    int rank = 1;
    for (const auto &e : app.scores().entries())
        if (e.score >= score) ++rank;
    text_center(L, v, "NEW HIGH SCORE", cx, 70, 40, kYellow, a);
    text_center(L, v, std::string(mode_name(app.mode())) + "   RANK " + score_text(rank) + "   " + score_text(score), cx, 132, 20, kGreen, a);
    // The console.
    const double ty = 560, by = kWorldH - 30;
    L.add(v.X(cx - 330), v.Y(ty), v.X(cx + 330), v.Y(ty), kCyan, 0.8 * a);
    L.add(v.X(cx - 330), v.Y(ty), v.X(cx - 430), v.Y(by), kCyan, 0.8 * a);
    L.add(v.X(cx + 330), v.Y(ty), v.X(cx + 430), v.Y(by), kCyan, 0.8 * a);
    L.add(v.X(cx - 430), v.Y(by), v.X(cx + 430), v.Y(by), kCyan, 0.8 * a);
    L.add(v.X(cx - 310), v.Y(ty + 16), v.X(cx + 310), v.Y(ty + 16), kBlue, 0.4 * a);
    for (int i = 0; i < 6; ++i) {
        const double lx = cx - 300 + i * 24, ly = by - 26;
        const bool on = (int(opt.time * 3.0) + i * 5) % 7 < 3;
        L.add(v.X(lx), v.Y(ly), v.X(lx + 10), v.Y(ly), on ? kGreen : kBlue, (on ? 0.9 : 0.3) * a);
        const double rx = cx + 180 + i * 22;
        L.add(v.X(rx), v.Y(ly + 6), v.X(rx), v.Y(ly + 6 - 6 - 3 * ((i * 7 + int(opt.time * 2)) % 5)), kOrange, 0.7 * a);
    }
    text_center(L, v, "PILOT, SIGN THE LOG", cx, ty + 30, 14, kCyan, 0.85 * a);
    const std::string &in = app.initials();
    const double step = 120, x0 = cx - step;
    for (int i = 0; i < 3; ++i) {
        const double lx = x0 + i * step, ly = ty + 64;
        const bool cur = i == app.entry_pos();
        const int c = cur ? kYellow : kWhite;
        // Slot box.
        L.add(v.X(lx - 44), v.Y(ly - 8), v.X(lx + 44), v.Y(ly - 8), c, (cur ? 0.9 : 0.4) * a);
        L.add(v.X(lx - 44), v.Y(ly + 110), v.X(lx + 44), v.Y(ly + 110), c, (cur ? 0.9 : 0.4) * a);
        L.add(v.X(lx - 44), v.Y(ly - 8), v.X(lx - 44), v.Y(ly + 110), c, (cur ? 0.6 : 0.25) * a);
        L.add(v.X(lx + 44), v.Y(ly - 8), v.X(lx + 44), v.Y(ly + 110), c, (cur ? 0.6 : 0.25) * a);
        text_center(L, v, std::string(1, in[size_t(i)]), lx, ly + 10, 80, c, a);
        if (cur) {
            const double blink = opt.motion ? (std::fmod(opt.time, 0.6) < 0.4 ? 1.0 : 0.4) : 1.0;
            // Up and down chevrons for the letter wheel.
            L.add(v.X(lx - 12), v.Y(ly - 18), v.X(lx), v.Y(ly - 28), kYellow, blink * a);
            L.add(v.X(lx), v.Y(ly - 28), v.X(lx + 12), v.Y(ly - 18), kYellow, blink * a);
            L.add(v.X(lx - 12), v.Y(ly + 120), v.X(lx), v.Y(ly + 130), kYellow, blink * a);
            L.add(v.X(lx), v.Y(ly + 130), v.X(lx + 12), v.Y(ly + 120), kYellow, blink * a);
        }
    }
    text_center(L, v, "UP/DOWN LETTER   LEFT/RIGHT MOVE   FIRE NEXT", cx, 500, 13, kWhite, 0.65 * a);
    L.flush(cr, v.unit, opt.glow);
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
    gallery(L, v, std::max(60.0, v.w * 0.5 - 520), 348, opt.time, int(opt.time / 1.6) % int(sizeof kGallery / sizeof kGallery[0]));
    if (app.menu_index() == 0) {
        text_center(L, v, "< " + std::string(mode_name(app.mode())) + " >", v.w * 0.5, 410 + 48 * items.size() + 6, 13, kOrange, 0.85);
        text_center(L, v, mode_blurb(app.mode()), v.w * 0.5, 410 + 48 * items.size() + 30, 11, kCyan, 0.7);
    }
    // Right column: the best score and a ship showcase.
    const double rx = std::min(v.w - 60.0, v.w * 0.5 + 520);
    const auto &top = app.scores().entries();
    text_center(L, v, "BEST", rx - 70, 390, 15, kCyan);
    text_center(L, v, mode_name(app.mode()), rx - 70, 364, 10, kOrange, 0.8);
    if (!top.empty()) {
        text_center(L, v, top.front().name, rx - 70, 418, 20, kYellow);
        text_center(L, v, score_text(top.front().score), rx - 70, 450, 20, kYellow);
    }
    model(L, v, ship_model(ShipModel::Kestrel), 0, 0, opt.time * 0.8, 32, rx - 70, 560);
    text_center(L, v, "KESTREL", rx - 70, 610, 11, kWhite, 0.7);
    text_center(L, v, std::string("STICK / ARROWS  MOVE      ") + button_label(app.pad_kind(), PadButton::South) + " / ENTER  SELECT", v.w * 0.5,
                kWorldH - 74, 12, kWhite, 0.6);
    text_center(L, v, "(C) 2026 LUNDUKE SPACE  -  ONE PLAYER", v.w * 0.5, kWorldH - 44, 11, kBlue, 0.8);
    L.flush(cr, v.unit, opt.glow);
}

void scores_screen(cairo_t *cr, int wpx, int hpx, const App &app, const DrawOptions &opt)
{
    const View v = make_view(wpx, hpx, app.world_w(), kWorldH);
    stars(cr, v, opt.time);
    Lines L;
    text_center(L, v, "HIGH SCORES", v.w * 0.5, 64, 44, kYellow);
    text_center(L, v, mode_name(app.mode()), v.w * 0.5, 116, 14, kOrange, 0.9);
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
        const double a = (fresh ? blink_a(opt.time, 0.5, 0.3, 1.0, 0.4) : 1.0) * rise * lead;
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
    text_center(L, v, "PRESS FIRE", v.w * 0.5, kWorldH - 90, 18, kCyan, blink_a(opt.time, 1.0, 0.6, 0.3));
    L.flush(cr, v.unit, opt.glow);
}

void options_screen(cairo_t *cr, int wpx, int hpx, const App &app, const DrawOptions &opt)
{
    const View v = make_view(wpx, hpx, app.world_w(), kWorldH);
    stars(cr, v, opt.time);
    Lines L;
    text_center(L, v, "OPTIONS", v.w * 0.5, 70, 44, kYellow);
    const auto &items = app.option_items();
    double y = items.size() > 8 ? 180 : 200;
    for (size_t i = 0; i < items.size(); ++i) {
        const TitleItem it = items[i];
        const bool sel = int(i) == app.option_index();
        // The volume rows grey out while SOUND is off (they only matter with it on).
        const bool volume = it == TitleItem::Music || it == TitleItem::Sfx;
        const bool muted = volume && !app.sound_on();
        menu_row(L, v, app.label(it), v.w * 0.5, y, 24, sel, opt.time, muted ? 0.45 : 1.0);
        if (volume) {
            // A ten-step level meter under the row, clear of the text at every size.
            const int lv = it == TitleItem::Music ? app.music_volume() : app.sfx_volume();
            const double bw = 240, x0 = v.w * 0.5 - bw * 0.5, by = y + 42;
            for (int k = 0; k < 10; ++k) {
                const double x = x0 + k * bw / 10.0 + 3;
                const bool on = k < lv && !muted;
                L.add(v.X(x), v.Y(by), v.X(x + bw / 10.0 - 6), v.Y(by), on ? (k >= 8 ? kOrange : kGreen) : kBlue, on ? 0.9 : (muted ? 0.2 : 0.35));
                if (on) L.add(v.X(x), v.Y(by - 3), v.X(x + bw / 10.0 - 6), v.Y(by - 3), k >= 8 ? kOrange : kGreen, 0.6);
            }
            y += 26;
        }
        y += items.size() > 8 ? 48 : 58;  // ten rows still clear the hint line
    }
    const char *hint = "";
    switch (items[size_t(app.option_index())]) {
    case TitleItem::Display: hint = "VECTOR, OR A CRT COLOR / B&W TV FILTER ON TOP"; break;
    case TitleItem::Effects: hint = "SCREEN SHAKE, FLICKER, JITTER AND CAMERA PUNCH"; break;
    case TitleItem::Beam: hint = "XY: HOT CORNERS AND DIMMER LONG SPANS   FLAT: EVEN LINES"; break;
    case TitleItem::Sound: hint = "ALL SOUND ON OR OFF"; break;
    case TitleItem::Music:
        hint = !app.sound_on() ? "CHIP MUSIC THAT FOLLOWS THE FIGHT (TURN SOUND ON FIRST)"
             : app.music_volume() == 0 ? "CHIP MUSIC THAT FOLLOWS THE FIGHT (OFF; LEFT / RIGHT TURNS IT ON)"
                                       : "CHIP MUSIC THAT FOLLOWS THE FIGHT";
        break;
    case TitleItem::Sfx: hint = app.sound_on() ? "EFFECTS, ENGINE AND SHIELD" : "EFFECTS, ENGINE AND SHIELD (TURN SOUND ON FIRST)"; break;
    case TitleItem::Threat: hint = "CHEVRONS FOR SHOTS ABOUT TO HIT, BRACKETS ON WHAT YOU AIM AT"; break;
    case TitleItem::Steering: hint = "ROTATE: TURN LEFT / RIGHT    POINT: THE SHIP FACES THE STICK"; break;
    case TitleItem::Fullscreen: hint = "FULLSCREEN OR A WINDOW (F11 ON A KEYBOARD)"; break;
    default: hint = app.options_from_pause() ? "BACK TO THE PAUSED GAME" : "BACK TO THE TITLE"; break;
    }
    text_center(L, v, hint, v.w * 0.5, kWorldH - 110, 13, kCyan, 0.8);
    text_center(L, v, std::string("UP / DOWN  CHOOSE      LEFT / RIGHT  CHANGE      ") + button_label(app.pad_kind(), PadButton::East) + " / ESC  BACK",
                v.w * 0.5, kWorldH - 70, 12, kWhite, 0.6);
    L.flush(cr, v.unit, opt.glow);
}

void controls_screen(cairo_t *cr, int wpx, int hpx, const App &app, const DrawOptions &opt)
{
    const View v = make_view(wpx, hpx, app.world_w(), kWorldH);
    stars(cr, v, opt.time);
    Lines L;
    text_center(L, v, "CONTROLS", v.w * 0.5, 70, 44, kYellow);
    // The gamepad column names the buttons of the pad in use (the last one pressed).
    const auto rows = control_rows(app.pad_kind(), app.steer_point());
    const double cx = v.w * 0.5;
    text(L, v, "KEYBOARD", cx - 290, 170, 15, kCyan);
    text(L, v, std::string(pad_kind_name(app.pad_kind())) + (app.pad_kind() == PadKind::SteamDeck || app.pad_kind() == PadKind::Generic ? "" : " PAD"), cx, 170, 15, kCyan);
    double y = 220;
    for (const auto &r : rows) {
        text(L, v, r.what, cx - 545, y, 18, kGreen);
        text(L, v, r.keys, cx - 290, y, 16, kWhite);
        text(L, v, r.pad, cx, y, 16, kWhite);
        y += 56;
    }
    text_center(L, v, app.steer_point() ? "STEERING: POINT  -  THE SHIP TURNS TO FACE THE STICK" : "STEERING: ROTATE  -  CHANGE IT IN OPTIONS",
                cx, kWorldH - 132, 13, kYellow, 0.75);
    text_center(L, v, "PRESS FIRE", cx, kWorldH - 90, 18, kCyan, blink_a(opt.time, 1.0, 0.6, 0.3));
    L.flush(cr, v.unit, opt.glow);
}

void overlay_text(cairo_t *cr, int wpx, int hpx, const App &app, const DrawOptions &opt)
{
    const View v = make_view(wpx, hpx, app.world_w(), kWorldH);
    Lines L;
    const Game *g = app.game();
    switch (app.screen()) {
    case Screen::Play:
        if (app.resume_hold() > 0.0) {
            // Back from pause: the field holds still a moment under a READY.
            text_center(L, v, "READY", v.w * 0.5, 330, 48, kYellow, blink_a(opt.time, 0.3, 0.18, 0.5));
        }
        break;
    case Screen::Pause: {
        // A dark framed panel keeps the playfield (and the parked ship) out of the menu text.
        const double px0 = v.w * 0.5 - 270, px1 = v.w * 0.5 + 270, py0 = 222, py1 = 400 + (kPauseItems - 1) * 52 + 46;
        cairo_save(cr);
        cairo_set_source_rgba(cr, 0, 0, 0, 0.88);
        cairo_rectangle(cr, v.X(px0), v.Y(py0), (px1 - px0) * v.scale, (py1 - py0) * v.scale);
        cairo_fill(cr);
        cairo_restore(cr);
        const double k = 18;
        auto seg = [&](double ax, double ay, double bx, double by, double al) { L.add(v.X(ax), v.Y(ay), v.X(bx), v.Y(by), kBlue, al); };
        seg(px0 + k, py0, px1 - k, py0, 0.55); seg(px0 + k, py1, px1 - k, py1, 0.55);
        seg(px0, py0 + k, px0, py1 - k, 0.55); seg(px1, py0 + k, px1, py1 - k, 0.55);
        seg(px0, py0 + k, px0 + k, py0, 0.55); seg(px1 - k, py0, px1, py0 + k, 0.55);
        seg(px0, py1 - k, px0 + k, py1, 0.55); seg(px1 - k, py1, px1, py1 - k, 0.55);
        text_center(L, v, "PAUSED", v.w * 0.5, 280, 56, kYellow);
        const char *items[kPauseItems] = {"RESUME", "RESTART", "OPTIONS", "QUIT TO TITLE"};
        for (int i = 0; i < kPauseItems; ++i) menu_row(L, v, items[i], v.w * 0.5, 400 + i * 52, 24, i == app.pause_index(), opt.time);
        break;
    }
    case Screen::GameOver: {
        const double a = std::min(1.0, app.screen_time() * 2.0);
        const char *head = g && g->won() ? "COURSE CLEAR" : (g && g->time_up() ? "TIME UP" : "GAME OVER");
        const double cx = v.w * 0.5;
        const double x0 = cx - 310, x1 = cx + 310, y0 = 168, y1 = 668;
        cairo_save(cr);
        cairo_set_source_rgba(cr, 0, 0, 0, 0.96 * a);
        cairo_rectangle(cr, v.X(x0), v.Y(y0), (x1 - x0) * v.scale, (y1 - y0) * v.scale);
        cairo_fill(cr);
        cairo_restore(cr);
        brackets(L, v, x0, y0, x1, y1, kCyan, 0.7 * a);
        text_center(L, v, head, cx, 214, 48, g && g->won() ? kGreen : kRed, a);
        if (g) {
            text_center(L, v, "FINAL SCORE " + score_text(g->score()), cx, 268, 22, kYellow, a);
            const int acc = accuracy_percent(g->shots(), g->hits());
            const int sec = std::max(0, int(g->play_time() + 0.5));
            char clock[16];
            std::snprintf(clock, sizeof clock, "%d:%02d", sec / 60, sec % 60);
            const char *medal = acc >= 75 ? "ACE" : acc >= 60 ? "SHARPSHOOTER" : acc >= 45 ? "MARKSMAN" : "NONE";
            const std::string rows[] = {
                "ACCURACY     " + score_text(acc) + "%",
                "GRAZES       " + score_text(g->graze_count()),
                "BEST CHAIN   X" + score_text(g->best_chain()),
                "SECTOR       " + score_text(g->sector()) + "  " + sector_name(g->sector()),
                "TIME         " + std::string(clock),
                "WAVE         " + score_text(g->wave()) + "   CLEARED " + score_text(g->waves_cleared()),
                "MOTHERSHIPS  " + score_text(g->bosses_down()),
                std::string("HIT MEDAL    ") + medal,
            };
            for (int i = 0; i < 8; ++i) {
                text_center(L, v, rows[i], cx, 318 + i * 36, 16, i == 7 ? kOrange : kCyan, a);
            }
            text_center(L, v, "FIRE TO CONTINUE", cx, 632, 12, kWhite, blink_a(opt.time, 0.8, 0.5, 0.4, a));
        }
        break;
    }
    default:
        break;
    }
    if (app.screen() == Screen::Play && app.extra_life_flash() > 0 && blink_on(opt.time, 0.3, 0.2)) {
        text_center(L, v, "EXTRA SHIP", v.w * 0.5, g && g->boss_active() ? 160 : 110, 20, kGreen);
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
    text_center(L, v, "PRESS ANY BUTTON TO PLAY", v.w * 0.5, kWorldH - 52, 18, kYellow, blink_a(opt.time, 1.0, 0.62, 0.25));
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
#if defined(__SSE2__)
            // Same arithmetic as the scalar loop, 16 bytes at a time (lit
            // backdrops such as the sector horizons make most blocks busy).
            const __m128i kv = _mm_set1_epi16(short(kk)), zero = _mm_setzero_si128();
            for (int j = 0; j < 64; j += 16) {
                const __m128i pv16 = _mm_loadu_si128(reinterpret_cast<const __m128i *>(p + i + size_t(j)));
                const __m128i dv16 = _mm_loadu_si128(reinterpret_cast<const __m128i *>(d + i + size_t(j)));
                const __m128i lo = _mm_srli_epi16(_mm_mullo_epi16(_mm_unpacklo_epi8(pv16, zero), kv), 8);
                const __m128i hi = _mm_srli_epi16(_mm_mullo_epi16(_mm_unpackhi_epi8(pv16, zero), kv), 8);
                const __m128i m = _mm_max_epu8(dv16, _mm_packus_epi16(lo, hi));
                _mm_storeu_si128(reinterpret_cast<__m128i *>(d + i + size_t(j)), m);
                _mm_storeu_si128(reinterpret_cast<__m128i *>(p + i + size_t(j)), m);
            }
#else
            for (int j = 0; j < 64; ++j) {
                const std::uint16_t decayed = std::uint16_t((std::uint16_t(p[i + size_t(j)]) * kk) >> 8);
                const std::uint16_t c = d[i + size_t(j)];
                const std::uint8_t m = std::uint8_t(c > decayed ? c : decayed);
                d[i + size_t(j)] = m;
                p[i + size_t(j)] = m;
            }
#endif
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
    opt.threat = app.threat_hud();
    g_beam = opt.beam;
    g_motion = opt.motion;
    g_hit_stop = opt.hit_stop;
    static const bool crt_halo = std::getenv("LUNDUKE_SPACE_CRT_HALO") != nullptr;  // for A/B checks
    g_wide_halo = app.display() == DisplayMode::Vector || crt_halo;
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
    case Screen::Story: story_screen(cr, wpx, hpx, app, opt, false); break;
    case Screen::Ending: story_screen(cr, wpx, hpx, app, opt, true); break;
    case Screen::Demo:
        if (app.demo()) {
            if (opt.lerp < 1.0 && app.game_advanced()) draw_game(cr, wpx, hpx, lerp_frame(*app.demo(), opt.lerp), opt, true);
            else draw_game(cr, wpx, hpx, *app.demo(), opt, true);
            demo_captions(cr, wpx, hpx, *app.demo(), opt);
        }
        break;
    case Screen::Play:
    case Screen::Pause:
    case Screen::GameOver:
    case Screen::Entry:
        if (app.screen() == Screen::Entry) {
            entry_screen(cr, wpx, hpx, app, opt);
            break;
        }
        if (app.game()) {
            DrawOptions gopt = opt;
            const Game *shown = app.view_game() ? app.view_game() : app.game();
            if (app.hit_stop()) {
                gopt.hit_stop = true;
                gopt.lerp = 1.0;
                draw_game(cr, wpx, hpx, *shown, gopt, true);
            } else if (opt.lerp < 1.0 && app.game_advanced()) {
                draw_game(cr, wpx, hpx, lerp_frame(*app.game(), opt.lerp), gopt, true);
            } else {
                draw_game(cr, wpx, hpx, *app.game(), gopt, true);
            }
        }
        if (app.screen() == Screen::Pause) dim(cr, wpx, hpx, 0.62);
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

// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Bryan Lunduke
// See COPYING.
//
// Software port of Lunduke Video's CRT Color TV and CRT B&W TV shaders
// (public repo, master d8b64c6: data/shaders/crt-color.glsl, crt-bw.glsl).
// Parameters (barrel curvature, scanlines, RGB triad mask, bloom, vignette,
// rounded bezel, flicker, B&W grey weights, warm phosphor tint, grain) are
// mirrored here. The game has no GPU shader path, so the same math runs as
// a CPU post-process over the cairo ARGB32 surface: first a barrel warp,
// then the blur / bloom / mask on the regular grid — equivalent to the
// shader's per-tap barrel lookups (lv_at). No image files are used.
//
// The inner loops are written for a 60 fps software path at 1080p and
// 1280x800: a 16.16 warp map, axis-aligned taps (no 4-sample bilinear on
// integer or single-axis offsets), a bounds-check-free interior, and a
// few worker threads over row bands.

#include "crt.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <thread>
#include <vector>

namespace space {

namespace {

constexpr float kCurvature = 0.12f;
constexpr float kPixelScale = 1.0f;
constexpr float kScanColor = 0.58f;
constexpr float kScanBw = 0.72f;

float fractf(float x) { return x - std::floor(x); }

float clampf(float x, float lo, float hi) { return std::min(hi, std::max(lo, x)); }

float smoothstepf(float e0, float e1, float x)
{
    const float t = clampf((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

float lv_hash(float n) { return fractf(std::sin(n) * 43758.5453123f); }

// Integer stand-in for Lunduke Video's lv_hash2 grain. Same 0.05 amplitude,
// a new pattern each frame, without std::sin at every pixel (too heavy at 1080p).
float fast_grain(int x, int y, int frame)
{
    std::uint32_t n = std::uint32_t(x) * 1597334677u ^ std::uint32_t(y) * 3812015801u ^ std::uint32_t(frame) * 747796405u;
    n ^= n >> 16;
    n *= 0x7feb352du;
    n ^= n >> 15;
    return float(n & 0x00ffffffu) * (1.0f / 16777216.0f);
}

void barrel(float u, float v, float *ou, float *ov)
{
    const float ccx = 0.5f - u;
    const float ccy = 0.5f - v;
    const float d = (ccx * ccx + ccy * ccy) * kCurvature;
    *ou = u - ccx * (1.0f + d) * d;
    *ov = v - ccy * (1.0f + d) * d;
}

float bezel(float u, float v, float width, float height, float radius_frac)
{
    const float radius = radius_frac * std::min(width, height);
    const float px = (u - 0.5f) * width;
    const float py = (v - 0.5f) * height;
    const float qx = std::fabs(px) - (0.5f * width - radius);
    const float qy = std::fabs(py) - (0.5f * height - radius);
    const float outside = std::hypot(std::max(qx, 0.0f), std::max(qy, 0.0f));
    const float inside = std::min(std::max(qx, qy), 0.0f);
    const float sd = outside + inside - radius;
    return 1.0f - smoothstepf(-0.75f, 1.25f, sd);
}

std::uint32_t pack_rgb(float r, float g, float b)
{
    auto byte = [](float x) -> std::uint32_t {
        const int v = int(x + 0.5f);
        return std::uint32_t(v < 0 ? 0 : (v > 255 ? 255 : v));
    };
    return 0xFF000000u | (byte(r) << 16) | (byte(g) << 8) | byte(b);
}

void apply_scan(float *r, float *g, float *b, float mask, float k_scan)
{
    const float t = std::max(std::max(*r, *g), *b);
    const float hi = ((1.0f + 0.30f) - (0.2f * t)) * t;
    const float lo = ((1.0f - 0.30f) + (0.1f * t)) * t;
    const float scan = lo + (hi - lo) * mask;
    if (t > 1e-5f) {
        const float m = 1.0f + (scan / t - 1.0f) * k_scan;
        *r *= m;
        *g *= m;
        *b *= m;
    }
}

// --- Size-dependent tables (warp map, scanlines, mask, bezel) ---

struct CrtCache {
    int w = 0, h = 0;
    std::vector<std::int32_t> mx, my;  // 16.16 source coords; INT32_MIN = outside the tube
    std::vector<float> scan;
    std::vector<float> triad_r, triad_g, triad_b;
    std::vector<float> row_dim;
    std::vector<float> bezel_color, bezel_bw;
    std::vector<std::uint32_t> warped;
    std::vector<std::uint32_t> empty_color;  // black frame after color CRT (no flicker term)
    std::vector<float> bw_scale;             // grain * flick is multiplied by this (vm * cov)
    std::vector<float> bw_base;              // lift * cov on a black B&W frame
    std::vector<std::uint8_t> live;          // per 16x16 output tile, rebuilt each frame
    int tiles_x = 0, tiles_y = 0;
};

CrtCache g_cache;

void rebuild_cache(int w, int h)
{
    CrtCache &c = g_cache;
    c.w = w;
    c.h = h;
    const size_t n = size_t(w) * size_t(h);
    c.mx.resize(n);
    c.my.resize(n);
    c.bezel_color.resize(n);
    c.bezel_bw.resize(n);
    c.warped.resize(n);
    c.scan.resize(size_t(h));
    c.row_dim.resize(size_t(h));
    c.triad_r.resize(size_t(w));
    c.triad_g.resize(size_t(w));
    c.triad_b.resize(size_t(w));

    const float fw = float(w), fh = float(h);
    const float s = kPixelScale;
    const float period = 3.0f * s;
    for (int y = 0; y < h; ++y) {
        const float y_px = float(y) + 0.5f;
        const float sc = fractf(y_px / period) * 2.0f - 1.0f;
        c.scan[size_t(y)] = 1.0f - std::fabs(sc);
        const float my = std::fmod(std::floor(y_px / s), 3.0f);
        c.row_dim[size_t(y)] = (my > 1.5f) ? 0.78f : 1.0f;
    }
    for (int x = 0; x < w; ++x) {
        const float mx = std::fmod(std::floor((float(x) + 0.5f) / s), 3.0f);
        float tr = 0.84f, tg = 0.84f, tb = 0.84f;
        if (mx < 0.5f)
            tr = 1.20f;
        else if (mx < 1.5f)
            tg = 1.20f;
        else
            tb = 1.20f;
        c.triad_r[size_t(x)] = tr;
        c.triad_g[size_t(x)] = tg;
        c.triad_b[size_t(x)] = tb;
    }
    for (int y = 0; y < h; ++y) {
        const float v = (float(y) + 0.5f) / fh;
        for (int x = 0; x < w; ++x) {
            const size_t i = size_t(y) * size_t(w) + size_t(x);
            const float u = (float(x) + 0.5f) / fw;
            float bu, bv;
            barrel(u, v, &bu, &bv);
            if (bu < 0.0f || bu > 1.0f || bv < 0.0f || bv > 1.0f) {
                c.mx[i] = INT32_MIN;
                c.my[i] = INT32_MIN;
            } else {
                const float sx = bu * fw - 0.5f;
                const float sy = bv * fh - 0.5f;
                c.mx[i] = std::int32_t(std::lrintf(sx * 65536.0f));
                c.my[i] = std::int32_t(std::lrintf(sy * 65536.0f));
            }
            c.bezel_color[i] = bezel(u, v, fw, fh, 0.048f);
            c.bezel_bw[i] = bezel(u, v, fw, fh, 0.055f);
        }
    }
    c.empty_color.resize(n);
    c.bw_scale.resize(n);
    c.bw_base.resize(n);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t i = size_t(y) * size_t(w) + size_t(x);
            const float u = (float(x) + 0.5f) / fw;
            const float v = (float(y) + 0.5f) / fh;
            {
                const float dx = (u - 0.5f) * 1.06f;
                const float dy = (v - 0.5f) * 1.15f;
                const float dist = std::sqrt(dx * dx + dy * dy);
                const float lift = 0.025f * (1.0f - dist) * (1.0f - dist);
                const float cov = c.bezel_color[i];
                const float e = clampf(lift * cov, 0.0f, 1.0f) * 255.0f;
                c.empty_color[i] = pack_rgb(e, e, e);
            }
            {
                const float dx = (u - 0.5f) * 1.08f;
                const float dy = (v - 0.5f) * 1.18f;
                const float dist = std::sqrt(dx * dx + dy * dy);
                const float vig = 1.0f - smoothstepf(0.28f, 1.02f, dist);
                const float vm = 0.58f + 0.42f * vig;
                const float lift = 0.04f * (1.0f - dist) * (1.0f - dist);
                const float cov = c.bezel_bw[i];
                c.bw_scale[i] = vm * cov;
                c.bw_base[i] = lift * cov;
            }
        }
    }
    constexpr int kTile = 16;
    c.tiles_x = (w + kTile - 1) / kTile;
    c.tiles_y = (h + kTile - 1) / kTile;
    c.live.assign(size_t(c.tiles_x) * size_t(c.tiles_y), 0);
}

void ensure_cache(int w, int h)
{
    if (g_cache.w != w || g_cache.h != h) rebuild_cache(w, h);
}

template <typename Fn>
void parallel_rows(int h, Fn &&fn)
{
    unsigned n = std::thread::hardware_concurrency();
    if (n == 0) n = 2;
    if (n > 8) n = 8;
    if (h < 64) n = 1;
    if (n <= 1) {
        fn(0, h);
        return;
    }
    const int band = (h + int(n) - 1) / int(n);
    std::vector<std::thread> threads;
    threads.reserve(n - 1);
    for (unsigned i = 1; i < n; ++i) {
        const int y0 = int(i) * band;
        const int y1 = std::min(h, y0 + band);
        if (y0 >= y1) break;
        threads.emplace_back([&, y0, y1]() { fn(y0, y1); });
    }
    fn(0, std::min(h, band));
    for (auto &t : threads) t.join();
}

// 16.16 bilinear into 0-255 units. Out-of-bounds texels are black.
inline void bilinear_pack(std::uint32_t p00, std::uint32_t p10, std::uint32_t p01, std::uint32_t p11, unsigned fx,
                          unsigned fy, float *r, float *g, float *b)
{
    const unsigned ifx = 65536u - fx, ify = 65536u - fy;
    auto ch = [](std::uint32_t p, int shift) -> unsigned { return (p >> shift) & 255u; };
    auto lerp = [&](int shift) -> float {
        const unsigned a = ch(p00, shift) * ifx + ch(p10, shift) * fx;
        const unsigned c = ch(p01, shift) * ifx + ch(p11, shift) * fx;
        return float((std::uint64_t(a) * ify + std::uint64_t(c) * fy) >> 32);
    };
    *r = lerp(16);
    *g = lerp(8);
    *b = lerp(0);
}

void bilinear_fixed(const std::uint32_t *src, int w, int h, int stride_px, std::int32_t sx, std::int32_t sy, float *r,
                    float *g, float *b)
{
    const int x0 = sx >> 16;
    const int y0 = sy >> 16;
    const unsigned fx = unsigned(sx) & 0xffffu;
    const unsigned fy = unsigned(sy) & 0xffffu;
    if (unsigned(x0) < unsigned(w - 1) && unsigned(y0) < unsigned(h - 1)) {
        const std::uint32_t *row0 = src + y0 * stride_px + x0;
        const std::uint32_t *row1 = src + (y0 + 1) * stride_px + x0;
        bilinear_pack(row0[0], row0[1], row1[0], row1[1], fx, fy, r, g, b);
        return;
    }
    auto pix = [&](int x, int y) -> std::uint32_t {
        if (unsigned(x) >= unsigned(w) || unsigned(y) >= unsigned(h)) return 0;
        return src[y * stride_px + x];
    };
    bilinear_pack(pix(x0, y0), pix(x0 + 1, y0), pix(x0, y0 + 1), pix(x0 + 1, y0 + 1), fx, fy, r, g, b);
}

void warp_rows(const std::uint8_t *src, int src_stride, int y0, int y1)
{
    const int w = g_cache.w, h = g_cache.h;
    const int src_px = src_stride / 4;
    const std::uint32_t *in = reinterpret_cast<const std::uint32_t *>(src);
    constexpr int kTile = 16;
    const int tw = g_cache.tiles_x;
    const std::uint8_t *live = g_cache.live.data();
    for (int y = y0; y < y1; ++y) {
        const size_t row = size_t(y) * size_t(w);
        std::uint32_t *out = g_cache.warped.data() + row;
        const std::int32_t *mx = g_cache.mx.data() + row;
        const std::int32_t *my = g_cache.my.data() + row;
        const int ty = y / kTile;
        const std::uint8_t *live_row = live + size_t(ty) * size_t(tw);
        for (int tx = 0; tx < tw; ++tx) {
            if (!live_row[tx]) continue;
            const int x0 = tx * kTile;
            const int x1 = std::min(w, x0 + kTile);
            for (int x = x0; x < x1; ++x) {
                if (mx[x] == INT32_MIN) {
                    out[x] = 0xFF000000u;
                    continue;
                }
                float r, g, b;
                bilinear_fixed(in, w, h, src_px, mx[x], my[x], &r, &g, &b);
                out[x] = pack_rgb(r, g, b);
            }
        }
    }
}

// Axis-aligned 2-tap lerp in 0-255 units. `x`/`y` may be fractional.
void lerp_x(const std::uint32_t *img, int w, int y, float xf, float *r, float *g, float *b)
{
    const int x0 = int(std::floor(xf));
    const float f = xf - float(x0);
    auto at = [&](int x) -> std::uint32_t {
        if (unsigned(x) >= unsigned(w) || y < 0) return 0;
        return img[y * w + x];
    };
    const std::uint32_t a = at(x0), c = at(x0 + 1);
    const float ia = 1.0f - f;
    *r = float((a >> 16) & 255) * ia + float((c >> 16) & 255) * f;
    *g = float((a >> 8) & 255) * ia + float((c >> 8) & 255) * f;
    *b = float(a & 255) * ia + float(c & 255) * f;
}

void lerp_y(const std::uint32_t *img, int w, int h, int x, float yf, float *r, float *g, float *b)
{
    const int y0 = int(std::floor(yf));
    const float f = yf - float(y0);
    auto at = [&](int y) -> std::uint32_t {
        if (unsigned(y) >= unsigned(h) || unsigned(x) >= unsigned(w)) return 0;
        return img[y * w + x];
    };
    const std::uint32_t a = at(y0), c = at(y0 + 1);
    const float ia = 1.0f - f;
    *r = float((a >> 16) & 255) * ia + float((c >> 16) & 255) * f;
    *g = float((a >> 8) & 255) * ia + float((c >> 8) & 255) * f;
    *b = float(a & 255) * ia + float(c & 255) * f;
}

void fetch(const std::uint32_t *img, int w, int h, int x, int y, float *r, float *g, float *b)
{
    if (unsigned(x) >= unsigned(w) || unsigned(y) >= unsigned(h)) {
        *r = *g = *b = 0;
        return;
    }
    const std::uint32_t p = img[y * w + x];
    *r = float((p >> 16) & 255);
    *g = float((p >> 8) & 255);
    *b = float(p & 255);
}

void bilinear_px(const std::uint32_t *img, int w, int h, float xf, float yf, float *r, float *g, float *b)
{
    const int x0 = int(std::floor(xf));
    const int y0 = int(std::floor(yf));
    const float fx = xf - float(x0);
    const float fy = yf - float(y0);
    const float ifx = 1.0f - fx, ify = 1.0f - fy;
    float r00, g00, b00, r10, g10, b10, r01, g01, b01, r11, g11, b11;
    fetch(img, w, h, x0, y0, &r00, &g00, &b00);
    fetch(img, w, h, x0 + 1, y0, &r10, &g10, &b10);
    fetch(img, w, h, x0, y0 + 1, &r01, &g01, &b01);
    fetch(img, w, h, x0 + 1, y0 + 1, &r11, &g11, &b11);
    *r = (r00 * ifx + r10 * fx) * ify + (r01 * ifx + r11 * fx) * fy;
    *g = (g00 * ifx + g10 * fx) * ify + (g01 * ifx + g11 * fx) * fy;
    *b = (b00 * ifx + b10 * fx) * ify + (b01 * ifx + b11 * fx) * fy;
}

// Unchecked interior samples. Caller guarantees the integer taps sit inside the buffer.
inline void fetch_i(const std::uint32_t *img, int w, int x, int y, float *r, float *g, float *b)
{
    const std::uint32_t p = img[y * w + x];
    *r = float((p >> 16) & 255);
    *g = float((p >> 8) & 255);
    *b = float(p & 255);
}

inline void lerp_x_i(const std::uint32_t *img, int w, int y, int x0, float f, float *r, float *g, float *b)
{
    const std::uint32_t a = img[y * w + x0];
    const std::uint32_t c = img[y * w + x0 + 1];
    const float ia = 1.0f - f;
    *r = float((a >> 16) & 255) * ia + float((c >> 16) & 255) * f;
    *g = float((a >> 8) & 255) * ia + float((c >> 8) & 255) * f;
    *b = float(a & 255) * ia + float(c & 255) * f;
}

inline void lerp_y_i(const std::uint32_t *img, int w, int x, int y0, float f, float *r, float *g, float *b)
{
    const std::uint32_t a = img[y0 * w + x];
    const std::uint32_t c = img[(y0 + 1) * w + x];
    const float ia = 1.0f - f;
    *r = float((a >> 16) & 255) * ia + float((c >> 16) & 255) * f;
    *g = float((a >> 8) & 255) * ia + float((c >> 8) & 255) * f;
    *b = float(a & 255) * ia + float(c & 255) * f;
}

void finish_color(float r, float g, float b, int x, int y, int w, float flick, std::uint32_t *out)
{
    const float scan_mask = g_cache.scan[size_t(y)];
    apply_scan(&r, &g, &b, scan_mask, kScanColor);
    const float triad = 1.12f * g_cache.row_dim[size_t(y)];
    r *= g_cache.triad_r[size_t(x)] * triad;
    g *= g_cache.triad_g[size_t(x)] * triad;
    b *= g_cache.triad_b[size_t(x)] * triad;
    r *= flick;
    g *= flick;
    b *= flick;
    const float u = (float(x) + 0.5f) / float(w);
    const float v = (float(y) + 0.5f) / float(g_cache.h);
    const float dx = (u - 0.5f) * 1.06f;
    const float dy = (v - 0.5f) * 1.15f;
    const float dist = std::sqrt(dx * dx + dy * dy);
    const float vig = 1.0f - smoothstepf(0.32f, 1.05f, dist);
    const float vm = 0.68f + 0.32f * vig;
    const float lift = 0.025f * (1.0f - dist) * (1.0f - dist);
    const float cov = g_cache.bezel_color[size_t(y) * size_t(w) + size_t(x)];
    r = (r * vm + lift) * cov;
    g = (g * vm + lift) * cov;
    b = (b * vm + lift) * cov;
    *out = pack_rgb(clampf(r, 0.0f, 1.0f) * 255.0f, clampf(g, 0.0f, 1.0f) * 255.0f, clampf(b, 0.0f, 1.0f) * 255.0f);
}

void color_pixel_edge(const std::uint32_t *img, int w, int h, int x, int y, float s, float flick, std::uint32_t *out)
{
    const float px = float(x), py = float(y);
    float cr, cg, cb, lr, lg, lb, rr, rg, rb, ur, ug, ub, dr, dg, db;
    fetch(img, w, h, x, y, &cr, &cg, &cb);
    lerp_x(img, w, y, px - 1.35f * s, &lr, &lg, &lb);
    lerp_x(img, w, y, px + 1.35f * s, &rr, &rg, &rb);
    lerp_y(img, w, h, x, py + 1.35f * s, &ur, &ug, &ub);
    lerp_y(img, w, h, x, py - 1.35f * s, &dr, &dg, &db);
    float r = (cr * 0.58f + (lr + rr + ur + dr) * 0.105f) * (1.0f / 255.0f);
    float g = (cg * 0.58f + (lg + rg + ug + dg) * 0.105f) * (1.0f / 255.0f);
    float b = (cb * 0.58f + (lb + rb + ub + db) * 0.105f) * (1.0f / 255.0f);
    r += (rr / 255.0f - r) * 0.30f;
    b += (lb / 255.0f - b) * 0.30f;
    float g1r, g1g, g1b, g2r, g2g, g2b, g3r, g3g, g3b, g4r, g4g, g4b;
    fetch(img, w, h, x + int(5.0f * s), y, &g1r, &g1g, &g1b);
    fetch(img, w, h, x - int(5.0f * s), y, &g2r, &g2g, &g2b);
    fetch(img, w, h, x, y + int(5.0f * s), &g3r, &g3g, &g3b);
    fetch(img, w, h, x, y - int(5.0f * s), &g4r, &g4g, &g4b);
    const float inv = 0.04f / 255.0f;
    r += (g1r + g2r + g3r + g4r) * inv;
    g += (g1g + g2g + g3g + g4g) * inv;
    b += (g1b + g2b + g3b + g4b) * inv;
    finish_color(r, g, b, x, y, w, flick, out);
}

void filter_color_rows(std::uint8_t *dst, int dst_stride, int y0, int y1, float flick)
{
    const int w = g_cache.w, h = g_cache.h;
    const float s = kPixelScale;
    const std::uint32_t *img = g_cache.warped.data();
    const int x_lo = 8, x_hi = w - 8;
    const int y_lo = 8, y_hi = h - 8;
    constexpr int kTile = 16;
    const int tw = g_cache.tiles_x;
    const std::uint8_t *live = g_cache.live.data();
    for (int y = y0; y < y1; ++y) {
        std::uint32_t *out = reinterpret_cast<std::uint32_t *>(dst + y * dst_stride);
        const std::uint8_t *live_row = live + size_t(y / kTile) * size_t(tw);
        for (int tx = 0; tx < tw; ++tx) {
            if (!live_row[tx]) continue;
            const int xs = tx * kTile;
            const int xe = std::min(w, xs + kTile);
            for (int x = xs; x < xe; ++x) {
                if (y < y_lo || y >= y_hi || x < x_lo || x >= x_hi) {
                    color_pixel_edge(img, w, h, x, y, s, flick, &out[x]);
                    continue;
                }
                float cr, cg, cb, lr, lg, lb, rr, rg, rb, ur, ug, ub, dr, dg, db;
                fetch_i(img, w, x, y, &cr, &cg, &cb);
                lerp_x_i(img, w, y, x - 2, 0.65f, &lr, &lg, &lb);
                lerp_x_i(img, w, y, x + 1, 0.35f, &rr, &rg, &rb);
                lerp_y_i(img, w, x, y + 1, 0.35f, &ur, &ug, &ub);
                lerp_y_i(img, w, x, y - 2, 0.65f, &dr, &dg, &db);
                float r = (cr * 0.58f + (lr + rr + ur + dr) * 0.105f) * (1.0f / 255.0f);
                float g = (cg * 0.58f + (lg + rg + ug + dg) * 0.105f) * (1.0f / 255.0f);
                float b = (cb * 0.58f + (lb + rb + ub + db) * 0.105f) * (1.0f / 255.0f);
                r += (rr / 255.0f - r) * 0.30f;
                b += (lb / 255.0f - b) * 0.30f;
                float g1r, g1g, g1b, g2r, g2g, g2b, g3r, g3g, g3b, g4r, g4g, g4b;
                fetch_i(img, w, x + 5, y, &g1r, &g1g, &g1b);
                fetch_i(img, w, x - 5, y, &g2r, &g2g, &g2b);
                fetch_i(img, w, x, y + 5, &g3r, &g3g, &g3b);
                fetch_i(img, w, x, y - 5, &g4r, &g4g, &g4b);
                const float inv = 0.04f / 255.0f;
                r += (g1r + g2r + g3r + g4r) * inv;
                g += (g1g + g2g + g3g + g4g) * inv;
                b += (g1b + g2b + g3b + g4b) * inv;
                finish_color(r, g, b, x, y, w, flick, &out[x]);
            }
        }
    }
}

float grey255(float r, float g, float b)
{
    // Lunduke Video's weights (0.04 B, not Rec.709).
    return (0.21f * r + 0.72f * g + 0.04f * b) * (1.0f / 255.0f);
}

void finish_bw(float yv, float halo, int x, int y, int w, int frame, float flick, std::uint32_t *out)
{
    float r = yv * 1.00f + halo * 1.00f * 0.24f;
    float g = yv * 0.96f + halo * 0.96f * 0.24f;
    float b = yv * 0.90f + halo * 0.90f * 0.24f;
    apply_scan(&r, &g, &b, g_cache.scan[size_t(y)], kScanBw);
    const float u = (float(x) + 0.5f) / float(w);
    const float v = (float(y) + 0.5f) / float(g_cache.h);
    const float grain = fast_grain(x, y, frame);
    const float gn = (grain - 0.5f) * 0.05f;
    r += gn;
    g += gn;
    b += gn;
    r *= flick;
    g *= flick;
    b *= flick;
    const float dx = (u - 0.5f) * 1.08f;
    const float dy = (v - 0.5f) * 1.18f;
    const float dist = std::sqrt(dx * dx + dy * dy);
    const float vig = 1.0f - smoothstepf(0.28f, 1.02f, dist);
    const float vm = 0.58f + 0.42f * vig;
    const float lift = 0.04f * (1.0f - dist) * (1.0f - dist);
    const float cov = g_cache.bezel_bw[size_t(y) * size_t(w) + size_t(x)];
    r = (r * vm + lift) * cov;
    g = (g * vm + lift) * cov;
    b = (b * vm + lift) * cov;
    *out = pack_rgb(clampf(r, 0.0f, 1.0f) * 255.0f, clampf(g, 0.0f, 1.0f) * 255.0f, clampf(b, 0.0f, 1.0f) * 255.0f);
}

void bw_pixel_edge(const std::uint32_t *img, int w, int h, int x, int y, float s, int frame, float flick, std::uint32_t *out)
{
    const float px = float(x), py = float(y);
    float cr, cg, cb;
    fetch(img, w, h, x, y, &cr, &cg, &cb);
    const float yv = grey255(cr, cg, cb);
    float t1r, t1g, t1b, t2r, t2g, t2b, t3r, t3g, t3b, t4r, t4g, t4b, t5r, t5g, t5b, t6r, t6g, t6b;
    fetch(img, w, h, x + int(3.0f * s), y, &t1r, &t1g, &t1b);
    fetch(img, w, h, x - int(3.0f * s), y, &t2r, &t2g, &t2b);
    fetch(img, w, h, x, y + int(3.0f * s), &t3r, &t3g, &t3b);
    fetch(img, w, h, x, y - int(3.0f * s), &t4r, &t4g, &t4b);
    bilinear_px(img, w, h, px + 6.5f * s, py + 1.5f * s, &t5r, &t5g, &t5b);
    bilinear_px(img, w, h, px - 6.5f * s, py - 1.5f * s, &t6r, &t6g, &t6b);
    const float halo =
        (grey255(t1r, t1g, t1b) + grey255(t2r, t2g, t2b) + grey255(t3r, t3g, t3b) + grey255(t4r, t4g, t4b) +
         grey255(t5r, t5g, t5b) + grey255(t6r, t6g, t6b)) /
        6.0f;
    finish_bw(yv, halo, x, y, w, frame, flick, out);
}

void filter_bw_rows(std::uint8_t *dst, int dst_stride, int y0, int y1, int frame, float flick)
{
    const int w = g_cache.w, h = g_cache.h;
    const float s = kPixelScale;
    const std::uint32_t *img = g_cache.warped.data();
    const int x_lo = 8, x_hi = w - 8;
    const int y_lo = 8, y_hi = h - 8;
    constexpr int kTile = 16;
    const int tw = g_cache.tiles_x;
    const std::uint8_t *live = g_cache.live.data();
    for (int y = y0; y < y1; ++y) {
        std::uint32_t *out = reinterpret_cast<std::uint32_t *>(dst + y * dst_stride);
        const std::uint8_t *live_row = live + size_t(y / kTile) * size_t(tw);
        for (int tx = 0; tx < tw; ++tx) {
            if (!live_row[tx]) continue;
            const int xs = tx * kTile;
            const int xe = std::min(w, xs + kTile);
            for (int x = xs; x < xe; ++x) {
                if (y < y_lo || y >= y_hi || x < x_lo || x >= x_hi) {
                    bw_pixel_edge(img, w, h, x, y, s, frame, flick, &out[x]);
                    continue;
                }
                float cr, cg, cb;
                fetch_i(img, w, x, y, &cr, &cg, &cb);
                const float yv = grey255(cr, cg, cb);
                float t1r, t1g, t1b, t2r, t2g, t2b, t3r, t3g, t3b, t4r, t4g, t4b, t5r, t5g, t5b, t6r, t6g, t6b;
                fetch_i(img, w, x + 3, y, &t1r, &t1g, &t1b);
                fetch_i(img, w, x - 3, y, &t2r, &t2g, &t2b);
                fetch_i(img, w, x, y + 3, &t3r, &t3g, &t3b);
                fetch_i(img, w, x, y - 3, &t4r, &t4g, &t4b);
                bilinear_px(img, w, h, float(x) + 6.5f, float(y) + 1.5f, &t5r, &t5g, &t5b);
                bilinear_px(img, w, h, float(x) - 6.5f, float(y) - 1.5f, &t6r, &t6g, &t6b);
                const float halo =
                    (grey255(t1r, t1g, t1b) + grey255(t2r, t2g, t2b) + grey255(t3r, t3g, t3b) + grey255(t4r, t4g, t4b) +
                     grey255(t5r, t5g, t5b) + grey255(t6r, t6g, t6b)) /
                    6.0f;
                finish_bw(yv, halo, x, y, w, frame, flick, &out[x]);
            }
        }
    }
}

constexpr int kTileSize = 16;

void dilate_tiles(std::vector<std::uint8_t> &m, int tw, int th, int radius)
{
    if (radius <= 0) return;
    std::vector<std::uint8_t> src = m;
    for (int y = 0; y < th; ++y) {
        for (int x = 0; x < tw; ++x) {
            if (!src[size_t(y) * size_t(tw) + size_t(x)]) continue;
            const int x0 = std::max(0, x - radius), x1 = std::min(tw - 1, x + radius);
            const int y0 = std::max(0, y - radius), y1 = std::min(th - 1, y + radius);
            for (int yy = y0; yy <= y1; ++yy)
                for (int xx = x0; xx <= x1; ++xx)
                    m[size_t(yy) * size_t(tw) + size_t(xx)] = 1;
        }
    }
}

// Mark output 16x16 tiles that sample a lit region of the vector frame.
// Each output tile looks up the barrel-warped source of its 3x3 probes,
// tests the source occupancy in that small AABB (padded for bloom), and
// is marked live only if a lit source tile is actually seen. A typical
// vector screen is almost all black, so the expensive warp/filter skips
// most of the framebuffer.
void mark_live_tiles(const std::uint8_t *src, int stride, int w, int h)
{
    const int tw = g_cache.tiles_x, th = g_cache.tiles_y;
    std::vector<std::uint8_t> occ(size_t(tw) * size_t(th), 0);
    for (int y = 0; y < h; ++y) {
        const std::uint32_t *row = reinterpret_cast<const std::uint32_t *>(src + y * stride);
        const int ty = y / kTileSize;
        std::uint8_t *occ_row = occ.data() + size_t(ty) * size_t(tw);
        // A tile is occupied when any pixel has a colour channel above 3 (about 1%): the
        // faint tails of the afterglow and glow falloff would otherwise light up the
        // whole screen for nothing visible. 16 pixels (64 bytes) at a time.
        const int full = w / kTileSize;
        for (int tx = 0; tx < full; ++tx) {
            std::uint64_t v[8];
            std::memcpy(v, row + tx * kTileSize, 64);
            std::uint64_t any = 0;
            for (int j = 0; j < 8; ++j) any |= v[j];
            if (any & 0x00FCFCFC00FCFCFCull) occ_row[tx] = 1;
        }
        for (int x = full * kTileSize; x < w; ++x) {
            if (row[x] & 0x00FCFCFCu) occ_row[x / kTileSize] = 1;
        }
    }
    auto &live = g_cache.live;
    std::fill(live.begin(), live.end(), 0);
    const float fw = float(w), fh = float(h);
    constexpr int kPad = 8;  // bloom / soft-blur radius in source pixels
    for (int ty = 0; ty < th; ++ty) {
        for (int tx = 0; tx < tw; ++tx) {
            int minx = w, miny = h, maxx = 0, maxy = 0;
            bool any = false;
            for (int sy = 0; sy <= 2; ++sy) {
                for (int sx = 0; sx <= 2; ++sx) {
                    const int px = std::min(w - 1, tx * kTileSize + sx * (kTileSize / 2));
                    const int py = std::min(h - 1, ty * kTileSize + sy * (kTileSize / 2));
                    const float u = (float(px) + 0.5f) / fw;
                    const float v = (float(py) + 0.5f) / fh;
                    float bu, bv;
                    barrel(u, v, &bu, &bv);
                    if (bu < 0.0f || bu > 1.0f || bv < 0.0f || bv > 1.0f) continue;
                    const int ix = int(bu * fw);
                    const int iy = int(bv * fh);
                    if (unsigned(ix) >= unsigned(w) || unsigned(iy) >= unsigned(h)) continue;
                    minx = std::min(minx, ix);
                    miny = std::min(miny, iy);
                    maxx = std::max(maxx, ix);
                    maxy = std::max(maxy, iy);
                    any = true;
                }
            }
            if (!any) continue;
            const int x0 = std::max(0, (minx - kPad) / kTileSize);
            const int y0 = std::max(0, (miny - kPad) / kTileSize);
            const int x1 = std::min(tw - 1, (maxx + kPad) / kTileSize);
            const int y1 = std::min(th - 1, (maxy + kPad) / kTileSize);
            bool hit = false;
            for (int yy = y0; yy <= y1 && !hit; ++yy) {
                for (int xx = x0; xx <= x1; ++xx) {
                    if (occ[size_t(yy) * size_t(tw) + size_t(xx)]) {
                        hit = true;
                        break;
                    }
                }
            }
            if (hit) live[size_t(ty) * size_t(tw) + size_t(tx)] = 1;
        }
    }
    // One extra output tile so a bloom tap at the edge of a live tile still
    // has warped neighbours.
    dilate_tiles(live, tw, th, 1);
}

void fill_empty_color(std::uint8_t *dst, int stride, int w, int h)
{
    const std::uint32_t *src = g_cache.empty_color.data();
    if (stride == w * 4) {
        std::memcpy(dst, src, size_t(w) * size_t(h) * 4);
        return;
    }
    for (int y = 0; y < h; ++y)
        std::memcpy(dst + y * stride, src + size_t(y) * size_t(w), size_t(w) * 4);
}

void fill_empty_bw_rows(std::uint8_t *dst, int stride, int y0, int y1, int w, int frame, float flick)
{
    const float *scale = g_cache.bw_scale.data();
    const float *base = g_cache.bw_base.data();
    constexpr int kTile = 16;
    const int tw = g_cache.tiles_x;
    const std::uint8_t *live = g_cache.live.data();
    for (int y = y0; y < y1; ++y) {
        std::uint32_t *out = reinterpret_cast<std::uint32_t *>(dst + y * stride);
        const std::uint8_t *live_row = live + size_t(y / kTile) * size_t(tw);
        const size_t row = size_t(y) * size_t(w);
        for (int tx = 0; tx < tw; ++tx) {
            if (live_row[tx]) continue;
            const int xs = tx * kTile;
            const int xe = std::min(w, xs + kTile);
            for (int x = xs; x < xe; ++x) {
                const float v = (fast_grain(x, y, frame) - 0.5f) * 0.05f * flick * scale[row + size_t(x)] + base[row + size_t(x)];
                const float e = clampf(v, 0.0f, 1.0f) * 255.0f;
                out[x] = pack_rgb(e, e, e);
            }
        }
    }
}

}  // namespace

const char *display_label(DisplayMode mode)
{
    switch (mode) {
    case DisplayMode::Vector: return "Vector";
    case DisplayMode::CrtColor: return "CRT Color TV";
    case DisplayMode::CrtBw: return "CRT B&W TV";
    }
    return "Vector";
}

const char *display_id(DisplayMode mode)
{
    switch (mode) {
    case DisplayMode::Vector: return "vector";
    case DisplayMode::CrtColor: return "crt-color";
    case DisplayMode::CrtBw: return "crt-bw";
    }
    return "vector";
}

DisplayMode parse_display(const std::string &id)
{
    if (id == "crt-color" || id == "color" || id == "1") return DisplayMode::CrtColor;
    if (id == "crt-bw" || id == "bw" || id == "2") return DisplayMode::CrtBw;
    return DisplayMode::Vector;
}

DisplayMode cycle_display_mode(DisplayMode mode, int dir)
{
    const int n = 3;
    int i = int(mode);
    if (dir >= 0)
        i = (i + 1) % n;
    else
        i = (i + n - 1) % n;
    return DisplayMode(i);
}

void crt_apply(std::uint8_t *data, int stride, int width, int height, DisplayMode mode, int frame, bool flicker)
{
    if (!data || width < 2 || height < 2 || stride < width * 4) return;
    if (mode == DisplayMode::Vector) return;
    ensure_cache(width, height);
    mark_live_tiles(data, stride, width, height);
    // Warp first, while `data` still holds the vector frame. The empty-template
    // fill then overwrites the source; the second pass reads only `g_cache.warped`.
    parallel_rows(height, [&](int y0, int y1) { warp_rows(data, stride, y0, y1); });
    const int wrapped = frame - 4096 * (frame / 4096);
    if (mode == DisplayMode::CrtColor) {
        fill_empty_color(data, stride, width, height);
        const float flick = flicker ? 1.0f + (lv_hash(float(wrapped) * 0.37f) - 0.5f) * 0.045f : 1.0f;
        parallel_rows(height, [&](int y0, int y1) { filter_color_rows(data, stride, y0, y1, flick); });
    } else {
        const float flick = flicker ? 1.0f + (lv_hash(float(wrapped) * 0.37f) - 0.5f) * 0.10f : 1.0f;
        parallel_rows(height, [&](int y0, int y1) {
            fill_empty_bw_rows(data, stride, y0, y1, width, wrapped, flick);
            filter_bw_rows(data, stride, y0, y1, wrapped, flick);
        });
    }
}

}  // namespace space

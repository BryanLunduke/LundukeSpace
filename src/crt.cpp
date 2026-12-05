// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Bryan Lunduke
// See COPYING.
//
// Software port of Lunduke Video's CRT Color TV and CRT B&W TV shaders
// (public repo, master d8b64c6: data/shaders/crt-color.glsl, crt-bw.glsl).
// Parameters (barrel curvature, scanlines, RGB triad mask, bloom, vignette,
// rounded bezel, flicker, B&W grey weights, warm phosphor tint, grain) are
// mirrored here. The game has no GPU shader path, so the same math runs as
// a CPU post-process over the cairo ARGB32 surface. No image files are used.
//
// Speed (60 fps at 1080p on the software path). The look is the same as the
// earlier straight-line version (kept in tests/crt_reference.cpp and compared
// pixel by pixel in tests/crt.cpp); only the way it is computed changed:
//
//  * Everything that depends only on the picture size is built once: the barrel
//    warp map, scanline / triad / vignette / bezel terms (folded into one scale
//    and one offset per pixel), the empty-screen templates and, per 8x8 output
//    tile, the source area it samples.
//  * Per frame, 8x8 tiles that cannot see any lit source pixel are skipped:
//    they get the precomputed empty screen (colour) or just grain (B&W).
//  * Lit tiles are warped and filtered together, one row at a time, through a
//    small ring of float planes. The bloom / soften taps are symmetric, so they
//    are plain sums of neighbours; loops are written for the compiler's vectoriser
//    (no per-pixel sqrt, divide or hash beyond the grain).
//  * Work is split into row bands run on a persistent pool of worker threads
//    (no thread start-up per frame), and nothing is allocated per frame.

#include "crt.hpp"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

#if defined(__SSE2__)
#include <emmintrin.h>
#endif
#if defined(__linux__)
#include <sched.h>
#endif

namespace space {

namespace {

constexpr float kCurvature = 0.12f;
constexpr float kPixelScale = 1.0f;
constexpr float kScanColor = 0.58f;
constexpr float kScanBw = 0.72f;

constexpr int kT = 8;          // tile size in pixels (>= the widest tap, 7)
constexpr int kPad = 8;        // zero columns on each side of a ring plane
constexpr int kSlots = 16;     // ring rows (power of two, >= 2 * reach + 1)
constexpr int kBand = 48;      // output rows per task

float fractf(float x) { return x - std::floor(x); }
float clampf(float x, float lo, float hi) { return std::min(hi, std::max(lo, x)); }

float smoothstepf(float e0, float e1, float x)
{
    const float t = clampf((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

float lv_hash(float n) { return fractf(std::sin(n) * 43758.5453123f); }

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

// --- Persistent worker pool -------------------------------------------------

class Pool {
public:
    Pool()
    {
        unsigned n = std::thread::hardware_concurrency();
#if defined(__linux__)
        // Only the CPUs this process may run on (taskset, containers, Flatpak
        // or Steam CPU limits): more workers than that just fight for time.
        cpu_set_t set;
        CPU_ZERO(&set);
        if (sched_getaffinity(0, sizeof set, &set) == 0) {
            const int allowed = CPU_COUNT(&set);
            if (allowed > 0 && (n == 0 || unsigned(allowed) < n)) n = unsigned(allowed);
        }
#endif
        if (n == 0) n = 2;
        if (n > unsigned(kMaxParallel)) n = unsigned(kMaxParallel);
        workers_ = int(n) - 1;
        for (int i = 0; i < workers_; ++i) threads_.emplace_back([this, i]() { loop(i + 1); });
    }
    ~Pool()
    {
        {
            std::lock_guard<std::mutex> lk(m_);
            stop_ = true;
        }
        cv_.notify_all();
        for (auto &t : threads_) t.join();
    }
    int size() const { return workers_ + 1; }

    // Run fn(task, worker) for task in [0, tasks); worker is 0 for the calling thread.
    void run(int tasks, const std::function<void(int, int)> &fn)
    {
        if (tasks <= 0) return;
        if (workers_ == 0 || tasks == 1) {
            for (int t = 0; t < tasks; ++t) fn(t, 0);
            return;
        }
        {
            std::lock_guard<std::mutex> lk(m_);
            job_ = &fn;
            tasks_ = tasks;
            next_.store(0);
            busy_ = workers_;
            ++generation_;
        }
        cv_.notify_all();
        drain(0);
        std::unique_lock<std::mutex> lk(m_);
        done_.wait(lk, [&] { return busy_ == 0; });
        job_ = nullptr;
    }

private:
    void drain(int worker)
    {
        for (;;) {
            const int t = next_.fetch_add(1);
            if (t >= tasks_) break;
            (*job_)(t, worker);
        }
    }
    void loop(int worker)
    {
        unsigned seen = 0;
        for (;;) {
            {
                std::unique_lock<std::mutex> lk(m_);
                cv_.wait(lk, [&] { return stop_ || generation_ != seen; });
                if (stop_) return;
                seen = generation_;
            }
            drain(worker);
            {
                std::lock_guard<std::mutex> lk(m_);
                if (--busy_ == 0) done_.notify_one();
            }
        }
    }

    int workers_ = 0;
    std::vector<std::thread> threads_;
    std::mutex m_;
    std::condition_variable cv_, done_;
    const std::function<void(int, int)> *job_ = nullptr;
    int tasks_ = 0;
    std::atomic<int> next_{0};
    int busy_ = 0;
    unsigned generation_ = 0;
    bool stop_ = false;
};

Pool &pool()
{
    static Pool p;
    return p;
}

// --- Size-dependent tables ----------------------------------------------------

struct Scratch {
    std::vector<float> planes;           // kSlots * channels * stride
    std::vector<float> zero;             // an all-zero row
    std::vector<std::uint8_t> dirty;     // kSlots * tiles_x: tiles written in a slot
    std::vector<std::uint32_t> row_out;  // one finished row
};

struct CrtCache {
    int w = 0, h = 0;
    int tiles_x = 0, tiles_y = 0;
    int stride = 0;  // ring plane stride in floats
    // Warp map, 16.16 source coords; INT32_MIN = outside the tube.
    std::vector<std::int32_t> mx, my;
    std::vector<float> scan;      // per row
    std::vector<float> row_dim;   // per row
    std::vector<float> triad_r, triad_g, triad_b;  // per column
    std::vector<std::uint32_t> xhash;               // x * grain constant
    // Colour: out = v * a + b  (vignette * bezel, lift * bezel). Built on first use.
    std::vector<float> col_a, col_b;
    std::vector<std::uint32_t> empty_color;
    // B&W: same idea (the grain term is multiplied by bw_scale too).
    std::vector<float> bw_scale, bw_base;
    // Per output tile: source tile box [x0,y0,x1,y1], x0 < 0 when the tile sees nothing.
    std::vector<std::int16_t> box;
    // Per frame.
    std::vector<std::int32_t> occ;   // (tiles_y + 1) * (tiles_x + 1) summed-area table
    std::vector<std::uint8_t> raw;   // tiles whose warped pixels may be lit
    std::vector<std::uint8_t> live;  // raw dilated by one tile: tiles that need filtering
    std::vector<std::uint32_t> out;  // filtered live tiles
    std::vector<Scratch> scratch;    // per worker
};

CrtCache g_cache;

void build_base(int w, int h)
{
    CrtCache &c = g_cache;
    c.w = w;
    c.h = h;
    c.tiles_x = (w + kT - 1) / kT;
    c.tiles_y = (h + kT - 1) / kT;
    c.stride = ((w + 2 * kPad + 8) + 3) & ~3;
    const size_t n = size_t(w) * size_t(h);
    c.mx.resize(n);
    c.my.resize(n);
    c.scan.resize(size_t(h));
    c.row_dim.resize(size_t(h));
    c.triad_r.resize(size_t(w));
    c.triad_g.resize(size_t(w));
    c.triad_b.resize(size_t(w));
    c.xhash.resize(size_t(w) + 8);
    c.col_a.clear();
    c.col_b.clear();
    c.empty_color.clear();
    c.bw_scale.clear();
    c.bw_base.clear();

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
    for (size_t x = 0; x < c.xhash.size(); ++x) c.xhash[x] = std::uint32_t(x) * 1597334677u;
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
        }
    }
    // Source box per output tile: probe a 3x3 grid, pad by 2 source pixels for the
    // bilinear taps and the curvature between probes.
    c.box.assign(size_t(c.tiles_x) * size_t(c.tiles_y) * 4, -1);
    for (int ty = 0; ty < c.tiles_y; ++ty) {
        for (int tx = 0; tx < c.tiles_x; ++tx) {
            int minx = w, miny = h, maxx = 0, maxy = 0;
            bool any = false;
            for (int sy = 0; sy <= 2; ++sy) {
                for (int sx = 0; sx <= 2; ++sx) {
                    const int px = std::min(w - 1, tx * kT + sx * (kT / 2));
                    const int py = std::min(h - 1, ty * kT + sy * (kT / 2));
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
            std::int16_t *b = &c.box[(size_t(ty) * size_t(c.tiles_x) + size_t(tx)) * 4];
            b[0] = std::int16_t(std::max(0, (minx - 2) / kT));
            b[1] = std::int16_t(std::max(0, (miny - 2) / kT));
            b[2] = std::int16_t(std::min(c.tiles_x - 1, (maxx + 2) / kT));
            b[3] = std::int16_t(std::min(c.tiles_y - 1, (maxy + 2) / kT));
        }
    }
    c.occ.assign(size_t(c.tiles_x + 1) * size_t(c.tiles_y + 1), 0);
    c.raw.assign(size_t(c.tiles_x) * size_t(c.tiles_y), 0);
    c.live.assign(size_t(c.tiles_x) * size_t(c.tiles_y), 0);
    c.out.resize(n);
    c.scratch.clear();
}

void ensure_color_tables()
{
    CrtCache &c = g_cache;
    if (!c.col_a.empty()) return;
    const int w = c.w, h = c.h;
    const size_t n = size_t(w) * size_t(h);
    c.col_a.resize(n);
    c.col_b.resize(n);
    c.empty_color.resize(n);
    const float fw = float(w), fh = float(h);
    for (int y = 0; y < h; ++y) {
        const float v = (float(y) + 0.5f) / fh;
        for (int x = 0; x < w; ++x) {
            const size_t i = size_t(y) * size_t(w) + size_t(x);
            const float u = (float(x) + 0.5f) / fw;
            const float cov = bezel(u, v, fw, fh, 0.048f);
            const float dx = (u - 0.5f) * 1.06f;
            const float dy = (v - 0.5f) * 1.15f;
            const float dist = std::sqrt(dx * dx + dy * dy);
            const float vig = 1.0f - smoothstepf(0.32f, 1.05f, dist);
            const float vm = 0.68f + 0.32f * vig;
            const float lift = 0.025f * (1.0f - dist) * (1.0f - dist);
            c.col_a[i] = vm * cov;
            c.col_b[i] = lift * cov;
            // The empty screen used a slightly different vignette-free lift in the
            // original (same lift term, no vm), identical to col_b.
            const float e = clampf(lift * cov, 0.0f, 1.0f) * 255.0f;
            c.empty_color[i] = pack_rgb(e, e, e);
        }
    }
}

void ensure_bw_tables()
{
    CrtCache &c = g_cache;
    if (!c.bw_scale.empty()) return;
    const int w = c.w, h = c.h;
    const size_t n = size_t(w) * size_t(h);
    c.bw_scale.resize(n);
    c.bw_base.resize(n);
    const float fw = float(w), fh = float(h);
    for (int y = 0; y < h; ++y) {
        const float v = (float(y) + 0.5f) / fh;
        for (int x = 0; x < w; ++x) {
            const size_t i = size_t(y) * size_t(w) + size_t(x);
            const float u = (float(x) + 0.5f) / fw;
            const float dx = (u - 0.5f) * 1.08f;
            const float dy = (v - 0.5f) * 1.18f;
            const float dist = std::sqrt(dx * dx + dy * dy);
            const float vig = 1.0f - smoothstepf(0.28f, 1.02f, dist);
            const float vm = 0.58f + 0.42f * vig;
            const float lift = 0.04f * (1.0f - dist) * (1.0f - dist);
            const float cov = bezel(u, v, fw, fh, 0.055f);
            c.bw_scale[i] = vm * cov;
            c.bw_base[i] = lift * cov;
        }
    }
}

void ensure_cache(int w, int h, int workers, int planes_per_slot)
{
    CrtCache &c = g_cache;
    if (c.w != w || c.h != h) build_base(w, h);
    if (int(c.scratch.size()) != workers) c.scratch.assign(size_t(workers), Scratch());
    const size_t plane_floats = size_t(kSlots) * size_t(planes_per_slot) * size_t(c.stride);
    for (auto &s : c.scratch) {
        if (s.planes.size() != plane_floats) {
            s.planes.assign(plane_floats, 0.0f);
            s.dirty.assign(size_t(kSlots) * size_t(c.tiles_x), 0);
        }
        if (s.zero.size() != size_t(c.stride)) s.zero.assign(size_t(c.stride), 0.0f);
        if (s.row_out.size() != size_t(w)) s.row_out.resize(size_t(w));
    }
}

// --- Tile classification --------------------------------------------------------

// Occupancy of the source frame per tile: a tile is lit when any pixel has a colour
// channel above 3 (about 1%), so the faint tails of the afterglow and glow falloff
// do not light up the whole screen for nothing visible.
void occupancy_rows(const std::uint8_t *src, int stride, int ty0, int ty1)
{
    CrtCache &c = g_cache;
    const int w = c.w, h = c.h, tw = c.tiles_x;
    for (int ty = ty0; ty < ty1; ++ty) {
        std::int32_t *occ_row = c.occ.data() + size_t(ty + 1) * size_t(tw + 1) + 1;
        for (int tx = 0; tx < tw; ++tx) occ_row[tx] = 0;
        const int ya = ty * kT, yb = std::min(h, ya + kT);
        for (int y = ya; y < yb; ++y) {
            const std::uint32_t *row = reinterpret_cast<const std::uint32_t *>(src + size_t(y) * size_t(stride));
            const int full = w / kT;
            for (int tx = 0; tx < full; ++tx) {
                std::uint64_t v[4];
                std::memcpy(v, row + tx * kT, 32);
                const std::uint64_t any = v[0] | v[1] | v[2] | v[3];
                if (any & 0x00FCFCFC00FCFCFCull) occ_row[tx] = 1;
            }
            for (int x = full * kT; x < w; ++x) {
                if (row[x] & 0x00FCFCFCu) occ_row[x / kT] = 1;
            }
        }
    }
}

void classify_tiles()
{
    CrtCache &c = g_cache;
    const int tw = c.tiles_x, th = c.tiles_y, ow = tw + 1;
    // Turn the 0/1 occupancy into a summed-area table (row 0 and column 0 stay 0).
    for (int ty = 0; ty < th; ++ty) {
        std::int32_t *cur = c.occ.data() + size_t(ty + 1) * size_t(ow);
        const std::int32_t *prev = c.occ.data() + size_t(ty) * size_t(ow);
        std::int32_t run = 0;
        cur[0] = 0;
        for (int tx = 0; tx < tw; ++tx) {
            run += cur[tx + 1];
            cur[tx + 1] = prev[tx + 1] + run;
        }
    }
    for (int ty = 0; ty < th; ++ty) {
        for (int tx = 0; tx < tw; ++tx) {
            const size_t t = size_t(ty) * size_t(tw) + size_t(tx);
            const std::int16_t *b = &c.box[t * 4];
            std::uint8_t lit = 0;
            if (b[0] >= 0) {
                const std::int32_t *o = c.occ.data();
                const std::int32_t s = o[size_t(b[3] + 1) * size_t(ow) + size_t(b[2] + 1)] - o[size_t(b[1]) * size_t(ow) + size_t(b[2] + 1)] -
                                       o[size_t(b[3] + 1) * size_t(ow) + size_t(b[0])] + o[size_t(b[1]) * size_t(ow) + size_t(b[0])];
                lit = s > 0;
            }
            c.raw[t] = lit;
        }
    }
    // A pixel needs filtering when any tile within one tile (8 px, more than any tap) is lit.
    std::fill(c.live.begin(), c.live.end(), 0);
    for (int ty = 0; ty < th; ++ty) {
        for (int tx = 0; tx < tw; ++tx) {
            if (!c.raw[size_t(ty) * size_t(tw) + size_t(tx)]) continue;
            for (int yy = std::max(0, ty - 1); yy <= std::min(th - 1, ty + 1); ++yy)
                for (int xx = std::max(0, tx - 1); xx <= std::min(tw - 1, tx + 1); ++xx) c.live[size_t(yy) * size_t(tw) + size_t(xx)] = 1;
        }
    }
}

// --- Warp into the ring -----------------------------------------------------------

// 8-bit-weight bilinear on packed pixels, two channels per 32-bit lane pair, rounded.
inline std::uint32_t lerp2(std::uint32_t a, std::uint32_t b, std::uint32_t f)
{
    return ((a * (256u - f) + b * f + 0x00800080u) >> 8) & 0x00FF00FFu;
}

inline void sample(const std::uint32_t *src, int w, int h, int stride_px, std::int32_t sx, std::int32_t sy, float *r, float *g, float *b)
{
    const int x0 = sx >> 16, y0 = sy >> 16;
    const std::uint32_t fx = (std::uint32_t(sx) >> 8) & 0xFFu, fy = (std::uint32_t(sy) >> 8) & 0xFFu;
    std::uint32_t p00, p10, p01, p11;
    if (unsigned(x0) < unsigned(w - 1) && unsigned(y0) < unsigned(h - 1)) {
        const std::uint32_t *row0 = src + size_t(y0) * size_t(stride_px) + size_t(x0);
        const std::uint32_t *row1 = row0 + stride_px;
        p00 = row0[0];
        p10 = row0[1];
        p01 = row1[0];
        p11 = row1[1];
    } else {
        auto pix = [&](int x, int y) -> std::uint32_t {
            if (unsigned(x) >= unsigned(w) || unsigned(y) >= unsigned(h)) return 0;
            return src[size_t(y) * size_t(stride_px) + size_t(x)];
        };
        p00 = pix(x0, y0);
        p10 = pix(x0 + 1, y0);
        p01 = pix(x0, y0 + 1);
        p11 = pix(x0 + 1, y0 + 1);
    }
    const std::uint32_t rb = lerp2(lerp2(p00 & 0x00FF00FFu, p10 & 0x00FF00FFu, fx), lerp2(p01 & 0x00FF00FFu, p11 & 0x00FF00FFu, fx), fy);
    const std::uint32_t ag = lerp2(lerp2((p00 >> 8) & 0x00FF00FFu, (p10 >> 8) & 0x00FF00FFu, fx),
                                   lerp2((p01 >> 8) & 0x00FF00FFu, (p11 >> 8) & 0x00FF00FFu, fx), fy);
    *r = float(rb >> 16);
    *g = float(ag & 0xFFu);
    *b = float(rb & 0xFFu);
}

struct Ring {
    float *planes;   // [slot][channel][stride]
    float *zero;
    std::uint8_t *dirty;
    int channels;
    const float *row(int y, int ch, int h) const
    {
        if (y < 0 || y >= h) return zero + kPad;
        return planes + (size_t(y & (kSlots - 1)) * size_t(channels) + size_t(ch)) * size_t(g_cache.stride) + kPad;
    }
    float *slot(int y, int ch) { return planes + (size_t(y & (kSlots - 1)) * size_t(channels) + size_t(ch)) * size_t(g_cache.stride) + kPad; }
};

// Load source row `y` (warped) into its ring slot: clear what the slot's previous row
// wrote, then warp the lit tiles of this row.
void load_row(Ring &ring, const std::uint8_t *src, int src_stride, int y)
{
    CrtCache &c = g_cache;
    const int w = c.w, h = c.h, tw = c.tiles_x;
    const std::uint32_t *in = reinterpret_cast<const std::uint32_t *>(src);
    const int src_px = src_stride / 4;
    std::uint8_t *dirty = ring.dirty + size_t(y & (kSlots - 1)) * size_t(tw);
    for (int tx = 0; tx < tw; ++tx) {
        if (!dirty[tx]) continue;
        dirty[tx] = 0;
        const int xa = tx * kT, n = std::min(w, xa + kT) - xa;
        for (int ch = 0; ch < ring.channels; ++ch) std::memset(ring.slot(y, ch) + xa, 0, size_t(n) * sizeof(float));
    }
    const std::uint8_t *raw = c.raw.data() + size_t(y / kT) * size_t(tw);
    const size_t row = size_t(y) * size_t(w);
    const std::int32_t *mx = c.mx.data() + row;
    const std::int32_t *my = c.my.data() + row;
    if (ring.channels == 3) {
        float *pr = ring.slot(y, 0), *pg = ring.slot(y, 1), *pb = ring.slot(y, 2);
        for (int tx = 0; tx < tw; ++tx) {
            if (!raw[tx]) continue;
            dirty[tx] = 1;
            const int xa = tx * kT, xb = std::min(w, xa + kT);
            for (int x = xa; x < xb; ++x) {
                if (mx[x] == INT32_MIN) continue;
                sample(in, w, h, src_px, mx[x], my[x], &pr[x], &pg[x], &pb[x]);
            }
        }
    } else {
        float *pg = ring.slot(y, 0);
        for (int tx = 0; tx < tw; ++tx) {
            if (!raw[tx]) continue;
            dirty[tx] = 1;
            const int xa = tx * kT, xb = std::min(w, xa + kT);
            for (int x = xa; x < xb; ++x) {
                if (mx[x] == INT32_MIN) continue;
                float r, g, b;
                sample(in, w, h, src_px, mx[x], my[x], &r, &g, &b);
                pg[x] = 0.21f * r + 0.72f * g + 0.04f * b;  // Lunduke Video's grey weights
            }
        }
    }
}

// --- Filters ------------------------------------------------------------------------

inline std::uint32_t grain_row_const(int y, int frame) { return std::uint32_t(y) * 3812015801u ^ std::uint32_t(frame) * 747796405u; }

inline float grain_at(std::uint32_t xh, std::uint32_t n0)
{
    std::uint32_t n = xh ^ n0;
    n ^= n >> 16;
    n *= 0x7feb352du;
    n ^= n >> 15;
    return float(n & 0x00ffffffu) * (1.0f / 16777216.0f);
}

inline std::uint32_t to_byte(float v)
{
    float t = v * 255.0f + 0.5f;
    t = t < 0.0f ? 0.0f : t;
    t = t > 255.0f ? 255.0f : t;
    return std::uint32_t(int(t));
}

#if defined(__SSE2__)
inline __m128i mullo32(__m128i a, __m128i b)
{
    const __m128i t0 = _mm_mul_epu32(a, b);
    const __m128i t1 = _mm_mul_epu32(_mm_srli_si128(a, 4), _mm_srli_si128(b, 4));
    return _mm_unpacklo_epi32(_mm_shuffle_epi32(t0, _MM_SHUFFLE(0, 0, 2, 0)), _mm_shuffle_epi32(t1, _MM_SHUFFLE(0, 0, 2, 0)));
}

// Four grain values in [0, 1): the same hash as grain_at, four pixels at a time.
inline __m128 grain4(const std::uint32_t *xh, __m128i n0)
{
    __m128i n = _mm_xor_si128(_mm_loadu_si128(reinterpret_cast<const __m128i *>(xh)), n0);
    n = _mm_xor_si128(n, _mm_srli_epi32(n, 16));
    n = mullo32(n, _mm_set1_epi32(int(0x7feb352du)));
    n = _mm_xor_si128(n, _mm_srli_epi32(n, 15));
    n = _mm_and_si128(n, _mm_set1_epi32(0x00ffffff));
    return _mm_mul_ps(_mm_cvtepi32_ps(n), _mm_set1_ps(1.0f / 16777216.0f));
}

// float (0..1 scale) to a byte in each 32-bit lane
inline __m128i byte4(__m128 v)
{
    __m128 t = _mm_add_ps(_mm_mul_ps(v, _mm_set1_ps(255.0f)), _mm_set1_ps(0.5f));
    t = _mm_min_ps(_mm_max_ps(t, _mm_setzero_ps()), _mm_set1_ps(255.0f));
    return _mm_cvttps_epi32(t);
}
#endif

// Colour filter for pixels [xa, xb) of row y: soften + misconvergence + bloom, scanline,
// triad mask, flicker, vignette, bezel. The taps are symmetric sums of neighbours.
void filter_color_span(const Ring &ring, int y, int xa, int xb, float flick, std::uint32_t *out)
{
    const CrtCache &c = g_cache;
    const int h = c.h, w = c.w;
    const float *P[3][11];
    for (int ch = 0; ch < 3; ++ch)
        for (int k = -5; k <= 5; ++k) P[ch][k + 5] = ring.row(y + k, ch, h);
    const float mask = c.scan[size_t(y)];
    // apply_scan: scan / t is linear in t, so the multiplier is c0 + c1 * t.
    const float c0 = 1.0f + kScanColor * (-0.3f + 0.6f * mask);
    const float c1 = kScanColor * (0.1f - 0.3f * mask);
    const float row_k = 1.12f * c.row_dim[size_t(y)] * flick;
    const float *a_t = c.col_a.data() + size_t(y) * size_t(w);
    const float *b_t = c.col_b.data() + size_t(y) * size_t(w);
    const float *tr = c.triad_r.data(), *tg = c.triad_g.data(), *tb = c.triad_b.data();
    constexpr float k58 = 0.58f, k1 = 0.105f * 0.65f, k2 = 0.105f * 0.35f, kg = 0.04f;
    constexpr float inv = 1.0f / 255.0f;
    const int n = xb - xa;
    float acc[3][kT * 4];
    // Work in chunks of up to 32 pixels so the per-channel sums stay in registers/L1.
    for (int x0 = 0; x0 < n; x0 += kT * 4) {
        const int m = std::min(kT * 4, n - x0);
        for (int ch = 0; ch < 3; ++ch) {
            const float *c0p = P[ch][5] + xa + x0;
            const float *um1 = P[ch][4] + xa + x0, *up1 = P[ch][6] + xa + x0;
            const float *um2 = P[ch][3] + xa + x0, *up2 = P[ch][7] + xa + x0;
            const float *um5 = P[ch][0] + xa + x0, *up5 = P[ch][10] + xa + x0;
            float *a = acc[ch];
            for (int i = 0; i < m; ++i) {
                const float centre = c0p[i];
                const float s1 = c0p[i - 1] + c0p[i + 1] + um1[i] + up1[i];
                const float s2 = c0p[i - 2] + c0p[i + 2] + um2[i] + up2[i];
                const float s5 = c0p[i - 5] + c0p[i + 5] + um5[i] + up5[i];
                a[i] = k58 * centre + (k1 * s1 + k2 * s2) + kg * s5;
            }
        }
        // Misconvergence: red leans toward the right tap, blue toward the left one.
        {
            const float *r0 = P[0][5] + xa + x0;
            const float *b0 = P[2][5] + xa + x0;
            float *ar = acc[0], *ab = acc[2];
            for (int i = 0; i < m; ++i) {
                const float rr = 0.65f * r0[i + 1] + 0.35f * r0[i + 2];
                const float lb = 0.35f * b0[i - 2] + 0.65f * b0[i - 1];
                // The glow taps were added above; the lean applies to the unglowed value.
                const float gr = kg * (r0[i - 5] + r0[i + 5] + P[0][0][xa + x0 + i] + P[0][10][xa + x0 + i]);
                const float gb = kg * (b0[i - 5] + b0[i + 5] + P[2][0][xa + x0 + i] + P[2][10][xa + x0 + i]);
                ar[i] = (ar[i] - gr) * 0.7f + rr * 0.3f + gr;
                ab[i] = (ab[i] - gb) * 0.7f + lb * 0.3f + gb;
            }
        }
        std::uint32_t *o = out + x0;
        const float *at = a_t + xa + x0, *bt = b_t + xa + x0;
        const float *trp = tr + xa + x0, *tgp = tg + xa + x0, *tbp = tb + xa + x0;
        int i = 0;
#if defined(__SSE2__)
        {
            const __m128 vinv = _mm_set1_ps(inv), vc0 = _mm_set1_ps(c0), vc1 = _mm_set1_ps(c1), vrk = _mm_set1_ps(row_k);
            const __m128i opaque = _mm_set1_epi32(int(0xFF000000u));
            for (; i + 4 <= m; i += 4) {
                const __m128 r = _mm_mul_ps(_mm_loadu_ps(acc[0] + i), vinv);
                const __m128 g = _mm_mul_ps(_mm_loadu_ps(acc[1] + i), vinv);
                const __m128 b = _mm_mul_ps(_mm_loadu_ps(acc[2] + i), vinv);
                const __m128 tt = _mm_max_ps(_mm_max_ps(r, g), b);
                const __m128 q = _mm_mul_ps(_mm_mul_ps(_mm_add_ps(vc0, _mm_mul_ps(vc1, tt)), vrk), _mm_loadu_ps(at + i));
                const __m128 ob = _mm_loadu_ps(bt + i);
                const __m128i r8 = byte4(_mm_add_ps(_mm_mul_ps(_mm_mul_ps(r, q), _mm_loadu_ps(trp + i)), ob));
                const __m128i g8 = byte4(_mm_add_ps(_mm_mul_ps(_mm_mul_ps(g, q), _mm_loadu_ps(tgp + i)), ob));
                const __m128i b8 = byte4(_mm_add_ps(_mm_mul_ps(_mm_mul_ps(b, q), _mm_loadu_ps(tbp + i)), ob));
                const __m128i px = _mm_or_si128(_mm_or_si128(opaque, _mm_slli_epi32(r8, 16)), _mm_or_si128(_mm_slli_epi32(g8, 8), b8));
                _mm_storeu_si128(reinterpret_cast<__m128i *>(o + i), px);
            }
        }
#endif
        for (; i < m; ++i) {
            const float r = acc[0][i] * inv, g = acc[1][i] * inv, b = acc[2][i] * inv;
            const float tt = std::max(std::max(r, g), b);
            const float q = (c0 + c1 * tt) * row_k * at[i];
            const float ob = bt[i];
            o[i] = 0xFF000000u | (to_byte(r * q * trp[i] + ob) << 16) | (to_byte(g * q * tgp[i] + ob) << 8) | to_byte(b * q * tbp[i] + ob);
        }
    }
}

void filter_bw_span(const Ring &ring, int y, int xa, int xb, int frame, float flick, std::uint32_t *out)
{
    const CrtCache &c = g_cache;
    const int h = c.h, w = c.w;
    const float *G[7];
    for (int k = -3; k <= 3; ++k) G[k + 3] = ring.row(y + k, 0, h);
    const float mask = c.scan[size_t(y)];
    const float c0 = 1.0f + kScanBw * (-0.3f + 0.6f * mask);
    const float c1 = kScanBw * (0.1f - 0.3f * mask);
    const float *sc = c.bw_scale.data() + size_t(y) * size_t(w);
    const float *bs = c.bw_base.data() + size_t(y) * size_t(w);
    const std::uint32_t n0 = grain_row_const(y, frame);
    const std::uint32_t *xh = c.xhash.data();
    constexpr float inv = 1.0f / 255.0f;
    const float *g0 = G[3], *gp1 = G[4], *gp2 = G[5], *gp3 = G[6], *gm1 = G[2], *gm2 = G[1], *gm3 = G[0];
    int x = xa;
#if defined(__SSE2__)
    {
        const __m128 vinv = _mm_set1_ps(inv), vc0 = _mm_set1_ps(c0), vc1 = _mm_set1_ps(c1), vfl = _mm_set1_ps(flick);
        const __m128 q25 = _mm_set1_ps(0.25f), sixth = _mm_set1_ps(1.0f / 6.0f), t24 = _mm_set1_ps(0.24f);
        const __m128 half = _mm_set1_ps(0.5f), amp = _mm_set1_ps(0.05f);
        const __m128i vn0 = _mm_set1_epi32(int(n0));
        const __m128i opaque = _mm_set1_epi32(int(0xFF000000u));
        auto L = [](const float *p) { return _mm_loadu_ps(p); };
        for (; x + 4 <= xb; x += 4) {
            const __m128 yv = L(g0 + x);
            __m128 far4 = _mm_add_ps(_mm_add_ps(L(g0 + x + 3), L(g0 + x - 3)), _mm_add_ps(L(gp3 + x), L(gm3 + x)));
            __m128 s5 = _mm_add_ps(_mm_add_ps(L(gp1 + x + 6), L(gp1 + x + 7)), _mm_add_ps(L(gp2 + x + 6), L(gp2 + x + 7)));
            __m128 s6 = _mm_add_ps(_mm_add_ps(L(gm2 + x - 7), L(gm2 + x - 6)), _mm_add_ps(L(gm1 + x - 7), L(gm1 + x - 6)));
            const __m128 halo = _mm_mul_ps(_mm_add_ps(far4, _mm_mul_ps(q25, _mm_add_ps(s5, s6))), sixth);
            const __m128 q = _mm_mul_ps(_mm_add_ps(yv, _mm_mul_ps(halo, t24)), vinv);
            const __m128 base = _mm_mul_ps(q, _mm_add_ps(vc0, _mm_mul_ps(vc1, q)));
            const __m128 gn = _mm_mul_ps(_mm_sub_ps(grain4(xh + x, vn0), half), amp);
            const __m128 s = L(sc + x), b = L(bs + x);
            auto chan = [&](float tint) {
                const __m128 v = _mm_mul_ps(_mm_add_ps(_mm_mul_ps(base, _mm_set1_ps(tint)), gn), vfl);
                return byte4(_mm_add_ps(_mm_mul_ps(v, s), b));
            };
            const __m128i r8 = chan(1.00f), g8 = chan(0.96f), b8 = chan(0.90f);
            const __m128i px = _mm_or_si128(_mm_or_si128(opaque, _mm_slli_epi32(r8, 16)), _mm_or_si128(_mm_slli_epi32(g8, 8), b8));
            _mm_storeu_si128(reinterpret_cast<__m128i *>(out + (x - xa)), px);
        }
    }
#endif
    for (; x < xb; ++x) {
        const float yv = g0[x];
        const float halo = (g0[x + 3] + g0[x - 3] + gp3[x] + gm3[x] +
                            0.25f * (gp1[x + 6] + gp1[x + 7] + gp2[x + 6] + gp2[x + 7]) +
                            0.25f * (gm2[x - 7] + gm2[x - 6] + gm1[x - 7] + gm1[x - 6])) *
                           (1.0f / 6.0f);
        const float q = (yv + halo * 0.24f) * inv;
        const float base = q * (c0 + c1 * q);
        const float gn = (grain_at(xh[x], n0) - 0.5f) * 0.05f;
        const float s = sc[x], b = bs[x];
        const std::uint32_t r8 = to_byte(((base * 1.00f + gn) * flick) * s + b);
        const std::uint32_t g8 = to_byte(((base * 0.96f + gn) * flick) * s + b);
        const std::uint32_t b8 = to_byte(((base * 0.90f + gn) * flick) * s + b);
        out[x - xa] = 0xFF000000u | (r8 << 16) | (g8 << 8) | b8;
    }
}

// Fused warp + filter for rows [y0, y1) into the cache's output buffer, live tiles only.
void filter_band(Scratch &sc, const std::uint8_t *src, int src_stride, int y0, int y1, DisplayMode mode, int frame, float flick)
{
    CrtCache &c = g_cache;
    const int w = c.w, h = c.h, tw = c.tiles_x;
    const bool color = mode == DisplayMode::CrtColor;
    Ring ring{sc.planes.data(), sc.zero.data(), sc.dirty.data(), color ? 3 : 1};
    const int reach = color ? 5 : 3;
    // The slots may hold rows from another band: forget them (clears only what was written).
    for (int y = y0 - reach; y < y0 + reach; ++y) {
        if (y >= 0 && y < h) load_row(ring, src, src_stride, y);
    }
    for (int y = y0; y < y1; ++y) {
        if (y + reach < h) load_row(ring, src, src_stride, y + reach);
        const std::uint8_t *live = c.live.data() + size_t(y / kT) * size_t(tw);
        std::uint32_t *out = c.out.data() + size_t(y) * size_t(w);
        for (int tx = 0; tx < tw;) {
            if (!live[tx]) {
                ++tx;
                continue;
            }
            int te = tx;
            while (te < tw && live[te]) ++te;
            const int xa = tx * kT, xb = std::min(w, te * kT);
            if (color)
                filter_color_span(ring, y, xa, xb, flick, out + xa);
            else
                filter_bw_span(ring, y, xa, xb, frame, flick, out + xa);
            tx = te;
        }
    }
}

// Write the finished frame: filtered tiles from the output buffer, and the empty screen
// everywhere else (colour: a template; B&W: just grain on the lift).
void finish_rows(std::uint8_t *dst, int stride, int y0, int y1, DisplayMode mode, int frame, float flick)
{
    const CrtCache &c = g_cache;
    const int w = c.w, tw = c.tiles_x;
    for (int y = y0; y < y1; ++y) {
        std::uint32_t *d = reinterpret_cast<std::uint32_t *>(dst + size_t(y) * size_t(stride));
        const std::uint32_t *filtered = c.out.data() + size_t(y) * size_t(w);
        const std::uint8_t *live = c.live.data() + size_t(y / kT) * size_t(tw);
        const size_t row = size_t(y) * size_t(w);
        const std::uint32_t n0 = grain_row_const(y, frame);
        for (int tx = 0; tx < tw;) {
            int te = tx;
            const bool is_live = live[tx] != 0;
            while (te < tw && (live[te] != 0) == is_live) ++te;
            const int xa = tx * kT, xb = std::min(w, te * kT);
            if (is_live) {
                std::memcpy(d + xa, filtered + xa, size_t(xb - xa) * 4);
            } else if (mode == DisplayMode::CrtColor) {
                std::memcpy(d + xa, c.empty_color.data() + row + size_t(xa), size_t(xb - xa) * 4);
            } else {
                const float *sc = c.bw_scale.data() + row, *bs = c.bw_base.data() + row;
                const std::uint32_t *xh = c.xhash.data();
                int x = xa;
#if defined(__SSE2__)
                {
                    const __m128i vn0 = _mm_set1_epi32(int(n0));
                    const __m128 half = _mm_set1_ps(0.5f), k = _mm_set1_ps(0.05f * flick);
                    for (; x + 4 <= xb; x += 4) {
                        const __m128 v = _mm_add_ps(_mm_mul_ps(_mm_mul_ps(_mm_sub_ps(grain4(xh + x, vn0), half), k), _mm_loadu_ps(sc + x)), _mm_loadu_ps(bs + x));
                        const __m128i e = byte4(v);
                        const __m128i px = _mm_or_si128(_mm_set1_epi32(int(0xFF000000u)), _mm_or_si128(_mm_slli_epi32(e, 16), _mm_or_si128(_mm_slli_epi32(e, 8), e)));
                        _mm_storeu_si128(reinterpret_cast<__m128i *>(d + x), px);
                    }
                }
#endif
                for (; x < xb; ++x) {
                    const float v = (grain_at(xh[x], n0) - 0.5f) * 0.05f * flick * sc[x] + bs[x];
                    const std::uint32_t e = to_byte(v);
                    d[x] = 0xFF000000u | (e << 16) | (e << 8) | e;
                }
            }
            tx = te;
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
    Pool &p = pool();
    const bool color = mode == DisplayMode::CrtColor;
    ensure_cache(width, height, p.size(), color ? 3 : 1);
    if (color)
        ensure_color_tables();
    else
        ensure_bw_tables();
    CrtCache &c = g_cache;
    const int wrapped = frame - 4096 * (frame / 4096);
    const float flick = flicker ? 1.0f + (lv_hash(float(wrapped) * 0.37f) - 0.5f) * (color ? 0.045f : 0.10f) : 1.0f;

    const int occ_tasks = (c.tiles_y + 3) / 4;
    p.run(occ_tasks, [&](int t, int) { occupancy_rows(data, stride, t * 4, std::min(c.tiles_y, t * 4 + 4)); });
    classify_tiles();
    const int bands = (height + kBand - 1) / kBand;
    p.run(bands, [&](int b, int worker) { filter_band(c.scratch[size_t(worker)], data, stride, b * kBand, std::min(height, (b + 1) * kBand), mode, wrapped, flick); });
    p.run(bands, [&](int b, int) { finish_rows(data, stride, b * kBand, std::min(height, (b + 1) * kBand), mode, wrapped, flick); });
}

RenderSize render_size(int pw, int ph, DisplayMode mode, bool full_res)
{
    RenderSize r;
    r.w = std::max(1, pw);
    r.h = std::max(1, ph);
    if (mode == DisplayMode::Vector || full_res) return r;
    while (long(r.w / r.div) * long(r.h / r.div) > kCrtMaxPixels) ++r.div;
    r.w = std::max(1, r.w / r.div);
    r.h = std::max(1, r.h / r.div);
    return r;
}

int parallel_size() { return pool().size(); }

void parallel_for(int tasks, const std::function<void(int)> &fn)
{
    pool().run(tasks, [&](int t, int) { fn(t); });
}

void parallel_for_worker(int tasks, const std::function<void(int, int)> &fn)
{
    pool().run(tasks, fn);
}

}  // namespace space

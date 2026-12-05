// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Bryan Lunduke
// See COPYING.
//
// Optional full-screen CRT post-process, ported from the Lunduke Video
// mpv shaders (crt-color.glsl and crt-bw.glsl). This is a procedural
// filter over the already-drawn vector frame: no image assets are loaded,
// so it stays within the game's 100% vector rule. Default is off (Vector).

#pragma once

#include <cstdint>
#include <functional>
#include <string>

namespace space {

enum class DisplayMode { Vector = 0, CrtColor = 1, CrtBw = 2 };

const char *display_label(DisplayMode mode);  // "Vector", "CRT Color TV", "CRT B&W TV"
const char *display_id(DisplayMode mode);     // "vector", "crt-color", "crt-bw"

// The size the frame is painted at for a window of pw x ph pixels. The CRT
// filter is per pixel, so on very large displays (4K and up) the CRT modes
// paint at an integer fraction of the window, at most kCrtMaxPixels, and the
// GPU scales the picture up (a TV is soft anyway; vector mode stays sharp at
// full size). full_res forces the window size.
inline constexpr long kCrtMaxPixels = 2560L * 1600L;
struct RenderSize {
    int w = 1, h = 1, div = 1;
};
RenderSize render_size(int pw, int ph, DisplayMode mode, bool full_res = false);
DisplayMode parse_display(const std::string &id);
DisplayMode cycle_display_mode(DisplayMode mode, int dir = 1);

// Apply the filter in place to a CAIRO_FORMAT_ARGB32 buffer (native-endian
// 0xAARRGGBB). Vector is a no-op. `frame` drives the per-frame flicker and
// the B&W grain, matching Lunduke Video's FRAME uniform (wrapped at 4096).
// `flicker` false holds the brightness steady (the accessibility setting).
void crt_apply(std::uint8_t *data, int stride, int width, int height, DisplayMode mode, int frame, bool flicker = true);

// The CRT worker pool, shared with the line renderer: run fn(i) for i in
// [0, tasks) across the pool (the caller's thread joins in).
// parallel_for_worker also passes the worker index, in [0, parallel_size()),
// 0 being the caller's thread, so callers can keep per-worker scratch in a
// plain array of kMaxParallel instead of thread_local (thread_local objects
// with destructors need __cxa_thread_atexit, which the Windows runtime under
// Wine does not provide).
constexpr int kMaxParallel = 8;
int parallel_size();
void parallel_for(int tasks, const std::function<void(int)> &fn);
void parallel_for_worker(int tasks, const std::function<void(int, int)> &fn);

}  // namespace space

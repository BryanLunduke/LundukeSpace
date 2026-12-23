// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Bryan Lunduke
// See COPYING.
//
// Paints the App with cairo: wireframe models, stroke-font text and a
// procedural glow (each line is stroked wide and faint, then thin and
// bright, added together). Nothing is loaded from image files.

#pragma once

#include "app.hpp"

#include <cairo.h>

#include <cstdint>
#include <vector>

namespace space {

// Phosphor afterglow: the previous frame fades under the new one, so fast
// shots and ships leave a short trail like a real vector tube. The caller
// keeps one of these alive across frames (it only holds the last picture).
class Afterglow {
public:
    explicit Afterglow(double tau_seconds = 0.055) : tau_(tau_seconds) {}
    // data: ARGB32 pixels of the freshly drawn frame; blended in place.
    void apply(std::uint8_t *data, int stride, int width, int height, double dt);
    void reset() { prev_.clear(); }
    double tau() const { return tau_; }

private:
    double tau_;
    int w_ = 0, h_ = 0;
    std::vector<std::uint8_t> prev_;
};

struct DrawOptions {
    bool glow = true;
    double time = 0.0;  // seconds, for blinking and spinning title art
    int frame = 0;      // presented-frame index for flicker, jitter, CRT grain
    double dt = 1.0 / 60.0;  // seconds since the previous painted frame (afterglow)
    bool motion = true;      // screen shake, flicker, beam jitter (draw_app takes it from the App)
    bool beam = true;        // XY beam look: long spans thinner and dimmer, hot dots where the beam stops
    bool tips = true;        // first-crate tips (off in the attract demo)
    bool threat = true;      // THREAT HUD: incoming-shot chevrons and nose-target brackets (draw_app takes it from the App)
    bool hit_stop = false;   // micro hit-stop: brighter beam for the draw-only hold
    Afterglow *afterglow = nullptr;  // optional trail state, kept by the caller
    // How far through the next fixed step this frame falls (FramePacer::alpha);
    // below 1, a running game is drawn posed between its last two steps.
    double lerp = 1.0;
};

void draw_app(cairo_t *cr, int width_px, int height_px, const App &app, const DrawOptions &opt);

// Pieces, exposed for tests and the window icon.
void draw_game(cairo_t *cr, int width_px, int height_px, const Game &g, const DrawOptions &opt, bool hud);
void draw_icon(cairo_t *cr, int size_px);
// XY beam length class of a segment on screen: 0 short (the beam dwells,
// drawn hotter), 1 mid, 2 long (fast, thinner and dimmer).
int beam_class(double dx_px, double dy_px, double unit_px);

}  // namespace space

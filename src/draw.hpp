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

namespace space {

struct DrawOptions {
    bool glow = true;
    double time = 0.0;  // seconds, for blinking and spinning title art
    int frame = 0;      // presented-frame index for the CRT flicker / grain
};

void draw_app(cairo_t *cr, int width_px, int height_px, const App &app, const DrawOptions &opt);

// Pieces, exposed for tests and the window icon.
void draw_game(cairo_t *cr, int width_px, int height_px, const Game &g, const DrawOptions &opt, bool hud);
void draw_icon(cairo_t *cr, int size_px);

}  // namespace space

// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Bryan Lunduke
// See COPYING.
//
// Lunduke Space's own vector stroke font. Each glyph is a few polylines on a
// 4 x 6 grid (y grows down). Text, the score and every label are drawn from
// these strokes; there are no font files or glyph bitmaps.

#pragma once

#include <string>
#include <vector>

namespace space {

struct FontStroke {
    std::vector<std::pair<double, double>> pts;
};

inline constexpr double kGlyphW = 4.0;
inline constexpr double kGlyphH = 6.0;
inline constexpr double kGlyphAdvance = 6.0;

// Strokes for one character (upper-cased). Unknown characters return empty.
const std::vector<FontStroke> &glyph(char c);
bool has_glyph(char c);

// Width of a string in glyph units (multiply by size / kGlyphH).
double text_units(const std::string &s);

struct TextSeg {
    double x0, y0, x1, y1;
};

// Line segments for a string, top-left at (x, y), cap height `size`.
void text_segments(const std::string &s, double x, double y, double size, std::vector<TextSeg> &out);

}  // namespace space

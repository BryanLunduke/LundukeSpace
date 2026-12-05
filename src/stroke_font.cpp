// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Bryan Lunduke
// See COPYING.

#include "stroke_font.hpp"

#include <array>
#include <cctype>
#include <cstdlib>
#include <sstream>

namespace space {

namespace {
struct Def {
    char c;
    const char *strokes;  // "x y,x y,...|x y,..."
};

// Designed for Lunduke Space: square, even-weight vector capitals.
const Def kDefs[] = {
    {'A', "0 6,0 2,2 0,4 2,4 6|0 4,4 4"},
    {'B', "0 6,0 0,3 0,4 1,4 2,3 3,0 3|3 3,4 4,4 5,3 6,0 6"},
    {'C', "4 0,0 0,0 6,4 6"},
    {'D', "0 0,0 6,2 6,4 4,4 2,2 0,0 0"},
    {'E', "4 0,0 0,0 6,4 6|0 3,3 3"},
    {'F', "4 0,0 0,0 6|0 3,3 3"},
    {'G', "4 1,4 0,0 0,0 6,4 6,4 3,2 3"},
    {'H', "0 0,0 6|4 0,4 6|0 3,4 3"},
    {'I', "0 0,4 0|2 0,2 6|0 6,4 6"},
    {'J', "4 0,4 6,1 6,0 5,0 4"},
    {'K', "0 0,0 6|4 0,0 3,4 6"},
    {'L', "0 0,0 6,4 6"},
    {'M', "0 6,0 0,2 2,4 0,4 6"},
    {'N', "0 6,0 0,4 6,4 0"},
    {'O', "0 0,4 0,4 6,0 6,0 0"},
    {'P', "0 6,0 0,4 0,4 3,0 3"},
    {'Q', "0 0,4 0,4 4,2 6,0 6,0 0|2 4,4 6"},
    {'R', "0 6,0 0,4 0,4 3,0 3|1 3,4 6"},
    {'S', "4 1,3 0,1 0,0 1,0 2,4 4,4 5,3 6,1 6,0 5"},
    {'T', "0 0,4 0|2 0,2 6"},
    {'U', "0 0,0 6,4 6,4 0"},
    {'V', "0 0,2 6,4 0"},
    {'W', "0 0,0 6,2 4,4 6,4 0"},
    {'X', "0 0,4 6|4 0,0 6"},
    {'Y', "0 0,2 2,4 0|2 2,2 6"},
    {'Z', "0 0,4 0,0 6,4 6"},
    {'0', "0 0,4 0,4 6,0 6,0 0|4 0,0 6"},
    {'1', "1 1,2 0,2 6|1 6,3 6"},
    {'2', "0 0,4 0,4 3,0 3,0 6,4 6"},
    {'3', "0 0,4 0,4 6,0 6|1 3,4 3"},
    {'4', "0 0,0 3,4 3|4 0,4 6"},
    {'5', "4 0,0 0,0 3,4 3,4 6,0 6"},
    {'6', "4 0,0 0,0 6,4 6,4 3,0 3"},
    {'7', "0 0,4 0,1 6"},
    {'8', "0 0,4 0,4 6,0 6,0 0|0 3,4 3"},
    {'9', "4 3,0 3,0 0,4 0,4 6,0 6"},
    {'.', "2 5.4,2 6"},
    {',', "2 5,1.4 7"},
    {'-', "1 3,3 3"},
    {'_', "0 6,4 6"},
    {':', "2 1.4,2 2|2 4,2 4.6"},
    {'!', "2 0,2 4|2 5.4,2 6"},
    {'?', "0 1,0 0,4 0,4 3,2 3,2 4|2 5.4,2 6"},
    {'/', "0 6,4 0"},
    {'\'', "2 0,2 1.6"},
    {'"', "1 0,1 1.6|3 0,3 1.6"},
    {'(', "3 0,1 2,1 4,3 6"},
    {')', "1 0,3 2,3 4,1 6"},
    {'<', "4 0,0 3,4 6"},
    {'>', "0 0,4 3,0 6"},
    {'=', "0 2,4 2|0 4,4 4"},
    {'+', "2 1,2 5|0 3,4 3"},
    {'*', "0 1,4 5|4 1,0 5|2 0,2 6"},
    {'%', "0 6,4 0|0 0,1 0,1 1,0 1,0 0|3 5,4 5,4 6,3 6,3 5"},
    {'#', "1 0,1 6|3 0,3 6|0 2,4 2|0 4,4 4"},
    {'^', "0 2,2 0,4 2"},
    // Ampersand (for "CRT B&W TV"): the square top loop, the crossing leg and the tail.
    {'&', "4 6,1 2,1 0,3 0,3 2,0 4,0 6,2 6,4 4"},
};

std::vector<FontStroke> parse(const char *spec)
{
    std::vector<FontStroke> out;
    std::string s(spec);
    std::stringstream strokes(s);
    std::string stroke;
    while (std::getline(strokes, stroke, '|')) {
        FontStroke fs;
        std::stringstream pts(stroke);
        std::string pt;
        while (std::getline(pts, pt, ',')) {
            char *end = nullptr;
            const double x = std::strtod(pt.c_str(), &end);
            const double y = std::strtod(end, nullptr);
            fs.pts.push_back({x, y});
        }
        if (fs.pts.size() >= 2) out.push_back(fs);
    }
    return out;
}

const std::array<std::vector<FontStroke>, 128> &table()
{
    static const std::array<std::vector<FontStroke>, 128> t = [] {
        std::array<std::vector<FontStroke>, 128> a{};
        for (const auto &d : kDefs) a[size_t(d.c)] = parse(d.strokes);
        return a;
    }();
    return t;
}
}  // namespace

const std::vector<FontStroke> &glyph(char c)
{
    static const std::vector<FontStroke> none;
    const unsigned char u = static_cast<unsigned char>(std::toupper(static_cast<unsigned char>(c)));
    if (u >= 128) return none;
    return table()[u];
}

bool has_glyph(char c) { return c == ' ' || !glyph(c).empty(); }

double text_units(const std::string &s)
{
    if (s.empty()) return 0.0;
    return s.size() * kGlyphAdvance - (kGlyphAdvance - kGlyphW);
}

void text_segments(const std::string &s, double x, double y, double size, std::vector<TextSeg> &out)
{
    const double k = size / kGlyphH;
    double pen = x;
    for (char c : s) {
        for (const auto &st : glyph(c)) {
            for (size_t i = 1; i < st.pts.size(); ++i) {
                out.push_back({pen + st.pts[i - 1].first * k, y + st.pts[i - 1].second * k, pen + st.pts[i].first * k,
                               y + st.pts[i].second * k});
            }
        }
        pen += kGlyphAdvance * k;
    }
}

}  // namespace space

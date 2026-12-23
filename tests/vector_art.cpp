// SPDX-License-Identifier: GPL-3.0-or-later
// Stroke font and wireframe models.
#include "check.hpp"
#include "models.hpp"
#include "stroke_font.hpp"

#include <algorithm>
#include <set>

using namespace space;

TEST(font_covers_letters_digits_and_ui_punctuation)
{
    for (char c = 'A'; c <= 'Z'; ++c) CHECK(!glyph(c).empty());
    for (char c = '0'; c <= '9'; ++c) CHECK(!glyph(c).empty());
    for (char c : std::string(".,-:!?/()<>+%^")) CHECK(!glyph(c).empty());
    CHECK(glyph('a').size() == glyph('A').size());  // lower case maps to capitals
    CHECK(has_glyph(' '));
    CHECK(!has_glyph('~'));
}

TEST(font_strokes_stay_in_cell)
{
    for (int c = 32; c < 127; ++c) {
        for (const auto &st : glyph(char(c))) {
            CHECK(st.pts.size() >= 2);
            for (const auto &p : st.pts) {
                CHECK(p.first >= 0 && p.first <= kGlyphW);
                CHECK(p.second >= 0 && p.second <= kGlyphH + 1.0);
            }
        }
    }
}

TEST(similar_glyphs_differ)
{
    auto sig = [](char c) {
        std::vector<double> v;
        for (const auto &st : glyph(c)) {
            for (const auto &p : st.pts) {
                v.push_back(p.first);
                v.push_back(p.second);
            }
        }
        return v;
    };
    CHECK(sig('O') != sig('0'));
    CHECK(sig('S') != sig('5'));
    CHECK(sig('I') != sig('1'));
    CHECK(sig('B') != sig('8'));
}

TEST(text_layout)
{
    CHECK_NEAR(text_units("A"), 4, 1e-9);
    CHECK_NEAR(text_units("AB"), 10, 1e-9);
    std::vector<TextSeg> segs;
    text_segments("SCORE", 0, 0, 12, segs);
    CHECK(segs.size() > 10);
    double maxx = 0;
    for (const auto &s : segs) maxx = std::max({maxx, s.x0, s.x1});
    CHECK_NEAR(maxx, text_units("SCORE") * 2.0, 1e-9);
}

TEST(models_are_valid_line_art)
{
    const Kind kinds[] = {Kind::Cube, Kind::Frame, Kind::Spiker, Kind::Shard, Kind::Hex,
                          Kind::Dart, Kind::Gyro,  Kind::Prism,  Kind::Crate, Kind::Tether};
    for (Kind k : kinds) {
        const Model &m = enemy_model(k);
        CHECK(m.edges.size() >= 4);
        for (const auto &e : m.edges) {
            CHECK(e.a >= 0 && e.a < int(m.verts.size()) && e.b >= 0 && e.b < int(m.verts.size()) && e.a != e.b);
            CHECK(e.color >= 0 && e.color < kPalCount);
        }
        for (const auto &v : m.verts) CHECK(v.x * v.x + v.y * v.y + v.z * v.z <= 1.25 * 1.25 + 1e-9);
    }
    CHECK(enemy_model(Kind::Cube).edges.size() == 12);
}

TEST(model_colours_match_the_look)
{
    auto colours = [](const Model &m) {
        std::set<int> s;
        for (const auto &e : m.edges) s.insert(e.color);
        return s;
    };
    CHECK(colours(enemy_model(Kind::Cube)) == std::set<int>{kWhite});
    CHECK(colours(enemy_model(Kind::Spiker)) == std::set<int>{kGreen});
    CHECK((colours(enemy_model(Kind::Gyro)) == std::set<int>{kGreen, kRed, kBlue}));
    CHECK((colours(enemy_model(Kind::Hex)) == std::set<int>{kCyan, kRed}));
    CHECK((colours(enemy_model(Kind::Frame)) == std::set<int>{kYellow, kRed}));
    CHECK((colours(enemy_model(Kind::Prism)) == std::set<int>{kGreen, kRed}));
    CHECK((colours(enemy_model(Kind::Crate)) == std::set<int>{kRed, kWhite}));
    CHECK((colours(enemy_model(Kind::Tether)) == std::set<int>{kCyan, kWhite}));
    CHECK(colours(ship_model(ShipModel::Kestrel)) == std::set<int>{kGreen});
    CHECK(colours(ship_model(ShipModel::LifeIcon)) == std::set<int>{kGreen});
}

TEST(projection_scales_and_moves)
{
    std::vector<Seg2> segs;
    project(enemy_model(Kind::Hex), 0, 0, 0, 10, 100, 200, segs);
    CHECK(segs.size() == enemy_model(Kind::Hex).edges.size());
    for (const auto &s : segs) {
        CHECK(std::fabs(s.x0 - 100) <= 10.5 && std::fabs(s.y0 - 200) <= 10.5);
    }
}

TEST_MAIN()

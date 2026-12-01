// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Bryan Lunduke
// See COPYING.
//
// Small 2D vector math and the wrap-around (torus) helpers the playfield uses.

#pragma once

#include <cmath>
#include <cstdint>

namespace space {

struct Vec2 {
    double x = 0.0;
    double y = 0.0;
};

inline Vec2 operator+(Vec2 a, Vec2 b) { return {a.x + b.x, a.y + b.y}; }
inline Vec2 operator-(Vec2 a, Vec2 b) { return {a.x - b.x, a.y - b.y}; }
inline Vec2 operator*(Vec2 a, double s) { return {a.x * s, a.y * s}; }
inline double dot(Vec2 a, Vec2 b) { return a.x * b.x + a.y * b.y; }
inline double length(Vec2 a) { return std::sqrt(dot(a, a)); }
inline Vec2 from_angle(double a) { return {std::cos(a), std::sin(a)}; }
inline Vec2 rotate(Vec2 v, double a)
{
    const double c = std::cos(a), s = std::sin(a);
    return {v.x * c - v.y * s, v.x * s + v.y * c};
}

// Wrap one coordinate into [0, size).
inline double wrap_coord(double v, double size)
{
    if (size <= 0.0) {
        return v;
    }
    v = std::fmod(v, size);
    if (v < 0.0) {
        v += size;
    }
    if (v >= size) {
        v -= size;
    }
    return v;
}

inline Vec2 wrap_point(Vec2 p, double w, double h) { return {wrap_coord(p.x, w), wrap_coord(p.y, h)}; }

// Shortest vector from a to b on a w x h torus.
inline Vec2 torus_delta(Vec2 a, Vec2 b, double w, double h)
{
    Vec2 d = b - a;
    if (d.x > w * 0.5) d.x -= w;
    if (d.x < -w * 0.5) d.x += w;
    if (d.y > h * 0.5) d.y -= h;
    if (d.y < -h * 0.5) d.y += h;
    return d;
}

inline double torus_distance(Vec2 a, Vec2 b, double w, double h) { return length(torus_delta(a, b, w, h)); }

inline bool circles_touch(Vec2 a, double ra, Vec2 b, double rb, double w, double h)
{
    const Vec2 d = torus_delta(a, b, w, h);
    const double r = ra + rb;
    return dot(d, d) < r * r;
}

// Does a point moving from p0 by step pass within r of centre c (torus)?
// Used for fast bullets so they cannot skip over a small target.
inline bool swept_hit(Vec2 p0, Vec2 step, Vec2 c, double r, double w, double h)
{
    const Vec2 rel = torus_delta(p0, c, w, h);  // centre relative to p0
    const double len2 = dot(step, step);
    double t = 0.0;
    if (len2 > 1e-12) {
        t = dot(rel, step) / len2;
        if (t < 0.0) t = 0.0;
        if (t > 1.0) t = 1.0;
    }
    const Vec2 closest = step * t;
    const Vec2 d = rel - closest;
    return dot(d, d) < r * r;
}

// Deterministic xorshift generator so tests and the attract demo repeat.
class Rng {
public:
    explicit Rng(uint64_t seed = 0x5eed1982ULL) : s_(seed ? seed : 0x9e3779b97f4a7c15ULL) {}
    uint64_t next()
    {
        s_ ^= s_ << 13;
        s_ ^= s_ >> 7;
        s_ ^= s_ << 17;
        return s_;
    }
    double unit() { return (next() >> 11) * (1.0 / 9007199254740992.0); }
    double range(double lo, double hi) { return lo + (hi - lo) * unit(); }
    int below(int n) { return n <= 0 ? 0 : int(next() % uint64_t(n)); }

private:
    uint64_t s_;
};

}  // namespace space

// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Bryan Lunduke
// See COPYING.

#include "hitshape.hpp"

#include "models.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace space {

namespace {

// A closed polygon of up to kMaxModelVerts corners, on the stack.
struct Poly {
    std::array<Vec2, kMaxModelVerts> p;
    int n = 0;
};

double cross(Vec2 o, Vec2 a, Vec2 b) { return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x); }

double point_segment(Vec2 p, Vec2 a, Vec2 b)
{
    const Vec2 ab = b - a;
    const double l2 = dot(ab, ab);
    double t = l2 > 1e-12 ? dot(p - a, ab) / l2 : 0.0;
    t = std::clamp(t, 0.0, 1.0);
    return length(p - (a + ab * t));
}

bool segments_cross(Vec2 a, Vec2 b, Vec2 c, Vec2 d)
{
    const double d1 = cross(a, b, c), d2 = cross(a, b, d), d3 = cross(c, d, a), d4 = cross(c, d, b);
    return ((d1 > 0) != (d2 > 0)) && ((d3 > 0) != (d4 > 0));
}

double segment_segment(Vec2 a, Vec2 b, Vec2 c, Vec2 d)
{
    if (segments_cross(a, b, c, d)) return 0.0;
    return std::min(std::min(point_segment(a, c, d), point_segment(b, c, d)), std::min(point_segment(c, a, b), point_segment(d, a, b)));
}

bool inside(const Poly &q, Vec2 p)
{
    bool in = false;
    for (int i = 0, j = q.n - 1; i < q.n; j = i++) {
        const Vec2 a = q.p[size_t(i)], b = q.p[size_t(j)];
        if ((a.y > p.y) != (b.y > p.y) && p.x < (b.x - a.x) * (p.y - a.y) / (b.y - a.y) + a.x) in = !in;
    }
    return in;
}

double poly_point(const Poly &q, Vec2 p)
{
    if (q.n >= 3 && inside(q, p)) return 0.0;
    double best = 1e18;
    for (int i = 0, j = q.n - 1; i < q.n; j = i++) best = std::min(best, point_segment(p, q.p[size_t(j)], q.p[size_t(i)]));
    return best;
}

double poly_segment(const Poly &q, Vec2 a, Vec2 b)
{
    if (q.n >= 3 && (inside(q, a) || inside(q, b))) return 0.0;
    double best = 1e18;
    for (int i = 0, j = q.n - 1; i < q.n; j = i++) best = std::min(best, segment_segment(a, b, q.p[size_t(j)], q.p[size_t(i)]));
    return best;
}

double poly_poly(const Poly &a, const Poly &b)
{
    if (a.n >= 3 && b.n >= 1 && inside(a, b.p[0])) return 0.0;
    if (b.n >= 3 && a.n >= 1 && inside(b, a.p[0])) return 0.0;
    double best = 1e18;
    for (int i = 0, j = a.n - 1; i < a.n; j = i++)
        for (int k = 0, l = b.n - 1; k < b.n; l = k++) best = std::min(best, segment_segment(a.p[size_t(j)], a.p[size_t(i)], b.p[size_t(l)], b.p[size_t(k)]));
    return best;
}

// Andrew's monotone chain over the projected corners.
void hull(const double *px, const double *py, int n, Poly &out)
{
    std::array<Vec2, kMaxModelVerts> pts;
    for (int i = 0; i < n; ++i) pts[size_t(i)] = {px[i], py[i]};
    std::sort(pts.begin(), pts.begin() + n, [](Vec2 a, Vec2 b) { return a.x < b.x || (a.x == b.x && a.y < b.y); });
    std::array<Vec2, 2 * kMaxModelVerts> h;
    int k = 0;
    for (int i = 0; i < n; ++i) {
        while (k >= 2 && cross(h[size_t(k - 2)], h[size_t(k - 1)], pts[size_t(i)]) <= 0) --k;
        h[size_t(k++)] = pts[size_t(i)];
    }
    for (int i = n - 2, t = k + 1; i >= 0; --i) {
        while (k >= t && cross(h[size_t(k - 2)], h[size_t(k - 1)], pts[size_t(i)]) <= 0) --k;
        h[size_t(k++)] = pts[size_t(i)];
    }
    out.n = std::min(std::max(0, k - 1), kMaxModelVerts);
    for (int i = 0; i < out.n; ++i) out.p[size_t(i)] = h[size_t(i)];
}

// Points of the star outline: the Spiker and the Shard are built as one ring
// of 2 x spikes alternating tips and notches, first in the model.
int star_points(Kind k) { return k == Kind::Spiker ? 18 : k == Kind::Shard ? 10 : 0; }

void enemy_poly(const Enemy &e, Poly &out)
{
    double rx = 0, ry = 0;
    enemy_pose(e, &rx, &ry);
    double px[kMaxModelVerts], py[kMaxModelVerts];
    const int n = project_points(enemy_model(e.kind), rx, ry, e.rz, e.radius, 0.0, 0.0, px, py, kMaxModelVerts);
    const int star = star_points(e.kind);
    if (star > 0 && star <= n) {
        out.n = star;
        for (int i = 0; i < star; ++i) out.p[size_t(i)] = {px[i], py[i]};
        return;
    }
    hull(px, py, n, out);
}

void ship_poly(double angle, Poly &out)
{
    double px[kMaxModelVerts], py[kMaxModelVerts];
    project_points(ship_model(ShipModel::Kestrel), 0, 0, angle, kShipDrawScale, 0.0, 0.0, px, py, kMaxModelVerts);
    // The arrowhead's outer outline is its first six corners (nose, wing, notch, tail, notch, wing).
    out.n = 6;
    for (int i = 0; i < 6; ++i) out.p[size_t(i)] = {px[i], py[i]};
}

}  // namespace

bool shaped_kind(Kind k) { return k != Kind::Core && k != Kind::Pod && k != Kind::Crate; }

double shape_bound(const Enemy &e)
{
    if (!shaped_kind(e.kind)) return e.radius;
    // The farthest corner of the unit model, swollen by the most the
    // perspective can add (1 / (1 - 0.22 r)).
    static const std::array<double, kKindCount> reach = [] {
        std::array<double, kKindCount> r{};
        for (int k = 0; k < kKindCount; ++k) {
            double m = 0.0;
            for (const V3 &v : enemy_model(Kind(k)).verts) m = std::max(m, std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z));
            r[size_t(k)] = m / std::max(0.1, 1.0 - 0.22 * m);
        }
        return r;
    }();
    return e.radius * reach[size_t(e.kind)];
}

double enemy_point_distance(const Enemy &e, Vec2 p)
{
    if (!shaped_kind(e.kind)) return std::max(0.0, length(p) - e.radius);
    Poly q;
    enemy_poly(e, q);
    return poly_point(q, p);
}

double enemy_segment_distance(const Enemy &e, Vec2 a, Vec2 b)
{
    if (!shaped_kind(e.kind)) return std::max(0.0, point_segment({0, 0}, a, b) - e.radius);
    Poly q;
    enemy_poly(e, q);
    return poly_segment(q, a, b);
}

double ship_point_distance(double angle, Vec2 p)
{
    Poly s;
    ship_poly(angle, s);
    return poly_point(s, p);
}

double ship_segment_distance(double angle, Vec2 a, Vec2 b)
{
    Poly s;
    ship_poly(angle, s);
    return poly_segment(s, a, b);
}

double ship_enemy_gap(double angle, const Enemy &e, Vec2 at)
{
    Poly s;
    ship_poly(angle, s);
    if (!shaped_kind(e.kind)) return std::max(0.0, poly_point(s, at) - e.radius);
    Poly q;
    enemy_poly(e, q);
    for (int i = 0; i < q.n; ++i) q.p[size_t(i)] = q.p[size_t(i)] + at;
    return poly_poly(s, q);
}

}  // namespace space

// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Bryan Lunduke
// See COPYING.

#include "models.hpp"

#include <cmath>

namespace space {

namespace {
constexpr double kPi = 3.14159265358979323846;

void ring(Model &m, int n, double r, double z, int color, double phase = 0.0, bool close = true)
{
    const int base = int(m.verts.size());
    for (int i = 0; i < n; ++i) {
        const double a = phase + 2 * kPi * i / n;
        m.verts.push_back({std::cos(a) * r, std::sin(a) * r, z});
    }
    for (int i = 0; i < (close ? n : n - 1); ++i) m.edges.push_back({base + i, base + (i + 1) % n, color});
}

int vert(Model &m, double x, double y, double z)
{
    m.verts.push_back({x, y, z});
    return int(m.verts.size()) - 1;
}

// White box: a plain unit cube, with a small inner cube on one face so the
// tumble reads clearly.
Model make_cube()
{
    Model m;
    const double s = 0.62;
    for (int i = 0; i < 8; ++i) m.verts.push_back({(i & 1) ? s : -s, (i & 2) ? s : -s, (i & 4) ? s : -s});
    const int e[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
    for (auto &p : e) m.edges.push_back({p[0], p[1], kWhite});
    return m;
}

// Open frame: a yellow outer rectangle, a red inner rectangle set back,
// joined at the corners.
Model make_frame()
{
    Model m;
    const double ox = 1.0, oy = 0.55, ix = 0.66, iy = 0.3;
    int o[4], in[4];
    const double sx[4] = {-1, 1, 1, -1}, sy[4] = {-1, -1, 1, 1};
    for (int i = 0; i < 4; ++i) o[i] = vert(m, sx[i] * ox, sy[i] * oy, 0.12);
    for (int i = 0; i < 4; ++i) in[i] = vert(m, sx[i] * ix, sy[i] * iy, -0.18);
    for (int i = 0; i < 4; ++i) {
        m.edges.push_back({o[i], o[(i + 1) % 4], kYellow});
        m.edges.push_back({in[i], in[(i + 1) % 4], kRed});
        m.edges.push_back({o[i], in[i], kYellow});
    }
    return m;
}

// Spiker: a green sun with nine uneven spikes and a small core ring.
Model make_spiker(int spikes, double inner, double outer)
{
    Model m;
    const int base = int(m.verts.size());
    const int n = spikes * 2;
    for (int i = 0; i < n; ++i) {
        const double a = 2 * kPi * i / n;
        const double r = (i % 2 == 0) ? outer * (i % 4 == 0 ? 1.0 : 0.82) : inner;
        m.verts.push_back({std::cos(a) * r, std::sin(a) * r, (i % 2 == 0) ? 0.15 : -0.05});
    }
    for (int i = 0; i < n; ++i) m.edges.push_back({base + i, base + (i + 1) % n, kGreen});
    ring(m, 6, inner * 0.45, 0.0, kGreen, kPi / 6);
    return m;
}

// Hex: a cyan hexagon with a red triangle inside.
Model make_hex()
{
    Model m;
    ring(m, 6, 1.0, 0.0, kCyan, kPi / 6);
    ring(m, 3, 0.62, 0.0, kRed, -kPi / 2);
    // Three short cyan ticks from the triangle tips to the rim.
    const int tip0 = 6;
    for (int i = 0; i < 3; ++i) {
        const double a = -kPi / 2 + 2 * kPi * i / 3;
        const int t = vert(m, std::cos(a) * 0.86, std::sin(a) * 0.86, 0.0);
        m.edges.push_back({tip0 + i, t, kCyan});
    }
    return m;
}

// Dart: a red arrowhead with a white keel line.
Model make_dart()
{
    Model m;
    const int nose = vert(m, 1.0, 0, 0), l = vert(m, -0.8, 0.7, 0), back = vert(m, -0.35, 0, 0.2), r = vert(m, -0.8, -0.7, 0);
    m.edges.push_back({nose, l, kRed});
    m.edges.push_back({l, back, kRed});
    m.edges.push_back({back, r, kRed});
    m.edges.push_back({r, nose, kRed});
    m.edges.push_back({nose, back, kWhite});
    return m;
}

// Gyro: eight bent spokes in blue, red and green around a hub, inside a
// blue rim that tilts as it spins.
Model make_gyro()
{
    Model m;
    const int hub = vert(m, 0, 0, 0);
    const int cols[3] = {kBlue, kRed, kGreen};
    for (int i = 0; i < 8; ++i) {
        const double a = 2 * kPi * i / 8;
        const int mid = vert(m, std::cos(a) * 0.5, std::sin(a) * 0.5, 0);
        const int tip = vert(m, std::cos(a + 0.45) * 0.95, std::sin(a + 0.45) * 0.95, 0);
        m.edges.push_back({hub, mid, cols[i % 3]});
        m.edges.push_back({mid, tip, cols[i % 3]});
    }
    ring(m, 12, 0.72, 0.0, kBlue, 0.0, true);
    return m;
}

// Prism: a diamond (two pyramids on a square), green above, red waist.
Model make_prism()
{
    Model m;
    const int top = vert(m, 0, -1.05, 0), bot = vert(m, 0, 1.05, 0);
    int eq[4];
    for (int i = 0; i < 4; ++i) {
        const double a = 2 * kPi * i / 4 + kPi / 4;
        eq[i] = vert(m, std::cos(a) * 0.75, 0, std::sin(a) * 0.75);
    }
    for (int i = 0; i < 4; ++i) {
        m.edges.push_back({eq[i], eq[(i + 1) % 4], kRed});
        m.edges.push_back({top, eq[i], kGreen});
        m.edges.push_back({bot, eq[i], kGreen});
    }
    return m;
}

// Crate: a small red box with a white cross on the front face.
Model make_crate()
{
    Model m;
    const double s = 0.8;
    for (int i = 0; i < 8; ++i) m.verts.push_back({(i & 1) ? s : -s, (i & 2) ? s : -s, (i & 4) ? s * 0.6 : -s * 0.6});
    const int e[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
    for (auto &p : e) m.edges.push_back({p[0], p[1], kRed});
    const int c = vert(m, 0, 0, -s * 0.6);
    const int a = vert(m, -s * 0.6, 0, -s * 0.6), b = vert(m, s * 0.6, 0, -s * 0.6);
    const int u = vert(m, 0, -s * 0.6, -s * 0.6), d = vert(m, 0, s * 0.6, -s * 0.6);
    m.edges.push_back({a, c, kWhite});
    m.edges.push_back({c, b, kWhite});
    m.edges.push_back({u, c, kWhite});
    m.edges.push_back({c, d, kWhite});
    return m;
}

// Kestrel: the green player ship, nose along +x.
Model make_kestrel()
{
    Model m;
    const int nose = vert(m, 1.25, 0, 0), wl = vert(m, -0.85, 0.8, 0), nl = vert(m, -0.45, 0.28, 0);
    const int tail = vert(m, -0.6, 0, 0), nr = vert(m, -0.45, -0.28, 0), wr = vert(m, -0.85, -0.8, 0);
    const int pts[6] = {nose, wl, nl, tail, nr, wr};
    for (int i = 0; i < 6; ++i) m.edges.push_back({pts[i], pts[(i + 1) % 6], kGreen});
    const int c0 = vert(m, 0.45, 0, 0), c1 = vert(m, -0.05, 0.16, 0), c2 = vert(m, -0.05, -0.16, 0);
    m.edges.push_back({c0, c1, kGreen});
    m.edges.push_back({c1, c2, kGreen});
    m.edges.push_back({c2, c0, kGreen});
    return m;
}

// Partner: the red linked ship, a forked hull.
Model make_partner()
{
    Model m;
    const int p0 = vert(m, 1.15, 0.22, 0), p1 = vert(m, -0.8, 0.7, 0), p2 = vert(m, -0.5, 0, 0), p3 = vert(m, -0.8, -0.7, 0),
              p4 = vert(m, 1.15, -0.22, 0), p5 = vert(m, 0.35, 0, 0);
    const int pts[6] = {p0, p1, p2, p3, p4, p5};
    for (int i = 0; i < 6; ++i) m.edges.push_back({pts[i], pts[(i + 1) % 6], kRed});
    return m;
}

Model make_life_icon()
{
    Model m;
    const int nose = vert(m, 0, -1.2, 0), l = vert(m, -0.8, 0.9, 0), t = vert(m, 0, 0.45, 0), r = vert(m, 0.8, 0.9, 0);
    m.edges.push_back({nose, l, kGreen});
    m.edges.push_back({l, t, kGreen});
    m.edges.push_back({t, r, kGreen});
    m.edges.push_back({r, nose, kGreen});
    return m;
}
}  // namespace

const Model &enemy_model(Kind k)
{
    static const Model cube = make_cube(), frame = make_frame(), spiker = make_spiker(9, 0.42, 1.0),
                       shard = make_spiker(5, 0.4, 1.0), hex = make_hex(), dart = make_dart(), gyro = make_gyro(),
                       prism = make_prism(), crate = make_crate();
    switch (k) {
    case Kind::Cube: return cube;
    case Kind::Frame: return frame;
    case Kind::Spiker: return spiker;
    case Kind::Shard: return shard;
    case Kind::Hex: return hex;
    case Kind::Dart: return dart;
    case Kind::Gyro: return gyro;
    case Kind::Prism: return prism;
    case Kind::Crate: return crate;
    }
    return cube;
}

const Model &ship_model(ShipModel which)
{
    static const Model k = make_kestrel(), p = make_partner(), l = make_life_icon();
    switch (which) {
    case ShipModel::Kestrel: return k;
    case ShipModel::Partner: return p;
    case ShipModel::LifeIcon: return l;
    }
    return k;
}

void project(const Model &m, double rx, double ry, double rz, double scale, double cx, double cy, std::vector<Seg2> &out)
{
    const double cxr = std::cos(rx), sxr = std::sin(rx), cyr = std::cos(ry), syr = std::sin(ry), czr = std::cos(rz),
                 szr = std::sin(rz);
    std::vector<double> px(m.verts.size()), py(m.verts.size());
    for (size_t i = 0; i < m.verts.size(); ++i) {
        V3 v = m.verts[i];
        // x axis
        double y = v.y * cxr - v.z * sxr, z = v.y * sxr + v.z * cxr;
        v.y = y;
        v.z = z;
        // y axis
        double x = v.x * cyr + v.z * syr;
        z = -v.x * syr + v.z * cyr;
        v.x = x;
        v.z = z;
        // z axis
        x = v.x * czr - v.y * szr;
        y = v.x * szr + v.y * czr;
        const double persp = 1.0 / (1.0 + 0.22 * z);
        px[i] = cx + x * scale * persp;
        py[i] = cy + y * scale * persp;
    }
    for (const auto &e : m.edges) out.push_back({px[size_t(e.a)], py[size_t(e.a)], px[size_t(e.b)], py[size_t(e.b)], e.color});
}

}  // namespace space

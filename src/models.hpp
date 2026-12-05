// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Bryan Lunduke
// See COPYING.
//
// Wireframe models. Every visual in Lunduke Space is one of these line
// models (or a stroke-font glyph), projected and stroked at run time.
// The shapes are Lunduke Space's own, built from simple geometry here.

#pragma once

#include "game.hpp"

#include <vector>

namespace space {

struct V3 {
    double x, y, z;
};

struct Edge {
    int a, b;
    int color;  // Pal
};

struct Model {
    std::vector<V3> verts;  // unit scale: about radius 1
    std::vector<Edge> edges;
};

struct Seg2 {
    double x0, y0, x1, y1;
    int color;
};

enum class ShipModel { Kestrel, LifeIcon };

const Model &enemy_model(Kind k);
const Model &ship_model(ShipModel m);
const Model &lattice_model();  // icosahedron for the shield cage

// Rotate (x, then y, then z), add a mild perspective, scale and move.
void project(const Model &m, double rx, double ry, double rz, double scale, double cx, double cy,
             std::vector<Seg2> &out);
// The same projection for the vertices only, into caller arrays of at least
// `cap` entries; returns how many were written. Every model has at most
// kMaxModelVerts vertices.
inline constexpr int kMaxModelVerts = 64;
int project_points(const Model &m, double rx, double ry, double rz, double scale, double cx, double cy, double *px, double *py, int cap);
// The tumble a model is drawn with: flat shapes rock instead of turning edge-on
// (the renderer and the hit shapes share this, so a hit is what is seen).
void enemy_pose(const Enemy &e, double *rx, double *ry);

}  // namespace space

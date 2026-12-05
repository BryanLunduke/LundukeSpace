// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Bryan Lunduke
// See COPYING.
//
// Hit shapes that match the drawn wireframes. Every enemy is drawn as a
// projected 3D model; its hit shape is the silhouette of that same
// projection (the convex outline of its corners, or the star itself for the
// Spiker and Shard, whose gaps between spikes are empty space). The ship's
// hit shape is its drawn arrowhead. The round mothership parts and the
// crates keep their circles.
//
// All positions here are relative to the shape's own centre, in world units.

#pragma once

#include "game.hpp"

namespace space {

// True when the kind is hit-tested against its drawn outline (false: a circle of e.radius).
bool shaped_kind(Kind k);
// A circle round everything the kind can ever draw, for a quick reject.
double shape_bound(const Enemy &e);
// Distance from point p to the enemy's drawn silhouette (0 inside it).
double enemy_point_distance(const Enemy &e, Vec2 p);
// Distance from the segment a-b to the silhouette (0 if it touches or crosses it).
double enemy_segment_distance(const Enemy &e, Vec2 a, Vec2 b);
// The same for the ship's drawn arrowhead, facing `angle`.
double ship_point_distance(double angle, Vec2 p);
double ship_segment_distance(double angle, Vec2 a, Vec2 b);
// Gap between the ship's arrowhead (facing `angle`, at the origin) and the
// enemy's silhouette centred at `at`; 0 when they overlap.
double ship_enemy_gap(double angle, const Enemy &e, Vec2 at);
// The scale the ship model is drawn at (draw.cpp uses the same).
inline constexpr double kShipDrawScale = kShipRadius * 1.15;

}  // namespace space

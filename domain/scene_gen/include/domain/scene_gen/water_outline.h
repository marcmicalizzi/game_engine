#pragma once

// **A water body's polygon** (engine.scene.WaterShape::polygon and WaterFill::bound;
// docs/subsystems/water.md, "The outline"; roadmap W188): the one answer to "is this point inside
// the outline" that every reader of a body's shape takes — the water capability's check, mesh,
// depth and point query (systems/water), the placements' exclusion and the site's terrain
// variables (here), and the content build's flow solve (apps/engine_content). It is here, in the
// scene-generator registry's module, because that is the lowest module all of them link, and a
// shape answered twice is a shape two readers can disagree about.
//
// A polygon is **any simple polygon** of three or more points, in either winding: no two of its
// points the same, no edge meeting another except where neighbours share a point, and an area.
// Inside is even-odd over the edges with a crossing counted where an edge's ends straddle z (one
// end above, the other at or below): a half-open rule, so a point on a horizontal run is in exactly
// one of the two polygons that share it, and the answer is a function of the points and (x, z),
// in f64 arithmetic alone: the same bits on every toolchain.

#include <core/base/types.h>
#include <core/math/world.h>

#include <span>
#include <string>
#include <string_view>

namespace engine::scene_gen {

// Whether the points make a simple polygon. False with a sentence naming the points or the edges
// that break it, `what` naming the polygon ("polygon", "fill's bound"): "its polygon crosses
// itself: edge 3 (points 3 to 4) meets edge 7 (points 7 to 8)". Edge i runs from point i to point
// i + 1, the last to point 0. O(n^2) in the points, with a bounding-box reject.
bool water_polygon_check(std::span<const WorldPos> points, std::string_view what,
                         std::string* error);

// Whether (x, z) is inside (even-odd, the half-open rule above). Fewer than three points: never.
bool water_polygon_contains(std::span<const WorldPos> points, f64 x, f64 z) noexcept;

// The distance from (x, z) to the nearest edge, positive inside and negative outside, metres.
f64 water_polygon_signed_distance(std::span<const WorldPos> points, f64 x, f64 z) noexcept;

// Twice the polygon's signed area over (x, z) (the shoelace, positive counter-clockwise about +y
// with z as the second axis), from the first point so a polygon far from the origin keeps its
// digits.
f64 water_polygon_area2(std::span<const WorldPos> points) noexcept;

}  // namespace engine::scene_gen

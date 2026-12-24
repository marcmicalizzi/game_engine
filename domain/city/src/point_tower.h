#pragma once

// The point tower's floor plate (docs/subsystems/city.md, "The point tower";
// docs/experiments/point-tower-grounding.md): the rectangle, the ring and the core of the one bar
// that is not a bar, sized for a lot from the building rules, the district's style and the limits
// the rules carry (`Rules::tower`). Integer centimetres, no draw: the same lot gives the same
// plate.
//
// Private to the module, and one function for two callers. The plan asks it which lots may hold a
// point tower and the grammar lays the building out from it, so a lot the plan gave one to is a lot
// the grammar can build on.

#include <core/base/types.h>
#include <domain/city/params.h>
#include <domain/city/plan.h>

namespace engine::city {

// A plate, in the lot's frame (x along the front, z away from the street).
struct PointTowerPlate {
  Rect footprint;
  Rect ring;              // the corridor's outer edge: the dwellings lie between it and the facade
  Rect core;              // the corridor's inner edge: stairs, cars, the shaft and the stores
  i32 depth_cm = 0;       // a dwelling's depth, the ring to the facade, the same on all four sides
  i32 row_cm = 0;         // the core is two rows this deep, a stair at the opposite end of each
  bool along_z = true;    // the core's long axis runs into the lot
  i32 height_max_cm = 0;  // the lowest of the style's height and the limits' tall height
};

// Whether the rules say how long a stair is. The core cannot be drawn without it; a plan whose
// parameters weigh the archetype without it is refused (`check_tower_limits`).
bool sizes_point_tower(const Rules& r) noexcept;

// The deepest plate the lot takes, or false when it takes none.
bool fit_point_tower(const Rules& r, const Style& style, i32 lot_width, i32 lot_depth,
                     PointTowerPlate& out) noexcept;

// The placement rule: the lot takes a plate, is too narrow along its street for a slab of the
// slab's full length, and the style lets a tower's smallest floor count stand on it.
bool suits_point_tower(const Rules& r, const Style& style, i32 lot_width, i32 lot_depth) noexcept;

// Chosen here, not a source's.
inline constexpr u32 k_point_tower_floors_min = 8;
inline constexpr u32 k_point_tower_floors_max = 60;

// How many floors fit under a height.
u32 floors_under(const Rules& r, i32 height_cm) noexcept;

}  // namespace engine::city

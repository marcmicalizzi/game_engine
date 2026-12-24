// The point tower's floor plate (docs/subsystems/city.md, "The point tower"). Every limit below
// that stands for something real is read in docs/experiments/point-tower-grounding.md, which names
// its source and how far it was read; the building rules and the style give the rest.
#include "point_tower.h"

#include "grid.h"

#include <algorithm>

namespace engine::city {

namespace {

// New York's Zoning Resolution, a residential tower storey's largest gross area: 10,000 sq ft
// (ZR 62-343(d)(2)(i), 117-344(a), 87-323(c)).
constexpr i64 k_plate_max_cm2 = 9'290'304;
// Its sides: at most 100 ft where a tower faces a shoreline and 130 ft on its other frontages (ZR
// 62-343(d)(1)), so the longer side at most 1.3 of the shorter.
constexpr i32 k_side_ratio_num = 13;
constexpr i32 k_side_ratio_den = 10;
// Half of 40 ft, the least distance between two residential buildings on one zoning lot (ZR
// 23-371(c)(2)), kept on each side of the lot, so two towers side by side are 12.2 m apart.
constexpr i32 k_side_clear_cm = 610;
// A tower's lot coverage: 65 per cent up to 300 ft, 50 per cent above (ZR 23-435).
constexpr i32 k_coverage_low_pct = 65;
constexpr i32 k_coverage_tall_pct = 50;
constexpr i32 k_tall_cm = 9144;
// A stair of New York's Building Code, in tenths of a millimetre: risers of at most 7 in, treads
// of at least 11 in (BC 1011.5.2), and 44 in of width (BC 1011.2), which its landings have too (BC
// 1011.6).
constexpr i32 k_riser_max = 1778;
constexpr i32 k_tread_min = 2794;
constexpr i32 k_stair_width = 11176;

// What a door keeps clear of its wall's ends (walls.cpp, `k_door_margin`).
constexpr i32 k_door_pier_cm = 15;

// The slab's own side clearance and width rule (`Maker::bar`).
constexpr i32 k_slab_side_cm = 600;

// The length of a stair of two flights between two storeys, landing to landing, and half a core
// wall at each end, to the 10 cm above.
i32 stair_length(const Rules& r) noexcept {
  const i32 risers = (r.floor_cm * 100 + k_riser_max - 1) / k_riser_max;
  const i32 treads = std::max(1, (risers + 1) / 2 - 1);
  const i32 length = (treads * k_tread_min + 2 * k_stair_width + 99) / 100;
  return grid::ceil_to(length + r.core_wall_cm, 10);
}

}  // namespace

u32 floors_under(const Rules& r, i32 height_cm) noexcept {
  if (height_cm < r.ground_floor_cm) return 0;
  return 1 + static_cast<u32>((height_cm - r.ground_floor_cm) / std::max(r.floor_cm, 1));
}

bool fit_point_tower(const Rules& r, const Style& style, i32 lot_width, i32 lot_depth,
                     PointTowerPlate& out) noexcept {
  const i32 side = std::max(style.setback_side_cm, k_side_clear_cm);
  const Rect avail{side, style.setback_front_cm, lot_width - side,
                   lot_depth - style.setback_rear_cm};
  const i32 aw = avail.width();
  const i32 ad = avail.depth();
  if (aw <= 0 || ad <= 0) return false;
  const i32 c = r.corridor_cm;
  // The ring's stretches open onto each other across the corridor's width, so a corridor with no
  // room for a door and its two piers makes a ring nobody can walk round, and no plate.
  if (c < r.door_cm + 2 * k_door_pier_cm) return false;
  const i32 row = stair_length(r);
  const i64 lot_area = i64{lot_width} * lot_depth;
  const i64 area_max = std::min({grid::mul_q(lot_area, style.coverage_q),
                                 lot_area * k_coverage_low_pct / 100, k_plate_max_cm2});
  const i32 depth_max = std::min(r.unit_depth_max_cm, r.max_span_cm);
  const i64 q = r.stair_separation_q;
  // The shortest core that could do: a stair, the shaft and one car in the main row. It only grows
  // from here, since a deeper dwelling lengthens the diagonal the stairs are held to.
  i32 length = grid::ceil_to(r.stair_cm + r.shaft_cm + r.elevator_cm, 10);
  bool found = false;
  for (i32 depth = grid::ceil_to(r.unit_depth_min_cm, 10); depth <= depth_max; depth += 10) {
    const i32 rim = 2 * (depth + c);
    const i32 across = rim + 2 * row;
    // The stairs stand in opposite corners of the core, so their centres are its length less a
    // stair apart one way and a row the other; the core is as long as the separation asks.
    auto separated = [&] {
      const i64 dx = length - r.stair_cm;
      const i64 far2 = dx * dx + i64{row} * row;
      const i64 along = rim + length;
      return far2 * k_q16 * k_q16 >= q * q * (along * along + i64{across} * across);
    };
    // The area is asked first: it stops the core before the separation's squares could pass 64 bits
    // on a very wide lot.
    auto over_area = [&] { return i64{rim + length} * across > area_max; };
    while (rim + length <= std::max(aw, ad) && !over_area() && !separated())
      length += 10;
    const i32 along = rim + length;
    // Half the ring, by its centre line: nothing on it is farther from anything else.
    const bool ring_ok = (length + c) + (2 * row + c) <= r.max_travel_cm;
    const bool deep = across <= aw && along <= ad;
    const bool wide = along <= aw && across <= ad;
    if (over_area() || !separated() || !ring_ok || (!deep && !wide)) break;
    if (std::max(along, across) * k_side_ratio_den > std::min(along, across) * k_side_ratio_num)
      continue;
    const i32 w = deep ? across : along;
    const i32 d = deep ? along : across;
    const i32 x0 = avail.x0 + grid::floor_to((aw - w) / 2, 10);
    out.footprint = Rect{x0, avail.z0, x0 + w, avail.z0 + d};
    out.depth_cm = depth;
    out.row_cm = row;
    out.along_z = deep;
    found = true;
  }
  if (!found) return false;
  const Rect& f = out.footprint;
  const i32 depth = out.depth_cm;
  out.ring = Rect{f.x0 + depth, f.z0 + depth, f.x1 - depth, f.z1 - depth};
  out.core = Rect{out.ring.x0 + c, out.ring.z0 + c, out.ring.x1 - c, out.ring.z1 - c};
  out.height_max_cm = style.height_max_cm;
  if (f.area() * 100 > lot_area * k_coverage_tall_pct)
    out.height_max_cm = std::min(out.height_max_cm, k_tall_cm);
  return true;
}

bool suits_point_tower(const Rules& r, const Style& style, i32 lot_width, i32 lot_depth) noexcept {
  // A slab is at most twice as long as it is deep, in whole bays: a lot that holds one that long
  // is the slab's.
  const i32 bay = 3 * r.module_cm;
  const i32 slab = grid::floor_to(2 * (2 * r.unit_depth_max_cm + r.corridor_cm), bay);
  if (lot_width - 2 * std::max(style.setback_side_cm, k_slab_side_cm) >= slab) return false;
  if (style.floors_max < k_point_tower_floors_min) return false;
  PointTowerPlate plate;
  return fit_point_tower(r, style, lot_width, lot_depth, plate) &&
         floors_under(r, plate.height_max_cm) >= k_point_tower_floors_min;
}

}  // namespace engine::city

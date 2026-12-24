// The point tower's floor plate (docs/subsystems/city.md, "The point tower"). No figure of a
// regulation is written here: those are `Rules::tower`, where each may be left unset and then
// limits nothing, and the building rules and the style give the rest.
#include "point_tower.h"

#include "grid.h"

#include <algorithm>

namespace engine::city {

namespace {

// What a door keeps clear of its wall's ends (walls.cpp, `k_door_margin`).
constexpr i32 k_door_pier_cm = 15;

// The slab's own side clearance and width rule (`Maker::bar`).
constexpr i32 k_slab_side_cm = 600;

// The length of a stair of two flights between two storeys, landing to landing, and half a core
// wall at each end, to the 10 cm above. The limits give all three of the stair's figures.
i32 stair_length(const Rules& r) noexcept {
  const TowerLimits& t = r.tower;
  const i64 risers = (i64{r.floor_cm} * 100 + t.riser_max - 1) / t.riser_max;
  const i64 treads = std::max<i64>(1, (risers + 1) / 2 - 1);
  const i32 length = static_cast<i32>((treads * t.tread_min + 2 * i64{t.flight_width} + 99) / 100);
  return grid::ceil_to(length + r.core_wall_cm, 10);
}

// Whether two points whose squared distance is `apart2` are at least `q` (Q16) of a diagonal whose
// square is `diagonal2` apart. The product is taken in two halves, so it is exact and stays inside
// 64 bits at any length the parameters allow.
bool at_least(i64 apart2, i64 q, i64 diagonal2) noexcept {
  const u64 q2 = static_cast<u64>(q * q);  // to 2^32
  const u64 d = static_cast<u64>(diagonal2);
  const u64 need = (d >> 32) * q2 + (((d & 0xffffffffull) * q2 + 0xffffffffull) >> 32);
  return static_cast<u64>(apart2) >= need;
}

}  // namespace

bool sizes_point_tower(const Rules& r) noexcept {
  return r.tower.riser_max > 0 && r.tower.tread_min > 0 && r.tower.flight_width > 0;
}

u32 floors_under(const Rules& r, i32 height_cm) noexcept {
  if (height_cm < r.ground_floor_cm) return 0;
  return 1 + static_cast<u32>((height_cm - r.ground_floor_cm) / std::max(r.floor_cm, 1));
}

bool fit_point_tower(const Rules& r, const Style& style, i32 lot_width, i32 lot_depth,
                     PointTowerPlate& out) noexcept {
  if (!sizes_point_tower(r)) return false;
  const TowerLimits& t = r.tower;
  const i32 side = std::max(style.setback_side_cm, t.side_clearance_cm);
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
  i64 area_max = grid::mul_q(lot_area, style.coverage_q);
  if (t.coverage_max > 0) area_max = std::min(area_max, lot_area * t.coverage_max / 10'000);
  if (t.storey_area_max_cm2 > 0) area_max = std::min(area_max, t.storey_area_max_cm2);
  i32 depth_max = std::min(r.unit_depth_max_cm, r.max_span_cm);
  if (t.dwelling_depth_max_cm > 0) depth_max = std::min(depth_max, t.dwelling_depth_max_cm);
  i32 travel_max = r.max_travel_cm;
  if (t.travel_max_cm > 0) travel_max = std::min(travel_max, t.travel_max_cm);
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
      const i64 apart2 = dx * dx + i64{row} * row;
      const i64 along = rim + length;
      return at_least(apart2, q, along * along + i64{across} * across);
    };
    // The area is asked first: it is the cheaper, and it stops the core soonest on a wide lot.
    auto over_area = [&] { return i64{rim + length} * across > area_max; };
    while (rim + length <= std::max(aw, ad) && !over_area() && !separated())
      length += 10;
    const i32 along = rim + length;
    // Half the ring, by its centre line: nothing on it is farther from anything else.
    const bool ring_ok = (length + c) + (2 * row + c) <= travel_max;
    const bool deep = across <= aw && along <= ad;
    const bool wide = along <= aw && across <= ad;
    if (over_area() || !separated() || !ring_ok || (!deep && !wide)) break;
    const i64 longer = std::max(along, across);
    const i64 shorter = std::min(along, across);
    if (t.side_ratio_max > 0 && longer * 10'000 > shorter * t.side_ratio_max) continue;
    if (t.long_side_max_cm > 0 && longer > t.long_side_max_cm) continue;
    if (t.short_side_max_cm > 0 && shorter > t.short_side_max_cm) continue;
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
  if (t.tall_coverage_max > 0 && f.area() * 10'000 > lot_area * t.tall_coverage_max)
    out.height_max_cm = std::min(out.height_max_cm, t.tall_height_cm);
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

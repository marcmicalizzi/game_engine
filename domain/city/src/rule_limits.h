// The span and bed arithmetic the grammar and the validators share (docs/subsystems/city.md,
// "Limits the grammar reads"): the grammar lays a building out by the functions the validators
// judge it with, so a tighter limit changes the building and not its verdict. Integer centimetres.
#pragma once

#include <domain/city/params.h>
#include <domain/city/plan.h>

#include <algorithm>

namespace engine::city::limits {

// The longest structural span an archetype's frame may make: a house's walls, a warehouse's
// portal frame, a frame for the rest.
inline i32 span_limit_cm(const Rules& r, Archetype a) noexcept {
  if (a == Archetype::TerracedHouse || a == Archetype::DetachedHouse) return r.max_span_house_cm;
  if (a == Archetype::Warehouse) return r.max_span_hall_cm;
  return r.max_span_cm;
}

// What the span rule measures: the grid's longer bay.
inline i32 span_cm(i32 bay_x_cm, i32 bay_z_cm) noexcept { return std::max(bay_x_cm, bay_z_cm); }

// A bed with its clearance on one side and at the foot: across it, and along it.
struct BedSpace {
  i32 across_cm = 0;
  i32 along_cm = 0;
};

inline BedSpace bed_space(const Rules& r) noexcept {
  return BedSpace{r.bed_width_cm + r.bed_clearance_cm, r.bed_length_cm + r.bed_clearance_cm};
}

// The bed rule: the bed lies either way, so the room's smaller side holds it across and its larger
// side along.
inline bool bed_fits(const Rules& r, i32 small_cm, i32 large_cm) noexcept {
  const BedSpace bed = bed_space(r);
  return small_cm >= bed.across_cm && large_cm >= bed.along_cm;
}

// The least sides of a bedroom that passes both the room's minimum and the bed rule: its smaller
// side at least `small_cm`, its larger at least `large_cm`.
struct RoomSides {
  i32 small_cm = 0;
  i32 large_cm = 0;
};

inline RoomSides bedroom_sides(const Rules& r) noexcept {
  const BedSpace bed = bed_space(r);
  const u32 k = static_cast<u32>(SpaceKind::Bedroom);
  RoomSides s;
  s.small_cm = std::max(r.min_width_cm[k], bed.across_cm);
  s.large_cm = std::max({r.min_depth_cm[k], bed.along_cm, s.small_cm});
  return s;
}

// The least width of a bedroom whose depth is given (and at least the smaller side): the bed along
// the depth where the depth holds it, across it otherwise.
inline i32 bedroom_width_cm(const RoomSides& s, i32 depth_cm) noexcept {
  return depth_cm >= s.large_cm ? s.small_cm : s.large_cm;
}

}  // namespace engine::city::limits

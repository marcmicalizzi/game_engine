#pragma once

// placement_check (docs/subsystems/placement_check.md; roadmap G19, plan 07 §7.4): given placed
// boxes and the ground, which of them float, are buried, stand in one another or cannot be walked
// to. A pure function of its arguments: no document, no scene, no protocol, no state kept, and no
// dependency on the navigation capability, which is reached through a table of two functions.
//
// **What it is handed is boxes, not meshes**, so every finding is a warning: an arch's box holds
// what stands under it, a tree's crown is a box to its lowest corner. A caller silences what it
// knows to be right with the box's flags.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/ids/id128.h>
#include <core/math/math.h>
#include <core/math/world.h>

#include <span>

namespace engine::placement_check {

// ---- what is checked ----------------------------------------------------------------------------

inline constexpr u32 k_may_float = 1u << 0;     // no `placement.floating`; holds up what is on it
inline constexpr u32 k_may_overlap = 1u << 1;   // no `placement.interpenetrating` with anything
inline constexpr u32 k_needs_access = 1u << 2;  // `placement.unreachable` is asked, with a nav

// One thing placed: its mesh's box in the mesh's own frame, and where the mesh stands. A point `p`
// of the mesh is at `position + rotate(rotation, p * scale)`, as `scene_gen::Placement` has it. The
// rotation need not be of unit length. 96 bytes, 8-aligned (tests/size_table.cpp).
struct PlacedBox {
  Id128 id{};
  Aabb3 box{};
  WorldPos position{};
  Quat rotation = Quat::identity();
  Vec3 scale = Vec3::one();
  u32 flags = 0;
};

// The ground's height in metres under a point in whole millimetres from the world's origin. The
// type is `scene_gen::HeightFn` exactly (tests/placement_check_tests.cpp holds the two equal), so a
// `scene_gen::Ground`'s functions and context are handed over as they are; it is spelled here so
// that this module needs no scene. A height that is not finite says there is no ground there.
using HeightFn = f64 (*)(const void* context, i64 x_mm, i64 z_mm) noexcept;
struct CheckGround {
  HeightFn height_fn = nullptr;  // null: flat ground at 0, as `scene_gen::Ground` has it
  const void* context = nullptr;
};

// What is asked of a navigation mesh: two questions, and whom it was built for. Null pointers in a
// table that is handed over are the same as no table: the rule is not asked.
struct CheckNav {
  // The walkable point nearest `at`, looked for within `within_m`; false when there is none. The
  // distance is measured again by the check, so a search wider than asked is harmless.
  bool (*nearest)(const void* context, WorldPos at, f64 within_m, WorldPos& out) = nullptr;
  // Whether a walker at `from` can get to `to`, both points of the mesh.
  bool (*connected)(const void* context, WorldPos from, WorldPos to) = nullptr;
  const void* context = nullptr;
  WorldPos start{};  // where a walker starts: a walkable point, or nothing is reachable
  // How wide the walker the mesh was built for is, metres: twice the radius in the parameters it
  // was built with (`nav::NavBuildParams::agent_radius`). A box's outline is asked at this spacing
  // unless `CheckConfig::access_step_m` names another. There is no default to guess: a width of
  // zero, or negative, not finite or under `k_least_access_step_m`, is refused where it is needed,
  // with one finding for the table (`Detail::NoWalkerWidth`), and access is not asked.
  f64 walker_width_m = 0.0;
};

// The tolerances. They are **choices**, not measurements, and no source is claimed for them: 5 cm
// is about what a base sunk a little into rough ground hides, and 2 m about an arm and a step.
struct CheckConfig {
  f64 float_m = 0.05;       // how far over the ground, or over what holds it, a box may stand
  f64 overlap_m = 0.05;     // how far two boxes may stand in one another
  f64 access_m = 2.0;       // how far from a box the nearest walkable point may be
  // How far apart along a box's outline walkable ground is asked for. Zero is the walker's width
  // (`CheckNav::walker_width_m`), so that no stretch of wall one could stand at goes unasked.
  f64 access_step_m = 0.0;
  // The most points one box is asked from. A box whose sides hold more is asked at a step widened
  // to fit, which its finding and `CheckReport::access_widened` say. The default holds a footprint
  // of 1,228 m by 1,228 m at 1.2 m (placement_check.md, "The rules"). Under four it is four: one
  // point a side.
  u32 max_access_points = 4096;
  u32 max_per_rule = 1000;  // findings kept a rule: the first in the report's order
};
// Less than this, or not a number, is no spacing: as an `access_step_m` it is taken as zero, and as
// a `walker_width_m` it is refused.
inline constexpr f64 k_least_access_step_m = 0.01;

// ---- what is found ------------------------------------------------------------------------------

// In the report's order. `rule_name` gives the name a diagnostic carries, in the form the content
// build's rules have: a subject, a dot and what is wrong with it, in snake case
// (`geometry.empty_primitive`, `source.unreadable`). These names and `detail_name`'s are published:
// one may be added and none changes.
enum class Rule : u8 {
  Floating,          // placement.floating
  Buried,            // placement.buried
  Interpenetrating,  // placement.interpenetrating
  Unreachable,       // placement.unreachable
  InvalidBox,        // placement.invalid_box: refused, and in none of the other rules
};
inline constexpr u32 k_rule_count = 5;
const char* rule_name(Rule rule) noexcept;

// Which way a rule with more than one was broken.
enum class Detail : u8 {
  None,
  NoWalkablePoint,  // Unreachable: none within `access_m`, which is the distance given
  NotConnected,     // Unreachable: there is one, and the start cannot get to it
  NotFinite,        // InvalidBox: a number of it is not finite
  EmptyBox,         // InvalidBox: the box's least corner is past its greatest
  NoRotation,       // InvalidBox: the quaternion is zero
  OutsideWorld,     // InvalidBox: a corner is past `k_world_extent_m`
  NoWalkerWidth,    // Unreachable: `walker_width_m` is none, so no box was asked; of no box
};
const char* detail_name(Detail detail) noexcept;

// One finding. 72 bytes, 8-aligned, its spare bytes named and zero, so two reports are compared as
// bytes (tests/size_table.cpp).
struct Finding {
  Id128 id{};            // null with NoWalkerWidth, which is the nav table's fault
  Id128 other{};         // Interpenetrating: the second box, whose id is the larger; else null
  WorldPos at{};         // where to look (placement_check.md, "The rules", says which point)
  f64 distance_m = 0.0;  // how far off, metres
  Rule rule = Rule::Floating;
  Detail detail = Detail::None;
  // Unreachable: the box was asked at a step widened to `max_access_points`, so there may be a way
  // to it narrower than that step.
  bool step_widened = false;
  u8 reserved[5]{};
  constexpr bool operator==(const Finding&) const = default;
};

struct CheckReport {
  // By rule, id and other id, whatever order the boxes came in.
  Vector<Finding> findings;
  // Every finding of each rule, the ones past `max_per_rule` with them.
  u64 found[k_rule_count]{};
  // The configuration the check ran with: what it was given, with the default in place of a
  // tolerance that was not a finite number of zero or more, and the walker's width in place of an
  // `access_step_m` that was zero or no spacing (still zero where access was not asked).
  CheckConfig used{};
  // Boxes with no ground under any of their samples: neither floating nor buried is said of one.
  u32 without_ground = 0;
  // Boxes asked for access at a step wider than `used.access_step_m`, because their sides hold more
  // than `max_access_points` of it: the reached ones with the others.
  u32 access_widened = 0;
  // Boxes that needed access and were not asked for it, because the walker had no width: whether
  // they can be reached is not known. The one finding that says why (`Detail::NoWalkerWidth`) is of
  // no box, so a caller that goes by a finding's box has this.
  u32 access_unasked = 0;
  // What the search for neighbours cost: pairs it brought together, and those of them whose upright
  // bounds met, so that the exact test was run. A pair can be brought together twice, once for each
  // way round it is asked, and is tested once. Both are the same whatever order the boxes came in.
  u64 pairs_swept = 0;
  u64 pairs_tested = 0;

  // How many findings of a rule were left out by the cap.
  u64 omitted(Rule rule) const noexcept;
};

// Checks `boxes` against the ground and one another. `nav` null: access is not asked. The same
// boxes in any order give the same report, byte for byte.
CheckReport check(std::span<const PlacedBox> boxes, const CheckConfig& config,
                  const CheckGround& ground, const CheckNav* nav = nullptr);

}  // namespace engine::placement_check

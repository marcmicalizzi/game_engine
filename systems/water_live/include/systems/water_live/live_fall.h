#pragma once

// **A fall between two tiled areas** (roadmap W255; ADR-0084; docs/subsystems/water_state.md, "A
// fall as a link", and docs/subsystems/water_live.md, "A fall's two ends"): the reference's join of
// a lip, one of an upper area's own edges, to a foot, cells of a lower area, through
// water_state::FallLink, whichever of the two has its tiles awake:
//
//   lip     foot    what the ring takes            what lands goes to
//   asleep  asleep  nothing: both are the baked answer, and the link rests
//   awake   asleep  the lip's live sum             the foot's count, less the baked discharge
//   asleep  awake   the solved discharge           the foot's cells
//   awake   awake   the lip's live sum             the foot's cells
//
// What a sleeping end does about water it did not expect is a policy, water_state::SleepingEnd,
// handed in a tick at a time and read only where a wake is decided or a sleeping end's water is
// counted: the ring, its ledger and a save are the same whichever is chosen. Nothing here opens a
// device or is drawn; device_fall.h is the card's ring, held to this one's.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/water_state/fall_link.h>
#include <systems/water_live/tiles.h>

#include <optional>
#include <span>
#include <string>

namespace engine::water_live {

/// A fall as whoever cut the two areas knows it: the lip is all of `side` of `upper`, the area's
/// own edge (a critical one), and the foot is `cells` of `lower` (y * nx + x each, each once).
/// The edge of `lower` that took the baked reach's discharge must be a wall now: the link brings
/// that water, and a flux edge beside it would bring it twice.
struct LiveFallDesc {
  u64 id = 0;  // the order feet are landed in; two falls never share one
  TiledArea* upper = nullptr;
  u32 side = 0;  // EdgeSide
  TiledArea* lower = nullptr;
  Vector<u32> cells;
  f64 drop_m = 0.0;   // the lip's level less the foot's, the steady solve's
  f64 width_m = 0.0;  // the sheet's, across the flow
  f64 solved_m3s = 0.0;
  f64 direction_x = 0.0;  // the way the water leaves the lip, a unit vector in the plane
  f64 direction_z = 0.0;
  f64 gravity = 9.81;
  f64 lowest_rate = 0.25;  // the slowest world rate the ring holds unmerged (fall_ring_ticks)
  /// What the foot is given beside the jet (W377; fall_foot_toe has the tunable's), and the wall
  /// it drops over, the lip's bed less the foot's: read only for a toe that is not the jet's alone.
  water_state::FootToe toe = water_state::FootToe::jet;
  f64 wall_m = 0.0;
};

/// The fall's account since `create`, m^3. The link's own ledger closes the water in the air; here
/// is which end each side of it was, so that
///   link.in - backflow == live_in + solved_in,  link.out == landed_awake + landed_asleep
/// each to the rounding of its sums (a lip sum the link refused as backflow, a size there, is in
/// live_in with its sign). None kept per element, so no size-table entry.
struct LiveFallAccount {
  f64 live_in_m3 = 0.0;    // the awake lip tiles' own sums, as the ring was given them
  f64 solved_in_m3 = 0.0;  // the solved discharge pushed for sleeping lip tiles
  f64 landed_awake_m3 = 0.0;
  f64 landed_asleep_m3 = 0.0;
  /// The sleeping foot's count: what landed there less what the baked answer already carries
  /// (ADR-0083 decision 5's seam count); a need when it passes the bound over the foot's water.
  f64 foot_count_m3 = 0.0;
  /// Under both_awake, the awake lip's live sum less the solved one, which the ring did not take.
  f64 lip_count_m3 = 0.0;
  f64 rested_m3 = 0.0;  // the baked water in the air when the link went back to rest
  f64 saved_m3 = 0.0;   // the water in the air a save dropped
  u64 needs = 0;        // ticks at which a sleeping foot was needed
  u64 ticks[4] = {};    // by its ends: 1 the lip awake, 2 the foot awake, 3 both, 0 draining
};

class LiveFall {
 public:
  /// False, with a sentence, for areas that are missing or the same, no foot, a foot's cell past
  /// the lower area, a direction that is not a unit vector, a discharge that is not positive and
  /// finite, a drop that is no fall (under three critical depths of the solved discharge, or a
  /// far end no lower than the near one), or a toe's branch with no wall. Tells both areas what
  /// they are to this fall, so it is called before their first tick.
  bool create(const LiveFallDesc& desc, std::string* error);

  u64 id() const noexcept { return desc_.id; }
  const water_state::FallLink& link() const noexcept { return *link_; }
  const LiveFallAccount& account() const noexcept { return account_; }
  /// Whether the link carries water: from the first tick an end is awake until every end has slept
  /// for the fall's delay.
  bool running() const noexcept { return running_; }
  /// Whether the pool at tick 0 is deeper than the jet dives by Rand's sequent depth
  /// (water_state::plunge_pool_depth_m). Told and not acted on: with LiveFallDesc::toe at its
  /// default a shallower foot is given the same momentum and runs out too slow, by about half the
  /// toe's force on a floor, and with the toe's branch each tick's own depths decide
  /// (water_state.md, "The toe's branch").
  bool deep_foot() const noexcept { return deep_foot_; }
  bool lip_awake() const noexcept;
  bool foot_awake() const noexcept;

  /// A save: the water in the air is dropped and counted, and returned (ADR-0083's seventh
  /// decision). The next tick with an end awake fills the ring again, as a load does.
  f64 save() noexcept;

  /// The tick's first half, after both areas' begin_tick: the policy's wakes, the ring's fill when
  /// an end woke, and the landing handed to the lower area. The second, after both areas'
  /// finish_tick: the lip's sum into the ring and, at a check, the sleeping foot's need. A host
  /// calls tick_falls, which orders them.
  void before_step(const TileTick& t, water_state::SleepingEnd policy);
  void after_step(const TileTick& t, water_state::SleepingEnd policy);

 private:
  bool foot_needed(f64 landed_m3, f64 tick_s) const noexcept;
  void land_toe(const water_state::Foot& foot, f64 tick_s);

  LiveFallDesc desc_;
  std::optional<water_state::FallLink> link_;
  Vector<u32> lip_tiles_;
  Vector<f64> lip_solved_m3s_;  // each lip tile's share of the solved discharge
  Vector<u32> foot_tiles_;      // the tiles the foot's cells are in, each once
  Vector<u32> back_cells_;      // the cell behind each foot cell; empty for the jet alone
  Vector<f64> behind_m_;        // the water there over the foot's bed, this tick's
  f64 foot_depth_m_ = 0.0;      // the baked water's mean depth under the foot
  f64 foot_wet_m2_ = 0.0;       // the baked wet area of the foot's tiles
  f64 landed_m3_ = 0.0;         // this tick's, for the need
  f64 foot_gathered_m3_ = 0.0;  // the foot's count since it last slept
  f64 resting_s_ = 0.0;         // state time since either end was last awake
  bool deep_foot_ = false;
  bool running_ = false;
  bool foot_was_awake_ = false;
  LiveFallAccount account_;
};

/// One tick of areas joined by falls: every area begins, every fall lands (in ascending id, so a
/// pool under several is the same bytes however they are listed), every area steps, every fall
/// takes its lip's sum. A chain of falls lands and leaves in the one tick, no water landing in the
/// tick it left. `areas` holds every area a fall names, each once. False, doing nothing, when two
/// falls share an id.
bool tick_falls(std::span<TiledArea* const> areas, std::span<LiveFall* const> falls,
                const TileTick& t, water_state::SleepingEnd policy);

/// The sleeping end's policy as the tunable `water_live.fall.sleeping_end` has it (seam_count by
/// default): a host reads it once a tick and hands it to tick_falls.
water_state::SleepingEnd fall_sleeping_end() noexcept;

/// What a fall's foot is given beside the jet as the tunable `water_live.fall.toe` has it (jet by
/// default): a host reads it when it makes a fall, for LiveFallDesc::toe or DeviceFallDesc::toe.
water_state::FootToe fall_foot_toe() noexcept;

/// The cells of `lower` under a sheet landing across the point (x, z) of the plane, `width_m` wide
/// and square to the direction: every cell the landing line crosses, ascending, each once. False,
/// with none, when no part of the line is over the area.
bool landing_cells(const DomainDesc& lower, f64 x, f64 z, f64 direction_x, f64 direction_z,
                   f64 width_m, Vector<u32>& out);

}  // namespace engine::water_live

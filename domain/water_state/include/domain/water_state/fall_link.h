#pragma once

// A fall as a link between two live places (roadmap W255; ADR-0084; docs/subsystems/water_state.md,
// "A fall as a link"): the water a lip's critical edge passes in a tick is in the air for a fixed
// length of state time, then lands in the pool below with the horizontal momentum it left the brink
// with. The reference's half: the ring, its split by length, its ledger and the feet's sources of
// water and momentum. It knows no level, no position and no tile; whoever steps the two places
// calls it once a tick, release() or land() before the step and push() after it.

#include <core/base/types.h>
#include <core/containers/vector.h>

#include <span>

namespace engine::water_state {

/// What a fall does where one of its two places sleeps: the three options of W256's third choice,
/// (a) first as the owner took it (ADR-0084). A policy of whoever wakes and retires tiles, read
/// when a tile wakes or sleeps and never in a step; nothing in a link's ring, its ledger or a save
/// depends on which one is chosen, so the link below takes none of them.
enum class SleepingEnd : u8 {
  /// (a) The live side's water goes into the sleeping side's seam count, and the foot's tile wakes
  /// by need, as ADR-0083's fifth decision states the bound.
  seam_count = 0,
  /// (b) A link wakes both its places together.
  wake_both = 1,
  /// (c) A fall is live only with both its places awake.
  both_awake = 2,
};

/// A free nappe's time in the air, sqrt(2 H / g), s: a lip with no vertical speed falls H in that
/// time whatever its discharge. 0 for a drop that is not positive and finite, or a gravity that is
/// not: a far end that stands as high as the near one, or higher, is no fall.
f64 free_fall_delay_s(f64 drop_m, f64 gravity) noexcept;

/// A face's delay, its length over its film's speed at the solved discharge, s (the speed is a
/// choice taken once, at load: live-falls-grounding.md, "The fall as a link"). 0 when either is not
/// positive and finite.
f64 film_delay_s(f64 face_length_m, f64 film_speed_m_per_s) noexcept;

/// The discharge a metre of a brink passes at critical depth for a specific energy E:
/// sqrt(g) (2E/3)^(3/2), m^2/s (the broad-crested relation the critical edge imposes). 0 for an
/// energy that is not positive.
f64 critical_discharge_m2_per_s(f64 energy_head_m, f64 gravity) noexcept;

/// The speed a sheet of `q` (m^2/s) leaves a brink with, m/s: q over Rouse's brink depth, 0.715 of
/// the critical depth (q^2 / g)^(1/3), so (g q)^(1/3) / 0.715, 1.40 times the critical section's
/// speed (live-falls-grounding.md, "The foot"). A nappe in the air is pushed by nothing along the
/// flow, so it is also the horizontal speed the water lands with. 0 for a discharge or a gravity
/// that is not positive and finite.
f64 brink_speed_m_per_s(f64 q_m2_per_s, f64 gravity) noexcept;

/// The depth of pool that takes a fall's jet in its water rather than on its floor: Rand's sequent
/// depth y_2 = 1.66 H (d_c / H)^0.81 (as stream-profile.md records it, a secondary reading; the
/// range of Rand's data is not read). 0 when either length is not positive and finite.
f64 plunge_pool_depth_m(f64 drop_m, f64 critical_depth_m) noexcept;

/// Whether a drop is a fall the link may carry: H at least three critical depths (the grounding's
/// test; under it the fall drowns into the step's hole, which a link does not hold). The caller
/// asks at load; a drop that changes at run time is not followed by a link (its delay is fixed).
bool is_free_fall(f64 drop_m, f64 critical_depth_m) noexcept;

/// The ring a link needs so that no two ticks' sums are ever merged at any world rate of at least
/// `lowest_rate`: floor(delay * 60 / lowest_rate) + 2 ticks of 1/60 s times the rate (one entry
/// partly landed and one just pushed beyond those wholly in the air). 2 for a rate that is not
/// positive and finite.
u32 fall_ring_ticks(f64 delay_s, f64 lowest_rate) noexcept;

/// A link's account since construction, in m^3, each a sum in the order the link met its terms:
///   in + filled == out + dropped + store + roundoff
/// to the rounding of these sums (each entry's pieces add to the entry exactly; see land()).
struct FallLinkLedger {
  f64 in_m3 = 0.0;        // lip sums taken
  f64 out_m3 = 0.0;       // what landed
  f64 filled_m3 = 0.0;    // put in the air by a wake: the solved discharge over one delay
  f64 dropped_m3 = 0.0;   // taken out of the air by a save
  f64 late_m3 = 0.0;      // of out, what landed a tick after the one its delay ended in
  f64 refused_m3 = 0.0;   // positive lip sums not taken: no fall, or a tick of no length
  f64 backflow_m3 = 0.0;  // negative lip sums, as a size: water the edge passed back in
  f64 roundoff_m3 = 0.0;  // what the merges' and the landed pieces' sums rounded away (signed)
  u64 merges = 0;         // a full ring's merges of its two newest entries
};

/// The brink a link's water leaves, which says what horizontal speed it leaves with. A width of 0
/// (the default) is a link that carries no momentum: a face's film (what a face hands its foot is
/// not built), or a caller that wants the mass alone.
struct FallLip {
  f64 width_m = 0.0;
  f64 gravity = 9.81;
};

/// What lands in one tick: the water, and the horizontal momentum it brings along the fall's flow,
/// over the water's density (m^3 times m/s).
struct Landing {
  f64 volume_m3 = 0.0;
  f64 momentum_m4_per_s = 0.0;
};

/// The ring of one fall. Each entry is one tick's lip sum, spread evenly over the state time that
/// tick lasted, landing the same length of time after it left: the window [end - span, end)
/// measured from the start of the next tick to be released. A tick of length t:
///   1. land(t) first: what lands in [0, t) leaves the ring, a window that ends inside the tick
///      split by length; the step then adds it to the pool's cells as a source over the tick
///      (add_foot_sources, add_foot_momentum), shared over the step's sub-steps by their lengths;
///   2. the two places step the tick;
///   3. push(lip, t) last: the lip's sum over the tick's sub-steps, landing in [delay - t, delay).
/// So water never lands in the tick it left, and the delay is state time, never a count of ticks: a
/// tick at a world rate of 0 has no length, lands nothing and moves no window.
class FallLink {
 public:
  /// `delay`: the fall's time in the air, s of state time, positive and finite, fixed at load.
  /// `entries`: the most entries the ring holds, at least 2 (fall_ring_ticks). A link given
  /// either otherwise is not valid(): it refuses every sum and fill, and lands nothing.
  /// `lip`: the brink, from which each tick's water takes the horizontal speed of its own
  /// discharge, brink_speed_m_per_s(sum / (tick * width)). The momentum rides the ring beside the
  /// water, split and merged as the water is; it decides no volume, delay or account.
  FallLink(f64 delay, u32 entries, const FallLip& lip = {});

  bool valid() const noexcept { return valid_; }
  f64 delay_s() const noexcept { return delay_s_; }
  u32 capacity() const noexcept { return capacity_; }
  /// Entries in the air.
  u32 in_flight() const noexcept { return count_; }
  /// The water in the air, m^3, summed oldest first: the link's own store in the ledger.
  f64 store_m3() const noexcept;
  /// The horizontal momentum in the air over the density, m^4/s, summed oldest first.
  f64 store_momentum_m4_per_s() const noexcept;
  const FallLinkLedger& ledger() const noexcept { return ledger_; }

  /// What lands in the coming tick of `tick_s` seconds of state time; called first in a tick.
  /// Each entry whose window starts before tick_s gives a piece: all it holds when its window ends
  /// within the tick, else its holding times the share of its remaining window inside the tick
  /// (what is overdue included, counted late). The piece is formed so that it and what the entry
  /// keeps add to what it held exactly (water_state.md, "The split by length"). Nothing, moving
  /// nothing, for a tick that is not positive and finite.
  Landing land(f64 tick_s) noexcept;
  /// land()'s water alone, m^3: one or the other, once a tick.
  f64 release(f64 tick_s) noexcept { return land(tick_s).volume_m3; }

  /// The lip's sum over the tick just stepped, m^3, with that tick's length; called last in a tick.
  /// A sum of 0 puts nothing in the air. False, taking nothing, for a negative sum (backflow), a
  /// positive sum with a tick that is not positive and finite or on a link that is not valid
  /// (refused), and a sum that is not finite. A full ring merges the sum into its newest entry, the
  /// merged window the two windows' span, the volume kept and the merge's rounding counted.
  bool push(f64 lip_m3, f64 tick_s) noexcept;

  /// A wake: the ring, empty, takes the solved discharge's water in the air, Q times the delay,
  /// landing evenly over the next delay (the baked answer: a woken link delivers Q from its first
  /// tick). False, changing nothing, when the ring is not empty or Q is negative or not finite.
  bool fill(f64 discharge_m3_per_s) noexcept;

  /// A save: the water in the air is dropped and counted (ADR-0083's seventh decision); returns it.
  f64 drop() noexcept;

 private:
  struct Entry {
    f64 left_m3 = 0.0;            // still in the air
    f64 end_s = 0.0;              // from the next tick's start to the end of its window
    f64 span_s = 0.0;             // its window's length; 0 once wholly landed
    f64 momentum_m4_per_s = 0.0;  // what is still in the air carries along the flow
  };
  void append(f64 volume_m3, f64 momentum_m4_per_s, f64 end_s, f64 span_s) noexcept;
  f64 brink_momentum(f64 volume_m3, f64 over_s) const noexcept;

  f64 delay_s_ = 0.0;
  FallLip lip_{};
  u32 capacity_ = 0;
  u32 head_ = 0;
  u32 count_ = 0;
  bool valid_ = false;
  FallLinkLedger ledger_{};
  Vector<Entry> ring_;
};

/// One fall's landing in a tick: its identity (the order feet are added in), the pool's cells under
/// its landing segment (each once), and what its link landed for the tick.
struct Foot {
  u64 id = 0;
  std::span<const u32> cells;
  f64 volume_m3 = 0.0;
  /// The horizontal momentum it brings over the density (Landing's), not negative, and the way it
  /// points in the pool's axes, a unit vector.
  f64 momentum_m4_per_s = 0.0;
  f64 direction_x = 0.0;
  f64 direction_y = 0.0;
};

/// Adds each foot's volume to `source_m_per_s` (the pool's Inputs::landing_m_per_s, nx * ny values,
/// or its source_m_per_s where the pool has none of its own) as a rate over a tick of `tick_s`,
/// shared evenly over its cells: volume / (cells * cell_area * tick_s) each. The feet are taken in
/// ascending id whatever their order in `feet`, so a pool fed by several falls steps the same bytes
/// however its links are listed. False, adding nothing, when two feet share an id, a foot names a
/// cell past the array, a foot carrying water names no cell, a volume is negative or not finite, or
/// water lands in a tick that is not positive and finite.
bool add_foot_sources(std::span<const Foot> feet, f64 tick_s, f64 cell_area_m2,
                      std::span<f64> source_m_per_s) noexcept;

/// Adds each foot's momentum to the pool's Inputs::momentum_source_x/y_m2_per_s2 (nx * ny values
/// each) as a rate over the same tick, shared evenly over the same cells and in the same order of
/// ids: momentum * direction / (cells * cell_area * tick_s) each. False, adding nothing, for what
/// add_foot_sources refuses, two arrays of different lengths, a momentum that is negative or not
/// finite, or a direction that is not finite.
bool add_foot_momentum(std::span<const Foot> feet, f64 tick_s, f64 cell_area_m2,
                       std::span<f64> momentum_x_m2_per_s2,
                       std::span<f64> momentum_y_m2_per_s2) noexcept;

// ---- the ring's windows alone -------------------------------------------------------------------

/// Which entries of a ring a tick lands, by slot: `whole` entries from `first` on (the ring's
/// order, wrapping at its capacity) land all they hold and leave the ring; the `split` after them
/// land the `share` of what they hold and keep the rest. Windows follow one another, so one entry a
/// tick is split, and two only where the rounding of two windows' ends laps them by an ulp.
struct FallPlan {
  u32 first = 0;
  u32 whole = 0;
  u32 split = 0;
  f64 share[2] = {};
};

/// Where a tick's lip sum goes: its slot, and whether it joins what the slot already holds (a full
/// ring's merge) rather than replacing it.
struct FallSlot {
  u32 slot = 0;
  bool merge = false;
};

/// FallLink's windows without its water: the arithmetic of land(), push() and fill() on the
/// windows' ends and spans, operation for operation, for a ring whose water is somewhere else.
/// That is the card's (systems/water_live's DeviceFall): the lip's sums are the card's and never
/// come back, while the ticks' lengths are known when they are recorded, so the windows are kept
/// here in double and the card is told which slots land and what share. One difference: a push here
/// always takes an entry, since only the card knows whether the sum was 0; that entry lands 0.
class FallWindows {
 public:
  FallWindows() = default;
  FallWindows(f64 delay, u32 entries);

  bool valid() const noexcept { return valid_; }
  f64 delay_s() const noexcept { return delay_s_; }
  u32 capacity() const noexcept { return capacity_; }
  u32 in_flight() const noexcept { return count_; }

  /// The coming tick's landing; called first in a tick. Nothing for a tick of no length.
  FallPlan land(f64 tick_s) noexcept;
  /// The tick just recorded; called last in a tick. False, taking no slot, for a tick of no length
  /// or windows that are not valid.
  bool push(f64 tick_s, FallSlot& out) noexcept;
  /// A wake's fill, one delay's window. False when an entry is in the air.
  bool fill(FallSlot& out) noexcept;
  void clear() noexcept;

 private:
  struct Window {
    f64 end_s = 0.0;
    f64 span_s = 0.0;
  };
  FallSlot append(f64 end_s, f64 span_s) noexcept;

  f64 delay_s_ = 0.0;
  u32 capacity_ = 0;
  u32 head_ = 0;
  u32 count_ = 0;
  bool valid_ = false;
  Vector<Window> ring_;
};

}  // namespace engine::water_state

#pragma once

// A fall as a link between two live places (roadmap W255; ADR-0084; docs/subsystems/water_state.md,
// "A fall as a link"): the water a lip's critical edge passes in a tick is in the air for a fixed
// length of state time, then lands in the pool below. The reference's half: the ring, its split by
// length, its ledger and the feet's sources. It knows no level, no position and no tile; whoever
// steps the two places calls it once a tick, release() before the step and push() after it.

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
/// to the rounding of these sums (each entry's pieces add to the entry exactly; see release()).
struct FallLinkLedger {
  f64 in_m3 = 0.0;        // lip sums taken
  f64 out_m3 = 0.0;       // what landed
  f64 filled_m3 = 0.0;    // put in the air by a wake: the solved discharge over one delay
  f64 dropped_m3 = 0.0;   // taken out of the air by a save
  f64 late_m3 = 0.0;      // of out, what landed a tick after the one its delay ended in
  f64 refused_m3 = 0.0;   // positive lip sums not taken: no fall, or a tick of no length
  f64 backflow_m3 = 0.0;  // negative lip sums, as a size: water the edge passed back in
  f64 roundoff_m3 = 0.0;  // what a full ring's merges' rounding lost (signed); none below capacity
  u64 merges = 0;         // a full ring's merges of its two newest entries
};

/// The ring of one fall. Each entry is one tick's lip sum, spread evenly over the state time that
/// tick lasted, landing the same length of time after it left: the window [end - span, end)
/// measured from the start of the next tick to be released. A tick of length t:
///   1. release(t) first: what lands in [0, t) leaves the ring, a window that ends inside the tick
///      split by length; the step then adds it to the pool's cells as a source over the tick
///      (add_foot_sources), shared over the step's sub-steps by their lengths;
///   2. the two places step the tick;
///   3. push(lip, t) last: the lip's sum over the tick's sub-steps, landing in [delay - t, delay).
/// So water never lands in the tick it left, and the delay is state time, never a count of ticks: a
/// tick at a world rate of 0 has no length, lands nothing and moves no window.
class FallLink {
 public:
  /// `delay_s`: the fall's time in the air, state time, positive and finite, fixed at load.
  /// `capacity`: the most entries the ring holds, at least 2 (fall_ring_ticks). A link given
  /// either otherwise is not valid(): it refuses every sum and fill, and lands nothing.
  FallLink(f64 delay_s, u32 capacity);

  bool valid() const noexcept { return valid_; }
  f64 delay_s() const noexcept { return delay_s_; }
  u32 capacity() const noexcept { return capacity_; }
  /// Entries in the air.
  u32 in_flight() const noexcept { return count_; }
  /// The water in the air, m^3, summed oldest first: the link's own store in the ledger.
  f64 store_m3() const noexcept;
  const FallLinkLedger& ledger() const noexcept { return ledger_; }

  /// What lands in the coming tick of `tick_s` seconds of state time, m^3; called first in a tick.
  /// Each entry whose window starts before tick_s gives a piece: all it holds when its window ends
  /// within the tick, else its holding times the share of its remaining window inside the tick
  /// (what is overdue included, counted late). The piece is formed so that it and what the entry
  /// keeps add to what it held exactly (water_state.md, "The split by length"). 0, moving
  /// nothing, for a tick that is not positive and finite.
  f64 release(f64 tick_s) noexcept;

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
    f64 left_m3 = 0.0;  // still in the air
    f64 end_s = 0.0;    // from the next tick's start to the end of its window
    f64 span_s = 0.0;   // its window's length; 0 once wholly landed
  };
  void append(f64 volume_m3, f64 end_s, f64 span_s) noexcept;

  f64 delay_s_ = 0.0;
  u32 capacity_ = 0;
  u32 head_ = 0;
  u32 count_ = 0;
  bool valid_ = false;
  FallLinkLedger ledger_{};
  Vector<Entry> ring_;
};

/// One fall's landing in a tick: its identity (the order feet are added in), the pool's cells under
/// its landing segment (each once), and what its link released for the tick.
struct Foot {
  u64 id = 0;
  std::span<const u32> cells;
  f64 volume_m3 = 0.0;
};

/// Adds each foot's volume to `source_m_per_s` (the pool's Inputs::source_m_per_s, nx * ny values)
/// as a rate over a tick of `tick_s`, shared evenly over its cells: volume / (cells * cell_area *
/// tick_s) each. The feet are taken in ascending id whatever their order in `feet`, so a pool fed
/// by several falls steps the same bytes however its links are listed. False, adding nothing, when
/// two feet share an id, a foot names a cell past the array, a foot carrying water names no cell,
/// a volume is negative or not finite, or water lands in a tick that is not positive and finite.
bool add_foot_sources(std::span<const Foot> feet, f64 tick_s, f64 cell_area_m2,
                      std::span<f64> source_m_per_s) noexcept;

}  // namespace engine::water_state

#pragma once

// **The pairs numbered again, as runs of slots** (T154; docs/subsystems/renderer.md, "The pairs are
// numbered again, and no slot moves"). When a streamed world's layout numbers its pairs again where
// the slots stand, every slot past the first that moved takes a new `first_pair`, and until T154
// each table set copied every such record out of the CPU's table again — the forest's 300,000
// slots, 29 MB a set, 16 to 24 ms of the frame's thread — while the CPU's own pass over them cost
// 3.7 to 5.8 ms more (a 96-byte record a slot, the table larger than the cache). But a slot's new
// number is a function of the run it is in: a block's slots all move by the block's distance, and
// a free run's null slots all take the run's one number. So a change says what moved as a short
// list of runs — a few per block, not a record per slot — which each table set applies on the GPU
// (`pair_expand.slang`, `pair_shift_main`), and the CPU's own table catches up a bounded number of
// slots a frame (`GpuScene`'s settle).
//
// A run either **adds** `value` to every slot's first pair in it (modulo 2^32, so a run that moves
// pairs down adds a wrapped negative) or **sets** every one to `value`. Runs are kept sorted by
// slot and disjoint; a slot no run covers keeps its number.

#include <core/base/types.h>
#include <core/containers/vector.h>

#include <algorithm>
#include <span>

namespace engine::renderer {

struct PairShift {
  u32 begin = 0;  // the first slot
  u32 end = 0;    // one past the last
  u32 value = 0;  // added (mod 2^32), or set
  u32 set = 0;    // 0: add `value`; 1: set to `value`
};
static_assert(sizeof(PairShift) == 16);  // mirrored by `pair_expand.slang`'s `uint4`

// A first pair after the run.
inline u32 shifted(const PairShift& run, u32 first_pair) noexcept {
  return run.set != 0 ? run.value : first_pair + run.value;
}

// Appends `run` behind the last one (sorted, disjoint), merged into it when they touch and do the
// same thing. An empty run is dropped.
void push_shift(Vector<PairShift>& runs, const PairShift& run);

// `runs` then `later`, as one list of runs: what a slot's number becomes when `runs` is applied and
// then `later`. Both sorted and disjoint; so is the result, with adjacent runs of the same effect
// merged. `scratch` is reused, so a list that does not outgrow the last allocates nothing.
void compose_shifts(Vector<PairShift>& runs, std::span<const PairShift> later,
                    Vector<PairShift>& scratch);

// Slots `[begin, end)` taken out of `runs`: a change wrote them, with their numbers, so nothing
// pending applies to them any more. One range, cut exactly where it is asked: the plain form the
// tests hold `sweep_shifts` to, which `GpuScene` takes many ranges out with at once (R210).
void remove_shift_range(Vector<PairShift>& runs, u32 begin, u32 end, Vector<PairShift>& scratch);

// The run covering `slot`, or null: a binary search.
const PairShift* find_shift(std::span<const PairShift> runs, u32 slot) noexcept;

// The slots `runs` cover.
u64 shift_slots(std::span<const PairShift> runs) noexcept;

// Slots `[begin, end)` to leave a list: those below `applied` take what is pending for them first,
// and those from it on drop it, because a change wrote them with their numbers.
struct ShiftCut {
  u32 begin = 0;
  u32 end = 0;
  u32 applied = 0;
};

// **Many cuts taken out of `runs` in one sweep** (R210). `cut_at(i)` is cut `i` of `cuts`, sorted
// by `begin`; they may overlap, and a slot belongs to the first that covers it. `take(run, from,
// to)` is called for the slots of a cut below its `applied` that `run` covers. A sweep reads the
// list once however many cuts it takes, where `remove_shift_range` copies the whole list a cut.
template <class CutAt, class Take>
void sweep_shifts(Vector<PairShift>& runs, u32 cuts, const CutAt& cut_at,
                  Vector<PairShift>& scratch, const Take& take) {
  if (runs.empty() || cuts == 0) return;
  scratch.clear();
  bool any = false;
  u32 c = 0;
  ShiftCut cut = cut_at(0u);
  for (const PairShift& run : runs) {
    u32 at = run.begin;
    while (at < run.end) {
      while (c < cuts && cut.end <= at) {
        if (++c < cuts) cut = cut_at(c);
      }
      if (c >= cuts || cut.begin >= run.end) {  // nothing more of this run leaves
        push_shift(scratch, PairShift{at, run.end, run.value, run.set});
        break;
      }
      if (cut.begin > at) {
        push_shift(scratch, PairShift{at, cut.begin, run.value, run.set});
        at = cut.begin;
        continue;
      }
      const u32 to = std::min(run.end, cut.end);
      if (at < cut.applied) take(run, at, std::min(to, cut.applied));
      any = true;
      at = to;
    }
  }
  if (any) runs.assign(scratch.begin(), scratch.end());  // copied back, as `compose_shifts` does
}

// **A slot settled alone takes its chunk with it** (R210): the CPU's list is cut only where a chunk
// of this many slots begins, or where a block does. A slot marked alone (a sway, a still form's
// lean) settles anywhere in a block, and until R210 each one cut the list where it stood, so no
// bound under a run a slot held. The slots beside it are given the same number they would have
// read through the list, only sooner, so nothing that reads the table can tell. Wider chunks make
// the bound smaller and a lone settle dearer: at 32 the chunks' share of a list is half a byte a
// slot, and a lone settle touches at most 32 records, once a numbering.
inline constexpr u32 k_settle_chunk = 32;

// Slots of `ranges` (sorted, disjoint; `begin` and `end` members) settled: each widened to whole
// chunks, `take(run, from, to)` called for what is pending there, and all of it out of `runs`.
template <class Range, class Take>
void settle_shifts(Vector<PairShift>& runs, std::span<const Range> ranges,
                   Vector<PairShift>& scratch, const Take& take) {
  sweep_shifts(
      runs, static_cast<u32>(ranges.size()),
      [&ranges](u32 i) {
        const u32 begin = ranges[i].begin / k_settle_chunk * k_settle_chunk;
        const u32 end = (ranges[i].end + k_settle_chunk - 1) / k_settle_chunk * k_settle_chunk;
        return ShiftCut{begin, end, end};
      },
      scratch, take);
}

// What `expand_shifts` found: runs of slots, and the slots in them all.
struct ShiftExpansion {
  u32 runs = 0;
  u32 slots = 0;
};

// **The slots numbered again and not copied, whose pairs are written again** (T154): the adds of
// `shifts` (a free run's slots, set, are null) below `slots_end`, less `copies` (sorted, disjoint),
// as runs `{begin, end, the runs' slots before this one, 0}` for `pair_expand_runs_main`'s search.
// Counted when `out` is null, and written there otherwise: a frame counts them to size its staging
// and writes them straight into it, so no list of them is kept. A copy of one slot cuts these runs
// where it stands, so a list would have no bound but the slots (R210). `out` is only written, in
// order: it may be mapped device memory.
template <class Range>
ShiftExpansion expand_shifts(std::span<const PairShift> shifts, std::span<const Range> copies,
                             u32 slots_end, PairShift* out) {
  ShiftExpansion made;
  const u32 count = static_cast<u32>(copies.size());
  u32 c = 0;
  for (const PairShift& shift : shifts) {
    if (shift.set != 0) continue;
    u32 at = shift.begin;
    const u32 last = std::min(shift.end, slots_end);
    while (at < last) {
      while (c < count && copies[c].end <= at)
        ++c;
      const u32 stop = c < count ? std::min(last, std::max(at, copies[c].begin)) : last;
      if (stop > at) {
        if (out != nullptr) out[made.runs] = PairShift{at, stop, made.slots, 0};
        ++made.runs;
        made.slots += stop - at;
      }
      at = c < count && copies[c].begin <= stop ? std::max(stop, copies[c].end) : stop;
    }
  }
  return made;
}

// The fewest slots a block or a free run holds (`k_block_instance_granularity`, tile_layout.h).
inline constexpr u32 k_shift_piece_slots = 4;

// **The most runs a list over a tail of `slots` slots can hold** (T215; by blocks since R210), for
// a caller that hands over at most `tiles` blocks a change (0: it declared none). Every list here
// is a change's, a table set's composed ones, the CPU's or the scratch, and each holds at most:
//
// - **a run a piece**, a piece being a live block or a free run a numbering found free. A block is
//   written whole when it is placed, which takes its slots out of every list, and every numbering
//   since moved all of it by one distance; so what is pending is one thing over the whole block,
//   whatever layouts were composed. A free run is set to one number, and the parts of it that a
//   change wrote are taken out, which leaves the free runs there were before it, each whole: at
//   most one a live block, since none ends the table and no two touch. So `2 * tiles + 1` pieces;
//   and pieces are disjoint and at least `k_shift_piece_slots` long, so never more than the tail
//   holds of those, which is the bound when no `tiles` was declared.
// - **and, in the CPU's and a change's, a cut a chunk**: a settled slot takes its chunk
//   (`k_settle_chunk`), and so do the slots a block rewritten from its middle keeps in the chunk
//   the rewrite begins in (`written_cut`, tile_layout.h). A table set's list keeps such a block's
//   run whole instead, since the frame's copy of the written slots wins over it.
//
// Until R210 it was the tail's slots, a run each, because a lone settle and a rewrite cut a list
// anywhere. **At the bound nothing is dropped**: a list is a `Vector`, so a caller that hands over
// more blocks than it declared (an assertion in debug, a warning once in release) grows it, one
// allocation on that frame, and every run is kept.
u32 shift_run_bound(u32 slots, u32 tiles) noexcept;

// `runs` given room for `shift_run_bound(slots, tiles)` runs, when it has less.
void reserve_shift_runs(Vector<PairShift>& runs, u32 slots, u32 tiles);

}  // namespace engine::renderer

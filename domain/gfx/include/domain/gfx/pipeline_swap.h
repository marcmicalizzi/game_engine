#pragma once

// **A settings change's list, swapped at a frame's boundary, with no device** (roadmap R405, its
// first part; ADR-0087 decision 9; docs/experiments/pipelines-before-the-first-frame.md, section
// 8; gfx.md, "A settings change swapped at a frame's boundary").
//
// A setting that keys a pipeline (the shadows mode, the resolve's classes, an output's format), a
// shader's hot reload and a developer's change through the protocol each name a new list of
// pipelines. ADR-0087 decides that the new list is made on the pipeline queue while the old one
// goes on drawing, and that the two swap at a frame's boundary. This header is that swap's
// bookkeeping and nothing else: it makes no pipeline, opens no device, reads no clock and calls no
// queue. Its owner wants the list it names on the queue (`PipelineQueue::want` or the runner's,
// with `PipelineWantKind::settings`), reads that region's state at each frame's start, and hands
// it to `boundary`, which says whether this frame draws the new list and which list's pipelines
// may now be destroyed.
//
// **The rules.**
//   - **The old list draws until every entry of the new one is made.** `drawn()` changes only in
//     `boundary`, and only when the pending change's region is `ready`: a frame is given one
//     table whole, never part of each.
//   - **The swap is once, at a boundary.** A region that becomes ready between two boundaries is
//     swapped at the next; a change is swapped at most once, and its region is handed back to be
//     released on the queue at that boundary (its entries are the drawn list's now, owned by the
//     owner's table, not by the queue).
//   - **A second change supersedes the first, it does not queue behind it.** `ask` while a change
//     pends hands back the pending change's region to release: the queue then never starts its
//     entries not started, and one in flight finishes (a driver's call cannot be cut short) and is
//     the owner's to destroy once its job has ended. A superseded list is never drawn. Asking for
//     the list already drawn while another pends supersedes the pending one and pends nothing;
//     asking for the list already pending changes nothing.
//   - **The old list is kept until the last frame that drew it is done.** At the swap the drawn
//     list becomes the retiring list, handed back to be destroyed at the first boundary at least
//     `frames_in_flight` frames after the swap (the renderer's rule for a fact set, R402b: the
//     frame before the swap was the last to draw it, and its slot has been waited on by then). One
//     list retires at a time: a change made ready while the last swap's list is still retiring
//     waits a boundary or two for it, and is counted (`held_by_retired`).
//   - **A failed list is never drawn**: its region is handed back to be released, the drawn list
//     stays, and `state()` says so until the next `ask`.
//   - **A table is named by an id the swap deals, never by its list's key** (`PipelineTableId`).
//     A key names what a list is (the settings it is made for) and recurs: a change from A to B
//     and back to A within the frames in flight would name the table going in and the table going
//     out alike. The id names one table, made once and destroyed once: the load's is 1, each ask
//     deals the next, and `drawn`, `pending`, `retiring` and every id `boundary` hands back are
//     ids. The key is kept for what it is good for: telling an ask for the drawn or the pending
//     list from a new one (`drawn_list`, `pending_list`).
//   - **Its region ids are its own**: `k_settings_region_base` with the table's id in its low bits,
//     so a settings region never shares an id with a streamed region (whose ids the streamer forms
//     below that base), and a region names the table it is made for.
//   - **The owner keys a change's entries with its region** (`hash_combine` of the pipeline's key
//     and `PipelineSwapAsk::want`): the queue keeps an entry `ready` after its pipeline has been
//     destroyed (destroying is R404's, never the queue's), so a list asked again after it retired
//     must be new entries, made again, as R402b's fact set mixes its generation into its key.
//
// **Not synchronized**: the frame's thread owns it. Frame indices are the owner's, strictly
// increasing from one boundary to the next.

#include <core/base/types.h>
#include <domain/gfx/pipeline_queue.h>

namespace engine::gfx {

// A list of pipelines as its owner names it: a hash over what keys it (the settings that choose
// pipelines, the modules' hashes). 0 names no list.
using PipelineListKey = u64;

// One table of made pipelines, as the swap names it: dealt once, never reused. 0 names none.
using PipelineTableId = u64;

// The load's table, which the frames draw before any change.
inline constexpr PipelineTableId k_load_table = 1;

// The first region id a settings change is wanted under; the streamer's ids stay below it. A
// change's region is this base with its table's id added.
inline constexpr PipelineRegionId k_settings_region_base = u64{1} << 63;

struct PipelineSwapConfig {
  // Frames recorded before one is waited on (`FrameContext::frames_in_flight`): a table taken out
  // at the swap of frame s is destroyed at the first boundary of frame s + frames_in_flight or
  // later. 0 is taken as 1.
  u32 frames_in_flight = 2;
};

// What `ask` hands back: the table to make, the region to want its entries under, and what a
// superseded change leaves.
struct PipelineSwapAsk {
  PipelineTableId table = 0;        // the new pending table, to make into; 0: none
  PipelineRegionId want = 0;        // want the asked list's entries under it (kind settings)
  PipelineRegionId release = 0;     // a superseded change's region, to release on the queue
  PipelineTableId superseded = 0;   // that change's table: destroyed once its job has ended
};

// What `boundary` hands back.
struct PipelineSwapStep {
  bool swapped = false;            // this frame draws the table `drawn()` names, put in now
  PipelineTableId retire = 0;      // a table whose pipelines may be destroyed now; 0: none
  PipelineRegionId release = 0;    // a swapped or failed change's region, to release; 0: none
  PipelineTableId failed = 0;      // a pending table that failed now and will never be drawn
};

enum class PipelineSwapState : u8 {
  idle,     // nothing pending
  pending,  // a change's table is being made; the drawn table draws
  failed,   // the last change's table failed; the drawn table draws, until the next ask
};

struct PipelineSwapCounts {
  u64 asked = 0;             // asks that named a list other than the drawn and the pending ones
  u64 unchanged = 0;         // asks for the list already drawn with nothing pending, or pending
  u64 superseded = 0;        // pending changes replaced by a later ask before their swap
  u64 swapped = 0;           // swaps made
  u64 failed = 0;            // pending changes whose table failed
  u64 retired = 0;           // tables handed back for destruction after their last frame
  u64 frames_waited = 0;     // boundaries at which a change pended and was not swapped
  u64 longest_frames = 0;    // the most boundaries one change waited before its swap
  u64 held_by_retired = 0;   // boundaries a ready change waited for the last swap's table to go
};

class PipelineSwap {
 public:
  // `drawn_list` is the list the load's table (`k_load_table`) was made for.
  PipelineSwap(PipelineListKey drawn_list, const PipelineSwapConfig& config) noexcept;

  // A change asks for the list `list` (not 0).
  PipelineSwapAsk ask(PipelineListKey list) noexcept;

  // At a frame's start, after its slot's wait and before anything is recorded: `frame` is the
  // frame about to be recorded, and `pending_state` the pending change's region state as the
  // queue reads it now (`region_state(pending_region())`; read nothing when `pending_region()` is
  // 0). A pending region the queue does not know (`unknown`, never wanted or already released) is
  // not ready and is waited on: the owner's fault, which the cases do not make.
  PipelineSwapStep boundary(u64 frame, PipelineRegionState pending_state) noexcept;

  PipelineTableId drawn() const noexcept { return drawn_; }
  PipelineListKey drawn_list() const noexcept { return drawn_list_; }
  PipelineTableId pending() const noexcept { return pending_; }  // 0: none
  PipelineListKey pending_list() const noexcept { return pending_list_; }
  PipelineRegionId pending_region() const noexcept {
    return pending_ != 0 ? k_settings_region_base + pending_ : 0;
  }
  PipelineTableId retiring() const noexcept { return retiring_; }  // 0: none
  PipelineSwapState state() const noexcept { return state_; }
  const PipelineSwapCounts& counts() const noexcept { return counts_; }

 private:
  void clear_pending() noexcept;

  PipelineSwapConfig config_;
  PipelineTableId drawn_ = k_load_table;
  PipelineListKey drawn_list_ = 0;
  PipelineTableId pending_ = 0;
  PipelineListKey pending_list_ = 0;
  PipelineTableId next_table_ = k_load_table + 1;
  u64 waited_ = 0;  // boundaries the pending change has waited
  PipelineTableId retiring_ = 0;
  u64 retire_at_ = 0;  // the first frame at whose boundary `retiring_` may be destroyed
  PipelineSwapState state_ = PipelineSwapState::idle;
  PipelineSwapCounts counts_;
};

const char* pipeline_swap_state_name(PipelineSwapState state) noexcept;

}  // namespace engine::gfx
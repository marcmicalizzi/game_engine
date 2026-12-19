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
//     `boundary`, and only when the pending change's region is `ready`: a frame is given one list
//     whole, never part of each.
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
//   - **Its region ids are its own**: `k_settings_region_base` and up, a sequence the swap hands
//     out, so a settings region never shares an id with a streamed region (whose ids the streamer
//     forms below that base).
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

// The first region id a settings change is wanted under; the streamer's ids stay below it.
inline constexpr PipelineRegionId k_settings_region_base = u64{1} << 63;

struct PipelineSwapConfig {
  // Frames recorded before one is waited on (`FrameContext::frames_in_flight`): a list taken out
  // at the swap of frame s is destroyed at the first boundary of frame s + frames_in_flight or
  // later. 0 is taken as 1.
  u32 frames_in_flight = 2;
};

// What `ask` hands back: a region to want the new list's entries under, and one to release.
struct PipelineSwapAsk {
  PipelineRegionId want = 0;     // want the asked list's entries under it (kind settings); 0: none
  PipelineRegionId release = 0;  // a superseded change's region, to release on the queue; 0: none
};

// What `boundary` hands back.
struct PipelineSwapStep {
  bool swapped = false;            // this frame draws the list `drawn()` names, put in now
  PipelineListKey retire = 0;      // a list whose pipelines may be destroyed now; 0: none
  PipelineRegionId release = 0;    // a swapped or failed change's region, to release; 0: none
  PipelineListKey failed = 0;      // a pending list that failed now and will never be drawn
};

enum class PipelineSwapState : u8 {
  idle,     // nothing pending
  pending,  // a change's list is being made; the drawn list draws
  failed,   // the last change's list failed; the drawn list draws, until the next ask
};

struct PipelineSwapCounts {
  u64 asked = 0;             // asks that named a list other than the drawn and the pending ones
  u64 unchanged = 0;         // asks for the list already drawn with nothing pending, or pending
  u64 superseded = 0;        // pending changes replaced by a later ask before their swap
  u64 swapped = 0;           // swaps made
  u64 failed = 0;            // pending changes whose list failed
  u64 retired = 0;           // lists handed back for destruction after their last frame
  u64 frames_waited = 0;     // boundaries at which a change pended and was not swapped
  u64 longest_frames = 0;    // the most boundaries one change waited before its swap
  u64 held_by_retired = 0;   // boundaries a ready change waited for the last swap's list to retire
};

class PipelineSwap {
 public:
  // `drawn_list` is the list the frames draw now (the load's).
  PipelineSwap(PipelineListKey drawn_list, const PipelineSwapConfig& config) noexcept;

  // A change asks for the list `list` (not 0).
  PipelineSwapAsk ask(PipelineListKey list) noexcept;

  // At a frame's start, after its slot's wait and before anything is recorded: `frame` is the
  // frame about to be recorded, and `pending_state` the pending change's region state as the
  // queue reads it now (`region_state(pending_region())`; read nothing when `pending_region()` is
  // 0). A pending region the queue does not know (`unknown`, never wanted or already released) is
  // not ready and is waited on: the owner's fault, which the cases do not make.
  PipelineSwapStep boundary(u64 frame, PipelineRegionState pending_state) noexcept;

  PipelineListKey drawn() const noexcept { return drawn_; }
  PipelineListKey pending() const noexcept { return pending_; }  // 0: none
  PipelineRegionId pending_region() const noexcept { return pending_region_; }
  PipelineListKey retiring() const noexcept { return retiring_; }  // 0: none
  PipelineSwapState state() const noexcept { return state_; }
  const PipelineSwapCounts& counts() const noexcept { return counts_; }

 private:
  PipelineSwapConfig config_;
  PipelineListKey drawn_ = 0;
  PipelineListKey pending_ = 0;
  PipelineRegionId pending_region_ = 0;
  PipelineRegionId next_region_ = k_settings_region_base;
  u64 waited_ = 0;  // boundaries the pending change has waited
  PipelineListKey retiring_ = 0;
  u64 retire_at_ = 0;  // the first frame at whose boundary `retiring_` may be destroyed
  PipelineSwapState state_ = PipelineSwapState::idle;
  PipelineSwapCounts counts_;
};

const char* pipeline_swap_state_name(PipelineSwapState state) noexcept;

}  // namespace engine::gfx

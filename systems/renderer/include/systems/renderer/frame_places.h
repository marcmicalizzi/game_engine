#pragma once

// **The frame's place** (docs/subsystems/renderer.md, "The frame's place"; roadmap R419, T383).
//
// A table the host writes through a mapping while a frame is recorded, and that a *later* frame
// reads as "last frame's" (the pool pass's second write, `MotionPass::previous`), cannot take its
// region by frame slot. `FrameContext::begin_frame` waits only for the frame that last had the
// slot, so with N frames in flight the frames k-1 .. k-N+1 may all be on the card while frame k is
// recorded, and frame k+1 reads frame k's region while frame k+N writes it: at two in flight the
// writer is the very next frame. That was T383 on the trees' part poses and R419 on the deform
// table and everything its records name by address.
//
// So such a table takes its region from a **place**: one index for the frame, stepped once for
// every recording the queue accepted, over the `k_places` regions each of those tables has. A
// place is a type of its own and nothing converts a `u32` into one, so a frame slot cannot be
// handed where a place is wanted; the one door from an index, `place_at`, is for walking every
// region (a creation loop, a record written into every copy, a test), never for a frame's write.
//
// **The rule it keeps.** With N frames in flight and M = `k_places`, the place a recording writes
// is not the own place of any of the N-1 frames before it (M >= N), nor, where `previous` answers,
// the place any of them reads as last frame's (M >= N + 1). At one and two frames in flight both
// hold; at three the first holds and `previous` answers none, so the second write reads this
// frame's inputs there (a deformed vertex's motion is then its instance's and the camera's).
//
// **It steps at the submission, not at the write.** `write` is a function of the last *committed*
// place, so a recording that failed, or that the queue refused, is written again into the same
// place, which no frame on the card was told to read; and each recording of a frame drawn again
// (`render_offscreen`'s growth, the measured runs' redraw, a capture's cycle) is a frame of its
// own on the card and steps once. `SceneRenderer::submit_recorded` commits beside the frame
// steps' commit, for an accepted recording alone.
//
// Nothing here allocates, waits or touches the device; a renderer holds one by value.

#include <core/base/types.h>

namespace engine::renderer {

class FramePlaces;

// Which region of a place-keyed table: 0 to `FramePlaces::k_places` - 1. Never a frame slot.
class FramePlace {
 public:
  constexpr FramePlace() noexcept = default;
  constexpr u32 index() const noexcept { return index_; }
  friend constexpr bool operator==(FramePlace a, FramePlace b) noexcept {
    return a.index_ == b.index_;
  }

 private:
  friend class FramePlaces;
  friend constexpr FramePlace place_at(u32 region) noexcept;
  constexpr explicit FramePlace(u32 region) noexcept : index_(region) {}
  u32 index_ = 0;
};

class FramePlaces {
 public:
  // The regions a place-keyed table has. `gpu_scene.h` holds it equal to `k_joint_slots`, the
  // count those tables were made with before they were keyed by place.
  static constexpr u32 k_places = 3;
  // Whether a renderer with this many frames in flight may write a place-keyed table at all. A
  // recording writes the place the recording `k_places` before it wrote, and the frame's start has
  // waited only for the one `in_flight` before, so past `k_places` that frame may still be on the
  // card, reading the place as its own. `SceneRenderer::create` refuses such a count for a scene
  // that has one of the tables.
  static constexpr bool fits(u32 in_flight) noexcept { return in_flight <= k_places; }

  // A renderer's start: no frame committed, so `previous` answers none until one is. The count is
  // the renderer's frames in flight, which decides whether last frame's place may be read at all.
  constexpr void reset(u32 frames_in_flight) noexcept {
    committed_ = k_places - 1;
    frames_in_flight_ = frames_in_flight > 0 ? frames_in_flight : 1;
    any_ = false;
    commits_ = 0;
  }
  // The place the recording being made writes: the same answer until `commit`.
  constexpr FramePlace write() const noexcept { return FramePlace{(committed_ + 1) % k_places}; }
  // The last committed recording's place, into `out`. False, and `out` untouched, before the first
  // commit and with as many frames in flight as places, when the frame after this one could write
  // that place while this one's second write still reads it.
  constexpr bool previous(FramePlace& out) const noexcept {
    if (!any_ || frames_in_flight_ >= k_places) return false;
    out = FramePlace{committed_};
    return true;
  }
  // The queue took the recording: its place is now last frame's, and the next recording writes
  // the place after it.
  constexpr void commit() noexcept {
    committed_ = (committed_ + 1) % k_places;
    any_ = true;
    ++commits_;
  }
  // The place before `place` in the order the places are written (the census's last poses).
  static constexpr FramePlace before(FramePlace place) noexcept {
    return FramePlace{(place.index_ + k_places - 1) % k_places};
  }
  constexpr u32 frames_in_flight() const noexcept { return frames_in_flight_; }
  // Recordings committed since `reset`: what a case counts frames by, where a redraw is two.
  constexpr u64 commits() const noexcept { return commits_; }

 private:
  u32 committed_ = k_places - 1;
  u32 frames_in_flight_ = 1;
  bool any_ = false;
  u64 commits_ = 0;
};

// The one door from an index to a place, for code that walks **every** region of a table (index
// taken modulo the count). A frame's write takes `FramePlaces::write()` and never this.
constexpr FramePlace place_at(u32 region) noexcept {
  return FramePlace{region % FramePlaces::k_places};
}

}  // namespace engine::renderer

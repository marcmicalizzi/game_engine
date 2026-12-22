#pragma once

// **Which picture an offscreen replay's mark is** (roadmap T378 and S126; docs/subsystems/apps.md,
// "Marker captures are frames of a run").
//
// A mark is pressed on a tick and a replay draws a frame every few ticks (four at 240 Hz), so a
// mark falls on its frame's last tick one time in four. That one is the loop's own frame, read
// back. For the other three there are two answers:
//
//   - **a draw of its own** (the default): the mark's camera and clocks, over the frame's last
//     poses, placements and wind. The view is the mark's to the tick, but the picture is one more
//     frame in the run: every animated character in it stands still against the frame before, the
//     histories take it in, and the replay from there on is not the run without the mark.
//   - **the frame that ran its tick** (`view.replay.marks_as_frames`), read back as the first kind
//     is: up to three ticks late (12.5 ms), with the motion the run's frame had, and nothing drawn
//     that the run did not draw (but for the normals channel, which is a frame of its own). This is
//     what a defect that lives in the history needs — a trail behind an animal whose clip changed
//     is only there in the frame the run drew.

#include "fly_camera.h"

#include <core/base/types.h>

namespace engine::view {

// The rule: whether a mark on `mark_tick` is the frame that has just run through `now_tick`. The
// caller asks only for marks the run has reached. `orbit` is the session's camera mode, whose
// marks the default draws from their own camera even on the frame's last tick.
constexpr bool mark_is_frame(u64 mark_tick, u64 now_tick, bool orbit, bool as_frames) noexcept {
  return as_frames ? mark_tick <= now_tick : mark_tick == now_tick && !orbit;
}

// The same for `session` where it stands, with `view.replay.marks_as_frames` read.
bool mark_is_frame(const FlySession& session, u64 mark_tick) noexcept;

// Whether any mark the session has reached, from `next` on, is the frame just drawn: what decides
// that the loop reads it back before anything else is drawn over it.
bool marks_want_frame(const FlySession& session, u32 next) noexcept;

}  // namespace engine::view

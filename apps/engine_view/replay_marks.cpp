#include "replay_marks.h"

#include <foundation/tunables/tunables.h>

namespace engine::view {

namespace {

tunables::Bool replay_marks_as_frames{
    "view.replay.marks_as_frames", false,
    "An offscreen replay's --marker-captures reads back the frame that ran each mark's tick, up to "
    "three ticks late, and never draws the mark's own camera into the run (S126)"};

}  // namespace

bool mark_is_frame(const FlySession& session, u64 mark_tick) noexcept {
  return mark_is_frame(mark_tick, session.tick().value, session.orbit(),
                       replay_marks_as_frames.get());
}

bool marks_want_frame(const FlySession& session, u32 next) noexcept {
  const auto& markers = session.trajectory().markers;
  const u64 now = session.tick().value;
  for (u32 m = next; m < markers.size() && markers[m].tick <= now; ++m) {
    if (mark_is_frame(session, markers[m].tick)) return true;
  }
  return false;
}

}  // namespace engine::view

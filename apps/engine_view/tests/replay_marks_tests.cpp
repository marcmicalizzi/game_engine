// **Which picture a replay's mark is** (replay_marks.h, S126; docs/subsystems/apps.md, "Marker
// captures are frames of a run"), with no GPU in every configuration: the rule off, which is
// T378's, the rule on, and the session's form of it over a log with marks on each of a frame's four
// ticks.

#include "../fly_camera.h"
#include "../replay_marks.h"

#include <foundation/input/input_log.h>
#include <foundation/tunables/tunables.h>

#include <doctest/doctest.h>

#include <string>
#include <string_view>
#include <vector>

using namespace engine;

namespace {

constexpr u32 k_key_m = 16;  // the default map's `marker`, an SDL scancode

// A tunable put back at its default when the case ends, however it ends.
struct Restored {
  tunables::Tunable* tunable;
  explicit Restored(std::string_view name) : tunable(tunables::find(name)) {}
  Restored(const Restored&) = delete;
  Restored& operator=(const Restored&) = delete;
  ~Restored() {
    if (tunable != nullptr) tunable->reset();
  }
};

}  // namespace

TEST_CASE("replay marks: off, the last tick's mark is its frame; on, every mark reached is") {
  // Off: the last tick alone, and never an orbit's.
  static_assert(view::mark_is_frame(240, 240, false, false));
  static_assert(!view::mark_is_frame(239, 240, false, false));
  static_assert(!view::mark_is_frame(237, 240, false, false));
  static_assert(!view::mark_is_frame(240, 240, true, false));
  // On: whichever of the frame's ticks it was pressed on, in either camera mode.
  static_assert(view::mark_is_frame(240, 240, false, true));
  static_assert(view::mark_is_frame(237, 240, false, true));
  static_assert(view::mark_is_frame(237, 240, true, true));
  // A mark the run has not reached is no frame yet.
  static_assert(!view::mark_is_frame(241, 240, false, true));
  CHECK_FALSE(view::mark_is_frame(241, 240, false, false));
}

TEST_CASE("replay marks: a session's marks ask for the frame by the tunable") {
  Restored as_frames("view.replay.marks_as_frames");
  REQUIRE(as_frames.tunable != nullptr);
  CHECK(as_frames.tunable->is_default());

  // One mark a frame of four ticks: on the last tick, the third, the second and the first.
  const std::vector<u64> pressed = {4, 7, 10, 13};
  input::InputLog log;
  const input::ActionMap map = view::default_fly_map();
  log.set_map(map);
  for (const u64 tick : pressed) {
    log.record(input::RawEvent{SimTick{tick}, input::Source::Key, k_key_m, 1.0f, 0});
    log.record(input::RawEvent{SimTick{tick + 1}, input::Source::Key, k_key_m, 0.0f, 0});
  }
  view::SessionHeader header;
  header.ticks = 16;
  for (const bool on : {false, true}) {
    CAPTURE(on);
    std::string error;
    REQUIRE_MESSAGE(as_frames.tunable->set_from_text(on ? "true" : "false", &error), error);
    view::FlySession session;
    REQUIRE_MESSAGE(session.start(map, header, &error), error);
    u32 cursor = 0;
    u32 next = 0;
    for (u32 frame = 0; frame < 4; ++frame) {
      CAPTURE(frame);
      cursor = session.run(log.events(), cursor, SimTick{u64{4} * (frame + 1)});
      REQUIRE(session.trajectory().markers.size() == frame + 1);
      CHECK(session.trajectory().markers[frame].tick == pressed[frame]);
      const bool is_frame = on || frame == 0;  // only the first is on its frame's last tick
      CHECK(view::mark_is_frame(session, pressed[frame]) == is_frame);
      CHECK(view::marks_want_frame(session, next) == is_frame);
      next = frame + 1;
      CHECK_FALSE(view::marks_want_frame(session, next));  // none left that the run has reached
    }
  }
}

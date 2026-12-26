// The GPU timer's room (T448; docs/subsystems/gfx.md, "GPU timers"): a zone begun past the most a
// frame holds is timed by nobody, and the frame's results say how many were.

#include "raster_path.h"

#include <core/base/types.h>
#include <domain/gfx/device.h>
#include <domain/gfx/frame.h>
#include <domain/gfx/gpu_timer.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <string>

using namespace engine;

// Two frame slots, so a count kept on the timer and not on its slot would come back with another
// frame's results. The first frame opens one zone more than there is room for and the next exactly
// the room; then two past it, one inside the other and both inside the last kept zone, whose own
// end must still close it and theirs nothing; then none.
TEST_CASE("gfx: a full timer counts the zones it drops and the next frame drops none") {
  gfx::Device device;
  if (!gfx_test::open_device(device)) return;
  constexpr u32 k_slots = 2;
  constexpr u32 k_room = 3;
  constexpr u32 k_opened[] = {k_room + 1, k_room, k_room + 2, 0, 0, 0};
  constexpr u32 k_frames = 6;
  constexpr const char* k_names[] = {"zone 0", "zone 1", "zone 2", "zone 3", "zone 4"};

  std::string error;
  gfx::FrameContext frames;
  REQUIRE_MESSAGE(frames.create(device, k_slots, &error), error);
  gfx::GpuTimer timer;
  REQUIRE_MESSAGE(timer.create(device, k_slots, k_room, &error), error);
  CHECK(timer.max_zones() == k_room);

  u64 last = 0;
  for (u32 f = 0; f < k_frames; ++f) {
    CAPTURE(f);
    gfx::CommandList commands = frames.begin_frame();
    timer.begin_frame(commands, frames.slot());
    // What came back is the frame that last used this slot: none for the first two.
    const u32 opened = f < k_slots ? 0u : k_opened[f - k_slots];
    const u32 kept = std::min(opened, k_room);
    CHECK(timer.zones_opened() == opened);
    CHECK(timer.zones_dropped() == opened - kept);
    CHECK(timer.results().size() == kept);
    for (u32 z = 0; z < timer.results().size(); ++z)
      CHECK(std::string(timer.results()[z].name) == k_names[z]);  // the first ones begun

    // The frame of two too many opens them inside its last kept zone, one in the other; every other
    // frame opens its zones in a row.
    const bool nested = k_opened[f] == k_room + 2;
    for (u32 z = 0; z < k_opened[f]; ++z) {
      timer.begin(commands, k_names[z]);
      if (!nested || z + 1 < k_room) timer.end(commands);
    }
    if (nested) {
      for (u32 open = 0; open < 3; ++open)
        timer.end(commands);
    }
    timer.end_frame(commands);
    last = frames.end_frame();
    REQUIRE(last != 0);
  }
  CHECK(frames.wait(last));
  timer.destroy();
  CHECK(timer.zones_opened() == 0);
  CHECK(timer.zones_dropped() == 0);
  frames.destroy();
  device.destroy();
}

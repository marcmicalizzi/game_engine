#include "replay_ground.h"

#include <foundation/tunables/tunables.h>
#include <systems/renderer/flythrough.h>

#include <cstdio>
#include <string_view>

namespace engine::view {

namespace {

tunables::Bool replay_ground_wait{
    "view.replay.ground_wait", false,
    "An offscreen replay waits for each of its ground's rebuilds whatever its log says its session "
    "did, so its pictures are the same on every run (W247; --terrain-async still wins)"};

}  // namespace

GroundSteps offscreen_ground_steps(bool terrain_async, const SessionHeader* replay,
                                   bool ground_moves, bool replay_wait) noexcept {
  if (terrain_async) return GroundSteps{true, "flag"};
  if (replay != nullptr && replay_wait) return GroundSteps{false, "tunable"};
  if (replay != nullptr && ground_moves) return GroundSteps{false, "moving"};
  if (replay != nullptr && replay->has_ground) return GroundSteps{replay->ground_behind, "log"};
  return GroundSteps{false, "offscreen"};
}

GroundSteps offscreen_ground_steps(bool terrain_async, const SessionHeader* replay,
                                   bool ground_moves) noexcept {
  return offscreen_ground_steps(terrain_async, replay, ground_moves, replay_ground_wait.get());
}

void finish_ground_waits(const GroundSteps& steps, std::span<const scene::FrameRecord> records,
                         scene::FlythroughSummary& summary, std::FILE* replay_line) {
  if (!summary.ground_waits.has_value())
    renderer::summarize_ground_waits(records, renderer::k_ground_wait_frame_ms, summary);
  if (!summary.ground_waits.has_value()) return;
  summary.ground_waits->steps = steps.behind ? "behind" : "waited";
  summary.ground_waits->source = steps.source;
  if (replay_line != nullptr) std::fputs(replay_ground_line(steps, summary).c_str(), replay_line);
}

std::string replay_ground_line(const GroundSteps& steps, const scene::FlythroughSummary& summary) {
  if (!summary.ground_waits.has_value() || summary.ground_waits->frames == 0) return {};
  const scene::FlythroughGroundWaits& w = *summary.ground_waits;
  const char* why =
      std::string_view(steps.source) == "tunable"
          ? "view.replay.ground_wait asked it to, so its pictures are the recording's"
      : std::string_view(steps.source) == "moving"
          ? "its ground moves in time and the walker stands on the fields the frames drew, so a "
            "replay waits for them to walk the recording's walk whatever its log says (W262)"
      : std::string_view(steps.source) == "log"
          ? "its log says its session waited for them"
          : "its log does not say how its session stepped them (recorded before 2026-12-03); a "
            "replay read for time passes --terrain-async";
  char line[512];
  std::snprintf(line, sizeof line,
                "engine-view: this replay waited for its ground's rebuilds in %u frames, %.1f ms "
                "in all (the longest %.1f ms, the first frame %.1f ms), which its session's frames "
                "did not if it stepped them behind; %s\n",
                w.frames, w.sum_ms, w.max_ms, w.first_ms, why);
  return line;
}

}  // namespace engine::view

#pragma once

// **How a run steps its ground's rebuilds, and what a replay that steps them behind promises**
// (W247, W248; docs/subsystems/tileset.md, "An offscreen replay's long frames (F38)").
//
// An offscreen run waits for each of its ground's rebuilds inside the frame that asked for it, so
// it draws the same pictures on every run; a window steps them behind its frames and never waits.
// A replay of a window's walk that waits measures waits the walk never had (the forest's replay of
// 2026-12-01: 1,384 frames, 217 s), so a session's header says how it stepped them and a replay
// steps them the same way unless told otherwise:
//
//   1. `--terrain-async` on the command line: behind (`flag`). It wins over everything below.
//   2. A replay with `view.replay.ground_wait` set: waited (`tunable`), the log notwithstanding.
//   3. A replay whose ground moves in time (a moving terrain at a rate not zero): waited
//      (`moving`), the log notwithstanding, because there the walker stands on the fields the
//      frames drew, and a replay's walk and module state are a promise to a game's author.
//   4. A replay whose session header has a `ground` block: as it says (`log`).
//   5. Otherwise waited (`offscreen`): every offscreen flight, and every replay of a log recorded
//      before the block existed, as they always did.
//
// **What a replay that steps behind still promises**: the camera's trajectory and the walk's state
// chain and hash, bit for bit, because neither reads the drawn layout — the walker stands on the
// ground's own source, and the drawn ground feeds only its error statistic
// (`max_ground_error_m`, asked resident-only and skipped when unread: walk.cpp, `drawn_at`). What
// it gives up is the pictures, which then depend on when each rebuild landed and so on the
// machine, as a window's do. On moving sand (`--time-rate` not 0) the walker's collision follows
// the pair the frames swapped in, so a walk replayed behind there would be the machine's: rule 3
// waits instead, unless the flag says otherwise (roadmap W262 makes that walk the clock's). A
// replay meant to draw the recording's pictures again (marker captures compared byte for byte)
// sets `view.replay.ground_wait`.
//
// W248's half: whatever stepped it, the summary carries the frames whose wait passed
// `renderer::k_ground_wait_frame_ms` (`FlythroughSummary.ground_waits`), and an offscreen replay
// that waited prints one line saying so, before its summary.

#include "fly_camera.h"

#include <cstdio>
#include <schemas/scene.h>
#include <span>
#include <string>

namespace engine::view {

struct GroundSteps {
  bool behind = false;
  // "flag", "tunable", "moving", "log", "offscreen" or "window"
  const char* source = "offscreen";
};

// The rule above. `replay` is the replay's session header, null for any other offscreen run;
// `ground_moves` whether the run's terrain moves in time (its provider moves and its rate is not
// zero: what the walker's `drawn` pair follows); `replay_wait` is `view.replay.ground_wait` (the
// overload without it reads the tunable).
GroundSteps offscreen_ground_steps(bool terrain_async, const SessionHeader* replay,
                                   bool ground_moves, bool replay_wait) noexcept;
GroundSteps offscreen_ground_steps(bool terrain_async, const SessionHeader* replay,
                                   bool ground_moves) noexcept;
inline constexpr GroundSteps k_window_ground_steps{true, "window"};

// Fills `summary.ground_waits` from `records` when nothing filled it yet (a run that kept records
// and flew no `--benchmark`), and its `steps` and `source` from `steps`; then, with `replay_line`,
// writes `replay_ground_line` there (a replay's stderr).
void finish_ground_waits(const GroundSteps& steps, std::span<const scene::FrameRecord> records,
                         scene::FlythroughSummary& summary, std::FILE* replay_line = nullptr);

// The one line an offscreen replay that waited prints (W248), empty when it waited for nothing:
// how many frames, how long, and why it waited.
std::string replay_ground_line(const GroundSteps& steps, const scene::FlythroughSummary& summary);

}  // namespace engine::view

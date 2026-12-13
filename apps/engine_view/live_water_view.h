#pragma once

// A scene's live domain in engine-view (roadmap W191; ADR-0081 decisions 5, 13 and 15;
// docs/subsystems/water_live.md, "A scene's domain"; docs/subsystems/apps.md, "engine-view's
// scheduler"). The scene file's `live_water` block is made here, from the renderer's one read of
// the file (which carries it and reads nothing of it); a domain whose tier is `Live` makes the
// capability's `LiveWater`, a `sim::SimScheduler` at 60 Hz with `water_live.ticks` in it, and the
// renderer's frame step that records the ticks it owes. A scene with none makes nothing: no
// scheduler, no step, no summary block. The capability's switch, `ENGINE_VIEW_WATER_LIVE`, is read
// once, in live_water_view.cpp; without it a `Live` domain is refused with the registry's form of
// sentence.

#include <core/base/types.h>
#include <core/json/json_value.h>

#include <string>

namespace engine::gfx {
class Device;
}  // namespace engine::gfx
namespace engine::renderer {
class SceneRenderer;
struct SceneData;
struct SceneFileOptions;
}  // namespace engine::renderer
namespace engine::water_live {
class LiveWater;
}  // namespace engine::water_live

namespace engine::view {

class FlySession;
class MainThreadCall;

/// Takes the scene's `live_water` block as the renderer's read of the file carried it
/// (`renderer::SceneData::live_water`; none for a scene with none, `scene_path` for the sentences)
/// and, for a live domain, makes the domain, the scheduler and the frame step on `renderer`; the
/// bed from the scene's drawn ground and its baked water from the same `scene` (W211,
/// water_live.md, "A domain over a scene's own ground"). True with nothing made for a scene with
/// none or a baked one; true with the domain running baked (one line on stderr, the summary saying
/// why) when the device refuses it, whether at the read's trial (`SceneData::live_water_refused`,
/// W227: its start body then drawn baked) or here; false with a sentence for a block the capability
/// refuses, a live domain in a build without the capability, or the one refusal the trial could not
/// foresee, a device that made the domain's step at the read and refuses it here when the reader
/// left its start body out of the drawing (`SceneData::live_water_start`, R266), naming both.
bool live_water_load(const renderer::SceneData& scene, const std::string& scene_path,
                     const gfx::Device& device, renderer::SceneRenderer& renderer,
                     std::string* error);

/// What the scene's read is told of the live water. `options.live_water` (R266): whether this run
/// draws a scene's live domain, which is this build running it and the run lifting grid bodies
/// (`lifts_grid`: not under `--stream`). A live block's start body is then the domain's water and
/// the reader draws nothing baked of it, where the file has a grid body to draw the domain and
/// `device` makes the domain's step when the reader asks (`options.live_water_trial`, W227; ADR-0081
/// decision 12): a device that refuses it leaves the body drawn baked and the domain runs baked.
/// `options.live_water_look` (W335): the same, with `water_live.mixed.look` on, so a channel that
/// runs into a mixed area is not drawn while the host draws its tiles
/// (docs/experiments/water-tile-bodies.md). Both false without the capability, where every body is
/// drawn and a live block is refused. `device` must outlive the scene's read. **The trial uses the
/// device's queue, so it runs on the main thread**: a read on the main thread passes no
/// `main_thread` and the trial runs where it is asked; the window's background load passes its
/// hand-over (main_thread_call.h), and the trial is handed to the main thread, which answers it
/// between loading frames; a hand-over that has closed answers no, and the body is drawn baked.
void live_water_claims(bool lifts_grid, const gfx::Device& device, MainThreadCall* main_thread,
                       renderer::SceneFileOptions& options) noexcept;

/// Once for each frame the host hands over, before the `submit_frame` (or the capture) that draws
/// it: the scheduler is stepped up to `world_ticks` 60 Hz ticks since the run began (a frame drawn
/// again owes none; 0 steps nothing, for a session whose tick observer steps it), at
/// `world_rate`, and the next recording is armed with what is owed.
void live_water_frame(u64 world_ticks, f64 world_rate);

/// A timed flight's frame (ADR-0081 decision 7), from the flight's `before_frame` hook: the state
/// starts again from its load at warm-up frame 0 of every repeat (`restart_here`); a recorded path
/// frame owes one 60 Hz tick at `world_rate`; warm-ups and the drain owe none; then it arms.
bool live_water_flight(bool restart_here, bool recorded, f64 world_rate, std::string* error);

/// A window's or a replay's session: a tick observer chaining the one set before it (ADR-0081
/// decision 5), stepping the scheduler to step k at session tick k * session_hz / 60, the world
/// rate read from `world_rate` where each step falls due. Nothing without a live domain.
void live_water_attach(FlySession& session, u32 session_hz, const f64* world_rate);

/// The summary's block (`FlythroughSummary.live_water`): call once the device is idle. Null for a
/// scene with no domain.
JsonValue live_water_summary();

/// Removes the frame step and frees the domain (before the renderer goes).
void live_water_end(renderer::SceneRenderer& renderer);

/// The scene's domain, for a reader in the frame (W192's drawing); null without one.
water_live::LiveWater* live_water() noexcept;

}  // namespace engine::view

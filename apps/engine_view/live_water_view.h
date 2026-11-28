#pragma once

// A scene's live domain in engine-view (roadmap W191; ADR-0081 decisions 5, 13 and 15;
// docs/subsystems/water_live.md, "A scene's domain"; docs/subsystems/apps.md, "engine-view's
// scheduler"). The scene file's `live_water` block is read here, beside the renderer's read (which
// carries it and reads nothing of it); a domain whose tier is `Live` makes the capability's
// `LiveWater`, a `sim::SimScheduler` at 60 Hz with `water_live.ticks` in it, and the renderer's frame
// step that records the ticks it owes. A scene with none makes nothing: no scheduler, no step, no
// summary block. The capability's switch, `ENGINE_VIEW_WATER_LIVE`, is read once, in
// live_water_view.cpp; without it a `Live` domain is refused with the registry's form of sentence.

#include <core/base/types.h>
#include <core/json/json_value.h>

#include <string>

namespace engine::gfx {
class Device;
}  // namespace engine::gfx
namespace engine::renderer {
class SceneRenderer;
}  // namespace engine::renderer
namespace engine::water_live {
class LiveWater;
}  // namespace engine::water_live

namespace engine::view {

/// Reads `scene_path`'s `live_water` block and, for a live domain, makes the domain, the scheduler
/// and the frame step on `renderer`. True with nothing made for a scene with none or a baked one;
/// true with the domain running baked (one line on stderr, the summary saying why) when the device
/// refuses it; false with a sentence for a block that cannot be read, or a live domain in a build
/// without the capability.
bool live_water_load(const std::string& scene_path, const gfx::Device& device,
                     renderer::SceneRenderer& renderer, std::string* error);

/// Once for each frame the host hands over, before its `begin_frame` (or the capture that draws
/// it): the scheduler is stepped up to `world_ticks` 60 Hz ticks since the run began (a frame drawn
/// again owes none), at `world_rate`, and the next recording is armed with what is owed.
void live_water_frame(u64 world_ticks, f64 world_rate);

/// The summary's block (`FlythroughSummary.live_water`): call once the device is idle. Null for a
/// scene with no domain.
JsonValue live_water_summary();

/// Removes the frame step and frees the domain (before the renderer goes).
void live_water_end(renderer::SceneRenderer& renderer);

/// The scene's domain, for a reader in the frame (W192's drawing); null without one.
water_live::LiveWater* live_water() noexcept;

}  // namespace engine::view

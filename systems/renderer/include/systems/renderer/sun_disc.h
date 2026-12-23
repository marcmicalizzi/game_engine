#pragma once

// **The sun's and the moon's shadows soften with distance, on the renderer's side** (roadmap R455;
// docs/experiments/sun-disc-shadows.md; renderer.md, "A shadow that softens with distance"): the
// switch, the constant it sets on the resolve's pipelines, and the rule that says each frame which
// point of the disc its rays take. What a pixel makes of that word is shaders/sun_disc.slang's.

#include <core/base/types.h>
#include <domain/gfx/pipeline.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/view_set.h>

namespace engine::renderer {

// `renderer.shadow.sun_disc`. Off, the default: every ray to the disc's middle, as ever. On: a
// point of the disc that changes with the pixel and the frame, only where the engine's own
// accumulation settles it. Forced: the same with nothing to settle it, which is raw grain and for a
// measurement of the rays' cost.
enum class SunDisc : u32 { Off = 0, On = 1, Forced = 2 };
SunDisc sun_disc_tunable() noexcept;

// Sets `gfx::k_spec_sun_disc` on `spec` where the switch is not off and the shadows are traced;
// leaves it as it was otherwise, so with the switch off every pipeline's word is the one before
// R455. Read when the pipelines are made, so the switch is set before the renderer is.
void sun_disc_specialize(gfx::Specialization& spec, bool traced_shadows) noexcept;

// A new frame's share of the blend past which it settles nothing: at a share w the settled picture
// keeps w / (2 - w) of one frame's variance, a nineteenth at the default 0.1 and a seventh here.
inline constexpr f32 k_sun_disc_most_weight = 0.25f;

// Whether a renderer of these settings settles the sample under `On`: the engine's accumulation is
// on or in its mean mode, no provider stands in for it, its cycle has at least four offsets, and
// neither of its light witnesses is on (both take a pixel whose light changed for one whose history
// is stale, and here the light of a penumbra changes every frame). Outside the mean mode also a
// share of at most `k_sun_disc_most_weight`, and views that are not `resampled` from a wider source
// (`ViewSet::resample`), which the accumulation gives no history.
bool sun_disc_settles(const ResolvedSettings& resolved, bool resampled) noexcept;

// What a frame knows when its word is chosen.
struct SunDiscFrame {
  u64 frames_since_reset = 0;  // 0: no frame before it
  u32 phases = 1;              // the accumulation's cycle
  f32 offset_x = 0.0f;         // the frame's own sub-pixel offset, (-0.5, 0.5)
  f32 offset_y = 0.0f;
  f32 turn_px = 0.0f;  // how far the view turned since the last frame, in pixels at its middle
};

// A turn past this many pixels a frame is a fast one: 24 degrees a second at 60 frames a second,
// 55 degrees and 2160 rows.
inline constexpr f32 k_sun_disc_fast_turn_px = 16.0f;

// Kept from frame to frame by the renderer.
struct SunDiscState {
  u64 steady = 0;  // frames since the last with no history or a fast turn
  Camera last{};
  bool seen = false;
  bool warned = false;
};

// **The frame's word** (gfx::pack_sun_disc) under `On`. No **whole frame** without a history is
// bare grain; a single pixel uncovered while the view is steady is one raw sample, which this rule
// cannot see (docs/experiments/sun-disc-shadows.md, "A frame with no history"):
// - A frame with no frame before it (the first, a cut, a resize, the first after a debug view): 0,
//   the disc's middle, the hard edge every frame had before R455.
// - The frames after it take the frame's own point of the disc, the same for every pixel at first,
//   so what a pixel with no history shows is an edge, moved within its penumbra; each pixel's own
//   turn of the sequence grows with the frames, to the whole of it after one cycle.
// - A fast turn is 0 as well, and the growth starts again after it. One moved point for every pixel
//   would not do: the accumulation holds a moving pixel's history to its neighbours this frame,
//   which would all agree, so the edge would jump about its band from frame to frame.
u32 sun_disc_word(const SunDiscFrame& frame, SunDiscState& state) noexcept;

// The word where every frame of the cycle weighs the same or nothing settles it (the mean mode;
// `Forced`): the frame's point and each pixel's whole turn, from the first frame.
u32 sun_disc_whole_word(f32 offset_x, f32 offset_y) noexcept;

// How far the middle of the picture moved when a camera turned from `from` to `to`, in pixels of a
// view `rows` high; its place is not asked.
f32 sun_disc_turn_px(const Camera& from, const Camera& to, u32 rows) noexcept;

}  // namespace engine::renderer

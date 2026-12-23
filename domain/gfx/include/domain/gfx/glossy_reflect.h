#pragma once

// **Glossy reflections between a mirror and a matte** (roadmap R456; docs/subsystems/renderer.md,
// the section of that name; docs/experiments/glossy-reflections.md): what the CPU and the shaders
// (glossy_lobe.slang, glossy_reflect.slang) agree on, and the rule that says which of its two forms
// a frame draws. Off by default (`renderer.reflect.glossy`), and then no pipeline sets the
// constant, no frame writes a block, and no material is marked past the mirror's own end.

#include <core/base/types.h>

#include <cstddef>

namespace engine::gfx {

// glossy_reflect.slang's `k_scene_glossy`: 1 only where the switch is on and the pipeline's scene
// has a material that may reflect. Unset, it is 0 and every line behind it folds away.
inline constexpr u32 k_spec_scene_glossy = 456u;

// The band, in perceptual roughness (alpha is its square, `brdf_alpha`). To `k_glossy_mirror_end`
// the pixel is the mirror ray it is with the switch off; from there to `k_glossy_lobe_whole` the
// sample is spread from none of the lobe's width to all of it; from `k_glossy_fade_from` the
// ambient takes the traced light's place, wholly at `k_glossy_end`.
inline constexpr f32 k_glossy_mirror_end = 0.10f;  // k_reflect_roughness_full, held by a test
inline constexpr f32 k_glossy_lobe_whole = 0.20f;
inline constexpr f32 k_glossy_fade_from = 0.30f;
inline constexpr f32 k_glossy_end = 0.40f;
// The specular share a sample's worth is divided by is never taken under this: a channel the
// surface reflects less of than a ten-thousandth of draws nothing an encode can show.
inline constexpr f32 k_glossy_least_share = 1e-4f;
// The phases of the forced sample's cycle where nothing accumulates (`renderer.reflect.glossy=2`,
// the cost's flight): the accumulation's own default count.
inline constexpr u32 k_glossy_forced_phases = 16u;
// A new frame's settled share past which a blend is no history to settle a sample in: at a share a
// the settled picture keeps a / (2 - a) of one frame's variance, a nineteenth at the default 0.1
// and a seventh here (`renderer.reconstruction.weight` may be set to 1, which keeps all of it).
inline constexpr f32 k_glossy_most_weight = 0.25f;
// And a cycle of fewer phases than this holds too few directions to be a lobe.
inline constexpr u32 k_glossy_least_phases = 4u;

// One view's block for a frame, behind the resolve's own buffer's other blocks, at
// `ResolveParams::glossy_frame` bytes from the lights.
struct GlossyFrame {
  u64 motion = 0;           // u32[width * height]: this frame's motion words for the view
  u64 prev_visibility = 0;  // u64[width * height]: last frame's visibility for the view
  u32 phase = 0;            // of the accumulation's cycle
  u32 flags = 0;            // k_glossy_*
  u32 pair_count = 0;       // the scene's pairs, which bound a name of last frame's
  u32 pad = 0;
};
static_assert(sizeof(GlossyFrame) == 32);
static_assert(offsetof(GlossyFrame, phase) == 16);

// The frame's pixels draw a sample of the lobe; clear, one ray down its middle.
inline constexpr u32 k_glossy_sampled = 1u;
// And only the pixels whose surface last frame drew: the two addresses are read.
inline constexpr u32 k_glossy_tracked = 2u;
// Last frame's names may be read through this frame's pair table.
inline constexpr u32 k_glossy_names = 4u;

// `renderer.reflect.glossy`'s values.
inline constexpr u32 k_glossy_off = 0u;
inline constexpr u32 k_glossy_on = 1u;
inline constexpr u32 k_glossy_force_sample = 2u;
inline constexpr u32 k_glossy_force_middle = 3u;

// What a frame knows of its history.
struct GlossyHistory {
  bool accumulates = false;  // the engine's own accumulation runs, blend or mean
  bool mean = false;         // as the plain mean of a cycle, which nobody sees before its end
  bool resampled = false;    // the views are drawn from wider sources: no pixel-for-pixel history
  bool vectors = false;      // this frame's motion is written before the resolve reads it
  bool names = false;        // last frame's pairs still name what they named
  // The accumulation restarts a pixel whose light changed over a still surface
  // (`renderer.reconstruction.light_follow`, `light_moments`), which a sampled pixel's does.
  bool witnessed = false;
  u32 phases = 1;  // of the accumulation's cycle
  u64 frames = 0;            // since the last reset, this one counted
  f32 weight = 1.0f;         // a new frame's share once the history is long
};

// **Which form a frame draws** (renderer.md, "Glossy reflections between a mirror and a matte", "A
// frame with no history"): the flags of its blocks. A sample is one direction of a wide lobe, so it
// is drawn only where a history will hold it down to the blend's settled share: not with the
// accumulation off, not in the frames after a reset whose own share is larger (a first frame, a
// cut), and pixel by pixel not where last frame drew something else (a fast turn's edge, what a
// mover uncovers), which the shader asks of the two buffers under `k_glossy_tracked`.
constexpr u32 glossy_frame_flags(u32 mode, const GlossyHistory& history) noexcept {
  if (mode == k_glossy_force_sample) return k_glossy_sampled;
  if (mode != k_glossy_on || !history.accumulates || history.witnessed) return 0u;
  if (history.phases < k_glossy_least_phases) return 0u;
  if (history.mean) return k_glossy_sampled;
  if (history.resampled || !history.vectors) return 0u;
  if (history.weight > k_glossy_most_weight) return 0u;
  if (static_cast<f32>(history.frames) * history.weight < 1.0f) return 0u;
  return k_glossy_sampled | k_glossy_tracked | (history.names ? k_glossy_names : 0u);
}

}  // namespace engine::gfx

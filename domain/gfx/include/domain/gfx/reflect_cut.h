#pragma once

// **A distance past which a smooth surface traces no mirror ray** (roadmap R253;
// docs/subsystems/renderer.md, "A distance past which no mirror ray is traced";
// `renderer.reflect.cut_m`, 0 = off). A pane a few pixels wide across the city pays a pixel what
// the facade across the street pays: one ray and its hit's shadow ray. With a cut, a pixel whose
// surface stands at the cut or farther from the eye traces nothing and takes the **sky alone**
// along its mirror direction, which is what a ray that met nothing already gives it; from
// `1 - k_reflect_cut_fade` of the cut to the cut the ray's picture is mixed towards that sky, so
// at the cut the ray's share is zero and there is no step where the rays stop. A pixel in that band
// traces its whole ray: only the pixels from the cut on are spared one.
//
// Mirrored by surface_reflect.slang's `surface_reflect_near`, operation for operation.

#include <core/base/types.h>

namespace engine::gfx {

// The specialization constant surface_reflect.slang's `k_reflect_cut_m` is: the cut in whole
// metres, set only on a ray-traced resolve pipeline of a scene with a smooth material, and only
// where `renderer.reflect.cut_m` is over 0. Unset it is 0, every line of the cut folds away, and
// every smooth pixel traces as it did.
inline constexpr u32 k_spec_reflect_cut = 253u;

// The share of the cut the fade takes: the last quarter. SOURCE-OWED: the engine's own choice, not
// a published width; a wider band is a softer hand-off and keeps more of its rays' pixels at a part
// of their picture, a narrower one the reverse.
inline constexpr f32 k_reflect_cut_fade = 0.25f;

// The ray's share of what a smooth pixel reflects, `distance_m` from the eye: 1 to three quarters
// of the cut, 0 from the cut on, linear between; 1 everywhere where the cut is 0. A pixel traces
// where this is over 0.
inline constexpr f32 reflect_cut_weight(f32 distance_m, u32 cut_m) noexcept {
  if (cut_m == 0u) return 1.0f;
  const f32 cut = static_cast<f32>(cut_m);
  const f32 near_share = (cut - distance_m) / (cut * k_reflect_cut_fade);
  if (near_share >= 1.0f) return 1.0f;
  return near_share > 0.0f ? near_share : 0.0f;
}

}  // namespace engine::gfx

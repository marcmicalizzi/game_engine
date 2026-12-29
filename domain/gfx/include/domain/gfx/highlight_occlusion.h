// An indirect highlight that respects creases and the direction it reflects, on the CPU (R458;
// docs/experiments/highlight-occlusion.md): shaders/highlight_occlusion.slang operation for
// operation in f32, and the resolve's constant. The lobe it is a closed form of is brdf.slang's,
// whose mirror is tests/brdf_reference.h; the sum of it the form is held to is
// tests/highlight_occlusion_reference.h.
#pragma once

#include <core/base/types.h>
#include <core/math/math.h>

#include <algorithm>
#include <cmath>

namespace engine::gfx {

// The resolve's specialization constant (visibility_resolve.slang, `k_highlight_occlusion`): 0, the
// module's default, compiles none of it and the highlight takes the ambient at the normal times the
// occlusion map, as before; else one of the two values below, and any other is 0's picture.
inline constexpr u32 k_spec_highlight_occlusion = 458u;
// The ambient along the lobe's own direction, and the lobe's own share of the opening (R458).
inline constexpr u32 k_highlight_along_lobe = 1u;
// The sky and the ground by the share of the lobe on each side of the world's horizon, under the
// same share of the opening (R539; highlight_horizon.h).
inline constexpr u32 k_highlight_horizon = 2u;

// brdf.slang's `k_min_n_dot_v`.
inline constexpr f32 k_highlight_min_n_dot_v = 1e-4f;

// shaders/highlight_occlusion.slang, function by function.
inline Vec3 highlight_direction(Vec3 normal, Vec3 view, f32 n_dot_v, f32 alpha) noexcept {
  const Vec3 mirror = normal * (2.0f * n_dot_v) - view;
  return normalize(mirror + (normal - mirror) * alpha);
}

inline f32 highlight_slope_mass(f32 edge, f32 n_dot_v, f32 alpha2) noexcept {
  const f32 reach = edge + n_dot_v;
  const f32 m = alpha2 + (edge - n_dot_v) / reach;
  const f32 q = 4.0f * alpha2 * (1.0f - edge * edge) / (reach * reach);
  return 0.5f * (1.0f - m / std::sqrt(m * m + q));
}

inline f32 highlight_rough_mass(f32 edge, f32 n_dot_v) noexcept {
  return std::max((1.0f - edge) - n_dot_v * std::log((1.0f + n_dot_v) / (edge + n_dot_v)), 0.0f);
}

inline f32 highlight_open_share(f32 n_dot_v, f32 alpha, f32 open) noexcept {
  if (open >= 1.0f) return 1.0f;
  const f32 c = std::max(n_dot_v, k_highlight_min_n_dot_v);
  const f32 edge = std::sqrt(1.0f - std::max(open, 0.0f));
  const f32 alpha2 = alpha * alpha;
  const f32 slopes = highlight_slope_mass(edge, c, alpha2) / highlight_slope_mass(0.0f, c, alpha2);
  const f32 rough = highlight_rough_mass(edge, c) / highlight_rough_mass(0.0f, c);
  return std::clamp(slopes + (rough - slopes) * alpha, 0.0f, 1.0f);
}

}  // namespace engine::gfx

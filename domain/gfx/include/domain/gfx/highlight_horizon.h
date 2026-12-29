// The world's horizon in an indirect highlight, on the CPU (R539; docs/experiments/
// highlight-horizon.md, "The form in single precision"): shaders/highlight_horizon.slang operation
// for operation in f32. The double it is held to is tests/highlight_horizon_reference.h's
// `horizon_two_ramps`, **which is not to be copied here**: in 32 bits those lines are out by a
// tenth beside a level floor, and the shader has why.
//
// Each call stands for the shader's intrinsic of its name: std::sqrt, std::atan2, std::fabs
// (`abs`), std::min and std::max; dot, cross, length and saturate are core/math's, the same terms.
#pragma once

#include <core/base/types.h>
#include <core/math/math.h>

#include <algorithm>
#include <cmath>

namespace engine::gfx {

// The shader's constants, by its names.
inline constexpr f32 k_highlight_horizon_f0 = 0.04f;
inline constexpr f32 k_highlight_horizon_f0_rise = 6.25f;
inline constexpr f32 k_highlight_horizon_alpha_rise = 4.0f;
inline constexpr f32 k_highlight_horizon_one = 1e-14f;

// The view and the world's up as the surface sees them.
struct HighlightHorizonFrame {
  f32 n_dot_v = 0.0f;    // at least 0
  f32 across = 0.0f;     // how long the view is along the surface
  f32 up_normal = 0.0f;  // up's height over the surface
  f32 up_along = 0.0f;   // up along the tangent, the surface's direction towards the eye
  f32 up_aside = 0.0f;   // up across the view's plane, at least 0
};

// shaders/highlight_horizon.slang, function by function.
inline HighlightHorizonFrame highlight_horizon_frame(Vec3 normal, Vec3 view, Vec3 up) noexcept {
  HighlightHorizonFrame f;
  const f32 n_dot_v = dot(normal, view);
  const Vec3 once = view - normal * n_dot_v;
  const Vec3 along = once - normal * dot(once, normal);
  f.across = length(along);
  f.up_normal = dot(normal, up);
  if (f.across > 0.0f) {
    const Vec3 tangent = along / f.across;
    f.up_along = dot(up, tangent);
    f.up_aside = std::fabs(dot(up, cross(normal, tangent)));
  } else {
    f.up_along = length(up - normal * f.up_normal);
    f.up_aside = 0.0f;
  }
  f.n_dot_v = std::max(n_dot_v, 0.0f);
  return f;
}

inline f32 highlight_horizon_widening(Vec3 f0, f32 alpha) noexcept {
  const f32 largest = std::max(f0.x, std::max(f0.y, f0.z));
  const f32 by_f0 = saturate((largest - k_highlight_horizon_f0) * k_highlight_horizon_f0_rise);
  return alpha * (by_f0 * std::min(1.0f, k_highlight_horizon_alpha_rise * alpha));
}

inline f32 highlight_horizon_share(const HighlightHorizonFrame& f, Vec3 f0, f32 alpha) noexcept {
  const f32 lean = highlight_horizon_widening(f0, alpha);
  const f32 keep = 1.0f - lean;
  const f32 wide = 2.0f * alpha / (1.0f + lean);
  const f32 unit = 1.0f / std::sqrt(keep * keep + lean * lean + 2.0f * lean * keep * f.n_dot_v);
  const f32 high = (keep * f.n_dot_v + lean) * unit;
  const f32 off = keep * f.across * unit;
  const f32 px = wide * (high * f.up_along + off * f.up_normal);
  const f32 py = wide * high * f.up_aside;
  const f32 pz = high * f.up_normal - off * f.up_along;
  const f32 qx = wide * off;
  const f32 qz = high;
  const f32 pp = px * px + py * py + pz * pz;
  const f32 qq = qx * qx + qz * qz;
  const f32 apart = pz * qx - qz * px;
  if (px * px + py * py <= k_highlight_horizon_one * pp) return pz > 0.0f ? 1.0f : 0.0f;
  if (apart * apart + py * py * qq <= k_highlight_horizon_one * pp * qq)
    return px * qx + pz * qz > 0.0f ? 1.0f : 0.0f;
  const f32 p = std::sqrt(pp);
  const f32 q = std::sqrt(qq);
  const f32 p_high = pz / p;
  const f32 q_high = qz / q;
  const f32 on_rim = std::atan2(py, -px);
  const f32 on_world = std::atan2(p * py * qx, px * apart - qz * py * py);
  const f32 on_surface = std::atan2(q * py, -apart);
  return saturate((on_rim + p_high * on_world + q_high * on_surface) / (k_pi * (1.0f + q_high)));
}

inline Vec3 highlight_horizon_sky_direction(Vec3 lobe) noexcept {
  if (lobe.y >= 0.0f) return lobe;
  const f32 level = lobe.x * lobe.x + lobe.z * lobe.z;
  if (level <= k_highlight_horizon_one) return Vec3{1.0f, 0.0f, 0.0f};
  return Vec3{lobe.x, 0.0f, lobe.z} / std::sqrt(level);
}

}  // namespace engine::gfx

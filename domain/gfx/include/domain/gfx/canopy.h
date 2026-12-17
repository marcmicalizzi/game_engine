// The canopy's own attenuation on the CPU (G250; docs/experiments/grass-shadows-g249.md, "10. The
// canopy's own attenuation (G250)"): what the renderer writes into `ResolveParams::canopy_*`, and
// `canopy_gap`, shaders/canopy.slang's function operation for operation in f32. The double-precision
// mirror the two are held to is tests/canopy_reference.h.
#pragma once

#include <core/base/types.h>

#include <cmath>

namespace engine::gfx {

// Campbell's ratio of the leaves' ellipsoid (horizontal over vertical semi-axis) for an erect grass
// canopy: wheat at flag-leaf ligulation measured about 0.5, a mean leaf angle near 70 degrees (Liu,
// Baret, Abichou and others 2021, read; the page's table). 1 is the spherical distribution the
// sward's ground bake uses (`exp(-0.5 L)` from straight above).
inline constexpr f32 k_canopy_chi = 0.5f;
// The clumping index: 1, leaves placed at random (chosen on the page: Liu 2021 read 0.67 to 0.79 for
// wheat in rows, and a sward is not sown in rows).
inline constexpr f32 k_canopy_clumping = 1.0f;
// shaders/canopy.slang's `k_canopy_min_sin`.
inline constexpr f32 k_canopy_min_sin = 1e-4f;

// Campbell's denominator `chi + 1.774 (chi + 1.182)^-0.733` (Campbell 1986, as Albasha 2020 eq. 12
// gives it; read secondary): chi = 1 gives 2.0013, so k = 0.4997 / sin(beta), the spherical law.
inline f64 canopy_denominator(f64 chi) noexcept {
  return chi + 1.774 * std::pow(chi + 1.182, -0.733);
}

// shaders/canopy.slang's `canopy_gap`, operation for operation.
inline f32 canopy_gap(f32 lai_over_d, f32 chi, f32 sin_beta, f32 above) noexcept {
  const f32 tau = lai_over_d * above;
  if (!(tau > 0.0f)) return 1.0f;
  if (!(sin_beta > k_canopy_min_sin)) return 0.0f;
  const f32 s2 = sin_beta * sin_beta;
  return std::exp(-(tau * std::sqrt(chi * chi * s2 + (1.0f - s2)) / sin_beta));
}

}  // namespace engine::gfx

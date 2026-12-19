// **The canopy's own attenuation** (G250; docs/experiments/grass-shadows-g249.md, "12. The
// canopy's own attenuation (G250)"). No bindings and no entry points, like brdf.slang: the resolve
// includes it, and `domain/gfx/include/domain/gfx/canopy.h` is the same arithmetic on the CPU,
// operation for operation, held against the double-precision mirror
// `domain/gfx/tests/canopy_reference.h`.
//
// The gap law (Monsi and Saeki's Beer–Lambert for leaves): the share of the sun's direct light that
// reaches a point with one-sided leaf area L above it, per ground area, is `exp(-k(beta) Omega L)`,
// beta the sun's elevation over the canopy's plane and Omega the clumping index. With Campbell's
// ellipsoidal leaf angles, `k = sqrt(chi^2 + cot^2 beta) / D(chi)`, D the denominator
// `chi + 1.774 (chi + 1.182)^-0.733` the CPU computes once (`gfx::canopy_denominator`), so here
// `k = sqrt(chi^2 sin^2 beta + cos^2 beta) / (D sin beta)`: one square root and one exponential, and
// no cotangent to overflow at a grazing sun.

#pragma once

// Campbell's chi for an erect grass canopy: gfx::k_canopy_chi (canopy.h has the source).
static const float k_canopy_chi = 0.5;

// Below this sine of the sun's elevation (0.0057 degrees) the sun is taken to be in the canopy's
// plane: no direct light reaches any depth of it. gfx::k_canopy_min_sin.
static const float k_canopy_min_sin = 1e-4;

// The share of the sun that reaches a point of the canopy. `lai_over_d`: Omega L / D(chi), the whole
// canopy's leaf area over the denominator; `chi`: Campbell's ratio of the leaves' ellipsoid;
// `sin_beta`: the sine of the sun's elevation over the canopy's plane; `above`: the share of the
// canopy's leaf area above the point, [0, 1]. Exactly 1 where nothing is above or nothing is asked,
// so a pixel the law does not reach multiplies its sun by 1 and keeps its bytes.
float canopy_gap(float lai_over_d, float chi, float sin_beta, float above) {
  const float tau = lai_over_d * above;
  if (!(tau > 0.0)) return 1.0;
  if (!(sin_beta > k_canopy_min_sin)) return 0.0;
  const float s2 = sin_beta * sin_beta;
  return exp(-(tau * sqrt(chi * chi * s2 + (1.0 - s2)) / sin_beta));
}

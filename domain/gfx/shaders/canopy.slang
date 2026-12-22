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

// How a kind's leaves lean (G316; gfx::k_canopy_lean, row for row): by the step its material
// declares (`leaf_lean_step`, material.slang), chi; D(k_canopy_chi) / D(chi), which takes a leaf
// area over the one denominator to the other's; and chi / D(chi), the leaves' projection straight
// up, with the rest of a unit vector, the card law's pair (sward_card.slang). Row 0 declares
// nothing: the canopy above. A table and not the formula, so a pixel takes no power and the CPU's
// numbers. **Typed twice**: a shader includes no header, so a changed row is changed in canopy.h
// too, and only the rows a case draws are held to it.
static const float4 k_canopy_lean_undeclared = float4(k_canopy_chi, 1.0, 0.292093904, 0.956389644);
static const float4 k_canopy_lean[16] = {
    k_canopy_lean_undeclared,
    float4(0.250000000, 1.060926014, 0.154945010, 0.987923096),
    float4(0.297301779, 1.051020774, 0.182541366, 0.983198174),
    float4(0.353553391, 1.038066930, 0.214403984, 0.976745070),
    float4(0.420448208, 1.021325735, 0.250858759, 0.968023700),
    float4(0.500000000, 1.000000000, 0.292093904, 0.956389644),
    float4(0.594603558, 0.973298275, 0.338085033, 0.941115567),
    float4(0.707106781, 0.940532087, 0.388517967, 0.921441148),
    float4(0.840896415, 0.901240654, 0.442726750, 0.896656581),
    float4(1.000000000, 0.855324433, 0.499670105, 0.866215785),
    float4(1.189207115, 0.803155651, 0.557968532, 0.829862107),
    float4(1.414213562, 0.745628017, 0.616012755, 0.787736178),
    float4(1.681792831, 0.684116538, 0.672132777, 0.740430638),
    float4(2.000000000, 0.620342888, 0.724793503, 0.688966166),
    float4(2.378414230, 0.556173234, 0.772769669, 0.634686568),
    float4(2.828427125, 0.493398373, 0.815258236, 0.579097581)};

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

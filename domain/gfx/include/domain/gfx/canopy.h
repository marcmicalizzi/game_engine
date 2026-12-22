// The canopy's own attenuation on the CPU (G250; docs/experiments/grass-shadows-g249.md, "12. The
// canopy's own attenuation (G250)"): what the renderer writes into `ResolveParams::canopy_*`, and
// `canopy_gap`, shaders/canopy.slang's function operation for operation in f32. The
// double-precision mirror the two are held to is tests/canopy_reference.h.
#pragma once

#include <core/base/types.h>

#include <cmath>

namespace engine::gfx {

// Campbell's ratio of the leaves' ellipsoid (horizontal over vertical semi-axis) for an erect grass
// canopy: wheat at flag-leaf ligulation measured about 0.5, a mean leaf angle near 70 degrees (Liu,
// Baret, Abichou and others 2021, read; the page's table). 1 is the spherical distribution the
// sward's ground bake uses (`exp(-0.5 L)` from straight above).
inline constexpr f32 k_canopy_chi = 0.5f;
// The clumping index: 1, leaves placed at random (chosen on the page: Liu 2021 read 0.67 to 0.79
// for wheat in rows, and a sward is not sown in rows).
inline constexpr f32 k_canopy_clumping = 1.0f;
// shaders/canopy.slang's `k_canopy_min_sin`.
inline constexpr f32 k_canopy_min_sin = 1e-4f;

// Campbell's denominator `chi + 1.774 (chi + 1.182)^-0.733` (Campbell 1986, as Albasha 2020 eq. 12
// gives it; read secondary): chi = 1 gives 2.0013, so k = 0.4997 / sin(beta), the spherical law.
inline f64 canopy_denominator(f64 chi) noexcept {
  return chi + 1.774 * std::pow(chi + 1.182, -0.733);
}

// **How a kind's leaves lean** (G316; docs/experiments/grass-sward.md, "How a kind's leaves lean
// (G316)"): shaders/canopy.slang's `k_canopy_lean`, by the step a material declares
// (`leaf_lean`, visibility_resolve.h; `geometry::k_leaf_lean_chi` is its first column). `d_share`:
// D(k_canopy_chi) / D(chi). `up`, `across`: chi / D(chi), the leaves' projection straight up, and
// the rest of a unit vector, the card law's two (sward_card.h). Row 0, nothing declared, is
// `k_canopy_chi`'s. canopy_tests.cpp finds every row again from the formula.
struct CanopyLean {
  f32 chi = k_canopy_chi;
  f32 d_share = 1.0f;
  f32 up = 0.292093904f;
  f32 across = 0.956389644f;
};
inline constexpr CanopyLean k_canopy_lean[16] = {
    {},
    {0.250000000f, 1.060926014f, 0.154945010f, 0.987923096f},
    {0.297301779f, 1.051020774f, 0.182541366f, 0.983198174f},
    {0.353553391f, 1.038066930f, 0.214403984f, 0.976745070f},
    {0.420448208f, 1.021325735f, 0.250858759f, 0.968023700f},
    {0.500000000f, 1.000000000f, 0.292093904f, 0.956389644f},
    {0.594603558f, 0.973298275f, 0.338085033f, 0.941115567f},
    {0.707106781f, 0.940532087f, 0.388517967f, 0.921441148f},
    {0.840896415f, 0.901240654f, 0.442726750f, 0.896656581f},
    {1.000000000f, 0.855324433f, 0.499670105f, 0.866215785f},
    {1.189207115f, 0.803155651f, 0.557968532f, 0.829862107f},
    {1.414213562f, 0.745628017f, 0.616012755f, 0.787736178f},
    {1.681792831f, 0.684116538f, 0.672132777f, 0.740430638f},
    {2.000000000f, 0.620342888f, 0.724793503f, 0.688966166f},
    {2.378414230f, 0.556173234f, 0.772769669f, 0.634686568f},
    {2.828427125f, 0.493398373f, 0.815258236f, 0.579097581f}};
// The resolve's specialization constant (visibility_resolve.slang, `k_sward_leaf_lean`): 0, the
// module's default, takes row 0 for every material and reads none; else a material's own row.
inline constexpr u32 k_spec_sward_leaf_lean = 316u;

// shaders/canopy.slang's `canopy_gap`, operation for operation.
inline f32 canopy_gap(f32 lai_over_d, f32 chi, f32 sin_beta, f32 above) noexcept {
  const f32 tau = lai_over_d * above;
  if (!(tau > 0.0f)) return 1.0f;
  if (!(sin_beta > k_canopy_min_sin)) return 0.0f;
  const f32 s2 = sin_beta * sin_beta;
  return std::exp(-(tau * std::sqrt(chi * chi * s2 + (1.0f - s2)) / sin_beta));
}

}  // namespace engine::gfx

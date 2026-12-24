// **An indirect highlight that respects creases and the direction it reflects** (R458;
// docs/experiments/highlight-occlusion.md). No bindings and no entry points, like canopy.slang: the
// resolve includes it, `domain/gfx/include/domain/gfx/highlight_occlusion.h` is the same arithmetic
// on the CPU, operation for operation, and `domain/gfx/tests/highlight_occlusion_reference.h` sums
// brdf.slang's own lobe in double to hold both to.
//
// Two closed forms, each with an exact limit at both ends of the roughness and no fitted number:
//
//   * where the lobe looks: the mirror direction at no roughness, the normal at full roughness;
//   * how much of the lobe the open part of the hemisphere holds. A cosine-weighted openness `open`
//     (an occlusion map's value) is a cone about the normal of cosine sqrt(1 - open) (Jimenez et al.
//     2016). In the half vector's slopes that cone is exactly a disc, and the GGX slopes' mass over
//     a disc is closed; at full roughness the lobe times the cosine is n.l / (n.l + n.v), whose
//     share of a cone about the normal is closed too.

#pragma once

#include "brdf.slang"

// Unit: the lobe's direction for a view at `n_dot_v` (at least 0; a shading normal that leans from
// the eye reflects as one seen edge-on, so the direction stays over the surface).
float3 highlight_direction(float3 normal, float3 view, float n_dot_v, float alpha) {
  const float3 mirror = 2.0 * n_dot_v * normal - view;
  return normalize(lerp(mirror, normal, alpha));
}

// The GGX slopes' mass over the disc a cone of cosine `edge` about the normal is, seen at `n_dot_v`:
// centre sin(view) / (edge + n.v), radius sin(cone) / (edge + n.v). `m` is alpha^2 plus the
// centre's square less the radius', written so the two large squares never meet.
float highlight_slope_mass(float edge, float n_dot_v, float alpha2) {
  const float reach = edge + n_dot_v;
  const float m = alpha2 + (edge - n_dot_v) / reach;
  const float q = 4.0 * alpha2 * (1.0 - edge * edge) / (reach * reach);
  return 0.5 * (1.0 - m / sqrt(m * m + q));
}

// The integral of n.l / (n.l + n.v) over n.l from `edge` to 1.
float highlight_rough_mass(float edge, float n_dot_v) {
  return max((1.0 - edge) - n_dot_v * log((1.0 + n_dot_v) / (edge + n_dot_v)), 0.0);
}

// The share of the lobe over the surface that reaches the open cone: 1 at `open` 1 and 0 at 0. Over
// the hemisphere's own share, because `brdf_env_specular_of` has already taken off what the lobe
// loses under the horizon.
float highlight_open_share(float n_dot_v, float alpha, float open) {
  if (open >= 1.0) return 1.0;  // to the bit: a GPU's x / x need not be 1
  const float c = max(n_dot_v, k_min_n_dot_v);
  const float edge = sqrt(1.0 - max(open, 0.0));
  const float alpha2 = alpha * alpha;
  const float slopes = highlight_slope_mass(edge, c, alpha2) / highlight_slope_mass(0.0, c, alpha2);
  const float rough = highlight_rough_mass(edge, c) / highlight_rough_mass(0.0, c);
  return saturate(lerp(slopes, rough, alpha));
}

// The resolve's whole change, one call after its occlusion: `indirect` with the highlight it holds
// (`ambient` times the lobe's reflectance times `open`) taken out, and the highlight along the
// lobe's own direction, under the lobe's own share of the opening, put in. `raw_normal` and
// `raw_along` are the environment's ambient at the normal and along the lobe before the scene's
// cache scales it; what the cache let through at the normal scales both, as foliage's back is.
float3 highlight_indirect(BrdfSurface s, float n_dot_v, float3 indirect, float3 ambient,
                          float3 raw_normal, float3 raw_along, float open) {
  const float3 gain =
      select(raw_normal > float3(1e-9), ambient / max(raw_normal, float3(1e-9)), float3(1.0));
  const float share = highlight_open_share(n_dot_v, brdf_alpha(s.roughness), open);
  return max(indirect + brdf_env_specular_of(s, n_dot_v) * (gain * raw_along * share -
                                                            ambient * open),
             float3(0.0));
}

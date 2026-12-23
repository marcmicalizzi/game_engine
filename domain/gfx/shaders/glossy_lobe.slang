// **A glossy reflection's lobe** (roadmap R456; docs/experiments/glossy-reflections.md;
// docs/subsystems/renderer.md, "Glossy reflections between a mirror and a matte"): the band's
// weights, the direction a frame's sample takes in the lobe with what it is worth, and how wide the
// lobe is where a ray lands. No bindings and no entry points: glossy_reflect.slang traces with it,
// and domain/gfx/tests/glossy_reference.h mirrors every function here in double precision. The
// constants are gfx::k_glossy_* (domain/gfx/glossy_reflect.h).

#ifndef ENGINE_GLOSSY_LOBE_SLANG
#define ENGINE_GLOSSY_LOBE_SLANG

#include "pixel_sequence.slang"

static const float k_glossy_mirror_end = 0.10;   // gfx::k_glossy_mirror_end
static const float k_glossy_lobe_whole = 0.20;   // gfx::k_glossy_lobe_whole
static const float k_glossy_fade_from = 0.30;    // gfx::k_glossy_fade_from
static const float k_glossy_end = 0.40;          // gfx::k_glossy_end
static const float k_glossy_least_share = 1e-4;  // gfx::k_glossy_least_share

// How much of the lobe's own width a sample is spread over: 0 to `k_glossy_mirror_end`, where the
// pixel is the mirror ray it always was, 1 from `k_glossy_lobe_whole`, linear between.
float glossy_spread(float roughness) {
  return saturate((roughness - k_glossy_mirror_end) / (k_glossy_lobe_whole - k_glossy_mirror_end));
}

// How much of the specular share the traced light takes from the ambient: 1 to
// `k_glossy_fade_from`, 0 from `k_glossy_end`, linear between.
float glossy_traced_weight(float roughness) {
  return saturate((k_glossy_end - roughness) / (k_glossy_end - k_glossy_fade_from));
}

// The lobe's width a metre along its middle: twice the tangent of the half angle that holds half
// the reflected energy at normal incidence, 2 atan(alpha), which is 4 alpha / (1 - alpha^2).
float glossy_lobe_width(float alpha) { return 4.0 * alpha / max(1.0 - alpha * alpha, 1e-3); }

// How much of the lobe one ray down its middle may stand for, for a frame with no history. By
// roughness: 1 at `k_glossy_mirror_end`, 0 at `k_glossy_end`. And whatever the roughness, by the
// lobe's width where the ray lands, `width_m`, against `cell_m`, the bounce cache's cell there: a
// lobe no wider than a cell sees one cell's light, which is what the hit is shaded with. `cell_m` 0
// (no cache, or a ray that met nothing) leaves the roughness alone to say.
float glossy_middle_weight(float roughness, float width_m, float cell_m) {
  const float by_lobe =
      saturate((k_glossy_end - roughness) / (k_glossy_end - k_glossy_mirror_end));
  const float by_cell = cell_m > 0.0 ? saturate(cell_m / max(width_m, 1e-6)) : 0.0;
  return max(by_lobe, by_cell);
}

// What a direction drawn from the visible normals is worth beside the Fresnel term: the
// height-correlated Smith G2(v, l) over G1(v), in [0, 1], and 0 under the surface.
float glossy_masking(float n_dot_v, float n_dot_l, float alpha) {
  if (!(n_dot_l > 0.0)) return 0.0;
  return saturate(brdf_v_smith(n_dot_v, n_dot_l, alpha) * 4.0 * n_dot_v * n_dot_l /
                  max(ggx_g1(n_dot_v, alpha), 1e-9));
}

// **The sample**: the direction of `u`'s point of the lobe in the surface's own frame (z its
// shading normal), for a view `v` in it. `masking` is what it is worth (`glossy_masking`) and `v_dot_h` the
// cosine its Fresnel term is taken at. `alpha` is the lobe's, narrowed by the spread.
float3 glossy_sample(float3 v, float alpha, float2 u, out float masking, out float v_dot_h) {
  const float3 h = sample_ggx_vndf(v, alpha, u);
  v_dot_h = saturate(dot(v, h));
  const float3 l = 2.0 * v_dot_h * h - v;
  masking = glossy_masking(v.z, l.z, alpha);
  return l;
}

// A direction under the surface's geometric plane, or within `graze` of it, brought up to graze it,
// as the mirror's is (surface_reflect.slang, `k_reflect_graze`): a normal map tilted past the view,
// or a sample low in the lobe over a tilted normal, then meets what stands on the plane's horizon,
// continuous with its neighbours.
float3 glossy_over_plane(float3 l, float3 geometric, float graze) {
  const float under = dot(l, geometric);
  return under < graze ? normalize(l + geometric * (graze - under)) : l;
}

#endif  // ENGINE_GLOSSY_LOBE_SLANG

// **Glossy reflections between a mirror and a matte** (roadmap R456; docs/subsystems/renderer.md,
// the section of that name; docs/experiments/glossy-reflections.md, the sources and the numbers).
// Off by default. Surface_reflect.slang's mirror ray stands for the lobe to roughness 0.10 and has
// faded to the ambient by 0.20, so satin metal, worn stone, varnish and damp paving reflect the
// average light round them and nothing in particular. Here the band above it, to 0.40, traces too.
//
// **One ray a pixel, in one of two forms** (`gfx::glossy_frame_flags`, and `glossy_tracked` below):
//   - *a sample of the lobe*, a direction drawn from the visible normals by the pixel and the
//     accumulation's phase, worth F G2 / G1: the accumulation's mean of it over the cycle is the
//     BSDF's specular lobe integrated over the scene;
//   - *the lobe's middle*, for a pixel with no history to settle in: the mirror direction, its hit
//     colour read at the lobe's width there, and as much of the ambient as one direction cannot
//     stand for (`glossy_middle_weight`). It has no grain, and it is not the lobe's integral.
//
// Every ray goes where the mirror's goes: `trace_scene_hit` and `surface_far` meet the scene, the
// hit is `surface_seen_at`'s, and the origin's offset is the resolve's own `ray_bias`. What a
// sample is and is worth is glossy_lobe.slang's, which has no bindings.
//
// Included by visibility_resolve.slang behind surface_reflect.slang, in the ray-traced modules
// alone; everything here is reached only behind `k_scene_glossy`.

#include "glossy_lobe.slang"

// gfx::k_spec_scene_glossy: true only where `renderer.reflect.glossy` is on and the pipeline scene
// has a material that may reflect (renderer's `resolve_specialization`).
[vk::constant_id(456)] const bool k_scene_glossy = false;

// Mirrors gfx::GlossyFrame (32 bytes).
struct GlossyFrame {
  uint64_t motion;           // u32[width * height]: this frame's motion words
  uint64_t prev_visibility;  // u64[width * height]: last frame's visibility
  uint phase;
  uint flags;
  uint pair_count;
  uint pad;
};
static const uint k_glossy_sampled = 1u;  // gfx::k_glossy_sampled
static const uint k_glossy_tracked = 2u;  // gfx::k_glossy_tracked
static const uint k_glossy_names = 4u;    // gfx::k_glossy_names
static const uint k_glossy_no_motion = 0x7c007c00u;  // gfx::k_motion_invalid

// Whether last frame drew this pixel's surface where the motion pass says it was, so that the
// accumulation has a history for it: in the view, and, where the names can be read, the same
// instance somewhere in the 3x3 round the place (the offsets change what an edge pixel names every
// frame). Coarser than the accumulation's test (accumulate.slang) and in front of it: where this
// says no the pixel draws the middle, which needs nothing; where this says yes and the accumulation
// no, the pixel shows one frame's sample.
bool glossy_tracked(ResolveParams* params, GlossyFrame* frame, uint2 pixel) {
  const uint at = pixel.y * params->width + pixel.x;
  const uint packed = ((uint*)frame->motion)[at];
  if (packed == k_glossy_no_motion) return false;
  const float2 motion = float2(f16tof32(packed & 0xffffu), f16tof32(packed >> 16));
  const int2 size = int2(int(params->width), int(params->height));
  const int2 was = int2(floor(float2(pixel) + 0.5 - motion));
  if (any(was < 0) || any(was >= size)) return false;
  if ((frame->flags & k_glossy_names) == 0u || params->pairs == 0) return true;
  uint2* pairs = (uint2*)params->pairs;
  const uint own_pair = uint(((uint64_t*)params->visibility)[at] & 0xffffffffu) >> 8;
  if (own_pair >= frame->pair_count) return false;
  const uint own = pairs[own_pair].x;
  uint64_t* before = (uint64_t*)frame->prev_visibility;
  for (int k = 0; k < 9; ++k) {
    // The place itself first, which answers a held view in one read.
    const int j = (k + 4) % 9;
    const int2 tap = clamp(was + int2(j % 3 - 1, j / 3 - 1), int2(0, 0), size - 1);
    const uint64_t word = before[tap.y * size.x + tap.x];
    if (word == 0) continue;
    const uint pair = uint(word & 0xffffffffu) >> 8;
    if (pair < frame->pair_count && pairs[pair].x == own) return true;
  }
  return false;
}

// What a ray met, or `miss`; `lobe` widens the hit's footprint by so much a metre of the ray, and
// `hit_m` is the ray's length to the hit, negative where it met nothing.
float3 glossy_trace(ResolveParams* params, RayDesc ray, float sine, float path_m, float lobe,
                    float3 miss, out float hit_m) {
  hit_m = -1.0;
  SceneHit hit;
  bool met = trace_scene_hit(params, ray, hit);
  if ((params->shadow_flags & k_shadow_surface_far) != 0u) surface_far(params, ray, sine, met, hit);
  if (!met) return miss;
  hit_m = hit.t;
  return surface_seen_at(params, ray, hit,
                         surface_pixel_angle(params) * (path_m + hit.t) + lobe * hit.t);
}

// The radiance the pixel's specular share takes, and in `left` how much of the share stays the
// ambient's, which the caller adds under the occlusion map as it adds the ambient everywhere:
// `ambient * share * left + (what this returns) * share`; under R458's switch `ambient` is the light
// along the lobe with the map's opening in it, and goes past the map. `traced` says whether the
// pixel took its direction: a ray left, R253's cut gave it the sky alone, or it was worth nothing.
// The other arguments are `surface_reflection`'s.
float3 glossy_reflection(ResolveParams* params, Surface s, BrdfSurface surface, float3 share,
                         float ray_bias, float3 ambient, out float left, out bool traced) {
  left = 0.0;
  // To the mirror's end the pixel is the mirror's own ray, and so is a frame with no block (the
  // switch turned on or off since the load).
  if (surface.roughness <= k_glossy_mirror_end || params->glossy_frame == 0u) {
    return surface_reflection(params, s, surface, share, ray_bias, ambient, traced);
  }
  traced = false;
  if ((params->shadow_flags & k_shadow_surface_reflect) == 0u || params->scene == k_no_scene) {
    return ambient;
  }
  // The band's own weight, and over the reflected share's floor as the mirror's.
  const float banded = glossy_traced_weight(surface.roughness);
  const float reach = banded * max(share.r, max(share.g, share.b));
  if (!(reach > k_reflect_min_share)) return ambient;
  const float w = banded * saturate((reach - k_reflect_min_share) / k_reflect_min_share);

  GlossyFrame* frame = (GlossyFrame*)(params->lights + uint64_t(params->glossy_frame));
  const float n_dot_v = dot(surface.normal, surface.view);
  bool sampled = (frame->flags & k_glossy_sampled) != 0u && n_dot_v > k_min_n_dot_v;
  if (sampled && (frame->flags & k_glossy_tracked) != 0u)
    sampled = glossy_tracked(params, frame, g_fade_pixel);

  const float alpha = brdf_alpha(surface.roughness);
  float3 dir = reflect(-surface.view, surface.normal);
  float3 worth = float3(1.0);
  if (sampled) {
    const float spread = glossy_spread(surface.roughness);
    float3 tangent;
    float3 bitangent;
    onb_from_normal(surface.normal, tangent, bitangent);
    const float3 v = to_local(surface.view, tangent, bitangent, surface.normal);
    float masking;
    float v_dot_h;
    const float3 l =
        glossy_sample(v, alpha * spread,
                      pixel_sequence(g_fade_pixel, frame->phase, k_sequence_pair_lobe), masking,
                      v_dot_h);
    // The caller multiplies by the share, the split sum's fit of the lobe's reflectance; the sample
    // is worth its own F G2 / G1, so the share is divided out and the settled mean is the integral
    // and not the fit's product. Under the whole lobe the two are mixed by the spread, so that a
    // sample of no width is worth the mirror's 1.
    const float3 own = brdf_fresnel(surface, v_dot_h) * masking;
    worth = lerp(float3(1.0), own / max(share, float3(k_glossy_least_share)), spread);
    dir = to_world(l, tangent, bitangent, surface.normal);
  }
  traced = true;
  // Worth nothing (under the shading surface with the whole lobe): no light, and no ray asked.
  if (all(worth <= 0.0)) {
    left = 1.0 - w;
    return float3(0.0);
  }
  dir = glossy_over_plane(dir, s.geometric, k_reflect_graze);

  float3 miss;
  if (params->sky_params != 0) {
    SkyParams* sky = (SkyParams*)params->sky_params;
    miss = sky_environment(sky, (SkyFrame*)sky->frame, dir);
  } else {
    miss = environment_radiance(params->sky.rgb,
                                ground_radiance(params->sky.rgb, params->ground.rgb, params->sun),
                                dir);
  }
  // R253's cut, as the mirror's own pixels take it: at it and past it no ray leaves, and the pixel
  // takes the miss, the sky alone, at the weight of a ray that met nothing.
  const float by_lobe = sampled ? w : w * glossy_middle_weight(surface.roughness, 0.0, 0.0);
  float near_share = 1.0;
  if (k_reflect_cut_m != 0u) {
    near_share = surface_reflect_near(length(s.position - params->camera.xyz));
    if (!(near_share > 0.0)) {
      left = 1.0 - by_lobe;
      return miss * worth * by_lobe;
    }
  }
  RayDesc ray;
  ray.Origin = s.position + s.geometric * ray_bias;
  ray.Direction = dir;
  ray.TMin = 0.0;
  ray.TMax = k_surface_reflect_m;
  surface_reflect_count(params);
  // The middle's width grows with the spread, so a hit's texture does not step where the mirror's
  // ray, a pixel wide, ends. A sample is one direction and reads its hit a pixel wide.
  const float lobe =
      sampled ? 0.0 : glossy_lobe_width(alpha) * glossy_spread(surface.roughness);
  float hit_m;
  float3 seen =
      glossy_trace(params, ray, dot(dir, s.geometric),
                   length(s.position - params->camera.xyz), lobe, miss, hit_m);
  if ((params->shadow_flags & k_shadow_surface_reflect_diagnostic) != 0u) {
    const bool met = hit_m >= 0.0;
    return float3(met ? 0.0 : 1.0, met ? 1.0 : 0.0, 0.0) * k_surface_reflect_diagnostic_scale;
  }
  float part = w;
  if (!sampled) {
    float cell_m = 0.0;
    if (hit_m >= 0.0 && params->gi_cells != 0 && (params->gi_flags & k_gi_read) != 0u) {
      const float from_eye = length(ray.Origin + dir * hit_m - params->camera.xyz);
      cell_m = k_gi_cell_min_m * float(1u << gi_level(from_eye, params->gi_cell_scale));
    }
    part *= glossy_middle_weight(surface.roughness, lobe * max(hit_m, 0.0), cell_m);
  }
  // The fade to that sky over the cut's last quarter, the weight's with it: a contact's whole weight
  // would step at the cut. Nearer than it, nothing is mixed, as in `surface_reflection`.
  if (k_reflect_cut_m != 0u && near_share < 1.0) {
    seen = lerp(miss, seen, near_share);
    part = lerp(by_lobe, part, near_share);
  }
  left = 1.0 - part;
  return seen * worth * part;
}

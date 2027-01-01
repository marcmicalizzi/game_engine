// The reference path tracer (docs/plan/04-renderer.md §4.8, docs/subsystems/renderer.md
// "Reference renderer"). Unidirectional path tracing with next-event estimation, importance
// sampling of the same BSDF the resolve evaluates, Russian roulette, and progressive
// accumulation — against the **same** acceleration structures the real-time frame built from its
// own visible list, so a reference ray shades the material the resolve would have shaded on that
// pixel and the comparison is about transport rather than about two different scenes.
//
// Everything the picture depends on other than the integrator is shared code: `material.slang`
// for the triangle fetch, the attributes, the tangent frame, the textures, the light falloffs,
// the sky and the display transform, `brdf.slang` for the BSDF, `sampling.slang` for the
// densities. The only thing this file owns is the transport.
//
// **What is sampled and what is not.** The sun and the analytic lights are delta lights, so they
// are estimated by next-event estimation alone and never hit by a BSDF ray; multiple importance
// sampling therefore weights nothing today, which is why `mis_power_heuristic` appears in the
// sampler and not here. **Emissive geometry is radiance only**: the emissive factor times the
// emissive texture (`sample_material`) is added when a ray lands on the surface, with weight 1 —
// the camera ray sees it directly and a bounce ray picks it up as light arriving from that
// direction — and nothing samples it directly. That is unbiased and needs no light list, and it
// converges slowly where a small bright emitter is most of a scene's light; next-event
// estimation towards emissive triangles, with the MIS weight against the BSDF ray it would then
// need, is the step after area lights and is not v1's. The sky is not sampled directly either —
// it is what a ray that escapes carries — so a scene lit only by the sky converges through BSDF
// sampling. **Occlusion maps are never applied here**: they are a baked stand-in for the
// hemisphere visibility this integrator computes by tracing, so multiplying them in would count
// the same occlusion twice.
//
// **The sky has the two roles the resolve gives it, on purpose.** A primary miss returns the
// background color the resolve writes for an empty pixel, in linear (`sky^2.2`, so the display
// transform gives the same bytes back), and an escaped secondary ray returns the environment the
// resolve's whole indirect light stands for: the sky's uniform radiance above the horizon and the
// lit ground below it (`environment_radiance`). They are not the same function,
// which is a property of the real-time path's sky model rather than of this file: mirroring it
// is what lets the two pictures be compared at all. `k_pt_uniform_sky` replaces both with a
// constant, which is the white furnace the integrator is checked with.
//
// **The ground's wetness** (R344) is read in one module of the three, `path_trace_water.slang`
// (PATH_TRACE_WATER), which a scene with a shore record or a live body takes: the resolve's own
// reading and its own terms, path_trace_wet.slang. Every line of it here is under that name, or a
// macro that without it is the plain call, so the two dry modules' text is what it was, token for
// token. **What the paths reach** (W430) is a fourth module, `path_trace_reach.slang`
// (PATH_TRACE_REACH), under that name in the same way: it marks the clusters its rays hit and
// writes no picture.

// The reference reads a stochastic mesh material as the resolve's stochastic variant does (R131):
// its cost is no budget's, so it always carries the path.
#ifndef MATERIAL_STOCHASTIC
#define MATERIAL_STOCHASTIC 1
#endif
#include "alpha_mask.slang"
#include "brdf.slang"
#include "decal.slang"
#include "detail_map.slang"
#include "display.slang"
#include "ground_detail.slang"
#include "material.slang"
#include "sampling.slang"
#include "scene.slang"
#include "sky.slang"
#include "sun_disc.slang"
#include "view_ray.slang"

[[vk::binding(3, 0)]] RaytracingAccelerationStructure g_scenes[];

// Mirrors gfx::PathTraceParams (432 bytes, its last 48 declared by the wet module alone).
struct PathTraceParams {
  column_major float4x4 clip_to_ray;  // clip to the world direction of a primary ray (view_ray.slang)
  float4 camera;  // xyz the eye in the frame's space (PathTraceParams::eye)
  float4 sky;
  float4 sun;     // xyz normalized direction towards the light, w intensity
  float4 ground;  // rgb the ground's albedo below the horizon, as ResolveParams::ground; w unused
  uint64_t accum;   // float4[width * height]
  uint64_t output;  // uint[width * height] packed RGBA8
  uint64_t clusters;
  uint64_t mesh;
  uint64_t triangles;
  uint64_t instances;
  uint64_t attributes;
  uint64_t materials;
  uint64_t cluster_materials;
  uint64_t visible;
  uint64_t lights;
  uint width;
  uint height;
  uint light_count;
  uint scene;
  uint spp;
  uint sample_base;
  uint max_bounces;
  uint seed;
  uint flags;
  float ray_bias;  // world units along the geometric normal, off the surface (ray_offset)
  uint64_t coverage;  // uint[width * height]: 1 where a primary ray hit geometry
  uint background;    // packed RGBA8 of the sky, quantized on the CPU
  float ray_bias_steps;  // plus this many steps of the hit surface's own grid (ray_offset)
  uint64_t ground_detail;  // GroundDetail*, read for a k_material_ground_detail material; 0: none
  uint64_t sky_params;     // SkyParams* (sky.slang): the frame's physical sky; 0: the stand-in
  // The frame's origin (scene.slang): `camera` is the eye in its space, and so is every hit, light
  // and ray origin the tracer forms, as the frame's top-level structure is.
  FrameEye eye;
  // The scene grid's UV frame in millimetres, the resolve's: a world tile's material lookup places
  // its corner in it (scene.slang, `terrain_uv_offset`).
  int terrain_uv_x0_mm;
  int terrain_uv_z0_mm;
  float terrain_uv_per_mm;
  uint extra_vertices;  // the count of `extra` below (ResolveParams::extra_vertices)
  uint64_t hit_entries;
  uint64_t extra;  // VertexExtra[] parallel to the attributes (scene.slang); 0: none
  // The frame's fires and lamps (R346): ResolveLight[lamp_count] where the frame uploaded them for
  // the resolve, behind its leading lights, from its first fire (R347's range). 0 and 0: none.
  uint64_t lamps;
  uint lamp_count;
  uint lamps_pad;
#ifdef PATH_TRACE_WATER
  // The ground's wetness (R344), by the resolve's names (`ResolveParams`), which
  // `water_ground_wetness_of` reads in either block.
  uint64_t water_shores;  // WaterShore[water_shore_count]
  uint64_t water_live;    // WaterLiveRecord[water_live_count], the frame's place's
  uint water_shore_count;
  uint water_live_count;
  uint water_live_flags;
  uint water_white_tier;
  float water_time_s;
  float water_tide_phase;
  uint shadow_flags;  // k_shadow_wet_film_off and k_shadow_wet_banks_off alone
  uint water_pad;
#endif
};

#ifdef PATH_TRACE_WATER
#include "path_trace_wet.slang"
#define PT_LIT(surface, light_dir) pt_lit(surface, light_dir)
#define PT_EVAL(surface, light_dir) path_wet_eval(wet, surface, light_dir)
#else
#define PT_LIT(surface, light_dir) surface
#define PT_EVAL(surface, light_dir) brdf_eval(surface, light_dir)
#endif

struct PathTracePush {
  uint64_t params;
};

[[vk::push_constant]] ConstantBuffer<PathTracePush> g_push;

static const uint k_pt_uniform_sky = 1u;
static const uint k_pt_pixel_center = 2u;
static const uint k_pt_dither = 4u;  // the output encode dithers by the 8-bit output's 255 steps
static const uint k_pt_roulette_depth = 3u;
// The frame has alpha-tested materials (gfx::k_pt_alpha_masks; renderer.md, "Alpha-tested
// geometry"): every ray decides its non-opaque candidates in its loop instead of by a flag.
static const uint k_pt_alpha_masks = 8u;
// The frame's fires and lamps by one a vertex, chosen by its unshadowed light there, in place of
// every one a vertex (gfx::k_pt_one_lamp; `lamps_direct` below).
static const uint k_pt_one_lamp = 16u;
// A sun's or a moon's shadow ray to a point of its disc, one a vertex (gfx::k_pt_sun_disc).
static const uint k_pt_sun_disc = 32u;

#ifdef PATH_TRACE_REACH
// What the paths reached (W430, path_trace_reach.slang): `output` is a word a scene cluster, and
// `background` how many there are. A committed hit sets its kind's bit of its cluster's word.
static const uint k_pt_reach_camera = 1u;  // gfx::k_pt_reach_*
static const uint k_pt_reach_shadow = 2u;
static const uint k_pt_reach_bounce = 4u;

void pt_reach_mark(PathTraceParams* params, uint geometry, uint instance_id, uint bit) {
  const uint visible_index =
      hit_visible_entry(params->hit_entries, params->instances, geometry, instance_id);
  bool is_static = false;
  const uint2 entry = hit_pair(params->visible, params->instances, params->mesh, visible_index,
                               instance_id, is_static);
  if (entry.y >= params->background) return;
  uint* marks = (uint*)params->output;
  if ((marks[entry.y] & bit) == 0) InterlockedOr(marks[entry.y], bit);
}
#endif

// The loop's rule for a non-opaque candidate (alpha_mask.slang): a masked pair by its mask at level
// 0; anything else non-opaque is a shadow caster, which the camera ray leaves out (as the culling
// flag did) and every later ray stops on (as forcing opacity did).
bool pt_candidate_keeps(PathTraceParams* params, uint visible_index, uint instance_id,
                        uint primitive, float2 barycentrics, bool camera_ray) {
  visible_index = hit_visible_entry(params->hit_entries, params->instances, visible_index, instance_id);
  MaskTables masks = no_mask_tables();
  masks.materials = params->materials;
  masks.cluster_materials = params->cluster_materials;
  masks.attributes = params->attributes;
  // A rigid form's static structure names the cluster within its mesh (scene.slang, `hit_pair`).
  bool is_static = false;
  const uint2 entry = hit_pair(params->visible, params->instances, params->mesh, visible_index,
                               instance_id, is_static);
  InstanceDesc* instances = (InstanceDesc*)params->instances;
  const InstanceDesc instance = instances[entry.x];
  const uint material = pair_material(masks, instance, entry.y);
  if (!material_is_masked(masks, material)) return !camera_ray;
  ClusterDesc* clusters = (ClusterDesc*)params->clusters;
  const float2 uv = hit_uv(masks, params->triangles, clusters[entry.y], primitive, barycentrics);
  return mask_keeps_level0(mask_material(masks, material), uv);
}

SceneGeometry geometry_of(PathTraceParams* params) {
  SceneGeometry geo;
  geo.clusters = params->clusters;
  geo.mesh = params->mesh;
  geo.triangles = params->triangles;
  geo.instances = params->instances;
  geo.attributes = params->attributes;
  geo.materials = params->materials;
  geo.cluster_materials = params->cluster_materials;
  geo.visible = params->visible;
  // The reference tracer has no deformed normal pool of its own: it traces the frame's own
  // structures, but it is a *reference*, and a morphed scene's comparison against it is the next
  // step rather than this one.
  geo.normal_pool = 0;
  geo.extra = params->extra;
  geo.extra_vertices = params->extra_vertices;
  geo.eye = params->eye;
  return geo;
}

// The radiance a ray that hit nothing carries. See the header note: the two roles are the
// resolve's, and the furnace flag collapses them into one. An escaped secondary ray sees the
// resolve's two halves: the sky above the horizon, and below it the ground the resolve's
// hemisphere term puts there — the scene's ground albedo under this frame's sun and sky.
//
// **With a sky** (`sky_params`) the two roles are the sky's: a primary miss sees what the resolve
// draws for an uncovered pixel (`sky_background`: the sky, the discs and the stars through the air),
// and an escaped secondary ray the sky's scattered light above the horizon and its ground below it
// (`sky_environment`), never the discs, which next-event estimation reaches.
float3 environment(PathTraceParams* params, float3 direction, bool primary) {
  if ((params->flags & k_pt_uniform_sky) != 0) return params->sky.rgb;
  if (params->sky_params != 0) {
    SkyParams* sky = (SkyParams*)params->sky_params;
    if (primary) return sky_background(sky, direction, sky->views[0].pixel.x);
    return sky_environment(sky, (SkyFrame*)sky->frame, direction);
  }
  if (primary) return pow(max(params->sky.rgb, 0.0), 2.2);
  const float3 ground = ground_radiance(params->sky.rgb, params->ground.rgb, params->sun);
  return environment_radiance(params->sky.rgb, ground, direction);
}

// Anything between `origin` and `t_max` along `direction`? One terminate-on-first-hit query, the
// same shape the resolve's shadow ray has, and the same mask: the caster bit alone (R110).
bool occluded(PathTraceParams* params, float3 origin, float3 direction, float t_max) {
  if (t_max <= 0.0) return false;
  RayDesc ray;
  ray.Origin = origin;
  ray.Direction = direction;
  ray.TMin = 0.0;
  ray.TMax = t_max;
  if ((params->flags & k_pt_alpha_masks) != 0) {
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> masked;
    masked.TraceRayInline(g_scenes[params->scene], RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH,
                          k_ray_mask_caster, ray);
    while (masked.Proceed()) {
      if (masked.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE) continue;
      if (pt_candidate_keeps(params, masked.CandidateGeometryIndex(),
                             masked.CandidateInstanceID(), masked.CandidatePrimitiveIndex(),
                             masked.CandidateTriangleBarycentrics(), false)) {
        masked.CommitNonOpaqueTriangleHit();
      }
    }
#ifdef PATH_TRACE_REACH
    if (masked.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
      pt_reach_mark(params, masked.CommittedGeometryIndex(), masked.CommittedInstanceID(),
                    k_pt_reach_shadow);
    }
#endif
    return masked.CommittedStatus() != COMMITTED_NOTHING;
  }
  const uint flags = RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH;
  RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
  query.TraceRayInline(g_scenes[params->scene], flags, k_ray_mask_caster, ray);
  while (query.Proceed()) {
  }
#ifdef PATH_TRACE_REACH
  if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
    pt_reach_mark(params, query.CommittedGeometryIndex(), query.CommittedInstanceID(),
                  k_pt_reach_shadow);
  }
#endif
  return query.CommittedStatus() != COMMITTED_NOTHING;
}

// ---- the frame's lamps (R346; renderer.md, "Reference renderer") ------------------------------
//
// The frame's fires and then its lamps, the range a traced hit is lit by (R347), are the records
// the frame uploaded for the resolve, read where the frame put them, and each is taken by the
// resolve's own `light_sample` (falloff, reach, cone, colour) and BSDF. Each is a delta light, so
// it is next-event estimation's alone (a lamp's emissive globe is a surface besides, which a bounce
// ray can still find). **Two estimators of their sum** (docs/experiments/line-light-grounding.md,
// "Stage 2" has the sources): by default **every one a vertex** with one shadow ray each — the
// plain sum, no selection noise, so a pixel-centred direct picture is exact at one sample, and a
// light past its reach or outside its cone adds nothing and spends no ray; with `k_pt_one_lamp`,
// **one a vertex** chosen with probability w_j / W (w the luminance of its unshadowed term there,
// W their sum) by a one-pass weighted reservoir, its term weighted by W / w_j and its one ray
// traced: the mean over the choice is the same sum, Σ v_i L_i.
// Neither has the resolve's shortcuts (the cap on a pixel's rays, the faint light's borrowed
// answer): a reference traces what it adds.

// One lamp's unshadowed term at the vertex; false where it adds nothing (past its reach, outside
// its cone, facing away), which spends no ray. A lamp's picture (R459) is read at the point itself,
// with no width, since the samples of a pixel are its filter.
bool lamp_term(PathTraceParams* params, uint index, BrdfSurface surface, BrdfCoat coat,
               float3 position, bool foliage, float transmit, float spread, out float3 term,
               out float3 light_dir, out float light_distance) {
  ResolveLight* lamps = (ResolveLight*)params->lamps;
  float3 radiance;
  term = float3(0.0);
  if (!light_sample(lamps[index], light_ask(params->lamps, index, float3(0.0), float3(0.0)),
                    position, light_dir, radiance, light_distance)) {
    return false;
  }
  if (foliage ? !brdf_foliage_lights(surface, light_dir, transmit, spread)
              : dot(surface.normal, light_dir) <= 0.0) {
    return false;
  }
  term = foliage ? brdf_foliage_direct(surface, light_dir, radiance, transmit, spread)
                 : brdf_direct(PT_LIT(surface, light_dir), light_dir, radiance);
  if (k_scene_coat && coat.weight > 0.0)  // R469
    term = brdf_coat_over(coat, surface, light_dir, radiance, term);
  return sampling_luminance(term) > 0.0;
}

// Whether the lamp is seen from the vertex: the array's lights' ray, stopped short by the vertex's
// offset and the globe's radius (`spot.z`), as the resolve's. A lamp that casts no shadow (R464) is
// seen from everywhere and traces nothing.
bool lamp_seen(PathTraceParams* params, ResolveLight lamp, float3 position, float3 front,
               float bias, bool foliage, float3 light_dir, float light_distance) {
  if (!light_casts(lamp.spot.z)) return true;
  const float3 origin =
      foliage ? position + ray_side(front, light_dir) * bias : position + front * bias;
  return !occluded(params, origin, light_dir, light_distance - bias - lamp.spot.z);
}

float3 lamps_direct(PathTraceParams* params, BrdfSurface surface, BrdfCoat coat, float3 position,
                    float3 front, float bias, bool foliage, float transmit, float spread,
                    inout uint rng) {
  ResolveLight* lamps = (ResolveLight*)params->lamps;
  float3 direct = float3(0.0);
  if ((params->flags & k_pt_one_lamp) == 0) {
    for (uint i = 0; i < params->lamp_count; ++i) {
      float3 term;
      float3 light_dir;
      float light_distance;
      if (!lamp_term(params, i, surface, coat, position, foliage, transmit, spread, term, light_dir,
                     light_distance)) {
        continue;
      }
      if (lamp_seen(params, lamps[i], position, front, bias, foliage, light_dir, light_distance)) {
        direct += term;
      }
    }
    return direct;
  }
  // One uniform for the whole choice, drawn from a side state of the path's and rescaled at each
  // candidate to a fresh uniform, so the path's own stream is not advanced: the draws after this
  // vertex are the every-one form's.
  uint pick = rng ^ 0x68e31da4u;
  float u = rng_next(pick);
  float total = 0.0;
  float chosen_w = 0.0;
  float3 chosen_term = float3(0.0);
  float3 chosen_dir = float3(0.0, 1.0, 0.0);
  float chosen_distance = 0.0;
  uint chosen = 0;
  for (uint i = 0; i < params->lamp_count; ++i) {
    float3 term;
    float3 light_dir;
    float light_distance;
    if (!lamp_term(params, i, surface, coat, position, foliage, transmit, spread, term, light_dir,
                   light_distance)) {
      continue;
    }
    const float w = sampling_luminance(term);
    total += w;
    const float at = u * total;  // uniform in [0, total): this one is kept below w
    if (chosen_w <= 0.0 || at < w) {  // the first candidate whatever u is
      chosen = i;
      chosen_w = w;
      chosen_term = term;
      chosen_dir = light_dir;
      chosen_distance = light_distance;
      u = at / w;
    } else {
      u = (at - w) / (total - w);
    }
    u = min(u, 0.99999994);
  }
  if (!(chosen_w > 0.0)) return direct;
  if (!lamp_seen(params, lamps[chosen], position, front, bias, foliage, chosen_dir,
                 chosen_distance)) {
    return direct;
  }
  return chosen_term * (total / chosen_w);
}

// **Where a sun's or a moon's shadow ray is aimed** (R455; sun_disc.slang): its middle, or under
// `k_pt_sun_disc` and a sky a point of its disc by two numbers of a stream split off the path's, so
// the path itself is the same path with the flag and without. The points are the resolve's, the
// numbers are not: the two pictures agree in the mean, which is what the resolve is judged by.
float3 disc_ray(PathTraceParams* params, bool moon, float3 centre, uint rng) {
  if ((params->flags & k_pt_sun_disc) == 0 || params->sky_params == 0) return centre;
  SkyParams* sky = (SkyParams*)params->sky_params;
  uint pick = rng ^ (moon ? 0x2f6b1c83u : 0x71c9e5a7u);
  const float2 xi = rng_next2(pick);
  return moon ? moon_disc_direction(sky, centre, xi, 1.0)
              : sun_disc_direction(sky, centre, xi, 1.0);
}

// Next-event estimation: the sun and every analytic light, each with one shadow ray, each
// weighted by the same `brdf_direct` the resolve calls, then the frame's fires and lamps (above).
// Delta lights, so no MIS weight. `bias` is how far `shadow_origin` sits off the surface (`ray_offset`), which a light's ray stops short by.
// Foliage optics (R164; brdf.slang, "foliage") take a light from behind the sheet too, and its ray
// leaves from the side of the plane the light is on, as the resolve's does (`ray_side`); `front` is
// the geometric normal on the ray's side. Every other material reads what it always read. `coat` is
// the clear coat over the surface (R469), over each light's answer as the resolve lays it.
float3 next_event(PathTraceParams* params, BrdfSurface surface, BrdfCoat coat, float3 position,
                  float3 front, float bias, bool foliage, float transmit, float spread,
                  inout uint rng) {
  float3 direct = float3(0.0);
  SkyParams* sky = (SkyParams*)params->sky_params;
  const bool has_sky = params->sky_params != 0;
  const float3 shadow_origin = position + front * bias;
  if (params->sun.w > 0.0 &&
      (foliage ? brdf_foliage_lights(surface, params->sun.xyz, transmit, spread)
               : dot(surface.normal, params->sun.xyz) > 0.0) &&
      !occluded(params, foliage ? position + ray_side(front, params->sun.xyz) * bias : shadow_origin,
                disc_ray(params, false, params->sun.xyz, rng), 1e30)) {
    float3 sun = float3(params->sun.w);
    if (has_sky) sun = sky_light_at(sky, position, params->sun.xyz, sky->sun_illuminance.rgb);
    float3 lit = foliage ? brdf_foliage_direct(surface, params->sun.xyz, sun, transmit, spread)
                         : brdf_direct(PT_LIT(surface, params->sun.xyz), params->sun.xyz, sun);
    if (k_scene_coat && coat.weight > 0.0)
      lit = brdf_coat_over(coat, surface, params->sun.xyz, sun, lit);
    direct += lit;
  }
  ResolveLight* lights = (ResolveLight*)params->lights;
  for (uint i = 0; i < params->light_count; ++i) {
    float3 light_dir;
    float3 radiance;
    float light_distance;
    if (!light_sample(lights[i], light_ask(params->lights, i, float3(0.0), float3(0.0)), position,
                      light_dir, radiance, light_distance)) {
      continue;
    }
    if (foliage ? !brdf_foliage_lights(surface, light_dir, transmit, spread)
                : dot(surface.normal, light_dir) <= 0.0) {
      continue;
    }
    const float3 aimed = lights[i].direction_type.w >= 1.5
                             ? disc_ray(params, true, light_dir, rng)
                             : light_dir;
    if (occluded(params, foliage ? position + ray_side(front, light_dir) * bias : shadow_origin,
                 aimed, light_distance - bias - lights[i].spot.z)) {
      continue;
    }
    if (has_sky && lights[i].direction_type.w >= 1.5) {
      radiance = sky_light_at(sky, position, light_dir, radiance);
    }
    float3 lit = foliage ? brdf_foliage_direct(surface, light_dir, radiance, transmit, spread)
                         : brdf_direct(PT_LIT(surface, light_dir), light_dir, radiance);
    if (k_scene_coat && coat.weight > 0.0)
      lit = brdf_coat_over(coat, surface, light_dir, radiance, lit);
    direct += lit;
  }
  if (params->lamp_count != 0) {  // a frame with no fire and no lamp reads nothing of this
    direct +=
        lamps_direct(params, surface, coat, position, front, bias, foliage, transmit, spread, rng);
  }
  return direct;
}

// One camera path. `rng` is the pixel's stream for this sample index, so the whole path is a
// function of (pixel, sample, seed) and nothing else. `hit_primary` says whether the first ray
// found geometry, which is what the tonemap needs to tell a background pixel from a dark one.
float3 trace_path(PathTraceParams* params, float3 origin, float3 direction, inout uint rng,
                  out bool hit_primary) {
  hit_primary = false;
  const SceneGeometry geo = geometry_of(params);
  InstanceDesc* instances = (InstanceDesc*)params->instances;
  float3 radiance = float3(0.0);
  float3 throughput = float3(1.0);
  // With a sky, the air between the eye and the first hit: everything the path gathers from the hit
  // on crosses it, so it is applied once, at the end, as the resolve applies it to its pixel.
  float3 air_inscatter = float3(0.0);
  float air_transmittance = 1.0;
  for (uint bounce = 0;; ++bounce) {
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = direction;
    ray.TMin = 0.0;
    ray.TMax = 1e30;
    // The camera ray culls non-opaque geometry and every later ray forces opacity. The one
    // non-opaque geometry is a **shadow caster** (clas_records.slang): a cluster the cone test
    // kept out of the picture because it faces away from the camera. The first hit therefore
    // stays the real-time picture's, as ray_visibility.slang's does, while a bounce or a shadow
    // ray is stopped by it as by any other surface.
    // With alpha-tested materials the flags cannot do it: no flag, and the loop decides.
    const bool masked = (params->flags & k_pt_alpha_masks) != 0;
    const uint flags = masked ? RAY_FLAG_NONE
                              : (bounce == 0 ? RAY_FLAG_CULL_NON_OPAQUE : RAY_FLAG_FORCE_OPAQUE);
    // **Which instances the ray may meet** (R110; gfx.md, "The ray mask"): the camera's ray meets
    // every instance the picture draws; a bounce carries light, and meets only what a shadow ray
    // would, so an instance the caster policy leaves untraced is lit by the path and never
    // shadows, occludes or reflects into it — as the resolve, whose one light query is the shadow
    // ray, never lets it.
    const uint ray_mask = bounce == 0 ? k_ray_mask_camera : k_ray_mask_caster;
    RayQuery<RAY_FLAG_NONE> query;
    query.TraceRayInline(g_scenes[params->scene], flags, ray_mask, ray);
    while (query.Proceed()) {
      if (!masked || query.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE) continue;
      if (pt_candidate_keeps(params, query.CandidateGeometryIndex(), query.CandidateInstanceID(),
                             query.CandidatePrimitiveIndex(),
                             query.CandidateTriangleBarycentrics(), bounce == 0)) {
        query.CommitNonOpaqueTriangleHit();
      }
    }
    if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT) {
      radiance += throughput * environment(params, direction, bounce == 0);
      break;
    }
#ifdef PATH_TRACE_REACH
    pt_reach_mark(params, query.CommittedGeometryIndex(), query.CommittedInstanceID(),
                  bounce == 0 ? k_pt_reach_camera : k_pt_reach_bounce);
#endif
    if (bounce == 0) {
      hit_primary = true;
      if (params->sky_params != 0) {
        const float t = query.CommittedRayT();
        sky_aerial((SkyParams*)params->sky_params, direction, t, air_inscatter, air_transmittance);
      }
    }

    // The hit, decoded exactly as ray_visibility.slang decodes one: the CLAS record's base
    // geometry index is the visible entry, the primitive index the triangle within the cluster.
    const uint visible_index = hit_visible_entry(params->hit_entries, params->instances,
                                                 query.CommittedGeometryIndex(), query.CommittedInstanceID());
    bool is_static = false;  // a rigid form's static structure: the cluster within its mesh
    const uint2 entry = hit_pair(params->visible, params->instances, params->mesh, visible_index,
                                 query.CommittedInstanceID(), is_static);
    const InstanceDesc instance = instances[entry.x];
    const uint triangle = query.CommittedPrimitiveIndex() & 0xff;
    const TriangleFetch tri = fetch_triangle(geo, instance, visible_index, entry.y, triangle);
    const float2 bary = query.CommittedTriangleBarycentrics();
    const float3 b = float3(1.0 - bary.x - bary.y, bary.x, bary.y);
    Surface s = surface_at(geo, instance, tri, b, origin);

    ResolveMaterial material = tinted_material_of(geo, instance, entry.y);  // R261
    // A world tile's UVs are from its corner: the resolve's offset puts them back in the grid's frame.
    const float2 surface_uv =
        s.uv + terrain_uv_offset(instance, params->terrain_uv_x0_mm, params->terrain_uv_z0_mm,
                                 params->terrain_uv_per_mm);
    const float2 uv = material_uv(material, surface_uv * material.uv_scale);
    // R236: a projected material on its planes at level 0, as the resolve reads them at its level.
    const bool projected = material_projected(material);
    const Projection projection =
        projected ? project_surface(instance, material, tri, b, s.normal) : projection_none();
#ifdef PATH_TRACE_WATER
    // Before the material, which takes it (R344), as the resolve's pixel reads its own.
    PathWet wet = path_wet_read(params, material, instance, s.position);
#endif
#ifdef MATERIAL_TERRAIN
    MaterialSample sampled = projected ? sample_material_projected(material, projection, false)
                                       : sample_material(material, uv);
    float3 shading_normal = s.normal;
    // W409: a puddle at the hit, the resolve's functions. Zero, and folded out, without the
    // scene's constant.
    StandingWater pool = (StandingWater)0;
#ifndef PATH_TRACE_WATER
    float pool_s = 0.0;
    float pool_film = 0.0;
#endif
    if (k_scene_standing_water && (material.flags & k_material_terrain_layers) != 0) {
      pool = standing_water_at(geo, material, s.position);
#ifdef PATH_TRACE_WATER
      // Beside what the shore gave the vertex, as in the resolve (R344), whose switch for every
      // film leaves the ground dark and lays none.
      standing_water_wet(pool, wet.s, wet.film);
      if (wet.film < 0.0) pool.cover = 0.0;
#else
      standing_water_wet(pool, pool_s, pool_film);
#endif
    }
    if ((material.flags & k_material_terrain_layers) != 0) {
      sampled = sample_terrain_material(geo, material, surface_uv, float2(0), float2(0),
                                        s.position, s.normal, float3(0), float3(0),
                                        length(s.position - params->camera.xyz), false,
#ifdef PATH_TRACE_WATER
                                        shading_normal, true, wet.s, wet.film, s.geometric);
#else
                                        shading_normal, true, pool_s, pool_film, s.geometric);
#endif
    }
#else
    const MaterialSample sampled = projected ? sample_material_projected(material, projection, false)
                                             : sample_material(material, uv);
    float3 shading_normal = s.normal;
#endif
    if (material.normal_texture != k_no_texture && projected) {
      shading_normal = apply_normal_map_projected(material, instance, projection, false, s.normal);
    } else if (material.normal_texture != k_no_texture) {
      float3 tangent;
      float3 bitangent;
      if (tangent_frame(geo, instance, tri, b, s.normal, tangent, bitangent)) {
        shading_normal = apply_normal_map(material, uv, s.normal, tangent, bitangent);
      }
    }
    // R468: the detail map, the resolve's function at no footprint: the whole of it, the jittered
    // samples its filter. Its normal goes on here and its colour and roughness below, in the
    // resolve's order.
    const bool detail_mapped = material_detail_map(material);
    DetailMap detail_map = (DetailMap)0;
    if (detail_mapped) {
      detail_map = detail_map_at(geo, instance, material, tri, b, s.normal, projected, projection,
                                 uv, float2(0.0, 0.0), float2(0.0, 0.0));
      shading_normal = detail_map_normal(detail_map, shading_normal, s.normal);
    }
    // A shading normal that ended up behind the surface is turned to the side the ray came from:
    // a path must not be swallowed by an interpolated normal. The resolve turns it the same way
    // (since 2026-09-25; it used to let the BSDF return nothing and keep only its ambient), so the
    // two agree on thin two-sided geometry. A normal that merely leans away from the ray on the
    // ray's side is `brdf_eval`'s clamp's to handle, and ends the path below.
    if (dot(shading_normal, s.geometric) < 0.0) shading_normal = -shading_normal;

    // The ground's detail, the resolve's function of (x, z) (ground_detail.slang) **unfiltered**:
    // a ray has no pixel footprint, and the jittered samples a reference pixel averages are the
    // filter, so a converged reference is what the resolve's fade and roughness transfer stand for.
    float3 albedo = sampled.albedo;
    // R244: the resolve's multiply, in its place, before the ground's detail.
    if (k_scene_vertex_color) albedo *= vertex_color_tint(geo, instance, tri, b);
    float roughness = sampled.roughness;
    float metallic = sampled.metallic;
    if (detail_mapped) {
      albedo = detail_map_colour(detail_map, albedo);
      roughness = detail_map_roughness(detail_map, roughness, true);
    }
    // R467: the scene's decals, the resolve's call in its place at level 0, as every read here; the
    // resolve's geometric filter has no part in it, since the samples of a pixel are the filter.
    if (k_scene_decals != 0u && (material.flags & k_material_water) == 0u) {
      DecalSurface decal = decal_surface(albedo, roughness, metallic, shading_normal, false);
      decals_blend(params->lights, params->materials, s.position,
                   dot(s.normal, s.geometric) < 0.0 ? -s.normal : s.normal,
                   decal_footprint_level0(), true, true, decal);
      albedo = decal.albedo;
      roughness = decal.roughness;
      metallic = decal.metallic;
      shading_normal = decal_lit_side(decal.normal, s.geometric);
    }
    if ((material.flags & k_material_ground_detail) != 0 && params->ground_detail != 0) {
      // The hit as its triangle's first corner and the rest from it, so the detail takes it from
      // its frame's origin without a world coordinate's rounding (gfx.md, "Far from the origin").
      const float3 from_corner = b.y * (tri.p[1] - tri.p[0]) + b.z * (tri.p[2] - tri.p[0]);
      const GroundShading ground = ground_detail_shade(
          params->ground_detail, tri.p[0], from_corner, shading_normal, float3(0.0, 0.0, 0.0),
#ifdef PATH_TRACE_WATER
          float3(0.0, 0.0, 0.0), sampled.detail_mask, albedo, roughness, false, wet.planed);
#else
          float3(0.0, 0.0, 0.0), sampled.detail_mask, albedo, roughness, false);
#endif
      shading_normal = ground.normal;
      albedo = ground.albedo;
      roughness = ground.roughness;
    }
#ifdef MATERIAL_TERRAIN
    if (k_scene_standing_water && pool.cover > 0.0) {
      standing_water_lay(pool, standing_water_rings(geo, s.position, pool), shading_normal,
                         roughness, metallic);
#ifndef PATH_TRACE_WATER
      // The way out at the ray's own cosine, as the resolve takes it for the eye's; every light's
      // way in stays the diffuse one the albedo holds (the resolve corrects a direct light's). The
      // wet module's `path_wet_ground` below counts the whole film's top, this share of it too.
      albedo = wet_ground_film_top(albedo, pool.cover, dot(shading_normal, -direction));
#endif
    }
#endif

#ifdef PATH_TRACE_WATER
    path_wet_ground(wet, (material.flags & k_material_terrain_layers) != 0, shading_normal,
                    -direction, albedo, roughness);
#endif
    if (k_scene_wet) {  // W408: as the resolve wets it, after the shore's water (R344)
      const WetSurface rained = wet_surface_of(geo, instance, entry.y, tri, b, s.position, albedo,
                                               roughness, metallic);
      albedo = rained.albedo;
      roughness = rained.roughness;
    }
#ifdef MATERIAL_TERRAIN
    // W410: the resolve's snow, in its place, read at level 0 as the ground's layers are above.
    if (k_scene_snow) {
      SnowSurface laid;
      laid.albedo = albedo;
      laid.roughness = roughness;
      laid.metallic = metallic;
      laid.emissive = sampled.emissive;
      laid.normal = shading_normal;
      float dry = 1.0;
#ifdef PATH_TRACE_WATER
      dry -= saturate(wet.s);  // none where a body wets the vertex, as in the resolve
#endif
      const float snow = snow_on_surface<k_snow_read_reference>(
          geo, snow_material_row(geo, instance, entry.y), material.flags, dry, s.position, s.normal,
          s.geometric, float3(0.0), float3(0.0), length(s.position - params->camera.xyz), true, 0.0,
          laid);
      if (snow > 0.0) {
        albedo = laid.albedo;
        roughness = laid.roughness;
        metallic = laid.metallic;
        sampled.emissive = laid.emissive;
        shading_normal = laid.normal;
#ifdef PATH_TRACE_WATER
        g_pt_film_light *= 1.0 - snow;
        wet.bed = lerp(wet.bed, albedo, snow);
#endif
        snow_fade_material(material, snow);
      }
    }
#endif

    // R469: the clear coat over the surface, as the resolve builds it, unfiltered (above); what the
    // surface gives off comes through it.
    const BrdfCoat coat = material_coat(material, s.normal, s.geometric, -direction, 0.0);
    float3 emitted = sampled.emissive;
    if (k_scene_coat && coat.weight > 0.0) emitted *= 1.0 - coat.share;
#ifdef PATH_TRACE_WATER
    radiance += throughput * wet.ground * emitted;  // under the sheet and the foam
#else
    radiance += throughput * emitted;
#endif

    BrdfSurface surface;
    surface.albedo = albedo;
    surface.normal = shading_normal;
    surface.view = -direction;
    surface.roughness = roughness;
    surface.metallic = metallic;
    surface.specular = material_specular(material);  // R234, as the resolve reads it
#ifdef MATERIAL_TERRAIN
    if (k_scene_standing_water) surface.specular = standing_water_specular(pool, surface.specular);
#endif
    // R235: the path tracer draws a pane opaque; with R270's switch on, less its transmitted share.
    surface.diffuse_keep = material_diffuse_keep(material);

    // Every ray from here leaves the surface by the resolve's own offset (`ray_offset`): the hit
    // is rebuilt off the mesh's grid by `fetch_triangle` exactly as a rasterized pixel is, so it
    // has the same gap to the float surface the structures hold, and the two integrators must
    // start their shadow rays alike or a comparison measures the offset.
    const float bias = ray_offset(geo, instance, params->ray_bias, params->ray_bias_steps);
    const float3 front = dot(s.geometric, surface.view) >= 0.0 ? s.geometric : -s.geometric;
    const bool foliage = material_is_foliage(material);
    const float transmit = foliage ? material_foliage_transmit(material) : 0.0;
    const float spread = foliage ? material_foliage_spread(material) : 0.0;
#ifdef PATH_TRACE_WATER
    radiance += throughput * path_wet_direct(params, wet, surface, s.position, front, bias, rng);
    radiance += throughput * wet.ground *
#else
    radiance += throughput *
#endif
                next_event(params, surface, coat, s.position, front, bias, foliage, transmit, spread,
                           rng);

    if (bounce >= params->max_bounces) break;

    // ---- the next direction -------------------------------------------------------------
    const float n_dot_v = dot(surface.normal, surface.view);
    if (n_dot_v <= 0.0) break;
#ifdef PATH_TRACE_WATER
    // The water's own parts of the vertex (R344): one of them, or the ground's lobes below. No
    // roulette after one of the water's: the path is as unbiased without, and ends at the bounces.
    if (wet.mirror > 0.0 || wet.sheet > 0.0 || wet.foam > 0.0) {
      float3 wet_next;
      float3 wet_weight;
      const bool waters = path_wet_next(wet, surface, rng, wet_next, wet_weight);
      throughput *= wet_weight;
      if (waters) {
        // A mirrored or a level surface's direction into the ground carries nothing.
        if (all(throughput <= 0.0) || dot(wet_next, front) <= 0.0) break;
        origin = s.position + front * bias;
        direction = wet_next;
        continue;
      }
    }
#endif
    float3 tangent;
    float3 bitangent;
    onb_from_normal(surface.normal, tangent, bitangent);
    const float3 v_local = to_local(surface.view, tangent, bitangent, surface.normal);
    const float alpha = brdf_alpha(surface.roughness);
    const float3 fresnel = brdf_fresnel(surface, n_dot_v);
    // The diffuse lobe is chosen by what it keeps (R270): any choice is unbiased, this spends no
    // samples on a lobe a pane gave up.
    const float p_specular = specular_probability(surface.albedo * surface.diffuse_keep,
                                                  surface.metallic, n_dot_v, fresnel);
    // Foliage samples the back hemisphere half the time (cosine about the sheet's back), and
    // weighs every direction by the mixture's density and `brdf_foliage_eval_cos`; the front half
    // is the lobe sampling below, unchanged.
    bool behind = false;  // drawn only for foliage, so every other path keeps its stream
    if (foliage) behind = rng_next(rng) < 0.5;
    // R469: a coated surface draws the coat's lobe too, by its visible normals about the coat's own
    // normal, and weighs every direction by the whole mixture's density. Drawn only for a coat, so
    // every other path keeps its stream.
    float p_coat = 0.0;
    bool from_coat = false;
    float3 coat_tangent = float3(1.0, 0.0, 0.0);
    float3 coat_bitangent = float3(0.0, 1.0, 0.0);
    float3 v_coat = float3(0.0, 0.0, 1.0);
    if (k_scene_coat && coat.weight > 0.0) {
      onb_from_normal(coat.normal, coat_tangent, coat_bitangent);
      v_coat = to_local(surface.view, coat_tangent, coat_bitangent, coat.normal);
      if (v_coat.z > 0.0) {
        p_coat = coat_probability(coat.share, surface.albedo * surface.diffuse_keep,
                                  surface.metallic, fresnel);
      }
      from_coat = rng_next(rng) < p_coat;
    }
    float3 l_local;
    if (from_coat) {
      const float3 h = sample_ggx_vndf(v_coat, brdf_alpha(coat.roughness), rng_next2(rng));
      const float3 l = to_world(reflect(-v_coat, h), coat_tangent, coat_bitangent, coat.normal);
      l_local = to_local(l, tangent, bitangent, surface.normal);
    } else if (behind) {
      l_local = sample_cosine_hemisphere(rng_next2(rng));
      l_local.z = -l_local.z;
    } else if (rng_next(rng) < p_specular) {
      const float3 h = sample_ggx_vndf(v_local, alpha, rng_next2(rng));
      l_local = reflect(-v_local, h);
    } else {
      l_local = sample_cosine_hemisphere(rng_next2(rng));
    }
    if (!foliage && l_local.z <= 0.0) break;
    if (l_local.z == 0.0) break;
    float pdf;
    if (foliage) {
      // Below the sheet both samplers can have drawn the direction: the back lobe's cosine and
      // the front's GGX reflection of a grazing view (R164-3, review B5: the GGX share was missing,
      // which over-weighted those samples).
      pdf = l_local.z > 0.0 ? 0.5 * bsdf_pdf(v_local, l_local, alpha, p_specular)
                            : 0.5 * (-l_local.z / k_brdf_pi) +
                                  0.5 * p_specular * ggx_vndf_pdf_below(v_local, l_local, alpha);
    } else {
      pdf = bsdf_pdf(v_local, l_local, alpha, p_specular);
    }
    const float3 next = to_world(l_local, tangent, bitangent, surface.normal);
    if (k_scene_coat && coat.weight > 0.0) {
      // Where a normal map leans the surface, the coat's draw may go under the coat's own plane and
      // still be over the surface's: such a direction is kept, so its density counts the coat's
      // share there too, as foliage counts its front's above. Without it those draws weigh too much.
      const float3 l_coat = to_local(next, coat_tangent, coat_bitangent, coat.normal);
      const float coat_alpha = brdf_alpha(coat.roughness);
      pdf = p_coat * (ggx_vndf_pdf(v_coat, l_coat, coat_alpha) +
                      ggx_vndf_pdf_below(v_coat, l_coat, coat_alpha)) +
            (1.0 - p_coat) * pdf;
    }
    if (!(pdf > 0.0)) break;
    float3 weight =
        foliage ? brdf_foliage_eval_cos(surface, next, transmit, spread) / pdf
                : PT_EVAL(surface, next) * (l_local.z / pdf);
    if (k_scene_coat && coat.weight > 0.0) {
      // A coat is never on foliage, so `l_local.z` is over zero here. The surface under it is the
      // line above's: `brdf_eval`, or on ground that carries a film the same less the film's share
      // of the highlight, since the film's mirror is a part of its own (`path_wet_next`) and the
      // whole of `brdf_direct` here would count that share twice.
      weight = brdf_coat_over(coat, surface, next, float3(1.0),
                              PT_EVAL(surface, next) * l_local.z) / pdf;
    }
    throughput *= weight;
    if (all(throughput <= 0.0)) break;

    // Russian roulette after a few bounces: a short path is never cut, a dim long one usually is,
    // and the survivors carry the weight of the ones that were not, so the estimator is unbiased.
    if (bounce + 1 >= k_pt_roulette_depth) {
      const float survive = clamp(max(throughput.x, max(throughput.y, throughput.z)), 0.0, 0.95);
      if (rng_next(rng) >= survive) break;
      throughput /= max(survive, 1e-6);
    }

    origin = s.position + (dot(next, front) >= 0.0 ? front : -front) * bias;
    direction = next;
  }
  if (hit_primary && params->sky_params != 0) {
    radiance = radiance * air_transmittance + air_inscatter;
  }
  return radiance;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void path_trace_main(uint3 id : SV_DispatchThreadID) {
  PathTraceParams* params = (PathTraceParams*)g_push.params;
  if (id.x >= params->width || id.y >= params->height) return;
  const uint pixel = id.y * params->width + id.x;
  float4* accum = (float4*)params->accum;
  const float2 size = float2(float(params->width), float(params->height));
  const bool centered = (params->flags & k_pt_pixel_center) != 0;

  float3 sum = float3(0.0);
  bool covered = false;
  for (uint s = 0; s < params->spp; ++s) {
    uint rng = rng_seed(id.xy, params->sample_base + s, params->seed);
    const float2 jitter = centered ? float2(0.5, 0.5) : rng_next2(rng);
    // Pixel to clip space: row 0 is the top of the image, clip y points up — the same map
    // ray_visibility.slang uses, so a reference ray and a real-time ray start together — and to a
    // direction by the one function every reader of a pixel's direction calls, the resolve's
    // uncovered pixels included, so a primary miss looks where the resolve's sky does.
    const float2 ndc = float2((float(id.x) + jitter.x) / size.x * 2.0 - 1.0,
                              1.0 - (float(id.y) + jitter.y) / size.y * 2.0);
    const float3 origin = params->camera.xyz;
    const float3 direction = view_ray_direction(params->clip_to_ray, ndc);
    bool hit_primary = false;
    sum += trace_path(params, origin, direction, rng, hit_primary);
    covered = covered || hit_primary;
  }
#ifndef PATH_TRACE_REACH  // the reach module writes no picture: its marks are written at the hits
  const float4 previous = params->sample_base == 0 ? float4(0.0) : accum[pixel];
  accum[pixel] = float4(previous.rgb + sum, previous.w + float(params->spp));
  uint* coverage = (uint*)params->coverage;
  const uint before = params->sample_base == 0 ? 0u : coverage[pixel];
  coverage[pixel] = before | (covered ? 1u : 0u);
#endif
}

#ifndef PATH_TRACE_REACH

// The accumulator to the bytes a UNORM target would hold, through the display transform the
// resolve ends on, so a reference image and a real-time image are in the same space.
//
// **A pixel nothing covered is written the way the resolve writes it**: the real-time path
// returns `sky` for an empty pixel as a *display-space* colour, straight into a UNORM target,
// while this accumulator holds linear radiance and would have to round-trip through
// `pow(sky, 2.2)` and back. That round trip is exact to about a part in ten million — and
// `sky.g` = 0.70 sits at 178.4999969 of 255, a hair under the byte boundary, so the round trip
// moves it to 179 and puts a one-byte difference on **every background pixel** of every
// comparison. A flat one-byte offset over most of a frame is not a rendering difference and FLIP
// should not be measuring it. Where something *did* cover the pixel the transform runs as usual,
// including on a silhouette pixel whose box filter mixed sky and surface, which is correct.
// Under `k_pt_uniform_sky` the sky is a radiance rather than a colour, so there is nothing to
// bypass and the transform runs everywhere.
[shader("compute")]
[numthreads(8, 8, 1)]
void tonemap_main(uint3 id : SV_DispatchThreadID) {
  PathTraceParams* params = (PathTraceParams*)g_push.params;
  if (id.x >= params->width || id.y >= params->height) return;
  const uint pixel = id.y * params->width + id.x;
  float4* accum = (float4*)params->accum;
  uint* coverage = (uint*)params->coverage;
  uint* output = (uint*)params->output;
  const float4 value = accum[pixel];
  float3 mean = value.w > 0.0 ? value.rgb / value.w : float3(0.0);
  // With a sky there is no flat background to hand over, and every pixel goes through the frame's
  // exposure and the transfer curve, as the resolve's do.
  const bool has_sky = params->sky_params != 0 && (params->flags & k_pt_uniform_sky) == 0;
  const bool background =
      coverage[pixel] == 0 && (params->flags & k_pt_uniform_sky) == 0 && !has_sky;
  if (background) {
    output[pixel] = params->background;
    return;
  }
  if (has_sky) {
    SkyParams* sky = (SkyParams*)params->sky_params;
    mean = sky_tone(sky, mean * sky_exposure((SkyFrame*)sky->frame));
  }
  // The resolve's output encode (display.slang), dithered at this pixel by the 8-bit output's steps
  // when the frame dithers, so a reference and a real-time picture carry the same noise.
  const uint steps = (params->flags & k_pt_dither) != 0 ? 255u : 0u;
  const float3 encoded = saturate(display_output(mean, id.xy, steps));
  const uint r = uint(encoded.x * 255.0 + 0.5);
  const uint g = uint(encoded.y * 255.0 + 0.5);
  const uint b = uint(encoded.z * 255.0 + 0.5);
  output[pixel] = r | (g << 8) | (b << 16) | (255u << 24);
}
#endif

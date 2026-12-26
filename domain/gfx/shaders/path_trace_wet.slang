// **The reference path tracer's wet ground** (roadmap R344; docs/subsystems/renderer.md, "Reference
// renderer"): what a path vertex on ground reads of the scene's water, by the resolve's own function
// (`water_ground_wetness_of`, water_ground.slang), and the light the water standing there adds, by
// the resolve's own terms (wet_ground.slang, and water.slang's `water_sheet_over_ground`). Only the
// transport is this file's. No entry point: path_trace.slang includes it in its wet module alone
// (PATH_TRACE_WATER, path_trace_water.slang), after its parameter block; the two dry modules compile
// none of it.
//
// **What the resolve draws, said as light paths.** A filmed or sheeted ground pixel of the resolve is
// a blend of up to four things, and every indirect one is a mean over directions or one mirrored
// direction, which here are rays:
//  - the ground's own BSDF, wetted, in the share (1 - foam)(1 - sheet);
//  - a film's mirror: along the view mirrored at the ground's normal by water's Fresnel, in place of
//    the film's share of the ground's own specular lobe (`wet_film_mirror`);
//  - a sheet, the body's water at no depth, in the share (1 - foam) sheet: the scene along the
//    level surface's mirrored view, and the bed under it lit by a level surface's hemisphere;
//  - foam, a Lambertian white in its share.
// The sun reaches each as the resolve's does. The sheet and the foam take **the sun alone** among
// the direct lights, no lamp and no moon, because the resolve's do.

#ifndef PATH_TRACE_WET_SLANG
#define PATH_TRACE_WET_SLANG 1

#define WATER_GROUND_PARAMS PathTraceParams
#include "water.slang"

// The resolve's measurement switches the shared walk asks (visibility_resolve.slang), answered as the
// picture answers them: no stage is skipped, nothing is counted, and a live body is read wherever the
// scene has one (the resolve's word folds the reading away where it has none; the count does here).
static const uint k_stop_water = 8u;
static const uint k_water_live_relief = 1u;  // gfx::k_water_live_relief
static bool g_wet_ground = false;
static uint g_wet_boxes = 0u;
static uint g_wet_swashes = 0u;
static uint g_wet_tests = 0u;
bool resolve_water_live() { return true; }
bool stop_skips(uint stage) { return false; }
bool wet_counting() { return false; }

#include "wet_reach.slang"
#include "water_ground.slang"

// What the water says of one path vertex.
struct PathWet {
  float s;       // the ground's saturation and its film, as the ground's material takes them
  float film;    // negative: no film at all (`renderer.water.wet_film` off)
  float foam;    // the swash's foam's share of the vertex
  float planed;  // the bed the swash planes: the wind's ripples drawn by 1 - it
  float ground;  // the share the ground's own BSDF has, (1 - foam)(1 - sheet)
  float mirror;  // the film's mirror's share of that; 0 under a sheet
  float sheet;   // the share under a body's sheet; 0 where the body has no volume, as the resolve
  float3 bed;    // the wet albedo under the sheet, its top taken out
  float3 sheet_n;
  WaterParams water;  // the sheet's body, its lobe the sheet's
  WaterOptics optics;
};

// The film's share of the vertex being lit and the view's cosine with its normal, for each direct
// light's own way in (`pt_lit`; the resolve's `wet_lit`). Set at every vertex (`path_wet_ground`).
static float g_pt_film_light = 0.0;
static float g_pt_film_cos_view = 1.0;

// The surface a direct light sees: the resolve's `wet_lit`.
BrdfSurface pt_lit(BrdfSurface surface, float3 l) {
  if (g_pt_film_light > 0.0) {
    surface.diffuse_keep *=
        wet_ground_film_light(g_pt_film_light, dot(surface.normal, l), g_pt_film_cos_view);
  }
  return surface;
}

// The vertex's reading, before its material is sampled, as the resolve reads its pixel's. A point has
// no pixel, so the swash's foam and ripples are taken at no footprint: unfiltered, as the ground's
// detail is here, the jittered samples being the filter.
PathWet path_wet_read(PathTraceParams* params, ResolveMaterial material, InstanceDesc instance,
                      float3 position) {
  PathWet w = (PathWet)0;
  w.ground = 1.0;
  if ((material.flags & k_material_water) != 0) return w;
  const WaterWetGround g =
      water_ground_wetness_of(params, material, instance, position, 0.0, (TriangleFetch)0,
                              (ScreenBarycentrics)0);
  const bool film_off = (params->shadow_flags & k_shadow_wet_film_off) != 0;
  w.s = g.s;
  w.film = film_off ? -1.0 : g.film;
  w.foam = g.foam;
  w.planed = g.planed;
  if (!film_off && g.sheet > 0.0) {
    ResolveMaterial* table = (ResolveMaterial*)params->materials;
    const ResolveMaterial body = table[g.body];
    if ((body.flags & k_material_water_volume) != 0) {
      w.sheet = g.sheet;
      w.sheet_n = water_sheet_normal(float3(0.0, 1.0, 0.0), g.sheet_slope, 1.0);
      w.water = water_of(body);
      w.water.roughness = water_sheet_roughness(g.sheet_smooth, g.sheet_dropped, w.water.roughness);
      w.optics = water_optics_of(table[g.body + 1u]);
    }
  }
  w.ground = (1.0 - w.foam) * (1.0 - w.sheet);
  return w;
}

// The ground's response, after its material and its detail, as the resolve applies it: a ground with
// no layers takes it here (`layered`: its material has), and the film's top is counted once. Sets
// what `pt_lit` reads.
void path_wet_ground(inout PathWet w, bool layered, float3 normal, float3 view, inout float3 albedo,
                     inout float roughness) {
  g_pt_film_light = 0.0;
  g_pt_film_cos_view = 1.0;
  w.bed = albedo;
  if (!(w.s > 0.0)) return;
  if (!layered) {
    albedo = wet_ground_albedo(albedo, w.s, 0.5, w.film);
    roughness = wet_ground_roughness(roughness, w.s, w.film);
  }
  const float film = wet_ground_film(w.s, w.film);
  g_pt_film_light = film;
  g_pt_film_cos_view = max(dot(normal, view), k_min_n_dot_v);
  w.bed = wet_ground_untop(albedo, film);
  albedo = wet_ground_film_top(albedo, film, g_pt_film_cos_view);
  w.mirror = w.sheet > 0.0 ? 0.0 : film;
}

// The sun on the sheet and on the foam, already weighed by their shares: one shadow ray for the two,
// from where the surface's own leaves it and aimed as it is (`disc_ray`, R455). `rng` is by value
// and nothing is drawn of it in between, so the ground's ray of this vertex takes the same point of
// the disc: the resolve gives its sheet and its ground one answer too.
float3 path_wet_direct(PathTraceParams* params, PathWet w, BrdfSurface surface, float3 position,
                       float3 front, float bias, uint rng) {
  if (!(w.sheet > 0.0) && !(w.foam > 0.0)) return float3(0.0);
  const float3 dir = params->sun.xyz;
  if (!(params->sun.w > 0.0) || !(dir.y > 0.0)) return float3(0.0);
  const float3 aimed = disc_ray(params, false, dir, rng);
  if (occluded(params, position + front * bias, aimed, 1e30)) return float3(0.0);
  float3 sun = float3(params->sun.w);
  if (params->sky_params != 0) {
    SkyParams* sky = (SkyParams*)params->sky_params;
    sun = sky_light_at(sky, position, dir, sky->sun_illuminance.rgb);
  }
  float3 lit = float3(0.0);
  if (w.sheet > 0.0 && dot(surface.normal, dir) > 0.0) {
    lit += ((1.0 - w.foam) * w.sheet) *
           water_sheet_over_ground(w.water, w.optics, surface.view, w.sheet_n, surface.normal, w.bed,
                                   dir, sun, 1.0, float3(0.0), float3(0.0));
  }
  if (w.foam > 0.0) lit += (w.foam * k_water_foam_albedo * dir.y / k_brdf_pi) * sun;
  return lit;
}

// The ground's own lobes towards `l`: its BSDF, less the film's share of the specular lobe, which the
// film's mirror stands in place of (the resolve's `mirrored - ambient * lobe_spec`).
float3 path_wet_eval(PathWet w, BrdfSurface surface, float3 l) {
  const float3 whole = brdf_eval(surface, l);
  if (!(w.mirror > 0.0)) return whole;
  BrdfSurface lobe = surface;
  lobe.diffuse_keep = 0.0;
  return max(whole - w.mirror * brdf_eval(lobe, l), float3(0.0));
}

// **The next direction, one of the vertex's parts chosen by its weight** (one-sample estimate of
// their sum: a part of weight w is taken with probability p and carries w / p, so the mean is the
// sum whatever the probabilities, which only spread the noise). False: the ground's own lobes, and
// `weight` is what they are multiplied by, the caller sampling them as it samples any surface's. True:
// `next` is the direction and `weight` the whole of its throughput. The parts' weights are what the
// resolve multiplies the radiance along, or the mean over, each part's directions by.
//
// Asked only where the water adds a part of its own, so a dry vertex draws no number here and keeps
// the random stream it had.
bool path_wet_next(PathWet w, BrdfSurface surface, inout uint rng, out float3 next,
                   out float3 weight) {
  const float3 up = float3(0.0, 1.0, 0.0);
  const float3 none = float3(0.0);
  const float3 one = float3(1.0);
  next = up;
  weight = one;
  float3 mirror = none;  // the film's
  float3 above = none;   // the sheet's surface
  float3 under = none;   // the sheet's bed
  if (w.mirror > 0.0) {
    mirror = (w.ground * w.mirror) *
             wet_film_weigh(one, surface.normal, surface.view, surface.roughness);
  }
  if (w.sheet > 0.0) {
    const float share = (1.0 - w.foam) * w.sheet;
    above = share * water_sheet_over_ground(w.water, w.optics, surface.view, w.sheet_n,
                                            surface.normal, w.bed, up, none, 0.0, none, one);
    under = share * water_sheet_over_ground(w.water, w.optics, surface.view, w.sheet_n,
                                            surface.normal, w.bed, up, none, 0.0, one, none);
  }
  const float3 foam = float3(w.foam * k_water_foam_albedo);
  // The ground's: the hemisphere's albedo of its lobes, held off zero while it has a share.
  const float n_dot_v = max(dot(surface.normal, surface.view), k_min_n_dot_v);
  const float ground_w =
      w.ground > 0.0 ? w.ground * max(sampling_luminance(brdf_env_albedo(surface, n_dot_v) +
                                                         brdf_env_specular_of(surface, n_dot_v)),
                                      0.01)
                     : 0.0;
  const float mirror_w = sampling_luminance(mirror);
  const float above_w = sampling_luminance(above);
  const float under_w = sampling_luminance(under);
  const float foam_w = sampling_luminance(foam);
  const float total = ground_w + mirror_w + above_w + under_w + foam_w;
  if (!(total > 0.0)) {  // nothing of the vertex reflects: the path carries nothing on
    weight = none;
    return true;
  }
  float at = rng_next(rng) * total;
  if (at < ground_w) {
    weight = float3(w.ground * total / ground_w);
    return false;
  }
  at -= ground_w;
  if (at < mirror_w) {
    next = reflect(-surface.view, surface.normal);
    weight = mirror * (total / mirror_w);
    return true;
  }
  at -= mirror_w;
  if (at < above_w) {
    next = water_reflected(w.sheet_n, surface.view);
    weight = above * (total / above_w);
    return true;
  }
  at -= above_w;
  // A hemisphere's mean, by a cosine-weighted direction: the level surface's for the sheet's bed, as
  // the resolve's `sheet_ambient`; for the foam that in the sheet's share and the ground's own in the
  // rest, as its `foam_ambient`.
  float3 about = up;
  if (at < under_w) {
    weight = under * (total / under_w);
  } else if (foam_w > 0.0) {
    weight = foam * (total / foam_w);
    if (rng_next(rng) >= w.sheet) about = surface.normal;
  } else {  // the draw's rounding past the last part that has a weight
    weight = none;
    return true;
  }
  float3 tangent;
  float3 bitangent;
  onb_from_normal(about, tangent, bitangent);
  next = to_world(sample_cosine_hemisphere(rng_next2(rng)), tangent, bitangent, about);
  return true;
}

#endif  // PATH_TRACE_WET_SLANG

// **The water reflects the scene** (docs/subsystems/water.md, "Shading"; roadmap R129). One ray per
// water pixel, from the reconstructed surface point lifted by `ray_offset` along +y, in the view
// reflected off the wave normal (so the reflection ripples as the sky's does), against the frame's
// top-level structure, out to `k_water_reflect_m`. What it meets is shaded by `shade_hit`
// (hit_shade.slang) and seen through the air between the surface and the hit; where it meets
// nothing the sky stands, as it always did. The result is what the branch's Fresnel term takes in
// place of the sky; the sun's glitter is untouched.
//
// **What the structure holds for it.** The frame's own cut, drawn and cast — and, behind every
// view's own volumes, the renderer's **mirrored caster volume** (renderer's water_reflect.h): the
// view's frustum reflected in the water's plane, above the plane and within `k_water_reflect_m`, so
// a tree over the eye's shoulder or a mountain above the frame's top edge, which the frame's cut
// does not hold, is built into the structure as a caster and met here. One plane a frame; a body at
// another level still traces against everything the structure holds.
//
// **The hit's sun shadow at half rate** (the default): one shadow ray from the hit at two pixels of
// every 2x2 block, those where `(x ^ y) & 1` is 0 — a checkerboard — and the sun unshadowed at the
// other two. `k_shadow_water_reflect_full` traces it at every pixel, `_unshadowed` at none.
//
// Included by visibility_resolve.slang with RESOLVE_RAY_SHADOWS and RESOLVE_WATER: the ray-traced
// water modules alone, so the plain modules and the plain water modules are the bytes they were.

#include "hit_shade.slang"

static const uint k_shadow_water_reflect = 64u;            // gfx::k_shadow_water_reflect
static const uint k_shadow_water_reflect_full = 128u;      // gfx::k_shadow_water_reflect_full
static const uint k_shadow_water_reflect_unshadowed = 256u;  // gfx::..._unshadowed
static const float k_water_reflect_m = 4000.0;             // gfx::k_water_reflect_m

// **The diagnostic** (`renderer.water.reflect_shadow` 3; water.md, "Reflections of the scene"): both
// rate bits at once, which no rate sets. Each water pixel's reflection is a colour saying what its
// rays met — red where the rippled ray met nothing, green where it met a surface, and blue added
// where the ray the same pixel would send off a flat mirror met one — scaled past any exposure, so
// a capture's channels read as bits. What tells the stripes' causes apart: a caster the chain or the
// budget dropped is a miss of both rays (red), the waves sending the ray off what the mirror holds
// is magenta, a hit is green or cyan.
static const float k_water_reflect_diagnostic_scale = 1.0e9;
bool water_reflect_diagnostic(uint flags) {
  const uint both = k_shadow_water_reflect_full | k_shadow_water_reflect_unshadowed;
  return (flags & both) == both;
}

// **The shortcut** (R325; `renderer.water.reflect_lite`, off;
// gfx::k_resolve_diagnose_water_reflect_lite, bit 22 of the specialization word
// `k_resolve_diagnose`): a water pixel's reflected hit shaded by
// fewer terms (`shade_hit`'s `lite`): the hemisphere the sky's harmonics alone, without the bounce's
// cache or a crown's prior, and the ground's root material at the mesh's UV, without the layers'
// blend or the shore's wet band. A wrong picture by the reflection of shade and of a layered or wet
// bank, for the time the hit's shading costs (resolve-in-passes.md, "The water's own rays"); the wet
// ground's film keeps the full form. A constant of the pipeline, never a run-time bit: off, the
// driver folds `lite` to false and the pipeline is the one the tree compiles without the shortcut.
// **By halves** (R329): bit 22 the ambient half, bit 26 the root material half, R325's whole
// shortcut both; and R329's measurement words (`k_diagnose_water_reflect_ambient`, `_root`)
// draw one half each from the sweep's run-time word, so the two are timed apart in one load.
static const uint k_diagnose_water_reflect_lite_ambient = 4194304u;  // the ambient half alone
static const uint k_diagnose_water_reflect_lite_root = 67108864u;     // the root half alone
// The colour a reflected hit draws under R325's measurement word: a mid grey, never the sky.
static const float k_water_reflect_measure_grey = 0.25;

// Whether this pixel's reflected hit asks its shadow ray (above).
bool water_reflect_shadowed(uint flags, uint2 pixel) {
  if ((flags & k_shadow_water_reflect_unshadowed) != 0) return false;
  if ((flags & k_shadow_water_reflect_full) != 0) return true;
  return ((pixel.x ^ pixel.y) & 1u) == 0u;
}

// The pixel's reflection along `r`, or `sky` — what the branch reflected before — where the frame
// asks for none, the ray leaves along the surface, or it meets nothing. `own`: a water pixel's own
// reflection (R325's measurement words and shortcut reach it), not the wet ground's film.
float3 water_reflection(ResolveParams* params, Surface s, float3 r, float ray_bias, float3 sky,
                        bool own) {
  if ((params->shadow_flags & k_shadow_water_reflect) == 0 || params->scene == k_no_scene) {
    return sky;
  }
  if (own && diagnosed(k_diagnose_water_reflect)) return sky;  // R325: the ray not traced
  if (!(r.y > 1.0e-4)) return sky;
  RayDesc ray;
  ray.Origin = s.position + float3(0.0, ray_bias, 0.0);
  ray.Direction = r;
  ray.TMin = 0.0;
  ray.TMax = k_water_reflect_m;
  // The diagnostic's second ray, the flat mirror's (the view reflected off the level surface from
  // the same point), goes through the same trace in a loop of two rather than a second call: a
  // second inlined ray query is a second set of the query's registers in every water pixel's
  // shader, which the default path would pay for.
  const bool diagnostic = water_reflect_diagnostic(params->shadow_flags);
  const float3 d = normalize(s.position - params->camera.xyz);
  const float3 flat = float3(d.x, -d.y, d.z);
  bool met[2] = {false, false};
  SceneHit hit;
  const uint rays = diagnostic ? 2u : 1u;
  [loop] for (uint i = 0; i < rays; ++i) {
    RayDesc probe = ray;
    if (i == 1u) probe.Direction = flat;
    if (i == 0u || flat.y > 1.0e-4) met[i] = trace_scene_hit(params, probe, hit);
  }
  if (diagnostic) {
    return float3(met[0] ? 0.0 : 1.0, met[0] ? 1.0 : 0.0, met[1] ? 1.0 : 0.0) *
           k_water_reflect_diagnostic_scale;
  }
  if (!met[0]) return sky;
  // R325: the ray traced, and what it met a constant (its shading, its sun ray and its air out).
  if (own && diagnosed(k_diagnose_water_reflect_shade)) return float3(k_water_reflect_measure_grey);
  // The ray's width at the hit: this view's pixel angle (two over the projection's y scale and the
  // height; the eye is the frame's origin, so the view-projection's second row is the scale times a
  // unit vector) times the mirrored path's length, the eye to the surface and on to the hit.
  const float p11 = length(params->view_proj[1].xyz);
  const float angle = 2.0 / max(p11 * float(params->height), 1e-6);
  const float footprint_m = angle * (length(s.position - params->camera.xyz) + hit.t);
  uint lite = 0u;  // R329: shade_hit's halves
  if (own && ((k_resolve_diagnose & k_diagnose_water_reflect_lite_ambient) != 0u ||
              diagnosed(k_diagnose_water_reflect_ambient))) {
    lite |= k_hit_lite_ambient;
  }
  if (own && ((k_resolve_diagnose & k_diagnose_water_reflect_lite_root) != 0u ||
              diagnosed(k_diagnose_water_reflect_root))) {
    lite |= k_hit_lite_root;
  }
  float3 radiance = shade_hit(params, ray, hit, footprint_m,
                              water_reflect_shadowed(params->shadow_flags, g_fade_pixel), lite);
  // The air between the surface and the hit, out of the frame's aerial table along the ray's
  // direction: the table is the eye's, which the surface is a few metres from, so this is the air
  // over a path the eye's own view along that direction would cross.
  if (params->sky_params != 0) {
    SkyParams* sky_params = (SkyParams*)params->sky_params;
    float3 inscatter = float3(0.0);
    float transmittance = 1.0;
    sky_aerial(sky_params, r, hit.t, inscatter, transmittance);
    radiance = radiance * transmittance + inscatter;
  }
  return radiance;
}

// **The reflection in a pass of its own** (R380, `renderer.water.reflect_pass`, off;
// docs/experiments/resolve-in-passes.md, "The water's reflection in a pass"). Under the switch the
// compute pass of water_reflect_pass.slang asks a water pixel's rays by the function above, before
// the resolve, and leaves what each came back with in two planes of three floats a pixel: plane 0
// the reflection of the water's top, plane 1 the mirror of the film on its bed (W164). The resolve's
// pipeline is made with this constant and reads them where it traced. Unset, its default, the
// driver is expected to fold the read away and leave the traced branch alone, which its statistics
// have yet to show; only the ray-traced water modules and the pass's own declare it. The wet
// ground's own two rays (visibility_resolve.slang, the sheet's and the film's) stay the resolve's:
// their normal is the ground's sampled material's.
[vk::constant_id(380)] const bool k_water_reflect_pass = false;  // gfx::k_spec_water_reflect_pass

// What a plane's x holds where the sky stands: the pixel asked no such ray, or the ray met nothing
// (gfx::k_water_reflect_none). The resolve then keeps the sky it has itself, to the bit, so the
// pass writes no sky of its own and a pixel the two stages judge differently at an edge (a compute
// stage may round where a fragment stage does not) reads the sky and never another frame's words.
// No radiance is it: what a hit returns is not negative.
static const float k_water_reflect_none = -1.0;

// Where pixel `pixel`'s three floats of `plane` lie: behind the half pass's blocks and the sun
// pass's mask in the view's one buffer (`sun_pass_mask`), the mask's words always there under the
// switch, so the planes' place never depends on which of the two passes runs
// (gfx::water_reflect_plane_words).
float* water_reflect_texel(ResolveParams* params, uint2 pixel, uint plane) {
  const uint blocks = ((params->width + 1u) >> 1) * ((params->height + 1u) >> 1);
  const uint mask = ((params->width + 31u) >> 5) * params->height;
  const uint at = (plane * params->height + pixel.y) * params->width + pixel.x;
  return (float*)(params->half_sun + (uint64_t(blocks) + uint64_t(mask)) * 4u + uint64_t(at) * 12u);
}

// The resolve's read: what the pass's ray met, or `sky`.
float3 water_reflect_read(ResolveParams* params, uint plane, float3 sky) {
  float* texel = water_reflect_texel(params, g_fade_pixel, plane);
  if (texel[0] == k_water_reflect_none) return sky;
  return float3(texel[0], texel[1], texel[2]);
}

#ifdef RESOLVE_WATER_REFLECT_PASS
// **What a pixel's water asks**, in the pass's module alone. The pass runs the resolve's own water
// code to the point where it would trace (`water_pixel_volume`, `water_pixel_low`), and there the
// code says its rays here in place of tracing them, so nothing of the water's model is written
// twice; the entry point then traces them through one written-out call to `water_reflection`, where
// a call at each place would be a copy at each (R418).
static uint g_reflect_asked = 0u;  // bit 0 the top's ray, bit 1 the film's
static float3 g_reflect_from = float3(0.0);
static float g_reflect_bias = 0.0;
static float3 g_reflect_top = float3(0.0);
static float3 g_reflect_film = float3(0.0);
void water_reflect_ask(Surface s, float ray_bias, uint plane, float3 r) {
  g_reflect_from = s.position;
  g_reflect_bias = ray_bias;
  if (plane == 0u) {
    g_reflect_top = r;
  } else {
    g_reflect_film = r;
  }
  g_reflect_asked |= 1u << plane;
}
#endif

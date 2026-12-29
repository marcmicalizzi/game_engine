// **The water's reflection in a pass of its own** (roadmap R380; `renderer.water.reflect_pass`, off;
// docs/experiments/resolve-in-passes.md, "The water's reflection in a pass"; water.md, "The
// reflection in a pass of its own").
//
// A water pixel's reflection is a ray and the shading of what it met — the ground's layers, a
// foliage's maps, the bounce's cache, the sun's ray from the hit — and the resolve does both while
// it holds its own pixel's shading state. Under the switch this compute pass does them before the
// resolve, a thread a pixel, holding the ray's origin and little else, and leaves the radiance in
// the view's own buffer; the resolve's pipeline is made with `k_water_reflect_pass`
// (water_reflect.slang) and reads two planes of floats where it traced. The picture is meant
// to be the same bytes, which systems/water/tests/water_reflect_pass_tests.cpp asks.
//
// **Nothing of the water is written twice.** This file includes the resolve's, with
// RESOLVE_WATER_REFLECT_PASS: the resolve's own `water_pixel` and `open_water_pixel` run to the
// point where they would trace, and say their rays there (`water_reflect_ask`) instead of tracing
// them. So the wave's normal, the depth, the shore's fade, the bed's normal under the film and the
// question whether a ray is asked at all are the resolve's code on the same inputs. The rays are
// then traced here, through **one** written-out call to `water_reflection`: slangc writes every
// call out whole, and the four places the resolve could trace from would be four copies.
//
// **Which pixels, and what the others hold.** Every pixel the resolve shades as water: a water
// material's, and the open sea's plane in front of a surface or over an empty pixel. A pixel that
// asked nothing, or whose ray met nothing, is written `k_water_reflect_none`, which the resolve
// reads as its own sky. A pixel of a surface that is not water, in a scene with no open sea, is
// left unwritten: the resolve asks what a material is by the same integers, so it never reads one.
// With an open sea every pixel is written, because there the question is a comparison of floats.
//
// **Not asked here**: the wet ground's sheet and film, whose rays leave by the ground's own sampled
// normal; the resolve traces them as it did.

#define RESOLVE_RAY_SHADOWS 1
#define RESOLVE_HIT_SHADE_CALL 1
#define RESOLVE_HALF_PASS 1
#define RESOLVE_WATER 1
#define RESOLVE_WATER_REFLECT_PASS 1
#include "visibility_resolve.slang"

// Runs the resolve's water code for this pixel, which says its rays (`g_reflect_asked`). False where
// the resolve cannot read the planes at this pixel.
bool water_reflect_pixel(ResolveParams* params, uint2 p) {
  const bool open = params->water_open_instance != 0xffffffffu;
  const float2 source = float2(p) + 0.5;
  // The pixel as fs_resolve decodes it: an empty tile, an empty word, or a surface.
  uint64_t value = 0;
  bool covered = true;
  if (params->coverage != 0) {
    uint* tiles = (uint*)params->coverage;
    covered = tiles[(p.y >> 5) * params->coverage_pitch + (p.x >> 5)] != 0;
  }
  if (covered) value = ((uint64_t*)params->visibility)[p.y * params->width + p.x];
  if (value == 0 && !open) return false;
  const bool has_surface = value != 0;
  float distance = 0.0;
  float3 position = float3(0.0);
  if (has_surface) {
    const uint id = uint(value & 0xffffffffu);
    const uint pair = id >> 8;
    uint2 entry;
    if (params->pairs != 0) {
      entry = ((uint2*)params->pairs)[pair];
    } else {
      entry = visible_entry(params->visible, entry_of_pair(params->pair_entries, pair));
    }
    const SceneGeometry geo = geometry_of(params);
    const InstanceDesc instance = ((InstanceDesc*)params->instances)[entry.x];
    // Untinted on purpose: water rows carry no tint (R261), and any other row is asked its flags alone.
    const ResolveMaterial material = material_of(geo, instance, entry.y);
    const bool water = (material.flags & k_material_water) != 0;
    if (!water && !open) return false;
    const uint visible_index =
        instance.deform == k_invalid_deform ? 0u : entry_of_pair(params->pair_entries, pair);
    float3 from_eye;
    TriangleFetch tri;
    ScreenBarycentrics at;
    const Surface s = reconstruct_screen_kept(geo, instance, visible_index, entry.y, id & 0xff,
                                              source, params->view_proj, params->camera.xyz,
                                              params->width, params->height, from_eye, tri, at);
    if (water) {
      if (!diagnosed(k_diagnose_water_pixels)) {
        const float ray_bias =
            ray_offset(geo, instance, params->shadow_bias, params->shadow_bias_steps);
        water_pixel(params, geo, instance, visible_index, entry.y, id & 0xff, source, s, from_eye,
                    material, ray_bias);
      }
      return true;
    }
    distance = length(from_eye);
    position = s.position;
  }
  if (!diagnosed(k_diagnose_open_sea)) {
    float4 sea;
    open_water_pixel(params, source, p, has_surface, distance, position, sea);
  }
  return true;
}

void water_reflect_write(ResolveParams* params, uint2 p, uint plane, float3 radiance) {
  float* texel = water_reflect_texel(params, p, plane);
  texel[0] = radiance.x;
  texel[1] = radiance.y;
  texel[2] = radiance.z;
}

// A thread a pixel of the view's visibility region (gfx::k_water_reflect_workgroup).
[shader("compute")]
[numthreads(8, 8, 1)]
void water_reflect_main(uint3 id : SV_DispatchThreadID) {
  ResolveParams* params = (ResolveParams*)g_push.params;
  const uint2 p = id.xy;
  if (p.x >= params->width || p.y >= params->height) return;
  // Only the shaded picture draws water by its model, and no measurement stop or count of the sun's
  // rays does (fs_resolve): there the resolve reads nothing.
  if (params->mode != 3u || (params->resolve_stop & (0xffu | k_stop_count)) != 0u) return;
  if ((k_resolve_diagnose & k_diagnose_sweep) != 0u) {  // R316's run-time word, as fs_resolve's
    const uint word = params->resolve_stop >> k_diagnose_sweep_shift;
    g_sweep = (word & ~k_diagnose_sweep_packed) |
              ((word & k_diagnose_sweep_packed) << k_diagnose_sweep_pack_shift);
  }
  if (!resolve_water_tier()) return;
  g_fade_pixel = p;
  if (!water_reflect_pixel(params, p)) return;
  Surface from = (Surface)0;
  from.position = g_reflect_from;
  [loop] for (uint plane = 0u; plane < 2u; ++plane) {
    float3 met = float3(k_water_reflect_none);
    if ((g_reflect_asked & (1u << plane)) != 0u) {
      const bool top = plane == 0u;
      met = water_reflection(params, from, top ? g_reflect_top : g_reflect_film, g_reflect_bias,
                             float3(k_water_reflect_none), top);
    }
    water_reflect_write(params, p, plane, met);
  }
}

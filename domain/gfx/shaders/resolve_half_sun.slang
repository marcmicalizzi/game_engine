// **The half-rate sun pass** (docs/subsystems/renderer.md, "A shading rate by region"; roadmap
// R126): the sun's shadow ray once per 2x2 block of a view's visibility region in its half-rate
// columns, written for the resolve to take instead of tracing four.
//
// Why a pass and not a lane trick: the resolve is a fragment pass and a fragment quad is already a
// 2x2 block, but masking three lanes of a quad saves no warp time — the warp runs the ray for the
// lane that traces, and its traversal is the cost. The saving has to come from fewer warps, so the
// rays are asked by a quarter-size dispatch of their own, between the visibility buffer and the
// resolve, and the resolve reads one word a pixel where it traced one ray.
//
// **The block rule.** A block is taken only where its four visibility words hold one pair — one
// (instance, cluster), and so one material: a pair's material is its cluster's index plus its
// instance's base, so equal pairs are equal materials — and none of them is empty. A silhouette, a
// mask's edge (the pixel the mask cut shows the pair behind it) and a material's boundary are a
// second pair in the block, so they stay per pixel by construction. The representative is the
// **top-left pixel**: its point is reconstructed at its own centre exactly as the resolve
// reconstructs it, and its ray is the one `shadow_ray_blocked` asks for that pixel — the same
// function, the same flags and the same mask loop, because this file includes the resolve's — so
// the top-left pixel draws what it drew at full rate and the other three take its answer. The block
// centre was the alternative; it would centre the shadow's edge by half a pixel, but it lies on no
// pixel's triangle, so its point is the top-left triangle's plane extrapolated, which on a crease
// of the same pair is a point on no surface.
//
// A block is not taken (`k_half_sun_not_taken`, and its pixels trace as before) where the view
// asks no sun — a mode other than the shaded picture and the shadow view, no sun bit, no scene —
// where the surface faces away from the sun by both its interpolated and its geometric normal (the
// resolve does not ask there unless a normal map turns it back, and then that pixel traces), and,
// under rays near and maps far, where the maps answer the whole query.

#define RESOLVE_RAY_SHADOWS 1
#define RESOLVE_HALF_PASS 1
#include "visibility_resolve.slang"

// The block's answer: the pair << 1 | blocked, or k_half_sun_not_taken.
uint half_sun_block(ResolveParams* params, uint2 block) {
  const uint2 p = block * 2u;
  if (p.x + 1u >= params->width || p.y + 1u >= params->height) return k_half_sun_not_taken;
  if (params->mode != 3u && params->mode != 6u) return k_half_sun_not_taken;
  if ((params->shadow_flags & k_shadow_sun) == 0 || params->scene == k_no_scene) {
    return k_half_sun_not_taken;
  }
  // Under the cascaded maps alone the sun is not traced at all.
  if ((params->shadow_flags & (k_shadow_cascades | k_shadow_hybrid)) == k_shadow_cascades) {
    return k_half_sun_not_taken;
  }
  // A 32 x 32 tile the Hi-Z build found empty holds no surface (fs_resolve, the coverage mask).
  if (params->coverage != 0) {
    uint* tiles = (uint*)params->coverage;
    if (tiles[(p.y >> 5) * params->coverage_pitch + (p.x >> 5)] == 0) return k_half_sun_not_taken;
  }
  uint64_t* visibility = (uint64_t*)params->visibility;
  const uint row = p.y * params->width + p.x;
  const uint64_t v00 = visibility[row];
  const uint64_t v10 = visibility[row + 1u];
  const uint64_t v01 = visibility[row + params->width];
  const uint64_t v11 = visibility[row + params->width + 1u];
  if (v00 == 0 || v10 == 0 || v01 == 0 || v11 == 0) return k_half_sun_not_taken;
  const uint id = uint(v00 & 0xffffffffu);
  const uint pair = id >> 8;
  if ((uint(v10 & 0xffffffffu) >> 8) != pair || (uint(v01 & 0xffffffffu) >> 8) != pair ||
      (uint(v11 & 0xffffffffu) >> 8) != pair) {
    return k_half_sun_not_taken;
  }
  // The top-left pixel, decoded and reconstructed as fs_resolve does it.
  uint2 entry;
  if (params->pairs != 0) {
    entry = ((uint2*)params->pairs)[pair];
  } else {
    entry = visible_entry(params->visible, entry_of_pair(params->pair_entries, pair));
  }
  const SceneGeometry geo = geometry_of(params);
  InstanceDesc* instances = (InstanceDesc*)params->instances;
  const InstanceDesc instance = instances[entry.x];
  const uint visible_index =
      instance.deform == k_invalid_deform ? 0u : entry_of_pair(params->pair_entries, pair);
  float3 from_eye;
  const float2 source = float2(p) + 0.5;
  const Surface s = reconstruct_screen(geo, instance, visible_index, entry.y, id & 0xff, source,
                                       params->view_proj, params->camera.xyz, params->width,
                                       params->height, from_eye);
  const float3 sun = params->sun.xyz;
  // A foliage material (R164) takes the sun from either side of its plane, and its ray leaves from
  // the light's side (`ray_side`), as fs_resolve asks it; every other block is decided as before.
  const bool foliage = material_is_foliage(material_of(geo, instance, entry.y));
  if (!foliage && dot(s.normal, sun) <= 0.0 && dot(s.geometric, sun) <= 0.0) {
    return k_half_sun_not_taken;
  }
  if ((params->shadow_flags & k_shadow_hybrid) != 0 && hybrid_weight(params, s.position) >= 1.0) {
    return k_half_sun_not_taken;
  }
  const float ray_bias = ray_offset(geo, instance, params->shadow_bias, params->shadow_bias_steps);
  g_fade_pixel = p;
  const float3 origin = s.position + (foliage ? ray_side(s.geometric, sun) : s.geometric) * ray_bias;
  const float3 aimed = disc_aimed(params, 0u, sun);  // R455: the disc's middle but for its switch
  const bool blocked = shadow_ray_blocked(params, k_shadow_sun, origin, aimed, 1e30);
  return (pair << 1) | (blocked ? 1u : 0u);
}

// ---- the sun pass (R283; docs/experiments/resolve-in-passes.md) -------------------------------
//
// **The sun's shadow in a pass of its own.** The resolve holds its whole shading state across every
// ray query it makes, and the driver allocates its registers for the most it holds anywhere, so its
// warps fill a quarter of an SM's slots (frame-waits-on-the-card.md, §8). Under
// `renderer.shadow.sun_pass` this pass asks the sun's ray for every pixel of a view, at full rate,
// before the resolve, with little alive across the query, and writes a bit a pixel; the resolve's
// pipeline is made with `k_diagnose_sun_pass`, which takes the pixel's own sun query out of it and
// reads the bit instead (visibility_resolve.slang, `sun_pass_blocked`). The ray is the half pass's
// rule at every pixel: the pixel's own point reconstructed at its centre as `fs_resolve` does it,
// the same offset, side, flags, masks, micromaps and cross-fade hash, through the same
// `shadow_ray_blocked`, so the bit is the answer the resolve's own ray gave.
//
// **Which pixels ask.** Every pixel the resolve could ask the sun for: a covered, non-empty pixel
// of the shaded picture or the shadow view with the sun's bit, a scene and a ray in its query (not
// the maps alone, nor past the hybrid's band), and not a water pixel where the resolve shades water
// by its own model (`k_diagnose_pass_water`; the water asks its own rays) — the shaded view only,
// since the shadow view and a measurement stop read the bit for water too. A pixel whose shading
// normal cannot face the sun asks nothing in the resolve; the pass proves that only for a material
// that perturbs nothing — no normal map, no layered ground, no ground detail, no detail map (R468),
// not foliage — whose shading normal is the interpolated one turned to the triangle's side, and
// traces every other.
// A pixel that asks nothing reads 0, lit, which the resolve never reads.
//
// **Beside the half pass** (R288): on a frame the half pass also runs — a frame wider than 2.5:1,
// whose outer thirds it takes by default — it runs first and this pass reads its blocks: a pixel
// whose block it took for the pixel's pair asks nothing here, since the resolve takes the block's
// answer for it (`sun_pass_said_blocked`) as it does with the switch off. So the side columns keep
// the half pass's picture and its quarter of the rays, and this pass traces exactly the pixels the
// resolve would have traced itself. Its mask lies behind the blocks (`sun_pass_mask`).
//
// **Under accumulation** (R162; sun_alternate.slang, which includes this file with
// `RESOLVE_SUN_ALTERNATE` defined): the same function asked of half the pixels, which also wants to
// know whether a ray was asked at all, and an entry point of its own in place of the two below.
#ifdef RESOLVE_SUN_ALTERNATE
static bool g_sun_asked = false;  // set by `sun_pass_pixel` just before its ray
#endif
bool sun_pass_pixel(ResolveParams* params, uint2 p) {
  if (p.x >= params->width || p.y >= params->height) return false;
  if (params->mode != 3u && params->mode != 6u) return false;
  if ((params->shadow_flags & k_shadow_sun) == 0 || params->scene == k_no_scene) return false;
  if ((params->shadow_flags & (k_shadow_cascades | k_shadow_hybrid)) == k_shadow_cascades) {
    return false;
  }
  if (params->coverage != 0) {
    uint* tiles = (uint*)params->coverage;
    if (tiles[(p.y >> 5) * params->coverage_pitch + (p.x >> 5)] == 0) return false;
  }
  uint64_t* visibility = (uint64_t*)params->visibility;
  const uint64_t value = visibility[p.y * params->width + p.x];
  if (value == 0) return false;
  const uint id = uint(value & 0xffffffffu);
  const uint pair = id >> 8;
  // R288: the half pass's block, taken for this pair, answers this pixel in the resolve. The same
  // function with the same pixel and pair the resolve passes it, so the two agree on every pixel; a
  // view with no half-rate columns says `k_half_none` before it reads a block.
  if (half_sun_answer(params, p, pair) != k_half_none) return false;
  uint2 entry;
  if (params->pairs != 0) {
    entry = ((uint2*)params->pairs)[pair];
  } else {
    entry = visible_entry(params->visible, entry_of_pair(params->pair_entries, pair));
  }
  const SceneGeometry geo = geometry_of(params);
  InstanceDesc* instances = (InstanceDesc*)params->instances;
  const InstanceDesc instance = instances[entry.x];
  const ResolveMaterial material = material_of(geo, instance, entry.y);
  // Only where the resolve will shade the water by its own model: the shaded view with no
  // measurement stop before the water (`stop_skips(k_stop_water)`). The shadow view asks a water
  // pixel's sun before the water branch, and a stop sends it down the generic path, so both read
  // this bit and are traced here (R283 M1: under the switch they read lit).
  const uint stop = params->resolve_stop & 0xffu;
  if ((k_resolve_diagnose & k_diagnose_pass_water) != 0u && params->mode == 3u &&
      (stop == 0u || stop >= k_stop_water) && (material.flags & k_material_water) != 0u) {
    return false;
  }
  const uint visible_index =
      instance.deform == k_invalid_deform ? 0u : entry_of_pair(params->pair_entries, pair);
  float3 from_eye;
  const Surface s = reconstruct_screen(geo, instance, visible_index, entry.y, id & 0xff,
                                       float2(p) + 0.5, params->view_proj, params->camera.xyz,
                                       params->width, params->height, from_eye);
  const float3 sun = params->sun.xyz;
  const bool foliage = material_is_foliage(material);
  // 512: k_material_terrain_layers, whose name only the terrain variant includes.
  // Snow on things (W410) bends the normal of what it lies on, whatever the material says, and a
  // scene with decals (R467) may turn any surface's, so its pass traces every pixel it would prove.
  const bool perturbs = foliage || k_scene_snow || k_scene_decals != 0u ||
                        material.normal_texture != k_no_texture ||
                        (material.flags & (512u | k_material_ground_detail)) != 0u ||
                        material_detail_map(material);  // R468: false at compile without one
  if (!perturbs) {
    const float3 n = dot(s.normal, s.geometric) < 0.0 ? -s.normal : s.normal;
    // A margin, not 0: the resolve's own test is the same expression in a fragment stage, which the
    // driver may round otherwise; a pixel within it is traced, never left lit (R283, the deformed
    // case: 11 terminator pixels of a wave-deformed cube said lit here and blocked there at 0).
    if (dot(n, sun) < -1.0e-3) return false;
  }
  if ((params->shadow_flags & k_shadow_hybrid) != 0 && hybrid_weight(params, s.position) >= 1.0) {
    return false;
  }
  const float ray_bias = ray_offset(geo, instance, params->shadow_bias, params->shadow_bias_steps);
  g_fade_pixel = p;
  const float3 origin = s.position + (foliage ? ray_side(s.geometric, sun) : s.geometric) * ray_bias;
#ifdef RESOLVE_SUN_ALTERNATE
  g_sun_asked = true;
#endif
  return shadow_ray_blocked(params, k_shadow_sun, origin, disc_aimed(params, 0u, sun), 1e30);
}

#ifndef RESOLVE_SUN_ALTERNATE
// A word of the mask a row of 32 threads: each sets its pixel's bit in the group's word for its
// row, and the row's first thread writes it. Every thread reaches both barriers.
groupshared uint g_sun_words[4];  // gfx::k_sun_pass_rows

[shader("compute")]
[numthreads(32, 4, 1)]  // gfx::k_sun_pass_rows rows of 32
void sun_pass_main(uint3 id : SV_DispatchThreadID, uint3 local : SV_GroupThreadID) {
  ResolveParams* params = (ResolveParams*)g_push.params;
  if (local.x == 0u) g_sun_words[local.y] = 0u;
  GroupMemoryBarrierWithGroupSync();
  if (sun_pass_pixel(params, id.xy)) InterlockedOr(g_sun_words[local.y], 1u << local.x);
  GroupMemoryBarrierWithGroupSync();
  const uint pitch = (params->width + 31u) >> 5;
  if (local.x == 0u && id.y < params->height) {
    // R288: behind the half pass's blocks in the view's one buffer.
    sun_pass_mask(params)[id.y * pitch + (id.x >> 5)] = g_sun_words[local.y];
  }
}

// One thread a block of the half-rate columns: the view's left side, then its right, packed into
// one dispatch `gfx::HalfRateWindow::columns` blocks wide.
[shader("compute")]
[numthreads(8, 8, 1)]
void half_sun_main(uint3 id : SV_DispatchThreadID) {
  ResolveParams* params = (ResolveParams*)g_push.params;
  const uint blocks_x = (params->width + 1u) >> 1;
  const uint blocks_y = (params->height + 1u) >> 1;
  const uint b0 = params->half_x0 >> 1;
  const uint b1 = params->half_x1 >> 1;
  const uint columns = b0 + (blocks_x - b1);
  if (id.x >= columns || id.y >= blocks_y) return;
  const uint bx = id.x < b0 ? id.x : b1 + (id.x - b0);
  uint* answers = (uint*)params->half_sun;
  answers[id.y * blocks_x + bx] = half_sun_block(params, uint2(bx, id.y));
}
#endif  // RESOLVE_SUN_ALTERNATE

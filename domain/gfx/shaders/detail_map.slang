// A detail map on a mesh material (R468; docs/subsystems/renderer.md, "A detail map";
// docs/experiments/normal-filtering.md, "A second set over the first").
//
// A second set of maps — a normal, a colour, a roughness, any of them — tiled over the material's
// own mapping (its UVs, or its projection's planes) `repeats` times a base repeat, so a surface
// seen from half a metre has something at the scale the eye is asking for. Every number is in the
// material's `DetailMapRecord`, a table entry of its own.
//
// **Faded by the pixel's footprint**, as a part of one repeat of the detail: the share drawn is 1 up
// to `fade_start` and 0 from `fade_end`, a smoothstep between, whose value and slope are
// continuous. **Past the fade no map is read**: three reads a mapping at most, on near pixels
// alone. Inside it each map is read at its own level of the footprint.
//
// **What the pixel does not draw is kept.** The colour and the roughness multiply the base's by the
// map over its own mean, so their mean over the surface is the base's at every distance, and a
// reader that knows nothing of the detail (the bounce, a reflection's hit, the far field) reads
// that mean. The normal's slopes are added to the base's, and what is not drawn of their mean
// square goes to the roughness through the material filter's own function
// (`brdf_filter_roughness`, R97). With s the slope read at the pixel's level, f the share, M the
// mean |s|^2 over the finest level's texels and m the same mean at the level read:
//
//     drawn  f s        lost  f (|s|^2 + M - m) + (1 - f) M - |f s|^2
//
// Averaged over the surface the two sum to M whatever f and the level are, so a detail that leaves
// the shading normal, by a coarser level or by the fade, arrives in the lobe's width over the same
// footprints, and no distance shows a step. M and m are the record's, found once at the load, so
// the variance chain a base normal map carries is not read here. Where two planes of a projection
// meet, the sum is over the planes by their weights, the terrain layers' own combination: what the
// planes disagree on there is lost to the roughness too.
//
// **Two readers, one function**: the resolve, at its pixel's footprint, and the reference path
// tracer, which has none (level 0, the share 1 and, on one mapping, the loss 0: its samples do the
// filtering). Neither compiles a line of it without `k_scene_detail_map`.

#ifndef ENGINE_DETAIL_MAP_SLANG
#define ENGINE_DETAIL_MAP_SLANG

#include "material.slang"

static const uint k_material_detail_map = 64u;  // gfx::k_material_detail_map, a surface-class bit
// gfx::k_spec_scene_detail_map: true only where the scene holds a detail map.
[vk::constant_id(468)] const bool k_scene_detail_map = false;

// Mirrors gfx::DetailMapRecord (128 bytes): scalars, then four 16-aligned rows, so its layout is
// the C++ one word for word.
struct DetailMapRecord {
  uint normal_texture;
  uint colour_texture;
  uint roughness_texture;
  uint sampler_slot;
  float repeats;
  float normal_texels;  // each map's longer side: its level 0 texels in one repeat of the detail
  float colour_texels;
  float roughness_texels;
  float fade_start;  // of one repeat of the detail, a pixel
  float fade_end;
  float normal_scale;
  uint zero;           // a material's `flags`
  float slope_square;  // M above, `normal_scale` in it
  float colour_strength;
  float roughness_strength;
  float pad0;
  float4 inverse_mean;     // rgb 1 / the colour's mean, w 1 / the roughness's; 0: a black channel
  float4 level_square[3];  // m above at levels 1 to 12, `normal_scale` in it
};

// The surface class (gfx::material_surface_class) with the bit, under the scene's constant.
bool material_detail_map(ResolveMaterial material) {
  return k_scene_detail_map && (material.flags & k_material_detail_map) != 0u &&
         (material.flags & (k_material_water | 512u | 0xff000000u)) == 0u;
}

// The table index of the material's record: `uv_offset.w`'s bits, or a coated material's
// `uv_offset.z`'s (gfx::detail_map_word), whose coat has the other. `material_coated` asks
// `k_scene_coat` first, so a pipeline made without it, which is every one of a scene with no coat,
// has no choice left to make and reads `w`. A pipeline of a scene that has both is made with both
// constants: with this one's alone it would read a coat as an index.
uint detail_map_record_index(ResolveMaterial material) {
  return material_coated(material) ? asuint(material.uv_offset.z) : asuint(material.uv_offset.w);
}

// What a detail map does to a surface: factors on its colour and roughness, a tilt of its shading
// normal and the slope the pixel does not draw.
struct DetailMap {
  float3 colour;
  float roughness;
  float3 tilt;  // the drawn slopes along the tangent frame, summed over the planes
  float lost;   // the mean square slope handed to the roughness
};

// The share drawn at a footprint of `repeats_a_pixel`. `start` is under `end` (the load refuses any
// other), so the ramp divides by no zero.
float detail_map_share(float repeats_a_pixel, float start, float end) {
  const float t = saturate((repeats_a_pixel - start) / (end - start));
  return 1.0 - t * t * (3.0 - 2.0 * t);
}

// The level a map of `texels` a repeat is read at: the footprint's longer side, one texel a pixel.
float detail_map_level(float repeats_a_pixel, float texels) {
  return log2(max(repeats_a_pixel * texels, 1.0));
}

// m at a level, whole or between two. A level is its finer one's average, so the two levels' slopes
// at a place have the coarser one's mean square between them, and a blend by t of levels k and
// k + 1 has the mean square m(k) + (1 - (1 - t)^2) (m(k + 1) - m(k)): m(k) to the bit at level k.
float detail_map_level_square(DetailMapRecord r, float level) {
  const float held = min(level, 12.0);
  const uint k = min(uint(held), 11u);
  const uint finer = max(k, 1u) - 1u;  // an index in range whichever arm is taken
  const float fine = k == 0u ? r.slope_square : r.level_square[finer >> 2u][finer & 3u];
  const float coarse = r.level_square[k >> 2u][k & 3u];
  const float rest = 1.0 - (held - float(k));
  return fine + (1.0 - rest * rest) * (coarse - fine);
}

// A BC5 texel's slopes at the record's strength. The rebuilt z is held off zero, which a block's
// rounding can reach on a texel no authored detail has; gfx::detail_map_slope_square is the same,
// and is what the record's means are taken of.
float2 detail_map_slope(float2 texel, float normal_scale) {
  const float2 xy = texel * 2.0 - 1.0;
  const float z = sqrt(max(1.0 - dot(xy, xy), 1.0 / 256.0));
  return xy * (normal_scale / z);
}

float4 detail_map_read(uint texture_slot, uint sampler_slot, float2 uv, float level) {
  return g_textures[NonUniformResourceIndex(texture_slot)].SampleLevel(
      g_samplers[NonUniformResourceIndex(sampler_slot)], uv, level);
}

// A map's texels over its means, a channel each: 1 for a channel whose inverse the record keeps at
// zero (gfx::detail_map_inverse_mean), where the map is black and its factor would take the base's
// channel to black with it.
float4 detail_map_over_mean(float4 texel, float4 inverse_mean) {
  return select(inverse_mean > float4(0.0), texel * inverse_mean, float4(1.0));
}

DetailMap detail_map_none() {
  DetailMap sum;
  sum.colour = float3(0.0, 0.0, 0.0);
  sum.roughness = 0.0;
  sum.tilt = float3(0.0, 0.0, 0.0);
  sum.lost = 0.0;
  return sum;
}

// The arithmetic of one mapping's part, `weight` of the whole, at a share drawn: the map's texels
// over their means (1 for a map the set has not) and its slope at a level whose mean square is
// `level_square` (`tilts` false: nothing is tilted and the whole mean square is lost). No texture
// is read here, so the probe the tests run is this function. `sum.lost` gathers the slopes' mean
// square; `detail_map_close` takes the drawn part off it once, after the last mapping.
void detail_map_lay(DetailMapRecord r, float weight, float share, float3 colour_over_mean,
                    float roughness_over_mean, bool tilts, float2 slope, float level_square,
                    float3 tangent, float3 bitangent, inout DetailMap sum) {
  sum.colour += weight * (1.0 + share * r.colour_strength * (colour_over_mean - 1.0));
  sum.roughness += weight * (1.0 + share * r.roughness_strength * (roughness_over_mean - 1.0));
  if (!tilts) {
    sum.lost += weight * r.slope_square;
    return;
  }
  sum.tilt += weight * share * (slope.x * tangent + slope.y * bitangent);
  sum.lost += weight * (r.slope_square + share * (dot(slope, slope) - level_square));
}

void detail_map_close(inout DetailMap sum) {
  sum.lost = max(sum.lost - dot(sum.tilt, sum.tilt), 0.0);
}

// One mapping's part with its reads: the base's own `uv` and its derivatives there, and the tangent
// frame its normal map is read in (`framed` false where the triangle has none). Past the fade no
// map is read.
void detail_map_add(DetailMapRecord r, float weight, float2 uv, float2 duv_dx, float2 duv_dy,
                    bool framed, float3 tangent, float3 bitangent, inout DetailMap sum) {
  const float footprint = max(length(duv_dx), length(duv_dy)) * r.repeats;
  const float share = detail_map_share(footprint, r.fade_start, r.fade_end);
  float3 colour = float3(1.0, 1.0, 1.0);
  float roughness = 1.0;
  float2 slope = float2(0.0, 0.0);
  float level_square = 0.0;
  const bool tilts = share > 0.0 && framed && r.normal_texture != k_no_texture;
  if (share > 0.0) {
    const float2 at = uv * r.repeats;
    if (r.colour_texture != k_no_texture)
      colour = detail_map_over_mean(
          detail_map_read(r.colour_texture, r.sampler_slot, at,
                          detail_map_level(footprint, r.colour_texels)), r.inverse_mean).rgb;
    if (r.roughness_texture != k_no_texture)
      roughness = detail_map_over_mean(
          detail_map_read(r.roughness_texture, r.sampler_slot, at,
                          detail_map_level(footprint, r.roughness_texels)).gggg, r.inverse_mean).w;
    if (tilts) {
      const float level = detail_map_level(footprint, r.normal_texels);
      slope = detail_map_slope(detail_map_read(r.normal_texture, r.sampler_slot, at, level).rg,
                               r.normal_scale);
      level_square = detail_map_level_square(r, level);
    }
  }
  detail_map_lay(r, weight, share, colour, roughness, tilts, slope, level_square, tangent,
                 bitangent, sum);
}

// The material's detail at a surface point: on the mapping its own maps are read on, `uv` and its
// derivatives (zero: no footprint) or the projection's planes. `normal` is the interpolated shading
// normal, which the frames are orthonormal to.
DetailMap detail_map_at(SceneGeometry geo, InstanceDesc instance, ResolveMaterial material,
                        TriangleFetch tri, float3 b, float3 normal, bool projected, Projection p,
                        float2 uv, float2 duv_dx, float2 duv_dy) {
  const DetailMapRecord r = ((DetailMapRecord*)geo.materials)[detail_map_record_index(material)];
  DetailMap sum = detail_map_none();
  if (projected) {
    [unroll] for (uint k = 0; k < 3; ++k) {
      const float wk = p.w[k];
      if (wk == 0.0) continue;
      // Plane k's frame, as `apply_normal_map_projected` builds it.
      float3 t = k == 0u ? float3(0.0, 0.0, -sign_or_one(p.n.x))
                         : (k == 1u ? float3(1.0, 0.0, 0.0) : float3(sign_or_one(p.n.z), 0.0, 0.0));
      float3 bt = k == 1u ? float3(0.0, 0.0, -sign_or_one(p.n.y)) : float3(0.0, 1.0, 0.0);
      if (!p.world) {
        t = instance_direction(instance, t);
        bt = instance_direction(instance, bt);
      }
      t = normalize(t - normal * dot(normal, t));
      bt = normalize(bt - normal * dot(normal, bt) - t * dot(t, bt));
      float2 dx;
      float2 dy;
      projection_plane_duv(p, k, dx, dy);
      detail_map_add(r, wk, material_uv(material, projection_plane_uv(p.q, p.n, k)),
                     material_duv(material, dx), material_duv(material, dy), true, t, bt, sum);
    }
  } else {
    float3 tangent = float3(1.0, 0.0, 0.0);
    float3 bitangent = float3(0.0, 0.0, 1.0);
    bool framed = false;
    if (r.normal_texture != k_no_texture)
      framed = tangent_frame(geo, instance, tri, b, normal, tangent, bitangent);
    detail_map_add(r, 1.0, uv, duv_dx, duv_dy, framed, tangent, bitangent, sum);
  }
  detail_map_close(sum);
  return sum;
}

// The detail on the base's colour, on its shading normal (which the base's own map may have tilted
// from `normal` already) and on its roughness (which the base's own filter may have widened: the
// squared widths add).
float3 detail_map_colour(DetailMap d, float3 albedo) { return saturate(albedo * d.colour); }

float3 detail_map_normal(DetailMap d, float3 shading_normal, float3 normal) {
  if (all(d.tilt == float3(0.0, 0.0, 0.0))) return shading_normal;
  // In slopes about `normal` the base's is its tangent part over this cosine, so adding the detail's
  // slope scaled by the cosine is adding the two slopes.
  const float3 n = shading_normal + max(dot(shading_normal, normal), 0.0) * d.tilt;
  const float len = length(n);
  return len > 1e-8 ? n / len : shading_normal;
}

// `filtered` false (ResolveMode 12, the filter's own view) leaves the loss out.
float detail_map_roughness(DetailMap d, float roughness, bool filtered) {
  // `brdf_filter_roughness` widens the squared width by twice a variance along one axis: half the
  // lost mean square, which is both axes'.
  return brdf_filter_roughness(saturate(roughness * d.roughness), filtered ? 0.5 * d.lost : 0.0,
                               0.0);
}

#endif  // ENGINE_DETAIL_MAP_SLANG

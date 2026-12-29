// **Projected decals** (roadmap R467; docs/subsystems/renderer.md, "Projected decals"): a scene's
// boxes, each with a material laid over the surfaces inside it, for every reader that shades one.
//
// The resolve, a reflection's and a refraction's hit, the bounce's hit and the reference path
// tracer call `decals_blend` at the same place in their own order: after the surface's own material
// is sampled and its normal turned to the lit side, before the geometric roughness filter, the
// ground's detail and the wetness. One function, so the pictures agree because there is nothing
// for them to disagree about; what differs between them is the footprint they hand it, and that a
// hit takes no normal, as it takes none of the material's (hit_shade.slang).
//
// The block it reads lies behind the frame's lights (gfx::DecalHeader), at a distance the pipeline
// is made with. **A scene with none has no constant**: every call stands behind it, 0, which the
// driver folds.
#ifndef ENGINE_DECAL_SLANG
#define ENGINE_DECAL_SLANG

#include "material.slang"

// gfx::k_spec_scene_decals: the bytes from the light array to the block, 0 for a scene with none.
[vk::constant_id(467)] const uint k_scene_decals = 0u;

// Mirrors gfx::DecalHeader (16 bytes); the boxes follow it.
struct DecalHeader {
  uint count;
  uint grid;  // bytes from the header to the grid's; 0: none, every box is walked in order
  uint pad0;
  uint pad1;
};

// Mirrors gfx::DecalBox (64 bytes).
struct DecalBox {
  float4 rows[3];  // xyz the box's axis over its size, w the centre's x, y and z from the eye
  uint material;   // its row of the scene's material table
  float opacity;
  float cos_full;  // the facing's cosine at and past which it is whole
  float cos_none;  // at and under which it is gone
};
static const uint64_t k_decal_header_bytes = 16;

// What a surface is before its light, as a decal changes it.
struct DecalSurface {
  float3 albedo;
  float roughness;
  float metallic;
  float3 normal;        // the shading normal, on the lit side
  float normal_filter;  // the share of the geometric roughness filter it takes (`MaterialSample`)
};

// The pixel's footprint on the surface: its two axes where the reader has them, else a width the
// same every way; both zero read level 0.
struct DecalFootprint {
  float3 dx;
  float3 dy;
  float width;
};

DecalFootprint decal_footprint_level0() {
  DecalFootprint f;
  f.dx = float3(0.0);
  f.dy = float3(0.0);
  f.width = 0.0;
  return f;
}
DecalFootprint decal_footprint_width(float width) {
  DecalFootprint f = decal_footprint_level0();
  f.width = width;
  return f;
}

// How much of a decal a surface facing `cosine` from its box's +y takes.
float decal_facing_fade(DecalBox box, float cosine) {
  const float t = saturate((cosine - box.cos_none) / (box.cos_full - box.cos_none));
  return t * t * (3.0 - 2.0 * t);
}

// The base colour image's alpha, which is a decal's shape: 1 with no image. `sample_material` gives
// the colour alone, so it is a read of its own, of the texel that call reads.
float decal_alpha(ResolveMaterial material, float2 uv, float2 duv_dx, float2 duv_dy) {
  if (material.albedo_texture == k_no_texture) return 1.0;
  if ((material.flags & k_material_mipped) == 0) {
    return g_textures[NonUniformResourceIndex(material.albedo_texture)]
        .SampleLevel(g_samplers[NonUniformResourceIndex(material.sampler)], uv, 0)
        .a;
  }
  return g_textures[NonUniformResourceIndex(material.albedo_texture)]
      .SampleGrad(g_samplers[NonUniformResourceIndex(material.sampler)], uv, duv_dx, duv_dy)
      .a;
}

// **One box over a surface.** `p` is the point and `facing` the surface's interpolated normal, on
// the lit side.
//
// **The normal's frame** is the box's and the surface's: the tangent is the box's +x and the
// bitangent the way up its image (its -z), both laid in the plane `facing` stands on. `facing` is
// the interpolated normal of whatever is there and the axis is the box's own, so the frame does not
// know which mesh, triangle or UV it stands on: two meshes meeting at a seam turn a decal's normal
// map alike, and over a rounded corner it turns as the surface does. Then the shading normal goes
// from the surface's own to the decal's by the coverage. A decal with no normal map leaves the
// surface's: paint over a rough stone keeps the stone's relief.
//
// **The material's maps are read by one call each**, because slangc writes this function out for
// every reader (R572). A read at level 0 is the same call with the row's mipped flag taken off:
// that flag is all the material's reads choose by, so each takes the level-0 form, a stochastic
// material its three tiles at level 0, and none reads a normal map's variance.
void decal_blend(DecalBox box, uint64_t materials, float3 p, float3 facing,
                 DecalFootprint footprint, bool level0, bool normals, inout DecalSurface s) {
  const float3 d = p - float3(box.rows[0].w, box.rows[1].w, box.rows[2].w);
  const float3 q =
      float3(dot(box.rows[0].xyz, d), dot(box.rows[1].xyz, d), dot(box.rows[2].xyz, d));
  if (any(abs(q) > float3(0.5))) return;
  const float fade = decal_facing_fade(box, dot(facing, normalize(box.rows[1].xyz)));
  if (fade <= 0.0) return;
  ResolveMaterial material = ((ResolveMaterial*)materials)[box.material];
  if (level0) material.flags &= ~k_material_mipped;
  const float2 uv = material_uv(material, q.xz + 0.5);
  // A step along the surface is a step in the box: the axes over the sizes are the UV's gradient.
  const float3 u_axis = box.rows[0].xyz;
  const float3 v_axis = box.rows[2].xyz;
  const float2 duv_dx =
      material_duv(material, float2(dot(u_axis, footprint.dx) + footprint.width * length(u_axis),
                                    dot(v_axis, footprint.dx)));
  const float2 duv_dy =
      material_duv(material, float2(dot(u_axis, footprint.dy),
                                    dot(v_axis, footprint.dy) + footprint.width * length(v_axis)));
  const float coverage =
      saturate(decal_alpha(material, uv, duv_dx, duv_dy) * box.opacity * fade);
  if (coverage <= 0.0) return;
  const MaterialSample sampled = sample_material_grad(material, uv, duv_dx, duv_dy);
  s.albedo = lerp(s.albedo, sampled.albedo, coverage);
  s.roughness = lerp(s.roughness, sampled.roughness, coverage);
  s.metallic = lerp(s.metallic, sampled.metallic, coverage);
  s.normal_filter = lerp(s.normal_filter, sampled.normal_filter ? 1.0 : 0.0, coverage);
  if (!normals || material.normal_texture == k_no_texture) return;
  const float3 along = normalize(u_axis);
  float3 tangent = along - facing * dot(facing, along);
  const float length_sq = dot(tangent, tangent);
  if (length_sq <= 1e-6) return;  // the surface stands across the image's width: no frame there
  tangent *= rsqrt(length_sq);
  const float3 bitangent = cross(facing, tangent);
  const float3 own =
      apply_normal_map_grad(material, uv, duv_dx, duv_dy, facing, tangent, bitangent);
  const float3 mixed = lerp(s.normal, own, coverage);
  const float mixed_sq = dot(mixed, mixed);
  if (mixed_sq > 1e-12) s.normal = mixed * rsqrt(mixed_sq);
}

// **Every decal over a point, in the scene's order**: a later box lies over an earlier one, on
// every frame and every reader, because the walk is by the box's index and not by when it was
// listed.
// `lights` is the frame's light array, which the block lies behind, and `materials` the scene's
// table. The grid is the light grid's (material.slang, `LightGrid`): the point's cell holds a bit a
// box whose bounding sphere may reach it, and a point outside it is in none. A block with no grid
// is walked by the same loop, every box's bit set, so that `decal_blend` is written out once here.
void decals_blend(uint64_t lights, uint64_t materials, float3 p, float3 facing,
                  DecalFootprint footprint, bool level0, bool normals, inout DecalSurface s) {
  if (k_scene_decals == 0u || lights == 0) return;
  const uint64_t block = lights + uint64_t(k_scene_decals);
  const DecalHeader header = *(DecalHeader*)block;
  DecalBox* boxes = (DecalBox*)(block + k_decal_header_bytes);
  const bool gridded = header.grid != 0u;
  uint words = (header.count + 31u) / 32u;
  uint64_t cell = 0;
  if (gridded) {
    const uint64_t grid_address = block + uint64_t(header.grid);
    const LightGrid grid = *(LightGrid*)grid_address;
    const float3 c = (p - grid.origin_inv_cell.xyz) * grid.origin_inv_cell.w;
    const uint3 dims = grid.dims_words.xyz;
    if (!(all(c >= float3(0.0)) && all(c < float3(dims)))) return;
    const uint3 at = min(uint3(c), dims - uint3(1));
    words = grid.dims_words.w;
    cell = grid_address + k_light_grid_header_bytes +
           uint64_t(((at.z * dims.y + at.y) * dims.x + at.x) * words) * 4;
  }
  for (uint w = 0u; w < words; ++w) {
    uint bits;
    if (gridded) {
      bits = ((uint*)cell)[w];
    } else {
      const uint left = header.count - w * 32u;  // of the boxes, from this word's first on
      bits = left >= 32u ? 0xffffffffu : (1u << left) - 1u;
    }
    while (bits != 0u) {
      const uint i = w * 32u + firstbitlow(bits);
      bits &= bits - 1u;
      decal_blend(boxes[i], materials, p, facing, footprint, level0, normals, s);
    }
  }
}

// The surface a decal blends into, from what a reader sampled.
DecalSurface decal_surface(float3 albedo, float roughness, float metallic, float3 normal,
                           bool normal_filter) {
  DecalSurface s;
  s.albedo = albedo;
  s.roughness = roughness;
  s.metallic = metallic;
  s.normal = normal;
  s.normal_filter = normal_filter ? 1.0 : 0.0;
  return s;
}

// A blended normal that ended behind its triangle, turned to the triangle's side as a surface's own
// normal is before the decals (the resolve and the reference path tracer, after `decals_blend`).
float3 decal_lit_side(float3 normal, float3 geometric) {
  return dot(normal, geometric) < 0.0 ? -normal : normal;
}

// A traced hit's: colour, roughness and metalness, at a footprint `width` metres across (0: level
// 0), and no normal, since a hit reads none of its own material's either.
void decals_at_hit(uint64_t lights, uint64_t materials, float3 p, float3 facing, float width,
                   inout float3 albedo, inout float roughness, inout float metallic) {
  if (k_scene_decals == 0u) return;
  DecalSurface s = decal_surface(albedo, roughness, metallic, facing, false);
  decals_blend(lights, materials, p, facing, decal_footprint_width(width), width <= 0.0, false, s);
  albedo = s.albedo;
  roughness = s.roughness;
  metallic = s.metallic;
}

#endif  // ENGINE_DECAL_SLANG

// **A lamp's shadow map, read** (roadmap R461; gfx/lamp_shadow_map.h; docs/subsystems/gfx.md, "A
// lamp's shadow map"): the arm of `map_visibility` that answers a spot light of the array from its
// own tile of the sun's depth atlas. Included by visibility_resolve.slang behind
// `cascade_visibility`, whose filter (`shadow_block`), sampler, slope clamp and normal offset it
// uses, and only without RESOLVE_RAY_SHADOWS: a module that traces shadows its lamps by rays.
//
// No entry points. A pipeline made without the constant below folds every line of this out.

// gfx::k_spec_scene_lamp_maps, whose id is dealt when the row is built.
[vk::constant_id(R461_SPEC_CONSTANT_OWED)] const bool k_scene_lamp_maps = false;

// Mirrors gfx::LampShadowMap (80 bytes).
struct LampShadowMap {
  float4 position;  // xyz the lamp in the frame's space, w b of depth = a + b / d
  float4 right;     // xyz the tile's columns, w 1 / tan(half the tile's angle)
  float4 up;        // xyz against the tile's rows, w a texel's width at a depth of one unit
  float4 forward;   // xyz the spot's axis, w a
  uint owner;       // the light's index plus one
  uint x;           // the tile's first texel in the atlas
  uint y;
  uint pad;
};

// Mirrors gfx::LampMapParams (336 bytes), right behind the ShadowMapParams.
struct LampMapParams {
  LampShadowMap maps[4];  // gfx::k_max_lamp_maps
  uint count;
  uint side;          // texels a side of a lamp's tile
  float bias_texels;  // the constant bias, in the map's texels at the receiver
  float pad;
};

// sizeof(gfx::ShadowMapParams).
static const uint k_shadow_map_params_bytes = 400u;

// How much of the lamp reaches `position` through its map: `cascade_visibility`'s filter and its
// two biases, for a perspective from the lamp (gfx::lamp_map_lookup, operation for operation).
//
// **The bias is the geometry's.** A texel is `up.w` wide at a depth of one unit, so `up.w * d` on
// the receiver: half of one is the constant bias (the cascades', in this map's own texels), and
// three eighths of one at grazing is how far the point leaves its surface. The rest is the
// receiver's plane, whose depth in a perspective map is linear over the tile.
float lamp_tile_visibility(ShadowMapParams* maps, LampMapParams* lamps, LampShadowMap map,
                           float3 position, float3 geometric) {
  const float3 from_lamp = position - map.position.xyz;
  const float along = dot(from_lamp, map.forward.xyz);
  if (along <= 0.0) return 1.0;  // behind the lamp, where its cone lights nothing
  const float n_l = -dot(geometric, from_lamp) / max(length(from_lamp), 1.0e-6);
  if (n_l <= 0.0 && maps->normal_offset <= 0.0) return 0.0;
  const float lift = maps->normal_offset * saturate(1.0 - n_l) * map.up.w * along;
  const float3 to = from_lamp + geometric * lift;
  const float d = dot(to, map.forward.xyz);
  if (d <= 0.0) return 1.0;
  const float inv_d = 1.0 / d;
  const float res = float(lamps->side);
  const float2 clip = float2(dot(to, map.right.xyz), dot(to, map.up.xyz)) * (inv_d * map.right.w);
  const float depth = map.forward.w + map.position.w * inv_d;
  // Nearer than the near plane is inside the lamp's own globe; past the reach there is no light.
  if (depth < 0.0 || depth > 1.0) return 1.0;
  const float2 t = float2((clip.x * 0.5 + 0.5) * res, (0.5 - clip.y * 0.5) * res) - 0.5;
  const float2 base = floor(t);
  // The tile is wider than the cone by the filter's reach, so only an unlit point is outside it.
  if (base.x < 1.0 || base.y < 1.0 || base.x > res - 3.0 || base.y > res - 3.0) return 1.0;
  const float2 f = t - base;
  const float facing = max(-dot(geometric, to) * inv_d, 1.0e-4);
  const float slope_r =
      clamp(dot(geometric, map.right.xyz) / facing, -maps->max_slope, maps->max_slope);
  const float slope_u =
      clamp(dot(geometric, map.up.xyz) / facing, -maps->max_slope, maps->max_slope);
  const float scale = map.position.w * inv_d * map.up.w;
  const float dzdi = -slope_r * scale;
  const float dzdj = slope_u * scale;
  const float z = depth + lamps->bias_texels * scale + dzdi * (base.x - 1.0 - t.x) +
                  dzdj * (base.y - 1.0 - t.y);
  const float2 atlas =
      float2(float(maps->resolution) * float(maps->tiles), float(maps->resolution));
  const float2 at = float2(float(map.x), float(map.y)) + base;
  // One atlas and one sampler for every pixel of the pass: uniform indices, as the cascades'.
  const uint tex = maps->texture;
  const uint smp = maps->sampler;
  const float4 g00 = g_textures[tex].Gather(g_samplers[smp], at / atlas);
  const float4 g10 = g_textures[tex].Gather(g_samplers[smp], (at + float2(2.0, 0.0)) / atlas);
  const float4 g01 = g_textures[tex].Gather(g_samplers[smp], (at + float2(0.0, 2.0)) / atlas);
  const float4 g11 = g_textures[tex].Gather(g_samplers[smp], (at + float2(2.0, 2.0)) / atlas);
  float lit = shadow_block(g00, z, dzdi, dzdj, 1.0 - f.x, 1.0, 1.0 - f.y, 1.0);
  lit += shadow_block(g10, z + 2.0 * dzdi, dzdi, dzdj, 1.0, f.x, 1.0 - f.y, 1.0);
  lit += shadow_block(g01, z + 2.0 * dzdj, dzdi, dzdj, 1.0 - f.x, 1.0, 1.0, f.y);
  lit += shadow_block(g11, z + 2.0 * (dzdi + dzdj), dzdi, dzdj, 1.0, f.x, 1.0, f.y);
  return lit * (1.0 / 9.0);
}

// The visibility of the array's light `owner` - 1 from the lamps' maps behind the block at
// `shadow_maps`: 1, lit as without them, for a light with no map this frame.
float lamp_map_visibility(uint64_t shadow_maps, uint owner, float3 position, float3 geometric) {
  ShadowMapParams* maps = (ShadowMapParams*)shadow_maps;
  if (maps->light_right.w == 0.0) return 1.0;  // no block behind the maps'
  LampMapParams* lamps = (LampMapParams*)(shadow_maps + uint64_t(k_shadow_map_params_bytes));
  const uint count = min(lamps->count, 4u);
  for (uint m = 0; m < count; ++m) {
    if (lamps->maps[m].owner != owner) continue;
    return lamp_tile_visibility(maps, lamps, lamps->maps[m], position, geometric);
  }
  return 1.0;
}

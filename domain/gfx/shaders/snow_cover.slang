#ifndef ENGINE_SNOW_COVER_SLANG
#define ENGINE_SNOW_COVER_SLANG
// Snow on things (roadmap W410; docs/subsystems/renderer.md, "Snow on things"; the figures and their
// sources are docs/experiments/snow-on-things.md): the ground's own snow, laid on the scene's meshes
// face by face. Included by material.slang after terrain_material.slang, so only a module that knows
// a layered ground has it: the snow is a layer of that ground's palette.
//
// **How much** is the mask level's rule at the face instead of at the ground (tileset's `evaluate`,
// masks.cpp): whole above the snowline of the way the face looks, gone where it is steeper than snow
// lies at; then the material's own hold; then two factors a later row measures. **What it looks
// like** is the ground's `snow` layer through the ground's own functions, blended by the ground's
// height blend, so a thing and the ground beside it whiten by the same numbers.
//
// Every reader that shades a surface's colour calls `snow_on_surface`, and nothing else decides
// where snow is. Everything here is behind `k_scene_snow` (material.slang).

// gfx::SnowCover (snow_cover.h), at `snow_cover_row` of the material table where the scene lays snow
// on things.
struct SnowCover {
  uint layer;       // the snow layer's row of the table
  uint record;      // the terrain record's row
  int line_cell;    // the snowline's cell on the world's 64 m grid, and its metres in that cell
  float line_local;
  float blend_m;
  float aspect_m;
  float2 pole;      // the pole's direction over (x, z), of length one
  float sluff_lo;   // rise over run: whole to here, gone from `sluff_hi`
  float sluff_hi;
  uint hold_count;  // rows `holds` covers from row 0; a row past them holds as the ground does
  uint pad0;        // where a material keeps its flags: zero
  uint64_t holds;   // gfx::SnowHold[], or zero where no mesh states anything
  uint pad[18];
};
// gfx::SnowHold: a material's own hold (engine.scene.MeshMaterialSnow).
struct SnowHold {
  float hold;
  float sluff_lo;
  float sluff_hi;
  float pad;
};

// ---- the two seams ------------------------------------------------------------------------------
// Each a share of the cover the surface keeps, 1 until its row lands, and the only place that row
// touches. `point` is frame-local (the eye at the origin), `n` the way the surface looks.
//
// What stands overhead: the share of the sky's fall that reaches the point (W407's map).
float snow_shelter(float3 point, float3 n) { return 1.0; }
// How open the point is to the sky round it: a crevice takes less than a ledge (G335's openness).
float snow_openness(float3 point, float3 n) { return 1.0; }

// ---- how much ------------------------------------------------------------------------------------

// masks.cpp's `smoothstep`, whose hard step is at `hi`.
float snow_step(float lo, float hi, float v) {
  if (hi <= lo) return v >= hi ? 1.0 : 0.0;
  const float t = saturate((v - lo) / (hi - lo));
  return t * t * (3.0 - 2.0 * t);
}

// The ground's rule at a face looking along `n`: a heightfield's gradient is -n.xz / n.y, so its
// downhill direction is n.xz / n.y. A face at the vertical or turned under holds none.
// The height above the snowline is found from the eye's cell, never from a world height (ADR-0053).
float snow_rule(SnowCover cover, FrameEye eye, float3 point, float3 n, float sluff_lo,
                float sluff_hi) {
  if (n.y <= 1e-4) return 0.0;
  const float2 downhill = n.xz / n.y;
  const float g = length(downhill);
  const float facing = clamp(dot(downhill, cover.pole) / max(g, 0.1), -1.0, 1.0);
  const float line = -cover.aspect_m * facing;
  const float above = float(eye.cell.y - cover.line_cell) * 64.0 +
                      (eye.local.y + eye.residual.y - cover.line_local) + point.y;
  return snow_step(line - 0.5 * cover.blend_m, line + 0.5 * cover.blend_m, above) *
         (1.0 - snow_step(sluff_lo, sluff_hi, g));
}

// The cover's weight: the rule, the material's hold, the seams.
float snow_weight(SnowCover cover, SnowHold own, FrameEye eye, float3 point, float3 n) {
  const float w = snow_rule(cover, eye, point, n, own.sluff_lo, own.sluff_hi) * own.hold;
  if (w <= 0.0) return 0.0;
  return w * snow_shelter(point, n) * snow_openness(point, n);
}

// The share of the pixel that weight draws, by the ground's height blend (terrain_material.slang)
// over a surface at the height a layer without a map stands at, 0.5. `raised`: the snow layer has a
// height of its own, a map's or its response's thickness, without which the ground blends linearly.
float snow_share(float w, float height, float height_blend, bool raised) {
  if (w <= 0.0) return 0.0;
  if (w >= 1.0) return 1.0;
  if (!raised || height_blend <= 0.0) return w;
  const float over = height + w;
  const float under = 0.5 + (1.0 - w);
  const float top = max(over, under) - height_blend;
  const float snow = max(over - top, 0.0);
  return snow / (snow + max(under - top, 0.0));
}

// ---- what it looks like --------------------------------------------------------------------------

// What a reader has in hand of the surface, changed in place.
struct SnowSurface {
  float3 albedo;
  float roughness;
  float metallic;
  float3 emissive;
  float3 normal;  // the shading normal
};

// The snow's own share of the layer sample, blended over the surface at share `s` as the ground
// blends two layers: colour and roughness by their shares, the lobe's weight by the same through
// `terrain_lobe_metallic`. A metal under it keeps its reflectance for the share still bare.
void snow_lay(inout SnowSurface surface, float s, float3 colour, float roughness, float lobe) {
  const float3 mixed = lerp(surface.albedo, colour, s);
  const float metal = surface.metallic * (1.0 - s);
  const float m =
      terrain_lobe_metallic(dot(mixed, float3(1.0 / 3.0)), lerp(1.0, lobe, s));
  surface.albedo = mixed / (1.0 - m);
  surface.metallic = 1.0 - (1.0 - m) * (1.0 - metal);
  surface.roughness = roughness;
  surface.emissive *= 1.0 - s;
}

// How the reader reads the layer: at a pixel's footprint, at level 0 with the maps' detail (the
// path tracer, whose jittered samples are the filter), or by the layer's means, as a traced hit
// reads the ground (`terrain_hit_material`). `snow_on_surface` is compiled a reader (`kRead`), so a
// hit's copy, which slangc writes out at every traced hit, holds none of a pixel's sample (R572).
static const uint k_snow_read_pixel = 0u;
static const uint k_snow_read_reference = 1u;
static const uint k_snow_read_hit = 2u;

// gfx::snow_cover_row, by the pipeline's own word: the wet surfaces' record (W408), where the scene
// has one, is the table's first entry, and the snow's is then its second.
uint snow_cover_row() { return k_scene_wet ? 1u : 0u; }

// The row of the table a cluster's material is, which is how a material's own hold is found.
uint snow_material_row(SceneGeometry geo, InstanceDesc instance, uint cluster_index) {
  return ((uint*)geo.cluster_materials)[cluster_index] + instance.material_base;
}

// **The one function**: snow on the surface of row `row` at `point`, over everything the material,
// its detail and its wetness made. Returns the share drawn, 0 with nothing touched. `normal` is the
// interpolated vertex normal, not the mapped one: a normal map's grain would dot a face with bare
// specks at the slope snow leaves it at, and the ground's masks read no normal map either.
// `dp_dx`, `dp_dy`: the pixel's footprint on the surface, or for a hit the ray's width in `dp_dx`.
// `geometric_alpha2`: R97's widening of this pixel (0 where the reader widens nothing). `dry`: the
// share of the surface no water of the scene wets, 1 where the reader does not know: snow does not
// lie where a body's edge runs over a stone.
float snow_on_surface<let kRead : uint>(SceneGeometry geo, uint row, uint flags, float dry,
                                        float3 point, float3 normal, float3 geometric,
                                        float3 dp_dx, float3 dp_dy, float distance_m,
                                        bool variance_enabled, float geometric_alpha2,
                                        inout SnowSurface surface) {
  // Water takes none, and a layered ground has its own (its masks laid it).
  if ((flags & (k_material_water | k_material_terrain_layers)) != 0u) return 0.0;
  const SnowCover cover = ((SnowCover*)geo.materials)[snow_cover_row()];
  SnowHold own;
  own.hold = 1.0;
  own.sluff_lo = cover.sluff_lo;
  own.sluff_hi = cover.sluff_hi;
  own.pad = 0.0;
  if (cover.holds != 0 && row < cover.hold_count) own = ((SnowHold*)cover.holds)[row];
  const float3 n = dot(normal, geometric) < 0.0 ? -normal : normal;
  const float w = dry * snow_weight(cover, own, geo.eye, point, n);
  if (w <= 0.0) return 0.0;

  const TerrainRecord rec = ((TerrainRecord*)geo.materials)[cover.record];
  ResolveMaterial layer = ((ResolveMaterial*)geo.materials)[cover.layer];
  if (!variance_enabled) layer.flags &= ~k_material_normal_variance;
  const bool snow = (layer.flags & k_material_terrain_snow) != 0u;
  const bool raised = snow || (layer.flags & k_material_terrain_height) != 0u;
  const float lobe = snow ? terrain_snow_lobe(layer) : 1.0;
  const float2 map_uv = terrain_hit_map_uv(geo, rec, point);
  const float footprint_mm = 1000.0 * max(length(dp_dx), length(dp_dy));

  TerrainLayerSample s;
  s.colour = float3(0.0);
  s.roughness = 1.0;
  s.bump = float3(0.0);
  s.height = 0.5;
  bool variance = false;
  if (kRead == k_snow_read_hit) {
    s.colour = terrain_hit_layer(layer, map_uv, footprint_mm * rec.map_per_mm, rec.wetness,
                                 s.roughness, s.height);
  } else {
    // `sample_terrain_material`'s calls for one layer, in its order.
    const bool filtered = kRead == k_snow_read_pixel;
    variance = (layer.flags & k_material_normal_variance) != 0u;
    float3 axes = terrain_projection_normal(n, geometric);
    axes *= axes;
    axes /= max(axes.x + axes.y + axes.z, 1e-12);
    const float fade = 1.0 - smoothstep(rec.detail_near_m, rec.detail_far_m, distance_m);
    const float map_per_m = 1000.0 * rec.map_per_mm;
    s = terrain_layer_sample(geo, layer, map_uv, dp_dx.xz * map_per_m, dp_dy.xz * map_per_m, point,
                             n, axes, dp_dx, dp_dy, variance ? 1.0 : fade, filtered);
    s = terrain_filter_sample(s, layer, fade);
    s = terrain_formation_band(rec, layer, s, geo.eye, point, dp_dx, dp_dy);
    if (snow)
      s = terrain_respond(geo.eye, layer, s, point, n, footprint_mm, filtered, rec.wetness);
  }
  const float share = snow_share(w, s.height, rec.height_blend, raised);
  if (share <= 0.0) return 0.0;

  // The scene's wetness darkens the snow as it darkens the ground's (Lagarde), by the layer's own
  // porosity; the masks' wetness, which a thing has no place in, is not followed.
  const float darkening = lerp(1.0, 0.2, terrain_layer_porosity(layer));
  const float3 colour = s.colour * lerp(1.0, darkening, rec.wetness);
  float roughness = lerp(surface.roughness, s.roughness, share);
  if (variance) {
    const float a = brdf_alpha(surface.roughness);
    const float b = brdf_alpha(s.roughness);
    roughness = terrain_filter_combination(lerp(a * a, b * b, share), share * dot(s.bump, s.bump),
                                           share * s.bump);
  }
  roughness *= lerp(1.0, lerp(1.0, darkening, 0.5 * rec.wetness), share);
  if (variance) roughness = brdf_filter_roughness(roughness, 0.0, share * geometric_alpha2);
  snow_lay(surface, share, colour, roughness, lobe);
  if (kRead != k_snow_read_hit) {
    surface.normal = normalize(lerp(surface.normal, n, share) + share * s.bump);
    if (dot(surface.normal, geometric) < 0.0) surface.normal = -surface.normal;
  }
  return share;
}

// What the material's record still says of the surface once `share` of it is snow, for what a reader
// takes from the row after its colour: the dielectric's own reflectance (R234), stored as its
// difference from the stand-in's, so a share of it is the blend of the two; the share a pane lets
// through (R235, `uv_offset.w` under bit 20 of the surface class, whose name only the modules that
// trace a pane include); a leaf's transmission (R164, fifteenths). Call it once the row's maps are
// read, before the BSDF's surface is made.
void snow_fade_material(inout ResolveMaterial material, float share) {
  if (share <= 0.0) return;
  const float bare = 1.0 - share;
  material.specular *= bare;
  if ((material.flags & 0xFF000000u) == 0u) {
    if ((material.flags & (1u << 20)) != 0u) material.uv_offset.w *= bare;
    return;
  }
  const uint fifteenths = (material.flags >> k_material_foliage_shift) & 15u;
  material.flags = (material.flags & ~(15u << k_material_foliage_shift)) |
                   (uint(round(float(fifteenths) * bare)) << k_material_foliage_shift);
}

#endif  // ENGINE_SNOW_COVER_SLANG

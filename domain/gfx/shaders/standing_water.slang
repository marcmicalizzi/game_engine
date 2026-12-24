// **Water standing in the ground's small hollows** (roadmap W409; docs/subsystems/terrain.md,
// "Standing water"; the grounding, docs/experiments/puddles-grounding.md). No bindings and no entry
// points. Included by terrain_material.slang, so only the modules that draw layered ground hold it,
// and in them everything sits behind `k_scene_standing_water`, a specialization constant a pipeline
// is given only where its scene states standing water (`gfx::k_spec_scene_standing_water`): any
// other scene's pipelines fold every call to nothing.
//
// **Where it stands is data, found on the CPU at load** from the terrain's own heights
// (renderer's standing_water.h): a signed depth of water at the points of a world lattice, never
// from the triangle that is drawn. So a puddle's edge is a function of the place alone, the same
// from every eye, at every distance, in every cut of the ground and in every reader of it.
//
// **The film is the wet ground's film** (wet_ground.slang): the same darkening, roughness and
// Fresnel, with two things of its own, because this water is deep enough to be level. Its normal is
// up, whatever the ground's does under it, and its reflectance is water's in every lobe. The
// readers call `standing_water_at` for the place and `standing_water_lay` for the surface, all four
// of them (the resolve, a traced hit, the bounce, the path tracer), so the pictures agree.
#ifndef ENGINE_STANDING_WATER_SLANG
#define ENGINE_STANDING_WATER_SLANG

// gfx::k_spec_scene_standing_water. The number is the join's: until it is given one this line does
// not compile, by that name.
[vk::constant_id(W409_STANDING_WATER_CONSTANT_OWED)] const bool k_scene_standing_water = false;

// gfx::StandingWaterParams (standing_water.h), 32 bytes at the head of the buffer the terrain's
// record names; then a page a tile, then the stored tiles.
struct StandingWaterParams {
  int tile_x0;
  int tile_z0;
  uint tiles_x;
  uint tiles_z;
  uint spacing_mm;
  uint cells;       // a tile's side in cells; it holds (cells + 1)^2 points
  uint tile_words;  // two points a word
  uint pad;
};

static const uint k_standing_water_no_tile = 0xFFFFFFFFu;  // gfx::k_standing_water_no_tile
static const float k_standing_water_unit_m = 1e-4;         // gfx::k_standing_water_unit_m
// The film's weight by its depth, the live water's rule (water.slang, `water_live_film`), whose
// numbers these are: none to a tenth of a millimetre, whole at two.
static const float k_standing_water_from_m = 1e-4;
static const float k_standing_water_whole_m = 2e-3;

struct StandingWater {
  float cover;    // the film's weight, [0, 1]
  float depth_m;  // of water over the ground here; 0 where none
  float damp;     // the saturation of ground at the water's edge: the seam below, none on this base
};

// **The seam for the damp ground round a puddle** (the wetness of every surface is another row's,
// W408): the saturation of ground `above_m` over the level of the water beside it, negative under
// it. None.
float standing_water_damp(float above_m) { return 0.0; }

// **The seam for the rain's rings** (W407): the slope of the water's surface, d(height) over
// d(x, z), at the point. A still surface.
float2 standing_water_rings(SceneGeometry geo, float3 point, StandingWater pool) {
  return float2(0.0);
}

// Point `i` of a stored tile: a signed 16-bit count of tenths of a millimetre.
float standing_water_point(uint* tile, uint i) {
  const uint word = tile[i >> 1];
  const uint bits = (i & 1u) != 0u ? word >> 16 : word & 0xFFFFu;
  return float(int(bits ^ 0x8000u) - 32768) * k_standing_water_unit_m;
}

// The water at a frame-local point of a ground whose root material is `root`: the four lattice
// points round it, bilinear in the signed depth, so the edge is where the level meets the ground
// between them and not at a lattice point (gfx::standing_water_depth_m, the CPU's own answer).
StandingWater standing_water_at(SceneGeometry geo, ResolveMaterial root, float3 point) {
  StandingWater pool = (StandingWater)0;
  if (!k_scene_standing_water) return pool;
  const uint2 address = ((TerrainRecord*)geo.materials)[terrain_record_index(root)].standing_water;
  if ((address.x | address.y) == 0u) return pool;  // stated, and nothing stands
  const uint64_t base = uint64_t(address.x) | (uint64_t(address.y) << 32);
  const StandingWaterParams p = *(StandingWaterParams*)base;
  int64_t tx, tz;
  uint px, pz;
  float fx, fz;
  terrain_mask_axis(geo.eye.cell.x, (geo.eye.local.x + geo.eye.residual.x + point.x) * 1000.0,
                    int64_t(p.spacing_mm), int64_t(p.cells), tx, px, fx);
  terrain_mask_axis(geo.eye.cell.z, (geo.eye.local.z + geo.eye.residual.z + point.z) * 1000.0,
                    int64_t(p.spacing_mm), int64_t(p.cells), tz, pz, fz);
  const int64_t rx = tx - int64_t(p.tile_x0);
  const int64_t rz = tz - int64_t(p.tile_z0);
  if (rx < 0 || rz < 0 || rx >= int64_t(p.tiles_x) || rz >= int64_t(p.tiles_z)) return pool;
  uint* pages = (uint*)(base + 32u);
  const uint slot = pages[uint(rz) * p.tiles_x + uint(rx)];
  if (slot == k_standing_water_no_tile) return pool;
  uint* tile = pages + p.tiles_x * p.tiles_z + slot * p.tile_words;
  const uint side = p.cells + 1u;
  const uint i = pz * side + px;
  const float d0 = lerp(standing_water_point(tile, i), standing_water_point(tile, i + 1u), fx);
  const float d1 =
      lerp(standing_water_point(tile, i + side), standing_water_point(tile, i + side + 1u), fx);
  const float depth = lerp(d0, d1, fz);
  pool.cover = saturate((depth - k_standing_water_from_m) /
                        (k_standing_water_whole_m - k_standing_water_from_m));
  pool.depth_m = max(depth, 0.0);
  pool.damp = standing_water_damp(-depth);
  return pool;
}

// The saturation and the film a pool gives the ground's own material, beside what a shore gave it
// (`sample_terrain_material` and `terrain_hit_material` take the pair; `terrain_wet`). A negative
// film is the switch that turns every film off, and stays. The damp stops where a saturation alone
// starts a film (`k_wet_film_from`), so what stands here is `cover` and nothing beside it: the
// film's weight on dry ground, `wet_ground_film` of the pair, is `cover` at every depth.
void standing_water_wet(StandingWater pool, inout float s, inout float film) {
  if (!(pool.cover > 0.0 || pool.damp > 0.0)) return;
  s = max(s, max(pool.cover, min(saturate(pool.damp), k_wet_film_from)));
  if (film >= 0.0) film = max(film, pool.cover);
}

// **The film laid over a surface**: level in the share it covers, no rougher than a film's share
// allows (the ground's grain, drawn after its material, is under the water), and no metal.
void standing_water_lay(StandingWater pool, float2 slope, inout float3 normal,
                        inout float roughness, inout float metallic) {
  if (!(pool.cover > 0.0)) return;
  const float3 level = normalize(float3(-slope.x, 1.0, -slope.y));
  normal = normalize(lerp(normal, level, pool.cover));
  roughness = min(roughness, lerp(1.0, k_wet_film_roughness, pool.cover));
  metallic *= 1.0 - pool.cover;
}

// The declared reflectance under a film (`BrdfSurface::specular`: F0 less 0.04, and 1 - F90): water's
// in the film's share, so the sun's lobe, the lamps', the ambient's share and the mirror's are one
// number, the wet ground's `k_wet_film_f0`.
float4 standing_water_specular(StandingWater pool, float4 specular) {
  if (!(pool.cover > 0.0)) return specular;
  return lerp(specular, float4(float3(k_wet_film_f0 - 0.04), 0.0), pool.cover);
}

#endif  // ENGINE_STANDING_WATER_SLANG

// The puddles' lookup and the film laid over a surface (standing_water.slang) at points the test
// names by their frame, an eye's cell and a frame-local point (gfx standing_water_probe_tests; W409).
#define MATERIAL_TERRAIN 1
#include "material.slang"

struct PuddleProbePoint {
  int3 cell;
  float roughness;
  float3 local;
  float metallic;
  float4 normal;  // xyz, a unit vector
  float4 specular;
};

struct PuddleProbeParams {
  // Four float4 a point: the pool; the laid normal and roughness; the specular; and what dry ground
  // is wetted by, its saturation, its film, the film's weight, and the film where films are off.
  uint64_t output;
  uint64_t record;  // one TerrainRecord
  uint64_t points;  // PuddleProbePoint[]
  uint count;
  uint pad;
};
[[vk::push_constant]] ConstantBuffer<PuddleProbeParams> g_puddle_probe;

[shader("compute")]
[numthreads(64, 1, 1)]
void puddle_probe_main(uint3 id : SV_DispatchThreadID) {
  if (id.x >= g_puddle_probe.count) return;
  const PuddleProbePoint p = ((PuddleProbePoint*)g_puddle_probe.points)[id.x];
  // The record alone is the material table, at entry 0, which a zero root names.
  SceneGeometry geo = (SceneGeometry)0;
  geo.materials = g_puddle_probe.record;
  geo.eye.cell = p.cell;
  const ResolveMaterial root = (ResolveMaterial)0;
  const StandingWater pool = standing_water_at(geo, root, p.local);
  float3 normal = p.normal.xyz;
  float roughness = p.roughness;
  float metallic = p.metallic;
  standing_water_lay(pool, standing_water_rings(geo, p.local, pool), normal, roughness, metallic);
  float s = 0.0;
  float film = 0.0;
  standing_water_wet(pool, s, film);
  float s_off = 0.0;
  float film_off = -1.0;
  standing_water_wet(pool, s_off, film_off);
  float4* output = (float4*)g_puddle_probe.output;
  output[4 * id.x] = float4(pool.cover, pool.depth_m, pool.damp, metallic);
  output[4 * id.x + 1] = float4(normal, roughness);
  output[4 * id.x + 2] = standing_water_specular(pool, p.specular);
  output[4 * id.x + 3] = float4(s, film, wet_ground_film(s, film), film_off);
}

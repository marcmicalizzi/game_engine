// **The wet ground's reach table, read** (roadmap R330; docs/subsystems/water.md, "The wet ground's
// reach table"; gfx/wet_reach.h, which builds it and says why a clear answer is exact). One read of
// one cell before the wet ground's walk: the heights between which some shore record can wet the
// ground there. No entry point: visibility_resolve.slang includes it beside
// `water_ground_wetness_of` (water_ground.slang), in the water modules alone, and the reference path
// tracer's wet module beside the same (path_trace_wet.slang, R344), where the constant is never set.

#ifndef WET_REACH_SLANG
#define WET_REACH_SLANG 1

// The parameter block's type (water_ground.slang says what it holds): the resolve's unless said.
#ifndef WATER_GROUND_PARAMS
#define WATER_GROUND_PARAMS ResolveParams
#endif

// gfx::k_spec_water_wet_reach, set where the scene holds the table (`renderer.water.wet_reach` on at
// its load). False, its default, the driver folds the read and its branch away.
[vk::constant_id(330)] const bool k_water_wet_reach = false;

// Mirrors gfx::WetReach (48 bytes): right after the last shore record, its cells right after it.
struct WetReach {
  float2 origin;
  float inv_cell;
  uint reference;
  uint width;  // 0: no table
  uint height;
  float base_m;
  float step_m;
  uint cells_held;  // the CPU's count, unread here
  uint pad0;
  uint pad1;
  uint pad2;
};
static const uint64_t k_wet_reach_bytes = 48;     // sizeof(gfx::WetReach)
static const uint64_t k_water_shore_bytes = 112;  // sizeof(gfx::WaterShore)

// False where the walk finds nothing at `position` (the frame's space): in no record's box, or
// lower or higher than any record of its cell can wet. gfx::wet_reach_holds, step for step. Asked
// only under the constant and with a shore record (`water_shore_count` above 0), whose buffer then
// has the header.
bool water_wet_reach_holds(WATER_GROUND_PARAMS* params, float3 position) {
  const uint64_t at =
      params->water_shores + uint64_t(params->water_shore_count) * k_water_shore_bytes;
  const WetReach reach = ((WetReach*)at)[0];
  if (reach.width == 0u) return true;
  InstanceDesc* instances = (InstanceDesc*)params->instances;
  const float3 local = position - instance_from_eye(instances[reach.reference], params->eye);
  const float2 c = floor((local.xz - reach.origin) * reach.inv_cell);
  if (!(c.x >= 0.0 && c.y >= 0.0 && c.x < float(reach.width) && c.y < float(reach.height)))
    return false;
  const uint word = ((uint*)(at + k_wet_reach_bytes))[uint(c.y) * reach.width + uint(c.x)];
  const float low = reach.base_m + float(word & 0xffffu) * reach.step_m;
  const float high = reach.base_m + float(word >> 16u) * reach.step_m;
  return local.y >= low && local.y <= high;
}

#endif

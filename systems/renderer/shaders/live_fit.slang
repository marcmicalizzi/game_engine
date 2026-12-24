// **A live grid body's levels fitted to its state** (systems/renderer/live_fit.h; roadmap W241;
// docs/experiments/live-grid-levels.md, "The pass, and its switch"). The rule is
// systems/water/live_levels.h, and this file runs it: the range of heights each cell's vertex can
// stand in this frame, a pyramid of their extremes, the span of each transition's cover, and the
// one error every reader of a transition is given. Recorded once a frame before the first cull,
// for every body `renderer.water.live_levels` left its levels.
//
//   live_fit_pyramid_main  a group of 16 x 16 texels of level `base_level`, and the four levels
//                          above it. At level 0 the texels are the state's cells, and are written.
//   live_fit_spans_main    a thread a transition: the larger of its error and its cover's span.
//   live_fit_write_main    a thread a transition: the largest of its own and those of the
//                          transitions under it, written to every cluster that reads it.
//
// **The floats are the CPU's.** Every operation is one addition or subtraction, with no product
// beside it to fuse, which Vulkan rounds correctly, or a lesser or greater of two; the covers, which
// need a division, were found on the CPU at the load. The `precise` keyword guarantees none of it:
// what holds the agreement is the device case "live fit: the card's table is the rule's"
// (systems/water/tests/live_fit_tests.cpp).
// And if a device rounded one differently, the cut would still be a cut: `live_fit_write_main`
// computes a transition's error once, in one thread, and stores that word in the parent error of
// the finer side and the own error of the coarser, so the two sides of a border cannot disagree,
// and it is never under an error below it because it is the largest of a set holding that one's.

// gfx::WaterLiveGrid (water_live_grid.h, 64 bytes): the third mirror, beside deform.slang's and
// water.slang's. The numbers the pool's water stage stands the body on.
struct LiveGrid {
  uint64_t state;  // nx * ny f32 depths
  uint64_t bed;    // nx * ny f32, above the datum
  uint nx;
  uint ny;
  float cell_m;
  float level_offset;
  float origin_x;
  float origin_z;
  float dry_depth_m;
  float park_m;
  uint4 reserved;
};

// geometry::ClusterLodDesc (cluster_lod.h, 48 bytes), as cluster_cull.slang mirrors it.
struct LodDesc {
  float4 own;
  float4 parent;
  float own_error;
  float parent_error;
  uint level;
  uint group;
};

// renderer::LiveFitTransition (live_fit.h, 32 bytes).
struct Transition {
  uint texel;
  uint step_x;
  uint step_z;
  float error;
  uint first;
  uint below;
  uint children;
  uint made;
};

static const uint k_levels_max = 16;    // k_live_fit_levels_max
static const uint k_levels_a_pass = 4;  // k_live_fit_levels_a_pass
static const uint k_side = 16;          // 1 << k_levels_a_pass

// renderer::LiveFitBody (live_fit.h, 104 bytes).
struct Body {
  uint64_t texels;       // float2[]
  uint64_t spans;        // float[]
  uint64_t transitions;  // Transition[]
  uint64_t refs;         // uint[]
  uint transition_count;
  uint level_count;
  uint first[k_levels_max];
};

// renderer::LiveFitPush (live_fit.h, 32 bytes).
struct LiveFitPush {
  uint64_t body;
  uint64_t grid;
  uint64_t lods;
  uint base_level;
  uint pad;
};
[[vk::push_constant]] ConstantBuffer<LiveFitPush> g_push;

// Level `level` of a pyramid over the grid's cells: each halves the one below, rounded up, which
// is the cells over 2^level rounded up.
uint2 level_size(LiveGrid* grid, uint level) {
  const uint add = (1u << level) - 1u;
  return uint2((grid->nx + add) >> level, (grid->ny + add) >> level);
}

// A cell's surface in mesh space and whether it is wet, as `live_cell_level` (deform.slang):
// `level_offset + bed + h`, in that order.
bool cell_level(LiveGrid* grid, uint x, uint z, out float level) {
  const uint i = z * grid->nx + x;
  const float h = ((float*)grid->state)[i];
  precise const float ground = grid->level_offset + ((float*)grid->bed)[i];
  precise const float surface = ground + h;
  level = surface;
  return h > grid->dry_depth_m;
}

// Where cell (x, z)'s vertex can stand (`water::live_vertex_range`): a wet cell's at its surface;
// a dry one's with no wet cell among the six the stage reads at its ground less the park; a dry
// one's beside water at its ground or under it, down to the lower of that and a wet neighbour's
// surface less the park.
float2 cell_range(LiveGrid* grid, uint x, uint z) {
  float self;
  if (cell_level(grid, x, z, self)) return float2(self, self);
  precise const float ground = grid->level_offset + ((float*)grid->bed)[z * grid->nx + x];
  precise const float parked = ground - grid->park_m;
  // -x, +x, -z, +z, then the mesh's diagonal: (+x, -z) and (-x, +z).
  const int step_x[6] = { -1, 1, 0, 0, 1, -1 };
  const int step_z[6] = { 0, 0, -1, 1, -1, 1 };
  float lo = parked;
  float hi = parked;
  for (uint k = 0; k < 6; ++k) {
    const int cx = int(x) + step_x[k];
    const int cz = int(z) + step_z[k];
    if (cx < 0 || cz < 0 || cx >= int(grid->nx) || cz >= int(grid->ny)) continue;
    float level;
    if (!cell_level(grid, uint(cx), uint(cz), level)) continue;
    precise const float under = level - grid->park_m;
    lo = min(lo, under);
    hi = ground;
  }
  return float2(lo, hi);
}

groupshared float2 g_texels[k_side * k_side];

float2 extremes(float2 a, float2 b) { return float2(min(a.x, b.x), max(a.y, b.y)); }

[shader("compute")]
[numthreads(16, 16, 1)]
void live_fit_pyramid_main(uint3 group : SV_GroupID, uint3 local : SV_GroupThreadID) {
  Body* body = (Body*)g_push.body;
  LiveGrid* grid = (LiveGrid*)g_push.grid;
  float2* texels = (float2*)body->texels;
  const uint base = g_push.base_level;
  const uint index = local.y * k_side + local.x;
  const uint2 at = group.xy * k_side + local.xy;
  const uint2 size = level_size(grid, base);
  // Outside the level: a range that changes no extreme, and is stored nowhere.
  float2 range = float2(3.402823466e+38, -3.402823466e+38);
  if (at.x < size.x && at.y < size.y) {
    const uint texel = body->first[base] + at.y * size.x + at.x;
    if (base == 0) {
      range = cell_range(grid, at.x, at.y);
      texels[texel] = range;
    } else {
      range = texels[texel];
    }
  }
  g_texels[index] = range;
  // Each step a thread in four of the last goes on, takes the extremes of its four and stores the
  // level they make. The three it reads were written the step before and are not written in this.
  for (uint step = 1; step <= k_levels_a_pass; ++step) {
    GroupMemoryBarrierWithGroupSync();
    const uint stride = 1u << step;
    if ((local.x & (stride - 1u)) == 0 && (local.y & (stride - 1u)) == 0) {
      const uint half_stride = stride >> 1;
      float2 merged = g_texels[index];
      merged = extremes(merged, g_texels[index + half_stride]);
      merged = extremes(merged, g_texels[index + half_stride * k_side]);
      merged = extremes(merged, g_texels[index + half_stride * k_side + half_stride]);
      g_texels[index] = merged;
      const uint level = base + step;
      if (level < body->level_count) {
        const uint2 above = uint2(at.x >> step, at.y >> step);
        const uint2 above_size = level_size(grid, level);
        if (above.x < above_size.x && above.y < above_size.y)
          texels[body->first[level] + above.y * above_size.x + above.x] = merged;
      }
    }
  }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void live_fit_spans_main(uint3 id : SV_DispatchThreadID) {
  Body* body = (Body*)g_push.body;
  if (id.x >= body->transition_count) return;
  const Transition t = ((Transition*)body->transitions)[id.x];
  float2* texels = (float2*)body->texels;
  float2 range = texels[t.texel];
  range = extremes(range, texels[t.texel + t.step_x]);
  range = extremes(range, texels[t.texel + t.step_z]);
  range = extremes(range, texels[t.texel + t.step_z + t.step_x]);
  precise const float span = range.y - range.x;
  ((float*)body->spans)[id.x] = max(t.error, max(span, 0.0));
}

[shader("compute")]
[numthreads(64, 1, 1)]
void live_fit_write_main(uint3 id : SV_DispatchThreadID) {
  Body* body = (Body*)g_push.body;
  if (id.x >= body->transition_count) return;
  const Transition t = ((Transition*)body->transitions)[id.x];
  float* spans = (float*)body->spans;
  uint* refs = (uint*)body->refs + t.first;
  float value = spans[id.x];
  for (uint k = 0; k < t.below; ++k)
    value = max(value, spans[refs[k]]);
  // The one value, to both sides of the transition: each word below has this one writer.
  LodDesc* lods = (LodDesc*)g_push.lods;
  for (uint k = 0; k < t.children; ++k)
    lods[refs[t.below + k]].parent_error = value;
  for (uint k = 0; k < t.made; ++k)
    lods[refs[t.below + t.children + k]].own_error = value;
}

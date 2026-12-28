// The bounce's sample pass as two programs (`renderer.gi.split`, off; renderer.md, "Indirect light",
// "The bounce in two passes"):
//   gi_trace_main  gi_sample_main's threads, stopped at the hit: a ray that escapes is in its cells
//                  here, one that hits is counted there and appended to a list. The trickle and the
//                  young ray go round one loop, so the program holds the bounce once for both.
//   gi_shade_main  a thread a hit, dispatched indirectly: its light into the same cells.
// What is sampled and how a hit is lit stay gi_update.slang's, but for who asks for a young ray
// (`gi_split_window`). A scene with terrain layers takes gi_split_terrain.slang.
#define GI_SPLIT 1
#define GI_HIT_PACKED 1  // 48 bytes a hit; without it 80, every value exact
#include "gi_update.slang"

// ---- the list ----------------------------------------------------------------------------------

// Behind the guides in the cache's own buffer, one block a view, so the graph orders the passes by
// the buffer they already take. gfx::GiHitListHeader: the block's first 64 bytes, written whole
// before each step.
static const uint k_gi_list_groups = 0u;    // {x, 1, 1}: gi_shade_main's indirect arguments
static const uint k_gi_list_hits = 3u;      // the hits appended
static const uint k_gi_list_capacity = 4u;  // the most rays a step can trace, so none is dropped
static const uint k_gi_list_block = 5u;     // the block's bytes: view v's starts at v times this
static const uint k_gi_list_header_bytes = 64u;
static const uint k_gi_list_group = 64u;       // gi_shade_main's numthreads
static const uint k_gi_step_view_shift = 24u;  // gfx::k_gi_step_view_shift

uint* gi_list(ResolveParams* params) {
  const uint guides = (gi_shell_word(params) & k_gi_guide) != 0u
                          ? gi_guide_count(params->gi_count) * k_gi_guide_bytes
                          : 0u;
  const uint64_t first = gi_guides(params->gi_cells, params->gi_count) + uint64_t(guides);
  const uint view = g_push.gi_step_flags >> k_gi_step_view_shift;
  if (view == 0u) return (uint*)first;
  return (uint*)(first + uint64_t(view) * uint64_t(((uint*)first)[k_gi_list_block]));
}

// What a hit's light needs, and where it goes. 80 bytes exact: every value the inline form had, so
// a frame drawn through the list can be compared with one that was not.
// `GI_HIT_PACKED` is 48: the direction in 32 bits, the barycentrics in 32, the ray's length and
// the sample's weight as halves, and no origin.
struct GiHitRecord {
  float3 dir;
  float t;
  float3 origin;     // only turns the hit's plane towards the ray (`surface_at`)
  uint pixel;        // x | y << 16: the seeds and the fade of the hit's own rays
  float2 bary;
  uint geometry;
  uint instance_id;  // 24 bits: a top-level record's custom index
  float base;        // the harmonics' luminance the sample is a ratio to
  float counts;      // the guide's weight
  uint guide;        // bits 0-23 the guide's offset in 32-byte steps, 24-30 its bin, 31 foliage
  uint primitive;
  uint4 slots;       // the ladder's cells, k_gi_no_slot where the bucket was full or none was asked
};
static const uint k_gi_hit_no_guide = 0xffffffu;

uint gi_pack_dir(float3 d) {
  const float3 a = d / (abs(d.x) + abs(d.y) + abs(d.z));
  float2 p = a.xy;
  if (a.z < 0.0) p = (1.0 - abs(a.yx)) * select(a.xy >= 0.0, float2(1.0), float2(-1.0));
  const int2 q = int2(round(clamp(p, -1.0, 1.0) * 32767.0));
  return (uint(q.x) & 0xffffu) | (uint(q.y) << 16);
}
float3 gi_unpack_dir(uint v) {
  const float2 p = float2(int2(int(v << 16) >> 16, int(v) >> 16)) * (1.0 / 32767.0);
  float3 d = float3(p, 1.0 - abs(p.x) - abs(p.y));
  const float under = max(-d.z, 0.0);
  d.x += d.x >= 0.0 ? -under : under;
  d.y += d.y >= 0.0 ? -under : under;
  return normalize(d);
}

#ifdef GI_HIT_PACKED
static const uint k_gi_hit_rows = 3u;
#else
static const uint k_gi_hit_rows = 5u;
#endif

void gi_hit_store(uint4* rows, uint at, GiHitRecord r) {
  uint4* row = rows + at * k_gi_hit_rows;
#ifdef GI_HIT_PACKED
  const uint2 b = uint2(saturate(r.bary) * 65535.0 + 0.5);
  row[0] = uint4(gi_pack_dir(r.dir), b.x | (b.y << 16), asuint(r.base),
                 f32tof16(min(r.t, 65504.0)) | (f32tof16(min(r.counts, 65504.0)) << 16));
  row[1] = uint4(r.geometry, (r.instance_id & 0xffffffu) | (r.primitive << 24), r.pixel, r.guide);
  row[2] = r.slots;
#else
  row[0] = uint4(asuint(r.dir), asuint(r.t));
  row[1] = uint4(asuint(r.origin), r.pixel);
  row[2] = uint4(asuint(r.bary), r.geometry, r.instance_id);
  row[3] = uint4(asuint(r.base), asuint(r.counts), r.guide, r.primitive);
  row[4] = r.slots;
#endif
}

GiHitRecord gi_hit_load(uint4* rows, uint at) {
  uint4* row = rows + at * k_gi_hit_rows;
  GiHitRecord r;
#ifdef GI_HIT_PACKED
  const uint4 a = row[0];
  const uint4 b = row[1];
  r.dir = gi_unpack_dir(a.x);
  r.bary = float2(a.y & 0xffffu, a.y >> 16) * (1.0 / 65535.0);
  r.base = asfloat(a.z);
  r.t = f16tof32(a.w & 0xffffu);
  r.counts = f16tof32(a.w >> 16);
  r.geometry = b.x;
  r.instance_id = b.y & 0xffffffu;
  r.primitive = b.y >> 24;
  r.pixel = b.z;
  r.guide = b.w;
  // A point far back along the ray stands for its origin: `surface_at` asks only which side of the
  // triangle's plane it is on. 10,000 km against a frame a few across is an angle under a
  // thousandth.
  r.origin = r.dir * -1e7;
  r.slots = row[2];
#else
  r.dir = asfloat(row[0].xyz);
  r.t = asfloat(row[0].w);
  r.origin = asfloat(row[1].xyz);
  r.pixel = row[1].w;
  r.bary = asfloat(row[2].xy);
  r.geometry = row[2].z;
  r.instance_id = row[2].w;
  r.base = asfloat(row[3].x);
  r.counts = asfloat(row[3].y);
  r.guide = row[3].z;
  r.primitive = row[3].w;
  r.slots = row[4];
#endif
  return r;
}

// The hook at the end of `gi_trace_and_add`: the sample is in its cells, counted,
// with no light; what its light needs is kept for `gi_append_hit`. The entry point appends, where
// the whole wave is together; the record's values are the ones the function had live anyway.
static GiHitRecord g_gi_record;

void gi_defer_hit(ResolveParams* params, uint2 p, float3 origin, float3 dir, float base,
                  float counts, uint64_t guide, uint bin, uint slots[k_gi_ladder], uint taken,
                  bool foliage) {
  g_gi_record.dir = dir;
  g_gi_record.t = g_gi_found.t;
  g_gi_record.origin = origin;
  g_gi_record.pixel = p.x | (p.y << 16);
  g_gi_record.bary = g_gi_found.bary;
  g_gi_record.geometry = g_gi_found.geometry;
  g_gi_record.instance_id = g_gi_found.instance_id;
  g_gi_record.base = base;
  g_gi_record.counts = counts;
  uint offset = k_gi_hit_no_guide;
  if (guide != 0) offset = uint((guide - gi_guides(params->gi_cells, params->gi_count)) >> 5);
  g_gi_record.guide = offset | ((bin & 0x7fu) << 24) | (foliage ? 0x80000000u : 0u);
  g_gi_record.primitive = g_gi_found.primitive & 0xffu;
  g_gi_record.slots =
      uint4(taken > 0u ? slots[0] : k_gi_no_slot, taken > 1u ? slots[1] : k_gi_no_slot,
            taken > 2u ? slots[2] : k_gi_no_slot, taken > 3u ? slots[3] : k_gi_no_slot);
}

// The wave's hits, in lane order, and the reader's group count kept at what covers them: one add and
// one max a wave, so no pass turns a count into arguments. **Every lane calls it**, from no branch
// of its own; a lane whose ray met nothing, or that had none, appends nothing.
void gi_append_hit(ResolveParams* params) {
  uint* list = gi_list(params);
  Atomic<uint>* words = (Atomic<uint>*)list;
  const uint capacity = list[k_gi_list_capacity];
  const uint n = WaveActiveCountBits(g_gi_deferred);
  uint first = 0u;
  if (WaveIsFirstLane() && n != 0u) {
    first = words[k_gi_list_hits].add(n);
    words[k_gi_list_groups].max((min(first + n, capacity) + k_gi_list_group - 1u) /
                                k_gi_list_group);
  }
  const uint at = WaveReadLaneFirst(first) + WavePrefixCountBits(g_gi_deferred);
  if (g_gi_deferred && at < capacity) {
    gi_hit_store((uint4*)(uint64_t(list) + k_gi_list_header_bytes), at, g_gi_record);
  }
  g_gi_deferred = false;
}

// ---- the rays ----------------------------------------------------------------------------------

// gi_sample_pixel's two samples round one loop. **Who asks for the second**: that function rebuilds
// a second pixel in every thread to learn whether its cell is young. The first round has just
// learned it of its own pixel's cell, and the two pixels are drawn alike, so as many windows ask one
// way as the other; most waves then have no second round.
void gi_split_window(ResolveParams* params, uint t) {
  const uint pixels = params->width * params->height;
  const uint stride = params->gi_stride;
  const uint offset = (gi_now(params) + pcg_hash(t)) % stride;
  const bool seconds = stride >= 2u && (params->gi_flags & k_gi_young_rays) != 0u;
  Atomic<uint>* header = (Atomic<uint>*)params->gi_cells;
  bool trickle = false;
  bool young_own = false;
  bool traced = false;
  [loop] for (uint round = 0u; round < (seconds ? 2u : 1u); ++round) {
    const uint index = t * stride + (round == 0u ? offset : (offset + stride / 2u) % stride);
    Surface s = (Surface)0;
    InstanceDesc instance = (InstanceDesc)0;
    float crown = -1.0;
    const uint2 p = uint2(index % params->width, index / params->width);
    bool want = index < pixels && (round == 0u || young_own);
    if (want) want = gi_pixel_surface(params, p, s, instance, crown);
    if (round == 0u) {
      trickle = want;
    } else {
      const uint wanted = WaveActiveCountBits(want);
      uint first = 0u;
      if (WaveIsFirstLane() && wanted != 0u) first = header[k_gi_ray_count].add(wanted);
      first = WaveReadLaneFirst(first);
      const uint half_left = params->gi_rays - params->gi_rays / 2u;
      const uint budget = half_left > params->gi_shell_cost ? half_left - params->gi_shell_cost : 0u;
      want = want && first + WavePrefixCountBits(want) < budget;
      traced = want;
    }
    if (want) {
      const uint own = gi_trace_and_add(params, p, s, instance, 0u, crown);
      if (round == 0u) young_own = own < k_gi_young;
    }
    gi_append_hit(params);
  }
  const uint rays = WaveActiveCountBits(trickle) + WaveActiveCountBits(traced);
  const uint samples = WaveActiveCountBits(trickle);
  const uint young = WaveActiveCountBits(young_own);
  const uint guided = WaveActiveSum(g_gi_guided);
  if (WaveIsFirstLane()) {
    if (rays != 0u) header[k_gi_stat_rays].add(rays);
    if (samples != 0u) header[k_gi_stat_samples].add(samples);
    if (young != 0u) header[k_gi_stat_young].add(young);
    if (guided != 0u) header[k_gi_stat_guided].add(guided);
  }
}

// Direction `i` and its counts: gi_sample_main's shell branch.
void gi_shell_thread(ResolveParams* params, uint i) {
  bool hit = false;
  bool near = false;
  bool kept = false;
  uint rays = 0u;
  if (i < params->gi_shell_rays && !gi_term_out(k_gi_out_shell)) {
    rays = gi_shell_sample(params, i, hit, near, kept);
  }
  gi_append_hit(params);
  const uint traced = WaveActiveSum(rays);
  const uint shell = WaveActiveCountBits(rays != 0u);
  const uint hits = WaveActiveCountBits(hit);
  const uint nears = WaveActiveCountBits(near);
  const uint keeps = WaveActiveCountBits(kept);
  if (WaveIsFirstLane()) {
    Atomic<uint>* header = (Atomic<uint>*)params->gi_cells;
    if (traced != 0u) header[k_gi_stat_rays].add(traced);
    if (shell != 0u) header[k_gi_stat_shell].add(shell);
    if (hits != 0u) header[k_gi_stat_shell_hits].add(hits);
    if (nears != 0u) header[k_gi_stat_shell_near].add(nears);
    if (keeps != 0u) header[k_gi_stat_shell_kept].add(keeps);
  }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void gi_trace_main(uint3 id : SV_DispatchThreadID) {
  ResolveParams* params = (ResolveParams*)g_push.params;
  if (params->gi_cells == 0 || params->gi_stride == 0) return;
  if ((params->shadow_flags & k_gi_traced) == 0 || params->scene == k_no_scene) return;
  uint t = id.y * k_gi_dispatch_pitch * 64u + id.x;
  // The directions round the eye before the windows, or behind them (gi_sample_main).
  if (params->gi_shell_rays != 0u) {
    const uint windows = (params->width * params->height + params->gi_stride - 1u) / params->gi_stride;
    const uint shell_end = (params->gi_shell_rays + 63u) / 64u * 64u;
    const uint window_end = (windows + 63u) / 64u * 64u;
    const bool shell_first = (gi_shell_word(params) & k_gi_shell_first) != 0u;
    if (shell_first ? t < shell_end : t >= window_end) {
      gi_shell_thread(params, shell_first ? t : t - window_end);
      return;
    }
    if (shell_first) t -= shell_end;
  }
  if ((g_push.gi_step_flags & k_gi_step_tiles) != 0u) {
    t = gi_window_tiled(t, params->width, params->height, params->gi_stride);
  }
  gi_split_window(params, t);
}

// ---- the hits' light ---------------------------------------------------------------------------

// One hit of the list: shaded by gi_update.slang's own function, its ratio added to the cells and
// the guide its sample was already counted in. Integer sums again, so the order the list was filled
// in, and the order it is emptied in, change nothing.
[shader("compute")]
[numthreads(64, 1, 1)]
void gi_shade_main(uint3 id : SV_DispatchThreadID) {
  ResolveParams* params = (ResolveParams*)g_push.params;
  uint* list = gi_list(params);
  if (id.x >= min(list[k_gi_list_hits], list[k_gi_list_capacity])) return;
  const GiHitRecord r =
      gi_hit_load((uint4*)(uint64_t(list) + k_gi_list_header_bytes), id.x);
  g_fade_pixel = uint2(r.pixel & 0xffffu, r.pixel >> 16);
  GiHit found;
  found.geometry = r.geometry;
  found.instance_id = r.instance_id;
  found.primitive = r.primitive;
  found.bary = r.bary;
  found.t = r.t;
  const float3 radiance = gi_shade_hit(params, r.origin, r.dir, found);
  const float3 ratio = min(radiance / r.base, float3(k_gi_ratio_max)) * r.counts;
  const uint offset = r.guide & k_gi_hit_no_guide;
  if (offset != k_gi_hit_no_guide) {
    // gi_guide_add's last line: the sample itself was counted where the ray was traced.
    Atomic<uint>* words = (Atomic<uint>*)(gi_guides(params->gi_cells, params->gi_count) +
                                          (uint64_t(offset) << 5));
    const uint light = uint(gi_luminance(ratio) * k_gi_fixed + 0.5);
    const uint bin = (r.guide >> 24) & 0x7fu;
    if (light != 0u) words[k_gi_guide_header_words + k_gi_guide_bins / 2u + bin].add(light);
  }
  const uint3 fixed =
      uint3(ratio * k_gi_fixed + 0.5) * ((r.guide >> 31) != 0u ? k_gi_crown_weight : 1u);
  if (all(fixed == 0u)) return;
  Atomic<uint>* cells = (Atomic<uint>*)gi_cell_words(params->gi_cells, params->gi_count);
  for (uint i = 0u; i < k_gi_ladder; ++i) {
    const uint slot = r.slots[i];
    if (slot == k_gi_no_slot) continue;
    cells[slot * k_gi_cell_words + 3u].add(fixed.x);
    cells[slot * k_gi_cell_words + 4u].add(fixed.y);
    cells[slot * k_gi_cell_words + 5u].add(fixed.z);
  }
}

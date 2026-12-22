// GPU cluster culling and LOD selection over a scene of instances (docs/plan/04-renderer.md
// §4.2, §4.3): one thread per (instance, cluster) **pair**, every test done in the instance's
// frame. The thread finds its instance in the scene's pair table (or, given none, by binary search
// over the instances' `first_pair` prefix sum), reads the cluster of that instance's mesh, moves the bounding sphere, the normal cone,
// and the two LOD spheres into world space, and runs the same frustum, backface, DAG-cut, and
// Hi-Z occlusion tests the single-mesh pass ran. Survivors append `{instance, cluster}` to a
// visible list, and the same atomic is the group count of the indirect draw that follows, so no
// CPU round trip sits between culling and drawing.
//
// Two-pass occlusion culling: pass 1 considers the pairs drawn last frame and tests them
// against last frame's Hi-Z; pass 2 considers everything pass 1 did not draw and tests it
// against the Hi-Z rebuilt from pass 1's depth. Both passes mark what they draw in `flags`,
// which becomes next frame's `prev_flags`; both arrays are indexed by pair. Pass 0 is a single
// pass without occlusion.

#include "dispatch.slang"
#include "scene.slang"
#include "field_rest.slang"  // the hand-off's keep, the pool pass's own (G285, `field_pair_dropped`)

// Mirrors geometry::ClusterLodDesc (48 bytes).
struct ClusterLodDesc {
  float4 own;  // xyz center, w radius
  float4 parent;
  float own_error;
  float parent_error;
  uint level;
  uint group;
};

// Read through a device address; mirrors gfx::StreamParams (64 bytes). Null in `CullParams` for a
// scene that is uploaded whole.
struct StreamParams {
  uint64_t pages;            // ClusterPageDesc[]
  uint64_t page_of_cluster;  // uint per cluster
  uint64_t children;         // ClusterChildren per cluster
  uint64_t residency;        // uint per page
  uint64_t used;             // uint per page
  uint64_t requests;         // PageRequest[]
  uint64_t request_count;    // uint, the atomic
  uint64_t request_mask;     // uint per page
};

// The off-frustum casters' volumes: mirrors gfx::k_caster_volume_planes and k_max_caster_volumes.
static const uint k_caster_volume_planes = 13;
static const uint k_max_caster_volumes = 5;

// Read through a device address; mirrors gfx::CullParams (1904 bytes).
struct CullParams {
  float4 planes[6];  // inward-facing, normalized: dot(n, p) + w >= 0 inside
  float4 camera;     // xyz this view's eye in the frame's space, w = znear
  float4 lod;        // x = proj_scale, y = threshold_px, z = lod enabled, w = frustum enabled
  // x = projected cluster diameter in pixels below which a cluster goes to the software
  // rasterizer; y = mode: 0 everything hardware, 1 everything software, 2 split by x; z and w the
  // near field's own casters (G269, `near_field_casts`): the radius and the world error, 0 none
  float4 raster;
  uint cluster_count;
  uint plane_count;
  uint count_index;  // u32 of draw_args that counts hardware survivors (0 mesh tasks, 1 vkCmdDrawIndirect)
  uint cone_cull;    // 1: reject clusters whose normal cone faces away from the camera
  uint64_t clusters;    // ClusterDesc[]
  uint64_t lods;        // ClusterLodDesc[]
  uint64_t visible;     // uint2[pair_count]: {instance, cluster} of the hardware survivors
  uint64_t draw_args;   // uint3: group counts of vkCmdDrawMeshTasksIndirectEXT; x counts survivors
  uint64_t sw_visible;  // uint2[pair_count]: the software-rasterized survivors
  uint64_t sw_args;     // uint3: group counts of vkCmdDispatchIndirect for the software pass
  // Occlusion culling.
  column_major float4x4 view_proj;
  uint64_t hiz;         // float[]: farthest reversed-Z depth per texel, mips back to back; 0 disables
  uint64_t prev_flags;  // uint[pair_count]: drawn last frame (pass 1 candidates)
  uint64_t flags;       // uint[pair_count]: drawn this frame (written by passes 1 and 2)
  uint hiz_width;       // mip 0 size
  uint hiz_height;
  uint hiz_mips;
  uint pass;            // 0 single pass, 1 or 2 as above
  uint hiz_offsets[16]; // element offset of each mip
  uint64_t instances;   // InstanceDesc[instance_count]
  uint64_t meshes;      // MeshDesc[]
  uint instance_count;
  uint pair_count;
  uint64_t streaming;   // StreamParams*, or 0: the scene is uploaded whole
  uint page_count;
  uint max_requests;
  // Shadow casters: the pairs the cone test alone rejected, which face away from the camera and
  // not necessarily from a light, and the pairs outside the frustum inside a caster volume (below).
  // 0 drops them; otherwise they are appended here (see cull_pair).
  uint64_t casters;       // uint2[pair_count]: {instance, cluster}, a run of its own
  uint64_t caster_count;  // uint: the atomic the run is appended under
  // The vertex path's indexed draw: this run's header and records (scene.slang). Read by
  // cull_vertex_main only.
  uint64_t vertex_draw;     // gfx::VertexDrawHeader, as sixteen words
  uint64_t vertex_records;  // uint4[pair_count]: {instance, cluster, first triangle, overflowed}
  // The visibility id names a pair, not an entry (scene.slang, `pair_of`), so the resolve needs a
  // way back from the pair to the entry this frame drew it as: this view's table, one word per
  // pair, written for every pair drawn. 0 writes none. The two bases say where `visible[0]` and
  // `sw_visible[0]` are in the whole list, which is what an entry index is counted from.
  uint64_t pair_entries;  // uint[pair_count]
  uint visible_base;
  uint sw_visible_base;
  // Terrain levels (scene.slang, TerrainLevelDesc): the frame's table, or 0. A cluster of a level
  // whose sphere is wholly inside the level's hole is dropped: the finer level draws that ground.
  uint64_t terrain;
  uint64_t coverage;  // uint per cluster: geometry::pack_lod_coverage, or 0 for none (see cull_pair)
  // The frame's origin (scene.slang): every instance is moved into its space before any test, and
  // the planes, `camera` and `view_proj` above are in that space.
  FrameEye eye;
  // Alpha-tested materials (scene.slang, MaskTables): set, and `eye.masks` 1, only in a frame with
  // one. A masked pair is never sent to the software rasterizer (see cull_pair).
  MaskTables masks;
  // Shadow casters outside the frustum (see cull_pair): convex volumes of inward planes in the
  // frame's space, each also inside the sphere `caster_reach[v]` when its w is not negative. Read
  // only with `casters` set and only by a pair the frustum test rejected.
  float4 caster_planes[k_max_caster_volumes][k_caster_volume_planes];
  float4 caster_reach[k_max_caster_volumes];
  uint caster_plane_counts[k_max_caster_volumes];
  uint caster_volume_count;
  float foliage_px;  // the coverage errors' threshold
  float fade;        // the cross-fade's half band, a fraction of the threshold; 0 switches at once
  float caster_horizon;  // gfx::CullParams::caster_horizon: no caster farther from the eye; 0 none
  // gfx::CullParams::occluded_scale (R118): the LOD thresholds' occlusion term, 0 off (see
  // `occluded_threshold_scale`), and its debug counters, 0 none.
  float occluded_scale;
  uint64_t hidden_counts;
  uint cascade;      // 0 a camera run; c + 1 the sun's cascade c (the caster policy, below)
  // gfx::CullParams::cascade_error_m / cascade_cover_m: a cascade's texels' own threshold, the
  // world error and coverage error they accept; 0 on a camera run (see cull_pair).
  float cascade_error_m;
  float cascade_cover_m;
  uint hiz_flags;    // gfx::k_cull_hiz_*: the Hi-Z feeds the term only; the term's mip bias
  uint handoff_tick; // gfx::CullParams::handoff_tick: the hand-off's clock (scene.slang)
  // gfx::CullParams::sky_facing_count / sky_facing (S105): one word per mesh, non-zero where the
  // mesh faces the sky everywhere; such an instance takes the camera's cut in a cascade (cull_pair).
  uint sky_facing_count;
  uint64_t sky_facing;
  // gfx::CullParams::pairs (W6): the scene's pair table, uint2 {instance, cluster} per pair, which
  // gives a pair its instance in one load instead of the search over `first_pair`; 0 searches.
  uint64_t pairs;
  // gfx::CullParams::items, item_args, mesh_bounds (R16, R173): the instance pass's survivors —
  // a u32 count and a pad word, then {instance, first local cluster} a run of k_cull_item_pairs —
  // their folded dispatch, and a float4 sphere per mesh round all its clusters' spheres
  // (cull_instances_main, below).
  uint64_t items;        // offset 1768
  uint64_t item_args;    // offset 1776
  uint64_t mesh_bounds;  // offset 1784
  // gfx::CullParams::fade_turn (R158 leg 3): what the cross-fade's splits are turned by on the
  // hash's ring of 65535 before they go into the fade table; 0 writes them as they are.
  uint fade_turn;        // offset 1792
  // gfx::CullParams::node_count, nodes, node_items, node_list, node_guard (R188 stage 1): the
  // frame's nodes (scene.slang, CullNodeDesc), a run's surviving node ids behind a count word and a
  // pad word, the nodes to measure behind a count and three pad words, and the guard's two counts
  // (cull_nodes_main and its neighbours, below). `nodes` 0: the instance pass over every instance.
  uint node_count;       // offset 1796
  uint64_t nodes;        // offset 1800
  uint64_t node_items;   // offset 1808
  uint64_t node_list;    // offset 1816
  uint64_t node_guard;   // offset 1824
  // gfx::CullParams::run_capacity / run_drops (W51-5): the entries this run has room for, 0 no
  // bound, and the u32 a dropped append is counted at (see `run_takes`).
  uint run_capacity;     // offset 1832
  uint sway_lod_count;   // offset 1836: the floats `sway_lod` holds (R206-H1)
  uint64_t run_drops;    // offset 1840
  // gfx::CullParams::sway_lod (R206): a float per mesh, the most padding a deformed instance of it
  // takes on its LOD spheres; 0 for none (the LOD spheres take the whole padding, as before).
  uint64_t sway_lod;     // offset 1848
  // gfx::CullParams::field_deform / field_motion / field_cut (G285): the frame's deform records
  // (the table the pool pass reads), the meshes' motion records (a u32 per scene vertex, part |
  // fraction << 16), and 1 to leave out a pair every part of which the keep drops
  // (`field_pair_dropped`); 0 in any of the three drops nothing.
  uint64_t field_deform; // offset 1856
  uint64_t field_motion; // offset 1864
  uint field_cut;        // offset 1872
  // gfx::CullParams::cull_flags / retest (R188 stages 0 and 2): k_cull_census counts survivors and
  // tested slots into the items' pad words; `retest` is a view's list between its two occlusion
  // passes (`instance_verdict`, `append_retest`, below).
  uint cull_flags;       // offset 1876
  uint64_t retest;       // offset 1880
  // gfx::CullParams::caster_rung_count / caster_rungs (G274): a float per mesh, its caster rung's
  // error, 0 none (`near_field_casts`, below); 0 reads nothing.
  uint caster_rung_count;  // offset 1888, a row of their own behind R188's
  uint caster_rung_pad;    // offset 1892
  uint64_t caster_rungs;   // offset 1896; the block is 1,904 bytes
};

// gfx::k_cull_census and the verdicts of gfx::k_cull_rejected / k_cull_hidden / k_cull_kept.
static const uint k_cull_census = 1u;
static const uint k_cull_rejected = 0u;
static const uint k_cull_hidden = 1u;
static const uint k_cull_kept = 2u;

// gfx::k_cull_kept_unlisted, a bit of `cull_flags` a camera view's runs carry in a traced frame,
// and gfx::k_spec_kept_unlisted (R435; `append_instance_items`, below). The constant is false
// unless `renderer.cull.kept_unlisted` is on, and then the test is not in the pipeline at all.
static const uint k_cull_kept_unlisted = 2u;
[vk::constant_id(435)] const bool k_kept_unlisted = false;

// gfx::CullParams::hiz_flags and the debug counters' layout (gfx::k_hidden_*).
static const uint k_cull_hiz_lod_only = 1;
static const uint k_cull_hiz_term_foliage = 2;
static const uint k_cull_hiz_bias_shift = 4;
static const uint k_hidden_bins = 11;
static const uint k_hidden_undefined = 22;
static const uint k_hidden_casters = 23;
static const uint k_hidden_band = 24;
static const uint k_hidden_coarser = 25;
static const uint k_hidden_finer = 26;
static const uint k_hidden_reach = 27;  // four words: a mostly hidden drawn pair's room to coarsen

struct CullPush {
  uint64_t params;
};

[[vk::push_constant]] ConstantBuffer<CullPush> g_push;

static const float k_terminal_error = 3.402823466e+38;

float projected_error(float4 sphere, float error, float3 camera, float znear, float proj_scale) {
  if (error >= k_terminal_error) return k_terminal_error;
  const float distance = length(sphere.xyz - camera) - sphere.w;
  return error / max(distance, znear) * proj_scale;
}

// ---- the foliage error and the cross-fade (geometry.md, "Two errors"; renderer.md, "The
// cross-fade"; R91) ---------------------------------------------------------------------------------
//
// `geometry::lod_selects` with coverage, and `geometry::lod_fade_split`, the same formulas: a
// transition is acceptable when its geometric error projects to the threshold or under, or its
// coverage error to the foliage threshold or under; with a fade, the split is the smaller of the two
// projected errors over its threshold, mapped from (1 - fade, 1 + fade) to (0, 1). A cluster with no
// coverage reads +inf, which projects to the terminal error and is never acceptable by it, so it
// takes the one-threshold test bit for bit.
bool transition_acceptable(float geometric, float coverage, float threshold, float foliage) {
  return geometric <= threshold || coverage <= foliage;
}

// **A cascade's texels' own threshold** (gfx::CullParams::cascade_error_m; renderer.md, "Cascaded
// shadow maps", R103). The light's projection is orthographic, so a world error is the same number
// of texels wherever it stands: the test is the error itself against the length the cascade's
// texels accept, with no sphere and no observer. It is ORed with the camera's test, so a cascade
// draws the coarser of the two cuts, and since each of the two acceptances holds for a cluster
// whenever it holds for its parent, so does their union: one cluster on every path, as before. A
// terminal error and a missing coverage (+inf) are never at or under a finite length.
bool cascade_accepts(CullParams* params, float error, float coverage) {
  return params->cascade_error_m > 0.0 &&
         (error <= params->cascade_error_m || coverage <= params->cascade_cover_m);
}

float over_threshold(float projected, float threshold) {
  if (!(projected > 0.0)) return 0.0;
  if (!(threshold > 0.0)) return k_terminal_error;
  return projected / threshold;
}

float fade_split(float geometric, float coverage, bool fading, float threshold, float foliage,
                 float fade, bool step_shift) {
  if (!fading) return transition_acceptable(geometric, coverage, threshold, foliage) ? 0.0 : 1.0;
  const float ratio = min(over_threshold(geometric, threshold), over_threshold(coverage, foliage));
  if (step_shift) return ratio <= 1.0 - fade ? 0.0 : 1.0;
  return clamp((ratio - (1.0 - fade)) / (2.0 * fade), 0.0, 1.0);
}

// **The near field's own casters** (G269; docs/experiments/grass-shadows-g249.md, section 9). With
// `raster.z` above 0, on a camera's run, a field-kind instance (the caster policy's untraced-at-rest
// pair) whose origin is nearer the eye than `raster.z` metres — tlas_references.slang's test, on
// the same operands — casts through records of its own at a coarser cut than the picture's: a
// transition is acceptable to it when the picture's test accepts it **or** its world error (times
// the instance's largest scale) is at most `raster.w` metres, so the caster cut is the coarser of
// the picture's and that error's, never a finer one, one cluster on every path of the DAG (the
// cascades' texel rule, R103, with the world error for the texel). A cluster the picture draws is
// drawn and casts nothing: the instance's drawn record then carries no caster bit, and a cluster in
// both cuts in a caster entry too could overfill the instance's slice of the records pass.
bool near_field_casts(CullParams* params, InstanceDesc instance, float3 from_eye) {
  const uint field = k_instance_untraced | k_instance_shadow_rest;
  return params->raster.z > 0.0 && params->cascade == 0 && (instance.flags & field) == field &&
         dot(from_eye, from_eye) < params->raster.z * params->raster.z;
}

// **A caster rung** (G274; docs/experiments/grass-shadows-g249.md, section 11): the world error of
// the instance's mesh's rung that no picture draws (`geometry::lod_caster_only`: a cluster whose
// parent error is negative, minus the error of the chain's level above it), times the instance's
// largest scale, the operation `own_error` takes below, so the two compare as equals; 0 for a mesh
// with none or past the table, and with no table. Read only for a pair `near_field_casts` keeps.
float caster_rung_error(CullParams* params, InstanceDesc instance) {
  if (params->caster_rungs == 0 || instance.mesh >= params->caster_rung_count) return 0.0;
  return ((float*)params->caster_rungs)[instance.mesh] * instance.scale_max;
}

uint pack_splits(float own, float parent) {
  return uint(own * 65535.0 + 0.5) | (uint(parent * 65535.0 + 0.5) << 16);
}

// The packed splits turned by `turn` on the hash's ring (`fade_hash` gives 0 .. 65534, so the ring
// is 65535 long and a split of 65535 is the ring's 0): [low, high) becomes [low + turn,
// high + turn), which wraps when the second end passes the ring's end (`fade_keeps` reads a low
// above its high as the wrapped interval). "Everything" (0, 65535) and a turn of 0 are as they were.
uint turn_splits(uint packed, uint turn) {
  if (turn == 0u || packed == 0xffff0000u) return packed;
  const uint low = ((packed & 0xffffu) + turn) % 65535u;
  const uint high = ((packed >> 16) + turn) % 65535u;
  return low | (high << 16);
}

// ---- geometry streaming (docs/plan/04-renderer.md §4.9, domain/geometry/cluster_pages.h) ------
//
// `geometry::select_lod_streaming`'s rule, one thread per pair instead of one loop over the mesh:
//
//   draw c  <=>  resident(page of c)
//                && projected parent error > threshold
//                && (projected own error <= threshold || !resident(pages of c's children))
//
// Both residency tests are over a whole *group* in the CPU model, and a group is always exactly
// one page: `build_cluster_pages` closes the open page before a group that would not fit, and
// gives a group that fits in no page at all one of its own, so `page_of_cluster` is constant
// across a group and the per-cluster test **is** the group test. `merge_paged_cluster_meshes`
// shifts a mesh's pages as a block and never links two meshes, so it stays true for a scene. The
// CPU side checks it before it uploads a page table (renderer::GeometryStreamer), because the rule
// is crack-free only while it holds.

bool page_resident(StreamParams* stream, uint page) {
  uint* resident = (uint*)stream->residency;
  return resident[page] != 0;
}

// geometry::screen_pixels: `projected_error`'s projection applied to the sphere's own size rather
// than to an error, so a request's priority and the LOD threshold are in the same units and the
// same view. And geometry::sphere_distance: observer to the near side, never below the near plane.
float projected_size(float3 center, float radius, float3 camera, float znear, float proj_scale) {
  const float distance = length(center - camera) - radius;
  return 2.0 * radius / max(distance, znear) * proj_scale;
}

float sphere_distance(float3 center, float radius, float3 camera, float znear) {
  const float distance = length(center - camera) - radius;
  return distance > znear ? distance : znear;
}

// One entry per page per frame. The mask word is **exchanged** rather than compared: the first
// lane to claim a page writes the entry and every other lane pays one atomic and leaves, so a page
// a thousand clusters want costs one twelve-byte entry instead of a thousand — which is what keeps
// `max_requests` a small constant rather than a function of the scene.
//
// The priority the entry carries is therefore the *winning* lane's and not the best of the
// requesters', where the CPU reference keeps the largest screen size and the smallest distance.
// That is a deliberate trade: a lock-free best-of would be two more atomics on every losing lane,
// and it buys nothing over a frame or two, because `PageResidencyManager::request` keeps the best
// of every request it sees and a queued page's key can only ever improve.
//
// A request past the buffer's capacity is dropped rather than wrapped. The counter still counts it,
// so the CPU can report that the frame overflowed, and the page is asked for again next frame
// because the mask is cleared with the rest of the feedback.
void request_page(CullParams* params, StreamParams* stream, uint page, float screen_px,
                  float distance) {
  Atomic<uint>* mask = (Atomic<uint>*)(stream->request_mask + uint64_t(page) * 4);
  if (mask->exchange(1u) != 0u) return;
  Atomic<uint>* count = (Atomic<uint>*)stream->request_count;
  const uint slot = count->add(1u);
  if (slot >= params->max_requests) return;
  PageRequest* requests = (PageRequest*)stream->requests;
  requests[slot].page = page;
  requests[slot].screen_px = screen_px;
  requests[slot].distance = distance;
}

// True when every page holding the run of clusters `first .. first + count` is resident, and —
// when `emit` is set — asking for the ones that are not. A run is a range of pages because the
// builder keeps a group in consecutive pages, so this is the CPU's `run_resident` exactly.
bool run_resident(CullParams* params, StreamParams* stream, uint first, uint count, bool emit,
                  float screen_px, float distance) {
  if (count == 0) return true;
  uint* page_of = (uint*)stream->page_of_cluster;
  const uint from = page_of[first];
  const uint to = page_of[first + count - 1];
  bool complete = true;
  for (uint page = from; page <= to; ++page) {
    if (page_resident(stream, page)) continue;
    complete = false;
    if (emit) request_page(params, stream, page, screen_px, distance);
  }
  return complete;
}

// A sphere's footprint in the Hi-Z: its screen rectangle's texels at one mip, and the depth of its
// nearest point. `valid` false when a corner of its box or its nearest point is behind the eye, or
// the eye is inside it, or the nearest point is past the near plane: nothing is known about it.
struct HizFootprint {
  bool valid;
  bool on_screen;  // the rectangle meets the screen at all (it is clamped onto it either way)
  float depth;     // reversed Z: larger is nearer
  uint base;       // the mip's first element
  uint mip_w;
  uint tx0;
  uint tx1;
  uint ty0;
  uint ty1;
};

// `bias` mips finer than the occlusion test's own choice, which is the mip whose texels are at
// least a quarter of the rectangle, so the footprint is at most 5x5 texels and stays close to the
// rectangle (a 2x2 footprint at the next coarser mips would cover up to four times the area and
// touch far-away depth, culling less). Each mip finer is up to four times the reads.
HizFootprint hiz_footprint(CullParams* params, float3 center, float radius, uint bias) {
  HizFootprint f;
  f.valid = false;
  f.on_screen = false;
  f.depth = 0.0;
  f.base = 0;
  f.mip_w = 0;
  f.tx0 = 0;
  f.tx1 = 0;
  f.ty0 = 0;
  f.ty1 = 0;
  float2 lo = float2(1e30, 1e30);
  float2 hi = float2(-1e30, -1e30);
  for (uint i = 0; i < 8; ++i) {
    const float3 corner = center + radius * float3((i & 1) != 0 ? 1.0 : -1.0, (i & 2) != 0 ? 1.0 : -1.0,
                                                   (i & 4) != 0 ? 1.0 : -1.0);
    const float4 clip = mul(params->view_proj, float4(corner, 1.0));
    if (clip.w <= 1e-5) return f;
    const float2 ndc = clip.xy / clip.w;
    lo = min(lo, ndc);
    hi = max(hi, ndc);
  }
  const float3 to_camera = params->camera.xyz - center;
  const float distance = length(to_camera);
  if (distance <= radius) return f;
  const float4 nearest = mul(params->view_proj, float4(center + to_camera * (radius / distance), 1.0));
  if (nearest.w <= 1e-5) return f;
  f.depth = nearest.z / nearest.w;
  if (f.depth >= 1.0) return f;
  f.valid = true;
  f.on_screen = lo.x <= 1.0 && hi.x >= -1.0 && lo.y <= 1.0 && hi.y >= -1.0;

  const float w = float(params->hiz_width);
  const float h = float(params->hiz_height);
  const int ix0 = int(clamp(floor((lo.x * 0.5 + 0.5) * w), 0.0, w - 1.0));
  const int ix1 = int(clamp(floor((hi.x * 0.5 + 0.5) * w), 0.0, w - 1.0));
  const int iy0 = int(clamp(floor((0.5 - hi.y * 0.5) * h), 0.0, h - 1.0));
  const int iy1 = int(clamp(floor((0.5 - lo.y * 0.5) * h), 0.0, h - 1.0));
  const uint size = uint(max(ix1 - ix0, iy1 - iy0)) + 1;
  const uint coarse = size <= 1 ? 0 : firstbithigh(size - 1) + 1;  // 2^coarse >= size
  uint mip = coarse >= 2 + bias ? coarse - 2 - bias : 0;
  mip = min(mip, params->hiz_mips - 1);
  f.mip_w = (params->hiz_width + (1u << mip) - 1) >> mip;
  const uint mip_h = (params->hiz_height + (1u << mip) - 1) >> mip;
  f.tx0 = uint(ix0) >> mip;
  f.tx1 = min(uint(ix1) >> mip, f.mip_w - 1);
  f.ty0 = uint(iy0) >> mip;
  f.ty1 = min(uint(iy1) >> mip, mip_h - 1);
  f.base = params->hiz_offsets[mip];
  return f;
}

// **The depth of a sphere's nearest point as the Hi-Z stores it** (R173's fix, review finding A1;
// renderer.md, "The cull culls instances first"). `HizFootprint::depth` is the depth of the point
// nearest the eye in distance, `c - r c/|c|` with the eye at the origin, and that is not the
// nearest in depth: its view depth is `(|c| - r) cos θ`, θ the angle between `c` and the view's
// axis, while the sphere reaches `|c| cos θ - r`, nearer by `r (1 - cos θ)` — 0.29 r at 45
// degrees, more at a surround's edges. A small sphere inside a large one off the axis can then read
// nearer than the large one, and a surface between the two depths hidden with it. Here instead:
// a perspective `view_proj` makes clip w the distance along the view's axis, `w(p) = A.p + w0`
// with `A` its row's xyz (each component the w of a basis direction through `mul`), and its clip z
// a function of w alone (z's row a multiple of w's plus a constant), so the depth is monotone in w
// and — reversed Z — largest where w is least. Over the sphere w is least, `w(c) - r |A|`, at
// `c - r A/|A|`: that point's depth is the largest the sphere holds, exactly, wherever it is on
// the screen, and a sphere inside another reads no nearer than it. False when nothing is known:
// that point behind the eye or past the near plane, or no perspective (|A| zero).
bool sphere_nearest_depth(CullParams* params, float3 center, float radius, out float depth) {
  depth = 0.0;
  const float3 axis = float3(mul(params->view_proj, float4(1.0, 0.0, 0.0, 0.0)).w,
                             mul(params->view_proj, float4(0.0, 1.0, 0.0, 0.0)).w,
                             mul(params->view_proj, float4(0.0, 0.0, 1.0, 0.0)).w);
  const float scale = length(axis);
  if (!(scale > 0.0)) return false;
  const float4 nearest = mul(params->view_proj, float4(center - axis * (radius / scale), 1.0));
  if (nearest.w <= 1e-5) return false;
  depth = nearest.z / nearest.w;
  return depth < 1.0;
}

// True when every pixel the sphere's screen rectangle touches holds a surface nearer than every
// point of the sphere. Conservative: anything touching the near plane counts as visible. The
// rectangle bounds the eight corners of the sphere's cube, all in front of the eye, so it holds
// the cube's projection and the sphere's (an ellipse off the axis, wider than the circle on it);
// the depth is the sphere's least, `sphere_nearest_depth`, not the footprint's.
bool occluded(CullParams* params, float3 center, float radius) {
  const HizFootprint f = hiz_footprint(params, center, radius, 0);
  if (!f.valid) return false;
  float depth;
  if (!sphere_nearest_depth(params, center, radius, depth)) return false;
  float* hiz = (float*)params->hiz;
  float farthest = 1e30;
  for (uint ty = f.ty0; ty <= f.ty1; ++ty) {
    for (uint tx = f.tx0; tx <= f.tx1; ++tx) {
      farthest = min(farthest, hiz[f.base + ty * f.mip_w + tx]);
    }
  }
  return depth < farthest;
}

// **The hidden share of a sphere** (renderer.md, "Occlusion-aware LOD"; R118): the share of the
// texels of its footprint, `bias` mips finer than the occlusion test reads, whose farthest depth is
// nearer than the sphere's nearest point — screen area where nothing of the sphere can show. The
// occlusion test is this share being 1 at bias 0. Conservative the same way: a texel with one pixel
// of sky, of the sphere itself, or of anything farther, is not hidden, so a crown seen through the
// gaps of a nearer one reads only the blocks the nearer one covers whole. 0 when nothing is known
// (`HizFootprint::valid`) or the rectangle is off the screen (a caster outside the frustum): a
// function of the sphere and the Hi-Z alone, whichever pair asks.
float hidden_fraction(CullParams* params, float3 center, float radius, uint bias) {
  const HizFootprint f = hiz_footprint(params, center, radius, bias);
  if (!f.valid || !f.on_screen) return 0.0;
  float* hiz = (float*)params->hiz;
  uint hidden = 0;
  for (uint ty = f.ty0; ty <= f.ty1; ++ty) {
    for (uint tx = f.tx0; tx <= f.tx1; ++tx) {
      if (f.depth < hiz[f.base + ty * f.mip_w + tx]) ++hidden;
    }
  }
  const uint total = (f.tx1 - f.tx0 + 1) * (f.ty1 - f.ty0 + 1);
  return float(hidden) / float(total);
}

// **The occlusion term of a transition's thresholds** (gfx::CullParams::occluded_scale; R118): the
// factor `1 + k h` both thresholds of the transition whose sphere this is are multiplied by, h its
// hidden share. Only a transition the factor could decide reads the Hi-Z: one whose smaller ratio
// of projected error to threshold lies in (1 - fade, (1 + k)(1 + fade)]; below it the transition is
// accepted (split 0) at any factor of at least 1, and above it refused (split 1) at any factor of at
// most 1 + k. The skip is a function of the same inputs as the factor, so every pair that tests the
// transition skips it or reads it alike, and the cut stays one decision per transition.
void count_hidden(CullParams* params, uint word) {
  Atomic<uint>* counts = (Atomic<uint>*)params->hidden_counts;
  counts[word].add(1u);
}

float occluded_threshold_scale(CullParams* params, float4 sphere, float geometric, float coverage,
                               bool count) {
  const float k = params->occluded_scale;
  const float ratio =
      min(over_threshold(geometric, params->lod.y), over_threshold(coverage, params->foliage_px));
  if (!(ratio > 1.0 - params->fade) || ratio > (1.0 + k) * (1.0 + params->fade)) return 1.0;
  if (count) count_hidden(params, k_hidden_band);
  const uint bias = (params->hiz_flags >> k_cull_hiz_bias_shift) & 15u;
  return 1.0 + k * hidden_fraction(params, sphere.xyz, sphere.w, bias);
}

// A drawn pair into the debug counters (gfx::k_hidden_*): its bounding sphere's hidden share at the
// occlusion test's mip and one finer, binned by tenths, or its being unknown; and whether the term
// drew it where the thresholds alone would not have.
//
// And for a drawn pair at least half hidden, how far its parent transition is from being accepted —
// the most any factor on the thresholds could move it: at the root (no coarser level at all), within
// a factor of 2 of its threshold, of 5, or farther (`parent_ratio`, the smaller of its two projected
// errors over their plain thresholds).
void count_drawn(CullParams* params, float3 center, float radius, bool plain_drawn,
                 float parent_ratio) {
  Atomic<uint>* counts = (Atomic<uint>*)params->hidden_counts;
  bool known = false;
  if (params->hiz != 0) {
    const HizFootprint probe = hiz_footprint(params, center, radius, 0);
    known = probe.valid && probe.on_screen;
  }
  if (!known) {
    counts[k_hidden_undefined].add(1u);
  } else {
    const float h0 = hidden_fraction(params, center, radius, 0);
    const float h1 = hidden_fraction(params, center, radius, 1);
    counts[min(uint(h0 * 10.0), 10u)].add(1u);
    counts[k_hidden_bins + min(uint(h1 * 10.0), 10u)].add(1u);
    if (h0 >= 0.5) {
      const uint reach = parent_ratio >= k_terminal_error ? 0u
                         : parent_ratio <= 2.0            ? 1u
                         : parent_ratio <= 5.0            ? 2u
                                                          : 3u;
      counts[k_hidden_reach + reach].add(1u);
    }
  }
  if (!plain_drawn) counts[k_hidden_coarser].add(1u);
}

// meshoptimizer's cone test on the snorm8 packing (geometry::cluster_backfacing is the CPU
// reference): every triangle faces away when the direction from the camera to the apex lies
// within the cone. A cutoff of 1 marks a cluster without a usable cone. `apex` and `axis` are
// the cluster's, already moved into world space by the instance's transform.
bool backfacing(ClusterDesc cluster, float3 apex, float3 axis, float3 camera) {
  const float cutoff = float(int(cluster.cone) >> 24) / 127.0;
  if (cutoff >= 1.0) return false;
  const float3 to_apex = apex - camera;
  const float distance = length(to_apex);
  if (distance <= 1e-12) return false;
  return dot(to_apex * (1.0 / distance), axis) >= cutoff;
}

float3 cone_axis(ClusterDesc cluster) {
  return float3(int(cluster.cone << 24) >> 24, int(cluster.cone << 16) >> 24,
                int(cluster.cone << 8) >> 24) / 127.0;
}

// True when the sphere is inside one of the caster volumes, by the frustum test's rule: outside
// only when wholly outside one plane, or wholly outside the volume's reach (renderer's
// caster_volume.h, `caster_volume_contains_sphere`, is the same test on the CPU).
bool in_caster_volume(CullParams* params, float3 center, float radius) {
  for (uint v = 0; v < params->caster_volume_count; ++v) {
    bool inside = true;
    const uint count = params->caster_plane_counts[v];
    for (uint p = 0; p < count; ++p) {
      const float4 plane = params->caster_planes[v][p];
      if (dot(plane.xyz, center) + plane.w < -radius) {
        inside = false;
        break;
      }
    }
    const float4 reach = params->caster_reach[v];
    if (inside && reach.w >= 0.0 && length(center - reach.xyz) > reach.w + radius) inside = false;
    if (inside) return true;
  }
  return false;
}

// **The caster horizon** (renderer.md, "Shadows"; R94): a caster whose sphere is farther from the
// eye — the frame's origin — than `caster_horizon` casts nothing, and is counted in the second word
// of the view's software argument block, beside the casters' own count, which a frame with casters
// never dispatches.
bool beyond_caster_horizon(CullParams* params, float3 center, float radius) {
  if (!(params->caster_horizon > 0.0) || length(center) - radius <= params->caster_horizon) {
    return false;
  }
  Atomic<uint>* dropped = (Atomic<uint>*)(params->caster_count + 4);
  dropped->add(1);
  return true;
}

// **A run holds what a frame draws, not the scene's pairs** (W51-5; renderer.md, "The visible
// list's runs are sized by the frame"): `slot` was handed out by `count`; past the run's capacity
// the append takes it back and is counted, so the count ends at the capacity whatever order the
// threads came in — every slot under it is handed out once, and a thread that went over takes back
// only what it added — and every reader of the run, bounded by the count, reads only what was
// written. A capacity of 0 is no bound.
bool run_takes(CullParams* params, Atomic<uint>* count, uint slot) {
  if (params->run_capacity == 0 || slot < params->run_capacity) return true;
  count->add(0xffffffffu);
  if (params->run_drops != 0) ((Atomic<uint>*)params->run_drops)->add(1);
  return false;
}

// A hardware survivor's share of its run's indexed draw (gfx::VertexDrawHeader): its triangles are
// allocated under the cursor, its record says where they start, and vertex_expand.slang is given
// one workgroup for it. A survivor that does not fit is flagged instead, pulls the indexed draw's
// end back to where it would have started, and is drawn by the fallback — a region that runs out
// costs time, never a hole. Allocation is in atomic order, so everything allocated after the first
// survivor that did not fit did not fit either, and the survivors that did are one prefix.
void allocate_vertex_draw(uint64_t header_address, uint64_t records_address, uint slot,
                          uint instance, uint cluster, uint triangles) {
  uint* header = (uint*)header_address;
  Atomic<uint>* words = (Atomic<uint>*)header_address;
  const uint first = words[k_vertex_draw_cursor].add(triangles);
  const uint capacity = header[k_vertex_draw_capacity];
  const bool fits = first <= capacity && triangles <= capacity - first;
  uint4* records = (uint4*)records_address;
  records[slot] = uint4(instance, cluster, first, fits ? 0u : 1u);
  // The expansion's dispatch, workgroup `slot`, grown folded (T165; dispatch.slang).
  folded_append(words + k_vertex_draw_expand_groups, slot);
  if (!fits) {
    words[k_vertex_draw_fit_end].min(first);
    words[k_vertex_draw_fallback_instances].max(slot + 1u);
    words[k_vertex_draw_overflow].add(1u);
  }
}

// The pass for one pair. `vertex_draw` is a literal at both entry points below, so each is its own
// program: the vertex path's bookkeeping is compiled out of `cull_main` rather than branched
// around, because code in the survivor tail costs every thread of the dispatch and not only the
// survivors (measured on the RTX 5090: 2 µs on a 10 µs pass whatever the survivor count).
// Occlusion's two passes over a pair: pass 1 takes what was drawn last frame, pass 2 the rest.
[ForceInline]
bool pass_skips(CullParams* params, uint pair) {
  if (params->pass == 1) {
    uint* prev = (uint*)params->prev_flags;
    if (prev[pair] == 0) return true;
  } else if (params->pass == 2) {
    uint* flags = (uint*)params->flags;
    if (flags[pair] != 0) return true;  // drawn in pass 1
  }
  return false;
}

[ForceInline]
void cull_pair(uint pair, bool vertex_draw) {
  CullParams* params = (CullParams*)g_push.params;
  if (pair >= params->pair_count) return;
  if (pass_skips(params, pair)) return;

  InstanceDesc* instances = (InstanceDesc*)params->instances;
  // **The pair's instance from the pair table** (W6; renderer.md, "Instances that come and go"),
  // where the caller has one: one coalesced load, where the search over `first_pair` is a chain of
  // dependent loads, one a halving, that a hole paid in full before its instance said it held
  // nothing. A live pair's entry is always its own: every instance's pairs are written whenever
  // its slot is. A hole's entry is whatever it last held (pair_expand.slang never writes one) —
  // an instance past the table, or one whose pairs are elsewhere — and both are rejected below
  // without a cluster read: past the count here, and by `local` against the mesh's clusters after,
  // which no instance can pass for a pair that is not its own. 0 (a caller with no table, every
  // test of this module's own) searches, as the pass always did.
  uint instance_index;
  if (params->pairs != 0) {
    instance_index = ((uint2*)params->pairs)[pair].x;
    if (instance_index >= params->instance_count) return;
  } else {
    instance_index = instance_of_pair(instances, params->instance_count, pair);
  }
  cull_instance_pair(params, pair, instance_index, vertex_draw);
}

// **The pairs the keep drops whole** (G285; renderer.md, "The hand-off by distance";
// docs/experiments/sward-pairs-dropped-whole.md). A pair of a field instance the keep thins (a
// hand-off role or a thinned band) whose every part the pool pass would collapse to its root is
// triangles of no area to every reader — the rasterizers, the ray path, the casters — so it leaves
// the cut: no entry, no pool block, no cluster structure. The test is the pool pass's own keep
// with a slack towards keeping (field_rest.slang, `field_part_kept_within`), run over the
// cluster's vertices with what the pool pass reads — the deform record and the motion records it
// reads, the frame's eye (`from_eye`, from `CullParams::eye`, which is the field block's) and the
// hand-off's clock (`handoff_tick`, the field block's `push.w`) — in every view: the root's
// distance is from the frame's eye, never this view's camera. The two pipelines may round the keep
// a few ulps apart, so a part within the slack of being kept keeps its pair, and the pool decides
// it as it always did; a pair dropped here is one whose every part is clearly collapsed. A part
// whose record names no part of the table stays at rest in the pool pass, so it keeps the pair.
// Not on a cascade's run,
// which may draw an entry at its rest pose (deform_alloc.slang, `entry_need`), every part shown;
// the renderer sets `field_cut` on camera blocks only, and the test here says so again. Called
// behind the LOD selection (`cull_instance_pair`), so one test of the block's word and the
// instance's role and band for every other pair the cut selected.
bool field_pair_dropped(CullParams* params, InstanceDesc instance, uint instance_index,
                        ClusterDesc cluster, float3 from_eye) {
  if (params->field_cut == 0 || params->cascade != 0) return false;
  if (instance.deform == k_invalid_deform || !field_keep_applies(instance)) return false;
  if (params->field_deform == 0 || params->field_motion == 0) return false;
  const DeformDesc deform = ((DeformDesc*)params->field_deform)[instance.deform];
  if (!field_posed(deform)) return false;
  const uint seed = field_seed(instance);
  uint* motion = (uint*)params->field_motion;
  // A part's vertices lie together in a cluster and all read its root, so a run of one part is
  // asked once: the same part gives the same answer, and asking again would cost the same loads.
  uint last = 0xffffffffu;
  for (uint i = 0; i < cluster.vertex_count; ++i) {
    const uint part = motion[cluster.vertex_offset + i] & 0xffffu;
    if (part == last) continue;
    last = part;
    if (part >= deform.joint_count) return false;
    const float4 blade = ((float4*)deform.joints)[part];  // root xyz, length
    // G308: a paint block's share at the root, from the same pool the pool pass reads (the field
    // record's `weights`), so the keep here is the pool's.
    if (field_part_kept_within(instance, from_eye, params->handoff_tick, blade,
                               field_blade_hash(blade, seed), deform.weights, instance_index)) {
      return false;
    }
  }
  return true;
}

// Everything a pair's thread does once its instance is known: by the lookup above, or by the item
// it is a lane of (`cull_items_main`, below), which needs none.
[ForceInline]
void cull_instance_pair(CullParams* params, uint pair, uint instance_index, bool vertex_draw) {
  InstanceDesc* instances = (InstanceDesc*)params->instances;
  const InstanceDesc instance = instances[instance_index];
  // **The caster policy** (renderer.md, "The caster policy"; R95): an instance whose species casts
  // into the `n` nearest cascades alone (flags bits 2-4 hold n + 1; 0 is every cascade) is no
  // pair of a farther cascade's run, before anything about its cluster is read. Grass in the
  // nearest cascade only is what keeps a meadow's shadow from costing every cascade its blades.
  if (params->cascade != 0) {
    const uint nearest = (instance.flags & k_instance_cascade_mask) >> k_instance_cascade_shift;
    if (nearest != 0 && params->cascade >= nearest) return;
  }
  MeshDesc* meshes = (MeshDesc*)params->meshes;
  const MeshDesc mesh = meshes[instance.mesh];
  // A **hole** of a streamed world's pair space (docs/subsystems/renderer.md, "Instances that come
  // and go"): the slack a tile's block keeps past its instances' pairs, or a freed block, whose
  // instance slots are null instances of a mesh with no clusters. The search lands on the last
  // instance at or below the pair, and the pair is past that instance's clusters; the pair table's
  // stale entry names an instance whose pairs do not hold it (`local` past its clusters, or below
  // its first and wrapped). Either way it is rejected here, before anything about a cluster is
  // read. A scene read whole has no holes and never takes this branch.
  const uint local = pair - instance.first_pair;
  if (local >= mesh.cluster_count) return;
  const uint index = mesh.first_cluster + local;

  ClusterDesc* clusters = (ClusterDesc*)params->clusters;
  const ClusterDesc cluster = clusters[index];
  // Everything below is in the frame's space, whose origin is the eye (scene.slang): the instance's
  // translation from the eye once, and every point of it through `instance_point`.
  const float3 from_eye = instance_from_eye(instance, params->eye);
  const float3 center = instance_point(instance, from_eye, cluster.center);
  // A deformed instance's vertices leave their rest positions, so every sphere this pass tests is
  // inflated by the caller's bound on that displacement, in world units. It is zero for a rigid
  // instance, and adding zero to a float is exact, so nothing about the rigid path changes.
  // The same constant goes on the LOD spheres below, which is what keeps the cut crack-free: a
  // cluster's parent sphere is its children's own sphere, so one constant per instance still
  // leaves exactly one cluster per DAG path passing (docs/subsystems/renderer.md).
  float padding = instance.bounds_padding * instance.scale_max;
  // A **terrain level** (scene.slang, TerrainLevelDesc) takes its padding from the frame's table,
  // where it follows the fields as they move away from the rest heights the spheres were fit to,
  // and a cluster of it wholly inside the square the next finer level covers draws nothing the
  // picture keeps: every vertex of it would be moved onto the square's edge by the pool pass
  // (deform.slang's terrain stage). A level moves its vertices up and down only, so the test is on
  // the rest sphere's footprint, and it is the same test for every run and view.
  if (instance.terrain != 0 && params->terrain != 0) {
    TerrainLevelDesc* levels = (TerrainLevelDesc*)params->terrain;
    const TerrainLevelDesc level = levels[instance.terrain - 1];
    padding = max(padding, level.padding);
    // The hole is the scene grid's alone (`spacing_mm` 0; a world-lattice level's tiles leave out
    // what they leave out by their own geometry), in the grid's mesh space, which the grid at cell
    // zero shares with its cell's frame; the test takes the cluster there and not in the frame's
    // space, so it is the same test wherever the eye is.
    const float4 hole = level.hole;
    const float3 at = instance_cell_point(instance, cluster.center);
    const float footprint = cluster.radius * instance.scale_max;
    if (level.spacing_mm == 0 && hole.z > hole.x && at.x - footprint >= hole.x &&
        at.x + footprint <= hole.z && at.z - footprint >= hole.y && at.z + footprint <= hole.w) {
      return;
    }
  }
  const float radius = cluster.radius * instance.scale_max + padding;
  // **The hand-off by distance** (G136; renderer.md, "The hand-off by distance"): a patch placed as
  // its near and its far form draws each only on its side of the band, measured from this view's
  // eye — the camera's in a cascade's run too, which is where the LOD is measured from, so a
  // shadow is cast by the forms the picture draws. One compare a pair, against the sphere every
  // other test uses, and only for an instance with a role: a pair dropped here is one whose every
  // part the pool pass would collapse, so it changes no picture the pool pass draws.
  if ((instance.flags & k_instance_handoff_mask) != 0 &&
      handoff_outside(instance, length(center - params->camera.xyz), radius, params->handoff_tick)) {
    return;
  }

  // **A caster outside the frustum** (renderer.md, "Shadows"). The shadow rays meet only what the
  // frame builds, so a pair the frustum drops would stop casting into the view the moment its
  // cluster left it: a tree behind the camera threw no shadow forward, and an object walking out
  // of the picture had its shadow cut by the frustum's edge, cluster by cluster. With `casters`
  // set, such a pair is tested against the view's caster volumes — every point from which a ray
  // towards a shadowed light can reach the view — and inside one it is a caster, which goes on
  // through the cut and the page table below like any caster. A deformed instance is one too since
  // 2026-10-18 — a skinned character, a `--deform` mesh, and every terrain level: the caster run is
  // allocated pool blocks and deformed like a drawn run, and its CLAS records read them (an entry
  // the budget refused is built not at all, `clas_records.slang`). The padded sphere bounds it
  // here as it does a drawn pair.
  bool caster = false;
  if (params->lod.w > 0.0) {
    bool outside = false;
    for (uint p = 0; p < params->plane_count; ++p) {
      const float4 plane = params->planes[p];
      if (dot(plane.xyz, center) + plane.w < -radius) {
        outside = true;
        break;
      }
    }
    if (outside) {
      if (params->casters == 0 || params->caster_volume_count == 0 ||
          !in_caster_volume(params, center, radius)) {
        return;
      }
      caster = true;
    } else if (params->cascade != 0 && params->caster_volume_count != 0 &&
               !in_caster_volume(params, center, radius)) {
      // **A cascade's casters are only what can shadow the picture** (R49): inside the cascade's
      // box but outside every view's frustum swept towards the light (widened by the filter's
      // footprint), a pair shadows no pixel any view draws. A cascade run is never given volumes
      // unless that holds (renderer::fit_cascade_caster_volumes).
      return;
    }
  }
  // The cone is a promise about the **rest** triangles, moved by a transform that keeps angles, so
  // it is tested only where both hold. A non-uniform scale shears the cone open. A deformed
  // instance — skinned, morphed, or under `--deform` — draws every position out of the frame's
  // pool, and a turned joint can bring round a cluster whose rest-pose cone still says it faces
  // away: trusting that cone cuts a hole in the character where it faces the viewer. Its clusters
  // are therefore never cone-tested (docs/subsystems/geometry.md, "Normal cones"). It is checked
  // on the instance rather than on whether this frame gave the entry a pool block, because the
  // pool is allocated from this pass's own output.
  //
  // **Facing away from the camera is not facing away from a light.** The shadow rays trace the
  // structures this frame builds from the cull output, so a cluster dropped here also stops
  // casting: a card or a leaf seen from behind throws no shadow at all, and a floating box lit
  // from one side and seen from the other loses every shadow ray that enters by its bottom and
  // leaves by its lit side (docs/subsystems/geometry.md, "Normal cones"). With `casters` set the
  // pair is kept as a **shadow caster** instead: it takes every test below exactly as a drawn pair
  // does, so it is in the same cut at the same LOD, and it ends in a run of its own that no
  // rasterizer reads. A pair already kept as a caster outside the frustum needs no cone.
  if (!caster && params->cone_cull != 0 && (instance.flags & k_instance_uniform_scale) != 0 &&
      instance.deform == k_invalid_deform) {
    const float3 apex = instance_point(instance, from_eye, cluster.cone_apex);
    const float3 axis = normalize(instance_direction(instance, cone_axis(cluster)));
    if (backfacing(cluster, apex, axis, params->camera.xyz)) {
      if (params->casters == 0) return;
      caster = true;
    }
  }
  // A pair the picture could draw, of a near field instance with casters of its own (G269).
  const bool field_cast = !caster && params->casters != 0 && near_field_casts(params, instance, from_eye);
  // The page this cluster's payload is in. Streaming is only ever on together with LOD selection
  // (renderer::resolve_settings forces the cut on with it), because the fallback clause of the
  // drawing rule *is* the LOD test: without a cut there is nothing for a missing page to fall back
  // to.
  StreamParams* stream = (StreamParams*)params->streaming;
  uint page = 0;
  if (params->streaming != 0) {
    uint* page_of = (uint*)stream->page_of_cluster;
    page = page_of[index];
  }
  // The splits this pair keeps between (the cross-fade's; 0 and 1 outside every band).
  float split_own = 0.0;
  float split_parent = 1.0;
  // The occlusion term's debug counters (gfx::k_hidden_*), and whether the thresholds alone would
  // have drawn this pair, which only they read.
  const bool counting = params->hidden_counts != 0;
  bool plain_drawn = true;
  float parent_ratio = k_terminal_error;
  if (params->lod.z > 0.0) {
    ClusterLodDesc* lods = (ClusterLodDesc*)params->lods;
    const ClusterLodDesc lod = lods[index];
    // The coverage word (geometry::pack_lod_coverage), +inf in both halves for none.
    const uint cover = params->coverage != 0 ? ((uint*)params->coverage)[index] : 0x7C007C00u;
    // **A storm's padding is the culling's, not the cut's** (R206; renderer.md, "What a gale
    // builds"): a swaying instance's record holds the ladder's rung (W154-2), up to 7.6 times the
    // calm one in a gale, which every test above needs and which made the cut as fine as if every
    // tip were swung at the camera: at 20 m/s the forest's cut took 16 times the structures of a
    // light wind. The LOD spheres take at most the calm rung's padding (`sway_lod[mesh]`, the
    // larger of the mesh's calm sway bound and any caller's padding of its instances), so the cut
    // is the calm one in any wind and a step of the ladder moves no LOD. Still one constant per
    // instance on every LOD sphere, so the cut stays crack-free; `min` is exact, so at the calm
    // rung (and with no table: every frame whose ladder stands at it) the spheres are main's to the
    // bit. Only a mesh under `sway_lod_count` is read (R206-H1): a deformed instance of a mesh past
    // the table (a terrain ring's slot, a tile of the mesh room) keeps its whole padding, so no
    // instance can index past it, whatever mesh indices a scene names.
    float lod_padding = padding;
    if (params->sway_lod != 0 && instance.deform != k_invalid_deform &&
        instance.mesh < params->sway_lod_count) {
      lod_padding = min(padding, ((float*)params->sway_lod)[instance.mesh] * instance.scale_max);
    }
    const float4 own_sphere = float4(instance_point(instance, from_eye, lod.own.xyz),
                                     lod.own.w * instance.scale_max + lod_padding);
    const float4 parent_sphere = float4(instance_point(instance, from_eye, lod.parent.xyz),
                                        lod.parent.w * instance.scale_max + lod_padding);
    const float own_error = lod.own_error * instance.scale_max;
    const float parent_error = lod.parent_error * instance.scale_max;
    const float own = projected_error(own_sphere, own_error, params->camera.xyz, params->camera.w,
                                      params->lod.x);
    const float parent = projected_error(parent_sphere, parent_error, params->camera.xyz,
                                         params->camera.w, params->lod.x);
    const float own_cover_error = f16tof32(cover & 0xffffu);
    const float parent_cover_error = f16tof32(cover >> 16);
    const float own_cover = projected_error(own_sphere, own_cover_error * instance.scale_max,
                                            params->camera.xyz, params->camera.w, params->lod.x);
    const float parent_cover =
        projected_error(parent_sphere, parent_cover_error * instance.scale_max, params->camera.xyz,
                        params->camera.w, params->lod.x);
    // **The occlusion term** (renderer.md, "Occlusion-aware LOD"; R118): each transition's two
    // thresholds grow with its own sphere's hidden share, so a crown mostly behind nearer leaves
    // falls to a coarser cut — and past its DAG's root to its star — while what is in front keeps
    // its detail. Each factor is a function of its sphere alone (`occluded_threshold_scale`): the
    // finer side's parent test and the coarser side's own test read the same one, and the cut has no
    // hole. Off (factor 1, every threshold the same float) at `occluded_scale` 0, without a Hi-Z,
    // and on a cascade's block.
    float own_scale = 1.0;
    float parent_scale = 1.0;
    if (params->occluded_scale > 0.0 && params->hiz != 0 && params->cascade == 0) {
      own_scale = occluded_threshold_scale(params, own_sphere, own, own_cover, counting);
      parent_scale = occluded_threshold_scale(params, parent_sphere, parent, parent_cover, counting);
    }
    // `k_cull_hiz_term_foliage`: the factor moves the coverage threshold alone, so a transition with
    // no coverage error — a trunk's, the ground's — keeps its geometric threshold whatever is in
    // front of it, and only foliage (leaves, cards, the star) goes coarser behind nearer leaves.
    const bool foliage_only = (params->hiz_flags & k_cull_hiz_term_foliage) != 0;
    const float own_threshold = foliage_only ? params->lod.y : params->lod.y * own_scale;
    const float own_foliage = params->foliage_px * own_scale;
    const float parent_threshold = foliage_only ? params->lod.y : params->lod.y * parent_scale;
    const float parent_foliage = params->foliage_px * parent_scale;
    if (counting) {
      plain_drawn = transition_acceptable(own, own_cover, params->lod.y, params->foliage_px) &&
                    !transition_acceptable(parent, parent_cover, params->lod.y, params->foliage_px);
      parent_ratio = parent_error >= k_terminal_error
                         ? k_terminal_error
                         : min(over_threshold(parent, params->lod.y),
                               over_threshold(parent_cover, params->foliage_px));
    }
    // A cascade's block may also accept a transition by its texels (`cascade_accepts`, above) —
    // **except a terrain level's** (R132; renderer.md, "The ground takes the picture's cut in
    // every cascade"). The ground is the receiver under everything, and a receiver's own triangles
    // have to be in the map at the depth the resolve's receiver plane predicts: a coarser cluster
    // standing its error e off the ground puts it e / (N.L) deeper along the light, which the
    // half-texel bias covers only for a sun overhead. At 15:00 on the v29 ledge (34 degrees) a
    // tile's coarser clusters shadowed a 10 m patch of open ground; the camera's cut alone, as for
    // every receiver before R103, draws none of it.
    const bool by_texels = instance.terrain == 0;
    // **Nor, by its world error, a mesh that faces the sky everywhere** (S105; renderer.md, the
    // same section): the ground the scene's own grid builds standing still, a water body the pool
    // lifts, an imported ground or deck — receivers under everything, for which the half-texel
    // bias holds the texel cut's error only with the sun overhead, and on which the cut's error
    // shadowed whole lit triangles of sand and the swash's edge under a sun 53 degrees up. Measured
    // from the mesh at load (`renderer::sky_facing_meshes`), one word a mesh; a mesh past the
    // table keeps the cut. Its coverage half stays (a leaf lying on the ground keeps R103's
    // foliage lever); an opaque mesh has none. A property of the instance, so every cluster of
    // one transition reads the same answer and the cut keeps one cluster on every path.
    bool by_error = by_texels;
    if (by_error && params->sky_facing != 0 && instance.mesh < params->sky_facing_count) {
      by_error = ((uint*)params->sky_facing)[instance.mesh] == 0u;
    }
    const float own_texel_error = by_error ? own_error : k_terminal_error;
    const float parent_texel_error = by_error ? parent_error : k_terminal_error;
    const bool own_ok =
        transition_acceptable(own, own_cover, own_threshold, own_foliage) ||
        (by_texels &&
         cascade_accepts(params, own_texel_error, own_cover_error * instance.scale_max));
    const bool parent_ok =
        transition_acceptable(parent, parent_cover, parent_threshold, parent_foliage) ||
        (by_texels &&
         cascade_accepts(params, parent_texel_error, parent_cover_error * instance.scale_max));
    if (params->streaming == 0) {
      // The cross-fade, for a transition with a coverage error: both sides draw across the band and
      // each keeps the pixels between its splits (alpha_mask.slang, `fade_keeps`).
      // A cascade cut by its texels switches at once: its cut is its own, and the cascades share one
      // fade table per pair (the renderer passes it no fade; this keeps the rule whole if one did).
      const bool fade = params->fade > 0.0 && params->cascade_error_m == 0.0;
      const bool own_fading = fade && own_cover_error < k_terminal_error;
      const bool parent_fading = fade && parent_cover_error < k_terminal_error;
      bool drawn = own_ok && !parent_ok;
      if (own_fading || parent_fading) {
        const bool opaque = !pair_masked(params->masks, instance, index);
        split_own = fade_split(own, own_cover, own_fading, own_threshold, own_foliage,
                               params->fade, opaque);
        split_parent = fade_split(parent, parent_cover, parent_fading, parent_threshold,
                                  parent_foliage, params->fade, opaque);
        drawn = split_own < split_parent;
      }
      if (!drawn) {
        if (counting && plain_drawn) count_hidden(params, k_hidden_finer);
        // The near field's coarser cut (G269, `near_field_casts`): the picture's test or the world
        // error, on both sides of the transition, and switched at once (no fade band). With a
        // caster rung (G274, `caster_rung_error`): the rung's clusters cast where the world error
        // lies in [their own, their negated parent's), and a chain cluster under the rung casts
        // nothing once the error reaches it, so the rung stands in the chain's place between its
        // coarse level and the next; with no rung in the table the rung casts nothing.
        bool casts = false;
        if (field_cast) {
          const float rung = caster_rung_error(params, instance);
          const float error_m = params->raster.w;
          if (lod.parent_error < 0.0) {
            casts = rung > 0.0 && own_error <= error_m && error_m < -parent_error;
          } else {
            const bool under_rung = own_error < rung && rung <= error_m;
            casts = (own_ok || own_error <= error_m) && !parent_ok &&
                    !(parent_error <= error_m) && !under_rung;
          }
        }
        if (!casts) return;
        caster = true;
        split_own = 0.0;
        split_parent = 1.0;
      }
    } else {
      const float screen_px =
          projected_size(center, radius, params->camera.xyz, params->camera.w, params->lod.x);
      const float distance = sphere_distance(center, radius, params->camera.xyz, params->camera.w);
      if (!page_resident(stream, page)) {
        // A group with no coarser version has no parent to ask on its behalf, so it asks for
        // itself: without the coarsest level there is nothing to draw at all. In a scene whose
        // root pages are pinned this never fires — it is here because the CPU reference does it,
        // and the two have to agree on a residency a test made up.
        if (lod.parent_error >= k_terminal_error)
          request_page(params, stream, page, screen_px, distance);
        return;
      }
      if (parent_ok) return;  // the coarser version is good enough
      if (!own_ok) {
        // Too coarse for this view: refine into the children, unless their pages are not all
        // here, in which case this cluster is the best there is and the missing pages are asked
        // for. A level-0 cluster has no children and is simply not drawn, exactly as an
        // unstreamed cut would not draw it.
        ClusterChildren* children = (ClusterChildren*)stream->children;
        const ClusterChildren kids = children[index];
        if (run_resident(params, stream, kids.first_cluster, kids.cluster_count, true, screen_px,
                         distance)) {
          return;
        }
      }
    }
  }
  // **A pair whose every part the keep drops** (G285, `field_pair_dropped` above): the keep's test
  // part by part, where `handoff_outside` above is the sphere's. Here, behind the LOD selection, so
  // only the cut's own pairs pay its loop and not every level of a thinned instance's DAG; a
  // streamed scene's page requests above are made as they were without the cut, since a request
  // decides what the cut can select and moving the test before them would move the selection. The
  // dropped pair's page is marked read as a drawn pair's is below: the cut still selects it, and a
  // page nothing marked would go first and turn the selection back to its parent.
  if (field_pair_dropped(params, instance, instance_index, cluster, from_eye)) {
    if (params->streaming != 0) {
      uint* used = (uint*)stream->used;
      used[page] = 1u;
    }
    return;
  }
  // A Hi-Z that feeds the occlusion term alone (`k_cull_hiz_lod_only`: last frame's, on a path that
  // keeps every pair it does not draw as a caster) culls nothing.
  if (params->hiz != 0 && (params->hiz_flags & k_cull_hiz_lod_only) == 0 &&
      occluded(params, center, radius)) {
    return;
  }
  // The cut read this page: the CPU manager's LRU is only as good as this bit, because a page
  // nothing asks for and nothing draws out of is exactly the page that should go first.
  if (params->streaming != 0) {
    uint* used = (uint*)stream->used;
    used[page] = 1u;
  }
  // The cross-fade's table (alpha_mask.slang, `fade_keeps`): every pair this view draws or casts
  // with, its two splits and its instance's seed, read by the masked readers of this frame only.
  // A traced frame's views write one table, and two that keep a pair write it the same word, since
  // everything the splits come from is the frame's (`renderer::fade_table_address`, R438): a term
  // of a view's own here would let one view's ray read another view's answer. The seed is the
  // instance's placement (`fade_seed`, scene.slang), never `instance_index`, which follows the
  // order the instances arrived in (R170).
  // Under the accumulation the splits are turned with the phase (`fade_turn`): a pixel's threshold
  // then takes every 1/n of the ring over a cycle of n, so it is kept in its band's share of the
  // frames and the two levels blend; a pair outside every band keeps its "everything" as it is.
  if (params->masks.fade != 0) {
    uint2* fade = (uint2*)params->masks.fade;
    fade[pair] = uint2(turn_splits(pack_splits(split_own, split_parent), params->fade_turn),
                       fade_seed(instance));
  }
  // A caster is in the frame's ray tracing geometry and nowhere else. It is not drawn, so it is
  // not in the drawn-this-frame flags either — and a frame with casters has no second occlusion
  // pass to read them, because the ray tracing chain turns occlusion culling off.
  if (caster) {
    // Past the horizon a caster that passed every other test is counted instead of kept, so the
    // casters kept and the casters past it are the casters there would have been.
    if (beyond_caster_horizon(params, center, radius)) return;
    // An instance the policy keeps out of the ray tracing chain (`k_instance_untraced`) casts no
    // traced shadow, so it is no caster: the chain would build it only to have nothing trace it.
    // Unless it is a near field instance's coarser cut (G269), which its own record casts.
    if ((instance.flags & k_instance_untraced) != 0 && !field_cast) return;
    if (counting) count_hidden(params, k_hidden_casters);
    Atomic<uint>* count = (Atomic<uint>*)params->caster_count;
    const uint slot = count->add(1);
    if (!run_takes(params, count, slot)) return;
    uint2* casters = (uint2*)params->casters;
    casters[slot] = uint2(instance_index, index);
    return;
  }
  // Hardware or software rasterization: by projected size unless the mode forces one path.
  bool software = params->raster.y == 1.0;
  if (params->raster.y == 2.0) {
    const float distance = max(length(center - params->camera.xyz) - radius, params->camera.w);
    const float diameter_px = 2.0 * radius / distance * params->lod.x;
    software = diameter_px < params->raster.x;
    // **An alpha-tested pair is the hardware rasterizers' alone** (renderer.md, "Alpha-tested
    // geometry"): the software rasterizer writes the buffer from compute, a thread a triangle
    // walking its box, and testing a mask there is a UV interpolation and a texture fetch per
    // covered pixel with no quad to take a mip from. Only a pair that would have gone software pays
    // the two reads, and a frame with no masked material reads nothing (`masks.materials` 0).
    if (software && pair_masked(params->masks, instance, index)) software = false;
  }
  uint entry;
  if (software) {
    Atomic<uint>* count = (Atomic<uint>*)params->sw_args;
    const uint slot = count->add(1);
    if (!run_takes(params, count, slot)) return;
    uint2* visible = (uint2*)params->sw_visible;
    visible[slot] = uint2(instance_index, index);
    entry = params->sw_visible_base + slot;
  } else {
    Atomic<uint>* count = (Atomic<uint>*)(params->draw_args + uint64_t(params->count_index) * 4);
    const uint slot = count->add(1);
    if (!run_takes(params, count, slot)) return;
    uint2* visible = (uint2*)params->visible;
    visible[slot] = uint2(instance_index, index);
    entry = params->visible_base + slot;
    if (vertex_draw) {
      allocate_vertex_draw(params->vertex_draw, params->vertex_records, slot, instance_index,
                           index, cluster.triangle_count);
    }
  }
  // Counted drawn and flagged drawn this frame only once its append was taken (W51-5b): a pair a
  // full run turned away is not in the picture, so pass 2 asks for it again and the drawn and hidden
  // counters agree with what was drawn.
  if (counting) count_drawn(params, center, radius, plain_drawn, parent_ratio);
  if (params->pass != 0) {
    uint* flags = (uint*)params->flags;
    flags[pair] = 1;
  }
  // The slot is whichever the append handed out, so the entry's index is not a function of the
  // frame; the visibility id is the pair, which is, and this is the way back from it to the entry
  // (docs/subsystems/gfx.md, "The tie rule"). A pair is drawn at most once per view per frame —
  // pass 2 skips what pass 1 drew, the software and hardware runs split the survivors, a caster is
  // not drawn — so one word per pair per view is enough, and a word left over from an earlier
  // frame is never read: a pair under a pixel is one this frame drew, or (R435) one of a kept
  // structure the lists leave out, which is rigid, and only a deformed instance's word is read.
  if (params->pair_entries != 0) {
    uint* pair_entries = (uint*)params->pair_entries;
    pair_entries[pair] = entry;
  }
}

// Both entry points are folded dispatches (gfx::fold_dispatch, T160): a forest at the pair cap is
// 262,144 workgroups, four times the 65,535 a dimension Vulkan guarantees. `cull_pair` rejects the
// last row's overhang with the pair count.
[shader("compute")]
[numthreads(64, 1, 1)]
void cull_main(uint3 thread_id : SV_DispatchThreadID) {
  cull_pair(folded_thread(thread_id, 64), false);
}

// The vertex path's cull: the same pass, and every hardware survivor also gets its triangles in
// this run's indexed draw (gfx::VertexDrawHeader). Needs `count_index` = 1.
[shader("compute")]
[numthreads(64, 1, 1)]
void cull_vertex_main(uint3 thread_id : SV_DispatchThreadID) {
  cull_pair(folded_thread(thread_id, 64), true);
}

// ---- instances before their pairs (R16, R173; renderer.md, "The cull culls instances first") ----
//
// The pass over every pair spends a thread on each, and at a forest's 16.7 million pairs nearly all
// of them belong to an instance wholly outside the frustum: each finds its instance, reads it, its
// mesh and its cluster, moves the sphere and tests six planes and every caster volume, to learn
// what the instance's own sphere would have said. So a run first tests each instance's sphere —
// round every cluster of its mesh (`mesh_bounds_main`, below) — against the tests that reject a
// pair with no side effect, and gives the pair pass only the survivors' pairs, a workgroup a run
// of `k_cull_item_pairs`. Every test here is the pair's own on a sphere that holds the pair's, and
// each is monotone in the sphere — a sphere inside another passes whatever the outer one passes —
// so an instance rejected here has no pair the pair pass would have kept: the cut, the casters,
// the flags and the picture are the pass over pairs' own. The planes are (a plane's distance to a
// point of the inner sphere is at least the outer one's least). The Hi-Z test is because both
// halves are: the footprint of the inner sphere's cube lies inside the outer one's, read at a mip
// no finer, whose texels hold the farthest of their children, so the outer footprint's farthest
// depth is no nearer than the inner one's; and the depth compared is the sphere's least
// (`sphere_nearest_depth`), which the inner sphere's cannot be nearer than. Until R173's fix it
// was the depth of the point nearest the eye in distance, which off the view's axis lies deeper
// than a small sphere's inside it, and the pass could drop a pair the pair pass drew (review
// finding A1; renderer.md, "The cull culls instances first").

// Mirrors gfx::k_cull_item_pairs.
static const uint k_cull_item_pairs = 32u;

// Whether any pair of instance `i` can survive this run: `k_cull_kept`, else `k_cull_hidden` when
// the Hi-Z alone rejected it, else `k_cull_rejected`. Every test before the Hi-Z reads only what a
// view's two occlusion blocks share — the instance, its mesh's sphere, the eye, the planes, the
// caster volumes and the policy — so an instance pass 1 rejected before the Hi-Z, pass 2 rejects
// with the same arithmetic (R188 stage 2, `append_retest` below).
uint instance_verdict(CullParams* params, uint i) {
  InstanceDesc* instances = (InstanceDesc*)params->instances;
  const InstanceDesc instance = instances[i];
  MeshDesc* meshes = (MeshDesc*)params->meshes;
  if (meshes[instance.mesh].cluster_count == 0) return k_cull_rejected;  // a hole's null instance
  if (params->cascade != 0) {  // the caster policy, as `cull_instance_pair` applies it
    const uint nearest = (instance.flags & k_instance_cascade_mask) >> k_instance_cascade_shift;
    if (nearest != 0 && params->cascade >= nearest) return k_cull_rejected;
  }
  const float4 bound = ((float4*)params->mesh_bounds)[instance.mesh];
  float padding = instance.bounds_padding * instance.scale_max;
  if (instance.terrain != 0 && params->terrain != 0) {
    TerrainLevelDesc* levels = (TerrainLevelDesc*)params->terrain;
    padding = max(padding, levels[instance.terrain - 1].padding);
  }
  const float3 from_eye = instance_from_eye(instance, params->eye);
  const float3 center = instance_point(instance, from_eye, bound.xyz);
  // The sphere holds every cluster's moved sphere exactly (a linear map stretches no distance by
  // more than its largest axis scale); the slack covers what rounding `instance_point` does to the
  // centres on either side, a few ulps of their distance from the eye.
  const float radius =
      bound.w * instance.scale_max * 1.0001 + padding + length(center) * 1.0e-5 + 1.0e-4;
  if (params->lod.w > 0.0) {
    bool outside = false;
    for (uint p = 0; p < params->plane_count; ++p) {
      const float4 plane = params->planes[p];
      if (dot(plane.xyz, center) + plane.w < -radius) {
        outside = true;
        break;
      }
    }
    if (outside) {
      if (params->casters == 0 || params->caster_volume_count == 0 ||
          !in_caster_volume(params, center, radius)) {
        return k_cull_rejected;
      }
    } else if (params->cascade != 0 && params->caster_volume_count != 0 &&
               !in_caster_volume(params, center, radius)) {
      return k_cull_rejected;
    }
  }
  // Hidden whole behind last frame's or pass 1's depth: not where an occluded pair still asks for
  // its pages (streaming, which asks before it tests) or is counted (the term's debug counters).
  if (params->hiz != 0 && (params->hiz_flags & k_cull_hiz_lod_only) == 0 &&
      params->streaming == 0 && params->hidden_counts == 0 && occluded(params, center, radius)) {
    return k_cull_hidden;
  }
  return k_cull_kept;
}

bool instance_may_survive(CullParams* params, uint i) {
  return instance_verdict(params, i) == k_cull_kept;
}

// **The second pass retests the first's survivors and Hi-Z rejections alone** (R188 stage 2;
// docs/experiments/instance-hierarchy.md, "Stages 0 and 2 as written"). A view's two occlusion
// blocks are copies but for the pass, their outputs and the Hi-Z's contents, so a test before the
// Hi-Z gives pass 2 what it gave pass 1: pass 1 lists every id it kept or rejected by the Hi-Z
// alone (`listed`), one atomic a wave, and pass 2 reads its ids from that list. Every lane of the
// wave calls it. A culled set changes only if an unlisted id would have survived pass 2, which
// needs a test before the Hi-Z to answer differently for the same inputs; the instance pass (or
// the node pass) stays as conservative as before, so the pair pass still decides every pair.
void append_retest(CullParams* params, uint id, bool listed) {
  const uint total = WaveActiveCountBits(listed);
  if (total == 0u) return;
  const uint before = WavePrefixCountBits(listed);
  uint base = 0u;
  if (WaveIsFirstLane()) {
    Atomic<uint>* count = (Atomic<uint>*)params->retest;
    base = count->add(total);
  }
  base = WaveReadLaneFirst(base) + before;
  if (listed) ((uint*)(params->retest + 8u))[base] = id;
}

// Thread `t`'s id in a pass 2 that reads the list, or `t` itself; ~0 past the list's end.
uint retest_id(CullParams* params, uint t) {
  if (params->retest == 0 || params->pass != 2) return t;
  return t < ((uint*)params->retest)[0] ? ((uint*)(params->retest + 8u))[t] : 0xffffffffu;
}

// One thread an instance (or, in a pass 2 that reads the list, a listed instance); a survivor
// appends one item a run of k_cull_item_pairs of its clusters, one atomic a wave. With nodes the
// node pass keeps the list and this entry point is not run.
[shader("compute")]
[numthreads(64, 1, 1)]
void cull_instances_main(uint3 thread_id : SV_DispatchThreadID) {
  CullParams* params = (CullParams*)g_push.params;
  const uint i = retest_id(params, folded_thread(thread_id, 64));
  const uint verdict =
      i < params->instance_count ? instance_verdict(params, i) : k_cull_rejected;
  if (params->retest != 0 && params->pass == 1) {
    append_retest(params, i, verdict != k_cull_rejected);
  }
  append_instance_items(params, i, verdict == k_cull_kept);
}

// A surviving instance's items, a run of k_cull_item_pairs of its clusters, one atomic a wave. Every
// lane of the wave calls it. With `k_cull_census` the wave's survivors are added to the pad word
// behind the run's count (R188 stage 0).
//
// **An instance whose structure is kept appends none in a traced frame** (R435; renderer.md, "A
// kept structure's instance leaves the traced lists"): the top level names its mesh's static
// structure whatever this pass says, the records pass drops its entries, and a hit on it names its
// own cluster, so no pass that makes the picture reads an entry of it. The record is in hand for
// the mesh, so the test adds no load. The census still counts it a survivor.
void append_instance_items(CullParams* params, uint i, bool survives) {
  if ((params->cull_flags & k_cull_census) != 0u) {
    const uint kept = WaveActiveCountBits(survives);
    if (WaveIsFirstLane() && kept != 0u) ((Atomic<uint>*)(params->items + 4u))->add(kept);
  }
  uint n = 0;
  if (survives) {
    InstanceDesc* instances = (InstanceDesc*)params->instances;
    MeshDesc* meshes = (MeshDesc*)params->meshes;
    const uint clusters = meshes[instances[i].mesh].cluster_count;
    n = (clusters + k_cull_item_pairs - 1u) / k_cull_item_pairs;
    if (k_kept_unlisted && (params->cull_flags & k_cull_kept_unlisted) != 0u &&
        (instances[i].flags & k_instance_static_rt) != 0u) {
      n = 0u;
    }
  }
  const uint total = WaveActiveSum(n);
  if (total == 0u) return;
  const uint before = WavePrefixSum(n);
  uint base = 0u;
  if (WaveIsFirstLane()) {
    Atomic<uint>* count = (Atomic<uint>*)params->items;
    base = count->add(total);
  }
  base = WaveReadLaneFirst(base) + before;
  uint2* items = (uint2*)(params->items + 8u);
  for (uint k = 0u; k < n; ++k) items[base + k] = uint2(i, k * k_cull_item_pairs);
}

// One workgroup an item, a lane a pair: exactly `cull_pair` for it, with its instance known.
[ForceInline]
void cull_item(uint3 group_id, uint lane, bool vertex_draw) {
  CullParams* params = (CullParams*)g_push.params;
  const uint item_index = folded_group(group_id);
  if (item_index >= ((uint*)params->items)[0]) return;  // the folded dispatch's overhang
  const uint2 item = ((uint2*)(params->items + 8u))[item_index];
  InstanceDesc* instances = (InstanceDesc*)params->instances;
  MeshDesc* meshes = (MeshDesc*)params->meshes;
  const uint local = item.y + lane;
  if (local >= meshes[instances[item.x].mesh].cluster_count) return;
  const uint pair = instances[item.x].first_pair + local;
  if (pass_skips(params, pair)) return;
  cull_instance_pair(params, pair, item.x, vertex_draw);
}

[shader("compute")]
[numthreads(32, 1, 1)]
void cull_items_main(uint3 group_id : SV_GroupID, uint3 lane : SV_GroupThreadID) {
  cull_item(group_id, lane.x, false);
}

[shader("compute")]
[numthreads(32, 1, 1)]
void cull_items_vertex_main(uint3 group_id : SV_GroupID, uint3 lane : SV_GroupThreadID) {
  cull_item(group_id, lane.x, true);
}

// **A sphere round every cluster of a mesh**, in mesh space (`CullParams::mesh_bounds`), which the
// instance pass tests: a workgroup a mesh, dispatched over exactly the meshes; the box of the
// clusters' spheres, its centre, and the farthest sphere's reach from it. A mesh with no cluster
// gets a negative radius, which nothing reads (its instances are rejected by their cluster count).
// Run by the renderer on a frame that writes the mesh table, and at the first.
groupshared float3 g_bound_lo[64];
groupshared float3 g_bound_hi[64];
groupshared float g_bound_r[64];

[shader("compute")]
[numthreads(64, 1, 1)]
void mesh_bounds_main(uint3 group_id : SV_GroupID, uint3 lane3 : SV_GroupThreadID) {
  CullParams* params = (CullParams*)g_push.params;
  const uint m = folded_group(group_id);
  const uint lane = lane3.x;
  const MeshDesc mesh = ((MeshDesc*)params->meshes)[m];
  ClusterDesc* clusters = (ClusterDesc*)params->clusters;
  float3 lo = float3(1.0e30, 1.0e30, 1.0e30);
  float3 hi = float3(-1.0e30, -1.0e30, -1.0e30);
  for (uint k = lane; k < mesh.cluster_count; k += 64u) {
    const ClusterDesc c = clusters[mesh.first_cluster + k];
    lo = min(lo, c.center - c.radius);
    hi = max(hi, c.center + c.radius);
  }
  g_bound_lo[lane] = lo;
  g_bound_hi[lane] = hi;
  GroupMemoryBarrierWithGroupSync();
  for (uint s = 32u; s > 0u; s >>= 1u) {
    if (lane < s) {
      g_bound_lo[lane] = min(g_bound_lo[lane], g_bound_lo[lane + s]);
      g_bound_hi[lane] = max(g_bound_hi[lane], g_bound_hi[lane + s]);
    }
    GroupMemoryBarrierWithGroupSync();
  }
  const float3 center = 0.5 * (g_bound_lo[0] + g_bound_hi[0]);
  float r = 0.0;
  for (uint k = lane; k < mesh.cluster_count; k += 64u) {
    const ClusterDesc c = clusters[mesh.first_cluster + k];
    r = max(r, length(c.center - center) + c.radius);
  }
  g_bound_r[lane] = r;
  GroupMemoryBarrierWithGroupSync();
  for (uint s = 32u; s > 0u; s >>= 1u) {
    if (lane < s) g_bound_r[lane] = max(g_bound_r[lane], g_bound_r[lane + s]);
    GroupMemoryBarrierWithGroupSync();
  }
  if (lane == 0u) {
    float4* bounds = (float4*)params->mesh_bounds;
    bounds[m] = mesh.cluster_count == 0u ? float4(0.0, 0.0, 0.0, -1.0)
                                         : float4(center, g_bound_r[0] * 1.0001);
  }
}

// ---- nodes before instances (R188 stage 1; renderer.md, "Nodes before instances") -----------------
//
// A level above the instance pass, as the design stages it (docs/experiments/instance-hierarchy.md):
// a **node** is up to 64 consecutive slots of one block of the layout, and its sphere holds every
// live instance's tested sphere. The sphere is measured here, on the GPU, from the instances the
// table holds — never handed over by a world — so it is the instance pass's own arithmetic that it
// holds. In the anchor's cell frame lane i takes `c'_i`, its instance's sphere centre, and
// `r0_i = bound.w × s × 1.0001 + padding_i + 1e-4` (the instance's own padding, not its terrain
// level's, which moves with the frame); the node stores `m`, the centre of the box of those spheres,
// and `R = max_i(|c'_i − m| + r0_i) × (1 + 1e-5) + 1e-4`. The node pass tests `R + |c_m| × 2e-5`
// round `c_m`, the centre moved into the eye's frame as an instance's translation is
// (`node_from_eye`), plus the level's padding when the frame has a terrain table. **Why it holds
// each instance's**: the instance pass tests `r_i = r0_i − 1e-4 + |c_i| × 1e-5 + 1e-4` round `c_i`
// (`instance_may_survive`; its padding the larger of the instance's and its level's, which the sum
// of the two bounds). With `|c_i| ≤ |c_m| + |c_i − c_m|` and `|c_i − c_m| + r0_i ≤ R`, the
// distance-dependent slack `|c_i| × 1e-5` is at most `(|c_m| + R) × 1e-5`, which the factor on `R`
// and the first 1e-5 of `|c_m|` cover; the second 1e-5 of `|c_m|` covers rounding the node's centre
// into the eye's frame where the instance's was rounded separately (a few ulps of `|c_m|`), and the
// last 1e-4 the reduction's own rounding. Each test of the instance pass is monotone in the sphere
// (above), so a node rejected here holds no instance the instance pass would have kept: the culled
// set, and every picture, is the instance pass's own. The guard (`cull_node_guard_main`) checks the
// containment on every frame it runs.

// Where point `p`, stored in the frame of `cell`'s corner, is from the frame's eye: what
// `instance_from_eye` does for an instance whose translation is `p`.
float3 node_from_eye(int3 cell, float3 p, FrameEye eye) {
  return float3(relative_axis(cell.x, p.x, eye.cell.x, eye.local.x, eye.residual.x),
                relative_axis(cell.y, p.y, eye.cell.y, eye.local.y, eye.residual.y),
                relative_axis(cell.z, p.z, eye.cell.z, eye.local.z, eye.residual.z));
}

// The node's sphere in the eye's frame: `center` and the radius it is tested with.
void node_sphere(CullParams* params, CullNodeDesc node, out float3 center, out float radius) {
  InstanceDesc* instances = (InstanceDesc*)params->instances;
  center = node_from_eye(instances[node.anchor].cell, node.sphere.xyz, params->eye);
  radius = node.sphere.w + length(center) * 2.0e-5;
  if (node.terrain != 0u && params->terrain != 0) {
    TerrainLevelDesc* levels = (TerrainLevelDesc*)params->terrain;
    radius += levels[node.terrain - 1u].padding;
  }
}

// Whether any instance of a node can survive this run: the instance pass's tests, in its order, on
// the node's sphere, with its verdicts (`instance_verdict`). A node of mixed terrain levels is never
// culled.
uint node_verdict(CullParams* params, CullNodeDesc node) {
  if (((node.span >> 8) & 0xffu) == 0u) return k_cull_rejected;  // nothing live: holes, a free id
  if (node.terrain == k_cull_node_mixed_terrain) return k_cull_kept;
  if (params->cascade != 0) {  // the caster policy, by the node's largest
    const uint nearest = (node.span >> 16) & 0xffu;
    if (nearest != 0 && params->cascade >= nearest) return k_cull_rejected;
  }
  float3 center;
  float radius;
  node_sphere(params, node, center, radius);
  if (params->lod.w > 0.0) {
    bool outside = false;
    for (uint p = 0; p < params->plane_count; ++p) {
      const float4 plane = params->planes[p];
      if (dot(plane.xyz, center) + plane.w < -radius) {
        outside = true;
        break;
      }
    }
    if (outside) {
      if (params->casters == 0 || params->caster_volume_count == 0 ||
          !in_caster_volume(params, center, radius)) {
        return k_cull_rejected;
      }
    } else if (params->cascade != 0 && params->caster_volume_count != 0 &&
               !in_caster_volume(params, center, radius)) {
      return k_cull_rejected;
    }
  }
  if (params->hiz != 0 && (params->hiz_flags & k_cull_hiz_lod_only) == 0 &&
      params->streaming == 0 && params->hidden_counts == 0 && occluded(params, center, radius)) {
    return k_cull_hidden;
  }
  return k_cull_kept;
}

// **The node pass**: one thread a node of the frame's table (or, in a pass 2 that reads the list,
// a node pass 1 listed: R188 stage 2, `append_retest` above); a survivor appends its id, one atomic
// a wave.
[shader("compute")]
[numthreads(64, 1, 1)]
void cull_nodes_main(uint3 thread_id : SV_DispatchThreadID) {
  CullParams* params = (CullParams*)g_push.params;
  const uint n = retest_id(params, folded_thread(thread_id, 64));
  const uint verdict = n < params->node_count
                           ? node_verdict(params, ((CullNodeDesc*)params->nodes)[n])
                           : k_cull_rejected;
  if (params->retest != 0 && params->pass == 1) {
    append_retest(params, n, verdict != k_cull_rejected);
  }
  const bool keep = verdict == k_cull_kept;
  const uint total = WaveActiveCountBits(keep);
  if (total == 0u) return;
  const uint before = WavePrefixCountBits(keep);
  uint base = 0u;
  if (WaveIsFirstLane()) {
    Atomic<uint>* count = (Atomic<uint>*)params->node_items;
    base = count->add(total);
  }
  base = WaveReadLaneFirst(base) + before;
  if (keep) ((uint*)(params->node_items + 8u))[base] = n;
}

// **The instance pass from node items**: a workgroup a surviving node, a lane a slot, exactly what
// `cull_instances_main` does for it.
[shader("compute")]
[numthreads(64, 1, 1)]
void cull_node_instances_main(uint3 group_id : SV_GroupID, uint3 lane : SV_GroupThreadID) {
  CullParams* params = (CullParams*)g_push.params;
  const uint k = folded_group(group_id);
  if (k >= ((uint*)params->node_items)[0]) return;  // the folded dispatch's overhang
  const uint n = ((uint*)(params->node_items + 8u))[k];
  const CullNodeDesc node = ((CullNodeDesc*)params->nodes)[n];
  const uint i = node.first_slot + lane.x;
  const bool tested = lane.x < (node.span & 0xffu) && i < params->instance_count;
  // The census (R188 stage 0): the slots this run's instance pass tested, behind its node count.
  if ((params->cull_flags & k_cull_census) != 0u) {
    const uint slots = WaveActiveCountBits(tested);
    if (WaveIsFirstLane() && slots != 0u) ((Atomic<uint>*)(params->node_items + 4u))->add(slots);
  }
  append_instance_items(params, i, tested && instance_may_survive(params, i));
}

// **The measure**: a workgroup a listed node, a lane a slot. The anchor is the first live slot; the
// sphere is the box of the live instances' spheres in its cell's frame, its centre and the farthest
// reach (the derivation above); the live count, the largest cascade policy and the terrain level
// come from the same instances. A node with nothing live is written with a negative radius and a
// live count of 0, which the node pass rejects first.
groupshared uint g_node_anchor;
groupshared uint g_node_live;
groupshared uint g_node_cascade;
groupshared uint g_node_every;
groupshared uint g_node_terrain_lo;
groupshared uint g_node_terrain_hi;

[shader("compute")]
[numthreads(64, 1, 1)]
void cull_node_measure_main(uint3 group_id : SV_GroupID, uint3 lane3 : SV_GroupThreadID) {
  CullParams* params = (CullParams*)g_push.params;
  const uint e = folded_group(group_id);
  if (e >= ((uint*)params->node_list)[0]) return;  // the folded dispatch's overhang
  const uint4 entry = ((uint4*)(params->node_list + 16u))[e];
  const uint lane = lane3.x;
  const uint slot = entry.y + lane;
  InstanceDesc* instances = (InstanceDesc*)params->instances;
  MeshDesc* meshes = (MeshDesc*)params->meshes;
  if (lane == 0u) {
    g_node_anchor = 0xffffffffu;
    g_node_live = 0u;
    g_node_cascade = 0u;
    g_node_every = 0u;
    g_node_terrain_lo = 0xffffffffu;
    g_node_terrain_hi = 0u;
  }
  GroupMemoryBarrierWithGroupSync();
  InstanceDesc instance;
  bool live = false;
  if (lane < entry.z && slot < params->instance_count) {
    instance = instances[slot];
    live = meshes[instance.mesh].cluster_count != 0u;
  }
  if (live) {
    InterlockedMin(g_node_anchor, lane);
    InterlockedAdd(g_node_live, 1u);
    const uint nearest = (instance.flags & k_instance_cascade_mask) >> k_instance_cascade_shift;
    InterlockedMax(g_node_cascade, nearest);
    if (nearest == 0u) InterlockedOr(g_node_every, 1u);
    InterlockedMin(g_node_terrain_lo, instance.terrain);
    InterlockedMax(g_node_terrain_hi, instance.terrain);
  }
  GroupMemoryBarrierWithGroupSync();
  float3 center = float3(0.0, 0.0, 0.0);
  float reach = 0.0;
  const uint anchor = g_node_anchor;
  if (live) {
    const int3 cell = instances[entry.y + anchor].cell;
    const float4 bound = ((float4*)params->mesh_bounds)[instance.mesh];
    const float3 from_anchor =
        float3(relative_axis(instance.cell.x, instance.rows[0].w, cell.x, 0.0, 0.0),
               relative_axis(instance.cell.y, instance.rows[1].w, cell.y, 0.0, 0.0),
               relative_axis(instance.cell.z, instance.rows[2].w, cell.z, 0.0, 0.0));
    center = instance_point(instance, from_anchor, bound.xyz);
    reach = bound.w * instance.scale_max * 1.0001 + instance.bounds_padding * instance.scale_max +
            1.0e-4;
  }
  g_bound_lo[lane] = live ? center - reach : float3(1.0e30, 1.0e30, 1.0e30);
  g_bound_hi[lane] = live ? center + reach : float3(-1.0e30, -1.0e30, -1.0e30);
  GroupMemoryBarrierWithGroupSync();
  for (uint s = 32u; s > 0u; s >>= 1u) {
    if (lane < s) {
      g_bound_lo[lane] = min(g_bound_lo[lane], g_bound_lo[lane + s]);
      g_bound_hi[lane] = max(g_bound_hi[lane], g_bound_hi[lane + s]);
    }
    GroupMemoryBarrierWithGroupSync();
  }
  const float3 m = 0.5 * (g_bound_lo[0] + g_bound_hi[0]);
  g_bound_r[lane] = live ? length(center - m) + reach : 0.0;
  GroupMemoryBarrierWithGroupSync();
  for (uint s = 32u; s > 0u; s >>= 1u) {
    if (lane < s) g_bound_r[lane] = max(g_bound_r[lane], g_bound_r[lane + s]);
    GroupMemoryBarrierWithGroupSync();
  }
  if (lane == 0u) {
    const uint count = g_node_live;
    CullNodeDesc node;
    node.first_slot = entry.y;
    node.anchor = count == 0u ? entry.y : entry.y + anchor;
    node.sphere = count == 0u ? float4(0.0, 0.0, 0.0, -1.0)
                              : float4(m, g_bound_r[0] * (1.0 + 1.0e-5) + 1.0e-4);
    const uint cascade = g_node_every != 0u ? 0u : g_node_cascade;
    node.span = min(entry.z, k_cull_node_slots) | (count << 8) | (cascade << 16);
    node.terrain = count == 0u ? 0u
                   : g_node_terrain_lo == g_node_terrain_hi ? g_node_terrain_lo
                                                            : k_cull_node_mixed_terrain;
    ((CullNodeDesc*)params->nodes)[entry.x] = node;
  }
}

// **The guard** (debug builds and the GPU tests, `renderer.cull.node_guard`): a workgroup a node of
// the table, a lane a slot; each live instance's sphere as the instance pass tests it and its
// node's as the node pass does, in the eye's frame. `node_guard[0]` counts an instance its node
// does not hold — outside the sphere, under another terrain level, or casting into a cascade its
// node's policy rejects — and `node_guard[1]` the instances checked. A missed re-measure, the fault
// class the nodes add, is then a failing count on every frame that has one rather than a lost
// instance.
[shader("compute")]
[numthreads(64, 1, 1)]
void cull_node_guard_main(uint3 group_id : SV_GroupID, uint3 lane : SV_GroupThreadID) {
  CullParams* params = (CullParams*)g_push.params;
  const uint n = folded_group(group_id);
  if (n >= params->node_count) return;
  const CullNodeDesc node = ((CullNodeDesc*)params->nodes)[n];
  const uint i = node.first_slot + lane.x;
  if (lane.x >= (node.span & 0xffu) || i >= params->instance_count) return;
  InstanceDesc* instances = (InstanceDesc*)params->instances;
  MeshDesc* meshes = (MeshDesc*)params->meshes;
  const InstanceDesc instance = instances[i];
  if (meshes[instance.mesh].cluster_count == 0u) return;
  Atomic<uint>* guard = (Atomic<uint>*)params->node_guard;
  guard[1].add(1u);
  bool held = ((node.span >> 8) & 0xffu) != 0u;
  if (held && node.terrain != k_cull_node_mixed_terrain) {
    const float4 bound = ((float4*)params->mesh_bounds)[instance.mesh];
    float padding = instance.bounds_padding * instance.scale_max;
    if (instance.terrain != 0 && params->terrain != 0) {
      TerrainLevelDesc* levels = (TerrainLevelDesc*)params->terrain;
      padding = max(padding, levels[instance.terrain - 1].padding);
    }
    const float3 from_eye = instance_from_eye(instance, params->eye);
    const float3 c = instance_point(instance, from_eye, bound.xyz);
    const float r = bound.w * instance.scale_max * 1.0001 + padding + length(c) * 1.0e-5 + 1.0e-4;
    float3 center;
    float radius;
    node_sphere(params, node, center, radius);
    const uint nearest = (instance.flags & k_instance_cascade_mask) >> k_instance_cascade_shift;
    const uint policy = (node.span >> 16) & 0xffu;
    held = length(c - center) + r <= radius && instance.terrain == node.terrain &&
           (policy == 0u || (nearest != 0u && nearest <= policy));
  }
  if (!held) guard[0].add(1u);
}

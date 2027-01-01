#pragma once

// The GPU-resident scene (docs/plan/04-renderer.md §4.2) and the passes that consume it: the
// cluster culling and LOD selection pass (shaders/cluster_cull.slang), the two rasterizers'
// shared push block, the visibility resolve, and the Hi-Z pyramid used by two-pass occlusion
// culling (shaders/hiz_build.slang). The RHI stays ignorant of the geometry module: the passes
// read cluster and LOD descriptors through device addresses whose layouts geometry pins with
// size tables, and these structs only carry cameras, frustums, transforms, and addresses.
//
// **The scene is instances of meshes.** Every mesh of a scene lives in one set of global buffers
// (clusters, LOD, triangles, attributes, quantized positions) with the offsets baked into each
// `geometry::ClusterDesc`; a `MeshDesc` says which range of clusters a mesh owns and which
// 16-bit grid its positions are on, and an `InstanceDesc` places one mesh in the world. The unit
// of culling is the **pair** (instance, cluster): instance i owns `pair_count` of them starting
// at `InstanceDesc::first_pair`, a prefix sum over the instances in order, so the cull dispatch
// covers `CullParams::pair_count` threads and thread t finds its instance by binary search.
// Survivors append a `uint2 {instance, cluster}` to the visible list, and the rasterizers read
// `visible[i]` to get the instance and the cluster. The visibility buffer's id is not the entry but
// the scene's pair, `pair << 8 | triangle` (docs/subsystems/gfx.md, "The tie rule"), and the
// resolve gets from a pair back to its entry through `CullParams::pair_entries`.
//
//     CullParams params{};
//     set_frustum(params, frustum_from_view_proj(view_proj));
//     params.view_proj = view_proj;
//     params.camera = Vec4(eye, znear);
//     params.lod = Vec4(proj_scale, threshold_px, 1.0f, 1.0f);
//     params.cone_cull = 1;  // unless the mesh is two-sided
//     params.instances = instances.address;  // InstanceDesc[instance_count]
//     params.meshes = meshes.address;        // MeshDesc[]
//     params.instance_count = n; params.pair_count = total;
//     ...write to a host-visible buffer, push its address, dispatch cull_group_count(pairs)...
//     commands.draw_mesh_tasks_indirect(draw_args.buffer, 0, 1, sizeof(u32) * 3);
//
// Before the dispatch, `draw_args` (and `sw_args`) must hold {0, 1, 1}: the pass counts
// survivors into x. For occlusion culling, `hiz` points at a pyramid laid out by hiz_layout(),
// `pass` is 1 then 2 within a frame, and `flags`/`prev_flags` ping-pong between frames; both are
// indexed by pair, so both are `pair_count` words long.
//
// **With more than one view** (a `renderer::ViewSet`, docs/plan/04-renderer.md §4.6) the pass runs
// once per view with that view's frustum, Hi-Z and LOD threshold, and every one of these buffers
// carries a slice per view: the visible list is laid out **run-major** — run r of view v starts at
// entry `(r * views + v) * pair_count` — the argument blocks are `k_draw_args_bytes` apart, and
// `flags`/`prev_flags` point at the view's own `pair_count` words. Run-major is what makes the
// first run of every view one contiguous range, which is the range the ray tracing chain builds
// its union from; for a single view the layout is the same three runs it has always been.

#include <core/base/types.h>
#include <core/math/math.h>
#include <core/math/world.h>

#include <bit>
#include <cmath>
#include <cstddef>

namespace engine::gfx {

inline constexpr u32 k_hiz_max_mips = 16;  // enough for 32768 x 32768

// ---- the frame's origin (ADR-0053, docs/subsystems/gfx.md "The frame's origin") ---------------
//
// **The GPU never holds or computes an absolute world position.** A frame has one origin, its
// reference eye, and every position a pass computes is relative to it: an instance's translation
// is `relative(cell, eye)` (`instance_from_eye` in shaders/scene.slang, `engine::relative` in
// core/math/world.h, operation for operation), a view's matrix is its rotation and projection
// plus at most the view's own small offset from the frame's eye, and a light, a shadow cascade and
// the ground's detail frame are rebased onto it on the CPU in f64. `FrameEye` is that origin as
// the passes read it: a `WorldEye` laid out in three 16-byte rows so that it reads the same under
// any of the layouts a shader may give a struct, with the three spare words left zero.
//
// **All zero is the world's origin.** A frame whose eye is the origin reads every instance at its
// stored position (to the bit, for a translation a float32 holds), which is what the passes' own
// tests near the origin build with, and what a null `ClusterDrawParams::eye` means.
struct FrameEye {
  Vec3i cell;
  // Flags, 0 everywhere but a `CullParams::eye`. `k_eye_mask_tables`: the block carries the
  // scene's mask tables right after it (`CullParams::masks`), what a rasterizer reads through
  // `ClusterDrawParams::eye` to know the frame has alpha-tested clusters (renderer.md,
  // "Alpha-tested geometry"). `k_eye_software_count`: the block is a view's, whose `sw_args` the
  // software rasterizer reads its run's count through to bound its folded dispatch (T165).
  u32 masks = 0;
  Vec3 local;
  f32 pad1 = 0.0f;
  Vec3 residual;
  f32 pad2 = 0.0f;
  constexpr bool operator==(const FrameEye&) const = default;
};
static_assert(sizeof(FrameEye) == 48);

constexpr FrameEye frame_eye(const WorldEye& eye) noexcept {
  FrameEye out;
  out.cell = eye.cell;
  out.local = eye.local;
  out.residual = eye.residual;
  return out;
}
constexpr WorldEye world_eye(const FrameEye& eye) noexcept {
  return WorldEye{eye.cell, eye.local, eye.residual};
}

// **Geometry streaming** (docs/plan/04-renderer.md §4.3 step 3 and §4.9, geometry/cluster_pages.h).
// The addresses the cull pass needs to run `geometry::select_lod_streaming`'s rule on the GPU and
// to tell the CPU what it could not draw. Everything here is scene-sized or page-sized; none of it
// is screen-sized, so one block serves every view of a frame.
//
// `CullParams::streaming` is null for a scene that is uploaded whole, and the pass then runs
// exactly the instructions it ran before streaming existed — which is what keeps every picture of
// a non-streamed scene byte-identical.
//
// The three feedback arrays are the GPU half of §4.9's request queue. `requests` is a bounded
// array of `geometry::PageRequest` (12 bytes: page, screen pixels, distance) appended under the
// atomic in `request_count`; `request_mask` deduplicates, one word per page, so a page a thousand
// clusters want costs one entry and one atomic exchange rather than a thousand; and `used` is the
// "the cut read this page this frame" bit that makes the CPU manager's LRU mean something. All
// three are cleared by the frame's reset pass and copied back to the host one frame slot later,
// so nothing in the frame path ever waits on the device.
struct StreamParams {
  u64 pages = 0;            // geometry::ClusterPageDesc[page_count]
  u64 page_of_cluster = 0;  // u32 per cluster of the scene
  u64 children = 0;         // geometry::ClusterChildren (two u32) per cluster
  u64 residency = 0;        // u32 per page: non-zero while the page's payload is in a pool slot
  u64 used = 0;             // u32 per page, written by the cut: the LRU's "touched this frame"
  u64 requests = 0;         // geometry::PageRequest[CullParams::max_requests]
  u64 request_count = 0;    // u32: the atomic the requests are appended under
  u64 request_mask = 0;     // u32 per page: one request per page per frame
};
static_assert(sizeof(StreamParams) == 64);

// One indirect argument block, and the stride between two views' blocks in one buffer. Four u32
// covers both shapes the cull pass fills — `{groups, 1, 1}` for `draw_mesh_tasks_indirect` and
// `{vertex_count, instance_count, 0, 0}` for `draw_indirect` — and keeps every view's block
// 16-byte aligned. `clas_records.slang` mirrors the number, because it reads each view's count
// word out of one buffer (docs/plan/04-renderer.md §4.6).
inline constexpr u32 k_draw_args_bytes = 16;

// The run of the visible list the shadow casters go in (`CullParams::casters`): the software
// rasterizer's, because a frame that builds ray tracing geometry never fills it — the chain needs
// `hw`, `vertex` or `rt`, and none of them splits clusters off to the software rasterizer. Run r of
// view v starts at entry `(r * views + v) * pair_count`, so the casters of view v start at
// `(k_caster_run * views + v) * pair_count` and their visible indices never collide with a drawn
// entry's. `clas_records.slang` mirrors the number, because it builds that run beside run 0.
inline constexpr u32 k_caster_run = 2;

// The off-frustum casters' volumes (`CullParams::caster_planes`): a frustum swept towards a
// directional light is at most its six planes, a plane through each of the at most six edges of its
// silhouette, and one cap; a point light's hull at most five kept planes and six through the light.
// Five volumes: the key light's and up to four point lights' (renderer.md, "Shadows").
inline constexpr u32 k_caster_volume_planes = 13;
inline constexpr u32 k_max_caster_volumes = 5;

// **The mask tables** (renderer.md, "Alpha-tested geometry"): what a pass needs to tell an
// alpha-tested cluster from an opaque one and to test its mask — the material of a pair is
// `materials[cluster_materials[cluster] + instance.material_base]`, masked when its flags carry
// `k_material_alpha_mask`, and the UV of a vertex is `attributes[vertex]`'s. Mirrored as
// `MaskTables` in scene.slang.
struct MaskTables {
  u64 materials = 0;          // ResolveMaterial[]
  u64 cluster_materials = 0;  // u32 per cluster of the scene
  u64 attributes = 0;         // geometry::VertexAttributes[] parallel to the vertices
  // **The cross-fade's table** (renderer.md, "The cross-fade"; R91): this block's, one `u32x2` per
  // pair — the drawn pair's two splits as unorm16 (own low, parent high) and the hash's seed, its
  // instance's `fade_seed` (scene.slang: its placement within its cell, never its index, R170) —
  // written by the cull pass for every pair it draws or keeps as a caster, and read
  // by every masked reader (the rasterizers' masked variants, the cascades' masked depth, the ray
  // loops) to keep a pixel only where its hash falls between the splits (`fade_keeps`,
  // alpha_mask.slang). 0 in a frame with no fade, and then nothing reads it.
  u64 fade = 0;
};
static_assert(sizeof(MaskTables) == 32);

// Mirrors CullParams in cluster_cull.slang. 1904 bytes.
//
// **Everything here is in the frame's space** (`eye`, above): the planes come from a
// view-projection built with the frame's eye at the origin, `camera.xyz` is where this view's eye
// is in that space (zero for every view the renderer draws today, which all share the frame's eye),
// and the pass moves each instance into it with `instance_from_eye`. A test that leaves `eye` zero
// works in the world's own coordinates, which is the frame whose eye is the origin.
struct CullParams {
  Vec4 planes[6];         // inward-facing, normalized
  Vec4 camera;            // xyz this view's eye in the frame's space, w = znear
  Vec4 lod;               // x = proj_scale (cot(fov_y/2) * viewport_height / 2), y = threshold_px,
                          // z = LOD selection enabled, w = frustum culling enabled
  Vec4 raster;            // x = projected cluster diameter (px) below which a cluster is software
                          // rasterized, y = mode (k_raster_*); z and w: G269's near
                          // field casters (cluster_cull.slang, `near_field_casts`): a
                          // field-kind instance nearer the eye than z metres keeps a
                          // caster cut of its own at a world error up to w metres; 0 none
  u32 cluster_count = 0;  // the global cluster array; the dispatch covers pair_count instead
  u32 plane_count = 0;
  u32 count_index = 0;  // which u32 of draw_args counts hardware survivors: 0 for mesh-task
                        // groups {count, 1, 1}, 1 for draw_indirect {verts, count, 0, 0}
  u32 cone_cull = 0;    // 1: backface-cull clusters by their normal cone (ClusterDesc::cone), on
                        // rigid instances of uniform scale only (InstanceDesc)
  u64 clusters = 0;     // geometry::ClusterDesc[]
  u64 lods = 0;         // geometry::ClusterLodDesc[]
  u64 visible = 0;      // u32x2[]: {instance, cluster} of the hardware survivors. Every draw of a
                        // frame appends to its own run of one list, so this is the run's address
                        // and the draw's ClusterDrawParams::visible_offset is the run's index.
  u64 draw_args = 0;    // u32[3] = {survivors, 1, 1} for draw_mesh_tasks_indirect
  u64 sw_visible = 0;   // u32x2[]: the software-rasterized survivors, in their own run
  u64 sw_args = 0;      // u32[3] = {survivors, 1, 1} for dispatch_indirect
  // Occlusion culling; hiz == 0 disables it.
  Mat4 view_proj;
  u64 hiz = 0;         // f32[] pyramid from hiz_layout()
  u64 prev_flags = 0;  // u32[pair_count]: drawn last frame
  u64 flags = 0;       // u32[pair_count]: drawn this frame (cleared before pass 1)
  u32 hiz_width = 0;
  u32 hiz_height = 0;
  u32 hiz_mips = 0;
  u32 pass = 0;  // 0 single pass, 1 last frame's visible set, 2 the rest
  u32 hiz_offsets[k_hiz_max_mips] = {};
  // The scene.
  u64 instances = 0;  // InstanceDesc[instance_count], in order of first_pair
  u64 meshes = 0;     // MeshDesc[], indexed by InstanceDesc::mesh
  u32 instance_count = 0;
  u32 pair_count = 0;  // the prefix sum: one thread per (instance, cluster) pair
  // Streaming; 0 runs the pass exactly as it ran before pages existed.
  u64 streaming = 0;     // StreamParams*
  u32 page_count = 0;    // the scene's page table, which bounds every page index below
  u32 max_requests = 0;  // the request buffer's capacity; the atomic is clamped to it
  // **Shadow casters** (docs/subsystems/geometry.md, "Normal cones", and renderer.md, "Shadows").
  // A pair the cone test alone rejected faces away from the camera, not from the light, so with
  // `casters` set it is not dropped: it goes on through the frustum's, the cut's and the page
  // table's tests like any other pair, and a survivor is appended here instead of to `visible`.
  // Nothing draws this run; the ray tracing chain builds it into the frame's acceleration
  // structures beside the drawn one, so a shadow is cast by the geometry at the picture's own LOD
  // whichever way it faces. 0 drops such a pair, which is what the pass always did. A pair outside
  // the frustum and inside one of the caster volumes (`caster_planes`, below) is a caster too.
  u64 casters = 0;       // u32x2[]: {instance, cluster}, a run of its own
  u64 caster_count = 0;  // u32: the atomic the run is appended under
  // **The vertex path's indexed draw** (`VertexDrawHeader`, below): this run's header, which the
  // `cull_vertex_main` entry point allocates each hardware survivor's triangles under, and its
  // records, where it writes the survivor's `VertexDrawRecord`. Only that entry point reads them;
  // `cull_main` never does.
  u64 vertex_draw = 0;     // VertexDrawHeader
  u64 vertex_records = 0;  // VertexDrawRecord[pair_count]
  // **The way back from a pixel to the entry** (docs/subsystems/gfx.md, "The tie rule"). The
  // visibility id carries the scene's pair, not the visible entry, so that a depth tie is settled
  // by the scene's order rather than by which thread reached the append first; the resolve then
  // needs the entry the pair was drawn as this frame, for its {instance, cluster} and a deformed
  // instance's pool block. The cull pass writes it here, one word per pair of this view, for every
  // pair it draws: `visible_base + slot` for the hardware run and `sw_visible_base + slot` for the
  // software one, the entry's index in the whole list. 0 writes nothing.
  u64 pair_entries = 0;     // u32[pair_count], this view's
  u32 visible_base = 0;     // the whole list's index of `visible[0]`
  u32 sw_visible_base = 0;  // and of `sw_visible[0]`
  // **Terrain levels** (`TerrainLevelDesc`): the frame's table, which an instance with
  // `InstanceDesc::terrain` names. A cluster of a level whose sphere lies wholly inside the level's
  // `hole` is dropped — the next finer level draws that ground. 0 tests nothing.
  u64 terrain = 0;
  // **Coverage errors** (geometry.md, "Two errors"; R91): one `geometry::pack_lod_coverage` word
  // per cluster of the scene, or 0 for none. With it the cut's test is `geometry::lod_selects`'
  // with coverage — a transition is acceptable when its geometric error projects to `lod.y` or
  // under, or its coverage error to `foliage_px` or under — and a cluster with no coverage
  // (`k_lod_no_coverage`) takes the one-threshold test bit for bit. Read only with LOD selection
  // on.
  u64 coverage = 0;
  // The frame's origin (`FrameEye`): every instance is moved into its space before any test.
  // `ClusterDrawParams::eye` points the rasterizers at this field of the view's own block.
  FrameEye eye;
  // **Alpha-tested materials** (`MaskTables`; renderer.md, "Alpha-tested geometry"): right after
  // the eye, so a rasterizer that reads the eye through `ClusterDrawParams::eye` reaches them too
  // when `eye.masks` says they are there. All zero, and `eye.masks` 0, in a frame with no masked
  // material, and then no pass reads a word of it.
  MaskTables masks;
  // **Shadow casters outside the frustum** (renderer.md, "Shadows"; the renderer's
  // caster_volume.h fits them). With `casters` set, a pair the frustum test rejects is tested
  // against these convex volumes — the view's frustum swept towards the key light, and the hull of
  // the frustum and each shadowed point light — and one inside any of them is a caster: it takes
  // the cut and the page table like a drawn pair and goes to the caster run — a deformed instance's
  // too since 2026-10-18, because the caster run is given pool blocks and deformed like a drawn
  // run (its refused entries are built not at all). Volume v is `caster_plane_counts[v]`
  // inward planes, `dot(n, p) + w >= 0` inside, in the frame's space, and inside the sphere
  // `caster_reach[v]` (xyz centre, w radius; w < 0 none). `caster_volume_count` 0 drops the pair
  // as the pass always did, and the pass reads none of this unless the frustum test failed.
  Vec4 caster_planes[k_max_caster_volumes][k_caster_volume_planes] = {};
  Vec4 caster_reach[k_max_caster_volumes] = {};
  u32 caster_plane_counts[k_max_caster_volumes] = {};
  u32 caster_volume_count = 0;
  // The coverage errors' threshold in pixels (`RenderSettings::foliage_px`), and the cross-fade's
  // half band as a fraction of the threshold (`RenderSettings::lod_fade`; 0 switches at once). The
  // fade is only for a transition with a coverage error and only without streaming, and it writes
  // `masks.fade`; an opaque pair of such a transition switches at (1 - fade) of the threshold, so
  // its masked replacement is whole before it goes (`geometry::lod_fade_split`).
  f32 foliage_px = 0.0f;
  f32 fade = 0.0f;
  // **The caster horizon** (renderer.md, "Shadows"; `RenderSettings::rt_caster_horizon`, R94): a
  // shadow caster — cone-culled or outside the frustum — whose sphere lies farther than this from
  // the eye is not kept, and is counted instead in the second word of the view's software argument
  // block (`caster_count + 4`), which a frame with casters never dispatches. 0 keeps every caster.
  f32 caster_horizon = 0.0f;
  // **The occlusion term of the LOD threshold** (renderer.md, "Occlusion-aware LOD"; R118): with a
  // Hi-Z (`hiz`) and LOD selection on, a transition's thresholds — `lod.y` and `foliage_px` — are
  // multiplied by `1 + occluded_scale * h`, where h is the share of the transition's own sphere's
  // screen rectangle that the Hi-Z says is wholly in front of the sphere's nearest point
  // (`k_hidden_*`, below). A function of the sphere alone, so the two clusters that test one
  // transition — the finer side as its parent, the coarser as its own — still agree, and the cut
  // has no hole; it may draw two levels over each other where a parent's sphere is more hidden than
  // its child's by more than the errors grow (renderer.md says how often). 0 is off, and then every
  // threshold is the same float and the cut the one it was, bit for bit. A cascade's block never
  // applies it. `geometry::lod_selects` with two scales is the same rule on the CPU.
  f32 occluded_scale = 0.0f;
  // The term's debug counters (`k_hidden_words` u32 per view, `renderer.lod.occluded_histogram`):
  // the hidden share of every drawn pair's bounding sphere, binned, and what the term changed. 0
  // counts nothing.
  u64 hidden_counts = 0;
  // **Which cascade this block culls for** (R95): 0 a camera run, c + 1 the sun's cascade c, which
  // keeps out an instance whose caster policy names fewer nearest cascades
  // (`k_instance_cascade_mask`).
  u32 cascade = 0;
  // **A cascade's own texel** (renderer.md, "Cascaded shadow maps", R103): on a cascade's block,
  // the world-space error (`cascade_error_m`) and coverage error (`cascade_cover_m`) its texels
  // accept. A transition is then acceptable when the camera's test accepts it **or** its error,
  // times the instance's `scale_max`, is at most `cascade_error_m` (its coverage error at most
  // `cascade_cover_m`): the camera's rule with a second, orthographic threshold, so the cascade
  // draws the coarser of the picture's cut and its texels' cut, never a finer one than the picture.
  // An orthographic error does not depend on where the observer is, so no sphere enters it. 0 on a
  // camera run, and on a cascade that takes the camera's cut alone (`renderer.shadow.texel_lod`
  // false). They took two of the three pad words; the block is still 1,744 bytes.
  f32 cascade_error_m = 0.0f;
  f32 cascade_cover_m = 0.0f;
  // `k_cull_hiz_*` (R118): bit 0, the Hi-Z feeds the occlusion term only and culls nothing — a
  // frame with no two-pass occlusion culling (the ray path, ray-traced shadows), whose Hi-Z is last
  // frame's and whose occluded pairs must stay, drawn or casting; bit 1, the term moves the foliage
  // threshold alone; bits 4-7, how many mips finer than the occlusion test's the term's footprint
  // is read at. The term and its counters took the
  // last four pad words; the block is still 1,744 bytes.
  u32 hiz_flags = 0;
  // **The hand-off's clock** (G136; `k_instance_handoff_mask`): the frame count an instance's
  // load-in stamp is compared with, modulo 2^22. A far-form instance within
  // `k_handoff_ramp_frames` of its stamp is not dropped short of its band, so the cards it replaced
  // stay drawn while the near form fades in. It took the block to 1,760 bytes.
  u32 handoff_tick = 0;
  // **The surfaces that face the sky take the picture's cut in every cascade** (S105; renderer.md,
  // "The ground takes the picture's cut in every cascade"): on a cascade's block cut by its texels,
  // one u32 per mesh, `sky_facing_count` of them, non-zero where every cluster of the mesh faces
  // the sky (`renderer::sky_facing_meshes`). An instance of such a mesh takes the camera's test
  // alone, as a terrain level does; a mesh past the count, or 0 here, keeps the texel cut. They
  // took the last three pad words; the block is still 1,760 bytes.
  u32 sky_facing_count = 0;
  u64 sky_facing = 0;
  // **The scene's pair table** (W6; renderer.md, "Instances that come and go"): u32x2
  // {instance, cluster} per pair, `pair_count` of them, the inverse of `pair_of` that the resolve
  // reads a pixel's pair through. With it a pair finds its instance in one load instead of the
  // binary search over `first_pair`, and a hole of a streamed world's pair space — whose entry is
  // stale, never written — is rejected without the search: by an instance index past
  // `instance_count`, or by an instance whose clusters do not reach the pair. The table must hold
  // every live pair's own entry; a hole's may hold anything. 0 searches.
  u64 pairs = 0;
  // **Instances culled before their pairs** (R16, R173; renderer.md, "The cull culls instances
  // first"): `cull_instances_main` runs one thread an instance over this block, tests the sphere
  // round its mesh's every cluster (`mesh_bounds`, a float4 per mesh in mesh space, written by
  // `mesh_bounds_main`) against what rejects a pair with no side effect — the frustum and the
  // caster volumes, the caster policy, the Hi-Z where nothing is counted or streamed — and appends
  // a survivor's clusters to `items` — a u32 count and a pad word, then u32x2 {instance, first
  // local cluster}, one a run of `k_cull_item_pairs` — and `cull_items_main` then runs one
  // workgroup an item, dispatched through `item_args` (the count folded by fold_args.slang). A pair
  // it reaches runs exactly what `cull_main` runs for it, with its instance known and no lookup.
  // `items` 0 is the pass over every pair, as before.
  u64 items = 0;
  u64 item_args = 0;  // DispatchIndirectArgs: the items' folded dispatch
  u64 mesh_bounds = 0;
  // **The cross-fade turned with the phase** (R158 leg 3; renderer.md, "Sampling over time: the
  // accumulation"): what the pass turns a fading pair's two splits by on the hash's ring of 65535
  // before it writes them to `masks.fade` (cluster_cull.slang, `turn_splits`), so that over a cycle
  // of n offsets a pixel's threshold takes n evenly spaced places and the accumulation blends the
  // two levels. 0, every frame drawn without the accumulation, writes the splits as they are. It
  // opens a 16-byte row of its own after R173's fields, so the block is 1,808 bytes, a whole number
  // of the float4 rows the GPU reads it as.
  u32 fade_turn = 0;
  // **Nodes before instances** (R188 stage 1; renderer.md, "Nodes before instances", behind
  // `renderer.cull.nodes`): a level above the instance pass. `nodes` is the frame's node table,
  // `node_count` `CullNodeDesc`s, each up to `k_cull_node_slots` consecutive slots of one block of
  // the layout with a sphere round every instance's tested sphere, measured on the GPU
  // (`cull_node_measure_main`, from `node_list`: a u32 count, three pad words, then
  // `CullNodeListEntry`s). `cull_nodes_main` runs one thread a node over this block with the
  // instance pass's own tests on the node's sphere and appends the survivors to `node_items` — a
  // u32 count and a pad word, then a u32 node id each — and `cull_node_instances_main` runs the
  // instance pass over their slots alone, a workgroup a node. `node_guard`, when set, is two u32s
  // the guard pass (`cull_node_guard_main`) counts into: instances not inside their node's sphere,
  // and instances checked. `nodes` 0 is the instance pass over every instance, as before.
  u32 node_count = 0;
  u64 nodes = 0;
  u64 node_items = 0;
  u64 node_list = 0;
  u64 node_guard = 0;
  // **A run holds what a frame draws, not the scene's pairs** (W51-5; renderer.md, "The visible
  // list's runs are sized by the frame"): the entries this run of the visible list has room for. An
  // append past it is dropped, counted at `run_drops` (a u32 the frame zeroes), and takes nothing:
  // the run's count stays at the capacity, which every reader of the run is bounded by. 0 is no
  // bound — a run as long as the pairs, as every caller that sets nothing has had. Written on the
  // same base as R188's nodes, which had taken the pad words after `fade_turn` first: the batch 71
  // stack appended them after the nodes, in R188's pad word and a row of their own, so the block is
  // 1,856 bytes, a whole number of float4 rows, and every field before them keeps its offset.
  u32 run_capacity = 0;
  // The floats `sway_lod` holds (R206-H1): the cull reads `sway_lod[mesh]` only for a mesh under
  // it, and a deformed instance of any mesh past it — a terrain ring's slot, a tile of the mesh
  // room — keeps its whole padding, so no instance can index past the table. In the pad word after
  // `run_capacity`, so the block's size and every other offset are unchanged.
  u32 sway_lod_count = 0;
  u64 run_drops = 0;
  // **A storm's padding is the culling's, not the cut's** (R206; renderer.md, "What a gale
  // builds"): a float per mesh, the most padding (mesh-space metres) a deformed instance of it
  // takes on its LOD spheres — a swaying mesh's calm sway bound, or more where a caller padded one
  // of its instances more, and +inf for every other mesh under `sway_lod_count` — while every other
  // test takes the whole `InstanceDesc::bounds_padding`. 0 is none, the LOD spheres taking the
  // whole padding as before; it took the block's last pad word, so the size is unchanged.
  u64 sway_lod = 0;
  // **The pairs the keep drops whole** (G285; renderer.md, "The hand-off by distance";
  // cluster_cull.slang, `field_pair_dropped`): with `field_cut` 1, a pair of a field instance the
  // hand-off's keep thins (a role, or a band the density share or an edge thins) leaves the cut
  // when the keep drops every part its cluster holds. The test is the pool pass's keep with a
  // slack towards keeping (field_rest.slang, `field_part_kept_within`: the two pipelines may round
  // it a few ulps apart) over the cluster's vertices, reading the frame's deform
  // records (`field_deform`, the table the pool pass reads, `DeformDesc[]`) and the meshes' motion
  // records (`field_motion`, a u32 per scene vertex, part | fraction << 16), at `eye` and
  // `handoff_tick`, which are the field block's eye and clock. Such a pair is triangles of no area
  // to every reader, so the cut changes no picture. The renderer sets it on a camera view's blocks
  // in a frame whose pool pass poses the field (`SceneRenderer::field_cut`), never on a cascade's,
  // which may draw an entry at its rest pose. 0 in any of the three drops nothing. Appended in two
  // rows of their own, to 1,888 bytes then, and every field before them keeps its offset.
  u64 field_deform = 0;
  u64 field_motion = 0;
  u32 field_cut = 0;
  // **R188 stages 0 and 2** (docs/experiments/instance-hierarchy.md, "Stages 0 and 2 as written"),
  // in the three pad words behind `field_cut`, so every other offset is unchanged.
  // `cull_flags` (`k_cull_census`): the instance pass adds its survivors to the pad word of its
  // run's `items`, and the instance pass from node items the slots it tested to the pad word of its
  // run's `node_items`, for the census the renderer reads back; 0 writes neither, as before.
  // `retest`, set only on a camera view's two occlusion blocks (both the same list): a u32 count, a
  // pad word, then u32 ids. Pass 1 appends to it every instance (with `nodes` 0) or node it did
  // not reject by a test pass 2 repeats with the same inputs — its survivors and its Hi-Z
  // rejections — and pass 2 tests the listed ids alone, through a dispatch folded from the count.
  // 0, and every cascade's and single pass's block, tests every instance or node, as before.
  u32 cull_flags = 0;
  u64 retest = 0;
  // **The near field's caster rungs** (G274; cluster_cull.slang, `near_field_casts`): a float per
  // mesh under `caster_rung_count`, the mesh-space error of its caster rung (the clusters
  // `geometry::lod_caster_only` names), 0 for a mesh with none. With `raster.w` at or past a
  // mesh's (times the instance's largest scale), a near field instance of it casts that rung and
  // none of its chain's levels under it, until `raster.w` reaches the rung's parent error and the
  // chain's next level takes over. Read only beside `raster.z`; 0 in either reads nothing. A row
  // of their own behind R188's two words (a u32, a pad word, a u64: both rows were written for
  // `field_cut`'s pad words, and R188 has them), so the block is 1,904 bytes and every other
  // offset is unchanged.
  u32 caster_rung_count = 0;
  u64 caster_rungs = 0;
};
static_assert(sizeof(CullParams) == 1904);
static_assert(offsetof(CullParams, cull_flags) == 1876);
static_assert(offsetof(CullParams, retest) == 1880);
inline constexpr u32 k_cull_census = 1u;
// The specialization constant of `renderer.cull.kept_unlisted` (R435; renderer.md, "A kept
// structure's instance leaves the traced lists"), on `cull_instances_main` and
// `cull_node_instances_main`: an instance flagged `k_instance_static_rt` appends no items to any
// run of the pipeline. Only for a renderer that traces its primary rays: a rasterizer, a cascade's
// too, draws from those entries. False, the default, is the shader as it was.
inline constexpr u32 k_spec_kept_unlisted = 435u;
// What a run's instance or node test said (cluster_cull.slang, `instance_verdict`): rejected by a
// test whose inputs the two occlusion passes of a view share, rejected by the Hi-Z alone, or kept.
inline constexpr u32 k_cull_rejected = 0u;
inline constexpr u32 k_cull_hidden = 1u;
inline constexpr u32 k_cull_kept = 2u;
static_assert(offsetof(CullParams, sky_facing) == 1752);
static_assert(offsetof(CullParams, pairs) == 1760);
static_assert(offsetof(CullParams, items) == 1768);
static_assert(offsetof(CullParams, mesh_bounds) == 1784);
static_assert(offsetof(CullParams, fade_turn) == 1792);
static_assert(offsetof(CullParams, node_count) == 1796);
static_assert(offsetof(CullParams, nodes) == 1800);
static_assert(offsetof(CullParams, node_items) == 1808);
static_assert(offsetof(CullParams, node_list) == 1816);
static_assert(offsetof(CullParams, node_guard) == 1824);
static_assert(offsetof(CullParams, run_capacity) == 1832);
static_assert(offsetof(CullParams, sway_lod_count) == 1836);
static_assert(offsetof(CullParams, run_drops) == 1840);
static_assert(offsetof(CullParams, sway_lod) == 1848);
static_assert(offsetof(CullParams, field_deform) == 1856);
static_assert(offsetof(CullParams, field_motion) == 1864);
static_assert(offsetof(CullParams, field_cut) == 1872);
static_assert(offsetof(CullParams, caster_rung_count) == 1888);
static_assert(offsetof(CullParams, caster_rungs) == 1896);

// **A node of the cull** (R188 stage 1; renderer.md, "Nodes before instances"): up to
// `k_cull_node_slots` consecutive instance slots of one block of the layout. Mirrored once, in
// scene.slang. Everything but `first_slot` and the slot count is measured on the GPU from the
// table set's instances (`cull_node_measure_main`), so a node is always the instances it holds.
struct CullNodeDesc {
  // In the frame of the anchor's cell (its corner at the origin): xyz the centre, w the radius
  // round every live instance's tested sphere, less its terrain level's padding; w < 0 for a node
  // with no live instance.
  Vec4 sphere;
  u32 first_slot = 0;
  // The slots (0 to 64) in the low byte, the live instances in the next, and in the third the
  // largest cascade policy of its live instances (`k_instance_cascade_mask`), 0 when one casts
  // into every cascade.
  u32 span = 0;
  // The terrain level every live instance has (`InstanceDesc::terrain`, 0 none), or
  // `k_cull_node_mixed_terrain`: such a node is never culled.
  u32 terrain = 0;
  u32 anchor = 0;  // the slot whose cell the sphere is measured from: its first live instance
};
static_assert(sizeof(CullNodeDesc) == 32);
inline constexpr u32 k_cull_node_slots = 64;  // a workgroup of the instance pass from nodes
inline constexpr u32 k_cull_node_mixed_terrain = ~0u;
// One node to measure (`CullParams::node_list`): its id and the slots the CPU's layout gives it.
struct CullNodeListEntry {
  u32 node = 0;
  u32 first_slot = 0;
  u32 count = 0;  // 0: a free id, which the node pass rejects
  u32 pad = 0;
};
static_assert(sizeof(CullNodeListEntry) == 16);
static_assert(offsetof(CullParams, hidden_counts) % 8 == 0);

// CullParams::hiz_flags.
inline constexpr u32 k_cull_hiz_lod_only = 1u;
// The term multiplies the coverage (foliage) threshold alone: a transition with no coverage error —
// a trunk's, the ground's — keeps its geometric threshold (`renderer.lod.occluded_foliage_only`).
inline constexpr u32 k_cull_hiz_term_foliage = 2u;
inline constexpr u32 k_cull_hiz_bias_shift = 4u;
inline constexpr u32 k_cull_hiz_bias_mask = 0xF0u;
// The term's debug counters, per view (CullParams::hidden_counts): `k_hidden_bins` bins of the
// hidden share h of each drawn pair's bounding sphere at the occlusion test's own mip (bin
// floor(10 h), and bin 10 for a wholly hidden one), the same at one mip finer, then the drawn pairs
// with no h (their rectangle off the screen or the near plane crossed), the casters, the
// transitions the term read the Hi-Z for, and the drawn pairs the term added (coarser than the
// threshold alone draws) and took away (finer); then, of the drawn pairs at least half hidden, how
// far their parent transition is from being accepted — at the DAG's root, within 2 times its
// threshold, within 5, farther. The last word is the CPU's: the frame they count.
inline constexpr u32 k_hidden_bins = 11;
inline constexpr u32 k_hidden_undefined = 2 * k_hidden_bins;
inline constexpr u32 k_hidden_casters = k_hidden_undefined + 1;
inline constexpr u32 k_hidden_band = k_hidden_undefined + 2;
inline constexpr u32 k_hidden_coarser = k_hidden_undefined + 3;
inline constexpr u32 k_hidden_finer = k_hidden_undefined + 4;
inline constexpr u32 k_hidden_reach = k_hidden_undefined + 5;  // four words
inline constexpr u32 k_hidden_frame = 31;
static_assert(k_hidden_reach + 4 == k_hidden_frame);
inline constexpr u32 k_hidden_words = 32;
inline constexpr u64 k_cull_params_eye_offset = 480;  // offsetof(CullParams, eye)
// offsetof(CullParams, sw_args): how the software rasterizer, dispatched folded (T165), reaches its
// run's count from `ClusterDrawParams::eye` when that eye says `k_eye_software_count` — its push
// constants are at Vulkan's guaranteed 128 bytes, with no room for the count's address.
inline constexpr u64 k_cull_params_sw_args_offset = 200;
// `FrameEye::masks`' bits, read by a rasterizer through `ClusterDrawParams::eye` (scene.slang).
inline constexpr u32 k_eye_mask_tables = 1;  // the mask tables follow the eye (`CullParams::masks`)
inline constexpr u32 k_eye_software_count = 2;  // a view's CullParams eye, whose `sw_args` it names
static_assert(sizeof(CullParams) % 16 == 0, "the block is read as float4 rows on the GPU");

inline constexpr f32 k_raster_hardware = 0.0f;  // CullParams::raster.y
inline constexpr f32 k_raster_software = 1.0f;
inline constexpr f32 k_raster_split = 2.0f;

// ---- the vertex path's indexed draw (cluster_vertex_indexed.slang, docs/subsystems/gfx.md) ----
//
// The baseline tier draws one hardware run of the visible list with **one indexed draw of exactly
// the triangles the run's clusters hold**, and an index is `slot << 8 | local vertex`, so the
// post-transform vertex cache shares a cluster's vertices between its triangles. Measured on the
// TITAN Xp (docs/experiments/e1-pascal-rerun.md, "After"): the pass is bound by the vertex stage's
// invocations, and the draw it replaced ran three per triangle corner of every cluster's capacity
// — the ones past a cluster's count turned out nearly free, the three per corner did not.
//
// Each (view, hardware run) owns one slot of three buffers, run-major like the visible list: a
// `VertexDrawHeader`, one `VertexDrawRecord` per pair (a survivor's slot indexes it), and an index
// array of three u32 per triangle of `index_capacity`. Three buffers and not one region because
// the draw reads each a different way — arguments, storage, indices — and the render graph orders
// a pass against a buffer by the one access it declares. The frame's reset writes the header;
// `cull_vertex_main` allocates a survivor's triangles under `cursor` and writes its record;
// `expand_main` (vertex_expand.slang) writes the indices, one workgroup per survivor, and finishes
// `index_count`; the draw reads the header's first twenty bytes as a `DrawIndexedIndirectArgs`
// (rhi.h) and the array as its index buffer.
//
// **The index array is a budget, and running out of it draws the same picture more slowly.** A
// survivor whose triangles do not fit is flagged in its record and drawn by the fallback — the
// capacity draw, 3 x `triangles_per_cluster` vertices per cluster with the ones past its count
// collapsed, instanced over the slots up to the highest one that overflowed — so nothing is ever
// missing. Allocation is in atomic order, so the survivors that fit are exactly those allocated
// before the first that did not, and `fit_end` (that one's start) is where the indexed draw stops.
struct VertexDrawHeader {
  // DrawIndexedIndirectArgs, finished by `expand_main` from the two words after it.
  u32 index_count = 0;  // 3 x min(cursor, fit_end)
  u32 instance_count = 1;
  u32 first_index = 0;
  i32 vertex_offset = 0;
  u32 first_instance = 0;
  u32 cursor = 0;          // triangles the cull pass allocated, whether or not they fit
  u32 fit_end = 0;         // atomic min over the overflowing survivors' starts; reset to capacity
  u32 index_capacity = 0;  // triangles the run's index array holds
  // DrawIndirectArgs of the fallback: {3 x triangles_per_cluster, 1 + the highest slot that
  // overflowed (0 when none did), 0, 0}.
  u32 fallback_vertex_count = 0;
  u32 fallback_instance_count = 0;
  u32 fallback_first_vertex = 0;
  u32 fallback_first_instance = 0;
  // DispatchIndirectArgs of `expand_main`: one workgroup per survivor.
  u32 expand_groups = 0;
  u32 expand_y = 1;
  u32 expand_z = 1;
  u32 overflow = 0;  // survivors drawn by the fallback
};
static_assert(sizeof(VertexDrawHeader) == 64);

// One per pair slot of a run, written by `cull_vertex_main` at the survivor's slot. Everything the
// draw needs of an entry is here, so its vertex stage never reads the visible list.
struct VertexDrawRecord {
  u32 instance = 0;
  u32 cluster = 0;
  u32 first_triangle = 0;  // where its triangles start in the run's index array
  u32 overflow = 0;        // 1: it did not fit, and the fallback draws it
};
static_assert(sizeof(VertexDrawRecord) == 16);

inline constexpr u64 k_vertex_draw_fallback_offset = 32;  // the fallback's DrawIndirectArgs
inline constexpr u64 k_vertex_draw_expand_offset = 48;    // expand_main's DispatchIndirectArgs
inline constexpr u32 k_vertex_draw_index_bytes = 3 * sizeof(u32);  // one triangle of the array

// The header a frame starts a run from: nothing allocated, the whole array free.
inline VertexDrawHeader vertex_draw_reset(u32 index_capacity, u32 triangles_per_cluster) noexcept {
  VertexDrawHeader h;
  h.fit_end = index_capacity;
  h.index_capacity = index_capacity;
  h.fallback_vertex_count = triangles_per_cluster * 3;
  return h;
}

// Mirrors ExpandParams in vertex_expand.slang: the push constants of `expand_main`, dispatched
// indirectly from the header's own `expand_groups`, so workgroup g expands slot g. 48 bytes.
// **The dispatch is folded** (T165; gfx.md, "A dispatch that grows with the scene"): the cull pass
// grows `expand_groups` and `expand_y` as rows of `k_dispatch_pitch` workgroups, so a run past
// 65,535 survivors stays inside Vulkan's guarantee, and the last row's overhang is rejected against
// `count`, the run's survivor count (the cull pass's count word). 0 means no overhang to reject:
// a dispatch of exactly the survivors, as a test that writes its own arguments makes.
struct VertexExpandParams {
  u64 header = 0;     // VertexDrawHeader of the run
  u64 records = 0;    // VertexDrawRecord[pair_count]
  u64 indices = 0;    // u32[3 * index_capacity], the index buffer
  u64 clusters = 0;   // geometry::ClusterDesc[]
  u64 triangles = 0;  // the packed triangles: three local indices in a u32
  u64 count = 0;      // u32: the run's survivors, or 0
};
static_assert(sizeof(VertexExpandParams) == 48);

inline constexpr u32 k_expand_workgroup_size = 64;  // numthreads of expand_main

// Per-instance deformation (docs/plan/04-renderer.md §4.3, ADR-0026 decision 7). An instance
// whose `InstanceDesc::deform` is not `k_invalid_deform` is **deformed**: every position read for
// it — by the three rasterizers, by the resolve's reconstruction, and by the cluster
// acceleration structure records — comes out of the frame's deformed-vertex pool instead of its
// mesh's 16-bit grid.
//
// **Where in the pool is no longer a property of the instance.** E25 gave each deformed instance
// a block as long as its mesh's whole cluster-ordered vertex range, so `pool_offset` plus the
// scene-wide vertex index was the slot — and the pool was then sized by the *population* rather
// than by the frame (1.7 GB for 1,024 FlightHelmets). The pool is now suballocated per frame from
// a budget, one block per **visible entry**, so the address depends on which entry is being drawn
// and lives in `MeshDesc::deform_slots` rather than here. What is left on the instance is what is
// genuinely per instance: which deformer, and a skinned one's own bone matrices, which are per
// *instance* and not per mesh because two characters share one mesh, one binding stream and one
// skeleton and have entirely different poses.
//
// **A chain of stages, not one exclusive mode** (docs/plan/04-renderer.md §4.3, gfx.md "The
// deform chain"). `stages` is a mask, and the pass runs the ones it names **in a fixed order**:
//
//   1 static shape   a set of morph channel weights that changes rarely — a character's body,
//                    baked once from a parametric rig. Its result is cached in a persistent
//                    per-instance buffer (`cache`), so the per-frame stages start from there and
//                    it costs nothing until the weights change.
//   2 pose morphs    per-frame morph weights: expressions, correctives.
//   3 skinning       linear blend skinning, `joints` x the mesh's `geometry::SkinBinding` stream.
//   4 procedural     the E25 stand-ins for a cage solver: `wave` and `lattice`, whose kind is in
//                    `k_deform_kind_mask` of this same word.
//
// The order is not a preference; it is what the data means. Morph deltas are authored **in bind
// space**, against the rest mesh, so they have to be applied before the skin moves that mesh —
// applying a bind-space delta to a posed vertex would displace it along an axis that has already
// rotated. A cage acts on the **posed surface**, because that is what a soft-tissue solver sees.
// Static before pose is not forced by the data but by the cache: the static stage's result is the
// rest mesh every later frame starts from, and a stage that ran after it could not be cached with
// it. gfx.md carries the argument and the crack rule stage by stage.
//
// **48 bytes, up from 16.** What is here is what is per *instance*: which stages, where its bone
// matrices are, where its weights are, and where its static cache is. What is per *mesh* — the
// morph channel records, the per-cluster slice directory, the delta streams — is **not** here and
// not in `MeshDesc` either (which is full at 64 bytes): those are scene-wide arrays like the
// clusters and the triangles, so they ride in `DeformParams`, which only the pool pass reads.
struct DeformDesc {
  u32 stages = 0;         // k_deform_stage_* | the procedural kind in k_deform_kind_mask
  u32 joint_count = 0;    // the bone-matrix array's length; 0 leaves a skinned instance at rest
  u32 first_channel = 0;  // this instance's mesh's first entry of the scene's morph channel array
  u32 channel_count = 0;  // how many channels it owns, which is `weights`' width
  // This mesh's first vertex in the scene-wide vertex arrays. The static cache is one block per
  // *mesh* vertex, and a cluster's `vertex_offset` is scene-wide, so this is what turns the one
  // into the other. It is here rather than in `MeshDesc` because that record is full at 64 bytes
  // and this is read by one pass, not by every position read in the renderer.
  u32 first_vertex = 0;
  // **A flora instance's** first record in the frame's part-pose table (`DeformParams::flora`,
  // `FloraPartPose`, flora_motion.h), and then `joint_count` is its part count: the flora stage
  // never runs beside skinning, so the two words a skinned record's palette takes are free on a
  // tree's. It took the record's pad word. **A field record's is its blades' drawn width** in
  // metres, mesh space, as a float's bits (G366; `renderer::flora_blade_width_word`), 0 where the
  // content says none; a water record's the frame's water clock; 0 on everything else.
  u32 first_part = 0;
  u64 joints = 0;  // anim::JointMatrix[joint_count]: three float4 rows each, or 0
  // f32[2 * channel_count]: the **static** weights first, then the **pose** weights (one array:
  // a second address would cost eight bytes a deformed instance for nothing). A field record has
  // no morph and carries its sward's paint pool's address here instead (G308; 0 with no pool).
  u64 weights = 0;
  // float3 per vertex of this instance's mesh — the static stage's result, kept between frames.
  // Zero means the instance has no cache slot (its mesh is bigger than the budget had room for,
  // or nothing static is playing), and the static stage then runs per frame over the cut, which
  // is the same answer for more work.
  u64 cache = 0;
};
static_assert(sizeof(DeformDesc) == 48);

// One vertex of a static-shape cache: the displaced position and its octahedral normal, in
// `geometry::encode_normal_oct`'s packing. The normal is here because a cache of positions alone
// would leave the static stage's morph scan running every frame for the normals, which is the
// cost the cache exists to remove.
struct DeformCacheVertex {
  Vec3 position{};
  u32 normal_oct = 0;
};
static_assert(sizeof(DeformCacheVertex) == 16);

// `MeshDesc::deform_slots[entry]`: the entry's block did not fit the frame's pool budget, so
// every reader falls back to the **rest pose** for it. Never garbage and never a crash — a
// character momentarily drawn at rest, counted in `DeformAlloc::overflow_entries`.
inline constexpr u32 k_no_pool_slot = ~u32{0};

// The frame's pool allocator, one record in a device buffer (`deform_alloc.slang`). The cursor is
// in **vertices**, not bytes, because that is the unit `deform_slots` holds and the unit the
// pool's twelve-byte stride multiplies. A frame resets it in its first allocation dispatch and
// the run's dispatches carry it forward, so the whole frame's cut shares one budget.
struct DeformAlloc {
  u32 cursor = 0;             // vertices handed out so far this frame
  u32 entries = 0;            // visible entries that got a block
  u32 overflow_entries = 0;   // entries that did not fit and draw their rest pose
  u32 overflow_vertices = 0;  // the vertices those entries would have needed
};
static_assert(sizeof(DeformAlloc) == 16);

inline constexpr u32 k_invalid_deform = ~u32{0};  // InstanceDesc::deform: the instance is rigid

// The **procedural** deformer of the fourth stage, in the low two bits of `DeformDesc::stages`.
// They kept their values from when they were the whole of the mode word, so a `--deform lattice`
// run means what it always did.
inline constexpr u32 k_deform_identity = 0;
inline constexpr u32 k_deform_wave = 1;     // sinusoidal displacement along the vertex normal
inline constexpr u32 k_deform_lattice = 2;  // 3x3x3 trilinear cage over the mesh's grid box
// 3 was `k_deform_skin` while the modes were exclusive; skinning is a **stage** now, so the value
// is retired rather than reused — a container or a saved scene that still holds it would name a
// procedural deformer that no longer exists, and naming nothing is better than naming the wrong
// one.
inline constexpr u32 k_deform_kind_mask = 3;

// The stages, in the order the pass runs them. The mask lives in the same `u32` as the kind
// above, from bit 8 up, so an instance that skins *and* runs a cage is one record and one pass —
// which is the whole point of the change (E25 left "skinning plus a cage deformer on one instance
// needs a second pass or a wider kind field" as the open question, and this is the wider field).
inline constexpr u32 k_deform_stage_static = 1u << 8;       // morph channels that change rarely
inline constexpr u32 k_deform_stage_pose = 1u << 9;         // morph channels that change per frame
inline constexpr u32 k_deform_stage_skin = 1u << 10;        // linear blend skinning
inline constexpr u32 k_deform_stage_procedural = 1u << 11;  // wave / lattice / identity
// Set for the one frame in which the static stage's cache has to be filled. The pass then writes
// `DeformDesc::cache` as well as the pool; every other frame reads the cache and skips the stage.
inline constexpr u32 k_deform_stage_rebuild_cache = 1u << 12;
// **A terrain level's heights** (docs/subsystems/renderer.md, "The dunes in time-lapse"): the
// vertex's height is read out of two evaluated height fields and blended, `a (1 - t) + b t`, and
// its normal is the central difference of the blended field. It is a stage of its own and never
// runs beside the others: a terrain level is a heightfield whose every vertex sits on one lattice,
// which is what lets its position be a function of the lattice point alone (`TerrainLevelDesc`).
inline constexpr u32 k_deform_stage_terrain = 1u << 13;
// **A generated tree's sway** (renderer.md, "The flora stage"; flora_motion.h): each vertex bent by
// its part's pose for the frame — the wind's bend and the walker's push about the part's pivot,
// scaled by the vertex's bend weight, inside the frame its parent chain carried the part to. Like
// the terrain stage it never runs beside the others: a tree has no skin, no morphs and no cage, and
// its record's palette words name its run of the frame's part-pose table instead.
inline constexpr u32 k_deform_stage_flora = 1u << 14;
// **Grass posed as a field** (renderer.md, "The field kind"; flora_motion.h, `FloraFieldFrame`;
// R95): with the flora stage, the record is its **mesh's**, shared by every instance of it, and the
// pool pass bends each blade from the wind at its root with no pose of the CPU's. `first_part` is
// then the bits of its blades' drawn width in metres (G366), `joint_count` the mesh's part count,
// `joints` the address of its run of the scene's field part table (`gfx::FloraFieldPart`), and
// `first_channel` the bits of its compliance — `channel_count` stays 0, so nothing reads the morph
// words as morphs.
inline constexpr u32 k_deform_flora_field = 1u << 15;
// **A water body's surface** (docs/subsystems/water.md, "The mesh"; water_waves.slang; roadmap
// S100): each vertex lifted by the body's height function at its body-local point and the frame's
// water clock — the waves, shoaling and breaking by the depth under it, and over the bank the
// swash's sheet or a parking place under the ground. Like the terrain and flora stages it never
// runs beside the others, so its record's words carry what it needs instead: `joints` the body's
// `gfx::WaterSurface` (water_swash.h), `first_part` the frame's water clock and `first_channel` the
// tide's phase, both as float bits a frame writes into its own copy of the table; `channel_count`
// stays 0, so nothing reads them as morphs. **A live body's** record (W192) carries its
// `gfx::WaterLiveGrid` (water_live_grid.h) in `cache`, which no water record uses for a static
// cache: the stage then stands every vertex at the bed plus this frame's depth and reads nothing
// else; zero is the height function above, word for word.
inline constexpr u32 k_deform_stage_water = 1u << 16;
inline constexpr u32 k_deform_stage_mask =
    k_deform_stage_static | k_deform_stage_pose | k_deform_stage_skin | k_deform_stage_procedural |
    k_deform_stage_terrain | k_deform_stage_flora | k_deform_stage_water;

// ---- terrain levels (docs/subsystems/renderer.md, "The dunes in time-lapse")
// ----------------------
//
// **One evaluated height field**: the dune field sampled at one game time on a window of a level's
// lattice — `nx * nz` heights in metres, rows of x in order of z, sample (i, j) at lattice point
// (i0 + i, j0 + j). A level's two fields may sit on different windows of the same lattice (a ring
// that re-centred between their evaluations), which is why each carries its own.
struct TerrainField {
  u64 heights = 0;  // f32[nx * nz], or 0: none
  i32 i0 = 0;       // the lattice point of sample (0, 0), along x
  i32 j0 = 0;       // and along z
  u32 nx = 0;
  u32 nz = 0;
};

// **A terrain level as a frame draws it**: its lattice, its two fields and the blend between them,
// how far its vertices may have left their rest heights, and the square the next finer level
// covers. One per level, written per frame into a host-visible table (`CullParams::terrain`,
// `DeformParams::terrain`) and named by `InstanceDesc::terrain`.
//
// The pool pass writes a level vertex at lattice point (i, j) — found from its rest position, which
// every copy of the vertex shares, so the stage keeps the crack rule of gfx.md's deform chain — at
// `origin + (i, j) * spacing` with the height `a (1 - blend) + b blend` and the normal of the
// blended field's central differences. A vertex strictly inside `hole` is moved to the hole's
// nearest edge, at the field's height there: the finer level draws that ground, and a cluster of
// this one that straddles the edge keeps only its part outside it. The cull pass drops a cluster
// whose sphere is wholly inside `hole`, so a level does not pay for the ground a finer one draws,
// and pads every sphere of the level by `padding` — the largest distance any of its vertices is
// from its rest height in either field — in place of `InstanceDesc::bounds_padding`, because it
// changes as the fields do and a per-frame table is where it can change without an upload.
//
// **Two kinds of level, and where each is** (ADR-0053; renderer.md, "The ground's tiles are placed
// at their corners"). The **scene's grid** (`spacing_mm` 0) is one mesh whose lattice is the
// grid's float one (`origin + (i, j) * spacing`), in its mesh space, which is the world: its
// instance has the identity transform at cell zero (renderer::GpuScene refuses anything else), and
// `hole` is in that space. A **world-lattice level** (`spacing_mm` > 0: a ring of a scene's
// terrain, a world tile level, a far level) is the world's lattice at `spacing_mm` from the world's
// origin, and is drawn as tiles, each an instance **placed at its tile's corner**
// (`set_terrain_corner`): the pool pass finds a vertex's lattice point from its rest position and
// the corner in whole millimetres (`terrain_corner_mm`), and writes it **relative to the corner**,
// `(i * spacing_mm - corner_mm) / 1000` metres, so no float32 on the way holds a distance from the
// world's origin. `origin` and `hole` are the grid's alone; a world-lattice level has no hole (a
// ring leaves out the square inside it by its own geometry).
struct TerrainLevelDesc {
  TerrainField a;
  TerrainField b;
  Vec2 origin{};       // x, z of lattice point (0, 0), metres: the scene's grid's
  f32 spacing = 1.0f;  // metres between lattice points
  f32 blend = 0.0f;    // 0 draws `a`, 1 draws `b`
  f32 padding = 0.0f;  // metres: the cull's sphere padding for every cluster of the level
  // Metres a ring's skirt hangs below its border: a vertex whose rest normal points straight down
  // is a skirt's (renderer::GpuScene marks them so), and is written that far under the field.
  f32 skirt = 0.0f;
  // `k_terrain_level_named`: a vertex whose rest normal points below y = -0.5 is **drawn
  // from the level it names** — the level at `round(atan2(n.z, n.x) / (pi / 8)) mod 16`, its
  // lattice point, height and normal — rather than from this one: a world tile's border along a
  // coarser tile, which both tiles then draw from one description (renderer.md, "The ground from
  // the world's tiles"; `terrain_level_normal`). A heightfield vertex's rest normal is free for it,
  // since the pool writes the normals the resolve reads, as a skirt's already is.
  u32 flags = 0;
  // Millimetres between lattice points of a world-lattice level, whose point (i, j) is at
  // (i, j) * spacing_mm from the world's origin; 0 for the scene's grid. It took the last pad word.
  i32 spacing_mm = 0;
  Vec4 hole{};  // x0, z0, x1, z1, metres in the scene grid's mesh space; none when x1 <= x0
};
inline constexpr u32 k_terrain_level_named = 1u << 0;
// The rest normal that names terrain level `level` (0..15) for `k_terrain_level_named`:
// At `level` sixteenths of a turn from +x towards +z, tilted down 45 degrees. A real heightfield
// normal has positive y at any slope; horizontal markers confused authored cliffs with level
// indices (W67). Ring skirts use the downward direction too, but never the named-level flag.
inline Vec3 terrain_level_normal(u32 level) noexcept {
  constexpr f32 k_sixteenth = 0.39269908169872415481f;
  constexpr f32 k_diagonal = 0.7071067811865475f;
  const f32 a = static_cast<f32>(level & 15u) * k_sixteenth;
  return Vec3{std::cos(a) * k_diagonal, -k_diagonal, std::sin(a) * k_diagonal};
}

// GPU-mirrored; keep in step with the MeshDesc struct in the shaders. 64 bytes, read through a
// device address. One per mesh of the scene: the 16-bit position grid this mesh's positions are
// on (`geometry::ClusterMeshPart`), the stream of three u16 per vertex that every mesh shares
// (`geometry::ClusterMesh::quantized`, indexed by the scene-wide vertex index and padded to an
// even count so the shaders' load_position may read the last triple as two 32-bit words), and
// the range of the global cluster array this mesh owns. Six bytes of position per vertex instead
// of twelve; the acceleration structure builders still read the float positions.
//
// The last four addresses are where a **deformed** instance's positions come from instead. Two
// of them (`deform_pool`, `deform_slots`) are the scene's, the same in every MeshDesc, and they
// ride here rather than in `ClusterDrawParams` because that push block is full at its 128-byte
// limit and every position read already holds the MeshDesc. `templates` and `skin` are the
// mesh's own.
//
// `deform_slots` replaced the `DeformDesc[]` address that used to sit here, at the same size:
// with the pool suballocated per frame, a position reader needs the **visible entry's** block
// base and not the instance's deformer, and only the pool pass reads a `DeformDesc` at all (it
// takes the table through its own push constant). One indirection fewer per position read, and
// the table it replaces was being read for one word that never changed.
//
// `skin` took the struct from 56 to 64 bytes, and it belongs on the mesh rather than on the
// `DeformDesc` because a skin binding is per *vertex* and the vertex streams are the mesh's: a
// crowd of a hundred characters built from one mesh shares one binding stream and has a hundred
// bone-matrix arrays, which is exactly the split between this field and `DeformDesc::joints`.
struct MeshDesc {
  Vec4 quant{};           // xyz grid origin, w grid step: this mesh's own grid
  u64 quantized = 0;      // u16[3 * vertex_count] of the whole scene, rounded up to an even count
  u32 first_cluster = 0;  // in the global cluster array
  u32 cluster_count = 0;
  u64 deform_pool = 0;   // f32[3 * pool_vertices]: the frame's pool; 0 when nothing deforms
  u64 deform_slots = 0;  // u32[] per entry of the visible list: its pool vertex base, or
                         // k_no_pool_slot; 0 when nothing deforms
  u64 templates = 0;     // u64[]: one cluster template address per global cluster index, or 0
  u64 skin = 0;          // geometry::SkinBinding[]: eight bytes per scene-wide vertex, or 0
};
static_assert(sizeof(MeshDesc) == 64);

// InstanceDesc::flags, bit 0: the world transform scales every axis alike, so a normal cone may
// be tested (rotating its axis keeps it a cone) and a normal only needs the rotation.
inline constexpr u32 k_instance_uniform_scale = 1u;
// InstanceDesc::flags, bit 1: **a terrain tile whose UVs are measured from its corner**
// (docs/subsystems/renderer.md, "The ground's tiles are placed at their corners"). The instance is
// at its corner (`set_terrain_corner`), its mesh's UVs are `(lattice point − corner) / size` in
// the scene grid's UV frame, and the material's lookup adds the corner's place in that frame
// (`terrain_uv_offset`, below; the frame is `ResolveParams::terrain_uv_*`), so a tile's data — its
// UVs and the cluster DAG simplified from them — is a function of its key and its heights alone,
// wherever it is. Bit 1 took no new word.
inline constexpr u32 k_instance_uv_from_corner = 2u;
// InstanceDesc::flags, bit 7: **the instance's ray tracing structure is its mesh's static one**
// (docs/subsystems/renderer.md, "Static structures for rigid forms"). A rigid distance form is a
// fixed cut, so its cluster structures and its bottom-level structure are built once, when the
// scene is made, and every instance of it is referenced from the top-level structure by that
// address (`TlasReferenceParams::static_addresses`); the frame's records pass leaves its entries
// out. A hit on it carries the cluster's index **within its mesh** as its geometry index, not a
// visible entry, so a reader decodes it to `{instance, mesh.first_cluster + index}` (`hit_pair`
// in shaders/scene.slang). Bit 7 took no new word (bits 2 to 6 are the caster policy's, below;
// renumbered at the merge of R94 and R95).
inline constexpr u32 k_instance_static_rt = 1u << 7;
// InstanceDesc::flags, bits 2 to 6: **the caster policy** of the instance's species
// (geometry::FloraCasterPolicy; renderer.md, "The caster policy"; R95), all zero for everything
// that has none, which casts as it always did. Bits 2-4: 0 every cascade, n + 1 the `n` nearest
// alone (the cull's `CullParams::cascade`). Bit 5: a cascade draws it from its rest pose (the
// cascades' pool allocation gives its entries no block). Bit 6: **never met by a light's ray**
// (R110): never a shadow caster of a camera run, out of the ray tracing chain's records in a frame
// whose picture is rasterized, and in a traced-primary frame's records as drawn entries only, under
// a top-level mask no shadow ray traces with (`instance_ray_mask`, below).
inline constexpr u32 k_instance_cascade_shift = 2u;
inline constexpr u32 k_instance_cascade_mask = 7u << k_instance_cascade_shift;
inline constexpr u32 k_instance_shadow_rest = 1u << 5;
inline constexpr u32 k_instance_untraced = 1u << 6;

// **The top-level instance mask** (docs/subsystems/gfx.md, "The ray mask"; R110). A ray query
// meets an instance when the ray's 8-bit mask and the instance's share a bit. Bit 0 is the
// **caster** bit: every instance a light's ray may meet has it, and the light queries — the
// resolve's shadow rays, the reference path tracer's shadow rays and its bounces — trace with it
// alone. Every other bit is every instance's: the camera's rays (the ray path's primary rays and
// its tie scan, the reference's first ray) trace with all eight. So an instance of the caster
// policy's `traced = false` takes every bit but the caster bit — drawn, never cast — and every
// other instance keeps the 0xff it always had, so a scene without one writes the records it wrote.
// A hole of a dynamic scene's top level is mask 0, met by nothing. Mirrored in shaders/scene.slang.
inline constexpr u32 k_ray_mask_caster = 1u;
inline constexpr u32 k_ray_mask_all = 0xffu;
inline constexpr u32 k_ray_mask_drawn_only = k_ray_mask_all & ~k_ray_mask_caster;
// **The bounce's own bit** (G268; docs/experiments/grass-shadows-g249.md, "8. What the sward's
// shadows cost"): only in a frame with `k_field_caster_sun_only` (cluster_acceleration.h), whose
// top-level records then carry bit 2 exactly where they carry the caster bit, except a field-kind
// caster near the eye, and whose bounce rays trace with it alone (`k_gi_step_bounce_mask`): the
// sun's rays meet the near blades and the bounce's do not. Every other frame writes and traces
// the masks above.
inline constexpr u32 k_ray_mask_bounce = 1u << 2;
// **The camera's rays' mask** (R140, G268; renderer.md, "The casters in instances of their own";
// gfx.md, "The ray mask"): every bit but the caster bit and the bounce's. It meets every record
// the camera met with 0xff — 0xff, an untraced 0xfe, and under `k_field_caster_sun_only` 0xfa and
// a near blade's 0xfb — and never a caster's own record, whose mask is the caster bit alone, or
// with the bounce's bit beside it (0x05) in a frame of the sun's cut.
inline constexpr u32 k_ray_mask_camera = k_ray_mask_drawn_only & ~k_ray_mask_bounce;
static_assert(k_ray_mask_camera == 0xfau);
constexpr u32 instance_ray_mask(u32 flags) noexcept {
  return (flags & k_instance_untraced) != 0 ? k_ray_mask_drawn_only : k_ray_mask_all;
}
// shaders/scene.slang's `near_field_caster`, operation for operation (G249 candidate d, G269 and
// G304): whether a field-kind instance whose origin is `from_eye` from the eye is a caster near it.
constexpr bool near_field_caster(u32 flags, f32 radius_m, Vec3 from_eye) noexcept {
  constexpr u32 field = k_instance_untraced | k_instance_shadow_rest;
  return radius_m > 0.0f && (flags & field) == field &&
         from_eye.x * from_eye.x + from_eye.y * from_eye.y + from_eye.z * from_eye.z <
             radius_m * radius_m;
}

// GPU-mirrored; keep in step with the InstanceDesc struct in the shaders. 96 bytes, read through
// a device address. One per instance of the scene, in order of `first_pair`.
//
// `bounds_padding` took the first of the two padding words and is **zero for every instance that
// existed before skinning**, so the cull arithmetic reduces to exactly what it was (a float plus
// zero is exact) and the pictures are byte-identical. It is how a *deformed* instance stays
// conservatively culled: a skinned vertex leaves its rest position, so the cluster sphere the
// cull pass tests no longer contains it. The caller supplies a bound, in the instance's own mesh
// space, on how far any vertex of the mesh can move under the deformation it will play, and the
// cull pass adds `bounds_padding * scale_max` to every cluster sphere radius *and* to both LOD
// spheres. Adding it to all three keeps the DAG cut crack-free: a cluster's parent sphere is its
// children's own sphere, so one constant added to every sphere of an instance leaves exactly one
// cluster per DAG path passing the test, which is the property the cut rests on
// (docs/subsystems/renderer.md, "Skinned instances").
//
// A padded sphere still bounds a deformed cluster; its **normal cone** does not bound anything,
// because the cone was fit to the rest triangles and a turned joint turns them by more than any
// margin. So an instance whose `deform` is not `k_invalid_deform` is never cone-tested — the cone
// test needs a rigid instance as well as a uniform scale (docs/subsystems/geometry.md, "Normal
// cones", has the measurement behind choosing that over a per-bone cone).
//
// **Where it is: a `WorldCell` and a local 3x4** (ADR-0053; gfx.md, "The instance's layout"). The
// instance is placed by `rows`, an affine 3x4 from mesh space to its **cell's** frame — the cell's
// corner, `cell * 64` metres, at the origin — and `cell`, the i32 cell on the world's 64 m grid.
// The 3x4's translation column (each row's w) *is* the `WorldCell`'s local, the offset into the
// cell in [0, 64]: storing it once is what keeps the record at 96 bytes, where a separate 4x4 or a
// separate local would have taken it to 104. Rows rather than columns because a row is what a
// point goes through as one dot product with float4(p, 1), and what a top-level instance record
// holds (`VkTransformMatrixKHR` is three rows), which `tlas_references.slang` writes each frame
// from these rows with the w column replaced by the instance's translation from the frame's eye.
//
// Every reader takes a point in mesh space to the frame's space as `instance_point` in
// shaders/scene.slang: the 3x4's linear part, plus `instance_from_eye` — `relative(cell, eye)`,
// operation for operation. **No reader forms an absolute position**, so a scene and its camera
// moved by whole cells give every reader the same operands and the same bytes.
struct InstanceDesc {
  // Mesh space to the cell's frame: rows[r] = (m[r][0], m[r][1], m[r][2], local[r]).
  Vec4 rows[3] = {{1.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f, 0.0f}};
  Vec3i cell;             // the WorldCell's cell: floor(translation / 64) per axis
  u32 mesh = 0;           // index into the MeshDesc array
  u32 material_base = 0;  // added to the cluster's material index in the resolve
  u32 first_pair = 0;     // prefix sum of the instances' mesh cluster counts, in order
  f32 scale_max = 1.0f;   // largest axis scale: radii and LOD errors multiply by it
  u32 flags = k_instance_uniform_scale;
  u32 deform = k_invalid_deform;  // entry of the DeformDesc table; k_invalid_deform: rigid
  f32 bounds_padding = 0.0f;  // mesh-space slack added to every sphere this instance is culled by
  // 1 + the terrain level this instance draws, in the frame's `TerrainLevelDesc` table; 0 for
  // everything that is not a terrain level. It took the record's last pad word.
  u32 terrain = 0;
  // **The hand-off band** (G136; renderer.md, "The hand-off by distance"): the distances from the
  // camera over which an instance with a hand-off role (`k_instance_handoff_mask`) gives way to its
  // other form, `to` in centimetres in the high half and the width in 2 cm steps in bits 0-9
  // (`pack_handoff_band`), bit 10 the painted edge (G278, `k_band_edge`), and in bits 11-15 the
  // density share's thinning code (G272, `k_band_thin_mask`); 0 for everything with no role and no
  // share. It took the record's last spare word (what the 4x4 world matrix's fourth row left over
  // once the cell took 12 bytes); the record is still 96 bytes. **In an instance with no role** the
  // bits the role's distances would take hold its tint instead (R261, `k_band_tint_mask` below).
  u32 band = 0;
};
static_assert(sizeof(InstanceDesc) == 96);

// ---- the hand-off by distance (G136; renderer.md, "The hand-off by distance") ------------------
//
// A patch of grass is placed twice near the camera, as its near form and as its far form (the
// sward placement's ring 0), and the two hand over across a band of distance rather than at a
// tile's edge. `InstanceDesc::flags` bits 8-9 name the instance's role and `band` the band, [from,
// to) metres from the view's eye:
//
// - **near** draws only short of `to`: the cull pass drops a pair whose sphere is wholly past it,
//   and inside the band the pool pass collapses a part (a blade) to its root when its hash is past
//   the share `(to - d) / (to - from)` at its root's distance `d`, so the blades thin out;
// - **far** draws only past `from`, and inside the band keeps the complementary share
//   `(d - from) / (to - from)` of its parts (a bake group's three cards), so the cards thicken.
//
// A collapsed part is zero area: no rasterizer and no ray sees it. Both use the part's existing
// phase hash (deform.slang, `field_vertex`), so a whole read and a streamed one keep the same
// blades. Bits 10-31 are the **load-in stamp**: the scene's frame count (`GpuScene`'s flora frames)
// when the instance's tile was written with new instances, modulo 2^22, 0 for an instance present
// from the first fill. For `k_handoff_ramp_frames` frames after it a near instance's kept share is
// scaled up from zero and a far instance keeps every part at any distance (its cull ignores
// `from`), so a tile that moves into the inner ring fades its blades in over the cards it already
// drew. A stamp is compared modulo 2^22 (19 hours at 60 frames a second): a tile held for exactly
// a multiple of that fades once more.
inline constexpr u32 k_instance_handoff_shift = 8u;
inline constexpr u32 k_instance_handoff_mask = 3u << k_instance_handoff_shift;
inline constexpr u32 k_instance_handoff_near = 1u << k_instance_handoff_shift;
inline constexpr u32 k_instance_handoff_far = 2u << k_instance_handoff_shift;
inline constexpr u32 k_instance_stamp_shift = 10u;
inline constexpr u32 k_instance_stamp_mask = 0x3fffffu;  // 22 bits, after the shift
inline constexpr u32 k_handoff_ramp_frames = 30u;
// **The band's word** (G272): `to` in centimetres in the high half (bits 16-31), the band's width
// below it (`from` is `to` less it), and in bits 11-15 the **density share**'s thinning code `c`:
// the instance keeps `(31 - c) / 31` of its parts at any distance, one more factor of
// `handoff_keep` (grass-sward.md, "Classes that meet within a cell"), so a sward cell drawn from
// the class above its painted density thins to it. 0 for a share of one, which is every instance
// but such a cell's; an instance with no role keeps the code and the edge alone.
// **G278**: the width is in steps of 2 cm in bits 0-9 (20.46 m at most, the width tunable's own
// limit), and bit 10 is the painted edge (`k_band_edge`, from `scene_gen::k_handoff_edge`): the
// share laid across the patch's square as `handoff_density_at` says rather than evenly. An odd
// centimetre of width is the step below it, so `from` moves up by a centimetre at most.
inline constexpr u32 k_band_width_mask = 0x3ffu;  // 2 cm steps: 20.46 m at most
inline constexpr u32 k_band_edge = 1u << 10;
inline constexpr u32 k_band_thin_shift = 11u;
inline constexpr u32 k_band_thin_max = 31u;
inline constexpr u32 k_band_thin_mask = k_band_thin_max << k_band_thin_shift;

// The band in the record's word: `to` in centimetres clamped to [0, 655.35 m] and the width in 2 cm
// steps to [0, 20.46 m] (`from` moves up to meet it), no thinning.
inline u32 pack_handoff_band(f32 from_m, f32 to_m) noexcept {
  const auto cm = [](f32 m) {
    const f32 c = m * 100.0f + 0.5f;
    return c <= 0.0f ? 0u : (c >= 65535.0f ? 65535u : static_cast<u32>(c));
  };
  const u32 from = cm(from_m);
  const u32 to = cm(to_m);
  const u32 steps = (to > from ? to - from : 0u) / 2u;
  return (steps > k_band_width_mask ? k_band_width_mask : steps) | (to << 16);
}
// The band's ends, metres, as the shaders read them (scene.slang, `handoff_from`, `handoff_to`).
inline f32 handoff_from_m(u32 band) noexcept {
  return static_cast<f32>((band >> 16) - 2u * (band & k_band_width_mask)) * 0.01f;
}
inline f32 handoff_to_m(u32 band) noexcept { return static_cast<f32>(band >> 16) * 0.01f; }
// The thinning code `code` (0 to 31) into a band word, keeping its band.
inline u32 with_handoff_thinning(u32 band, u32 code) noexcept {
  return (band & ~k_band_thin_mask) |
         ((code > k_band_thin_max ? k_band_thin_max : code) << k_band_thin_shift);
}
inline u32 handoff_thinning(u32 band) noexcept {
  return (band & k_band_thin_mask) >> k_band_thin_shift;
}
// The share of its parts the code keeps: exactly 1 for code 0, so a share of one changes no bit of
// a keep it multiplies. scene.slang's `handoff_density`, operation for operation (a product alone,
// which no compiler contracts).
inline f32 handoff_density(u32 band) noexcept {
  const u32 code = handoff_thinning(band);
  return code == 0 ? 1.0f : static_cast<f32>(k_band_thin_max - code) * (1.0f / 31.0f);
}
// The painted edge (G278) into a band word, keeping the rest of it.
inline u32 with_handoff_edge(u32 band, bool edge) noexcept {
  return (band & ~k_band_edge) | (edge ? k_band_edge : 0u);
}
// The share a part keeps whose root stands at (`x`, `z`) of its patch's own frame, metres: the
// density share, evenly, or with the edge bit the edge's code laid across the 1 m square
// (`scene_gen::edge_share`: the amplitude, the line's direction and its place, the feather 0.5 m).
// scene.slang's `handoff_density_at`, operation for operation.
inline f32 handoff_density_at(u32 band, f32 x, f32 z) noexcept {
  if ((band & k_band_edge) == 0) return handoff_density(band);
  const u32 code = handoff_thinning(band);
  const bool diagonal = (code & 8u) != 0;
  const f32 amplitude = (code & 16u) != 0 ? 1.0f : 0.6666667f;
  const f32 along = diagonal ? (x + z) * 0.70710678f : x;
  const f32 reach = diagonal ? 0.70710678f : 0.5f;
  const f32 line = reach * (static_cast<f32>(2u * (code & 7u)) - 7.0f) * 0.125f;
  const f32 keep = 0.5f + (along - line) * (1.0f / 0.5f);
  return amplitude * (keep < 0.0f ? 0.0f : (keep > 1.0f ? 1.0f : keep));
}
// An instance the pool must pose part by part for its share: an even share under one, or an edge.
inline bool handoff_thinned(u32 band) noexcept {
  return (band & (k_band_thin_mask | k_band_edge)) != 0;
}
// The role and the stamp into `flags`, keeping its other bits, and the band into `band` (with no
// role, its thinning code and its edge alone).
inline void set_instance_handoff(InstanceDesc& instance, u32 role, u32 band, u32 stamp) noexcept {
  instance.flags = (instance.flags & ~(k_instance_handoff_mask |
                                       (k_instance_stamp_mask << k_instance_stamp_shift))) |
                   (role & k_instance_handoff_mask) |
                   ((stamp & k_instance_stamp_mask) << k_instance_stamp_shift);
  instance.band =
      (role & k_instance_handoff_mask) == 0 ? (band & (k_band_thin_mask | k_band_edge)) : band;
}
// **An instance's tint** (R261; renderer.md, "An instance's tint"): a linear RGB factor, each
// channel in [0, 1], on its material's base colour factor. It lives in `band`'s bits of an instance
// with **no hand-off role**: the distances (bits 0-9 and 16-31) mean nothing there, so a tint takes
// no byte of the record and no read a shader does not already make. Red in bits 16-23, green in
// 24-31, blue in 0-7; bits 8 and 9 stay spare, and bits 10-15 (the edge, the thinning) are the
// sward's with a role or without. An instance with a role has no room for one.
//
// Each byte is the **complement** of the factor's square root, `f = ((255 - c) / 255)^2`: zero bits
// are exactly 1, so an instance that declares none is the record it was, and the root spends the
// eight bits where a dark colour's steps are seen (as `pack_stochastic_means` does).
inline constexpr u32 k_band_tint_mask = 0xffff00ffu;
// The code of a factor, 0 for white. The caller refuses a value outside [0, 1]; clamped here.
inline u32 pack_instance_tint(Vec3 factor) noexcept {
  const auto code = [](f32 v) -> u32 {
    const f32 clamped = v > 0.0f ? (v < 1.0f ? v : 1.0f) : 0.0f;  // a NaN reads 0
    return 255u - static_cast<u32>(std::sqrt(clamped) * 255.0f + 0.5f);
  };
  return (code(factor.x) << 16) | (code(factor.y) << 24) | code(factor.z);
}
// The factor a code stands for: material.slang's `tinted_material_of`, operation for operation.
inline Vec3 unpack_instance_tint(u32 code) noexcept {
  const auto factor = [](u32 c) {
    const f32 root = static_cast<f32>(255u - (c & 0xffu)) * (1.0f / 255.0f);
    return root * root;
  };
  return Vec3{factor(code >> 16), factor(code >> 24), factor(code)};
}
// The code an instance carries, 0 for none and for one with a hand-off role, whose bits are its
// distances (scene.slang's `instance_tint_code`).
inline u32 instance_tint_code(const InstanceDesc& instance) noexcept {
  return (instance.flags & k_instance_handoff_mask) != 0 ? 0u : instance.band & k_band_tint_mask;
}
// Gives `instance` the tint, keeping its thinning and its edge, or refuses (false, nothing changed)
// one with a hand-off role. Call it after `set_instance_handoff`, which writes the whole word.
inline bool set_instance_tint(InstanceDesc& instance, u32 code) noexcept {
  if ((instance.flags & k_instance_handoff_mask) != 0) return false;
  instance.band = (instance.band & ~k_band_tint_mask) | (code & k_band_tint_mask);
  return true;
}
// Frames since `stamp` at the clock `tick`, both modulo 2^22; a stamp of 0 is settled.
inline u32 handoff_age(u32 stamp, u32 tick) noexcept {
  return stamp == 0 ? k_handoff_ramp_frames : ((tick - stamp) & k_instance_stamp_mask);
}
// The CPU mirror of the pool pass's share of parts kept at `d` metres (scene.slang,
// `handoff_keep`), `age` frames after the stamp (`k_handoff_ramp_frames` or more: settled), times
// the band's density share (G272; 1 with no thinning, which leaves the product's bits as they
// were) at the part's root (`root_x`, `root_z` of the patch's frame: G278's edge; an even share
// reads neither).
inline f32 handoff_keep(u32 role, u32 band, f32 d, u32 age, f32 root_x = 0.0f,
                        f32 root_z = 0.0f) noexcept {
  const f32 from = handoff_from_m(band);
  const f32 to = handoff_to_m(band);
  const f32 width = to - from;
  const f32 density = handoff_density_at(band, root_x, root_z);
  const auto clamp01 = [](f32 x) { return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x); };
  const f32 grown = age >= k_handoff_ramp_frames
                        ? 1.0f
                        : static_cast<f32>(age) / static_cast<f32>(k_handoff_ramp_frames);
  if (role == k_instance_handoff_near) {
    const f32 share = width > 0.0f ? clamp01((to - d) / width) : (d < to ? 1.0f : 0.0f);
    return share * grown * density;
  }
  if (role == k_instance_handoff_far) {
    const f32 share = width > 0.0f ? clamp01((d - from) / width) : (d >= from ? 1.0f : 0.0f);
    return (share > 1.0f - grown ? share : 1.0f - grown) * density;
  }
  return density;
}

// ---- the paint block (G308 stage 2; docs/experiments/sward-brush-paint.md, "Stage 2 as built") ---
//
// **A sward patch whose paint is uneven across its square keeps a part by where its root stands in
// a block of shares**, laid at the tile build (`scene_gen::PaintBlock`) and read here in place of
// the band's even share. The scene's blocks are one buffer of u32 words, the **paint pool**: word
// 0 the instances its table covers, `n`; words 1 to `n` one per instance, 0 for none or the word
// offset of its block; and the blocks, each `k_paint_block_header_words` words — the texels a side
// and the bits of the square's half-extent in the patch's frame, metres — and then its shares, one
// byte a texel (of 255; rows of x in order of z), four to a word, the first in the low byte. The
// pool's address rides in a field record's `DeformDesc::weights` (a field record carries no morph
// channel, so the word is free there; cluster_cull.h, `k_deform_flora_field`), which the pool pass
// and the cull's keep both read; 0 is no pool. The instance's band keeps the block's mean as its
// thinning code (one at least, so it is thinned to every reader that asks the band), which is what
// a reader with no block reads: the resolve's canopy, the far field's rest, a tail with no pool.
inline constexpr u32 k_paint_block_header_words = 2;
// The share the pool lays for instance `index` at (`x`, `z`) of its patch's own frame, metres —
// bilinear between the texels' centres and clamped to them, `scene_gen::paint_block_share`'s
// arithmetic to the bit — or `otherwise` (the band's share) where the pool names no block for it.
// scene.slang's `paint_pool_share`, operation for operation.
inline f32 paint_pool_share(const u32* pool, u32 index, f32 x, f32 z, f32 otherwise) noexcept {
  if (pool == nullptr || index >= pool[0]) return otherwise;
  const u32 at_block = pool[1u + index];
  if (at_block == 0) return otherwise;
  const u32 side = pool[at_block];
  const f32 half = std::bit_cast<f32>(pool[at_block + 1u]);
  const u32* texels = pool + at_block + k_paint_block_header_words;
  const auto texel = [texels](u32 t) {
    return static_cast<f32>((texels[t >> 2] >> ((t & 3u) * 8u)) & 0xffu);
  };
  const f32 per = static_cast<f32>(side) / (2.0f * half);
  const f32 last = static_cast<f32>(side - 1u);
  f32 tx = (x + half) * per - 0.5f;
  f32 tz = (z + half) * per - 0.5f;
  tx = tx < 0.0f ? 0.0f : (tx > last ? last : tx);
  tz = tz < 0.0f ? 0.0f : (tz > last ? last : tz);
  u32 ix = static_cast<u32>(tx), iz = static_cast<u32>(tz);
  if (ix > side - 2u) ix = side - 2u;
  if (iz > side - 2u) iz = side - 2u;
  const f32 fx = tx - static_cast<f32>(ix), fz = tz - static_cast<f32>(iz);
  const u32 at = iz * side + ix;
  const f32 s00 = texel(at), s10 = texel(at + 1u);
  const f32 s01 = texel(at + side), s11 = texel(at + side + 1u);
  return ((s00 * (1.0f - fx) + s10 * fx) * (1.0f - fz) + (s01 * (1.0f - fx) + s11 * fx) * fz) *
         (1.0f / 255.0f);
}
// The words a block takes in the pool: its header and its texels, four to a word.
inline constexpr u32 paint_block_words(u32 side) noexcept {
  return k_paint_block_header_words + (side * side + 3u) / 4u;
}

// Places `instance` at `translation` with `linear`'s upper-left 3x3 (rotation and scale; its
// translation column is not read), and fills `scale_max` and the uniform-scale flag. The scales
// are the lengths of the 3x3's columns; "uniform" means they agree to a part in 10^4, which is
// what lets the cone test and the cheap normal transform run. A scale that far from uniform turns
// a normal against the cone's axis by up to 1e-4 radians, which is what `geometry::k_cone_margin`
// (1e-3) is sized to absorb: loosen this and widen that. `translation` must be `world_cell_valid`
// (a caller reading one from outside validates it).
inline void set_instance_placement(InstanceDesc& instance, const Mat4& linear,
                                   WorldPos translation) noexcept {
  const WorldCell at = to_cell(translation);
  instance.cell = at.cell;
  for (u32 r = 0; r < 3; ++r) {
    instance.rows[r] = Vec4{linear.at(r, 0), linear.at(r, 1), linear.at(r, 2), at.local[r]};
  }
  const f32 sx = length(linear.c[0].xyz());
  const f32 sy = length(linear.c[1].xyz());
  const f32 sz = length(linear.c[2].xyz());
  const f32 hi = sx > sy ? (sx > sz ? sx : sz) : (sy > sz ? sy : sz);
  const f32 lo = sx < sy ? (sx < sz ? sx : sz) : (sy < sz ? sy : sz);
  instance.scale_max = hi;
  instance.flags = hi - lo <= 1.0e-4f * hi ? k_instance_uniform_scale : 0u;
}

// The same from an affine matrix **whose frame is the world's**: its translation column widened to
// a `WorldPos`, which is exact. What a placement by the origin is built with — the passes' own
// tests, an identity instance — and the matrix such a test used to store, read back by
// `instance_matrix` at the origin's eye to the bit for any translation a float32 holds.
inline void set_instance_transform(InstanceDesc& instance, const Mat4& world) noexcept {
  set_instance_placement(instance, world,
                         WorldPos{static_cast<f64>(world.c[3].x), static_cast<f64>(world.c[3].y),
                                  static_cast<f64>(world.c[3].z)});
}

// The instance's position as it is stored: its cell and the 3x4's translation column.
constexpr WorldCell instance_cell(const InstanceDesc& instance) noexcept {
  return WorldCell{instance.cell, Vec3{instance.rows[0].w, instance.rows[1].w, instance.rows[2].w}};
}

// The CPU mirror of what every pass applies (shaders/scene.slang, `instance_point`): mesh space to
// the space of the frame whose origin is `eye`, the 3x4's linear part with `relative(cell, eye)`
// as the translation. At the origin's eye (`WorldEye{}`) it is the world matrix the instance was
// set from. What a test builds a top-level record or a CPU reference from.
inline Mat4 instance_matrix(const InstanceDesc& instance, const WorldEye& eye) noexcept {
  const Vec3 t = relative(instance_cell(instance), eye);
  Mat4 m;
  for (u32 r = 0; r < 3; ++r) {
    m.at(r, 0) = instance.rows[r].x;
    m.at(r, 1) = instance.rows[r].y;
    m.at(r, 2) = instance.rows[r].z;
    m.at(r, 3) = t[r];
  }
  return m;
}

// ---- a terrain tile's corner (renderer.md, "The ground's tiles are placed at their corners") ----
//
// A world-lattice level's tile (`TerrainLevelDesc::spacing_mm`) is an instance at its corner,
// which is a whole number of millimetres from the world's origin on x and z and at height zero:
// its `WorldCell` is the corner's, set **from the millimetres** (the cell is `floor(mm / 64000)`
// and the local the rest, in metres, rounded to float32 once — never through a float32 metre of the
// corner itself), with the identity linear part. The pool pass and the cull pass recover the corner
// in whole millimetres from the cell and the local (`terrain_corner_mm`): a local of whole
// millimetres is within 3.8 µm of them in float32, so the local times 1000, rounded, gives them
// back exactly, and every lattice index and every position the pool pass writes is then integer
// arithmetic on millimetres plus a float32 the size of the tile.
inline constexpr i64 k_world_cell_mm = 64000;

inline constexpr i64 terrain_floor_div(i64 a, i64 b) noexcept {
  const i64 q = a / b;
  return (a % b != 0 && ((a < 0) != (b < 0))) ? q - 1 : q;
}

inline void set_terrain_corner(InstanceDesc& instance, i64 x_mm, i64 z_mm) noexcept {
  const i64 cx = terrain_floor_div(x_mm, k_world_cell_mm);
  const i64 cz = terrain_floor_div(z_mm, k_world_cell_mm);
  instance.cell = Vec3i{static_cast<i32>(cx), 0, static_cast<i32>(cz)};
  instance.rows[0] = Vec4{1.0f, 0.0f, 0.0f,
                          static_cast<f32>(static_cast<f64>(x_mm - cx * k_world_cell_mm) / 1000.0)};
  instance.rows[1] = Vec4{0.0f, 1.0f, 0.0f, 0.0f};
  instance.rows[2] = Vec4{0.0f, 0.0f, 1.0f,
                          static_cast<f32>(static_cast<f64>(z_mm - cz * k_world_cell_mm) / 1000.0)};
  instance.scale_max = 1.0f;
  instance.flags = k_instance_uniform_scale;
}

// The corner back, in whole millimetres: what shaders/scene.slang's `terrain_corner_mm` computes,
// in its arithmetic (the local times 1000 in float32, rounded half away from zero).
struct TerrainCornerMm {
  i64 x = 0;
  i64 z = 0;
};
inline TerrainCornerMm terrain_corner_mm(const InstanceDesc& instance) noexcept {
  const auto axis = [](i32 cell, f32 local) {
    const f32 mm = local * 1000.0f;
    return static_cast<i64>(cell) * k_world_cell_mm + static_cast<i64>(std::round(mm));
  };
  return TerrainCornerMm{axis(instance.cell.x, instance.rows[0].w),
                         axis(instance.cell.z, instance.rows[2].w)};
}

// **Where a tile's corner stands in the scene grid's UV frame** (renderer.md, "The ground's tiles
// are placed at their corners"): what the material's lookup adds to a `k_instance_uv_from_corner`
// instance's interpolated UV before it samples, the corner less the frame's corner over the frame's
// side (`per_mm`, the frame's UV units per millimetre, one over its side), both axes — what
// shaders/scene.slang's `terrain_uv_offset` computes, operation for operation. In float32, not in
// the integers `terrain_corner_mm` uses, because every shaded pixel of the ground runs the shader's
// and 64-bit integer arithmetic is emulated on the GPU (it cost the resolve 1.4% on the endless
// flight): the cell's millimetres less the frame's corner, plus the local's, each a whole number of
// millimetres, so the sum is exact while the corner is within 16.7 km of the frame's corner; past
// that the UV is beyond 1 and the maps clamp at their edge. The product rounds once. An instance
// without the flag offsets nothing.
inline Vec2 terrain_uv_offset(const InstanceDesc& instance, i32 x0_mm, i32 z0_mm,
                              f32 per_mm) noexcept {
  if ((instance.flags & k_instance_uv_from_corner) == 0) return Vec2{0.0f, 0.0f};
  const auto axis = [per_mm](i32 cell, f32 local, i32 x0) {
    const f32 corner = static_cast<f32>(cell) * 64000.0f - static_cast<f32>(x0);
    return (corner + std::round(local * 1000.0f)) * per_mm;
  };
  return Vec2{axis(instance.cell.x, instance.rows[0].w, x0_mm),
              axis(instance.cell.z, instance.rows[2].w, z0_mm)};
}

// The visibility buffer's extent as `ClusterDrawParams::extent` packs it: width in the low half,
// height in the high. 16 bits each is twice the Hi-Z's largest side (`k_hiz_max_mips`).
inline constexpr u32 draw_extent(u32 width, u32 height) noexcept {
  return (width & 0xffffu) | (height << 16);
}

// Mirrors MeshParams in cluster_mesh.slang, RasterParams in cluster_sw_raster.slang and the two
// VertexParams of the vertex path: the push constants of every rasterizer. 128 bytes, the largest
// push block the renderer allows (gfx/requirements.h).
//
// **`eye` took the room of `triangles_per_cluster` and of one of the extent's two words**
// (ADR-0053, 2026-10-05). The rasterizers need the frame's origin to move an instance into the
// frame (`instance_point`), and a `FrameEye` is 48 bytes where the block had none to spare; a
// device address of one is eight. `triangles_per_cluster` was read by no shader (the vertex path's
// capacity draws take their triangle from the vertex index, and the vertex count is the draw's
// own), and the width and height share a word.
struct ClusterDrawParams {
  Mat4 view_proj;  // the frame's space to clip space (CullParams' comment)
  u64 clusters = 0;
  u64 mesh = 0;  // MeshDesc[]: the quantized positions and each mesh's grid
  u64 triangles = 0;
  // Index of this draw's first entry in the whole scene's visible list, which is what everything
  // per entry is indexed by (a deformed instance's pool block). Occlusion pass 2 and the software
  // rasterizer append to their own runs of one list, so `visible` points at the run and this
  // shifts a slot back onto the whole list. The visibility id is the scene's pair, not the entry.
  u32 visible_offset = 0;
  u32 extent = 0;      // draw_extent(width, height) of the visibility buffer
  u64 visible = 0;     // u32x2[]: {instance, cluster} per entry; 0 draws {0, i} in index order
  u64 visibility = 0;  // u64[width * height] visibility buffer (fs_visibility, software raster)
  // FrameEye*: the frame's origin, which the renderer points at its view's `CullParams::eye`. 0 is
  // the world's origin, and an instance is then drawn at its stored position.
  u64 eye = 0;
  u64 instances = 0;  // InstanceDesc[]
};
static_assert(sizeof(ClusterDrawParams) == 128);

// Mirrors DeformParams in deform.slang: the push constants of the deformed-vertex pool pass.
// 88 bytes. One workgroup per entry of one run of the cull pass's visible list, dispatched
// indirectly from that run's count, so the pass costs the LOD cut and not the source mesh. A
// thread writes the entry's own block of the pool, which `deform_alloc.slang` handed out before
// this pass ran; an entry that did not fit writes nothing and draws its rest pose.
//
// The morph stream's scene-wide arrays, one block in a device buffer that `DeformParams::morph`
// points at. They are scene-wide because `geometry::merge_cluster_meshes` concatenates every
// mesh's channels, directory and deltas into one set with the slices keyed by the global cluster
// index — so one block serves every mesh and every view of a frame, exactly as `StreamParams`
// does for the page table. Null for a scene with no channels.
struct MorphParams {
  u64 channels = 0;       // geometry::MorphChannel[]
  u64 directory = 0;      // u32[cluster_count + 1]: the CSR into `slices`
  u64 slices = 0;         // geometry::MorphSlice[]
  u64 indices = 0;        // u8 per delta, cluster-local, padded to a multiple of four
  u64 deltas = 0;         // i16[3 * delta_count]
  u64 normal_deltas = 0;  // i16[3 * delta_count], or 0 when no channel of the scene moves normals
};
static_assert(sizeof(MorphParams) == 48);

// **104, not the 88 it was.** Two addresses were appended: the morph block above, and the
// deformed normal pool. Both are null for a scene with no morph channels.
struct DeformParams {
  u64 clusters = 0;       // geometry::ClusterDesc[]
  u64 instances = 0;      // InstanceDesc[]
  u64 meshes = 0;         // MeshDesc[]
  u64 attributes = 0;     // geometry::VertexAttributes[]; 0: displace radially instead
  u64 visible = 0;        // u32x2[]: one run of the visible list, {instance, cluster} per entry
  u64 visible_count = 0;  // u32: that run's count word, the cull pass's atomic
  u64 pool = 0;           // f32[3 * pool_vertices] out
  u64 deform = 0;         // DeformDesc[]
  u64 slots = 0;          // u32[]: the whole list's per-entry pool bases, from deform_alloc.slang
  // The morph stream's six addresses, as **one block behind one address** the way
  // `CullParams::streaming` carries the page table's: the push block is 128 bytes and six more
  // addresses do not fit beside what is already here, and unlike those they are read once per
  // workgroup rather than once per vertex. Null for a scene with no morph channels, and the pass
  // then runs exactly the instructions it ran before morphs existed — which is what keeps every
  // picture of such a scene byte-identical.
  u64 morph = 0;  // MorphParams*
  // The **deformed normal pool**, one octahedral u32 per pool vertex, parallel to `pool`. Zero
  // when the frame does not carry one, and the resolve then reads the rest normal off the
  // attribute stream exactly as it always has (gfx.md, "What happens to the shading normal").
  u64 normal_pool = 0;
  f32 time = 0.0f;         // animation phase in seconds
  f32 amplitude = 1.0f;    // displacement scale as a fraction of the mesh's grid box
  u32 max_entries = 0;     // the run's capacity; the count read from the device is clamped to it
  u32 visible_offset = 0;  // this run's first entry in the whole visible list
  // The frame's `TerrainLevelDesc` table, which a `k_deform_stage_terrain` instance reads through
  // `InstanceDesc::terrain`; 0 for a scene with no terrain levels.
  u64 terrain = 0;
  // **The flora stage's two arrays** (renderer.md, "The flora stage"), both 0 in a scene with no
  // swaying tree, whose pool pass then runs the instructions it ran before. `motion` is the scene's
  // motion vertex stream — one `geometry::ClusterFileMotionVertex` (u16 part, u16 bend weight) per
  // scene-wide vertex, zero for every mesh that carries none — and `flora` this frame's
  // `FloraPartPose[]`, every swaying instance's parts one after another (`DeformDesc::first_part`).
  // They took the block from 112 to its 128-byte limit.
  u64 motion = 0;
  u64 flora = 0;
};
static_assert(sizeof(DeformParams) == 128);

// Mirrors AllocParams in deform_alloc.slang: the push constants of the pool's allocator, 120
// bytes, shared by its three passes (R104): `deform_alloc_tiles_main` and
// `deform_alloc_place_main` over `groups` workgroups, `deform_alloc_scan_main` in one, once per
// run of the visible list, covering every view of the run. The allocation is a prefix sum over the
// visible entries' vertex counts with a placement rule — an entry is placed when what was
// *placed* so far plus its own fits the budget — taken in a fixed order (tile of 256 entries, then
// view, then run), which is what makes *which* entries overflow a function of the cut rather than
// of how the GPU happened to schedule the dispatch. The answer is word for word the one the
// single-workgroup allocator before it gave (`deform_alloc_reference.slang`, the tests' reference).
struct DeformAllocParams {
  u64 clusters = 0;        // geometry::ClusterDesc[]
  u64 instances = 0;       // InstanceDesc[]
  u64 visible = 0;         // u32x2[]: the whole visible list
  u64 visible_counts = 0;  // u32: view 0's count word for this run; views k_draw_args_bytes apart
  u64 slots = 0;           // u32[] out: one per entry of the whole visible list
  u64 alloc = 0;           // DeformAlloc: the cursor and the counters
  u32 pool_vertices = 0;   // the budget, in vertices
  u32 pair_count = 0;      // one view's run is at most this long
  u32 views = 0;
  // The whole list's entry where view 0's run of this dispatch starts; view v's is v * pair_count
  // further on. A camera run is run-major, `run * views * pair_count`; the shadow cascades' runs
  // follow every view's three, and their dispatch passes the cascade count as `views`. It was the
  // run index until the cascades needed a run the run-major formula cannot name.
  u32 first_entry = 0;
  u32 reset = 0;  // 1: the frame's first allocation dispatch, which zeroes the record
  // **The cascades' rest pose** (renderer.md, "The caster policy"; R95). Negative on a camera
  // run's dispatch, which gives every deformed entry its block. On the cascades' dispatch, 0 or
  // more: an entry of an instance flagged `k_instance_shadow_rest` takes no block, and with a
  // positive distance neither does one whose instance is farther than it from the frame's eye
  // (`eye`), so the cascade draws it from the grid (`k_no_pool_slot`). Took the pad word.
  f32 rest_beyond_m = -1.0f;
  u64 eye = 0;  // FrameEye*: the frame's origin, read only for a positive `rest_beyond_m`
  // u32x2 per tile of 256 entries of this dispatch (`deform_alloc_tile_capacity`): the scratch
  // the three passes hand the tiles' totals and cursors through. One buffer serves every dispatch
  // of the frame, since the render graph orders them.
  u64 blocks = 0;
  u32 groups = 0;  // workgroups of passes 1 and 3: `deform_alloc_group_count(views, pair_count)`
  u32 pad = 0;
  // **Far casters at rest, per cascade** (renderer.md, "Cascaded shadow maps", R103), read only on
  // the cascades' dispatch (`rest_beyond_m` ≥ 0), one length per view of it, which is the cascade
  // (gfx::k_max_shadow_cascades of them): an entry of a deformed instance that is not a terrain
  // level and states how far its vertices leave the rest pose (`InstanceDesc::bounds_padding` times
  // its `scale_max`, more than zero) takes no block when that reach is under its cascade's length —
  // the cascade's texel times `renderer.shadow.rest_texels` — so the cascade draws it at rest,
  // where the pose and the rest differ by less than a texel. 0 keeps every entry of that cascade
  // posed, which the nearest cascade always is. It took the block from 96 to 112 bytes, within the
  // 128 every device pushes.
  f32 rest_padding_m[4] = {};
  // **The far field at rest** (renderer.md, "The far field at rest"; flora_motion.h; R152): the
  // frame's `FloraFieldFrame`, or 0 for no rule. On every dispatch, the camera's and the
  // cascades', an entry of a field instance whose every root is past the block's rest distance
  // takes no block: the pool pass would write its rest position, so every reader draws it from the
  // grid and the pool pass does not run for it. It took the block from 112 to 120 bytes, within
  // the 128 every device pushes.
  u64 field = 0;
  // **The dense list** (R295; docs/experiments/deform-dispatch.md): this dispatch's region of the
  // deforming entries, or 0 for none. Word 0 is the count, which pass 2 zeroes; from byte 16 on,
  // pass 3 writes the whole list's index of every entry it places, in no fixed order. The pool pass
  // is then dispatched over the count rather than over the runs (`k_deform_dense_entries`). It
  // took the block from 120 to the 128 every device pushes.
  u64 dense = 0;
};
static_assert(sizeof(DeformAllocParams) == 128);

// `DeformParams::max_entries`'s top bit: the pool pass reads its entries from a dense list
// (`DeformAllocParams::dense`) rather than from a run. `visible_count` is then the list's region
// (count, then entries from byte 16), `visible` the whole visible list, `visible_offset` 0, and the
// rest of `max_entries` the list's capacity. Every entry it names has a block; the pass writes the
// bytes the run's dispatch writes, block for block (R295).
inline constexpr u32 k_deform_dense_entries = 1u << 31;
// The bytes a dense list's region starts with: the count word, padded to 16.
inline constexpr u64 k_deform_dense_header = 16;

inline constexpr u32 k_deform_workgroup_size = 128;   // numthreads in deform.slang
inline constexpr u32 k_deform_alloc_workgroup = 256;  // numthreads in deform_alloc.slang
// The most workgroups passes 1 and 3 dispatch; past it they stride over the tiles. Enough to fill
// a 170-SM card several groups deep, and few enough that the groups a short cut leaves without a
// tile (they read the run's count words and leave) cost nothing measurable.
inline constexpr u32 k_deform_alloc_max_groups = 2048;
// Tiles a dispatch over `views` runs of at most `pair_count` entries can have: every view's run
// rounded up to whole tiles.
inline constexpr u32 deform_alloc_tile_capacity(u32 views, u32 pair_count) noexcept {
  return views * ((pair_count + k_deform_alloc_workgroup - 1) / k_deform_alloc_workgroup);
}
inline constexpr u32 deform_alloc_group_count(u32 views, u32 pair_count) noexcept {
  const u32 tiles = deform_alloc_tile_capacity(views, pair_count);
  return tiles == 0 ? 1u : (tiles < k_deform_alloc_max_groups ? tiles : k_deform_alloc_max_groups);
}

// Mirrors HizParams in hiz_build.slang: the push constants of **one dispatch**, which folds a
// 32 x 32 tile of mip `src_mip` down through up to `k_hiz_levels_per_dispatch` further mips in
// shared memory. The destination mips are contiguous behind the source, so the shader walks
// their offsets and extents the way hiz_layout() does rather than being handed an array of them.
//
// **48 bytes, not the 40 it was**: `coverage` was appended when the resolve started skipping
// empty tiles. The mask is this pass's by-product — the from_visibility dispatch already reads
// every word of the visibility buffer and its workgroup is exactly one tile — so the address had
// to reach it, and there was no spare word: every other field is in use and an address needs
// eight bytes. The block is push constants, well under the 128-byte limit.
struct HizParams {
  u64 src = 0;       // u64[] visibility buffer (from_visibility) or f32[] of mip src_mip
  u64 pyramid = 0;   // f32[] from hiz_layout(): this view's mips back to back
  u64 coverage = 0;  // u32[] one per 32 x 32 tile; 0 writes none. Only from_visibility writes it.
  u32 width = 0;     // mip 0's extent, which every mip's extent is derived from
  u32 height = 0;
  u32 src_mip = 0;     // which mip `src` holds
  u32 src_offset = 0;  // element offset of mip `src_mip` in `pyramid` (hiz_layout's offsets[m])
  u32 levels = 0;      // reductions written: mips src_mip + 1 .. src_mip + levels
  u32 from_visibility = 0;  // 1: src is the u64 visibility buffer and mip src_mip is written too
};
static_assert(sizeof(HizParams) == 48);

// Tiles in one row of a `hiz_build.slang` coverage mask over a region `extent` pixels wide: one
// per workgroup of the from_visibility dispatch, which is what makes the mask free.
inline u32 hiz_coverage_pitch(u32 extent) noexcept { return (extent + 31) / 32; }

inline constexpr u32 k_cull_workgroup_size = 64;  // numthreads in cluster_cull.slang
inline constexpr u32 k_hiz_workgroup_size = 16;   // numthreads in hiz_build.slang (16 x 16)
inline constexpr u32 k_hiz_tile = 32;             // source texels one workgroup folds, per side
// 32 -> 16 -> 8 -> 4 -> 2 -> 1: the halvings a 16 x 16 workgroup can do in shared memory.
inline constexpr u32 k_hiz_levels_per_dispatch = 5;

static_assert(offsetof(CullParams, eye) == k_cull_params_eye_offset);
static_assert(offsetof(CullParams, sw_args) == k_cull_params_sw_args_offset);

inline void set_frustum(CullParams& params, const Frustum& frustum) noexcept {
  params.plane_count = frustum.plane_count;
  for (u32 i = 0; i < 6; ++i) {
    params.planes[i] = i < frustum.plane_count
                           ? Vec4{frustum.planes[i].normal.x, frustum.planes[i].normal.y,
                                  frustum.planes[i].normal.z, frustum.planes[i].d}
                           : Vec4{};
  }
}

// One thread per (instance, cluster) pair.
inline u32 cull_group_count(u32 pair_count) noexcept {
  return (pair_count + k_cull_workgroup_size - 1) / k_cull_workgroup_size;
}

// The instance pass (R16, CullParams::items): one thread an instance in workgroups of
// `k_cull_workgroup_size`, and an item — a workgroup of the pair pass — `k_cull_item_pairs` pairs
// of one instance. A run's items are at most an instance's one plus a pair in `k_cull_item_pairs`
// beyond it: `cull_item_capacity` of them.
inline constexpr u32 k_cull_item_pairs = 32;
inline u32 cull_item_capacity(u32 instance_count, u32 pair_count) noexcept {
  return instance_count + (pair_count + k_cull_item_pairs - 1) / k_cull_item_pairs;
}

inline u32 hiz_mip_extent(u32 extent, u32 mip) noexcept {
  return (extent + (1u << mip) - 1) >> mip;
}

// Number of mips down to 1 x 1.
inline u32 hiz_mip_count(u32 width, u32 height) noexcept {
  u32 mips = 1;
  while (hiz_mip_extent(width, mips - 1) > 1 || hiz_mip_extent(height, mips - 1) > 1)
    ++mips;
  return mips < k_hiz_max_mips ? mips : k_hiz_max_mips;
}

// Fills `offsets` (element index of each mip, back to back) and returns the total element
// count of the pyramid for a `width` x `height` mip 0.
inline u32 hiz_layout(u32 width, u32 height, u32 offsets[k_hiz_max_mips]) noexcept {
  const u32 mips = hiz_mip_count(width, height);
  u32 total = 0;
  for (u32 m = 0; m < k_hiz_max_mips; ++m) {
    offsets[m] = total;
    if (m < mips) total += hiz_mip_extent(width, m) * hiz_mip_extent(height, m);
  }
  return total;
}

// Workgroups along one axis of a dispatch whose **source** mip is `extent` texels wide, each
// folding `k_hiz_tile` of them.
inline u32 hiz_group_count(u32 extent) noexcept { return (extent + k_hiz_tile - 1) / k_hiz_tile; }

// How many dispatches a pyramid of `mips` mips takes: the first writes mip 0 and up to five
// more, each further one reads the last mip written and writes up to five. A single-mip pyramid
// still takes the one dispatch that copies the depth word.
inline u32 hiz_dispatch_count(u32 mips) noexcept {
  if (mips <= 1) return 1;
  return (mips - 1 + k_hiz_levels_per_dispatch - 1) / k_hiz_levels_per_dispatch;
}

// The source mip of dispatch `d` of that chain, and how many reductions it writes.
inline u32 hiz_dispatch_src_mip(u32 d) noexcept { return d * k_hiz_levels_per_dispatch; }

inline u32 hiz_dispatch_levels(u32 mips, u32 d) noexcept {
  const u32 done = hiz_dispatch_src_mip(d);
  const u32 left = mips > done + 1 ? mips - 1 - done : 0;
  return left < k_hiz_levels_per_dispatch ? left : k_hiz_levels_per_dispatch;
}

}  // namespace engine::gfx

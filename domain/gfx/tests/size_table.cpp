// Size table for domain/gfx (ADR-0019). These are the blocks the GPU reads: push constants, and
// parameter and descriptor structs behind device addresses, so their layouts are part of the
// shader contract as well as the footprint budget. Changing one means changing its mirror in
// every shader that reads it.
#include <core/base/size_table.h>
#include <domain/gfx/canopy.h>
#include <domain/gfx/cluster_acceleration.h>
#include <domain/gfx/cluster_cull.h>
#include <domain/gfx/commands.h>
#include <domain/gfx/crown_prior.h>
#include <domain/gfx/decal.h>
#include <domain/gfx/dispatch.h>
#include <domain/gfx/flora_motion.h>
#include <domain/gfx/formation.h>
#include <domain/gfx/gi_cache.h>
#include <domain/gfx/glossy_reflect.h>
#include <domain/gfx/lamp_shadow_map.h>
#include <domain/gfx/light_grid.h>
#include <domain/gfx/ground_detail.h>
#include <domain/gfx/lamp_picture.h>
#include <domain/gfx/motion.h>
#include <domain/gfx/overhead.h>
#include <domain/gfx/path_trace.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/ray_visibility.h>
#include <domain/gfx/resources.h>
#include <domain/gfx/rhi.h>
#include <domain/gfx/rt_cache_keep.h>
#include <domain/gfx/rt_keep.h>
#include <domain/gfx/sky.h>
#include <domain/gfx/snow_cover.h>
#include <domain/gfx/standing_water.h>
#include <domain/gfx/vertex_color.h>
#include <domain/gfx/visibility_resolve.h>
#include <domain/gfx/water_live_grid.h>
#include <domain/gfx/water_spectrum.h>
#include <domain/gfx/water_swash.h>
#include <domain/gfx/water_whitecaps.h>
#include <domain/gfx/wet_reach.h>
#include <domain/gfx/wet_surface.h>
#include <domain/gfx/wind.h>
#include <domain/gfx/wind_place.h>

#include <cstddef>
#include <type_traits>

using namespace engine;

// 64, not 32: a MeshDesc also says where a *deformed* instance's positions come from — the
// frame's deformed-vertex pool, the per-entry allocation table into it, the mesh's cluster
// templates, and (the eighth word) its per-vertex skin bindings (docs/plan/04-renderer.md §4.3,
// docs/plan/05-simulation.md §5.11). The addresses ride on the mesh because the rasterizers'
// push block is full at its 128-byte limit and every position read already holds the MeshDesc;
// the binding stream in particular is per vertex, so it is the mesh's and not the instance's.
// **Still 64 with the per-frame pool suballocation**: `deform_slots` took over the word that held
// the `DeformDesc[]` address, because a position reader now needs the visible entry's block base
// and not the instance's deformer.
ENGINE_EXPECT_SIZE(64, 8, gfx::MeshDesc);

// 48, up from 16, because the deformer became a **chain of stages** rather than one exclusive
// mode (gfx.md, "The deform chain"). What was added is exactly what is per *instance*: the stage
// mask took over the kind word, `weights` is the morph weights of the two morph stages (one array
// with the static half first, because two addresses would cost eight bytes on every deformed
// instance to say the same thing), `cache` is where the static stage's kept result lives, and
// `first_channel`/`channel_count`/`first_vertex` are what index the weights and the cache. What
// is per *mesh* — the channel records, the slice directory, the delta streams — is deliberately
// **not** here and not in `MeshDesc` either, which is full at 64 bytes and which every position
// read in the renderer holds: those are scene-wide arrays behind `DeformParams::morph`. One pad
// word was left, and the flora stage took it (`first_part`, its run of the frame's part poses).
ENGINE_EXPECT_SIZE(48, 8, gfx::DeformDesc);

// 16: what the static shape stage keeps per vertex of a cached instance's mesh — the displaced
// position and its octahedral normal. The normal is in it because a cache of positions alone
// would leave the stage's morph scan running every frame for the normals, which is the cost the
// cache exists to remove; sixteen bytes is also one aligned load rather than two.
ENGINE_EXPECT_SIZE(16, 4, gfx::DeformCacheVertex);

// 48: the scene's morph stream, one block behind `DeformParams::morph` the way `StreamParams`
// sits behind `CullParams::streaming`. Six addresses, read once per workgroup rather than once
// per vertex, which is why they are an indirection and the pool's own addresses are not.
ENGINE_EXPECT_SIZE(48, 8, gfx::MorphParams);

// 16: the frame's pool allocator, one record in a device buffer. Four counters, and it is copied
// into the per-slot statistics block and read one frame late like the visible counts.
ENGINE_EXPECT_SIZE(16, 4, gfx::DeformAlloc);

// 104, not 88: the chain gained the morph stream's block address and the deformed normal pool's.
// Both are null for a scene with no morph channels, so the pass then runs the instructions it ran
// before them. The 128-byte push limit is why the morph stream is one address and not six.
// 112, not 104: the terrain stage's table of levels (`terrain`), null for a scene with none, so
// every other scene's pool pass runs the instructions it ran before (renderer.md, "The dunes in
// time-lapse").
// 128, not 112: the flora stage's motion vertex stream and its frame's part-pose table (`motion`,
// `flora`; renderer.md, "The flora stage"), both null in a scene with no swaying tree. That is the
// push block's 128-byte limit, so the next address this pass needs goes behind one of these.
ENGINE_EXPECT_SIZE(128, 8, gfx::DeformParams);
// 80: one part's pose for a frame (flora_motion.h) — the 3x4 its ancestors' bends carried it to,
// then its pivot and bend angle, then the bend's axis with an at-rest flag. A vertex reads one.
ENGINE_EXPECT_SIZE(80, 4, gfx::FloraPartPose);
// The field kind (R95): a blade is its root and length, one float4 load; the frame's field is the
// eye, the wind and flutter clock, four waves' vectors, phases and shares, and the walker — 160
// bytes, two poses' room at the head of each region, so the trees' poses keep their indices.
// 240, not 160 (R152): the far field at rest — the distance, the fade, the roots' reach, the
// walker's, and the scene's field records — in a third pose's room, since the allocator and the
// chain's records read the rule from the same block the pool pass poses from.
ENGINE_EXPECT_SIZE(16, 4, gfx::FloraFieldPart);
ENGINE_EXPECT_SIZE(240, 4, gfx::FloraFieldFrame);
// W222: a trail cell, mirrored by deform.slang's `TrailCell`: the lean as two snorm16 and its tick.
ENGINE_EXPECT_SIZE(8, 4, gfx::TrailCell);

// A terrain level's height field and its frame (gfx.md, "The deform chain"; renderer.md, "The dunes
// in time-lapse"): 24 bytes a field — the heights' address, the window's lattice origin and its
// size — and 96 a level: two fields, the lattice's origin and spacing, the blend, the padding its
// spheres take while its fields have moved away from its rest heights, and the square the next
// finer level draws. Written per frame into a host-visible table the cull pass and the pool pass
// read through one address each.
ENGINE_EXPECT_SIZE(24, 8, gfx::TerrainField);
ENGINE_EXPECT_SIZE(96, 8, gfx::TerrainLevelDesc);

// 72: the allocator's push block. One dispatch per run of the visible list, one workgroup, every
// view inside it — so it carries the run and the view count rather than a per-view block.
// 80, not 72 (R95): `rest_beyond_m` took the pad word and `eye` was added, so the cascades'
// dispatch gives no block to an entry whose caster policy or distance says it casts at rest.
// 96, not 80 (R104): the allocator became three passes over tiles of 256 entries, and `blocks`
// (the tiles' scratch) and `groups` (passes 1 and 3's group count, which they stride by) were
// added, with a pad word to keep the eight-byte alignment. Still well inside 128 bytes.
// 112, not 96 (R103): `rest_padding_m`, one length per cascade of the cascades' dispatch, under
// which a deformed instance's reach lets that cascade draw it at rest. Still inside 128 bytes.
// 120, not 112 (R152): `field`, the frame's field block, by which a field instance wholly past its
// rest distance takes no block on any dispatch. Still inside 128 bytes. 128, not 120 (R295):
// `dense`, the dispatch's region of the deforming entries the pool pass is dispatched over.
ENGINE_EXPECT_SIZE(128, 8, gfx::DeformAllocParams);

// Unchanged at 96: `deform` took one of the three pad words and `bounds_padding` a second, so a
// deformed instance can say how far its vertices leave their rest positions without the record
// growing. `terrain` took the last: the frame's terrain level an instance draws, for the cull
// pass's hole test and the pool pass's terrain stage. None is left.
// Still 96 with world cells (ADR-0053, 2026-10-05): the 4x4 world matrix became a 3x4 from mesh
// space to the instance's 64 m cell (48 bytes, the translation column being the WorldCell's local)
// and the i32 cell (12 bytes); the matrix's unused fourth row paid for both, and one pad word is
// left. A 4x4 beside a WorldCell would have been 120.
ENGINE_EXPECT_SIZE(96, 4, gfx::InstanceDesc);

// The frame's origin as the passes read it: a WorldEye in three float4 rows (ADR-0053).
ENGINE_EXPECT_SIZE(48, 4, gfx::FrameEye);
// The motion pass's block and its moved table's entry (motion.h; mirrored in motion.slang).
ENGINE_EXPECT_SIZE(432, 8, gfx::MotionParams);
ENGINE_EXPECT_SIZE(64, 4, gfx::MovedInstance);

// Still 128 with world cells (2026-10-05): `eye`, the address of the frame's origin, took the
// unread `triangles_per_cluster` and the word the extent's two halves now share.
ENGINE_EXPECT_SIZE(128, 8, gfx::ClusterDrawParams);

// 128, not 120: the emit pass reads the MeshDesc array to find a deformed instance's pool and a
// cluster's template, and `instantiate` replaced the pad word. Still 128 with multi-view: `views`
// took over the word that held the CLAS set's capacity, because a visible run's count is bounded
// by `pair_count` anyway (docs/plan/04-renderer.md §4.6).
// 144, not 128: the scene's material table and material per cluster, so an alpha-tested pair is
// built non-opaque (renderer.md, "Alpha-tested geometry"). Past the 128 bytes of push constants
// every device guarantees, which this pass may take: it runs only on devices with
// VK_NV_cluster_acceleration_structure, and every one of them has 256.
// 152, not 144: the drop order, which spends a frame's capacity nearest rank first (renderer.md,
// "The ray tracing chain's memory", 2026-10-25).
// 176, not 160: the resident cluster structure cache's tables and the frame's stamp (renderer.md,
// "The resident cluster structure cache", R101); the compact hit entries had taken 160.
// 200, not 192 (R152): `field`, the frame's field block, by which a field instance wholly past its
// rest distance references the cache instead of being built (renderer.md, "The far field at rest").
ENGINE_EXPECT_SIZE(208, 8, gfx::ClusterRecordParams);  // W51-5: run_length, a pad word
// The cache's tables, read through an address (R101). 120, not 112: the args block its passes
// are dispatched from, so a pass with nothing to do dispatches no thread (R106). 136, not 120
// (R268): `other`, the address of the second slot class's block, with `small_most` and `class_index`,
// by which a key finds the class its cluster's triangle count puts it in.
ENGINE_EXPECT_SIZE(136, 8, gfx::ClusterCacheTables);
// The keep block a frame past its chain's capacity cuts through (rt_keep.h, R174): the frame's eye,
// four addresses and the keys' length, read by `clas_records.slang`'s keep passes through
// `ClusterRecordParams::keep`.
ENGINE_EXPECT_SIZE(88, 8, gfx::ClusterKeepTables);
// The key block of a frame short of its structure cache and its own set (rt_cache_keep.h, R190):
// six indirect dispatches, the cut and the counts it was made from, 32 words the device writes.
ENGINE_EXPECT_SIZE(128, 4, gfx::ClusterCacheKeyBlock);
// tlas_references.slang's push block: two addresses and the count (2026-10-04).
// 80, not 24: the instance table and the frame's eye, because the dispatch writes each record's
// transform from the eye every frame as well as its reference (ADR-0053, 2026-10-05).
// 88, not 80: the per-mesh table of static structures, which a rigid form's instance takes its
// reference from instead of this frame's build (renderer.md, "Static structures for rigid forms",
// 2026-10-25).
// 120, not 88: the ranges' bottom-level records, the same without the empty ones, each instance's
// place among those and their count — the module's second entry point compacts them so the
// bottom-level build is over the instances that drew something and not over every instance slot
// (renderer.md, "The bottom-level build is over what the frame drew", R143, 2026-11-10).
// 128, not 120: G249's radius inside which a field-kind instance is a caster, and its pad.
ENGINE_EXPECT_SIZE(128, 8, gfx::TlasReferenceParams);
// clas_chunks.slang's push block: the frame's built count, the chunks' counts, and how the
// capacity is cut into chunks (renderer.md, "The frame's set stands in chunks", R152).
ENGINE_EXPECT_SIZE(32, 8, gfx::ClusterChunkParams);

// 416, not 400: geometry streaming appended the address of its own block plus the two counts that
// bound every index the shader writes — the page table's length and the request buffer's capacity
// (docs/plan/04-renderer.md §4.9, docs/subsystems/gfx.md). The address is null for a scene that is
// uploaded whole and the pass then runs the instructions it always ran, which is why a
// non-streamed picture is byte-identical; the two counts went beside it rather than into
// `StreamParams` because a bound has to be readable before the block it bounds is dereferenced.
// 432, not 416: the shadow casters' run and its counter (docs/subsystems/geometry.md, "Normal
// cones"). Both null keep the cone test dropping what it rejects, which is every caller but the
// renderer with ray-traced shadows on, so every picture without shadows is byte-identical.
// 448, not 432: the vertex path's indexed draw — the run's header the cull allocates each hardware
// survivor's triangles under, and the records it writes the survivor to (gfx::VertexDrawHeader).
// Only `cull_vertex_main` reads them; `cull_main` is compiled without that code, which is why the
// mesh path's cull costs what it did (docs/experiments/e1-pascal-rerun.md, "After").
// 464, not 448: the visibility id became the scene's pair instead of the visible entry, so that a
// depth tie is settled by the scene's order and not by the append's (gfx.md, "The tie rule"), and
// the resolve needs the way back: `pair_entries`, this view's pair-to-entry table the pass writes
// for every pair it draws, and the two run bases an entry is counted from.
// 480, not 464: the terrain levels' table (`terrain`), so a cluster of a terrain level wholly
// inside the square a finer level draws is dropped before any test that costs; eight bytes of pad
// keep the block a whole number of float4 rows.
// 528, not 480: the frame's eye (`FrameEye`), which every instance is measured from before any
// test, and which the rasterizers read through `ClusterDrawParams::eye` (ADR-0053, 2026-10-05).
// 1680, not 528: the off-frustum shadow casters' volumes (roadmap R54, renderer.md "Shadows") —
// five convex volumes of up to thirteen planes each (the view's frustum swept towards the key
// light, and the hulls of the frustum and up to four point lights), a reach sphere and a plane
// count each, and the volume count. Appended behind `eye`, so every field before it keeps its
// offset
// (`k_cull_params_eye_offset`); the block is read through an address, and the pass reads the
// volumes only for a pair the frustum rejected in a frame that keeps casters.
// 1712, not 1680: the mask tables (`MaskTables`: the material table, the material per cluster and
// the vertex attributes) right after `eye`, so a rasterizer that reads the eye through
// `ClusterDrawParams::eye` reaches them too (renderer.md, "Alpha-tested geometry"); the caster
// volumes moved 32 bytes back, and nothing reads them by offset.
// 1744, not 1712: the caster horizon and its pad (renderer.md, "Shadows", R94) and `cascade`, the
// cascade a block culls for, with three words of padding (R95); both landed on 2026-10-25 and the
// merge keeps both, in that order, as cluster_cull.slang mirrors them. 1760, not 1744: the
// hand-off's clock and its three words of padding (G136, renderer.md, "The hand-off by distance").
// 1776, not 1760: the scene's pair table (W6, renderer.md, "Instances that come and go"), which
// gives a pair its instance in one load and rejects a hole without the search, and two words of
// padding to a whole float4 row; appended, so every field before it keeps its offset. 1792, not
// 1776: the instance pass's items, their arguments and the meshes' bounds (R173, renderer.md, "The
// cull culls instances first"), the first in W6's two pad words. 1808, not 1792: the cross-fade's
// turn (R158 leg 3, `fade_turn`) in a 16-byte row of its own after R173's fields, three words of
// padding; R158 had taken a pad word R173 also took, and the stack kept R173's offsets. 1840, not
// 1808: R188's nodes (renderer.md, "Nodes before instances") — their count in the first of the
// cross-fade's pad words, then the node table, a run's node items, the measure list and the guard,
// and a pad word to a whole float4 row; appended, so every field before them keeps its offset.
// 1856, not 1840: a run's capacity and its drop counter (W51-5, renderer.md, "The visible list's
// runs are sized by the frame"), written on a base without R188's nodes and taking the same pad
// words; the batch 71 stack appended them after the nodes, in R188's pad word and a row of their
// own (a pad word, the counter's address, a pad to a whole float4 row). Still 1856: R206's LOD caps
// took the last pad word for their table's address (`sway_lod`) and the pad word after
// `run_capacity` for the table's count (`sway_lod_count`, R206-H1), so no pad word is left.
// 1888, not 1856: the pairs the keep drops whole (G285, renderer.md, "The hand-off by distance")
// — the frame's deform records, the meshes' motion records and the word that turns the test on,
// with three pad words to a whole float4 row; appended, so every field before them keeps its
// offset. The addresses are read only for a pair of an instance the keep thins.
// 1904, not 1888: R188's census flags and retest list have the three pad words behind `field_cut`,
// and G274's caster rungs (a count, a pad word, the table's address) are a row of their own
// behind them. Both rows were written for those pad words; the join gave them to R188, whose
// device cases had run, and appended G274's, so every field before them keeps its offset.
ENGINE_EXPECT_SIZE(1904, 8, gfx::CullParams);
// R188's node (renderer.md, "Nodes before instances"): a sphere, its first slot, a packed span,
// its terrain level and its anchor slot, read a thread a node by the node pass; mirrored in
// scene.slang. And an entry of the measure list the CPU stages a frame.
ENGINE_EXPECT_SIZE(32, 4, gfx::CullNodeDesc);
ENGINE_EXPECT_SIZE(16, 4, gfx::CullNodeListEntry);
ENGINE_EXPECT_SIZE(32, 8, gfx::MaskTables);
// The mask test reads one word of a material by offset (scene.slang,
// `k_resolve_material_flags_offset`).
static_assert(offsetof(gfx::ResolveMaterial, flags) == 44);

// The vertex path's indexed draw, per run: the header is the draw's, the fallback's and the
// expansion's indirect arguments in one aligned block; a record is the entry the vertex stage reads
// instead of the visible list; the expansion's push block is five addresses.
ENGINE_EXPECT_SIZE(64, 4, gfx::VertexDrawHeader);
ENGINE_EXPECT_SIZE(16, 4, gfx::VertexDrawRecord);
ENGINE_EXPECT_SIZE(48, 8, gfx::VertexExpandParams);
ENGINE_EXPECT_SIZE(32, 8, gfx::FoldArgsParams);  // T165: fold_args.slang's push constants

// 64: eight addresses, no counts — the page table and the per-cluster tables the drawing rule
// reads, and the three feedback arrays it writes. It is read through a device address rather than
// pushed, because `CullParams` is itself addressed and one more indirection costs one load per
// dispatch while eight more words in the pushed block would cost every pass that never streams.
ENGINE_EXPECT_SIZE(64, 8, gfx::StreamParams);

// 48, not 40: `coverage` was appended when the resolve started skipping 32 x 32 tiles with
// nothing in them. The mask is this pass's by-product — the from_visibility dispatch reads every
// word of the visibility buffer and its workgroup is exactly one tile — so its address has to
// reach the shader, and every other word of the block is in use. The block is push constants and
// is nowhere near the 128-byte limit. Folding six mips per dispatch did *not* change the size:
// the destination mips are contiguous behind the source, so the shader walks their offsets the
// way hiz_layout() does instead of being handed one source and one destination.
ENGINE_EXPECT_SIZE(48, 8, gfx::HizParams);

// 256, not 224: one resolve runs per view of a `renderer::ViewSet`, so the block carries that
// view's rectangle of the color target — the origin it takes off SV_Position and the extent it
// bounds against, four words where one pad word used to be — and the three Panini parameters that
// resample a wide rectilinear source into the picture (docs/plan/04-renderer.md §4.6). Every one
// of them is zero for a single rectilinear view, and the shader's arithmetic then reduces to what
// it was, which is why the single-view pictures are byte-identical.
//
// 272, not 256: `sky_is_clear` took one of the two remaining pad words — the pass clears the
// target to `sky`, so an empty pixel is a fragment that would write what is already there and is
// discarded instead — and `coverage` plus its pitch added the sixteen bytes after it, which is
// the address of the Hi-Z build's per-tile mask and the only way to skip *reading* a 64-bit
// visibility word for a pixel with nothing in it. Both are zero for a caller that fills neither,
// and the shader then writes the sky and reads every word, exactly as it always did.
// 288, not 272: `normal_pool` is the deformed shading normals the deform chain writes beside the
// positions, and it is an address because the resolve reads it per covered pixel. It is zero for
// every frame with no morph channels, and the shader then reads the rest attribute stream exactly
// as it did, which is what keeps those pictures byte-identical.
// 304, not 288: the visibility id became the scene's pair (docs/subsystems/gfx.md, "The tie
// rule"), so the resolve decodes it through the scene's pair table (`pairs`, one load, as
// `visible[entry]` was) and reaches the entry through the view's pair-to-entry table
// (`pair_entries`) only for a deformed instance's pool block. The old pad word went to
// `pair_entries`; `pairs` added the sixteen bytes after it.
// Still 304 with cascaded shadow maps: `shadow_maps`, the address of the block below, took the pad
// word behind `pairs`. It is zero for every frame that draws no maps.
// 320, not 304: `ground`, the ground's albedo, beside `sky` and `sun` (2026-09-25). The resolve's
// hemisphere ambient took a lower half of its own — the ground lit by the frame's sun and sky —
// so a face turned towards the ground is lit by it (docs/subsystems/renderer.md, "The sky above,
// the ground below"). Three floats with no pad word left to take them, so the block grew a row.
// 336, not 320: `ground_detail`, the address of the ground's detail block below (2026-09-29), and a
// pad word to keep the block a whole number of float4 rows. Zero for every frame that draws none.
// Still 336 with the sky (2026-09-30): `sky_params` took that pad word and `sky_view` the one
// beside `coverage_pitch`.
// 352, not 336: `dither_steps`, the colour target's code steps the output encode dithers by
// (2026-10-04, display.h, ADR-0052), with no pad word left to take it, and three pad words to keep
// the block a whole number of float4 rows. Zero is no dither, the encode as it was.
// 400, not 352: the frame's eye, which a triangle is fetched relative to (ADR-0053, 2026-10-05).
// Still 400 with the scene grid's UV frame (`terrain_uv_x0_mm`, `_z0_mm`, `_per_mm`, 2026-10-06):
// it took the three pad words behind `dither_steps`. A world tile's UVs are from its corner, and
// its material's lookup places the corner in this frame (renderer.md, "The ground's tiles are
// placed at their corners").
// 416, not 400: the output's display — the encoding (SDR, PQ, scRGB), paper white and the peak in
// nits — for the HDR encodes E39 measures (display.h, "HDR output"; 2026-10-09). No pad word was
// left, so it is a row of its own. 432, not 416: the cross-fade's table for the shadow rays
// (`fade`, R91; renderer.md, "The cross-fade"), a row of its own again. 448: `hit_entries` and
// the hybrid's ray distance and band (R100, R102). 464, not 448: the opaque shadow proxy's
// coverage table, its length and threshold (R109; renderer.md, "The opaque shadow proxy"). 480,
// not 464: the open sea's instance and water material (S93; water.md, "To the horizon"), a row of
// its own that only the resolve's water modules declare. 496, not 480: the half pass's answers and
// the view's full-rate columns (R126; renderer.md, "A shading rate by region"), a row of its own.
// 544, not 496: the world-space cache's cells, flags, frame, count, stride and level scale (R69;
// renderer.md, "Indirect light: the world-space cache"), two rows of their own; then the wet band's
// records and their count (S97; water.md, "The shore"), a row of its own that only the resolve's
// water modules declare. 560, not 544: the sun's casters solid by region and by distance — the
// two receiver distances and the side columns (R139; renderer.md, "The sun's masks by region and
// by distance"), a row of its own that every module declares. 576, not 560: the cache's samples
// round the eye — the directions a frame and their grid's columns (R69 stage 4; renderer.md,
// "Indirect light", "Stage 4"), a row of its own that only the sample pass reads. 592, not 576:
// the crowns' priors — the table's address and the meshes it covers (R69 stage 7; renderer.md,
// "Indirect light", "Stage 7"), a row of its own. 608, not 592: the imported streams' address
// (`extra`, roadmap G2; gfx.md, "The author's tangent frame"), a row of its own. 624, not 608: the
// cap on the lights' shadow rays — the count's address, the rays and the share (R213; renderer.md,
// "A cap on the shadow rays a pixel traces"), a row of its own. 640, not 624: a reflection's far
// field — its slot and sun bit, the shell's radius, its reach and the pane's own margin (R260;
// docs/experiments/reflection-reach.md, "The far field"), a row of its own. 656, not 640: the sun's
// contact shadow in the grass (G249 candidate c), a row of its own after R260's (the two rows
// were written apart on one base and laid in the order batch 80's join carried them).
// 672, not 656: thin live water on the ground — this frame's live grids' address and their count
// (R273; water-shading.md, "Thin live water on the ground"), a row of its own that only the water
// modules read. 688, not 672: the canopy's own attenuation (G250) — the motion stream's address,
// the canopy's leaf area over Campbell's denominator, and the stream's record count — a row of its
// own, joined after R273's (batch 98) but laid before it, at 656, so that R273's row, which only
// the water modules declare, stays the block's last. 704 since W370's row after R273's: the host's
// answer at the eye (its flags and depth, two pad words), which only the water modules declare.
// 720, not 704: the sward vertex's own shade (G245) — the records' address and their count, then
// R455's `sun_disc_word` — a row that every module declares, at 672 before the water modules' rows.
// 736, not 720: where a view's glossy block is (R456) — its offset from the lights and three pad
// words — a row of its own that every module declares, laid at 688 before the water modules' rows.
// 752, not 736: each mesh's own canopy (G304) — the table's address, the meshes it covers and the
// near casters' radius — a row of its own at 704, before the water modules' two as G250's is.
ENGINE_EXPECT_SIZE(752, 8, gfx::ResolveParams);
// One per view of a frame that draws glossy reflections (R456; glossy_reflect.slang mirrors it):
// this frame's motion and last frame's visibility, the phase, the form and the pairs' bound.
ENGINE_EXPECT_SIZE(32, 8, gfx::GlossyFrame);
// G304: a mesh's canopy, whole and undrawn, each over Campbell's denominator: two floats read as a
// float2 by the resolve's `canopy_leaf_area`.
ENGINE_EXPECT_SIZE(8, 4, gfx::CanopyArea);
// One per mesh of a scene with crowns, mirrored on the GPU (gi_cache.slang, `CrownPrior`): where
// the mesh's grid of its own shade is, in mesh space and in the table's bytes (crown_prior.h).
ENGINE_EXPECT_SIZE(32, 4, gfx::CrownPriorDesc);
// The world-space cache's cell and one of its guides (R171's fifth leg; renderer.md, "R171: where
// a dark room's light comes from"), laid over the cache's buffer by gi_update.slang and
// gi_guide.slang: a guide is eight words, 128 shares as u16 and 128 frame sums as u32.
ENGINE_EXPECT_SIZE(32, 4, gfx::GiCell);
ENGINE_EXPECT_SIZE(800, 4, gfx::GiGuide);
// R564: the bounce's list of hits, behind the guides in the same buffer (gi_split.slang): a view's
// block's head, and a hit.
ENGINE_EXPECT_SIZE(64, 4, gfx::GiHitListHeader);
ENGINE_EXPECT_SIZE(80, 4, gfx::GiHitRecord);

// The shore's record (S97; water.md, "The shore"), mirrored by water.slang's WaterShore. 64 since
// S94: the swash's run-up, period, drain, slope, tide, wave height, foam and shore widths, and the
// water material's index, by which the branch finds its body's record. 96 since S99: a channel
// stretch's two points (x, z, surface height, half width), so a channel's banks are records too.
// 112 since S100 (rebased on S99, 2026-11-09): the body's surface (`WaterSurface`'s address), which
// the branch shades a lifted body by and the swash takes its phase from, and a pad to keep the
// stride a multiple of 16; its alignment 8 from the address.
ENGINE_EXPECT_SIZE(112, 8, gfx::WaterShore);
// The wet ground's reach table's header (R330), after the last shore record, mirrored by
// wet_reach.slang's `WetReach`: a multiple of 16, so the cells after it stay aligned with it.
ENGINE_EXPECT_SIZE(48, 4, gfx::WetReach);
// The wet surfaces' record, words and bands (W408), mirrored by wet_surface.slang: each one entry of
// the material table, so each is a `ResolveMaterial`'s 128 bytes.
ENGINE_EXPECT_SIZE(128, 4, gfx::WetSurfaceRecord);
ENGINE_EXPECT_SIZE(128, 4, gfx::WetSurfaceWords);
ENGINE_EXPECT_SIZE(128, 4, gfx::WetSurfaceBand);
// One mesh's vertex colours (R244), behind the imported stream, read as four words by
// material.slang's `vertex_color_tint`.
ENGINE_EXPECT_SIZE(16, 4, gfx::VertexColorRun);
// An open body's whitecaps (W133), after its wave table's sixteen waves, mirrored by
// water_whitecaps.slang's `WaterWhitecaps`: a multiple of 16, inside the table's fifth entry.
ENGINE_EXPECT_SIZE(64, 4, gfx::WaterWhitecaps);
// A body's height function (water_swash.h; S100), GPU-mirrored by water_waves.slang's
// `WaterSurface`: the header, then the spectrum's sixteen waves. 624 since S100 stage B: what the
// mesh resolves (three spacings, one in the old pad) and the swell's flag. 632 since S102: the
// run-up's scale and ceiling, from which a pixel finds its own stretch of shore's run-up by the
// slope the field carries there (one in the old pad, one new word and a pad). 648 since S102's
// second pass: the first train's own height (in the old pad) and the second train's height, period
// and wavenumber, and a pad to the address's alignment.
ENGINE_EXPECT_SIZE(648, 8, gfx::WaterSurface);
// A live body's grid (water_live_grid.h; W192, 2026-11-27), GPU-mirrored by deform.slang's
// `WaterLiveGrid` and named by a water record's `cache` word: the state's and the bed's
// addresses, the grid, the level's offset from the datum, the dry depth and the park depth, and
// the resolve's four words to a 16-byte stride (R273: the instance, the water material, the
// terrain mesh and, since 2026-12-16, Manning's n in what was the last reserved word; no change of
// size).
ENGINE_EXPECT_SIZE(64, 8, gfx::WaterLiveGrid);

// The sky (sky.h; docs/subsystems/gfx.md, "The sky"): the air, the lights, the eye, the celestial
// frame, the exposure, the tables' addresses, and a view's inverse projection and pixel angle for
// each of up to eight views — one block a frame, read by the tables' passes, the resolve and the
// reference. The frame's sums the sky pass writes are nine ambient coefficients and four rows.
ENGINE_EXPECT_SIZE(80, 4, gfx::SkyView);
ENGINE_EXPECT_SIZE(1008, 8, gfx::SkyParams);
ENGINE_EXPECT_SIZE(208, 4, gfx::SkyFrame);
// W350: a lit region's glow, read by the tables' passes in their push block (two rows, the table's
// address and a pad), and that block (the parameters' address, a pad, the glow).
ENGINE_EXPECT_SIZE(48, 8, gfx::SkyGlow);
ENGINE_EXPECT_SIZE(64, 8, gfx::SkyPush);

// The ground's detail (ground_detail.h, docs/subsystems/gfx.md "The ground's detail"): the wind,
// the ripples' shape and the kernels' lattice, the filter's slope variance, the slope fade and the
// grain, read through an address once per shaded pixel of a material that carries it. One block a
// frame, shared by every view and by the reference.
// 560, not 224 (2026-10-04, gfx.md "Far from the origin"): the frame the pattern is evaluated in —
// its origin near the eye, and where the ripples', the grain's, the patches' and the streaks'
// lattices stand at it (16 bytes each), then the grainflow's sixteen lane directions (16 each) —
// so no lattice, hash or phase is ever taken of a float32 world coordinate, which has a 3.1 cm step
// 420 km out. The shader's struct is the first 304; it reads the one lane a pixel needs from the
// table behind it. Still one block a frame, and a pixel reads the 80 new head bytes and one lane.
ENGINE_EXPECT_SIZE(16, 4, gfx::GroundLattice);
ENGINE_EXPECT_SIZE(16, 4, gfx::GroundLane);
ENGINE_EXPECT_SIZE(560, 4, gfx::GroundDetailParams);

// The cascaded shadow maps (docs/subsystems/renderer.md, "Shadows"): per cascade its world-to-tile
// matrix and three numbers the filter and the bias need; per frame four cascades, the light's
// frame and the atlas. Read through `ResolveParams::shadow_maps`, once per shaded pixel, so it is
// a device-address block beside the resolve's own rather than more words in it.
ENGINE_EXPECT_SIZE(80, 4, gfx::ShadowCascade);
ENGINE_EXPECT_SIZE(400, 4, gfx::ShadowMapParams);
// R461: a lamp's map and the frame's block of them, right behind the block above in a frame whose
// lamps have maps (`renderer.shadow.lamp_maps`, off): a lamp's place, its tile's three axes with a
// scale in each lane beside them, and which light and which texels. Read at a pixel a mapped lamp
// lights, as the cascades are.
ENGINE_EXPECT_SIZE(80, 4, gfx::LampShadowMap);
ENGINE_EXPECT_SIZE(336, 4, gfx::LampMapParams);

// The ray path's primary block (ray_visibility.slang, mirrored field by field). 256 until R293,
// which added `flags` (the second look's switch) at the end, at offset 256, and three pad words to
// keep it a whole number of float4 rows. The two offsets pin where the shader reads the tail.
ENGINE_EXPECT_SIZE(272, 8, gfx::RayVisibilityParams);
static_assert(offsetof(gfx::RayVisibilityParams, masks) == 224);
static_assert(offsetof(gfx::RayVisibilityParams, flags) == 256);
static_assert(offsetof(gfx::RayVisibilityParams, tie_counts) == 264);  // R298, in R293's pad

// 256: the reference path tracer's block (docs/plan/04-renderer.md §4.8). It is not in a frame
// path — one dispatch per batch of samples, minutes per picture allowed — so it carries all
// eleven scene addresses outright rather than packing them, and the padding keeps it a whole
// number of float4 rows like every other addressed block.
// 272, not 256: `ground`, the same albedo `ResolveParams::ground` carries, so an escaped ray below
// the horizon sees the ground the resolve's hemisphere term puts there (2026-09-25).
// 288, not 272: `ground_detail`, the resolve's block, which the reference draws unfiltered, and a
// pad (2026-09-29). Still 288 with the sky: `sky_params` took the pad (2026-09-30).
// 336, not 288: the frame's eye, as the resolve's (ADR-0053, 2026-10-05).
// 352, not 336: the scene grid's UV frame, the resolve's three words, which a world tile's material
// lookup places its corner in (2026-10-06). The block had no pad word to take them, so it grew a
// row.
// 384, not 368: the frame's fires and lamps, an address and a count where the frame uploaded them
// for the resolve, and a pad (R346, 2026-12-10). The block had no spare word, so it grew a row.
// 432, not 384: what the ground's wetness is read by, the resolve's words by its names (R344,
// 2026-12-22): two addresses, six words, the two measurement bits and a pad, three rows that the
// wet module alone declares.
ENGINE_EXPECT_SIZE(432, 8, gfx::PathTraceParams);
static_assert(offsetof(gfx::PathTraceParams, lamps) == 368);
static_assert(offsetof(gfx::PathTraceParams, water_shores) == 384);
static_assert(offsetof(gfx::PathTraceParams, water_shore_count) == 400);
static_assert(offsetof(gfx::PathTraceParams, water_time_s) == 416);
static_assert(offsetof(gfx::PathTraceParams, shadow_flags) == 424);

// 112, not 64: the occlusion and emissive textures, the occlusion strength, a sampler for each
// slot (two 16-bit halves per word, the base colour keeping `sampler`) and one UV transform (a
// 2x2 matrix and an offset, KHR_texture_transform). The table is read per pixel through the
// cluster's index, so it is a handful of cache lines a frame whatever its size; one transform per
// material rather than one per slot is what kept it from 208 (gfx.md, "The material table").
// R234 (2026-11-25): 128, the dielectric's own reflectance (`specular`, rgb F0 - 0.04 and w 1 - F90,
// KHR_materials_ior and _specular), for which no word of the 112 was free on every material.
ENGINE_EXPECT_SIZE(128, 4, gfx::ResolveMaterial);
// An open sea's wave (water_spectrum.h; S93), GPU-mirrored by water.slang's `WaterWave`: sixteen of
// them take five material entries after a water material's next one (they filled five of 112
// bytes; at 128 since R234 the table keeps five, water_spectrum.h says why).
ENGINE_EXPECT_SIZE(32, 4, gfx::WaterWave);
// The sea a wind raises (wind.h), compared by its bytes: 104 before W338, 120 since, its ripples'
// bool, seven bytes of explicit zero pad and the drawn share, so no byte of it is padding.
ENGINE_EXPECT_SIZE(120, 8, gfx::SeaState);
// A wind field's cell and sector (wind_place.h), a tile's memory is counted in it and a kept tile's
// file is laid over it (W216, `renderer::k_wind_tile_layout`): four bytes, no padding.
ENGINE_EXPECT_SIZE(4, 1, gfx::WindCell);
static_assert(std::is_trivially_copyable_v<gfx::WindCell>);
// A fall's foot in a body (visibility_resolve.h; S98, water.md "The plunge"), GPU-mirrored by
// water.slang's `WaterPlunge`: seven of them filled one 112-byte material entry, and still do
// (`k_water_plunges`); the eighth row of a 128-byte entry is zero.
ENGINE_EXPECT_SIZE(16, 4, gfx::WaterPlunge);
// A terrain's record (renderer.md, "Ground materials by place"; 2026-10-24): one material-table
// entry no cluster names, so it is exactly a ResolveMaterial's size and is bit-cast into the table.
// It gives names to what W68 bit-cast into the root's normal scale, occlusion strength and UV words
// (the layers' range, the detail distances, the map frame), which an ungated reader would have read
// as a material's; the root now overloads one word, uv_offset.z, its record's index. Eight-aligned
// for the mask buffer's device address.
// 128 since R234 grew the entry (four more pad words).
ENGINE_EXPECT_SIZE(128, 8, gfx::TerrainRecord);
static_assert(offsetof(gfx::TerrainRecord, mask) == 32);
// W85: the formation block's address in two of the pad words, read as `uint2 formation` at 80.
static_assert(offsetof(gfx::TerrainRecord, formation) == 80);
// W409: the standing water's address in two more, read as `uint2 standing_water` at 88; and the
// block at the head of that buffer (standing_water.h), mirrored by standing_water.slang.
static_assert(offsetof(gfx::TerrainRecord, standing_water) == 88);
ENGINE_EXPECT_SIZE(32, 4, gfx::StandingWaterParams);
// The scene's snow on things (snow_cover.h, W410), a row of the material table where a scene lays it,
// bit-cast as the record above is and so a ResolveMaterial's size; and a material's own hold, one a
// row of the table where any mesh states one. Read per pixel by snow_cover.slang.
ENGINE_EXPECT_SIZE(128, 8, gfx::SnowCover);
ENGINE_EXPECT_SIZE(16, 4, gfx::SnowHold);
static_assert(offsetof(gfx::SnowCover, holds) == 48);
// A detail map's record (renderer.md, "A detail map"; R468, 2026-12-23): one material-table entry no
// cluster names, bit-cast into the table and read by detail_map.slang as its own struct. The word at
// a material's `flags` is kept zero, the inverse means are the row at 64 and the levels' mean
// squares the three from 80, which the shader reads as float4s.
ENGINE_EXPECT_SIZE(128, 4, gfx::DetailMapRecord);
static_assert(offsetof(gfx::DetailMapRecord, zero) == 44);
static_assert(offsetof(gfx::DetailMapRecord, slope_square) == 48);
static_assert(offsetof(gfx::DetailMapRecord, inverse_mean) == 64);
static_assert(offsetof(gfx::DetailMapRecord, level_square) == 80);
// The world formation's block (formation.h, W85), GPU-mirrored by formation.slang: one per scene,
// read per banded pixel. 98,624 bytes (W94; 928 as W85 left it): a 192-byte head — the origin and
// the two directions as int64 (the precision argument), the folds, the two lateral fields and the
// fault — then two tables of 512 beds of 96 bytes. A bed grew from 48 bytes by the two lateral
// prefix sums (32), its base's two amplitudes (8), and its member and kind (8, one of them W85's
// pad); a table from 8 beds to 512 because the sequence is drawn from a seed and must not repeat
// inside a hillside's section. The integrals stay per bed, so the box filter is still two lookups
// rather than a loop over the beds it spans.
//
// T94: a table grew by its slice index, 1,024 words (4,096 bytes), and the block from 98,624 to
// 106,816 bytes. The index is what a lookup reads first: one word naming the run of beds a
// coordinate's slice of the period can be in, so the search is a step or two over that run where
// it was nine dependent loads over the table, four times a banded pixel (renderer.md, "Formation
// bands"). The head word that was a pad is the slices per metre.
ENGINE_EXPECT_SIZE(96, 4, gfx::FormationBedGpu);
ENGINE_EXPECT_SIZE(53312, 4, gfx::FormationSequence);
ENGINE_EXPECT_SIZE(32, 8, gfx::FormationLateralGpu);
ENGINE_EXPECT_SIZE(106816, 8, gfx::FormationParams);
static_assert(offsetof(gfx::FormationParams, lateral) == 96);
static_assert(offsetof(gfx::FormationParams, fault_q) == 160);
static_assert(offsetof(gfx::FormationParams, beds) == 192);
static_assert(offsetof(gfx::FormationParams, macro) == 53504);
static_assert(offsetof(gfx::FormationSequence, slices_per_m) == 12);
static_assert(offsetof(gfx::FormationSequence, slices) == 49216);
// T94: the block's head alone, and the frame the f64 twin reads. A caller that wants where the beds
// stand and no bed (rocks' make_fabric, a cave plan, a ledge's frame) packs these 192 bytes into a
// 208-byte frame (`pack_formation_frame`) where it declared the whole block on its stack.
ENGINE_EXPECT_SIZE(192, 8, gfx::FormationHead);
static_assert(offsetof(gfx::FormationHead, lateral) == 96);
static_assert(offsetof(gfx::FormationHead, fault_q) == 160);
ENGINE_EXPECT_SIZE(208, 8, gfx::FormationFrame);
static_assert(offsetof(gfx::FormationSequence, beds) == 64);
static_assert(offsetof(gfx::FormationBedGpu, start_m) == 64);
static_assert(offsetof(gfx::FormationBedGpu, base_amp_m) == 80);

ENGINE_EXPECT_SIZE(64, 4, gfx::ResolveLight);
// The frame's light grid's header (light_grid.h, R87), mirrored in material.slang; its cells follow.
ENGINE_EXPECT_SIZE(48, 4, gfx::LightGrid);
// Its fields where material.slang's `LightGrid` reads them: a float4, then eight uints.
static_assert(offsetof(gfx::LightGrid, dims_x) == 16);
static_assert(offsetof(gfx::LightGrid, words) == 28);
static_assert(offsetof(gfx::LightGrid, first) == 32);
static_assert(offsetof(gfx::LightGrid, count) == 36);
static_assert(offsetof(gfx::LightGrid, refs) == 40);
static_assert(offsetof(gfx::LightGrid, cells) == 44);
// What stands overhead (overhead.h, W407), mirrored in overhead.slang, and where its fields are.
ENGINE_EXPECT_SIZE(48, 8, gfx::OverheadParams);
static_assert(offsetof(gfx::OverheadParams, eye_cell) == 8);
static_assert(offsetof(gfx::OverheadParams, first) == 16);
static_assert(offsetof(gfx::OverheadParams, base) == 24);
static_assert(offsetof(gfx::OverheadParams, cells) == 32);
// A lamp's picture (lamp_picture.h, R459), mirrored in material.slang: the light array's own step,
// which is how a light finds its record, and four rows of 16 bytes as the shader reads them.
ENGINE_EXPECT_SIZE(64, 4, gfx::LampPicture);
static_assert(offsetof(gfx::LampPicture, widths_a_slope) == 12);
static_assert(offsetof(gfx::LampPicture, v_axis) == 16);
static_assert(offsetof(gfx::LampPicture, scale) == 32);
static_assert(offsetof(gfx::LampPicture, offset) == 40);
static_assert(offsetof(gfx::LampPicture, open) == 48);
static_assert(offsetof(gfx::LampPicture, kind) == 52);
static_assert(offsetof(gfx::LampPicture, image) == 56);
static_assert(offsetof(gfx::LampPicture, sampler_slot) == 60);
// The decals' block (decal.h, R467), mirrored in decal.slang: its header, then a box each, whose
// fields stand where decal.slang's `DecalBox` reads them. The renderer's block is behind the
// lights; both are multiples of 16, so the grid behind them starts on a boundary of its own.
ENGINE_EXPECT_SIZE(16, 4, gfx::DecalHeader);
ENGINE_EXPECT_SIZE(64, 4, gfx::DecalBox);
static_assert(offsetof(gfx::DecalHeader, grid) == 4);
static_assert(offsetof(gfx::DecalBox, material) == 48);
static_assert(offsetof(gfx::DecalBox, opacity) == 52);
static_assert(offsetof(gfx::DecalBox, cos_full) == 56);
static_assert(offsetof(gfx::DecalBox, cos_none) == 60);

// The RHI's own vocabulary (rhi.h, docs/subsystems/gfx.md "The RHI surface and the backend
// surface"). A handle carries the bits of the Vulkan handle it replaced, so it is that handle's 8
// bytes and nothing more, and every struct that holds one kept its size: a BufferResource and an
// ImageResource are the same 40 bytes the Vulkan-typed structs were, which is why no GPU scene or
// frame structure moved when the public headers stopped naming Vulkan. The small descriptions
// that reach a Vulkan call as they are (a buffer copy region, the indirect argument records the
// GPU reads) are pinned against Vulkan's own layouts in src/rhi_vulkan.cpp as well.
ENGINE_EXPECT_SIZE(8, 8, gfx::BufferHandle);
ENGINE_EXPECT_SIZE(8, 8, gfx::ImageHandle);
ENGINE_EXPECT_SIZE(8, 8, gfx::ImageViewHandle);
ENGINE_EXPECT_SIZE(8, 8, gfx::SamplerHandle);
ENGINE_EXPECT_SIZE(8, 8, gfx::PipelineHandle);
ENGINE_EXPECT_SIZE(8, 8, gfx::AccelerationStructureHandle);
ENGINE_EXPECT_SIZE(8, 8, gfx::SemaphoreHandle);
ENGINE_EXPECT_SIZE(8, 8, gfx::CommandList);
ENGINE_EXPECT_SIZE(40, 8, gfx::BufferResource);
ENGINE_EXPECT_SIZE(40, 8, gfx::ImageResource);
ENGINE_EXPECT_SIZE(16, 8, gfx::ComputePipeline);
// Cold: a pipeline's constants and the description that carries them by value, copied once a
// creation. 516 is sixty-four ids, sixty-four values and the count (260 while the limit was 32;
// R501, 2026-12-24), and the description's other fields are 64 bytes with 4 of padding.
ENGINE_EXPECT_SIZE(516, 4, gfx::Specialization);
ENGINE_EXPECT_SIZE(584, 8, gfx::GraphicsPipelineDesc);
ENGINE_EXPECT_SIZE(24, 8, gfx::BufferCopy);
ENGINE_EXPECT_SIZE(16, 4, gfx::DrawIndirectArgs);
ENGINE_EXPECT_SIZE(20, 4, gfx::DrawIndexedIndirectArgs);
ENGINE_EXPECT_SIZE(12, 4, gfx::DispatchIndirectArgs);
static_assert(std::is_trivially_copyable_v<gfx::BufferHandle> &&
              std::is_trivially_copyable_v<gfx::CommandList> &&
              std::is_trivially_copyable_v<gfx::BufferResource>);

#pragma once

// The scene on the device (docs/subsystems/renderer.md). Everything whose size is a function of
// the *scene* lives here: the global geometry buffers behind device addresses, the material
// table and the bindless textures, the instance table, the deformed-vertex pool, the frame's
// visible list and the indirect argument blocks it is counted into, and — when the settings ask
// for ray tracing — the cluster acceleration structures, the per-instance bottom-level
// structures, and the top-level structure over them.
//
// The line between this and `SceneRenderer` is size: a `GpuScene` is sized by the scene and a
// `SceneRenderer` by the screen. That is also the order they have to be built in, because the
// `MeshDesc` array names the deformed-vertex pool and this scene's cluster templates, so it is
// uploaded last, after every address it carries exists.
//
// **The per-frame working set carries a slice per view** (04 §4.6). A `ViewSet` renders N views
// over one scene, and each view culls independently: it needs its own visible runs, its own
// indirect argument blocks, and its own drawn-last-frame flags. They are slices of the *same*
// buffers rather than a working set per renderer, for three reasons. The visible list has to be
// one array because a visibility id is an index into it and the resolve of any view must be able
// to look one up; the ray tracing chain builds one set of structures from the **union** of the
// views' cuts, and a union is a contiguous range of one list rather than a gather over N;
// and one allocation that scales with the view count keeps the residency budget one number, which
// is what §4.6 asks a `ViewSet` to share. A single view is exactly the layout it always was.

#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/containers/hash_map.h>
#include <core/containers/vector.h>
#include <domain/anim/skeleton.h>
#include <domain/gfx/acceleration.h>
#include <domain/gfx/bindless.h>
#include <domain/gfx/cluster_acceleration.h>
#include <domain/gfx/cluster_cull.h>
#include <domain/gfx/ground_detail.h>
#include <domain/gfx/opacity_micromap.h>
#include <domain/gfx/render_graph.h>
#include <domain/gfx/resources.h>
#include <domain/gfx/rhi.h>
#include <domain/gfx/rt_keep.h>
#include <domain/gfx/shader_library.h>
#include <domain/gfx/visibility_resolve.h>
#include <domain/gfx/water_live_grid.h>
#include <domain/gfx/wet_reach.h>
#include <systems/renderer/crown_priors.h>
#include <systems/renderer/flora_motion.h>
#include <systems/renderer/flora_poser.h>
#include <systems/renderer/flora_water.h>
#include <systems/renderer/frame_places.h>
#include <systems/renderer/frame_transfer.h>
#include <systems/renderer/mesh_moves.h>
#include <systems/renderer/micromap_cache.h>
#include <systems/renderer/morph_bound.h>
#include <systems/renderer/pair_account.h>
#include <systems/renderer/place_bytes.h>
#include <systems/renderer/reflect_far.h>
#include <systems/renderer/rt_capacity.h>
#include <systems/renderer/rt_step.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_wind.h>
#include <systems/renderer/wind_places.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/shape_cache.h>
#include <systems/renderer/static_shapes.h>
#include <systems/renderer/table_room.h>
#include <systems/renderer/terrain_levels.h>
#include <systems/renderer/terrain_rings.h>
#include <systems/renderer/texture_bound.h>
#include <systems/renderer/tile_layout.h>
#include <systems/renderer/trail_field.h>

#include <memory>
#include <mutex>
#include <span>
#include <string>

namespace engine::texture {
struct TextureData;
}

namespace engine::renderer {

// The keep block's layout (`GpuScene::rt_keep_tables`; R174): the `gfx::ClusterKeepTables` at 0,
// the cut words, then the four histograms.
inline constexpr u64 k_rt_keep_cut_at = 128;
inline constexpr u64 k_rt_keep_histograms_at = 256;
inline constexpr u64 k_rt_keep_bytes = k_rt_keep_histograms_at + gfx::k_rt_keep_histogram_bytes;

struct TextureBoundState;  // R172: src/texture_bound_state.h
struct ChainEntry;         // R413: motion_census.h

// Mirrors PairExpandParams in pair_expand.slang: the push constants of the pass that writes a
// dynamic scene's changed pair-table entries from its instance table (docs/subsystems/renderer.md,
// "Instances that come and go"). The dynamic instances test holds it to the shader's reflection.
// The same block drives the two passes T154 added from the same module: `pair_shift_main` (`list`
// the set's `PairShift` runs, `count` of them) and `pair_expand_runs_main` (`list` runs of slots
// whose pairs to write with their slot prefix, `count` of them, `slots` in all).
struct PairExpandParams {
  u64 instances = 0;  // gfx::InstanceDesc[]: the table set the frame reads, already uploaded
  u64 meshes = 0;     // gfx::MeshDesc[]
  u64 list = 0;       // u32[count]: the instances whose pairs to write; or the runs above
  u64 pairs = 0;      // u32x2[]: the same set's pair table
  u32 count = 0;
  u32 slots = 0;  // the runs' slots, for `pair_expand_runs_main`
};
static_assert(sizeof(PairExpandParams) == 40);
inline constexpr u32 k_pair_expand_workgroup = 64;  // numthreads in pair_expand.slang

// The opaque shadow proxy's bake (alpha_coverage.slang; renderer.md, "The opaque shadow proxy";
// R109): one workgroup per alpha-tested cluster listed, each writing its coverage byte.
struct AlphaCoverageParams {
  u64 clusters = 0;    // geometry::ClusterDesc[]
  u64 triangles = 0;   // packed local indices
  u64 quantized = 0;   // the scene's 16-bit positions
  u64 attributes = 0;  // geometry::VertexAttributes[]: the UVs
  u64 materials = 0;   // gfx::ResolveMaterial[]
  u64 list = 0;        // u32x2[count]: {cluster, its material}
  u64 out = 0;         // u32[(cluster_count + 3) / 4], zeroed: four coverage bytes a word
  u32 count = 0;
  u32 pad = 0;
};
static_assert(sizeof(AlphaCoverageParams) == 64);
inline constexpr u32 k_alpha_coverage_workgroup = 64;  // numthreads in alpha_coverage.slang
inline constexpr u32 k_alpha_coverage_row = 65535;     // groups per row of its 2D dispatch

// The frame's visible list is one array in three runs — the hardware pass 1, the hardware pass
// 2, and the software rasterizer — so a visibility id names an entry of the whole list however
// many draws filled it. A frame that traces shadows never has a pass 2 or a software run, and
// puts its **shadow casters** in the third (`gfx::k_caster_run`): what the cone test kept out of
// the picture but not out of the shadows (renderer.md, "Shadows").
inline constexpr u32 k_visible_runs = 3;

// The most (instance, cluster) pairs a scene may name: the visibility id is `pair << 8 | triangle`
// in 32 bits (gfx.md, "The tie rule"). Past it two pairs would share an id and the picture would be
// wrong without a word, so a scene — or a tail of instances — that would pass it is refused.
inline constexpr u32 k_max_pairs = 1u << 24;

// **The pair accounting** (renderer.md, "The pair accounting"): what a scene's fixed parts — the
// load's prefix and the terrain rings' reserved slots — and the least a streamed tail must hold
// (the most pairs one tile of the scene's streamed instances holds drawn whole) take of what the
// pair space names, checked by `GpuScene::create` before anything is made. False, with one
// sentence naming the numbers and what to lower, when they do not fit.
static_assert(gfx::k_caster_run < k_visible_runs);

// The vertex path's index budget per region, in triangles of twelve bytes: how much of one hardware
// run of one view it draws indexed before later survivors go to the fallback draw, which draws
// their clusters' whole capacity at one vertex invocation per triangle corner
// (gfx::VertexDrawHeader). A region is sized to the scene's own bound instead when that is smaller
// — every triangle of every pair, which no cut can exceed — so a small scene can never fall back
// at all. 2^20 triangles is 12 MiB a region; the largest cut measured, 64 FlightHelmets at LOD
// 0.25 and 3840x2160, is 0.85 M.
inline constexpr u32 k_vertex_index_budget = 1u << 20;

// How many frames' worth of bone matrices the joint buffer holds. The frame writes slot
// `FrameContext::slot()`, and a slot is not reused until the GPU has finished the frame that last
// used it, so N regions make the host write safe against N frames in flight with no barrier and
// no staging copy. Three rather than two so a renderer created with three frames in flight fits;
// `SceneRenderer::create` refuses more than this rather than overrunning the buffer. **That holds
// only for the frame's own reads** (T383, R419): a region the *next* frame reads too (the motion
// pass's last frame) is taken by the frame's place, never its slot (frame_places.h).
inline constexpr u32 k_joint_slots = 3;
static_assert(FramePlaces::k_places == k_joint_slots, "a place-keyed table has a region a place");

// **The tail's trees' first room** (renderer.md, "Streamed trees sway"): records and parts a
// dynamic scene with trees reserves past the load's before any tile arrives, grown half as much
// again by `relayout` when a tile needs more. 1,024 records (16 KiB each copy of the table) and
// 8,192 parts (1.9 MiB of poses over the three slots' regions), a hundred of the forest's trees.
// Public so a test of the tail's budget can say how many trees the first room holds.
inline constexpr u32 k_tail_deform_reserve = 1024;
inline constexpr u32 k_tail_part_reserve = 8192;

// How many frames' worth of page residency the streamed scene holds, for exactly the reason
// `k_joint_slots` exists: the cull pass of frame N reads the residency word array while the host
// is already writing frame N+1's, so each frame writes its own region and a region is not reused
// until the GPU has finished the frame that last had it.
inline constexpr u32 k_stream_slots = 3;

// How many page requests one frame's cull passes may write. A page a thousand clusters want costs
// one entry, because the pass deduplicates behind a per-page mask, so this bounds the *distinct*
// pages one frame can discover it is missing — which is a few dozen even on a camera jump. The
// counter still counts past it, so an overflow is reported rather than silently truncating.
inline constexpr u32 k_max_page_requests = 4096;

// A quarter of a megabyte of page payload a frame: about two 128 KB pages, which at 60 Hz is 15 MB
// a second — more than a camera moving at a sane speed asks for, and little enough that a jump
// converges over a handful of frames instead of in one stall.
inline constexpr u32 k_default_upload_budget = 256 * 1024;

class GpuScene {
 public:
  GpuScene() noexcept = default;
  ~GpuScene();
  ENGINE_NON_COPYABLE(GpuScene);

  // Uploads `data` with the buffers `resolved` calls for. The device must outlive the scene.
  // Under `resolved.stream` the vertex, attribute, triangle and float-position streams are a
  // **page pool** of fixed-size slots instead of the whole scene, and `GeometryStreamer` fills it.
  // With terrain levels, `rings` — the rings round the camera (TerrainRingSet) or the world's tiles
  // (TerrainTileSet), built before the scene is — adds each chunk level's slots and arenas beside
  // the scene's own meshes and uploads the chunks it holds into the first of them (renderer.md,
  // "The rings in the scene", "The ground from the world's tiles"); its chunks then know their
  // slots and give their DAGs up.
  // `release` (W51-3; renderer.md, "The scene's host copy after the upload"): `&data` from a host
  // that gives the uploaded streams back after `create` anyway (`release_uploaded_streams`), so the
  // upload-only ones — the 16-bit grid, the attributes, the vertex ids — go as soon as the geometry
  // is on the device and before the textures and the chain are made, which is where the load peaks;
  // and the floats and the source indices with them, the triangles once the chain has packed them
  // (W51-4), so **a host that passes it has made its own copies first** (the collision's).
  bool create(const gfx::Device& device, const SceneData& data, const ResolvedSettings& resolved,
              std::string* error = nullptr, TerrainLevelSet* rings = nullptr,
              SceneData* release = nullptr);
  void destroy() noexcept;
  bool valid() const noexcept { return device_ != nullptr; }

  const SceneData& data() const noexcept { return *data_; }
  gfx::BindlessSet& bindless() noexcept { return bindless_; }
  const gfx::BindlessSet& bindless() const noexcept { return bindless_; }
  // The one definition of the shape every scene's bindless set is made with. The resolve compiled
  // before the scene exists (early_pipelines.h, R205) makes its layout from this too, and its key
  // carries the clamped capacity, so a set sized some other way is another key, never a pipeline
  // bound against an incompatible layout.
  static gfx::BindlessConfig bindless_config() noexcept { return gfx::BindlessConfig{}; }
  // Whether the scene makes a room for meshes that arrive with tiles (`lay_out_mesh_slots`, which
  // asks this; renderer.md, "Meshes that come and go"), and so keeps the resolve's foliage lines:
  // a dynamic scene that is not paged-streamed, whose tiles hand meshes, with a non-zero
  // `renderer.meshes.budget_mib` and `renderer.meshes.slots`. The early resolve's prediction asks
  // the same function with what the scene file says.
  static bool wants_mesh_room(bool dynamic, bool streamed, bool tile_meshes) noexcept;

  // ---- the sand's detail (renderer.md, "The sand close up") ------------------------------------
  //
  // Whether the scene draws it: a terrain whose description has a detail block, whose material
  // then carries `gfx::k_material_ground_detail` (and the rings' slots with it, which draw with the
  // terrain's material). The block a frame hands the resolve and the reference alike is the
  // scene's numbers with the wind the ground provider says blows at the time the ground's surface
  // stands at — the scene's own `time` until a moving terrain's motion says otherwise, every frame
  // (`TerrainMotion::frame`). The ground is asked through a sampler the scene holds for it, since a
  // dune field is too dear to make per frame; the renderer links no provider.
  bool ground_detail() const noexcept { return ground_ != nullptr; }
  gfx::GroundDetailParams ground_detail_params() const noexcept;
  // The surface's time this frame; the last frame's is kept, since the ripples fade by how far
  // they travelled between the two (`ground_detail_params`).
  void set_ground_time(f64 time_s) noexcept {
    ground_previous_s_ = ground_time_s_;
    ground_time_s_ = time_s;
  }
  f64 ground_time_s() const noexcept { return ground_time_s_; }
  // **The surf's records for a host's ears** (S113; scene.h, `SurfTable`): scanned once a body
  // mesh from the field the upload built when the load is heard (`SceneData::heard`), kept for the
  // scene's life, so the ears build no field. Empty for a load nobody hears.
  SurfTable surf_table() const noexcept {
    return {{water_surf_.data(), water_surf_.size()},
            {water_surf_first_.data(), water_surf_first_.size()},
            {water_surf_count_.data(), water_surf_count_.size()},
            water_surf_ns_};
  }
  // **The scene's epoch** (clocks.h): its terrain's `time` as the scene was loaded (a request's
  // `ground_time_s` included), 0 without a terrain — where the sky stands for a frame that names no
  // hour of its own, whatever a time-lapse has since done to the ground.
  f64 epoch_s() const noexcept {
    return data_ != nullptr && data_->terrain.enabled ? data_->terrain.time_s : 0.0;
  }

  u32 cluster_count() const noexcept { return cluster_count_; }
  u32 leaf_count() const noexcept { return leaf_count_; }
  u32 instance_count() const noexcept { return instance_count_; }
  u32 pair_count() const noexcept { return pair_count_; }
  // **The run length every per-pair buffer is laid out by**, which is the pair count for a scene
  // read whole and a capacity at or above it for one whose instances come and go: the visible
  // list's runs, the per-view pair-to-entry tables, the occlusion flags and the vertex path's
  // records are `pair_stride()` apart, so the tail can change length without moving any of them,
  // and only a tail past the stride reallocates them (`set_dynamic_instances`). The cull dispatch
  // and its bounds check use `pair_count()`, the pairs there are.
  u32 pair_stride() const noexcept { return pair_stride_; }

  // ---- instances added and removed between frames ---------------------------------------------
  // (docs/subsystems/renderer.md, "Instances that come and go")
  //
  // A scene whose `SceneData::dynamic` is set — a streamed world's — is its load's instances, a
  // **fixed prefix**, and a **tail** the caller replaces between frames, named block by block: a
  // streamed world's tiles (`DynamicBlock`). The meshes are resident from the load (the kits' few
  // dozen), so a tail is instances and nothing else. Each block has **its own run of instance slots
  // and a reserved run of pairs** (`TileLayout`), so a tile that arrives, leaves or changes writes
  // its own slots and nothing else, and every other tile keeps its instances and its pairs — and
  // with them its ids and its occlusion history, as the prefix always did. What no block uses is a
  // hole, which the cull pass rejects after its binary search (a null instance, of a mesh with no
  // clusters); holes past `k_default_compact_pct` of the dispatch compact the layout.
  //
  // **Nothing here waits for the device.** A change is written into `instance_table_` on the CPU
  // and marked for each **table set** — the instance table and the pair table, one set per frame in
  // flight (`reserve_table_sets`) — and the next frame to be recorded flips to the next set and
  // brings it up to date on the GPU before it reads it (`prepare_tables`): it copies the changed
  // slots out of that frame slot's staging and expands their pairs (pair_expand.slang). A set is
  // written only by the frame that flips to it, and a set comes round again only after every
  // other set has been current, so the frames in flight never see one change. Per-pair buffers
  // outgrown by a change are handed to the caller in `retired` rather than destroyed, for the same
  // reason. Refused, with a sentence and nothing changed: a scene that is not dynamic, blocks that
  // do not cover the tail in order or repeat a key, a tail past the 2^24 pairs the visibility id
  // names (or `pair_limit()`), a mesh the scene has not, and a skinned tail instance.
  //
  // **The pool and the chain over the tail** (since 2026-10-12): the pool's per-frame blocks are
  // suballocated over the visible list, which no hole reaches, and a tail instance is rigid (no
  // pool table entry), so the pool needs nothing per block; the chain's per-instance tables are
  // sized by the instance capacity, and a written slot's top-level record — the fields the load
  // writes, through `tlas_record` — is copied with the slot by the frame that flips its set
  // (`TableUpdate::rt_copies`), a hole's inactive (mask 0). A change that grows the stride or the
  // instance capacity of a scene with the pool or the chain is `relayout_pending()`, which the
  // caller answers with `relayout`, swapped in beside the frames in flight (T152).
  bool dynamic() const noexcept { return dynamic_; }
  // The most pairs the tail's layout may reach: the visibility id's 2^24, or with the ray tracing
  // chain the most the device's cluster geometry indices name over the views' runs (renderer.md,
  // "The ray tracing chain's index space"). What a world's placements consumer budgets against.
  u32 pair_limit() const noexcept { return pair_limit_; }
  const ResolvedSettings& resolved() const noexcept { return resolved_; }
  // The terrain rings' reserved slots' pairs, as the pair accounting counted them before the scene
  // was made (renderer.md, "The pair accounting"): `static_pair_count()` less the load's own.
  u64 ring_slot_pairs() const noexcept { return accounted_slot_pairs_; }
  f32 sweep_ground_m() const noexcept { return sweep_ground_m_; }  // R436: `swept_ground_m`
  // Allocates only when a host asks for a summary, never while recording a frame. Reservations
  // and live shares come from the account, ring slots, tile layout and instance table as held.
  JsonValue pair_summary() const;
  // A change grew the stride or the instance capacity of a scene whose pool or ray tracing chain
  // is laid out by them, or the tail's trees passed their tables' room: `relayout` makes them again
  // before the next frame is recorded. With no `retired` it must be called with no frame in flight
  // and destroys what it replaces. **With `retired` it is swapped in** (T152; renderer.md, "A
  // relayout is swapped in"): the new buffers are made beside the old, which the frames in flight
  // still read and which go to `retired` — and the chain's per-instance half and top-level
  // structure with them; the cluster set is kept — for the caller to free once those frames have
  // completed
  // (`SceneRenderer::set_dynamic_instances`). Nothing in it waits for the device or uploads. When
  // the device cannot hold the chain's new half beside the old, it does nothing, sets `must_wait`
  // and leaves the relayout pending: the caller waits for the device and calls it without. **When
  // a swapped call fails part way** (a step out of memory; `rt_relayout_fits` is an estimate) it
  // returns false with what it had already replaced in `retired`, and leaves the relayout pending
  // with the chain marked to be laid out whole: the caller frees `retired` as on success, waits,
  // and calls it without, which makes a whole layout or returns the error. A failure growing the
  // trees' tables puts them back as they were and stays pending the same way (T163).
  struct RelayoutRetired {
    Vector<gfx::BufferResource> buffers;
    renderer::RtRetired chain;  // the chain's step (qualified: the alias below comes later)
    gfx::AccelerationStructure tlas;
    u32 tlas_slot = gfx::BindlessSet::k_invalid_slot;
    bool must_wait = false;
    void clear() noexcept {
      buffers.clear();
      chain.count = 0;
      tlas = gfx::AccelerationStructure{};
      tlas_slot = gfx::BindlessSet::k_invalid_slot;
      must_wait = false;
    }
  };
  bool relayout_pending() const noexcept { return relayout_pending_; }
  // The tail's CPU table grows into room made ahead (W155; table_room.h): between frames, up to
  // `budget_bytes` of its next block faulted in; and the growths that took such room.
  void prepare_table_room(usize budget_bytes);
  u64 table_rooms_taken() const noexcept { return table_room_.taken(); }
  bool relayout(std::string* error = nullptr, RelayoutRetired* retired = nullptr);
  // **A test's seam** (T163): the next `count` makes of the chain's step (`resize_ray_tracing`,
  // whoever calls it) or of the trees' tables' growth (`grow_flora_tail`) fail as a device out of
  // memory would, so the paths that release and retry a failure have cases. `runs`: the next
  // `count` lay-outs of the visible list's runs (`fit_runs`) fail after their first make, so a
  // refusal's clean-up is exercised with something made (W51-5b). Never set by a host.
  enum class Fault : u8 { rt_step, flora_tables, runs };
  void fail_next(Fault where, u32 count = 1) noexcept {
    (where == Fault::rt_step ? fail_rt_steps_
     : where == Fault::runs  ? fail_runs_
                             : fail_flora_) = count;
  }
  // The top-level record a slot's instance is traced by, as the load writes it and a tail's change
  // copies it: the instance's transform at the world's origin (the frame overwrites it from the
  // eye), the slot as the custom index, and a mask of 0xff for a live instance and 0 for a hole's
  // null instance, whose structure is empty anyway. The bottom-level address is the frame's.
  gfx::TlasInstance tlas_record(u32 slot) const noexcept;
  u32 static_instance_count() const noexcept { return static_instances_; }
  // **A pair cap below the visibility id's** (T137): the tail's layout answers `limit` exactly as
  // it answers 2^24 — a change that would pass it packed with no slack is refused, and one whose
  // classes' slack would pass it has its pairs numbered again. For a host that holds its world to
  // fewer pairs, and for the tests of the layout at the cap, which no test scene reaches at 2^24.
  // Never below what the scene holds now, never above the id's.
  void set_pair_limit(u32 limit) noexcept {
    const u32 most = static_cast<u32>(k_max_pairs);
    pair_limit_ = limit < pair_count_ ? pair_count_ : limit > most ? most : limit;
  }
  u32 static_pair_count() const noexcept { return static_pairs_; }
  // The tail's instances and pairs — what the blocks hold, not the slots and pairs they reserve.
  u32 dynamic_instance_count() const noexcept { return layout_.live_instances(); }
  u32 dynamic_pair_count() const noexcept { return layout_.live_pairs(); }
  // What one change did: the layout's blocks, whether the per-pair buffers were made again (their
  // contents — the occlusion flags among them — are then undefined until a frame writes them), and
  // how many instance slots it wrote, which is what each table set will copy.
  struct TileChange {
    TileLayoutChange layout;
    bool grew = false;
    u32 slots_written = 0;
    // Slots whose first pair alone moved (`TileLayoutChange::tight`): not written and not staged,
    // but numbered again on the GPU by each table set from the change's runs (T154).
    u32 slots_renumbered = 0;
    u32 shift_runs = 0;  // those runs
    // Instances read to tell whether a block is the one its key holds: a block with no version, or
    // another one, is compared instance by instance; one with the version held, not at all (W81).
    u64 compared = 0;
    // Instances a block's caller named as changed since the version held (G202): none compared,
    // the slots before the first kept.
    u64 told_instances = 0;
    // Where the change's CPU time went (renderer.md, "Instances that come and go", "What a change
    // costs"): the blocks checked against what each key holds, the layout, the slots written and
    // the buffers fitted, and what follows the tables (the drop order, the policy counts, the
    // poser's chunks). Nanoseconds.
    i64 compare_ns = 0;
    i64 layout_ns = 0;
    i64 write_ns = 0;
    i64 after_ns = 0;
    // **Withheld by the streamed trees' budget** (R137; renderer.md, "A commit past the tail's
    // budget withholds its farthest tiles"): the changed blocks the commit left out, farthest
    // first, because their trees' records would have grown the room past
    // `renderer.flora.tail_budget_mib`, and their instances. A withheld block is not placed —
    // `admitted_blocks()` is what was — and the next commit that names it tries it again.
    u32 withheld_tiles = 0;
    u32 withheld_instances = 0;
  };
  // Replaces the tail. `blocks` cover it in order; none is the whole tail as one block (key 0).
  // `compact` lays every block out again in the tail's order with no free blocks, which a change
  // does on its own when the holes pass the declared share; either way it is counted. Buffers a
  // frame in flight may still read — per-pair buffers and table sets that were outgrown — go to
  // `retired` for the caller to destroy when those frames are done, or are destroyed at once when
  // it is null (the device must then be idle).
  bool set_dynamic_instances(std::span<const SceneInstance> tail,
                             std::span<const DynamicBlock> blocks, TileChange& change,
                             Vector<gfx::BufferResource>* retired, std::string* error = nullptr,
                             bool compact = false);
  // **The most blocks one `set_dynamic_instances` will name, declared by its caller** (F37;
  // renderer.md, "The frame loop allocates nothing"): once, after the load and outside any frame —
  // a streamed world's tiles within its ring and their hand-off cells. Every list a hand-over grows
  // by the block (the tile layout's, the requests, the writes, the blocks' ages) is reserved from
  // it here, so no grouping of tiles into hand-overs grows one on the frame's thread. A hand-over
  // naming more is the caller's fault: an assertion in debug, and in release the lists grow with
  // one warning. Undeclared (0, and after each load), the lists grow as they always did.
  void declare_dynamic_tiles(u32 tiles);
  u32 declared_dynamic_tiles() const noexcept { return declared_tiles_; }
  const TileLayout& tile_layout() const noexcept { return layout_; }
  // The blocks the last `set_dynamic_instances` placed: the ones it was handed, or, when the tail's
  // budget withheld some (`TileChange::withheld_tiles`), the rest of them in the same order. Valid
  // until the next change; what a caller hands on to whatever follows the tail (the fires, the far
  // forest's hand-off).
  std::span<const DynamicBlock> admitted_blocks(
      std::span<const DynamicBlock> handed) const noexcept {
    return withheld_any_ ? std::span<const DynamicBlock>(admitted_.data(), admitted_.size())
                         : handed;
  }
  // Where the eye stands, for the tail's budget's nearest-first order; `flora_frame` sets it every
  // frame from the frame's origin. Before the first, the order is the rings' and then the caller's.
  void set_tail_eye(const WorldPos& eye) noexcept {
    tail_eye_ = eye;
    tail_eye_known_ = true;
  }
  // The streamed trees' budget in bytes, in place of the one `create` resolved: for a test.
  void set_tail_budget_bytes(u64 bytes) noexcept {
    tail_budget_bytes_ = bytes;
    flora_stats_.tail_budget_bytes = bytes;
  }
  // **Places loaded instances again** (`SceneRenderer::move_instances`; renderer.md, "Moving an
  // instance"): instance `indices[i]` takes `placements[i]`'s transform and origin through its
  // mesh's fit, as the load placed it, and keeps everything else — mesh, pairs, material base,
  // deformation — so nothing laid out per pair or per instance moves. **Nothing is written to the
  // device and nothing waits**: in a scene read whole the entries are marked for the next frame's
  // record upload (`prepare_records`), which copies them into the one table inside that frame's
  // command stream, ordered after every frame in flight by the render graph; in a dynamic scene
  // they are marked pending for every table set, as a tail block's slots are, and the next
  // `prepare_tables` copies them. Until 2026-10-22 a scene read whole waited for the device and
  // wrote the table with a blocking submission (renderer.md, "Moving an instance"). Refused, with
  // nothing written, for an index
  // past the instances, a dynamic scene's tail slot (past `static_instance_count()`), a placement
  // of another mesh, or a translation off the world grid.
  bool place_instances(std::span<const u32> indices, std::span<const SceneInstance> placements,
                       std::string* error = nullptr);
  // **Instances new where they stand** (R194 leg 2): placed by a jump that has no path, such as the
  // far forest's hand-off between a tile's corner and its parking place. The next frame's table
  // update names them with the slots a change wrote (`TableUpdate::fresh`), so the motion pass and
  // the accumulation treat them as new for that frame. Nothing is written.
  void mark_instances_new(std::span<const u32> indices);
  // An instance's `gfx::InstanceDesc::flags` as the CPU's table holds them (0 past the table): what
  // a move must keep but for the uniform-scale bit (the tests).
  u32 instance_flags(u32 index) const noexcept {
    return index < instance_table_.size() ? instance_table_[index].flags : 0u;
  }
  // An instance's record as the CPU's table holds it now, or null past the table: where it stands,
  // which the motion pass keeps as where it stood (src/motion_pass.h).
  const gfx::InstanceDesc* instance_record(u32 index) const noexcept {
    return index < instance_table_.size() ? &instance_table_[index] : nullptr;
  }
  u32 table_first_pair(u32 slot) const noexcept;  // its first pair, through what is pending (T154)
  u64 compactions() const noexcept { return compactions_; }
  // Where instance slot `slot` came from in the tail last handed over; ~0 for the load's own, a
  // hole and past the end. What a test compares a streamed scene's ids with a loaded one's through,
  // since a tile's instances sit wherever its block is.
  u32 tail_index(u32 slot) const noexcept;
  // The same for every slot at once (`instance_count()` entries), for a caller turning a whole
  // capture's ids: one pass over the blocks rather than a search per pixel.
  void tail_indices(Vector<u32>& out) const;
  // How many table sets a dynamic scene keeps: at least two, and one per frame in flight. Called
  // by `SceneRenderer::create`; a set added here is written whole by the first frame that flips to
  // it. Nothing for a scene read whole.
  bool reserve_table_sets(u32 frames_in_flight, std::string* error = nullptr);
  u32 table_sets() const noexcept { return sets_.size(); }
  // **The records a frame uploads** (renderer.md, "Moving an instance"): the instance records moved
  // since the last frame (`place_instances` in a scene read whole) or placed at a terrain ring
  // chunk's corner, and the mesh records of ring slots turned on or off, each written once with the
  // state it ends in. `prepare_records`, called by the frame about to be recorded in frame slot
  // `slot` (whose last frame is done), stages them in that slot's own host-visible staging and
  // hands over the copies; the frame records them in a transfer pass whose first barrier waits for
  // every earlier command on the queue, so the frames in flight finish reading the old records
  // before the copy writes, and every pass of the frame that reads a table is ordered after it.
  // `reserve_record_staging` makes the slots' staging once, when the renderer is made, for a scene
  // that can write records at all (one read whole, or one with ring slots); a frame that stages
  // more than its slot holds makes the slot's staging again, larger.
  struct RecordUpdate {
    gfx::BufferResource staging;        // the frame slot's
    Vector<gfx::BufferCopy> instances;  // staging -> `instances`, one region per run of slots
    Vector<gfx::BufferCopy> meshes;     // staging -> `meshes`, one region per run of meshes
    u64 bytes = 0;
  };
  bool reserve_record_staging(u32 frames_in_flight, std::string* error = nullptr);
  bool prepare_records(u32 slot, RecordUpdate& out, std::string* error = nullptr);
  // The instance and mesh records the frames have uploaded, and the bytes.
  u64 record_uploads() const noexcept { return record_uploads_; }
  u64 record_upload_bytes() const noexcept { return record_upload_bytes_; }
  // R227: the bytes written for the card since the last submission (frame_transfer.h). Through a
  // const scene too: a pass that only reads the scene still writes its own blocks.
  TransferCounter& transfer() const noexcept { return transfer_; }
  // What the frame about to be recorded in frame slot `slot` has to write into the tables it reads
  // (a dynamic scene only; `write` is false for one read whole and on every frame after the first
  // since the last change). Flips `instances` and `pair_table` to the next set when anything
  // changed, stages that set's changed slots and the list of instances whose pairs the GPU writes
  // into the slot's staging, and says what to copy. The slot's previous frame must be complete (the
  // caller has been through `begin_frame`).
  struct TableUpdate {
    bool write = false;
    // **Whether what a slot or a pair names changed** (R194): a tail written, numbered again or
    // grown, against a frame whose only writes are records changed in place (a move, a padding, a
    // terrain chunk's corner), after which every pair still names the instance and cluster it named
    // and every deform record is at its index. What the motion pass and the accumulation ask before
    // they read last frame's names and inputs through this frame's tables.
    bool layout = false;
    // **What a layout change touched** (R194 leg 2): the instance slots written since the last
    // frame flipped (a tile's slots, a hole's, the slots past a tail that shrank), sorted and
    // merged; a pair of last frame's that this frame's table puts in one of them is not the one it
    // was, and every other slot keeps its instance, its pairs and its deform record. `whole` when
    // that is not so (the pairs numbered again, a growth or a relayout: last frame's pairs or
    // deform inputs are not this frame's anywhere) or the runs passed `k_fresh_capacity`, which the
    // motion pass's per-slot table holds.
    static constexpr u32 k_fresh_capacity = 1024;
    struct SlotRun {
      u32 begin = 0;
      u32 end = 0;
    };
    Vector<SlotRun> fresh;
    bool whole = false;
    u32 set = 0;
    gfx::BufferResource staging;     // the instances, then the expansion list (the scene owns it)
    u64 list_address = 0;            // the expansion list's device address
    u32 slots = 0;                   // instance slots copied
    u32 expand = 0;                  // instances whose pairs the GPU writes
    u64 pairs = 0;                   // the pairs they hold
    Vector<gfx::BufferCopy> copies;  // staging -> `instances`, one per run of changed slots
    // With the ray tracing chain: staging -> `rt_instances`, the same runs' top-level records
    // (`tlas_record`), which follow the expansion list in the staging.
    Vector<gfx::BufferCopy> rt_copies;
    // With terrain levels in the prefix: `pair_source` -> the set's pair table, the levels' slots'
    // pairs, which are a function of the slot alone and are written whole with the set.
    gfx::BufferResource pair_source;
    Vector<gfx::BufferCopy> pair_copies;
    // **The slots numbered again since the set was last current** (T154; renderer.md, "The pairs
    // are numbered again, and no slot moves"): `shift_runs` `PairShift`s at `shift_address`, which
    // `pair_shift_main` applies to the set's instance table before the copies (a copied slot then
    // takes its record whole), and `expand_runs` runs of the slots among them not copied, at
    // `expand_runs_address`, `expand_run_slots` slots, whose pairs `pair_expand_runs_main` writes
    // again after them. In the same staging, after the records.
    u64 shift_address = 0;
    u32 shift_runs = 0;
    u64 expand_runs_address = 0;
    u32 expand_runs = 0;
    u32 expand_run_slots = 0;
    // **A new set carried over on the GPU** (T167): `carry_instances` and `carry_pairs` copied into
    // the set's two tables (`carry_*_bytes` each) before the numbering and the copies above, so a
    // set made again by a growth costs the frame its pending runs, not the whole table; `retire`
    // holds buffers the caller frees once this frame has completed (a growth's old set).
    gfx::BufferResource carry_instances;
    gfx::BufferResource carry_pairs;
    u64 carry_instance_bytes = 0;
    u64 carry_pair_bytes = 0;
    gfx::BufferResource carry_records;  // the old top-level records -> `rt_instances`, first
    u64 carry_record_bytes = 0;
    Vector<gfx::BufferResource> retire;
    // The set was a carry's source on an earlier frame, which may still be in flight: its tables
    // are imported as last read by a transfer, so this frame's first write waits for that read.
    bool after_carry_read = false;
  };
  bool prepare_tables(u32 slot, TableUpdate& out, std::string* error = nullptr);
  bool tables_pending() const noexcept { return tables_changed_; }  // the next one writes (F45)
  // The mesh of instance `index`, prefix or tail; ~0 past the end and for a hole's null instance
  // (whose mesh is `null_mesh()`, one past the scene's). What a census or an id capture turns an
  // instance into, since `SceneData::instances` holds only the prefix.
  u32 instance_mesh(u32 index) const noexcept {
    if (index >= instance_count_ || index >= instance_table_.size()) return ~0u;
    const u32 mesh = instance_table_[index].mesh;
    return mesh < data_->parts.size() ? mesh : ~0u;
  }
  // The mesh a hole's null instance names: one `gfx::MeshDesc` past the scene's, with no clusters.
  u32 null_mesh() const noexcept { return null_mesh_; }
  // **What the ray tracing chain does with instance `index`'s clusters** (R152's census;
  // `VisibleCensus::count`): 0 the frame builds them itself and they deform, 1 the frame builds
  // them itself and they are rigid (a mesh the cache does not keep), 2 they reference the resident
  // cache's, 3 a static form's, built once — and 4 added for an instance the caster policy leaves
  // untraced, which the chain builds only under a traced picture and then itself. ~0 past the end.
  // `rt_instance_rank` is its rank in the drop order: 0 the prefix, its ring + 1 in a tail.
  u32 rt_instance_kind(u32 index) const noexcept {
    if (index >= instance_count_ || index >= instance_table_.size()) return ~0u;
    const gfx::InstanceDesc& instance = instance_table_[index];
    const u32 untraced = (instance.flags & gfx::k_instance_untraced) != 0 ? 4u : 0u;
    if ((instance.flags & gfx::k_instance_static_rt) != 0) return 3u | untraced;
    // The cache serves a rigid instance and, since R152, a field instance past its rest distance
    // from the last frame's eye; either may be untraced where the picture is traced (6).
    if (rt_instance_cached(instance) || field_rested(instance)) return 2u | untraced;
    return (instance.deform != gfx::k_invalid_deform ? 0u : 1u) | untraced;
  }
  // Whether the last recorded frame's field block put `instance` at rest and the cache serves its
  // mesh (the records pass's `instance_cached` for a field instance; renderer.md, "The far field
  // at rest").
  bool field_rested(const gfx::InstanceDesc& instance) const noexcept {
    if (instance.mesh >= rt_cache_base_.size() || rt_cache_base_[instance.mesh] == ~0u)
      return false;
    return gfx::field_rests(instance,
                            relative(gfx::instance_cell(instance), gfx::world_eye(field_last_.eye)),
                            field_last_);
  }
  u32 rt_instance_rank(u32 index) const noexcept {
    return index < slot_rank_.size() ? slot_rank_[index] : 0u;
  }
  bool chain_entry(u32 index, ChainEntry& out) const noexcept;  // the census's (motion_census.h)
  // True when every instance slot's `first_pair` is at or above the one before it and every live
  // slot is where the layout says: what the cull pass's binary search needs. For the tests.
  bool validate_tables(std::string* why = nullptr) const;
  u32 material_count() const noexcept { return material_count_; }
  // The table's row of a loaded mesh's first material, a prop's others behind it in its file's
  // order (R467; a water body's have entries between); `gfx::k_no_texture` for no such mesh.
  u32 mesh_material_base(u32 mesh) const noexcept {
    return mesh < mesh_material_base_.size() ? mesh_material_base_[mesh] : gfx::k_no_texture;
  }
  // Whether any material of the table is the water class (`gfx::k_material_water`): the renderer
  // then draws with the resolve module that has the water branch, and otherwise with the one that
  // has none, since the branch costs every pixel of every frame (water.md, "Shading").
  bool has_water() const noexcept { return has_water_; }
  // The open sea (docs/subsystems/water.md, "To the horizon"): the instance of the scene's open
  // water body, `gfx::k_no_water_open` without one, and the index of its water material in the
  // table — what `ResolveParams::water_open_instance` and `water_open_material` carry.
  u32 water_open_instance() const noexcept { return water_open_instance_; }
  u32 water_open_material() const noexcept { return water_open_material_; }
  // The wet band (water.md, "The shore"; roadmap S97): the scene's water bodies' gfx::WaterShore
  // records, one a body with a depth map and a wet_m, and their count — what
  // ResolveParams::water_shores and water_shore_count carry; 0 and 0 for none.
  u64 water_shores_address() const noexcept {
    return water_shore_count_ != 0 ? water_shores_.address : 0u;
  }
  u32 water_shore_count() const noexcept { return water_shore_count_; }
  const gfx::WetReach& water_reach() const noexcept { return water_reach_; }  // R330; width 0: none
  // **The scene's own ground, for the traced refraction** (W369; water.md, "What is under the
  // water"): its terrain mesh plus one, 0 without a terrain (`gfx::water_ground_word`) — what
  // `ResolveParams::water_ground_mesh` carries. The shore records' and the live grids' own
  // `terrain_mesh` are taken from the same two fields, so the three never disagree; this one is
  // there in a scene with neither record.
  u32 water_ground_mesh() const noexcept {
    const bool ground =
        data_ != nullptr && data_->terrain.enabled && data_->terrain_mesh < data_->parts.size();
    return gfx::water_ground_word(ground ? data_->terrain_mesh : 0xffffffffu);
  }
  // The water reflects the scene (R129; water_reflect.h): the plane a frame's mirrored caster
  // volume is fit to — the open body's level when the scene has one, else the level of the body
  // nearest `eye` (the distance from the eye to the body's depth map's square, or to its instance's
  // origin without a map), a channel never — in the frame's space, metres above the eye. False for
  // a scene with no level body.
  bool water_reflect_level(const WorldEye& eye, f32& level) const noexcept;
  // What is under the water (S86; water_refract.h): the body a frame's submerged caster volume is
  // fit to — the one `water_reflect_level` picks — its level, its floor (the deepest bed less
  // `k_water_refract_bed_margin_m`, or the water's reach below the level where that is shallower)
  // and its reach (`water_refract_path_m` of its optics), in the frame's space. False for a scene
  // with no level body, or at the low tier, which traces no refraction.
  bool water_refract_body(const WorldEye& eye, f32& level, f32& floor, f32& path_m) const noexcept;
  bool has_terrain_materials() const noexcept { return has_terrain_materials_; }
  // A material row carries gfx::k_material_stochastic (R131): the resolve draws with its
  // `_stochastic` module, which only such a scene pays for.
  bool has_stochastic_materials() const noexcept { return has_stochastic_materials_; }
  // R378 (scene_facts.h): the facts a tile's mesh brought that this scene's pipelines were not made
  // for (`k_scene_fact_*`), drawn by their fallbacks as before, and how many (a mesh and a fact
  // once a scene); written into the scene's facts record when the scene is destroyed, so the next
  // load makes them before its first frame (`SceneData::undeclared_facts`).
  u32 undeclared_facts() const noexcept { return undeclared_facts_; }
  u32 undeclared_count() const noexcept { return undeclared_count_; }
  // Foliage optics in a material row, or a mesh room (a tile may hand one; R177, finding A7): the
  // resolve's family is made with the foliage lines; without, they fold out (resolve_classes.h).
  bool has_foliage_materials() const noexcept { return has_foliage_materials_; }
  // A material row's reflectance is not the stand-in's, or a generator said its tiles may hand one
  // (`tile_meshes_specular`; R234): the resolve's family keeps the declared lines.
  bool has_specular_materials() const noexcept { return has_specular_materials_; }
  // A row a smooth surface's reflection may trace (gfx::material_reflects; R71): the resolve's family is
  // made with its lines; without, they fold out. A tile's arriving later draws as before (logged).
  bool has_reflective_materials() const noexcept { return has_reflective_materials_; }
  // A row is projected by its surface's facing (gfx::material_projected; R236): the resolve's
  // family is made with the projection's lines; without, they fold out. A tile's arriving later
  // draws at its UVs (logged).
  bool has_projected_materials() const noexcept { return has_projected_materials_; }
  // The table holds the scene's snow on things (gfx::SnowCover; W410), as its ground's priors ask:
  // the resolve's family, the bounce and the reference are made with its lines.
  bool has_snow_cover() const noexcept { return has_snow_cover_; }
  // A row seen through (gfx::material_transmits; R235): the resolve's family is made with the
  // through ray's lines; without, they fold out. A tile's arriving later draws opaque, as before.
  bool has_transmitting_materials() const noexcept { return has_transmitting_materials_; }
  // A row states a transmission and `renderer.glass.share` was on at the load (R270): the pipelines
  // that shade a material's diffuse are made with gfx::k_spec_transmit_share.
  bool gives_transmitted_share() const noexcept { return gives_transmitted_share_; }
  // A row holds a clear coat (gfx::material_coated; R469): gfx::k_spec_scene_coat's scene.
  bool has_coated_materials() const noexcept { return has_coated_materials_; }
  // A row draws a detail map (R468, gfx::material_detail_map): the pipelines take its constant.
  bool has_detail_maps() const noexcept { return has_detail_maps_; }
  // The terrain's mask level as uploaded (renderer.md, "Ground materials by place"): its bytes on
  // the GPU (page table and tiles) and its resident tiles; zero for a terrain without masks.
  u64 terrain_mask_bytes() const noexcept { return terrain_mask_bytes_; }
  u32 terrain_mask_tiles() const noexcept { return terrain_mask_tiles_; }
  // A material of the table is alpha-tested (gfx::k_material_alpha_mask; renderer.md, "Alpha-tested
  // geometry"): the frame draws the masked variants and the ray loops test masks. False keeps every
  // pass the one it always was.
  bool has_masked() const noexcept { return has_masked_; }
  // **The opaque shadow proxy's coverage** (R109; renderer.md, "The opaque shadow proxy"): one
  // byte per cluster, four to a word, of the alpha coverage of every alpha-tested cluster, baked
  // once by `bake_shadow_coverage` when `ResolvedSettings::shadow_coverage_table` is on (the
  // proxy's threshold or the measurement sweep, R115 stage 2), the scene has masked materials and
  // is read whole (a streamed scene's pool changes under it). The first renderer made over the
  // scene bakes it; later ones find it baked. `shadow_coverage_clusters` is 0 when there is none.
  bool bake_shadow_coverage(gfx::ShaderLibrary& shaders, std::string* error);
  u32 shadow_coverage_clusters() const noexcept { return shadow_coverage_clusters_; }
  // **Opacity micromaps** (R120; renderer.md, "Opacity micromaps"; gfx/opacity_micromap.h): baked
  // once, by the first renderer made over the scene, when `ResolvedSettings::shadow_micromaps` is
  // on and the scene has alpha-tested clusters and is read whole; the rigid forms' static
  // structures are built again with them. `micromap_tables_address` is
  // `gfx::ClusterRecordParams::omm`, 0 with none, and `micromap_stats` what the bake measured.
  bool bake_micromaps(gfx::ShaderLibrary& shaders, std::string* error);
  u64 micromap_tables_address() const noexcept {
    return micromaps_.address != 0 ? micromaps_.tables.address : 0u;
  }
  const gfx::MicromapStats& micromap_stats() const noexcept { return micromaps_.stats; }
  u64 micromap_bytes() const noexcept { return micromaps_.resident_bytes(); }
  const MicromapCacheReport& micromap_cache() const noexcept { return micromap_key_.report; }
  // **What the renderer reads from the host's float positions, measured at the upload** (T138;
  // renderer.md, "The scene's host copy after the upload"), so that a host may give the positions
  // and the triangles back once `create` returns and every renderer made over the scene after that
  // still has them: the crowns' priors (`crown_priors.h`; built when the settings' indirect light
  // reads them, `crown_priors_built`) and the meshes that face the sky (`sky_facing_meshes`, a word
  // a mesh, always).
  bool crown_priors_built() const noexcept { return crown_priors_built_; }
  const CrownPriorTable& crown_priors() const noexcept { return crown_priors_; }
  std::span<const u32> sky_facing() const noexcept {
    return std::span<const u32>(sky_facing_.data(), sky_facing_.size());
  }
  u32 sky_facing_count() const noexcept { return sky_facing_count_; }
  // G274: each mesh's caster rung error (`caster_rung_meshes`) and how many meshes have one.
  std::span<const f32> caster_rungs() const noexcept { return caster_rungs_; }
  u32 caster_rung_count() const noexcept { return caster_rung_count_; }
  // G304: each mesh's own canopy (`canopy_area_meshes`) and how many meshes state one.
  std::span<const gfx::CanopyArea> canopy_areas() const noexcept { return canopy_areas_; }
  u32 canopy_area_count() const noexcept { return canopy_area_count_; }
  PlaceBytes place_bytes() const noexcept;  // what the place holds, by kind (place_bytes.h, T138)
  // A mesh of the scene carries coverage errors (geometry.md, "Two errors"): `lod_coverage` holds
  // them and `fade` the cross-fade's tables.
  bool has_coverage() const noexcept { return has_coverage_; }
  u32 triangles_per_cluster() const noexcept { return triangles_per_cluster_; }
  // The deformed-vertex pool's **budget**, not its occupancy: the pool is suballocated per frame
  // from the visible list, so what a frame actually uses is `Stats::deform_vertices`.
  u64 deform_pool_bytes() const noexcept { return deform_pool_bytes_; }
  u32 deform_pool_vertices() const noexcept { return deform_pool_vertices_; }
  // What the pool would have cost with a block per instance's whole mesh, which is what E25 built
  // and what the budget replaced. Reported so a summary can say what the suballocation saved.
  u64 deform_whole_mesh_bytes() const noexcept { return deform_whole_mesh_bytes_; }
  u64 template_bytes() const noexcept { return template_bytes_; }
  // Bytes of one view's run of the visible list: `pair_count` entries of eight.
  u64 visible_run_bytes() const noexcept { return visible_run_bytes_; }
  u32 view_count() const noexcept { return view_count_; }
  // Where run `run` of view `view` starts, as an entry index into the whole list. **Run-major**:
  // every view's first run is one contiguous range at the front, which is the range the ray
  // tracing chain builds the union from. With one view this is `run * pair_count`, the layout the
  // list has always had.
  u32 visible_base(u32 view, u32 run) const noexcept {
    return (run * view_count_ + view) * run_capacity_;
  }
  // **The runs are sized by the frame, not the scene** (W51-5; renderer.md, "The visible list's
  // runs are sized by the frame"): the entries each run of the list has room for, which is the
  // stride until the frames have said what they draw (`fit_runs`), and never more than it. The
  // per-pair tables (`pair_entries`, `flags`, `fade`, the pair table) stay by the stride.
  u32 run_capacity() const noexcept { return run_capacity_; }
  // The runs' bound before the frames size them, 0 the stride (W156; the renderer's, which grows).
  void set_first_runs(u32 entries) noexcept { first_runs_ = entries; }
  // Laid out shorter than the stride before any frame sized them: the first bound (W156-2).
  bool runs_unmeasured() const noexcept { return !runs_fit_ && run_capacity_ < pair_stride_; }
  // Where the frame's two drop counts are in `visible`, behind its last entry: the camera runs' and
  // the cascades' appends that found their run full (`gfx::CullParams::run_drops`).
  u64 run_drops_offset() const noexcept { return u64{visible_entries()} * 2 * sizeof(u32); }
  // Lays the list's runs out again for `capacity` entries each (clamped to the stride): the list,
  // the vertex path's records and, with the deformed-vertex pool, its per-entry slots and the
  // allocator's scratch are made again, every one before any old one goes — the old ones to
  // `retired`, since the frames in flight read them, or destroyed at once without it (a caller
  // that waited for the device) — and every mesh record is pointed at the new slots. **All or
  // nothing** (W51-5b): a make that fails destroys what was made and leaves the scene exactly as
  // it was, runs, buffers and records, and returns false with the sentence.
  bool fit_runs(u32 capacity, Vector<gfx::BufferResource>* retired, std::string* error);
  // **The cascades' room made again for a settings change** (R405; renderer.md, "A settings change
  // swapped at a frame's boundary"): `resolved`'s maps (`copy_map_settings`) become the scene's,
  // and where they change the count of cascades, every buffer that count sizes — the visible list,
  // the vertex path's records, headers and indices, the cascades' argument block, and with the pool
  // its per-entry slots, its allocator's scratch, its dispatch blocks and its worst case — is made
  // again at the new count and every mesh record pointed at it, as `fit_runs` does: all or nothing,
  // the old destroyed at once. **The device is idle** (the caller waited, as a resize does). No
  // scene keeps the cascades' room for a mode it is not in (the owner, 2026-12-20).
  bool fit_cascades(const ResolvedSettings& resolved, std::string* error);
  // The pool itself is not made again (its address is in blocks the morph, the trees and the moving
  // ground keep): whether `cascades` needs no larger worst case than the pool has. A count that
  // does is a rebuild; a smaller one keeps the pool it has until the next.
  bool cascades_fit_pool(u32 cascades) const noexcept {
    return pool_vertices_for(cascades) <= deform_pool_vertices_;
  }
  u32 pool_vertices_for(u32 cascades) const noexcept;
  // Bytes into `draw_args[pass]` / `sw_args` where this view's indirect block is.
  u64 args_offset(u32 view) const noexcept { return u64{view} * gfx::k_draw_args_bytes; }
  // Bytes into `deform_args` where this (view, run)'s indirect dispatch block is.
  u64 deform_args_offset(u32 view, u32 run) const noexcept {
    return (u64{view} * k_visible_runs + run) * gfx::k_draw_args_bytes;
  }
  // Entries of the whole visible list, which is what `deform_slots` has one word each of: every
  // view's three runs, then one run per shadow cascade.
  u32 visible_entries() const noexcept {
    return (k_visible_runs * view_count_ + cascade_count_) * run_capacity_;
  }
  // `deform_slots`' bytes: a word an entry, then the four allocator dispatches' dense lists (R295;
  // gfx::DeformAllocParams::dense), each a header and a word an entry of the runs it covers.
  u64 deform_slot_bytes() const noexcept {
    return u64{visible_entries()} * 2 * sizeof(u32) + 4 * gfx::k_deform_dense_header;
  }
  // Dispatch `dispatch`'s list (0 to 2 a camera run's, 3 the cascades'), from entry `first`.
  u64 deform_dense_offset(u32 dispatch, u32 first) const noexcept {
    return (u64{visible_entries()} + first) * sizeof(u32) + dispatch * gfx::k_deform_dense_header;
  }
  // Bytes of `deform_blocks`: two words per tile of 256 entries of the largest allocator dispatch,
  // a camera run over every view or the cascades' run over every cascade (R104).
  u64 deform_block_bytes() const noexcept {
    const u32 widest = view_count_ > cascade_count_ ? view_count_ : cascade_count_;
    const u32 tiles = gfx::deform_alloc_tile_capacity(widest, run_capacity_);
    return u64{tiles > 0 ? tiles : 1u} * 2 * sizeof(u32);
  }

  // ---- the sun's cascaded shadow maps (renderer.md, "Shadows") --------------------------------
  //
  // Each cascade is one more run of the cull pass's output, **behind** every view's three, so the
  // camera's runs and everything indexed by them — the ray tracing chain's union, the census, the
  // pool's run-major allocation of the camera's runs — are exactly where they were, and a cascade's
  // entries share the one index space everything per entry is kept in (a deformed instance's pool
  // block above all). A cascade has its own indirect argument block (`shadow_args`, one per
  // cascade, `k_draw_args_bytes` apart like the views') and, on the vertex path's indexed draw,
  // its own header, records and index array behind the views' two runs.
  u32 shadow_runs() const noexcept { return cascade_count_; }  // and a lamp's map's each (R461)
  u32 shadow_cascades() const noexcept {
    return cascade_count_ > resolved_.lamp_maps ? cascade_count_ - resolved_.lamp_maps : 0u;
  }
  u32 cascade_base(u32 cascade) const noexcept {
    return (k_visible_runs * view_count_ + cascade) * run_capacity_;
  }
  u64 shadow_args_offset(u32 cascade) const noexcept {
    return u64{cascade} * gfx::k_draw_args_bytes;
  }
  // The pool pass's indirect dispatch block for a cascade's run, behind the views' (view, run)
  // ones.
  u64 shadow_deform_args_offset(u32 cascade) const noexcept {
    return (u64{k_visible_runs} * view_count_ + cascade) * gfx::k_draw_args_bytes;
  }
  // The vertex path's indexed-draw region of a cascade: region `2 * views + cascade` of the three
  // buffers, behind the views' two hardware runs.
  u64 shadow_vertex_header_offset(u32 cascade) const noexcept {
    return (u64{2} * view_count_ + cascade) * sizeof(gfx::VertexDrawHeader);
  }
  u64 shadow_vertex_records_offset(u32 cascade) const noexcept {
    return (u64{2} * view_count_ + cascade) * run_capacity_ * sizeof(gfx::VertexDrawRecord);
  }
  u64 shadow_vertex_indices_offset(u32 cascade) const noexcept {
    return (u64{2} * view_count_ + cascade) * vertex_index_capacity_ *
           gfx::k_vertex_draw_index_bytes;
  }
  // This view's pair-to-entry table (`pair_entries`), as the address the cull and the resolve take.
  // The cross-fade's table a view reads and writes, or with `view_count` the cascades'.
  u64 fade_address(u32 block) const noexcept {
    return fade_table_address(fade.address, pair_stride_, view_count_, ray_tracing_, block);
  }
  u32 fade_cascade_block() const noexcept { return view_count_; }
  u64 pair_entries_address(u32 view) const noexcept {
    return pair_entries.address + u64{view} * pair_stride_ * sizeof(u32);
  }
  // The (instance, cluster) a visibility id's pair stands for: the inverse of the cull pass's
  // `first_cluster + (pair - first_pair)`, by binary search over the instances' prefix sum. It is a
  // function of the scene alone, like the id, so a capture decodes an id without reading anything
  // back from the frame that wrote it. False for a pair past the scene's.
  bool pair_cluster(u32 pair, u32& instance, u32& cluster) const noexcept;
  // ---- the ray tracing chain's memory (docs/subsystems/renderer.md) ----------------------------
  //
  // **Sized by the frame.** The per-frame structures — the CLAS records, the cluster structures,
  // the one bottom-level set over them and the scratch the builds share — hold `rt_capacity()`
  // clusters, which `SceneRenderer` keeps a step above what recent frames built
  // (`systems/renderer/rt_capacity.h`), and never more than `rt_capacity_limit()`, the budget in
  // clusters. `rt_union_clusters()` is what they used to be sized for — every pair in every view —
  // and a scene whose union fits under both the budget and `k_initial_rt_clusters` is still given
  // exactly that, so it can never drop anything. What stays sized by the scene is small and says
  // so: the bucketing scratch (four bytes a pair a view), three words and a record an instance,
  // the top-level structure, and the 8-bit indices and float positions the builds read.
  //
  // Everything the chain holds right now, in bytes: the per-frame part at the current capacity,
  // the scene-sized part, and the templates' storage. What a summary reports as the chain's cost.
  u64 rt_bytes() const noexcept { return rt_bytes_; }
  u32 rt_capacity() const noexcept { return rt_capacity_; }
  // **The casters' own records** (R140; renderer.md, "The casters in instances of their own"): the
  // top-level records, the bottom-level records, their dense list and places are laid out twice
  // per instance slot, the casters' half after the drawn, and a frame with casters uses them.
  bool rt_caster_records() const noexcept { return rt_caster_records_; }
  u32 rt_record_halves() const noexcept { return rt_caster_records_ ? 2u : 1u; }
  u32 rt_capacity_limit() const noexcept { return rt_capacity_limit_; }
  // The budget `rt_capacity_limit()` was made from, in MiB, and where it came from: the setting,
  // the tunable or the device's rule (`resolve_rt_budget`; renderer.md, "The budget follows the
  // device"). Zero without the chain.
  u32 rt_budget_mib() const noexcept { return rt_budget_mib_; }
  RtBudgetSource rt_budget_source() const noexcept { return rt_budget_source_; }
  u32 rt_union_clusters() const noexcept { return rt_union_clusters_; }
  // What one cluster of capacity costs in the per-frame part, from the driver's own sizes: the
  // structure, its address and size words, its record, its share of the bottom-level set and of
  // the scratch. It is what turns the byte budget into `rt_capacity_limit()`.
  u64 rt_bytes_per_cluster() const noexcept { return rt_bytes_per_cluster_; }
  // The same without the opacity micromap build flag: equal to it where the scene allows none, and
  // the base of the ratio the device's budget is scaled by where it does (R120, batch 53).
  u64 rt_bytes_per_cluster_plain() const noexcept { return rt_bytes_per_cluster_plain_; }
  // The most structures a frame can ask for, from what the scene knows now: its pairs — the
  // prefix, the rings' slots and the tail as laid out, holes included — less the static forms'
  // (built once) and untraced pairs, in every view. What the first capacity is sized from
  // (`first_rt_capacity`).
  // Since R101 it leaves out the cached instances' pairs as well, which the frame references and
  // does not build (`rt_reference_estimate`).
  u64 rt_frame_estimate() const noexcept;
  // ---- the resident cluster structure cache (R101; docs/subsystems/renderer.md, "The resident
  // cluster structure cache") -------------------------------------------------------------------
  //
  // **A rigid cluster's structure is built once, not once per instance per frame.** A cached mesh
  // — every mesh of the scene's own but the static forms (they have their own structures) and any
  // with more than `gfx::k_cluster_cache_max_clusters` clusters — has a key per cluster and form
  // (drawn opaque, drawn alpha-tested, caster); a rigid instance of it builds no record of its own:
  // the first frame any instance draws a cluster builds its structure into a slot of
  // `rt_cache_slots()`, which that frame and those after it reference until the least recently
  // drawn are evicted to make room. The slots are sized at create from the scene's cached clusters
  // (twice: the drawn and the caster forms) up to the ceiling, `rt_cache_ceiling_mib()`, and made
  // more only by `take_rt_cache_step` (R268); what a frame cannot place in them it builds in its
  // own set, so the picture never depends on the cache's size. Off with `renderer.rt.cache` false,
  // under templates (instantiated every frame), under geometry streaming (a page's clusters move),
  // on a device whose geometry indices stop short of 24 bits, and for a scene read whole none of
  // whose instances it could serve. The frame's **references** are sized by the frames, by a policy
  // of their own (`rt_reference_capacity()`, the `renderer.rt.reference_mib` ceiling).
  bool rt_cache() const noexcept { return rt_cache_slots_ != 0; }
  // **How many of the scene's instances the cache would serve** (`rt_instance_cached`), counted
  // when the instances change and never per frame (`policy_counts`). A frame of a scene with none —
  // every instance deformed, untraced or a static form, as the endless desert's ring slots and a
  // forest of swaying trees are — records none of the cache's passes and the records chain's plain
  // variants, as if there were no cache (renderer.md, "The resident cluster structure cache";
  // R106).
  u32 rt_cache_instances() const noexcept { return rt_cache_instances_; }
  // **The far field at rest** (renderer.md, "The far field at rest"; R152): whether a frame's
  // field block carries the rule — the scene has field records and `renderer.flora.field_rest_m`
  // is on — so its allocator and its records' passes are handed the block, and the cache's passes
  // run for the field instances it will serve past the distance.
  bool field_rest() const noexcept {
    return field_rest_.count != 0 && flora_field_rest_m_tunable() > gfx::k_field_rest_margin_m;
  }
  const FloraFieldRest& field_rest_scene() const noexcept { return field_rest_; }
  u32 rt_cache_slots() const noexcept { return rt_cache_slots_; }
  // The ceiling the slots were sized under, in MiB, and where it came from (the tunable, or the
  // device's sixty-fourth); 0 without a cache.
  u32 rt_cache_ceiling_mib() const noexcept { return rt_cache_ceiling_mib_; }
  RtBudgetSource rt_cache_ceiling_source() const noexcept { return rt_cache_ceiling_source_; }
  u32 rt_cache_meshes() const noexcept { return rt_cache_meshes_; }
  u32 rt_cache_clusters() const noexcept { return rt_cache_clusters_; }
  u64 rt_cache_bytes() const noexcept { return rt_cache_bytes_; }
  u64 rt_cache_slot_bytes() const noexcept { return rt_cache_stride_; }
  // R268: the small class's slots (slot 0 included) and their bytes, 0 with one class.
  u32 rt_cache_small_slots() const noexcept { return rt_cache_small_slots_; }
  u64 rt_cache_small_slot_bytes() const noexcept { return rt_cache_small_stride_; }
  // The cache's table for the frame recorded in frame slot `slot`, written now with the buffers
  // the scene holds (R130): one copy a slot, so a frame in flight keeps the copy it was recorded
  // with across a swapped resize of the references. 0 without the cache. The small class's block
  // of that copy is `rt_cache_small_tables_address` (R268), 0 with one class.
  static constexpr u32 k_rt_cache_table_copies = 4;  // more than the most frames in flight (3)
  u64 rt_cache_tables_address(u32 slot) noexcept;
  u64 rt_cache_small_tables_address(u32 slot) const noexcept;
  // The frame's stamp for the cache's least-recently-drawn rule: a new one every recorded frame.
  u32 next_rt_cache_frame() noexcept { return ++rt_cache_frame_; }
  // Whether `instance`'s structures come from the cache: the records pass's `instance_cached`.
  bool rt_instance_cached(const gfx::InstanceDesc& instance) const noexcept;
  u32 rt_reference_capacity() const noexcept { return rt_reference_capacity_; }
  u32 rt_reference_limit() const noexcept { return rt_reference_limit_; }
  u64 rt_bytes_per_reference() const noexcept { return rt_bytes_per_reference_; }
  // Every cached pair in every view: what the first reference capacity is sized from.
  u64 rt_reference_estimate() const noexcept;
  // Reallocates the per-frame part for `clusters` structures (clamped to the limit). The device
  // must be idle with respect to every buffer of the chain: the caller waits first. Nothing else
  // changes — the top-level structure, its bindless slot and the scene-sized buffers stay — so a
  // frame recorded afterwards simply imports the new buffers.
  // `beyond_budget` lets the capacity pass `rt_capacity_limit()`, up to `rt_union_clusters()`: a
  // frame that asked to be complete (`FrameDesc::rt_complete`, the reference renderer's) and
  // nothing else.
  // `references` replaces the cache's reference capacity too (0 keeps it): the bottom-level set is
  // sized for both.
  // **Swapped, not waited for** (roadmap R116): with `retired`, the new buffers are made first and
  // the old ones handed to `retired` instead of destroyed, for the caller to free once the frames
  // in flight that imported them have completed (`gfx::FrameContext::defer_destroy`) — so the
  // device need not be idle. **The cache's references swap too** (R130): their table has a copy
  // per frame slot (`rt_cache_tables_address(slot)`), written when that slot's frame is recorded,
  // so a frame in flight keeps reading the copy that names the old references while the next one
  // names the new — until 2026-11-03 there was one table, a step of the references waited for the
  // device, and on the owner's v27 walk that wait was 180-190 ms of `begin_frame`. A device that
  // cannot hold both sets at once returns false with `retired` empty and nothing changed, and the
  // caller waits and calls again without it. `renderer.rt.swap_references` (true) false keeps the
  // old rule, a references step that waits: the comparison the measurement makes.
  //
  // The frame's set stands in chunks and a step is made in two halves (R152): the types are
  // rt_step.h's, the functions' bodies gpu_scene_rt_step.cpp's.
  static constexpr u32 k_rt_chunks_max = renderer::k_rt_chunks_max;
  using RtRetired = renderer::RtRetired;
  using RtResizeCost = renderer::RtResizeCost;
  using RtStepInputs = renderer::RtStepInputs;
  using RtStep = renderer::RtStep;
  bool resize_ray_tracing(u32 capacity, std::string* error = nullptr, bool beyond_budget = false,
                          u32 references = 0, RtRetired* retired = nullptr);
  const RtResizeCost& rt_resize_cost() const noexcept { return rt_resize_cost_; }
  // The two capacities and what the steps have made and let go (R550; rt_step.h).
  RtChainHeld rt_held() const noexcept {
    return {rt_capacity_, rt_reference_capacity_, rt_made_bytes_, rt_let_go_bytes_,
            rt_freed_bytes_};
  }
  u32 rt_chunk_count() const noexcept { return rt_chunk_count_; }
  u32 rt_chunk_clusters() const noexcept { return rt_chunk_clusters_; }
  // Chunk `k`'s storage (`data`, its limits and alignment): what `gfx::build_cluster_chunk` takes
  // with `clas_set` as the outputs.
  const gfx::ClusterSet& rt_chunk(u32 k) const noexcept { return clas_chunks_[k]; }
  // Every chunk's storage together, in bytes.
  u64 rt_chunk_bytes() const noexcept {
    u64 bytes = 0;
    for (u32 k = 0; k < rt_chunk_count_; ++k)
      bytes += clas_chunks_[k].data.size;
    return bytes;
  }
  // **A step in two halves** (rt_step.h): `rt_step_inputs` on the frame's thread, `make_rt_step`
  // on any, `take_rt_step` on the frame's again, `drop_rt_step` for one no longer current.
  // False (and an error) for a capacity the chain cannot take as asked: a references step under
  // `renderer.rt.swap_references` false, which must wait.
  bool rt_step_inputs(u32 capacity, u32 references, bool beyond_budget, bool swap,
                      RtStepInputs& out, std::string* error = nullptr) const;
  static bool make_rt_step(const gfx::Device& device, const RtStepInputs& inputs, RtStep& out,
                           std::string* error = nullptr);
  static void drop_rt_step(const gfx::Device& device, RtStep& step) noexcept;
  bool rt_step_current(const RtStepInputs& inputs) const noexcept {
    return inputs.generation == rt_generation_;
  }
  void take_rt_step(RtStep& step, RtRetired* retired);
  // What a step to `capacity` and `references` allocates beside what the scene holds, in bytes at
  // the chain's own prices: the clusters of the chunks it makes and the references when they
  // change. What a swap asks room for.
  u64 rt_step_bytes(u32 capacity, u32 references) const noexcept;
  // **The cluster cache grown from use** (R268; `RtCacheStep`): what a cache under `ceiling_mib`
  // makes, false where that is no slot more; and one taken, its first contents recorded in `cb`.
  bool rt_cache_step_inputs(u32 ceiling_mib, RtCacheStepInputs& out) const noexcept;
  bool take_rt_cache_step(RtCacheStep& step, gfx::CommandList cb, RtRetired& retired);
  // **Static structures for rigid forms** (docs/subsystems/renderer.md, "Static structures for
  // rigid forms"; `ResolvedSettings::static_forms`). A rigid distance form drawn at its frontier is
  // a fixed cut, so its cluster structures and one bottom-level structure are built here once, at
  // create, and every instance of it the tail places is flagged `gfx::k_instance_static_rt` and
  // referenced from the top-level structure by `static_addresses` — the frame's records pass
  // leaves it out. `static_meshes()` is how many forms have one, `static_clusters()` the clusters
  // built once over all of them, `static_bytes()` what they hold (in `rt_bytes()` as well),
  // `static_instances()` how many of the instance table's slots reference one now, and
  // `static_pairs()` those slots' pairs: what the frame no longer builds per instance.
  bool static_forms() const noexcept { return static_forms_; }
  bool static_mesh(u32 mesh) const noexcept {
    return static_forms_ && mesh < static_of_mesh_.size() && static_of_mesh_[mesh] != ~0u;
  }
  u32 static_meshes() const noexcept { return static_count_; }
  u32 static_clusters() const noexcept { return static_clusters_; }
  u64 static_bytes() const noexcept { return static_bytes_; }
  // What the forms' cluster structures would have reserved at the driver's most for each (R143):
  // they are packed to the size they are, so `static_bytes()` is less.
  u64 static_reserved_bytes() const noexcept { return static_reserved_bytes_; }
  // The instance slots the chain's per-instance tables hold: what the bottom-level build was over
  // every frame until R143, and what the top-level structure still is.
  u32 rt_instance_slots() const noexcept { return rt_instance_slots_; }
  u32 static_instances() const noexcept { return static_instances_live_; }
  u64 static_pairs() const noexcept { return static_pairs_live_; }
  // u64 per mesh: its static bottom-level structure's address, or 0 (TlasReferenceParams); 0 for
  // a scene with none. The static set has one record per mesh, so its address table is this.
  u64 static_addresses() const noexcept {
    return static_build_ ? static_blas_.addresses.address : 0u;
  }
  const ReflectFar& reflect_far() const noexcept { return reflect_far_; }  // R260: reflect_far.h
  ReflectFar& reflect_far() noexcept { return reflect_far_; }  // a frame marks its top level (R276)
  // The vertex path's indexed draw (gfx::VertexDrawHeader): for each view and each of the two
  // hardware runs, run-major like the visible list, a header, a record per pair and an index array
  // of `vertex_index_capacity()` triangles, in three buffers. Empty unless the resolved settings
  // draw indexed. These are byte offsets into `vertex_headers`, `vertex_records`, `vertex_indices`.
  u64 vertex_header_offset(u32 view, u32 run) const noexcept {
    return (u64{run} * view_count_ + view) * sizeof(gfx::VertexDrawHeader);
  }
  u64 vertex_records_offset(u32 view, u32 run) const noexcept {
    return (u64{run} * view_count_ + view) * run_capacity_ * sizeof(gfx::VertexDrawRecord);
  }
  u64 vertex_indices_offset(u32 view, u32 run) const noexcept {
    return (u64{run} * view_count_ + view) * vertex_index_capacity_ *
           gfx::k_vertex_draw_index_bytes;
  }
  u32 vertex_index_capacity() const noexcept { return vertex_index_capacity_; }
  u64 vertex_draw_bytes() const noexcept {
    return vertex_headers.size + vertex_records.size + vertex_indices.size;
  }
  u32 tlas_slot() const noexcept { return tlas_slot_; }

  // ---- skinning ---------------------------------------------------------------------------
  //
  // The renderer's half of docs/subsystems/animation.md's contract. A frame hands over one
  // contiguous span of `anim::JointMatrix` and one `InstanceJoints` per instance; the frame
  // copies the span into its place's region of `joints` with **one memcpy**, rewrites that
  // place's copy of the deform table so each skinned instance's `DeformDesc::joints` points into
  // that region, and passes the place's table address to the pool pass through
  // `gfx::DeformParams::deform`. Nothing is allocated and nothing is uploaded per instance.
  //
  // **Why there are two deform tables.** `MeshDesc::deform` is baked into an array uploaded once,
  // and `scene.slang`'s `load_position` reads it on every position read of every rasterizer — for
  // `pool_offset` alone, which never changes. Only `joints` and `joint_count` change per frame,
  // and only `deform.slang` reads them, through a push constant. So the static table stays
  // exactly what it was (device-local, written once, what a non-skinned `--deform` run uses) and
  // the per-frame one is a separate host-visible buffer with a region per place (frame_places.h:
  // the next frame's second pool write reads it as last frame's, so never per frame slot, R419).
  bool skinned() const noexcept { return skinned_; }
  // **The water bodies the pool lifts** (S100; water.md, "The mesh"): their deform records, whose
  // clock and tide words a frame writes into its own copy of the table (`deform_frame`).
  bool water_lifted() const noexcept { return !water_deforms_.empty(); }
  std::span<const u32> water_deforms() const noexcept {
    return {water_deforms_.data(), water_deforms_.size()};
  }
  // **The bodies drawn from a live state** (W192; water.md, "A body drawn from the live state"):
  // a body whose shape is a grid has a water record whose `cache` word names its
  // `gfx::WaterLiveGrid`, one copy per frame place in a host-visible buffer, so a host can name each
  // recording's state copy without racing a frame in flight. Until a source is set the grid reads
  // a zero bed and a zero depth, which is dry everywhere: every vertex parked under the datum.
  // `water_live_deforms()[k]` is live body k's record; its `water_live_instance(k)` its instance.
  u32 water_live_count() const noexcept { return water_live_deforms_.size(); }
  std::span<const u32> water_live_deforms() const noexcept {
    return {water_live_deforms_.data(), water_live_deforms_.size()};
  }
  u32 water_live_instance(u32 k) const noexcept {
    return k < water_live_instances_.size() ? water_live_instances_[k] : ~0u;
  }
  // Place `place`'s copy of live body k's grid, for that place's copy of the record.
  u64 water_live_grid_address(FramePlace place, u32 k) const noexcept;
  // The same for deform record `d`: its place's grid when `d` is a live body's record, else 0 (a
  // frame that rewrites its records from the static table puts each place's grid back by it).
  u64 water_live_cache(FramePlace place, u32 d) const noexcept {
    for (u32 k = 0; k < water_live_deforms_.size(); ++k)
      if (water_live_deforms_[k] == d) return water_live_grid_address(place, k);
    return 0;
  }
  // Live body k reads `state` (plane 0 of a copy: nx * nz f32 depths) and `bed` (nx * nz f32 above
  // the grid's datum) in the recordings of frame place `place` (a frame step's
  // `FrameStepContext::place`, never its slot: R419), or, without one, in every place's (a stand-in
  // set once between frames). Both addresses must outlive the recordings that read them; 0 for
  // either goes back to the zero buffer. False past the live bodies. Const because it writes only
  // the grids' host-visible copies, which a const scene's renderer hands a host.
  // `dry_depth_m` at or above zero replaces the grid's dry depth with the state's own.
  bool set_water_live_source(u32 k, u64 state, u64 bed, FramePlace place,
                             f32 dry_depth_m = -1.0f) const noexcept;
  bool set_water_live_source(u32 k, u64 state, u64 bed) const noexcept;
  // **The state's barrier** (W192): the state and bed as `graph` imported them this recording, which
  // the pool pass declares as reads so the graph orders it after the step that wrote them, not by
  // the luck of a global barrier. Cleared by naming another graph; none for a stand-in source.
  void set_water_live_reads(const gfx::RenderGraph* graph, gfx::RgBuffer state,
                            gfx::RgBuffer bed) const noexcept;
  std::span<const gfx::RgBuffer> water_live_reads(const gfx::RenderGraph* graph) const noexcept {
    if (graph == nullptr || graph != water_live_graph_) return {};
    return {water_live_reads_, water_live_read_count_};
  }
  // Live body k's grid's world corner (cell (0, 0)'s low corner; y the datum), as the scene gave it.
  WorldPos water_live_corner(u32 k) const noexcept {
    return k < water_live_corners_.size() ? water_live_corners_[k] : WorldPos{};
  }
  // Live body k's grid as the load made it (the state, bed and slot copies aside).
  const gfx::WaterLiveGrid* water_live_grid(u32 k) const noexcept {
    return k < water_live_load_.size() ? &water_live_load_[k] : nullptr;
  }
  // R273 (2026-12-16): the terrain's layers carry a relief (`renderer.water.live_relief_mm`).
  bool water_live_relief() const noexcept { return water_live_relief_; }
  // **The scene's wind on the water** (scene_wind.h; gfx.md, "The wind a scene names"; W136): the
  // copies that bring every body that draws a wave table to the sea of sky time `sky_time_s`, made
  // by the frame's "water wind" transfer into `materials` and `water_surfaces()`; empty when
  // nothing moved.
  // **Under a live wind** (W151; gfx.md, "The live wind"): `live` is the frame's, and each body's
  // own sea is stepped by the world clock's seconds since the last frame (`world_time_s`).
  std::span<const WaterWindUpload> water_wind_frame(f64 sky_time_s, const gfx::WindLive& live = {},
                                                    f64 world_time_s = 0.0);
  // **What the frame's wind was** (W151): the live state the frame named, the wind the trees took
  // from it (`scene_flora_wind`, in metres a second: their strength times the mean day's 5 m/s; 0
  // where no wind reaches them) and the first wave-drawing body's sea, as last drawn.
  struct WindStats {
    gfx::WindLive live{};
    f64 speed_m_s = 0.0;     // the live mean and its forced gust (`gfx::wind_live_speed`)
    f64 trees_m_s = 0.0;     // what the trees' sway was given this frame
    f64 sea_height_m = 0.0;  // the first body's significant height drawn (0: no body)
    f64 sea_period_s = 0.0;
    u32 bodies = 0;  // bodies that draw a wave table
    // The scene's own mean wind at the frame's sky time (0 with none): what a host's first wind
    // key steps from.
    f64 scene_mean_m_s = 0.0;
    f64 scene_to_deg = 0.0;
  };
  const WindStats& wind_stats() const noexcept { return wind_stats_; }
  const gfx::BufferResource& water_surfaces() const noexcept { return water_surfaces_; }
  u32 max_joints() const noexcept { return max_joints_; }
  u32 skinned_instances() const noexcept { return skinned_instances_; }
  // Entries of the deform table: one per instance that reads the pool, which is every instance
  // under `--deform` and the skinned ones otherwise.
  u32 deform_count() const noexcept { return deform_descs_.size(); }
  // The instance each deform entry belongs to, so the frame can find an entry's `InstanceJoints`.
  std::span<const u32> deform_instances() const noexcept {
    return {deform_instance_.data(), deform_instance_.size()};
  }
  // The static table as it was uploaded, which is what each frame's copy starts from.
  std::span<const gfx::DeformDesc> deform_descs() const noexcept {
    return {deform_descs_.data(), deform_descs_.size()};
  }
  u64 joint_bytes() const noexcept { return u64{max_joints_} * sizeof(anim::JointMatrix); }
  anim::JointMatrix* joint_slot(FramePlace place) noexcept {
    return static_cast<anim::JointMatrix*>(joints.mapped) + u64{place.index()} * max_joints_;
  }
  u64 joint_slot_address(FramePlace place) const noexcept {
    return joints.address + u64{place.index()} * joint_bytes();
  }
  // Whether the scene has a **per-frame** copy of the deform table. Skinning forces one (the bone
  // matrices are per frame) and so do morph channels (the pose weights are), and a frame writes
  // it and passes its address instead of the scene's static one.
  bool has_frame_table() const noexcept { return deform_frames.mapped != nullptr; }
  // A region a place, `deform_capacity()` entries apart: the entries a scene read whole has, and
  // room past them for a streamed world's trees (renderer.md, "Streamed trees sway").
  gfx::DeformDesc* deform_frame(FramePlace place) noexcept {
    return static_cast<gfx::DeformDesc*>(deform_frames.mapped) +
           u64{place.index()} * deform_capacity_;
  }
  u64 deform_frame_address(FramePlace place) const noexcept {
    return deform_frames.address + u64{place.index()} * deform_capacity_ * sizeof(gfx::DeformDesc);
  }
  u32 deform_capacity() const noexcept { return deform_capacity_; }
  // The load's entries: the ones a morph weight, a joint run or a static cache can belong to. A
  // streamed world's trees follow them.
  u32 load_deform_count() const noexcept { return load_deforms_; }

  // ---- morph channels (geometry.md, "Morph channels"; gfx.md, "The deform chain") -------------
  //
  // The scene's channel array is every mesh's concatenated, and `geometry::ClusterMeshPart`
  // records each mesh's run. What lives here is the GPU side of it: the stream's six arrays
  // behind one `gfx::MorphParams` block, one weights region per deformed instance per frame place
  // (the static half and the pose half, which is what the two stages read), the normal pool the
  // chain writes beside the positions, and the static shape caches.
  u32 morph_channel_count() const noexcept { return morph_channel_count_; }
  bool morphed() const noexcept { return morph_channel_count_ > 0; }
  u64 morph_params_address() const noexcept { return morphed() ? morph_params.address : 0; }
  // The deformed normal pool: a scene with morph channels carries one, and so does one with terrain
  // levels, whose pool pass writes the moved field's normals (below).
  u64 normal_pool_address() const noexcept {
    return morphed() || !terrain_.empty() || flora() ? deform_normals.address : 0;
  }

  // ---- swaying trees (docs/subsystems/renderer.md, "The flora stage") -------------------------
  //
  // Every loaded instance of a mesh that carries the motion contract, under
  // `ResolvedSettings::flora_motion`, is a deformed instance of the flora stage: laid out at load
  // as the deform records are, its parts given a run of the frame's part-pose table, its spheres
  // padded by the sway's bound. A dynamic scene's tail sways too since W74 (renderer.md, "Streamed
  // trees sway"): a tail instance of a mesh with the contract takes a record of its mesh's free
  // list when its tile arrives and gives it back when it leaves. What lives here is the scene's
  // motion vertex stream (one u32 per scene-wide vertex), the table (`k_joint_slots` regions of
  // every tree's parts, host-visible), and the push's state between frames.
  // A scene with grass posed as a field (renderer.md, "The field kind") has the stage whether or
  // not a tree sways: its frame block is what the pool pass bends the blades from.
  bool flora() const noexcept { return !flora_instances_.empty() || flora_field_; }
  TrailState& trail() noexcept { return trail_; }  // W222: a host's stamps go to its field
  // Whether the tail's trees sway: a dynamic scene with a mesh the tail may name that does.
  bool flora_tail() const noexcept { return flora_tail_; }
  u64 flora_motion_address() const noexcept { return flora() ? flora_motion_.address : 0; }
  // Its records, one 4-byte record a vertex of the load: the resolve reads it within them (G250).
  u32 flora_motion_vertices() const noexcept {
    return flora() ? static_cast<u32>(flora_motion_.size / 4u) : 0u;
  }
  // The vertices' own shade (G245): section 41's record a scene-wide vertex, up to the last mesh
  // that has them, or a pool vertex of a streamed scene (G313, page_sward.h); 0 and 0 for none.
  u64 sward_shade() const noexcept;
  u32 sward_shade_vertices() const noexcept;
  // Poses every tree's parts into the region of the frame's place (frame_places.h: the renderer's,
  // the one index of every table a later frame reads; never `slot`'s, which keeps the sway caps
  // alone: T383, R419) and returns its address (0 with no
  // trees): the frame's wind, or the ground's record at the sky's hour `sky_time_s` (the weather
  // follows the day), or the tunables'; the sway runs on the world clock `world_time_s`
  // (clocks.h), and the push's ease advances by the frame ticks since the last call. Allocates
  // nothing; the instances are posed on the poser's pool when the scene made one (flora_poser.h),
  // to the same bytes as on this thread.
  // `eye` is the frame's origin: the field kind's gust waves are phased at it (renderer.md, "The
  // field kind"), whose block is written every frame a field mesh exists; `proj_scale`: G366's.
  u64 flora_frame(u32 slot, FramePlace place, const FrameFlora& frame, u64 frame_index,
                  f64 world_time_s, f64 sky_time_s, const WorldEye& eye = WorldEye{},
                  const gfx::WindLive& live = {}, f32 proj_scale = 0.0f) noexcept;
  // **The padding follows the wind** (W154-2; flora_motion.h, "the padding follows the wind"):
  // once a frame, after `water_wind_frame` and before the tables and records are prepared, chooses
  // the ladder's rung from the trees' wind's ceiling and rewrites at most
  // `renderer.flora.padding_records` swaying instances' records towards it, so the records this
  // frame uploads hold the load `flora_frame` then holds the sway at. Allocates nothing once its
  // lists have grown to the scene's.
  void flora_padding_frame(const FrameFlora& frame, f64 sky_time_s, const gfx::WindLive& live,
                           f64 world_time_s) noexcept;
  // The load the sway is held at this frame: the rung every swaying record carries.
  f32 flora_hold_load() const noexcept {
    return flora_rung_load(flora_ladder_.hold, flora_ladder_top_);
  }
  // **The hand-off's clock** (G136; renderer.md, "The hand-off by distance"): the frames
  // `flora_frame` was called for, modulo 2^22 — what an instance's load-in stamp is counted from,
  // by the cull pass (`gfx::CullParams::handoff_tick`) and the pool pass (the field block's
  // `push.w`).
  u32 handoff_tick() const noexcept {
    return static_cast<u32>(flora_frames_) & gfx::k_instance_stamp_mask;
  }
  struct FloraStats {
    u32 instances = 0;         // swaying instances
    u32 parts = 0;             // their parts, the table's length a slot
    u32 pushed_parts = 0;      // parts the walker bent this frame (any ease)
    f32 max_padding = 0.0f;    // the largest sphere padding the sway gave an instance, metres
    f32 wind_strength = 0.0f;  // this frame's, over a record's mean
    Vec2 wind_to{};            // where it blew to, x and z
    u32 chunks = 0;            // the poser's chunks (1: one run on the frame's thread)
    u32 workers = 0;           // its pool's threads besides the frame's; 0 is no pool
    // A streamed world's trees (renderer.md, "Streamed trees sway"): how many of `instances` are
    // the tail's now, the records the tail has made (each its mesh's, reused when a tree of that
    // mesh leaves), and the bytes its room costs — the deform records and their per-frame copies,
    // the part poses of every place's region, the push state.
    u32 tail_instances = 0;
    u32 tail_records = 0;
    u64 tail_bytes = 0;
    u64 tail_repurposed = 0;  // records another mesh took, their entry rewritten
    // The padding ladder (W154-2): the rung the records carry and its load, the steps taken, the
    // records they rewrote, and the frames a step's writes were spread over.
    u32 padding_rung = 0;
    f32 padding_load = k_flora_calm_load;
    u64 padding_steps = 0;
    u64 padding_writes = 0;
    u64 padding_walk_frames = 0;
    // The far forest's lean (W154-2): the still forms' slots, the records the lean rewrote, the
    // walks it took, and the lean of the walk's wind on the leaning-most still mesh (m per m).
    u32 still_slots = 0;
    u64 still_writes = 0;
    u64 still_walks = 0;
    f32 still_lean = 0.0f;
    u32 far_tiles = 0;  // W158: the far tiles that lean, and the records their lean wrote
    u64 far_writes = 0;
    // The field kind and the caster policy (renderer.md, "The field kind", "The caster policy";
    // R95): the meshes posed as a field and their instances now (loaded and the tail's, every one
    // sharing its mesh's record), and the instances by what their species' policy keeps them out
    // of — the farther cascades, the pool in a cascade, the ray tracing chain. Counted when the
    // instances change, never per frame.
    u32 field_meshes = 0;
    u32 field_instances = 0;
    u32 casters_nearest = 0;   // cast into fewer than every cascade
    u32 casters_rest = 0;      // a cascade draws them at rest
    u32 untraced = 0;          // never in the chain's records
    u64 pose_table_bytes = 0;  // the part-pose table, every place's region with its field block
    // Commits the tail's budget refused whole (`renderer.flora.tail_budget_mib`; renderer.md, "A
    // commit past the tail's budget withholds its farthest tiles"): since R137 only a commit whose
    // nearest changed block alone would pass the budget.
    u64 tail_refused = 0;
    // **Withheld by the tail's budget** (R137): the last commit's blocks left out, farthest first,
    // and their instances; the commits that withheld any; and the budget itself, bytes, with where
    // it came from (`resolve_flora_tail_budget`: "tunable" or "device").
    u32 tail_withheld_tiles = 0;
    u32 tail_withheld_instances = 0;
    u64 tail_withholding_commits = 0;
    u64 tail_budget_bytes = 0;
    const char* tail_budget_source = "device";
    // The bound's room for the last commit it admitted, bytes: what the tables grow to with the
    // records that commit makes, counted once. Equal to `tail_bytes` once `relayout` has grown
    // them.
    u64 tail_bound_bytes = 0;
    // The CPU's posing, on the frame's thread with the poser's pool: summed over the frames that
    // posed, and the longest.
    u64 pose_ns_sum = 0;
    u64 pose_ns_max = 0;
    u64 posed_frames = 0;
    u32 posed_place = 0;  // the region the last of them wrote: the frame's place (frame_places.h)
    // **The trees' water** (W182; flora.md, "Motion under water"), with `renderer.flora.water` on
    // and a host that answers: the swaying trees held with an answer, the wet ones and those under
    // a drawn train, the bodies' drawn trains, and the questions — summed over the frames that
    // posed with water, and the most in one frame. A tree is asked once, so the sum is the trees
    // and a steady frame asks none.
    u32 water_trees = 0;
    u32 water_wet = 0;
    u32 water_drawn = 0;
    u32 water_trains = 0;
    u64 water_asks = 0;
    u32 water_asks_max = 0;
    u64 water_frames = 0;
    // **The swaying trees by ring** (R413; motion_census.h): per rank, the trees posed and their
    // parts, summed over the frames and the most in one; the trees a still mask stilled, and it.
    static constexpr u32 k_ring_ranks = 6;
    u64 ring_trees[k_ring_ranks] = {};
    u64 ring_parts[k_ring_ranks] = {};
    u32 ring_trees_max[k_ring_ranks] = {};
    u32 ring_parts_max[k_ring_ranks] = {};
    u64 ring_frames = 0;
    u32 still_rings = 0;
    u64 ring_stilled = 0;
  };
  JsonValue sway_rings_summary() const;  // the summary's `flora.rings` (R413)
  const FloraStats& flora_stats() const noexcept { return flora_stats_; }
  // Per slot, a swaying tree's farthest tip's move since the last frame (x, m) and its crown's
  // distance (y): the census's, `renderer.rt.census_motion` (R206, flora_census.cpp); empty
  // otherwise.
  std::span<const Vec2> flora_motion() const noexcept { return {motion_.data(), motion_.size()}; }
  // This slot's LOD caps (`gfx::CullParams::sway_lod`; R206, sway_lod.cpp), 0 at the calm rung.
  u64 sway_lod_address(u32 slot) const noexcept {
    return sway_lod_on_ ? sway_caps_.address + u64{slot} * sway_cap_count_ * sizeof(f32) : 0;
  }
  // The floats that region holds (`gfx::CullParams::sway_lod_count`, R206-H1): every mesh that can
  // sway is under it; the cull reads no cap for a mesh past it, which keeps its whole padding.
  u32 sway_lod_count() const noexcept { return sway_cap_count_; }
  // Both words a cull block takes, the table's address and its count, written together so no
  // caller hands the cull one without the other.
  void set_sway_lod(u32 slot, gfx::CullParams& cull) const noexcept {
    cull.sway_lod = sway_lod_address(slot);
    cull.sway_lod_count = cull.sway_lod != 0 ? sway_cap_count_ : 0u;
  }
  // The CPU's mirror of the cull's read (cluster_cull.slang, R206-H1): the cap this slot's frame
  // puts on a deformed instance of `mesh`'s LOD padding, in mesh-space metres — +inf (no cap: the
  // whole padding) when the table is off this frame or the mesh is past it. For the tests.
  f32 sway_lod_cap(u32 slot, u32 mesh) const noexcept;
  // Whether `slot`'s region holds the table as it stands: what a frame on that slot wrote before
  // its cull read it. A region no frame has written since the table changed holds an older one.
  bool sway_lod_current(u32 slot) const noexcept {
    return slot < k_joint_slots && sway_cap_written_[slot] == sway_cap_version_;
  }
  // **The normal pool this frame reads** — `normal_pool_address()`, except in a scene whose pool
  // normals are the trees' alone on a frame where no part of any tree moves: then 0, and the
  // resolve shades every tree from the attribute stream's rest normals with the rigid path's own
  // instructions. The pool's decode is not the attribute stream's (scene.slang's
  // `decode_oct_normal` and material.slang's `decode_normal_oct`), so a calm tree shades from the
  // rigid path's own normals, and a calm frame writes no normal pool at all.
  u64 frame_normal_pool_address() const noexcept {
    return flora() && !morphed() && terrain_.empty() && !flora_moving_ ? 0 : normal_pool_address();
  }

  // ---- terrain levels (docs/subsystems/renderer.md, "The dunes in time-lapse") ----------------
  //
  // A scene whose terrain is the dune generator's, drawn with `ResolvedSettings::terrain_levels`,
  // draws it as **deformed instances**: the pool pass writes each vertex of the cut at its lattice
  // point with the height blended between two evaluated fields (deform.slang's terrain stage, a
  // `gfx::TerrainLevelDesc` per level). What lives here is the device side and nothing else: per
  // level, field buffers big enough for the level's largest window — three for the scene's grid
  // (the pair drawn and the next), four for a ring (the pair drawn and the pair a re-centre draws
  // next) — and a host-visible table of level descriptions per frame slot. The fields arrive from
  // the host (`TerrainMotion` evaluates them off the frame) in host-visible staging buffers that
  // the frame copies from and then retires, so a field's upload waits for nothing and blocks
  // nothing.
  static constexpr u32 k_terrain_field_slots = 4;
  u32 terrain_level_count() const noexcept { return terrain_.size(); }
  // Whether the last `terrain_prepare` wrote every level as the one before it did, to the byte, and
  // copied nothing into a field: its tiles' vertices did not move (R317 leg 2; accumulation_pass.h).
  bool terrain_still() const noexcept { return terrain_still_; }
  u32 terrain_field_slots(u32 level) const noexcept {
    return level < terrain_.size() ? terrain_[level].slots : 0u;
  }
  // Whether nothing handed to `terrain_upload` for `level` is still waiting for a frame to copy it.
  bool terrain_uploaded(u32 level) const noexcept {
    return level < terrain_.size() && terrain_[level].pending.empty();
  }
  const TerrainLattice& terrain_lattice(u32 level) const noexcept {
    return terrain_[level].lattice;
  }
  // Samples one field buffer of `level` holds.
  u64 terrain_field_capacity(u32 level) const noexcept { return terrain_[level].capacity; }
  // The scene instance that draws `level`.
  u32 terrain_instance(u32 level) const noexcept { return terrain_[level].instance; }
  // A host-visible, persistently mapped buffer for `samples` heights of `level`, which the caller
  // fills from any thread and hands to `terrain_upload` (or back, `terrain_retire`). **Kept and
  // handed out again**: a staging buffer comes back to the scene once the frame that copied its
  // last piece is done, and the next field takes the smallest one it fits in; a new one is made,
  // `level`'s field capacity long, only when none is free — a time-lapse's first fields and a
  // re-centre's first pairs — so the frames that follow make none (renderer.md, "What a frame waits
  // for"). Until 2026-10-04 every field made a buffer and the frame freed it.
  bool terrain_staging(u32 level, u64 samples, gfx::BufferResource& out,
                       std::string* error = nullptr);
  // How many field staging buffers the scene has made, and holds free now.
  u32 terrain_field_stagings() const noexcept { return field_staging_made_; }
  u32 terrain_field_stagings_free() const noexcept { return field_pool_.size(); }
  // Queues `staging` to be copied into field slot `slot` of `level`, in pieces over as many frames
  // as the upload budget takes (`set_terrain_upload_budget`), before anything in those frames reads
  // a field; the staging buffer comes back once the frame that records its last piece is done
  // (`terrain_staging`). An `urgent` field —
  // one the next frame shows — goes over whole in that frame. `window` says which lattice window
  // the heights cover (its `heights` is ignored). A slot may be shown from the frame that records
  // its last piece (`terrain_slot_uploaded`); a second copy into the same slot replaces the first.
  // The copies are ordered after every frame already submitted that read the slot.
  bool terrain_upload(u32 level, u32 slot, const gfx::TerrainField& window,
                      const gfx::BufferResource& staging, std::string* error = nullptr,
                      bool urgent = false);
  // Whether no piece of a copy into field slot `slot` of `level` is still to be recorded — or
  // would be left over by the next frame, which records every piece when the budget is 0.
  bool terrain_slot_uploaded(u32 level, u32 slot) const noexcept;
  // Bytes of fields a frame copies at most; 0 is all of them. `renderer.terrain.upload_mib` when
  // the scene is made; an offscreen time-lapse, which waits for its fields, sets 0.
  void set_terrain_upload_budget(u64 bytes) noexcept { terrain_upload_budget_ = bytes; }
  u64 terrain_upload_budget() const noexcept { return terrain_upload_budget_; }
  // A staging buffer from `terrain_staging` that nothing will copy after all (a field a re-centre
  // made stale): it comes back with the next frame's.
  void terrain_retire(const gfx::BufferResource& staging) {
    if (staging.buffer.valid()) field_retired_.push_back(staging);
  }
  // What `level` draws from the next frame on: field slot `slot_a`, and `slot_b` blended in by
  // `blend` (`~0u` for none), its spheres padded by `padding` metres, and nothing of it inside
  // `hole` (x0, z0, x1, z1; empty when x1 <= x0).
  void terrain_show(u32 level, u32 slot_a, u32 slot_b, f32 blend, f32 padding, Vec4 hole) noexcept;
  // **The rings' chunks** (renderer.md, "The rings in the scene"). Each ring level has
  // `terrain_slots(level)` slots — a mesh and an instance at its chunk's corner each,
  // `terrain_slot_clusters` clusters and pairs apiece — and arenas of vertices and triangles. A
  // chunk goes into a free slot (`terrain_chunk_upload`: its clusters, LOD records, positions,
  // attributes and triangles, and with ray tracing its float positions and 8-bit indices, staged
  // for the next frame to copy, with its offsets moved to the slot's and the arenas'), and is
  // drawn from the frame in which `terrain_chunk_show` turns its slot on, which is also where its
  // predecessor's is turned off and freed. False, with a sentence, when no slot or no arena room
  // is left, and nothing changes.
  u32 terrain_slots(u32 level) const noexcept;
  u32 terrain_slot_clusters(u32 level) const noexcept;
  u32 terrain_free_slots(u32 level) const noexcept;
  // A ring's arenas: what is free in all, and the largest free run, in vertices and triangles.
  struct ArenaFree {
    u64 vertices = 0;
    u64 largest_vertices = 0;
    u64 triangles = 0;
    u64 largest_triangles = 0;
    u64 vertex_capacity = 0;
    u64 triangle_capacity = 0;
  };
  ArenaFree terrain_arena_free(u32 level) const noexcept;
  bool terrain_chunk_upload(u32 level, TerrainChunk& chunk, std::string* error = nullptr);
  // **The terrain's staging ring** (renderer.md, "What a frame waits for"): one host-visible,
  // persistently mapped buffer, made and touched once when the scene is, that every chunk staged
  // for upload is written into, a frame's share released when its slot comes round again. Until
  // 2026-10-04 each chunk and each frame's records made a buffer of their own — an allocation on
  // the frame's thread, and first-touch page faults on every byte staged; since 2026-10-22 the
  // slots' records go through the frame slot's record staging instead (`prepare_records`), which a
  // frame never has to leave for later. A staging that does not fit (an offscreen frame that
  // uploads a whole rebuild, or the first fill) gets a buffer of its own, counted in
  // `terrain_staging_overflows`; a window's frame stages no more than fits (`terrain_chunk_fits`)
  // and leaves the rest for the next.
  bool terrain_chunk_fits(const TerrainChunk& chunk) const noexcept;
  u64 terrain_staging_bytes() const noexcept { return staging_ring_.size; }
  u64 pending_copy_room() const noexcept;  // entries the pending lists hold before they grow (W169)
  u64 terrain_staging_peak() const noexcept { return ring_peak_; }
  u64 terrain_staging_overflows() const noexcept { return ring_overflows_; }
  u64 terrain_staging_overflow_bytes() const noexcept { return ring_overflow_bytes_; }
  // On: the slot draws its chunk from the next frame. Off: it draws nothing, and its slot and arena
  // ranges are free for the next upload (whose copy the frame orders after every frame in flight).
  void terrain_chunk_show(u32 level, u32 slot, bool on) noexcept;
  // **The scene grid's UV frame** (`TerrainUvFrame`), which every slot's chunk — a world tile's, a
  // far level's, a ring's — carries its UVs from its corner in, so its instance is flagged
  // `gfx::k_instance_uv_from_corner` and the resolve and the reference add the corner back
  // (`ResolveParams::terrain_uv_*`). The frame is zero but for a side of one millimetre in a scene
  // with no terrain levels, and is then read by nothing.
  const TerrainUvFrame& terrain_uv() const noexcept { return terrain_uv_; }
  // What the rings' slots and arenas hold on the device, and what the uploads have moved.
  u64 terrain_ring_bytes() const noexcept { return terrain_ring_bytes_; }
  u64 terrain_chunk_uploads() const noexcept { return terrain_chunk_uploads_; }
  u64 terrain_chunk_upload_bytes() const noexcept { return terrain_chunk_upload_bytes_; }
  // The frame's half, called by the frame about to be recorded in frame slot `slot`: writes that
  // slot's level table, and hands over the copies to record, the field buffers the frame reads, and
  // the staging buffers to retire once it is done.
  struct TerrainUpdate {
    u64 table = 0;  // this frame slot's `gfx::TerrainLevelDesc[]`; 0 without terrain levels
    struct Copy {
      gfx::BufferResource staging;
      gfx::BufferResource field;
      u64 bytes = 0;     // this piece's
      u64 offset = 0;    // into the staging buffer and the field alike
      bool last = true;  // the field's last piece: the scene takes the staging back once it is done
    };
    Vector<Copy> copies;
    Vector<gfx::BufferResource> fields;  // every field buffer the table names
    // The rings' chunk uploads: copies into the scene's geometry buffers, which every pass that
    // reads geometry then has to be ordered after. (The slots' records are `prepare_records`'.)
    struct GeometryCopy {
      gfx::BufferHandle src;
      gfx::BufferHandle dst;
      gfx::BufferCopy region;
    };
    Vector<GeometryCopy> geometry;
    u64 geometry_bytes = 0;
    // The textures admitted since the last frame (`acquire_texture`): each an image made with
    // nothing in it and where its levels wait in a staging buffer. The same pass records them
    // (`gfx::record_image_levels_upload`), before any material that names one is drawn.
    struct ImageUpload {
      gfx::ImageResource image;
      gfx::BufferHandle staging;
      u64 offsets[gfx::k_max_image_levels] = {};
    };
    Vector<ImageUpload> images;
    // Buffers of their own that stagings the ring had no room for made: the frame frees them once
    // it is done (the ring's own share, and the fields' staging, come back to the scene instead).
    Vector<gfx::BufferResource> retire;
  };
  void terrain_prepare(u32 slot, TerrainUpdate& out);
  // The bytes of the static shape caches, the instances that read one, and those that found no room
  // and run their static stage every frame. `shape_cache_frame` moves them with the eye (R25).
  u64 static_cache_bytes() const noexcept { return static_cache_bytes_; }
  u32 static_cached_instances() const noexcept { return static_cached_instances_; }
  u32 static_uncached_instances() const noexcept { return static_uncached_instances_; }
  const ShapeCache& shape_cache() const noexcept { return shape_cache_; }
  void shape_cache_frame(const WorldEye& eye);
  // A place's weights: `2 * morph_channel_count()` floats an entry, the static half first, written
  // once a frame (R425; the floats returned) after `morph_padding_frame` padded for them (R25).
  void morph_padding_frame(std::span<const f32> pose);
  u64 write_morph_weights(FramePlace place, std::span<const f32> pose) noexcept;
  f32* morph_weight_slot(FramePlace place) noexcept {
    return static_cast<f32*>(morph_weights.mapped) + u64{place.index()} * morph_weight_floats();
  }
  u64 morph_weight_floats() const noexcept { return u64{load_deforms_} * 2 * morph_channel_count_; }
  u64 morph_weight_slot_address(FramePlace place) const noexcept {
    return morph_weights.address + u64{place.index()} * morph_weight_floats() * sizeof(f32);
  }
  // True while a weights change, or a rebuild whose recording failed, is not in every cache yet.
  bool static_cache_dirty() const noexcept { return shapes_.due(); }
  // The mesh's cluster count for deform entry `d`, which is the cache dispatch's group count.
  u32 deform_mesh_clusters(u32 d) const noexcept {
    return d < deform_mesh_clusters_.size() ? deform_mesh_clusters_[d] : 0u;
  }
  // Every instance's static weights, its padding priced again and its cache marked: one array by
  // the **scene's** channel, each instance taking its mesh's run of it.
  void set_static_weights(std::span<const f32> weights);
  // **One instance's static weights** (renderer.md, "Morphed instances"; roadmap P52's creator):
  // `weights[c]` for its own mesh's channel c, those past the span 0; its cache marked, its padding
  // priced. False, with `error`, with no morph channels or more weights than channels.
  bool set_instance_static_weights(u32 instance, std::span<const f32> weights, std::string* error);
  // The morph channels instance `instance`'s mesh has (0: none, or not an instance).
  u32 instance_morph_channels(u32 instance) const noexcept;
  // **The cache rebuilds a frame owes**, how many; `morph_submitted` settles them or owes them on.
  u32 take_static_cache_rebuilds() noexcept;
  bool static_cache_rebuild(u32 d) const noexcept { return shapes_.taken(d); }
  void morph_submitted(bool accepted);

  // ---- meshes that come and go (renderer.md, "Meshes that come and go"; R142) -------------------
  //
  // A scene whose instances come and go keeps **room for meshes that arrive after the load**: a
  // run of mesh records past the scene's own and the ring slots', an arena of clusters, and — laid
  // out by the cluster arena, a cluster's worst case apiece — the vertices and triangles they
  // index, in the scene's one set of buffers, as a terrain ring's slots are (above). A tile's mesh
  // (`PlacementMeshData`) is **admitted** into a slot the caller names: its clusters with their
  // offsets moved to the arena, its LOD records, 16-bit positions, attributes, triangles, and with
  // ray tracing its float positions and 8-bit indices, its materials' constants into the material
  // arena and its clusters' material indices — all staged for the next frame to copy, in the pass
  // that copies a ring's chunks, ordered after every frame in flight and before anything that reads
  // geometry. From that frame a tail instance may name `mesh_room().first_mesh + slot`. A mesh is
  // **retired** once no instance names it: its record draws no cluster from the next frame and its
  // room is free at once, since the copy that reuses it is ordered the same way.
  //
  // Its materials are made as the load's are, with their textures when the scene's table holds
  // them ("textures that arrive after the load", below) and their constants otherwise.
  //
  // **What does not arrive** (said on the page): coverage errors, a motion contract (it is rigid),
  // an alpha-tested mesh's entry in the shadow proxy's table and its micromaps, cluster templates,
  // static structures and the resident cluster cache (the chain builds it per frame, as it builds
  // any mesh that has neither). A paged scene (`streamed()`) has no room: its payload is a page
  // pool, and a mesh that arrives would have to arrive as pages.
  struct MeshRoom {
    u32 first_mesh = 0;     // the scene mesh of slot 0; slot s is mesh `first_mesh + s`
    u32 slots = 0;          // meshes at once
    u32 clusters = 0;       // the arena's clusters
    u32 max_clusters = 0;   // the most one mesh may have (the chain is sized by it)
    u32 materials = 0;      // the material arena's entries
    u64 cluster_bytes = 0;  // device bytes a cluster of the arena reserves, payload included
    u64 bytes = 0;          // what the room holds on the device, whatever is in it
  };
  const MeshRoom& mesh_room() const noexcept { return mesh_room_; }
  struct MeshUse {
    u32 meshes = 0;         // resident now
    u32 clusters = 0;       // of the arena, taken
    u32 materials = 0;      // of the material arena, taken
    u32 largest_free = 0;   // the longest free run of clusters: what the next mesh may be
    u64 bytes = 0;          // reserved for the resident meshes: clusters x `cluster_bytes`
    u64 payload_bytes = 0;  // what they actually hold
    u64 admitted = 0;       // over the run
    u64 retired = 0;
    u64 staged_bytes = 0;  // copied onto the device by admissions and slides (R222), over the run
  };
  MeshUse mesh_use() const noexcept;
  // Room now for a mesh (a slot is the caller's) beside others' reservations of the free total.
  bool mesh_fits(u32 clusters, u32 materials, u64 reserved_clusters = 0,
                 u64 reserved_materials = 0) const noexcept;
  // The refusals and the moves (R222; renderer.md, "The arena compacts"), and the mover: null, off.
  const MeshMoveStats& mesh_moves() const noexcept { return mesh_moves_; }
  const MeshMover* mesh_mover() const noexcept { return mesh_mover_.get(); }
  // How many material table entries a mesh takes: its materials and the default after them.
  static u32 mesh_materials(const PlacementMeshData& mesh) noexcept {
    return mesh.source.data.materials.size() + 1u;
  }
  // Admits `data` as scene mesh `mesh` (a free slot of the room). False, with a sentence and
  // nothing changed, for a mesh that is no free slot, one with no clusters or more than
  // `max_clusters`, a cluster past the scene's per-cluster limits, or no room in an arena.
  bool admit_mesh(u32 mesh, const PlacementMeshData& data, std::string* error = nullptr);
  // **A tile's mesh held for its pipelines** (R402; renderer.md, "A tile's mesh waits for its
  // pipelines"): `admit_mesh` asks the gate with the `k_scene_fact_*` bits the mesh brings that the
  // scene's pipelines lack, after its materials are read and before anything is staged. True holds
  // the admission back: false with `admit_held()` naming those bits, nothing staged, nothing drawn
  // by the fallbacks R378 left, and the facts recorded for the next load all the same. A null gate
  // (a scene's own default, and the renderer's with `renderer.pipelines.queue` off) never holds.
  struct FactGate {
    void* context = nullptr;
    bool (*hold)(void* context, u32 facts) = nullptr;
  };
  void set_fact_gate(const FactGate& gate) noexcept { fact_gate_ = gate; }
  // The bits the last `admit_mesh` was held for; 0 when it was not held.
  u32 admit_held() const noexcept { return admit_held_; }
  // **The facts of `bits` drawn from now on**, as a load that declared them draws them
  // (`take_undeclared_facts`): the queue's pipelines for them are in. Between frames.
  void adopt_facts(u32 bits) noexcept;

  // Lets scene mesh `mesh` go. The caller's contract: no instance of the tail names it.
  void retire_mesh(u32 mesh) noexcept;
  bool mesh_resident(u32 mesh) const noexcept;
  // Scene mesh `mesh`'s run of the cluster array as the device holds it now — the load's, a ring
  // slot's, or a mesh slot's (empty when nothing is admitted) — which is how a reader turns a
  // captured cluster id into a cluster of its mesh, wherever the mesh's clusters landed.
  u32 mesh_first_cluster(u32 mesh) const noexcept;
  u32 mesh_cluster_count(u32 mesh) const noexcept;

  // ---- textures that arrive after the load (texture.md, "Textures that arrive after the load";
  // R147; gpu_scene_textures.cpp) ---------------------------------------------------------------
  //
  // A scene with a mesh room keeps **one table of built textures by their `.tex` build key**: the
  // load's (pinned for the scene's life) and the ones admitted since, each with a count of who
  // holds it. `acquire_texture` takes a reference, uploading the texture if the table has none of
  // that key — an image made empty, its levels staged for the next frame's upload pass, nothing
  // waited for — and `release_texture` gives one back. `admit_mesh` takes a reference for each
  // texture its materials sample and `retire_mesh` returns them, so a caller that holds a texture
  // only until its mesh is in releases its own after the admission. A texture nobody holds leaves
  // the table at once; its image and its bindless pair go once every frame that could have
  // sampled it is done, and one wanted again before then comes back without an upload.
  struct TextureRoom {
    u32 pairs = 0;       // textures at once: a pair of sampled-image slots each
    u32 first_slot = 0;  // the reserved run's first bindless slot; pair p is `first_slot + 2p`
    u64 budget = 0;  // device bytes the admitted textures may hold (renderer.textures.budget_mib)
  };
  const TextureRoom& texture_room() const noexcept { return texture_room_; }
  struct TextureUse {
    u32 textures = 0;       // admitted and held now (the load's are not counted)
    u32 references = 0;     // held on them
    u64 bytes = 0;          // what the allocator gave them
    u32 leaving = 0;        // let go, kept until the frames that could sample them are done
    u64 leaving_bytes = 0;  // theirs: above the budget for those few frames
    u64 uploaded = 0;       // over the run
    u64 shared = 0;         // references that found the texture there (the load's included)
    u64 revived = 0;        // of those, taken back out of the leaving list
    u64 released = 0;       // textures let go
    u64 refused = 0;
    u64 staged_bytes = 0;  // copied onto the device by uploads, over the run
  };
  const TextureUse& texture_use() const noexcept { return texture_use_; }
  enum class TextureAdmit : u8 {
    held,        // a reference taken; uploaded if it had to be
    need_bytes,  // not resident and `texture.data` is empty: read it, ask again
    refused,     // no pair, the budget, or the device: `why` names the bound; nothing taken
  };
  TextureAdmit acquire_texture(const PlacementTexture& texture, std::string* why = nullptr);
  void release_texture(u64 key) noexcept;
  // Whether the table holds `key` now. **Any thread**: what a mesh's build asks before it reads a
  // `.tex` (`PlacementMeshOptions::texture_resident`). Advisory, as that says.
  bool texture_resident(u64 key) const;
  // **Every sampled texture the scene holds now** (texture.md, "Levels resident by what the frame
  // samples"; R172): the load's and the admitted ones, by bindless slot, with the image as the
  // device holds it — the levels it has and the bytes the allocator gave it and its variance chain.
  // `serial` moves whenever an admission or a release changes the list.
  struct TextureRecord {
    u32 slot = ~u32{0};
    gfx::Format format = gfx::Format::Undefined;
    u32 width = 0;
    u32 height = 0;
    u32 levels = 0;
    u64 bytes = 0;
    bool admitted = false;  // arrived with a tile's mesh, not the load's
    u32 top = 0;            // the chain's level the image's level 0 is (held by level, R172)
  };
  void texture_records(Vector<TextureRecord>& out) const;
  u64 texture_records_serial() const noexcept {  // a bound's promotion or a trim moves a slot
    return texture_use_.uploaded + texture_use_.released + texture_bound_use().promotions +
           texture_bound_use().demotions;
  }
  // **The bound** (R172 stage 1; texture_bound.h; gpu_scene_texture_bound.cpp): the load uploads a
  // managed texture from its floor, and once a recorded frame, before `terrain_prepare`, this
  // brings in off the frame the levels the observer at `eye` a lead ahead could read (`cut`: every
  // one now, before the frame draws). `texture_bound_whole` holds every texture whole from the next
  // frame on (the reference path tracer reads level 0).
  // `dt_s` steps the residency's clock (1/60 s when 0).
  void texture_bound_frame(WorldPos eye, f32 fov_y, f32 znear, u32 width, u32 height, bool cut,
                           f64 dt_s);
  void texture_bound_whole() noexcept;
  // W170: whether every level these instances of tiles' meshes can need is resident; a level that is
  // not is asked of the reader, and the caller asks again after a frame.
  bool texture_bound_ready(std::span<const SceneInstance> instances) noexcept;
  bool texture_bound_active() const noexcept { return texture_bound_ != nullptr; }
  const TextureBoundUse& texture_bound_use() const noexcept;
  // **The residency** (R172 stage 2; texture.md, "Stage 2: the trim under a ceiling"): with a
  // ceiling, the run of slots its feedback reads (false: none), that feedback's codes for a
  // recorded frame of `texture_residency_frame`'s count, and its GPU time.
  bool texture_residency_run(u32& first_slot, u32& count) const noexcept;
  u64 texture_residency_frame() const noexcept;
  void texture_residency_fold(const u32* codes, u32 count, u64 frame) noexcept;
  void texture_residency_feedback_ms(f64 ms) noexcept;

  // ---- geometry streaming (04 §4.3 step 3, §4.9; docs/subsystems/renderer.md) -----------------
  //
  // **What is paged and what is not.** The descriptors stay: `clusters`, `lods`,
  // `cluster_materials`, the page table, and the two per-cluster tables the drawing rule reads are
  // scene-sized and always resident, because the cull pass tests every pair of every frame and has
  // to be able to say "not that one" about a cluster whose payload is not here. That is 112 bytes
  // a cluster plus 48 a page against the ~1.5 KB a cluster a page carries — 7% held to stream the
  // other 93%, which is the ratio that makes the split worth making.
  //
  // **Slot-relative offsets are patched, not indirected.** When a page lands in slot *s* the host
  // rewrites that page's `geometry::ClusterDesc::vertex_offset` and `triangle_offset` to point
  // into slot *s* and uploads the 48-byte records with the payload. Nothing in any shader changes,
  // which matters more than it sounds: `gfx::ClusterDrawParams` is **full at its 128-byte push
  // limit** and `gfx::MeshDesc` at 64, so an indirection — "add the slot base of
  // `page_of_cluster[c]`" — has nowhere to put the two addresses it needs in the rasterizers, the
  // resolve and the CLAS records without restructuring every one of those blocks. See
  // docs/subsystems/gfx.md for what the indirection was measured to cost.
  bool streamed() const noexcept { return streamed_; }
  u32 page_count() const noexcept { return page_count_; }
  u32 page_slots() const noexcept { return page_slots_; }
  u32 slot_vertices() const noexcept { return slot_vertices_; }
  u64 page_sward_at() const noexcept { return page_sward_at_; }  // in `attributes`; 0: none (G313)
  u32 slot_triangles() const noexcept { return slot_triangles_; }
  u32 max_requests() const noexcept { return max_requests_; }
  u64 page_budget_bytes() const noexcept { return page_budget_bytes_; }
  u32 upload_budget_bytes() const noexcept { return upload_budget_bytes_; }
  // What the pool, the staging ring and the always-resident tables cost, which is what a summary
  // reports against the whole scene's geometry bytes (`geometry_bytes()`).
  u64 stream_bytes() const noexcept { return stream_bytes_; }
  u64 geometry_bytes() const noexcept { return geometry_bytes_; }
  // What the materials' textures take on the device, as the allocator reports it, and how many
  // were the content build's built textures against how many were decoded from their source images
  // (docs/subsystems/texture.md, "In the renderer"). Both counts are **distinct** textures: one
  // upload per distinct content per scene (docs/subsystems/renderer.md, "One upload per distinct
  // image"), however many meshes sample it.
  u64 texture_bytes() const noexcept { return texture_bytes_; }
  u32 textures_built() const noexcept { return textures_built_; }
  u32 textures_decoded() const noexcept { return textures_decoded_; }
  // Every (mesh, image) a material samples and that reached a texture, counted once per mesh; of
  // those, how many took a texture the scene already held rather than uploading their own, and the
  // device bytes those uploads would have taken. With `RenderSettings::share_textures` off the last
  // two are zero and the references are the uploads.
  u32 texture_references() const noexcept { return texture_references_; }
  u32 textures_shared() const noexcept { return textures_shared_; }
  u64 texture_bytes_saved() const noexcept { return texture_bytes_saved_; }
  bool share_textures() const noexcept { return share_textures_; }  // the setting it was built with
  // Of the uploads, the normal maps that took their normal-variance chain with them (R97;
  // `normal_filter_tunable`), and the chains' device bytes, which `texture_bytes` includes.
  u32 normal_variance_textures() const noexcept { return normal_variance_textures_; }
  u64 normal_variance_bytes() const noexcept { return normal_variance_bytes_; }
  // The bindless samplers the materials read through: one per distinct (wrap s, wrap t, filters,
  // mipmapped) combination the scene's slots asked for, however many materials share it
  // (docs/subsystems/renderer.md, "Materials"). The heightfield's own sampler is not counted.
  u32 material_samplers() const noexcept { return material_samplers_.size(); }
  // Materials whose textured slots asked for different UV transforms, of which the table can
  // carry one: they draw every slot with the base colour's (or the first textured slot's).
  u32 transform_conflicts() const noexcept { return transform_conflicts_; }
  // Where each stream begins inside a staged page, and what the page costs in total.
  //
  // **There is one formula, and this is it.** Four things read this layout and two of them being
  // a byte apart is a page that never loads or a mesh drawn out of another's bytes: the staging
  // ring's allocation, the upload budget's floor (a budget under the largest page never
  // converges), the copies `GeometryStreamer::record_uploads` records, and the byte offsets a
  // file-backed page source reads its ranges into. Every sub-block is 16-byte aligned and the
  // padding is counted, because a run of `3 * triangle_count` bytes of 8-bit indices does not end
  // on a word and a ring whose blocks drift off alignment costs a split write on every stream
  // behind it.
  struct PageStage {
    u64 clusters = 0;    // the patched `geometry::ClusterDesc` records; always at 0
    u64 quantized = 0;   // three u16 a vertex
    u64 attributes = 0;  // geometry::VertexAttributes
    u64 triangles = 0;   // one packed u32 a triangle
    u64 vertices = 0;    // float positions, only when the frame builds acceleration structures
    u64 indices8 = 0;    // and their 8-bit form, packed on the host from `triangles`
    u64 sward = 0;       // G313: geometry::ClusterFileSwardVertex a vertex; 0 when none was kept
    u64 total = 0;
    bool ray_tracing = false;
  };
  PageStage page_stage_layout(u32 page) const noexcept;
  // Every page's payload bytes for each stream, which is what an upload copies and a budget counts.
  u64 page_payload_bytes(u32 page) const noexcept { return page_stage_layout(page).total; }
  // This frame slot's residency word array, host-visible and mapped: the host writes it, the cull
  // pass reads it, and a slot is not reused until the GPU has finished the frame that had it.
  u32* residency_slot(u32 slot) noexcept;
  u64 residency_slot_address(u32 slot) const noexcept;
  // The block `gfx::CullParams::streaming` points at for this frame slot; the addresses are
  // constant except for the residency array, so there is one block per slot, written at create.
  u64 stream_params_address(u32 slot) const noexcept;

  // ---- the global buffers, read through device addresses -------------------------------------
  gfx::BufferResource clusters;           // geometry::ClusterDesc[]
  gfx::BufferResource quantized;          // three u16 per vertex on each mesh's own grid
  gfx::BufferResource vertices;           // float positions; only the acceleration builds read them
  gfx::BufferResource triangles;          // packed local indices
  gfx::BufferResource lods;               // geometry::ClusterLodDesc[]
  gfx::BufferResource attributes;         // geometry::VertexAttributes[]
  gfx::BufferResource skin;               // geometry::SkinBinding[]: 8 bytes per scene vertex
  gfx::BufferResource extra;              // geometry::VertexExtra[] (G2): 12 B a scene vertex
  u32 extra_vertices = 0;                 // how many vertices `extra` covers; 0 without it
  gfx::BufferResource meshes;             // gfx::MeshDesc[], uploaded last
  gfx::BufferResource instances;          // gfx::InstanceDesc[]
  gfx::BufferResource materials;          // gfx::ResolveMaterial[]
  gfx::BufferResource cluster_materials;  // u32 per cluster
  gfx::BufferResource lod_coverage;       // u32 per cluster (geometry::pack_lod_coverage), or none
  gfx::BufferResource shadow_coverage;    // u8 per cluster, four a u32: the proxy's (R109), or none
  gfx::BufferResource terrain_masks;  // the terrain's mask level: page table, then tiles, or none
  gfx::BufferResource terrain_formation;  // the scene's formation block (W85), or none
  gfx::BufferResource terrain_standing_water;  // the puddles' map (W409; standing_water.h), or none
  gfx::BufferResource snow_holds;         // gfx::SnowHold per material row (W410), or none
  gfx::BufferResource fade;               // u32x2 per pair per view, and the cascades'

  // ---- the frame's working set, sized by the scene and the view count --------------------------
  gfx::BufferResource visible;  // u32x2[3 * views * pair_count]: {instance, cluster} per entry
  // u32[views * pair_count]: the visible entry each pair this frame drew is, per view. The id a
  // pixel holds is the pair (docs/subsystems/gfx.md, "The tie rule"); this is the way back to
  // what is kept per entry, which the resolve needs only for a deformed instance's pool block.
  gfx::BufferResource pair_entries;
  // u32x2[pair_count]: the {instance, cluster} of every pair, written once at upload — the inverse
  // of the rasterizers' `pair_of`, and how the resolve decodes an id (`ResolveParams::pairs`).
  gfx::BufferResource pair_table;
  gfx::BufferResource draw_args[2];  // occlusion pass 1 and pass 2 indirect blocks, one per view
  gfx::BufferResource sw_args;       // the software rasterizer's indirect dispatch block, per view
  gfx::BufferResource shadow_args;   // one indirect block per shadow cascade; none without maps
  gfx::BufferResource flags[2];      // drawn last frame / this frame, ping-pong, by pair, per view
  // The vertex path's indexed draw, two hardware runs a view (gfx::VertexDrawHeader).
  gfx::BufferResource vertex_headers;  // VertexDrawHeader: arguments, cursor, fallback, dispatch
  gfx::BufferResource vertex_records;  // VertexDrawRecord per pair
  gfx::BufferResource vertex_indices;  // the index buffers, three u32 a triangle

  // ---- the deformed-vertex pool ----------------------------------------------------------------
  //
  // **The pool holds what the frame deforms, not every instance's whole mesh.** E25 gave each
  // deformed instance a block as long as its mesh's cluster-ordered vertex range — 12.2 MB for
  // 1,024 foxes, 1.7 GB if they had been FlightHelmets — to write the ~1,300 clusters a frame
  // actually touches. `deform_pool` is now a **budget** (`RenderSettings::deform_pool_mib`,
  // clamped down to what the whole-mesh layout would have taken so a small scene allocates no
  // more than it did), suballocated per frame by `deform_alloc.slang`: one block per entry of the
  // visible list, as long as that cluster's vertex count. `deform_slots` is the result — one word
  // per entry of the whole list, its block's first pool vertex or `gfx::k_no_pool_slot` — and it
  // is the address every position reader now goes through (`MeshDesc::deform_slots`).
  gfx::BufferResource deform_pool;   // f32[3 * deform_pool_vertices]; shared by every view
  gfx::BufferResource deform_slots;  // u32 per entry of the visible list: its pool vertex base
  gfx::BufferResource deform_alloc;  // gfx::DeformAlloc: the frame's cursor and overflow counters
  // u32x2 per tile of 256 entries: the allocator's three passes hand the tiles' totals and cursors
  // through it (R104, `deform_block_bytes`). Scratch within a dispatch; every dispatch reuses it.
  gfx::BufferResource deform_blocks;
  gfx::BufferResource deform_table;  // gfx::DeformDesc[] indexed by InstanceDesc::deform
  gfx::BufferResource deform_args;   // one indirect dispatch block per (view, run)
  // Skinning: the frame's bone matrices and the frame's copy of the deform table, both
  // host-visible with `k_joint_slots` regions, both absent unless an instance is skinned.
  gfx::BufferResource joints;         // anim::JointMatrix[k_joint_slots * max_joints]
  gfx::BufferResource deform_frames;  // gfx::DeformDesc[k_joint_slots * deform_count]
  // The morph stream and the chain's two morph stages.
  gfx::BufferResource morph_channels;   // geometry::MorphChannel[]
  gfx::BufferResource morph_directory;  // u32[cluster_count + 1]
  gfx::BufferResource morph_slices;     // geometry::MorphSlice[]
  gfx::BufferResource morph_indices;    // u8 per delta
  gfx::BufferResource morph_deltas;     // i16[3 * delta_count]
  gfx::BufferResource morph_normals;    // i16[3 * delta_count], or none
  gfx::BufferResource morph_params;     // one gfx::MorphParams, the block the pass reads
  gfx::BufferResource morph_weights;    // f32[k_joint_slots * deform_count * 2 * channels]
  gfx::BufferResource deform_normals;   // u32 octahedral per pool vertex
  gfx::BufferResource static_cache;     // gfx::DeformCacheVertex[], handed out per instance

  // ---- geometry streaming ----------------------------------------------------------------------
  gfx::BufferResource page_table;       // geometry::ClusterPageDesc[page_count]
  gfx::BufferResource page_of_cluster;  // u32 per cluster
  gfx::BufferResource page_children;    // geometry::ClusterChildren per cluster
  gfx::BufferResource residency;        // u32 per page, k_stream_slots regions, host-visible
  gfx::BufferResource page_used;        // u32 per page, written by the cut
  gfx::BufferResource page_requests;    // geometry::PageRequest[max_requests]
  gfx::BufferResource request_count;    // u32, the cull pass's atomic
  gfx::BufferResource request_mask;     // u32 per page: one request a page a frame
  gfx::BufferResource stream_params;    // gfx::StreamParams[k_stream_slots]
  gfx::BufferResource page_stage;       // the staging ring: one upload budget per frame slot

  // ---- ray tracing ------------------------------------------------------------------------------
  // Sized by the scene:
  gfx::BufferResource indices8;  // 8-bit packed cluster indices for the CLAS builds
  // u32[k_cluster_record_count_words]: built, wanted, instances that lost their drawn clusters,
  // instances that lost their casters (gfx::ClusterRecordParams). A transfer source, because the
  // frame's statistics copy it out for the capacity policy.
  gfx::BufferResource record_count;
  gfx::BufferResource hit_entries;  // compact record index -> original visible entry
  gfx::BufferResource slots;        // u32 per pair per view: the records pass's bucketing scratch
  // Three u32 per instance: its drawn clusters, its casters, then its dense record base; then the
  // ranges' scratch and the keep keys, two u32 per instance (gfx::cluster_instance_count_words).
  gfx::BufferResource instance_counts;
  // **The keep block** (R174; renderer.md, "Past the capacity, by size on screen"): a
  // `gfx::ClusterKeepTables` at 0, the cut words at `k_rt_keep_cut_at`, the four histograms at
  // `k_rt_keep_histograms_at`: 1 MiB, made once with the chain, whatever the scene's size.
  gfx::BufferResource rt_keep_tables;
  gfx::BufferResource blas_records;  // one 16-byte bottom-level record per instance
  // **The bottom-level build is over what the frame drew** (R143; renderer.md, "The bottom-level
  // build is over what the frame drew"; `gfx::TlasReferenceParams`): the records of the instances
  // that reference anything, which the build reads, and each instance's place among them.
  gfx::BufferResource blas_dense;  // 16 bytes per instance slot: the frame's non-empty records
  gfx::BufferResource blas_slots;  // u32 per instance slot: its place, or gfx::k_cluster_blas_none
  // One top-level instance record per instance, device-local and written once: the transforms
  // never change, and the one field that does — the bottom-level address, which the implicit
  // build of `blas_set` decides each frame — is written in on the GPU, a thread an instance
  // (`gfx::TlasReferenceParams`, tlas_references.slang).
  gfx::BufferResource rt_instances;
  gfx::AccelerationStructure tlas;
  gfx::ClusterTemplateSet clas_templates;  // --rt-templates: one per cluster, packed to size
  // Sized by the frame (`rt_capacity()` clusters), and replaced by `resize_ray_tracing`:
  gfx::BufferResource records;  // CLAS build or instantiate records written from the cull output
  // The frame's cluster set: `clas_set` holds the address and size arrays of the whole capacity
  // (and its limits; no storage of its own), `clas_chunks_` the storage, a buffer a chunk (R152).
  gfx::ClusterSet clas_set;
  gfx::ClusterSet clas_chunks_[k_rt_chunks_max];
  // u32[k_rt_chunks_max]: each chunk's count for the frame, written by clas_chunks.slang from the
  // record count's word 0; scene-sized, made with the chain.
  gfx::BufferResource clas_chunk_counts;
  gfx::ClusterBlasSet blas_set;  // every instance's cluster bottom-level structure, one build
  gfx::BufferResource rt_scratch;
  // The resident cluster structure cache (`rt_cache()`; gfx::ClusterCacheTables documents each):
  // scene-sized but for `references` and `reference_keys` (`resize_ray_tracing`) and a growth's.
  struct RtCacheBuffers {
    gfx::BufferResource tables;  // the gfx::ClusterCacheTables block, host visible
    gfx::BufferResource bases, keys, owners, stamps, free_list, misses, miss_records,
        miss_destinations, scratch, slots;
    gfx::BufferResource args;  // the cache passes' indirect dispatches (gfx::ClusterCacheTables)
    gfx::BufferResource references, reference_keys;
  };
  RtCacheBuffers rt_cache_buffers;
  gfx::ClusterSetLimits rt_cache_limits;  // the misses' explicit build: `slots` clusters
  u32 rt_cache_alignment = 0;
  // **The small slot class** (R268; renderer.md, "The cache's slots by size"), `max_clusters` 0
  // for none: the same buffers past the first block's slots, its build's limits, and where its
  // explicit build reads its records, destinations and count, and the first block's count with it.
  gfx::ClusterSetLimits rt_cache_small_limits;
  u64 rt_cache_small_records = 0, rt_cache_small_destinations = 0, rt_cache_small_count = 0;
  u64 rt_cache_first_count = 0;
  u64 rt_cache_small_args_offset = 0;  // bytes into `rt_cache_buffers.args`

 private:
  bool upload_geometry(const ResolvedSettings& resolved, std::string* error);
  bool upload_materials(const ResolvedSettings& resolved, std::string* error);
  bool upload_snow_cover(const Vector<u32>& mesh_material_base, u32 rows, gfx::ResolveMaterial& row,
                         std::string* error);  // W410
  bool upload_water_shores(std::string* error);
  bool create_working_set(const ResolvedSettings& resolved, std::string* error);
  // A buffer laid out by the runs' capacity (gpu_scene_runs.cpp): the visible list with its drop
  // counts behind it, or with `vertex_path` the vertex path's records.
  bool make_run_buffer(bool vertex_path, std::string* error);
  bool upload_pair_table(std::string* error);
  // ---- a dynamic scene's tables ----
  // One set of the tables a frame reads: the instance table and the pair table, and the instance
  // slots changed since this set was last written (`all`: every one).
  struct InstanceRange {
    u32 begin = 0;
    u32 end = 0;
  };
  struct TableSet {
    gfx::BufferResource instances;
    gfx::BufferResource pairs;
    Vector<InstanceRange> pending;
    bool all = true;
    bool carry_read =
        false;  // a frame's carry read it since its last write (T167, `prepare_tables`)
    // What the numberings since this set was last written did to its slots' `first_pair`s, as
    // runs (T154, `number_first_pairs`): applied on the GPU before its copies, and the pairs of
    // the live slots among them not copied expanded again. Their records and their top-level
    // records are not staged at all. (T137 staged every such record again, 29 MB a set.)
    Vector<PairShift> shift;
  };
  // **The tail's first pairs, numbered again where the slots stand** (T137, T154; renderer.md, "The
  // pairs are numbered again, and no slot moves"): after a change whose layout is `tight`, its runs
  // (`change_shifts_`, those it wrote taken out) go to every table set and to the CPU's own table,
  // which takes them lazily (`cpu_shift_`). `renumbered` gets the slots they cover.
  void number_first_pairs(u32& renumbered);
  // **The CPU's table catches up when it is read** (T154): the numberings it has not applied yet,
  // as runs (a pass over 349,000 records of 96 bytes is 3.7 to 5.8 ms of the frame's thread). Slots
  // a change writes are taken out; the slots a table set copies are settled first, in whole chunks
  // (R210); `table_first_pair` reads through what is pending.
  Vector<PairShift> change_shifts_;
  Vector<PairShift> cpu_shift_;
  Vector<PairShift> shift_scratch_;
  void settle_first_pairs(std::span<const InstanceRange> copied);
  // Every list of runs above, each set's and the carry's, given its bound where the tail's capacity
  // is set or its blocks declared (T215, R210: `shift_run_bound`), so no frame grows one.
  void reserve_shift_lists();
  // What a live tail slot was made from, to tell a block that came back unchanged.
  struct InstanceKey {
    u32 mesh = 0;
    f32 bounds_padding = 0.0f;
    Transform3 transform;
    u8 handoff = 0;
    scene_gen::GroundSlope lift{};  // G301: a bank steepened past the cap changes only this
    bool operator==(const InstanceKey&) const = default;
  };
  static InstanceKey key_of(const SceneInstance& instance) noexcept {
    return InstanceKey{instance.mesh, instance.bounds_padding, instance.transform,
                       instance.handoff, instance.lift};
  }
  // A tail block's load-in stamp (G136): the tick its instances came at, kept while the caller's
  // version of them stands; 0 on the first fill.
  struct BlockStamp {
    u64 version = 0;
    u32 stamp = 0;
  };
  u32 block_stamp(const DynamicBlock& block);
  HashMap<u64, BlockStamp> block_stamps_;
  bool first_fill_ = false;
  // Makes a set's two buffers at the current capacities; the set starts wholly pending.
  bool create_table_set(TableSet& set, std::string* error);
  // Gives a buffer back: to `retired` when a frame may still read it, at once otherwise.
  void retire(gfx::BufferResource& buffer, Vector<gfx::BufferResource>* retired) noexcept;
  // The layout's writes into `instance_table_`, and every slot they touched marked for every set.
  bool write_slots(std::span<const SceneInstance> tail, std::span<const DynamicBlock> blocks,
                   std::span<const SlotWrite> writes, u32& slots, std::string* error);
  // After a change: the per-pair working set and the table sets grown to fit it.
  bool fit_tables(TileChange& change, Vector<gfx::BufferResource>* retired, std::string* error);
  gfx::InstanceDesc null_instance(u32 first_pair) const noexcept;
  ResolvedSettings resolved_;  // what `create` was given, for a working set made again
  bool create_ray_tracing(const ResolvedSettings& resolved, std::string* error);
  bool create_streaming(const ResolvedSettings& resolved, std::string* error);
  bool create_morph(const ResolvedSettings& resolved, std::string* error);
  bool create_terrain(const ResolvedSettings& resolved, std::string* error);
  bool create_flora(std::string* error);
  bool create_sward_shade(std::string* error);  // gpu_scene_place.cpp (G245)
  u64 lay_out_page_sward(u64 attribute_bytes) noexcept;  // page_sward.cpp (G313)
  bool make_flora_poses(std::string* error);
  bool make_deform_tables(bool frames, std::string* error);
  // W192: the live bodies' grids and their slot copies; `live_of[i]` the instance's live body.
  bool make_water_live(Vector<u32>& live_of, std::string* error);
  void stamp_water_live_slots() noexcept;
  // One record of the deform table, written into the static table and, when a frame keeps copies
  // and nothing rewrites them every frame, into every copy (S100).
  void put_deform_record(u32 index, const gfx::DeformDesc& desc) noexcept;
  // `policy`: count the instance table's policies again too (`policy_counts`); a change of the tail
  // keeps them slot by slot instead (`policy_count`, W81).
  void flora_counts(bool policy = true) noexcept;
  // The tail's trees (renderer.md, "Streamed trees sway").
  bool tail_sways(u32 mesh) const noexcept;
  f32 flora_padding_of(u32 mesh);
  void measure_flora_padding();  // gpu_scene_place.cpp, with `measure_host_reads` (T138)
  void measure_host_reads(const SceneData& data, const ResolvedSettings& resolved);
  FloraInstance flora_instance(u32 instance, u32 mesh, u32 first_part, u32 key) const noexcept;
  // flora_census.cpp (R206): fills `motion_` from the poses of `place` and of the place before.
  void measure_motion(FramePlace place, const WorldEye& eye);
  void count_sway_rings();  // flora_census.cpp (R413): the trees by ring, when counted
  bool make_sway_caps(std::string* error);             // sway_lod.cpp (R206), the LOD caps
  void note_sway_base(u32 mesh, f32 base) noexcept;
  f32 sway_cap_of(u32 mesh) const noexcept;
  void write_sway_caps(u32 slot) noexcept;
  void release_tail_tree(u32 slot) noexcept;
  void acquire_tail_tree(u32 slot, const SceneInstance& source);
  // `retired` as `relayout`'s: the old tables go there rather than being destroyed.
  bool grow_flora_tail(std::string* error, Vector<gfx::BufferResource>* retired = nullptr);
  // One terrain level's device side (above).
  struct TerrainLevel {
    TerrainLattice lattice;
    u32 instance = ~0u;
    u64 capacity = 0;  // samples a field buffer holds
    u32 slots = 0;     // field buffers made: 3 for the scene's grid, 4 for a ring
    gfx::BufferResource fields[k_terrain_field_slots];
    gfx::TerrainField windows[k_terrain_field_slots];  // what each holds, its address filled in
    u32 shown_a = ~0u;
    u32 shown_b = ~0u;
    f32 blend = 0.0f;
    f32 padding = 0.0f;
    Vec4 hole{};
    f32 skirt = 0.0f;    // metres a ring's skirt hangs below its border
    u32 flags = 0;       // gfx::TerrainLevelDesc::flags
    i32 spacing_mm = 0;  // gfx::TerrainLevelDesc::spacing_mm: 0 for the scene's grid
    gfx::TerrainLevelDesc drawn{};  // what the last frame's table held for it (`terrain_still`)
    // Copies handed over and not yet wholly recorded, in order: `done` bytes of each went already.
    struct Pending {
      gfx::BufferResource staging;
      gfx::BufferResource field;
      u32 slot = 0;
      u64 bytes = 0;
      u64 done = 0;
      bool urgent = false;
    };
    Vector<Pending> pending;
  };
  Vector<TerrainLevel> terrain_;
  bool terrain_still_ = false;
  gfx::BufferResource terrain_table_;  // k_joint_slots regions of gfx::TerrainLevelDesc, mapped
  // ---- the rings' slots ----
  struct Range {
    u64 offset = 0;
    u64 count = 0;
  };
  struct TerrainSlot {
    Range vertices;
    Range triangles;
    gfx::MeshDesc desc{};  // the template: the scene's addresses and the slot's clusters
    Vec4 quant{};          // the chunk's own 16-bit grid
    u32 clusters = 0;      // the chunk's clusters
    // The chunk's corner, millimetres from the world's origin: where the slot's instance is placed
    // when the slot is turned on (`gfx::set_terrain_corner`).
    i64 corner_x_mm = 0;
    i64 corner_z_mm = 0;
    bool loaded = false;
    bool on = false;
  };
  struct RingSlots {
    u32 level = 0;
    u32 first_mesh = 0;  // mesh of slot 0; slot s is mesh first_mesh + s
    u32 first_instance = 0;
    u32 first_cluster = 0;
    u32 clusters_per_slot = 0;
    u64 vertex_base = 0;
    u64 triangle_base = 0;
    u64 vertex_capacity = 0;
    u64 triangle_capacity = 0;
    Vector<TerrainSlot> slots;
    Vector<u32> free_slots;
    Vector<Range> free_vertices;  // offsets absolute (scene-wide vertex index)
    Vector<Range> free_triangles;
  };
  // The part of mesh `mesh`: the scene's, or a ring slot's (capacity, not its chunk).
  const geometry::ClusterMeshPart& part_of(u32 mesh) const noexcept;
  bool lay_out_rings(const ResolvedSettings& resolved, TerrainLevelSet& rings, std::string* error);
  // Stages a chunk into slot `s` of `ring` (arena ranges already taken) as copies for the next
  // frame, or for `create`'s one-shot upload.
  bool stage_chunk(RingSlots& ring, u32 s, TerrainChunk& chunk, std::string* error);
  // The staging ring (above): `bytes` of it for the next frame to copy from, 16-byte aligned, at
  // `offset`; false when it has no room (or is not made yet), and the caller makes a buffer of its
  // own. `ring_release` is the frame recorded in `region`'s: what the frame that last had it took
  // is free again, and what was staged since the last frame is this frame's.
  bool create_staging_ring(std::string* error);
  bool ring_take(u64 bytes, u64& offset) noexcept;
  bool ring_fits(u64 bytes) const noexcept;
  void ring_release(u32 region) noexcept;
  // A chunk's staged bytes: its streams one after another at 16-byte offsets (`stage_chunk`).
  u64 chunk_staging_bytes(const TerrainChunk& chunk) const noexcept;
  static bool take_range(Vector<Range>& free, u64 count, Range& out) noexcept;
  static void give_range(Vector<Range>& free, Range range) noexcept;
  // ---- meshes that come and go (gpu_scene_meshes.cpp) ----
  struct MeshSlot {
    Range clusters;   // of the arena, absolute cluster indices
    Range materials;  // of the material table, absolute entries
    u64 payload = 0;
    bool loaded = false;
    u32 textures = 0;  // the keys it holds a reference on, in `mesh_texture_keys_` (W385)
  };
  // ---- textures that arrive after the load (gpu_scene_textures.cpp) ----
  // What a material needs of a texture the scene holds, the load's or an admitted one.
  struct TextureInfo {
    u32 slot = ~u32{0};            // gfx::k_no_texture
    bool normal_rg = false;        // stored BC5: the shader rebuilds z
    bool normal_variance = false;  // its variance chain is at `slot + 1`
    bool has_mean = false;         // `mean` is its linear mean texel (R131)
    Vec4 mean{};
    // R71: the least texel of its level nearest 32 x 32 (`texture_least`), what a smooth
    // surface's flag is decided from; `has_least` false where it was not found.
    bool has_least = false;
    Vec4 least{};
  };
  struct TileTexture {
    u64 key = 0;
    u32 refs = 0;
    u32 pair = 0;
    u32 frames = 0;  // while leaving: recorded frames until its image may go
    u64 bytes = 0;
    gfx::ImageResource image, variance;
    gfx::ImageViewHandle view, variance_view;
    TextureInfo info;
  };
  bool lay_out_texture_room(std::string* error);
  void texture_frame() noexcept;  // once a recorded frame: the leaving textures whose time is up
  void destroy_texture_room() noexcept;
  bool find_texture(u64 key, TextureInfo& out) const noexcept;
  void publish_texture_keys();
  // **One function makes a material** (texture.md): the part of a `gfx::ResolveMaterial` every
  // mesh's material is made the same way — factors, the five slots, the built flags, a sampler
  // per textured slot, the UV transform, the alpha mask — for the load's and an admitted mesh's
  // alike. False when a sampler could not be made.
  bool fill_material(const assets::Material& source, bool built, const TextureInfo* tex,
                     gfx::ResolveMaterial& out, std::string* error);
  // The stochastic means of a material that asked for them (R131): null when set, else why not.
  static const char* fill_stochastic(gfx::ResolveMaterial& material, const assets::Material& source,
                                     bool built, const TextureInfo* tex) noexcept;
  bool material_sampler_slot(const geometry::TextureSampler& wanted, bool mipmapped, u32& slot,
                             std::string* error);
  // **The detail maps** (R468; gpu_scene_detail.cpp): a record each after the meshes' rows, and its
  // index on the rows that wear it. A map or a row refused draws without it, and is logged.
  struct DetailImage {
    u64 key = 0;
    u32 slot = ~u32{0};
    u32 side = 0;  // the longer, in texels
    bool normal_rg = false;
    f64 level_square[gfx::k_detail_map_levels + 1] = {};  // a normal map's, at a strength of 1
    Vec4 mean{};                                          // any other's, linear
  };
  void upload_detail_maps(const Vector<u32>& mesh_base, Vector<gfx::ResolveMaterial>& table,
                          Vector<u8>& table_material);
  const char* fill_detail_record(const SceneDetailMap& map, gfx::DetailMapRecord& record);
  const char* upload_detail_image(const std::string& ddc, u64 key, DetailImage& out);
  Vector<DetailImage> detail_images_;
  TextureRoom texture_room_;
  TextureUse texture_use_;
  Vector<TileTexture> tile_textures_;           // the admitted ones held now, unordered
  Vector<TileTexture> leaving_textures_;        // let go, their images alive a few frames more
  HashMap<u64, TextureInfo> load_textures_;     // the load's built textures by key: pinned
  Vector<TextureRecord> load_texture_records_;  // every texture the load uploaded (R172)
  // The bound's state (R172 stage 1), null when it manages nothing; its load-time half.
  struct TextureBoundDelete {  // the state is complete only in gpu_scene_texture_bound.cpp
    void operator()(TextureBoundState* state) const noexcept;
  };
  std::unique_ptr<TextureBoundState, TextureBoundDelete> texture_bound_;
  bool texture_bound_plan(std::string* error);
  u32 texture_bound_first_level(u64 key, const texture::TextureData& t) const noexcept;
  u32 texture_bound_place(u64 key, const texture::TextureData& t, u32 first,
                          const gfx::ImageResource& image, gfx::ImageViewHandle view);
  u32 texture_bound_place_variance(u64 key, const gfx::ImageResource& image,
                                   gfx::ImageViewHandle view);
  // W167: the chunks held images are placed in (null: no state); the load names them too.
  gfx::ImageChunks* texture_bound_chunks() noexcept;
  void destroy_held_image(gfx::ImageChunks* chunks, gfx::ImageResource& image) noexcept;
  u64 texture_bound_ring_bytes() const noexcept;  // W169: the least staging ring its swaps need
  // W167, W170: a held texture is offered to the meshes tiles hand, at its current pair's slot
  // (~0u: not held); an admitted mesh's records that name a held pair are kept with it, since a
  // swap rewrites them; and the bound learns the mesh by its slot, and an instance as it is placed.
  u32 texture_bound_slot(u64 key) const noexcept;
  void texture_bound_admitted(u32 first_material, std::span<const gfx::ResolveMaterial> made);
  void texture_bound_retired(u32 first_material, u32 count) noexcept;
  void texture_bound_learn(u32 mesh, u32 first_material, const PlacementMeshData& data) noexcept;
  void texture_bound_forget(u32 mesh) noexcept;
  void texture_bound_placed() noexcept;  // the instances of the slots a hand-over just wrote
  u8* staged_bytes_of(gfx::BufferHandle buffer) noexcept;  // a pending copy's staging, mapped
  void texture_bound_materials(const Vector<gfx::ResolveMaterial>& table,
                               const Vector<u8>& is_material);
  void destroy_texture_bound() noexcept;
  Vector<u32> free_texture_pairs_;
  gfx::ImageResource texture_placeholder_;
  gfx::ImageViewHandle texture_placeholder_view_;
  Vector<TerrainUpdate::ImageUpload> pending_images_;
  u32 texture_frames_ = 3;  // frames a leaving texture stays: one more than can be in flight
  bool texture_refusal_said_ = false;
  Vector<u64> specular_refusals_said_;  // R234: meshes whose dropped reflectance was said, sorted
  // R378: a tile's undeclared facts (gpu_scene_meshes.cpp): each (mesh, fact) counted once, sorted.
  void take_undeclared_facts() noexcept;  // at create: the record's, under the mesh room
  void note_undeclared(u64 mesh_identity, u32 fact);
  void note_undeclared_facts(const PlacementMeshData& data, u32 bits);  // each of `bits`, for it
  FactGate fact_gate_;  // R402
  u32 admit_held_ = 0;
  void record_undeclared() noexcept;  // at destroy: into the record, best effort
  Vector<u64> undeclared_said_;
  std::string facts_record_;
  u32 undeclared_facts_ = 0, undeclared_count_ = 0;
  mutable std::mutex texture_keys_mutex_;
  Vector<u64> texture_keys_;  // every key the table holds, sorted: `texture_resident`'s
  bool lay_out_mesh_slots(std::string* error);
  // The staging for a copy the next frame records: the terrain's ring, or a buffer of its own.
  bool stage_bytes(u64 bytes, gfx::BufferResource& staging, u64& at, std::string* error);
  // A mesh a tail instance may name and the pair expansion writes: the scene's own, or one of the
  // room's (never a ring slot's, whose pairs are its slot's, nor the null mesh of a hole).
  bool tail_mesh(u32 mesh) const noexcept {
    return mesh < data_->parts.size() ||
           (mesh >= mesh_room_.first_mesh && mesh - mesh_room_.first_mesh < mesh_room_.slots);
  }
  MeshRoom mesh_room_;
  MeshUse mesh_use_;
  Vector<MeshSlot> mesh_slots_;
  u32 mesh_keys_at(const MeshSlot& slot) const noexcept;
  Vector<u64> mesh_texture_keys_;               // five a material entry of the arena (W385)
  Vector<TextureInfo> admit_images_;            // an admission's scratch, kept for the next:
  Vector<gfx::ResolveMaterial> admit_records_;  // its images' textures, its records, and the
  Vector<u8> admit_texels_;                     // decoded level a texture's means are taken from
  Vector<Range> free_mesh_clusters_, free_mesh_materials_;
  friend struct MeshMover;  // R222: it slides the room's meshes (src/mesh_mover.h)
  std::unique_ptr<MeshMover, MeshMoverDelete> mesh_mover_;
  MeshMoveStats mesh_moves_;
  u32 mesh_part_base_ = 0;      // slot 0's place in `slot_parts_`
  u32 mesh_cluster_base_ = 0;   // the arena's first cluster
  u64 mesh_vertex_base_ = 0;    // the arenas' first vertex and triangle: cluster c of the arena
  u64 mesh_triangle_base_ = 0;  // owns `mesh_cluster_vertices_` and `_triangles_` from them
  u32 mesh_cluster_vertices_ = 0;
  u32 mesh_cluster_triangles_ = 0;
  u32 mesh_material_base_arena_ = 0;              // the material arena's first table entry
  Vector<RingSlots> ring_slots_;                  // index level - 1
  f32 sweep_ground_m_ = 0.0f;                     // R436: set by every `create`
  Vector<geometry::ClusterMeshPart> slot_parts_;  // mesh data.parts.size() + k
  u64 scene_vertex_count_ = 0;                    // the scene's own, where the arenas start
  u64 scene_triangle_count_ = 0;
  u64 vertex_capacity_ = 0;  // scene + arenas
  u64 triangle_capacity_ = 0;
  u64 terrain_ring_bytes_ = 0;
  TerrainUvFrame terrain_uv_;
  u64 terrain_upload_budget_ = 0;  // bytes of fields a frame copies; 0 all
  u64 terrain_chunk_uploads_ = 0;
  u64 terrain_chunk_upload_bytes_ = 0;
  Vector<TerrainUpdate::GeometryCopy> pending_geometry_;
  Vector<gfx::BufferResource> pending_staging_;
  u64 pending_geometry_bytes_ = 0;
  gfx::BufferResource staging_ring_;       // the terrain's staging ring (`terrain_chunk_fits`)
  u64 ring_head_ = 0;                      // bytes ever taken from it, a running count
  u64 ring_tail_ = 0;                      // bytes ever released
  u64 ring_slot_end_[k_joint_slots] = {};  // where each frame slot's share ends, as a running count
  u64 ring_peak_ = 0;                      // the most it held at once
  u64 ring_overflows_ = 0;                 // stagings that did not fit and made a buffer
  u64 ring_overflow_bytes_ = 0;
  // The fields' staging buffers (`terrain_staging`): free ones, the ones each frame slot's last
  // frame copied the last piece of (free once that slot comes round), and the ones handed back
  // uncopied since the last frame.
  Vector<gfx::BufferResource> field_pool_;
  Vector<gfx::BufferResource> field_returning_[k_joint_slots];
  Vector<gfx::BufferResource> field_retired_;
  u32 field_staging_made_ = 0;
  Vector<u32> pending_mesh_writes_;  // mesh indices whose MeshDesc the next frame writes
  // Instance indices whose InstanceDesc the next frame writes, in a scene read whole: a ring slot
  // turned on at its chunk's corner (renderer.md, "The ground's tiles are placed at their
  // corners"), and an instance moved (`place_instances`).
  Vector<u32> pending_instance_writes_;
  Vector<gfx::BufferResource> record_staging_;  // one per frame slot (`prepare_records`)
  u64 record_uploads_ = 0;
  u64 record_upload_bytes_ = 0;
  mutable TransferCounter transfer_;  // R227: the frame's thread's alone
  Vector<gfx::MeshDesc> mesh_descs_;  // what `meshes` holds, for a slot's record to be rewritten
  TerrainLevelSet* rings_ = nullptr;  // during `create` only
  // The sand's detail: the terrain's ground, for its wind, and the time its surface stands at.
  std::unique_ptr<TerrainSampler> ground_;
  // The trees' (renderer.md, "The flora stage"): per scene mesh its motion as the stage reads it
  // (empty for a rigid mesh) and its rest bounds in mesh space; per swaying instance where its run
  // of the table starts, its seed, its mesh frame's inverse and its last frame index; per part the
  // push's state; the ground asked for the wind when the scene's sand detail made none; and the
  // poser, which runs the instances on a pool of its own when there are enough parts to pay for it
  // (flora_poser.h).
  Vector<FloraMesh> flora_meshes_;
  Vector<Vec4> flora_bounds_;  // per mesh: mesh-space centre and radius of its rest vertices
  Vector<FloraInstance> flora_instances_;
  Vector<FloraPartState> flora_state_;
  FloraPoser flora_poser_;
  u32 flora_parts_ = 0;
  gfx::BufferResource flora_motion_;  // geometry::ClusterFileMotionVertex per scene-wide vertex
  gfx::BufferResource sward_shade_;   // geometry::ClusterFileSwardVertex per scene-wide vertex
  u64 page_sward_at_ = 0;             // or a streamed scene's: their first byte in `attributes`
  gfx::BufferResource flora_poses_;   // k_joint_slots regions of gfx::FloraPartPose[flora_parts_]
  std::unique_ptr<TerrainSampler> flora_ground_;
  FloraStats flora_stats_;
  Vector<Vec2> motion_;  // `flora_motion()`: the census's, and only while it measures (R206)
  Vector<u64> motion_last_;  // per slot, the tick and first part it was last measured at
  gfx::BufferResource sway_caps_;  // the LOD caps (R206): k_joint_slots regions of a float a mesh
  Vector<f32> sway_base_max_;      // per mesh: the largest caller's padding of a swaying instance
  u32 sway_cap_count_ = 0;
  u64 sway_cap_version_ = 1;
  u64 sway_cap_written_[k_joint_slots] = {};  // each region's version of the table
  bool sway_lod_on_ = false;  // this frame's: the ladder stands above its calm rung or walks
  bool flora_moving_ = false;                // any part of any tree off its rest pose this frame
  const char* flora_wind_source_ = nullptr;  // the last frame's: "frame", "ground", "tunables"
  FloraWindLag flora_wind_lag_{};  // the live mean as the trees take it (W154; scene_wind.h)
  std::unique_ptr<WindPlaces> wind_places_;  // the wind at a place (W215): null with no field
  void wind_places_frame(f64 sky_time_s, f64 world_time_s, const gfx::WindLive& live);
  void wind_places_pose(FloraPoseFrame& frame, f64 sky_time_s, const gfx::WindLive& live);
  Vector<FloraWaterAt> flora_water_;        // each swaying instance's water, asked once (W182)
  Vector<FloraDrawnTrain> flora_trains_;    // the bodies' drawn trains, kept at the load (W182)
  const void* flora_water_user_ = nullptr;  // the host the answers came from
  void flora_water_pose(FloraPoseFrame& pose, const FrameFlora& frame);  // flora_water.cpp
  f32 wind_places_ceiling() const noexcept;
  // The padding ladder (W154-2): its rungs, what the scene's meshes can take, and the walk a step
  // makes over the swaying records (the trees in `flora_instances_`, the grass in `field_slots_`).
  FloraLadder flora_ladder_{};
  f32 flora_ladder_top_ = k_flora_calm_load;
  f32 flora_streamline_max_ = 1.0f;
  f32 flora_hold_max_ = 0.0f;
  bool flora_has_field_ = false;
  f32 flora_field_hold_ = k_flora_max_wind;
  bool ladder_walking_ = false;
  u32 ladder_tree_at_ = 0;
  u32 ladder_field_at_ = 0;
  struct FieldSlot {
    u32 slot = 0;
    u32 mesh = 0;
    f32 base = 0.0f;
    f32 lift = 0.0f;  // G301: the stand-up's reach, added after the sway (`field_slot_padding`)
  };
  Vector<FieldSlot> field_slots_;
  Vector<u32> field_at_;  // per slot, its place in `field_slots_` (~0: none)
  f32 sway_padding_of(u32 mesh, f32 base);
  bool repad_tree(u32 at);
  bool repad_field(u32 at);
  void add_field_slot(u32 slot, u32 mesh, f32 base, f32 lift);
  void drop_field_slot(u32 slot) noexcept;
  // The far forest leans (W154-2; flora_motion.h, `still_lean_record`): every tail slot that holds
  // a still form, with its record at rest; the lean each still mesh takes at the walk's wind; and a
  // walk that writes them when that wind has moved by more than a step.
  struct StillSlot {
    u32 slot = 0;
    u32 mesh = 0;
    gfx::InstanceDesc rest{};
  };
  Vector<StillSlot> still_slots_;
  Vector<u32> still_at_;         // per slot, its place in `still_slots_` (~0: none)
  Vector<f32> still_mesh_lean_;  // per mesh, metres a metre of height at the walk's wind
  f32 still_walk_strength_ = 0.0f;
  Vec2 still_walk_to_{1.0f, 0.0f};
  bool still_walking_ = false;
  u32 still_walk_at_ = 0;
  // And the far forest's tiles (W158): each one's instance, tile and record as last placed, the
  // lean each source mesh takes at the walk's wind, and the walk's place among them.
  struct FarLean {
    u32 instance = 0;
    u32 tile = 0;
    gfx::InstanceDesc rest{};
  };
  Vector<FarLean> far_lean_;   // by instance, as the tiles are
  Vector<f32> far_mesh_lean_;  // per source mesh
  u32 still_walk_far_ = 0;
  f32 still_gate_ = -1.0f;  // the least strength any mesh leans past; below 0: not yet known
  bool relean_far(u32 at);
  void place_far_lean(std::span<const u32> indices);
  void add_still_slot(u32 slot);
  void drop_still_slot(u32 slot) noexcept;
  bool relean(u32 at);
  void still_lean_frame(const FrameFlora& frame, f64 sky_time_s, const gfx::WindLive& live);
  Vector<f32> flora_padding_;     // per mesh, the sway's bound, measured at the upload
  CrownPriorTable crown_priors_;  // T138: measured at `create`, before any release
  bool crown_priors_built_ = false;
  Vector<u32> sky_facing_;  // T138: `sky_facing_meshes` at `create`
  u32 sky_facing_count_ = 0;
  Vector<f32> caster_rungs_;  // G274: `caster_rung_meshes` at `create`
  u32 caster_rung_count_ = 0;
  Vector<gfx::CanopyArea> canopy_areas_;  // G304: `canopy_area_meshes` at `create`
  u32 canopy_area_count_ = 0;
  // **The tail's trees** (renderer.md, "Streamed trees sway"). A record is a deform entry and a run
  // of the pose table, made for one mesh and reused by the next tree of that mesh to arrive: its
  // entry never changes once written, so a frame in flight that still draws the tree that left
  // reads what it always read. `at` is its place in `flora_instances_` (~0u: free).
  // A free record is in two lists: its mesh's (taken first, nothing rewritten) and its run-size
  // class's by age (taken by another mesh once no frame in flight can read it, `released` frames
  // ago, its entry rewritten).
  struct TailTree {
    u32 mesh = 0;
    u32 deform = 0;
    u32 first_part = 0;
    u32 cls = 0;  // its run of the pose table is 2^cls parts
    u32 at = ~0u;
    u32 mesh_prev = ~0u;
    u32 mesh_next = ~0u;
    u32 old_prev = ~0u;
    u32 old_next = ~0u;
    u64 released = 0;  // `flora_frames_` when it was given back
  };
  void unlink_tail_tree(u32 t) noexcept;
  // **The tail's budget, block by block** (renderer.md, "A commit past the tail's budget withholds
  // its farthest tiles"; R137): the records a commit's admitted blocks would make, counted once —
  // what the trees given back in the same commit hand over is taken first — and the room they
  // would grow the tables to. `admit_tail_blocks` admits the changed blocks nearest first and
  // withholds the rest, filling `admitted_` and compacting `requests_` to them; false refuses the
  // whole commit (the nearest block alone passes the budget).
  struct TailCandidate {
    u32 block = 0;
    u32 ring = 0;
    bool eye = false;  // the eye stands inside the block's instances' footprint
    f64 distance = 0.0;
    u32 trees = 0;  // instances that take a record (swaying, not a field)
  };
  bool admit_tail_blocks(std::span<const SceneInstance> tail, std::span<const DynamicBlock> blocks,
                         TileChange& change, std::string* error);
  // The new records `tail_demand_` would make past every free record it can take, and the room in
  // bytes the tables would grow to with them.
  u64 tail_new_records(u64* new_parts) const noexcept;
  u64 tail_room_bytes(u64 new_records, u64 new_parts) const noexcept;
  Vector<u32> tail_demand_;   // per mesh: trees the admitted blocks place
  Vector<u32> tail_free_;     // per mesh: its free records, the commit's given back included
  Vector<u32> tail_old_;      // per mesh: of those, free long enough for another mesh to take
  Vector<u32> tail_touched_;  // meshes with a demand or a free record, each once
  Vector<u8> tail_touched_flag_;
  Vector<u8> tail_kept_;  // per live block of the layout: a request keeps it as it is
  Vector<TailCandidate> tail_candidates_;
  Vector<u32> tail_block_meshes_;  // the record-taking meshes of every candidate, in order
  Vector<u32> tail_block_first_;   // where each candidate's run of `tail_block_meshes_` starts
  Vector<u32> tail_order_;         // the candidates' indices in admission order
  Vector<u8> tail_admit_;          // per block handed over: admitted (1) or withheld (0)
  u64 tail_bound_records_ = 0;     // the records the last admitted commit leaves, by the bound
  Vector<DynamicBlock> admitted_;  // the blocks a commit admitted, when it withheld any
  bool withheld_any_ = false;
  u32 commit_still_rings_ = 0;  // R413: the still-rings mask, read once a commit for both halves
  WorldPos tail_eye_{};
  bool tail_eye_known_ = false;
  Vector<TailTree> tail_trees_;
  Vector<u32> tail_tree_free_;     // per mesh: the first free record, ~0u for none
  u32 tail_old_head_[33] = {};     // per class: the free record given back longest ago
  u32 tail_old_tail_[33] = {};     // and the latest
  u64 flora_frames_ = 0;           // frames `flora_frame` was called for
  Vector<u32> tail_tree_of_slot_;  // per instance slot: its record, ~0u for none
  bool flora_tail_ = false;
  bool flora_recut_ = false;  // the poser's chunks no longer match the trees
  bool flora_grow_ = false;   // a record past the tables' room: `relayout` grows them
  u32 load_deforms_ = 0;      // deform entries the load made; the tail's follow
  u32 load_flora_ = 0;        // swaying instances the load made; the tail's follow
  u32 load_flora_parts_ = 0;
  u32 deform_capacity_ = 0;      // the deform table's entries, and its per-frame regions' stride
  u32 flora_part_capacity_ = 0;  // the pose table's parts a region
  // **The field kind** (renderer.md, "The field kind"): per scene mesh its shared deform record
  // (~0u: not a field mesh), the scene's static part table of every field mesh's blades
  // (`gfx::FloraFieldPart`), and whether any mesh is one. Per scene mesh the InstanceDesc flag bits
  // of its species' caster policy, ORed into every instance of it, the load's and the tail's.
  Vector<u32> field_deform_;
  FloraFieldRest field_rest_;        // the far field at rest's scene part (R152)
  gfx::FloraFieldFrame field_last_;  // the last frame's field block, for the census
  TrailState trail_;                 // the walker's trail (W222; trail_field.h)
  gfx::BufferResource flora_field_parts_;
  gfx::BufferResource paint_pool_;  // G308: the load's paint blocks (`paint_pool_words`), or none
  bool flora_field_ = false;
  bool flora_tail_parts_ = false;  // the tail may name a mesh posed by parts: it reserves room
  Vector<u32> mesh_policy_;
  void policy_counts() noexcept;
  // One instance's share of `policy_counts`, added or taken away: what a change of the tail adjusts
  // slot by slot rather than counting the whole table again (W81). `policy_counts_match` is the
  // recount, for a debug build's check after every change.
  void policy_count(const gfx::InstanceDesc& placed, bool add) noexcept;
  bool policy_counts_match() const noexcept;
  // The tail's room past which a commit withholds its farthest tiles, bytes
  // (`renderer.flora.tail_budget_mib`, or the device's share: `resolve_flora_tail_budget`).
  u64 tail_budget_bytes_ = 0;
  // A region of the pose table: the field block, then the poses.
  u64 flora_region_bytes() const noexcept {
    return gfx::k_flora_field_frame_bytes + u64{flora_part_capacity_} * sizeof(gfx::FloraPartPose);
  }
  f64 ground_time_s_ = 0.0;
  f64 ground_previous_s_ = 0.0;

  const gfx::Device* device_ = nullptr;
  const SceneData* data_ = nullptr;
  gfx::BindlessSet bindless_;
  gfx::ImageResource procedural_texture_;
  gfx::ImageViewHandle procedural_view_;
  gfx::SamplerHandle sampler_;  // the heightfield's procedural texture: linear, clamped
  // One per distinct sampler a material slot asked for: its key (the packed glTF sampler word,
  // and bit 31 for a mipmapped one), the sampler, and its bindless slot.
  struct MaterialSampler {
    u32 key = 0;
    gfx::SamplerHandle sampler;
    u32 slot = 0;
  };
  Vector<MaterialSampler> material_samplers_;
  u32 transform_conflicts_ = 0;
  // One per distinct texture of the scene, built or decoded from the meshes' images: the scene owns
  // them, every mesh that samples one shares it, and a streamed tail of instances never touches
  // them (renderer.md, "One upload per distinct image").
  Vector<gfx::ImageResource> textures_;
  Vector<gfx::ImageViewHandle> texture_views_;
  u64 texture_bytes_ = 0;
  u32 textures_built_ = 0;
  u32 textures_decoded_ = 0;
  u32 texture_references_ = 0;
  u32 textures_shared_ = 0;
  u64 texture_bytes_saved_ = 0;
  u32 normal_variance_textures_ = 0;
  u64 normal_variance_bytes_ = 0;
  bool share_textures_ = true;
  Vector<gfx::InstanceDesc> instance_table_;  // the scene's, with material_base and deform filled
  Vector<gfx::DeformDesc> deform_descs_;      // the static table, kept for each frame's copy
  Vector<u32> deform_instance_;               // the instance of each deform entry
  u32 max_joints_ = 0;
  u32 skinned_instances_ = 0;
  bool skinned_ = false;
  u32 cluster_count_ = 0;
  u32 leaf_count_ = 0;
  u32 instance_count_ = 0;
  u32 pair_count_ = 0;
  u32 pair_stride_ = 0;
  u32 run_capacity_ = 0;   // entries a run of the visible list holds (`fit_runs`)
  bool runs_fit_ = false;  // the frames have sized the runs; until then they follow the stride
  u32 first_runs_ = 0;     // ... up to this many entries a run, when not 0 (`set_first_runs`)
  bool dynamic_ = false;
  u32 static_instances_ = 0;
  u32 static_pairs_ = 0;
  u64 accounted_slot_pairs_ = 0;          // the rings' slots, as the accounting counted them
  Vector<u32> mesh_material_base_;        // each mesh's first material, for an instance added later
  u32 instance_capacity_ = 0;             // a dynamic scene's instance buffers, in slots
  u32 null_mesh_ = 0;                     // the mesh a hole's null instance names: no clusters
  TileLayout layout_;                     // where the tail's blocks are
  Vector<InstanceKey> tail_keys_;         // per instance slot: what a live tail slot was made from
  TableRoom<gfx::InstanceDesc> table_room_;  // their next growths' blocks, made ahead (W155)
  TableRoom<InstanceKey> keys_room_;
  Vector<TileLayout::Request> requests_;  // a change's scratch
  Vector<SlotWrite> writes_;              // and the layout's answer
  Vector<u32> write_order_;               // its writes by slot, for the lists' sweeps (R210)
  u32 declared_tiles_ = 0;                // the caller's most blocks a hand-over (F37), 0 none
  bool over_declared_said_ = false;       // its one warning
  HashMap<u64, BlockStamp> stamps_kept_;  // the ages' pruning's other half, reserved beside them
  Vector<TableSet> sets_;                 // the table sets; `instances`/`pair_table` alias one
  u32 current_set_ = 0;                   // the set the last frame read
  bool tables_changed_ = false;           // a change since the last frame flipped
  bool layout_changed_ = false;          // of them, one that was not a record changed in place
  // The slots those changes wrote, and whether one followed nothing (`TableUpdate::fresh`, R194).
  Vector<TableUpdate::SlotRun> fresh_slots_;
  bool fresh_whole_ = false;
  void note_fresh(u32 begin, u32 end);
  Vector<gfx::BufferResource> table_staging_;  // per frame slot: host visible, kept
  // **A set made again is carried over on the GPU** (T167; renderer.md, "Instances that come and
  // go"): what the frame that flips to a new set copies it from — the set the last frame read, or
  // after a growth that set's old buffers, kept here (`owned`) until that frame retires them — with
  // the runs and numberings it had not taken yet, which the new set then takes as its own.
  struct TableCarry {
    gfx::BufferResource instances;
    gfx::BufferResource pairs;
    Vector<InstanceRange> pending;
    Vector<PairShift> shift;
    bool valid = false;
  };
  TableCarry grown_from_;
  // A swapped relayout made the top-level records again (T167): the old ones, kept until the next
  // set written carries them over on the GPU as it carries a table, else written whole.
  bool rt_records_all_ = false;
  gfx::BufferResource rt_records_from_;
  u32 compact_pct_ = k_default_compact_pct;  // `renderer.tiles.compact_pct`, read at create
  u32 pair_limit_ = k_max_pairs;             // what the tail's layout may reach (`pair_limit`)
  bool relayout_pending_ = false;            // a growth the pool or the chain has not followed
  bool rt_relayout_failed_ = false;  // a swapped chain lay-out failed part way: redo it whole
  u32 fail_rt_steps_ = 0;            // `fail_next`: the test's faults still to come
  u32 fail_flora_ = 0;
  u32 fail_runs_ = 0;
  static bool take_fault(u32& left) noexcept { return left != 0 && (--left, true); }
  // A dynamic scene's terrain levels' slots' pairs, `{instance, cluster}` from `ring_pair_begin_`
  // to the prefix's end: device-local, written once, copied into a set written whole.
  gfx::BufferResource ring_pairs_;
  u32 ring_pair_begin_ = 0;
  u32 rt_instance_slots_ = 0;  // what the chain's per-instance tables hold: the instance capacity
  // Marks one instance slot written: through the table sets for a dynamic scene, the next frame's
  // own copy for one read whole.
  void mark_instance_written(u32 instance);
  // The chain's per-instance and per-pair half: the bucketing scratch, the per-instance counts and
  // bottom-level records, the top-level records and structure, the limits and the budget, and the
  // per-frame sets (`resize_ray_tracing`). Made at create and again by `relayout`.
  bool lay_out_ray_tracing(std::string* error, RelayoutRetired* retired = nullptr);
  void destroy_ray_tracing_layout() noexcept;
  // The chain's layout no longer matches the instance capacity or the stride (T152): a growth of
  // the tail's trees alone leaves it as it is. And whether the device holds its new half beside the
  // old.
  bool rt_layout_outgrown() const noexcept;
  bool rt_relayout_fits() const noexcept;
  u64 compactions_ = 0;
  u32 material_count_ = 0;
  bool has_terrain_materials_ = false;     // a native ground root actually exists in the table
  bool has_stochastic_materials_ = false;  // a row carries gfx::k_material_stochastic (R131)
  bool has_foliage_materials_ = false;     // R177: see has_foliage_materials()
  bool has_specular_materials_ = false;    // R234: see has_specular_materials()
  bool has_projected_materials_ = false;   // R236: see has_projected_materials()
  bool has_snow_cover_ = false;            // W410: see has_snow_cover()
  bool has_reflective_materials_ = false;  // R71: see has_reflective_materials()
  bool has_transmitting_materials_ = false;  // R235: see has_transmitting_materials()
  bool gives_transmitted_share_ = false;     // R270: see gives_transmitted_share()
  bool has_coated_materials_ = false;        // R469: see has_coated_materials()
  bool has_detail_maps_ = false;             // R468: see has_detail_maps()
  u64 terrain_mask_bytes_ = 0;
  u32 terrain_mask_tiles_ = 0;
  bool has_water_ = false;                 // a material of the table carries gfx::k_material_water
  u32 water_open_instance_ = 0xffffffffu;  // gfx::k_no_water_open
  u32 water_open_material_ = 0;
  gfx::BufferResource water_shores_;
  u32 water_shore_count_ = 0;
  gfx::WetReach water_reach_{};  // R330: the header after the records
  // The lifted water bodies (S100): their `gfx::WaterSurface`s, each one's arrival field, which
  // instance has which (~0u: none), and their deform records.
  gfx::BufferResource water_surfaces_;
  Vector<gfx::BufferResource> water_fields_;
  Vector<u32> water_surface_of_;
  Vector<u32> water_deforms_;
  // W192: the live bodies' records and instances, their grids as loaded, the zero buffer their
  // grids read until a source is set, and the grids' place copies (k_joint_slots x count, mapped).
  Vector<u32> water_live_deforms_;
  Vector<u32> water_live_instances_;
  Vector<gfx::WaterLiveGrid> water_live_load_;
  gfx::BufferResource water_live_zero_;
  gfx::BufferResource water_live_grids_;
  Vector<WorldPos> water_live_corners_;
  bool water_live_relief_ = false;
  mutable const gfx::RenderGraph* water_live_graph_ = nullptr;
  mutable gfx::RgBuffer water_live_reads_[2];
  mutable u32 water_live_read_count_ = 0;
  Vector<SurfRecord> water_surf_;  // S113: the surf's records by mesh (`surf_table`)
  Vector<u32> water_surf_first_;   // by mesh: where its records start
  Vector<u32> water_surf_count_;   // and how many (0: not a body, or none)
  i64 water_surf_ns_ = 0;
  // W136 (scene_wind.h): where each body's wave table sits in the material table (by mesh), the
  // bodies the scene's wind or the hand wind redraws, and this frame's copies.
  struct WaterWaveEntry {
    u32 mesh = 0;
    u32 entry = 0;
  };
  Vector<WaterWaveEntry> water_wave_entries_;
  Vector<WaterWindBody> water_wind_;
  bool water_wind_ready_ = false;
  Vector<WaterWindUpload> water_wind_uploads_;
  WindStats wind_stats_{};
  Vector<gfx::WaterSurface> water_surface_load_;  // the surfaces as the load uploaded them
  // The water reflection's candidate planes (R129; `water_reflect_level`): a level body each, its
  // instance, its square's centre (body-local x, z) and half diagonal, and whether it is the open
  // one.
  struct WaterReflectBody {
    u32 instance = 0;
    Vec2 center{};
    f32 radius = 0.0f;
    bool open = false;
  };
  Vector<WaterReflectBody> water_reflect_bodies_;
  void collect_water_reflect_bodies();
  // What is under the water (S86; `water_refract_body`): per level body, parallel to
  // `water_reflect_bodies_`, its deepest bed below the level (0 without a depth map, which leaves
  // the floor to the reach) and the water's reach, metres; empty at the low tier.
  struct WaterRefractBody {
    f32 deepest = 0.0f;
    f32 path_m = 0.0f;
  };
  Vector<WaterRefractBody> water_refract_bodies_;
  void collect_water_refract_bodies();
  bool has_masked_ = false;  // a material of the table carries gfx::k_material_alpha_mask
  // {cluster, material} of every alpha-tested cluster, kept from the material upload until the
  // proxy's bake (R109) reads it, then released; empty when the proxy is off.
  Vector<u32> coverage_list_;
  // The opacity micromaps' list ({cluster, material} per alpha-tested cluster) and each one's
  // triangle count, kept from `upload_materials` until `bake_micromaps` (R120).
  Vector<u32> micromap_list_;
  Vector<u32> micromap_triangles_;
  gfx::OpacityMicromapSet micromaps_;
  MicromapKeyState micromap_key_;  // R207: what keys the stored bake, and what the load did
  u32 shadow_coverage_clusters_ = 0;
  bool has_coverage_ = false;  // a mesh carries coverage errors
  u32 triangles_per_cluster_ = 0;
  u32 view_count_ = 1;
  u32 cascade_count_ = 0;  // shadow cascades whose runs follow the views'
  u64 visible_run_bytes_ = 0;
  u32 vertex_index_capacity_ = 0;
  Vector<u32> deform_mesh_clusters_;  // the cache dispatch's group count per deform entry
  u32 morph_channel_count_ = 0;
  u64 static_cache_bytes_ = 0;
  u32 static_cached_instances_ = 0;
  u32 static_uncached_instances_ = 0;
  StaticShapes shapes_;     // a deform entry of the load's static weights
  PoseReach pose_reach_;    // and what the pose half is priced at, a scene channel (R25)
  ShapeCache shape_cache_;  // and who holds a cache, `shape_cache_policy=near`'s (R25)
  bool start_shape_cache();
  void key_shape(u32 d) noexcept;
  void read_shape_cache() noexcept;
  Vector<f32> morph_base_padding_;
  void start_static_shapes(std::span<const f32> weights);
  f32 morph_padding(u32 d) const noexcept;
  void price_morph_padding(u32 d);
  u32 deform_pool_vertices_ = 0;
  u64 deform_pool_bytes_ = 0;
  u64 deform_whole_mesh_bytes_ = 0;
  u32 deform_pool_budget_ = 0;  // the pool's budget before the whole meshes clamp it (R405)
  u64 template_bytes_ = 0;
  u64 rt_bytes_ = 0;
  u64 rt_scene_bytes_ = 0;  // the chain's scene-sized part, which a resize leaves alone
  u64 rt_bytes_per_cluster_ = 0;
  u64 rt_bytes_per_cluster_plain_ = 0;
  u32 rt_capacity_ = 0;
  RtResizeCost rt_resize_cost_;
  u64 rt_made_bytes_ = 0;  // `rt_held` (R550)
  u64 rt_let_go_bytes_ = 0, rt_freed_bytes_ = 0;
  u64 rt_frame_set_bytes() const noexcept;  // every buffer a step replaces, as they stand
  u32 rt_chunk_count_ = 0;    // the chunks the frame's set stands in (R152)
  u32 rt_chunk_clusters_ = 0;  // a whole chunk's clusters; the last chunk holds what is left
  u64 rt_generation_ = 0;      // moves whenever the per-frame half is made, taken or laid out again
  u32 rt_capacity_limit_ = 0;
  u32 rt_budget_mib_ = 0;
  RtBudgetSource rt_budget_source_ = RtBudgetSource::Device;
  u32 rt_union_clusters_ = 0;
  u32 rt_max_per_instance_ = 0;      // the most references one instance's structure can hold
  gfx::ClusterSetLimits rt_limits_;  // what every per-frame set is created with, but the count
  u32 tlas_slot_ = gfx::BindlessSet::k_invalid_slot;
  bool ray_tracing_ = false;
  // Static structures for rigid forms (`static_forms()`): per mesh its index among the static
  // forms or ~0; per static form its first record and its frontier's cluster count; whether each
  // frontier cluster is alpha-tested (built non-opaque); the structures, built once.
  bool static_forms_ = false;
  bool static_build_ = false;  // the structures are built once (else the cut alone is fixed)
  Vector<u32> static_of_mesh_;
  Vector<u32> static_first_;
  Vector<u32> static_counts_;
  Vector<u32> static_cluster_ids_;  // the frontier clusters, global index, in record order
  Vector<u8> static_masked_;        // per global cluster of a static form: alpha-tested
  u32 static_count_ = 0;
  u32 static_clusters_ = 0;
  u64 static_bytes_ = 0;
  u64 static_reserved_bytes_ = 0;
  u32 static_instances_live_ = 0;
  u64 static_pairs_live_ = 0;
  u64 untraced_pairs_live_ = 0;
  bool rt_untraced_drawn_ = false;  // the ray path builds untraced instances' drawn entries (R110)
  // The casters' own records (R140; `ResolvedSettings::caster_instances`): the per-slot halves of
  // the chain's top level and bottom-level record lists are two, the casters' after the drawn.
  bool rt_caster_records_ = false;
  gfx::ClusterSet static_clas_;
  gfx::ClusterBlasSet static_blas_;
  ReflectFar reflect_far_;           // R260 (reflect_far.cpp)
  Vector<u8> reflect_far_masked_;  // per cluster: alpha-tested, for the far field's build
  // The resident cluster structure cache (`rt_cache()`): per mesh its first cluster's key / 3 or
  // ~0, the slots, and the reference capacity's policy inputs.
  Vector<u32> rt_cache_base_;
  u32 rt_cache_slots_ = 0;
  u32 rt_cache_meshes_ = 0;
  u32 rt_cache_clusters_ = 0;
  u64 rt_cache_bytes_ = 0;
  u64 rt_cache_stride_ = 0;
  u64 rt_cache_scratch_bytes_ = 0;
  u32 rt_cache_small_slots_ = 0;   // R268: the small class's, slot 0 included; 0 for none
  u64 rt_cache_small_stride_ = 0;  // and each one's bytes
  u64 rt_cache_small_offset_ = 0;  // where its slot 0 is, in bytes past the first block's
  u32 rt_cache_small_most_ = 0;    // the most triangles a cluster of it holds
  u64 rt_cache_small_clusters_ = 0, rt_cache_large_clusters_ = 0;  // the load's, by class
  // R268 (gpu_scene_rt_cache.cpp): the served clusters by `rt_cache_class_bin`, said at load, and
  // the small class planned under the ceiling: `first_slots` becomes the first block's.
  bool plan_rt_cache_classes(const gfx::ClusterSetLimits& limits, u64 large_bytes,
                             u64 ceiling_bytes, u64 slot_ceiling, u64& first_slots,
                             std::string* error);
  u32 rt_cache_ceiling_mib_ = 0;  // rt_cache_ceiling_mib()
  RtBudgetSource rt_cache_ceiling_source_ = RtBudgetSource::Device;
  u32 rt_cache_frame_ = 0;
  u32 rt_cache_instances_ = 0;  // rt_cache_instances()
  u64 rt_cache_pairs_ =
      0;  // their pairs, what `rt_reference_estimate` counts (W81: kept, not summed)
  u32 rt_reference_capacity_ = 0;
  u32 rt_reference_limit_ = 0;
  u64 rt_bytes_per_reference_ = 0;
  bool create_rt_cache(std::string* error);
  // Every copy of the cache's table, or with `copy` below `k_rt_cache_table_copies` that one.
  void write_rt_cache_tables(u32 copy = ~0u) noexcept;
  void destroy_rt_cache() noexcept;
  void count_rt_cache_instances() noexcept;
  // Which meshes are static and which of their clusters are the frontier, before the geometry is
  // uploaded: the cut the cull selects for them is patched to the frontier (`patch_static_lods`).
  void destroy_rt_chunks() noexcept;
  void plan_static_forms();
  bool build_static_forms(std::string* error);
  bool build_reflect_far(std::string* error);
  void destroy_reflect_far() noexcept;
  void uncount_static(u32 slot) noexcept;
  // Each slot's rank (0 the prefix, ring + 1 a tail block's).
  Vector<u32> slot_rank_;
  bool deform_ = false;
  bool streamed_ = false;
  u32 page_count_ = 0;
  u32 page_slots_ = 0;
  u32 slot_vertices_ = 0;   // the largest page's vertex count: every slot is sized for it
  u32 slot_triangles_ = 0;  // and its triangle count
  u32 max_requests_ = 0;
  u32 upload_budget_bytes_ = 0;
  u64 page_budget_bytes_ = 0;
  u64 stream_bytes_ = 0;
  u64 geometry_bytes_ = 0;
};

}  // namespace engine::renderer

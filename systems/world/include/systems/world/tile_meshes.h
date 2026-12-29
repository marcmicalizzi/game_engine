#pragma once

// A tile's meshes: residency by reference (docs/subsystems/world.md, "A tile's meshes: residency by
// reference"; scene_gen.md, "A tile's meshes"; roadmap R142). A placement generator's tile hands,
// with its placements, the meshes only it names — each a recipe, or a file — and this is the table
// of them a streamed world keeps: one entry per distinct mesh (`renderer::
// placement_mesh_identity`), **built when the first tile that names it activates** (through the
// mesh generator registry and the derived-data cache, on the job system when the host offers one),
// **resident while any tile held names it**, and **let go after the last** — at once when its room
// is wanted, and otherwise after `linger` commits, which is what keeps a walker pacing a ring's
// border from building and uploading the same mesh at every turn (the ring's own hysteresis,
// `WorldDesc::hysteresis`, keeps the *tile* from flipping; this keeps the mesh warm for the turns
// that are wider than that).
//
// **An entry is a mesh slot.** The scene keeps room for a fixed number of such meshes after its
// own (`renderer::GpuScene::MeshRoom`), and an entry takes one of those slots when it is first
// named and keeps it until it goes, so a tile's instance names its scene mesh —
// `first_mesh + slot` — from the moment it is built, before the mesh is, and nothing is renumbered
// when the mesh arrives. Which slot a mesh gets depends on the order tiles came in; nothing drawn
// does, because a visibility id names a pair and a triangle, never a mesh slot, and the mesh's
// bytes are a function of its recipe (renderer.md, "Meshes that come and go", the order rule).
//
// **No device here.** The table hands a built mesh to a sink — the renderer's scene, or nothing
// for a host with none — and asks it whether one fits; the collision builds its tiles' meshes
// through the same `renderer::load_placement_mesh` and keeps its own proxies.

#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/containers/flat_map.h>
#include <core/containers/vector.h>
#include <core/jobs/job_system.h>
#include <domain/scene_gen/scene_gen.h>
#include <systems/renderer/mesh_moves.h>
#include <systems/renderer/scene.h>

#include <atomic>
#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace engine::world {

// Where an admitted mesh goes, and who says whether it fits: the renderer's scene
// (`SceneRenderer::admit_mesh`, `retire_mesh`, `GpuScene::mesh_fits`). All null for a host with no
// renderer, which then counts the room itself (`TileMeshConfig::clusters`).
struct TileMeshSink {
  void* context = nullptr;
  // A mesh of `clusters` and `materials` fits beside `reserved_*`, what other meshes hold while
  // they are built again (R218): the mesh is asked of the room alone — its own run, its own limit —
  // and the reservations only of the room's free total, never of a limit one mesh has.
  bool (*fits)(void* context, u32 clusters, u32 materials, u64 reserved_clusters,
               u64 reserved_materials) = nullptr;
  bool (*admit)(void* context, u32 mesh, const renderer::PlacementMeshData& data,
                std::string* error) = nullptr;
  void (*retire)(void* context, u32 mesh) = nullptr;
  // **Its textures** (R147; texture.md, "Textures that arrive after the load"): `texture` takes a
  // reference on the built texture of `texture.key`, uploading it if the scene has none
  // (`SceneRenderer::acquire_texture`), and `release_texture` gives one back; the table holds one
  // per texture of a mesh from the commit that put the texture in until its mesh is admitted (the
  // mesh then holds its own). `texture_resident` is asked from the thread that builds a mesh,
  // before it reads a `.tex`. All null for a host that draws nothing: its builds then leave the
  // textures out.
  enum class Texture : u8 { held, need_bytes, refused };
  Texture (*texture)(void* context, const renderer::PlacementTexture& texture,
                     std::string* why) = nullptr;
  void (*release_texture)(void* context, u64 key) = nullptr;
  bool (*texture_resident)(void* context, u64 key) = nullptr;
  // **A mesh held for its pipelines** (R402; ADR-0087 decision 6; `SceneRenderer::mesh_held`):
  // true while the sink holds `mesh` until the pipelines it needs are made. Asked before an
  // admission and again after one the sink refused: a held mesh is `not_ready`, never failed, so
  // its tile goes on drawing what it drew. Null: nothing is ever held (a host with no renderer, and
  // the renderer with `renderer.pipelines.queue` off answers false).
  bool (*held)(void* context, u32 mesh, const renderer::PlacementMeshData& data) = nullptr;
  // **A tile held for its textures' levels** (W170; `SceneRenderer::textures_ready`): with every
  // mesh of a tile resident, whether its instances can be drawn exactly now. False, and the tile
  // goes on drawing what it drew and is asked again the next commit, while the renderer reads the
  // levels off the frame's thread. Asked by a budgeted commit alone: a whole one (a restart, a
  // capture's fill) finishes with its tiles drawn. Null: always ready.
  bool (*textures_ready)(void* context,
                         std::span<const renderer::SceneInstance> instances) = nullptr;
  // **A run made for a mesh `fits` refused** (R222; renderer.md, "The arena compacts";
  // `SceneRenderer::make_mesh_run`), asked with what `fits` was asked with, after what nobody names
  // and the farther reservations and before a farther tile's meshes are given up: `made` when the
  // mesh fits now, `moving` when it is worth asking again once a frame has been drawn, `none` when
  // moving resident meshes cannot help. Null: never.
  renderer::MeshRun (*make_run)(void* context, u32 clusters, u32 materials, u64 reserved_clusters,
                                u64 reserved_materials) = nullptr;
};

struct TileMeshConfig {
  // The scene's room (`renderer::GpuScene::MeshRoom`): the scene mesh of slot 0, how many slots,
  // the arena's clusters — the residency budget, in the unit it is refused in — the most one mesh
  // may have, and the device bytes a cluster reserves (what turns clusters into the budget's MiB).
  u32 first_mesh = 0;
  u32 slots = 0;
  u32 clusters = 0;
  u32 max_clusters = 0;
  u64 cluster_bytes = 0;
  // Commits a mesh no held tile names stays resident before it is let go (`world.meshes.linger`).
  u32 linger = 120;
  // What a budgeted commit may admit: meshes, and bytes staged for the device
  // (`world.meshes.admissions`, `world.meshes.admission_kib`). A whole commit admits everything.
  u32 admissions = 2;
  u64 admission_bytes = 4ull * 1024 * 1024;
  // **The taking, bounded** (R223; world.md, "A withheld mesh is let go and built again"). Each 0
  // is the rule before R223, and none applies to a whole commit (a restart, a capture's fill),
  // which settles the scene as it always did. Metres a tile holding room — a mesh of it resident,
  // or one being built again under a reservation — counts as nearer in the mesh room's order and
  // in the yield's (`world.meshes.take_band_m`, read by `PlacementTiles`): a walker pacing
  // between two waiting tiles leaves the one being built its room until the other is nearer by
  // more than this, for at most `take_band_commits` commits of the nearer tile's waiting
  // (`world.meshes.take_band_commits`; 0: no bound). Reservations a budgeted commit may take
  // (`world.meshes.takes_per_commit`). Commits a mesh refused at its own admission waits before it
  // is built again, unless the room's free total grows meanwhile (`world.meshes.refused_wait`).
  // Bytes of builds again started and not yet admitted, past which no shelved mesh is built again
  // (`world.meshes.waiting_mib`; a mesh larger than all of it is built alone).
  f32 take_band_m = 0.0f;
  u32 take_band_commits = 8;
  u32 takes_per_commit = 0;
  u32 refused_wait = 0;
  u64 waiting_bytes = 0;
};

// The tunables' values, for a host filling a `TileMeshConfig`.
u32 mesh_linger_tunable() noexcept;
u32 mesh_admissions_tunable() noexcept;
u64 mesh_admission_bytes_tunable() noexcept;
f32 mesh_take_band_tunable() noexcept;
u32 mesh_take_band_commits_tunable() noexcept;
u32 mesh_takes_per_commit_tunable() noexcept;
u32 mesh_refused_wait_tunable() noexcept;
u64 mesh_waiting_bytes_tunable() noexcept;

struct TileMeshStats {
  // Now.
  u32 known = 0;     // entries: named by a held tile, lingering, or still building
  u32 building = 0;  // builds not yet collected
  u32 waiting = 0;   // built, not resident: host memory until admitted
  u32 shelved = 0;   // built, withheld for room, and let go: built again when the room can take it
  u32 resident = 0;
  u32 lingering = 0;   // resident and named by no held tile
  u32 clusters = 0;    // the resident meshes' clusters, of `TileMeshConfig::clusters`
  u64 bytes = 0;       // those clusters' reserved device bytes
  u64 host_bytes = 0;  // the waiting meshes' streams in host memory
  // Held by shelved meshes being built again, until they are in (W51-5b).
  u64 reserved_clusters = 0;
  // Over the run.
  u64 builds = 0;    // meshes built or found in the cache, the shelved ones' second builds included
  u64 rebuilds = 0;  // of those, shelved meshes built again because the room could take them
  i64 build_ns = 0;  // on whichever thread built them
  i64 max_build_ns = 0;
  u64 admitted = 0;
  i64 admit_ns = 0;  // the sink's admissions, on the committing thread
  i64 max_admit_ns = 0;
  u64 admitted_bytes = 0;
  u64 retired = 0;
  u64 evicted = 0;   // retirements made for room: a lingering mesh, or a farther tile's
  u64 refused = 0;   // admissions the room refused
  u64 deferred = 0;  // admissions a commit's allowance left for the next
  u64 held = 0;      // admissions the sink held for the mesh's pipelines (R402)
  // Withholds declined (W51-5b): a mesh a nearer tile asked for in the same commit, or one holding
  // texture progress, kept rather than let go when a farther tile's ticket was kept from asking.
  u64 kept_asked = 0;
  u64 kept_textures = 0;
  u64 kept_declined = 0;  // R223: builds again kept reserved in a commit that declined a taking
  // Reservations a nearer mesh took from a farther one (R218): each a build thrown away, finished
  // or in flight, so a walker pacing between two waiting tiles shows here (in the room's warning).
  u64 reservations_taken = 0;
  // Shelved meshes built again that their own admission then refused and shelved again — no free
  // run of their own, which fragmentation can leave beside a free total: a build thrown away,
  // counted apart from `rebuilds` (in the room's warning).
  u64 rebuilds_refused = 0;
  // R223: the most host bytes built meshes held waiting, over the run and within the last commit
  // (the peak is inside a commit, between the builds collected and the admissions).
  u64 host_bytes_peak = 0;
  u64 commit_host_bytes_peak = 0;
  // The same peak over budgeted commits alone (a fill's or a restart's whole commit collects
  // every first build before it admits one), and the most bytes of builds again, started or
  // built and not yet admitted, shelved or let go: what the waiting bytes' cap bounds.
  u64 host_bytes_peak_budgeted = 0;
  u64 host_bytes_settled_peak = 0;  // at a budgeted commit's end, after its admissions
  u64 rebuild_bytes_peak = 0;
  // R223's bounds at work, 0 with them off: takings the count a commit declined, admissions a
  // refused mesh's wait answered, and shelved meshes the waiting bytes' cap left unbuilt a commit.
  u64 takes_declined = 0;
  u64 rebuilds_waited = 0;
  u64 rebuilds_capped = 0;
  // R222: runs the sink made for a mesh it had refused, and commits a mesh waited for one under way
  // (in the room's warning; 0 with `renderer.meshes.compact_clusters` off).
  u64 runs_made = 0;
  u64 run_waits = 0;
  u64 failures = 0;  // meshes that could not be built
  // Their textures (R147), over the run: the ones a commit uploaded and their staged bytes, the
  // ones a mesh found in the scene already, and the meshes that draw their constants because a
  // texture was refused (the bound is in the log) or was never built.
  u64 textures_uploaded = 0;
  u64 texture_bytes = 0;
  u64 textures_shared = 0;
  u64 texture_refusals = 0;
};

class TileMeshes {
 public:
  TileMeshes();
  ~TileMeshes();
  ENGINE_NON_COPYABLE(TileMeshes);

  static constexpr u32 k_none = ~0u;

  // `jobs` null: a mesh is built where it is first named. With one, on its efficiency pool, and a
  // commit collects what has finished. Any entries held are dropped first (their builds waited
  // for, their resident meshes retired).
  void create(const renderer::PlacementMeshOptions& options, const TileMeshConfig& config,
              TileMeshSink sink, jobs::JobSystem* jobs);
  bool enabled() const noexcept { return config_.slots != 0; }
  const TileMeshConfig& config() const noexcept { return config_; }
  const TileMeshStats& stats() const noexcept { return stats_; }

  // A tile names `mesh` (its path resolved against `dir` when relative): the entry's slot, with a
  // reference taken, its build started when it is new. `k_none`, with a sentence, when the table
  // is not enabled or every slot is held by a mesh in use.
  u32 acquire(const scene_gen::PlacementMesh& mesh, std::string_view dir, std::string* error);
  void release(u32 slot) noexcept;
  u32 scene_mesh(u32 slot) const noexcept { return config_.first_mesh + slot; }
  u32 slot_of(u32 scene_mesh) const noexcept {
    return scene_mesh >= config_.first_mesh && scene_mesh - config_.first_mesh < config_.slots
               ? scene_mesh - config_.first_mesh
               : k_none;
  }

  enum class State : u8 { free, building, built, resident, failed };
  State state(u32 slot) const noexcept;
  // Its clusters (a tile's pairs are counted from them) and reach on the ground; 0 until built.
  u32 clusters(u32 slot) const noexcept;
  bool resident(u32 slot) const noexcept { return state(slot) == State::resident; }
  // Being built again under a reservation (W51-5b): with `resident`, what makes a tile hold room
  // for R223's band.
  bool reserved(u32 slot) const noexcept;
  // The sink's answer for a tile whose meshes are resident (`TileMeshSink::textures_ready`).
  bool textures_ready(std::span<const renderer::SceneInstance> instances) const {
    return sink_.textures_ready == nullptr || sink_.textures_ready(sink_.context, instances);
  }

  // ---- a commit's half -------------------------------------------------------------------------
  // `whole`: this commit admits everything it can, and waits for every build first (a restart, a
  // capture's fill). Otherwise it collects the builds that have finished and admits within the
  // allowance.
  void begin_commit(bool whole);
  enum class Admit : u8 {
    done,       // resident (now, or already)
    not_ready,  // still building, or held for its pipelines (R402): ask again at a later commit
    deferred,   // built, and this commit's allowance is spent
    no_room,    // built, and the room has no run for it: the caller may make some and ask again
    failed,     // it could not be built, or the sink refused it for another reason
    // R223: refused at its own admission within `refused_wait` commits, no mesh retired since:
    // withheld as `no_room` is, and the caller makes no room for it (nothing let go, nothing
    // yielded), since it would not be built.
    waiting,
  };
  Admit admit(u32 slot);
  // **The room withheld this mesh** (world.md, "A withheld mesh is let go and built again"): a
  // built entry the room refused this commit, or one a nearer tile's refusal kept from being asked,
  // gives its streams and its textures back and keeps only its counts (the tile's pairs are counted
  // from them). `admit` builds it again — off the committing thread, from the derived-data cache —
  // once the room can take it, and says `not_ready` until that build is collected. A mesh still
  // building, resident or already shelved is left as it is. **And so is one a nearer tile is still
  // admitting** (W51-5b): a mesh kept from being asked — not refused by its own admission this
  // commit — that a nearer ticket asked for this commit, or that holds texture progress, keeps what
  // it has, so a farther tile sharing it never undoes the nearer tile's arrival.
  void withhold(u32 slot);
  // Retires one resident mesh no held tile names, the longest unnamed first. False: there is none.
  bool evict_lingering();
  // **A nearer mesh takes a farther one's reservation** (R218): the largest reservation of a mesh
  // not asked this commit — a farther tile's, since a commit asks nearest first, or one of the
  // asking tile's own later meshes (one build thrown away; the tile needs both) — is let go, and
  // the mesh shelved again (or, still building, keeps its build). Only when the mesh of `asking`
  // would fit with no reservation at all: one refused for want of a run of its own takes none.
  // False: none was let go. **R223**: a budgeted commit takes at most `takes_per_commit`; past it
  // the call lets none go and `taking_declined` is true until the next call, so the caller makes
  // no room by a yield in its place (a farther tile's resident meshes are more work thrown away
  // than a build).
  bool release_farther_reservation(u32 asking);
  bool taking_declined() const noexcept { return taking_declined_; }
  // **A run made for the mesh the room refused** (R222; world.md, "A run is made before a tile
  // yields"): the sink's answer to `TileMeshSink::make_run` for `slot`, `none` without one. A
  // `moving` is waited for `k_run_waits` commits of one mesh and then is `none` until the mesh is
  // in or a run is made for it, so a host that draws no frame, and a room churning faster than it
  // packs, come back to the yield; a whole commit, which settles the scene, never waits.
  static constexpr u32 k_run_waits = 32;
  renderer::MeshRun make_run(u32 slot);
  // After the tail has been handed on (nothing names a mesh this retires): every mesh unnamed for
  // `linger` commits goes, and every entry nobody names that never became resident.
  void end_commit();
  // Counts of the last `begin_commit`..`end_commit`: admissions made and bytes staged.
  u32 commit_admissions() const noexcept { return commit_admissions_; }

 private:
  struct Entry;
  static void run(void* data) noexcept;
  void start_build(Entry& entry);
  void collect(bool wait);
  void collect_entry(Entry& entry);
  void retire(u32 slot, bool for_room);
  void drop(u32 slot);
  // The entry's textures into the scene, in order, within the commit's bytes: true when every one
  // is in (or the mesh draws its constants), false when the allowance left one for a later commit.
  bool admit_textures(Entry& entry);
  void release_textures(Entry& entry);
  bool room_for(const Entry& entry) const;
  void reserve(Entry& entry, bool on, bool frees = true) noexcept;
  // R223: a build again's bytes off the cap's count, as it leaves host memory or is let go.
  void unpromise(Entry& entry) noexcept;

  renderer::PlacementMeshOptions options_;
  TileMeshConfig config_;
  TileMeshSink sink_;
  jobs::JobSystem* jobs_ = nullptr;
  Vector<std::unique_ptr<Entry>> entries_;  // by slot; null: free
  Vector<u32> free_;                        // free slots, the lowest last
  FlatMap<u64, u32> by_identity_;
  u32 used_clusters_ = 0;  // a host with no sink counts the room itself
  // What the shelved meshes being built again hold of the room until they are in (W51-5b).
  u64 reserved_clusters_ = 0;
  u64 reserved_materials_ = 0;
  bool whole_ = true;
  u32 commit_admissions_ = 0;
  u64 commit_bytes_ = 0;
  u64 commit_ = 0;  // commits begun: what an unnamed entry's age is counted in
  bool in_commit_ = false;
  bool texture_refusing_ = false;  // the last texture asked for was refused: said once per change
  // R223: reservations taken this commit, whether the last taking was declined for the count, an
  // epoch moved wherever the room's free total can grow for a waiting mesh (a retirement, a
  // reservation let go other than into a residency: what ends a refused mesh's wait early), the
  // payloads of builds again from their start until they leave host memory or are let go (all the
  // waiting bytes' cap counts: first builds are not its to hold), whether the cap stopped a build
  // this commit (every farther one then waits too, so the order holds), and whether the count a
  // commit declined a taking this commit (the reservation it spared is kept through the commit).
  u32 commit_takes_ = 0;
  bool taking_declined_ = false;
  bool commit_declined_ = false;
  bool waits_begun_ = false;  // a refused wait began this commit: `end_commit` takes its epoch
  u64 room_epoch_ = 0;
  u64 promised_bytes_ = 0;
  bool capped_ = false;
  TileMeshStats stats_;
};

}  // namespace engine::world

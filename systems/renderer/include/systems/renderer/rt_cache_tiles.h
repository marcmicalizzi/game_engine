#pragma once

// **The resident cluster structure cache, for the meshes that arrive with a tile** (roadmap R434;
// docs/subsystems/renderer.md, "A tile's mesh in the cache"): which keys such a mesh has, which of
// them the next frame must empty, and how many instances name a mesh slot. No device, no buffer:
// `GpuScene` owns the cache's buffers and, only where `renderer.rt.cache_tile_mib` gave it keys at
// load, one of these (`GpuScene::rt_cache_tiles()`, null otherwise); the frame's "cache forget"
// pass (scene_renderer_cache_forget.cpp) does on the card what `hand` lists.
//
// **The keys are the arena's, not the mesh's.** A mesh that arrives with a tile takes a run of the
// mesh room's cluster arena (gpu_scene_meshes.cpp), so its keys are that run's place in the arena,
// after the load's: nothing is allocated when it comes and nothing is moved when it goes. What that
// costs is a word a form for every cluster the arena could hold, and the one thing that has to be
// got right: **a run that is used again holds the last mesh's keys**, and a key that still names
// its slot would trace the old mesh's structure under the new mesh's instance. So a retired run is
// forgotten before the first frame that could read it: its keys emptied and their slots freed.
//
// **When.** Admissions and retirements happen between frames. The runs and the bases they change
// are kept until a frame that records the cache's passes takes them: a frame without those passes
// reads no key. A list handed to a recording is done unless the recording failed or the queue
// refused it, which says so (`repeat`), so a frame that was accepted has nothing to call. Said of a
// frame that had done it, or that took no list, `repeat` costs a rebuild of the keys it empties
// again and never a wrong picture: they are emptied before any is read.

#include <core/base/types.h>
#include <core/containers/vector.h>

namespace engine::renderer {

class RtCacheTiles {
 public:
  // The mesh room as the keys see it: its mesh slots and the clusters of its arena.
  struct Room {
    u32 first_mesh = 0;     // the scene mesh of slot 0
    u32 slots = 0;          // mesh slots
    u32 first_cluster = 0;  // the arena's first cluster, scene-wide
    u32 clusters = 0;       // the arena's clusters: how many get keys
  };
  // Clusters in the keys' numbering, the load's first: a key is `cluster * k_cluster_cache_forms`
  // and the form (gfx::ClusterCacheTables).
  struct Run {
    u32 first = 0;
    u32 count = 0;
  };
  // What a mesh's word of the cache's `bases` becomes: its first cluster in that numbering, or ~0.
  struct Base {
    u32 mesh = 0;
    u32 base = ~0u;
  };
  // What the next frame does on the card, before anything reads a key.
  struct Forgets {
    Vector<Run> runs;    // disjoint and not touching, in order
    Vector<Base> bases;  // one a mesh whose word changed, with the word it ends at
  };

  // Keys for `room`'s arena after the load's `load_clusters`. Every list is reserved here at the
  // most it holds, so an admission, a retirement and a frame allocate nothing.
  void lay_out(const Room& room, u32 load_clusters);
  void clear() noexcept;
  bool on() const noexcept { return room_.clusters != 0; }
  u32 clusters() const noexcept { return room_.clusters; }

  // The mesh in scene mesh `mesh` came, with this run of the arena: its base, or ~0 for a mesh the
  // cache does not serve (no cluster, or more than `gfx::k_cluster_cache_max_clusters`).
  u32 admit(u32 mesh, u32 first_cluster, u32 cluster_count) noexcept;
  // It went: its word is ~0 and its run is forgotten. Nothing for a mesh the cache did not serve.
  void retire(u32 mesh, u32 first_cluster, u32 cluster_count) noexcept;

  // **The instances that name a mesh slot**, whether or not a mesh is in it: the ones the cache
  // would serve. Kept because a mesh may go before its instances and another may come into its slot
  // under them, and the scene's counts must be what a recount finds after either.
  void name(u32 mesh, bool add) noexcept;
  void forget_names() noexcept;  // before a recount
  u32 named(u32 mesh) const noexcept;

  // What the frame being recorded must do, or null for nothing; valid until the next call here.
  // Once a recording: the next one is handed what came or went since, or after `repeat` this too.
  const Forgets* hand() noexcept;
  // The recording that was last handed a list failed or was refused: the next does it again whole.
  void repeat() noexcept { handed_ = false; }

 private:
  bool slot_of(u32 mesh, u32& slot) const noexcept;
  void settle() noexcept;  // drops a list a recording took and did not give back
  void forget_run(u32 first, u32 count) noexcept;
  void set_base(u32 slot, u32 base) noexcept;

  Room room_;
  u32 prefix_ = 0;      // the load's clusters, before the arena's
  Vector<u32> base_;    // per slot
  Vector<u32> named_;   // per slot
  Vector<u8> changed_;  // per slot: in `changes_`
  Vector<u32> changes_;
  Forgets forgets_;
  bool handed_ = false;  // a recording took the list, and has not said it failed
};

}  // namespace engine::renderer

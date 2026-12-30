#pragma once

// **What a frame reaches** (W430; docs/experiments/residency-manager-design.md, "Stages, in build
// order", row 0): the clusters a frame drew, kept only as casters (the caster run's, and the shadow
// cascades'), and hit with a ray, by mesh and by the page each would be in, a frame at a time and
// over every frame counted. A measurement of the census's second pass, never read by a frame.
//
// **The tables are the scene's own** (`build_reach_tables`): the page table where the scene streams
// one, and otherwise the page the content build's layout would put each cluster in
// (`geometry::partition_cluster_pages`), since a scene loaded whole keeps no table.
//
// **The counter is a pure function of what it is given**: lists of `{instance, cluster}` entries
// and a word of ray marks a cluster, so the cases make both by hand (tests/reach_census_tests.cpp);
// `VisibleCensus::count_reach` (reach_rays.cpp) feeds it the frame's. Everything it keeps is sized
// by `reset`: a frame counted allocates nothing.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/json/json_value.h>
#include <domain/geometry/cluster_pages.h>

#include <span>
#include <string>

namespace engine::renderer {

// How a cluster was reached: a bit each, joined over a frame and over the frames counted.
inline constexpr u32 k_reach_drawn = 1u;    // an entry of a view's drawn runs
inline constexpr u32 k_reach_caster = 2u;   // an entry of a view's caster run
inline constexpr u32 k_reach_cascade = 4u;  // an entry of a shadow cascade's run
// A ray's hit, by its kind: `gfx::k_pt_reach_*` shifted by `k_reach_ray_shift`.
inline constexpr u32 k_reach_ray_shift = 3u;
inline constexpr u32 k_reach_ray_camera = 1u << k_reach_ray_shift;
inline constexpr u32 k_reach_ray_shadow = 2u << k_reach_ray_shift;
inline constexpr u32 k_reach_ray_bounce = 4u << k_reach_ray_shift;
inline constexpr u32 k_reach_listed = k_reach_drawn | k_reach_caster | k_reach_cascade;
inline constexpr u32 k_reach_hit = k_reach_ray_camera | k_reach_ray_shadow | k_reach_ray_bounce;

// What a cluster, a page or a mesh is counted under. A page's and a mesh's bits are its clusters'
// joined, so a page is `caster_only` when some cluster of it is a caster and none of it is drawn.
enum class ReachClass : u8 {
  drawn,              // the camera drew it
  caster_only,        // a caster's or a cascade's entry, and not drawn
  caster_only_unhit,  // of those, what no ray hit
  hit,                // hit by a ray of any kind
  hit_unlisted,       // hit, and in no run of the list: a static form's structure, built once
  hit_camera,         // hit by the camera's ray
  hit_shadow,         // where a light's shadow ray stopped
  hit_bounce,         // hit by a scattered ray
};
inline constexpr u32 k_reach_classes = 8;
const char* reach_class_name(ReachClass c) noexcept;
// Whether the class says anything only of a frame whose rays were traced.
bool reach_class_needs_rays(ReachClass c) noexcept;
bool reach_in_class(u32 bits, ReachClass c) noexcept;

inline constexpr u32 k_reach_none = ~u32{0};
inline constexpr u32 k_reach_levels = 16;         // the last holds every coarser level
inline constexpr u32 k_reach_frames_kept = 4096;  // frames kept one by one for the summary

// What the scene's clusters belong to and cost, from its descriptors.
struct ReachTables {
  Vector<u32> mesh_of_cluster;   // k_reach_none: in no mesh's run
  Vector<u32> page_of_cluster;   // a page of the scene; k_reach_none: a mesh with no layout
  Vector<u32> bytes_of_cluster;  // on the device, the builders' streams with the chain
  Vector<u8> level_of_cluster;
  Vector<u32> mesh_of_page;
  Vector<u64> bytes_of_page;  // its clusters' together
  Vector<u64> bytes_of_mesh;
  Vector<u32> clusters_of_mesh;
  Vector<u32> pages_of_mesh;
  u32 meshes_unpaged = 0;  // meshes whose groups no layout takes: counted, in no page
  u32 page_target = 0;     // the bytes the layout fills a page to
  bool streamed = false;   // the pages are the scene's own table
  bool chain = false;      // the bytes hold what the acceleration structure builders read
};

// What a cluster of `vertices` and `triangles` costs the device: its descriptors, its material, its
// 16-bit positions, attributes and triangles, and with `chain` the float positions and byte indices
// the builders read. The residency design's 1,492 and 2,632 bytes for a full cluster. A skin's
// binding, a morph's deltas and an imported vertex's extra streams are not in it.
u32 reach_cluster_bytes(u32 vertices, u32 triangles, bool chain) noexcept;

// False, with a sentence, when the descriptors and the parts disagree. `pages` is the scene's
// table, empty for a scene loaded whole.
bool build_reach_tables(const geometry::ClusterLodMesh& lod,
                        std::span<const geometry::ClusterMeshPart> parts,
                        const geometry::ClusterPages& pages, bool chain, ReachTables& out,
                        std::string* error = nullptr);

struct ReachSum {
  u64 count = 0;
  u64 bytes = 0;  // whole: a page's is every cluster's of it, reached or not
};

struct ReachCount {
  ReachSum clusters[k_reach_classes];
  ReachSum pages[k_reach_classes];
  ReachSum meshes[k_reach_classes];
};

struct ReachFrame {
  ReachCount reach;
  u64 drawn_entries = 0;  // entries of the lists, a cluster once an instance and a run
  u64 caster_entries = 0;
  u64 cascade_entries = 0;
  // Clusters of this frame the scene's tables do not hold (a tile's mesh in the room, a ground
  // ring's chunk), by class: counted here and in no sum above.
  u64 outside[k_reach_classes] = {};
  bool rays = false;  // the frame's rays were traced
};

class ReachCounter {
 public:
  // Sizes everything for `tables` and for a device array of `device_clusters`, which holds the
  // scene's clusters first and the room's behind them, and forgets every frame.
  void reset(ReachTables&& tables, u32 device_clusters);
  bool ready() const noexcept { return !now_.empty(); }
  u32 device_clusters() const noexcept { return now_.size(); }

  void begin_frame() noexcept;
  // `{instance, cluster}` words, two an entry, as the visible list holds them; `kind` is one of
  // `k_reach_drawn`, `k_reach_caster` and `k_reach_cascade`.
  void add(std::span<const u32> entries, u32 kind) noexcept;
  // A word a cluster, `gfx::k_pt_reach_*` bits: the frame's rays were traced.
  void add_marks(std::span<const u32> marks) noexcept;
  const ReachFrame& end_frame() noexcept;

  u64 frames() const noexcept { return frames_; }
  u64 frames_with_rays() const noexcept { return frames_with_rays_; }
  const ReachFrame& last() const noexcept { return frame_; }
  std::span<const ReachFrame> kept() const noexcept {
    return std::span<const ReachFrame>(kept_.data(), kept_.size());
  }
  const ReachTables& tables() const noexcept { return tables_; }
  // The frames' bits joined: what the walk reached of each. A cluster drawn in one frame and only a
  // caster in another is drawn.
  ReachCount walk() const noexcept;
  // The most of each class any one frame reached, each sum's own most: what a place or a walk asks
  // at once. Of every frame counted, not of `kept()` alone.
  const ReachCount& most() const noexcept { return most_; }
  std::span<const u8> walk_clusters() const noexcept {
    return std::span<const u8>(walk_.data(), tables_.mesh_of_cluster.size());
  }
  std::span<const u8> walk_pages() const noexcept {
    return std::span<const u8>(walk_pages_.data(), walk_pages_.size());
  }
  std::span<const u8> walk_meshes() const noexcept {
    return std::span<const u8>(walk_meshes_.data(), walk_meshes_.size());
  }

 private:
  void mark(u32 cluster, u32 bits) noexcept;

  ReachTables tables_;
  // A byte of bits a cluster, page and mesh: this frame's, cleared by the list of those it touched,
  // and every counted frame's.
  Vector<u8> now_;
  Vector<u8> now_pages_;
  Vector<u8> now_meshes_;
  Vector<u8> walk_;
  Vector<u8> walk_pages_;
  Vector<u8> walk_meshes_;
  Vector<u32> touched_;
  Vector<u32> touched_pages_;
  Vector<u32> touched_meshes_;
  Vector<ReachFrame> kept_;
  ReachFrame frame_;
  ReachCount most_;
  u64 frames_ = 0;
  u64 frames_with_rays_ = 0;
};

// `renderer.rt.census_reach` (false): whether the census counts reach at all. Off, no table is
// built, no pipeline made, nothing read back, and the summary's `reach` is null.
bool census_reach_tunable() noexcept;

// The summary's `reach` block of a counter's frames: null when none was counted. A class that needs
// rays is null where no frame's were traced, never a zero.
JsonValue reach_summary(const ReachCounter& counter, u32 views);

}  // namespace engine::renderer

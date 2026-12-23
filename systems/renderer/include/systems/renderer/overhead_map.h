#pragma once

// **The filler of the overhead map** (roadmap W407; domain/gfx/overhead.h has the format and the
// sampler; docs/subsystems/precipitation.md, "The overhead map").
//
// **From what**: every instance of the scene, by its mesh's own geometry. What can shelter is
// measured and never named: a triangle over a place covers it, whatever made the triangle. Two
// things are left out by what they declare: the ground (an instance of a terrain level, and the
// scene's own terrain mesh) and a skinned body, whose rest pose is not where it stands. A tree that
// sways is read at rest.
//
// **From a coarse cut**: `OverheadSource` keeps, for each mesh, its cluster DAG's cut at a sixteenth
// of a metre, positions and indices alone. It is taken from the loaded scene **before
// `GpuScene::create`**, which frees the float vertices, as the collision's copy is.
//
// **When**: a block of 8 m by 8 m is a pure function of the scene and of the block's place, filled
// when the eye first comes within reach of it and kept until the eye leaves. Every block a frame
// can read is filled before the frame reads it, and one ring past them a few blocks a frame ahead
// of the eye, so a picture never depends on the way the eye came. The instances of a dynamic
// scene's tail are read again when the tail changes, and a block is filled again only when the
// records over it differ.
//
// It is made by whoever wants it and costs a renderer that has none nothing.

#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/gfx/cluster_cull.h>
#include <domain/gfx/overhead.h>
#include <domain/gfx/render_graph.h>
#include <domain/gfx/resources.h>

#include <span>
#include <string>

namespace engine::gfx {
class Device;
class GpuTimer;
}  // namespace engine::gfx

namespace engine::renderer {

class GpuScene;
struct SceneData;

struct OverheadSourceOptions {
  f32 error_m = 1.0f / 16.0f;     // the cut's error at an instance of scale one
  u64 budget_bytes = 64ull << 20;  // the copy's; past it the error doubles until it fits
};

// The scene's sheltering geometry, one coarse copy a mesh.
struct OverheadSource {
  struct Mesh {
    u32 first_index = 0;
    u32 index_count = 0;  // 0: never overhead (the ground, or a mesh whose geometry was not there)
    Vec3 lo{};            // the box of the kept triangles, mesh space
    Vec3 hi{};
  };
  Vector<Vec3> vertices;
  Vector<u32> indices;  // into `vertices`, three a triangle
  Vector<Mesh> meshes;  // parallel to `SceneData::parts`
  // The loaded instances that can shelter: no terrain level, no skinned body.
  Vector<gfx::InstanceDesc> instances;
  f32 error_m = 0.0f;       // the cut that was kept
  u32 meshes_missing = 0;   // meshes whose geometry was not in memory (a scene streamed by pages)

  u64 bytes() const noexcept;
};

// Copies what the map is filled from. False, with a sentence, only for a scene whose parts and
// clusters do not agree.
bool build_overhead_source(const SceneData& scene, const OverheadSourceOptions& options,
                           OverheadSource& out, std::string* error);

struct OverheadStats {
  u32 filled = 0;     // blocks the last update filled
  u32 ahead = 0;      // of them, blocks past the window
  u64 triangles = 0;  // triangles those fills visited
  u64 updates = 0;    // updates that changed a cell
  u32 tail = 0;       // tail instances the map reads
  f64 base_y = 0.0;
};

class OverheadMap {
 public:
  OverheadMap() noexcept = default;
  ~OverheadMap();
  ENGINE_NON_COPYABLE(OverheadMap);

  // Takes the source over and sorts its instances by block. Nothing of the device's.
  void create(OverheadSource source);
  bool valid() const noexcept { return !words_.empty(); }

  // The dynamic tail's instances as they stand now. A block is filled again when the records over
  // it are not the ones it was filled from.
  void set_tail(std::span<const gfx::InstanceDesc> tail);
  // Every block the eye's window holds filled, and up to `ahead` of the ring past it. True when a
  // cell changed. Allocates nothing once the tail's lists have grown.
  bool update(WorldPos eye, u32 ahead = 4);

  // The words as the GPU holds them, and the eye's block over them.
  std::span<const u32> words() const noexcept { return {words_.data(), words_.size()}; }
  gfx::OverheadParams params(WorldPos eye, u64 cells) const noexcept {
    return gfx::overhead_params(eye, stats_.base_y, cells);
  }
  const OverheadStats& stats() const noexcept { return stats_; }
  const OverheadSource& source() const noexcept { return source_; }

  // The device's half: updates the map for the frame's eye and, when it changed, adds a transfer
  // pass (timer zone "overhead") that copies it whole. `block` is what a shader reads it by and
  // `buffer` what a pass that reads it declares (`gfx::Access::ComputeRead`), which every caller
  // must do each frame. The tail is read from `scene` when `tail_changes` moves. The first call
  // makes the buffers.
  bool record(const gfx::Device& device, const GpuScene& scene, u64 tail_changes, WorldPos eye,
              u32 slot, u32 frames_in_flight, gfx::RenderGraph& graph, gfx::GpuTimer* timer,
              gfx::OverheadParams& block, gfx::RgBuffer& buffer, std::string* error);
  // The device must be idle (a pass that owns the map has been removed from its renderer).
  void destroy(const gfx::Device& device) noexcept;

 private:
  struct Entry {
    u64 key = 0;  // the block
    u32 instance = 0;
  };
  struct Block {
    i64 x = 0;
    i64 z = 0;
    u64 tail_hash = 0;
    bool filled = false;
  };
  static void index_instances(const OverheadSource& source,
                              std::span<const gfx::InstanceDesc> instances, Vector<Entry>& entries,
                              Vector<u32>& wide);
  template <class Visit>
  void visit_block(i64 bx, i64 bz, const Vector<Entry>& entries, Visit&& visit) const;
  bool shelters(const gfx::InstanceDesc& instance) const noexcept;
  void index_tail();
  u64 tail_hash(i64 bx, i64 bz) const;
  void fill(i64 bx, i64 bz);
  void raster(const gfx::InstanceDesc& instance, i64 bx, i64 bz);
  void pack(u32 slot_x, u32 slot_z);

  OverheadSource source_;
  Vector<Entry> static_entries_;  // sorted by block
  Vector<u32> static_wide_;       // instances over more blocks than an entry each is worth
  Vector<gfx::InstanceDesc> tail_;
  Vector<Entry> tail_entries_;
  Vector<u32> tail_wide_;
  Vector<i32> steps_;  // a cell's height in world steps (1/32 m from the world's y = 0)
  Vector<u16> masks_;
  Vector<u32> words_;
  Vector<Block> blocks_;  // k_overhead_blocks^2, each where its place wraps to
  i64 base_steps_ = 0;
  bool have_base_ = false;
  OverheadStats stats_;

  gfx::BufferResource buffer_;            // device-local, what a shader reads
  Vector<gfx::BufferResource> staging_;  // one a frame slot
  u64 tail_changes_ = ~u64{0};
  bool uploaded_ = false;
};

}  // namespace engine::renderer

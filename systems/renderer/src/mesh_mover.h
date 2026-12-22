#pragma once

// The mesh room's compaction on the device (R222; docs/subsystems/renderer.md, "The arena
// compacts"): what `GpuScene` keeps to move resident meshes, made only with
// `renderer.meshes.compact_clusters` on, and the frame's two passes. gpu_scene_mesh_moves.cpp is
// its code; mesh_moves.h the arithmetic.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/geometry/cluster.h>
#include <domain/gfx/gpu_timer.h>
#include <domain/gfx/render_graph.h>
#include <domain/gfx/resources.h>
#include <domain/gfx/rhi.h>
#include <systems/renderer/mesh_moves.h>

#include <span>
#include <string>

namespace engine::renderer {

class GpuScene;

struct MeshMover {
  // The streams a cluster of the arena owns a fixed run of, but its `ClusterDesc`s: the LOD
  // records, 16-bit positions, attributes, packed triangles and material index, and with ray
  // tracing the float positions and the 8-bit indices.
  static constexpr u32 k_streams = 7;
  // The most meshes one plan moves, which every list below is given room for when it is made.
  static constexpr u32 k_moves = 256;
  // The most copies not yet recorded whose runs are kept; past it nothing is planned that gap.
  static constexpr u32 k_written = 64;

  struct Stream {
    gfx::BufferHandle buffer;
    u64 base = 0;     // the byte the arena's first cluster starts at
    u64 stride = 0;   // bytes a cluster owns
    u64 scratch = 0;  // where the stream's part of the scratch starts
  };
  // One plan's copies: every stream into the scratch, then out of it and the patched descriptors
  // out of the staging ring. A region a mesh a stream; no two of a list overlap.
  struct Batch {
    Vector<gfx::BufferCopy> gather[k_streams];
    Vector<gfx::BufferCopy> scatter[k_streams];
    gfx::BufferHandle staging;
    Vector<gfx::BufferCopy> clusters;
    bool empty() const noexcept { return clusters.empty(); }
    void clear() noexcept;
    void reserve();
  };

  u32 bound = 0;  // clusters a plan moves at most: what the scratch holds
  Stream streams[k_streams];
  u32 stream_count = 0;
  gfx::BufferResource scratch;
  gfx::BufferHandle clusters;  // `GpuScene::clusters`, whose records are written, never gathered

  // The arena's `ClusterDesc`s as the device will hold them, by cluster of the arena: a move
  // rewrites the two offsets baked into each, and the CPU keeps them nowhere else (the host's copy
  // of an admitted mesh goes with its admission).
  Vector<geometry::ClusterDesc> descs;
  // The scene mesh each instance slot names, 4 bytes a slot beside the table's 96: what a move
  // looks through for the instances whose pairs it has to have written again.
  Vector<u32> slot_mesh;
  Vector<u8> moved;  // by mesh slot, while a plan is applied

  Vector<ClusterRun> written;  // the runs written by copies the next frame records
  bool written_lost = false;   // more of them than `k_written`
  Vector<MeshPlace> residents;
  Vector<MeshMove> moves;
  Batch pending;  // planned since the last frame
  Batch handed;   // the frame's

  // ---- what `GpuScene` calls, on itself: the room is its own, and this is its friend ----
  //
  // At the room's layout: a mover when the switch asks for one, for an arena of about `arena`
  // clusters. How many clusters a plan may move, for which the layout takes the scratch out of the
  // room's budget; 0 and no mover with the switch off.
  static u32 make(GpuScene& scene, u64 arena);
  // Once the scene's buffers exist: the scratch and the lists' room. True with no mover.
  static bool create(GpuScene& scene, std::string* error);
  static void destroy(GpuScene& scene) noexcept;  // and the run's refusals, said once
  // The usage a stream that moves needs beside its own: none with the switch off.
  static gfx::BufferUsage source(const GpuScene& scene) noexcept;
  // The four below are called with a mover only. Slots just written into the instance table
  // (`write_slots`): the meshes they name now.
  static void note_slots(GpuScene& scene, u32 begin, u32 count);
  // A mesh just admitted at `first`: its descriptors kept, and its run named as written by a copy
  // the next frame records, which no plan before that frame may read from or write over.
  static void note_admitted(GpuScene& scene, u64 first, u64 count,
                            const geometry::ClusterDesc* staged) noexcept;
  // With the copies staged since the last frame (`terrain_prepare`): the plan is this frame's, and
  // the runs written are recorded by it.
  static void hand_over(GpuScene& scene) noexcept;
  // The plan for a run of `wanted` clusters, applied: every reader of a moved mesh's range is
  // told here, and the next frame's copies are staged.
  static MeshRun slide(GpuScene& scene, u32 wanted);
  static bool handed_over(const GpuScene& scene) noexcept;  // this frame copies moved meshes
  // **A run made for a mesh `GpuScene::mesh_fits` refused**, asked with what it was asked with:
  // why it was refused is counted (`GpuScene::mesh_moves`), and with a mover resident meshes are
  // slid together, staged for the next frame. Between frames, before a farther tile yields.
  static MeshRun make_run(GpuScene& scene, u32 cluster_count, u32 material_count,
                          u64 reserved_clusters, u64 reserved_materials);
};

// The frame's passes, "mesh gather" and "mesh scatter", in front of "terrain upload", whose copies
// may land where a moved mesh was. Nothing without a plan handed over. `streams` are the frame's
// handles of the geometry buffers, imported as last read everywhere; one not valid is skipped.
void add_mesh_move_passes(gfx::RenderGraph& graph, const GpuScene& scene, gfx::GpuTimer& timer,
                          std::span<const gfx::RgBuffer> streams);

}  // namespace engine::renderer

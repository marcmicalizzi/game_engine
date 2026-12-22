#pragma once

// The mesh room's compaction, planned (R222; docs/subsystems/renderer.md, "The arena compacts").
//
// The room's cluster arena is first fit (`GpuScene::MeshRoom`), so meshes that come and go leave it
// with free clusters and no run a mesh of the free total's size fits in. This is the arithmetic of
// the answer, with no device in it: which resident runs to slide together, the fewest clusters for
// the run asked, and at most so many of them between two frames. `MeshMover::make_run` applies a
// plan and stages it; the next frame's "mesh gather" and "mesh scatter" passes copy it.
//
// **Why a window and not the whole arena.** Packing everything to the front makes the longest run
// the free total allows and moves every mesh past the first hole. What a refused mesh wants is a
// run of its own length, and the arena usually has one a few small meshes away: the free runs from
// one hole to another, and the residents between them, which slid against the window's start leave
// the window's free clusters as one run at its end.

#include <core/base/types.h>
#include <core/containers/vector.h>

#include <span>

namespace engine::renderer {

// What a question for a run of free clusters was answered: moving resident meshes makes none; one
// was made, and is free now; or a move is under way (or waits for a frame) and the question is
// worth asking again once a frame has been drawn.
enum class MeshRun : u8 { none, made, moving };

// A run of the arena's clusters, by absolute cluster index.
struct ClusterRun {
  u64 first = 0;
  u64 count = 0;
};

// A resident mesh's run: the mesh room's slot, and where its clusters are.
struct MeshPlace {
  u32 slot = 0;
  u64 first = 0;
  u64 count = 0;
};

// One mesh slid towards the arena's front: `to` is below `from`, and the two may overlap.
struct MeshMove {
  u32 slot = 0;
  u64 from = 0;
  u64 to = 0;
  u64 count = 0;
};

// Plans the moves that leave a run of `wanted` free clusters in `arena`, into `moves` (cleared
// first; never past its capacity, which is the caller's bound on their number).
//
// `residents` are the meshes in the arena, sorted by `first` and disjoint; what lies between them
// is free. `written` are runs a copy not yet recorded writes: no window takes a mesh or a free run
// that touches one, since a move would read before that copy, or be written over by it. A resident
// of more than `bound` clusters is never moved.
//
// Of every window whose free clusters are at least `wanted`, the one whose residents have the
// fewest clusters, the lowest of the arena among equals. Its residents are moved in order from its
// start while they stay within `bound` clusters together: `made` when that is all of them,
// `moving` when some are left, whose cost is then lower by what went. `none` when there is no
// window. A window of one free run costs nothing: `made`, with no move.
MeshRun plan_mesh_moves(const ClusterRun& arena, std::span<const MeshPlace> residents,
                        std::span<const ClusterRun> written, u64 wanted, u64 bound,
                        Vector<MeshMove>& moves) noexcept;

// What the room's refusals were for, and what moved, over the scene's life. The refusals are the
// ones whose only answers left were a move or a farther tile's meshes (`TileMeshSink::make_run`),
// counted with the compaction off as with it on. **Questions, not meshes**: a mesh is asked for
// again after each farther tile that yields to it, and a withheld one at a later commit. A mesh
// refused for want of a slot or a texture is in none of them.
struct MeshMoveStats {
  u64 refused_clusters = 0;      // the free total of clusters would not hold it: no move helps
  u64 refused_run = 0;           // the total would, no run of clusters does: what a move answers
  u64 refused_materials = 0;     // the free total of materials would not
  u64 refused_material_run = 0;  // no run of materials: they are not moved
  u64 plans = 0;                 // plans applied: at most one between two frames
  u64 meshes = 0;                // meshes moved
  u64 clusters = 0;              // their clusters
  u64 instances = 0;             // instances written again for them, which nothing bounds
  u64 waited = 0;                // questions answered `moving` with nothing planned
};

// What applies a plan (src/mesh_mover.h), which `GpuScene` owns: null with the switch off.
struct MeshMover;
struct MeshMoverDelete {  // defined where the mover is whole: gpu_scene_mesh_moves.cpp
  void operator()(MeshMover* mover) const noexcept;
};

}  // namespace engine::renderer

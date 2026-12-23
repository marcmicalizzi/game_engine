#pragma once

// **A mesh's vertex colour, drawn** (roadmap R244; docs/subsystems/gfx.md, "A mesh's vertex
// colour"; `renderer.material.vertex_color`, off). An imported mesh's colour multiplies its
// material's base colour, as glTF means it (geometry/cluster.h, `VertexExtra`). The colour itself
// has been in the container since G2; this is where a shader finds it.
//
// **Where it lies.** Behind the imported streams, in the same buffer (`ResolveParams::extra`,
// `PathTraceParams::extra`), so no parameter block, no `MeshDesc` and no `InstanceDesc` takes a
// word for it:
//
//   VertexExtra[extra_vertices]   the scene's imported stream; none in a scene of several meshes
//   u32 mesh_count
//   VertexColorRun[mesh_count]    one a mesh of the scene, by the instance's mesh index
//   u32 colours[]                 RGBA8, four bytes a vertex of the meshes that carry a colour
//
// **Why a run a mesh and not a scene-wide stream.** A stream parallel to every vertex would charge
// a scene of a hundred million vertices for one coloured prop, which is what
// `geometry::merge_cluster_meshes` drops the imported stream for. A run charges the meshes that
// carry a colour, and the others the sixteen bytes that say they carry none.
//
// **A buffer with no colour has no table**: `k_spec_scene_vertex_color` is set only on the
// pipelines of a scene that holds one, so nothing asks for it.

#include <core/base/types.h>

namespace engine::gfx {

// The specialization constant material.slang's `k_scene_vertex_color` is: 1 where the scene holds a
// table. Unset it is false and the driver folds the read and the multiply away.
inline constexpr u32 k_spec_scene_vertex_color = 244u;

// One mesh's colours, mirrored word by word in material.slang's `vertex_color_tint`. Keyed by the
// scene-wide vertex, so a deformed instance, whose positions come out of the frame's pool, reads
// the colour its rest vertex has.
struct VertexColorRun {
  u32 first_vertex = 0;  // the mesh's first vertex in the scene's streams
  u32 vertex_count = 0;  // and how many it has; 0: no colour, which multiplies nothing
  u32 word = 0;          // where the first vertex's colour is, in u32s from the buffer's start
  u32 stride = 0;        // u32s from one colour to the next: 3 in the imported stream, 1 alone
};
static_assert(sizeof(VertexColorRun) == 16);

}  // namespace engine::gfx

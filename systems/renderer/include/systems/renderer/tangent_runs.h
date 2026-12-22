#pragma once

// **The author's tangents where a scene's merge drops them** (roadmap R204;
// docs/subsystems/renderer.md, "An imported asset's own vertex streams"): of a scene of several
// meshes, of a mesh that arrives with a tile, and of a streamed scene's pages. The merge keeps no
// imported stream, because one parallel to every vertex pads the meshes that say nothing with 12
// bytes a vertex; what is kept here is the tangent word alone, of the meshes that carry one.
//
// Keyed on the asset: a mesh takes part when a vertex of it states a tangent, whoever made it.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/geometry/cluster_lod.h>

#include <span>

namespace engine::renderer {

// `renderer.material.scene_tangents` (false). Read once, when a scene is loaded, into
// `PlacementMeshOptions::tangents`, which the GPU scene, the tiles' meshes and the pipelines then
// follow, so a switch turned after a load changes nothing until the next one.
bool scene_tangents_tunable() noexcept;

// The tangents a load keeps beside its merged geometry, in the merged vertex order.
struct SceneTangents {
  struct Run {
    u32 first_vertex = 0;  // of the merged scene
    u32 vertex_count = 0;  // 0: the mesh carries none
    u32 first_word = 0;    // of `words`
  };
  Vector<Run> runs;   // one a mesh of the scene, or empty when no mesh carries a tangent
  Vector<u32> words;  // `geometry::encode_tangent`, the carrying meshes' vertices one after another
};

// `mesh`'s tangent words, one a vertex, or empty when it carries none (no imported stream, or one
// that states only colours or a second UV set).
void take_tangent_words(const geometry::ClusterMesh& mesh, Vector<u32>& out);

// The scene's, from its meshes before the merge and the parts the merge made of them. Both merges
// append a mesh's vertices whole and in order, so a mesh's run starts at its part's first vertex.
void collect_scene_tangents(std::span<const geometry::ClusterLodMesh> meshes,
                            std::span<const geometry::ClusterMeshPart> parts, SceneTangents& out);

// The words of merged vertices [first_vertex, first_vertex + count), which lie in one mesh (a
// page's do), into `out`; zeros, "no tangent", for a mesh that carries none and once the words were
// given back.
void copy_tangent_words(const SceneTangents& tangents, u32 first_vertex, u32 count,
                        u32* out) noexcept;

// Gives the words' host memory back and keeps the runs, which say what the scene was made with.
// Returns the bytes.
u64 release_tangent_words(SceneTangents& tangents);

// Where the GPU scene put them: byte offsets into its `attributes` buffer, past the attributes
// (gpu_scene_tangents.cpp). All zero with the switch off, and with no mesh to carry one.
struct TangentLayout {
  bool on = false;   // the scene was loaded with the switch on, so its pipelines read the head
  u64 runs_at = 0;   // gfx::TangentRun[], one a scene mesh, ring slots and the mesh room's included
  u64 words_at = 0;  // the load's words, or under streaming the page pool's, a word a pool vertex
  u64 room_at = 0;   // the mesh room's, a word a vertex of its arena; 0 without a room
};

}  // namespace engine::renderer

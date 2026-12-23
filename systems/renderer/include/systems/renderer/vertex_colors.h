#pragma once

// **A mesh's vertex colour, on the renderer's side** (roadmap R244; docs/subsystems/renderer.md, "A
// mesh's vertex colour"): the switch, the colours a load collects from the meshes that carry one,
// the buffer the GPU scene uploads them in, and the specialization constant they set. The table's
// layout and the reason for it are domain/gfx/vertex_color.h's.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/gfx/device.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/resources.h>
#include <domain/gfx/vertex_color.h>

#include <span>
#include <string>

namespace engine::renderer {

// `renderer.material.vertex_color` (false). Read once, when a scene is loaded; everything after
// follows what the scene holds and not the switch, so a switch turned after a load changes nothing
// until the next one.
bool vertex_color_tunable() noexcept;

// What a load collected (`SceneData::vertex_colors`). Both empty: no table is uploaded and no
// pipeline takes the constant, which is every scene with the switch off, every streamed scene and
// every scene none of whose meshes states a colour.
struct SceneVertexColors {
  Vector<gfx::VertexColorRun> runs;  // one a mesh of the scene, or none at all
  Vector<u32> colors;                // RGBA8, the meshes' own runs one after another
  bool any() const noexcept { return !runs.empty(); }
};

// The colours of `meshes`, which `parts` places in `merged`. A mesh whose every vertex is white in
// RGB carries none (alpha is not read, and the importer writes white where a primitive states no
// colour). Where the merge kept the imported stream (a scene of one mesh) a run points into it and
// nothing is copied; where it dropped it (several) the coloured meshes' colours are copied out,
// four bytes a vertex. Fills nothing when no mesh is coloured.
void collect_vertex_colors(std::span<const geometry::ClusterLodMesh> meshes,
                           std::span<const geometry::ClusterMeshPart> parts,
                           const geometry::ClusterMesh& merged, SceneVertexColors& out);

// The words behind the imported stream: the count, the runs, the colours. Empty with no colour.
void vertex_color_table(const SceneVertexColors& colors, Vector<u32>& words);

// Uploads `mesh`'s imported stream and, behind it, `colors`' table, and says in `extra_vertices`
// how many vertices the stream covers. With no colour this is the stream alone, or nothing at all.
bool upload_vertex_streams(const gfx::Device& device, const geometry::ClusterMesh& mesh,
                           const SceneVertexColors& colors, gfx::BufferUsage usage,
                           gfx::BufferResource& out, u32& extra_vertices, std::string* error);

// Sets `gfx::k_spec_scene_vertex_color` on `spec` where the scene holds a table, and leaves `spec`
// as it was otherwise.
void vertex_color_specialize(gfx::Specialization& spec, bool table) noexcept;

}  // namespace engine::renderer

#include <foundation/tunables/tunables.h>
#include <systems/renderer/tangent_runs.h>

#include <cstring>

namespace engine::renderer {

namespace {

tunables::Bool scene_tangents{
    "renderer.material.scene_tangents", false,
    "An imported mesh's own tangents (glTF TANGENT) are drawn in a scene of several meshes, on a "
    "mesh that arrives with a tile and in a streamed scene, as they are for one mesh read whole; "
    "off, those derive the frame from the triangle's UVs. 4 bytes a vertex of the meshes that "
    "carry them, and of a mesh room's whole arena. Read when a scene is loaded (renderer.md, An "
    "imported asset's own vertex streams; R204)"};

bool carries_tangents(const geometry::ClusterMesh& mesh) noexcept {
  if (mesh.extra.empty() || mesh.extra.size() != mesh.vertices.size()) return false;
  for (const geometry::VertexExtra& vertex : mesh.extra) {
    if (vertex.tangent != 0) return true;
  }
  return false;
}

}  // namespace

bool scene_tangents_tunable() noexcept { return scene_tangents.get(); }

void take_tangent_words(const geometry::ClusterMesh& mesh, Vector<u32>& out) {
  out.clear();
  if (!carries_tangents(mesh)) return;
  out.reserve(mesh.extra.size());
  for (const geometry::VertexExtra& vertex : mesh.extra)
    out.push_back(vertex.tangent);
}

void collect_scene_tangents(std::span<const geometry::ClusterLodMesh> meshes,
                            std::span<const geometry::ClusterMeshPart> parts, SceneTangents& out) {
  out = SceneTangents{};
  if (meshes.size() != parts.size()) return;
  // Counted first, so a scene none of whose meshes carries a tangent allocates nothing, and the
  // words are reserved at their size.
  Vector<u8> carries(static_cast<u32>(meshes.size()), u8{0});
  u32 words = 0;
  for (u32 m = 0; m < carries.size(); ++m) {
    if (!carries_tangents(meshes[m].mesh)) continue;
    carries[m] = 1;
    words += meshes[m].mesh.extra.size();
  }
  if (words == 0) return;
  out.runs.resize(carries.size());
  out.words.reserve(words);
  for (u32 m = 0; m < carries.size(); ++m) {
    if (carries[m] == 0) continue;
    SceneTangents::Run& run = out.runs[m];
    run.first_vertex = parts[m].first_vertex;
    run.vertex_count = meshes[m].mesh.extra.size();
    run.first_word = out.words.size();
    for (const geometry::VertexExtra& vertex : meshes[m].mesh.extra)
      out.words.push_back(vertex.tangent);
  }
}

void copy_tangent_words(const SceneTangents& tangents, u32 first_vertex, u32 count,
                        u32* out) noexcept {
  if (count == 0) return;
  const usize bytes = static_cast<usize>(count) * sizeof(u32);
  if (!tangents.words.empty()) {
    for (const SceneTangents::Run& run : tangents.runs) {
      if (first_vertex < run.first_vertex) continue;
      const u32 at = first_vertex - run.first_vertex;
      if (at >= run.vertex_count || count > run.vertex_count - at) continue;
      std::memcpy(out, tangents.words.data() + run.first_word + at, bytes);
      return;
    }
  }
  std::memset(out, 0, bytes);
}

u64 release_tangent_words(SceneTangents& tangents) {
  const u64 bytes = u64{tangents.words.capacity()} * sizeof(u32);
  tangents.words.clear();
  tangents.words.shrink_to_fit();
  return bytes;
}

}  // namespace engine::renderer

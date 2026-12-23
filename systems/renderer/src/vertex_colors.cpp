#include "renderer_log.h"

#include <foundation/tunables/tunables.h>
#include <systems/renderer/vertex_colors.h>

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <limits>

namespace engine::renderer {

namespace {

tunables::Bool vertex_color{
    "renderer.material.vertex_color", false,
    "An imported mesh's vertex colour (glTF's COLOR_0) multiplies its material's base colour. Read "
    "when a scene is loaded; a streamed scene draws without (renderer.md, A mesh's vertex colour; "
    "R244)"};

constexpr u32 k_stream_words = sizeof(geometry::VertexExtra) / sizeof(u32);
constexpr u32 k_color_word = offsetof(geometry::VertexExtra, color) / sizeof(u32);
constexpr u32 k_run_words = sizeof(gfx::VertexColorRun) / sizeof(u32);
static_assert(k_stream_words == 3 && k_color_word == 2 && k_run_words == 4,
              "material.slang's vertex_color_tint reads these places");

constexpr u32 k_rgb = 0x00ffffffu;

bool carries_color(const geometry::ClusterMesh& mesh) {
  if (mesh.extra.empty() || mesh.extra.size() != mesh.vertices.size()) return false;
  return std::any_of(mesh.extra.begin(), mesh.extra.end(), [](const geometry::VertexExtra& v) {
    return (v.color & k_rgb) != k_rgb;
  });
}

}  // namespace

bool vertex_color_tunable() noexcept { return vertex_color.get(); }

void collect_vertex_colors(std::span<const geometry::ClusterLodMesh> meshes,
                           std::span<const geometry::ClusterMeshPart> parts,
                           const geometry::ClusterMesh& merged, SceneVertexColors& out) {
  out = SceneVertexColors{};
  if (meshes.size() != parts.size()) return;
  const u32 count = static_cast<u32>(meshes.size());
  u32 colored = 0;
  u64 vertices = 0;
  Vector<u8> carries;
  carries.resize(count, u8{0});
  for (u32 m = 0; m < count; ++m) {
    if (!carries_color(meshes[m].mesh)) continue;
    carries[m] = 1;
    ++colored;
    vertices += meshes[m].mesh.extra.size();
  }
  if (colored == 0) return;
  // The merge kept the stream: the colours are already in the buffer the table goes behind.
  const bool in_stream = !merged.extra.empty();
  const u64 table = u64{merged.extra.size()} * k_stream_words;
  const u64 first_color = table + 1 + u64{count} * k_run_words;
  if (first_color + (in_stream ? u64{0} : vertices) > std::numeric_limits<u32>::max()) {
    ENGINE_LOG_WARN(log_renderer, "vertex colours not drawn: the table is past 32-bit words",
                    log::field("vertices", vertices));
    return;
  }
  out.runs.resize(count, gfx::VertexColorRun{});
  if (!in_stream) out.colors.reserve(static_cast<u32>(vertices));
  for (u32 m = 0; m < count; ++m) {
    if (carries[m] == 0) continue;
    const geometry::ClusterMesh& mesh = meshes[m].mesh;
    gfx::VertexColorRun& run = out.runs[m];
    run.first_vertex = parts[m].first_vertex;
    run.vertex_count = static_cast<u32>(mesh.extra.size());
    if (in_stream) {
      run.word = run.first_vertex * k_stream_words + k_color_word;
      run.stride = k_stream_words;
      continue;
    }
    run.word = static_cast<u32>(first_color) + static_cast<u32>(out.colors.size());
    run.stride = 1;
    for (const geometry::VertexExtra& v : mesh.extra)
      out.colors.push_back(v.color);
  }
  ENGINE_LOG_INFO(log_renderer, "vertex colours", log::field("meshes", colored),
                  log::field("of_meshes", count), log::field("vertices", vertices),
                  log::field("copied_bytes", u64{out.colors.size()} * sizeof(u32)));
}

void vertex_color_table(const SceneVertexColors& colors, Vector<u32>& words) {
  words.clear();
  if (!colors.any()) return;
  words.reserve(1 + colors.runs.size() * k_run_words + colors.colors.size());
  words.push_back(static_cast<u32>(colors.runs.size()));
  for (const gfx::VertexColorRun& run : colors.runs) {
    words.push_back(run.first_vertex);
    words.push_back(run.vertex_count);
    words.push_back(run.word);
    words.push_back(run.stride);
  }
  words.append(std::span<const u32>(colors.colors.data(), colors.colors.size()));
}

bool upload_vertex_streams(const gfx::Device& device, const geometry::ClusterMesh& mesh,
                           const SceneVertexColors& colors, gfx::BufferUsage usage,
                           gfx::BufferResource& out, u32& extra_vertices, std::string* error) {
  extra_vertices = static_cast<u32>(mesh.extra.size());
  const u64 stream_bytes = u64{extra_vertices} * sizeof(geometry::VertexExtra);
  if (!colors.any()) {
    return extra_vertices == 0 ||
           gfx::upload_buffer(device, mesh.extra.data(), stream_bytes, usage, out, error);
  }
  Vector<u32> table;
  vertex_color_table(colors, table);
  if (extra_vertices == 0) {
    return gfx::upload_buffer(device, table.data(), u64{table.size()} * sizeof(u32), usage, out,
                              error);
  }
  // One mesh, whose table is five words: the two side by side for the length of the upload.
  Vector<u32> words;
  words.resize(extra_vertices * k_stream_words + table.size());
  std::memcpy(words.data(), mesh.extra.data(), stream_bytes);
  std::memcpy(words.data() + extra_vertices * k_stream_words, table.data(),
              u64{table.size()} * sizeof(u32));
  return gfx::upload_buffer(device, words.data(), u64{words.size()} * sizeof(u32), usage, out,
                            error);
}

void vertex_color_specialize(gfx::Specialization& spec, bool table) noexcept {
  if (table) spec.set(gfx::k_spec_scene_vertex_color, 1u);
}

}  // namespace engine::renderer

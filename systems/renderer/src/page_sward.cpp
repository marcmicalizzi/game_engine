// The section 41 records of a streamed scene's pages (roadmap G313; page_sward.h;
// docs/subsystems/renderer.md, "A page carries its vertices' shade").
//
// **On the device they lie in the tail of the attributes buffer**, a record a pool vertex, past the
// pool's attributes. The pass that copies pages in already declares that buffer written and every
// pass that reads a surface declares it read, so the records are ordered with the vertices they
// belong to by the barriers the graph has. A buffer of their own would be an import and an access
// in each of those passes for bytes that arrive in the same copy.

#include <core/base/assert.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/page_sward.h>

#include <algorithm>
#include <utility>

namespace engine::renderer {

bool has_sward_records(std::span<const SourceMesh> sources) noexcept {
  for (const SourceMesh& mesh : sources)
    if (!mesh.sward_vertices.empty()) return true;
  return false;
}

void move_sward_records(std::span<const geometry::ClusterDesc> before,
                        std::span<const u32> source_of_cluster,
                        Vector<geometry::ClusterFileSwardVertex>& records) {
  if (records.empty()) return;
  Vector<geometry::ClusterFileSwardVertex> moved;
  moved.reserve(records.size());
  for (const u32 source : source_of_cluster) {
    const geometry::ClusterDesc& cluster = before[source];
    for (u32 v = 0; v < cluster.vertex_count; ++v)
      moved.push_back(records[cluster.vertex_offset + v]);
  }
  // The layout refuses a mesh whose clusters do not tile its vertices, so none is lost.
  ENGINE_ASSERT(moved.size() == records.size(), "a vertex's record was lost in the page layout");
  records = std::move(moved);
}

void copy_sward_records(std::span<const geometry::ClusterMeshPart> parts,
                        std::span<const SourceMesh> sources, u32 first_vertex, u32 count,
                        geometry::ClusterFileSwardVertex* out) noexcept {
  const u32 meshes = static_cast<u32>(std::min(parts.size(), sources.size()));
  // The last mesh that starts at or before the first vertex: the one that holds it, since a mesh
  // with no vertices shares its start with the next.
  u32 low = 0;
  u32 high = meshes;
  while (low < high) {
    const u32 middle = low + (high - low) / 2;
    if (parts[middle].first_vertex <= first_vertex) {
      low = middle + 1;
    } else {
      high = middle;
    }
  }
  const geometry::ClusterFileSwardVertex neutral{};
  const u64 end = u64{first_vertex} + count;
  u64 at = first_vertex;
  for (u32 m = low != 0 ? low - 1 : 0; m < meshes && parts[m].first_vertex < end; ++m) {
    const Vector<geometry::ClusterFileSwardVertex>& kept = sources[m].sward_vertices;
    const u64 base = parts[m].first_vertex;
    const u64 stop = std::min(end, base + kept.size());
    for (; at < base; ++at)
      out[at - first_vertex] = neutral;
    for (; at < stop; ++at)
      out[at - first_vertex] = kept[static_cast<u32>(at - base)];
  }
  for (; at < end; ++at)
    out[at - first_vertex] = neutral;
}

void stage_page_sward(const SceneData& data, u32 page, u64 at, u8* dst) noexcept {
  if (at == 0) return;
  const geometry::ClusterPageDesc& desc = data.pages.pages[page];
  copy_sward_records(
      std::span<const geometry::ClusterMeshPart>(data.parts.data(), data.parts.size()),
      std::span<const SourceMesh>(data.sources.data(), data.sources.size()), desc.first_vertex,
      desc.vertex_count, reinterpret_cast<geometry::ClusterFileSwardVertex*>(dst + at));
}

// The attributes buffer's size with the page pool's records past its `attribute_bytes`; the bytes
// it was given for a scene held whole, and for one whose load kept no record. Called before the
// first `page_stage_layout`, which gives a page its block by what this sets.
u64 GpuScene::lay_out_page_sward(u64 attribute_bytes) noexcept {
  page_sward_at_ = 0;
  if (!streamed_ || !has_sward_records(std::span<const SourceMesh>(data_->sources.data(),
                                                                   data_->sources.size()))) {
    return attribute_bytes;
  }
  ENGINE_ASSERT(attribute_bytes != 0, "a page pool has a slot, and a slot has vertices");
  page_sward_at_ = (attribute_bytes + 15) & ~u64{15};
  return page_sward_at_ +
         u64{page_slots_} * slot_vertices_ * sizeof(geometry::ClusterFileSwardVertex);
}

u64 GpuScene::sward_shade() const noexcept {
  return page_sward_at_ != 0 ? attributes.address + page_sward_at_ : sward_shade_.address;
}

u32 GpuScene::sward_shade_vertices() const noexcept {
  if (page_sward_at_ != 0) return page_slots_ * slot_vertices_;
  return static_cast<u32>(sward_shade_.size / sizeof(geometry::ClusterFileSwardVertex));
}

}  // namespace engine::renderer

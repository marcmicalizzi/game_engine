#include <core/base/assert.h>
#include <core/math/math.h>
#include <domain/geometry/cluster_lod.h>

#include <pending_copies.h>

namespace engine::renderer {

namespace {

struct Bytes {
  gfx::BufferHandle buffer;
  u64 begin = 0;
  u64 end = 0;
};

Bytes bytes_of(const gfx::BufferResource& buffer, const GivenBack::Run& run, u64 stride) noexcept {
  return Bytes{buffer.buffer, run.first * stride, (run.first + run.count) * stride};
}

bool lands_in(const GpuScene::TerrainUpdate::GeometryCopy& copy, const Bytes& bytes) noexcept {
  if (copy.dst != bytes.buffer) return false;
  const u64 begin = copy.region.dst_offset;
  const u64 end = begin + copy.region.size;
  const bool inside = begin >= bytes.begin && end <= bytes.end;
  ENGINE_ASSERT(inside || end <= bytes.begin || begin >= bytes.end,
                "a pending copy lands wholly in a range given back or wholly outside it");
  return inside;
}

}  // namespace

u32 drop_pending_copies(PendingGeometry& pending, const GpuScene& scene,
                        const GivenBack& given) noexcept {
  const Bytes clusters = bytes_of(scene.clusters, given.clusters, sizeof(geometry::ClusterDesc));
  const Bytes materials = bytes_of(scene.materials, given.materials, sizeof(gfx::ResolveMaterial));
  // A tile's and a mesh's first copy is its clusters', and a texture's swap copies material records
  // alone, so nothing that lands in the range is ahead of the first copy found here.
  const u32 count = pending.size();
  u32 at = 0;
  while (at < count && !lands_in(pending[at], clusters) && !lands_in(pending[at], materials))
    ++at;
  if (at == count) return 0;
  const Bytes streams[] = {
      clusters,
      materials,
      bytes_of(scene.lods, given.clusters, sizeof(geometry::ClusterLodDesc)),
      bytes_of(scene.cluster_materials, given.clusters, sizeof(u32)),
      bytes_of(scene.quantized, given.vertices, 3 * sizeof(u16)),
      bytes_of(scene.attributes, given.vertices, sizeof(geometry::VertexAttributes)),
      bytes_of(scene.vertices, given.vertices, sizeof(Vec3)),
      bytes_of(scene.triangles, given.triangles, sizeof(u32)),
      bytes_of(scene.indices8, given.triangles, 3),
  };
  u32 kept = at;
  for (; at < count; ++at) {
    bool stale = false;
    for (const Bytes& stream : streams)
      stale = stale || lands_in(pending[at], stream);
    if (!stale) pending[kept++] = pending[at];
  }
  pending.resize(kept);
  return count - kept;
}

}  // namespace engine::renderer

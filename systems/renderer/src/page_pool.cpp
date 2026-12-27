#include <core/containers/vector.h>
#include <core/math/math.h>
#include <domain/geometry/cluster.h>
#include <systems/renderer/page_pool.h>

#include <algorithm>

namespace engine::renderer {

u64 pool_payload_bytes(u64 vertices, u64 triangles, bool ray_tracing) noexcept {
  u64 vertex = 3 * sizeof(u16) + sizeof(geometry::VertexAttributes);
  u64 triangle = sizeof(u32);
  if (ray_tracing) {
    vertex += sizeof(Vec3);
    triangle += 3;
  }
  return vertices * vertex + triangles * triangle;
}

PagePoolPlan plan_page_pool(std::span<const geometry::ClusterPageDesc> pages, u64 budget_bytes) {
  PagePoolPlan out;
  const u32 count = static_cast<u32>(pages.size());
  Vector<u32> sizes(count);
  for (u32 p = 0; p < count; ++p) {
    const geometry::ClusterPageDesc& desc = pages[p];
    sizes[p] = desc.bytes;
    out.page_bytes += desc.bytes;
    out.vertices += desc.vertex_count;
    out.triangles += desc.triangle_count;
    out.slot_vertices = std::max(out.slot_vertices, desc.vertex_count);
    out.slot_triangles = std::max(out.slot_triangles, desc.triangle_count);
    out.roots += (desc.flags & geometry::k_page_root) != 0 ? 1u : 0u;
  }
  out.budget_bytes =
      budget_bytes == 0 || budget_bytes > out.page_bytes ? out.page_bytes : budget_bytes;
  std::sort(sizes.begin(), sizes.end());
  u64 spent = 0;
  for (u32 p = 0; p < count && spent + sizes[p] <= out.budget_bytes; ++p) {
    spent += sizes[p];
    ++out.slots;
  }
  out.slots = std::min(std::max({out.slots, out.roots, 1u}), count);
  return out;
}

}  // namespace engine::renderer

// A chunk as triangles: the solid's own surface carried over, and the break's given its own.

#include "solid.h"

#include <domain/fracture/fracture.h>

namespace engine::fracture {

namespace {

// The polygon's normal in the solid's space, from its exact corners.
Vec3 polygon_normal(const Fracture& f, const ChunkFace& face) noexcept {
  const u32* const ring = f.loops.data() + face.first;
  const Vec3i& a = f.lattice[ring[0]];
  f64 sum[3] = {};
  for (u32 k = 1; k + 1 < face.count; ++k) {
    const Plane p = [&] {
      const Vec3i u = f.lattice[ring[k]] - a;
      const Vec3i v = f.lattice[ring[k + 1]] - a;
      return Plane{i64{u.y} * v.z - i64{u.z} * v.y, i64{u.z} * v.x - i64{u.x} * v.z,
                   i64{u.x} * v.y - i64{u.y} * v.x, 0};
    }();
    sum[0] += static_cast<f64>(p.a);
    sum[1] += static_cast<f64>(p.b);
    sum[2] += static_cast<f64>(p.c);
  }
  const f64 size = std::sqrt(sum[0] * sum[0] + sum[1] * sum[1] + sum[2] * sum[2]);
  if (!(size > 0.0)) return Vec3{0.0f, 1.0f, 0.0f};
  Vec3 out;
  for (usize k = 0; k < 3; ++k)
    out[k] = static_cast<f32>(
        (f.frame[0][k] * sum[0] + f.frame[1][k] * sum[1] + f.frame[2][k] * sum[2]) / size);
  return out;
}

// Two axes in the plane, from whichever of the solid's axes stands most across it, so faces that
// look the same way carry one map.
void plane_axes(const Vec3& normal, Vec3& u, Vec3& v) noexcept {
  const f32 ax = std::fabs(normal.x);
  const f32 ay = std::fabs(normal.y);
  const f32 az = std::fabs(normal.z);
  Vec3 across{0.0f, 1.0f, 0.0f};
  if (ay >= ax && ay >= az) across = Vec3{0.0f, 0.0f, 1.0f};
  u = normalize(cross(across, normal));
  v = cross(normal, u);
}

}  // namespace

void append_chunk_mesh(const Fracture& fracture, u32 chunk, const SolidSource& source,
                       const InteriorSurface& interior, bool surface_only, ChunkMesh& out) {
  const Chunk& piece = fracture.chunks[chunk];
  const f32 per_metre = interior.metres_per_uv > 0.0f ? 1.0f / interior.metres_per_uv : 1.0f;
  for (u32 f = piece.first_face; f < piece.first_face + piece.face_count; ++f) {
    const ChunkFace& face = fracture.faces[f];
    const bool inside = (face.flags & k_face_interior) != 0;
    if (inside && surface_only) continue;
    const u32* const ring = fracture.loops.data() + face.first;
    const u32 base = out.positions.size();
    const Vec3 flat = inside ? polygon_normal(fracture, face) : fracture.facets[face.other].normal;
    Vec3 u;
    Vec3 v;
    plane_axes(flat, u, v);
    // An interior face has no source triangle; the first stands in and is not read.
    const u32 triangle = inside ? 0u : fracture.facets[face.other].source_triangle;
    const SurfaceMap map(source, triangle);
    for (u32 k = 0; k < face.count; ++k) {
      const Vec3 p = fracture.positions[ring[k]];
      Vec3 normal = flat;
      Vec2 uv{dot(p, u) * per_metre, dot(p, v) * per_metre};
      if (!inside && (!source.normals.empty() || !source.uvs.empty())) {
        f64 w[3] = {};
        map.weights(p, w);
        if (!source.normals.empty()) normal = map.normal(source, w);
        if (!source.uvs.empty()) uv = map.uv(source, w);
      }
      out.positions.push_back(p);
      out.normals.push_back(normal);
      out.uvs.push_back(uv);
    }
    const u32 material = inside ? interior.material
                         : source.triangle_materials.empty()
                             ? 0u
                             : source.triangle_materials[triangle];
    for (u32 k = 1; k + 1 < face.count; ++k) {
      out.indices.push_back(base);
      out.indices.push_back(base + k);
      out.indices.push_back(base + k + 1);
      out.triangle_materials.push_back(material);
      out.triangle_interior.push_back(static_cast<u8>(inside));
    }
  }
}

}  // namespace engine::fracture

#pragma once

// A triangle mesh as a surface to ask questions of (docs/subsystems/geometry.md, "A mesh as a
// surface"): the weld of coincident vertices, the face and welded normals, a BVH for the closest
// point and for whether a segment is blocked, and the **openness** of a point — the share of the
// sky it sees within a radius.
//
// It was the cover capability's (`domain/cover/host.h`, G78) until G335, when the shape masks
// (shape_masks.h) became its second reader. It moved here, down, because `cover` is a capability
// a build may leave out and nothing that must always build may link one (ADR-0027), while `cover`
// already links `geometry`; `cover` keeps its host's own fields and its names over these.
//
// **Deterministic**: f64 arithmetic with IEEE `+ - * /` and `sqrt` and the deterministic sines
// (core/math/deterministic.h), the BVH split by a total order (centroid, then index), every query
// visiting children in a fixed order and breaking ties by the lower triangle, so the same mesh
// gives the same bytes on every toolchain. The cover's committed container hashes rest on it: the
// operations and their order are part of this file's contract.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/math.h>

#include <limits>
#include <span>
#include <string>

namespace engine::geometry {

struct P3 {
  f64 x = 0.0;
  f64 y = 0.0;
  f64 z = 0.0;
};
inline P3 operator+(P3 a, P3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline P3 operator-(P3 a, P3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline P3 operator*(P3 a, f64 s) { return {a.x * s, a.y * s, a.z * s}; }
inline f64 dot(P3 a, P3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline P3 cross(P3 a, P3 b) {
  return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
f64 length_of(P3 a);
P3 normalized(P3 a);  // (0, 1, 0) for a zero vector

// The mesh, welded and measured.
struct MeshSurface {
  Vector<P3> positions;          // the vertices as given, widened to f64
  Vector<u32> indices;           // three per triangle, into `positions`
  Vector<u32> weld;              // per vertex: its welded vertex, numbered in position order
  u32 welded = 0;                // welded vertices
  Vector<P3> face_normal;        // per triangle, unit (a degenerate triangle's is +y)
  Vector<f64> face_area;         // per triangle
  Vector<P3> welded_normal;      // per welded vertex, area-weighted
  Vector<u32> adjacency_offset;  // CSR over welded vertices: `welded + 1` offsets
  Vector<u32> adjacency;         // each welded vertex's neighbours, ascending
  P3 lo;
  P3 hi;
  u32 triangle_count() const noexcept { return indices.size() / 3u; }
  P3 corner(u32 triangle, u32 k) const noexcept { return positions[indices[triangle * 3u + k]]; }
  P3 centroid(u32 triangle) const noexcept;
};

// Fills `out` from positions and an index list (a trailing partial triangle is dropped). False,
// with a sentence whose subject is `subject` ("the host", "the mesh"), for a mesh with no
// triangles or an index past its vertices.
bool make_mesh_surface(std::span<const Vec3> positions, std::span<const u32> indices,
                       const char* subject, MeshSurface& out, std::string& error);

struct SurfaceHit {
  P3 point;
  P3 normal;  // the triangle's
  u32 triangle = 0;
  f64 distance = 0.0;
};

// The BVH keeps a pointer to the surface it was built over, which must outlive it and stay put.
class SurfaceBvh {
 public:
  void build(const MeshSurface& surface);

  // The closest point of the surface to `p` within `max_distance` (strictly closer), over every
  // triangle or, when `allowed` is not empty (one byte per triangle), over the triangles whose
  // byte is not zero. False when none is that close.
  bool closest(P3 p, f64 max_distance, std::span<const u8> allowed, SurfaceHit& out) const;
  // Whether the segment from `origin` along the unit `direction` for `length` hits a triangle.
  bool occluded(P3 origin, P3 direction, f64 length) const;

  u32 node_count() const noexcept { return nodes_.size(); }

 private:
  struct Node {
    P3 lo;
    P3 hi;
    u32 first = 0;  // a leaf's first entry of `order_`, or an inner node's left child
    u32 count = 0;  // a leaf's triangles; 0 for an inner node (whose right child is left + 1)
  };
  const MeshSurface* surface_ = nullptr;
  Vector<Node> nodes_;
  Vector<u32> order_;
};

// ---- openness (geometry.md, "Openness") --------------------------------------------------------

// The fixed set of directions openness is measured over: a Fibonacci lattice of `rays` unit
// vectors on the sphere (at least 4), the same for every point of every mesh.
void openness_directions(u32 rays, Vector<P3>& out);

// How far off its face a point is lifted before its rays leave: past the ray test's own epsilon
// and growing with the mesh, metres.
f64 openness_lift(const MeshSurface& surface);

// No ground plane: a mesh by itself, with nothing under it.
inline constexpr f64 k_no_ground = -std::numeric_limits<f64>::infinity();

// The cosine-weighted share of the hemisphere about the unit `normal` that nothing hides within
// `radius` metres of `origin` (already lifted off its face), over `directions`: 1 is open, 0 is
// the bottom of a deep crevice. A level ground at `ground_y` hides as the mesh does.
f64 openness_at(const SurfaceBvh& bvh, std::span<const P3> directions, P3 origin, P3 normal,
                f64 radius, f64 ground_y = k_no_ground);

}  // namespace engine::geometry

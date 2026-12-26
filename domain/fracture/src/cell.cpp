#include "cell.h"

#include <cmath>
#include <utility>

namespace engine::fracture {

namespace {

// Relative to |a| + |b| + |c|: beyond it the f64 side is certain. The corner's f64 coordinates are
// within 2^17 * 2^-50 of the exact ones, and the sum's own rounding is under 8 * 2^17 * 2^-53, both
// per unit of that weight, so the error is under 2^-32 of it; sixteen times that is asked.
constexpr f64 k_certain = 1.0 / 268435456.0;  // 2^-28

i32 exact_side(const Plane& p, const Corner& v) noexcept {
  return sign_of(v.x * p.a + v.y * p.b + v.z * p.c - v.w * p.d);
}

// The point three planes share. False when they share a line or none.
bool intersect(const Plane& p, const Plane& q, const Plane& r, Corner& out) noexcept {
  out.w = determinant(p.a, p.b, p.c, q.a, q.b, q.c, r.a, r.b, r.c);
  const i32 s = sign_of(out.w);
  if (s == 0) return false;
  out.x = determinant(p.d, p.b, p.c, q.d, q.b, q.c, r.d, r.b, r.c);
  out.y = determinant(p.a, p.d, p.c, q.a, q.d, q.c, r.a, r.d, r.c);
  out.z = determinant(p.a, p.b, p.d, q.a, q.b, q.d, r.a, r.b, r.d);
  if (s < 0) {
    out.x = negated(out.x);
    out.y = negated(out.y);
    out.z = negated(out.z);
    out.w = negated(out.w);
  }
  return true;
}

void push_corner(ConvexCell& cell, const Corner& corner) {
  const f64 w = to_f64(corner.w);
  cell.x.push_back(to_f64(corner.x) / w);
  cell.y.push_back(to_f64(corner.y) / w);
  cell.z.push_back(to_f64(corner.z) / w);
  cell.corners.push_back(corner);
}

void clear(ConvexCell& cell) noexcept {
  cell.x.clear();
  cell.y.clear();
  cell.z.clear();
  cell.corners.clear();
  cell.faces.clear();
  cell.planes.clear();
  cell.loop.clear();
}

}  // namespace

void ConvexCell::reset_box() {
  clear(*this);
  for (u32 i = 0; i < 8; ++i) {
    push_corner(*this, Corner{to_wide((i & 1u) != 0 ? k_grid_half : -k_grid_half),
                              to_wide((i & 2u) != 0 ? k_grid_half : -k_grid_half),
                              to_wide((i & 4u) != 0 ? k_grid_half : -k_grid_half), to_wide(1)});
  }
  constexpr u32 k_loops[6][4] = {{1, 3, 7, 5}, {0, 4, 6, 2}, {2, 6, 7, 3},
                                 {0, 1, 5, 4}, {4, 5, 7, 6}, {0, 2, 3, 1}};
  constexpr i64 h = k_grid_half;
  const Plane sides[6] = {{1, 0, 0, h},  {-1, 0, 0, h}, {0, 1, 0, h},
                          {0, -1, 0, h}, {0, 0, 1, h},  {0, 0, -1, h}};
  for (u32 f = 0; f < 6; ++f) {
    faces.push_back(CellFace{f * 4, 4, k_box_label});
    planes.push_back(sides[f]);
    for (const u32 corner : k_loops[f])
      loop.push_back(corner);
  }
}

CutResult cut_cell(ConvexCell& cell, const Plane& plane, u32 label, CutScratch& scratch) {
  const u32 count = cell.corners.size();
  const f64 a = static_cast<f64>(plane.a);
  const f64 b = static_cast<f64>(plane.b);
  const f64 c = static_cast<f64>(plane.c);
  const f64 d = static_cast<f64>(plane.d);
  const f64 certain = (std::fabs(a) + std::fabs(b) + std::fabs(c)) * k_certain;

  // Sides. The f64 pass settles nearly all of them in memory order; what it cannot settle (a
  // corner on the plane, which a lattice of units makes by the hundred) is settled by integers.
  scratch.side.resize(count);
  bool any_out = false;
  bool any_in = false;
  for (u32 v = 0; v < count; ++v) {
    const f64 e = a * cell.x[v] + b * cell.y[v] + c * cell.z[v] - d;
    i32 s = e > certain ? 1 : (e < -certain ? -1 : 0);
    if (s == 0) s = exact_side(plane, cell.corners[v]);
    scratch.side[v] = static_cast<i8>(s);
    any_out = any_out || s > 0;
    any_in = any_in || s < 0;
  }
  if (!any_out) return CutResult::untouched;
  if (!any_in) return CutResult::emptied;

  ConvexCell& next = scratch.next;
  clear(next);
  scratch.crossings.clear();
  scratch.cap.clear();
  scratch.remap.resize(count);
  for (u32 v = 0; v < count; ++v) {
    if (scratch.side[v] > 0) continue;
    scratch.remap[v] = next.corners.size();
    next.x.push_back(cell.x[v]);
    next.y.push_back(cell.y[v]);
    next.z.push_back(cell.z[v]);
    next.corners.push_back(cell.corners[v]);
  }
  const u32 kept = next.corners.size();

  for (u32 f = 0; f < cell.faces.size(); ++f) {
    const CellFace face = cell.faces[f];
    const u32* const ring = cell.loop.data() + face.first;
    bool inside = false;
    for (u32 k = 0; k < face.count; ++k)
      inside = inside || scratch.side[ring[k]] < 0;
    if (!inside) continue;  // cut off, or lying on the plane by no more than an edge

    CellFace trimmed{next.loop.size(), 0, face.label};
    scratch.on_plane.clear();
    for (u32 k = 0; k < face.count; ++k) {
      const u32 u = ring[k];
      const u32 v = ring[k + 1 == face.count ? 0 : k + 1];
      const i32 su = scratch.side[u];
      const i32 sv = scratch.side[v];
      if (su <= 0) {
        next.loop.push_back(scratch.remap[u]);
        scratch.on_plane.push_back(static_cast<u8>(su == 0));
      }
      if (su * sv >= 0) continue;
      // The edge is cut strictly between its ends: one new corner, shared with the face across it.
      const u32 low = u < v ? u : v;
      const u32 high = u < v ? v : u;
      u32 at = 0;
      while (at < scratch.crossings.size() &&
             (scratch.crossings[at].low != low || scratch.crossings[at].high != high))
        ++at;
      if (at == scratch.crossings.size()) {
        scratch.crossings.push_back(CutScratch::Crossing{low, high, f, f, false});
      } else {
        scratch.crossings[at].face_b = f;
        scratch.crossings[at].shared = true;
      }
      next.loop.push_back(kept + at);
      scratch.on_plane.push_back(u8{1});
    }
    trimmed.count = next.loop.size() - trimmed.first;

    // A convex face meets the plane in one segment at most; reversed, it is an edge of the cap.
    const u32* const emitted = next.loop.data() + trimmed.first;
    for (u32 k = 0; k < trimmed.count; ++k) {
      const u32 after = k + 1 == trimmed.count ? 0 : k + 1;
      if (scratch.on_plane[k] != 0 && scratch.on_plane[after] != 0)
        scratch.cap.push_back(CutScratch::Edge{emitted[after], emitted[k]});
    }
    next.faces.push_back(trimmed);
    next.planes.push_back(cell.planes[f]);
  }

  for (const CutScratch::Crossing& crossing : scratch.crossings) {
    Corner corner;
    if (!crossing.shared ||
        !intersect(cell.planes[crossing.face_a], cell.planes[crossing.face_b], plane, corner))
      return CutResult::broken;
    push_corner(next, corner);
  }

  // The cap, by chaining its edges into the one ring they make.
  const u32 edges = scratch.cap.size();
  if (edges < 3) return CutResult::broken;
  const CellFace cap{next.loop.size(), edges, label};
  u32 at = scratch.cap[0].from;
  for (u32 k = 0; k < edges; ++k) {
    next.loop.push_back(at);
    u32 e = 0;
    while (e < edges && scratch.cap[e].from != at)
      ++e;
    if (e == edges) return CutResult::broken;
    at = scratch.cap[e].to;
  }
  if (at != scratch.cap[0].from) return CutResult::broken;
  next.faces.push_back(cap);
  next.planes.push_back(plane);
  std::swap(cell, next);
  return CutResult::cut;
}

Vec3i lattice_point(const Corner& corner) noexcept {
  return Vec3i{round_eighths(corner.x, corner.w), round_eighths(corner.y, corner.w),
               round_eighths(corner.z, corner.w)};
}

}  // namespace engine::fracture

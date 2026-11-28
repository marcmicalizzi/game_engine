// A water body's polygon of any shape, meshed (water.h, `build_polygon_mesh`; docs/subsystems/
// water.md, "A polygon of any shape"; roadmap W188): the lattice at the body's spacing, a cell the
// polygon's boundary does not cross whole or absent, and a cell it crosses clipped to it exactly.
//
// **Why not the rings, and why not ear clipping alone.** Rings to a fan need every edge seen from
// one centre (a star); a harbour's slips and piers are not. Ear clipping the outline alone draws
// long thin triangles across the water, which the depth's interpolation, the waves' lift and the
// LOD DAG all see. The lattice keeps the inside regular, as the fill's mesher does, and the clip
// keeps the edge the polygon's own, which marching squares over a distance would round off at
// every corner.
//
// **How a crossed cell is cut.** The boundary is walked once, edge by edge: each polygon point,
// then each crossing of a lattice line in order along the edge (a crossing of a node, both lines at
// once or one line with its other coordinate rounding onto the other, is that node, and stands for
// the edge's crossing of both its lines; a polygon point between two visits of one node goes).
// Every point is made once, so the two cells a crossing divides share it. The
// boundary between two consecutive points lies in one cell, and a run of it in one cell is a chain,
// entering and leaving through the cell's sides. A cell's pieces are its chains joined round its
// sides counter-clockwise — from where one chain leaves to where the next enters, the corners in
// between included (Weiler and Atherton's walk, against a rectangle, where it is exact) — and each
// piece is ear-clipped. The lattice is placed so that no point of the polygon lies on a line, and a
// crossing on two lines is a node with the edge's other crossing there dropped, so no chain runs
// along a side from a node to a point that is not one (from node to node only where an edge lies
// within f32's rounding of a line for a cell or more). Everything is f64 + - * / on the f32 points
// and the f32 lines, in a fixed order: the same bytes at any job count and on every toolchain.
#include <systems/water/water.h>

#include <algorithm>
#include <cmath>

namespace engine::water {

namespace {

constexpr u32 k_none = 0xffffffffu;
constexpr u32 k_dropped = 0xfffffffeu;  // a crossing its edge's node stands for
// The lattice's nodes at most (16 MB of vertex slots): a polygon whose box would pass it at the
// asked spacing grows the spacing first, as a fill's lattice does.
constexpr u64 k_max_nodes = 2048ull * 2048ull;

// An f32 widened to f64, said where it happens (GCC and Clang warn on the implicit promotion).
constexpr f64 wide(f32 v) noexcept { return static_cast<f64>(v); }

f64 orient(f64 ax, f64 az, f64 bx, f64 bz, f64 cx, f64 cz) noexcept {
  return (bx - ax) * (cz - az) - (bz - az) * (cx - ax);
}

// The cell along one axis holding v: the largest i with lines[i] <= v, within [0, lines - 2].
u32 cell_along(const Vector<f32>& lines, f64 v) noexcept {
  u32 lo = 0, hi = lines.size() - 1;  // lines[lo] <= v < lines[hi] where it can be
  while (hi - lo > 1) {
    const u32 mid = (lo + hi) / 2;
    if (static_cast<f64>(lines[mid]) <= v)
      lo = mid;
    else
      hi = mid;
  }
  return lo;
}

// A point of the walked boundary: a polygon point (kind 0), a crossing of x line `line` (1), of z
// line `line` (2), or a lattice node (3, `line` its x line and `line2` its z line).
struct BoundaryPoint {
  Vec2 p{};
  u8 kind = 0;
  u32 line = 0;
  u32 line2 = 0;
};

struct Crossing {
  f64 t = 0.0;
  u8 kind = 0;
  u32 line = 0;
  f64 other = 0.0;  // the crossing's other coordinate
};

struct Chain {
  u32 cell = 0;
  u32 first = 0;  // into the chain points
  u32 count = 0;
};

// Ear-clips a counter-clockwise piece (`pts` positions, `keys` its vertices), emitting triangles;
// collinear runs are kept as corners of the ears beside them, and a piece that can find no ear
// (degenerate in f64) is fanned from its first point.
template <typename Emit>
void ear_clip(const Vector<Vec2>& pts, const Vector<u32>& keys, Vector<u32>& ring, Emit emit) {
  ring.clear();
  for (u32 i = 0; i < pts.size(); ++i) {
    if (!ring.empty() && pts[ring.back()].x == pts[i].x && pts[ring.back()].y == pts[i].y) continue;
    ring.push_back(i);
  }
  while (ring.size() > 1 && pts[ring.front()].x == pts[ring.back()].x &&
         pts[ring.front()].y == pts[ring.back()].y)
    ring.pop_back();
  const auto at = [&](u32 k, f64& x, f64& z) {
    x = wide(pts[ring[k]].x);
    z = wide(pts[ring[k]].y);
  };
  while (ring.size() > 3) {
    const u32 m = ring.size();
    bool clipped = false;
    for (u32 k = 0; k < m && !clipped; ++k) {
      const u32 kp = (k + m - 1) % m, kn = (k + 1) % m;
      f64 ax, az, bx, bz, cx, cz;
      at(kp, ax, az);
      at(k, bx, bz);
      at(kn, cx, cz);
      if (!(orient(ax, az, bx, bz, cx, cz) > 0.0)) continue;
      bool blocked = false;
      for (u32 q = 0; q < m && !blocked; ++q) {
        if (q == kp || q == k || q == kn) continue;
        f64 qx, qz;
        at(q, qx, qz);
        if ((qx == ax && qz == az) || (qx == bx && qz == bz) || (qx == cx && qz == cz)) continue;
        blocked = orient(ax, az, bx, bz, qx, qz) >= 0.0 && orient(bx, bz, cx, cz, qx, qz) >= 0.0 &&
                  orient(cx, cz, ax, az, qx, qz) >= 0.0;
      }
      if (blocked) continue;
      emit(keys[ring[kp]], keys[ring[k]], keys[ring[kn]]);
      ring.erase(ring.begin() + k);
      clipped = true;
    }
    if (!clipped) {
      for (u32 k = 1; k + 1 < ring.size(); ++k)
        emit(keys[ring[0]], keys[ring[k]], keys[ring[k + 1]]);
      return;
    }
  }
  if (ring.size() == 3) {
    f64 ax, az, bx, bz, cx, cz;
    at(0, ax, az);
    at(1, bx, bz);
    at(2, cx, cz);
    if (orient(ax, az, bx, bz, cx, cz) > 0.0) emit(keys[ring[0]], keys[ring[1]], keys[ring[2]]);
  }
}

enum class Built : u8 { ok, too_large, no_lattice };

// One build at `spacing`: `too_large` when the lattice or the mesh would pass its budget,
// `no_lattice` when 64 placements of the lattice all met a point of the polygon.
Built build_at(const Body& body, const scene_gen::Ground& ground, f32 spacing, Mesh& out) {
  out = Mesh{};
  const Vector<Vec2>& poly = body.outline;
  const u32 n = poly.size();
  f64 lo_x = 1e300, lo_z = 1e300, hi_x = -1e300, hi_z = -1e300;
  for (const Vec2& p : poly) {
    lo_x = std::min(lo_x, static_cast<f64>(p.x));
    hi_x = std::max(hi_x, static_cast<f64>(p.x));
    lo_z = std::min(lo_z, static_cast<f64>(p.y));
    hi_z = std::max(hi_z, static_cast<f64>(p.y));
  }
  const f64 s = static_cast<f64>(spacing);
  // The lattice's lines, placed so that no point of the polygon is on one: from a fraction of a
  // cell below the box, the fraction stepped by the golden ratio until no point meets a line.
  Vector<f32> lx, lz;
  const auto lay = [&](f64 lo, f64 hi, f64 frac, Vector<f32>& lines) {
    lines.clear();
    const f64 o = lo - frac * s;
    u32 count = static_cast<u32>(std::ceil((hi - o) / s)) + 1;
    for (u32 i = 0; i <= count; ++i)
      lines.push_back(static_cast<f32>(o + static_cast<f64>(i) * s));
    while (static_cast<f64>(lines.back()) <= hi)
      lines.push_back(static_cast<f32>(o + static_cast<f64>(lines.size()) * s));
  };
  const auto clear_of = [&](const Vector<f32>& lines, bool along_x) {
    for (const Vec2& p : poly) {
      const f32 v = along_x ? p.x : p.y;
      const u32 c = cell_along(lines, static_cast<f64>(v));
      if (lines[c] == v || lines[c + 1] == v) return false;
    }
    return true;
  };
  f64 frac = 0.381966011250105;
  for (u32 attempt = 0;; ++attempt) {
    lay(lo_x, hi_x, frac, lx);
    lay(lo_z, hi_z, frac, lz);
    if (clear_of(lx, true) && clear_of(lz, false)) break;
    if (attempt == 63) return Built::no_lattice;
    frac += 0.618033988749895;
    frac -= std::floor(frac);
    if (frac < 0.05) frac += 0.05;
  }
  const u32 cx = lx.size() - 1, cz = lz.size() - 1;  // cells along each axis
  const u32 lnx = lx.size();
  if (u64{lx.size()} * lz.size() > k_max_nodes) return Built::too_large;
  // The mesh's size before it is made: the inside's nodes and twice the boundary's crossings.
  f64 area2 = 0.0, perimeter = 0.0;
  for (u32 i = 0; i < n; ++i) {
    const Vec2 a = poly[i], b = poly[(i + 1) % n];
    area2 += wide(a.x) * wide(b.y) - wide(b.x) * wide(a.y);
    perimeter += std::sqrt(wide(b.x - a.x) * wide(b.x - a.x) + wide(b.y - a.y) * wide(b.y - a.y));
  }
  if (0.5 * std::fabs(area2) / (s * s) + 2.0 * perimeter / s + n > k_max_vertices)
    return Built::too_large;

  // The boundary walked: each point, then its edge's crossings of the lines in order.
  Vector<BoundaryPoint> walk;
  Vector<Crossing> crossings;
  Vector<u32> snapped;
  for (u32 k = 0; k < n; ++k) {
    const Vec2 a = poly[k], b = poly[(k + 1) % n];
    walk.push_back(BoundaryPoint{a, 0, k, 0});
    crossings.clear();
    const f64 ax = wide(a.x), az = wide(a.y), bx = wide(b.x), bz = wide(b.y);
    if (ax != bx) {
      const u32 c0 = cell_along(lx, std::min(ax, bx)), c1 = cell_along(lx, std::max(ax, bx));
      for (u32 i = c0 + 1; i <= c1; ++i) {
        const f64 line = wide(lx[i]);
        if ((ax < line) == (bx < line)) continue;
        const f64 t = (line - ax) / (bx - ax);
        crossings.push_back(Crossing{t, 1, i, az + (bz - az) * t});
      }
    }
    if (az != bz) {
      const u32 c0 = cell_along(lz, std::min(az, bz)), c1 = cell_along(lz, std::max(az, bz));
      for (u32 j = c0 + 1; j <= c1; ++j) {
        const f64 line = wide(lz[j]);
        if ((az < line) == (bz < line)) continue;
        const f64 t = (line - az) / (bz - az);
        crossings.push_back(Crossing{t, 2, j, ax + (bx - ax) * t});
      }
    }
    std::sort(crossings.begin(), crossings.end(), [](const Crossing& p, const Crossing& q) {
      if (p.t != q.t) return p.t < q.t;
      return p.kind < q.kind;
    });
    // **A crossing whose f32 point is a node is that node, once** (W188, 2026-11-27): an edge
    // passing within half an f32 unit of a node crosses its two lines at two t's, and both
    // crossings round onto the node. Kept as two points they made a segment of no length at the
    // node, which its middle gave to the cell up and to the right of it, on the edge's path or not;
    // entering that cell on its left side at its low corner and leaving on its bottom, the walk
    // went the whole way round it and made the cell water (a cell outside the outline, when the
    // edge ran up and to the left below the node), and either way the node stood in the mesh three
    // times, a crack of a cell's sides by the indices. One node, once, is what the f32 mesh can
    // hold of such an edge: the cell it grazes is decided whole or absent by its middle.
    //
    // **A polygon point between two visits of one node goes** (W188, 2026-11-27): a point within a
    // few units in the last place of a node, its edge in and its edge out both crossing there, made
    // the run node, point, node — a chain of the cell beyond the node, the point's, entering and
    // leaving at one corner, whose piece was nothing, so that cell was a hole where it is water.
    // Without the point the boundary passes the node, and that cell is whole or absent by its
    // middle, as every cell the boundary does not enter is. Any polygon point between two visits
    // of one node goes, not only one beside it: so does the tip of a spike of no area, up to a
    // cell long, whose two edges both pass within half a unit in the last place of the node.
    const auto node = [&](u32 i, u32 j) {
      const BoundaryPoint& last = walk.back();
      if (last.kind == 3 && last.line == i && last.line2 == j) return;
      if (last.kind == 0 && walk.size() >= 2) {
        const BoundaryPoint& before = walk[walk.size() - 2];
        if (before.kind == 3 && before.line == i && before.line2 == j) {
          walk.pop_back();
          return;
        }
      }
      walk.push_back(BoundaryPoint{Vec2{lx[i], lz[j]}, 3, i, j});
    };
    const auto line_at = [](const Vector<f32>& lines, f32 v) {
      const u32 c = cell_along(lines, static_cast<f64>(v));
      return lines[c] == v ? c : (lines[c + 1] == v ? c + 1 : k_none);
    };
    // Each crossing's node (its index, `j * lnx + i`), `k_none` for a point on one line, or
    // `k_dropped`.
    snapped.assign(crossings.size(), k_none);
    for (u32 c = 0; c < crossings.size(); ++c) {
      const Crossing& x = crossings[c];
      if (c + 1 < crossings.size() && crossings[c + 1].t == x.t &&
          crossings[c + 1].kind != x.kind) {
        // Both lines at once: the node.
        const u32 i = x.kind == 1 ? x.line : crossings[c + 1].line;
        const u32 j = x.kind == 2 ? x.line : crossings[c + 1].line;
        snapped[c] = snapped[c + 1] = j * lnx + i;
        ++c;
        continue;
      }
      const u32 on = line_at(x.kind == 1 ? lz : lx, static_cast<f32>(x.other));
      if (on != k_none) snapped[c] = x.kind == 1 ? on * lnx + x.line : x.line * lnx + on;
    }
    // **A crossing rounded onto a node is the edge's crossing of both its lines** (W188,
    // 2026-11-27): an edge passing within half an f32 unit of a node crosses its two lines a hair
    // apart, and where it meets one line steeply and the other at a shallow angle (a slope of 1/16
    // or 16), its crossing of the first rounds onto the node while its crossing of the second, 16
    // times as far off, does not. Kept, that second crossing put a point on the cell's side beside
    // the node, the walk ran along the side between the two, and the ear clip left a T at the
    // point. So the edge's crossing of the line its snap moved onto is dropped, unless it is that
    // node itself. An edge crosses a line once, and the only crossings between the two are other
    // nodes on that line (an edge within f32's rounding of it the whole way), so the boundary
    // still runs node to node.
    for (u32 c = 0; c < crossings.size(); ++c) {
      if (snapped[c] == k_none || snapped[c] == k_dropped) continue;
      const u8 kind = crossings[c].kind == 1 ? 2 : 1;
      const u32 line = kind == 2 ? snapped[c] / lnx : snapped[c] % lnx;
      for (u32 d = 0; d < crossings.size(); ++d)
        if (crossings[d].kind == kind && crossings[d].line == line && snapped[d] == k_none)
          snapped[d] = k_dropped;
    }
    for (u32 c = 0; c < crossings.size(); ++c) {
      const Crossing& x = crossings[c];
      if (snapped[c] == k_dropped) continue;
      if (snapped[c] != k_none) {
        node(snapped[c] % lnx, snapped[c] / lnx);
        continue;
      }
      const f32 other = static_cast<f32>(x.other);
      if (x.kind == 1)
        walk.push_back(BoundaryPoint{Vec2{lx[x.line], other}, 1, x.line, 0});
      else
        walk.push_back(BoundaryPoint{Vec2{other, lz[x.line]}, 2, x.line, 0});
    }
  }
  // The walk's first point, polygon point 0, between two visits of one node goes as any does.
  if (walk.size() >= 3 && walk[0].kind == 0 && walk[1].kind == 3 && walk.back().kind == 3 &&
      walk[1].line == walk.back().line && walk[1].line2 == walk.back().line2) {
    walk.erase(walk.begin());
    walk.pop_back();
  }
  const u32 m = walk.size();
  // The cell of the boundary from point q to the next: its middle's.
  Vector<u32> seg_cell(m);
  for (u32 q = 0; q < m; ++q) {
    const Vec2 a = walk[q].p, b = walk[(q + 1) % m].p;
    const f64 mx = 0.5 * (static_cast<f64>(a.x) + static_cast<f64>(b.x));
    const f64 mz = 0.5 * (static_cast<f64>(a.y) + static_cast<f64>(b.y));
    seg_cell[q] = cell_along(lz, mz) * cx + cell_along(lx, mx);
  }

  // Vertices on first use: a node's, keyed by the node, or a boundary point's, keyed by its place
  // in the walk (a node in the walk is its node's).
  const u32 nodes = lnx * static_cast<u32>(lz.size());
  Vector<u32> node_vertex(nodes);
  std::fill(node_vertex.begin(), node_vertex.end(), k_none);
  Vector<u32> walk_vertex(m);
  std::fill(walk_vertex.begin(), walk_vertex.end(), k_none);
  Vector<u32> vertex_node;  // the node a vertex is, or k_none for a boundary point
  const auto make = [&](Vec2 p, u32 node) {
    out.positions.push_back(Vec3{p.x, 0.0f, p.y});
    out.normals.push_back(Vec3{0.0f, 1.0f, 0.0f});
    vertex_node.push_back(node);
    return out.positions.size() - 1;
  };
  // A key: a node below `nodes`, a walk point at `nodes + q`.
  const auto vertex_of = [&](u32 key) {
    if (key < nodes) {
      if (node_vertex[key] == k_none)
        node_vertex[key] = make(Vec2{lx[key % lnx], lz[key / lnx]}, key);
      return node_vertex[key];
    }
    const u32 q = key - nodes;
    if (walk[q].kind == 3) {
      const u32 node = walk[q].line2 * lnx + walk[q].line;
      if (node_vertex[node] == k_none) node_vertex[node] = make(walk[q].p, node);
      return node_vertex[node];
    }
    if (walk_vertex[q] == k_none) walk_vertex[q] = make(walk[q].p, k_none);
    return walk_vertex[q];
  };
  const auto tri = [&](u32 ka, u32 kb, u32 kc) {
    const u32 a = vertex_of(ka), b = vertex_of(kb), c = vertex_of(kc);
    const Vec3 pa = out.positions[a], pb = out.positions[b], pc = out.positions[c];
    const f32 ny = (pc.x - pa.x) * (pb.z - pa.z) - (pb.x - pa.x) * (pc.z - pa.z);
    out.indices.push_back(a);
    if (ny >= 0.0f) {
      out.indices.push_back(b);
      out.indices.push_back(c);
    } else {
      out.indices.push_back(c);
      out.indices.push_back(b);
    }
  };

  // The chains: from a point where the boundary changes cell, runs of one cell.
  Vector<Chain> chains;
  Vector<u32> chain_points;
  u32 start = k_none;
  // A chain also ends at every node, which is a corner of the cells on both sides of it: where the
  // boundary turns at a node and goes back into the cell it came from (a polygon point beside the
  // node gone, below), the two runs are two chains, one leaving at the corner and one entering.
  for (u32 q = 0; q < m && start == k_none; ++q)
    if (seg_cell[(q + m - 1) % m] != seg_cell[q] || walk[q].kind == 3) start = q;
  Vector<Vec2> piece_pts;
  Vector<u32> piece_keys;
  Vector<u32> ring;
  // The node distance seeds, per node: the least distance to a crossed cell's boundary from its
  // corners (the chamfer carries it in).
  Vector<f32> dist(nodes);
  std::fill(dist.begin(), dist.end(), 1e30f);
  if (start == k_none) {
    // The whole polygon inside one cell: it is its own piece.
    for (u32 q = 0; q < m; ++q) {
      piece_pts.push_back(walk[q].p);
      piece_keys.push_back(nodes + q);
    }
    ear_clip(piece_pts, piece_keys, ring, tri);
  } else {
    u32 q = start;
    for (u32 walked = 0; walked < m;) {
      Chain c;
      c.cell = seg_cell[q];
      c.first = chain_points.size();
      chain_points.push_back(q);
      do {
        q = (q + 1) % m;
        ++walked;
        chain_points.push_back(q);
      } while (walked < m && seg_cell[q] == c.cell && walk[q].kind != 3);
      c.count = chain_points.size() - c.first;
      chains.push_back(c);
    }
    // Grouped by cell, in the walk's order within one.
    std::stable_sort(chains.begin(), chains.end(),
                     [](const Chain& a, const Chain& b) { return a.cell < b.cell; });
  }

  // A point's place round its cell's sides, counter-clockwise from the low corner, in [0, the way
  // round): a point on the left side at the low corner is that corner, 0 and not the whole way
  // round (since crossings rounded onto a node are the node, none is, but the walk must not depend
  // on it).
  struct Side {
    f64 x0, x1, z0, z1, w, h;
  };
  const auto param = [&](const Side& sd, u32 ci, u32 cj, const BoundaryPoint& b) {
    const f64 x = std::clamp(static_cast<f64>(b.p.x), sd.x0, sd.x1);
    const f64 z = std::clamp(static_cast<f64>(b.p.y), sd.z0, sd.z1);
    if (b.kind == 3) {
      const bool right = b.line != ci, top = b.line2 != cj;
      if (!right && !top) return 0.0;
      if (right && !top) return sd.w;
      if (right && top) return sd.w + sd.h;
      return 2.0 * sd.w + sd.h;
    }
    if (b.kind == 1)
      return b.line == ci ? (z > sd.z0 ? 2.0 * sd.w + sd.h + (sd.z1 - z) : 0.0)
                          : sd.w + (z - sd.z0);
    if (b.kind == 2) return b.line == cj ? x - sd.x0 : sd.w + sd.h + (sd.x1 - x);
    return 0.0;  // a polygon point is never on a side
  };

  // Rows of cells in order: a crossed cell's pieces, a whole cell's two triangles.
  Vector<f64> row_cross;
  u32 next_chain = 0;
  Vector<u32> used;
  for (u32 cj = 0; start != k_none && cj < cz; ++cj) {
    // The even-odd crossings of the row's middle, for the cells the boundary does not enter.
    const f64 zc = 0.5 * (static_cast<f64>(lz[cj]) + static_cast<f64>(lz[cj + 1]));
    row_cross.clear();
    for (u32 i = 0, j = n - 1; i < n; j = i++) {
      const f64 zi = wide(poly[i].y), zj = wide(poly[j].y);
      if ((zi > zc) != (zj > zc)) {
        const f64 xi = wide(poly[i].x), xj = wide(poly[j].x);
        row_cross.push_back(xj + (zc - zj) * (xi - xj) / (zi - zj));
      }
    }
    std::sort(row_cross.begin(), row_cross.end());
    u32 passed = 0;
    for (u32 ci = 0; ci < cx; ++ci) {
      const u32 cell = cj * cx + ci;
      const u32 n00 = cj * lnx + ci, n10 = n00 + 1, n11 = n00 + lnx + 1, n01 = n00 + lnx;
      const f64 xc = 0.5 * (static_cast<f64>(lx[ci]) + static_cast<f64>(lx[ci + 1]));
      while (passed < row_cross.size() && row_cross[passed] <= xc)
        ++passed;
      if (next_chain < chains.size() && chains[next_chain].cell == cell) {
        u32 last = next_chain;
        while (last < chains.size() && chains[last].cell == cell)
          ++last;
        const Side sd{wide(lx[ci]),
                      wide(lx[ci + 1]),
                      wide(lz[cj]),
                      wide(lz[cj + 1]),
                      wide(lx[ci + 1]) - wide(lx[ci]),
                      wide(lz[cj + 1]) - wide(lz[cj])};
        const f64 round = 2.0 * (sd.w + sd.h);
        const f64 corner_at[4] = {0.0, sd.w, sd.w + sd.h, 2.0 * sd.w + sd.h};
        const u32 corner_node[4] = {n00, n10, n11, n01};
        // The corners' seeds: the least distance to this cell's boundary.
        for (u32 k = next_chain; k < last; ++k) {
          const Chain& c = chains[k];
          for (u32 p = 0; p + 1 < c.count; ++p) {
            const Vec2 a = walk[chain_points[c.first + p]].p;
            const Vec2 b = walk[chain_points[c.first + p + 1]].p;
            const f64 dx = wide(b.x) - wide(a.x), dz = wide(b.y) - wide(a.y);
            const f64 len2 = dx * dx + dz * dz;
            for (u32 k4 = 0; k4 < 4; ++k4) {
              const u32 node = corner_node[k4];
              const f64 px = wide(lx[node % lnx]), pz = wide(lz[node / lnx]);
              f64 t = len2 > 0.0 ? ((px - wide(a.x)) * dx + (pz - wide(a.y)) * dz) / len2 : 0.0;
              t = std::clamp(t, 0.0, 1.0);
              const f64 ex = px - (wide(a.x) + dx * t), ez = pz - (wide(a.y) + dz * t);
              dist[node] = std::min(dist[node], static_cast<f32>(std::sqrt(ex * ex + ez * ez)));
            }
          }
        }
        // Weiler and Atherton round the rectangle: from where a chain leaves, counter-clockwise to
        // the nearest entry, the corners between included.
        used.assign(last - next_chain, 0u);
        for (u32 s0 = next_chain; s0 < last; ++s0) {
          if (used[s0 - next_chain] != 0) continue;
          piece_pts.clear();
          piece_keys.clear();
          u32 cur = s0;
          for (u32 guard = 0; guard <= last - next_chain; ++guard) {
            used[cur - next_chain] = 1;
            const Chain& c = chains[cur];
            for (u32 p = 0; p < c.count; ++p) {
              const u32 q = chain_points[c.first + p];
              piece_pts.push_back(walk[q].p);
              piece_keys.push_back(nodes + q);
            }
            const Vec2 at = walk[chain_points[c.first + c.count - 1]].p;
            const Vec2 back = walk[chain_points[c.first + c.count - 2]].p;
            const f64 leave = param(sd, ci, cj, walk[chain_points[c.first + c.count - 1]]);
            u32 best = cur;
            f64 best_d = 1e300;
            for (u32 k = next_chain; k < last; ++k) {
              f64 d = param(sd, ci, cj, walk[chain_points[chains[k].first]]) - leave;
              if (d < 0.0) d += round;
              // **A chain entering at the corner another leaves by** (a node the boundary turns
              // at, W188, 2026-11-27): the water is on the leaving chain's left, which from the
              // corner is clockwise of the way back along it, so the entering chain is next only
              // when it leaves the corner clockwise of that way; otherwise the cell's side is
              // next, and the entry is the whole way round. It fires wherever an entry's place is
              // the leaving's: at such a node, and at two crossings of one side that are one f32
              // point without being a node. Of the entries that pass, the first in walk order is
              // kept, which is right when one entry meets that place. **Not handled**: the
              // boundary passing within half a unit in the last place of one node twice in one
              // cell gives two, and the first need not be the nearest clockwise (owed, W188; no
              // case builds it).
              if (d == 0.0) {
                const Vec2 ahead = walk[chain_points[chains[k].first + 1]].p;
                const f64 ux = wide(back.x) - wide(at.x), uz = wide(back.y) - wide(at.y);
                const f64 vx = wide(ahead.x) - wide(at.x), vz = wide(ahead.y) - wide(at.y);
                if (!(ux * vz - uz * vx < 0.0)) d = round;
              }
              if (d < best_d) {
                best_d = d;
                best = k;
              }
            }
            // The corners strictly between the leaving and the entry, in order round the cell.
            f64 corner_d[4];
            for (u32 k4 = 0; k4 < 4; ++k4) {
              corner_d[k4] = corner_at[k4] - leave;
              if (corner_d[k4] < 0.0) corner_d[k4] += round;
            }
            f64 after = 0.0;
            for (u32 step = 0; step < 4; ++step) {
              u32 pick = 4;
              for (u32 k4 = 0; k4 < 4; ++k4)
                if (corner_d[k4] > after && corner_d[k4] < best_d &&
                    (pick == 4 || corner_d[k4] < corner_d[pick]))
                  pick = k4;
              if (pick == 4) break;
              after = corner_d[pick];
              piece_pts.push_back(Vec2{lx[corner_node[pick] % lnx], lz[corner_node[pick] / lnx]});
              piece_keys.push_back(corner_node[pick]);
            }
            if (best == s0 || used[best - next_chain] != 0) break;
            cur = best;
          }
          ear_clip(piece_pts, piece_keys, ring, tri);
        }
        next_chain = last;
        continue;
      }
      // Not entered by the boundary: whole or absent, by the row's even-odd at its middle.
      const bool inside = ((row_cross.size() - passed) & 1u) != 0;
      if (!inside) continue;
      tri(n00, n10, n11);
      tri(n00, n11, n01);
    }
  }
  if (out.positions.size() > k_max_vertices) return Built::too_large;

  // The distance from the edge: the seeds carried over the used nodes by a chamfer (a cell
  // straight, a diagonal by sqrt 2) forwards and backwards; a boundary point is 0.
  const f32 diagonal = spacing * 1.41421356f;
  for (u32 pass = 0; pass < 2; ++pass) {
    for (u32 s1 = 0; s1 < nodes; ++s1) {
      const u32 nd = pass == 0 ? s1 : nodes - 1 - s1;
      if (node_vertex[nd] == k_none) continue;
      const i64 i = nd % lnx, j = nd / lnx;
      const i64 sj = pass == 0 ? -1 : 1;
      const i64 cand[4][2] = {{i - sj, j}, {i - 1, j + sj}, {i, j + sj}, {i + 1, j + sj}};
      const f32 step[4] = {spacing, diagonal, spacing, diagonal};
      for (u32 k = 0; k < 4; ++k) {
        const i64 ci = cand[k][0], cj = cand[k][1];
        if (ci < 0 || cj < 0 || ci >= static_cast<i64>(lnx) || cj >= static_cast<i64>(lz.size()))
          continue;
        const u32 c = static_cast<u32>(cj) * lnx + static_cast<u32>(ci);
        if (node_vertex[c] == k_none) continue;
        dist[nd] = std::min(dist[nd], dist[c] + step[k]);
      }
    }
  }
  out.uvs.resize(out.positions.size());
  for (u32 v = 0; v < out.positions.size(); ++v) {
    const Vec3 p = out.positions[v];
    const WorldPos at{body.center.x + static_cast<f64>(p.x), body.level_m,
                      body.center.z + static_cast<f64>(p.z)};
    const f64 depth = std::max(0.0, body.level_m - ground.surface(at));
    out.max_depth = std::max(out.max_depth, static_cast<f32>(depth));
    const f32 from_edge = vertex_node[v] == k_none ? 0.0f : std::min(dist[vertex_node[v]], 1e6f);
    out.uvs[v] = Vec2{from_edge, static_cast<f32>(depth)};
  }
  out.spacing = spacing;
  return Built::ok;
}

}  // namespace

bool build_polygon_mesh(const Body& body, const scene_gen::Ground& ground, Mesh& out,
                        std::string* error) {
  out = Mesh{};
  const auto fail = [&](std::string sentence) {
    out = Mesh{};
    if (error != nullptr) *error = "water body \"" + body.name + "\": " + std::move(sentence);
    return false;
  };
  if (body.outline.size() < 3) return fail("its polygon has fewer than three points");
  const f32 first = spacing_for(body);
  f32 spacing = first;
  Built last = Built::ok;
  for (u32 tries = 0; tries < 64; ++tries) {
    last = build_at(body, ground, spacing, out);
    if (last == Built::ok) return true;
    spacing *= 1.25f;
  }
  // 64 growths by a quarter is 1.6 million times the spacing asked for: only a polygon of more
  // points than the mesh's budget, or one no lattice can be laid clear of, comes here.
  if (last == Built::no_lattice)
    return fail("its polygon's mesh found no lattice clear of its " +
                std::to_string(body.outline.size()) + " points at any spacing");
  return fail("its polygon's mesh keeps under " + std::to_string(k_max_vertices) +
              " vertices at no spacing from " + std::to_string(first) + " m (it has " +
              std::to_string(body.outline.size()) + " points)");
}

}  // namespace engine::water

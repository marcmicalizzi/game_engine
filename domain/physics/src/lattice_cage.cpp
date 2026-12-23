// A uniform lattice cage from a closed mesh (lattice_cage.h). The cut is made on integers:
//
// The mesh's longest side is given S = R * U steps, R cells of U steps each, U even, S <= 2^20,
// and every position is rounded to a step. From there each question is the sign of an integer that
// fits an i64: every one that is of third degree is a determinant of four points of a cube of side
// S, which is at most 2 S^3 = 2^61. Rounding the corners first moves the surface by half a step at
// most and cannot open it, because closed is a property of the indices.

#include <core/base/assert.h>
#include <domain/physics/lattice_cage.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <utility>

namespace engine::physics {

namespace {

constexpr i64 k_side_steps = i64{1} << 20;
constexpr u32 k_no_node = ~0u;

struct Int3 {
  i64 v[3] = {0, 0, 0};
};

Int3 operator-(const Int3& a, const Int3& b) noexcept {
  return Int3{{a.v[0] - b.v[0], a.v[1] - b.v[1], a.v[2] - b.v[2]}};
}
Int3 cross(const Int3& a, const Int3& b) noexcept {
  return Int3{{a.v[1] * b.v[2] - a.v[2] * b.v[1], a.v[2] * b.v[0] - a.v[0] * b.v[2],
               a.v[0] * b.v[1] - a.v[1] * b.v[0]}};
}
i64 dot(const Int3& a, const Int3& b) noexcept {
  return a.v[0] * b.v[0] + a.v[1] * b.v[1] + a.v[2] * b.v[2];
}
i32 sign_of(i64 value) noexcept { return value > 0 ? 1 : (value < 0 ? -1 : 0); }

f32 axis_of(Vec3 p, u32 axis) noexcept { return axis == 0 ? p.x : (axis == 1 ? p.y : p.z); }

// --- the mesh: one id a place, and whether it closes ------------------------------------------

struct Triangle {
  u32 v[3] = {0, 0, 0};
};

struct Mesh {
  Vector<Vec3> points;  // one a distinct position
  Vector<Triangle> triangles;
};

// Which triangle runs an edge, and which way: an edge from the lower id to the higher is +1.
struct EdgeUse {
  u64 key = 0;
  i32 direction = 0;
};

LatticeCageStatus read_mesh(std::span<const Vec3> positions, std::span<const u32> indices,
                            Mesh& mesh, LatticeCageReport& report) {
  if (indices.empty() || positions.empty()) return LatticeCageStatus::EmptyMesh;
  if (indices.size() % 3 != 0) return LatticeCageStatus::InvalidIndex;
  for (const u32 index : indices)
    if (index >= positions.size()) return LatticeCageStatus::InvalidIndex;
  for (const u32 index : indices) {
    const Vec3 p = positions[index];
    if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z))
      return LatticeCageStatus::NotFinite;
  }

  // Weld by exact position, over the positions a triangle uses: sorted by place and then by index,
  // so a place's id and everything made from it is a function of the input alone.
  Vector<u32> order(indices.begin(), indices.end());
  std::sort(order.begin(), order.end());
  order.erase(std::unique(order.begin(), order.end()), order.end());
  std::sort(order.begin(), order.end(), [positions](u32 a, u32 b) {
    const Vec3 p = positions[a];
    const Vec3 q = positions[b];
    if (p.x != q.x) return p.x < q.x;
    if (p.y != q.y) return p.y < q.y;
    if (p.z != q.z) return p.z < q.z;
    return a < b;
  });
  Vector<u32> id_of(static_cast<u32>(positions.size()), k_no_node);
  for (u32 i = 0; i < order.size(); ++i) {
    const Vec3 p = positions[order[i]];
    if (i > 0) {
      const Vec3 q = mesh.points.back();
      if (p.x == q.x && p.y == q.y && p.z == q.z) {
        ++report.welded_vertices;
        id_of[order[i]] = mesh.points.size() - 1;
        continue;
      }
    }
    id_of[order[i]] = mesh.points.size();
    mesh.points.push_back(p);
  }

  // A triangle with two corners in one place has no boundary of its own (its edges cancel), so
  // dropping it changes neither the surface nor whether it closes. The lowest corner first, so two
  // copies of a triangle compare equal however each was started.
  mesh.triangles.reserve(static_cast<u32>(indices.size() / 3));
  for (usize i = 0; i < indices.size(); i += 3) {
    const u32 a = id_of[indices[i]];
    const u32 b = id_of[indices[i + 1]];
    const u32 c = id_of[indices[i + 2]];
    if (a == b || b == c || c == a) {
      ++report.degenerate_triangles;
      continue;
    }
    if (a < b && a < c)
      mesh.triangles.push_back(Triangle{{a, b, c}});
    else if (b < c)
      mesh.triangles.push_back(Triangle{{b, c, a}});
    else
      mesh.triangles.push_back(Triangle{{c, a, b}});
  }
  std::sort(mesh.triangles.begin(), mesh.triangles.end(), [](const Triangle& a, const Triangle& b) {
    if (a.v[0] != b.v[0]) return a.v[0] < b.v[0];
    if (a.v[1] != b.v[1]) return a.v[1] < b.v[1];
    return a.v[2] < b.v[2];
  });
  const auto kept = std::unique(mesh.triangles.begin(), mesh.triangles.end(),
                                [](const Triangle& a, const Triangle& b) {
                                  return a.v[0] == b.v[0] && a.v[1] == b.v[1] && a.v[2] == b.v[2];
                                });
  report.duplicate_triangles = static_cast<u32>(mesh.triangles.end() - kept);
  mesh.triangles.erase(kept, mesh.triangles.end());
  if (mesh.triangles.empty()) return LatticeCageStatus::EmptyMesh;

  // Closed: every edge is run as often one way as the other. That is what makes the crossing count
  // below the same along any ray, and it is weaker than manifold on purpose: two boxes that share
  // an edge are a solid.
  Vector<EdgeUse> edges;
  edges.reserve(3 * mesh.triangles.size());
  for (const Triangle& t : mesh.triangles) {
    for (u32 k = 0; k < 3; ++k) {
      const u32 a = t.v[k];
      const u32 b = t.v[(k + 1) % 3];
      const u64 low = a < b ? a : b;
      const u64 high = a < b ? b : a;
      edges.push_back(EdgeUse{(low << 32) | high, a < b ? 1 : -1});
    }
  }
  std::sort(edges.begin(), edges.end(),
            [](const EdgeUse& a, const EdgeUse& b) { return a.key < b.key; });
  for (u32 i = 0; i < edges.size();) {
    u32 end = i;
    i32 net = 0;
    while (end < edges.size() && edges[end].key == edges[i].key)
      net += edges[end++].direction;
    if ((end - i) % 2 != 0)
      ++report.open_edges;
    else if (net != 0)
      ++report.misoriented_edges;
    i = end;
  }

  // Pieces, by joining each triangle's corners.
  Vector<u32> parent(mesh.points.size());
  for (u32 i = 0; i < parent.size(); ++i)
    parent[i] = i;
  const auto root = [&parent](u32 i) {
    while (parent[i] != i) {
      parent[i] = parent[parent[i]];
      i = parent[i];
    }
    return i;
  };
  for (const Triangle& t : mesh.triangles) {
    parent[root(t.v[1])] = root(t.v[0]);
    parent[root(t.v[2])] = root(t.v[0]);
  }
  Vector<u8> counted(mesh.points.size(), u8{0});
  for (const Triangle& t : mesh.triangles) {
    const u32 r = root(t.v[0]);
    if (counted[r] == 0) ++report.mesh_pieces;
    counted[r] = 1;
  }

  if (report.open_edges != 0) return LatticeCageStatus::OpenMesh;
  if (report.misoriented_edges != 0) return LatticeCageStatus::InconsistentWinding;
  return LatticeCageStatus::Ok;
}

// --- the grid -----------------------------------------------------------------------------------

constexpr u8 k_cell_surface = 1;  // the surface passes through the cell's open interior
constexpr u8 k_cell_centre = 2;   // the cell's centre is inside

struct Grid {
  u32 resolution = 0;
  i64 cell_steps = 0;  // U
  f64 steps_per_m = 0.0;
  i64 slack[3] = {0, 0, 0};  // steps of empty grid below the mesh
  u32 dims[3] = {0, 0, 0};
  Vector<Int3> points;  // the mesh's corners in steps from the grid's low corner
  Vector<u8> cells;     // k_cell_* bits
  u32 kept = 0;

  u32 at(u32 x, u32 y, u32 z) const noexcept { return (z * dims[1] + y) * dims[0] + x; }
  // Whether a cell is in the cage; one off the grid is not.
  bool has(i64 x, i64 y, i64 z) const noexcept {
    if (x < 0 || y < 0 || z < 0 || x >= dims[0] || y >= dims[1] || z >= dims[2]) return false;
    return cells[at(static_cast<u32>(x), static_cast<u32>(y), static_cast<u32>(z))] != 0;
  }
};

struct Bounds {
  Vec3 low;
  f64 longest = 0.0;
};

Bounds bounds_of(const Mesh& mesh) noexcept {
  Bounds bounds;
  bounds.low = mesh.points[0];
  Vec3 high = mesh.points[0];
  for (const Vec3 p : mesh.points) {
    bounds.low =
        Vec3(std::min(bounds.low.x, p.x), std::min(bounds.low.y, p.y), std::min(bounds.low.z, p.z));
    high = Vec3(std::max(high.x, p.x), std::max(high.y, p.y), std::max(high.z, p.z));
  }
  for (u32 a = 0; a < 3; ++a) {
    const f64 side = static_cast<f64>(axis_of(high, a)) - static_cast<f64>(axis_of(bounds.low, a));
    if (side > bounds.longest) bounds.longest = side;
  }
  return bounds;
}

// Puts the mesh on a grid of `resolution` cells along its longest side. The other sides take the
// cells they need and the mesh stands in the middle of them.
void place_mesh(const Mesh& mesh, const Bounds& bounds, u32 resolution, Grid& grid) {
  grid.resolution = resolution;
  grid.cell_steps = 2 * (k_side_steps / 2 / static_cast<i64>(resolution));
  const i64 side = grid.cell_steps * static_cast<i64>(resolution);
  grid.steps_per_m = static_cast<f64>(side) / bounds.longest;
  grid.points.clear();
  grid.points.reserve(mesh.points.size());
  i64 high[3] = {0, 0, 0};
  for (const Vec3 p : mesh.points) {
    Int3 q;
    for (u32 a = 0; a < 3; ++a) {
      const f64 metres = static_cast<f64>(axis_of(p, a)) - static_cast<f64>(axis_of(bounds.low, a));
      // Not negative, so the cast is a floor.
      q.v[a] = std::min(static_cast<i64>(metres * grid.steps_per_m + 0.5), side);
      high[a] = std::max(high[a], q.v[a]);
    }
    grid.points.push_back(q);
  }
  for (u32 a = 0; a < 3; ++a) {
    const i64 cells = std::max<i64>((high[a] + grid.cell_steps - 1) / grid.cell_steps, 1);
    grid.dims[a] = static_cast<u32>(cells);
    grid.slack[a] = (cells * grid.cell_steps - high[a]) / 2;
  }
  for (Int3& q : grid.points)
    for (u32 a = 0; a < 3; ++a)
      q.v[a] += grid.slack[a];
}

// The least and the most of a linear form over a cell, given its value at the cell's low corner and
// what it gains across the cell along each axis.
struct Range {
  i64 least = 0;
  i64 most = 0;
};
Range over_cell(i64 at_low, i64 a, i64 b, i64 c) noexcept {
  return Range{at_low + std::min<i64>(a, 0) + std::min<i64>(b, 0) + std::min<i64>(c, 0),
               at_low + std::max<i64>(a, 0) + std::max<i64>(b, 0) + std::max<i64>(c, 0)};
}

i64 floor_div(i64 a, i64 b) noexcept {  // b > 0
  return a >= 0 ? a / b : -((-a + b - 1) / b);
}

// Whether a triangle whose box and plane both meet the *open* cube of side `side` at `low` meets it
// itself: the rest of the separating-axis test, the nine products of the triangle's edges with the
// box axes, exact, and with touching counted as apart. A zero axis says nothing and is skipped,
// which is what makes a triangle that has collapsed to a line answer for the line.
bool edges_meet_open_cell(const Int3 (&t)[3], const Int3& low, i64 side) noexcept {
  for (u32 e = 0; e < 3; ++e) {
    const Int3 edge = t[(e + 1) % 3] - t[e];
    for (u32 i = 0; i < 3; ++i) {
      const u32 j = (i + 1) % 3;
      const u32 k = (i + 2) % 3;
      if (edge.v[j] == 0 && edge.v[k] == 0) continue;
      const auto along = [&edge, j, k](const Int3& p) {
        return edge.v[j] * p.v[k] - edge.v[k] * p.v[j];
      };
      // The edge itself projects to one value, so the triangle is that and its other corner.
      const i64 c = along(t[e]);
      const i64 d = along(t[(e + 2) % 3]);
      const Range box = over_cell(along(low), side * edge.v[j], -side * edge.v[k], 0);
      if (std::max(c, d) <= box.least || std::min(c, d) >= box.most) return false;
    }
  }
  return true;
}

// Marks every cell whose open interior the surface passes through; a face of the mesh that lies in
// a grid plane is in neither neighbour's. A triangle is walked as columns along the axis its normal
// leans to most, and in a column only the cells its plane crosses are looked at, so a large
// triangle costs its area in cells and not its box's volume. Gives up, returning false, once more
// than `limit` cells are marked: a cage has more particles than cells, so it is already too large.
bool mark_surface(const Mesh& mesh, Grid& grid, u32 limit) {
  const i64 side = grid.cell_steps;
  for (const Triangle& triangle : mesh.triangles) {
    const Int3 t[3] = {grid.points[triangle.v[0]], grid.points[triangle.v[1]],
                       grid.points[triangle.v[2]]};
    i64 first[3];
    i64 last[3];  // one past
    for (u32 a = 0; a < 3; ++a) {
      const i64 low = std::min({t[0].v[a], t[1].v[a], t[2].v[a]});
      const i64 high = std::max({t[0].v[a], t[1].v[a], t[2].v[a]});
      first[a] = low / side;
      last[a] = (high + side - 1) / side;
    }
    Int3 n = cross(t[1] - t[0], t[2] - t[0]);
    u32 w = 0;
    for (u32 a = 1; a < 3; ++a)
      if (std::abs(n.v[a]) > std::abs(n.v[w])) w = a;
    if (n.v[w] < 0) n = Int3{{-n.v[0], -n.v[1], -n.v[2]}};
    const u32 u = (w + 1) % 3;
    const u32 v = (w + 2) % 3;
    const i64 rise = side * n.v[w];  // what the plane's height gains a cell along the column
    for (i64 iv = first[v]; iv < last[v]; ++iv) {
      for (i64 iu = first[u]; iu < last[u]; ++iu) {
        Int3 cell;
        cell.v[u] = iu;
        cell.v[v] = iv;
        i64 begin = first[w];
        i64 end = last[w];
        if (rise > 0) {
          // Over cell k of the column the plane's height is this range plus k * rise, and the plane
          // is inside the cell when the least is under 0 and the most over it.
          const Int3 foot{{cell.v[0] * side, cell.v[1] * side, cell.v[2] * side}};
          const Range height =
              over_cell(dot(n, foot - t[0]), side * n.v[0], side * n.v[1], side * n.v[2]);
          begin = std::max(begin, floor_div(-height.most, rise) + 1);
          end = std::min(end, -floor_div(height.least, rise));
        }
        for (i64 iw = begin; iw < end; ++iw) {
          cell.v[w] = iw;
          u8& mark = grid.cells[grid.at(static_cast<u32>(cell.v[0]), static_cast<u32>(cell.v[1]),
                                        static_cast<u32>(cell.v[2]))];
          if (mark != 0) continue;
          const Int3 low{{cell.v[0] * side, cell.v[1] * side, cell.v[2] * side}};
          if (!edges_meet_open_cell(t, low, side)) continue;
          mark = k_cell_surface;
          if (++grid.kept > limit) return false;
        }
      }
    }
  }
  return true;
}

// Which side of the edge a -> b a cell centre lies on, seen along x: the sign of the edge function,
// and where it is zero the sign it has once the centre is moved by (e in y, e^2 in z) for a
// vanishing e. Swapping a and b swaps the sign in every case, so of the triangles round an edge a
// ray through it meets exactly as many as a ray beside it, and none is counted twice or missed.
i32 side_of_edge(const Int3& a, const Int3& b, i64 y, i64 z) noexcept {
  const i64 dy = b.v[1] - a.v[1];
  const i64 dz = b.v[2] - a.v[2];
  const i32 exact = sign_of(dy * (z - a.v[2]) - dz * (y - a.v[1]));
  if (exact != 0) return exact;
  return dz != 0 ? -sign_of(dz) : sign_of(dy);
}

// Marks every cell whose centre is inside, by the winding number of the surface round it: along +x
// from the centre, the crossings out through the surface less the crossings in. Any winding but 0
// is inside, so overlapping pieces are their union, a cavity is empty, and a mesh wound inwards is
// the solid it bounds.
void mark_centres(const Mesh& mesh, Grid& grid) {
  const i64 side = grid.cell_steps;
  const i64 half = side / 2;
  Vector<i32> winding(grid.cells.size(), 0);
  for (const Triangle& triangle : mesh.triangles) {
    const Int3& a = grid.points[triangle.v[0]];
    const Int3& b = grid.points[triangle.v[1]];
    const Int3& c = grid.points[triangle.v[2]];
    const Int3 n = cross(b - a, c - a);
    if (n.v[0] == 0) continue;  // edge on to the ray
    const i32 out = sign_of(n.v[0]);
    i64 first[3] = {0, 0, 0};
    i64 last[3] = {0, 0, 0};  // one past
    for (u32 axis = 1; axis < 3; ++axis) {
      // The rows whose centre, k * side + half, is within the triangle's range, ends included.
      const i64 low = std::min({a.v[axis], b.v[axis], c.v[axis]});
      const i64 high = std::max({a.v[axis], b.v[axis], c.v[axis]});
      first[axis] = (low + half - 1) / side;
      last[axis] = (high + half) / side;
    }
    for (i64 z = first[2]; z < last[2]; ++z) {
      for (i64 y = first[1]; y < last[1]; ++y) {
        const Int3 centre{{half, y * side + half, z * side + half}};
        if (side_of_edge(a, b, centre.v[1], centre.v[2]) != out) continue;
        if (side_of_edge(b, c, centre.v[1], centre.v[2]) != out) continue;
        if (side_of_edge(c, a, centre.v[1], centre.v[2]) != out) continue;
        // The ray's line crosses the triangle; the crossing is ahead of the centres on its near
        // side. On the plane itself the same vanishing step decides, with (e^3 in x) last: so a
        // centre exactly on a sloping face belongs to the solid on that face's +y side, then +z,
        // and of two solids that share the face it is in one.
        i64 height = dot(n, centre - a);
        const u32 row = grid.at(0, static_cast<u32>(y), static_cast<u32>(z));
        for (u32 x = 0; x < grid.dims[0]; ++x, height += n.v[0] * side) {
          i32 where = sign_of(height);
          if (where == 0) where = sign_of(n.v[1]);
          if (where == 0) where = sign_of(n.v[2]);
          if (where == 0) where = out;
          if (where == out) break;
          winding[row + x] += out;
        }
      }
    }
  }
  for (u32 i = 0; i < winding.size(); ++i) {
    if (winding[i] == 0) continue;
    if (grid.cells[i] == 0) ++grid.kept;
    grid.cells[i] |= k_cell_centre;
  }
}

// Numbers the corners of the kept cells in grid order: `nodes` holds an id a grid point.
u32 number_nodes(const Grid& grid, Vector<u32>& nodes) {
  const u32 nx = grid.dims[0] + 1;
  const u32 ny = grid.dims[1] + 1;
  const u32 nz = grid.dims[2] + 1;
  nodes.assign(nx * ny * nz, k_no_node);
  for (u32 z = 0; z < grid.dims[2]; ++z)
    for (u32 y = 0; y < grid.dims[1]; ++y)
      for (u32 x = 0; x < grid.dims[0]; ++x) {
        if (grid.cells[grid.at(x, y, z)] == 0) continue;
        for (u32 corner = 0; corner < 8; ++corner)
          nodes[((z + (corner >> 2)) * ny + y + ((corner >> 1) & 1)) * nx + x + (corner & 1)] = 0;
      }
  u32 count = 0;
  for (u32& node : nodes)
    if (node != k_no_node) node = count++;
  return count;
}

// Cuts at one resolution. Returns the particle count, or 0 when it is more than `limit`.
u32 cut(const Mesh& mesh, const Bounds& bounds, u32 resolution, u32 limit, Grid& grid,
        Vector<u32>& nodes) {
  place_mesh(mesh, bounds, resolution, grid);
  grid.cells.assign(grid.dims[0] * grid.dims[1] * grid.dims[2], u8{0});
  grid.kept = 0;
  if (!mark_surface(mesh, grid, limit)) return 0;
  mark_centres(mesh, grid);
  if (grid.kept > limit) return 0;
  const u32 count = number_nodes(grid, nodes);
  return count > limit ? 0 : count;
}

// --- measures
// -------------------------------------------------------------------------------------

// Six times the signed volume, exact: each triangle's term fits an i64 and the sum is kept in two.
f64 six_volumes(const Mesh& mesh, const Grid& grid) noexcept {
  i64 high = 0;
  i64 low = 0;
  for (const Triangle& t : mesh.triangles) {
    const i64 term = dot(grid.points[t.v[0]], cross(grid.points[t.v[1]], grid.points[t.v[2]]));
    high += term >> 32;
    low += term & 0xFFFFFFFF;
  }
  high += low >> 32;
  low &= 0xFFFFFFFF;
  return static_cast<f64>(high) * 4294967296.0 + static_cast<f64>(low);
}

struct Point {
  f64 v[3] = {0.0, 0.0, 0.0};  // in cells
};

// The distance, in cells, from a point of the mesh to the nearest cell that is *not* in the cage:
// how far inside the cage's own surface it lies. Walks shells of cells outwards from the point's
// own and stops when a farther shell cannot be nearer; past the grid nothing is kept, so it ends.
f64 depth_in_cage(const Grid& grid, const Point& p) noexcept {
  i64 home[3];
  for (u32 a = 0; a < 3; ++a) {
    home[a] = static_cast<i64>(p.v[a]);
    if (home[a] >= static_cast<i64>(grid.dims[a])) home[a] = static_cast<i64>(grid.dims[a]) - 1;
  }
  f64 best = -1.0;  // squared
  for (i64 shell = 0;; ++shell) {
    const f64 nearest_possible = static_cast<f64>(shell - 1);
    if (best >= 0.0 && shell > 0 && nearest_possible * nearest_possible >= best) break;
    for (i64 z = home[2] - shell; z <= home[2] + shell; ++z) {
      for (i64 y = home[1] - shell; y <= home[1] + shell; ++y) {
        const bool face = z == home[2] - shell || z == home[2] + shell || y == home[1] - shell ||
                          y == home[1] + shell;
        const i64 stride = face || shell == 0 ? 1 : 2 * shell;
        for (i64 x = home[0] - shell; x <= home[0] + shell; x += stride) {
          if (grid.has(x, y, z)) continue;
          const i64 cell[3] = {x, y, z};
          f64 squared = 0.0;
          for (u32 a = 0; a < 3; ++a) {
            const f64 low = static_cast<f64>(cell[a]);
            const f64 off = std::max({low - p.v[a], 0.0, p.v[a] - (low + 1.0)});
            squared += off * off;
          }
          if (best < 0.0 || squared < best) best = squared;
        }
      }
    }
  }
  return std::sqrt(best);
}

// The mesh's area, and the part of it deeper in the cage than `min_feature`: each triangle is
// halved across its longest side until that side is at most a quarter cell, and each part answers
// at its centroid. Halving, and not an even grid of parts, so that a long thin triangle costs its
// length and not its length squared.
void measure_gap(const Mesh& mesh, const Grid& grid, f32 min_feature, LatticeCageReport& report) {
  struct Part {
    Point corner[3];
    f64 area = 0.0;
  };
  const f64 steps_per_cell = static_cast<f64>(grid.cell_steps);
  const f64 cell_m = steps_per_cell / grid.steps_per_m;
  Vector<Part> parts;
  for (const Triangle& triangle : mesh.triangles) {
    const Int3 n = cross(grid.points[triangle.v[1]] - grid.points[triangle.v[0]],
                         grid.points[triangle.v[2]] - grid.points[triangle.v[0]]);
    if (n.v[0] == 0 && n.v[1] == 0 && n.v[2] == 0) {
      ++report.degenerate_triangles;
      continue;
    }
    Part whole;
    f64 squared = 0.0;
    for (u32 axis = 0; axis < 3; ++axis) {
      for (u32 k = 0; k < 3; ++k)
        whole.corner[k].v[axis] =
            static_cast<f64>(grid.points[triangle.v[k]].v[axis]) / steps_per_cell;
      squared += static_cast<f64>(n.v[axis]) * static_cast<f64>(n.v[axis]);
    }
    whole.area = 0.5 * std::sqrt(squared) / (grid.steps_per_m * grid.steps_per_m);
    report.mesh_area_m2 += whole.area;
    parts.push_back(whole);
    while (!parts.empty()) {
      Part part = parts.back();
      parts.pop_back();
      u32 longest = 0;
      f64 length_squared = 0.0;
      for (u32 k = 0; k < 3; ++k) {
        f64 side = 0.0;
        for (u32 axis = 0; axis < 3; ++axis) {
          const f64 d = part.corner[(k + 1) % 3].v[axis] - part.corner[k].v[axis];
          side += d * d;
        }
        if (side > length_squared) {
          length_squared = side;
          longest = k;
        }
      }
      if (length_squared > 1.0 / 16.0) {
        Point middle;
        for (u32 axis = 0; axis < 3; ++axis)
          middle.v[axis] =
              0.5 * (part.corner[longest].v[axis] + part.corner[(longest + 1) % 3].v[axis]);
        part.area *= 0.5;
        Part other = part;
        part.corner[longest] = middle;
        other.corner[(longest + 1) % 3] = middle;
        parts.push_back(part);
        parts.push_back(other);
        continue;
      }
      Point centroid;
      for (u32 axis = 0; axis < 3; ++axis)
        centroid.v[axis] =
            (part.corner[0].v[axis] + part.corner[1].v[axis] + part.corner[2].v[axis]) / 3.0;
      const f64 gap = depth_in_cage(grid, centroid) * cell_m;
      if (gap > static_cast<f64>(min_feature)) report.missed_area_m2 += part.area;
      if (gap > report.worst_gap_m) report.worst_gap_m = gap;
    }
  }
}

// Groups of kept cells joined through faces.
u32 count_groups(const Grid& grid) {
  Vector<u8> seen(grid.cells.size(), u8{0});
  Vector<u32> open;
  u32 groups = 0;
  for (u32 start = 0; start < grid.cells.size(); ++start) {
    if (grid.cells[start] == 0 || seen[start] != 0) continue;
    ++groups;
    seen[start] = 1;
    open.push_back(start);
    while (!open.empty()) {
      const u32 cell = open.back();
      open.pop_back();
      const i64 x = cell % grid.dims[0];
      const i64 y = cell / grid.dims[0] % grid.dims[1];
      const i64 z = cell / grid.dims[0] / grid.dims[1];
      const i64 next[6][3] = {{x - 1, y, z}, {x + 1, y, z}, {x, y - 1, z},
                              {x, y + 1, z}, {x, y, z - 1}, {x, y, z + 1}};
      for (const auto& c : next) {
        if (!grid.has(c[0], c[1], c[2])) continue;
        const u32 at =
            grid.at(static_cast<u32>(c[0]), static_cast<u32>(c[1]), static_cast<u32>(c[2]));
        if (seen[at] != 0) continue;
        seen[at] = 1;
        open.push_back(at);
      }
    }
  }
  return groups;
}

// The mesh's corners that no kept cell holds, a cell's own faces counted as in it. A corner in a
// grid plane is on more than one cell, and any of them will do.
u32 count_unheld(const Grid& grid) noexcept {
  u32 unheld = 0;
  for (const Int3& q : grid.points) {
    bool held = false;
    for (u32 k = 0; k < 8 && !held; ++k) {
      i64 c[3];
      bool on = true;  // whether this side's cell touches the corner at all
      for (u32 a = 0; a < 3; ++a) {
        const bool back = ((k >> a) & 1) != 0;
        on = on && (!back || q.v[a] % grid.cell_steps == 0);
        c[a] = q.v[a] / grid.cell_steps - (back ? 1 : 0);
      }
      held = on && grid.has(c[0], c[1], c[2]);
    }
    if (!held) ++unheld;
  }
  return unheld;
}

// --- the structure
// --------------------------------------------------------------------------------

// The grid in metres, as the particles are written from it.
struct Frame {
  f32 spacing = 0.0f;
  f32 origin[3] = {0.0f, 0.0f, 0.0f};
};

// False when a corner of the grid is past what an f32 holds. `bounds.longest` is not.
bool frame_of(const Grid& grid, const Bounds& bounds, Frame& frame) noexcept {
  const f64 metres_per_step = 1.0 / grid.steps_per_m;
  frame.spacing = static_cast<f32>(bounds.longest / static_cast<f64>(grid.resolution));
  for (u32 a = 0; a < 3; ++a) {
    const f64 origin = static_cast<f64>(axis_of(bounds.low, a)) -
                       static_cast<f64>(grid.slack[a]) * metres_per_step;
    if (std::abs(origin) > static_cast<f64>(std::numeric_limits<f32>::max())) return false;
    frame.origin[a] = static_cast<f32>(origin);
    if (!std::isfinite(frame.origin[a] + static_cast<f32>(grid.dims[a]) * frame.spacing))
      return false;
  }
  return true;
}

// Writes the kept cells as `build_lattice_volume` writes a cube: the same loops over the same grid
// points, each edge emitted when a kept cell holds both its ends. For a whole cube every test here
// passes and the particles, edges and tetrahedra come out in that function's own order.
void write_lattice(const Grid& grid, const Vector<u32>& nodes, const Frame& frame,
                   const LatticeCageOptions& options, LatticeCage& out) {
  const u32 nx = grid.dims[0] + 1;
  const u32 ny = grid.dims[1] + 1;
  const u32 nz = grid.dims[2] + 1;
  const f32 spacing = frame.spacing;
  const f32(&origin)[3] = frame.origin;
  for (u32 a = 0; a < 3; ++a)
    out.dims[a] = grid.dims[a];
  out.cell_size = spacing;
  out.origin = Vec3(origin[0], origin[1], origin[2]);

  LatticeVolume& lattice = out.lattice;
  lattice.vertices.reserve(out.report.elements);
  lattice.inverse_masses.assign(out.report.elements, 1.0f);
  const auto node = [&nodes, nx, ny](u32 x, u32 y, u32 z) { return nodes[(z * ny + y) * nx + x]; };
  for (u32 z = 0; z < nz; ++z)
    for (u32 y = 0; y < ny; ++y)
      for (u32 x = 0; x < nx; ++x)
        if (node(x, y, z) != k_no_node)
          lattice.vertices.push_back(Vec3(origin[0] + static_cast<f32>(x) * spacing,
                                          origin[1] + static_cast<f32>(y) * spacing,
                                          origin[2] + static_cast<f32>(z) * spacing));

  // Every pair below is written from its grid points and offsets: the first end is (x, y, z) plus
  // `p`, the second plus `q`, and the pair is an edge when one of the cells round it is kept.
  const auto add_edge = [&](u32 a, u32 b) {
    lattice.edges.push_back(SoftEdge{a, b, options.edge_compliance});
  };
  for (u32 axis = 0; axis < 3; ++axis) {
    const u32 d[3] = {axis == 0 ? 1u : 0u, axis == 1 ? 1u : 0u, axis == 2 ? 1u : 0u};
    for (u32 z = 0; z + d[2] < nz; ++z)
      for (u32 y = 0; y + d[1] < ny; ++y)
        for (u32 x = 0; x + d[0] < nx; ++x) {
          bool held = false;
          for (u32 k = 0; k < 4 && !held; ++k) {
            // The four cells round the edge: one back, or not, on each of the other two axes.
            i64 c[3] = {x, y, z};
            c[(axis + 1) % 3] -= k & 1;
            c[(axis + 2) % 3] -= k >> 1;
            held = grid.has(c[0], c[1], c[2]);
          }
          if (held) add_edge(node(x, y, z), node(x + d[0], y + d[1], z + d[2]));
        }
  }
  // Face diagonals, a plane at a time in the order xy, yz, xz; `flat` is the plane's normal axis.
  for (const u32 flat : {2u, 0u, 1u}) {
    const u32 u = flat == 0 ? 1u : 0u;
    const u32 v = flat == 2 ? 1u : 2u;
    const u32 d[3] = {flat == 0 ? 0u : 1u, flat == 1 ? 0u : 1u, flat == 2 ? 0u : 1u};
    for (u32 z = 0; z + d[2] < nz; ++z)
      for (u32 y = 0; y + d[1] < ny; ++y)
        for (u32 x = 0; x + d[0] < nx; ++x) {
          i64 below[3] = {x, y, z};
          below[flat] -= 1;
          if (!grid.has(x, y, z) && !grid.has(below[0], below[1], below[2])) continue;
          u32 pu[3] = {x, y, z};
          u32 pv[3] = {x, y, z};
          pu[u] += 1;
          pv[v] += 1;
          add_edge(node(x, y, z), node(x + d[0], y + d[1], z + d[2]));
          add_edge(node(pu[0], pu[1], pu[2]), node(pv[0], pv[1], pv[2]));
        }
  }

  const f32 volume_compliance =
      volume_compliance_for(options.volume_preservation, spacing, options.stiffness_pa);
  out.cells.reserve(grid.kept);
  lattice.volumes.reserve(6 * grid.kept);
  for (u32 z = 0; z < grid.dims[2]; ++z) {
    for (u32 y = 0; y < grid.dims[1]; ++y) {
      for (u32 x = 0; x < grid.dims[0]; ++x) {
        const u8 cell = grid.cells[grid.at(x, y, z)];
        if (cell == 0) continue;
        const bool centre = (cell & k_cell_centre) != 0;
        LatticeCageCell record;
        record.x = static_cast<u16>(x);
        record.y = static_cast<u16>(y);
        record.z = static_cast<u16>(z);
        record.centre_inside = centre ? u8{1} : u8{0};
        record.holds_surface = (cell & k_cell_surface) != 0 ? u8{1} : u8{0};
        out.cells.push_back(record);

        const u32 v000 = node(x, y, z);
        const u32 v100 = node(x + 1, y, z);
        const u32 v010 = node(x, y + 1, z);
        const u32 v110 = node(x + 1, y + 1, z);
        const u32 v001 = node(x, y, z + 1);
        const u32 v101 = node(x + 1, y, z + 1);
        const u32 v011 = node(x, y + 1, z + 1);
        const u32 v111 = node(x + 1, y + 1, z + 1);
        add_edge(v000, v111);
        add_edge(v100, v011);
        add_edge(v010, v101);
        add_edge(v110, v001);
        // build_lattice_volume's six, corner for corner: they share the (0,0,0)-(1,1,1) diagonal,
        // so neighbours agree on every face without a cell's orientation depending on its place.
        const u32 tets[6][4] = {{v000, v011, v001, v111}, {v000, v010, v011, v111},
                                {v000, v001, v101, v111}, {v000, v101, v100, v111},
                                {v000, v110, v010, v111}, {v000, v100, v110, v111}};
        for (const auto& tet : tets)
          lattice.volumes.push_back(
              SoftVolumeConstraint{{tet[0], tet[1], tet[2], tet[3]}, volume_compliance});

        // The sides with nothing beyond them, wound outwards.
        const auto quad = [&lattice](u32 a, u32 b, u32 c, u32 d) {
          for (const u32 corner : {a, b, c, a, c, d})
            lattice.faces.push_back(corner);
        };
        const i64 cx = x;
        const i64 cy = y;
        const i64 cz = z;
        if (!grid.has(cx, cy, cz - 1)) quad(v000, v010, v110, v100);
        if (!grid.has(cx, cy, cz + 1)) quad(v001, v101, v111, v011);
        if (!grid.has(cx - 1, cy, cz)) quad(v000, v001, v011, v010);
        if (!grid.has(cx + 1, cy, cz)) quad(v100, v110, v111, v101);
        if (!grid.has(cx, cy - 1, cz)) quad(v000, v100, v101, v001);
        if (!grid.has(cx, cy + 1, cz)) quad(v010, v011, v111, v110);
      }
    }
  }
  const bool cube = nx == ny && ny == nz && grid.kept == grid.cells.size();
  lattice.n = cube ? nx : 0;
}

LatticeCageStatus build(std::span<const Vec3> positions, std::span<const u32> indices,
                        const LatticeCageOptions& options, LatticeCage& out) {
  LatticeCageReport& report = out.report;
  const auto usable = [](f32 value) { return std::isfinite(value) && value >= 0.0f; };
  if (options.target_elements == 0 || !usable(options.min_feature) ||
      !usable(options.edge_compliance) || !usable(options.volume_preservation) ||
      !usable(options.stiffness_pa))
    return LatticeCageStatus::InvalidOptions;
  const CageSizeVerdict wanted = cage_size_verdict(options.target_elements, options.hero);
  if (wanted == CageSizeVerdict::Refused) return LatticeCageStatus::TargetRefused;

  Mesh mesh;
  if (const LatticeCageStatus status = read_mesh(positions, indices, mesh, report);
      status != LatticeCageStatus::Ok)
    return status;
  const Bounds bounds = bounds_of(mesh);
  if (!(bounds.longest > 0.0)) return LatticeCageStatus::NoVolume;
  // `frame_of` would refuse it too; here the cast to a cell size is never made.
  if (bounds.longest > static_cast<f64>(std::numeric_limits<f32>::max()))
    return LatticeCageStatus::NotFinite;

  Grid grid;
  Vector<u32> nodes;
  place_mesh(mesh, bounds, 1, grid);
  const f64 six = six_volumes(mesh, grid);
  if (six == 0.0) return LatticeCageStatus::NoVolume;
  report.inside_out = six < 0.0;
  report.mesh_volume_m3 =
      std::abs(six) / 6.0 / (grid.steps_per_m * grid.steps_per_m * grid.steps_per_m);

  // The most particles whose verdict is no worse than the target's own: a cage wider than one solve
  // group on an ambient volume is one that was asked for (ADR-0029).
  u32 ceiling = options.target_elements;
  while (cage_size_verdict(ceiling + 1, options.hero) <= wanted)
    ++ceiling;

  // The resolution whose count is nearest the target, the coarser of two as near. **Every
  // resolution that could be it is cut**, because the count does not always grow with the
  // resolution: a thin part that straddles a grid plane is in two layers and at the next resolution
  // in one, and a bisection would settle on whichever side it fell. A cut stops at the first cell
  // past what could still win, and the walk stops at whichever comes first of two bounds that only
  // rise: a piece reaches across every layer of its longest side, so R cells along it are R + 1
  // planes of at least four particles; and the cells of an earlier cut that no surface enters are
  // solid through, a volume that takes at least as many cells again as they are smaller. The first
  // is proved for one piece with no part of `unheld_vertices`' kind; elsewhere a layer may be
  // empty, and a finer resolution that is nearer could be passed over.
  u32 best = 0;
  u32 best_count = 0;
  u32 best_distance = ~0u;
  u64 solid_cells = 0;  // of the cut at `solid_resolution`
  u64 solid_resolution = 1;
  const auto distance = [&options](u32 count) {
    return count > options.target_elements ? count - options.target_elements
                                           : options.target_elements - count;
  };
  for (u32 resolution = 1; best_distance != 0; ++resolution) {
    u32 limit = ceiling;
    if (best != 0) limit = std::min(limit, options.target_elements + best_distance - 1);
    if (resolution > 1 && 4 * (resolution + 1) > limit) break;
    const u64 r = resolution;
    const u64 s = solid_resolution;
    if (solid_cells * r * r * r > limit * s * s * s) break;
    const u32 count = cut(mesh, bounds, resolution, limit, grid, nodes);
    if (count == 0) continue;
    u64 solid = 0;
    for (const u8 cell : grid.cells)
      if (cell == k_cell_centre) ++solid;
    if (solid * s * s * s > solid_cells * r * r * r) {
      solid_cells = solid;
      solid_resolution = r;
    }
    if (distance(count) >= best_distance) continue;
    best = resolution;
    best_count = count;
    best_distance = distance(count);
  }
  // One cell is eight particles and every verdict takes a solve group, so one was found.
  ENGINE_ASSERT(best != 0, "lattice cage: no resolution fits the ceiling");
  const u32 count = cut(mesh, bounds, best, best_count, grid, nodes);
  ENGINE_ASSERT(count == best_count, "lattice cage: a second cut differs from the first");

  report.resolution = best;
  report.elements = count;
  report.verdict = wanted;  // the count's own is never worse, by the ceiling
  for (const u8 cell : grid.cells) {
    if ((cell & k_cell_centre) != 0)
      ++report.centre_cells;
    else if (cell != 0)
      ++report.surface_cells;
  }
  report.cell_groups = count_groups(grid);
  report.unheld_vertices = count_unheld(grid);
  if (report.mesh_pieces > 1 && report.cell_groups > 1) return LatticeCageStatus::SeparatePieces;
  Frame frame;
  if (!frame_of(grid, bounds, frame)) return LatticeCageStatus::NotFinite;
  measure_gap(mesh, grid, options.min_feature, report);
  // Both volumes in cells: the mesh's six volumes were taken with one cell of 2^20 steps along the
  // longest side, and there are `best` along it now. Every factor of the first is exact.
  const f64 cells_in_one = static_cast<f64>(best) * static_cast<f64>(best) * static_cast<f64>(best);
  const f64 steps = static_cast<f64>(k_side_steps);
  report.cage_to_mesh_volume =
      6.0 * static_cast<f64>(grid.kept) * (steps * steps * steps) / (cells_in_one * std::abs(six));
  write_lattice(grid, nodes, frame, options, out);
  return LatticeCageStatus::Ok;
}

}  // namespace

const char* lattice_cage_status_name(LatticeCageStatus status) noexcept {
  switch (status) {
    case LatticeCageStatus::Ok: return "ok";
    case LatticeCageStatus::InvalidOptions: return "invalid_options";
    case LatticeCageStatus::TargetRefused: return "target_refused";
    case LatticeCageStatus::EmptyMesh: return "empty_mesh";
    case LatticeCageStatus::InvalidIndex: return "invalid_index";
    case LatticeCageStatus::NotFinite: return "not_finite";
    case LatticeCageStatus::OpenMesh: return "open_mesh";
    case LatticeCageStatus::InconsistentWinding: return "inconsistent_winding";
    case LatticeCageStatus::NoVolume: return "no_volume";
    case LatticeCageStatus::SeparatePieces: return "separate_pieces";
    case LatticeCageStatus::Count: break;
  }
  return "unknown";
}

LatticeCageStatus build_lattice_cage(std::span<const Vec3> positions, std::span<const u32> indices,
                                     const LatticeCageOptions& options, LatticeCage& out) {
  out = LatticeCage{};
  return build(positions, indices, options, out);
}

}  // namespace engine::physics

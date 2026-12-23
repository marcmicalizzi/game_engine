// The lattice cage cut from a closed mesh (lattice_cage.h, roadmap C47). The shapes are made with
// `engine::det`, so a mesh is the same bits on every toolchain and the pinned hashes at the end can
// be a statement about the cut.

#include "physics_test_support.h"

#include <core/containers/vector.h>
#include <core/hash/hash.h>
#include <core/jobs/job_system.h>
#include <core/math/deterministic.h>
#include <domain/physics/lattice_cage.h>
#include <domain/physics/physics.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <iomanip>
#include <limits>
#include <string>

using namespace engine;
using namespace engine::physics;
using namespace engine::physics::testing;

namespace {

constexpr f64 k_pi_d = 3.14159265358979323846;
constexpr f64 wide(f32 value) { return static_cast<f64>(value); }

struct TestMesh {
  Vector<Vec3> positions;
  Vector<u32> indices;

  void triangle(u32 a, u32 b, u32 c) {
    indices.push_back(a);
    indices.push_back(b);
    indices.push_back(c);
  }
  void quad(u32 a, u32 b, u32 c, u32 d) {
    triangle(a, b, c);
    triangle(a, c, d);
  }
};

LatticeCageStatus cut(const TestMesh& mesh, const LatticeCageOptions& options, LatticeCage& out) {
  return build_lattice_cage(mesh.positions, mesh.indices, options, out);
}

LatticeCageOptions aim(u32 target, bool hero = false) {
  LatticeCageOptions options;
  options.target_elements = target;
  options.hero = hero;
  return options;
}

// Appends a box, wound outwards.
void add_box(TestMesh& mesh, Vec3 low, Vec3 high) {
  const u32 base = mesh.positions.size();
  for (u32 corner = 0; corner < 8; ++corner)
    mesh.positions.push_back(Vec3((corner & 1) != 0 ? high.x : low.x,
                                  (corner & 2) != 0 ? high.y : low.y,
                                  (corner & 4) != 0 ? high.z : low.z));
  const u32 faces[6][4] = {{0, 2, 3, 1}, {4, 5, 7, 6}, {0, 4, 6, 2},
                           {1, 3, 7, 5}, {0, 1, 5, 4}, {2, 6, 7, 3}};
  for (const auto& f : faces)
    mesh.quad(base + f[0], base + f[1], base + f[2], base + f[3]);
}

f32 sin_of(f64 angle) { return static_cast<f32>(det::sin(angle)); }
f32 cos_of(f64 angle) { return static_cast<f32>(det::cos(angle)); }

// A sphere, or with `half` over 0 a capsule along y: the two halves moved apart, with a band
// between them. `rings` is even, so a ring lies on the equator and is doubled for the band.
TestMesh make_capsule(u32 rings, u32 segments, f32 radius, f32 half) {
  TestMesh mesh;
  mesh.positions.push_back(Vec3(0.0f, radius + half, 0.0f));
  u32 rows = 0;
  const auto row = [&](u32 r, f32 lift) {
    const f64 theta = k_pi_d * r / rings;
    for (u32 s = 0; s < segments; ++s) {
      const f64 phi = 2.0 * k_pi_d * s / segments;
      mesh.positions.push_back(Vec3(radius * sin_of(theta) * cos_of(phi),
                                    radius * cos_of(theta) + lift,
                                    radius * sin_of(theta) * sin_of(phi)));
    }
    ++rows;
  };
  for (u32 r = 1; r <= rings / 2; ++r)
    row(r, half);
  for (u32 r = half > 0.0f ? rings / 2 : rings / 2 + 1; r < rings; ++r)
    row(r, -half);
  mesh.positions.push_back(Vec3(0.0f, -radius - half, 0.0f));
  const auto at = [segments](u32 r, u32 s) { return 1 + r * segments + s % segments; };
  for (u32 s = 0; s < segments; ++s) {
    mesh.triangle(0, at(0, s + 1), at(0, s));
    for (u32 r = 0; r + 1 < rows; ++r)
      mesh.quad(at(r, s), at(r, s + 1), at(r + 1, s + 1), at(r + 1, s));
    mesh.triangle(at(rows - 1, s), at(rows - 1, s + 1), mesh.positions.size() - 1);
  }
  return mesh;
}
TestMesh make_sphere(u32 rings, u32 segments, f32 radius) {
  return make_capsule(rings, segments, radius, 0.0f);
}

// A ring in the xz plane, `ring` from its axis to the tube's middle and `tube` thick from there.
TestMesh make_torus(u32 around, u32 across, f32 ring, f32 tube) {
  TestMesh mesh;
  for (u32 i = 0; i < around; ++i) {
    const f64 u = 2.0 * k_pi_d * i / around;
    for (u32 j = 0; j < across; ++j) {
      const f64 v = 2.0 * k_pi_d * j / across;
      const f32 out = ring + tube * cos_of(v);
      mesh.positions.push_back(Vec3(out * cos_of(u), tube * sin_of(v), out * sin_of(u)));
    }
  }
  const auto at = [=](u32 i, u32 j) { return (i % around) * across + j % across; };
  for (u32 i = 0; i < around; ++i)
    for (u32 j = 0; j < across; ++j)
      mesh.quad(at(i, j), at(i, j + 1), at(i + 1, j + 1), at(i + 1, j));
  return mesh;
}

// |x| + |y| + |z| <= 1: corners and edges exactly on the rays from every cell centre at an odd
// resolution, which is where a crossing count goes wrong first.
TestMesh make_octahedron() {
  TestMesh mesh;
  mesh.positions = {Vec3(1, 0, 0),  Vec3(-1, 0, 0), Vec3(0, 1, 0),
                    Vec3(0, -1, 0), Vec3(0, 0, 1),  Vec3(0, 0, -1)};
  for (u32 octant = 0; octant < 8; ++octant) {
    const u32 x = octant & 1;
    const u32 y = 2 + ((octant >> 1) & 1);
    const u32 z = 4 + (octant >> 2);
    const u32 flips = x + (y - 2) + (z - 4);
    if (flips % 2 == 0)
      mesh.triangle(x, y, z);
    else
      mesh.triangle(x, z, y);
  }
  return mesh;
}

f64 cage_volume(const LatticeCage& cage) {
  const f64 h = wide(cage.cell_size);
  return static_cast<f64>(cage.cells.size()) * h * h * h;
}

bool keeps(const LatticeCage& cage, u32 x, u32 y, u32 z) {
  for (const LatticeCageCell& c : cage.cells)
    if (c.x == x && c.y == y && c.z == z) return true;
  return false;
}

// Whether a point is in the closed union of the kept cells, to within `slack` metres.
bool holds(const LatticeCage& cage, Vec3 p, f64 slack) {
  const f64 h = wide(cage.cell_size);
  const f64 at[3] = {wide(p.x) - wide(cage.origin.x), wide(p.y) - wide(cage.origin.y),
                     wide(p.z) - wide(cage.origin.z)};
  for (const LatticeCageCell& c : cage.cells) {
    const f64 low[3] = {c.x * h, c.y * h, c.z * h};
    bool in = true;
    for (u32 a = 0; a < 3; ++a)
      in = in && at[a] >= low[a] - slack && at[a] <= low[a] + h + slack;
    if (in) return true;
  }
  return false;
}

// The step of the integer grid the cut is made on, and the float rounding of a corner of the cage:
// what "contains" is held to.
f64 cut_step(const LatticeCage& cage) {
  return cage.report.resolution * wide(cage.cell_size) * (1.0 / (1 << 20) + 4.0 / (1 << 24));
}

u32 vertices_outside(const TestMesh& mesh, const LatticeCage& cage) {
  u32 outside = 0;
  for (const Vec3 p : mesh.positions)
    if (!holds(cage, p, cut_step(cage))) ++outside;
  CHECK(cage.report.unheld_vertices == outside);  // the report's own count is the same
  return outside;
}

// V - E + F of the cage's outer surface, over the particles that surface uses: 2 for a ball and 0
// for a ring, where no two cells meet at an edge alone.
i64 euler_characteristic(const LatticeCage& cage) {
  Vector<u32> used(cage.lattice.faces.begin(), cage.lattice.faces.end());
  std::sort(used.begin(), used.end());
  used.erase(std::unique(used.begin(), used.end()), used.end());
  Vector<u64> edges;
  for (u32 i = 0; i < cage.lattice.faces.size(); i += 3)
    for (u32 k = 0; k < 3; ++k) {
      const u64 a = cage.lattice.faces[i + k];
      const u64 b = cage.lattice.faces[i + (k + 1) % 3];
      edges.push_back(a < b ? (a << 32) | b : (b << 32) | a);
    }
  std::sort(edges.begin(), edges.end());
  edges.erase(std::unique(edges.begin(), edges.end()), edges.end());
  return i64{used.size()} - i64{edges.size()} + i64{cage.lattice.faces.size() / 3};
}

f64 surface_volume(std::span<const Vec3> points, std::span<const u32> faces) {
  f64 six_v = 0.0;
  for (usize i = 0; i + 2 < faces.size(); i += 3)
    six_v +=
        static_cast<f64>(dot(points[faces[i]], cross(points[faces[i + 1]], points[faces[i + 2]])));
  return six_v / 6.0;
}

// Every byte a consumer reads: particles, edges, tetrahedra, faces, cells and the grid.
u64 cage_hash(const LatticeCage& cage) {
  u64 h = hash_bytes(cage.dims, sizeof(cage.dims));
  const auto add = [&h](const auto& items) {
    h = hash_bytes(items.data(), items.size() * sizeof(items[0]), h);
  };
  add(cage.lattice.vertices);
  add(cage.lattice.inverse_masses);
  add(cage.lattice.edges);
  add(cage.lattice.volumes);
  add(cage.lattice.faces);
  add(cage.cells);
  h = hash_bytes(&cage.cell_size, sizeof(cage.cell_size), h);
  h = hash_bytes(&cage.origin, sizeof(cage.origin), h);
  h = hash_bytes(&cage.report.missed_area_m2, sizeof(f64), h);
  return hash_bytes(&cage.report.worst_gap_m, sizeof(f64), h);
}

// The outer faces as a sorted list of quads (two triangles each), which is the stated permutation:
// the fixture emits them side by side of the cube, the cut cell by cell.
Vector<std::array<u32, 6>> sorted_quads(const LatticeVolume& lattice) {
  Vector<std::array<u32, 6>> quads;
  for (u32 i = 0; i + 5 < lattice.faces.size(); i += 6) {
    std::array<u32, 6> q;
    for (u32 k = 0; k < 6; ++k)
      q[k] = lattice.faces[i + k];
    quads.push_back(q);
  }
  std::sort(quads.begin(), quads.end());
  return quads;
}

}  // namespace

TEST_CASE("physics: a cage cut from a box on the grid is build_lattice_volume's cage (C47)") {
  // The anchor. Fails if a cell is lost or gained at a face that lies in a grid plane, or if a
  // particle, an edge, a tetrahedron or a winding is made or ordered another way.
  struct Case {
    u32 n;
    f32 spacing;
  };
  for (const Case c : {Case{2, 0.5f}, Case{3, 0.1f}, Case{4, 0.4f / 3.0f}, Case{5, 0.2f},
                       Case{6, 0.08f}, Case{7, 0.07f}, Case{9, 0.05f}}) {
    CAPTURE(c.n);
    const LatticeCageOptions options = aim(c.n * c.n * c.n, true);
    const LatticeVolume fixture = build_lattice_volume(
        c.n, c.spacing, options.edge_compliance,
        volume_compliance_for(options.volume_preservation, c.spacing, options.stiffness_pa));
    TestMesh mesh;
    add_box(mesh, fixture.vertices.front(), fixture.vertices.back());
    LatticeCage cage;
    REQUIRE(cut(mesh, options, cage) == LatticeCageStatus::Ok);
    CHECK(cage.cell_size == c.spacing);
    CHECK(cage.lattice.n == c.n);
    CHECK(cage.report.resolution == c.n - 1);
    CHECK(cage.report.elements == c.n * c.n * c.n);
    CHECK(cage.report.surface_cells == 0);
    CHECK(cage.report.missed_area_m2 == 0.0);
    CHECK(cage.report.worst_gap_m == 0.0);
    CHECK(cage.report.cage_to_mesh_volume == 1.0);

    REQUIRE(cage.lattice.vertices.size() == fixture.vertices.size());
    u32 moved = 0;
    for (u32 i = 0; i < fixture.vertices.size(); ++i) {
      const Vec3 a = cage.lattice.vertices[i];
      const Vec3 b = fixture.vertices[i];
      if (a.x != b.x || a.y != b.y || a.z != b.z) ++moved;
      if (cage.lattice.inverse_masses[i] != fixture.inverse_masses[i]) ++moved;
    }
    CHECK(moved == 0);
    REQUIRE(cage.lattice.edges.size() == fixture.edges.size());
    u32 edges_differ = 0;
    for (u32 i = 0; i < fixture.edges.size(); ++i) {
      const SoftEdge& a = cage.lattice.edges[i];
      const SoftEdge& b = fixture.edges[i];
      if (a.a != b.a || a.b != b.b || a.compliance != b.compliance) ++edges_differ;
    }
    CHECK(edges_differ == 0);
    REQUIRE(cage.lattice.volumes.size() == fixture.volumes.size());
    u32 volumes_differ = 0;
    for (u32 i = 0; i < fixture.volumes.size(); ++i) {
      const SoftVolumeConstraint& a = cage.lattice.volumes[i];
      const SoftVolumeConstraint& b = fixture.volumes[i];
      if (!std::equal(a.vertex, a.vertex + 4, b.vertex) || a.compliance != b.compliance)
        ++volumes_differ;
    }
    CHECK(volumes_differ == 0);
    REQUIRE(cage.lattice.faces.size() == fixture.faces.size());
    CHECK(sorted_quads(cage.lattice) == sorted_quads(fixture));
  }
}

TEST_CASE("physics: the cut's inside test is exact where a ray meets corners and edges (C47)") {
  // On the octahedron both questions have an answer in whole numbers: with cell i's centre at
  // (2i + 1 - R) / R, the centre is inside when the three |2i + 1 - R| sum to under R, and the cell
  // meets the solid when its nearest point does. Neither sum can equal R by parity in the first
  // case, and touching counts as apart in the second. Fails on a crossing counted twice or dropped
  // at a shared edge, and on a cell that is only touched being kept.
  const TestMesh mesh = make_octahedron();
  Vector<u32> seen;
  for (u32 target = 8; target <= 800; target += 8) {
    LatticeCage cage;
    REQUIRE(cut(mesh, aim(target, true), cage) == LatticeCageStatus::Ok);
    const i64 r = cage.report.resolution;
    if (std::find(seen.begin(), seen.end(), cage.report.resolution) != seen.end()) continue;
    seen.push_back(cage.report.resolution);
    CAPTURE(r);
    REQUIRE(cage.dims[0] == r);
    REQUIRE(cage.dims[1] == r);
    REQUIRE(cage.dims[2] == r);
    u32 expected = 0;
    u32 centres = 0;
    u32 wrong = 0;
    u32 next = 0;
    for (i64 z = 0; z < r; ++z)
      for (i64 y = 0; y < r; ++y)
        for (i64 x = 0; x < r; ++x) {
          i64 centre = 0;
          i64 nearest = 0;
          for (const i64 i : {x, y, z}) {
            const i64 off = std::abs(2 * i + 1 - r);
            centre += off;
            nearest += std::max<i64>(off - 1, 0);
          }
          if (centre < r) ++centres;
          if (nearest >= r) continue;
          ++expected;
          // The cells are in grid order, so the next one is this one or the masks differ.
          if (next >= cage.cells.size()) {
            ++wrong;
            continue;
          }
          const LatticeCageCell& c = cage.cells[next++];
          if (c.x != x || c.y != y || c.z != z || (c.centre_inside != 0) != (centre < r)) ++wrong;
        }
    CHECK(wrong == 0);
    CHECK(cage.cells.size() == expected);
    CHECK(cage.report.centre_cells == centres);
  }
  CHECK(seen.size() >= 6);  // odd and even resolutions both
}

TEST_CASE("physics: a cut cage contains its sphere or capsule and its volume closes on it (C47)") {
  // The counts and the ratio of the cage's volume to the mesh's are held to the measured figures
  // themselves, the ones the grounding page tables. The ratio has no tolerance: the mesh's signed
  // volume is an exact integer sum split over two i64s, so neither the order of the triangles nor
  // the compiler matters, and the only roundings are that sum's turn to an f64 where it is past
  // 2^53, one product and one division, each the same on every compiler. Any cell gained or lost
  // moves it. Beside them stand limits of the geometry, which are not the measured figures and are
  // far above them: a cell is kept only if it meets the solid, so the cage lies within a cell's
  // diagonal, sqrt(3) h, of it, and inside the solid dilated by that (Steiner's formula, exact for
  // a sphere and a capsule). They shrink with the cell; the ratio need not at every step. Fails if
  // a cell that misses the solid is kept, if one that holds a vertex is lost, or if the centre test
  // is wrong: the cells with their centres inside are held to the same dilation inwards and
  // outwards by half a diagonal.
  constexpr f64 k_radius = 0.3;
  const auto volume = [](f64 r, f64 half) {
    return 4.0 / 3.0 * k_pi_d * r * r * r + k_pi_d * r * r * 2.0 * half;
  };
  struct Measured {
    u32 target;
    u32 elements;
    u32 centre_cells;
    u32 surface_cells;
    f64 ratio;
  };
  constexpr Measured k_sphere[] = {{64, 64, 19, 8, 1.9199459510948029},
                                   {256, 208, 81, 36, 1.7970694102247355},
                                   {800, 613, 280, 128, 1.529956929778671}};
  constexpr Measured k_capsule[] = {{64, 45, 16, 0, 1.7725825318244646},
                                    {256, 225, 80, 48, 1.7725825318244646},
                                    {800, 654, 360, 76, 1.4070932797004398}};
  for (const f64 half : {0.0, 0.35}) {
    CAPTURE(half);
    const TestMesh mesh = make_capsule(32, 48, 0.3f, static_cast<f32>(half));
    f64 last_bound = std::numeric_limits<f64>::infinity();
    f32 last_cell = std::numeric_limits<f32>::infinity();
    for (const Measured& measured : half > 0.0 ? k_capsule : k_sphere) {
      const u32 target = measured.target;
      CAPTURE(target);
      LatticeCage cage;
      REQUIRE(cut(mesh, aim(target, target > 256), cage) == LatticeCageStatus::Ok);
      const f64 h = wide(cage.cell_size);
      const f64 solid = volume(k_radius, half);
      const f64 ratio = cage.report.cage_to_mesh_volume;
      const f64 bound = volume(k_radius + std::sqrt(3.0) * h, half) / cage.report.mesh_volume_m3;
      const f64 centred = cage.report.centre_cells * h * h * h;
      MESSAGE("half " << half << " target " << target << ": elements " << cage.report.elements
                      << ", resolution " << cage.report.resolution << ", cell " << h << " m, cells "
                      << cage.report.centre_cells << " + " << cage.report.surface_cells
                      << ", centred/solid " << centred / solid << ", cage/mesh "
                      << std::setprecision(17) << ratio << std::setprecision(6)
                      << " where geometry allows " << bound << ", missed "
                      << cage.report.missed_area_m2 / cage.report.mesh_area_m2 << ", worst gap "
                      << cage.report.worst_gap_m);
      CHECK(cage.report.elements == measured.elements);
      CHECK(cage.report.centre_cells == measured.centre_cells);
      CHECK(cage.report.surface_cells == measured.surface_cells);
      CHECK(ratio == measured.ratio);
      // The field is what it says: the cells' own volume over the mesh's, the cell's size a float.
      CHECK(ratio == doctest::Approx(cage_volume(cage) / cage.report.mesh_volume_m3).epsilon(1e-6));
      CHECK(cage.report.verdict == CageSizeVerdict::Ok);
      CHECK(cage.report.elements == cage.lattice.vertices.size());
      CHECK(cage.cells.size() == cage.report.centre_cells + cage.report.surface_cells);
      CHECK(cage_volume(cage) >= cage.report.mesh_volume_m3);
      // Limits of the geometry, not measured figures: those are the four above.
      CHECK(ratio < bound);
      CHECK(centred < volume(k_radius + std::sqrt(0.75) * h, half));
      CHECK(centred > volume(k_radius - std::sqrt(0.75) * h, half));
      CHECK(bound < last_bound);
      CHECK(cage.cell_size < last_cell);
      last_bound = bound;
      last_cell = cage.cell_size;
      // The mesh is inscribed in the solid, so its volume is just under the closed form's.
      CHECK(cage.report.mesh_volume_m3 < solid);
      CHECK(cage.report.mesh_volume_m3 > 0.98 * solid);

      CHECK(vertices_outside(mesh, cage) == 0);
      CHECK(cage.report.cell_groups == 1);
      CHECK(euler_characteristic(cage) == 2);
      // The faces are a closed, outward surface round exactly the kept cells.
      CHECK(surface_volume(cage.lattice.vertices, cage.lattice.faces) ==
            doctest::Approx(cage_volume(cage)).epsilon(1e-4));
      // Every tetrahedron is a sixth of a cell.
      u32 bad_tets = 0;
      for (const SoftVolumeConstraint& v : cage.lattice.volumes) {
        const Vec3 a = cage.lattice.vertices[v.vertex[0]];
        const f64 six = std::abs(wide(dot(cage.lattice.vertices[v.vertex[1]] - a,
                                          cross(cage.lattice.vertices[v.vertex[2]] - a,
                                                cage.lattice.vertices[v.vertex[3]] - a))));
        if (std::abs(six / (h * h * h) - 1.0) > 1e-3) ++bad_tets;
      }
      CHECK(bad_tets == 0);
    }
  }
}

TEST_CASE("physics: a cut's count is the nearest any resolution gives (C47)") {
  // Every fourth target's answer against every count any target found: fails if the search settles
  // for one resolution where another it could have used is nearer. It also shows why the search is
  // not a bisection: somewhere a finer grid has fewer particles.
  struct Found {
    u32 resolution;
    u32 elements;
  };
  u32 falls = 0;
  // A wheel on its axle: an even number of cells puts the thin wheel across a grid plane and in two
  // layers, an odd number in one.
  TestMesh wheel;
  add_box(wheel, Vec3(-0.5f, -0.02f, -0.02f), Vec3(0.5f, 0.02f, 0.02f));
  add_box(wheel, Vec3(-0.01f, -0.45f, -0.45f), Vec3(0.01f, 0.45f, 0.45f));
  for (const TestMesh& mesh : {make_sphere(12, 16, 0.3f), make_torus(24, 12, 0.3f, 0.08f), wheel}) {
    Vector<Found> found;
    Vector<u32> answers;
    for (u32 target = 8; target <= 256; target += 4) {
      LatticeCage cage;
      REQUIRE(cut(mesh, aim(target), cage) == LatticeCageStatus::Ok);
      CHECK(cage.report.elements <= k_cage_elements_default);
      answers.push_back(cage.report.elements);
      bool known = false;
      for (const Found& f : found)
        known = known || f.resolution == cage.report.resolution;
      if (!known) found.push_back(Found{cage.report.resolution, cage.report.elements});
    }
    const auto off = [](u32 a, u32 b) { return a > b ? a - b : b - a; };
    u32 beaten = 0;
    for (u32 i = 0; i < answers.size(); ++i)
      for (const Found& f : found)
        if (off(f.elements, 8 + 4 * i) < off(answers[i], 8 + 4 * i)) ++beaten;
    CHECK(beaten == 0);
    for (const Found& a : found)
      for (const Found& b : found)
        if (a.resolution < b.resolution && a.elements > b.elements) {
          ++falls;
          MESSAGE("resolution " << a.resolution << " has " << a.elements << " particles, "
                                << b.resolution << " has " << b.elements);
        }
  }
  CHECK(falls > 0);

  // By name: 93 particles at 4 cells, 88 at 5, 183 at 6 and 152 at 7, so 160 is past a step that
  // comes no nearer and one that is as far over.
  LatticeCage cage;
  REQUIRE(cut(wheel, aim(160), cage) == LatticeCageStatus::Ok);
  CHECK(cage.report.resolution == 7);
  CHECK(cage.report.elements == 152);
}

TEST_CASE("physics: a cage over one solve group is built only when its target asks (C47)") {
  // ADR-0029: no cage over one solve group on an ambient volume that nobody authored, a warning on
  // one that was, and past the most refused on any. Fails if the default target gives a wide cage,
  // if one asked for is refused, if the warning follows the count and not the target, or if a
  // refused count is built.
  const TestMesh ring = make_torus(24, 12, 0.3f, 0.08f);
  LatticeCage cage;
  // 216 particles at 8 cells and 276 at 9, which is nearer to the default.
  REQUIRE(cut(ring, LatticeCageOptions{}, cage) == LatticeCageStatus::Ok);
  CHECK(cage.report.resolution == 8);
  CHECK(cage.report.elements == 216);
  CHECK(cage.report.verdict == CageSizeVerdict::Ok);
  // On a hero no width is a warning, so the nearer one is taken; on an ambient volume one particle
  // more is a target that asks for it.
  REQUIRE(cut(ring, aim(k_cage_elements_default, true), cage) == LatticeCageStatus::Ok);
  CHECK(cage.report.elements == 276);
  CHECK(cage.report.verdict == CageSizeVerdict::Ok);
  REQUIRE(cut(ring, aim(k_cage_elements_default + 1), cage) == LatticeCageStatus::Ok);
  CHECK(cage.report.elements == 276);
  CHECK(cage.report.verdict == CageSizeVerdict::Wide);

  // A target of 300 whose nearest count is 256 (the next is 425): one solve group, and the warning
  // all the same, because the target asked for more. The cage is the default target's.
  const TestMesh capsule = make_capsule(32, 48, 0.12f, 0.5f);
  LatticeCage narrow;
  REQUIRE(cut(capsule, LatticeCageOptions{}, narrow) == LatticeCageStatus::Ok);
  CHECK(narrow.report.verdict == CageSizeVerdict::Ok);
  REQUIRE(cut(capsule, aim(300), cage) == LatticeCageStatus::Ok);
  CHECK(cage.report.elements == 256);
  CHECK(cage.report.verdict == CageSizeVerdict::Wide);
  CHECK(cage_hash(cage) == cage_hash(narrow));
  REQUIRE(cut(capsule, aim(300, true), cage) == LatticeCageStatus::Ok);
  CHECK(cage.report.elements == 256);
  CHECK(cage.report.verdict == CageSizeVerdict::Ok);

  // A box twice as long as it is wide has 637 particles at 12 cells and 896 at 13, which is nearer
  // to 800 and refused. The flag moves no cell there.
  TestMesh box;
  add_box(box, Vec3(0, 0, 0), Vec3(2, 1, 1));
  for (const bool hero : {false, true}) {
    REQUIRE(cut(box, aim(k_cage_elements_max, hero), cage) == LatticeCageStatus::Ok);
    CHECK(cage.report.elements == 637);
    CHECK(cage.report.verdict == (hero ? CageSizeVerdict::Ok : CageSizeVerdict::Wide));
    CHECK(cut(box, aim(k_cage_elements_max + 1, hero), cage) == LatticeCageStatus::TargetRefused);
  }
}

TEST_CASE("physics: a cell the surface only touches is not in the cage (C47)") {
  // Half of a flat square of 2 m, cut along the diagonal, on cells of 1 m: the cut passes through
  // the middle corner, so the cell on its far side is touched along one edge and no more, while the
  // planes of the plate's two faces, and those faces' boxes, run right through it. Fails if a cell
  // is kept for a triangle's plane or box, or for touching.
  TestMesh mesh;
  for (const f32 z : {0.0f, 0.5f}) {
    mesh.positions.push_back(Vec3(0, 2, z));
    mesh.positions.push_back(Vec3(2, 0, z));
    mesh.positions.push_back(Vec3(2, 2, z));
  }
  mesh.triangle(0, 2, 1);
  mesh.triangle(3, 4, 5);
  for (u32 k = 0; k < 3; ++k)
    mesh.quad(k, (k + 1) % 3, 3 + (k + 1) % 3, 3 + k);
  LatticeCage cage;
  REQUIRE(cut(mesh, aim(16), cage) == LatticeCageStatus::Ok);
  REQUIRE(cage.report.resolution == 2);
  CHECK_FALSE(cage.report.inside_out);
  CHECK(cage.report.elements == 16);
  CHECK(cage.cells.size() == 3);
  CHECK_FALSE(keeps(cage, 0, 0, 0));
  CHECK(vertices_outside(mesh, cage) == 0);
}

TEST_CASE("physics: a flap with no thickness in a grid plane is counted, not held (C47)") {
  // The one way a mesh gets out of its cage: a sheet and its back, in the plane of the box's
  // bottom, are inside no cell and have no solid behind them. Fails if the vertices left out are
  // not reported, or if one a kept cell touches is.
  TestMesh mesh;
  add_box(mesh, Vec3(0, 0, 0), Vec3(1, 1, 1));
  // From the edge (1, 0, 0)-(1, 1, 0), corners 1 and 3, out to x = 2.
  mesh.positions.push_back(Vec3(2, 0, 0));
  mesh.positions.push_back(Vec3(2, 1, 0));
  mesh.quad(1, 8, 9, 3);
  mesh.quad(1, 3, 9, 8);
  LatticeCage cage;
  REQUIRE(cut(mesh, aim(256), cage) == LatticeCageStatus::Ok);
  CHECK(cage.report.resolution == 10);
  CHECK(cage.report.elements == 216);
  CHECK(cage.cells.size() == 125);
  CHECK(cage.report.unheld_vertices == 2);
  CHECK(vertices_outside(mesh, cage) == 2);
  // The distance to the cage's surface does not see it.
  CHECK(cage.report.worst_gap_m == 0.0);

  // Turned up out of the plane, the same flap is held.
  mesh.positions[8].z = 0.25f;
  mesh.positions[9].z = 0.25f;
  REQUIRE(cut(mesh, aim(256), cage) == LatticeCageStatus::Ok);
  CHECK(vertices_outside(mesh, cage) == 0);
}

TEST_CASE("physics: boxes joined at an edge are one mesh and two groups of cells (C47)") {
  // One piece through its shared corners, so it is one cage and not refused, though no face joins
  // the cells. Fails if the groups are not reported or the piece is split.
  TestMesh mesh;
  add_box(mesh, Vec3(0, 0, 0), Vec3(1, 1, 1));
  add_box(mesh, Vec3(1, 1, 0), Vec3(2, 2, 1));
  LatticeCage cage;
  REQUIRE(cut(mesh, aim(256), cage) == LatticeCageStatus::Ok);
  CHECK(cage.report.mesh_pieces == 1);
  CHECK(cage.report.cell_groups == 2);
  CHECK(vertices_outside(mesh, cage) == 0);
}

TEST_CASE("physics: a centre on a sloping face is in the solid on its +y side, then +z (C47)") {
  // The two halves of a flat 2 m square on cells of 1 m, cut corner to corner, so that the face
  // between them runs through the centres of the two cells on the diagonal. The stated step goes
  // to +y first and +z second, both before +x, so those centres are the upper half's and not the
  // lower's. Fails if either step is dropped: +x then decides, the other way.
  for (const bool in_z : {false, true}) {
    for (const bool upper : {false, true}) {
      CAPTURE(in_z);
      CAPTURE(upper);
      // Corners in (x, height), the third the half's own.
      const f32 corner[3][2] = {{0, 0}, {2, 2}, {upper ? 0.0f : 2.0f, upper ? 2.0f : 0.0f}};
      TestMesh mesh;
      for (const f32 depth : {0.0f, 0.5f})
        for (const auto& c : corner)
          mesh.positions.push_back(in_z ? Vec3(c[0], depth, c[1]) : Vec3(c[0], c[1], depth));
      mesh.triangle(0, 2, 1);
      mesh.triangle(3, 4, 5);
      for (u32 k = 0; k < 3; ++k)
        mesh.quad(k, (k + 1) % 3, 3 + (k + 1) % 3, 3 + k);
      LatticeCage cage;
      REQUIRE(cut(mesh, aim(16), cage) == LatticeCageStatus::Ok);
      REQUIRE(cage.report.resolution == 2);
      REQUIRE(cage.cells.size() == 3);
      CHECK(cage.report.centre_cells == (upper ? 3u : 1u));
      for (const LatticeCageCell& c : cage.cells) {
        const bool diagonal = c.x == (in_z ? c.z : c.y);
        CHECK((c.centre_inside != 0) == (upper || !diagonal));
      }
    }
  }
}

TEST_CASE("physics: a cut cage keeps a ring's hole open (C47)") {
  // Fails if the crossings along a ray that passes the tube twice are miscounted, or if cells that
  // miss the solid are kept: the surface of the cage is then not a ring's.
  const TestMesh mesh = make_torus(64, 32, 0.3f, 0.1f);
  LatticeCage cage;
  REQUIRE(cut(mesh, aim(512, true), cage) == LatticeCageStatus::Ok);
  CHECK(cage.report.mesh_volume_m3 ==
        doctest::Approx(2.0 * k_pi_d * k_pi_d * 0.3 * 0.01).epsilon(0.02));
  const f64 h = wide(cage.cell_size);
  u32 off_the_tube = 0;
  for (const LatticeCageCell& c : cage.cells) {
    const f64 x = wide(cage.origin.x) + (c.x + 0.5) * h;
    const f64 y = wide(cage.origin.y) + (c.y + 0.5) * h;
    const f64 z = wide(cage.origin.z) + (c.z + 0.5) * h;
    const f64 from_ring = std::sqrt(x * x + z * z) - 0.3;
    const f64 distance = std::sqrt(from_ring * from_ring + y * y) - 0.1;
    if (distance > std::sqrt(0.75) * h) ++off_the_tube;
    if (c.centre_inside != 0 && distance > 1e-6) ++off_the_tube;
  }
  CHECK(off_the_tube == 0);
  for (u32 y = 0; y < cage.dims[1]; ++y)
    CHECK_FALSE(keeps(cage, cage.dims[0] / 2, y, cage.dims[2] / 2));
  CHECK(vertices_outside(mesh, cage) == 0);
  CHECK(cage.report.cell_groups == 1);
  CHECK(euler_characteristic(cage) == 0);
}

TEST_CASE("physics: a plate thinner than a cell is one layer that says what it misses (C47)") {
  // 1 m x 1 m x 2 cm on a cell of 10 cm: the plate stands in the middle of its layer, 4 cm from
  // either face of the cage. Fails if the layer is lost, doubled, or passed off as a good fit.
  TestMesh mesh;
  add_box(mesh, Vec3(-0.5f, -0.5f, -0.01f), Vec3(0.5f, 0.5f, 0.01f));
  LatticeCage cage;
  REQUIRE(cut(mesh, aim(256), cage) == LatticeCageStatus::Ok);
  CHECK(cage.dims[2] == 1);
  CHECK(cage.report.resolution == 10);
  CHECK(cage.report.elements == 242);
  CHECK(cage.cells.size() == 100);
  CHECK(cage.report.mesh_area_m2 == doctest::Approx(2.08).epsilon(1e-4));
  CHECK(cage.report.worst_gap_m == doctest::Approx(0.04).epsilon(1e-3));
  // Five times the plate, but that its 2 cm are a whole number of the grid's steps, 20972 and not
  // 20971.52. No tolerance, as for the sphere's.
  CHECK(cage.report.cage_to_mesh_volume == 4.9998855617013165);
  MESSAGE("plate: missed " << std::setprecision(17) << cage.report.missed_area_m2 << " of "
                           << cage.report.mesh_area_m2 << std::setprecision(6) << " m2");
  // Both faces but for the 2 cm nearest the rim, where the cage's side is the nearer: 1.843 m2, and
  // what the samples' width adds to it. Each sample is a square metre halved a whole number of
  // times, so the sum is exact too.
  CHECK(cage.report.missed_area_m2 == 1.876953125);
  CHECK(vertices_outside(mesh, cage) == 0);

  // Asked about 5 cm instead, nothing is farther than that.
  LatticeCageOptions coarse = aim(256);
  coarse.min_feature = 0.05f;
  REQUIRE(cut(mesh, coarse, cage) == LatticeCageStatus::Ok);
  CHECK(cage.report.missed_area_m2 == 0.0);

  // And where no centre is inside, the surface alone keeps the cells: a leaning plate a fiftieth of
  // a cell thick is still one piece that holds every vertex.
  TestMesh leaning;
  add_box(leaning, Vec3(-0.5f, -0.5f, 0.0f), Vec3(0.5f, 0.5f, 0.002f));
  for (Vec3& p : leaning.positions)
    p.z += 0.37f * p.x + 0.11f * p.y;
  REQUIRE(cut(leaning, aim(256), cage) == LatticeCageStatus::Ok);
  CHECK(cage.report.surface_cells > cage.report.centre_cells);
  CHECK(cage.report.cell_groups == 1);
  CHECK(vertices_outside(leaning, cage) == 0);
}

TEST_CASE("physics: a mesh no cage can be cut from is refused by name (C47)") {
  LatticeCage cage;
  const auto refused = [&cage](const TestMesh& mesh, LatticeCageStatus status) {
    const LatticeCageStatus got = cut(mesh, aim(256), cage);
    INFO(lattice_cage_status_name(got) << " for " << lattice_cage_status_name(status));
    CHECK(got == status);
    CHECK(cage.lattice.vertices.empty());
    CHECK(cage.cells.empty());
    CHECK(cage.report.cage_to_mesh_volume == 0.0);
  };
  TestMesh box;
  add_box(box, Vec3(-1, -1, -1), Vec3(1, 1, 1));

  refused(TestMesh{}, LatticeCageStatus::EmptyMesh);

  // Open: a triangle taken away leaves its three edges, and the count says so.
  TestMesh open = box;
  open.indices.resize(open.indices.size() - 3);
  refused(open, LatticeCageStatus::OpenMesh);
  CHECK(cage.report.open_edges == 3);

  // A whole side of the box taken away, two triangles: the edge between them is gone, not open.
  open = box;
  open.indices.resize(open.indices.size() - 6);
  refused(open, LatticeCageStatus::OpenMesh);
  CHECK(cage.report.open_edges == 4);

  TestMesh turned = box;
  std::swap(turned.indices[0], turned.indices[1]);
  refused(turned, LatticeCageStatus::InconsistentWinding);
  CHECK(cage.report.open_edges == 0);
  CHECK(cage.report.misoriented_edges == 3);

  TestMesh bad = box;
  bad.indices[5] = 8;
  refused(bad, LatticeCageStatus::InvalidIndex);
  bad = box;
  bad.indices.pop_back();
  refused(bad, LatticeCageStatus::InvalidIndex);
  bad = box;
  bad.positions[3].y = std::numeric_limits<f32>::quiet_NaN();
  refused(bad, LatticeCageStatus::NotFinite);
  bad.positions[3].y = std::numeric_limits<f32>::infinity();
  refused(bad, LatticeCageStatus::NotFinite);

  // Finite, but not the cage: a box whose side is past an f32, and one whose layers stand past it
  // once the mesh is in the middle of them (a cell of 1.5e38 m round a slab at -3.4e38). Fails if
  // an infinite cell or particle comes back as `Ok`.
  for (const u32 target : {8u, 256u}) {
    TestMesh vast;
    add_box(vast, Vec3(-3e38f, -3e38f, -3e38f), Vec3(3e38f, 3e38f, 3e38f));
    CHECK(cut(vast, aim(target), cage) == LatticeCageStatus::NotFinite);
    CHECK(cage.cells.empty());
  }
  TestMesh edge;
  add_box(edge, Vec3(-3.4e38f, 0, 0), Vec3(-3.3e38f, 1.5e38f, 1.5e38f));
  CHECK(cut(edge, aim(8), cage) == LatticeCageStatus::NotFinite);
  CHECK(cage.cells.empty());
  TestMesh large;
  add_box(large, Vec3(-1e38f, -1e38f, -1e38f), Vec3(1e38f, 1e38f, 1e38f));
  REQUIRE(cut(large, aim(8), cage) == LatticeCageStatus::Ok);
  for (const Vec3 p : cage.lattice.vertices)
    CHECK((std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z)));

  // Closed round nothing: one triangle and its back, and a mesh that is a single point.
  TestMesh flat;
  flat.positions = {Vec3(0, 0, 0), Vec3(1, 0.3f, 0), Vec3(0.2f, 1, 0.7f)};
  flat.triangle(0, 1, 2);
  flat.triangle(2, 1, 0);
  refused(flat, LatticeCageStatus::NoVolume);
  TestMesh point;
  point.positions = {Vec3(1, 2, 3)};
  point.triangle(0, 0, 0);
  refused(point, LatticeCageStatus::EmptyMesh);
  CHECK(cage.report.degenerate_triangles == 1);

  // Two boxes well apart are two cages. The same two overlapping are one solid.
  TestMesh apart = box;
  add_box(apart, Vec3(9, -1, -1), Vec3(11, 1, 1));
  refused(apart, LatticeCageStatus::SeparatePieces);
  CHECK(cage.report.mesh_pieces == 2);
  CHECK(cage.report.cell_groups == 2);
  TestMesh overlapping = box;
  add_box(overlapping, Vec3(0.5f, -1, -1), Vec3(3, 1, 1));
  CHECK(cut(overlapping, aim(256), cage) == LatticeCageStatus::Ok);
  CHECK(cage.report.mesh_pieces == 2);
  CHECK(cage.report.cell_groups == 1);
  CHECK(cage.report.surface_cells + cage.report.centre_cells ==
        cage.dims[0] * cage.dims[1] * cage.dims[2]);
  // The cage fills the union, 16 m3, and the signed sum has the overlap twice, 18.
  CHECK(cage.report.cage_to_mesh_volume == 16.0 / 18.0);

  LatticeCageOptions options;
  options.target_elements = 0;
  CHECK(cut(box, options, cage) == LatticeCageStatus::InvalidOptions);
  options = LatticeCageOptions{};
  options.min_feature = -1.0f;
  CHECK(cut(box, options, cage) == LatticeCageStatus::InvalidOptions);
  CHECK(cut(box, aim(801, true), cage) == LatticeCageStatus::TargetRefused);
  // Over one solve group and not a hero: made, and the verdict says it is wide.
  CHECK(cut(box, aim(343), cage) == LatticeCageStatus::Ok);
  CHECK(cage.report.elements == 343);
  CHECK(cage.report.verdict == CageSizeVerdict::Wide);
}

TEST_CASE("physics: a mesh with faults that leave it closed cuts to the same cage (C47)") {
  // Fails if a harmless fault moves a cell. Each variant is the same solid written worse.
  const TestMesh sphere = make_sphere(16, 24, 0.3f);
  LatticeCage clean;
  REQUIRE(cut(sphere, aim(256), clean) == LatticeCageStatus::Ok);
  const u64 expected = cage_hash(clean);
  LatticeCage cage;

  TestMesh repeated = sphere;
  for (u32 i = 30; i < 33; ++i)
    repeated.indices.push_back(sphere.indices[i]);
  // Started from another corner, so it is the triangle that is recognised and not the bytes.
  std::rotate(repeated.indices.end() - 3, repeated.indices.end() - 2, repeated.indices.end());
  REQUIRE(cut(repeated, aim(256), cage) == LatticeCageStatus::Ok);
  CHECK(cage.report.duplicate_triangles == 1);
  CHECK(cage_hash(cage) == expected);

  TestMesh collapsed = sphere;
  collapsed.triangle(5, 5, 9);
  REQUIRE(cut(collapsed, aim(256), cage) == LatticeCageStatus::Ok);
  CHECK(cage.report.degenerate_triangles == 1);
  CHECK(cage_hash(cage) == expected);

  // Every triangle with corners of its own, as a mesh split at every seam is.
  TestMesh split;
  for (const u32 index : sphere.indices) {
    split.indices.push_back(split.positions.size());
    split.positions.push_back(sphere.positions[index]);
  }
  REQUIRE(cut(split, aim(256), cage) == LatticeCageStatus::Ok);
  CHECK(cage.report.welded_vertices == split.positions.size() - sphere.positions.size());
  CHECK(cage_hash(cage) == expected);

  TestMesh inwards = sphere;
  for (u32 i = 0; i < inwards.indices.size(); i += 3)
    std::swap(inwards.indices[i], inwards.indices[i + 1]);
  REQUIRE(cut(inwards, aim(256), cage) == LatticeCageStatus::Ok);
  CHECK(cage.report.inside_out);
  CHECK_FALSE(clean.report.inside_out);
  CHECK(cage.lattice.vertices.size() == clean.lattice.vertices.size());
  CHECK(cage.report.centre_cells == clean.report.centre_cells);

  // A line of three points fills a T-junction: two triangles of the box's top meet one across it.
  TestMesh junction;
  add_box(junction, Vec3(-1, -1, -1), Vec3(1, 1, 1));
  LatticeCage box;
  REQUIRE(cut(junction, aim(125), box) == LatticeCageStatus::Ok);
  const u32 a = junction.indices[0];
  const u32 b = junction.indices[1];
  const u32 c = junction.indices[2];
  const u32 middle = junction.positions.size();
  junction.positions.push_back((junction.positions[a] + junction.positions[b]) * 0.5f);
  junction.indices[1] = middle;  // (a, m, c), (m, b, c) and the line (a, b, m)
  junction.triangle(middle, b, c);
  junction.triangle(a, b, middle);
  REQUIRE(cut(junction, aim(125), cage) == LatticeCageStatus::Ok);
  CHECK(cage.report.degenerate_triangles == 1);
  CHECK(cage_hash(cage) == cage_hash(box));

  // A cavity is outside: a box in a box, the inner one wound the other way, leaves its middle out.
  TestMesh hollow;
  add_box(hollow, Vec3(-1, -1, -1), Vec3(1, 1, 1));
  const u32 outer = hollow.indices.size();
  add_box(hollow, Vec3(-0.6f, -0.6f, -0.6f), Vec3(0.6f, 0.6f, 0.6f));
  for (u32 i = outer; i < hollow.indices.size(); i += 3)
    std::swap(hollow.indices[i], hollow.indices[i + 1]);
  REQUIRE(cut(hollow, aim(216), cage) == LatticeCageStatus::Ok);
  CHECK(cage.report.resolution == 5);
  CHECK(cage.report.mesh_volume_m3 == doctest::Approx(8.0 - 1.728).epsilon(1e-4));
  CHECK(cage.report.mesh_pieces == 2);
  CHECK(cage.cells.size() == 125 - 27);
  CHECK_FALSE(keeps(cage, 2, 2, 2));
}

TEST_CASE("physics: a cut cage is the same bytes on any thread and any toolchain (C47)") {
  // The cut is serial and holds no state; what a content build does is run many at once. Fails if
  // anything in it is shared, and on the pins if a toolchain computes something another does not.
  // The input is `engine::det`'s and the cut is integers with +, -, *, / and sqrt round them, so a
  // hash that moves on one compiler is a fault and not a table to replace (ADR-0035).
  struct Shape {
    std::string name;
    TestMesh mesh;
    LatticeCageOptions options;
    u64 pinned;
  };
  const Shape shapes[] = {
      {"sphere", make_sphere(32, 48, 0.3f), aim(256), 0x17e11b197d372bbaull},
      {"capsule", make_capsule(32, 48, 0.12f, 0.5f), aim(256), 0xd97c056ebaf744d2ull},
      {"ring", make_torus(64, 32, 0.3f, 0.1f), aim(800, true), 0x833486d70afe85ccull},
  };
  jobs::JobSystemConfig config;
  config.performance_workers = 4;
  jobs::JobSystem job_system(config);
  for (const Shape& shape : shapes) {
    LatticeCage cage;
    REQUIRE(cut(shape.mesh, shape.options, cage) == LatticeCageStatus::Ok);
    const u64 serial = cage_hash(cage);
    u64 hashes[16] = {};
    job_system.parallel_for(jobs::Pool::Performance, 16, 1, [&](u32 begin, u32 end) {
      for (u32 i = begin; i < end; ++i) {
        LatticeCage other;
        build_lattice_cage(shape.mesh.positions, shape.mesh.indices, shape.options, other);
        hashes[i] = cage_hash(other);
      }
    });
    for (const u64 h : hashes)
      CHECK(h == serial);
    char text[32];
    std::snprintf(text, sizeof(text), "0x%016llx", static_cast<unsigned long long>(serial));
    MESSAGE(shape.name << " " << std::string(text) << ", " << cage.report.elements << " particles");
    CHECK(serial == shape.pinned);
  }
}

TEST_CASE("physics: a cage cut from a sphere rests on a plane and keeps its volume (C47)") {
  // The structure in use, at the module's defaults. Fails if a tetrahedron is inverted or a
  // constraint missing (the ball folds), or if a compliance does not know its cell.
  const TestMesh mesh = make_sphere(32, 48, 0.3f);
  LatticeCage cage;
  REQUIRE(cut(mesh, aim(256), cage) == LatticeCageStatus::Ok);
  World world;
  REQUIRE(world.init(small_world_options()) == Status::Ok);
  add_ground(world);
  SoftBodyDesc desc;
  desc.vertices = cage.lattice.vertices;
  desc.inverse_masses = cage.lattice.inverse_masses;
  desc.edges = cage.lattice.edges;
  desc.volumes = cage.lattice.volumes;
  desc.faces = cage.lattice.faces;
  desc.vertex_radius = 0.33f * cage.cell_size;
  desc.transform.position = place(Vec3(0.0f, desc.vertex_radius + 0.02f - cage.origin.y, 0.0f));
  desc.iterations = k_cage_iterations_default;
  desc.max_strain = 0.5f;
  desc.friction = 0.6f;
  desc.allow_sleeping = false;
  SoftBodyId body;
  REQUIRE(world.create_soft_body(desc, body) == Status::Ok);

  const f64 rest = cage_volume(cage);
  Vector<Vec3> points(cage.report.elements);
  f32 lowest = std::numeric_limits<f32>::infinity();
  f64 least = rest;
  f64 most = rest;
  for (u32 i = 0; i < 300; ++i) {
    REQUIRE(world.step(world.step_seconds(), k_cage_sub_steps_default) == Status::Ok);
    REQUIRE(world.read_soft_body_vertices(body, WorldPos::origin(), std::span<Vec3>(points)) ==
            points.size());
    for (const Vec3 p : points)
      lowest = std::min(lowest, p.y);
    const f64 volume = surface_volume(points, cage.lattice.faces);
    least = std::min(least, volume);
    most = std::max(most, volume);
  }
  const f64 settled = surface_volume(points, cage.lattice.faces);
  MESSAGE("rest: lowest particle " << lowest << " m, volume " << settled / rest << " of rest, "
                                   << least / rest << " to " << most / rest << " on the way");
  CHECK(std::isfinite(settled));
  CHECK(lowest > 0.0f);  // no centre through the plane, let alone out of the other side
  CHECK(settled / rest > 0.99);
  CHECK(settled / rest < 1.01);
}

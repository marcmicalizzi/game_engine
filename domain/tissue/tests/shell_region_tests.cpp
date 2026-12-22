// A shell region from a patch of surface (domain/tissue/shell_region.h; docs/subsystems/tissue.md,
// "A shell region from a patch of surface"; roadmap C58): the cells positive and conforming
// whatever the patch's numbering, the diagonal rule's two impossible prisms never produced, the
// volumes against closed forms, every refusal by name, the bytes pinned, and the region validated
// and settled as a soft body through the path every runtime region takes.
//
// The patches are made here from formulas: a flat grid, a piece of a cylinder and an octant of a
// sphere. The sines are `engine::det`'s, so the patches, and the bytes pinned from them, are the
// same on every toolchain.
#include <core/math/deterministic.h>
#include <domain/physics/deformable.h>
#include <domain/tissue/sha256.h>
#include <domain/tissue/shell_region.h>
#include <domain/tissue/soft_body.h>
#include <domain/tissue/validate.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <string>
#include <utility>

using namespace engine;
using namespace engine::tissue;

namespace {

struct P3 {
  f64 x = 0.0;
  f64 y = 0.0;
  f64 z = 0.0;
};
// By reference throughout: several of these are called more than once in one expression, and an
// aggregate passed by value there is a shape one release compiler gets wrong
// (docs/experiments/msvc-ob2-avx2-miscompile.md).
P3 p3(const Vec3& v) {
  return P3{static_cast<f64>(v.x), static_cast<f64>(v.y), static_cast<f64>(v.z)};
}
P3 sub(const P3& a, const P3& b) { return P3{a.x - b.x, a.y - b.y, a.z - b.z}; }
P3 cross(const P3& a, const P3& b) {
  return P3{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
f64 dot(const P3& a, const P3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
f64 length(const P3& a) { return std::sqrt(dot(a, a)); }
Vec3 vec(f64 x, f64 y, f64 z) {
  return Vec3{static_cast<f32>(x), static_cast<f32>(y), static_cast<f32>(z)};
}

struct Patch {
  Vector<Vec3> positions;
  Vector<u32> triangles;
  Vector<Vec3> normals;
  ShellPatch view() const {
    return ShellPatch{std::span<const Vec3>(positions.data(), positions.size()),
                      std::span<const u32>(triangles.data(), triangles.size()),
                      std::span<const Vec3>(normals.data(), normals.size())};
  }
};

// nu x nv quads over a grid whose vertex (i, j) is j * (nu + 1) + i, two triangles each, wound so
// that u cross v is the front.
void grid_triangles(Patch& p, u32 nu, u32 nv) {
  for (u32 j = 0; j < nv; ++j)
    for (u32 i = 0; i < nu; ++i) {
      const u32 a = j * (nu + 1) + i;
      const u32 b = a + 1;
      const u32 c = a + nu + 1;
      const u32 d = c + 1;
      for (const u32 v : {a, b, d, a, d, c})
        p.triangles.push_back(v);
    }
}

constexpr f64 k_flat_side = 0.08;
Patch flat_patch(u32 quads = 8, f64 side = k_flat_side) {
  Patch p;
  for (u32 j = 0; j <= quads; ++j)
    for (u32 i = 0; i <= quads; ++i) {
      p.positions.push_back(vec(side * i / quads, side * j / quads, 0.0));
      p.normals.push_back(vec(0.0, 0.0, 1.0));
    }
  grid_triangles(p, quads, quads);
  return p;
}

// About the y axis, the arc centred on +z.
constexpr f64 k_cylinder_radius = 0.05;
constexpr f64 k_cylinder_angle = 1.2;
constexpr f64 k_cylinder_length = 0.06;
constexpr u32 k_cylinder_segments = 8;
constexpr u32 k_cylinder_rows = 6;
Patch cylinder_patch() {
  Patch p;
  for (u32 j = 0; j <= k_cylinder_rows; ++j)
    for (u32 i = 0; i <= k_cylinder_segments; ++i) {
      const f64 a = k_cylinder_angle * (static_cast<f64>(i) / k_cylinder_segments - 0.5);
      const f64 s = det::sin(a);
      const f64 c = det::cos(a);
      p.positions.push_back(vec(k_cylinder_radius * s, k_cylinder_length * j / k_cylinder_rows,
                                k_cylinder_radius * c));
      p.normals.push_back(vec(s, 0.0, c));
    }
  grid_triangles(p, k_cylinder_segments, k_cylinder_rows);
  // u runs along +x at the crown and v along +y: u cross v is +z, outward.
  return p;
}

// The octant x, y, z >= 0 of a sphere: the octahedron's face in n^2 triangles, pushed out to the
// sphere. Its three sides are great circles, so its solid angle is exactly pi / 2.
constexpr f64 k_sphere_radius = 0.04;
Patch sphere_patch(u32 n = 8, f64 radius = k_sphere_radius) {
  Patch p;
  Vector<u32> row;  // the first vertex of row j
  for (u32 j = 0; j <= n; ++j) {
    row.push_back(p.positions.size());
    for (u32 i = 0; i + j <= n; ++i) {
      const f64 x = static_cast<f64>(n - i - j);
      const f64 y = static_cast<f64>(i);
      const f64 z = static_cast<f64>(j);
      const f64 l = std::sqrt(x * x + y * y + z * z);
      p.positions.push_back(vec(radius * x / l, radius * y / l, radius * z / l));
      p.normals.push_back(vec(x / l, y / l, z / l));
    }
  }
  for (u32 j = 0; j < n; ++j)
    for (u32 i = 0; i + j < n; ++i) {
      for (const u32 v : {row[j] + i, row[j] + i + 1, row[j + 1] + i})
        p.triangles.push_back(v);
      if (i + j + 1 < n)
        for (const u32 v : {row[j] + i + 1, row[j + 1] + i + 1, row[j + 1] + i})
          p.triangles.push_back(v);
    }
  return p;
}

// The same patch with its vertices renumbered, by a Fisher-Yates walk over a linear congruential
// sequence (Knuth's MMIX constants), and each triangle started at another of its corners.
Patch shuffled(const Patch& in, u64 seed) {
  const auto next = [&seed](u32 below) {
    seed = seed * 6364136223846793005ull + 1442695040888963407ull;
    return static_cast<u32>((seed >> 33) % below);
  };
  const u32 n = in.positions.size();
  Vector<u32> to(n);
  for (u32 i = 0; i < n; ++i)
    to[i] = i;
  for (u32 i = n - 1; i > 0; --i)
    std::swap(to[i], to[next(i + 1)]);
  Patch out;
  out.positions.resize(n);
  out.normals.resize(n);
  for (u32 i = 0; i < n; ++i) {
    out.positions[to[i]] = in.positions[i];
    out.normals[to[i]] = in.normals[i];
  }
  for (u32 t = 0; t < in.triangles.size(); t += 3) {
    const u32 turn = next(3);
    for (u32 k = 0; k < 3; ++k)
      out.triangles.push_back(to[in.triangles[t + (k + turn) % 3]]);
  }
  return out;
}

// The material of the tests' block (block_fixture.h's first phase): a number for the solver to
// run on, standing for nothing.
Material test_material() { return Material{"soft", 100.0e3, 350.0, 950.0}; }

ShellRegionOptions options_for(f64 thickness, TargetKind anchor = TargetKind::World) {
  ShellRegionOptions o;
  o.thickness_m = thickness;
  o.material = test_material();
  o.anchor_kind = anchor;
  if (anchor == TargetKind::Bone) o.anchor = "forearm";
  return o;
}

template <class T>
Vector<T> read(const TissueFile& file, const std::string& name) {
  Vector<T> out;
  const TissueBlock* block = file.find(name);
  REQUIRE_MESSAGE(block != nullptr, name);
  out.resize(static_cast<u32>(block->bytes.size() / sizeof(T)));
  std::memcpy(out.data(), block->bytes.data(), block->bytes.size());
  return out;
}

TissueFile build(const Patch& patch, const ShellRegionOptions& options) {
  TissueFile file;
  ShellRefusal refusal;
  REQUIRE_MESSAGE(build_shell_region(patch.view(), options, file, &refusal), refusal.sentence);
  CHECK(refusal.kind == ShellRefusalKind::None);
  return file;
}

f64 tet_volume(const Vector<Vec3>& nodes, const u32* c) {
  const P3 a = p3(nodes[c[0]]);
  return dot(sub(p3(nodes[c[1]]), a), cross(sub(p3(nodes[c[2]]), a), sub(p3(nodes[c[3]]), a))) /
         6.0;
}

struct Named {
  std::string name;
  Patch patch;
  f64 thickness;
};
Vector<Named> patches() {
  Vector<Named> out;
  out.push_back(Named{"flat", flat_patch(), 0.010});
  out.push_back(Named{"cylinder", cylinder_patch(), 0.010});
  out.push_back(Named{"sphere", sphere_patch(), 0.008});
  return out;
}

// How many faces of `cells` are used once, twice, and more than twice.
struct FaceCount {
  u32 once = 0;
  u32 twice = 0;
  u32 more = 0;
};
FaceCount count_faces(const Vector<u32>& cells) {
  Vector<std::array<u32, 3>> faces;
  const u32 local[4][3] = {{1, 2, 3}, {0, 2, 3}, {0, 1, 3}, {0, 1, 2}};
  for (u32 c = 0; c < cells.size(); c += 4)
    for (const auto& f : local) {
      std::array<u32, 3> key = {cells[c + f[0]], cells[c + f[1]], cells[c + f[2]]};
      std::sort(key.begin(), key.end());
      faces.push_back(key);
    }
  std::sort(faces.begin(), faces.end());
  FaceCount out;
  for (u32 i = 0; i < faces.size();) {
    u32 j = i;
    while (j < faces.size() && faces[j] == faces[i])
      ++j;
    ++(j - i == 1 ? out.once : j - i == 2 ? out.twice : out.more);
    i = j;
  }
  return out;
}

u32 boundary_edges(const Vector<u32>& triangles) {
  Vector<std::pair<u32, u32>> edges;
  for (u32 c = 0; c < triangles.size(); ++c) {
    const u32 a = triangles[c];
    const u32 b = triangles[c % 3 == 2 ? c - 2 : c + 1];
    edges.push_back({std::min(a, b), std::max(a, b)});
  }
  std::sort(edges.begin(), edges.end());
  u32 once = 0;
  for (u32 i = 0; i < edges.size();) {
    u32 j = i;
    while (j < edges.size() && edges[j] == edges[i])
      ++j;
    once += j - i == 1 ? 1u : 0u;
    i = j;
  }
  return once;
}

const ValidationRow* find_row(const TissueReport& report, std::string_view id) {
  for (const ValidationRow& r : report.rows)
    if (r.id == id) return &r;
  return nullptr;
}

std::string failures(const TissueReport& report) {
  std::string out;
  for (const ValidationRow& r : report.rows)
    if (r.verdict == Verdict::fail) out += r.id + " (" + r.subject + "): " + r.witness + "\n";
  return out;
}

// The state a settle is run under: gravity on the region as built, which is its own rest.
void add_load(TissueFile& file, Vec3 gravity) {
  const Vector<Vec3> nodes = read<Vec3>(file, "shell.nodes");
  add_block(file, "state.loaded", BlockKind::StateNodes,
            std::span<const Vec3>(nodes.data(), nodes.size()));
  RegionState state;
  state.name = "loaded";
  state.region = "shell";
  state.role = StateRole::Response;
  state.provenance = StateProvenance::Authored;
  state.nodes = "state.loaded";
  state.load.gravity = gravity;
  state.load.pose = "loaded";
  file.definition.states.push_back(state);
}

}  // namespace

// Fails when a cell is written with its corners in the wrong order (the parity of the sort
// dropped), when the inner twin goes outward, or when a node is not where the header says.
//
// The distance between twins is the thickness but for two roundings: the inner node's own, at most
// sqrt(3) 2^-24 of its largest coordinate, and the normal's, the same share of the thickness. (The
// outer node's cancels: the inner one is measured from the rounded position.) `k_flat_side` is the
// largest coordinate of the three patches: the cylinder's is its 60 mm length, the sphere's its
// 40 mm radius.
TEST_CASE("shell region: every cell positive, every node where the rule puts it") {
  for (const Named& p : patches()) {
    CAPTURE(p.name);
    const TissueFile file = build(p.patch, options_for(p.thickness));
    const Vector<Vec3> nodes = read<Vec3>(file, "shell.nodes");
    const Vector<u32> cells = read<u32>(file, "shell.cells");
    const u32 n = p.patch.positions.size();
    REQUIRE(nodes.size() == 2 * n);
    REQUIRE(cells.size() == 4 * p.patch.triangles.size());  // three cells a triangle
    CHECK(std::memcmp(nodes.data(), p.patch.positions.data(), n * sizeof(Vec3)) == 0);
    for (u32 i = 0; i < n; ++i) {
      const P3 inward = sub(p3(nodes[i]), p3(nodes[n + i]));
      CHECK(std::fabs(length(inward) - p.thickness) <=
            std::sqrt(3.0) / 16777216.0 * (k_flat_side + p.thickness));
      CHECK(dot(inward, p3(p.patch.normals[i])) > 0.0);
    }
    f64 smallest = 1.0;
    for (u32 c = 0; c < cells.size(); c += 4)
      smallest = std::min(smallest, tet_volume(nodes, cells.data() + c));
    CHECK(smallest > 0.0);
    // The sets are the two faces, whole.
    const Vector<u32> outer = read<u32>(file, "shell.outer");
    const Vector<u32> inner = read<u32>(file, "shell.inner");
    REQUIRE(outer.size() == n);
    REQUIRE(inner.size() == n);
    for (u32 i = 0; i < n; ++i)
      CHECK((outer[i] == i && inner[i] == n + i));
  }
}

// Fails when two prisms split a shared side along different diagonals: neither one's two triangles
// is then the other's, so four faces are used once where two should be used twice. The count of the
// true boundary is known without the cells — both faces of the patch and two triangles a boundary
// edge — so a crack cannot hide in it. It cannot pass by the luck of a grid's tidy numbering,
// because it is run on sixteen renumberings of each patch; and the last block shows what a rule
// that reads a triangle's own corner order gives on the same patches: cracks.
TEST_CASE("shell region: two prisms share a side's two faces, however the patch is numbered") {
  for (const Named& p : patches()) {
    CAPTURE(p.name);
    u32 cracked = 0;
    for (u64 seed = 0; seed <= 16; ++seed) {
      CAPTURE(seed);
      const Patch patch = seed == 0 ? p.patch : shuffled(p.patch, seed);
      const TissueFile file = build(patch, options_for(p.thickness));
      const Vector<u32> cells = read<u32>(file, "shell.cells");
      const u32 triangles = patch.triangles.size() / 3;
      const u32 rim = boundary_edges(patch.triangles);
      REQUIRE(rim > 0);
      const FaceCount got = count_faces(cells);
      CHECK(got.once == 2 * triangles + 2 * rim);
      CHECK(got.more == 0);
      CHECK(2 * got.twice + got.once == 12 * triangles);
      // The control: the split `body.cpp`'s cutter makes, by the corners' order in the triangle.
      Vector<u32> local;
      const u32 n = patch.positions.size();
      for (u32 t = 0; t < triangles; ++t) {
        const u32* v = patch.triangles.data() + 3 * t;
        for (const u32 c : {v[0], v[1], v[2], n + v[2], v[0], v[1], n + v[1], n + v[2], v[0],
                            n + v[0], n + v[1], n + v[2]})
          local.push_back(c);
      }
      if (seed != 0 && count_faces(local).once != 2 * triangles + 2 * rim) ++cracked;
    }
    CHECK(cracked == 16);
  }
}

// Which prisms three tetrahedra fill, by exhaustion, and which of them the rule makes. A side
// (i, j) has two diagonals: outer i to inner j, or outer j to inner i. For each of the eight ways
// to choose three, list every tetrahedron on the prism's six corners none of whose edges is a
// diagonal that was not chosen: the only cells such a prism may use. The six acyclic choices have
// exactly three, and they fill it; the two cyclic ones have none at all, so nothing can split them.
// Then every order of three vertex numbers is built, and the diagonals read back from its cells.
// Fails if the rule ever makes a cyclic choice, or a diagonal that does not run from the lower
// number's outer node to the higher's inner one.
TEST_CASE("shell region: the rule never makes either of the two prisms that cannot be split") {
  // Corners 0, 1, 2 outer and 3, 4, 5 inner of a right prism.
  const Vector<Vec3> prism = {Vec3{0, 0, 1}, Vec3{1, 0, 1}, Vec3{0, 1, 1},
                              Vec3{0, 0, 0}, Vec3{1, 0, 0}, Vec3{0, 1, 0}};
  const u32 sides[3][2] = {{0, 1}, {1, 2}, {2, 0}};
  bool splits[8] = {};
  for (u32 choice = 0; choice < 8; ++choice) {
    bool allowed[6][6];
    for (auto& r : allowed)
      std::fill(std::begin(r), std::end(r), true);
    for (u32 s = 0; s < 3; ++s) {
      // Bit s clear: outer i to inner j, so outer j to inner i is the one not chosen.
      const u32 i = sides[s][(choice >> s & 1) != 0 ? 1 : 0];
      const u32 j = sides[s][(choice >> s & 1) != 0 ? 0 : 1];
      allowed[j][3 + i] = allowed[3 + i][j] = false;
    }
    u32 count = 0;
    f64 volume = 0.0;
    for (u32 a = 0; a < 6; ++a)
      for (u32 b = a + 1; b < 6; ++b)
        for (u32 c = b + 1; c < 6; ++c)
          for (u32 d = c + 1; d < 6; ++d) {
            const u32 v[4] = {a, b, c, d};
            const f64 size = std::fabs(tet_volume(prism, v));
            if (!(size > 0.0)) continue;  // the four corners of a side
            if (!(allowed[a][b] && allowed[a][c] && allowed[a][d] && allowed[b][c] &&
                  allowed[b][d] && allowed[c][d]))
              continue;
            ++count;
            volume += size;
          }
    const bool cyclic = choice == 0 || choice == 7;
    CAPTURE(choice);
    CHECK(count == (cyclic ? 0u : 3u));
    if (!cyclic) CHECK(volume == doctest::Approx(0.5));
    splits[choice] = count == 3;
  }
  // One triangle, its three corners numbered every way.
  u32 seen = 0;  // the choices the rule made, a bit each
  std::array<u32, 3> number = {0, 1, 2};
  do {
    Patch p;
    p.positions.resize(3);
    p.normals.resize(3, Vec3{0, 0, 1});
    for (u32 k = 0; k < 3; ++k) {
      p.positions[number[k]] = prism[k];
      p.triangles.push_back(number[k]);
    }
    const TissueFile file = build(p, options_for(1.0));
    const Vector<u32> cells = read<u32>(file, "shell.cells");
    const Vector<Vec3> nodes = read<Vec3>(file, "shell.nodes");
    f64 volume = 0.0;
    for (u32 c = 0; c < 12; c += 4) {
      const f64 v = tet_volume(nodes, cells.data() + c);
      CHECK(v > 0.0);
      volume += v;
    }
    CHECK(volume == doctest::Approx(0.5));
    const auto joined = [&](u32 a, u32 b) {
      for (u32 c = 0; c < 12; c += 4) {
        const u32* v = cells.data() + c;
        if (std::find(v, v + 4, a) != v + 4 && std::find(v, v + 4, b) != v + 4) return true;
      }
      return false;
    };
    u32 choice = 0;
    for (u32 s = 0; s < 3; ++s) {
      const u32 i = number[sides[s][0]];
      const u32 j = number[sides[s][1]];
      CHECK(joined(std::min(i, j), 3 + std::max(i, j)));
      CHECK_FALSE(joined(std::max(i, j), 3 + std::min(i, j)));
      if (i > j) choice |= 1u << s;
    }
    CHECK(splits[choice]);
    seen |= 1u << choice;
  } while (std::next_permutation(number.begin(), number.end()));
  CHECK(seen == 0b01111110u);  // all six that can be split, neither that cannot
}

// The volume against the closed form, with bounds that come from the faceting and the f32
// positions and from nothing else. Fails when a cell is missing, doubled, overlapping or outside
// the shell, or the thickness is not the one named.
//
// **Rounding.** An f32 rounds a coordinate by at most 2^-24 of the largest one, C, so a node by
// sqrt(3) 2^-24 C; an inner node carries its own rounding, its outer twin's and its normal's (which
// is scaled by a thickness below C): at most d = 3 sqrt(3) 2^-24 C. A solid whose surface moves by
// at most d changes volume by at most d times its area S, to first order in d.
//
// **The cylinder.** The solid's own faces are planar: the two triangles of a quad lie in one plane,
// outside and in, and the sides on the patch's boundary are radial or across the axis. The side
// over a quad's slanting edge is not planar, but it is interior: its two prisms share its two
// triangles, so what one gains there the other loses. The solid is then exactly m wedges between
// two chords an angle a apart: (R^2 - r^2) sin(a) / 2 each, for an arc's (R^2 - r^2) a / 2. The
// ratio is sin(a) / a, between 1 - a^2 / 6 and 1.
//
// **The sphere.** The normals are radial, so the inner face is the outer one scaled by r / R and
// the solid is what lies between a cone over the flat triangles and the same cone scaled: the
// ratio to the shell's (R^3 - r^3) Omega / 3 is the cone's volume over the ball sector's
// R^3 Omega / 3. The sides are great circles, so both span the same solid angle Omega = pi / 2; and
// each triangle lies inside the sphere and nowhere nearer the centre than its plane, at least h
// away over all of them: the ratio is between (h / R)^3 and 1.
TEST_CASE("shell region: the volume against the closed form") {
  const auto built_volume = [](const Patch& patch, f64 thickness) {
    const TissueFile file = build(patch, options_for(thickness));
    const Vector<Vec3> nodes = read<Vec3>(file, "shell.nodes");
    const Vector<u32> cells = read<u32>(file, "shell.cells");
    f64 sum = 0.0;
    for (u32 c = 0; c < cells.size(); c += 4)
      sum += tet_volume(nodes, cells.data() + c);
    return sum;
  };
  const f64 pi = 3.14159265358979323846;
  const auto rounding = [](f64 coordinate, f64 surface) {
    return 3.0 * std::sqrt(3.0) / 16777216.0 * coordinate * surface;
  };
  {
    const f64 t = 0.010;
    const f64 exact = k_flat_side * k_flat_side * t;
    const f64 slack =
        rounding(k_flat_side, 2.0 * k_flat_side * k_flat_side + 4.0 * k_flat_side * t);
    const f64 got = built_volume(flat_patch(), t);
    CHECK(std::fabs(got - exact) <= slack);
    MESSAGE("flat: built " << got * 1e6 << " ml, area x thickness " << exact * 1e6
                           << " ml, bound +- " << slack * 1e6);
  }
  {
    const f64 t = 0.010;
    const f64 outer = k_cylinder_radius;
    const f64 inner = outer - t;
    const f64 a = k_cylinder_angle / k_cylinder_segments;
    const f64 exact = 0.5 * (outer * outer - inner * inner) * k_cylinder_angle * k_cylinder_length;
    const f64 surface = k_cylinder_angle * k_cylinder_length * (outer + inner) +
                        2.0 * k_cylinder_length * t +
                        k_cylinder_angle * (outer * outer - inner * inner);
    const f64 slack = rounding(k_cylinder_length, surface);
    const f64 got = built_volume(cylinder_patch(), t);
    CHECK(got <= exact + slack);
    CHECK(got >= exact * (1.0 - a * a / 6.0) - slack);
    CHECK(std::fabs(got - exact * det::sin(a) / a) <= slack);
    MESSAGE("cylinder: built " << got * 1e6 << " ml, analytic " << exact * 1e6 << " ml, ratio "
                               << got / exact << ", least " << 1.0 - a * a / 6.0);
  }
  {
    const f64 t = 0.008;
    const Patch patch = sphere_patch();
    const f64 outer = k_sphere_radius;
    const f64 inner = outer - t;
    const f64 omega = pi / 2.0;
    const f64 exact = omega * (outer * outer * outer - inner * inner * inner) / 3.0;
    const f64 surface = omega * (outer * outer + inner * inner) +
                        3.0 * (pi / 4.0) * (outer * outer - inner * inner);
    const f64 slack = rounding(outer, surface);
    f64 nearest = outer;
    for (u32 c = 0; c < patch.triangles.size(); c += 3) {
      const P3 v = p3(patch.positions[patch.triangles[c]]);
      const P3 n = cross(sub(p3(patch.positions[patch.triangles[c + 1]]), v),
                         sub(p3(patch.positions[patch.triangles[c + 2]]), v));
      nearest = std::min(nearest, dot(v, n) / length(n));
    }
    const f64 least = (nearest / outer) * (nearest / outer) * (nearest / outer);
    REQUIRE(least > 0.9);  // the facets are fine enough for the bound to say something
    const f64 got = built_volume(patch, t);
    CHECK(got <= exact + slack);
    CHECK(got >= exact * least - slack);
    MESSAGE("sphere: built " << got * 1e6 << " ml, analytic " << exact * 1e6 << " ml, ratio "
                             << got / exact << ", least " << least);
  }
}

// Fails when a fold is built, repaired or reported without its cell. The sphere is the clean case:
// every normal line meets at the centre, so a thickness under the radius is a shell, the radius
// itself brings every inner node to one point (volumes of nothing but rounding) and more turns the
// inner face inside out.
TEST_CASE("shell region: a thickness past the radius of curvature is refused at its first cell") {
  const Patch sphere = sphere_patch();
  const Patch cylinder = cylinder_patch();
  (void)build(sphere, options_for(0.95 * k_sphere_radius));
  (void)build(cylinder, options_for(0.95 * k_cylinder_radius));
  struct Fold {
    const Patch* patch;
    f64 thickness;
    bool nothing;  // the volume is rounding, of either sign
  };
  const Fold folds[] = {{&sphere, k_sphere_radius, true},
                        {&sphere, 1.05 * k_sphere_radius, false},
                        {&cylinder, k_cylinder_radius, true},
                        {&cylinder, 1.05 * k_cylinder_radius, false}};
  for (const Fold& f : folds) {
    CAPTURE(f.thickness);
    TissueFile file;
    ShellRefusal refusal;
    CHECK_FALSE(build_shell_region(f.patch->view(), options_for(f.thickness), file, &refusal));
    REQUIRE(refusal.kind == ShellRefusalKind::InvertedCell);
    CHECK(refusal.element / 3 == refusal.other);
    CHECK(refusal.other == 0);  // every prism of these folds, so the first one is named
    CHECK(refusal.sentence.find("cell " + std::to_string(refusal.element)) != std::string::npos);
    const bool fold = refusal.sentence.find("folds the inner face") != std::string::npos;
    const bool nothing = refusal.sentence.find("cannot tell from nothing") != std::string::npos;
    CHECK(fold == !f.nothing);
    CHECK(nothing == f.nothing);
    if (f.nothing)
      CHECK(std::fabs(refusal.value) < 1e-12);
    else
      CHECK(refusal.value < 0.0);
    // Nothing is built.
    CHECK(file.blocks.empty());
    CHECK(file.definition.regions.empty());
  }
}

// Two squares of side w meeting at a right angle, the fold's normals the mean of the two faces':
// the one patch here that is neither flat nor smooth. Fails when the inner twins go the wrong way,
// when a sharp edge is refused for being one, when a fold with no radius of curvature to speak of
// is built, or when the thickness at which this numbering's ridge first turns a cell over moves.
//
// In a face's own plane the inner node under the fold lies t / sqrt(2) in from the fold on a ridge
// and t / sqrt(2) beyond it in a valley, and the one under the outer edge lies straight below it.
// So along the face the inner edge measures w - t / sqrt(2) on a ridge, nothing at t = sqrt(2) w
// and backwards past it, and w + t / sqrt(2) in a valley, which no thickness turns round. (A side
// split from the fold's outer node turns a cell over sooner, at t = w; one split from the outer
// edge's, as the first triangle's is here, at sqrt(2) w.) With this grid's numbering the third
// triangle is split from the fold, and its third cell, cell 8, has the volume
// (t / sqrt(2)) w (w - t) / 6, so it is the first to go as the layer thickens, at t = w. Past
// sqrt(2) w the first triangle's third cell is the lowest-numbered one turned over, and so the one
// named, with a volume of w t (w - t / sqrt(2)) / 6: at t = 1.5 w, -0.0152 w^3.
TEST_CASE("shell region: a right-angled crease builds, and folds as a ridge but not as a valley") {
  constexpr f64 w = 0.02;
  const auto crease = [](f64 up) {  // -1 a ridge, +1 a valley, seen from outside, which is +z
    const f64 r = 1.0 / std::sqrt(2.0);
    Patch p;
    for (u32 j = 0; j < 2; ++j)
      for (const f64 side : {-1.0, 0.0, 1.0}) {
        p.positions.push_back(vec(side * w * r, w * j, std::fabs(side) * up * w * r));
        p.normals.push_back(side == 0.0 ? vec(0.0, 0.0, 1.0) : vec(-side * up * r, 0.0, r));
      }
    grid_triangles(p, 2, 1);
    return p;
  };
  const Patch ridge = crease(-1.0);
  const Patch valley = crease(1.0);
  (void)build(ridge, options_for(0.5 * w));
  (void)build(valley, options_for(0.5 * w));
  (void)build(valley, options_for(1.5 * w));
  TissueFile file;
  ShellRefusal refusal;
  CHECK_FALSE(build_shell_region(ridge.view(), options_for(1.5 * w), file, &refusal));
  REQUIRE(refusal.kind == ShellRefusalKind::InvertedCell);
  CHECK(refusal.value < 0.0);
  CHECK(refusal.element == 2);
  // Relative: Approx's default scale of 1 would pass any volume this small, nothing among them.
  // The builder's own rounding bound for this cell is 3e-5 of the volume.
  CHECK(
      refusal.value ==
      doctest::Approx(w * 1.5 * w * (w - 1.5 * w / std::sqrt(2.0)) / 6.0).epsilon(1e-4).scale(0.0));
  CHECK(refusal.sentence.find("folds the inner face") != std::string::npos);
  CHECK(file.blocks.empty());
  MESSAGE("ridge at 1.5 w: " << refusal.sentence);

  // The threshold of this numbering: just under w it builds, just over w the fold's own split
  // turns cell 8, of triangle 2, over.
  (void)build(ridge, options_for(0.99 * w));
  TissueFile over;
  ShellRefusal at_w;
  CHECK_FALSE(build_shell_region(ridge.view(), options_for(1.01 * w), over, &at_w));
  REQUIRE(at_w.kind == ShellRefusalKind::InvertedCell);
  CHECK(at_w.element == 8);
  CHECK(at_w.other == 2);
  CHECK(at_w.value == doctest::Approx(1.01 * w / std::sqrt(2.0) * w * (w - 1.01 * w) / 6.0)
                          .epsilon(1e-3)
                          .scale(0.0));
  CHECK(at_w.sentence.find("folds the inner face") != std::string::npos);
  CHECK(over.blocks.empty());
}

// Fails when a layer too thin for its positions is built, or is refused as a fold: a flat patch has
// no curvature to fold on, and its cells' volumes come out positive.
TEST_CASE("shell region: a layer too thin for its positions is refused as that, not as a fold") {
  TissueFile file;
  ShellRefusal refusal;
  CHECK_FALSE(build_shell_region(flat_patch(1).view(), options_for(1e-8), file, &refusal));
  REQUIRE(refusal.kind == ShellRefusalKind::InvertedCell);
  CHECK(refusal.element == 0);
  CHECK(refusal.value > 0.0);
  CHECK(refusal.sentence.find("cannot tell from nothing") != std::string::npos);
  CHECK(refusal.sentence.find("too thin") != std::string::npos);
  CHECK(refusal.sentence.find("folds") == std::string::npos);
  CHECK(file.blocks.empty());
}

// Fails when a patch that is not one connected sheet with one boundary loop, or an input with no
// meaning, is built or is refused under another name.
TEST_CASE("shell region: what is refused, each by name") {
  const auto refused = [](const Patch& patch, const ShellRegionOptions& options) {
    TissueFile file;
    ShellRefusal refusal;
    CHECK_FALSE(build_shell_region(patch.view(), options, file, &refusal));
    CHECK(!refusal.sentence.empty());
    CHECK(std::string(shell_refusal_name(refusal.kind)) != "unknown");
    CHECK(std::string(shell_refusal_name(refusal.kind)) != "none");
    CHECK(file.blocks.empty());
    return refusal;
  };
  const Patch flat = flat_patch(4);
  const ShellRegionOptions good = options_for(0.01);
  (void)build(flat, good);

  SUBCASE("the options: no default thickness, no default stiffness, an anchor") {
    ShellRegionOptions o = good;
    o.thickness_m = ShellRegionOptions{}.thickness_m;
    CHECK(refused(flat, o).kind == ShellRefusalKind::Thickness);
    o.thickness_m = -0.01;
    CHECK(refused(flat, o).kind == ShellRefusalKind::Thickness);
    o.thickness_m = std::nan("");
    CHECK(refused(flat, o).kind == ShellRefusalKind::Thickness);
    o.thickness_m = 1e300;  // finite, and no f32 holds the inner node it asks for
    const ShellRefusal far = refused(flat, o);
    CHECK((far.kind == ShellRefusalKind::NotFinite && far.element == 0));
    CHECK(far.sentence.find("inner twin") != std::string::npos);
    CHECK(far.sentence.find("1e+300") != std::string::npos);
    o = good;
    o.material = Material{};
    CHECK(refused(flat, o).kind == ShellRefusalKind::Material);
    o.material = Material{"spongy", 500.0, 300.0, 950.0};  // K = 5 mu / 3
    CHECK(refused(flat, o).kind == ShellRefusalKind::Material);
    o = good;
    o.name.clear();
    CHECK(refused(flat, o).kind == ShellRefusalKind::Name);
    o = good;
    o.anchor_kind = TargetKind::Bone;
    CHECK(refused(flat, o).kind == ShellRefusalKind::Anchor);  // no name
    o.anchor_kind = TargetKind::Frame;
    o.anchor = "box";
    CHECK(refused(flat, o).kind == ShellRefusalKind::Anchor);
    o.anchor_kind = TargetKind::World;
    CHECK(refused(flat, o).kind == ShellRefusalKind::Anchor);  // a name the world does not take
  }
  SUBCASE("a hole") {
    Patch p = flat;  // 4 x 4 quads less the middle 2 x 2, and the middle vertex with them
    Vector<u32> kept;
    for (u32 q = 0; q < 16; ++q) {
      const u32 i = q % 4;
      const u32 j = q / 4;
      if (i >= 1 && i <= 2 && j >= 1 && j <= 2) continue;
      for (u32 k = 0; k < 6; ++k) {
        const u32 v = p.triangles[6 * q + k];
        kept.push_back(v > 12 ? v - 1 : v);
      }
    }
    p.triangles = kept;
    Patch out;
    out.triangles = kept;
    for (u32 v = 0; v < 25; ++v)
      if (v != 12) {
        out.positions.push_back(p.positions[v]);
        out.normals.push_back(p.normals[v]);
      }
    const ShellRefusal r = refused(out, good);
    CHECK(r.kind == ShellRefusalKind::Hole);
    CHECK(std::string(shell_refusal_name(r.kind)) == "hole");
    CHECK(r.value == 2.0);
    CHECK(r.sentence.find("hole") != std::string::npos);
  }
  SUBCASE("a sleeve all the way round, whose second loop is its other end") {
    constexpr u32 k_round = 8;
    Patch sleeve;  // two rows of vertices round the y axis, the last quad closing on the first
    for (u32 j = 0; j < 2; ++j)
      for (u32 i = 0; i < k_round; ++i) {
        const f64 a = 2.0 * 3.14159265358979323846 * i / k_round;
        const f64 s = det::sin(a);
        const f64 c = det::cos(a);
        sleeve.positions.push_back(vec(0.05 * s, 0.06 * j, 0.05 * c));
        sleeve.normals.push_back(vec(s, 0.0, c));
      }
    for (u32 i = 0; i < k_round; ++i) {
      const u32 b = (i + 1) % k_round;
      for (const u32 v : {i, b, k_round + b, i, k_round + b, k_round + i})
        sleeve.triangles.push_back(v);
    }
    const ShellRefusal r = refused(sleeve, good);
    CHECK(r.kind == ShellRefusalKind::Hole);
    CHECK(r.value == 2.0);
    CHECK(r.element == k_round);
    CHECK(r.sentence.find("hole") != std::string::npos);
    // The loop is all that is wrong with it: slit along one quad, it builds.
    sleeve.triangles.resize(sleeve.triangles.size() - 6);
    (void)build(sleeve, good);
  }
  SUBCASE("a non-manifold edge") {
    Patch p = flat;  // a fin standing on the edge between vertices 6 and 7
    p.positions.push_back(vec(0.03, 0.02, 0.02));
    p.normals.push_back(vec(0.0, -1.0, 0.0));
    for (const u32 v : {6u, 7u, 25u})
      p.triangles.push_back(v);
    const ShellRefusal r = refused(p, good);
    CHECK(r.kind == ShellRefusalKind::NonManifoldEdge);
    CHECK((r.element == 6 && r.other == 7 && r.value == 3.0));
    CHECK(r.sentence.find("(6, 7)") != std::string::npos);
  }
  SUBCASE("a triangle wound backwards") {
    Patch p = flat;
    std::swap(p.triangles[1], p.triangles[2]);
    CHECK(refused(p, good).kind == ShellRefusalKind::WindingConflict);
  }
  SUBCASE("two sheets that touch at a vertex, and two that do not") {
    Patch p;
    p.positions = {vec(0, 0, 0), vec(1, 0, 0), vec(0, 1, 0), vec(-1, 0, 0), vec(0, -1, 0)};
    p.normals.resize(5, vec(0, 0, 1));
    p.triangles = {0, 1, 2, 0, 3, 4};
    const ShellRefusal r = refused(p, good);
    CHECK((r.kind == ShellRefusalKind::NonManifoldVertex && r.element == 0));
    p.positions.push_back(vec(-1, -1, 0));
    p.normals.push_back(vec(0, 0, 1));
    p.triangles = {0, 1, 2, 5, 4, 3};
    std::swap(p.triangles[4], p.triangles[5]);
    const ShellRefusal apart = refused(p, good);
    CHECK((apart.kind == ShellRefusalKind::Disconnected && apart.element == 3));
  }
  SUBCASE("a closed surface") {
    Patch p;
    p.positions = {vec(1, 1, 1), vec(1, -1, -1), vec(-1, 1, -1), vec(-1, -1, 1)};
    const f64 s = 1.0 / std::sqrt(3.0);
    for (const Vec3& v : p.positions)
      p.normals.push_back(
          Vec3{v.x * static_cast<f32>(s), v.y * static_cast<f32>(s), v.z * static_cast<f32>(s)});
    p.triangles = {0, 1, 2, 0, 3, 1, 0, 2, 3, 1, 3, 2};
    CHECK(refused(p, good).kind == ShellRefusalKind::Closed);
  }
  SUBCASE("the arrays and the values in them") {
    Patch p = flat;
    p.normals.pop_back();
    CHECK(refused(p, good).kind == ShellRefusalKind::PatchArrays);
    CHECK(refused(Patch{}, good).kind == ShellRefusalKind::PatchArrays);
    p = flat;
    p.triangles.pop_back();
    CHECK(refused(p, good).kind == ShellRefusalKind::PatchArrays);
    p = flat;
    p.triangles[4] = 25;
    const ShellRefusal range = refused(p, good);
    CHECK((range.kind == ShellRefusalKind::IndexOutOfRange && range.element == 1));
    p = flat;
    p.positions[3].y = std::nanf("");
    CHECK(refused(p, good).kind == ShellRefusalKind::NotFinite);
    p = flat;
    p.normals[3] = vec(0, 0, 2);
    const ShellRefusal unit = refused(p, good);
    CHECK((unit.kind == ShellRefusalKind::NormalNotUnit && unit.element == 3));
    CHECK(unit.value == doctest::Approx(2.0));
    p = flat;
    p.triangles[1] = p.triangles[0];
    CHECK(refused(p, good).kind == ShellRefusalKind::DegenerateTriangle);
    p = flat;
    p.positions.push_back(vec(1, 1, 1));
    p.normals.push_back(vec(0, 0, 1));
    CHECK(refused(p, good).kind == ShellRefusalKind::UnusedVertex);
    p = flat;
    for (Vec3& v : p.normals)
      v.z = -1.0f;
    CHECK(refused(p, good).kind == ShellRefusalKind::NormalAgainstFace);
  }
}

// The whole container of each patch's region. Fails when the output comes to depend on anything
// but the input: the compiler, the C library, a hash table's order; or when what is built changes,
// which is a new pin and a reason. The pins were taken on Clang and GCC; MSVC has not been run.
TEST_CASE("shell region: the bytes are the ones pinned on Clang 18 and GCC 13") {
  struct Pin {
    const char* name;
    const char* sha256;
  };
  // Taken under Clang 18 and GCC 13 at x86-64-v3, 2026-12-22.
  constexpr Pin k_pins[] = {
      {"flat", "e78d2b1e53fb8c5d926cdb57fced0e5eacc4bdb6bb8d52f615d32fed766c8ac8"},
      {"cylinder", "ffb7fbc1fac33639678ddcd69e4116bb171bd69f809510beb29f82372e38f12a"},
      {"sphere", "c38549ff654b5d78dba485a7ae382aa83cbd929018280cd7f23be88774efa888"}};
  u32 i = 0;
  for (const Named& p : patches()) {
    const ShellRegionOptions options = options_for(p.thickness, TargetKind::Bone);
    Vector<u8> first;
    Vector<u8> second;
    REQUIRE(encode_tissue_file(build(p.patch, options), first));
    REQUIRE(encode_tissue_file(build(p.patch, options), second));
    REQUIRE(first.size() == second.size());
    CHECK(std::memcmp(first.data(), second.data(), first.size()) == 0);
    REQUIRE(p.name == k_pins[i].name);
    CHECK_MESSAGE(sha256_hex(std::span<const u8>(first.data(), first.size())) == k_pins[i].sha256,
                  p.name);
    ++i;
  }
}

// Fails when the region is not one the validators pass clean, tied to a bone or to the world, and
// when its size stops being held to ADR-0029's budget: one solve group, or a hero's three.
TEST_CASE("shell region: the validator accepts it, and says when it is over the budget") {
  for (const Named& p : patches())
    for (const TargetKind anchor : {TargetKind::Bone, TargetKind::World}) {
      CAPTURE(p.name);
      const TissueFile file = build(p.patch, options_for(p.thickness, anchor));
      TissueReport report;
      validate_tissue(file, ValidateOptions{}, report);
      CHECK_MESSAGE(report.errors == 0, failures(report));
      CHECK_MESSAGE(report.warnings == 0, failures(report));
      for (const char* id :
           {"definition.format", "blocks.resolve", "region.cage_size", "region.cell_quality",
            "region.cell_orientation", "region.materials", "attachments.resolve"}) {
        const ValidationRow* row = find_row(report, id);
        REQUIRE_MESSAGE(row != nullptr, id);
        CHECK_MESSAGE(row->verdict == Verdict::pass, id);
      }
      if (anchor == TargetKind::Bone) {
        std::string rows;
        for (const ValidationRow& r : report.rows)
          rows += r.id + " " + verdict_name(r.verdict) + "; ";
        MESSAGE(p.name << ": " << rows);
        // As data: `Fixed` to the bone by its name, the inner set.
        REQUIRE(file.definition.attachments.size() == 1);
        const Attachment& a = file.definition.attachments[0];
        CHECK(a.kind == AttachmentKind::Fixed);
        CHECK(a.target_kind == TargetKind::Bone);
        CHECK(a.target == "forearm");
        CHECK(a.nodes == k_shell_inner_set);
      }
    }
  // 13 x 13 vertices are 338 nodes: past one solve group, inside a hero's 800.
  const Patch wide = flat_patch(12, 0.12);
  ShellRegionOptions options = options_for(0.01);
  TissueReport report;
  validate_tissue(build(wide, options), ValidateOptions{}, report);
  CHECK(report.errors == 0);
  CHECK(report.warnings == 1);
  REQUIRE(find_row(report, "region.cage_size") != nullptr);
  CHECK(find_row(report, "region.cage_size")->verdict == Verdict::fail);
  options.hero = true;
  report = TissueReport{};
  validate_tissue(build(wide, options), ValidateOptions{}, report);
  CHECK(report.warnings == 0);
}

// The region under gravity through the path every runtime region takes: `build_soft_body`, then
// `settle_soft_body` at ADR-0029's 8 iterations and 2 sub-steps. Fails when the inner face is not
// held, the body falls, folds or never rests, or the cage is past one solve group.
TEST_CASE("shell region: the solver takes it, and it settles on its held inner face") {
  struct SettleLoad {
    std::string name;
    Patch patch;
    Vec3 gravity;
  };
  // The flat patch hangs its free face sideways, in shear; the cylinder presses its crown down.
  const SettleLoad loads[] = {{"flat", flat_patch(), Vec3{0.0f, -9.81f, 0.0f}},
                              {"cylinder", cylinder_patch(), Vec3{0.0f, 0.0f, -9.81f}}};
  for (const SettleLoad& l : loads) {
    CAPTURE(l.name);
    TissueFile file = build(l.patch, options_for(0.010));
    add_load(file, l.gravity);
    SoftBodyOptions options;
    options.load_state = "loaded";
    TissueSoftBody body;
    std::string error;
    REQUIRE_MESSAGE(build_soft_body(file, options, body, &error), error);
    const u32 n = l.patch.positions.size();
    CHECK(body.rest.size() == 2 * n);
    CHECK(body.volumes.size() == l.patch.triangles.size());
    CHECK(body.rest.size() <= physics::k_cage_elements_default);
    CHECK(physics::cage_size_verdict(body.rest.size(), false) == physics::CageSizeVerdict::Ok);
    REQUIRE(body.anchors.size() == n);
    for (u32 i = 0; i < n; ++i) {
      CHECK(body.anchors[i].vertex == n + i);
      CHECK(body.anchors[i].kind == physics::AttachmentKind::Rigid);
    }
    SettleResult settled;
    REQUIRE_MESSAGE(settle_soft_body(file, options, settled, &error), error);
    CHECK(settled.settled);
    CHECK(settled.steps < options.max_steps);
    CHECK(settled.inverted == 0);
    const Vector<Vec3> rest = read<Vec3>(file, "shell.nodes");
    f64 held = 0.0;
    f64 moved = 0.0;
    f64 along = 0.0;  // the free face's mean displacement along gravity
    for (u32 i = 0; i < n; ++i) {
      held = std::max(held, length(sub(p3(settled.nodes[n + i]), p3(rest[n + i]))));
      const P3 by = sub(p3(settled.nodes[i]), p3(rest[i]));
      moved = std::max(moved, length(by));
      along += dot(by, p3(l.gravity)) / 9.81 / n;
    }
    CHECK(held < 1e-6);
    CHECK(moved > 1e-6);
    CHECK(moved < 0.010);  // less than the shell is thick
    CHECK(along > 0.0);
    // The same settle again is the same bytes.
    SettleResult again;
    REQUIRE(settle_soft_body(file, options, again, &error));
    REQUIRE(again.nodes.size() == settled.nodes.size());
    CHECK(std::memcmp(again.nodes.data(), settled.nodes.data(),
                      settled.nodes.size() * sizeof(Vec3)) == 0);
    MESSAGE(l.name << ": " << body.rest.size() << " nodes, " << body.volumes.size() << " cells, "
                   << settled.steps << " steps, " << settled.simulated_s << " s simulated, "
                   << settled.wall_ms << " ms; the free face moved up to " << moved * 1e3 << " mm, "
                   << along * 1e3 << " mm along gravity on average; p99 speed "
                   << settled.final_quantile_speed_m_s << " m/s, fastest "
                   << settled.final_speed_m_s << " m/s; clamp sweeps "
                   << settled.strain_clamp_sweeps_max);
  }
}

// A bone is data until the soft body can follow one (roadmap C56, stage A1). Fails when the region
// tied to a bone differs from the one tied to the world in anything but the attachment's target, or
// when the solver takes a bone it cannot move with and holds the face in the air instead. The day
// the anchor lands this case is changed on purpose, with it, and not taken out.
TEST_CASE("shell region: a bone is recorded, and the soft body refuses it by name for now") {
  const Patch patch = cylinder_patch();
  TissueFile bone = build(patch, options_for(0.010, TargetKind::Bone));
  const TissueFile world = build(patch, options_for(0.010, TargetKind::World));
  REQUIRE(bone.blocks.size() == world.blocks.size());
  for (u32 i = 0; i < bone.blocks.size(); ++i) {
    REQUIRE(bone.blocks[i].bytes.size() == world.blocks[i].bytes.size());
    CHECK(std::memcmp(bone.blocks[i].bytes.data(), world.blocks[i].bytes.data(),
                      bone.blocks[i].bytes.size()) == 0);
  }
  TissueSoftBody body;
  std::string error;
  CHECK_FALSE(build_soft_body(bone, SoftBodyOptions{}, body, &error));
  CHECK(error.find("bone") != std::string::npos);
  CHECK(build_soft_body(world, SoftBodyOptions{}, body, &error));
}

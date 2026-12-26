// Masks from a mesh's own shape (shape_masks.h; geometry.md, "Shape masks"): the turn and the
// openness of solids whose answers are worked out by hand on that page, the same answers from the
// same solid cut finer, a sphere against its closed form, a container's masks however the points
// are divided, the asks, the key, and the two files that carry them.
#include <core/base/macros.h>
#include <core/hash/hash.h>
#include <domain/geometry/cluster.h>
#include <domain/geometry/cluster_file.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/geometry/mesh_surface.h>
#include <domain/geometry/shape_masks.h>
#include <foundation/io/vfs.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <cmath>
#include <cstring>
#include <span>
#include <string>

using namespace engine;
using namespace engine::geometry;

namespace {

constexpr f64 k_half_circle = 3.14159265358979323846;  // pi; the engine's own is an f32
// The turns come of an f32 arctangent; the lengths are exact or an f64 square root.
constexpr f64 k_turn_eps = 1e-5;

// A closed solid as an index list with three vertices a triangle: the weld is the solver's to make.
struct Solid {
  Vector<Vec3> positions;
  Vector<u32> indices;

  // Wound so that the front faces `outward`.
  void triangle(P3 a, P3 b, P3 c, P3 outward) {
    if (dot(cross(b - a, c - a), outward) < 0.0) {
      const P3 swapped = b;
      b = c;
      c = swapped;
    }
    for (const P3 p : {a, b, c}) {
      indices.push_back(positions.size());
      positions.push_back(
          Vec3(static_cast<f32>(p.x), static_cast<f32>(p.y), static_cast<f32>(p.z)));
    }
  }
  void quad(P3 a, P3 b, P3 c, P3 d, P3 outward) {
    triangle(a, b, c, outward);
    triangle(a, c, d, outward);
  }
};

P3 widened(Vec3 v) {
  return P3{static_cast<f64>(v.x), static_cast<f64>(v.y), static_cast<f64>(v.z)};
}

// The cube [0, 1]^3, each face `n` by `n` squares.
Solid cube(u32 n) {
  Solid out;
  const f64 step = 1.0 / static_cast<f64>(n);
  const auto face = [&](P3 origin, P3 u, P3 v, P3 outward) {
    for (u32 j = 0; j < n; ++j) {
      for (u32 i = 0; i < n; ++i) {
        const P3 at = origin + u * (step * static_cast<f64>(i)) + v * (step * static_cast<f64>(j));
        out.quad(at, at + u * step, at + u * step + v * step, at + v * step, outward);
      }
    }
  };
  const P3 x{1.0, 0.0, 0.0};
  const P3 y{0.0, 1.0, 0.0};
  const P3 z{0.0, 0.0, 1.0};
  const P3 zero{};
  face(zero, x, y, z * -1.0);
  face(z, x, y, z);
  face(zero, y, z, x * -1.0);
  face(x, y, z, x);
  face(zero, z, x, y * -1.0);
  face(y, z, x, y);
  return out;
}

// Two steps of 0.25 m by 0.5 m, 1 m wide: the profile A(0, 0) B(0, .25) C(.5, .25) D(.5, .5)
// E(1, .5) F(1, 0), run from z = 0 to 1 in two halves. The nosing is D's edge, the inner corner
// C's.
Solid stair() {
  Solid out;
  const P3 profile[6] = {{0.0, 0.0, 0.0}, {0.0, 0.25, 0.0}, {0.5, 0.25, 0.0},
                         {0.5, 0.5, 0.0}, {1.0, 0.5, 0.0},  {1.0, 0.0, 0.0}};
  const P3 outward[6] = {{-1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {-1.0, 0.0, 0.0},
                         {0.0, 1.0, 0.0},  {1.0, 0.0, 0.0}, {0.0, -1.0, 0.0}};
  const P3 half{0.0, 0.0, 0.5};
  for (u32 s = 0; s < 6; ++s) {
    const P3 a = profile[s];
    const P3 b = profile[(s + 1u) % 6u];
    out.quad(a, b, b + half, a + half, outward[s]);
    out.quad(a + half, b + half, b + half * 2.0, a + half * 2.0, outward[s]);
  }
  constexpr u32 k_caps[4][3] = {{0, 1, 2}, {0, 2, 5}, {2, 4, 5}, {2, 3, 4}};
  for (const auto& cap : k_caps) {
    out.triangle(profile[cap[0]], profile[cap[1]], profile[cap[2]], P3{0.0, 0.0, -1.0});
    out.triangle(profile[cap[0]] + half * 2.0, profile[cap[1]] + half * 2.0,
                 profile[cap[2]] + half * 2.0, P3{0.0, 0.0, 1.0});
  }
  return out;
}

// The same solid with every triangle cut in four at its sides' middles. The corners of the solids
// above are small binary fractions, so a middle is exact and the surface is the same surface.
Solid cut_finer(const Solid& solid) {
  Solid out;
  for (u32 t = 0; t + 2u < solid.indices.size(); t += 3u) {
    const P3 a = widened(solid.positions[solid.indices[t]]);
    const P3 b = widened(solid.positions[solid.indices[t + 1u]]);
    const P3 c = widened(solid.positions[solid.indices[t + 2u]]);
    const P3 n = cross(b - a, c - a);
    const P3 ab = (a + b) * 0.5;
    const P3 bc = (b + c) * 0.5;
    const P3 ca = (c + a) * 0.5;
    out.triangle(a, ab, ca, n);
    out.triangle(b, bc, ab, n);
    out.triangle(c, ca, bc, n);
    out.triangle(ab, bc, ca, n);
  }
  return out;
}

// A sphere of radius 1: an octahedron cut finer five times, each vertex pushed out to the sphere.
// `inside_out` winds it the other way, which makes it the wall of a round room.
Solid sphere(bool inside_out) {
  Solid out;
  for (u32 octant = 0; octant < 8; ++octant) {
    const f64 sx = (octant & 1u) != 0 ? -1.0 : 1.0;
    const f64 sy = (octant & 2u) != 0 ? -1.0 : 1.0;
    const f64 sz = (octant & 4u) != 0 ? -1.0 : 1.0;
    out.triangle(P3{sx, 0.0, 0.0}, P3{0.0, sy, 0.0}, P3{0.0, 0.0, sz}, P3{sx, sy, sz});
  }
  for (u32 level = 0; level < 5; ++level) {
    out = cut_finer(out);
    for (Vec3& p : out.positions) {
      const P3 on = normalized(widened(p));
      p = Vec3(static_cast<f32>(on.x), static_cast<f32>(on.y), static_cast<f32>(on.z));
    }
  }
  if (inside_out) {
    for (u32 t = 0; t + 2u < out.indices.size(); t += 3u) {
      const u32 second = out.indices[t + 1u];
      out.indices[t + 1u] = out.indices[t + 2u];
      out.indices[t + 2u] = second;
    }
  }
  return out;
}

// A solid ready to be asked. The BVH points into the surface beside it, so it is built in place.
struct Asked {
  Asked() = default;
  ENGINE_NON_COPYABLE(Asked);
  MeshSurface surface;
  SurfaceBvh bvh;
  ShapeEdges edges;

  void build(const Solid& solid) {
    std::string error;
    REQUIRE_MESSAGE(
        make_mesh_surface(std::span<const Vec3>(solid.positions.data(), solid.positions.size()),
                          std::span<const u32>(solid.indices.data(), solid.indices.size()),
                          "the solid", surface, error),
        error);
    bvh.build(surface);
    build_shape_edges(surface, edges);
  }
  u32 at(P3 p) const {
    for (u32 w = 0; w < edges.position.size(); ++w) {
      const P3 q = edges.position[w];
      if (q.x == p.x && q.y == p.y && q.z == p.z) return w;
    }
    FAIL("the solid has no vertex at " << p.x << ", " << p.y << ", " << p.z);
    return 0;
  }
  f64 turn(P3 p, f64 radius) const {
    const u32 point = at(p);
    f64 out = 0.0;
    solve_shape_turn(surface, edges, radius, std::span<const u32>(&point, 1),
                     std::span<f64>(&out, 1));
    return out;
  }
  f64 openness(P3 p, f64 radius) const {
    Vector<P3> directions;
    openness_directions(k_shape_rays, directions);
    return shape_openness(surface, edges, bvh,
                          std::span<const P3>(directions.data(), directions.size()),
                          openness_lift(surface), radius, at(p));
  }
};

ClusterFileMaterialShape ask_of(f32 curvature_radius_m, f32 openness_radius_m) {
  ClusterFileMaterialShape shape;
  shape.flags = k_material_shape_asks;
  shape.curvature_radius_m = curvature_radius_m;
  shape.openness_radius_m = openness_radius_m;
  shape.rays = k_shape_rays;
  return shape;
}

// The stair cut to 2,048 triangles, welded as an import is, in clusters and coarser levels, one
// material that asks for nothing.
ClusterFileData stair_container() {
  Solid solid = cut_finer(cut_finer(cut_finer(stair())));
  Vector<Vec3> no_normals;
  Vector<Vec2> no_uvs;
  weld_vertices(solid.positions, no_normals, no_uvs,
                std::span<u32>(solid.indices.data(), solid.indices.size()));
  ClusterFileData data;
  std::string error;
  REQUIRE_MESSAGE(
      build_cluster_lod(std::span<const Vec3>(solid.positions.data(), solid.positions.size()),
                        std::span<const u32>(solid.indices.data(), solid.indices.size()),
                        ClusterLodOptions{}, data.mesh, &error),
      error);
  data.materials.push_back(ClusterFileMaterial{});
  data.cluster_material.resize(data.mesh.mesh.clusters.size(), 0u);
  return data;
}

// Every point of the plan, solved `run` at a time.
Vector<u32> solved_in_runs(const ShapeMaskPlan& plan, u32 run) {
  Vector<u32> words(plan.points.size(), 0u);
  for (u32 first = 0; first < words.size(); first += run) {
    const u32 count = first + run < words.size() ? run : words.size() - first;
    solve_shape_masks(plan, first, std::span<u32>(words.data() + first, count));
  }
  return words;
}

bool same_words(const Vector<u32>& a, const Vector<u32>& b) {
  if (a.size() != b.size()) return false;
  for (u32 i = 0; i < a.size(); ++i) {
    if (a[i] != b[i]) return false;
  }
  return true;
}

}  // namespace

TEST_CASE("shape masks: a cube's edge, corner and face, worked by hand") {
  Asked solid;
  solid.build(cube(4));
  CHECK(solid.edges.not_turning == 0);
  const f64 r = 0.125;
  const P3 edge{0.5, 0.0, 0.0};
  const P3 corner{0.0, 0.0, 0.0};
  const P3 face{0.5, 0.5, 0.0};
  // One edge of a quarter turn through the whole ball: (pi/2)(2r)/(2r).
  CHECK(std::fabs(solid.turn(edge, r) - k_half_circle / 2.0) < k_turn_eps);
  // Three such edges, each half in the ball: 3(pi/2)(r)/(2r).
  CHECK(std::fabs(solid.turn(corner, r) - 3.0 * k_half_circle / 4.0) < k_turn_eps);
  // Coplanar triangles turn by nothing, exactly.
  CHECK(solid.turn(face, r) == 0.0);
  // A quarter of a metre from the corner with a ball of half a metre: 0.75 m of its own edge, and
  // sqrt(0.5^2 - 0.25^2) of each of the two others that leave the corner.
  const f64 other = std::sqrt(0.5 * 0.5 - 0.25 * 0.25);
  CHECK(std::fabs(solid.turn(P3{0.25, 0.0, 0.0}, 0.5) -
                  (k_half_circle / 2.0) * (0.75 + 2.0 * other) / (2.0 * 0.5)) < k_turn_eps);
  // Nothing of a convex solid hides any of its surface.
  for (const P3 p : {edge, corner, face})
    CHECK(solid.openness(p, 0.6) == 1.0);
}

TEST_CASE("shape masks: a stair's nosing and inner corner, worked by hand") {
  Asked solid;
  solid.build(stair());
  CHECK(solid.edges.not_turning == 0);
  const f64 r = 0.125;  // under half a riser, so a ball meets one step's edges and no other's
  const P3 nosing{0.5, 0.5, 0.5};
  const P3 inner{0.5, 0.25, 0.5};
  const P3 nosing_end{0.5, 0.5, 0.0};
  const P3 inner_end{0.5, 0.25, 0.0};
  CHECK(std::fabs(solid.turn(nosing, r) - k_half_circle / 2.0) < k_turn_eps);
  CHECK(std::fabs(solid.turn(inner, r) + k_half_circle / 2.0) < k_turn_eps);
  // Where they come out at the stair's side: the nosing's end is a cube's corner, and at the inner
  // corner's end two convex edges of the side outweigh the hollow one.
  CHECK(std::fabs(solid.turn(nosing_end, r) - 3.0 * k_half_circle / 4.0) < k_turn_eps);
  CHECK(std::fabs(solid.turn(inner_end, r) - k_half_circle / 4.0) < k_turn_eps);
  CHECK(solid.openness(nosing, r) == 1.0);
  // At the inner corner each face loses the half of its hemisphere behind the other: 1/2. The rays
  // leave a twentieth of the radius into the face, so the flattest pass the wall by, and are a
  // lattice of 64 on the whole sphere: worked through separately (the page's table) that comes to
  // 0.516, and to between 0.466 and 0.522 at 32 to 256 rays, which is the tolerance.
  CHECK(std::fabs(solid.openness(inner, r) - 0.5) < 0.06);
  CHECK(solid.openness(inner_end, r) > solid.openness(inner, r));
  CHECK(solid.openness(inner_end, r) < 1.0);
}

TEST_CASE("shape masks: cutting a solid finer leaves its answers") {
  Asked coarse;
  Asked fine;
  coarse.build(stair());
  fine.build(cut_finer(cut_finer(cut_finer(stair()))));
  CHECK(fine.surface.triangle_count() == 64u * coarse.surface.triangle_count());
  CHECK(fine.edges.not_turning == 0);
  // Every vertex of the coarse stair, at a radius that takes in several edges of the finer one.
  for (const P3 p : coarse.edges.position) {
    INFO("at " << p.x << ", " << p.y << ", " << p.z);
    CHECK(std::fabs(coarse.turn(p, 0.3) - fine.turn(p, 0.3)) < k_turn_eps);
    // The finer triangles only move where in its face a point's rays leave from.
    CHECK(std::fabs(coarse.openness(p, 0.3) - fine.openness(p, 0.3)) < 0.1);
  }
}

TEST_CASE("shape masks: a sphere's convexity is its curvature times the radius") {
  // On a sphere of radius S the edges inside the ball sum, turn times length, to twice the cap's
  // area over S, and a cap cut by a ball of radius r about a point of it has the area pi r^2
  // exactly: T is 2 pi r^2 / S over 2r, and T / pi is r / S.
  Asked ball;
  Asked room;
  ball.build(sphere(false));
  room.build(sphere(true));
  CHECK(ball.edges.not_turning == 0);
  CHECK(room.edges.not_turning == 0);
  REQUIRE(ball.edges.position.size() == room.edges.position.size());
  Vector<u32> points;
  for (u32 w = 0; w < ball.edges.position.size(); ++w)
    points.push_back(w);
  Vector<f64> out(points.size(), 0.0);
  Vector<f64> in(points.size(), 0.0);
  const std::span<const u32> all(points.data(), points.size());
  solve_shape_turn(ball.surface, ball.edges, 0.3, all, std::span<f64>(out.data(), out.size()));
  solve_shape_turn(room.surface, room.edges, 0.3, all, std::span<f64>(in.data(), in.size()));
  f64 least = 9.0;
  f64 most = 0.0;
  for (u32 i = 0; i < points.size(); ++i) {
    least = out[i] / k_half_circle < least ? out[i] / k_half_circle : least;
    most = out[i] / k_half_circle > most ? out[i] / k_half_circle : most;
    // From inside, the same wall is as hollow as it was convex.
    CHECK(std::fabs(in[i] + out[i]) < k_turn_eps);
  }
  INFO("convexity " << least << " to " << most);
  CHECK(least > 0.3 - 0.03);
  CHECK(most < 0.3 + 0.03);
}

TEST_CASE("shape masks: a border, a third triangle and a misturned pair do not turn") {
  // Two triangles that share an edge and face the same way, a third on the same edge, and a pair
  // wound against each other: only a clean pair of opposite windings has an outside to turn about.
  const Vec3 corners[5] = {Vec3(0.0f, 0.0f, 0.0f), Vec3(1.0f, 0.0f, 0.0f), Vec3(0.0f, 1.0f, 0.0f),
                           Vec3(0.0f, -1.0f, 1.0f), Vec3(0.0f, -1.0f, -1.0f)};
  const auto turns = [&](std::span<const u32> indices, u32& not_turning) {
    MeshSurface surface;
    std::string error;
    REQUIRE_MESSAGE(make_mesh_surface(corners, indices, "the sheet", surface, error), error);
    ShapeEdges edges;
    build_shape_edges(surface, edges);
    not_turning = edges.not_turning;
    f64 sum = 0.0;
    for (const ShapeEdges::Edge& edge : edges.edges)
      sum += std::fabs(edge.turn);
    return sum;
  };
  u32 not_turning = 0;
  const u32 pair[6] = {0, 1, 2, 1, 0, 3};
  CHECK(turns(pair, not_turning) > 0.1);
  CHECK(not_turning == 4);  // the sheet's border
  const u32 misturned[6] = {0, 1, 2, 0, 1, 3};
  CHECK(turns(misturned, not_turning) == 0.0);
  CHECK(not_turning == 5);
  const u32 three[9] = {0, 1, 2, 1, 0, 3, 1, 0, 4};
  CHECK(turns(three, not_turning) == 0.0);
  CHECK(not_turning == 7);

  // The walk stops at such an edge from either side of it. The misturned pair again, with a
  // triangle folded up over the first one's edge from corner 1 to corner 2: normals (0, 0, 1) and
  // (-1, -1, 1), so a hollow of atan(sqrt 2) along sqrt 2 metres. Corner 2 is on that edge. Corner
  // 3 is joined to it only across the misturned one, and a ball that holds everything still sees 0.
  Solid folded;
  for (const Vec3 p : corners)
    folded.positions.push_back(p);
  folded.positions.push_back(Vec3(1.0f, 1.0f, 1.0f));
  for (const u32 index : {0u, 1u, 2u, 0u, 1u, 3u, 2u, 1u, 5u})
    folded.indices.push_back(index);
  Asked sheet;
  sheet.build(folded);
  const f64 hollow = std::atan(std::sqrt(2.0)) * std::sqrt(2.0) / (2.0 * 10.0);
  CHECK(std::fabs(sheet.turn(P3{0.0, 1.0, 0.0}, 10.0) + hollow) < k_turn_eps);
  CHECK(sheet.turn(P3{0.0, -1.0, 1.0}, 10.0) == 0.0);
}

TEST_CASE("shape masks: the word packs to the nearest 255th") {
  CHECK(pack_shape_mask(ShapeMask{}) == k_shape_mask_neutral);
  ShapeMask mask;
  mask.convexity = 0.75f;
  mask.concavity = 0.0f;
  mask.openness = 0.2f;
  CHECK(pack_shape_mask(mask) == (191u | (51u << 16u)));
  mask.concavity = 0.85f;  // 216.75 of 255: the nearest is above
  CHECK(pack_shape_mask(mask) == (191u | (217u << 8u) | (51u << 16u)));
  mask.convexity = 4.0f;
  mask.concavity = -1.0f;
  CHECK((pack_shape_mask(mask) & 0xFFFFu) == 255u);
  const ShapeMask back = unpack_shape_mask(191u | (7u << 8u) | (51u << 16u));
  CHECK(back.convexity == 191.0f / 255.0f);
  CHECK(back.concavity == 7.0f / 255.0f);
  CHECK(back.openness == 51.0f / 255.0f);
}

TEST_CASE("shape masks: a container's masks are the same however the points are divided") {
  ClusterFileData data = stair_container();
  REQUIRE(data.mesh.level_cluster_counts.size() > 1);
  CHECK_FALSE(shape_masks_asked(data));
  data.material_shape.push_back(ask_of(0.125f, 0.125f));
  CHECK(shape_masks_asked(data));
  ShapeMaskPlan plan;
  std::string error;
  REQUIRE_MESSAGE(plan_shape_masks(data, plan, error), error);
  CHECK(plan.surface.triangle_count() == 2048);
  // Once a place, whatever number of clusters and levels carry it.
  CHECK(plan.points.size() < data.mesh.mesh.vertices.size());
  const Vector<u32> whole = solved_in_runs(plan, plan.points.size());
  for (const u32 run : {1u, 7u, 64u, 1000u}) {
    INFO("runs of " << run);
    CHECK(same_words(whole, solved_in_runs(plan, run)));
  }

  Vector<u32> masks;
  gather_shape_masks(plan, std::span<const u32>(whole.data(), whole.size()), masks);
  REQUIRE(masks.size() == data.mesh.mesh.vertices.size());
  u32 nosings = 0;
  u32 inners = 0;
  for (u32 v = 0; v < masks.size(); ++v) {
    const Vec3 p = data.mesh.mesh.vertices[v];
    const ShapeMask mask = unpack_shape_mask(masks[v]);
    // Clear of the stair's sides, in every level that keeps a vertex there.
    if (p.x != 0.5f || p.z < 0.25f || p.z > 0.75f) continue;
    if (p.y == 0.5f) {
      ++nosings;
      CHECK(std::fabs(mask.convexity - 0.5f) < 0.005f);
      CHECK(mask.concavity == 0.0f);
      CHECK(mask.openness == 1.0f);
    } else if (p.y == 0.25f) {
      ++inners;
      CHECK(mask.convexity == 0.0f);
      CHECK(std::fabs(mask.concavity - 0.5f) < 0.005f);
      CHECK(std::fabs(mask.openness - 0.5f) < 0.1f);
    }
  }
  CHECK(nosings > 0);
  CHECK(inners > 0);

  // The words themselves, in the points' order, which is the positions' and no builder's: the same
  // on every toolchain. Moves only with `k_shape_mask_version`.
  CHECK(hash_bytes(whole.data(), whole.size() * sizeof(u32)) == G335_STAIR_WORDS_HASH_OWED);
}

TEST_CASE("shape masks: each material's clusters get its own radii, an unasked one's neutral") {
  ClusterFileData data = stair_container();
  data.materials.resize(4, ClusterFileMaterial{});
  for (u32 c = 0; c < data.cluster_material.size(); ++c)
    data.cluster_material[c] = c % 4u;
  // The first and the last ask for the same, so they share the work.
  data.material_shape.push_back(ask_of(0.125f, 0.125f));
  data.material_shape.push_back(ask_of(0.25f, 0.5f));
  data.material_shape.push_back(ClusterFileMaterialShape{});
  data.material_shape.push_back(ask_of(0.125f, 0.125f));
  ShapeMaskPlan plan;
  std::string error;
  REQUIRE_MESSAGE(plan_shape_masks(data, plan, error), error);
  CHECK(plan.asks.size() == 2);
  const Vector<u32> words = solved_in_runs(plan, 50);
  Vector<u32> masks;
  gather_shape_masks(plan, std::span<const u32>(words.data(), words.size()), masks);

  const auto alone = [&](f32 curvature, f32 openness) {
    ClusterFileData one = stair_container();
    one.material_shape.push_back(ask_of(curvature, openness));
    ShapeMaskPlan its;
    std::string why;
    REQUIRE_MESSAGE(plan_shape_masks(one, its, why), why);
    const Vector<u32> solved = solved_in_runs(its, its.points.size());
    Vector<u32> out;
    gather_shape_masks(its, std::span<const u32>(solved.data(), solved.size()), out);
    return out;
  };
  const Vector<u32> narrow = alone(0.125f, 0.125f);
  const Vector<u32> wide = alone(0.25f, 0.5f);
  REQUIRE(narrow.size() == masks.size());
  REQUIRE(wide.size() == masks.size());
  u32 wrong = 0;
  for (u32 c = 0; c < data.mesh.mesh.clusters.size(); ++c) {
    const ClusterDesc& cluster = data.mesh.mesh.clusters[c];
    for (u32 i = 0; i < cluster.vertex_count; ++i) {
      const u32 v = cluster.vertex_offset + i;
      const u32 material = data.cluster_material[c];
      const u32 want = material == 2 ? k_shape_mask_neutral : (material == 1 ? wide[v] : narrow[v]);
      if (masks[v] != want) ++wrong;
    }
  }
  CHECK(wrong == 0);
}

TEST_CASE("shape masks: the ask is a section of its own, and only a container that asks has it") {
  const test::TempDir tmp("geometry_shape_ask");
  REQUIRE(tmp.ok());
  std::string error;
  ClusterFileData data = stair_container();
  const u64 plain_hash = cluster_file_hash(data);
  const std::string plain = tmp.file("plain.clusters");
  REQUIRE_MESSAGE(write_cluster_file(plain, data, &error), error);
  {
    ClusterFileReader reader;
    REQUIRE_MESSAGE(reader.open(plain, nullptr, &error), error);
    CHECK(reader.element_count(ClusterSection::MaterialShape) == 0);
    CHECK(reader.header_hash() == plain_hash);
  }

  data.material_shape.push_back(ask_of(0.125f, 0.5f));
  const u64 asked_hash = cluster_file_hash(data);
  CHECK(asked_hash != plain_hash);
  const std::string asked = tmp.file("asked.clusters");
  REQUIRE_MESSAGE(write_cluster_file(asked, data, &error), error);
  ClusterFileData read;
  REQUIRE_MESSAGE(read_cluster_file(asked, read, &error), error);
  REQUIRE(read.material_shape.size() == 1);
  CHECK(std::memcmp(&read.material_shape[0], &data.material_shape[0],
                    sizeof(ClusterFileMaterialShape)) == 0);
  // The masks are named by the container's hash, so an ask's radius names other masks.
  data.material_shape[0].openness_radius_m = 0.25f;
  CHECK(shape_mask_key(cluster_file_hash(data)) != shape_mask_key(asked_hash));

  // A record outside the ranges a build solves is refused, as is one record for two materials.
  const auto refused = [&](const ClusterFileMaterialShape& shape) {
    ClusterFileData bad = stair_container();
    bad.material_shape.push_back(shape);
    const std::string path = tmp.file("bad.clusters");
    std::string why;
    ClusterFileData out;
    return !write_cluster_file(path, bad, &why) || !read_cluster_file(path, out, &why);
  };
  CHECK_FALSE(refused(ask_of(0.125f, 0.5f)));
  CHECK(refused(ask_of(0.0f, 0.5f)));
  CHECK(refused(ask_of(0.125f, 100.0f)));
  ClusterFileMaterialShape no_rays = ask_of(0.125f, 0.5f);
  no_rays.rays = 0;
  CHECK(refused(no_rays));
  data.materials.push_back(ClusterFileMaterial{});
  const std::string short_path = tmp.file("short.clusters");
  CHECK((!write_cluster_file(short_path, data, &error) ||
         !read_cluster_file(short_path, read, &error)));
}

TEST_CASE("shape masks: the file answers its own container and no other") {
  const test::TempDir tmp("geometry_shape_file");
  REQUIRE(tmp.ok());
  const u64 container = 0x0123456789abcdefull;
  CHECK(shape_mask_path("ddc", 0xabcull) == "ddc/shape/0000000000000abc.shape");
  Vector<u32> masks;
  for (u32 i = 0; i < 300; ++i)
    masks.push_back(k_shape_mask_neutral | i);
  const std::string path = tmp.file("some.shape");
  std::string error;
  REQUIRE_MESSAGE(
      write_shape_masks(path, container, std::span<const u32>(masks.data(), masks.size()), &error),
      error);
  Vector<u32> read;
  REQUIRE_MESSAGE(read_shape_masks(path, container, read, &error), error);
  CHECK(same_words(read, masks));

  CHECK_FALSE(read_shape_masks(path, container + 1u, read, &error));
  CHECK(read.empty());
  CHECK_FALSE(read_shape_masks(tmp.file("absent.shape"), container, read, &error));
  std::string bytes;
  REQUIRE(io::read_file(path, bytes) == io::Status::Ok);
  REQUIRE(bytes.size() == sizeof(ShapeMaskFileHeader) + 300u * sizeof(u32));
  const auto refuses = [&](const std::string& altered) {
    const std::string other = tmp.file("altered.shape");
    REQUIRE(io::write_file(other, altered) == io::Status::Ok);
    return !read_shape_masks(other, container, read, &error) && read.empty();
  };
  CHECK(refuses(bytes.substr(0, 20)));
  CHECK(refuses(bytes.substr(0, bytes.size() - 4)));
  std::string flipped = bytes;
  flipped[100] = static_cast<char>(flipped[100] ^ 1);
  CHECK(refuses(flipped));
  flipped = bytes;
  flipped[0] = 'X';
  CHECK(refuses(flipped));
}

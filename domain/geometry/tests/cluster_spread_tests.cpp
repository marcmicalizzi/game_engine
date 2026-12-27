// What a cluster holds (geometry.md, "What a cluster holds"; roadmap R546): the surface of its box
// over the area of its triangles, and the connected parts among them. The clusters here are written
// out by hand and not built, so every figure is arithmetic and not the builder's choice. No device.
#include <domain/geometry/cluster_lod.h>

#include <doctest/doctest.h>

#include <cmath>
#include <limits>

using namespace engine;
using namespace engine::geometry;

namespace {

// Appends clusters to a mesh, corner by corner; `end` closes one at a level of the hierarchy.
struct Clusters {
  ClusterLodMesh out;
  u32 first_vertex = 0;
  u32 first_triangle = 0;

  u32 corner(Vec3 p) {
    out.mesh.vertices.push_back(p);
    return out.mesh.vertices.size() - 1 - first_vertex;
  }
  void triangle(u32 a, u32 b, u32 c) { out.mesh.triangles.push_back(ClusterMesh::pack(a, b, c)); }
  // Two triangles over four corners of its own: `origin`, and the sides `u` and `v` from it.
  void patch(Vec3 origin, Vec3 u, Vec3 v) {
    const u32 a = corner(origin);
    const u32 b = corner(origin + u);
    const u32 c = corner(origin + u + v);
    const u32 d = corner(origin + v);
    triangle(a, b, c);
    triangle(a, c, d);
  }
  void end(u32 level) {
    ClusterDesc desc;
    desc.vertex_offset = first_vertex;
    desc.triangle_offset = first_triangle;
    desc.vertex_count = out.mesh.vertices.size() - first_vertex;
    desc.triangle_count = out.mesh.triangles.size() - first_triangle;
    out.mesh.clusters.push_back(desc);
    ClusterLodDesc lod{};
    lod.parent_error = k_lod_terminal_error;
    lod.level = level;
    out.lod.push_back(lod);
    first_vertex = out.mesh.vertices.size();
    first_triangle = out.mesh.triangles.size();
  }
};

// A wall 4 m wide and 2 m tall in 1 m squares that share their corners, standing in the plane
// z = 0, its width along (across.x, across.z).
void wall(Clusters& to, f32 across_x, f32 across_z) {
  for (u32 j = 0; j <= 2; ++j) {
    for (u32 i = 0; i <= 4; ++i) {
      const f32 along = static_cast<f32>(i);
      to.corner(Vec3{along * across_x, static_cast<f32>(j), along * across_z});
    }
  }
  for (u32 j = 0; j < 2; ++j) {
    for (u32 i = 0; i < 4; ++i) {
      const u32 a = j * 5 + i;
      to.triangle(a, a + 1, a + 6);
      to.triangle(a, a + 6, a + 5);
    }
  }
  to.end(0);
}

}  // namespace

TEST_CASE("cluster spread: a flat patch in an axis plane reads two") {
  // The box is 4 x 2 x 0 m: two faces of 8 m2 and four of nothing, 16 m2, over triangles of 8 m2.
  // Every coordinate, product and sum is a small whole number or a half of one and every root is of
  // a square, so the figure is 2 exactly and needs no bound.
  Clusters clusters;
  wall(clusters, 1.0f, 0.0f);
  const ClusterShapes shapes = measure_cluster_shapes(clusters.out);
  CHECK(shapes.finest.clusters == 1);
  CHECK(shapes.finest.degenerate == 0);
  CHECK(shapes.finest.spread_median == 2.0);
  CHECK(shapes.finest.spread_p95 == 2.0);
  CHECK(shapes.finest.spread_worst == 2.0);
  CHECK(shapes.finest.pieces_worst == 1);
  CHECK(shapes.finest.many_pieces == 0);
  // The one cluster is of the finest level, so the whole mesh says the same.
  CHECK(shapes.all.clusters == 1);
  CHECK(shapes.all.spread_worst == 2.0);
}

TEST_CASE("cluster spread: the same patch turned about the vertical reads its oblique box") {
  // Turned 16.11 degrees, c = 0.960731 and s = 0.277482, the wall's 4 m lie 4 c along x and 4 s
  // along z. The box is 3.842923 x 2 x 1.109929 m; its surface is
  //   2 (3.842923 x 2 + 2 x 1.109929 + 1.109929 x 3.842923)
  //   = 2 (7.685846 + 2.219859 + 4.265373) = 28.342155 m2,
  // over the same 8 m2: 3.542769, which is 2 (c + s + 2 c s). The area of the triangles is a
  // turn's to keep.
  // The bound: a corner's x and z are each rounded to a float under 4, so off by at most 1.2e-7 m
  // (half a step), and its product adds as much again. The box's surface moves by at most twice the
  // sum of its sides, twice, times that: 2 x 2 x 6.96 x 2.4e-7 = 6.7e-6 m2, 8.4e-7 of the figure
  // after the division by 8, and the area by a like share. 1e-5 is over both together.
  const f64 c = 0.960730738986695;
  const f64 s = 0.2774823366740285;
  Clusters clusters;
  wall(clusters, static_cast<f32>(c), static_cast<f32>(s));
  const ClusterShapes shapes = measure_cluster_shapes(clusters.out);
  CHECK(std::fabs(shapes.finest.spread_median - 3.542769) < 1e-5);
  CHECK(std::fabs(shapes.finest.spread_median - 2.0 * (c + s + 2.0 * c * s)) < 1e-5);
  CHECK(shapes.finest.pieces_worst == 1);
}

TEST_CASE("cluster spread: two patches apart in one cluster are two pieces in a mostly empty box") {
  // Two squares of 1 m on the ground, 3 m of nothing between them: the box is 5 x 0 x 1 m, 10 m2
  // of surface over 2 m2 of triangles, 5 exactly.
  Clusters clusters;
  clusters.patch(Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.0f, 0.0f, 1.0f}, Vec3{1.0f, 0.0f, 0.0f});
  clusters.patch(Vec3{4.0f, 0.0f, 0.0f}, Vec3{0.0f, 0.0f, 1.0f}, Vec3{1.0f, 0.0f, 0.0f});
  clusters.end(0);
  const ClusterShapes shapes = measure_cluster_shapes(clusters.out);
  CHECK(shapes.finest.spread_worst == 5.0);
  CHECK(shapes.finest.pieces_worst == 2);
  CHECK(shapes.finest.many_pieces == 1);
}

TEST_CASE("cluster spread: patches that touch are one piece though no vertex is shared") {
  // The second square starts where the first ends: two corners of each stand at one position, each
  // square with vertices of its own, as an importer's split at a hard edge leaves them. The box is
  // 2 x 0 x 1 m, 4 m2 over 2 m2.
  Clusters clusters;
  clusters.patch(Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.0f, 0.0f, 1.0f}, Vec3{1.0f, 0.0f, 0.0f});
  clusters.patch(Vec3{1.0f, 0.0f, 0.0f}, Vec3{0.0f, 0.0f, 1.0f}, Vec3{1.0f, 0.0f, 0.0f});
  clusters.end(0);
  const ClusterShapes shapes = measure_cluster_shapes(clusters.out);
  CHECK(shapes.finest.spread_worst == 2.0);
  CHECK(shapes.finest.pieces_worst == 1);
  CHECK(shapes.finest.many_pieces == 0);
}

TEST_CASE("cluster spread: a cluster with no area is counted apart and divides nothing") {
  // Three corners on one line, a triangle of no area; beside it a cluster of one flat square, whose
  // figures are the only ones there are to order.
  Clusters clusters;
  const u32 a = clusters.corner(Vec3{0.0f, 0.0f, 0.0f});
  const u32 b = clusters.corner(Vec3{1.0f, 0.0f, 0.0f});
  const u32 c = clusters.corner(Vec3{2.0f, 0.0f, 0.0f});
  clusters.triangle(a, b, c);
  clusters.end(0);
  {
    const ClusterShapes alone = measure_cluster_shapes(clusters.out);
    CHECK(alone.finest.clusters == 1);
    CHECK(alone.finest.degenerate == 1);
    CHECK(alone.finest.spread_median == 0.0);
    CHECK(alone.finest.spread_worst == 0.0);
    CHECK(alone.finest.pieces_worst == 1);  // its triangle is a piece all the same
  }
  clusters.patch(Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.0f, 0.0f, 1.0f}, Vec3{1.0f, 0.0f, 0.0f});
  clusters.end(0);
  const ClusterShapes shapes = measure_cluster_shapes(clusters.out);
  CHECK(shapes.finest.clusters == 2);
  CHECK(shapes.finest.degenerate == 1);
  CHECK(shapes.finest.spread_median == 2.0);
  CHECK(shapes.finest.spread_worst == 2.0);
}

TEST_CASE("cluster spread: a position that is not finite is counted apart and never sorted") {
  // A container is read as it is given, so a cluster can hold any float. Four of them: one flat
  // square, spread 2 and one piece; two squares apart with one corner's x not a number; two squares
  // apart, spread 5 and two pieces; and, of level 1, a square with a corner infinitely far up. The
  // second and the fourth are in no figure, so each set orders 2 and 5, and 1 and 2 pieces: of two
  // values the median, element 1, is the larger, and so is the 95th percentile, element 190 / 100.
  const auto last_corner = [](Clusters& of) -> Vec3& {
    return of.out.mesh.vertices[of.out.mesh.vertices.size() - 1];
  };
  const Vec3 u{0.0f, 0.0f, 1.0f}, v{1.0f, 0.0f, 0.0f};
  Clusters clusters;
  clusters.patch(Vec3{0.0f, 0.0f, 0.0f}, u, v);
  clusters.end(0);
  clusters.patch(Vec3{0.0f, 0.0f, 0.0f}, u, v);
  clusters.patch(Vec3{4.0f, 0.0f, 0.0f}, u, v);
  last_corner(clusters).x = std::numeric_limits<f32>::quiet_NaN();
  clusters.end(0);
  clusters.patch(Vec3{0.0f, 0.0f, 0.0f}, u, v);
  clusters.patch(Vec3{4.0f, 0.0f, 0.0f}, u, v);
  clusters.end(0);
  clusters.patch(Vec3{0.0f, 0.0f, 0.0f}, u, v);
  last_corner(clusters).y = std::numeric_limits<f32>::infinity();
  clusters.end(1);
  const ClusterShapes shapes = measure_cluster_shapes(clusters.out);
  CHECK(shapes.finest.clusters == 3);
  CHECK(shapes.finest.degenerate == 1);
  CHECK(shapes.all.clusters == 4);
  CHECK(shapes.all.degenerate == 2);
  for (const ClusterShape& set : {shapes.finest, shapes.all}) {
    CHECK(set.spread_median == 5.0);
    CHECK(set.spread_p95 == 5.0);
    CHECK(set.spread_worst == 5.0);
    CHECK(set.pieces_median == 2);
    CHECK(set.pieces_worst == 2);
    CHECK(set.many_pieces == 1);
  }
}

TEST_CASE("cluster spread: the figures are ordered over a level found in each cluster's record") {
  // A cluster of level 1 is stored first: one flat square, spread 2 and one piece. After it, 21 of
  // the finest level: two squares of 1 m with g metres between them, g from 21 down to 1, whose box
  // is (2 + g) x 0 x 1 m, 2 (2 + g) m2 over 2 m2, spread 2 + g.
  //   the finest level: 3 to 23, 21 values; the median is element 10, 13; the 95th percentile
  //     element 21 x 95 / 100 = 19, 22; the worst 23
  //   every level: 2 to 23, 22 values; the median is element 11, 13; the 95th percentile element
  //     22 x 95 / 100 = 20, 22; the worst 23
  Clusters clusters;
  clusters.patch(Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.0f, 0.0f, 1.0f}, Vec3{1.0f, 0.0f, 0.0f});
  clusters.end(1);
  for (u32 g = 21; g >= 1; --g) {
    clusters.patch(Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.0f, 0.0f, 1.0f}, Vec3{1.0f, 0.0f, 0.0f});
    clusters.patch(Vec3{static_cast<f32>(1 + g), 0.0f, 0.0f}, Vec3{0.0f, 0.0f, 1.0f},
                   Vec3{1.0f, 0.0f, 0.0f});
    clusters.end(0);
  }
  const ClusterShapes shapes = measure_cluster_shapes(clusters.out);
  CHECK(shapes.finest.clusters == 21);
  CHECK(shapes.finest.spread_median == 13.0);
  CHECK(shapes.finest.spread_p95 == 22.0);
  CHECK(shapes.finest.spread_worst == 23.0);
  CHECK(shapes.finest.pieces_median == 2);
  CHECK(shapes.finest.many_pieces == 21);
  CHECK(shapes.all.clusters == 22);
  CHECK(shapes.all.spread_median == 13.0);
  CHECK(shapes.all.spread_p95 == 22.0);
  CHECK(shapes.all.spread_worst == 23.0);
  CHECK(shapes.all.pieces_median == 2);
  CHECK(shapes.all.pieces_p95 == 2);
  CHECK(shapes.all.many_pieces == 21);
}

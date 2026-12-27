// The loose-island rule's grown parts stay inside the mesh they came from (geometry.md, "A grown
// island stays inside its source"; roadmap G355). The rule removes one of each pair of loose parts
// and scales the other about its own centre to the area of both, so a part beside the mesh's edge
// would be scaled over it, and the mesh's one 16-bit grid is fitted to every vertex of every level.
// Such a part is moved back in, and grown less where it is too large for that. No device.
//
// **The slabs, by hand.** 16 x 16 square slabs lie in the plane y = 0 on a tile 1,024 m on a side:
// 64 m apart and 60 m wide, so slab i spans 64 i + 2 to 64 i + 62 on its axis and the source's box
// is 2 to 1,022 m on x and on z. A slab of the first row has its centre at 32 m and a half side of
// 30. A pairing of equals doubles its area, which moves its corners least done every way by sqrt(2)
// ((sqrt(2) - 1) of its radius, against the whole of its half width for growth across alone). Left
// where it is, it would reach:
//
//   pairings   half side      its low edge   outside the box
//   1          30 sqrt(2)     -10.43 m       12.43 m
//   2          60             -28 m          30 m
//   3          60 sqrt(2)     -52.85 m       54.85 m
//
// A corner of the tile's corner slab is as far out on both axes, sqrt(2) times that from the box.
// Which slab of a pair survives is the order's to say; that some slab of the first row or column
// survives its first pairing is not: of two equals the one that comes first on the curve is kept,
// and the slab at the tile's low corner comes before every other.
//
// **The sheets, by hand.** 64 square sheets 60 m wide lie one over another, 4 m apart, every other
// one 10 m farther along x and 20 m along z, so the source's box is 70 m by 80. A pairing asks for
// 60 sqrt(2) = 84.85 m where x has 70: the share of the growth that fits is
// (70 - 60) / (84.85 - 60) = 0.402, the scale 1 + 0.402 (sqrt(2) - 1) = 7/6, and the sheet a
// square of 70 m on both axes, 4,900 m2 of the pair's 7,200, where corners held to the box one by
// one would make it 70 by 80. At the next level it has no room on x, and grows no more.
#include <domain/geometry/cluster_lod.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <string>

using namespace engine;
using namespace engine::geometry;

namespace {

struct Source {
  Vector<Vec3> positions;
  Vector<u32> indices;

  // An open square facing +y: two triangles over four vertices of its own.
  void square(f32 x0, f32 y, f32 z0, f32 side) {
    const u32 first = positions.size();
    positions.push_back(Vec3{x0, y, z0});
    positions.push_back(Vec3{x0, y, z0 + side});
    positions.push_back(Vec3{x0 + side, y, z0 + side});
    positions.push_back(Vec3{x0 + side, y, z0});
    for (const u32 v : {0u, 1u, 2u, 0u, 2u, 3u})
      indices.push_back(first + v);
  }
};

// Every coordinate is a whole number of metres, so it is the same float on every toolchain.
constexpr u32 k_slabs = 16;  // a side
constexpr f32 k_pitch = 64.0f;
constexpr f32 k_side = 60.0f;

Source make_slabs() {
  Source out;
  for (u32 z = 0; z < k_slabs; ++z) {
    for (u32 x = 0; x < k_slabs; ++x)
      out.square(static_cast<f32>(x) * k_pitch + 2.0f, 0.0f, static_cast<f32>(z) * k_pitch + 2.0f,
                 k_side);
  }
  return out;
}

Source make_sheets() {
  Source out;
  for (u32 i = 0; i < 64; ++i) {
    const bool shifted = i % 2 != 0;
    out.square(shifted ? 10.0f : 0.0f, static_cast<f32>(i) * 4.0f, shifted ? 20.0f : 0.0f, k_side);
  }
  return out;
}

// As an import builds it when nobody asks for anything, or the same with the island rule off.
void build(const Source& source, bool loose_islands, ClusterLodMesh& out) {
  ClusterLodOptions options = imported_lod_options(ClusterLodOptions{});
  REQUIRE(options.loose_islands);
  options.loose_islands = loose_islands;
  std::string error;
  REQUIRE_MESSAGE(build_cluster_lod(source.positions, source.indices, options, out, &error), error);
  if (loose_islands) CHECK_MESSAGE(validate_cluster_lod(out, source.indices, &error), error);
}

// The mesh's vertices outside the box of the source's own positions, counted here from the source
// and not from the mesh's finest level, which is what the build's statistic reads.
LodReach recount(const Source& source, const ClusterLodMesh& lod) {
  Vec3 lo = source.positions[0], hi = lo;
  for (const Vec3& p : source.positions) {
    lo = Vec3{std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
    hi = Vec3{std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
  }
  const auto past = [](f32 low, f32 high, f32 at) {
    if (at < low) return static_cast<f64>(low) - static_cast<f64>(at);
    if (at > high) return static_cast<f64>(at) - static_cast<f64>(high);
    return 0.0;
  };
  LodReach out;
  for (const Vec3& p : lod.mesh.vertices) {
    const f64 d[3] = {past(lo.x, hi.x, p.x), past(lo.y, hi.y, p.y), past(lo.z, hi.z, p.z)};
    if (d[0] == 0.0 && d[1] == 0.0 && d[2] == 0.0) continue;
    ++out.vertices;
    out.farthest = std::max(out.farthest, std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]));
  }
  return out;
}

// The parts of the first level above the finest, whose triangles are each half of a square.
struct FirstLevel {
  u32 triangles = 0;
  f64 widest = 0.0;      // the longest a triangle is on x or on z
  f64 skew = 0.0;        // the largest difference between the two: 0 while a part keeps its shape
  f64 over_error = 0.0;  // the farthest a vertex is from its source's, over its cluster's error
};

FirstLevel first_level(const Source& source, const ClusterLodMesh& lod) {
  FirstLevel out;
  for (u32 c = 0; c < lod.mesh.clusters.size(); ++c) {
    if (lod.lod[c].level != 1) continue;
    const ClusterDesc& desc = lod.mesh.clusters[c];
    for (u32 t = desc.triangle_offset; t < desc.triangle_offset + desc.triangle_count; ++t) {
      f64 lo[2] = {1e300, 1e300}, hi[2] = {-1e300, -1e300};
      for (u32 k = 0; k < 3; ++k) {
        const u32 v = desc.vertex_offset + ClusterMesh::unpack(lod.mesh.triangles[t], k);
        const Vec3 p = lod.mesh.vertices[v];
        const f64 at[2] = {static_cast<f64>(p.x), static_cast<f64>(p.z)};
        for (u32 axis = 0; axis < 2; ++axis) {
          lo[axis] = std::min(lo[axis], at[axis]);
          hi[axis] = std::max(hi[axis], at[axis]);
        }
      }
      ++out.triangles;
      const f64 x = hi[0] - lo[0], z = hi[1] - lo[1];
      out.widest = std::max(out.widest, std::max(x, z));
      out.skew = std::max(out.skew, std::abs(x - z));
    }
    for (u32 v = desc.vertex_offset; v < desc.vertex_offset + desc.vertex_count; ++v) {
      const Vec3 p = lod.mesh.vertices[v];
      const Vec3 q = source.positions[lod.mesh.vertex_source[v]];
      const f64 x = static_cast<f64>(p.x) - static_cast<f64>(q.x);
      const f64 y = static_cast<f64>(p.y) - static_cast<f64>(q.y);
      const f64 z = static_cast<f64>(p.z) - static_cast<f64>(q.z);
      const f64 moved = std::sqrt(x * x + y * y + z * z);
      const f64 error = static_cast<f64>(lod.lod[c].own_error);
      if (!(moved > 0.0)) continue;
      out.over_error = std::max(out.over_error, error > 0.0 ? moved / error : 1e300);
    }
  }
  return out;
}

// What both meshes are held to: no vertex outside, by the build's count and by this file's, and
// the grid the source alone would have, which is what the same build has without the rule.
void check_inside(const Source& source, const ClusterLodMesh& with, const ClusterLodMesh& without) {
  const LodReach counted = recount(source, with);
  CHECK(counted.vertices == 0);
  CHECK(counted.farthest == 0.0);
  CHECK(with.aggregate.vertices_outside == counted.vertices);
  CHECK(with.aggregate.farthest_outside == counted.farthest);
  CHECK(recount(source, without).vertices == 0);
  CHECK(with.mesh.quant_origin.x == without.mesh.quant_origin.x);
  CHECK(with.mesh.quant_origin.y == without.mesh.quant_origin.y);
  CHECK(with.mesh.quant_origin.z == without.mesh.quant_origin.z);
  CHECK(with.mesh.quant_scale == without.mesh.quant_scale);
}

void report(const char* name, const ClusterLodMesh& lod) {
  const AggregateStats& a = lod.aggregate;
  MESSAGE(name << ": " << lod.level_cluster_counts.size() << " levels, " << a.groups << " groups, "
               << a.by_islands << " by islands, " << a.regular << " regular, " << a.sloppy
               << " sloppy; " << a.islands_removed << " parts removed, " << a.vertices_added
               << " vertices added; " << a.vertices_outside << " of " << lod.mesh.vertices.size()
               << " vertices outside the source's box, the farthest " << a.farthest_outside
               << " m; a grid step of " << lod.mesh.quant_scale * 1000.0f << " mm");
}

}  // namespace

TEST_CASE("island bounds: no level of a tile of loose slabs leaves the tile's own box") {
  const Source slabs = make_slabs();
  REQUIRE(slabs.indices.size() == 3 * 512);
  ClusterLodMesh with, without;
  build(slabs, true, with);
  build(slabs, false, without);
  report("slabs", with);
  report("slabs with no island rule", without);
  // The premise: the rule made levels of this mesh by pairing its parts.
  REQUIRE(with.aggregate.by_islands > 0);
  REQUIRE(with.aggregate.islands_removed > 0);
  REQUIRE(with.aggregate.islands_grown > 0);
  REQUIRE(with.aggregate.vertices_added > 0);
  REQUIRE(without.aggregate.vertices_added == 0);

  check_inside(slabs, with, without);

  // Every slab had room to grow, so each has the area of its pair and is square still: one at the
  // edge was moved in whole. The error says how far, the move in with it.
  const FirstLevel first = first_level(slabs, with);
  MESSAGE("slabs, the first level: " << first.triangles << " triangles, the widest " << first.widest
                                     << " m, " << first.over_error << " of the error moved");
  REQUIRE(first.triangles > 0);
  CHECK(std::abs(first.widest - 60.0 * std::sqrt(2.0)) < 1e-3);
  CHECK(first.skew < 1e-3);
  CHECK(first.over_error > 0.0);
  CHECK(first.over_error <= 1.0 + 1e-9);
}

TEST_CASE("island bounds: a sheet too large for the box is grown as far as it fits") {
  const Source sheets = make_sheets();
  ClusterLodMesh with, without;
  build(sheets, true, with);
  build(sheets, false, without);
  report("sheets", with);
  report("sheets with no island rule", without);
  REQUIRE(with.aggregate.by_islands > 0);
  REQUIRE(with.aggregate.islands_grown > 0);
  REQUIRE(with.aggregate.vertices_added > 0);
  check_inside(sheets, with, without);

  const FirstLevel first = first_level(sheets, with);
  MESSAGE("sheets, the first level: " << first.triangles << " triangles, the widest "
                                      << first.widest << " m, " << first.over_error
                                      << " of the error moved");
  REQUIRE(first.triangles > 0);
  CHECK(std::abs(first.widest - 70.0) < 1e-3);
  CHECK(first.skew < 1e-3);
  CHECK(first.over_error > 0.0);
  CHECK(first.over_error <= 1.0 + 1e-9);
}

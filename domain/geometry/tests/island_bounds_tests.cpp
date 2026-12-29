// The loose-island rule's grown parts stay inside the mesh they came from (geometry.md, "A grown
// island stays inside its source"; roadmap G355). The rule removes one of each pair of loose parts
// and scales the other about its own centre to the area of both, so a part beside the mesh's edge
// would be scaled over it, and the mesh's one 16-bit grid is fitted to every vertex of every level.
// Such a part is moved back in; where it would be longer than the box along an axis it is stretched
// instead, each axis as far as fits it and all by one factor up to that, which is never more than
// the ratio of the area asked for to its own; and a pair whose survivor could have under three
// quarters of the area of both is not made. No device.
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
// **One pairing and no more.** The other fixtures are of 24 parts of four vertices: 96 vertices,
// more than one cluster holds and fewer than one group does, so the finest level is one group, and
// the level above it, of 48 to 52 vertices, is one cluster, which ends the build. The build's
// counts are then the counts of twelve pairs, and `one_pairing` holds the premise.
#include <domain/geometry/cluster_lod.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <string>

using namespace engine;
using namespace engine::geometry;

namespace {

struct Source {
  Vector<Vec3> positions;
  Vector<u32> indices;

  // An open sheet: two triangles over four vertices of its own, in order round it.
  void sheet(Vec3 a, Vec3 b, Vec3 c, Vec3 d) {
    const u32 first = positions.size();
    for (const Vec3& p : {a, b, c, d})
      positions.push_back(p);
    for (const u32 v : {0u, 1u, 2u, 0u, 2u, 3u})
      indices.push_back(first + v);
  }
  // A square facing +y.
  void square(f32 x, f32 y, f32 z, f32 side) {
    sheet(Vec3{x, y, z}, Vec3{x, y, z + side}, Vec3{x + side, y, z + side}, Vec3{x + side, y, z});
  }
  // A sheet `length` along x from `x`, leaning from (y0, z0) to (y1, z1).
  void leaning(f32 x, f32 length, f32 y0, f32 z0, f32 y1, f32 z1) {
    sheet(Vec3{x, y0, z0}, Vec3{x + length, y0, z0}, Vec3{x + length, y1, z1}, Vec3{x, y1, z1});
  }
};

// Every coordinate is a whole number of metres or a half of one, so it is the same float on every
// toolchain.
constexpr u32 k_slabs = 16;  // a side
constexpr f32 k_pitch = 64.0f;
constexpr f32 k_side = 60.0f;
constexpr u32 k_parts = 24;  // of a fixture that is paired once

Source make_slabs() {
  Source out;
  for (u32 z = 0; z < k_slabs; ++z) {
    for (u32 x = 0; x < k_slabs; ++x)
      out.square(static_cast<f32>(x) * k_pitch + 2.0f, 0.0f, static_cast<f32>(z) * k_pitch + 2.0f,
                 k_side);
  }
  return out;
}

// Square sheets one over another, 1 m apart, every other one 10 m farther along x and 20 along z.
Source make_sheets(u32 count) {
  Source out;
  for (u32 i = 0; i < count; ++i) {
    const bool shifted = i % 2 != 0;
    out.square(shifted ? 10.0f : 0.0f, static_cast<f32>(i), shifted ? 20.0f : 0.0f, k_side);
  }
  return out;
}

// Upright sheets in a row along x, `gap` apart, all as tall as the row is.
Source make_row(f32 width, f32 height, f32 gap) {
  Source out;
  for (u32 i = 0; i < k_parts; ++i)
    out.leaning(static_cast<f32>(i) * (width + gap), width, 0.0f, 0.0f, height, 0.0f);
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

// The first level above the finest. Each of its triangles is half of a sheet with its diagonal, so
// it is as long as its sheet on every axis.
struct FirstLevel {
  u32 triangles = 0;
  Vector<u32> of_part;      // the triangles drawn of each part of the source
  Vector<f64> height_part;  // and how tall along y, 0 for a part that is not drawn
  f64 area = 0.0;
  f64 shortest[3] = {1e300, 1e300, 1e300};  // the least a triangle is long on each axis
  f64 longest[3] = {0.0, 0.0, 0.0};         // and the most
  f64 error = 0.0;                          // the largest error a cluster of it has
  f64 over_error = 0.0;  // the farthest a vertex is from its source's, over its cluster's error
};

FirstLevel first_level(const Source& source, const ClusterLodMesh& lod) {
  FirstLevel out;
  out.of_part.resize(source.positions.size() / 4, 0u);
  out.height_part.resize(source.positions.size() / 4, 0.0);
  for (u32 c = 0; c < lod.mesh.clusters.size(); ++c) {
    if (lod.lod[c].level != 1) continue;
    const ClusterDesc& desc = lod.mesh.clusters[c];
    const f64 error = static_cast<f64>(lod.lod[c].own_error);
    out.error = std::max(out.error, error);
    for (u32 t = desc.triangle_offset; t < desc.triangle_offset + desc.triangle_count; ++t) {
      f64 p[3][3];
      u32 part = 0;
      for (u32 k = 0; k < 3; ++k) {
        const u32 v = desc.vertex_offset + ClusterMesh::unpack(lod.mesh.triangles[t], k);
        const Vec3 at = lod.mesh.vertices[v];
        p[k][0] = static_cast<f64>(at.x);
        p[k][1] = static_cast<f64>(at.y);
        p[k][2] = static_cast<f64>(at.z);
        part = lod.mesh.vertex_source[v] / 4;
      }
      ++out.triangles;
      ++out.of_part[part];
      f64 e[3], f[3];
      for (u32 axis = 0; axis < 3; ++axis) {
        e[axis] = p[1][axis] - p[0][axis];
        f[axis] = p[2][axis] - p[0][axis];
        const f64 length = std::max(p[0][axis], std::max(p[1][axis], p[2][axis])) -
                           std::min(p[0][axis], std::min(p[1][axis], p[2][axis]));
        out.shortest[axis] = std::min(out.shortest[axis], length);
        out.longest[axis] = std::max(out.longest[axis], length);
        if (axis == 1) out.height_part[part] = std::max(out.height_part[part], length);
      }
      const f64 x = e[1] * f[2] - e[2] * f[1], y = e[2] * f[0] - e[0] * f[2],
                z = e[0] * f[1] - e[1] * f[0];
      out.area += 0.5 * std::sqrt(x * x + y * y + z * z);
    }
    for (u32 v = desc.vertex_offset; v < desc.vertex_offset + desc.vertex_count; ++v) {
      const Vec3 p = lod.mesh.vertices[v];
      const Vec3 q = source.positions[lod.mesh.vertex_source[v]];
      const f64 x = static_cast<f64>(p.x) - static_cast<f64>(q.x);
      const f64 y = static_cast<f64>(p.y) - static_cast<f64>(q.y);
      const f64 z = static_cast<f64>(p.z) - static_cast<f64>(q.z);
      const f64 moved = std::sqrt(x * x + y * y + z * z);
      if (!(moved > 0.0)) continue;
      out.over_error = std::max(out.over_error, error > 0.0 ? moved / error : 1e300);
    }
  }
  return out;
}

// Every part of the level is this long on each axis. The slack is the float's own.
void check_lengths(const FirstLevel& level, f64 x, f64 y, f64 z) {
  const f64 expected[3] = {x, y, z};
  for (u32 axis = 0; axis < 3; ++axis) {
    CAPTURE(axis);
    CHECK(std::abs(level.shortest[axis] - expected[axis]) < 1e-3);
    CHECK(std::abs(level.longest[axis] - expected[axis]) < 1e-3);
  }
}

// What every mesh here is held to: no vertex outside, by the build's count and by this file's, and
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
               << " sloppy; " << a.islands_removed << " parts removed, " << a.islands_grown
               << " grown, " << a.vertices_added << " vertices added; " << a.pairs_left
               << " pairs left, " << a.cut_short << " parts cut short by " << a.area_lost << " m2; "
               << a.vertices_outside << " of " << lod.mesh.vertices.size()
               << " vertices outside the source's box, the farthest " << a.farthest_outside
               << " m; a grid step of " << lod.mesh.quant_scale * 1000.0f << " mm");
}

// A fixture of `k_parts` parts built once with the rule: one group, made by islands, `removed` of
// its parts gone. Returns the level that makes.
FirstLevel one_pairing(const char* name, const Source& source, u32 removed, ClusterLodMesh& with) {
  REQUIRE(source.positions.size() == 4 * k_parts);
  ClusterLodMesh without;
  build(source, true, with);
  build(source, false, without);
  report(name, with);
  REQUIRE(with.aggregate.groups == 1);
  REQUIRE(with.aggregate.by_islands == 1);
  REQUIRE(with.level_cluster_counts.size() == 2);
  CHECK(with.aggregate.islands_removed == removed);
  check_inside(source, with, without);
  const FirstLevel first = first_level(source, with);
  MESSAGE(name << ", the first level: " << first.triangles << " triangles of " << first.area
               << " m2, up to " << first.longest[0] << " by " << first.longest[1] << " by "
               << first.longest[2] << " m; an error of " << first.error << " m, "
               << first.over_error << " of it moved");
  CHECK(first.triangles == 2 * (k_parts - removed));
  CHECK(first.over_error <= 1.0 + 1e-9);
  return first;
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
  // edge was moved in whole. (Its move is no test of the level's error, which is the 60 m a removed
  // slab covered where the farthest corner goes 35: the wide panels below are.)
  const FirstLevel first = first_level(slabs, with);
  REQUIRE(first.triangles > 0);
  check_lengths(first, 60.0 * std::sqrt(2.0), 0.0, 60.0 * std::sqrt(2.0));
}

TEST_CASE("island bounds: a sheet too large for the box is stretched as far as it fits") {
  // The box is 70 m by 80 and a pairing asks for 60 sqrt(2) = 84.85 m each way. No common factor
  // gives a sheet the pair's 7,200 m2: each axis takes what fits it, 7/6 and 4/3, and the sheet is
  // the box, 5,600 m2. That is 0.778 of the pair, over the three quarters under which the pair is
  // not made, and 1,600 m2 short. Along y a sheet is flat, and nothing is grown there.
  ClusterLodMesh once;
  const FirstLevel first = one_pairing("24 sheets", make_sheets(k_parts), 12, once);
  check_lengths(first, 70.0, 0.0, 80.0);
  CHECK(once.aggregate.islands_grown == 12);
  CHECK(once.aggregate.pairs_left == 0);
  CHECK(once.aggregate.cut_short == 12);
  CHECK(std::abs(once.aggregate.area_lost - 12.0 * 1600.0) < 1e-3);

  // Of 64 the levels go on from there: a sheet that is the box can take no other's area, so the
  // next pairs are left as they are, and what the simplifier then makes stays inside too.
  const Source sheets = make_sheets(64);
  ClusterLodMesh with, without;
  build(sheets, true, with);
  build(sheets, false, without);
  report("64 sheets", with);
  REQUIRE(with.aggregate.by_islands > 0);
  check_inside(sheets, with, without);
  check_lengths(first_level(sheets, with), 70.0, 0.0, 80.0);
  CHECK(with.aggregate.pairs_left > 0);
  CHECK(with.aggregate.cut_short >= 32);
}

TEST_CASE("island bounds: a board as thick as its wall is grown along the wall") {
  // Lapped boards 5 m long, each leaning 4 m up through the whole 3 m of the wall's thickness, so
  // 5 by 5 along its own face: 25 m2. Six by four of them, 8 m apart, in a box of 45 by 28 by 3. A
  // pairing asks for every length by sqrt(2), and the thickness has no room. The other two take
  // one factor f, with 5 f sqrt((4 f)^2 + 3^2) = 50: 16 f^4 + 9 f^2 = 100, so
  // f^2 = (sqrt(6481) - 9) / 32 and f = 1.49483. There is room for 9 along x and 7 along y, and
  // the pair's area is 2 of the board's, so it is sought from 1 to 2 and found to 1 / 2^40.
  Source boards;
  for (u32 row = 0; row < 4; ++row) {
    for (u32 column = 0; column < 6; ++column) {
      const f32 y = static_cast<f32>(row) * 8.0f;
      boards.leaning(static_cast<f32>(column) * 8.0f, 5.0f, y, 0.0f, y + 4.0f, 3.0f);
    }
  }
  ClusterLodMesh with;
  const FirstLevel first = one_pairing("boards", boards, 12, with);
  const f64 factor = std::sqrt((std::sqrt(6481.0) - 9.0) / 32.0);
  check_lengths(first, 5.0 * factor, 4.0 * factor, 3.0);
  CHECK(std::abs(first.area - 24.0 * 25.0) < 1e-2);
  CHECK(with.aggregate.islands_grown == 12);
  CHECK(with.aggregate.pairs_left == 0);
  CHECK(with.aggregate.cut_short == 0);
  CHECK(with.aggregate.area_lost == 0.0);
}

TEST_CASE("island bounds: a stretched part's normals turn with it, at every level") {
  // The last case's boards, whose faces rise 3 for every 4: a normal of (0, -0.6, 0.8). Stretched
  // along the wall and not through it, a face rises 3 for 4 f = 5.979 and has turned by 10.2
  // degrees. Every board is flat, and so is all that is made of it, so at any level a corner's
  // normal is its triangle's own.
  const auto boards = [](u32 rows, u32 columns) {
    Source out;
    for (u32 row = 0; row < rows; ++row) {
      for (u32 column = 0; column < columns; ++column) {
        const f32 y = static_cast<f32>(row) * 8.0f;
        out.leaning(static_cast<f32>(column) * 8.0f, 5.0f, y, 0.0f, y + 4.0f, 3.0f);
      }
    }
    return out;
  };
  const auto unit = [](Vec3 v) {
    const f64 x = static_cast<f64>(v.x), y = static_cast<f64>(v.y), z = static_cast<f64>(v.z);
    const f64 l = std::sqrt(x * x + y * y + z * z);
    return std::array<f64, 3>{x / l, y / l, z / l};
  };
  // How far the normals of a level's corners are from their triangles', at most, as the distance
  // between two unit vectors, and the levels that had a triangle.
  const auto worst = [&](const ClusterLodMesh& lod, u32 level) {
    f64 out = -1.0;
    for (u32 c = 0; c < lod.mesh.clusters.size(); ++c) {
      if (lod.lod[c].level != level) continue;
      const ClusterDesc& desc = lod.mesh.clusters[c];
      for (u32 t = desc.triangle_offset; t < desc.triangle_offset + desc.triangle_count; ++t) {
        u32 at[3];
        for (u32 k = 0; k < 3; ++k)
          at[k] = desc.vertex_offset + ClusterMesh::unpack(lod.mesh.triangles[t], k);
        const Vec3 a = lod.mesh.vertices[at[0]];
        const auto face = unit(cross(lod.mesh.vertices[at[1]] - a, lod.mesh.vertices[at[2]] - a));
        for (const u32 v : at) {
          const auto n = unit(decode_normal_oct(lod.mesh.attributes[v].normal_oct));
          const f64 x = n[0] - face[0], y = n[1] - face[1], z = n[2] - face[2];
          out = std::max(out, std::sqrt(x * x + y * y + z * z));
        }
      }
    }
    return out;
  };

  // One pairing: every board drawn is a stretched one. An unturned normal is 2 sin(5.1 degrees) =
  // 0.178 off. The octahedral grid's own step is under 1e-4.
  ClusterLodMesh once;
  build(boards(4, 6), true, once);
  REQUIRE(once.level_cluster_counts.size() == 2);
  REQUIRE(once.aggregate.islands_grown == 12);
  CHECK(worst(once, 0) >= 0.0);
  CHECK(worst(once, 0) < 2e-4);
  CHECK(worst(once, 1) >= 0.0);
  CHECK(worst(once, 1) < 2e-4);

  // And over the levels of a wall of 144, a board stretched more than once carries every turn.
  ClusterLodMesh wall;
  build(boards(12, 12), true, wall);
  report("144 boards", wall);
  REQUIRE(wall.aggregate.by_islands > 1);
  REQUIRE(wall.level_cluster_counts.size() > 3);
  for (u32 level = 0; level < wall.level_cluster_counts.size(); ++level) {
    CAPTURE(level);
    const f64 off = worst(wall, level);
    MESSAGE("144 boards, level " << level << ": a normal is at most " << off
                                 << " from its triangle's");
    CHECK(off >= 0.0);
    CHECK(off < 2e-4);
  }
}

TEST_CASE("island bounds: a picket as tall as its fence is widened along it") {
  // Pickets 1 m wide and 8 tall, 1 m apart, in a box of 47 by 8. A pairing thickens one across its
  // own diagonal, which would lift two of its corners 0.12 m over the fence; so its height stays
  // and its width takes the factor. Its area is in proportion to that, so the factor is 2, far
  // under the 47 the row has room for: the pair's area is reached before the box ends. It is all
  // the ratio of the areas allows, so a bound without its slack could read `cut_short` here.
  ClusterLodMesh fence;
  const FirstLevel pickets = one_pairing("pickets", make_row(1.0f, 8.0f, 1.0f), 12, fence);
  check_lengths(pickets, 2.0, 8.0, 0.0);
  CHECK(std::abs(pickets.area - 24.0 * 8.0) < 1e-2);
  CHECK(fence.aggregate.islands_grown == 12);
  CHECK(fence.aggregate.pairs_left == 0);
  CHECK(fence.aggregate.cut_short == 0);
  CHECK(fence.aggregate.area_lost == 0.0);

  // Panels 40 m wide and 4 tall, 4 m apart, widen the same way, to 80. The first one of the row is
  // the survivor of its pair, spans 0 to 40 and would span -20 to 60; moved in it spans 0 to 80, so
  // two of its corners have gone 40 m. A removed panel covered sqrt(160) = 12.6 m: the level's
  // error is the move, and an error that forgot it would be under a third of it.
  ClusterLodMesh hoarding;
  const FirstLevel panels = one_pairing("panels", make_row(40.0f, 4.0f, 4.0f), 12, hoarding);
  check_lengths(panels, 80.0, 4.0, 0.0);
  CHECK(std::abs(panels.error - 40.0) < 1e-3);
  CHECK(panels.over_error > 0.999);
  CHECK(hoarding.aggregate.cut_short == 0);
}

TEST_CASE("island bounds: a pair whose survivor has no room for three quarters is not made") {
  // One sheet leans through the whole of a box of 128 by 32 by 24 m, 128 by 40 along its face:
  // 5,120 m2, and as long as the box on every axis, so it can grow on none. A second leans the
  // other way at the same centre and is `length` long. The other 22 are cards 40 by 16 m lying
  // level at the middle of the box, ten with their centres to the left of that point and twelve to
  // its right, each pair of which has room for its own area.
  //
  // Every centre is on one line along x, so the order is the order of x, and of the two at one
  // point the first in the mesh: ten cards, the two, twelve cards. Pairs are taken two by two, so
  // the two are one. A card's corners stand on whole metres to the left and on halves to the right,
  // so no two parts share one. The cards are 14,080 of the mesh's m2, over half of it, and have the
  // shortest sides, so the regular simplifier takes its half of the triangles from them and more
  // than a quarter of the area with it: the group is made by islands.
  const auto make = [](f32 length) {
    Source out;
    const auto card = [&](f32 centre) {
      out.sheet(Vec3{centre - 20.0f, 8.0f, 12.0f}, Vec3{centre + 20.0f, 8.0f, 12.0f},
                Vec3{centre + 20.0f, 24.0f, 12.0f}, Vec3{centre - 20.0f, 24.0f, 12.0f});
    };
    for (u32 i = 0; i < 10; ++i)
      card(24.0f + 4.0f * static_cast<f32>(i));
    out.leaning(0.0f, 128.0f, 0.0f, 0.0f, 32.0f, 24.0f);
    out.leaning(64.0f - 0.5f * length, length, 32.0f, 0.0f, 0.0f, 24.0f);
    for (u32 i = 0; i < 12; ++i)
      card(68.5f + 3.0f * static_cast<f32>(i));
    return out;
  };
  constexpr u32 k_whole = 10, k_other = 11;  // the two, by their place in the mesh
  constexpr f64 k_cards = 22.0 * 640.0;

  // 64 m long the second is 2,560 m2: the first is two thirds of the pair, so both stay, and the
  // level has the area the source had.
  ClusterLodMesh refused;
  const FirstLevel both = one_pairing("a pair refused", make(64.0f), 11, refused);
  CHECK(both.of_part[k_whole] == 2);
  CHECK(both.of_part[k_other] == 2);
  CHECK(std::abs(both.area - (k_cards + 5120.0 + 2560.0)) < 0.1);
  CHECK(refused.aggregate.islands_grown == 11);
  CHECK(refused.aggregate.pairs_left == 1);
  CHECK(refused.aggregate.cut_short == 0);
  CHECK(refused.aggregate.area_lost == 0.0);

  // 32 m long it is 1,280 m2: the first is four fifths of the pair, so the second goes, the first
  // is drawn as it was, and what went is counted.
  ClusterLodMesh made;
  const FirstLevel one = one_pairing("a pair cut short", make(32.0f), 12, made);
  CHECK(one.of_part[k_whole] == 2);
  CHECK(one.of_part[k_other] == 0);
  CHECK(std::abs(one.area - (k_cards + 5120.0)) < 0.1);
  CHECK(made.aggregate.islands_grown == 11);
  CHECK(made.aggregate.pairs_left == 0);
  CHECK(made.aggregate.cut_short == 1);
  CHECK(std::abs(made.aggregate.area_lost - 1280.0) < 1e-6);
}

TEST_CASE("island bounds: a sheet's slight relief is raised by no more than the area asked for") {
  // A sheet as long as the box on x and on z, 128 by 60 m, that rises 11 m along z: 61 m along its
  // slope (60, 11, 61), so 7,808 m2. The box is 40 m tall, so only the relief has room to grow, and
  // the sheet's area at a relief of h is 128 sqrt(60^2 + h^2): it hardly answers. A second sheet
  // slopes the other way at the same centre and is `length` long, 61 `length` m2. The other 22 are
  // upright cards 22 by 40 m, as tall as the box, at its middle on z.
  //
  // The order and the one group are the last case's: every centre is on one line along x, ten
  // cards, the two, twelve cards. A card's corners stand on odd whole metres to the left, 1 more
  // than a multiple of four at one end and 3 at the other, and on halves to the right, 22 m apart
  // where the cards step by 3, so no two parts share one. A card can only be widened, to 44 m, and
  // has its pair's area. The cards are 19,360 m2, over half of the mesh, and have the shortest
  // sides.
  const auto make = [](f32 length) {
    Source out;
    const auto card = [&](f32 centre) {
      out.leaning(centre - 11.0f, 22.0f, 0.0f, 30.0f, 40.0f, 30.0f);
    };
    for (u32 i = 0; i < 10; ++i)
      card(24.0f + 4.0f * static_cast<f32>(i));
    out.leaning(0.0f, 128.0f, 14.5f, 0.0f, 25.5f, 60.0f);
    out.leaning(64.0f - 0.5f * length, length, 25.5f, 0.0f, 14.5f, 60.0f);
    for (u32 i = 0; i < 12; ++i)
      card(68.5f + 3.0f * static_cast<f32>(i));
    return out;
  };
  constexpr u32 k_sheet = 10, k_other = 11;  // the two, by their place in the mesh
  constexpr f64 k_cards = 22.0 * 880.0, k_own = 128.0 * 61.0;

  // 64 m long the second is half of the first, so the ratio is 1.5 and the relief may reach 16.5 m:
  // 7,965 m2, 0.680 of the pair's 11,712. The pair is not made, and both keep their 11 m. With no
  // such bound the relief would have gone to the box's 40 m, for 9,230 m2, 0.788 of the pair, and
  // the pair would have been made.
  ClusterLodMesh refused;
  const FirstLevel both = one_pairing("a relief refused", make(64.0f), 11, refused);
  CHECK(both.of_part[k_sheet] == 2);
  CHECK(both.of_part[k_other] == 2);
  CHECK(std::abs(both.height_part[k_sheet] - 11.0) < 1e-3);
  CHECK(std::abs(both.height_part[k_other] - 11.0) < 1e-3);
  CHECK(std::abs(both.area - (k_cards + 1.5 * k_own)) < 0.1);
  CHECK(refused.aggregate.islands_grown == 11);
  CHECK(refused.aggregate.pairs_left == 1);
  CHECK(refused.aggregate.cut_short == 0);
  CHECK(refused.aggregate.area_lost == 0.0);

  // 32 m long it is a quarter, the ratio is 1.25 and the relief 13.75 m: 7,879 m2, 0.807 of the
  // pair's 9,760. The pair is made and 1,881 m2 short. With no such bound the sheet would stand
  // 40 m tall here too, and be 530 short.
  ClusterLodMesh made;
  const FirstLevel one = one_pairing("a relief cut short", make(32.0f), 12, made);
  const f64 raised = 128.0 * std::sqrt(60.0 * 60.0 + 13.75 * 13.75);
  CHECK(one.of_part[k_sheet] == 2);
  CHECK(one.of_part[k_other] == 0);
  CHECK(one.height_part[k_sheet] < 14.0);
  CHECK(std::abs(one.height_part[k_sheet] - 13.75) < 1e-3);
  CHECK(std::abs(one.area - (k_cards + raised)) < 0.1);
  CHECK(made.aggregate.islands_grown == 12);
  CHECK(made.aggregate.pairs_left == 0);
  CHECK(made.aggregate.cut_short == 1);
  CHECK(std::abs(made.aggregate.area_lost - (1.25 * k_own - raised)) < 1e-3);
}

TEST_CASE("island bounds: the reach of a mesh made by hand is counted against its finest level") {
  // No build leaves a vertex outside now, so the statistic is shown one here. Two finest sheets
  // make the box, 0 to 10 m on x and on z at y = 0; neither of them alone is that long. A coarse
  // sheet has a corner on the box's own corner, two inside, and one 3 m past it on x and 4 m past
  // on z: one vertex outside, 5 m from the box. The coarse cluster comes first, since nothing
  // promises an order; and a caster rung, which says level 0 and is not the source, lies 100 m out
  // and is in neither the box nor the count.
  ClusterLodMesh lod;
  const auto cluster = [&](Vec3 a, Vec3 b, Vec3 c, Vec3 d, u32 level, f32 parent_error) {
    ClusterDesc desc;
    desc.vertex_offset = lod.mesh.vertices.size();
    desc.triangle_offset = lod.mesh.triangles.size();
    desc.vertex_count = 4;
    desc.triangle_count = 2;
    for (const Vec3& p : {a, b, c, d})
      lod.mesh.vertices.push_back(p);
    lod.mesh.triangles.push_back(ClusterMesh::pack(0, 1, 2));
    lod.mesh.triangles.push_back(ClusterMesh::pack(0, 2, 3));
    lod.mesh.clusters.push_back(desc);
    ClusterLodDesc level_of{};
    level_of.parent_error = parent_error;
    level_of.level = level;
    lod.lod.push_back(level_of);
  };
  const auto finest = [&](f32 x, f32 z) {
    cluster(Vec3{x, 0.0f, z}, Vec3{x, 0.0f, z + 5.0f}, Vec3{x + 5.0f, 0.0f, z + 5.0f},
            Vec3{x + 5.0f, 0.0f, z}, 0, k_lod_terminal_error);
  };
  cluster(Vec3{1.0f, 0.0f, 1.0f}, Vec3{0.0f, 0.0f, 10.0f}, Vec3{13.0f, 0.0f, 14.0f},
          Vec3{9.0f, 0.0f, 1.0f}, 1, k_lod_terminal_error);
  finest(0.0f, 0.0f);
  finest(5.0f, 5.0f);
  REQUIRE(measure_lod_reach(lod).vertices == 1);
  CHECK(measure_lod_reach(lod).farthest == 5.0);

  cluster(Vec3{100.0f, 0.0f, 0.0f}, Vec3{100.0f, 0.0f, 5.0f}, Vec3{105.0f, 0.0f, 5.0f},
          Vec3{105.0f, 0.0f, 0.0f}, 0, -8.0f);
  REQUIRE(lod_caster_only(lod.lod[3]));
  CHECK(measure_lod_reach(lod).vertices == 1);
  CHECK(measure_lod_reach(lod).farthest == 5.0);
}

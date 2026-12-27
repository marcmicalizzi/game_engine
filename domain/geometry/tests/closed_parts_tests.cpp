// A building of closed parts at its coarser levels (geometry.md, "A closed part stays inside its
// group's box"; roadmap G351). The loose-island rule removes one of each pair of loose parts and
// grows the other; a part that is closed grows only inside its group's box, so a mesh of closed
// parts never leaves its own, and a level's error is at least the sum of the moves its corners
// have made. CPU only.
#include <domain/geometry/cluster_lod.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

using namespace engine;
using namespace engine::geometry;

namespace {

// Loose parts whose every coordinate is a whole number of 64ths of a metre, so the same float on
// every toolchain. No two parts of a fixture share a position: the counts below would say so.
struct LooseParts {
  Vector<Vec3> positions;
  Vector<u32> indices;
  Vector<u8> closed;  // one a vertex: it is a closed part's
  u32 closed_count = 0;
  u32 open_count = 0;

  void vertex(i32 x, i32 y, i32 z, bool is_closed) {
    positions.push_back(Vec3{static_cast<f32>(x) / 64.0f, static_cast<f32>(y) / 64.0f,
                             static_cast<f32>(z) / 64.0f});
    closed.push_back(is_closed ? u8{1} : u8{0});
  }
  void triangle(u32 a, u32 b, u32 c) {
    for (const u32 v : {a, b, c})
      indices.push_back(v);
  }
  // Twelve triangles over eight vertices, counter-clockwise from outside.
  void box(i32 x0, i32 y0, i32 z0, i32 x1, i32 y1, i32 z1) {
    const u32 first = positions.size();
    for (u32 corner = 0; corner < 8; ++corner)
      vertex((corner & 1u) != 0 ? x1 : x0, (corner & 2u) != 0 ? y1 : y0,
             (corner & 4u) != 0 ? z1 : z0, true);
    const u32 faces[12][3] = {{0, 4, 6}, {0, 6, 2}, {1, 3, 7}, {1, 7, 5}, {0, 1, 5}, {0, 5, 4},
                              {2, 6, 7}, {2, 7, 3}, {0, 2, 3}, {0, 3, 1}, {4, 5, 7}, {4, 7, 6}};
    for (const auto& f : faces)
      triangle(first + f[0], first + f[1], first + f[2]);
    ++closed_count;
  }
  // Four triangles over four vertices: the alternate corners of a cube of side 2 `h`.
  void tetrahedron(i32 x, i32 y, i32 z, i32 h) {
    const u32 first = positions.size();
    vertex(x + h, y + h, z + h, true);
    vertex(x + h, y - h, z - h, true);
    vertex(x - h, y + h, z - h, true);
    vertex(x - h, y - h, z + h, true);
    triangle(first + 1, first + 3, first + 2);
    triangle(first, first + 2, first + 3);
    triangle(first, first + 3, first + 1);
    triangle(first, first + 1, first + 2);
    ++closed_count;
  }
  // Two triangles over four vertices, flat in z.
  void card(i32 x, i32 y, i32 z, i32 half) {
    const u32 first = positions.size();
    vertex(x - half, y - half, z, false);
    vertex(x + half, y - half, z, false);
    vertex(x + half, y + half, z, false);
    vertex(x - half, y + half, z, false);
    triangle(first, first + 1, first + 2);
    triangle(first, first + 2, first + 3);
    ++open_count;
  }
};

bool build_loose(const LooseParts& parts, ClusterLodMesh& lod, bool loose_islands = true) {
  ClusterLodOptions options = imported_lod_options(ClusterLodOptions{});
  options.loose_islands = loose_islands;
  std::string error;
  const bool ok = build_cluster_lod(parts.positions, parts.indices, options, lod, &error);
  if (!ok) MESSAGE(error);
  return ok;
}

// Where the vertices of the levels above the finest stand, against the source.
struct Reach {
  f64 outside = 0.0;   // the farthest one lies past a side of the source's box
  f64 farthest = 0.0;  // the farthest one lies from the corner of the source it stands for
  // The largest of those distances over the error its own cluster is drawn at. The corner is on
  // the source's surface, so a level whose error holds this at 1 or under has moved no vertex
  // farther from that surface than the error says.
  f64 over_error = 0.0;
  u32 vertices = 0;
  u32 moved = 0;  // of them, not where their corner is
};

// Over the vertices of closed parts or of open ones, at `level` or, with 0, at every level above
// the finest.
Reach reach_of(const LooseParts& parts, const ClusterLodMesh& lod, bool closed, u32 level = 0) {
  f64 lo[3] = {1e300, 1e300, 1e300}, hi[3] = {-1e300, -1e300, -1e300};
  const auto coordinates = [](Vec3 p, f64 q[3]) {
    q[0] = static_cast<f64>(p.x);
    q[1] = static_cast<f64>(p.y);
    q[2] = static_cast<f64>(p.z);
  };
  for (const Vec3& p : parts.positions) {
    f64 q[3];
    coordinates(p, q);
    for (u32 axis = 0; axis < 3; ++axis) {
      lo[axis] = std::min(lo[axis], q[axis]);
      hi[axis] = std::max(hi[axis], q[axis]);
    }
  }
  Reach out;
  for (u32 c = 0; c < lod.mesh.clusters.size(); ++c) {
    const u32 at = lod.lod[c].level;
    if (at == 0 || (level != 0 && at != level)) continue;
    const ClusterDesc& desc = lod.mesh.clusters[c];
    for (u32 v = desc.vertex_offset; v < desc.vertex_offset + desc.vertex_count; ++v) {
      const u32 source = lod.mesh.vertex_source[v];
      if ((parts.closed[source] != 0) != closed) continue;
      f64 p[3], q[3];
      coordinates(lod.mesh.vertices[v], p);
      coordinates(parts.positions[source], q);
      f64 squared = 0.0;
      for (u32 axis = 0; axis < 3; ++axis) {
        out.outside = std::max(out.outside, std::max(lo[axis] - p[axis], p[axis] - hi[axis]));
        squared += (p[axis] - q[axis]) * (p[axis] - q[axis]);
      }
      const f64 distance = std::sqrt(squared);
      ++out.vertices;
      if (!(distance > 0.0)) continue;
      ++out.moved;
      out.farthest = std::max(out.farthest, distance);
      const f64 error = static_cast<f64>(lod.lod[c].own_error);
      out.over_error = std::max(out.over_error, error > 0.0 ? distance / error : 1e300);
    }
  }
  return out;
}

void report(const char* name, const LooseParts& parts, const ClusterLodMesh& lod) {
  char line[320];
  const AggregateStats& a = lod.aggregate;
  std::snprintf(line, sizeof line,
                "%s: %u closed and %u open parts, %u triangles; %u groups, %u by islands, %u "
                "regular, %u sloppy; %u grown, of them %u closed, %u pairs left; %u groups whose "
                "open parts' sum is over the error",
                name, a.closed_parts, a.open_parts, parts.indices.size() / 3, a.groups,
                a.by_islands, a.regular, a.sloppy, a.islands_grown, a.closed_grown, a.closed_left,
                a.open_short);
  MESSAGE(line);
  for (u32 level = 0; level < lod.level_cluster_counts.size(); ++level) {
    u32 clusters = 0, triangles = 0;
    f64 error = 0.0;
    for (u32 c = 0; c < lod.mesh.clusters.size(); ++c) {
      if (lod.lod[c].level != level) continue;
      ++clusters;
      triangles += lod.mesh.clusters[c].triangle_count;
      error = std::max(error, static_cast<f64>(lod.lod[c].own_error));
    }
    std::snprintf(line, sizeof line, "  level %u: %u clusters, %u triangles, errors up to %.3f m",
                  level, clusters, triangles, error);
    MESSAGE(line);
  }
}

// The area drawn at the threshold where the least of it is, over the source's: what the squeeze
// and the simplifier have lost between them at the worst cut there is.
f64 least_area_kept(const ClusterLodMesh& lod) {
  Vector<f64> area;
  f64 source = 0.0;
  for (u32 c = 0; c < lod.mesh.clusters.size(); ++c) {
    const ClusterDesc& desc = lod.mesh.clusters[c];
    f64 sum = 0.0;
    for (u32 t = desc.triangle_offset; t < desc.triangle_offset + desc.triangle_count; ++t) {
      f64 p[3][3];
      for (u32 k = 0; k < 3; ++k) {
        const u32 corner = ClusterMesh::unpack(lod.mesh.triangles[t], k);
        const Vec3 v = lod.mesh.vertices[desc.vertex_offset + corner];
        p[k][0] = static_cast<f64>(v.x);
        p[k][1] = static_cast<f64>(v.y);
        p[k][2] = static_cast<f64>(v.z);
      }
      f64 e[3], f[3];
      for (u32 axis = 0; axis < 3; ++axis) {
        e[axis] = p[1][axis] - p[0][axis];
        f[axis] = p[2][axis] - p[0][axis];
      }
      const f64 x = e[1] * f[2] - e[2] * f[1], y = e[2] * f[0] - e[0] * f[2],
                z = e[0] * f[1] - e[1] * f[0];
      sum += 0.5 * std::sqrt(x * x + y * y + z * z);
    }
    area.push_back(sum);
    if (lod.lod[c].level == 0) source += sum;
  }
  f64 least = source;
  for (u32 at = 0; at < lod.lod.size(); ++at) {
    const f32 threshold = lod.lod[at].own_error;
    f64 drawn = 0.0;
    for (u32 c = 0; c < lod.lod.size(); ++c) {
      if (lod.lod[c].own_error <= threshold && threshold < lod.lod[c].parent_error)
        drawn += area[c];
    }
    least = std::min(least, drawn);
  }
  return source > 0.0 ? least / source : 0.0;
}

void report(const char* name, const Reach& reach) {
  char line[256];
  std::snprintf(line, sizeof line,
                "%s, above the finest level: %u of %u vertices moved, the farthest %.3f m; %.3f m "
                "outside the source's box; at most %.3f times the error",
                name, reach.moved, reach.vertices, reach.farthest, reach.outside,
                reach.over_error);
  MESSAGE(line);
}

// A house 12 m long, 8 m deep and 6 m high of 402 separate boxes, 0.3 to 12 m long: a slab, four
// posts, boarded walls, floor beams, pegs along the walls, a stepped roof of boards and a ridge.
void make_house(LooseParts& out) {
  out = LooseParts{};
  out.box(0, 0, 0, 768, 16, 512);
  for (const i32 x : {0, 752})
    for (const i32 z : {0, 496})
      out.box(x, 17, z, x + 16, 256, z + 16);
  for (i32 row = 0; row < 16; ++row) {
    const i32 y = 17 + row * 15;
    for (const i32 z : {6, 502})
      for (i32 piece = 0; piece < 4; ++piece)
        out.box(17 + piece * 184, y, z, 17 + piece * 184 + 182, y + 14, z + 4);
    for (const i32 x : {6, 758})
      for (i32 piece = 0; piece < 3; ++piece)
        out.box(x, y, 17 + piece * 160, x + 4, y + 14, 17 + piece * 160 + 158);
  }
  for (i32 beam = 0; beam < 12; ++beam)
    out.box(8 + beam * 64, 257, 17, 8 + beam * 64 + 12, 272, 495);
  for (i32 peg = 0; peg < 24; ++peg)
    for (const i32 y : {40, 150})
      for (const i32 z : {12, 496})
        out.box(24 + peg * 30, y, z, 24 + peg * 30 + 19, y + 4, z + 4);
  for (i32 step = 0; step < 8; ++step) {
    const i32 y = 273 + step * 14;
    for (i32 piece = 0; piece < 4; ++piece) {
      const i32 x = 1 + piece * 192;
      out.box(x, y, step * 32, x + 190, y + 10, step * 32 + 30);
      out.box(x, y, 482 - step * 32, x + 190, y + 10, 512 - step * 32);
    }
  }
  out.box(0, 382, 250, 768, 384, 262);
}

// A flat clad wall, 33 m by 13.5 m: 1,536 equal boards 1 m by 25 cm by 3 cm, 3 cm apart.
void make_clad_wall(LooseParts& out) {
  out = LooseParts{};
  for (i32 row = 0; row < 48; ++row)
    for (i32 column = 0; column < 32; ++column)
      out.box(column * 66, row * 18, 0, column * 66 + 64, row * 18 + 16, 2);
}

void check_closed_mesh(const char* name, const LooseParts& parts, f64 least_move,
                       ClusterLodMesh& lod) {
  REQUIRE(build_loose(parts, lod));
  std::string error;
  CHECK_MESSAGE(validate_cluster_lod(lod, parts.indices, &error), error);
  report(name, parts, lod);
  // The premise: every part was read as closed, the island rule made levels of this mesh and
  // grew closed parts for them, and what it grew has moved at least this far.
  REQUIRE(parts.open_count == 0);
  REQUIRE(lod.aggregate.closed_parts == parts.closed_count);
  REQUIRE(lod.aggregate.open_parts == 0);
  REQUIRE(lod.aggregate.by_islands > 0);
  REQUIRE(lod.aggregate.closed_grown > 0);
  const Reach reach = reach_of(parts, lod, true);
  report(name, reach);
  REQUIRE(reach.moved > 0);
  REQUIRE(reach.farthest > least_move);
  char line[160];
  std::snprintf(line, sizeof line, "%s: the cut that draws least keeps %.3f of the source's area",
                name, least_area_kept(lod));
  MESSAGE(line);

  // No vertex of any level is outside the box of the source, exactly: the box's sides are floats
  // and a grown corner is held to them.
  CHECK(reach.outside == 0.0);
  // And none is farther from the corner it stands for than its level's error, which is rounded up
  // from the sum of its moves: the slack is the double's own.
  CHECK(reach.over_error <= 1.0 + 1e-9);
}

}  // namespace

TEST_CASE("closed parts: a part is closed when every edge of it joins two different triangles") {
  const auto count = [](const LooseParts& parts, u32 closed, u32 open) {
    ClusterLodMesh lod;
    REQUIRE(build_loose(parts, lod));
    CHECK(lod.aggregate.closed_parts == closed);
    CHECK(lod.aggregate.open_parts == open);
  };
  LooseParts welded;
  welded.box(0, 0, 0, 64, 32, 16);
  count(welded, 1, 0);

  // The same box with three vertices of its own for every triangle, as hard edges split one: it
  // is read by position.
  LooseParts split;
  for (const u32 v : welded.indices) {
    split.indices.push_back(split.positions.size());
    split.positions.push_back(welded.positions[v]);
  }
  count(split, 1, 0);

  // One triangle short: open, the whole of it.
  LooseParts holed = welded;
  holed.indices.resize(holed.indices.size() - 3);
  count(holed, 0, 1);

  LooseParts card;
  card.card(0, 0, 0, 32);
  count(card, 0, 1);

  // A sheet with both its faces modelled: every edge is in more than one triangle, and each border
  // edge joins a triangle to the same one turned over.
  LooseParts sheet = card;
  sheet.triangle(0, 2, 1);
  sheet.triangle(0, 3, 2);
  count(sheet, 0, 1);

  // Two boxes that meet at a corner are one part, and two that do not are two.
  LooseParts touching;
  touching.box(0, 0, 0, 64, 64, 64);
  touching.box(64, 64, 64, 128, 128, 128);
  count(touching, 1, 0);
  LooseParts apart;
  apart.box(0, 0, 0, 64, 64, 64);
  apart.box(65, 0, 0, 128, 64, 64);
  apart.card(32, 32, 96, 32);
  count(apart, 2, 1);

  // A build without the rule asks nothing.
  ClusterLodMesh without;
  REQUIRE(build_loose(apart, without, false));
  CHECK(without.aggregate.closed_parts == 0);
  CHECK(without.aggregate.open_parts == 0);
}

TEST_CASE("closed parts: a house of boxes never leaves its own box at any level") {
  LooseParts house;
  make_house(house);
  REQUIRE(house.closed_count == 402);
  ClusterLodMesh lod;
  check_closed_mesh("house", house, 0.1, lod);
}

TEST_CASE("closed parts: a clad wall's error holds the sum of its boards' moves") {
  // Equal boards four times as long as they are wide are the shape whose moves pass the largest
  // step first: doubled k times about its centre a corner has gone d (sqrt(2)^k - 1), d its
  // distance from the centre (0.516 m), and the largest board removed on the way covered 0.538 m
  // times sqrt(2)^(k - 1), so the sum passes the step from the fourth doubling on, by 2 per cent
  // there, where a corner is 1.5 m from its place, and by 12 at the fifth, where it is 2.4 m. More
  // than two metres of travel is the premise that the wall gets to the fifth (9.4 on MSVC).
  LooseParts wall;
  make_clad_wall(wall);
  REQUIRE(wall.closed_count == 1536);
  ClusterLodMesh lod;
  check_closed_mesh("clad wall", wall, 2.0, lod);
}

TEST_CASE("closed parts: a pair whose survivor would keep under three quarters is left alone") {
  // Sixty-four equal slabs 10 m square and a 64th of a metre thick, stacked, every other one moved
  // over by `shift` along both sides, so a group's box is `side + shift` square. A survivor that
  // takes its pair's area outgrows that box and is squeezed onto it, so what it keeps of the
  // pair's area is a matter of the shift alone.
  constexpr i32 side = 640;
  const auto stack = [](i32 shift) {
    LooseParts slabs;
    for (i32 i = 0; i < 64; ++i) {
      const i32 at = (i % 2) * shift;
      slabs.box(at, at, i * 3, at + side, at + side, i * 3 + 1);
    }
    return slabs;
  };
  // That share: of two slabs, by the squeezed one with its edges as the growth leaves them, and of
  // two sheets, which is what a level makes of a slab before it is out of edges to collapse.
  const auto kept_of = [](i32 shift, f64 thick) {
    const f64 a = side, b = side + shift;
    const f64 pair = 2.0 * (2.0 * a * a + 4.0 * a * thick);
    return (2.0 * b * b + 4.0 * b * std::sqrt(2.0) * thick) / pair;
  };
  for (const i32 shift : {143, 144}) {
    CAPTURE(shift);
    const bool room = shift == 144;
    for (const f64 thick : {0.0, 1.0}) {
      const f64 kept = kept_of(shift, thick);
      REQUIRE((kept > 0.75) == room);
      REQUIRE(std::abs(kept - 0.75) < 0.002);
    }
    const LooseParts slabs = stack(shift);
    ClusterLodMesh lod;
    REQUIRE(build_loose(slabs, lod));
    std::string error;
    CHECK_MESSAGE(validate_cluster_lod(lod, slabs.indices, &error), error);
    report(room ? "slabs with just the room" : "slabs just short of it", slabs, lod);
    REQUIRE(lod.aggregate.closed_parts == 64);
    // Short of it every pair of every group is left, so no level is made by islands; and they are
    // counted all the same.
    CHECK((lod.aggregate.closed_grown > 0) == room);
    CHECK((lod.aggregate.by_islands > 0) == room);
    CHECK(lod.aggregate.closed_left > 0);
    CHECK(reach_of(slabs, lod, true).outside == 0.0);
  }
}

TEST_CASE("closed parts: a closed and an open part of one group each keep their own rule") {
  // Ten by ten cells 1.5 m apart: a card in each of the 36 at the edge, so the source's box is the
  // cards' in x and y, and a tetrahedron in each of the 64 inside, smaller in area than a card.
  // Of the 50 pairs a level makes of 100 parts at most 36 hold a card, so closed parts are grown;
  // where a card meets a tetrahedron the card is kept; and of two cards one is. So both kinds grow.
  LooseParts mixed;
  for (i32 row = 0; row < 10; ++row) {
    for (i32 column = 0; column < 10; ++column) {
      if (row == 0 || row == 9 || column == 0 || column == 9)
        mixed.card(column * 96, row * 96, 0, 29);
      else
        mixed.tetrahedron(column * 96, row * 96, 16 * ((row + column) % 4), 13);
    }
  }
  ClusterLodMesh lod;
  REQUIRE(build_loose(mixed, lod));
  std::string error;
  CHECK_MESSAGE(validate_cluster_lod(lod, mixed.indices, &error), error);
  report("mixed", mixed, lod);
  REQUIRE(lod.aggregate.closed_parts == 64);
  REQUIRE(lod.aggregate.open_parts == 36);
  // One group holds the whole of the finest level, so both kinds are in it.
  u32 finest = 0;
  for (u32 c = 0; c < lod.mesh.clusters.size(); ++c) {
    if (lod.lod[c].level != 0) continue;
    REQUIRE(lod.lod[c].group == lod.lod[0].group);
    REQUIRE(lod.lod[c].parent_error < k_lod_terminal_error);
    ++finest;
  }
  REQUIRE(finest > 1);
  REQUIRE(lod.aggregate.closed_grown > 0);
  REQUIRE(lod.aggregate.islands_grown > lod.aggregate.closed_grown);

  // The first level above it, whose group's box is the source's own.
  const Reach closed = reach_of(mixed, lod, true, 1);
  const Reach open = reach_of(mixed, lod, false, 1);
  report("mixed, the closed parts", closed);
  report("mixed, the open parts", open);
  REQUIRE(closed.moved > 0);
  REQUIRE(open.moved > 0);
  CHECK(closed.outside == 0.0);
  CHECK(closed.over_error <= 1.0 + 1e-9);
  // A card at the edge grows about its centre and past the box, as every card has: the least such
  // growth is a tetrahedron's area more, 0.45 m times (sqrt(1 + 0.57 / 0.82) - 1).
  CHECK(open.outside > 0.1);
}

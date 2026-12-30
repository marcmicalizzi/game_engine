// A building of closed parts at its coarser levels (geometry.md, "A closed part stays inside its
// group's box"; roadmap G351). The loose-island rule removes one of each pair of loose parts and
// grows the other; a part that is closed grows only inside its group's box, so a mesh of closed
// parts never leaves its own, and a level's error is at least the sum of the moves its corners
// have made. The build has to be asked for it (`ClusterLodOptions::bound_closed_parts`), and every
// case here asks but the ones that say what a build that is not asked makes. CPU only.
#include <core/hash/hash.h>
#include <domain/geometry/cluster_lod.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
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
  Vector<Vec2> uvs;  // one a vertex or none at all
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
  // A closed plate with eight corners, five metres in radius and a 64th thick, **whose lower face
  // is wound as its upper one is**, as a mesh put together from pieces can be: `k_plate_vertices`
  // vertices and 28 triangles. Its two faces and its rim are three charts of the atlas, so each
  // corner is vertices of two charts whose UVs disagree.
  static constexpr u32 k_plate_vertices = 32;
  void plate(i32 z) {
    constexpr i32 outline[8][2] = {{320, 0},  {226, 226},   {0, 320},  {-226, 226},
                                   {-320, 0}, {-226, -226}, {0, -320}, {226, -226}};
    plate_of(outline, z);
  }
  // The same with four corners, a metre and a half from its centre: 16 vertices and 12 triangles,
  // and two triangles once a level has opened it.
  void narrow_plate(i32 z) {
    constexpr i32 outline[4][2] = {{96, 0}, {0, 96}, {-96, 0}, {0, -96}};
    plate_of(outline, z);
  }
  template <u32 k_corners>
  void plate_of(const i32 (&outline)[k_corners][2], i32 z) {
    const u32 first = positions.size();
    for (u32 ring = 0; ring < 4; ++ring) {  // the lower face, the upper, the rim's two edges
      for (u32 k = 0; k < k_corners; ++k) {
        const i32 x = outline[k][0], y = outline[k][1];
        vertex(x, y, ring % 2 == 0 ? z : z + 1, true);
        uvs.push_back(
            ring < 2 ? Vec2{static_cast<f32>(x + 320 + static_cast<i32>(ring) * 704) / 2048.0f,
                            static_cast<f32>(y + 320) / 2048.0f}
                     : Vec2{static_cast<f32>(k) / 32.0f, 0.5f + static_cast<f32>(ring) / 16.0f});
      }
    }
    const u32 upper = first + k_corners, low = upper + k_corners, high = low + k_corners;
    for (u32 k = 1; k + 1 < k_corners; ++k) {
      triangle(first, first + k, first + k + 1);
      triangle(upper, upper + k, upper + k + 1);
    }
    for (u32 k = 0; k < k_corners; ++k) {
      const u32 next = (k + 1) % k_corners;
      triangle(low + k, low + next, high + next);
      triangle(low + k, high + next, high + k);
    }
    ++closed_count;
  }
  // The upper face of a full-sized plate and nothing else: an open part of eight vertices and six
  // triangles, which is what a level leaves of a plate it has opened.
  void sheet(i32 z) {
    constexpr i32 outline[8][2] = {{320, 0},  {226, 226},   {0, 320},  {-226, 226},
                                   {-320, 0}, {-226, -226}, {0, -320}, {226, -226}};
    const u32 first = positions.size();
    for (const auto& at : outline) {
      vertex(at[0], at[1], z, false);
      uvs.push_back(
          Vec2{static_cast<f32>(at[0] + 1024) / 2048.0f, static_cast<f32>(at[1] + 320) / 2048.0f});
    }
    for (u32 k = 1; k + 1 < 8; ++k)
      triangle(first, first + k, first + k + 1);
    ++open_count;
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

// As an import builds it, asked to bound its closed parts or, with `bounded` false, as nobody
// asked.
bool build_loose(const LooseParts& parts, ClusterLodMesh& lod, bool bounded = true,
                 bool loose_islands = true, f32 uv_weight = ClusterLodOptions{}.uv_weight) {
  ClusterLodOptions asked;
  asked.bound_closed_parts = bounded;
  asked.uv_weight = uv_weight;
  ClusterLodOptions options = imported_lod_options(asked);
  options.loose_islands = loose_islands;
  AttributeSource attributes;
  attributes.uvs = std::span<const Vec2>(parts.uvs.data(), parts.uvs.size());
  std::string error;
  const bool ok =
      build_cluster_lod(parts.positions, parts.indices, options, lod, &error, attributes);
  if (!ok) MESSAGE(error);
  return ok;
}

// Everything a level draws and is chosen by.
u64 bytes_of(const ClusterLodMesh& lod) {
  const auto add = [](u64 seed, const auto& v) {
    return hash_bytes(v.data(), v.size() * sizeof(v[0]), seed);
  };
  u64 h = add(k_hash_seed, lod.mesh.clusters);
  h = add(h, lod.lod);
  h = add(h, lod.mesh.vertices);
  h = add(h, lod.mesh.vertex_source);
  h = add(h, lod.mesh.triangles);
  return add(h, lod.mesh.quantized);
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
  char line[400];
  const AggregateStats& a = lod.aggregate;
  std::snprintf(line, sizeof line,
                "%s: %u closed and %u open parts, %u triangles; %u groups, %u by islands, %u "
                "regular, %u sloppy, %u to nothing; %u grown, of them %u closed, %u pairs left; %u "
                "groups whose open parts' sum is over the error",
                name, a.closed_parts, a.open_parts, parts.indices.size() / 3, a.groups,
                a.by_islands, a.regular, a.sloppy, a.emptied, a.islands_grown, a.closed_grown,
                a.closed_left, a.open_short);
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

// The parts of a fixture of flat plates, `vertices` source vertices each, that one level draws with
// an edge of one triangle and the level above it with less of the area the plate shows along z:
// what has an open border to grow, had it not been modelled closed.
u32 trimmed_sheets(const LooseParts& parts, const ClusterLodMesh& lod, u32 vertices) {
  const u32 count = parts.positions.size() / vertices;
  const u32 levels = lod.level_cluster_counts.size();
  Vector<f64> area(count * levels, 0.0);
  Vector<std::array<f64, 7>> edges;  // whose and which level's, and its two ends in order
  for (u32 c = 0; c < lod.mesh.clusters.size(); ++c) {
    const ClusterDesc& desc = lod.mesh.clusters[c];
    for (u32 t = desc.triangle_offset; t < desc.triangle_offset + desc.triangle_count; ++t) {
      std::array<f64, 3> p[3];
      u32 at = 0;
      for (u32 k = 0; k < 3; ++k) {
        const u32 v = desc.vertex_offset + ClusterMesh::unpack(lod.mesh.triangles[t], k);
        const Vec3 q = lod.mesh.vertices[v];
        p[k] = {static_cast<f64>(q.x), static_cast<f64>(q.y), static_cast<f64>(q.z)};
        at = lod.mesh.vertex_source[v] / vertices * levels + lod.lod[c].level;
      }
      area[at] += 0.5 * std::abs((p[1][0] - p[0][0]) * (p[2][1] - p[0][1]) -
                                 (p[2][0] - p[0][0]) * (p[1][1] - p[0][1]));
      for (u32 k = 0; k < 3; ++k) {
        const std::array<f64, 3>& a = std::min(p[k], p[(k + 1) % 3]);
        const std::array<f64, 3>& b = std::max(p[k], p[(k + 1) % 3]);
        edges.push_back({static_cast<f64>(at), a[0], a[1], a[2], b[0], b[1], b[2]});
      }
    }
  }
  std::sort(edges.begin(), edges.end());
  Vector<u8> open(count * levels, u8{0});
  for (u32 i = 0; i < edges.size(); ++i) {
    if ((i == 0 || edges[i - 1] != edges[i]) && (i + 1 == edges.size() || edges[i + 1] != edges[i]))
      open[static_cast<u32>(edges[i][0])] = 1;
  }
  u32 out = 0;
  for (u32 plate = 0; plate < count; ++plate) {
    bool trimmed = false;
    for (u32 at = plate * levels + 1; at + 1 < (plate + 1) * levels; ++at)
      trimmed = trimmed || (open[at] != 0 && area[at + 1] > 0.0 && area[at + 1] < 0.998 * area[at]);
    out += trimmed ? 1u : 0u;
  }
  return out;
}

// What one level draws of each part of a fixture, `part_of` naming a source vertex's: its area, and
// how many of its edges are one triangle's alone.
struct PartDrawn {
  f64 area = 0.0;
  u32 open_edges = 0;
};

Vector<PartDrawn> drawn_at(const ClusterLodMesh& lod, u32 level, const Vector<u32>& part_of,
                           u32 count) {
  Vector<PartDrawn> out(count);
  Vector<std::array<f64, 7>> edges;  // whose, and its two ends in order
  for (u32 c = 0; c < lod.mesh.clusters.size(); ++c) {
    if (lod.lod[c].level != level) continue;
    const ClusterDesc& desc = lod.mesh.clusters[c];
    for (u32 t = desc.triangle_offset; t < desc.triangle_offset + desc.triangle_count; ++t) {
      std::array<f64, 3> p[3];
      u32 part = 0;
      for (u32 k = 0; k < 3; ++k) {
        const u32 v = desc.vertex_offset + ClusterMesh::unpack(lod.mesh.triangles[t], k);
        const Vec3 q = lod.mesh.vertices[v];
        p[k] = {static_cast<f64>(q.x), static_cast<f64>(q.y), static_cast<f64>(q.z)};
        part = part_of[lod.mesh.vertex_source[v]];
      }
      f64 e[3], f[3];
      for (u32 axis = 0; axis < 3; ++axis) {
        e[axis] = p[1][axis] - p[0][axis];
        f[axis] = p[2][axis] - p[0][axis];
      }
      const f64 x = e[1] * f[2] - e[2] * f[1], y = e[2] * f[0] - e[0] * f[2],
                z = e[0] * f[1] - e[1] * f[0];
      out[part].area += 0.5 * std::sqrt(x * x + y * y + z * z);
      for (u32 k = 0; k < 3; ++k) {
        const std::array<f64, 3>& a = std::min(p[k], p[(k + 1) % 3]);
        const std::array<f64, 3>& b = std::max(p[k], p[(k + 1) % 3]);
        edges.push_back({static_cast<f64>(part), a[0], a[1], a[2], b[0], b[1], b[2]});
      }
    }
  }
  std::sort(edges.begin(), edges.end());
  for (u32 i = 0; i < edges.size(); ++i) {
    if ((i == 0 || edges[i - 1] != edges[i]) && (i + 1 == edges.size() || edges[i + 1] != edges[i]))
      ++out[static_cast<u32>(edges[i][0])].open_edges;
  }
  return out;
}

void report(const char* name, const Reach& reach) {
  char line[256];
  std::snprintf(line, sizeof line,
                "%s, above the finest level: %u of %u vertices moved, the farthest %.3f m; %.3f m "
                "outside the source's box; at most %.3f times the error",
                name, reach.moved, reach.vertices, reach.farthest, reach.outside, reach.over_error);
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

void check_closed_mesh(const char* name, const LooseParts& parts, f64 least_move, f64 least_area,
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
  // Nor is a closed part given its area back by a regular level, which bounds nothing.
  CHECK(lod.aggregate.islands_restored == 0);
  // The box costs area no error counts: a little under what each mesh keeps today (geometry.md).
  CHECK(least_area_kept(lod) > least_area);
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

  // A build that was not asked does not look, and neither does one with no loose-island rule.
  for (const bool loose_islands : {true, false}) {
    CAPTURE(loose_islands);
    ClusterLodMesh without;
    REQUIRE(build_loose(apart, without, !loose_islands, loose_islands));
    CHECK(without.aggregate.closed_parts == 0);
    CHECK(without.aggregate.open_parts == 0);
  }
}

TEST_CASE("closed parts: the bytes of a build that is asked and of one that is not") {
  LooseParts house, wall;
  make_house(house);
  make_clad_wall(wall);
  struct Pin {
    const char* name;
    const LooseParts* parts;
    bool bounded;
    u64 bytes;
  };
  // Taken on MSVC, 2026-12-27. The two that are not asked had the levels, the errors and the reach
  // the builder gave these meshes before it had the rule: the house 0.457 m outside its box, the
  // wall 2.858. Every part has been held to the source's box since (G355; geometry.md, "A grown
  // island stays inside its source"), asked or not, and no vertex of either is outside.
  // The two not asked were taken again for that, 2026-12-28 (they were 0x5e0494850abee104 and
  // 0xc1236590745062a6, and are those again with the hold taken out).
  const Pin pins[] = {{"house, not asked", &house, false, 0x795b8cdaf4f7aca3ull},
                      {"house, asked", &house, true, 0x6291b35acfdaa51eull},
                      {"clad wall, not asked", &wall, false, 0x1313069b242cf4cbull},
                      {"clad wall, asked", &wall, true, 0x4d6018a15ec33a30ull}};
  for (const Pin& pin : pins) {
    CAPTURE(pin.name);
    ClusterLodMesh lod;
    REQUIRE(build_loose(*pin.parts, lod, pin.bounded));
    report(pin.name, *pin.parts, lod);
    const Reach reach = reach_of(*pin.parts, lod, true);
    report(pin.name, reach);
    // Both ways the island rule makes levels of this mesh by growing its parts.
    REQUIRE(lod.aggregate.by_islands > 0);
    REQUIRE(lod.aggregate.islands_grown > 0);
    REQUIRE(reach.moved > 0);
    CHECK(lod.aggregate.closed_parts == (pin.bounded ? pin.parts->closed_count : 0u));
    CHECK((lod.aggregate.closed_grown > 0) == pin.bounded);
    CHECK(reach.outside == 0.0);
    // No part here is open, so an asked build has none to count; and one that was not asked keeps
    // no sums. With them the wall's would count 4 groups.
    CHECK(lod.aggregate.open_short == 0);
    const u64 bytes = bytes_of(lod);
    char line[96];
    std::snprintf(line, sizeof line, "%s: 0x%016llx", pin.name,
                  static_cast<unsigned long long>(bytes));
    MESSAGE(line);
    CHECK(bytes == pin.bytes);
  }
}

TEST_CASE("closed parts: a house of boxes never leaves its own box at any level") {
  LooseParts house;
  make_house(house);
  REQUIRE(house.closed_count == 402);
  ClusterLodMesh lod;
  check_closed_mesh("house", house, 0.1, 0.25, lod);
}

TEST_CASE("closed parts: a clad wall's error holds the sum of its boards' moves") {
  // Equal boards four times as long as they are wide are the shape whose moves pass the largest
  // step first: doubled k times about its centre a corner has gone d (sqrt(2)^k - 1), d its
  // distance from the centre (0.516 m), and the largest board removed on the way covered 0.538 m
  // times sqrt(2)^(k - 1), so the sum passes the step from the fourth doubling on, by 2 per cent
  // there, where a corner is 1.5 m from its place, and by 12 at the fifth, where it is 2.4 m. That
  // is for growth with no box; here a move back into the box and a squeeze onto it are travel too,
  // so the distance does not say which doubling a board is at. Measured, a corner goes 9.359 m
  // (7.506 m in a build that is not asked), and without the sum it goes 2.484 times its error.
  LooseParts wall;
  make_clad_wall(wall);
  REQUIRE(wall.closed_count == 1536);
  ClusterLodMesh lod;
  check_closed_mesh("clad wall", wall, 2.0, 0.7, lod);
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

TEST_CASE("closed parts: one a level has opened is not grown back by a regular one") {
  // A regular level gives an open island the area it trimmed off it back by growing it about its
  // centre, with no box and no sum (`restore_island_area`). A closed part can come to that step
  // with an open border: these plates have no room to grow, so every pair is left; the regular
  // simplifier will not move a corner where two charts meet; and the sloppy one, which merges what
  // shares a cell, drops one of two triangles that name the same three corners **the same way
  // round**, so a plate whose faces are wound alike comes out a sheet with one. (Wound outward the
  // two faces are two, and every edge of a closed part keeps two triangles.) The level above trims
  // the sheet, and must leave it trimmed.
  //
  // The plates stand 2.5 m apart. At 0.375 m the sloppy simplifier gives the last group back
  // empty, and does the same to these plates in a build with no island rule at all, so that is not
  // what this case is about (`emptied_groups_tests.cpp` is).
  LooseParts plates;
  for (i32 i = 0; i < 32; ++i)
    plates.plate(i * 160);
  ClusterLodMesh lod;
  REQUIRE(build_loose(plates, lod));
  std::string error;
  CHECK_MESSAGE(validate_cluster_lod(lod, plates.indices, &error), error);
  report("plates", plates, lod);
  const Reach reach = reach_of(plates, lod, true);
  report("plates", reach);
  const u32 trimmed = trimmed_sheets(plates, lod, LooseParts::k_plate_vertices);
  char line[96];
  std::snprintf(line, sizeof line, "plates: %u trimmed with an edge of one triangle, %u regrown",
                trimmed, lod.aggregate.islands_restored);
  MESSAGE(line);
  REQUIRE(lod.aggregate.closed_parts == 32);
  REQUIRE(lod.aggregate.open_parts == 0);
  REQUIRE(lod.aggregate.sloppy > 0);
  REQUIRE(lod.aggregate.regular > 0);
  CHECK(lod.aggregate.islands_restored == 0);
  CHECK(reach.outside == 0.0);
  CHECK(reach.over_error <= 1.0 + 1e-9);
  // Said last, so that a build that grows them back says first what that did.
  REQUIRE(trimmed > 0);
}

TEST_CASE("closed parts: what a level loses of an opened one is not given to the open parts") {
  // The other half of the case above. A regular level also hands the area of the islands it lost
  // whole to the islands of their kind that are left, by their share of it. A closed part a level
  // has opened, and the next one removes, is not of that kind: its area must not turn up in the
  // open parts beside it, which would grow past what they have.
  //
  // The stack above, in the order of z and so in pairs: ten pairs of plates and four of a plate and
  // an open sheet of its outline, each with no room for the plate to grow, and two pairs of plates
  // three tenths as wide. Those have room, but the three triangles in a hundred they would save are
  // too few for a level, so the sloppy simplifier makes the first, which opens the plates; and the
  // regular one the second, which starts with what is least in size, the narrow ones.
  //
  // **Why the narrow plates have four corners.** The second level has to lose them whole, and it is
  // one pass of the regular simplifier: the pass locks both ends of every edge it collapses, and
  // takes one triangle off an open sheet with each. A sheet of eight corners has six triangles and
  // no more than four edges of its rim that share no end, so two triangles are left however narrow
  // it is, and the level is at its target before a second pass. A sheet of four corners is two
  // triangles and two such edges, so the pass takes both.
  //
  // **Why the UVs weigh nothing here.** The sloppy level gives each corner of a sheet one of the
  // four vertices that stood there, a tie settled by rounding, and they are of three charts. Where
  // it mixes charts in a sheet, the UV term of the regular simplifier's error outweighs the shape:
  // corners beside each other go together, which costs more area than corners apart, the level can
  // keep less than three quarters of its area, and it is then made by islands, which does not come
  // to the step this case is about. With no such term it keeps 0.784. The seams are still held.
  //
  // The fixture was worked out on paper: 744 triangles, 176 and 88 at the first two levels, all
  // four narrow plates lost at the second, 0.0091 of the area that is left. If a premise below
  // fails, the fixture is what to tune (how many narrow plates, their corners, their size), never
  // the rule in `restore_island_area` or the bound at the end.
  LooseParts parts;
  enum class Kind : u8 { plate, narrow, sheet };
  Vector<Kind> kinds;
  Vector<u32> part_of;  // one a source vertex
  for (i32 i = 0; i < 32; ++i) {
    const i32 pair = i / 2;
    Kind kind = Kind::plate;
    if (pair % 4 == 1 && i % 2 == 1)
      kind = Kind::sheet;
    else if (pair == 6 || pair == 10)
      kind = Kind::narrow;
    if (kind == Kind::sheet)
      parts.sheet(i * 160);
    else if (kind == Kind::narrow)
      parts.narrow_plate(i * 160);
    else
      parts.plate(i * 160);
    part_of.resize(parts.positions.size(), kinds.size());
    kinds.push_back(kind);
  }
  REQUIRE(parts.closed_count == 28);
  REQUIRE(parts.open_count == 4);
  ClusterLodMesh lod;
  REQUIRE(build_loose(parts, lod, true, true, 0.0f));
  report("plates and sheets", parts, lod);
  REQUIRE(lod.aggregate.closed_parts == 28);
  REQUIRE(lod.aggregate.open_parts == 4);
  REQUIRE(lod.aggregate.sloppy > 0);
  REQUIRE(lod.aggregate.regular > 0);
  // The first two levels are each made of one group, so the parts below are each other's
  // neighbours.
  REQUIRE(lod.level_cluster_counts.size() > 2);
  for (const u32 level : {0u, 1u}) {
    u32 group = ~0u;
    for (u32 c = 0; c < lod.lod.size(); ++c) {
      if (lod.lod[c].level != level) continue;
      if (group == ~0u) group = lod.lod[c].group;
      REQUIRE(lod.lod[c].group == group);
    }
  }

  const Vector<PartDrawn> source = drawn_at(lod, 0, part_of, kinds.size());
  const Vector<PartDrawn> first = drawn_at(lod, 1, part_of, kinds.size());
  const Vector<PartDrawn> second = drawn_at(lod, 2, part_of, kinds.size());
  f64 sheets_source = 0.0, sheets_first = 0.0, sheets_second = 0.0;
  f64 lost = 0.0, left = 0.0;  // the area at the first level, of what the second lost and kept
  u32 opened_and_lost = 0;
  for (u32 p = 0; p < kinds.size(); ++p) {
    if (kinds[p] == Kind::sheet) {
      sheets_source += source[p].area;
      sheets_first += first[p].area;
      sheets_second += second[p].area;
    }
    if (first[p].open_edges == 0) continue;
    if (second[p].area > 0.0) {
      left += first[p].area;
    } else if (kinds[p] != Kind::sheet) {
      lost += first[p].area;
      ++opened_and_lost;
    }
  }
  char line[200];
  std::snprintf(line, sizeof line,
                "sheets: %.3f m2 in the source, %.3f and %.3f at the first two levels; %u opened "
                "plates lost, %.4f of what is left",
                sheets_source, sheets_first, sheets_second, opened_and_lost,
                left > 0.0 ? lost / left : 0.0);
  MESSAGE(line);
  // The premise: the first level left the sheets as they were, the second still draws them, and it
  // removed plates the first had opened, whose area, shared out, would show in the sheets'.
  REQUIRE(std::abs(sheets_first - sheets_source) < 1e-6 * sheets_source);
  REQUIRE(sheets_second > 0.0);
  REQUIRE(opened_and_lost > 0);
  REQUIRE(lost > 0.004 * left);
  // The sheets have what they had, and no more: a sheet the level trimmed is grown back to its own
  // area and one it removed is given to the other sheets. The slack is the rule's own, which leaves
  // alone what is within two parts in a thousand.
  CHECK(sheets_second <= 1.002 * sheets_source);
  CHECK(reach_of(parts, lod, true).outside == 0.0);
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
  // A card at the edge would grow about its centre and past the box, by a tetrahedron's area at the
  // least, 0.45 m times (sqrt(1 + 0.57 / 0.82) - 1): it is moved back inside the source's box
  // (G355), which holds an open part and a closed one alike.
  CHECK(open.outside == 0.0);
}

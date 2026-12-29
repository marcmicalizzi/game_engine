#pragma once

// A wall in several materials, and the check that its parts still meet when each is drawn at a
// level of its own (docs/subsystems/geometry.md, "Part borders: locked where two parts meet";
// roadmap G346), for geometry's tests, which build it part by part, and the content build's, which
// write it as a glTF. Header-only, no C library in its shape: every coordinate is a whole number
// of 64ths, so every compiler builds the same wall.
//
// **The wall** stands in the xy plane facing +z, one unit a cell, with a relief under half a unit
// so that no two groups of triangles are alike and none is flat. Its materials meet along a
// straight line or along steps, as a quoin does; the third is patches let into the other two, some
// across the line between them, so that three parts meet at a point. **The boxes** are a part of
// their own: open-backed, bevelled, standing on the wall and sharing no corner with it.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/math.h>
#include <domain/geometry/cluster_lod.h>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace engine::test {

struct PartBorderWallOptions {
  u32 cells = 96;        // a side; a multiple of 16
  u32 materials = 2;     // 1 to 3
  bool stepped = false;  // the first two meet along steps, not along a straight line
  bool split = false;    // each part has vertices of its own, with UVs of its own, at the border
  bool boxes = false;    // one part more: 64 open-backed boxes
};

struct PartBorderWallPart {
  u32 first_index = 0;
  u32 index_count = 0;
};

struct PartBorderWall {
  Vector<Vec3> positions;
  Vector<Vec2> uvs;
  Vector<u32> indices;
  Vector<PartBorderWallPart> parts;  // one a material, then the boxes
};

inline constexpr u32 k_wall_boxes = 64;
inline constexpr u32 k_wall_box_triangles = 18;

inline u32 wall_material(const PartBorderWallOptions& options, u32 x, u32 y) {
  if (options.materials < 2) return 0;
  if (options.materials > 2 && (x + 40) % 12 < 5 && y % 16 >= 5 && y % 16 < 11) return 2;
  const u32 step = options.stepped && (y / 4) % 2 == 1 ? 3u : 0u;
  return x < options.cells / 2 + step ? 0u : 1u;
}

inline f32 wall_relief(u32 cells, u32 x, u32 y) {
  const i64 u = static_cast<i64>(x) - static_cast<i64>(cells / 2);
  const i64 v = static_cast<i64>(y) - static_cast<i64>(cells / 2);
  const i64 d2 = (u - 4) * (u - 4) + (v + 3) * (v + 3);
  const i64 bump = d2 < 400 ? (400 - d2) / 20 : 0;
  const i64 grain = ((u * 5 + v * 11) % 7 + 7) % 7;
  return static_cast<f32>(bump + grain) / 64.0f;
}

inline void add_wall_quad(PartBorderWall& wall, u32 a, u32 b, u32 c, u32 d) {
  for (const u32 v : {a, b, c, a, c, d})
    wall.indices.push_back(v);
}

inline PartBorderWall make_part_border_wall(const PartBorderWallOptions& options) {
  PartBorderWall wall;
  constexpr u32 k_unset = ~0u;
  const u32 side = options.cells + 1;
  Vector<u32> vertex_of(side * side, k_unset);
  for (u32 part = 0; part < options.materials; ++part) {
    if (options.split) vertex_of.assign(side * side, k_unset);
    const f32 offset = options.split ? 0.25f * static_cast<f32>(part) : 0.0f;
    auto vertex = [&](u32 x, u32 y) {
      u32& slot = vertex_of[y * side + x];
      if (slot == k_unset) {
        slot = wall.positions.size();
        wall.positions.push_back(
            Vec3{static_cast<f32>(x), static_cast<f32>(y), wall_relief(options.cells, x, y)});
        wall.uvs.push_back(
            Vec2{static_cast<f32>(x) / 128.0f + offset, static_cast<f32>(y) / 128.0f});
      }
      return slot;
    };
    PartBorderWallPart range;
    range.first_index = wall.indices.size();
    for (u32 y = 0; y < options.cells; ++y) {
      for (u32 x = 0; x < options.cells; ++x) {
        if (wall_material(options, x, y) != part) continue;
        const u32 a = vertex(x, y);
        const u32 b = vertex(x + 1, y);
        const u32 c = vertex(x + 1, y + 1);
        const u32 d = vertex(x, y + 1);
        add_wall_quad(wall, a, b, c, d);
      }
    }
    range.index_count = wall.indices.size() - range.first_index;
    wall.parts.push_back(range);
  }
  if (!options.boxes) return wall;

  // Three rings of four corners a box: the open back, the front edge, the face the bevel leaves.
  PartBorderWallPart range;
  range.first_index = wall.indices.size();
  for (u32 box = 0; box < k_wall_boxes; ++box) {
    const f32 spacing = static_cast<f32>(options.cells) / 8.0f;
    const f32 x0 = static_cast<f32>(box % 8) * spacing + 2.25f;
    const f32 y0 = static_cast<f32>(box / 8) * spacing + 2.25f;
    const f32 x1 = x0 + 3.0f + static_cast<f32>((box * 5) % 7) * 0.5f;
    const f32 y1 = y0 + 2.0f + static_cast<f32>((box * 3) % 5) * 0.5f;
    const f32 depths[3] = {0.25f, 1.0f, 1.25f};
    const u32 first = wall.positions.size();
    for (u32 ring = 0; ring < 3; ++ring) {
      const f32 inset = ring == 2 ? 0.25f : 0.0f;
      const Vec3 corners[4] = {
          Vec3{x0 + inset, y0 + inset, depths[ring]}, Vec3{x1 - inset, y0 + inset, depths[ring]},
          Vec3{x1 - inset, y1 - inset, depths[ring]}, Vec3{x0 + inset, y1 - inset, depths[ring]}};
      for (const Vec3& corner : corners) {
        wall.positions.push_back(corner);
        wall.uvs.push_back(Vec2{corner.x / 128.0f, corner.y / 128.0f});
      }
    }
    for (u32 ring = 0; ring < 2; ++ring) {
      const u32 back = first + ring * 4;
      for (u32 i = 0; i < 4; ++i) {
        const u32 next = (i + 1) % 4;
        add_wall_quad(wall, back + i, back + next, back + 4 + next, back + 4 + i);
      }
    }
    add_wall_quad(wall, first + 8, first + 9, first + 10, first + 11);
  }
  range.index_count = wall.indices.size() - range.first_index;
  wall.parts.push_back(range);
  return wall;
}

inline constexpr u32 k_wall_boards = 256;

// One part more, for what an import does with **closed** parts (roadmap G351): equal boards four
// units by one by a quarter, closed boxes a quarter apart in sixteen rows, standing off the wall
// and sharing no corner with it or with each other.
inline void add_closed_boards(PartBorderWall& wall) {
  PartBorderWallPart range;
  range.first_index = wall.indices.size();
  for (u32 board = 0; board < k_wall_boards; ++board) {
    const f32 x = static_cast<f32>(board % 16) * 4.25f;
    const f32 y = static_cast<f32>(board / 16) * 1.25f;
    const u32 first = wall.positions.size();
    for (u32 corner = 0; corner < 8; ++corner) {
      const Vec3 p{(corner & 1u) != 0 ? x + 4.0f : x, (corner & 2u) != 0 ? y + 1.0f : y,
                   (corner & 4u) != 0 ? 4.25f : 4.0f};
      wall.positions.push_back(p);
      wall.uvs.push_back(Vec2{p.x / 128.0f, p.y / 128.0f});
    }
    const u32 faces[6][4] = {{0, 4, 6, 2}, {1, 3, 7, 5}, {0, 1, 5, 4},
                             {2, 6, 7, 3}, {0, 2, 3, 1}, {4, 5, 7, 6}};
    for (const auto& f : faces)
      add_wall_quad(wall, first + f[0], first + f[1], first + f[2], first + f[3]);
  }
  range.index_count = wall.indices.size() - range.first_index;
  wall.parts.push_back(range);
}

// The farthest a vertex that any level draws of one part stands outside the box of that part's own
// source, in a mesh whose `part_of_cluster` names the part.
inline f64 outside_its_box(const PartBorderWall& wall, u32 part, const geometry::ClusterMesh& mesh,
                           const Vector<u32>& part_of_cluster) {
  const auto coordinate = [](Vec3 p, u32 axis) {
    return static_cast<f64>(axis == 0 ? p.x : (axis == 1 ? p.y : p.z));
  };
  f64 low[3] = {1e300, 1e300, 1e300};
  f64 high[3] = {-1e300, -1e300, -1e300};
  const PartBorderWallPart& range = wall.parts[part];
  for (u32 i = range.first_index; i < range.first_index + range.index_count; ++i) {
    for (u32 axis = 0; axis < 3; ++axis) {
      const f64 at = coordinate(wall.positions[wall.indices[i]], axis);
      low[axis] = std::min(low[axis], at);
      high[axis] = std::max(high[axis], at);
    }
  }
  f64 outside = 0.0;
  for (u32 c = 0; c < mesh.clusters.size(); ++c) {
    if (part_of_cluster[c] != part) continue;
    const geometry::ClusterDesc& cluster = mesh.clusters[c];
    for (u32 v = cluster.vertex_offset; v < cluster.vertex_offset + cluster.vertex_count; ++v) {
      for (u32 axis = 0; axis < 3; ++axis) {
        const f64 at = coordinate(mesh.vertices[v], axis);
        outside = std::max(outside, std::max(low[axis] - at, at - high[axis]));
      }
    }
  }
  return outside;
}

// Writes `<dir>/<stem>.gltf` and its `.bin` and returns the glTF's path, empty when a file could
// not be written: one primitive and one material a part, all over one set of vertices. `masked`
// names a material that is alpha-tested, and `node_extras` is the one node's `extras`, as JSON.
inline std::string write_part_border_gltf(const PartBorderWall& wall, const std::string& dir,
                                          const std::string& stem, u32 masked = ~0u,
                                          const std::string& node_extras = "") {
  const u32 vertices = wall.positions.size();
  std::vector<u8> bin(usize{vertices} * 20 + usize{wall.indices.size()} * 4);
  Vec3 low = wall.positions[0];
  Vec3 high = low;
  u8* at = bin.data();
  const auto put = [&at](const auto& value) {
    std::memcpy(at, &value, sizeof(value));
    at += sizeof(value);
  };
  for (const Vec3& p : wall.positions) {
    for (const f32 v : {p.x, p.y, p.z})
      put(v);
    low = Vec3{std::min(low.x, p.x), std::min(low.y, p.y), std::min(low.z, p.z)};
    high = Vec3{std::max(high.x, p.x), std::max(high.y, p.y), std::max(high.z, p.z)};
  }
  for (const Vec2& uv : wall.uvs) {
    put(uv.x);
    put(uv.y);
  }
  for (const u32 index : wall.indices)
    put(index);

  const auto num = [](auto v) { return std::to_string(v); };
  const auto point = [&](Vec3 p) { return "[" + num(p.x) + "," + num(p.y) + "," + num(p.z) + "]"; };
  std::string primitives;
  std::string materials;
  std::string accessors =
      "{\"bufferView\":0,\"componentType\":5126,\"type\":\"VEC3\",\"count\":" + num(vertices) +
      ",\"min\":" + point(low) + ",\"max\":" + point(high) +
      "},{\"bufferView\":1,\"componentType\":5126,\"type\":\"VEC2\",\"count\":" + num(vertices) +
      "}";
  for (u32 p = 0; p < wall.parts.size(); ++p) {
    const std::string comma = p == 0 ? "" : ",";
    primitives += comma +
                  "{\"attributes\":{\"POSITION\":0,\"TEXCOORD_0\":1},\"indices\":" + num(p + 2) +
                  ",\"material\":" + num(p) + "}";
    materials +=
        comma + "{\"name\":\"m" + num(p) + "\"" + (p == masked ? ",\"alphaMode\":\"MASK\"}" : "}");
    accessors += ",{\"bufferView\":2,\"componentType\":5125,\"type\":\"SCALAR\",\"byteOffset\":" +
                 num(wall.parts[p].first_index * 4) +
                 ",\"count\":" + num(wall.parts[p].index_count) + "}";
  }
  const std::string json =
      "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0" +
      (node_extras.empty() ? std::string() : ",\"extras\":" + node_extras) +
      "}],\"meshes\":[{\"primitives\":[" + primitives + "]}],\"materials\":[" + materials +
      "],\"accessors\":[" + accessors +
      "],\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":" + num(vertices * 12) +
      "},{\"buffer\":0,\"byteOffset\":" + num(vertices * 12) +
      ",\"byteLength\":" + num(vertices * 8) +
      "},{\"buffer\":0,\"byteOffset\":" + num(vertices * 20) +
      ",\"byteLength\":" + num(wall.indices.size() * 4) + "}],\"buffers\":[{\"uri\":\"" + stem +
      ".bin\",\"byteLength\":" + num(bin.size()) + "}]}";
  const std::string path = dir + "/" + stem + ".gltf";
  std::ofstream gltf(path, std::ios::binary);
  gltf << json;
  std::ofstream data(dir + "/" + stem + ".bin", std::ios::binary);
  data.write(reinterpret_cast<const char*>(bin.data()), static_cast<std::streamsize>(bin.size()));
  return gltf.good() && data.good() ? path : std::string();
}

// ---- the check ---------------------------------------------------------------------------------

// A directed edge between two points of the 16-bit grid the rasterizers draw.
struct GridEdge {
  u64 from = 0;
  u64 to = 0;
  friend bool operator<(const GridEdge& a, const GridEdge& b) {
    return a.from != b.from ? a.from < b.from : a.to < b.to;
  }
  friend bool operator==(const GridEdge& a, const GridEdge& b) {
    return a.from == b.from && a.to == b.to;
  }
};

inline u64 grid_point(const geometry::ClusterMesh& mesh, u32 vertex) {
  const u32 at = vertex * 3;
  return (u64{mesh.quantized[at]} << 32) | (u64{mesh.quantized[at + 1]} << 16) |
         u64{mesh.quantized[at + 2]};
}

// Every directed edge of the clusters' triangles, sorted, each once.
inline std::vector<GridEdge> grid_edges(const geometry::ClusterMesh& mesh,
                                        const std::vector<u32>& clusters) {
  std::vector<GridEdge> edges;
  for (const u32 c : clusters) {
    const geometry::ClusterDesc& cluster = mesh.clusters[c];
    for (u32 t = 0; t < cluster.triangle_count; ++t) {
      const u32 packed = mesh.triangles[cluster.triangle_offset + t];
      const u64 corners[3] = {grid_point(mesh, cluster.vertex_offset + (packed & 0xffu)),
                              grid_point(mesh, cluster.vertex_offset + ((packed >> 8) & 0xffu)),
                              grid_point(mesh, cluster.vertex_offset + ((packed >> 16) & 0xffu))};
      for (u32 e = 0; e < 3; ++e)
        edges.push_back(GridEdge{corners[e], corners[(e + 1) % 3]});
    }
  }
  std::sort(edges.begin(), edges.end());
  edges.erase(std::unique(edges.begin(), edges.end()), edges.end());
  return edges;
}

// The edges of `wanted` that the clusters draw. Both sorted.
inline std::vector<GridEdge> edges_drawn(const geometry::ClusterMesh& mesh,
                                         const std::vector<u32>& clusters,
                                         const std::vector<GridEdge>& wanted) {
  const std::vector<GridEdge> all = grid_edges(mesh, clusters);
  std::vector<GridEdge> drawn;
  std::set_intersection(wanted.begin(), wanted.end(), all.begin(), all.end(),
                        std::back_inserter(drawn));
  return drawn;
}

struct PartBorderReport {
  u32 edges = 0;         // finest edges with their twin in another part, both directions counted
  u32 cuts = 0;          // distinct cuts of one part, over all parts
  u32 cuts_short = 0;    // of those, the ones that lost an edge of the border
  u32 groups = 0;        // groups with a coarser version
  u32 groups_short = 0;  // of those, the ones whose coarser version draws other border edges
  u32 levels = 0;        // of the part with the fewest
};

// **Whether the parts meet at every pair of levels.** Read from the finest level alone, a border
// edge is one drawn by one part whose reverse another part draws. If every cut of a part draws all
// of its border edges, then any cut of one part meets any cut of the other along the whole border,
// whichever two the cut rule puts side by side; so each part is checked against its own edges and
// no pair has to be enumerated. A cut need not take one threshold over a whole part, so each group
// is checked against its coarser version as well: where the two draw the same border edges, a cut
// that mixes levels draws them too.
inline PartBorderReport check_part_borders(const geometry::ClusterLodMesh& lod,
                                           const Vector<u32>& part_of_cluster, u32 part_count) {
  PartBorderReport report;
  const u32 cluster_count = lod.mesh.clusters.size();
  std::vector<std::vector<u32>> clusters_of(part_count);
  std::vector<std::vector<GridEdge>> finest(part_count);
  for (u32 c = 0; c < cluster_count; ++c) {
    if (part_of_cluster[c] < part_count) clusters_of[part_of_cluster[c]].push_back(c);
  }
  for (u32 p = 0; p < part_count; ++p) {
    std::vector<u32> leaves;
    for (const u32 c : clusters_of[p]) {
      if (lod.lod[c].level == 0) leaves.push_back(c);
    }
    finest[p] = grid_edges(lod.mesh, leaves);
  }
  report.levels = ~0u;
  for (u32 p = 0; p < part_count; ++p) {
    std::vector<GridEdge> border;
    for (const GridEdge& edge : finest[p]) {
      const GridEdge twin{edge.to, edge.from};
      bool shared = false;
      for (u32 q = 0; q < part_count; ++q) {
        shared = shared || (q != p && std::binary_search(finest[q].begin(), finest[q].end(), twin));
      }
      if (shared) border.push_back(edge);
    }
    report.edges += static_cast<u32>(border.size());

    u32 levels = 0;
    std::vector<f32> thresholds{0.0f};
    for (const u32 c : clusters_of[p]) {
      thresholds.push_back(lod.lod[c].own_error);
      levels = std::max(levels, lod.lod[c].level + 1);
    }
    report.levels = std::min(report.levels, levels);
    std::sort(thresholds.begin(), thresholds.end());
    thresholds.erase(std::unique(thresholds.begin(), thresholds.end()), thresholds.end());
    for (const f32 threshold : thresholds) {
      std::vector<u32> cut;
      for (const u32 c : clusters_of[p]) {
        if (lod.lod[c].own_error <= threshold && threshold < lod.lod[c].parent_error)
          cut.push_back(c);
      }
      ++report.cuts;
      if (edges_drawn(lod.mesh, cut, border) != border) ++report.cuts_short;
    }

    // A group is the clusters of one level with one parent bound; its coarser version the clusters
    // of the next whose own bound that is. The level is in the key because a step that costs no
    // error carries both unchanged, so two groups a level apart can have one bound.
    struct Member {
      u32 level;  // the group's
      f32 key[5];
      u32 cluster;
      bool coarser;
    };
    std::vector<Member> members;
    for (const u32 c : clusters_of[p]) {
      const geometry::ClusterLodDesc& d = lod.lod[c];
      if (d.parent_error != geometry::k_lod_terminal_error) {
        members.push_back(Member{
            d.level, {d.parent.x, d.parent.y, d.parent.z, d.parent.w, d.parent_error}, c, false});
      }
      if (d.level != 0) {
        members.push_back(
            Member{d.level - 1, {d.own.x, d.own.y, d.own.z, d.own.w, d.own_error}, c, true});
      }
    }
    const auto less = [](const Member& a, const Member& b) {
      if (a.level != b.level) return a.level < b.level;
      return std::lexicographical_compare(a.key, a.key + 5, b.key, b.key + 5);
    };
    std::sort(members.begin(), members.end(), less);
    for (usize first = 0; first < members.size();) {
      usize last = first + 1;
      while (last < members.size() && !less(members[first], members[last]))
        ++last;
      std::vector<u32> sides[2];
      for (usize m = first; m < last; ++m)
        sides[members[m].coarser ? 1 : 0].push_back(members[m].cluster);
      ++report.groups;
      if (edges_drawn(lod.mesh, sides[0], border) != edges_drawn(lod.mesh, sides[1], border))
        ++report.groups_short;
      first = last;
    }
  }
  return report;
}

// ---- a closed solid ----------------------------------------------------------------------------

// **The slab**: closed on every side, in three materials: the front, with narrow strips of the
// third let into its right half so that tongues of the front stand between them; the back; and the
// rim, one part with the strips. A group of a tongue or a strip is mostly border, so with the
// border held it is the group the simplifier cannot thin, beside groups of the same part that it
// can.
inline constexpr u32 k_slab_wide = 96;
inline constexpr u32 k_slab_high = 48;
inline constexpr u32 k_slab_deep = 4;

inline PartBorderWall make_closed_slab(u32 tongue, u32 strip) {
  PartBorderWall slab;
  constexpr u32 k_unset = ~0u;
  Vector<u32> vertex_of((k_slab_wide + 1) * (k_slab_high + 1) * (k_slab_deep + 1), k_unset);
  // A point is numbered when first asked for, so a quad's corners are named one by one, the last
  // first: a call's arguments have no order that a pin could rest on from one compiler to another.
  const auto vertex = [&](u32 x, u32 y, u32 z) {
    u32& slot = vertex_of[(z * (k_slab_high + 1) + y) * (k_slab_wide + 1) + x];
    if (slot == k_unset) {
      slot = slab.positions.size();
      const f32 relief = wall_relief(k_slab_wide, x, y);
      const f32 out = z == 0 ? -relief : (z == k_slab_deep ? relief : 0.0f);
      slab.positions.push_back(
          Vec3{static_cast<f32>(x), static_cast<f32>(y), static_cast<f32>(z) + out});
      slab.uvs.push_back(Vec2{static_cast<f32>(x + z) / 128.0f, static_cast<f32>(y + z) / 128.0f});
    }
    return slot;
  };
  const auto in_strip = [&](u32 x, u32 y) {
    return x >= k_slab_wide / 2 && y >= 4 && y + 4 < k_slab_high &&
           (x - k_slab_wide / 2) % (tongue + strip) >= tongue;
  };
  const auto front = [&](bool strips) {
    for (u32 y = 0; y < k_slab_high; ++y) {
      for (u32 x = 0; x < k_slab_wide; ++x) {
        if (in_strip(x, y) != strips) continue;
        const u32 d = vertex(x, y + 1, k_slab_deep);
        const u32 c = vertex(x + 1, y + 1, k_slab_deep);
        const u32 b = vertex(x + 1, y, k_slab_deep);
        const u32 a = vertex(x, y, k_slab_deep);
        add_wall_quad(slab, a, b, c, d);
      }
    }
  };
  const auto close_part = [&](u32 begun) {
    slab.parts.push_back(PartBorderWallPart{begun, slab.indices.size() - begun});
  };
  u32 first = 0;
  front(false);
  close_part(first);
  first = slab.indices.size();
  for (u32 y = 0; y < k_slab_high; ++y) {
    for (u32 x = 0; x < k_slab_wide; ++x) {
      const u32 d = vertex(x + 1, y, 0);
      const u32 c = vertex(x + 1, y + 1, 0);
      const u32 b = vertex(x, y + 1, 0);
      const u32 a = vertex(x, y, 0);
      add_wall_quad(slab, a, b, c, d);
    }
  }
  close_part(first);
  first = slab.indices.size();
  front(true);
  for (u32 z = 0; z < k_slab_deep; ++z) {
    for (u32 y = 0; y < k_slab_high; ++y) {
      const u32 left_d = vertex(0, y + 1, z);
      const u32 left_c = vertex(0, y + 1, z + 1);
      const u32 left_b = vertex(0, y, z + 1);
      const u32 left_a = vertex(0, y, z);
      add_wall_quad(slab, left_a, left_b, left_c, left_d);
      const u32 right_d = vertex(k_slab_wide, y, z + 1);
      const u32 right_c = vertex(k_slab_wide, y + 1, z + 1);
      const u32 right_b = vertex(k_slab_wide, y + 1, z);
      const u32 right_a = vertex(k_slab_wide, y, z);
      add_wall_quad(slab, right_a, right_b, right_c, right_d);
    }
    for (u32 x = 0; x < k_slab_wide; ++x) {
      const u32 low_d = vertex(x, 0, z + 1);
      const u32 low_c = vertex(x + 1, 0, z + 1);
      const u32 low_b = vertex(x + 1, 0, z);
      const u32 low_a = vertex(x, 0, z);
      add_wall_quad(slab, low_a, low_b, low_c, low_d);
      const u32 high_d = vertex(x + 1, k_slab_high, z);
      const u32 high_c = vertex(x + 1, k_slab_high, z + 1);
      const u32 high_b = vertex(x, k_slab_high, z + 1);
      const u32 high_a = vertex(x, k_slab_high, z);
      add_wall_quad(slab, high_a, high_b, high_c, high_d);
    }
  }
  close_part(first);
  return slab;
}

struct ClosedReport {
  u32 cuts = 0;             // the distinct cuts of the whole mesh
  u32 cuts_open = 0;        // of those, the ones with an edge whose reverse nothing draws
  usize edges_open = 0;     // such edges, over every cut
  u32 terminal_below = 0;   // clusters always drawn, below the top level of their part
  u32 fewest_leaves = ~0u;  // clusters of the finest level, in the part with the fewest
};

// **Whether a closed solid is closed at every cut**: over the merged mesh, at every own error,
// every directed edge drawn has its reverse. It finds a crack inside a part, which
// `check_part_borders` cannot, since that compares the edges two parts share.
inline ClosedReport check_closed(const geometry::ClusterLodMesh& lod,
                                 const Vector<u32>& part_of_cluster, u32 part_count) {
  ClosedReport out;
  std::vector<u32> top(part_count, 0);
  std::vector<u32> leaves(part_count, 0);
  std::vector<f32> thresholds{0.0f};
  for (u32 c = 0; c < lod.lod.size(); ++c) {
    const u32 part = part_of_cluster[c];
    top[part] = std::max(top[part], lod.lod[c].level);
    if (lod.lod[c].level == 0) ++leaves[part];
    thresholds.push_back(lod.lod[c].own_error);
  }
  for (const u32 count : leaves)
    out.fewest_leaves = std::min(out.fewest_leaves, count);
  for (u32 c = 0; c < lod.lod.size(); ++c) {
    if (lod.lod[c].parent_error == geometry::k_lod_terminal_error &&
        lod.lod[c].level < top[part_of_cluster[c]])
      ++out.terminal_below;
  }
  std::sort(thresholds.begin(), thresholds.end());
  thresholds.erase(std::unique(thresholds.begin(), thresholds.end()), thresholds.end());
  for (const f32 threshold : thresholds) {
    std::vector<u32> cut;
    for (u32 c = 0; c < lod.lod.size(); ++c) {
      if (lod.lod[c].own_error <= threshold && threshold < lod.lod[c].parent_error)
        cut.push_back(c);
    }
    const std::vector<GridEdge> edges = grid_edges(lod.mesh, cut);
    usize open = 0;
    for (const GridEdge& edge : edges) {
      if (!std::binary_search(edges.begin(), edges.end(), GridEdge{edge.to, edge.from})) ++open;
    }
    ++out.cuts;
    if (open != 0) ++out.cuts_open;
    out.edges_open += open;
  }
  return out;
}

}  // namespace engine::test

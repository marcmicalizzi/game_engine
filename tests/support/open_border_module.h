#pragma once

// A module placed end to end with a copy of itself, and the check that its open border is drawn
// whole at every level (docs/subsystems/geometry.md, "A module's open borders, held when its file
// asks"; roadmap G348), for geometry's tests, which build it part by part, and the content build's
// and the renderer's, which write it as a glTF (`write_part_border_gltf`). Header-only, and every
// coordinate is a whole number of 64ths, so every compiler builds the same strip.
//
// **The module** is a strip of ground, `length` cells along x and `width` across y, one unit a
// cell, crowned across its width. Its relief repeats over the length, so its two ends are one
// profile: a second copy moved by `length` along x meets the first vertex for vertex at the finest
// level. Its two materials meet along its middle. Closed, it has an underside and walls all round:
// the same top, with no open edge left.

#include <part_border_wall.h>

namespace engine::test {

struct OpenBorderModuleOptions {
  u32 length = 96;     // cells; a multiple of 4
  u32 width = 48;      // cells; even
  u32 materials = 2;   // 1 or 2
  bool split = false;  // each material has vertices of its own, with UVs of its own
  bool closed = false;  // an underside and walls; with one material only
  // The relief turned a quarter, so that the long edges carry the ends' kind of profile: the
  // grain's two steps change places, and the crown runs along the length, twice over it. The long
  // edges are then one profile where `width` is a multiple of 7 and over half of `length`. As it
  // stands otherwise, a long edge has the grain alone, in straight runs of three and four points,
  // and the first coarser level drops the points inside them and moves the edge by nothing.
  bool turned = false;
};

inline f32 module_height(const OpenBorderModuleOptions& options, u32 x, u32 y) {
  const i64 u = static_cast<i64>(x % options.length);
  const i64 v = static_cast<i64>(y);
  const i64 half = static_cast<i64>(options.length / 2);
  const i64 crown = options.turned ? (u % half) * (half - u % half) / 16
                                   : v * (static_cast<i64>(options.width) - v) / 16;
  const i64 grain = (options.turned ? u * 11 + v * 5 : u * 5 + v * 11) % 7;
  const i64 du = u - static_cast<i64>(options.length / 2);
  const i64 dv = v - static_cast<i64>(options.width / 2);
  // A mound in the middle that ends a quarter of the length from it, well inside both ends.
  const i64 reach = static_cast<i64>(options.length / 4) * static_cast<i64>(options.length / 4);
  const i64 d2 = du * du + dv * dv;
  const i64 mound = d2 < reach ? (reach - d2) * 20 / reach : 0;
  return static_cast<f32>(crown + grain + mound) / 64.0f;
}

inline PartBorderWall make_open_border_module(const OpenBorderModuleOptions& options) {
  PartBorderWall strip;
  constexpr u32 k_unset = ~0u;
  const u32 columns = options.length + 1;
  const u32 rows = options.width + 1;
  Vector<u32> vertex_of(columns * rows, k_unset);
  for (u32 part = 0; part < options.materials; ++part) {
    if (options.split) vertex_of.assign(columns * rows, k_unset);
    const f32 offset = options.split ? 0.25f * static_cast<f32>(part) : 0.0f;
    const auto vertex = [&](u32 x, u32 y) {
      u32& slot = vertex_of[y * columns + x];
      if (slot == k_unset) {
        slot = strip.positions.size();
        strip.positions.push_back(
            Vec3{static_cast<f32>(x), static_cast<f32>(y), module_height(options, x, y)});
        strip.uvs.push_back(
            Vec2{static_cast<f32>(x) / 128.0f + offset, static_cast<f32>(y) / 128.0f});
      }
      return slot;
    };
    const u32 first_row = options.width / options.materials * part;
    const u32 end_row = options.width / options.materials * (part + 1);
    PartBorderWallPart range;
    range.first_index = strip.indices.size();
    for (u32 y = first_row; y < end_row; ++y) {
      for (u32 x = 0; x < options.length; ++x) {
        const u32 a = vertex(x, y);
        const u32 b = vertex(x + 1, y);
        const u32 c = vertex(x + 1, y + 1);
        const u32 d = vertex(x, y + 1);
        add_wall_quad(strip, a, b, c, d);
      }
    }
    range.index_count = strip.indices.size() - range.first_index;
    strip.parts.push_back(range);
  }
  if (!options.closed) return strip;

  // The underside is the top's triangles turned over, on vertices of their own two units down;
  // the walls run round the outline, their edges the reverse of the two sheets'.
  const u32 top_vertices = strip.positions.size();
  const u32 top_indices = strip.indices.size();
  for (u32 v = 0; v < top_vertices; ++v) {
    const Vec3 p = strip.positions[v];
    const Vec2 uv = strip.uvs[v];
    strip.positions.push_back(Vec3{p.x, p.y, -2.0f});
    strip.uvs.push_back(uv);
  }
  for (u32 i = 0; i < top_indices; i += 3) {
    const u32 a = strip.indices[i];
    const u32 b = strip.indices[i + 1];
    const u32 c = strip.indices[i + 2];
    for (const u32 v : {a, c, b})
      strip.indices.push_back(v + top_vertices);
  }
  const auto wall = [&](u32 x0, u32 y0, u32 x1, u32 y1) {  // along the top's edge, as it runs
    const u32 a = vertex_of[y0 * columns + x0];
    const u32 b = vertex_of[y1 * columns + x1];
    add_wall_quad(strip, b, a, a + top_vertices, b + top_vertices);
  };
  for (u32 x = 0; x < options.length; ++x) {
    wall(x, 0, x + 1, 0);
    wall(x + 1, options.width, x, options.width);
  }
  for (u32 y = 0; y < options.width; ++y) {
    wall(options.length, y, options.length, y + 1);
    wall(0, y + 1, 0, y);
  }
  strip.parts[0].index_count = strip.indices.size();
  return strip;
}

// The open edges of the strip: its outline, a cell an edge.
inline u32 module_outline_edges(const OpenBorderModuleOptions& options) {
  return options.closed ? 0 : 2 * (options.length + options.width);
}

// ---- the check ---------------------------------------------------------------------------------

// The edges the clusters draw whose reverse no triangle of theirs draws, sorted.
inline std::vector<GridEdge> open_grid_edges(const geometry::ClusterMesh& mesh,
                                             const std::vector<u32>& clusters) {
  const std::vector<GridEdge> all = grid_edges(mesh, clusters);
  std::vector<GridEdge> open;
  for (const GridEdge& edge : all) {
    if (edge.from == edge.to) continue;  // two corners at one point of the grid
    if (!std::binary_search(all.begin(), all.end(), GridEdge{edge.to, edge.from}))
      open.push_back(edge);
  }
  return open;
}

inline std::vector<u32> finest_clusters(const geometry::ClusterLodMesh& lod) {
  std::vector<u32> finest;
  for (u32 c = 0; c < lod.lod.size(); ++c) {
    if (lod.lod[c].level == 0) finest.push_back(c);
  }
  return finest;
}

struct OpenBorderReport {
  u32 edges = 0;       // open edges of the finest level
  u32 cuts = 0;        // distinct cuts of the whole mesh at one threshold
  u32 cuts_short = 0;  // of those, the ones that do not draw every one of them
  u32 cuts_torn = 0;   // of those, the ones that leave an edge open that is not one of them
  u32 levels = 0;
  u32 finest_triangles = 0;
  u32 fewest_triangles = 0;  // of the coarsest cut
};

// **Whether the outline is the finest level's at every cut.** What a neighbour the build never saw
// meets is the outline's edges, so each cut is asked for every one of them, on the 16-bit grid the
// rasterizers draw.
inline OpenBorderReport check_open_borders(const geometry::ClusterLodMesh& lod) {
  OpenBorderReport report;
  const std::vector<GridEdge> border = open_grid_edges(lod.mesh, finest_clusters(lod));
  report.edges = static_cast<u32>(border.size());
  std::vector<f32> thresholds{0.0f};
  for (const geometry::ClusterLodDesc& d : lod.lod) {
    thresholds.push_back(d.own_error);
    report.levels = std::max(report.levels, d.level + 1);
  }
  std::sort(thresholds.begin(), thresholds.end());
  thresholds.erase(std::unique(thresholds.begin(), thresholds.end()), thresholds.end());
  for (const f32 threshold : thresholds) {
    std::vector<u32> cut;
    u32 triangles = 0;
    for (u32 c = 0; c < lod.lod.size(); ++c) {
      if (lod.lod[c].own_error <= threshold && threshold < lod.lod[c].parent_error) {
        cut.push_back(c);
        triangles += lod.mesh.clusters[c].triangle_count;
      }
    }
    if (report.cuts == 0) report.finest_triangles = triangles;
    report.fewest_triangles = triangles;  // the last is the coarsest
    ++report.cuts;
    const std::vector<GridEdge> open = open_grid_edges(lod.mesh, cut);
    if (!std::includes(open.begin(), open.end(), border.begin(), border.end())) ++report.cuts_short;
    if (!std::includes(border.begin(), border.end(), open.begin(), open.end())) ++report.cuts_torn;
  }
  return report;
}

// The open edges a cut draws in the plane x = `grid_x`, as (y, z) pairs. With `reversed` each is
// turned round, which is how the module on the other side of the joint draws the same edge.
inline std::vector<GridEdge> joint_edges(const geometry::ClusterMesh& mesh,
                                         const std::vector<u32>& clusters, u64 grid_x,
                                         bool reversed) {
  std::vector<GridEdge> joint;
  for (const GridEdge& edge : open_grid_edges(mesh, clusters)) {
    if ((edge.from >> 32) != grid_x || (edge.to >> 32) != grid_x) continue;
    const u64 from = edge.from & 0xffffffffull;
    const u64 to = edge.to & 0xffffffffull;
    joint.push_back(reversed ? GridEdge{to, from} : GridEdge{from, to});
  }
  std::sort(joint.begin(), joint.end());
  return joint;
}

}  // namespace engine::test

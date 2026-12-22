#pragma once

// Pieces for the conformal solves, made by hand (docs/subsystems/atlas.md, "Testing"): what
// `refine_conformal` is given after the proxy's charts were carried across, without a proxy or
// xatlas in the way, so that a case and the bench can choose how many pieces there are, how large
// each is, and which of them the solve has to refuse.

#include "../src/proxy_charts.h"

#include <cmath>

namespace engine::atlas::fixture {

// Appends a grid of `columns` x `rows` quads as a piece, and a chart, of its own: `position_at` and
// `uv_at` are given a vertex's column and row. A vertex is a point of its own even where two have
// one position, which the solve does not mind: it reads positions, never which point they are.
template <class PositionAt, class UvAt>
void add_piece(PointMesh& mesh, ProxyUvMesh& charts, u32 columns, u32 rows, PositionAt position_at,
               UvAt uv_at) {
  const u32 base = charts.uv.size();
  for (u32 y = 0; y <= rows; ++y) {
    for (u32 x = 0; x <= columns; ++x) {
      const Vec3 p = position_at(x, y);
      mesh.positions.push_back(p.x);
      mesh.positions.push_back(p.y);
      mesh.positions.push_back(p.z);
      charts.uv_point.push_back(charts.uv.size());
      charts.uv.push_back(uv_at(x, y));
    }
  }
  for (u32 y = 0; y < rows; ++y) {
    for (u32 x = 0; x < columns; ++x) {
      const u32 a = base + y * (columns + 1) + x;
      const u32 d = a + columns + 1;
      for (const u32 v : {a, a + 1, d + 1, a, d + 1, d}) {
        mesh.indices.push_back(v);
        charts.corners.push_back(v);
      }
      charts.face_chart.push_back(charts.charts);
      charts.face_chart.push_back(charts.charts);
    }
  }
  ++charts.charts;
}

// A square patch of a gently bumped surface (no slope over 0.27, so its conformal map folds
// nothing), started from its plan sheared, which is what the solve has to take out.
inline void add_patch(PointMesh& mesh, ProxyUvMesh& charts, u32 quads, f32 phase) {
  add_piece(
      mesh, charts, quads, quads,
      [phase](u32 x, u32 y) {
        const f32 u = static_cast<f32>(x);
        const f32 v = static_cast<f32>(y);
        return Vec3{u, v, 0.3f * std::sin(0.7f * u + phase) * std::sin(0.9f * v)};
      },
      [](u32 x, u32 y) {
        return Vec2{static_cast<f32>(x) + 0.4f * static_cast<f32>(y), 0.8f * static_cast<f32>(y)};
      });
}

// Forty patches of 3 to 24 quads a side, not in order of size, and among them the two pieces the
// solve gives up on:
//   - a tube cut along its length and unrolled. The two vertices furthest apart in its start are
//     the two copies of one point of the cut, so the pins have no distance between them and there
//     is nothing to solve; its start is sound, and stays.
//   - a patch whose start is a single UV: no two vertices to pin, and no layout to keep either, so
//     it is projected onto its own plane.
struct MixedPieces {
  PointMesh mesh;
  ProxyUvMesh start;
  u32 tube = 0;       // the tube's first UV vertex; its rows are k_tube_columns + 1 long
  u32 collapsed = 0;  // the collapsed patch's first UV vertex and its first index
  u32 collapsed_index = 0;
  static constexpr u32 k_patches = 40;
  static constexpr u32 k_pieces = k_patches + 2;
  static constexpr u32 k_largest_quads = 24;
  static constexpr u32 k_tube_columns = 16;
  static constexpr u32 k_tube_rows = 2;
  static constexpr u32 k_collapsed_quads = 3;
};

inline MixedPieces mixed_pieces() {
  MixedPieces out;
  for (u32 i = 0; i < MixedPieces::k_patches; ++i) {
    if (i == 11) {
      out.tube = out.start.uv.size();
      add_piece(
          out.mesh, out.start, MixedPieces::k_tube_columns, MixedPieces::k_tube_rows,
          [](u32 x, u32 y) {
            // The last column is the first again, to the bit.
            const f32 angle = 6.2831853f * static_cast<f32>(x % MixedPieces::k_tube_columns) /
                              static_cast<f32>(MixedPieces::k_tube_columns);
            return Vec3{std::cos(angle), std::sin(angle), 0.5f * static_cast<f32>(y)};
          },
          [](u32 x, u32 y) {
            return Vec2{0.39f * static_cast<f32>(x), 0.5f * static_cast<f32>(y)};
          });
    }
    if (i == 23) {
      out.collapsed = out.start.uv.size();
      out.collapsed_index = out.start.corners.size();
      add_piece(
          out.mesh, out.start, MixedPieces::k_collapsed_quads, MixedPieces::k_collapsed_quads,
          [](u32 x, u32 y) {
            return Vec3{static_cast<f32>(x), static_cast<f32>(y), 0.5f * static_cast<f32>(x)};
          },
          [](u32, u32) { return Vec2{0.5f, 0.5f}; });
    }
    // 7 and 22 share no factor, so every size from 3 to 24 comes up, and the largest with it.
    add_patch(out.mesh, out.start, 3u + (7u * i) % 22u, 0.37f * static_cast<f32>(i));
  }
  return out;
}

// Two pieces with UV vertex 0 in both, in the order they are solved in: a triangle whose first
// corner is the largest of three roots is linked to its third corner and not to its second
// (`count_shared_vertices` in proxy_charts.cpp). The start stands off the origin, and vertex 0 is
// a pin of the first piece, so solving that piece moves it before the second piece reads it.
struct SharedVertex {
  PointMesh mesh;
  ProxyUvMesh start;
  Vector<u32> corners[2];  // each piece's own triangles, in the order `start` has them
};

// The smallest: six corners, {2, 0, 1} and {0, 3, 4}. Vertices 1 and 2 are one set and 0, 3 and 4
// the other, so the second triangle is the first piece.
inline SharedVertex shared_pair() {
  SharedVertex out;
  const Vec3 position[5] = {Vec3{0.0f, 0.0f, 0.0f}, Vec3{-2.0f, -0.5f, 0.3f},
                            Vec3{-0.5f, -2.0f, 0.2f}, Vec3{1.5f, 0.2f, 0.1f},
                            Vec3{0.4f, 1.8f, -0.2f}};
  for (u32 v = 0; v < 5; ++v) {
    const Vec3 p = position[v];
    out.mesh.positions.push_back(p.x);
    out.mesh.positions.push_back(p.y);
    out.mesh.positions.push_back(p.z);
    out.start.uv_point.push_back(v);
    out.start.uv.push_back(Vec2{5.0f + p.x + 0.4f * p.y, 3.0f + 0.8f * p.y});
  }
  out.corners[0] = {0u, 3u, 4u};
  out.corners[1] = {2u, 0u, 1u};
  for (const u32 v : {2u, 0u, 1u, 0u, 3u, 4u}) {
    out.mesh.indices.push_back(v);
    out.start.corners.push_back(v);
  }
  out.start.face_chart = {0u, 0u};
  out.start.charts = 1;
  return out;
}

// The same between two patches that touch at a corner: 8 x 8 quads, then 24 x 24. The second is
// the larger, so jobs would queue it ahead of the piece it has to follow, for a worker to take.
inline SharedVertex shared_patches() {
  constexpr u32 k_small = 8;
  constexpr u32 k_large = 24;
  SharedVertex out;
  const auto bump = [](f32 u, f32 v) { return 0.3f * std::sin(0.7f * u) * std::sin(0.9f * v); };
  add_piece(
      out.mesh, out.start, k_small, k_small,
      [&bump](u32 x, u32 y) {
        const f32 u = static_cast<f32>(x);
        const f32 v = static_cast<f32>(y);
        return Vec3{u, v, bump(u, v)};
      },
      [](u32 x, u32 y) {
        return Vec2{5.0f + static_cast<f32>(x) + 0.4f * static_cast<f32>(y),
                    3.0f + 0.8f * static_cast<f32>(y)};
      });
  // The second hangs under the first by its upper left corner.
  const u32 base = out.start.uv.size();
  const u32 first = out.start.corners.size();
  add_piece(
      out.mesh, out.start, k_large, k_large,
      [&bump](u32 x, u32 y) {
        const f32 u = static_cast<f32>(x);
        const f32 v = static_cast<f32>(y) - static_cast<f32>(k_large);
        return Vec3{u, v, bump(u, v)};
      },
      [](u32 x, u32 y) {
        const f32 v = static_cast<f32>(y) - static_cast<f32>(k_large);
        return Vec2{5.0f + static_cast<f32>(x) + 0.4f * v, 3.0f + 0.8f * v};
      });
  // That corner is in one triangle, {below, right, corner}. It is turned to put the corner second,
  // given vertex 0 for it, and moved to the front of the patch, where its three roots are still its
  // own three vertices; the triangle that was there takes its place.
  const u32 row = k_large + 1;
  const u32 below = base + (k_large - 1) * row;
  const u32 right = below + row + 1;
  const u32 hinge = first + ((k_large - 1) * k_large * 2 + 1) * 3;
  const u32 turned[3] = {right, 0u, below};
  for (u32 c = 0; c < 3; ++c) {
    out.start.corners[hinge + c] = out.start.corners[first + c];
    out.start.corners[first + c] = turned[c];
  }
  for (u32 c = 0; c < out.start.corners.size(); ++c) {
    out.mesh.indices[c] = out.start.corners[c];
    out.corners[c < first ? 0 : 1].push_back(out.start.corners[c]);
  }
  for (u32& chart : out.start.face_chart)
    chart = 0;
  out.start.charts = 1;
  return out;
}

}  // namespace engine::atlas::fixture

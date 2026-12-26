#pragma once

// A world for the hearing tests and bench: floors and boxes built into navigation tiles by
// `nav::build_tile`, kept so they can be handed to a region graph in any order.
//
// The geometry is crude on purpose (a floor, axis-aligned walls): what is under test is the
// flood over the graph, and a scene a reader can picture is worth more than a realistic one.

#include <core/containers/vector.h>
#include <core/math/math.h>
#include <domain/nav/region_graph.h>
#include <domain/nav/tile.h>
#include <domain/perception/hearing.h>

#include <span>
#include <utility>

namespace engine::perception::testing {

inline constexpr f32 k_tile = 64.0f;
// How far a floor reaches past its tiles: a floor that stops at a tile's border has no border
// portals, since the agent's radius is eroded off its edge (docs/subsystems/nav.md).
inline constexpr f32 k_margin = 8.0f;

struct Soup {
  Vector<Vec3> vertices;
  Vector<u32> indices;

  nav::TileGeometry view() const {
    nav::TileGeometry geometry;
    geometry.vertices = std::span<const Vec3>(vertices.data(), vertices.size());
    geometry.indices = std::span<const u32>(indices.data(), indices.size());
    return geometry;
  }
};

// A floor at height 0 over [x0, x1] x [z0, z1], in quads of about 8 m, wound counter-clockwise
// seen from above.
inline void add_floor(Soup& soup, f32 x0, f32 z0, f32 x1, f32 z1) {
  const u32 nx = static_cast<u32>((x1 - x0) / 8.0f + 0.5f);
  const u32 nz = static_cast<u32>((z1 - z0) / 8.0f + 0.5f);
  const f32 dx = (x1 - x0) / static_cast<f32>(nx);
  const f32 dz = (z1 - z0) / static_cast<f32>(nz);
  for (u32 i = 0; i < nx; ++i) {
    for (u32 j = 0; j < nz; ++j) {
      const f32 ax = x0 + dx * static_cast<f32>(i);
      const f32 az = z0 + dz * static_cast<f32>(j);
      const u32 base = soup.vertices.size();
      soup.vertices.push_back(Vec3(ax, 0.0f, az));
      soup.vertices.push_back(Vec3(ax, 0.0f, az + dz));
      soup.vertices.push_back(Vec3(ax + dx, 0.0f, az + dz));
      soup.vertices.push_back(Vec3(ax + dx, 0.0f, az));
      const u32 order[6] = {0, 1, 2, 0, 2, 3};
      for (const u32 k : order)
        soup.indices.push_back(base + k);
    }
  }
}

// A closed axis-aligned box 3 m high: a wall.
inline void add_wall(Soup& soup, f32 x0, f32 z0, f32 x1, f32 z1) {
  const Vec3 lo(x0, 0.0f, z0);
  const Vec3 hi(x1, 3.0f, z1);
  const u32 base = soup.vertices.size();
  soup.vertices.push_back(Vec3(lo.x, lo.y, lo.z));
  soup.vertices.push_back(Vec3(hi.x, lo.y, lo.z));
  soup.vertices.push_back(Vec3(hi.x, lo.y, hi.z));
  soup.vertices.push_back(Vec3(lo.x, lo.y, hi.z));
  soup.vertices.push_back(Vec3(lo.x, hi.y, lo.z));
  soup.vertices.push_back(Vec3(hi.x, hi.y, lo.z));
  soup.vertices.push_back(Vec3(hi.x, hi.y, hi.z));
  soup.vertices.push_back(Vec3(lo.x, hi.y, hi.z));
  const u32 faces[36] = {0, 2, 1, 0, 3, 2, 4, 5, 6, 4, 6, 7, 0, 1, 5, 0, 5, 4,
                         1, 2, 6, 1, 6, 5, 2, 3, 7, 2, 7, 6, 3, 0, 4, 3, 4, 7};
  for (const u32 i : faces)
    soup.indices.push_back(base + i);
}

// 0.5 m cells: a 64 m tile is 128 voxels a side, a quarter of the nav tests' cost, and a wall a
// metre thick still stands.
inline nav::NavBuildParams build_params() {
  nav::NavBuildParams params;
  params.cell_size = 0.5f;
  params.cell_height = 0.2f;
  params.tile_size = k_tile;
  params.origin = Vec3(0.0f, 0.0f, 0.0f);
  params.agent_radius = 0.5f;
  params.agent_height = 2.0f;
  params.agent_max_climb = 0.4f;
  params.height_min = -8.0f;
  params.height_max = 32.0f;
  params.region_min_size = 2.0f;
  params.region_merge_size = 6.0f;
  return params;
}

// `width` x `depth` tiles built from one soup. `tiles` is in row order: tile (x, y) is at
// `x * depth + y`.
struct World {
  Vector<nav::NavTileData> tiles;
  u32 width = 0;
  u32 depth = 0;

  bool build(const Soup& soup, u32 width_tiles, u32 depth_tiles) {
    width = width_tiles;
    depth = depth_tiles;
    const nav::NavBuildParams params = build_params();
    for (u32 x = 0; x < width; ++x) {
      for (u32 y = 0; y < depth; ++y) {
        nav::NavTileData tile;
        const nav::TileCoord coord{static_cast<i32>(x), static_cast<i32>(y)};
        if (nav::build_tile(params, coord, soup.view(), tile, nullptr) != nav::Status::Ok)
          return false;
        tiles.push_back(std::move(tile));
      }
    }
    return true;
  }

  // Hands every walkable tile to `graph` in row order.
  void apply(nav::RegionGraph& graph) const {
    for (const nav::NavTileData& tile : tiles) {
      if (tile.walkable()) graph.set_tile(tile);
    }
  }
};

// An open floor over `width` x `depth` tiles, reaching past them by the margin.
inline Soup open_field(u32 width, u32 depth) {
  Soup soup;
  add_floor(soup, -k_margin, -k_margin, k_tile * static_cast<f32>(width) + k_margin,
            k_tile * static_cast<f32>(depth) + k_margin);
  return soup;
}

// The centre of a tile, a metre off the floor.
inline Vec3 tile_centre(i32 x, i32 y) {
  return Vec3(k_tile * (static_cast<f32>(x) + 0.5f), 1.0f, k_tile * (static_cast<f32>(y) + 0.5f));
}

// A listener standing at `position`, in the region the graph finds there.
inline Listener listener_at(const nav::RegionGraph& graph, u64 id, Vec3 position,
                            i32 threshold_cdb = 0, u8 tier = 0) {
  Listener listener;
  listener.id = id;
  listener.position = position;
  listener.region = graph.find_region(position);
  listener.threshold_cdb = threshold_cdb;
  listener.tier = tier;
  return listener;
}

// A small generator for the seeded cases: the same numbers from every compiler.
struct Lcg {
  u64 state;
  u32 next() noexcept {
    state = state * 6364136223846793005ull + 1442695040888963407ull;
    return static_cast<u32>(state >> 33);
  }
  // A whole number of half metres in [lo, hi): exact in a float, so a position is the same bits
  // wherever it is computed.
  f32 metres(f32 lo, f32 hi) noexcept {
    const u32 halves = static_cast<u32>((hi - lo) * 2.0f);
    return lo + static_cast<f32>(next() % halves) * 0.5f;
  }
};

}  // namespace engine::perception::testing

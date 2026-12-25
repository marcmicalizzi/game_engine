// **What one world tile costs to build again** (roadmap W20;
// docs/experiments/terrain-tile-seams.md, "The bench"): a tile's three parts timed apart — its
// heights from a tile source, its mesh (`build_terrain_tile_mesh`) and its cluster DAG
// (`geometry::build_cluster_lod`), which is what `TerrainTileSet::build_tile` does in that order on
// one thread — at 8 to 256 cells a side. No device.
//
// The question it was written for: when two rings meet, the finer tile is built again for a change
// of the coarser one, so how many times a coarser tile's cost is a finer one's? The cells a side
// are the only thing that changes between two rows: every tile here is 64 m wide, stands at the
// same corner and is alone (no neighbour, no hole), on ground of the bench's own.
//
// **The heights are the bench's own**, a few octaves of sines at each point, so the `heights` row
// is what asking for a window costs and never what a provider's or a tile set's ground costs; the
// comparison between two sizes is read from `mesh` and `dag`.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/math.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/scene_gen/tile_source.h>
#include <foundation/bench/bench.h>
#include <systems/renderer/terrain_tiles.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <span>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr i64 k_tile_mm = 64000;  // a tile's edge, whatever its cells
constexpr i32 k_tile_x = 3;       // the tile: away from the origin, where the sines are all zero
constexpr i32 k_tile_z = -2;

// Rolling ground: slopes of a hillside at 200 m, broken down to half a metre, so a DAG has
// something to keep at every level and nothing is flat.
f32 rolling(f64 x, f64 z) noexcept {
  f64 h = 0.0;
  f64 height = 12.0;
  f64 wave = 200.0;
  for (u32 octave = 0; octave < 8; ++octave) {
    const f64 k = 6.283185307179586 / wave;
    const f64 turn = 0.7 * static_cast<f64>(octave);  // each octave's crests run another way
    const f64 along = x * std::cos(turn) + z * std::sin(turn);
    const f64 across = z * std::cos(turn) - x * std::sin(turn);
    h += height * std::sin(k * along) * std::cos(0.8 * k * across + turn);
    height *= 0.45;
    wave *= 0.45;
  }
  return static_cast<f32>(h);
}

bool rolling_heights(const void*, f64, i64 spacing_mm, i64, i32 i0, i32 j0, u32 nx, u32 nz,
                     u32 begin, u32 end, std::span<f32> out) noexcept {
  if (out.size() != static_cast<usize>(nx) * nz) return false;
  const u32 per_side = (nx + scene_gen::k_height_block - 1) / scene_gen::k_height_block;
  for (u32 b = begin; b < end; ++b) {
    const u32 bx = (b % per_side) * scene_gen::k_height_block;
    const u32 bz = (b / per_side) * scene_gen::k_height_block;
    for (u32 z = bz; z < std::min(nz, bz + scene_gen::k_height_block); ++z) {
      for (u32 x = bx; x < std::min(nx, bx + scene_gen::k_height_block); ++x) {
        const f64 wx = static_cast<f64>((i0 + static_cast<i64>(x)) * spacing_mm) / 1000.0;
        const f64 wz = static_cast<f64>((j0 + static_cast<i64>(z)) * spacing_mm) / 1000.0;
        out[static_cast<usize>(z) * nx + x] = rolling(wx, wz);
      }
    }
  }
  return true;
}
constexpr scene_gen::TileSourceOps k_rolling_ops{.heights = &rolling_heights};

// A row that could not build what it times would time nothing and look fast.
void require(bool ok, const char* what) {
  if (ok) return;
  std::fprintf(stderr, "terrain_tiles_bench: %s failed\n", what);
  std::exit(1);
}

struct Tile {
  scene_gen::TileSource source{&k_rolling_ops, nullptr};
  TerrainTileMeshSpec spec;
  Vector<f32> heights;
  TerrainTileMesh mesh;
  geometry::ClusterLodOptions options;

  // A smoke run builds every row at 32 cells or under: the largest tiles are seconds in a debug
  // build, and the path through them is the same.
  explicit Tile(i64 cells_asked) {
    const u32 cells = static_cast<u32>(bench::smoke_mode() ? std::min<i64>(cells_asked, 32)
                                                           : cells_asked);
    spec.x = k_tile_x;
    spec.z = k_tile_z;
    spec.level = 1;
    spec.cells = cells;
    spec.spacing_mm = k_tile_mm / static_cast<i64>(cells);
    spec.level_cells[1] = cells;
    spec.level_spacing_mm[1] = spec.spacing_mm;
    spec.uv_size_mm = 16 * k_tile_mm;
    heights.resize(static_cast<usize>(cells + 3) * (cells + 3));
    options.up = Vec3{0.0f, 1.0f, 0.0f};  // as the set builds a tile: a heightfield never folds
  }

  bool ask_heights() {
    const u32 a = spec.cells + 3;
    return source.heights(0.0, spec.spacing_mm, spec.x * static_cast<i32>(spec.cells) - 1,
                          spec.z * static_cast<i32>(spec.cells) - 1, a, a,
                          std::span<f32>(heights.data(), heights.size()));
  }
  void build_mesh() {
    build_terrain_tile_mesh(spec, std::span<const f32>(heights.data(), heights.size()), mesh);
  }
  bool build_dag(geometry::ClusterLodMesh& lod) const {
    geometry::AttributeSource attributes;
    attributes.normals = std::span<const Vec3>(mesh.normals.data(), mesh.normals.size());
    attributes.uvs = std::span<const Vec2>(mesh.uvs.data(), mesh.uvs.size());
    attributes.locked = std::span<const u8>(mesh.locked.data(), mesh.locked.size());
    return geometry::build_cluster_lod(
        std::span<const Vec3>(mesh.positions.data(), mesh.positions.size()),
        std::span<const u32>(mesh.indices.data(), mesh.indices.size()), options, lod, nullptr,
        attributes);
  }
  u64 triangles() const noexcept { return 2ull * spec.cells * spec.cells; }
};

}  // namespace

// The `(cells + 3)^2` heights a tile's mesh and its normals are made from.
ENGINE_BENCH_ARGS(terrain_tile_heights, "renderer.terrain_tile.heights", 8, 16, 32, 64, 128, 256) {
  Tile t(state.arg());
  while (state.keep_running()) {
    require(t.ask_heights(), "the heights");
    bench::keep(t.heights[0]);
  }
  state.set_items(t.heights.size());
}

// The lattice's vertices, normals, UVs, locks and triangles.
ENGINE_BENCH_ARGS(terrain_tile_mesh, "renderer.terrain_tile.mesh", 8, 16, 32, 64, 128, 256) {
  Tile t(state.arg());
  require(t.ask_heights(), "the heights");
  while (state.keep_running()) {
    t.build_mesh();
    bench::keep(t.mesh.indices.size());
  }
  require(t.mesh.indices.size() == 3 * t.triangles(), "the mesh");
  state.set_items(t.triangles());
}

// The cluster DAG over it, its border locked at every level.
ENGINE_BENCH_ARGS(terrain_tile_dag, "renderer.terrain_tile.dag", 8, 16, 32, 64, 128, 256) {
  Tile t(state.arg());
  require(t.ask_heights(), "the heights");
  t.build_mesh();
  while (state.keep_running()) {
    geometry::ClusterLodMesh lod;
    require(t.build_dag(lod), "the cluster DAG");
    bench::keep(lod.mesh.clusters.size());
  }
  state.set_items(t.triangles());
}

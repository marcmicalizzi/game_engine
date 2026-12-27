// The ground from the world's tiles, on the CPU (docs/subsystems/renderer.md, "The ground from the
// world's tiles"; ADR-0050): the ring's first-fill rule; a tile's mesh — watertight inside, its
// border locked and on the world's lattice, and along a coarser tile collapsed onto that tile's
// lattice so the two tiles have the same edge and no T-junction, with every shared vertex naming
// the level that draws it; and the set — a tile's key from its neighbours, a rebuild that keeps
// what did not change and rebuilds what did, windows that cover every tile they draw, and a tile no
// window covers withheld. No device and no generator: heights come from a tile source of the
// test's own. The GPU half — the seams by the visibility buffer, the grid's picture to the pixel,
// the time-lapse across tiles — is terrain_tiles_gpu_tests.cpp, where the terrain capability is.
#include <core/containers/hash_map.h>
#include <core/hash/hash.h>
#include <core/memory/memory.h>
#include <domain/geometry/cluster_file.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/gfx/cluster_cull.h>
#include <domain/scene_gen/scene_gen.h>
#include <domain/scene_gen/scene_text.h>
#include <foundation/io/vfs.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/terrain_tiles.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <map>  // engine-lint: allow-std-container a test's edge census
#include <set>  // engine-lint: allow-std-container a test's edge census
#include <string>
#include <tuple>
#include <utility>

using namespace engine;
using namespace engine::renderer;

// The set keeps its terrain's address, so `build` takes a terrain with a name and refuses a
// temporary. (Written as a concept: an ill-formed call outside a template is an error, not false.)
template <class T>
concept builds_from = requires(TerrainTileSet& set, T&& terrain, const TerrainTilesDesc& tiles,
                               const scene_gen::TileSource& source, WorldPos camera) {
  set.build(std::forward<T>(terrain), tiles, source, camera, nullptr);
};
static_assert(builds_from<TerrainDesc&>);
static_assert(builds_from<const TerrainDesc&>);
static_assert(!builds_from<TerrainDesc>);
static_assert(!builds_from<const TerrainDesc>);

TEST_CASE("world tiles: stitch level markers cannot be mistaken for steep surface normals") {
  for (u32 level = 0; level < k_max_terrain_levels; ++level) {
    const Vec3 n =
        geometry::decode_normal_oct(geometry::encode_normal_oct(gfx::terrain_level_normal(level)));
    REQUIRE(n.y < -0.5f);
    const i32 turn = static_cast<i32>(
        std::round(static_cast<f64>(std::atan2(n.z, n.x)) * (8.0 / 3.14159265358979)));
    CHECK(static_cast<u32>((turn + 16) % 16) == level);
  }
  for (const f32 slope : {4.0f, 16.0f, 1024.0f, 1.0e8f}) {
    const Vec3 n =
        geometry::decode_normal_oct(geometry::encode_normal_oct(normalize(Vec3{-slope, 1, slope})));
    CHECK(std::abs(n.y) < 0.25f);  // the former marker test misread these cliffs
    CHECK_FALSE(n.y < -0.5f);
  }
}

namespace {

// The camera on the ground plane at float32 metres by the origin, exactly widened: what these tests
// hand the tile set and the first-fill rule (`systems/world`'s ring does the same in f64).
WorldPos ground_at(f32 x, f32 z) noexcept {
  return WorldPos{static_cast<f64>(x), 0.0, static_cast<f64>(z)};
}

// A ground of the test's own as a tile source: gentle waves, a function of the lattice point.
f32 wave_at(f64 x, f64 z) noexcept {
  return static_cast<f32>(3.0 * std::sin(0.11 * x) * std::cos(0.07 * z) + 0.02 * x);
}
bool wave_heights(const void*, f64, i64 spacing_mm, i64, i32 i0, i32 j0, u32 nx, u32 nz, u32 begin,
                  u32 end, std::span<f32> out) noexcept {
  if (out.size() != static_cast<usize>(nx) * nz) return false;
  const u32 per_side = (nx + scene_gen::k_height_block - 1) / scene_gen::k_height_block;
  for (u32 b = begin; b < end; ++b) {
    const u32 bx = (b % per_side) * scene_gen::k_height_block;
    const u32 bz = (b / per_side) * scene_gen::k_height_block;
    for (u32 z = bz; z < std::min(nz, bz + scene_gen::k_height_block); ++z) {
      for (u32 x = bx; x < std::min(nx, bx + scene_gen::k_height_block); ++x) {
        const f64 wx = static_cast<f64>((i0 + static_cast<i64>(x)) * spacing_mm) / 1000.0;
        const f64 wz = static_cast<f64>((j0 + static_cast<i64>(z)) * spacing_mm) / 1000.0;
        out[static_cast<usize>(z) * nx + x] = wave_at(wx, wz);
      }
    }
  }
  return true;
}
constexpr scene_gen::TileSourceOps k_wave_ops{.heights = &wave_heights};
const scene_gen::TileSource k_waves{&k_wave_ops, nullptr};

TerrainDesc grid_desc() {
  TerrainDesc desc;
  desc.enabled = true;
  desc.size = 3;
  desc.extent = 64.0f;
  return desc;
}

// A small world: 8 m tiles, rings of 1.5, 3 and 6 tiles at 16, 8 and 4 cells a side.
TerrainTilesDesc small_tiles() {
  TerrainTilesDesc t;
  t.tile_size = 8.0f;
  t.ring_count = 3;
  t.radius[0] = 1.5f;
  t.radius[1] = 3.0f;
  t.radius[2] = 6.0f;
  t.cells[0] = 16;
  t.cells[1] = 8;
  t.cells[2] = 4;
  return t;
}

// A tile's mesh built as the set builds it, from the waves, with the neighbours given; and, where
// the coarser side carries the seam, `fans_to`, four entries of the spec's.
TerrainTileMesh mesh_of(i32 x, i32 z, u8 level, u32 cells, TerrainTileNeighbours n,
                        const u32 (&level_cells)[4], i64 tile_mm = 8000,
                        const u8* fans_to = nullptr) {
  TerrainTileMeshSpec spec;
  spec.x = x;
  spec.z = z;
  spec.level = level;
  spec.cells = cells;
  spec.spacing_mm = tile_mm / cells;
  spec.neighbours = n;
  for (u32 l = 0; l < 4; ++l)
    spec.level_cells[l] = level_cells[l];
  for (u32 l = 0; l < 4 && fans_to != nullptr; ++l)
    spec.fans_to[l] = fans_to[l];
  spec.uv_size_mm = 128000;  // the 128 m grid's (`grid_desc`)
  const u32 a = cells + 3;
  Vector<f32> h(static_cast<usize>(a) * a);
  REQUIRE(k_waves.heights(0.0, spec.spacing_mm, x * static_cast<i32>(cells) - 1,
                          z * static_cast<i32>(cells) - 1, a, a,
                          std::span<f32>(h.data(), h.size())));
  Vector<f32> fans;
  REQUIRE(terrain_fan_heights(spec, k_waves, 0.0, fans));
  TerrainTileMesh mesh;
  build_terrain_tile_mesh(spec, std::span<const f32>(h.data(), h.size()), mesh,
                          std::span<const f32>(fans.data(), fans.size()));
  return mesh;
}

using Point = std::pair<i64, i64>;  // millimetres
using Segment = std::pair<Point, Point>;

Point point_of(const TerrainTileMesh& m, u32 v, i64 spacing_mm) {
  // A fan's vertex is counted on the finer level's lattice (ADR-0092): from its position, which is
  // a whole millimetre from the corner.
  if (v >= m.own_vertices)
    return {m.corner_x_mm + std::llround(static_cast<f64>(m.positions[v].x) * 1000.0),
            m.corner_z_mm + std::llround(static_cast<f64>(m.positions[v].z) * 1000.0)};
  return {static_cast<i64>(m.lattice_i[v]) * spacing_mm,
          static_cast<i64>(m.lattice_j[v]) * spacing_mm};
}

// The mesh's boundary: every edge one triangle uses, as millimetre points, in a canonical order.
std::set<Segment> boundary_of(const TerrainTileMesh& m, i64 spacing_mm) {
  std::map<Segment, i32> count;
  for (u32 t = 0; t < m.indices.size(); t += 3) {
    for (u32 e = 0; e < 3; ++e) {
      Point a = point_of(m, m.indices[t + e], spacing_mm);
      Point b = point_of(m, m.indices[t + (e + 1) % 3], spacing_mm);
      if (b < a) std::swap(a, b);
      ++count[{a, b}];
    }
  }
  std::set<Segment> out;
  for (const auto& [seg, n] : count) {
    CHECK(n <= 2);  // a manifold: no edge in three triangles
    if (n == 1) out.insert(seg);
  }
  return out;
}

// Twice the signed area of the mesh's triangles on the ground, square millimetres: the tile's own
// area when the triangles cover it once and face up.
i64 twice_area(const TerrainTileMesh& m, i64 spacing_mm, i64& flipped) {
  i64 sum = 0;
  flipped = 0;
  for (u32 t = 0; t < m.indices.size(); t += 3) {
    const Point a = point_of(m, m.indices[t], spacing_mm);
    const Point b = point_of(m, m.indices[t + 1], spacing_mm);
    const Point c = point_of(m, m.indices[t + 2], spacing_mm);
    // Counter-clockwise seen from +y in x-z is clockwise in (x, z): negate the (x, z) cross.
    const i64 cross = -((b.first - a.first) * (c.second - a.second) -
                        (b.second - a.second) * (c.first - a.first));
    if (cross <= 0) ++flipped;
    sum += cross;
  }
  return sum;
}

}  // namespace

TEST_CASE("world tiles: the cells rule, and what a description may not be") {
  TerrainTilesDesc t;
  CHECK(terrain_tile_cells(t, 0) == 64);
  CHECK(terrain_tile_cells(t, 1) == 32);
  CHECK(terrain_tile_cells(t, 2) == 16);
  CHECK(terrain_tile_cells(t, 3) == 8);
  CHECK(terrain_tile_cells(t, 6) == 8);
  t.cells[1] = 40;
  CHECK(terrain_tile_cells(t, 1) == 40);
  std::string why;
  CHECK_FALSE(validate_terrain_tiles(
      t, &why));  // 40 cuts 32 m into whole millimetres, and does not divide 64
  CHECK(why.find("must divide the 64") != std::string::npos);
  t = TerrainTilesDesc{};
  CHECK(validate_terrain_tiles(t, &why));
  t.tile_size = 32.0005f;
  CHECK_FALSE(validate_terrain_tiles(t, &why));
  CHECK(why.find("whole number of millimetres") != std::string::npos);
  t = TerrainTilesDesc{};
  t.radius[1] = 1.0f;
  CHECK_FALSE(validate_terrain_tiles(t, &why));
  t = TerrainTilesDesc{};
  t.cells[0] = 7;  // 32,000 mm over 7 is not whole
  CHECK_FALSE(validate_terrain_tiles(t, &why));
  t = TerrainTilesDesc{};
  t.cells[2] = 64;  // finer than the ring inside it
  CHECK_FALSE(validate_terrain_tiles(t, &why));
  t = TerrainTilesDesc{};
  t.ring_count = 0;
  CHECK_FALSE(validate_terrain_tiles(t, &why));
}

TEST_CASE("world tiles: the first fill is every tile within the outer radius, banded by distance") {
  const TerrainTilesDesc t = small_tiles();
  for (const Vec2 camera :
       {Vec2{0.0f, 0.0f}, Vec2{3.0f, -5.5f}, Vec2{-200.25f, 71.0f}, Vec2{50'000.0f, -3.0f}}) {
    Vector<TerrainTile> tiles;
    terrain_tiles_round(t, ground_at(camera.x, camera.y), tiles);
    // Brute force over a wide square: a tile's centre strictly inside a ring's radius is in the
    // first such ring, and anything past the outer one is not held.
    u32 expected = 0;
    const i32 cx = static_cast<i32>(std::floor(camera.x / t.tile_size));
    const i32 cz = static_cast<i32>(std::floor(camera.y / t.tile_size));
    for (i32 i = cx - 10; i <= cx + 10; ++i) {
      for (i32 j = cz - 10; j <= cz + 10; ++j) {
        const Vec3 c{(static_cast<f32>(i) + 0.5f) * t.tile_size, 0.0f,
                     (static_cast<f32>(j) + 0.5f) * t.tile_size};
        const f32 d = distance(c, Vec3{camera.x, 0.0f, camera.y});
        i32 ring = -1;
        for (u32 r = 0; r < t.ring_count && ring < 0; ++r) {
          if (d < t.radius[r] * t.tile_size) ring = static_cast<i32>(r);
        }
        if (ring < 0) continue;
        ++expected;
        const auto it = std::find_if(tiles.begin(), tiles.end(),
                                     [&](const TerrainTile& x) { return x.x == i && x.z == j; });
        REQUIRE(it != tiles.end());
        CHECK(it->ring == ring);
      }
    }
    CHECK(tiles.size() == expected);
    // In the world's tile order, x then z.
    for (u32 k = 1; k < tiles.size(); ++k) {
      CHECK((tiles[k - 1].x < tiles[k].x ||
             (tiles[k - 1].x == tiles[k].x && tiles[k - 1].z < tiles[k].z)));
    }
  }
}

TEST_CASE("world tiles: a tile's mesh covers it once, face up, its border locked on the lattice") {
  const u32 level_cells[4] = {0, 4, 8, 16};
  const TerrainTileMesh m = mesh_of(2, -3, 3, 16, TerrainTileNeighbours{}, level_cells);
  CHECK(m.indices.size() == 16u * 16u * 6u);
  CHECK(m.positions.size() == 17u * 17u);
  // The corner is the tile's lattice point (0, 0), in whole millimetres: tile (2, -3) of 8 m.
  CHECK(m.corner_x_mm == 16'000);
  CHECK(m.corner_z_mm == -24'000);
  i64 flipped = 0;
  CHECK(twice_area(m, 500, flipped) == 2 * 8000 * 8000);
  CHECK(flipped == 0);
  u32 bad = 0;
  for (u32 v = 0; v < m.positions.size(); ++v) {
    const i32 li = m.lattice_i[v] - 2 * 16;
    const i32 lj = m.lattice_j[v] + 3 * 16;
    const bool border = li == 0 || lj == 0 || li == 16 || lj == 16;
    bad += (m.locked[v] != 0) != border;
    // Positions on the world's lattice, exactly, from the tile's corner (renderer.md, "The ground's
    // tiles are placed at their corners"), and the heights the source gave there.
    bad += m.positions[v].x != static_cast<f32>(m.lattice_i[v] * 0.5 - 16.0);
    bad += m.positions[v].z != static_cast<f32>(m.lattice_j[v] * 0.5 + 24.0);
    bad += m.positions[v].y != wave_at(m.lattice_i[v] * 0.5, m.lattice_j[v] * 0.5);
    // No neighbour is coarser: every vertex is drawn from its own level, with a real normal.
    bad += m.drawn_from[v] != 3;
    bad += !(m.normals[v].y > 0.5f);
    // UVs from the corner at the 128 m grid's scale, rounded once.
    bad +=
        m.uvs[v].x != static_cast<f32>(static_cast<f64>(m.lattice_i[v] * 500 - 16'000) / 128'000.0);
    bad +=
        m.uvs[v].y != static_cast<f32>(static_cast<f64>(m.lattice_j[v] * 500 + 24'000) / 128'000.0);
  }
  CHECK(bad == 0);
  // **The material puts them back in the grid's frame** (renderer.md, "The ground's tiles are
  // placed at their corners"): the tile's instance at its corner, flagged, offsets its UVs by the
  // corner's place in the frame — (16 + 64) / 128 and (-24 + 64) / 128 — and an instance without
  // the flag by nothing. The sum is the grid's own UV for the lattice point to a float's rounding.
  gfx::InstanceDesc tile{};
  gfx::set_terrain_corner(tile, m.corner_x_mm, m.corner_z_mm);
  constexpr f32 k_per_mm = 1.0f / 128'000.0f;  // the frame's UV units per millimetre
  CHECK(gfx::terrain_uv_offset(tile, -64'000, -64'000, k_per_mm) == Vec2{0.0f, 0.0f});
  tile.flags |= gfx::k_instance_uv_from_corner;
  const Vec2 offset = gfx::terrain_uv_offset(tile, -64'000, -64'000, k_per_mm);
  CHECK(std::abs(offset.x - 0.625f) <= 6.0e-8f);  // the reciprocal's product, rounded once
  CHECK(std::abs(offset.y - 0.3125f) <= 3.0e-8f);
  f32 worst = 0.0f;
  for (u32 v = 0; v < m.positions.size(); ++v) {
    const f64 u = static_cast<f64>(m.lattice_i[v] * 500 + 64'000) / 128'000.0;
    const f64 w = static_cast<f64>(m.lattice_j[v] * 500 + 64'000) / 128'000.0;
    worst =
        std::max(worst, static_cast<f32>(std::abs(static_cast<f64>(m.uvs[v].x + offset.x) - u)));
    worst =
        std::max(worst, static_cast<f32>(std::abs(static_cast<f64>(m.uvs[v].y + offset.y) - w)));
  }
  CHECK(worst <= 1.2e-7f);  // a float's step at 1: the reciprocal's, the product's, the sum's
}

namespace {

// **A ground whose origin is somewhere else**: the waves measured from (`x_mm`, `z_mm`), so a tile
// moved by whole cells with the ground's origin is given the same heights as its twin by the
// origin, and anything that differs between the two is the tile's own arithmetic.
struct MovedGround {
  i64 x_mm = 0;
  i64 z_mm = 0;
};
bool moved_heights(const void* state, f64, i64 spacing_mm, i64, i32 i0, i32 j0, u32 nx, u32 nz, u32,
                   u32, std::span<f32> out) noexcept {
  const MovedGround& g = *static_cast<const MovedGround*>(state);
  if (out.size() != static_cast<usize>(nx) * nz) return false;
  for (u32 z = 0; z < nz; ++z) {
    for (u32 x = 0; x < nx; ++x) {
      const f64 wx = static_cast<f64>((i0 + static_cast<i64>(x)) * spacing_mm - g.x_mm) / 1000.0;
      const f64 wz = static_cast<f64>((j0 + static_cast<i64>(z)) * spacing_mm - g.z_mm) / 1000.0;
      out[static_cast<usize>(z) * nx + x] = wave_at(wx, wz);
    }
  }
  return true;
}

struct SectionHash {
  u32 kind = 0;
  u64 hash = 0;
};

// A tile's mesh and the container its DAG is written as.
struct ClusterFileDataHolder {
  TerrainTileMesh mesh;
  geometry::ClusterFileData data;
};

// Every section of a `.clusters` file, as `domain/geometry`'s determinism test reads them: its
// kind and the hash of its payload.
bool section_hashes(const std::string& path, Vector<SectionHash>& out) {
  std::string file;
  if (io::read_file(path, file) != io::Status::Ok ||
      file.size() < sizeof(geometry::ClusterFileHeader))
    return false;
  geometry::ClusterFileHeader header;
  std::memcpy(&header, file.data(), sizeof(header));
  out.clear();
  for (u32 i = 0; i < header.section_count; ++i) {
    const usize at = sizeof(header) + sizeof(geometry::ClusterFileSection) * i;
    if (at + sizeof(geometry::ClusterFileSection) > file.size()) return false;
    geometry::ClusterFileSection section;
    std::memcpy(&section, file.data() + at, sizeof(section));
    const u64 bytes = u64{section.element_size} * section.element_count;
    if (section.offset > file.size() || bytes > file.size() - section.offset) return false;
    out.push_back(SectionHash{section.kind, hash_bytes(file.data() + section.offset, bytes)});
  }
  return true;
}

}  // namespace

TEST_CASE("world tiles: a tile built far out is its twin by the origin, cluster for cluster") {
  // ADR-0053 decision 6 for a tile's **data** (renderer.md, "The ground's tiles are placed at their
  // corners"): a tile and its ground moved by whole cells give the same mesh — positions from its
  // corner, the same normals, UVs from its corner — and so the same cluster DAG and the same LOD
  // tree, written as a `.clusters` container whose every section hashes alike. Until 2026-10-06 a
  // tile's UVs were in the scene grid's frame, so a far tile's were thousands where its twin's were
  // under one, and the DAG's simplification, which weighs UVs, built another tree from them.
  // A tile of the inner ring's level with a coarser neighbour on +x, so collapsed edges and a
  // vertex drawn from another level are in it too.
  const u32 level_cells[4] = {0, 4, 8, 16};
  TerrainTileNeighbours n;
  for (u32 k = 0; k < 4; ++k) {
    n.edge[k] = 3;
    n.corner[k] = 3;
  }
  n.edge[1] = 2;
  n.corner[1] = 2;
  n.corner[3] = 2;
  const auto build = [&](f64 cells, ClusterFileDataHolder& out) {
    // The move in whole tiles of 8 m: a cell is eight of them.
    const i64 move_mm = static_cast<i64>(cells) * gfx::k_world_cell_mm;
    MovedGround ground{move_mm, -move_mm};
    TerrainTileMeshSpec spec;
    spec.x = 3 + static_cast<i32>(move_mm / 8000);
    spec.z = -2 - static_cast<i32>(move_mm / 8000);
    spec.level = 3;
    spec.cells = 16;
    spec.spacing_mm = 500;
    spec.neighbours = n;
    for (u32 l = 0; l < 4; ++l)
      spec.level_cells[l] = level_cells[l];
    spec.uv_size_mm = 128000;
    const u32 a = spec.cells + 3;
    Vector<f32> h(static_cast<usize>(a) * a);
    REQUIRE(moved_heights(&ground, 0.0, spec.spacing_mm, 0, spec.x * 16 - 1, spec.z * 16 - 1, a, a,
                          0, 1, std::span<f32>(h.data(), h.size())));
    build_terrain_tile_mesh(spec, std::span<const f32>(h.data(), h.size()), out.mesh);
    // As the set builds a tile's DAG (`TerrainTileSet::build_tile`).
    geometry::AttributeSource attributes;
    attributes.normals = std::span<const Vec3>(out.mesh.normals.data(), out.mesh.normals.size());
    attributes.uvs = std::span<const Vec2>(out.mesh.uvs.data(), out.mesh.uvs.size());
    attributes.locked = std::span<const u8>(out.mesh.locked.data(), out.mesh.locked.size());
    std::string error;
    REQUIRE_MESSAGE(geometry::build_cluster_lod(
                        std::span<const Vec3>(out.mesh.positions.data(), out.mesh.positions.size()),
                        std::span<const u32>(out.mesh.indices.data(), out.mesh.indices.size()),
                        geometry::ClusterLodOptions{}, out.data.mesh, &error, attributes),
                    error);
    out.data.materials.push_back(geometry::ClusterFileMaterial{});
    out.data.cluster_material.resize(out.data.mesh.mesh.clusters.size(), 0u);
    out.data.source_path = "tile";
  };
  const test::TempDir tmp("renderer_tile_dag");
  ClusterFileDataHolder home;
  build(0.0, home);
  const std::string home_path = tmp.file("home.clusters");
  std::string error;
  REQUIRE_MESSAGE(geometry::write_cluster_file(home_path, home.data, &error), error);
  Vector<SectionHash> want;
  REQUIRE(section_hashes(home_path, want));
  REQUIRE(want.size() > 4);
  for (const f64 cells : {6548.0, 156250.0, 1562500.0}) {
    ClusterFileDataHolder far;
    build(cells, far);
    // The mesh itself: the same numbers in every stream.
    u32 differ = 0;
    REQUIRE(far.mesh.positions.size() == home.mesh.positions.size());
    for (u32 v = 0; v < home.mesh.positions.size(); ++v) {
      differ += std::memcmp(&far.mesh.positions[v], &home.mesh.positions[v], sizeof(Vec3)) != 0;
      differ += std::memcmp(&far.mesh.normals[v], &home.mesh.normals[v], sizeof(Vec3)) != 0;
      differ += std::memcmp(&far.mesh.uvs[v], &home.mesh.uvs[v], sizeof(Vec2)) != 0;
    }
    CHECK(far.mesh.indices == home.mesh.indices);
    const std::string path =
        tmp.file("far-" + std::to_string(static_cast<i64>(cells)) + ".clusters");
    REQUIRE_MESSAGE(geometry::write_cluster_file(path, far.data, &error), error);
    Vector<SectionHash> got;
    REQUIRE(section_hashes(path, got));
    u32 sections_differ = 0;
    std::string which;
    REQUIRE(got.size() == want.size());
    for (u32 s = 0; s < got.size(); ++s) {
      if (got[s].kind == want[s].kind && got[s].hash == want[s].hash) continue;
      ++sections_differ;
      which += std::string(" ") + geometry::cluster_section_name(got[s].kind);
    }
    MESSAGE("a tile moved by " << cells << " cells: " << differ << " vertex streams differ; "
                               << far.data.mesh.mesh.clusters.size() << " clusters against "
                               << home.data.mesh.mesh.clusters.size() << ", in "
                               << far.data.mesh.level_cluster_counts.size() << " levels against "
                               << home.data.mesh.level_cluster_counts.size() << "; "
                               << sections_differ << " of " << got.size()
                               << " sections differ:" << which);
    CHECK(differ == 0);
    CHECK(sections_differ == 0);
  }
}

TEST_CASE("world tiles: a tile beside a coarser one has its edge and draws its vertices from it") {
  // Tile (0, 0) at level 3 (16 cells) with the tile to its +x at level 2 (8 cells), the one to its
  // -z at level 1 (4 cells), and the corner (+x, -z) at level 1 too.
  const u32 level_cells[4] = {0, 4, 8, 16};
  TerrainTileNeighbours n;
  n.edge[0] = 3;    // -x: the same level
  n.edge[1] = 2;    // +x: coarser by two
  n.edge[2] = 1;    // -z: coarser by four
  n.edge[3] = 3;    // +z: the same
  n.corner[0] = 1;  // (-x, -z): the coarsest round it is the -z tile's level
  n.corner[1] = 1;  // (+x, -z)
  n.corner[2] = 3;
  n.corner[3] = 2;  // (+x, +z): the +x tile's
  const TerrainTileMesh fine = mesh_of(0, 0, 3, 16, n, level_cells);
  i64 flipped = 0;
  CHECK(twice_area(fine, 500, flipped) == 2 * 8000 * 8000);
  CHECK(flipped == 0);
  // The coarser tiles' own meshes, with no coarser neighbour of their own.
  TerrainTileNeighbours none;
  const TerrainTileMesh east = mesh_of(1, 0, 2, 8, none, level_cells);
  const TerrainTileMesh south = mesh_of(0, -1, 1, 4, none, level_cells);
  const std::set<Segment> fb = boundary_of(fine, 500);
  const std::set<Segment> eb = boundary_of(east, 1000);
  const std::set<Segment> sb = boundary_of(south, 2000);
  // Along x = 8 m the fine tile's boundary is exactly the east tile's: the same segments, so no
  // vertex of one lies inside an edge of the other.
  const auto on = [](const std::set<Segment>& b, auto&& pred) {
    std::set<Segment> out;
    for (const Segment& s : b)
      if (pred(s)) out.insert(s);
    return out;
  };
  const auto at_x = [](i64 x) {
    return [x](const Segment& s) { return s.first.first == x && s.second.first == x; };
  };
  const auto at_z = [](i64 z) {
    return [z](const Segment& s) { return s.first.second == z && s.second.second == z; };
  };
  const std::set<Segment> fine_east = on(fb, at_x(8000));
  const std::set<Segment> east_west = on(eb, at_x(8000));
  CHECK(fine_east.size() == 8);
  CHECK(fine_east == east_west);
  const std::set<Segment> fine_south = on(fb, at_z(0));
  const std::set<Segment> south_north = on(sb, at_z(0));
  CHECK(fine_south.size() == 4);
  CHECK(fine_south == south_north);
  // The edges along tiles of its own level keep every vertex.
  CHECK(on(fb, at_x(0)).size() == 16);
  CHECK(on(fb, at_z(8000)).size() == 16);
  // And every vertex it shares with a coarser tile names that tile's level, in a downward rest
  // normal that decodes to it; the corners name the coarsest tile round them.
  u32 named = 0;
  u32 bad = 0;
  for (u32 v = 0; v < fine.positions.size(); ++v) {
    const i32 i = fine.lattice_i[v];
    const i32 j = fine.lattice_j[v];
    u8 want = 3;
    if ((i == 0 || i == 16) && (j == 0 || j == 16)) {
      want = i == 0 && j == 0 ? 1 : i == 16 && j == 0 ? 1 : i == 16 && j == 16 ? 2 : 3;
    } else if (j == 0) {
      want = 1;
    } else if (i == 16) {
      want = 2;
    }
    bad += fine.drawn_from[v] != want;
    if (want != 3) {
      ++named;
      const Vec3 nrm = fine.normals[v];
      const i32 sixteenths = static_cast<i32>(
          std::lround(static_cast<f64>(std::atan2(nrm.z, nrm.x)) * 8.0 / 3.14159265358979));
      bad += !(nrm.y < -0.5f);
      bad += static_cast<u32>((sixteenths + 16) % 16) != want;
      // A vertex drawn from a coarser level is on that level's lattice.
      const i64 coarse = want == 1 ? 2000 : 1000;
      bad += (static_cast<i64>(i) * 500) % coarse != 0 || (static_cast<i64>(j) * 500) % coarse != 0;
    }
  }
  CHECK(bad == 0);
  // The -z edge's 5 kept vertices (a 4-cell tile's lattice), and the +x edge's 9 (an 8-cell
  // tile's) less the corner they share.
  CHECK(named == 5 + 9 - 1);
}

TEST_CASE("world tiles: a rebuild of what changed draws what a whole build draws") {
  // renderer.md, "What a frame waits for": a rebuild touches the tiles that entered, left or
  // changed level and their neighbours, and nothing else — and must land on exactly the chunks a
  // set built whole round the same camera has, tile for tile, level for level and key for key.
  // A camera flies a curve across 30 tiles in steps of a third of a tile, handing the set the
  // first-fill rule's tiles as changes; at every step the set is compared with one built afresh.
  const TerrainDesc grid = grid_desc();
  TerrainTilesDesc t = small_tiles();
  SUBCASE("the finer tile dropping its edge") {}
  SUBCASE("the coarser tile carrying the seam") { t.seam_coarse_side = 1; }
  TerrainTileSet set;
  std::string error;
  REQUIRE_MESSAGE(set.build(grid, t, k_waves, ground_at(1.0f, 2.0f), nullptr, &error), error);
  Vector<TerrainTile> held;
  terrain_tiles_round(t, ground_at(1.0f, 2.0f), held);
  u32 most_built = 0;
  u32 rebuilds = 0;
  for (u32 step = 1; step <= 90; ++step) {
    const f32 x = 1.0f + static_cast<f32>(step) * t.tile_size / 3.0f;
    const f32 z = 2.0f + 40.0f * std::sin(static_cast<f32>(step) * 0.05f);
    Vector<TerrainTile> next;
    terrain_tiles_round(t, ground_at(x, z), next);
    // The world's events: what entered or changed ring, and what left.
    Vector<TerrainTile> changes;
    for (const TerrainTile& n : next) {
      bool same = false;
      for (const TerrainTile& h : held)
        same = same || (h.x == n.x && h.z == n.z && h.ring == n.ring);
      if (!same) changes.push_back(n);
    }
    for (const TerrainTile& h : held) {
      bool still = false;
      for (const TerrainTile& n : next)
        still = still || (h.x == n.x && h.z == n.z);
      if (!still) changes.push_back(TerrainTile{h.x, h.z, k_tile_gone});
    }
    held = next;
    const bool changed =
        set.change_tiles(std::span<const TerrainTile>(changes.data(), changes.size()));
    CHECK(changed == !changes.empty());
    const TerrainRingLayout target = set.next_layout(ground_at(x, z), set.layout());
    if (target == set.layout()) continue;
    set.prepare(target);
    u32 moved = 0;
    REQUIRE_MESSAGE(set.update(ground_at(x, z), 0.0, target, {}, nullptr, moved, &error), error);
    CHECK(set.changed_only());
    ++rebuilds;
    most_built = std::max(most_built, set.last_built());
    // What it changed is what it says it changed: every added index names a chunk with no slot.
    for (u32 l = 1; l < set.level_count(); ++l) {
      for (const u32 c : set.added(l)) {
        REQUIRE(c < set.chunks(l).size());
        CHECK(set.chunks(l)[c].slot == ~0u);
      }
    }
    TerrainTileSet whole;
    REQUIRE_MESSAGE(whole.build(grid, t, k_waves, ground_at(x, z), nullptr, &error), error);
    u32 drawn = 0;
    u32 differ = 0;
    for (u32 l = 1; l < set.level_count(); ++l) {
      drawn += set.chunks(l).size();
      for (const TerrainChunk& c : whole.chunks(l)) {
        u32 level = 0;
        u32 index = 0;
        if (!set.find(c.i, c.j, level, index) || level != l || set.chunks(l)[index].key != c.key)
          ++differ;
      }
    }
    u32 whole_drawn = 0;
    for (u32 l = 1; l < whole.level_count(); ++l)
      whole_drawn += whole.chunks(l).size();
    CHECK(differ == 0);
    CHECK(drawn == whole_drawn);
    CHECK(set.withheld() == 0);
  }
  MESSAGE(rebuilds << " rebuilds of changes, at most " << most_built << " tiles built in one");
  CHECK(rebuilds > 30);
  // A third of a tile's step changes a band of tiles, never the whole set.
  CHECK(most_built < held.size() / 2);
}

namespace {

// The world's events between two first-fill sets, as `world::DrawnTiles` hands them over: what
// entered or changed ring, then what left.
void ring_events(const Vector<TerrainTile>& held, const Vector<TerrainTile>& next,
                 Vector<TerrainTile>& out) {
  out.clear();
  for (const TerrainTile& n : next) {
    bool same = false;
    for (const TerrainTile& h : held)
      same = same || (h.x == n.x && h.z == n.z && h.ring == n.ring);
    if (!same) out.push_back(n);
  }
  for (const TerrainTile& h : held) {
    bool still = false;
    for (const TerrainTile& n : next)
      still = still || (h.x == n.x && h.z == n.z);
    if (!still) out.push_back(TerrainTile{h.x, h.z, k_tile_gone});
  }
}

}  // namespace

TEST_CASE("world tiles: no hand-over grows a list on the frame's thread") {
  // Roadmap F28 (renderer.md, "The frame loop allocates nothing"): what the frame's thread does
  // with the world's tiles — `change_tiles`, `next_layout`, and `prepare`, which hands the changes
  // to the worker by swapping two lists — allocates nothing from the first hand-over on, whichever
  // list each swap leaves the frame and however many hand-overs come before the worker takes them.
  // The rebuild itself is the worker's (`update`), and is left out of the count. With no reserve,
  // the first change after the first swap grew the list the swap gave the frame (a meadow walk's
  // frame 12, 2026-12-05).
  const TerrainDesc grid = grid_desc();
  const TerrainTilesDesc t = small_tiles();
  TerrainTileSet set;
  std::string error;
  REQUIRE_MESSAGE(set.build(grid, t, k_waves, ground_at(1.0f, 2.0f), nullptr, &error), error);
  Vector<TerrainTile> held;
  terrain_tiles_round(t, ground_at(1.0f, 2.0f), held);
  Vector<TerrainTile> next;
  Vector<TerrainTile> changes;
  u64 allocations = 0;
  u32 handed = 0;
  u32 rebuilds = 0;
  // A walk across 20 tiles in steps of a third of one; the worker takes the changes every third
  // hand-over that changed anything, so the frame's list holds one hand-over's or three, on either
  // side of a swap.
  for (u32 step = 1; step <= 60; ++step) {
    const f32 x = 1.0f + static_cast<f32>(step) * t.tile_size / 3.0f;
    const f32 z = 2.0f + 30.0f * std::sin(static_cast<f32>(step) * 0.07f);
    terrain_tiles_round(t, ground_at(x, z), next);
    ring_events(held, next, changes);
    std::swap(held, next);
    const u64 before = mem::allocations_on_thread();
    const bool changed =
        set.change_tiles(std::span<const TerrainTile>(changes.data(), changes.size()));
    const TerrainRingLayout target = set.next_layout(ground_at(x, z), set.layout());
    const bool take = changed && ++handed % 3 == 0 && !(target == set.layout());
    if (take) set.prepare(target);
    allocations += mem::allocations_on_thread() - before;
    if (!take) continue;
    u32 moved = 0;
    REQUIRE_MESSAGE(set.update(ground_at(x, z), 0.0, target, {}, nullptr, moved, &error), error);
    ++rebuilds;
  }
  MESSAGE(handed << " hand-overs that changed tiles, " << rebuilds << " rebuilds, " << allocations
                 << " allocations on the frame's side");
  CHECK(rebuilds > 5);
  CHECK(allocations == 0);

  // A worker that takes nothing for 200 hand-overs of a camera going back and forth by a third of a
  // tile: the same tiles change ring again and again, past the list's reserve (twice the tiles the
  // ring can hold, under four first fills here), which the list compacts in place, and the rebuild
  // that takes them at last draws what a whole build does. **Its first hand-over is a jump of about
  // 20 tiles** from where the walk ended back to x = 2 m: the one step that names a whole ring
  // entering before a whole ring leaving, so the held map holds both for a moment. That is what
  // holds `held_`'s doubled reserve; keep the jump.
  u64 lagging = 0;
  u64 entries = 0;
  f32 x = 2.0f;
  for (u32 step = 0; step < 200; ++step) {
    x = step % 2 == 0 ? 2.0f + t.tile_size / 3.0f : 2.0f;
    terrain_tiles_round(t, ground_at(x, 5.0f), next);
    ring_events(held, next, changes);
    std::swap(held, next);
    entries += changes.size();
    const u64 before = mem::allocations_on_thread();
    (void)set.change_tiles(std::span<const TerrainTile>(changes.data(), changes.size()));
    lagging += mem::allocations_on_thread() - before;
  }
  MESSAGE(entries << " changes handed over with no rebuild, against a first fill of "
                  << held.size());
  REQUIRE(entries > 4 * static_cast<u64>(held.size()));  // the premise: past the reserve
  CHECK(lagging == 0);
  const TerrainRingLayout target = set.next_layout(ground_at(x, 5.0f), set.layout());
  set.prepare(target);
  u32 moved = 0;
  REQUIRE_MESSAGE(set.update(ground_at(x, 5.0f), 0.0, target, {}, nullptr, moved, &error), error);
  TerrainTileSet whole;
  REQUIRE_MESSAGE(whole.build(grid, t, k_waves, ground_at(x, 5.0f), nullptr, &error), error);
  u32 differ = 0;
  u32 drawn = 0;
  u32 whole_drawn = 0;
  for (u32 l = 1; l < whole.level_count(); ++l) {
    drawn += set.chunks(l).size();
    whole_drawn += whole.chunks(l).size();
    for (const TerrainChunk& c : whole.chunks(l)) {
      u32 level = 0;
      u32 index = 0;
      if (!set.find(c.i, c.j, level, index) || level != l || set.chunks(l)[index].key != c.key)
        ++differ;
    }
  }
  CHECK(differ == 0);
  CHECK(drawn == whole_drawn);

  // The whole set handed over every frame (`set_tiles`, the path `engine-view --terrain-tiles`
  // takes with no world, `MovingGround::follow_tiles`): its scratch map and the held map are
  // reserved at the build too. A walk out across 20 tiles with a rebuild every third change, a
  // jump of 20 tiles back (a whole ring entering before one leaving), then 200 hand-overs back and
  // forth with no rebuild, past the change list's reserve. Every call whose set differs from what
  // is held says so (`said_nothing`). That check does not reach the case the flag in `set_tiles`
  // exists for, a compaction that leaves the list exactly as long as it was: arriving there needs
  // the change list's reserve to the entry, which only the build knows and no public name shows,
  // so no case here holds the flag against the old comparison of lengths (roadmap F28).
  // A set of its own, so that what the hand-overs above grew does not stand in for its reserve.
  TerrainTileSet every;
  REQUIRE_MESSAGE(every.build(grid, t, k_waves, ground_at(2.0f, 5.0f), nullptr, &error), error);
  terrain_tiles_round(t, ground_at(2.0f, 5.0f), held);
  u64 whole_allocations = 0;
  u32 said_nothing = 0;
  u32 whole_rebuilds = 0;
  handed = 0;
  for (u32 step = 1; step <= 261; ++step) {
    x = step <= 60 ? 2.0f + static_cast<f32>(step) * t.tile_size / 3.0f
                   : (step % 2 == 1 ? 2.0f : 2.0f + t.tile_size / 3.0f);
    terrain_tiles_round(t, ground_at(x, 5.0f), next);
    ring_events(held, next, changes);
    std::swap(held, next);
    const u64 before = mem::allocations_on_thread();
    const bool changed = every.set_tiles(std::span<const TerrainTile>(held.data(), held.size()));
    const TerrainRingLayout aim = every.next_layout(ground_at(x, 5.0f), every.layout());
    const bool take = step <= 60 && changed && ++handed % 3 == 0 && !(aim == every.layout());
    if (take) every.prepare(aim);
    whole_allocations += mem::allocations_on_thread() - before;
    if (!changes.empty() && !changed) ++said_nothing;
    if (!take) continue;
    REQUIRE_MESSAGE(every.update(ground_at(x, 5.0f), 0.0, aim, {}, nullptr, moved, &error), error);
    ++whole_rebuilds;
  }
  MESSAGE("the whole set every frame: " << whole_rebuilds << " rebuilds, " << whole_allocations
                                        << " allocations on the frame's side");
  CHECK(whole_rebuilds > 5);
  CHECK(said_nothing == 0);
  CHECK(whole_allocations == 0);
}

TEST_CASE("world tiles: a change list compacts in one pass and allocates nothing") {
  // `compact_tile_changes` at an endless desert's size: 13,000 held tiles, each named twice (a
  // full list of 26,000). Each keeps its first place and its last ring, and the pass allocates
  // nothing with its scratch reserved; its time is measured, not asserted.
  constexpr u32 k_tiles = 13000;
  Vector<TerrainTile> changes;
  changes.reserve(2 * k_tiles);
  for (u32 pass = 0; pass < 2; ++pass) {
    for (u32 i = 0; i < k_tiles; ++i) {
      const TerrainTile tile{static_cast<i32>(i % 128) - 64, static_cast<i32>(i / 128) - 50,
                             static_cast<u8>(pass)};
      changes.push_back(tile);
    }
  }
  HashMap<u64, u32> place;
  place.reserve(2 * k_tiles);
  const u64 before = mem::allocations_on_thread();
  const auto start = std::chrono::steady_clock::now();
  const u32 kept = compact_tile_changes(changes, place);
  const auto end = std::chrono::steady_clock::now();
  const u64 allocations = mem::allocations_on_thread() - before;
  MESSAGE("one pass over " << 2 * k_tiles << " entries: "
                           << std::chrono::duration<f64, std::milli>(end - start).count() << " ms, "
                           << allocations << " allocations");
  CHECK(allocations == 0);
  REQUIRE(kept == k_tiles);
  REQUIRE(changes.size() == k_tiles);
  u32 wrong = 0;
  for (u32 i = 0; i < k_tiles; ++i) {
    const TerrainTile& c = changes[i];
    if (c.x != static_cast<i32>(i % 128) - 64 || c.z != static_cast<i32>(i / 128) - 50 ||
        c.ring != 1)
      ++wrong;
  }
  CHECK(wrong == 0);

  // Interleaved, a tile named three times among others: it keeps its first place and its last
  // ring, and the others keep their order.
  Vector<TerrainTile> mixed;
  mixed.reserve(8);
  mixed.push_back(TerrainTile{1, 1, 0});
  mixed.push_back(TerrainTile{2, 2, 0});
  mixed.push_back(TerrainTile{1, 1, 1});
  mixed.push_back(TerrainTile{3, 3, 1});
  mixed.push_back(TerrainTile{1, 1, k_tile_gone});
  mixed.push_back(TerrainTile{2, 2, 1});
  HashMap<u64, u32> mixed_place;
  mixed_place.reserve(8);
  REQUIRE(compact_tile_changes(mixed, mixed_place) == 3);
  CHECK((mixed[0].x == 1 && mixed[0].z == 1 && mixed[0].ring == k_tile_gone));
  CHECK((mixed[1].x == 2 && mixed[1].z == 2 && mixed[1].ring == 1));
  CHECK((mixed[2].x == 3 && mixed[2].z == 3 && mixed[2].ring == 1));
}

TEST_CASE("world tiles: a set's keys, rebuilds, windows and what it withholds") {
  const TerrainDesc grid = grid_desc();
  const TerrainTilesDesc t = small_tiles();
  TerrainTileSet set;
  std::string error;
  REQUIRE_MESSAGE(set.build(grid, t, k_waves, ground_at(1.0f, 2.0f), nullptr, &error), error);
  REQUIRE(set.valid());
  CHECK(set.level_count() == 4);
  CHECK_FALSE(set.grid_drawn());
  CHECK(set.shares_vertices());
  CHECK(set.cells(1) == 4);
  CHECK(set.cells(3) == 16);
  CHECK(set.lattice(3).spacing_mm == 500);
  // The first layout is the first-fill rule's, every tile drawn at its ring's level.
  Vector<TerrainTile> first;
  terrain_tiles_round(t, ground_at(1.0f, 2.0f), first);
  u32 drawn = 0;
  for (u32 l = 1; l < 4; ++l)
    drawn += set.chunks(l).size();
  CHECK(drawn == first.size());
  CHECK(set.withheld() == 0);
  for (const TerrainTile& tile : first) {
    u32 level = 0;
    u32 index = 0;
    REQUIRE(set.find(tile.x, tile.z, level, index));
    CHECK(level == set.level_of_ring(tile.ring));
    const TerrainChunk& chunk = set.chunks(level)[index];
    CHECK_FALSE(chunk.lod.mesh.clusters.empty());
    CHECK(chunk.slot == ~0u);
    // Its level's window covers it and a point of apron.
    const gfx::TerrainField w = set.field_window(level, set.layout());
    const i32 c = static_cast<i32>(set.cells(level));
    CHECK(w.i0 <= tile.x * c - 1);
    CHECK(w.j0 <= tile.z * c - 1);
    CHECK(w.i0 + static_cast<i32>(w.nx) >= (tile.x + 1) * c + 2);
    CHECK(w.j0 + static_cast<i32>(w.nz) >= (tile.z + 1) * c + 2);
    CHECK(u64{w.nx} * w.nz <= set.field_capacity(level));
  }
  // Every level has room for twice what its ring can hold.
  for (u32 l = 1; l < 4; ++l) {
    CHECK(set.capacity(l).slots >= 2 * set.chunks(l).size());
    CHECK(set.capacity(l).clusters_per_slot > 0);
  }
  // The same set handed over again changes nothing and asks for nothing.
  const TerrainRingLayout shown = set.layout();
  CHECK_FALSE(set.set_tiles(std::span<const TerrainTile>(first.data(), first.size())));
  CHECK(set.next_layout(ground_at(1.0f, 2.0f), shown) == shown);

  // One tile moves out a ring (its level changes) — it and every tile whose mesh depends on it are
  // rebuilt, and nothing else.
  Vector<TerrainTile> next = first;
  u32 moved_tile = ~0u;
  for (u32 k = 0; k < next.size(); ++k) {
    if (next[k].ring == 1 && next[k].x == 1 && next[k].z == -1) moved_tile = k;
  }
  REQUIRE(moved_tile != ~0u);
  next[moved_tile].ring = 2;
  CHECK(set.set_tiles(std::span<const TerrainTile>(next.data(), next.size())));
  const TerrainRingLayout target = set.next_layout(ground_at(1.0f, 2.0f), shown);
  CHECK(target.generation == shown.generation + 1);
  set.prepare(target);
  u32 moved = 0;
  REQUIRE(set.update(ground_at(1.0f, 2.0f), 0.0, target, {}, nullptr, moved, &error));
  CHECK(set.layout() == target);
  CHECK((moved & (1u << set.level_of_ring(1))) != 0);
  CHECK((moved & (1u << set.level_of_ring(2))) != 0);
  // The tile itself, and at most its eight neighbours, were built again.
  CHECK(set.last_built() >= 1);
  CHECK(set.last_built() <= 9);
  CHECK(set.last_kept() + set.last_built() == first.size());

  // A tile far outside every window (a deactivation a world's budget deferred) is withheld, and
  // the window moves to the camera when it has gone past its margin.
  next.push_back(TerrainTile{400, 400, 2});
  CHECK(set.set_tiles(std::span<const TerrainTile>(next.data(), next.size())));
  const TerrainRingLayout far = set.next_layout(ground_at(1.0f, 2.0f), set.layout());
  set.prepare(far);
  REQUIRE(set.update(ground_at(1.0f, 2.0f), 0.0, far, {}, nullptr, moved, &error));
  CHECK(set.withheld() >= 1);
  u32 level = 0;
  u32 index = 0;
  CHECK_FALSE(set.find(400, 400, level, index));
  const TerrainRingLayout moved_on =
      set.next_layout(ground_at(1.0f + 5.0f * 8.0f, 2.0f), set.layout());
  CHECK(moved_on.cx[3] != set.layout().cx[3]);
}

// ---- the far levels (renderer.md, "Ground to the horizon") -------------------------------------

namespace {

// The small world with three far levels past it: the first at twice the outermost ring's 2 m, four
// cells a far tile — 16 m tiles of two world tiles a side, 32 m and 64 m after it.
TerrainTilesDesc small_far_tiles() {
  TerrainTilesDesc t = small_tiles();
  t.far_levels = 3;
  t.far_cells = 4;
  t.far_ratio = 2;
  return t;
}

// What every drawn chunk's mesh makes together, rings' and far levels' alike, each built from the
// spec the set derives for it: the keys that differ from the ones its chunks were built with,
// twice the area its triangles cover and those that face down, and its boundary — every edge a
// mesh's triangles use once — counted over all the meshes. An edge inside the ground is two meshes'
// (a seam with no T-junction: both sides have the same vertices along it), the outermost square's
// border one mesh's.
struct Tiling {
  u32 chunks = 0;
  u32 bad_keys = 0;
  i64 area2 = 0;
  i64 flipped = 0;
  u32 inner_edges = 0;
  u32 unmatched = 0;  // an inner edge not exactly two meshes'
  u32 border_bad = 0;
  // Points two meshes share that they would draw from two levels, and the edges that carry fans.
  u32 names_differ = 0;
  u32 fanned_edges = 0;
  u32 far_fans = 0;  // of those, a far tile's or a ring tile's towards one: none, ever
  u32 most_pieces = 0;
  i64 lo_x = 0, hi_x = 0, lo_z = 0, hi_z = 0;
};

Tiling tiling(const TerrainTileSet& set) {
  Tiling out;
  std::map<Segment, i32> count;
  std::map<Point, u8> named;
  for (u32 l = 1; l < set.level_count(); ++l) {
    for (u32 c = 0; c < set.chunks(l).size(); ++c) {
      TerrainTileMeshSpec spec;
      REQUIRE(set.chunk_spec(l, c, spec));
      ++out.chunks;
      out.bad_keys += terrain_tile_key(spec) != set.chunks(l)[c].key;
      const u32 a = spec.cells + 3;
      Vector<f32> h(static_cast<usize>(a) * a);
      REQUIRE(k_waves.filtered(
          0.0, spec.spacing_mm, set.lattice(l).filter_mm, spec.x * static_cast<i32>(spec.cells) - 1,
          spec.z * static_cast<i32>(spec.cells) - 1, a, a, std::span<f32>(h.data(), h.size())));
      Vector<f32> fans;
      REQUIRE(terrain_fan_heights(spec, k_waves, 0.0, fans));
      for (u32 e = 0; e < 4; ++e) {
        const TerrainTileFan fan = terrain_tile_fan(spec, e);
        out.fanned_edges += fan.level != 0 ? 1u : 0u;
        out.far_fans += fan.level != 0 && (set.is_far(l) || set.is_far(fan.level)) ? 1u : 0u;
        out.most_pieces = std::max(out.most_pieces, fan.pieces);
      }
      TerrainTileMesh mesh;
      build_terrain_tile_mesh(spec, std::span<const f32>(h.data(), h.size()), mesh,
                              std::span<const f32>(fans.data(), fans.size()));
      for (u32 v = 0; v < mesh.positions.size(); ++v) {
        if (mesh.locked[v] == 0) continue;
        const auto at = named.emplace(point_of(mesh, v, spec.spacing_mm), mesh.drawn_from[v]);
        out.names_differ += !at.second && at.first->second != mesh.drawn_from[v] ? 1u : 0u;
      }
      i64 flipped = 0;
      out.area2 += twice_area(mesh, spec.spacing_mm, flipped);
      out.flipped += flipped;
      if (flipped != 0 && out.flipped == flipped) {
        MESSAGE("flipped: level " << l << " tile " << spec.x << "," << spec.z << " cells "
                                  << spec.cells << " hole " << spec.hole_mask << " edges "
                                  << int{spec.neighbours.edge[0]} << int{spec.neighbours.edge[1]}
                                  << int{spec.neighbours.edge[2]} << int{spec.neighbours.edge[3]}
                                  << " corners " << int{spec.neighbours.corner[0]}
                                  << int{spec.neighbours.corner[1]}
                                  << int{spec.neighbours.corner[2]}
                                  << int{spec.neighbours.corner[3]} << " count " << flipped);
      }
      for (const Segment& s : boundary_of(mesh, spec.spacing_mm))
        ++count[s];
    }
  }
  const TerrainRingLayout layout = set.layout();
  const u32 coarsest = set.far_count() > 0 ? 1u : set.level_count() - 1;
  out.lo_x = layout.cx[coarsest] - layout.half[coarsest];
  out.hi_x = layout.cx[coarsest] + layout.half[coarsest];
  out.lo_z = layout.cz[coarsest] - layout.half[coarsest];
  out.hi_z = layout.cz[coarsest] + layout.half[coarsest];
  for (const auto& [seg, n] : count) {
    const auto on_x = [&](i64 v) { return seg.first.first == v && seg.second.first == v; };
    const auto on_z = [&](i64 v) { return seg.first.second == v && seg.second.second == v; };
    const bool border = on_x(out.lo_x) || on_x(out.hi_x) || on_z(out.lo_z) || on_z(out.hi_z);
    if (border) {
      out.border_bad += n != 1;
    } else {
      ++out.inner_edges;
      out.unmatched += n != 2;
    }
  }
  return out;
}

void check_tiling(const TerrainTileSet& set, const char* where) {
  const Tiling t = tiling(set);
  CAPTURE(where);
  CHECK(t.chunks > 0);
  CHECK(t.bad_keys == 0);
  CHECK(t.flipped == 0);
  CHECK(t.unmatched == 0);
  CHECK(t.border_bad == 0);
  // A far level's border is the ring tile's to drop, whichever side carries between two rings.
  CHECK(t.far_fans == 0);
  // The coarsest far level's square, covered once: every tile the rings draw and every far tile.
  const i64 side = t.hi_x - t.lo_x;
  CHECK(t.area2 == 2 * side * side);
}

// `round`, and ring `ring` holding every tile of the square of tiles `lo` to `hi` a side that no
// finer ring holds: a world that let none of them go.
Vector<TerrainTile> crowded_ring(const Vector<TerrainTile>& round, u8 ring, i32 lo, i32 hi) {
  Vector<TerrainTile> out;
  for (const TerrainTile& r : round) {
    const bool inside = r.x >= lo && r.x <= hi && r.z >= lo && r.z <= hi;
    if (!inside || r.ring < ring) out.push_back(r);
  }
  for (i32 x = lo; x <= hi; ++x) {
    for (i32 z = lo; z <= hi; ++z) {
      bool finer = false;
      for (const TerrainTile& r : round)
        finer = finer || (r.x == x && r.z == z && r.ring < ring);
      if (!finer) out.push_back(TerrainTile{x, z, ring});
    }
  }
  return out;
}

// The world's tiles handed over whole to a camera that stands still, and the rebuild they ask for.
void hand_over(TerrainTileSet& set, const Vector<TerrainTile>& tiles, WorldPos camera) {
  REQUIRE(set.set_tiles(std::span<const TerrainTile>(tiles.data(), tiles.size())));
  const TerrainRingLayout target = set.next_layout(camera, set.layout());
  set.prepare(target);
  u32 moved = 0;
  std::string error;
  REQUIRE_MESSAGE(set.update(camera, 0.0, target, {}, nullptr, moved, &error), error);
}

// Every edge between a tile of `held` the set does not draw and a ring's tile it does: the drawn
// tile must have been built (its chunk's key, not only the spec derived now) with the far level
// that draws the other's ground named along that edge.
struct WithheldEdges {
  u32 withheld = 0;
  u32 edges = 0;
  u32 wrong = 0;
};
WithheldEdges withheld_edges(const TerrainTileSet& set, const Vector<TerrainTile>& held) {
  // The drawn tile from the withheld one, for each of its edges -x, +x, -z, +z the two share.
  const i32 dx[4] = {1, -1, 0, 0};
  const i32 dz[4] = {0, 0, 1, -1};
  WithheldEdges out;
  for (const TerrainTile& n : held) {
    u32 level = 0;
    u32 index = 0;
    if (set.find(n.x, n.z, level, index)) continue;
    ++out.withheld;
    const u8 far = set.far_level_at(set.layout(), n.x, n.z);
    REQUIRE(far != 0);
    for (u32 e = 0; e < 4; ++e) {
      if (!set.find(n.x + dx[e], n.z + dz[e], level, index)) continue;
      ++out.edges;
      TerrainTileMeshSpec spec;
      REQUIRE(set.chunk_spec(level, index, spec));
      const bool named = spec.neighbours.edge[e] == far;
      out.wrong += !named || terrain_tile_key(spec) != set.chunks(level)[index].key ? 1u : 0u;
    }
  }
  return out;
}

// The chunks of `a` that `b` does not draw at the same level, in the same place and under the same
// key, and how far apart the levels' counts are: 0 when the two draw the same.
u32 drawn_apart(const TerrainTileSet& a, const TerrainTileSet& b) {
  REQUIRE(a.level_count() == b.level_count());
  u32 apart = 0;
  for (u32 l = 1; l < a.level_count(); ++l) {
    for (const TerrainChunk& c : a.chunks(l)) {
      bool same = false;
      for (const TerrainChunk& d : b.chunks(l))
        same = same || (c.i == d.i && c.j == d.j && c.key == d.key);
      apart += same ? 0u : 1u;
    }
    apart += std::max(a.chunks(l).size(), b.chunks(l).size()) -
             std::min(a.chunks(l).size(), b.chunks(l).size());
  }
  return apart;
}

}  // namespace

// **Past a level's budget the ground stays seamed** (roadmap R442; renderer.md, "Slots and room").
// A ring holding more than half its level's slots has its farthest tiles withheld by the whole
// rebuild, and the far level draws their ground. The kept tiles beside them were keyed before the
// budget until 2026-12-22, so they kept their own spacing along the far level's. `check_tiling`
// builds its meshes from the specs derived **now**, so what it says of that fault is its keys: with
// every chunk's key the derived spec's, the seams it finds whole are the seams of what is drawn.
TEST_CASE("world tiles: past a level's budget a kept tile is seamed to the far level beside it") {
  const TerrainDesc grid = grid_desc();
  const TerrainTilesDesc t = small_far_tiles();
  const WorldPos camera = ground_at(1.0f, 2.0f);
  Vector<TerrainTile> round;
  terrain_tiles_round(t, camera, round);
  Vector<TerrainTile> crowd;
  SUBCASE("the outermost ring") { crowd = crowded_ring(round, 2, -9, 9); }
  // Its withheld tiles have the outermost ring's beside them too, where a far level now stands
  // between two rings.
  SUBCASE("the ring inside it") { crowd = crowded_ring(round, 1, -4, 4); }
  TerrainTileSet set;
  std::string error;
  REQUIRE_MESSAGE(set.build(grid, t, k_waves, camera, nullptr, &error), error);

  hand_over(set, crowd, camera);
  REQUIRE_FALSE(set.changed_only());  // the premise: the whole rebuild, and tiles withheld
  const WithheldEdges past = withheld_edges(set, crowd);
  MESSAGE(crowd.size() << " tiles held, " << past.withheld << " withheld, " << past.edges
                       << " edges beside a tile drawn");
  REQUIRE(past.withheld > 0);
  REQUIRE(past.edges > 0);
  CHECK(set.withheld() == past.withheld);
  CHECK(past.wrong == 0);
  check_tiling(set, "past the budget");

  // **The two rebuilds are one rule**: a set that was only ever handed the tiles kept, by a rebuild
  // of what changed, draws the same chunks under the same keys, the far levels' too.
  Vector<TerrainTile> kept;
  for (const TerrainTile& c : crowd) {
    u32 level = 0;
    u32 index = 0;
    if (set.find(c.x, c.z, level, index)) kept.push_back(c);
  }
  TerrainTileSet changes;
  REQUIRE_MESSAGE(changes.build(grid, t, k_waves, camera, nullptr, &error), error);
  hand_over(changes, kept, camera);
  REQUIRE(changes.changed_only());
  CHECK(changes.withheld() == 0);
  CHECK(drawn_apart(set, changes) == 0);

  // The world lets the withheld tiles go. None was drawn, so nothing is asked again and nothing
  // built: a wrong edge would stand here.
  hand_over(set, kept, camera);
  REQUIRE(set.changed_only());
  CHECK(set.last_built() == 0);
  CHECK(set.withheld() == 0);
  CHECK(drawn_apart(set, changes) == 0);
  check_tiling(set, "the withheld tiles let go");

  // And the rest: what a set built afresh draws.
  hand_over(set, round, camera);
  CHECK(set.changed_only());
  TerrainTileSet whole;
  REQUIRE_MESSAGE(whole.build(grid, t, k_waves, camera, nullptr, &error), error);
  CHECK(drawn_apart(set, whole) == 0);
}

TEST_CASE("world tiles: derive far spacing from measured error at every level's start") {
  const TerrainTilesDesc original = small_far_tiles();
  // A measured linear envelope. The first start is 34.8 m; 1 px at proj_scale 1000
  // admits 0.0348 m, hence 4 m spacing at 0.02 m, and rejects 8 m at 0.04 m.
  const TerrainFarError measured[] = {{2000, 0.01}, {4000, 0.02}, {8000, 0.04}, {16000, 0.08}};
  std::string error;
  TerrainTilesDesc t = original;
  REQUIRE_MESSAGE(derive_terrain_far(t, measured, 1.0, 1000.0, 0, &error), error);
  CHECK(t.far_ratio == 2);
  CHECK(t.far_levels == 3);
  CHECK(terrain_far_start_m(t, 1) == doctest::Approx(34.8));
  CHECK(terrain_far_start_m(t, 2) == 128.0);
  CHECK(terrain_far_start_m(t, 3) == 256.0);
  CHECK(terrain_far_level(t, 3).spacing == 16000);
  t = original;
  REQUIRE(derive_terrain_far(t, measured, 2.0, 1000.0));
  CHECK(t.far_ratio == 4);
  CHECK(t.far_levels == 2);
  t = original;
  REQUIRE(derive_terrain_far(t, measured, 0.5, 1000.0));
  CHECK(t.far_ratio == 1);
  CHECK(t.far_levels == 4);
  CHECK(terrain_far_level(t, 1).spacing == 2000);
  CHECK(terrain_far_reach_m(t) >= terrain_far_reach_m(original));
  // Exercise the existing tiling proof with equal-spacing filtered far ground too.
  const TerrainDesc grid = grid_desc();  // the set keeps its address
  TerrainTileSet set;
  REQUIRE_MESSAGE(set.build(grid, t, k_waves, ground_at(1.0f, 2.0f), nullptr, &error), error);
  check_tiling(set, "derived ratio one");
  t = original;
  REQUIRE(derive_terrain_far(t, {}, 0.0, 0.0));
  CHECK(std::memcmp(&t, &original, sizeof(t)) == 0);
  REQUIRE(derive_terrain_far(t, {}, 0.00001, 0.0, 4));  // override needs no table or projection
  CHECK(t.far_ratio == 4);
  CHECK(t.far_levels == original.far_levels);
  t = original;
  CHECK_FALSE(derive_terrain_far(t, {}, 1.0, 1000.0, 0, &error));
  CHECK(std::memcmp(&t, &original, sizeof(t)) == 0);
  CHECK_FALSE(derive_terrain_far(t, measured, -1.0, 1000.0));
  CHECK_FALSE(derive_terrain_far(t, measured, 1.0, 0.0));
  // A coarse level may fail even when the finest fits: no extrapolation from the first entry.
  const TerrainFarError coarse_bad[] = {{2000, 0.01}, {4000, 0.02}, {8000, 0.04}, {16000, 100.0}};
  CHECK_FALSE(derive_terrain_far(t, coarse_bad, 1.0, 1000.0));
}

TEST_CASE("world tiles: a derived chain cannot exceed the sixteen-level layout") {
  TerrainTilesDesc t = small_far_tiles();
  t.far_levels = k_max_far_levels;
  const TerrainTilesDesc original = t;
  TerrainFarError measured[10];
  for (u32 k = 0; k < 10; ++k)
    measured[k] = {i64{2000} << k, 0.01 * static_cast<f64>(u32{1} << k)};
  std::string error;
  CHECK_FALSE(derive_terrain_far(t, measured, 0.5, 1000.0, 0, &error));
  CHECK(error.find("sixteen-level layout") != std::string::npos);
  CHECK(error.find("eight far levels") != std::string::npos);
  CHECK(std::memcmp(&t, &original, sizeof(t)) == 0);
  RenderSettings settings;
  settings.terrain_far_error_px = 1.0f;
  CHECK_FALSE(terrain_far_settings(t, settings, 1440, radians(55.0f), &error));
  CHECK(error.find("no height-range mip") != std::string::npos);
  settings.terrain_far_error_per_m = 0.71f;
  CHECK_FALSE(terrain_far_settings(t, settings, 1440, radians(55.0f), &error));
  settings.terrain_far_ratio = 1;
  REQUIRE(terrain_far_settings(t, settings, 1440, radians(55.0f), &error));
  CHECK(t.far_ratio == 1);
}

TEST_CASE("world tiles: the forest envelope refuses one and two pixels and preserves reach") {
  TerrainTilesDesc original;
  original.tile_size = 64.0f;
  original.ring_count = 4;
  original.far_levels = 6;
  const f32 radii[] = {0.75f, 3.0f, 10.0f, 20.0f};
  for (u32 r = 0; r < 4; ++r) {
    original.radius[r] = radii[r];
    original.cells[r] = 128u >> r;
  }
  CHECK(terrain_far_start_m(original, 1) == doctest::Approx(1040.0));
  CHECK(terrain_far_reach_m(original) == 65536.0);
  for (const u32 height : {1440u, 2160u}) {
    RenderSettings settings;
    settings.terrain_far_error_per_m = 0.75f;
    std::string error;
    for (const f32 px : {1.0f, 2.0f}) {
      TerrainTilesDesc t = original;
      settings.terrain_far_error_px = px;
      CHECK_FALSE(terrain_far_settings(t, settings, height, radians(55.0f), &error));
      CHECK(error.find("no legal far spacing") != std::string::npos);
      CHECK(t.far_ratio == original.far_ratio);
      CHECK(t.far_levels == original.far_levels);
    }
    TerrainTilesDesc t = original;
    settings.terrain_far_error_px = 8.0f;
    REQUIRE_MESSAGE(terrain_far_settings(t, settings, height, radians(55.0f), &error), error);
    CHECK(t.far_ratio == 1);
    CHECK(t.far_levels == 7);
    CHECK(terrain_far_level(t, 1).spacing == 4000);
    CHECK(terrain_far_level(t, 7).spacing == 256000);
    CHECK(terrain_far_reach_m(t) >= terrain_far_reach_m(original));
    settings.terrain_far_error_px = 16.0f;
    t = original;
    REQUIRE(terrain_far_settings(t, settings, height, radians(55.0f)));
    CHECK(t.far_ratio == 2);
    CHECK(t.far_levels == 7);
    CHECK(terrain_far_level(t, 7).spacing == 512000);
    CHECK(terrain_far_reach_m(t) >= terrain_far_reach_m(original));
  }
}

TEST_CASE("world tiles: the far levels tile the ground to their outermost square, seamed") {
  const TerrainDesc grid = grid_desc();
  TerrainTilesDesc t = small_far_tiles();
  // Both ways to meet the rings, and both sides of a seam between two rings, the whole case for
  // each of the four.
  SUBCASE("a far tile with the rings' tiles cut out of it") {}
  SUBCASE("a far tile whole or not at all") {
    t.far_whole_tiles = 1;
    REQUIRE(terrain_whole_far_tiles(t));
  }
  SUBCASE("a cut far tile, and the coarser ring's tile carrying the seam") {
    t.seam_coarse_side = 1;
  }
  SUBCASE("a whole far tile, and the coarser ring's tile carrying the seam") {
    t.far_whole_tiles = 1;
    t.seam_coarse_side = 1;
    REQUIRE(terrain_whole_far_tiles(t));
  }
  std::string error;
  REQUIRE_MESSAGE(validate_terrain_tiles(t, &error), error);
  // The far levels' arithmetic: twice the spacing, the tile and the reach each, the first square
  // holding every tile the rings can hold from wherever its centre may be.
  const TerrainFarLevel f1 = terrain_far_level(t, 1);
  const TerrainFarLevel f2 = terrain_far_level(t, 2);
  const TerrainFarLevel f3 = terrain_far_level(t, 3);
  CHECK(f1.spacing == 4000);
  CHECK(f1.tile == 16000);
  CHECK(f1.snap == 32000);
  CHECK(f2.spacing == 8000);
  CHECK(f3.tile == 64000);
  CHECK(f2.half == 2 * f1.half);
  CHECK(f3.half == 4 * f1.half);
  CHECK(f1.half % f1.snap == 0);
  CHECK(f1.half >= 6 * f1.snap);
  const f64 rings_reach = (6.0 * 1.15 + 1.75) * 8.0;
  CHECK(static_cast<f64>(f1.half - f1.margin - f1.snap / 2) / 1000.0 >= rings_reach);
  CHECK(terrain_far_reach_m(t) ==
        doctest::Approx(static_cast<f64>(f3.half - f3.margin - f3.snap / 2) / 1000.0));
  {
    TerrainTilesDesc bad = t;
    bad.far_ratio = 0;
    CHECK_FALSE(validate_terrain_tiles(bad, &error));
    bad = t;
    bad.far_cells = 3;  // a 12 m far tile is not whole 8 m world tiles
    CHECK_FALSE(validate_terrain_tiles(bad, &error));
    bad = t;
    bad.far_levels = k_max_far_levels + 1;
    CHECK_FALSE(validate_terrain_tiles(bad, &error));
  }

  TerrainTileSet set;
  REQUIRE_MESSAGE(set.build(grid, t, k_waves, ground_at(1.0f, 2.0f), nullptr, &error), error);
  CHECK(set.level_count() == 7);
  CHECK(set.far_count() == 3);
  CHECK(set.is_far(1));
  CHECK(set.is_far(3));
  CHECK_FALSE(set.is_far(4));
  CHECK(set.level_of_ring(2) == 4);  // the outermost ring, past the far levels
  CHECK(set.level_of_ring(0) == 6);
  CHECK(set.lattice(3).spacing_mm == 4000);
  CHECK(set.lattice(3).filter_mm == 4000);  // a far level's heights are filtered to its spacing
  CHECK(set.lattice(4).filter_mm == 0);     // a ring's are the ground's own
  CHECK(set.withheld() == 0);
  CHECK((set.held_back() > 0) == (t.far_whole_tiles != 0));
  for (u32 l = 1; l <= 3; ++l) {
    CHECK(set.capacity(l).slots >= 2 * set.chunks(l).size());
    CHECK(set.field_capacity(l) >=
          u64{set.field_window(l, set.layout()).nx} * set.field_window(l, set.layout()).nz);
  }
  check_tiling(set, "the first layout");
  // A ring's tile beside the first far level collapses its edge onto that level's lattice and
  // names it: the ring tiles keep every vertex they had along each other.
  const Tiling first = tiling(set);
  MESSAGE(first.chunks << " chunks, " << first.inner_edges << " inner edges, "
                       << first.fanned_edges << " edges with fans");
  // Every point two tiles share is drawn from one level by both, whichever side carries the seam.
  CHECK(first.names_differ == 0);
  CHECK((first.fanned_edges > 0) == (t.seam_coarse_side != 0));

  // **Flying 300 m east and 120 m north**, the rings handed over by the first-fill rule a step at
  // a time and every far square following by its margin: after every rebuild the ground is
  // still covered once and seamed, and the far levels' windows moved.
  Vector<TerrainTile> round;
  f32 x = 1.0f;
  f32 z = 2.0f;
  u32 far_moves = 0;
  for (u32 k = 0; k < 110; ++k) {
    x += 2.7f;
    z += 1.1f;
    terrain_tiles_round(t, ground_at(x, z), round);
    set.set_tiles(std::span<const TerrainTile>(round.data(), round.size()));
    const TerrainRingLayout target = set.next_layout(ground_at(x, z), set.layout());
    for (u32 l = 1; l <= 3; ++l)
      far_moves += target.cx[l] != set.layout().cx[l] || target.cz[l] != set.layout().cz[l];
    set.prepare(target);
    u32 moved = 0;
    REQUIRE_MESSAGE(set.update(ground_at(x, z), 0.0, target, {}, nullptr, moved, &error), error);
    if (k % 11 == 10) check_tiling(set, "in flight");
  }
  CHECK(far_moves >= 4);
  CHECK(set.withheld() == 0);
  check_tiling(set, "after the flight");
  CHECK(tiling(set).names_differ == 0);

  // **Fifty kilometres out**: the same arithmetic, the same seams.
  TerrainTileSet out;
  REQUIRE_MESSAGE(out.build(grid, t, k_waves, ground_at(50'000.0f, -50'000.0f), nullptr, &error),
                  error);
  check_tiling(out, "50 km out");
}

namespace {

// The farthest corner of any tile `set` draws from (x, z), metres along the ground.
f64 farthest_corner_m(const TerrainTileSet& set, f64 x, f64 z) {
  f64 worst = 0.0;
  u32 tiles = 0;
  for (u32 l = 1; l < set.level_count(); ++l) {
    for (u32 c = 0; c < set.chunks(l).size(); ++c) {
      TerrainTileMeshSpec spec;
      REQUIRE(set.chunk_spec(l, c, spec));
      const i64 side = spec.spacing_mm * static_cast<i64>(spec.cells);
      for (u32 k = 0; k < 4; ++k) {
        const f64 cx = static_cast<f64>((spec.x + static_cast<i64>(k & 1u)) * side) / 1000.0;
        const f64 cz = static_cast<f64>((spec.z + static_cast<i64>(k >> 1u)) * side) / 1000.0;
        worst = std::max(worst, std::hypot(cx - x, cz - z));
      }
      ++tiles;
    }
  }
  REQUIRE(tiles > 0);
  return worst;
}

// `renderer.shadow.sweep_ground` back at its default however a case leaves.
struct RestoreSweepGround {
  ~RestoreSweepGround() {
    if (tunables::Tunable* t = tunables::find("renderer.shadow.sweep_ground")) t->reset();
  }
};

}  // namespace

// **How far the sun's sweep must reach** (R436): `terrain_extent_m` holds every tile that is drawn,
// ring's and far level's, wherever a flight takes the camera in its windows, and is not a number so
// large that it says nothing. And the reach a GPU scene takes from it: none with the switch off.
TEST_CASE("world tiles: the ground's extent holds every tile drawn, and is the sweep's reach") {
  std::string error;
  for (const bool with_far : {false, true}) {
    CAPTURE(with_far);
    const TerrainTilesDesc t = with_far ? small_far_tiles() : small_tiles();
    const f64 extent = terrain_extent_m(t);
    CHECK(extent > terrain_far_reach_m(t));
    const TerrainDesc grid = grid_desc();  // the set keeps its address
    TerrainTileSet set;
    REQUIRE_MESSAGE(set.build(grid, t, k_waves, ground_at(1.0f, 2.0f), nullptr, &error), error);
    f64 worst = farthest_corner_m(set, 1.0, 2.0);
    Vector<TerrainTile> round;
    f32 x = 1.0f;
    f32 z = 2.0f;
    for (u32 k = 0; k < 60; ++k) {
      x += 2.7f;
      z += 1.1f;
      terrain_tiles_round(t, ground_at(x, z), round);
      set.set_tiles(std::span<const TerrainTile>(round.data(), round.size()));
      const TerrainRingLayout target = set.next_layout(ground_at(x, z), set.layout());
      set.prepare(target);
      u32 moved = 0;
      REQUIRE_MESSAGE(set.update(ground_at(x, z), 0.0, target, {}, nullptr, moved, &error), error);
      worst = std::max(worst, farthest_corner_m(set, static_cast<f64>(x), static_cast<f64>(z)));
    }
    MESSAGE(std::string(with_far ? "with far levels" : "rings alone")
            << ": the farthest corner drawn " << worst << " m from the camera, the extent "
            << extent << " m");
    CHECK(worst <= extent);
    CHECK(extent <= 2.0 * worst);

    const TerrainLevelSet& levels = set;
    CHECK(levels.extent_m() == extent);
    const WorldDesc world{};
    CHECK(swept_ground_m(&levels, true, world) == 0.0f);  // the default
    RestoreSweepGround restore;
    REQUIRE(tunables::apply_overrides("renderer.shadow.sweep_ground=1"));
    CHECK(swept_ground_m(&levels, false, world) == static_cast<f32>(extent));
    CHECK(swept_ground_m(nullptr, false, world) == 0.0f);
    // A tail's own ground is its world's rings, drawn from tiles or not.
    const f64 tail = terrain_extent_m(terrain_tiles_desc(world));
    CHECK(tail > 0.0);
    CHECK(swept_ground_m(nullptr, true, world) == static_cast<f32>(tail));
    CHECK(swept_ground_m(&levels, true, world) == static_cast<f32>(std::max(tail, extent)));
  }
}

namespace {

// A polygon hole, world metres, its corners in order.
scene::TerrainHole polygon_hole(std::initializer_list<std::pair<f64, f64>> corners) {
  scene::TerrainHole hole;
  for (const auto& [x, z] : corners)
    hole.polygon.push_back(WorldPos{x, 0.0, z});
  return hole;
}

// A chunk's square, grown by a millimetre a side, as a hole: every cell of the tile inside it.
scene::TerrainHole grown_square(const TerrainTileSet& set, u32 level, const TerrainChunk& chunk) {
  const f64 side =
      static_cast<f64>(set.cells(level)) * static_cast<f64>(set.lattice(level).spacing_mm) / 1000.0;
  const f64 x0 = static_cast<f64>(chunk.corner_x_mm) / 1000.0 - 0.001;
  const f64 z0 = static_cast<f64>(chunk.corner_z_mm) / 1000.0 - 0.001;
  return polygon_hole({{x0, z0},
                       {x0 + side + 0.002, z0},
                       {x0 + side + 0.002, z0 + side + 0.002},
                       {x0, z0 + side + 0.002}});
}

// The chunks drawn as nothing, counted from the chunks themselves (`grid_vertices` 0).
u32 recount_empty(const TerrainTileSet& set) {
  u32 n = 0;
  for (u32 l = 1; l < set.level_count(); ++l) {
    for (const TerrainChunk& chunk : set.chunks(l))
      n += chunk.grid_vertices == 0 ? 1u : 0u;
  }
  return n;
}

// The hole cells of a chunk's own square at its level's spacing.
u32 hole_cells_of(const TerrainDesc& desc, const TerrainTileMeshSpec& spec) {
  u32 cells = 0;
  desc.holes.window_hash(spec.spacing_mm, static_cast<i64>(spec.x) * spec.cells,
                         static_cast<i64>(spec.z) * spec.cells, spec.cells, spec.cells, &cells);
  return cells;
}

}  // namespace

// W189: a tile every cell of which is a hole has no triangles and so no cluster LOD. It is held,
// keyed and indexed as any tile (its neighbours keep their keys, the far masks still count it) and
// draws nothing; until W189 its LOD was asked of an empty mesh and the load stopped with "has its
// heights, and its cluster LOD could not be made".
TEST_CASE("world tiles: a tile the holes empty is held, keyed and drawn as nothing") {
  const TerrainTilesDesc t = small_far_tiles();
  const TerrainDesc grid = grid_desc();
  std::string error;
  TerrainTileSet plain;
  REQUIRE_MESSAGE(plain.build(grid, t, k_waves, ground_at(1.0f, 2.0f), nullptr, &error), error);
  REQUIRE(plain.far_count() == 3);
  CHECK(plain.empty_tiles() == 0);
  // Three tiles to empty: the world tile (0, 0), on the finest ring; the first tile of the finest
  // far level the rings draw nothing of; and the first tile of the coarsest far level outside the
  // next finer one's square, so no finer far tile lies under it.
  const u32 ring0 = plain.level_of_ring(0);
  u32 world_level = 0, world_index = 0;
  REQUIRE(plain.find(0, 0, world_level, world_index));
  CHECK(world_level == ring0);
  const u32 finest_far = plain.far_count();
  u32 far_index = ~0u;
  for (u32 c = 0; c < plain.chunks(finest_far).size() && far_index == ~0u; ++c) {
    TerrainTileMeshSpec spec;
    REQUIRE(plain.chunk_spec(finest_far, c, spec));
    if (spec.hole_mask == 0) far_index = c;
  }
  REQUIRE(far_index != ~0u);
  const TerrainRingLayout layout = plain.layout();
  u32 coarse_index = ~0u;
  const i64 coarse_side = static_cast<i64>(plain.cells(1)) * plain.lattice(1).spacing_mm;
  for (u32 c = 0; c < plain.chunks(1).size() && coarse_index == ~0u; ++c) {
    const TerrainChunk& chunk = plain.chunks(1)[c];
    const bool outside = chunk.corner_x_mm + coarse_side <= layout.cx[2] - layout.half[2] ||
                         chunk.corner_x_mm >= layout.cx[2] + layout.half[2] ||
                         chunk.corner_z_mm + coarse_side <= layout.cz[2] - layout.half[2] ||
                         chunk.corner_z_mm >= layout.cz[2] + layout.half[2];
    if (outside) coarse_index = c;
  }
  REQUIRE(coarse_index != ~0u);
  // And a fourth hole, on the world tile (-1, 0): its square less the cell at its corner by the
  // origin, which leaves that cell and at most the three that share its inner corner — the partial
  // case at its smallest.
  u32 l_level = 0, l_index = 0;
  REQUIRE(plain.find(-1, 0, l_level, l_index));
  const TerrainChunk& l_chunk = plain.chunks(l_level)[l_index];
  const f64 cell = static_cast<f64>(plain.lattice(l_level).spacing_mm) / 1000.0;
  const f64 lx0 = static_cast<f64>(l_chunk.corner_x_mm) / 1000.0 - 0.001;
  const f64 lz0 = static_cast<f64>(l_chunk.corner_z_mm) / 1000.0 - 0.001;
  const f64 lx1 = lx0 + 8.002;
  const f64 lz1 = lz0 + 8.002;
  const scene::TerrainHole regions[] = {
      grown_square(plain, world_level, plain.chunks(world_level)[world_index]),
      grown_square(plain, finest_far, plain.chunks(finest_far)[far_index]),
      grown_square(plain, 1, plain.chunks(1)[coarse_index]),
      polygon_hole({{lx0, lz0},
                    {lx1 - 0.001 - cell, lz0},
                    {lx1 - 0.001 - cell, lz0 + 0.001 + cell},
                    {lx1, lz0 + 0.001 + cell},
                    {lx1, lz1},
                    {lx0, lz1}}),
  };
  TerrainDesc holed = grid_desc();
  REQUIRE_MESSAGE(holed.holes.build({regions, 4}, &error), error);
  TerrainTileSet set;
  REQUIRE_MESSAGE(set.build(holed, t, k_waves, ground_at(1.0f, 2.0f), nullptr, &error), error);
  REQUIRE(set.layout() == layout);
  // Each emptied tile is still held where it was: no vertex, no DAG, no rest heights, no slot, and
  // the key its spec gives, which is not the key it had with no holes.
  const auto check_empty = [&](u32 level, const TerrainChunk& before) {
    CAPTURE(level);
    u32 index = ~0u;
    for (u32 c = 0; c < set.chunks(level).size(); ++c) {
      if (set.chunks(level)[c].i == before.i && set.chunks(level)[c].j == before.j) index = c;
    }
    REQUIRE(index != ~0u);
    const TerrainChunk& chunk = set.chunks(level)[index];
    CHECK(chunk.grid_vertices == 0u);
    CHECK(chunk.lod.mesh.clusters.empty());
    CHECK(chunk.rest.empty());
    CHECK(chunk.rest_window.nx == 0u);
    CHECK(chunk.rest_window.nz == 0u);
    CHECK(chunk.slot == ~0u);
    TerrainTileMeshSpec spec;
    REQUIRE(set.chunk_spec(level, index, spec));
    CHECK(terrain_tile_key(spec) == chunk.key);
    CHECK(chunk.key != before.key);
  };
  check_empty(world_level, plain.chunks(world_level)[world_index]);
  check_empty(finest_far, plain.chunks(finest_far)[far_index]);
  check_empty(1, plain.chunks(1)[coarse_index]);
  u32 found_level = 0, found_index = 0;
  CHECK(set.find(0, 0, found_level, found_index));
  CHECK(found_level == world_level);
  for (u32 l = 1; l < set.level_count(); ++l) {
    CAPTURE(l);
    const u32 expected = l == world_level || l == finest_far || l == 1 ? 1u : 0u;
    CHECK(set.empty_tiles(l) == expected);
  }
  CHECK(set.empty_tiles() == 3u);
  CHECK(recount_empty(set) == 3u);
  // Every other chunk: the same tiles at every level, and every one no hole cell reaches has the
  // key it had with no holes; its slots' capacity is the plain set's.
  u32 kept_keys = 0, holed_partly = 0;
  for (u32 l = 1; l < set.level_count(); ++l) {
    CAPTURE(l);
    REQUIRE(set.chunks(l).size() == plain.chunks(l).size());
    CHECK(set.capacity(l).slots == plain.capacity(l).slots);
    for (u32 c = 0; c < set.chunks(l).size(); ++c) {
      const TerrainChunk& chunk = set.chunks(l)[c];
      const TerrainChunk* before = nullptr;
      for (const TerrainChunk& p : plain.chunks(l)) {
        if (p.i == chunk.i && p.j == chunk.j) before = &p;
      }
      REQUIRE(before != nullptr);
      TerrainTileMeshSpec spec;
      REQUIRE(set.chunk_spec(l, c, spec));
      CHECK(terrain_tile_key(spec) == chunk.key);
      if (hole_cells_of(holed, spec) == 0) {
        CHECK(chunk.key == before->key);
        ++kept_keys;
      } else if (chunk.grid_vertices != 0) {
        CHECK_FALSE(chunk.lod.mesh.clusters.empty());
        ++holed_partly;
      }
    }
  }
  MESSAGE(kept_keys << " chunks no hole cell reaches keep their keys; " << holed_partly
                    << " drawn with some of their cells holes");
  CHECK(holed_partly >= 1u);
  // The world tile (-1, 0): a cell or a few at its corner by the origin, and a DAG of them.
  u32 ll = 0, li = 0;
  REQUIRE(set.find(-1, 0, ll, li));
  {
    const TerrainChunk& chunk = set.chunks(ll)[li];
    TerrainTileMeshSpec spec;
    REQUIRE(set.chunk_spec(ll, li, spec));
    // The corner cell is drawn; whether the three beside it are depends on which side of the
    // polygon's notch edges a corner on them falls (here none is: the cell alone, two triangles).
    const u32 left = spec.cells * spec.cells - hole_cells_of(holed, spec);
    MESSAGE("the L's tile keeps " << left << " cells, " << chunk.lod.mesh.triangles.size()
                                  << " DAG triangles");
    CHECK(left >= 1u);
    CHECK(left <= 4u);
    CHECK(chunk.grid_vertices > 0u);
    CHECK(chunk.grid_vertices <= 9u);
    CHECK_FALSE(chunk.lod.mesh.clusters.empty());
    CHECK(chunk.lod.mesh.triangles.size() >= 1u);
  }

  // **A flight** over the holes, as "the far levels tile the ground to their outermost square,
  // seamed" flies: every incremental rebuild succeeds, and the count it keeps is the recount.
  Vector<TerrainTile> round;
  f32 x = 1.0f;
  f32 z = 2.0f;
  u32 most = 0;
  for (u32 k = 0; k < 40; ++k) {
    x += 2.7f;
    z += 1.1f;
    terrain_tiles_round(t, ground_at(x, z), round);
    set.set_tiles(std::span<const TerrainTile>(round.data(), round.size()));
    const TerrainRingLayout target = set.next_layout(ground_at(x, z), set.layout());
    set.prepare(target);
    u32 moved = 0;
    REQUIRE_MESSAGE(set.update(ground_at(x, z), 0.0, target, {}, nullptr, moved, &error), error);
    CAPTURE(k);
    CHECK(set.empty_tiles() == recount_empty(set));
    most = std::max(most, set.empty_tiles());
  }
  MESSAGE("in flight: at most " << most << " tiles empty, " << set.empty_tiles() << " at the end");
}

// **A space under the ground draws nothing and cuts nothing** (W323; terrain.md, "Spaces under the
// ground"): the terrain's hash, every tile's key and every triangle are what they were, for a space
// that crosses the surface as for one under it, so no cache entry is built again for a declaration.
// And the committed scenes of a dune field and a streamed forest, written before the field, declare
// none.
TEST_CASE("renderer: a declared space keys and draws as before") {
  scene::TerrainSpace spaces[2];
  spaces[0].name = "station";
  spaces[0].polygon = {WorldPos{-20.0, 0.0, -20.0}, WorldPos{20.0, 0.0, -20.0},
                       WorldPos{20.0, 0.0, 20.0}, WorldPos{-20.0, 0.0, 20.0}};
  spaces[0].floor_m = -30.0;
  spaces[0].roof_m = -12.0;
  spaces[1] = spaces[0];
  spaces[1].name = "dock";
  spaces[1].roof_m = 40.0;
  const TerrainTilesDesc t = small_far_tiles();
  const TerrainDesc grid = grid_desc();
  TerrainDesc declared = grid;
  std::string error;
  REQUIRE_MESSAGE(declared.spaces.build(spaces, {}, &error), error);
  REQUIRE(declared.spaces.count() == 2u);
  CHECK(terrain_hash(declared) == terrain_hash(grid));

  const auto same = [](const auto& a, const auto& b) {
    return a.size() == b.size() &&
           (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof(a[0])) == 0);
  };
  Vector<Vec3> positions[2];
  Vector<u32> indices[2];
  Vector<Vec2> uvs[2];
  REQUIRE_MESSAGE(build_terrain_mesh(grid, positions[0], indices[0], uvs[0], &error), error);
  REQUIRE_MESSAGE(build_terrain_mesh(declared, positions[1], indices[1], uvs[1], &error), error);
  REQUIRE_FALSE(indices[0].empty());
  CHECK(same(positions[0], positions[1]));
  CHECK(same(indices[0], indices[1]));
  CHECK(same(uvs[0], uvs[1]));

  TerrainTileSet plain, set;
  REQUIRE_MESSAGE(plain.build(grid, t, k_waves, ground_at(1.0f, 2.0f), nullptr, &error), error);
  REQUIRE_MESSAGE(set.build(declared, t, k_waves, ground_at(1.0f, 2.0f), nullptr, &error), error);
  REQUIRE(set.level_count() == plain.level_count());
  CHECK(set.empty_tiles() == 0u);
  u32 chunks = 0, triangles = 0, keys_moved = 0, meshes_moved = 0;
  for (u32 l = 1; l < plain.level_count(); ++l) {
    CAPTURE(l);
    REQUIRE(set.chunks(l).size() == plain.chunks(l).size());
    for (u32 c = 0; c < plain.chunks(l).size(); ++c) {
      const TerrainChunk& before = plain.chunks(l)[c];
      const TerrainChunk& after = set.chunks(l)[c];
      REQUIRE(after.i == before.i);
      REQUIRE(after.j == before.j);
      TerrainTileMeshSpec spec;
      REQUIRE(set.chunk_spec(l, c, spec));
      keys_moved += after.key != before.key || terrain_tile_key(spec) != before.key ? 1u : 0u;
      const bool mesh = same(after.lod.mesh.triangles, before.lod.mesh.triangles) &&
                        same(after.lod.mesh.vertices, before.lod.mesh.vertices) &&
                        same(after.rest, before.rest);
      meshes_moved += mesh ? 0u : 1u;
      triangles += before.lod.mesh.triangles.size();
      ++chunks;
    }
  }
  MESSAGE(chunks << " tiles, " << triangles << " triangles of their DAGs");
  CHECK(chunks > 0u);
  CHECK(triangles > 0u);
  CHECK(keys_moved == 0u);
  CHECK(meshes_moved == 0u);

  for (const char* name : {"desert-overlook", "streamed-forest"}) {
    const std::string relative = std::string("content/test-scenes/") + name + "/scene.json";
    INFO(relative);
    scene::Scene file;
    REQUIRE_MESSAGE(scene_gen::read_scene_file_text(
                        test::data_path(std::string(ENGINE_SOURCE_DIR "/") + relative, relative),
                        {}, file, error),
                    error);
    REQUIRE(file.terrain.has_value());
    CHECK(file.terrain->spaces.empty());
  }
}

TEST_CASE("world tiles: a world wholly inside a hole builds and draws nothing") {
  const TerrainTilesDesc t = small_far_tiles();
  TerrainDesc holed = grid_desc();
  const scene::TerrainHole everywhere = polygon_hole({{-200'000.0, -200'000.0},
                                                      {200'000.0, -200'000.0},
                                                      {200'000.0, 200'000.0},
                                                      {-200'000.0, 200'000.0}});
  std::string error;
  REQUIRE_MESSAGE(holed.holes.build({&everywhere, 1}, &error), error);
  TerrainTileSet set;
  REQUIRE_MESSAGE(set.build(holed, t, k_waves, ground_at(1.0f, 2.0f), nullptr, &error), error);
  u32 chunks = 0;
  for (u32 l = 1; l < set.level_count(); ++l) {
    CAPTURE(l);
    for (const TerrainChunk& chunk : set.chunks(l)) {
      CHECK(chunk.grid_vertices == 0u);
      CHECK(chunk.lod.mesh.clusters.empty());
    }
    chunks += set.chunks(l).size();
    CHECK(set.empty_tiles(l) == set.chunks(l).size());
    // A level of nothing but empty tiles is sized by the hole-free tile built for an empty ring.
    CHECK(set.capacity(l).slots > 0u);
    CHECK(set.capacity(l).clusters_per_slot >= 4u);
  }
  CHECK(chunks > 0u);
  CHECK(set.empty_tiles() == chunks);
  Vector<TerrainTile> round;
  f32 x = 1.0f;
  f32 z = 2.0f;
  for (u32 k = 0; k < 10; ++k) {
    x += 2.7f;
    z += 1.1f;
    terrain_tiles_round(t, ground_at(x, z), round);
    set.set_tiles(std::span<const TerrainTile>(round.data(), round.size()));
    const TerrainRingLayout target = set.next_layout(ground_at(x, z), set.layout());
    set.prepare(target);
    u32 moved = 0;
    REQUIRE_MESSAGE(set.update(ground_at(x, z), 0.0, target, {}, nullptr, moved, &error), error);
    CHECK(set.empty_tiles() == recount_empty(set));
  }
  CHECK(set.empty_tiles() == recount_empty(set));
}

// A first far level at the outermost ring's own spacing (`far_ratio` 1) is a legal layout, and the
// measured-error rule picks it (`derive_terrain_far`, roadmap F20): it holds no finer lattice than
// the ring, but it reaches past the ring's radius at that spacing, so what it adds is distance and
// not detail. Zero is the refusal.
TEST_CASE("terrain tiles: a far ratio of 1 is a far level at the outermost ring's spacing") {
  TerrainTilesDesc t = small_tiles();
  t.far_levels = 2;
  t.far_cells = 4;
  t.far_ratio = 1;
  std::string error;
  REQUIRE_MESSAGE(validate_terrain_tiles(t, &error), error);
  CHECK(terrain_far_level(t, 1).spacing == 2000);  // the outermost ring's 8 m over 4 cells
  CHECK(terrain_far_level(t, 2).spacing == 4000);
  t.far_ratio = 0;
  CHECK_FALSE(validate_terrain_tiles(t, &error));
}

namespace {

// **A tile set's chain, as a source** (tileset.md): the waves at every point (filter 0), and
// filtered only to the far spacings a set built for rings ending at `ring_spacing_mm` holds —
// `far_ratio` times it, doubled `far_levels - 1` times — refusing any other, as an authored set
// does.
struct Chain {
  i64 ring_spacing_mm = 0;
  u32 far_ratio = 4;
  u32 far_levels = 0;
};
bool chain_heights(const void* state, f64 time_s, i64 spacing_mm, i64 filter_mm, i32 i0, i32 j0,
                   u32 nx, u32 nz, u32 begin, u32 end, std::span<f32> out) noexcept {
  const Chain& c = *static_cast<const Chain*>(state);
  if (filter_mm != 0) {
    bool held = false;
    i64 s = c.ring_spacing_mm * static_cast<i64>(c.far_ratio);
    for (u32 k = 0; k < c.far_levels; ++k, s *= 2)
      held = held || (filter_mm == s && spacing_mm == s);
    if (!held) return false;
  }
  return wave_heights(nullptr, time_s, spacing_mm, filter_mm, i0, j0, nx, nz, begin, end, out);
}
constexpr scene_gen::TileSourceOps k_chain_ops{.heights = &chain_heights};

// Four rings of 8 m tiles at 16, 8, 4 and 2 cells — 50 cm, 1 m, 2 m and then 4 m, the fourth
// ring's — and two far levels twice the outermost ring's spacing and on: 8 and 16 m.
TerrainTilesDesc four_rings() {
  TerrainTilesDesc t;
  t.tile_size = 8.0f;
  t.ring_count = 4;
  const f32 radius[4] = {1.5f, 3.0f, 6.0f, 9.0f};
  const u32 cells[4] = {16, 8, 4, 2};
  for (u32 r = 0; r < 4; ++r) {
    t.radius[r] = radius[r];
    t.cells[r] = cells[r];
  }
  t.far_levels = 2;
  t.far_cells = 4;
  t.far_ratio = 2;
  return t;
}

}  // namespace

// **A world of four rings over a tile set's chain** (roadmap W77; renderer.md, "The ground from
// the world's tiles"). The first far level is `far_ratio` times the outermost ring's spacing, so a
// fourth ring at 4 m asks for 8 and 16 m where a set built for three rings ending at 2 m holds 4
// and 8 m. Over that set the build is refused before anything is built, by a sentence that names
// the far level, the lattice it asks for, the fourth ring's spacing it came from, and the
// `ring_spacing_mm` a set must be built with — where it used to stop seconds in with "a tile's
// heights or its cluster LOD could not be made". Over a set built for the fourth ring it builds,
// seamed, every ring and far level on its lattice.
TEST_CASE("world tiles: four rings ask a tile set for the far levels of their outermost ring") {
  const TerrainDesc grid = grid_desc();
  TerrainTilesDesc t = four_rings();
  SUBCASE("the finer tile dropping its edge") {}
  SUBCASE("the coarser tile carrying the seam") { t.seam_coarse_side = 1; }
  std::string error;
  REQUIRE_MESSAGE(validate_terrain_tiles(t, &error), error);
  CHECK(terrain_tile_cells(t, 3) == 2);
  CHECK(terrain_far_level(t, 1).spacing == 8000);
  CHECK(terrain_far_level(t, 2).spacing == 16000);

  // A set built for three rings ending at 2 m: 4 and 8 m.
  const Chain three{2000, 2, 2};
  const scene_gen::TileSource for_three{&k_chain_ops, &three};
  TerrainTileSet refused;
  CHECK_FALSE(refused.build(grid, t, for_three, ground_at(1.0f, 2.0f), nullptr, &error));
  MESSAGE(error);
  CHECK(error.find("far level 2 of 2") != std::string::npos);
  CHECK(error.find("every 16 m, filtered to 16 m") != std::string::npos);
  CHECK(error.find("ring 3's 4 m, the outermost ring's: 8 m tiles at 2 cells") !=
        std::string::npos);
  CHECK(error.find("`ring_spacing_mm` 4000") != std::string::npos);
  CHECK(refused.level_count() == 0);

  // A set built for the fourth ring: 8 and 16 m.
  const Chain four{4000, 2, 2};
  const scene_gen::TileSource for_four{&k_chain_ops, &four};
  TerrainTileSet set;
  REQUIRE_MESSAGE(set.build(grid, t, for_four, ground_at(1.0f, 2.0f), nullptr, &error), error);
  CHECK(set.level_count() == 7);  // the grid, two far levels, four rings
  CHECK(set.far_count() == 2);
  CHECK(set.lattice(set.level_of_ring(3)).spacing_mm == 4000);  // the fourth ring's 4 m
  CHECK(set.lattice(set.level_of_ring(3)).filter_mm == 0);
  CHECK(set.lattice(set.level_of_ring(0)).spacing_mm == 500);
  CHECK(set.lattice(1).spacing_mm == 16000);  // the coarsest far level
  CHECK(set.lattice(2).filter_mm == 8000);
  check_tiling(set, "four rings");
  CHECK(tiling(set).names_differ == 0);
}

// ---- a far tile whole or not at all (roadmap F6 and W18; renderer.md, "Ground to the horizon") --

namespace {

// `renderer.terrain.far_whole_tiles` back at its default however a case leaves.
struct RestoreFarWholeTiles {
  ~RestoreFarWholeTiles() {
    if (tunables::Tunable* t = tunables::find("renderer.terrain.far_whole_tiles")) t->reset();
  }
};

TerrainTilesDesc whole_far_tiles() {
  TerrainTilesDesc t = small_far_tiles();
  t.far_whole_tiles = 1;
  return t;
}

// An outer ring eight tiles thick and a far tile of four world tiles a side: 8 m tiles, rings of
// 1.5, 4 and 12 tiles, and two far levels at 4 and 8 m on tiles of eight cells.
TerrainTilesDesc wide_tiles(u32 far_levels, u32 far_whole_tiles) {
  TerrainTilesDesc t = small_tiles();
  t.radius[1] = 4.0f;
  t.radius[2] = 12.0f;
  t.far_levels = far_levels;
  t.far_cells = 8;
  t.far_ratio = 2;
  t.far_whole_tiles = far_whole_tiles;
  return t;
}

u64 place_of(const TerrainChunk& c) noexcept {
  return (static_cast<u64>(static_cast<u32>(c.i)) << 32) | static_cast<u64>(static_cast<u32>(c.j));
}

// `set` follows a camera to (x, z) as a host has it do: the first-fill rule's tiles there, handed
// over as what changed since `held`, and the rebuild they ask for. False when they ask for none.
bool fly_to(TerrainTileSet& set, Vector<TerrainTile>& held, f32 x, f32 z) {
  Vector<TerrainTile> next;
  terrain_tiles_round(set.tiles_desc(), ground_at(x, z), next);
  Vector<TerrainTile> changes;
  ring_events(held, next, changes);
  std::swap(held, next);
  (void)set.change_tiles(std::span<const TerrainTile>(changes.data(), changes.size()));
  const TerrainRingLayout target = set.next_layout(ground_at(x, z), set.layout());
  if (target == set.layout()) return false;
  set.prepare(target);
  u32 moved = 0;
  std::string error;
  REQUIRE_MESSAGE(set.update(ground_at(x, z), 0.0, target, {}, nullptr, moved, &error), error);
  return true;
}

// Whether levels `first` to `last` - 1 of two sets draw other tiles, or the same under other keys:
// 0 where they are the same, and otherwise at least 1.
u32 chunks_differ(const TerrainTileSet& a, const TerrainTileSet& b, u32 first, u32 last) {
  u32 differ = 0;
  for (u32 l = first; l < last; ++l) {
    HashMap<u64, u64> keys;
    for (const TerrainChunk& c : a.chunks(l))
      keys.insert(place_of(c), c.key);
    for (const TerrainChunk& c : b.chunks(l)) {
      const u64* key = keys.find_value(place_of(c));
      differ += key == nullptr || *key != c.key ? 1u : 0u;
    }
    differ += a.chunks(l).size() != b.chunks(l).size() ? 1u : 0u;
  }
  return differ;
}

// The finest far level's tiles with world tiles cut out of them.
u32 part_cut(const TerrainTileSet& set) {
  const u32 l = set.far_count();
  u32 cut = 0;
  for (u32 c = 0; c < set.chunks(l).size(); ++c) {
    TerrainTileMeshSpec spec;
    REQUIRE(set.chunk_spec(l, c, spec));
    cut += spec.hole_mask != 0 ? 1u : 0u;
  }
  return cut;
}

// Whether two layouts have every one of `far` far levels' squares in one place.
bool same_squares(const TerrainRingLayout& a, const TerrainRingLayout& b, u32 far) {
  for (u32 l = 1; l <= far; ++l) {
    if (a.cx[l] != b.cx[l] || a.cz[l] != b.cz[l] || a.half[l] != b.half[l]) return false;
  }
  return true;
}

}  // namespace

TEST_CASE("world tiles: far tiles are whole where the outermost ring is wide enough, if asked") {
  // Off unless the tunable says otherwise, through the one description every host makes.
  const WorldDesc world{};
  CHECK(terrain_tiles_desc(world, 3).far_whole_tiles == 0);
  {
    RestoreFarWholeTiles restore;
    REQUIRE(tunables::apply_overrides("renderer.terrain.far_whole_tiles=1"));
    CHECK(terrain_tiles_desc(world, 3).far_whole_tiles == 1);
  }
  CHECK(terrain_tiles_desc(world, 3).far_whole_tiles == 0);

  TerrainTilesDesc t = small_far_tiles();
  CHECK(terrain_far_block(t) == 2);
  CHECK_FALSE(terrain_whole_far_tiles(t));  // not asked
  t.far_whole_tiles = 1;
  CHECK(terrain_whole_far_tiles(t));  // 3 tiles thick, and a block's diagonal is 2.83
  // The first start gives up the block's diagonal, 2.83 tiles of 8 m; the later ones are squares'.
  CHECK(terrain_far_start_m(t, 1) == doctest::Approx(34.8 - 2.0 * std::sqrt(2.0) * 8.0));
  CHECK(terrain_far_start_m(t, 2) == 128.0);
  t.hysteresis = 0.8f;  // the ring inside keeps tiles to 5.4: a waiting block could hold one
  CHECK_FALSE(terrain_whole_far_tiles(t));
  t = whole_far_tiles();
  t.far_levels = 0;
  CHECK(terrain_far_block(t) == 0);
  CHECK_FALSE(terrain_whole_far_tiles(t));
  t = whole_far_tiles();
  t.far_ratio = 1;  // a far tile is one world tile: whole or absent already
  CHECK(terrain_far_block(t) == 1);
  CHECK_FALSE(terrain_whole_far_tiles(t));
  CHECK(terrain_far_start_m(t, 1) == doctest::Approx(34.8));
  // Three tiles thick under a far tile of four: today's rule, and today's start.
  t = four_rings();
  const f64 start = terrain_far_start_m(t, 1);
  t.far_whole_tiles = 1;
  CHECK(terrain_far_block(t) == 4);
  CHECK_FALSE(terrain_whole_far_tiles(t));
  CHECK(terrain_far_start_m(t, 1) == start);
  // The forest's world of 64 m tiles: 1,040 m less four tiles' diagonal.
  t = TerrainTilesDesc{};
  t.tile_size = 64.0f;
  t.ring_count = 4;
  t.far_levels = 6;
  t.far_whole_tiles = 1;
  const f32 radii[] = {0.75f, 3.0f, 10.0f, 20.0f};
  for (u32 r = 0; r < 4; ++r) {
    t.radius[r] = radii[r];
    t.cells[r] = 128u >> r;
  }
  CHECK(terrain_far_block(t) == 4);
  REQUIRE(terrain_whole_far_tiles(t));
  CHECK(terrain_far_start_m(t, 1) == doctest::Approx(1040.0 - 256.0 * std::sqrt(2.0)));

  // **The measured-error rule reads that start**: on this table a lattice of 4 m is within a pixel
  // from 20 m on, which a start of 34.8 m allows and one of 12.2 m does not, so the first far level
  // goes to the ring's own spacing — whose far tile is one world tile, and the start 34.8 m again.
  const TerrainFarError measured[] = {{2000, 0.01}, {4000, 0.02}, {8000, 0.04}, {16000, 0.08}};
  std::string error;
  t = small_far_tiles();
  REQUIRE_MESSAGE(derive_terrain_far(t, measured, 1.0, 1000.0, 0, &error), error);
  CHECK(t.far_ratio == 2);
  t = whole_far_tiles();
  REQUIRE_MESSAGE(derive_terrain_far(t, measured, 1.0, 1000.0, 0, &error), error);
  CHECK(t.far_ratio == 1);
  CHECK(t.far_whole_tiles == 1);
}

TEST_CASE("world tiles: with whole far tiles a rebuild of changes draws what a whole build does") {
  // The block's count is kept as tiles come and go, and a set built afresh counts it from nothing:
  // both must hold back the same tiles, so the same chunks with the same keys — the rings' and, as
  // long as the far squares stand in one place, every far level's.
  const TerrainDesc grid = grid_desc();
  const TerrainTilesDesc t = whole_far_tiles();
  TerrainTileSet set;
  std::string error;
  REQUIRE_MESSAGE(set.build(grid, t, k_waves, ground_at(1.0f, 2.0f), nullptr, &error), error);
  Vector<TerrainTile> held;
  terrain_tiles_round(t, ground_at(1.0f, 2.0f), held);
  const auto hold = [&](f32 x, f32 z, bool far_too) {
    TerrainTileSet whole;
    REQUIRE_MESSAGE(whole.build(grid, t, k_waves, ground_at(x, z), nullptr, &error), error);
    CAPTURE(x);
    CAPTURE(z);
    CHECK(chunks_differ(set, whole, set.far_count() + 1, set.level_count()) == 0);
    CHECK(set.held_back() == whole.held_back());
    CHECK(set.held_back() > 0);
    CHECK(set.withheld() == 0);
    CHECK(part_cut(set) == 0);
    if (!far_too) return;
    REQUIRE(same_squares(set.layout(), whole.layout(), set.far_count()));
    CHECK(chunks_differ(set, whole, 1, set.far_count() + 1) == 0);
  };
  hold(1.0f, 2.0f, true);
  // Round a circle of 14 m, inside the finest far square's snap of 32 m, so that no square moves:
  // blocks turn both ways on every side of the camera. The last step is a jump back across it.
  u32 rebuilds = 0;
  for (u32 step = 0; step <= 24; ++step) {
    const f32 a = static_cast<f32>(step) * 0.2618f;
    const f32 x = 14.0f * std::cos(a);
    const f32 z = 14.0f * std::sin(a);
    rebuilds += fly_to(set, held, x, z) ? 1u : 0u;
    if (step % 4 == 0) hold(x, z, true);
  }
  CHECK(rebuilds > 12);
  REQUIRE(fly_to(set, held, -14.0f, 0.0f));
  REQUIRE(set.changed_only());  // the premise: none of these fell back to the whole rebuild
  hold(-14.0f, 0.0f, true);
  // Then 160 m out, past the finest square's margin: the rings against a set built there, whose far
  // squares may stand elsewhere, and the far levels by the tiling.
  for (u32 step = 1; step <= 60; ++step) {
    const f32 x = -14.0f + 2.7f * static_cast<f32>(step);
    const f32 z = 1.1f * static_cast<f32>(step);
    (void)fly_to(set, held, x, z);
    if (step % 15 != 0) continue;
    REQUIRE(set.changed_only());
    hold(x, z, false);
    check_tiling(set, "whole far tiles, in flight");
  }
}

TEST_CASE("world tiles: with whole far tiles no far tile is built again for the rings' edge") {
  // One flight in three worlds: far tiles whole, far tiles cut, and no far level at all.
  struct Count {
    u32 rebuilds = 0;
    u32 outer = 0;      // the outermost ring's tiles built
    u32 far = 0;        // the finest far level's, while no far square moved
    u32 far_again = 0;  // of those, the ones that were drawn before the rebuild
    u32 coarser = 0;    // and the coarser far levels'
  };
  const auto fly = [](const TerrainTilesDesc& t) {
    Count n;
    const TerrainDesc grid = grid_desc();  // the set keeps its address
    TerrainTileSet set;
    std::string error;
    REQUIRE_MESSAGE(set.build(grid, t, k_waves, ground_at(1.0f, 2.0f), nullptr, &error), error);
    Vector<TerrainTile> held;
    terrain_tiles_round(t, ground_at(1.0f, 2.0f), held);
    const u32 finest = set.far_count();
    for (u32 step = 1; step <= 60; ++step) {
      const TerrainRingLayout before = set.layout();
      HashMap<u64, u8> drawn;
      if (finest > 0) {
        for (const TerrainChunk& c : set.chunks(finest))
          drawn.insert(place_of(c), u8{1});
      }
      if (!fly_to(set, held, 1.0f + 4.0f * static_cast<f32>(step),
                  2.0f + 1.5f * static_cast<f32>(step)))
        continue;
      REQUIRE(set.changed_only());
      ++n.rebuilds;
      n.outer += static_cast<u32>(set.added(set.level_of_ring(t.ring_count - 1)).size());
      if (finest == 0 || !same_squares(before, set.layout(), finest)) continue;
      for (u32 l = 1; l < finest; ++l)
        n.coarser += static_cast<u32>(set.added(l).size());
      for (const u32 c : set.added(finest)) {
        ++n.far;
        n.far_again += drawn.find_value(place_of(set.chunks(finest)[c])) != nullptr ? 1u : 0u;
      }
    }
    return n;
  };
  REQUIRE(terrain_far_block(wide_tiles(2, 1)) == 4);
  REQUIRE(terrain_whole_far_tiles(wide_tiles(2, 1)));
  const Count whole = fly(wide_tiles(2, 1));
  const Count cut = fly(wide_tiles(2, 0));
  const Count none = fly(wide_tiles(0, 0));
  MESSAGE("the outermost ring's tiles built: " << whole.outer << " with whole far tiles over "
                                               << whole.rebuilds << " rebuilds, " << cut.outer
                                               << " with cut ones over " << cut.rebuilds << ", "
                                               << none.outer << " with no far level; far tiles "
                                               << whole.far << " and " << cut.far << ", of them "
                                               << whole.far_again << " and " << cut.far_again
                                               << " drawn already");
  REQUIRE(none.outer > 0);
  CHECK(cut.far_again > 0);  // the premise: what W18 is about happens on this flight
  CHECK(whole.far > 0);      // and blocks do turn
  // A far tile is built when its block turns to it, and never for what the rings do beside it.
  CHECK(whole.far_again == 0);
  CHECK(whole.coarser == 0);
  CHECK(whole.outer < cut.outer);
  // The most the outermost ring may build, in percent of the flight with no far level: 1,455 tiles
  // against 1,028 is 142, rounded up to the next ten (2026-12-24). With cut far tiles it is 421.
  constexpr u32 k_outer_percent = 150;
  CHECK(whole.outer * 100 <= k_outer_percent * none.outer);
}

TEST_CASE("world tiles: with cut far tiles every key of a flight is the one it was") {
  // The rule off, the default: the sum over a flight of every drawn chunk's key with its level and
  // its step, so a tile more, less or keyed otherwise moves it and the lists' order does not.
  // The pin is what this flight summed to on the tree **before** the rule (2026-12-24, MSVC). A key
  // moved on purpose moves it: take it again with the rule's code out, or it holds nothing.
  constexpr u64 k_cut_keys = 11447059931642848568ull;
  const TerrainDesc grid = grid_desc();  // the set keeps its address
  const TerrainTilesDesc t = small_far_tiles();
  TerrainTileSet set;
  std::string error;
  REQUIRE_MESSAGE(set.build(grid, t, k_waves, ground_at(1.0f, 2.0f), nullptr, &error), error);
  Vector<TerrainTile> held;
  terrain_tiles_round(t, ground_at(1.0f, 2.0f), held);
  u64 keys = 0;
  u32 rebuilds = 0;
  for (u32 step = 1; step <= 60; ++step) {
    const f32 along = static_cast<f32>(step);
    if (!fly_to(set, held, 1.0f + 2.7f * along, 2.0f + 1.1f * along)) continue;
    ++rebuilds;
    for (u32 l = 1; l < set.level_count(); ++l) {
      for (const TerrainChunk& c : set.chunks(l))
        keys += hash_combine(hash_combine(u64{step}, u64{l}), c.key);
    }
  }
  MESSAGE(rebuilds << " rebuilds, the keys' sum " << keys);
  CHECK(rebuilds > 30);
  CHECK(part_cut(set) > 0);
  CHECK(keys == k_cut_keys);
}

TEST_CASE("world tiles: an outermost ring thinner than a far tile keeps the cut far tiles") {
  const TerrainTilesDesc cut = four_rings();
  TerrainTilesDesc asked = cut;
  asked.far_whole_tiles = 1;
  REQUIRE_FALSE(terrain_whole_far_tiles(asked));
  const TerrainDesc grid = grid_desc();  // both sets keep its address
  TerrainTileSet a;
  TerrainTileSet b;
  std::string error;
  REQUIRE_MESSAGE(a.build(grid, cut, k_waves, ground_at(1.0f, 2.0f), nullptr, &error), error);
  REQUIRE_MESSAGE(b.build(grid, asked, k_waves, ground_at(1.0f, 2.0f), nullptr, &error), error);
  Vector<TerrainTile> held_a;
  terrain_tiles_round(cut, ground_at(1.0f, 2.0f), held_a);
  Vector<TerrainTile> held_b = held_a;
  CHECK(chunks_differ(a, b, 1, a.level_count()) == 0);
  for (u32 step = 1; step <= 12; ++step) {
    const f32 x = 1.0f + 4.0f * static_cast<f32>(step);
    CHECK(fly_to(a, held_a, x, 2.0f) == fly_to(b, held_b, x, 2.0f));
    CHECK(chunks_differ(a, b, 1, a.level_count()) == 0);
    CHECK(b.held_back() == 0);
  }
  CHECK(part_cut(b) > 0);
}

TEST_CASE("world tiles: tiles held back for their block ask a standing camera for nothing") {
  // A tile its window does not cover asks for the window to move to the camera's tile. A tile its
  // block holds back is covered, and must not be counted with those: no move would draw it, and
  // every ring's window would move at each tile the camera crosses. So the second stand is on
  // another tile than the windows' centre.
  const TerrainDesc grid = grid_desc();  // the set keeps its address
  const TerrainTilesDesc t = whole_far_tiles();
  TerrainTileSet set;
  std::string error;
  REQUIRE_MESSAGE(set.build(grid, t, k_waves, ground_at(1.0f, 2.0f), nullptr, &error), error);
  Vector<TerrainTile> held;
  terrain_tiles_round(t, ground_at(1.0f, 2.0f), held);
  const auto stands = [&](f32 x, f32 z) {
    CHECK(set.held_back() > 0);
    CHECK(set.withheld() == 0);
    CHECK_FALSE(set.set_tiles(std::span<const TerrainTile>(held.data(), held.size())));
    CHECK(set.next_layout(ground_at(x, z), set.layout()) == set.layout());
  };
  stands(1.0f, 2.0f);  // after the whole first fill
  REQUIRE(fly_to(set, held, 9.0f, 5.0f));
  REQUIRE(set.changed_only());
  stands(9.0f, 5.0f);  // and after a rebuild of what changed
}

TEST_CASE("world tiles: whole far tiles are decided after a level's budget") {
  // A world that lets nothing go: the outermost ring holds every tile of a square 19 a side, past
  // half its slots, so the rebuild is a whole one that withholds the farthest. A tile it withholds
  // leaves its block short, and the whole block is the far level's.
  const TerrainDesc grid = grid_desc();  // both sets keep its address
  const TerrainTilesDesc t = whole_far_tiles();
  TerrainTileSet set;
  std::string error;
  const WorldPos camera = ground_at(1.0f, 2.0f);
  REQUIRE_MESSAGE(set.build(grid, t, k_waves, camera, nullptr, &error), error);
  Vector<TerrainTile> round;
  terrain_tiles_round(t, camera, round);
  Vector<TerrainTile> crowd = round;
  for (i32 z = -9; z <= 9; ++z) {
    for (i32 x = -9; x <= 9; ++x) {
      bool there = false;
      for (const TerrainTile& r : round)
        there = there || (r.x == x && r.z == z);
      if (!there) crowd.push_back(TerrainTile{x, z, 2});
    }
  }
  const auto hand = [&](const Vector<TerrainTile>& tiles) {
    REQUIRE(set.set_tiles(std::span<const TerrainTile>(tiles.data(), tiles.size())));
    const TerrainRingLayout target = set.next_layout(camera, set.layout());
    set.prepare(target);
    u32 moved = 0;
    REQUIRE_MESSAGE(set.update(camera, 0.0, target, {}, nullptr, moved, &error), error);
  };
  hand(crowd);
  REQUIRE_FALSE(set.changed_only());  // the premise: the budget's path
  CHECK(set.withheld() > 0);
  CHECK(set.held_back() > 0);
  CHECK(part_cut(set) == 0);
  check_tiling(set, "whole far tiles, past the budget");
  // The world catches up, and the count kept from there draws what a set built afresh draws.
  hand(round);
  CHECK(set.changed_only());
  CHECK(set.withheld() == 0);
  TerrainTileSet whole;
  REQUIRE_MESSAGE(whole.build(grid, t, k_waves, camera, nullptr, &error), error);
  CHECK(chunks_differ(set, whole, set.far_count() + 1, set.level_count()) == 0);
  CHECK(set.held_back() == whole.held_back());
  check_tiling(set, "whole far tiles, after the budget");
}

// ---- between two rings the coarser tile carries the seam (roadmap W20; ADR-0092) ---------------

namespace {

// `renderer.terrain.seam_coarse_side` back at its default however a case leaves.
struct RestoreSeamCoarseSide {
  ~RestoreSeamCoarseSide() {
    if (tunables::Tunable* t = tunables::find("renderer.terrain.seam_coarse_side")) t->reset();
  }
};

// The boundary's segments that lie on edge `e` (-x, +x, -z, +z) of the 8 m tile at the origin.
std::set<Segment> on_edge(const std::set<Segment>& boundary, u32 e) {
  const i64 at = e == 1 || e == 3 ? 8000 : 0;
  std::set<Segment> out;
  for (const Segment& s : boundary) {
    const i64 a = e < 2 ? s.first.first : s.first.second;
    const i64 b = e < 2 ? s.second.first : s.second.second;
    if (a == at && b == at) out.insert(s);
  }
  return out;
}

// The level a downward rest normal names, as the case of the coarser edge reads it above.
u32 level_named(Vec3 n) {
  const f64 turn = static_cast<f64>(std::atan2(n.z, n.x)) * 8.0 / 3.14159265358979;
  const i32 sixteenths = static_cast<i32>(std::lround(turn));
  return static_cast<u32>((sixteenths + 16) % 16);
}

// The level each world tile of the rings is drawn at.
HashMap<u64, u8> ring_levels(const TerrainTileSet& set) {
  HashMap<u64, u8> out;
  for (u32 l = set.far_count() + 1; l < set.level_count(); ++l) {
    for (const TerrainChunk& c : set.chunks(l))
      out.insert(place_of(c), static_cast<u8>(l));
  }
  return out;
}

}  // namespace

TEST_CASE("world tiles: the coarser tile carries the seam between two rings only when asked") {
  const WorldDesc world{};
  CHECK(terrain_tiles_desc(world, 3).seam_coarse_side == 0);
  {
    RestoreSeamCoarseSide restore;
    REQUIRE(tunables::apply_overrides("renderer.terrain.seam_coarse_side=1"));
    CHECK(terrain_tiles_desc(world, 3).seam_coarse_side == 1);
  }
  CHECK(terrain_tiles_desc(world, 3).seam_coarse_side == 0);
}

TEST_CASE("world tiles: a tile beside finer ones meets their whole edges with fans") {
  // The case of the coarser edge above, turned round: tile (0, 0) at level 1 with every choice of
  // its four sides at level 2, and its corners with them or finer by the diagonal alone. A cell is
  // 2, 4, 8 or 16 of the finer ones, and a tile is down to one cell, whose triangles have two sides
  // to split.
  struct Ratio {
    u32 cells = 0;
    u32 finer = 0;
  };
  const Ratio ratios[] = {{8, 16}, {4, 16}, {2, 16}, {1, 16}, {2, 4}, {1, 2}};
  const u8 fans_to[4] = {0, 2, 2, 0};
  for (const Ratio r : ratios) {
    const u32 level_cells[4] = {0, r.cells, r.finer, 0};
    const i64 spacing = 8000 / r.cells;
    const u32 pieces = r.finer / r.cells;
    for (u32 choice = 0; choice < 32; ++choice) {
      const bool diagonals = choice >= 16;
      TerrainTileNeighbours n;
      u32 sides = 0;
      for (u32 e = 0; e < 4; ++e) {
        const bool finer = ((choice >> e) & 1u) != 0;
        n.edge[e] = finer ? 2 : 1;
        sides += finer ? 1u : 0u;
      }
      for (u32 k = 0; k < 4; ++k)
        n.corner[k] = diagonals ? u8{2} : std::max(n.edge[k & 1u], n.edge[2 + (k >> 1)]);
      const TerrainTileMesh m = mesh_of(0, 0, 1, r.cells, n, level_cells, 8000, fans_to);
      CAPTURE(r.cells);
      CAPTURE(r.finer);
      CAPTURE(choice);
      // It covers its square once, face up, whatever is split, and adds a triangle for each point.
      i64 flipped = 0;
      CHECK(twice_area(m, spacing, flipped) == 2 * 8000 * 8000);
      CHECK(flipped == 0);
      CHECK(m.own_vertices == (r.cells + 1) * (r.cells + 1));
      const u32 added = sides * r.cells * (pieces - 1);
      CHECK(m.positions.size() == m.own_vertices + added);
      CHECK(m.indices.size() == 3 * (2 * r.cells * r.cells + added));
      const std::set<Segment> boundary = boundary_of(m, spacing);
      CHECK(boundary.size() == sides * r.finer + (4 - sides) * r.cells);
      for (u32 e = 0; e < 4; ++e)
        CHECK(on_edge(boundary, e).size() == (n.edge[e] == 2 ? r.finer : r.cells));
      // Every vertex on a finer side is drawn from the finer level, at a point of its lattice, from
      // the height the ground has there; every other from the tile's own.
      u32 bad = 0;
      for (u32 v = 0; v < m.positions.size(); ++v) {
        const Point p = point_of(m, v, spacing);
        const bool x0 = p.first == 0, x1 = p.first == 8000, z0 = p.second == 0,
                   z1 = p.second == 8000;
        u8 want = 1;
        if ((x0 || x1) && (z0 || z1)) {
          want = n.corner[(x1 ? 1u : 0u) + (z1 ? 2u : 0u)];
        } else if (x0 || x1 || z0 || z1) {
          want = n.edge[x0 ? 0 : x1 ? 1 : z0 ? 2 : 3];
        }
        bad += m.drawn_from[v] != want ? 1u : 0u;
        bad += (m.locked[v] != 0) != (x0 || x1 || z0 || z1) ? 1u : 0u;
        if (want == 2) {
          bad += p.first % (8000 / r.finer) != 0 || p.second % (8000 / r.finer) != 0 ? 1u : 0u;
          bad += !(m.normals[v].y < -0.5f) || level_named(m.normals[v]) != 2 ? 1u : 0u;
        }
        if (v >= m.own_vertices) {
          const i64 fine = 8000 / r.finer;
          bad += m.lattice_i[v] * fine != p.first || m.lattice_j[v] * fine != p.second ? 1u : 0u;
        }
        bad += m.positions[v].y != wave_at(static_cast<f64>(p.first) / 1000.0,
                                           static_cast<f64>(p.second) / 1000.0)
                   ? 1u
                   : 0u;
      }
      CHECK(bad == 0);
      if ((choice & 2u) == 0) continue;
      // The finer tile past +x has its whole edge, the same segments, and is what it is with no
      // coarser tile beside it: nothing along that edge named, nothing in its key.
      TerrainTileNeighbours beside;
      beside.edge[0] = 1;
      beside.corner[0] = beside.corner[2] = 1;
      const TerrainTileMesh fine = mesh_of(1, 0, 2, r.finer, beside, level_cells, 8000, fans_to);
      std::set<Segment> shared;
      for (const Segment& s : boundary_of(fine, 8000 / r.finer))
        if (s.first.first == 8000 && s.second.first == 8000) shared.insert(s);
      CHECK(shared.size() == r.finer);
      CHECK(shared == on_edge(boundary, 1));
      u32 named = 0;
      for (const u8 from : fine.drawn_from)
        named += from != 2 ? 1u : 0u;
      CHECK(named == 0);
    }
  }
}

TEST_CASE("world tiles: a tile between a far level and a finer ring meets both") {
  // A ring's tile of 8 cells at level 2, each side its own level, a far level's of 4 cells (level
  // 1) or a finer ring's of 16 (level 3): the far level's side is dropped onto its lattice as ever,
  // the finer ring's is met with fans, and a corner with the far level round it is the far level's.
  const u32 level_cells[4] = {0, 4, 8, 16};
  const u8 fans_to[4] = {0, 0, 3, 3};
  for (u32 choice = 0; choice < 81; ++choice) {
    TerrainTileNeighbours n;
    u32 rest = choice;
    for (u32 e = 0; e < 4; ++e, rest /= 3)
      n.edge[e] = static_cast<u8>(1 + rest % 3);
    for (u32 k = 0; k < 4; ++k) {
      const u8 a = n.edge[k & 1u];
      const u8 b = n.edge[2 + (k >> 1)];
      n.corner[k] = a == 1 || b == 1 ? u8{1} : std::max(a, b);
    }
    CAPTURE(choice);
    const TerrainTileMesh m = mesh_of(0, 0, 2, 8, n, level_cells, 8000, fans_to);
    i64 flipped = 0;
    CHECK(twice_area(m, 1000, flipped) == 2 * 8000 * 8000);
    CHECK(flipped == 0);
    const std::set<Segment> boundary = boundary_of(m, 1000);
    u32 segments = 0;
    for (u32 e = 0; e < 4; ++e) {
      CHECK(on_edge(boundary, e).size() == level_cells[n.edge[e]]);
      segments += level_cells[n.edge[e]];
    }
    CHECK(boundary.size() == segments);
    u32 bad = 0;
    for (u32 v = 0; v < m.positions.size(); ++v) {
      const Point p = point_of(m, v, 1000);
      const bool on_x = p.first == 0 || p.first == 8000;
      const bool on_z = p.second == 0 || p.second == 8000;
      if (on_x && on_z)
        bad += m.drawn_from[v] !=
                       n.corner[(p.first != 0 ? 1u : 0u) + (p.second != 0 ? 2u : 0u)]
                   ? 1u
                   : 0u;
    }
    CHECK(bad == 0);
  }
}

TEST_CASE("world tiles: fans reach across a thin ring, and a pair out of step has none") {
  const TerrainDesc grid = grid_desc();  // the sets keep its address
  std::string error;
  // The middle ring from 1.5 to 2 tiles: with the camera at a tile's centre the tile a step out is
  // the innermost ring's and the next one the outermost's.
  TerrainTilesDesc thin = small_far_tiles();
  thin.radius[1] = 2.0f;
  thin.seam_coarse_side = 1;
  REQUIRE_MESSAGE(validate_terrain_tiles(thin, &error), error);
  TerrainTileSet across;
  REQUIRE_MESSAGE(across.build(grid, thin, k_waves, ground_at(4.0f, 4.0f), nullptr, &error), error);
  check_tiling(across, "a ring thinner than a tile");
  const Tiling t = tiling(across);
  CHECK(t.names_differ == 0);
  CHECK(t.most_pieces == 4);  // a 2 m cell beside 50 cm ones

  // The rings as they are, with one tile the world left a ring behind: the outermost ring's beside
  // the innermost's, which no slot of the outermost was sized for. The finer tile drops its edge as
  // it does with the switch off, and the ground is still covered once.
  TerrainTilesDesc rings = small_far_tiles();
  rings.seam_coarse_side = 1;
  const WorldPos camera = ground_at(4.0f, 4.0f);
  TerrainTileSet set;
  REQUIRE_MESSAGE(set.build(grid, rings, k_waves, camera, nullptr, &error), error);
  CHECK(tiling(set).most_pieces == 2);
  Vector<TerrainTile> tiles;
  terrain_tiles_round(rings, camera, tiles);
  bool behind = false;
  for (TerrainTile& tile : tiles) {
    if (tile.x != 2 || tile.z != 0) continue;
    REQUIRE(tile.ring == 1);
    tile.ring = 2;
    behind = true;
  }
  REQUIRE(behind);
  REQUIRE(set.set_tiles(std::span<const TerrainTile>(tiles.data(), tiles.size())));
  const TerrainRingLayout target = set.next_layout(camera, set.layout());
  set.prepare(target);
  u32 moved = 0;
  REQUIRE_MESSAGE(set.update(camera, 0.0, target, {}, nullptr, moved, &error), error);
  u32 level = 0;
  u32 index = 0;
  REQUIRE(set.find(1, 0, level, index));
  TerrainTileMeshSpec spec;
  REQUIRE(set.chunk_spec(level, index, spec));
  REQUIRE(spec.level == set.level_of_ring(0));
  REQUIRE(spec.neighbours.edge[1] == set.level_of_ring(2));  // the premise: the pair is there
  CHECK(set.chunks(level)[index].fans.empty());
  check_tiling(set, "a tile a ring behind");
  const Tiling late = tiling(set);
  CHECK(late.names_differ == 0);
  CHECK(late.most_pieces == 2);
}

TEST_CASE("world tiles: with the coarser side carrying no tile is built for a coarser ring's") {
  // What roadmap W20 is for. Over a flight, the tiles built again at the level they had, with no
  // far level beside them before or after: which of them had a finer tile come, go or change round
  // them, and which had only a coarser one. Counted from the levels the tiles are drawn at, not
  // from their keys.
  struct Count {
    u32 rebuilds = 0;
    u32 built = 0;
    u32 for_finer = 0;
    u32 for_coarser = 0;
  };
  const auto fly = [](const TerrainTilesDesc& t) {
    Count n;
    const TerrainDesc grid = grid_desc();  // the set keeps its address
    TerrainTileSet set;
    std::string error;
    REQUIRE_MESSAGE(set.build(grid, t, k_waves, ground_at(1.0f, 2.0f), nullptr, &error), error);
    Vector<TerrainTile> held;
    terrain_tiles_round(t, ground_at(1.0f, 2.0f), held);
    for (u32 step = 1; step <= 60; ++step) {
      const HashMap<u64, u8> before = ring_levels(set);
      const f32 along = static_cast<f32>(step);
      if (!fly_to(set, held, 1.0f + 2.7f * along, 2.0f + 1.1f * along)) continue;
      REQUIRE(set.changed_only());  // the premise: what it says it added is what it built
      ++n.rebuilds;
      const HashMap<u64, u8> after = ring_levels(set);
      for (u32 l = set.far_count() + 1; l < set.level_count(); ++l) {
        for (const u32 index : set.added(l)) {
          ++n.built;
          const TerrainChunk& c = set.chunks(l)[index];
          const u8* was = before.find_value(place_of(c));
          if (was == nullptr || *was != l) continue;  // its own level changed
          bool far = false;
          bool finer = false;
          for (i32 dz = -1; dz <= 1; ++dz) {
            for (i32 dx = -1; dx <= 1; ++dx) {
              if (dx == 0 && dz == 0) continue;
              TerrainChunk at;
              at.i = c.i + dx;
              at.j = c.j + dz;
              const u8* a = before.find_value(place_of(at));
              const u8* b = after.find_value(place_of(at));
              if (a == nullptr || b == nullptr) {
                far = true;  // no ring's: a far level's
              } else if (*a != *b && (*a > l || *b > l)) {
                finer = true;
              }
            }
          }
          if (far) continue;
          (finer ? n.for_finer : n.for_coarser) += 1;
        }
      }
    }
    return n;
  };
  TerrainTilesDesc t = small_far_tiles();
  SUBCASE("beside cut far tiles") {}
  SUBCASE("beside whole far tiles") { t.far_whole_tiles = 1; }
  const Count off = fly(t);
  t.seam_coarse_side = 1;
  const Count on = fly(t);
  MESSAGE("the rings' tiles built over "
          << off.rebuilds << " rebuilds: " << off.built << " with the finer side carrying and "
          << on.built << " with the coarser; at an unchanged level, for a finer tile beside them "
          << off.for_finer << " and " << on.for_finer << ", for a coarser one alone "
          << off.for_coarser << " and " << on.for_coarser);
  CHECK(off.rebuilds > 30);
  CHECK(on.rebuilds == off.rebuilds);
  CHECK(off.for_coarser > 0);  // the premise: what W20 is about happens on this flight
  CHECK(on.for_coarser == 0);
  CHECK(on.for_finer > 0);  // and the coarser side is what is built in its place
}

namespace {

// Flat ground with one point that rises 5 m at time 1.
struct Riser {
  i64 x_mm = 0;
  i64 z_mm = 0;
};
bool riser_heights(const void* state, f64 time_s, i64 spacing_mm, i64, i32 i0, i32 j0, u32 nx,
                   u32 nz, u32, u32, std::span<f32> out) noexcept {
  const Riser& r = *static_cast<const Riser*>(state);
  if (out.size() != static_cast<usize>(nx) * nz) return false;
  for (u32 z = 0; z < nz; ++z) {
    for (u32 x = 0; x < nx; ++x) {
      const bool there = (i0 + static_cast<i64>(x)) * spacing_mm == r.x_mm &&
                         (j0 + static_cast<i64>(z)) * spacing_mm == r.z_mm;
      out[static_cast<usize>(z) * nx + x] = there && time_s >= 1.0 ? 5.0f : 0.0f;
    }
  }
  return true;
}
constexpr scene_gen::TileSourceOps k_riser_ops{.heights = &riser_heights};

}  // namespace

TEST_CASE("world tiles: a level's padding holds the coarser tiles' fans it draws") {
  // A fan's points are drawn from the finer level's field and are none of the coarser tile's own
  // lattice, so neither level's own rests bound them. The one place only a fan's rest can show it:
  // the middle of an edge between a finer tile that stays and a coarser one built later, when the
  // ground there is another.
  const TerrainDesc grid = grid_desc();  // the sets keep its address
  TerrainTilesDesc t = small_tiles();
  t.seam_coarse_side = 1;
  std::string error;
  const auto update = [&](TerrainTileSet& set, f32 x, f64 time_s, u32& moved) {
    Vector<TerrainTile> tiles;
    terrain_tiles_round(t, ground_at(x, 2.0f), tiles);
    if (!set.set_tiles(std::span<const TerrainTile>(tiles.data(), tiles.size()))) return false;
    const TerrainRingLayout target = set.next_layout(ground_at(x, 2.0f), set.layout());
    set.prepare(target);
    REQUIRE_MESSAGE(set.update(ground_at(x, 2.0f), time_s, target, {}, nullptr, moved, &error),
                    error);
    return true;
  };
  // Where that is, on ground that does not matter: the coarser tile's +x or -x side.
  f32 to_x = 0.0f;
  Riser riser;
  bool found = false;
  for (u32 k = 1; k <= 16 && !found; ++k) {
    TerrainTileSet set;
    REQUIRE_MESSAGE(set.build(grid, t, k_waves, ground_at(1.0f, 2.0f), nullptr, &error), error);
    const HashMap<u64, u8> before = ring_levels(set);
    to_x = 1.0f + 0.5f * static_cast<f32>(k);
    u32 moved = 0;
    if (!update(set, to_x, 0.0, moved)) continue;
    REQUIRE(set.changed_only());
    const HashMap<u64, u8> after = ring_levels(set);
    const u32 coarse = set.level_of_ring(1);
    const u8 fine = static_cast<u8>(set.level_of_ring(0));
    for (const u32 index : set.added(coarse)) {
      const TerrainChunk& c = set.chunks(coarse)[index];
      for (const i32 side : {-1, 1}) {
        TerrainChunk beside;
        beside.i = c.i + side;
        beside.j = c.j;
        const u8* was = before.find_value(place_of(beside));
        const u8* is = after.find_value(place_of(beside));
        if (found || was == nullptr || is == nullptr || *was != fine || *is != fine) continue;
        found = true;
        riser.x_mm = static_cast<i64>(c.i + (side > 0 ? 1 : 0)) * 8000;
        riser.z_mm = static_cast<i64>(c.j) * 8000 + 3500;  // on the 50 cm lattice, not the 1 m one
      }
    }
  }
  REQUIRE(found);

  const scene_gen::TileSource source{&k_riser_ops, &riser};
  TerrainTileSet set;
  REQUIRE_MESSAGE(set.build(grid, t, source, ground_at(1.0f, 2.0f), nullptr, &error), error);
  u32 moved = 0;
  REQUIRE(update(set, to_x, 1.0, moved));
  const u32 fine = set.level_of_ring(0);
  const gfx::TerrainField window = set.field_window(fine, set.layout());
  const Vector<f32> flat(static_cast<usize>(window.nx) * window.nz, 0.0f);  // the field at time 0
  const std::span<const f32> field(flat.data(), flat.size());
  const Vector<TerrainChunk>& own = set.chunks(fine);
  // The premise: the finer level's own tiles were all built flat there.
  CHECK(TerrainLevelSet::padding_of(std::span<const TerrainChunk>(own.data(), own.size()), field,
                                    window) == 0.0);
  CHECK(set.padding(fine, field, window) == 5.0);
  CHECK(set.padding_added(fine, field, window) == 5.0);
  CHECK(((moved >> fine) & 1u) == 1u);

  // Over a flight, every level a new tile's fans are drawn from is one the rebuild says it moved,
  // which is what has its padding measured again.
  u32 fans = 0;
  u32 silent = 0;
  for (u32 step = 1; step <= 40; ++step) {
    moved = 0;
    if (!update(set, to_x + 2.7f * static_cast<f32>(step), 0.0, moved)) continue;
    for (u32 l = 1; l < set.level_count(); ++l) {
      for (const u32 index : set.added(l)) {
        for (const TerrainFanRest& f : set.chunks(l)[index].fans) {
          ++fans;
          silent += ((moved >> f.level) & 1u) == 0 ? 1u : 0u;
        }
      }
    }
  }
  CHECK(fans > 0);
  CHECK(silent == 0);
}

TEST_CASE("world tiles: a rebuild says it moved the level a new tile's fans are drawn from") {
  // A coarser tile comes back beside a finer one that stayed. Nothing of the finer level is built
  // or let go, so the new tile's fans alone say that its padding has to be measured again: by a
  // rebuild of what changed, and by the whole one.
  const TerrainDesc grid = grid_desc();  // the set keeps its address
  TerrainTilesDesc t = small_tiles();
  t.seam_coarse_side = 1;
  bool whole = false;
  SUBCASE("a rebuild of what changed") {}
  SUBCASE("a whole one, past a level's budget") { whole = true; }
  const WorldPos camera = ground_at(4.0f, 4.0f);
  std::string error;
  TerrainTileSet set;
  REQUIRE_MESSAGE(set.build(grid, t, k_waves, camera, nullptr, &error), error);
  const u32 fine = set.level_of_ring(0);
  Vector<TerrainTile> all;
  terrain_tiles_round(t, camera, all);
  Vector<TerrainTile> without;
  for (const TerrainTile& tile : all) {
    if (tile.x != 2 || tile.z != 0) without.push_back(tile);
  }
  REQUIRE(without.size() + 1 == all.size());
  if (whole) {
    // A world that lets nothing go: the outermost ring past half its slots.
    const u32 round = all.size();
    for (i32 z = -9; z <= 9; ++z) {
      for (i32 x = -9; x <= 9; ++x) {
        bool there = false;
        for (u32 k = 0; k < round; ++k)
          there = there || (all[k].x == x && all[k].z == z);
        if (!there) all.push_back(TerrainTile{x, z, 2});
      }
    }
  }
  const auto hand = [&](const Vector<TerrainTile>& tiles) {
    REQUIRE(set.set_tiles(std::span<const TerrainTile>(tiles.data(), tiles.size())));
    const TerrainRingLayout target = set.next_layout(camera, set.layout());
    set.prepare(target);
    u32 mask = 0;
    REQUIRE_MESSAGE(set.update(camera, 0.0, target, {}, nullptr, mask, &error), error);
    return mask;
  };
  (void)hand(without);
  u32 level = 0;
  u32 index = 0;
  REQUIRE_FALSE(set.find(2, 0, level, index));
  HashMap<u64, u64> keys;
  for (const TerrainChunk& c : set.chunks(fine))
    keys.insert(place_of(c), c.key);

  const u32 moved = hand(all);
  REQUIRE(set.changed_only() == !whole);
  // The premise: the finer level has the tiles it had, and the new one has fans drawn from it.
  REQUIRE(set.chunks(fine).size() == keys.size());
  for (const TerrainChunk& c : set.chunks(fine)) {
    const u64* key = keys.find_value(place_of(c));
    REQUIRE(key != nullptr);
    REQUIRE(*key == c.key);
  }
  REQUIRE(set.find(2, 0, level, index));
  bool fans = false;
  for (const TerrainFanRest& f : set.chunks(level)[index].fans)
    fans = fans || f.level == fine;
  REQUIRE(fans);
  CHECK(((moved >> fine) & 1u) == 1u);
}

TEST_CASE("world tiles: a slot holds a tile with a fan on every side") {
  // The first layout need not hold one, and a tile past its slot stops the rings for good: so the
  // set sizes a slot by one it builds for that. Here every ring's tile that carries fans is built
  // with four over the ground itself, and must fit what the set reserved.
  const TerrainDesc grid = grid_desc();  // the set keeps its address
  TerrainTilesDesc t = small_tiles();
  SUBCASE("beside the ring inside it") {}
  SUBCASE("across a ring thinner than a tile") { t.radius[1] = 2.0f; }
  t.seam_coarse_side = 1;
  TerrainTileSet set;
  std::string error;
  REQUIRE_MESSAGE(set.build(grid, t, k_waves, ground_at(1.0f, 2.0f), nullptr, &error), error);
  const u32 level_cells[4] = {0, terrain_tile_cells(t, 2), terrain_tile_cells(t, 1),
                              terrain_tile_cells(t, 0)};
  u32 checked = 0;
  for (u32 l = 1; l + 1 < set.level_count(); ++l) {
    TerrainTileMeshSpec derived;
    REQUIRE(set.chunks(l).size() > 0);
    REQUIRE(set.chunk_spec(l, 0, derived));
    const u8 finest = derived.fans_to[l];
    REQUIRE(finest > l);
    TerrainTileNeighbours n;
    for (u32 e = 0; e < 4; ++e)
      n.edge[e] = n.corner[e] = finest;
    for (const i32 x : {0, 3, -5}) {
      const TerrainTileMesh m =
          mesh_of(x, 1 - x, static_cast<u8>(l), level_cells[l], n, level_cells, 8000,
                  derived.fans_to);
      REQUIRE(m.positions.size() > m.own_vertices);
      geometry::ClusterLodOptions options;  // as the set builds a tile's DAG
      options.up = Vec3{0.0f, 1.0f, 0.0f};
      geometry::AttributeSource attributes;
      attributes.normals = std::span<const Vec3>(m.normals.data(), m.normals.size());
      attributes.uvs = std::span<const Vec2>(m.uvs.data(), m.uvs.size());
      attributes.locked = std::span<const u8>(m.locked.data(), m.locked.size());
      geometry::ClusterLodMesh lod;
      REQUIRE_MESSAGE(geometry::build_cluster_lod(
                          std::span<const Vec3>(m.positions.data(), m.positions.size()),
                          std::span<const u32>(m.indices.data(), m.indices.size()), options, lod,
                          &error, attributes),
                      error);
      const TerrainTileSet::Capacity c = set.capacity(l);
      CAPTURE(l);
      CAPTURE(x);
      CHECK(lod.mesh.clusters.size() <= c.clusters_per_slot);
      CHECK(u64{lod.mesh.vertices.size()} * c.slots <= c.vertices);
      CHECK(u64{lod.mesh.triangles.size()} * c.slots <= c.triangles);
      ++checked;
    }
  }
  CHECK(checked == 6);
}

TEST_CASE("world tiles: with the finer side carrying a tile's mesh and key are as they were") {
  // The switch off, the default: over every choice of a tile's sides, and with a far tile's hole,
  // the bytes of its mesh and its key. The heights are eighths of whole numbers, and the normals
  // that name a level are left out, so that no C library decides a byte.
  // The hash is this case's on the tree **before** the rule (2026-12-25; the same under MSVC, Clang
  // and GCC), never one taken with it: a value that moves says the default is no longer that tree's.
  constexpr u64 k_mesh_bytes = 8632970751107924478ull;
  const u32 level_cells[4] = {0, 4, 8, 16};
  u64 hash = 0;
  for (u32 choice = 0; choice < 4 * 81; ++choice) {
    TerrainTileMeshSpec spec;
    spec.x = 3;
    spec.z = -2;
    spec.level = static_cast<u8>(1 + choice / 81 % 3);
    const bool holed = choice >= 3 * 81;
    if (holed) {
      spec.hole_mask = 0b0110;
      spec.hole_side = 2;
      spec.hole_cells = 2;
    }
    spec.cells = level_cells[spec.level];
    spec.spacing_mm = 8000 / spec.cells;
    spec.uv_size_mm = 128000;
    u32 rest = choice % 81;
    for (u32 e = 0; e < 4; ++e, rest /= 3)
      spec.neighbours.edge[e] = static_cast<u8>(1 + rest % 3);
    for (u32 k = 0; k < 4; ++k)
      spec.neighbours.corner[k] =
          std::min(spec.neighbours.edge[k & 1u], spec.neighbours.edge[2 + (k >> 1)]);
    for (u32 l = 0; l < 4; ++l)
      spec.level_cells[l] = level_cells[l];
    const u32 a = spec.cells + 3;
    Vector<f32> h(static_cast<usize>(a) * a);
    for (u32 p = 0; p < h.size(); ++p)
      h[p] = static_cast<f32>((p % a * 7 + p / a * 13) % 17) * 0.125f;
    TerrainTileMesh m;
    build_terrain_tile_mesh(spec, std::span<const f32>(h.data(), h.size()), m);
    hash = hash_combine(hash, terrain_tile_key(spec));
    hash = hash_combine(hash, hash_bytes(m.positions.data(), m.positions.size() * sizeof(Vec3)));
    hash = hash_combine(hash, hash_bytes(m.uvs.data(), m.uvs.size() * sizeof(Vec2)));
    hash = hash_combine(hash, hash_bytes(m.locked.data(), m.locked.size()));
    hash = hash_combine(hash, hash_bytes(m.indices.data(), m.indices.size() * sizeof(u32)));
    hash = hash_combine(hash, hash_bytes(m.lattice_i.data(), m.lattice_i.size() * sizeof(i32)));
    hash = hash_combine(hash, hash_bytes(m.lattice_j.data(), m.lattice_j.size() * sizeof(i32)));
    hash = hash_combine(hash, hash_bytes(m.drawn_from.data(), m.drawn_from.size()));
    for (u32 v = 0; v < m.normals.size(); ++v) {
      if (m.drawn_from[v] == spec.level)
        hash = hash_combine(hash, hash_bytes(&m.normals[v], sizeof(Vec3)));
    }
  }
  CHECK(hash == k_mesh_bytes);
}

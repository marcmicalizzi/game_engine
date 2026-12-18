// A live grid body's levels fit to its state (roadmap W241; systems/water/live_levels.h;
// docs/experiments/live-grid-levels.md): the per-cell range the pool's water stage can stand a
// vertex in, the pyramid over it, a sphere's cover, and a grid's DAG with its errors fitted, which
// keeps the DAG's two properties under any state and bounds what a coarse cluster loses. No device.
#include <systems/water/live_levels.h>

#include <domain/geometry/cluster_lod.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::water;

namespace {

// A grid as the renderer gives the stage one (gpu_scene.cpp, `make_water_live`): cell (0, 0)'s
// low corner half the grid back from the instance, the dry depth the solver's, the rim's park.
LiveLevelGrid grid_of(u32 nx, u32 nz, f32 cell_m, f32 level_offset) {
  LiveLevelGrid grid;
  grid.nx = nx;
  grid.nz = nz;
  grid.cell_m = cell_m;
  grid.level_offset = level_offset;
  grid.origin_x = static_cast<f32>(-0.5 * static_cast<f64>(cell_m) * static_cast<f64>(nx));
  grid.origin_z = static_cast<f32>(-0.5 * static_cast<f64>(cell_m) * static_cast<f64>(nz));
  grid.dry_depth_m = 1.0e-9f;
  grid.park_m = 0.05f;
  return grid;
}

// The body's rest pose as water::build_grid_mesh lays it: a vertex at every cell's centre, parked
// flat at `rest_y`, two triangles a quad cut from (i + 1, j) to (i, j + 1).
void grid_mesh(const LiveLevelGrid& grid, f32 rest_y, Vector<Vec3>& positions,
               Vector<u32>& indices) {
  positions.clear();
  indices.clear();
  for (u32 j = 0; j < grid.nz; ++j) {
    for (u32 i = 0; i < grid.nx; ++i) {
      const f32 x = grid.origin_x + (static_cast<f32>(i) + 0.5f) * grid.cell_m;
      const f32 z = grid.origin_z + (static_cast<f32>(j) + 0.5f) * grid.cell_m;
      positions.push_back(Vec3{x, rest_y, z});
    }
  }
  for (u32 j = 0; j + 1 < grid.nz; ++j) {
    for (u32 i = 0; i + 1 < grid.nx; ++i) {
      const u32 a = j * grid.nx + i;
      indices.push_back(a);
      indices.push_back(a + grid.nx);
      indices.push_back(a + 1);
      indices.push_back(a + 1);
      indices.push_back(a + grid.nx);
      indices.push_back(a + grid.nx + 1);
    }
  }
}

// The cell a rest-pose vertex stands over, as the stage finds it.
u32 cell_index(const LiveLevelGrid& grid, Vec3 p) {
  const f32 fx = std::floor((p.x - grid.origin_x) / grid.cell_m);
  const f32 fz = std::floor((p.z - grid.origin_z) / grid.cell_m);
  const u32 x = static_cast<u32>(std::clamp(fx, 0.0f, static_cast<f32>(grid.nx - 1)));
  const u32 z = static_cast<u32>(std::clamp(fz, 0.0f, static_cast<f32>(grid.nz - 1)));
  return z * grid.nx + x;
}

// A fixed stream of numbers in [0, 1), so the cases draw the same states on every toolchain.
struct Lcg {
  u32 state = 12345u;
  f32 next() {
    state = state * 1664525u + 1013904223u;
    return static_cast<f32>(state >> 8) / 16777216.0f;
  }
};

// The exact extremes of the ranges of cells [x0, x1] x [z0, z1].
LiveHeightRange brute_range(const LiveLevelGrid& grid, const Vector<f32>& bed,
                            const Vector<f32>& depth, u32 x0, u32 x1, u32 z0, u32 z1) {
  LiveHeightRange out = live_vertex_range(grid, bed, depth, x0, z0);
  for (u32 z = z0; z <= z1; ++z) {
    for (u32 x = x0; x <= x1; ++x) {
      const LiveHeightRange r = live_vertex_range(grid, bed, depth, x, z);
      out.lo = std::min(out.lo, r.lo);
      out.hi = std::max(out.hi, r.hi);
    }
  }
  return out;
}

bool same_bits(f32 a, f32 b) {
  u32 ua = 0;
  u32 ub = 0;
  std::memcpy(&ua, &a, sizeof(ua));
  std::memcpy(&ub, &b, sizeof(ub));
  return ua == ub;
}

bool same_sphere(Vec4 a, Vec4 b) {
  return same_bits(a.x, b.x) && same_bits(a.y, b.y) && same_bits(a.z, b.z) && same_bits(a.w, b.w);
}

}  // namespace

TEST_CASE("live levels: a cell's range is where the pool's water stage can stand its vertex") {
  // Five cells in a row and two more rows: the stage's six neighbours and its diagonal's sense.
  const LiveLevelGrid grid = grid_of(5, 3, 0.25f, -0.4f);
  Vector<f32> bed(15u, 0.1f);
  Vector<f32> depth(15u, 0.0f);
  const u32 wet_cell = 1u * 5u + 1u;  // one wet cell, (1, 1)
  depth[wet_cell] = 0.5f;
  const f32 wet_level = grid.level_offset + bed[wet_cell] + depth[wet_cell];
  const f32 ground = grid.level_offset + 0.1f;

  // The wet cell: the stage's own float, both ends.
  const LiveHeightRange wet = live_vertex_range(grid, bed, depth, 1, 1);
  CHECK(same_bits(wet.lo, wet_level));
  CHECK(same_bits(wet.hi, wet_level));

  // A dry neighbour (+x): at its ground or under it, never under the wet level less the park.
  const LiveHeightRange beside = live_vertex_range(grid, bed, depth, 2, 1);
  CHECK(same_bits(beside.hi, ground));
  CHECK(same_bits(beside.lo, std::min(ground - grid.park_m, wet_level - grid.park_m)));

  // A dry bank standing over the water (-z of (1, 2) is the wet cell): the stage carries the wet
  // level less the park under its ground, so the range reaches down to that and up to its ground.
  const u32 bank_cell = 2u * 5u + 1u;  // (1, 2)
  bed[bank_cell] = 0.8f;               // its ground 0.4 m, over the wet level's 0.2 m
  const LiveHeightRange bank = live_vertex_range(grid, bed, depth, 1, 2);
  CHECK(same_bits(bank.lo, wet_level - grid.park_m));
  CHECK(same_bits(bank.hi, grid.level_offset + bed[bank_cell]));
  bed[bank_cell] = 0.1f;

  // (2, 0) sees the wet cell across the mesh's diagonal, (-x, +z): the stage reads it.
  const LiveHeightRange diagonal = live_vertex_range(grid, bed, depth, 2, 0);
  CHECK(same_bits(diagonal.hi, ground));

  // (0, 0) sees it only across the other diagonal, (+x, +z), which the stage does not read: parked,
  // the stage's own float, both ends.
  const LiveHeightRange other = live_vertex_range(grid, bed, depth, 0, 0);
  CHECK(same_bits(other.lo, ground - grid.park_m));
  CHECK(same_bits(other.hi, ground - grid.park_m));

  // Far from water: parked.
  const LiveHeightRange far = live_vertex_range(grid, bed, depth, 4, 2);
  CHECK(same_bits(far.lo, ground - grid.park_m));
  CHECK(same_bits(far.hi, ground - grid.park_m));

  // A cell holding exactly the dry depth is dry to the stage (`h > dry`).
  depth[wet_cell] = grid.dry_depth_m;
  const LiveHeightRange at_dry = live_vertex_range(grid, bed, depth, 1, 1);
  CHECK(same_bits(at_dry.hi, ground - grid.park_m));
}

TEST_CASE("live levels: the pyramid's texels are the extremes of the cells under them") {
  // Odd sides, so the last texel of a level covers one cell's column.
  const LiveLevelGrid grid = grid_of(13, 7, 0.5f, -1.0f);
  Vector<f32> bed(13u * 7u, 0.0f);
  Vector<f32> depth(13u * 7u, 0.0f);
  Lcg lcg;
  for (u32 i = 0; i < bed.size(); ++i) {
    bed[i] = lcg.next();
    depth[i] = lcg.next() < 0.4f ? 0.0f : lcg.next();
  }
  LiveLevelPyramid pyramid;
  std::string error;
  REQUIRE_MESSAGE(build_live_level_pyramid(grid, bed, depth, pyramid, &error), error);
  REQUIRE(pyramid.width.size() == 5);  // 13 x 7, 7 x 4, 4 x 2, 2 x 1, 1 x 1
  CHECK(pyramid.width.back() == 1);
  CHECK(pyramid.height.back() == 1);
  u32 checked = 0;
  for (u32 level = 0; level < pyramid.width.size(); ++level) {
    const u32 side = u32{1} << level;
    for (u32 tz = 0; tz < pyramid.height[level]; ++tz) {
      for (u32 tx = 0; tx < pyramid.width[level]; ++tx) {
        const u32 x1 = std::min((tx + 1) * side, grid.nx) - 1;
        const u32 z1 = std::min((tz + 1) * side, grid.nz) - 1;
        const LiveHeightRange expect = brute_range(grid, bed, depth, tx * side, x1, tz * side, z1);
        const LiveHeightRange got =
            pyramid.texels[pyramid.first[level] + tz * pyramid.width[level] + tx];
        CHECK(same_bits(got.lo, expect.lo));
        CHECK(same_bits(got.hi, expect.hi));
        ++checked;
      }
    }
  }
  CHECK(checked == 91 + 28 + 8 + 2 + 1);

  // The refusals: an empty grid, and a depth that is not a float a cell.
  LiveLevelPyramid none;
  CHECK_FALSE(build_live_level_pyramid(grid_of(0, 4, 0.5f, 0.0f), {}, {}, none, &error));
  Vector<f32> short_depth(13u * 7u - 1u, 0.0f);
  CHECK_FALSE(build_live_level_pyramid(grid, bed, short_depth, none, &error));
}

TEST_CASE("live levels: a cover holds its sphere's cells; a sphere inside another reads less") {
  const LiveLevelGrid grid = grid_of(40, 24, 0.25f, -0.5f);
  Vector<f32> bed(40u * 24u, 0.0f);
  Vector<f32> depth(40u * 24u, 0.0f);
  Lcg lcg;
  for (u32 i = 0; i < bed.size(); ++i) {
    bed[i] = 0.3f * lcg.next();
    depth[i] = lcg.next() < 0.5f ? 0.0f : 0.6f * lcg.next();
  }
  LiveLevelPyramid pyramid;
  std::string error;
  REQUIRE_MESSAGE(build_live_level_pyramid(grid, bed, depth, pyramid, &error), error);
  const f32 half_x = 0.5f * 0.25f * 40.0f;
  const f32 half_z = 0.5f * 0.25f * 24.0f;
  u32 nested = 0;
  for (u32 trial = 0; trial < 400; ++trial) {
    const Vec4 outer{(2.0f * lcg.next() - 1.0f) * half_x, -1.0f,
                     (2.0f * lcg.next() - 1.0f) * half_z, 0.05f + 3.0f * lcg.next()};
    const LiveLevelCover cover = live_level_cover(grid, pyramid, outer);
    // At most two texels a side.
    CHECK(cover.x1 - cover.x0 <= 1);
    CHECK(cover.z1 - cover.z0 <= 1);
    // The cover's span holds every cell whose centre lies in the sphere's square (grown by the
    // cell the rule adds).
    const auto clamp_cell = [](f32 f, u32 count) {
      return static_cast<u32>(std::clamp(f, 0.0f, static_cast<f32>(count - 1)));
    };
    const f32 low_x = std::floor((outer.x - outer.w - grid.origin_x) / grid.cell_m);
    const f32 high_x = std::floor((outer.x + outer.w - grid.origin_x) / grid.cell_m);
    const f32 low_z = std::floor((outer.z - outer.w - grid.origin_z) / grid.cell_m);
    const f32 high_z = std::floor((outer.z + outer.w - grid.origin_z) / grid.cell_m);
    const u32 x0 = clamp_cell(low_x - 1.0f, grid.nx);
    const u32 x1 = clamp_cell(high_x + 1.0f, grid.nx);
    const u32 z0 = clamp_cell(low_z - 1.0f, grid.nz);
    const u32 z1 = clamp_cell(high_z + 1.0f, grid.nz);
    const LiveHeightRange exact = brute_range(grid, bed, depth, x0, x1, z0, z1);
    const f32 span = live_level_span(pyramid, cover);
    CHECK(span >= exact.hi - exact.lo);
    // A sphere inside this one: its span is no more.
    const f32 radius = outer.w * lcg.next();
    const f32 room = outer.w - radius;
    const Vec4 inner{outer.x + room * (2.0f * lcg.next() - 1.0f) * 0.7f, -1.0f,
                     outer.z + room * (2.0f * lcg.next() - 1.0f) * 0.7f, radius};
    const f32 inner_span = live_level_span(pyramid, live_level_cover(grid, pyramid, inner));
    CHECK(inner_span <= span);
    ++nested;
  }
  CHECK(nested == 400);
}

TEST_CASE("live levels: a grid's DAG with its errors fitted stays a DAG under any state") {
  // 64 x 64 cells of 0.5 m, the level 0.4 m over the datum, parked half a metre down.
  const LiveLevelGrid grid = grid_of(64, 64, 0.5f, -0.4f);
  Vector<Vec3> positions;
  Vector<u32> indices;
  grid_mesh(grid, -0.45f, positions, indices);
  geometry::ClusterLodMesh built;
  std::string error;
  REQUIRE_MESSAGE(geometry::build_cluster_lod(positions, indices, geometry::ClusterLodOptions{},
                                              built, &error),
                  error);
  REQUIRE(built.level_cluster_counts.size() >= 3);  // a flat grid simplifies to a few levels
  const u32 cells = 64u * 64u;
  Vector<f32> bed(cells, 0.0f);

  // Three states: a still lake over all of it, a dam's break (the west third 0.4 m deep, the
  // rest dry over the flat bed), and a bowl whose shore crosses the grid.
  Vector<f32> still(cells, 0.4f);
  Vector<f32> dam(cells, 0.0f);
  Vector<f32> bowl_bed(cells, 0.0f);
  Vector<f32> bowl(cells, 0.0f);
  for (u32 j = 0; j < 64; ++j) {
    for (u32 i = 0; i < 64; ++i) {
      const u32 c = j * 64 + i;
      if (i < 21) dam[c] = 0.4f;
      const f32 dx = static_cast<f32>(i) - 31.5f;
      const f32 dz = static_cast<f32>(j) - 31.5f;
      bowl_bed[c] = 0.0008f * (dx * dx + dz * dz);
      bowl[c] = std::max(0.4f - bowl_bed[c], 0.0f);
    }
  }
  struct State {
    const char* name;
    const Vector<f32>* bed;
    const Vector<f32>* depth;
  };
  const State states[3] = {
      {"still", &bed, &still}, {"dam", &bed, &dam}, {"bowl", &bowl_bed, &bowl}};
  const std::span<const geometry::ClusterLodDesc> built_table(built.lod.data(), built.lod.size());
  LiveLevelIndex index;  // built once, where the table is, and read by every fit below
  build_live_level_index(built_table, index);
  REQUIRE(index.cluster_count == built.lod.size());
  CHECK_FALSE(index.runs.empty());
  u32 triangles_at[3] = {0, 0, 0};
  for (u32 s = 0; s < 3; ++s) {
    INFO(std::string(states[s].name));
    LiveLevelPyramid pyramid;
    REQUIRE_MESSAGE(
        build_live_level_pyramid(grid, *states[s].bed, *states[s].depth, pyramid, &error), error);
    geometry::ClusterLodMesh fitted;  // the same build, its table to be fitted
    REQUIRE_MESSAGE(geometry::build_cluster_lod(positions, indices, geometry::ClusterLodOptions{},
                                                fitted, &error),
                    error);
    REQUIRE(fitted.lod.size() == built.lod.size());
    fit_live_levels(grid, pyramid, index, built_table,
                    std::span<geometry::ClusterLodDesc>(fitted.lod.data(), fitted.lod.size()));
    // One index serves every fit: a second fit from it is the same bytes.
    std::vector<geometry::ClusterLodDesc> again(fitted.lod.size());
    fit_live_levels(grid, pyramid, index, built_table, again);
    CHECK(std::memcmp(again.data(), fitted.lod.data(),
                      sizeof(geometry::ClusterLodDesc) * again.size()) == 0);
    // The geometry's own check: level 0 covers the mesh once, own <= parent everywhere, a cut
    // for every threshold, and the cut's triangles never grow with it.
    CHECK_MESSAGE(geometry::validate_cluster_lod(fitted, indices, &error), error);
    // A transition's readers agree: every coarser cluster's own error is the parent error of
    // the clusters it was made from (the builder's transition, the same sphere and error bits),
    // so the cut is crack-free.
    u32 matched = 0;
    for (u32 c = 0; c < built.lod.size(); ++c) {
      if (built.lod[c].level == 0) {
        CHECK(same_bits(fitted.lod[c].own_error, built.lod[c].own_error));
        continue;
      }
      for (u32 f = 0; f < built.lod.size(); ++f) {
        if (!same_sphere(built.lod[f].parent, built.lod[c].own) ||
            !same_bits(built.lod[f].parent_error, built.lod[c].own_error))
          continue;
        CHECK(same_bits(fitted.lod[f].parent_error, fitted.lod[c].own_error));
        ++matched;
      }
    }
    CHECK(matched > 0);
    // Everything the builder left at one transition's error the fit raises, never lowers.
    for (u32 c = 0; c < built.lod.size(); ++c) {
      CHECK(fitted.lod[c].parent_error >= built.lod[c].parent_error);
      CHECK(fitted.lod[c].own_error >= built.lod[c].own_error);
    }
    Vector<u32> cut;
    const u32 drawn = geometry::select_lod_raw(fitted, 0.1f, cut);
    CHECK(drawn > 0);
    for (const u32 c : cut)
      triangles_at[s] += fitted.mesh.clusters[c].triangle_count;
  }
  // At a tenth of a metre: the still lake (every level exactly the level, so every span zero)
  // falls as far as the builder lets it; the dam's 0.45 m front and the bowl's shore keep their
  // finest clusters where they are, so both draw more.
  MESSAGE("triangles of the 0.1 m cut: still " << triangles_at[0] << ", dam " << triangles_at[1]
                                                << ", bowl " << triangles_at[2]);
  CHECK(triangles_at[0] < triangles_at[1]);
  CHECK(triangles_at[0] < triangles_at[2]);
}

TEST_CASE("live levels: a still lake keeps the builder's errors; one level is untouched") {
  const LiveLevelGrid grid = grid_of(48, 32, 0.25f, -0.4f);
  Vector<Vec3> positions;
  Vector<u32> indices;
  grid_mesh(grid, -0.45f, positions, indices);
  std::string error;
  // A still lake: every cell's level is (-0.4 + 0) + 0.4, exactly 0, so every span is 0 and every
  // error the builder's, bit for bit.
  Vector<f32> bed(48u * 32u, 0.0f);
  Vector<f32> still(48u * 32u, 0.4f);
  LiveLevelPyramid pyramid;
  REQUIRE_MESSAGE(build_live_level_pyramid(grid, bed, still, pyramid, &error), error);
  CHECK(pyramid.texels.back().lo == 0.0f);
  CHECK(pyramid.texels.back().hi == 0.0f);
  geometry::ClusterLodMesh built;
  REQUIRE_MESSAGE(geometry::build_cluster_lod(positions, indices, geometry::ClusterLodOptions{},
                                              built, &error),
                  error);
  std::vector<geometry::ClusterLodDesc> fitted(built.lod.size());
  const std::span<const geometry::ClusterLodDesc> built_table(built.lod.data(), built.lod.size());
  LiveLevelIndex index;
  build_live_level_index(built_table, index);
  fit_live_levels(grid, pyramid, index, built_table, fitted);
  CHECK(std::memcmp(fitted.data(), built.lod.data(),
                    fitted.size() * sizeof(geometry::ClusterLodDesc)) == 0);

  // W226's one-level build under a dam's break: every parent terminal, every own 0, so the fit
  // writes the same bytes, which is what keeps a grid body built at one level drawn as today.
  Vector<f32> dam(48u * 32u, 0.0f);
  for (u32 j = 0; j < 32; ++j)
    for (u32 i = 0; i < 16; ++i)
      dam[j * 48 + i] = 0.4f;
  REQUIRE_MESSAGE(build_live_level_pyramid(grid, bed, dam, pyramid, &error), error);
  geometry::ClusterLodOptions one;
  one.finest_only = true;
  geometry::ClusterLodMesh finest;
  REQUIRE_MESSAGE(geometry::build_cluster_lod(positions, indices, one, finest, &error), error);
  std::vector<geometry::ClusterLodDesc> fitted_finest(finest.lod.size());
  const std::span<const geometry::ClusterLodDesc> finest_table(finest.lod.data(),
                                                              finest.lod.size());
  LiveLevelIndex finest_index;
  build_live_level_index(finest_table, finest_index);
  CHECK(finest_index.runs.empty());  // every parent terminal: no transition
  fit_live_levels(grid, pyramid, finest_index, finest_table, fitted_finest);
  CHECK(std::memcmp(fitted_finest.data(), finest.lod.data(),
                    fitted_finest.size() * sizeof(geometry::ClusterLodDesc)) == 0);
}

TEST_CASE("live levels: a coarse cluster lies within its fitted error of the finest") {
  // Every cell wet, so every vertex stands exactly at its cell's level: a surface with a 0.3 m
  // step across x = 0 and a slope along z, which a rest pose parked flat never told the builder.
  const LiveLevelGrid grid = grid_of(64, 64, 0.5f, -0.6f);
  Vector<Vec3> positions;
  Vector<u32> indices;
  grid_mesh(grid, -0.65f, positions, indices);
  std::string error;
  geometry::ClusterLodMesh lod;
  REQUIRE_MESSAGE(geometry::build_cluster_lod(positions, indices, geometry::ClusterLodOptions{},
                                              lod, &error),
                  error);
  Vector<f32> bed(64u * 64u, 0.0f);
  Vector<f32> depth(64u * 64u, 0.0f);
  Vector<f32> level(64u * 64u, 0.0f);
  for (u32 j = 0; j < 64; ++j) {
    for (u32 i = 0; i < 64; ++i) {
      const u32 c = j * 64 + i;
      depth[c] = 0.5f + (i >= 32 ? 0.3f : 0.0f) + 0.002f * static_cast<f32>(j);
      level[c] = grid.level_offset + bed[c] + depth[c];  // the stage's own float
    }
  }
  LiveLevelPyramid pyramid;
  REQUIRE_MESSAGE(build_live_level_pyramid(grid, bed, depth, pyramid, &error), error);
  std::vector<geometry::ClusterLodDesc> fitted(lod.lod.size());
  const std::span<const geometry::ClusterLodDesc> table(lod.lod.data(), lod.lod.size());
  LiveLevelIndex index;
  build_live_level_index(table, index);
  fit_live_levels(grid, pyramid, index, table, fitted);
  // Over every triangle of every coarser cluster, at every cell centre (a finest vertex) its
  // footprint holds: the coarse surface, interpolated in f64 from its corners' levels, against the
  // finest vertex's level. The slack is the f32 span's rounding (half an ulp of 0.3 m, 1.5e-8 m)
  // and the f64 interpolation's, both far under 1e-6 m.
  constexpr f64 k_slack = 1.0e-6;
  u32 checked = 0;
  f64 largest = 0.0;      // the largest difference met
  u32 over_built = 0;     // points the builder's own error would not have covered
  for (u32 c = 0; c < lod.lod.size(); ++c) {
    if (lod.lod[c].level == 0) continue;
    const geometry::ClusterDesc& desc = lod.mesh.clusters[c];
    for (u32 t = 0; t < desc.triangle_count; ++t) {
      const u32 packed = lod.mesh.triangles[desc.triangle_offset + t];
      Vec3 p[3];
      f64 y[3];
      for (u32 k = 0; k < 3; ++k) {
        p[k] = lod.mesh.vertices[desc.vertex_offset + geometry::ClusterMesh::unpack(packed, k)];
        y[k] = static_cast<f64>(level[cell_index(grid, p[k])]);
      }
      const f64 ax = static_cast<f64>(p[0].x);
      const f64 az = static_cast<f64>(p[0].z);
      const f64 e1x = static_cast<f64>(p[1].x) - ax, e1z = static_cast<f64>(p[1].z) - az;
      const f64 e2x = static_cast<f64>(p[2].x) - ax, e2z = static_cast<f64>(p[2].z) - az;
      const f64 det = e1x * e2z - e2x * e1z;
      if (std::abs(det) < 1.0e-9) continue;
      const f64 min_x = std::min({ax, ax + e1x, ax + e2x});
      const f64 max_x = std::max({ax, ax + e1x, ax + e2x});
      const f64 min_z = std::min({az, az + e1z, az + e2z});
      const f64 max_z = std::max({az, az + e1z, az + e2z});
      for (u32 j = 0; j < 64; ++j) {
        const f64 z = static_cast<f64>(grid.origin_z) + (j + 0.5) * static_cast<f64>(grid.cell_m);
        if (z < min_z || z > max_z) continue;
        for (u32 i = 0; i < 64; ++i) {
          const f64 x = static_cast<f64>(grid.origin_x) + (i + 0.5) * static_cast<f64>(grid.cell_m);
          if (x < min_x || x > max_x) continue;
          const f64 u = ((x - ax) * e2z - e2x * (z - az)) / det;
          const f64 v = (e1x * (z - az) - (x - ax) * e1z) / det;
          if (u < -1.0e-9 || v < -1.0e-9 || u + v > 1.0 + 1.0e-9) continue;
          const f64 coarse = y[0] + u * (y[1] - y[0]) + v * (y[2] - y[0]);
          const f64 difference = std::abs(coarse - static_cast<f64>(level[j * 64 + i]));
          largest = std::max(largest, difference);
          CHECK(difference <= static_cast<f64>(fitted[c].own_error) + k_slack);
          if (difference > static_cast<f64>(lod.lod[c].own_error) + k_slack) ++over_built;
          ++checked;
        }
      }
    }
  }
  MESSAGE("points checked " << checked << ", largest difference " << largest << " m, "
                            << over_built << " beyond the builder's own error");
  CHECK(checked > 0);
  // The case's teeth: with the builder's errors (the fit taken out) the step's 0.3 m lies beyond
  // them at some point, by more than five orders of magnitude of the slack.
  CHECK(largest > 0.1);
  CHECK(over_built > 0);
}

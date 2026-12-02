// The scatter placer on a dense tile (docs/subsystems/scatter.md, "A dense tile"; roadmap W236):
// three kinds packed to their spacings, each later one keeping a clearance from the earlier ones,
// and another layer's file excluding all three. The placement's bytes are pinned here, beside the
// pinned layer of `scatter_tests.cpp`, so that how the placer finds the points near a candidate,
// how often it places the excluded layer and how sin_cos reaches its factorials can each change
// without one placement moving.
#include <core/json/json.h>
#include <core/schema/json_reflect.h>
#include <domain/scene_gen/scene_gen.h>
#include <systems/scatter/scatter.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>

using namespace engine;
using namespace engine::scatter;

namespace {

// A gentle double slope, plain arithmetic of the millimetres, so every toolchain answers the same.
f64 slope(const void*, i64 x_mm, i64 z_mm) noexcept {
  return 0.04 * static_cast<f64>(x_mm) / 1000.0 - 0.03 * static_cast<f64>(z_mm) / 1000.0;
}

Kind dense_kind(const char* name, f32 spacing, f32 clearance, f64 weight) {
  Kind kind;
  kind.name = name;
  kind.mesh = std::string(name) + ".glb";
  kind.spacing = spacing;
  kind.clearance = clearance;
  kind.weight = weight;
  kind.scale_min = 0.7f;
  kind.scale_max = 1.3f;
  return kind;
}

// The excluded layer: stones at a 2 m spacing, as dense as the spacing lets them be.
Layer stones() {
  Layer layer;
  layer.name = "stones";
  layer.seed = 11;
  layer.density.per_m2 = 4.0;
  layer.kinds.push_back(dense_kind("stone", 2.0f, 0.0f, 1.0));
  return layer;
}

// The dense layer: trees at 4 m, shrubs at 1.5 m and 2.5 m clear of a tree, tufts at 0.6 m and
// 1 m clear of either, all at a density past every spacing's cap, and 0.5 m clear of a stone.
Layer dense() {
  Layer layer;
  layer.name = "dense";
  layer.seed = 20261201;
  layer.density.per_m2 = 8.0;
  Kind tree = dense_kind("tree", 4.0f, 0.0f, 1.0);
  tree.align = true;
  tree.slope_max_deg = 35.0f;
  layer.kinds.push_back(tree);
  layer.kinds.push_back(dense_kind("shrub", 1.5f, 2.5f, 2.0));
  Kind tuft = dense_kind("tuft", 0.6f, 1.0f, 4.0);
  tuft.yaw = YawRule::Uphill;
  layer.kinds.push_back(tuft);
  ExcludeLayer by;
  by.layer = "stones.json";
  by.clearance = 0.5f;
  layer.exclude.layers.push_back(by);
  return layer;
}

}  // namespace

// Taken on MSVC on 2026-12-01 with the placer as it was before W236's three changes; GCC and Clang
// must give the same, and none of the three changes may move it.
TEST_CASE("scatter dense: a dense tile's placements are pinned") {
  const test::TempDir tmp("scatter_dense");
  {
    std::ofstream f(tmp.file("stones.json"), std::ios::binary);
    f << write_json(schema::to_json(stones()), JsonWriteOptions{});
    REQUIRE(f.good());
  }
  Placer placer;
  std::string error;
  REQUIRE_MESSAGE(placer.open(dense(), tmp.path(), 7, &error), error);
  Site site;
  site.ground.surface_fn = &slope;
  Vector<Point> points;
  for (i32 z = 0; z <= 1; ++z) {
    for (i32 x = 0; x <= 1; ++x)
      placer.place_tile(scene_gen::TileCoord{x, z}, site, ~0u, points);
  }
  u32 per_kind[3] = {0, 0, 0};
  for (const Point& p : points)
    ++per_kind[p.kind];
  char text[32];
  std::snprintf(text, sizeof(text), "%016llx",
                static_cast<unsigned long long>(hash_points({points.data(), points.size()})));
  MESSAGE("points " << points.size() << " (" << per_kind[0] << " trees, " << per_kind[1]
                    << " shrubs, " << per_kind[2] << " tufts), hash " << text);
  CHECK(points.size() == 3572u);
  CHECK(std::string(text) == "be82ff8717c726fa");
}

namespace {

// What the old line answered: some point with |dx| < r, |dz| < r and dx² + dz² < r².
bool near_by_line(const Vector<Point>& points, i64 x, i64 z, i64 r, u32 kind_below = ~0u) {
  for (const Point& p : points) {
    if (p.kind >= kind_below) continue;
    const i64 dx = p.x_mm - x;
    const i64 dz = p.z_mm - z;
    if (dx >= r || dx <= -r || dz >= r || dz <= -r) continue;
    if (dx * dx + dz * dz < r * r) return true;
  }
  return false;
}

Point point_at(i64 x, i64 z, u32 kind = 0) {
  Point p;
  p.x_mm = x;
  p.z_mm = z;
  p.kind = kind;
  return p;
}

// splitmix64, for places the test scatters itself.
u64 next_hash(u64& state) {
  u64 h = (state += 0x9E3779B97F4A7C15ull);
  h = (h ^ (h >> 30)) * 0xBF58476D1CE4E5B9ull;
  h = (h ^ (h >> 27)) * 0x94D049BB133111EBull;
  return h ^ (h >> 31);
}

}  // namespace

TEST_CASE("scatter dense: the grid answers what the line answers, at the radius and in a corner") {
  // 1. At the radius exactly, on an axis and on a 3-4-5 diagonal: the comparison is strict, so a
  // point at r is not near and one a millimetre inside is.
  {
    Vector<Point> one;
    one.push_back(point_at(5000, 7000));
    PointGrid grid;
    grid.build({one.data(), one.size()}, 1000);
    const i64 at_radius[][2] = {{6000, 7000}, {4000, 7000}, {5000, 8000}, {5000, 6000},
                                {5600, 7800}, {4400, 6200}, {5800, 6400}, {4200, 7600}};
    for (const auto& c : at_radius) {
      CHECK_FALSE(grid.any_within(c[0], c[1]));
      CHECK_FALSE(near_by_line(one, c[0], c[1], 1000));
    }
    const i64 inside[][2] = {{5999, 7000}, {4001, 7000}, {5000, 7999}, {5599, 7799}};
    for (const auto& c : inside) {
      CHECK(grid.any_within(c[0], c[1]));
      CHECK(near_by_line(one, c[0], c[1], 1000));
    }
  }
  // 2. In a cell's corner: points at the corners of a 1 m lattice (the grid's cells, which start
  // at the least point), and candidates a millimetre either side of every corner, so each near
  // point is in a diagonal cell of the candidate's.
  {
    Vector<Point> corners;
    corners.push_back(point_at(0, 0));
    for (i64 j = 1; j < 8; ++j) {
      for (i64 i = 1; i < 8; ++i)
        corners.push_back(point_at(i * 1000 - 1, j * 1000 - 1));
    }
    PointGrid grid;
    grid.build({corners.data(), corners.size()}, 1000);
    u32 hits = 0;
    u32 asked = 0;
    for (i64 j = 0; j <= 8; ++j) {
      for (i64 i = 0; i <= 8; ++i) {
        for (const i64 dz : {-1, 0, 1}) {
          for (const i64 dx : {-1, 0, 1}) {
            const i64 x = i * 1000 + dx;
            const i64 z = j * 1000 + dz;
            const bool by_grid = grid.any_within(x, z);
            CHECK(by_grid == near_by_line(corners, x, z, 1000));
            hits += by_grid ? 1u : 0u;
            ++asked;
          }
        }
      }
    }
    CHECK(hits > asked / 2u);  // the case has something to hold
  }
  // 3. A dense hashed set, asked at every point of a 97 mm lattice over it and a metre beyond, at
  // a radius whose cells the grid's side holds (cell = r) and at one it does not (cell > r); and
  // a kind filter.
  for (const i64 radius : {700, 40}) {
    Vector<Point> points;
    u64 state = 20261201;
    for (u32 n = 0; n < 600; ++n) {
      const i64 x = static_cast<i64>(next_hash(state) % 20000u);
      const i64 z = static_cast<i64>(next_hash(state) % 20000u);
      points.push_back(point_at(x, z, n % 3u));
    }
    for (const u32 below : {~0u, 2u}) {
      PointGrid grid;
      grid.build({points.data(), points.size()}, radius, below);
      u32 differ = 0;
      u32 hits = 0;
      u64 compared = 0;
      u64 asked = 0;
      for (i64 z = -1000; z <= 21000; z += 97) {
        for (i64 x = -1000; x <= 21000; x += 97) {
          const bool by_grid = grid.any_within(x, z, &compared);
          differ += by_grid != near_by_line(points, x, z, radius, below) ? 1u : 0u;
          hits += by_grid ? 1u : 0u;
          ++asked;
        }
      }
      CHECK(differ == 0u);
      CHECK(hits > 0u);
      CHECK(compared < asked * 20u);  // nine cells, not six hundred points
    }
  }
}

TEST_CASE("scatter dense: a counted dense tile's every test agrees with the line") {
  const test::TempDir tmp("scatter_dense_counted");
  {
    std::ofstream f(tmp.file("stones.json"), std::ios::binary);
    f << write_json(schema::to_json(stones()), JsonWriteOptions{});
    REQUIRE(f.good());
  }
  Placer placer;
  std::string error;
  REQUIRE_MESSAGE(placer.open(dense(), tmp.path(), 7, &error), error);
  PlaceCounts counts;
  Site site;
  site.ground.surface_fn = &slope;
  site.counts = &counts;
  Vector<Point> points;
  for (i32 z = 0; z <= 1; ++z) {
    for (i32 x = 0; x <= 1; ++x)
      placer.place_tile(scene_gen::TileCoord{x, z}, site, ~0u, points);
  }
  MESSAGE("tests " << counts.tests << ", compared " << counts.compared << " by the grids, "
                   << counts.scanned << " by the line; layers placed " << counts.layers_placed
                   << " (" << counts.layer_points << " points, at most " << counts.held_bytes
                   << " bytes held), " << counts.turned << " turned");
  // Counting runs the line beside the grids and places the same bytes.
  CHECK(hash_points({points.data(), points.size()}) == 0xbe82ff8717c726faull);
  CHECK(counts.tests > 10000u);
  CHECK(counts.disagreed == 0u);
  CHECK(counts.compared * 10u < counts.scanned);
  // The excluded layer placed once a tile (W236), where each kind placed it again.
  CHECK(counts.layers_placed == 4u);
  CHECK(counts.turned >= points.size());
}

namespace {

// sin_cos as it was before W236, each call building its factorials by the products, kept here as
// the reference the table is held to.
void sin_cos_by_products(f64 radians, f64& s, f64& c) {
  constexpr f64 pi = 3.14159265358979323846;
  const f64 two_pi = 2.0 * pi;
  f64 x = radians - two_pi * std::floor(radians / two_pi + 0.5);
  const f64 quarter = std::floor(x / (0.5 * pi) + 0.5);
  x -= quarter * (0.5 * pi);
  const f64 x2 = x * x;
  f64 sn = 0.0;
  f64 cs = 0.0;
  for (i32 n = 10; n >= 0; --n) {
    f64 fs = 1.0;
    f64 fc = 1.0;
    for (i32 k = 2; k <= 2 * n + 1; ++k) {
      fs *= static_cast<f64>(k);
      if (k <= 2 * n) fc *= static_cast<f64>(k);
    }
    const f64 sign = (n & 1) != 0 ? -1.0 : 1.0;
    sn = sn * x2 + sign / fs;
    cs = cs * x2 + sign / fc;
  }
  sn *= x;
  switch (static_cast<i64>(quarter) & 3) {
    case 0: s = sn, c = cs; break;
    case 1: s = cs, c = -sn; break;
    case 2: s = -sn, c = -cs; break;
    default: s = -cs, c = sn; break;
  }
}

}  // namespace

TEST_CASE("scatter dense: sin_cos's table gives the bits the per-call products gave") {
  u32 differ = 0;
  for (i32 i = -40000; i <= 40000; ++i) {
    const f64 a = static_cast<f64>(i) * 0.000731;  // ±29 rad, past every quarter turn
    f64 s = 0.0, c = 0.0, ref_s = 0.0, ref_c = 0.0;
    sin_cos(a, s, c);
    sin_cos_by_products(a, ref_s, ref_c);
    differ += std::memcmp(&s, &ref_s, sizeof(f64)) != 0 || std::memcmp(&c, &ref_c, sizeof(f64)) != 0
                  ? 1u
                  : 0u;
  }
  CHECK(differ == 0u);
}

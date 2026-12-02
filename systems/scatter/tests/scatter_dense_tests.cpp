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

#include <cstdio>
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

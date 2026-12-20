// A live area's first water from a region filled from a seed (W371; live_water.h,
// `domain_from_block`; docs/subsystems/water_live.md, "A domain over a scene's own ground"): the
// region's rectangle is the flood's bound and its seed the flood's start, so a hollow under the
// level beside the pool stays dry where a plain rectangle wets it, the pool's water is the bytes a
// filled start body at the same seed and level gives, and a block with no seed is the block it was.
// No device.
#include <systems/water_live/live_water.h>

#include <doctest/doctest.h>

#include <schemas/scene.h>
#include <algorithm>
#include <string>
#include <vector>

using namespace engine;

namespace {

// 16 by 8 cells of 0.5 m over a floor at the datum. A wall 1 m high round the edge and a ridge
// across x in [3, 4.5) leave two hollows: the pool, cells x 1..5 by z 1..6 (30 cells), and the
// hollow beside it, cells x 9..11 by z 1..6 (18 cells). No cell's centre lies on a box's bound.
scene::LiveWater two_hollows() {
  scene::LiveWater block;
  block.name = "camp";
  block.tier = scene::LiveWaterTier::Live;
  block.origin = WorldPos{10.0, 2.0, -4.0};
  block.size = Vec2{8.0f, 4.0f};
  block.cell_m = 0.5f;
  const Vec2 walls[5][2] = {{{0.0f, 0.0f}, {8.0f, 0.5f}}, {{0.0f, 3.5f}, {8.0f, 4.0f}},
                            {{0.0f, 0.0f}, {0.5f, 4.0f}}, {{3.0f, 0.0f}, {4.5f, 4.0f}},
                            {{6.0f, 0.0f}, {8.0f, 4.0f}}};
  for (const auto& w : walls) {
    scene::LiveWaterBox box;
    box.min = w[0];
    box.max = w[1];
    box.height_m = 1.0f;
    block.boxes.push_back(box);
  }
  return block;
}

scene::LiveWaterRegion whole_rectangle(f32 level) {
  scene::LiveWaterRegion r;
  r.min = Vec2{0.0f, 0.0f};
  r.max = Vec2{8.0f, 4.0f};
  r.level_m = level;
  return r;
}

u32 wet(const water_live::DomainDesc& d) {
  u32 n = 0;
  for (const f64 h : d.depth_m)
    n += h > 0.0 ? 1u : 0u;
  return n;
}

f64 volume(const water_live::DomainDesc& d, u32 x0, u32 x1) {
  f64 v = 0.0;
  for (u32 y = 0; y < d.grid.ny; ++y)
    for (u32 x = x0; x < x1; ++x)
      v += d.depth_m[y * d.grid.nx + x];
  return v;
}

}  // namespace

TEST_CASE("water_live: a region filled from its seed leaves the hollow beside its pool dry (W371)") {
  std::string error;
  // The rectangle: both hollows wet, 48 cells, half a metre deep.
  scene::LiveWater plain = two_hollows();
  plain.water.push_back(whole_rectangle(0.5f));
  water_live::DomainDesc rect;
  REQUIRE_MESSAGE(water_live::domain_from_block(plain, rect, &error), error);
  REQUIRE(rect.grid.nx == 16);
  REQUIRE(rect.grid.ny == 8);
  CHECK(wet(rect) == 48u);
  CHECK(rect.depth_m[3 * 16 + 10] == doctest::Approx(0.5));  // the hollow, wet
  // The same region filled from a point in the pool: the hollow dry, the pool as the rectangle's.
  scene::LiveWater seeded = two_hollows();
  scene::LiveWaterRegion fill = whole_rectangle(0.5f);
  fill.seed = Vec2{1.5f, 2.0f};
  seeded.water.push_back(fill);
  water_live::DomainDesc d;
  REQUIRE_MESSAGE(water_live::domain_from_block(seeded, d, &error), error);
  CHECK(wet(d) == 30u);
  CHECK(d.depth_m[3 * 16 + 10] == 0.0);
  CHECK(volume(d, 0, 8) == volume(rect, 0, 8));
  CHECK(volume(d, 8, 16) == 0.0);
  for (u32 y = 0; y < 8; ++y)
    for (u32 x = 0; x < 8; ++x)
      CHECK(d.depth_m[y * 16 + x] == rect.depth_m[y * 16 + x]);  // the pool's half, to the bit
  // Filled from the hollow instead: the pool dry.
  seeded.water[0].seed = Vec2{5.25f, 1.0f};
  REQUIRE_MESSAGE(water_live::domain_from_block(seeded, d, &error), error);
  CHECK(wet(d) == 18u);
  CHECK(volume(d, 0, 8) == 0.0);
  // A seed outside its rectangle, and one over the ridge, are refused naming the region.
  scene::LiveWater refused = two_hollows();
  refused.water.push_back(whole_rectangle(0.5f));
  fill.min = Vec2{0.5f, 0.5f};
  fill.max = Vec2{3.0f, 3.5f};
  fill.seed = Vec2{5.25f, 1.0f};
  refused.water.push_back(fill);
  CHECK_FALSE(water_live::domain_from_block(refused, d, &error));
  CHECK(error.find("live_water.water[1].seed") != std::string::npos);
  CHECK(error.find("outside the region's rectangle") != std::string::npos);
  refused.water[1] = whole_rectangle(0.5f);
  refused.water[1].seed = Vec2{3.75f, 2.0f};
  CHECK_FALSE(water_live::domain_from_block(refused, d, &error));
  CHECK(error.find("live_water.water[1]") != std::string::npos);
  CHECK(error.find("at or above its level") != std::string::npos);
}

TEST_CASE("water_live: a seeded region's pool is the bytes of a start body filled from it (W371)") {
  // Each pool's volume is its own: the region filled from the pool's seed gives the depth, cell for
  // cell, that a baked body filling from the same seed at the same level gives as the start body.
  std::string error;
  scene::LiveWater by_body = two_hollows();
  by_body.start_body = "pool";
  std::vector<scene::WaterBody> bodies(1);
  bodies[0].name = "pool";
  bodies[0].level_m = 2.5;  // 0.5 m over the datum, 2.0: both levels exact in f32 and f64
  scene::WaterFill body_fill;
  body_fill.seed = WorldPos{11.5, 0.0, -2.0};
  bodies[0].shape.fill = body_fill;
  water_live::DomainWaters waters;
  waters.bodies = {bodies.data(), bodies.size()};
  water_live::DomainDesc from_body;
  REQUIRE_MESSAGE(water_live::domain_from_block(by_body, from_body, &error, nullptr, &waters),
                  error);
  scene::LiveWater by_region = two_hollows();
  scene::LiveWaterRegion fill = whole_rectangle(0.5f);
  fill.seed = Vec2{1.5f, 2.0f};
  by_region.water.push_back(fill);
  water_live::DomainDesc from_region;
  REQUIRE_MESSAGE(water_live::domain_from_block(by_region, from_region, &error), error);
  CHECK(wet(from_body) == 30u);
  CHECK(wet(from_region) == 30u);
  CHECK(volume(from_region, 0, 16) == volume(from_body, 0, 16));
  REQUIRE(from_region.depth_m.size() == from_body.depth_m.size());
  u32 differ = 0;
  for (u32 i = 0; i < from_body.depth_m.size(); ++i)
    differ += from_region.depth_m[i] == from_body.depth_m[i] ? 0u : 1u;
  CHECK(differ == 0u);
}

TEST_CASE("water_live: a block with no seeded region starts as it did, to the bytes (W371)") {
  // A one-body scene's start state: a circle 1 m round world (11.75, -2), level 0.5 m over the
  // datum, beside a plain rectangle over the hollow at 0.3 m. Every depth is the level less the bed
  // where the bed is below it, nothing else: the same bytes as before seeded regions existed.
  std::string error;
  scene::LiveWater block = two_hollows();
  block.start_body = "pond";
  scene::LiveWaterRegion hollow;
  hollow.min = Vec2{4.5f, 0.5f};
  hollow.max = Vec2{6.0f, 3.5f};
  hollow.level_m = 0.3f;
  block.water.push_back(hollow);
  std::vector<scene::WaterBody> bodies(1);
  bodies[0].name = "pond";
  bodies[0].level_m = 2.5;
  scene::WaterCircle circle;
  circle.center = WorldPos{11.75, 0.0, -2.0};
  circle.radius_m = 1.0f;
  bodies[0].shape.circle = circle;
  water_live::DomainWaters waters;
  waters.bodies = {bodies.data(), bodies.size()};
  water_live::DomainDesc d;
  REQUIRE_MESSAGE(water_live::domain_from_block(block, d, &error, nullptr, &waters), error);
  u32 differ = 0;
  for (u32 y = 0; y < d.grid.ny; ++y) {
    for (u32 x = 0; x < d.grid.nx; ++x) {
      const f64 wx = 10.0 + (x + 0.5) * 0.5;
      const f64 wz = -4.0 + (y + 0.5) * 0.5;
      const f64 bed = d.bed_m[y * d.grid.nx + x];
      f64 level = -1.0;
      const f64 cx = (x + 0.5) * 0.5;
      const f64 cz = (y + 0.5) * 0.5;
      if (cx >= 4.5 && cx < 6.0 && cz >= 0.5 && cz < 3.5) level = static_cast<f64>(0.3f);
      const f64 dx = wx - 11.75;
      const f64 dz = wz + 2.0;
      if (dx * dx + dz * dz <= 1.0) level = std::max(level, 2.5 - 2.0);
      const f64 want = level > bed ? level - bed : 0.0;
      differ += d.depth_m[y * d.grid.nx + x] == want ? 0u : 1u;
    }
  }
  CHECK(differ == 0u);
  CHECK(wet(d) > 0u);
}

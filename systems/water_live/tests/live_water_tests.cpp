// A scene's live domain without a device (docs/subsystems/water_live.md, "A scene's domain"): the
// block read into a grid, a bed and a start; the owed ticks and the owner's decision A; the tick
// system in an executor-less scheduler.
#include <domain/sim/scheduler.h>
#include <systems/water_live/live_water.h>

#include <doctest/doctest.h>

#include <cmath>
#include <schemas/scene.h>
#include <string>
#include <vector>

using namespace engine;
using water_live::DomainDesc;
using water_live::LiveWater;
using water_live::OwedTick;
using water_live::OwedTicks;

namespace {

scene::LiveWater basin_block() {
  scene::LiveWater block;
  block.name = "basin";
  block.tier = scene::LiveWaterTier::Live;
  block.origin = WorldPos{100.0, 2.0, -50.0};
  block.size = Vec2{4.0f, 2.0f};
  block.cell_m = 0.5f;
  scene::LiveWaterBox box;
  box.min = Vec2{3.0f, 0.0f};
  box.max = Vec2{4.0f, 1.0f};
  box.height_m = 1.5f;
  block.boxes.push_back(box);
  scene::LiveWaterRamp ramp;
  ramp.min = Vec2{0.0f, 1.0f};
  ramp.max = Vec2{2.0f, 2.0f};
  ramp.from_m = 0.0f;
  ramp.to_m = 1.0f;
  block.ramps.push_back(ramp);
  scene::LiveWaterRegion water;
  water.min = Vec2{0.0f, 0.0f};
  water.max = Vec2{2.0f, 2.0f};
  water.level_m = 0.75f;
  block.water.push_back(water);
  return block;
}

}  // namespace

TEST_CASE("water_live: a scene's block becomes a grid, a bed and the water at tick 0") {
  DomainDesc d;
  std::string error;
  REQUIRE_MESSAGE(water_live::domain_from_block(basin_block(), d, &error), error);
  CHECK(d.live);
  CHECK(d.grid.nx == 8);
  CHECK(d.grid.ny == 4);
  CHECK(d.grid.origin == WorldPos{100.0, 2.0, -50.0});
  // The box: cells 6 and 7 of rows 0 and 1.
  CHECK(d.bed_m[0 * 8 + 6] == doctest::Approx(1.5));
  CHECK(d.bed_m[1 * 8 + 7] == doctest::Approx(1.5));
  CHECK(d.bed_m[2 * 8 + 6] == 0.0);
  // The ramp along x over x in [0, 2), z in [1, 2): cell centres at 0.25, 0.75, ... of 2 m.
  CHECK(d.bed_m[2 * 8 + 0] == doctest::Approx(0.125));
  CHECK(d.bed_m[3 * 8 + 3] == doctest::Approx(0.875));
  // The water at 0.75 over the left half: its level less the bed, none where the bed is above it.
  CHECK(d.depth_m[0] == doctest::Approx(0.75));
  CHECK(d.depth_m[2 * 8 + 1] == doctest::Approx(0.75 - 0.375));
  CHECK(d.depth_m[3 * 8 + 3] == 0.0);
  CHECK(d.depth_m[0 * 8 + 5] == 0.0);
}

TEST_CASE("water_live: a block whose grid is not whole cells is refused with a sentence") {
  scene::LiveWater block = basin_block();
  block.size = Vec2{4.1f, 2.0f};
  DomainDesc d;
  std::string error;
  CHECK_FALSE(water_live::domain_from_block(block, d, &error));
  CHECK(error.find("whole number of cells") != std::string::npos);
  block = basin_block();
  block.cell_m = 0.0f;
  CHECK_FALSE(water_live::domain_from_block(block, d, &error));
  block = basin_block();
  block.tier = scene::LiveWaterTier::Baked;
  REQUIRE(water_live::domain_from_block(block, d, &error));
  CHECK_FALSE(d.live);
}

TEST_CASE("water_live: past a quarter second of owed ticks the domain freezes, drops and resumes") {
  // The owner's decision A as recommended (ADR-0081): the list holds k_freeze_lag_ticks, the
  // ticks past it are dropped and counted, every tick owed while frozen is dropped too, and once
  // what it held has been taken the domain takes ticks again.
  OwedTicks owed;
  for (u64 t = 1; t <= 20; ++t)
    owed.owe(OwedTick{t, 1.0f / 60.0f});
  CHECK(owed.size() == water_live::k_freeze_lag_ticks);
  CHECK(owed.frozen());
  CHECK(owed.dropped() == 5);
  CHECK(owed.freezes() == 1);
  CHECK(owed.first_dropped() == 16);
  OwedTick out[4];
  CHECK(owed.take(4, out) == 4);
  CHECK(out[0].tick == 1);
  CHECK(out[3].tick == 4);
  owed.owe(OwedTick{21, 1.0f / 60.0f});  // frozen: dropped though there is room
  CHECK(owed.dropped() == 6);
  CHECK(owed.take(4, out) == 4);
  CHECK(owed.take(4, out) == 4);
  CHECK(owed.take(4, out) == 3);
  CHECK(out[2].tick == 15);
  CHECK_FALSE(owed.frozen());
  owed.owe(OwedTick{22, 1.0f / 60.0f});
  CHECK(owed.size() == 1);
  CHECK(owed.dropped() == 6);
  CHECK(owed.freezes() == 1);
}

TEST_CASE("water_live: a tick's length is the world rate's, and none at 0 or past the fastest") {
  LiveWater live;  // no device: the ticks are host bookkeeping
  live.set_world_rate(1.0);
  live.owe_tick(1);
  live.set_world_rate(0.0);
  live.owe_tick(2);
  live.set_world_rate(water_live::k_fastest_world_rate * 2.0);
  live.owe_tick(3);
  live.set_world_rate(2.0);
  live.owe_tick(4);
  OwedTicks owed = live.owed();
  OwedTick out[4];
  REQUIRE(owed.take(4, out) == 4);
  CHECK(out[0].length_s == static_cast<f32>(1.0 / 60.0));
  CHECK(out[1].length_s == 0.0f);
  CHECK(out[2].length_s == 0.0f);
  CHECK(out[3].length_s == static_cast<f32>(2.0 / 60.0));
  CHECK(live.stats().ticks_owed == 4);
}

TEST_CASE("water_live: the tick system appends every tick of an executor-less scheduler") {
  // ADR-0081 decision 5: `water_live.ticks`, Derived, at PostPhysics, in a scheduler with no ECS.
  LiveWater live;
  sim::SimScheduler scheduler;
  const u16 index = live.install(scheduler);
  CHECK(std::string(scheduler.system(index).name) == "water_live.ticks");
  CHECK(scheduler.system(index).phase == sim::TickPhase::PostPhysics);
  CHECK(scheduler.system(index).determinism == sim::Determinism::Derived);
  for (int i = 0; i < 5; ++i)
    scheduler.step();
  CHECK(scheduler.tick().value == 5);
  OwedTicks owed = live.owed();
  OwedTick out[8];
  REQUIRE(owed.take(8, out) == 5);
  CHECK(out[0].tick == 1);
  CHECK(out[4].tick == 5);
}

// ---- W211: the edges, the sources, the bed from the ground, the first water and the rule beside
// baked water (water_live.md, "A domain over a scene's own ground")
// ---------------------------------

namespace {

// A plane rising 0.1 m a metre along world x from 2.0 m at x = 100, with no ground east of x =
// 103.6 (a hole in the ground, for the refusal).
bool plane_ground(const void*, f64 x, f64, f64& out) {
  if (x > 103.6) return false;
  out = 2.0 + 0.1 * (x - 100.0);
  return true;
}

scene::WaterBody circle_body(const char* name, f64 x, f64 z, f32 radius, f64 level) {
  scene::WaterBody body;
  body.name = name;
  body.level_m = level;
  scene::WaterCircle circle;
  circle.center = WorldPos{x, 0.0, z};
  circle.radius_m = radius;
  body.shape.circle = circle;
  return body;
}

}  // namespace

TEST_CASE("water_live: a version 1 block is walls with no source, the bed its own floor") {
  DomainDesc d;
  std::string error;
  REQUIRE_MESSAGE(water_live::domain_from_block(basin_block(), d, &error), error);
  CHECK(d.edges.west == water_state::Edge::closed);
  CHECK(d.edges.east == water_state::Edge::closed);
  CHECK(d.edges.south == water_state::Edge::closed);
  CHECK(d.edges.north == water_state::Edge::closed);
  CHECK(d.source_m_per_s.empty());
  CHECK(d.discharge_m3s == 0.0);
  CHECK_FALSE(d.bed_from_ground);
}

TEST_CASE("water_live: a block's open edges and sources reach the domain") {
  scene::LiveWater block = basin_block();
  block.east.kind = scene::LiveWaterEdgeKind::Open;
  block.north.kind = scene::LiveWaterEdgeKind::Open;
  scene::LiveWaterSource a;
  a.min = Vec2{0.0f, 0.0f};
  a.max = Vec2{1.0f, 1.0f};  // four cells of 0.25 m^2
  a.discharge_m3s = 0.5f;
  scene::LiveWaterSource b;
  b.min = Vec2{0.5f, 0.5f};
  b.max = Vec2{1.5f, 1.0f};  // two cells, one shared with a
  b.discharge_m3s = 0.25f;
  block.sources.push_back(a);
  block.sources.push_back(b);
  DomainDesc d;
  std::string error;
  REQUIRE_MESSAGE(water_live::domain_from_block(block, d, &error), error);
  CHECK(d.edges.west == water_state::Edge::closed);
  CHECK(d.edges.east == water_state::Edge::open);
  CHECK(d.edges.south == water_state::Edge::closed);
  CHECK(d.edges.north == water_state::Edge::open);
  REQUIRE(d.source_m_per_s.size() == d.bed_m.size());
  CHECK(d.discharge_m3s == doctest::Approx(0.75));
  // a: 0.5 m^3/s over 1 m^2; b: 0.25 m^3/s over 0.5 m^2.
  CHECK(d.source_m_per_s[0 * 8 + 0] == doctest::Approx(0.5));
  CHECK(d.source_m_per_s[1 * 8 + 1] == doctest::Approx(0.5 + 0.5));
  CHECK(d.source_m_per_s[1 * 8 + 2] == doctest::Approx(0.5));
  CHECK(d.source_m_per_s[0 * 8 + 2] == 0.0);
  // The rates times the area are the discharge.
  f64 sum = 0.0;
  for (const f64 r : d.source_m_per_s)
    sum += r * 0.25;
  CHECK(sum == doctest::Approx(0.75));
  // A source over no cell's centre is refused.
  block.sources[1].min = Vec2{0.6f, 0.6f};
  block.sources[1].max = Vec2{0.7f, 0.7f};
  CHECK_FALSE(water_live::domain_from_block(block, d, &error));
  CHECK(error.find("sources[1]") != std::string::npos);
}

TEST_CASE("water_live: the bed from the ground is its height at each centre less the datum") {
  scene::LiveWater block = basin_block();
  block.size = Vec2{3.5f, 2.0f};  // x in [100, 103.5]: all on the ground
  block.bed_from_ground = true;
  block.water.clear();
  block.ramps.clear();
  block.boxes[0].min = Vec2{3.0f, 0.0f};
  block.boxes[0].max = Vec2{3.5f, 1.0f};
  block.boxes[0].height_m =
      0.2f;  // under the ground there (0.325 above the datum): the ground wins
  scene::LiveWaterBox dam;
  dam.min = Vec2{1.0f, 0.0f};
  dam.max = Vec2{1.5f, 2.0f};
  dam.height_m = 0.8f;  // over the ground (0.125): the dam wins
  block.boxes.push_back(dam);
  water_live::DomainGround ground{&plane_ground, nullptr};
  DomainDesc d;
  std::string error;
  REQUIRE_MESSAGE(water_live::domain_from_block(block, d, &error, &ground), error);
  REQUIRE(d.grid.nx == 7);
  CHECK(d.bed_from_ground);
  // Cell 0's centre is world x 100.25: 2.025 m, the datum 2.0.
  CHECK(d.bed_m[0] == doctest::Approx(0.025));
  CHECK(d.bed_m[2 * 7 + 5] == doctest::Approx(0.275));
  CHECK(d.bed_m[0 * 7 + 6] == doctest::Approx(0.325));
  CHECK(d.bed_m[1 * 7 + 2] == doctest::Approx(0.8));
  // The same bytes twice.
  DomainDesc again;
  REQUIRE(water_live::domain_from_block(block, again, &error, &ground));
  CHECK(again.bed_m.size() == d.bed_m.size());
  bool same = true;
  for (u32 i = 0; i < static_cast<u32>(d.bed_m.size()); ++i)
    same = same && again.bed_m[i] == d.bed_m[i];
  CHECK(same);
  // A cell with no ground refuses the block, naming its world position.
  block.size = Vec2{4.0f, 2.0f};
  CHECK_FALSE(water_live::domain_from_block(block, d, &error, &ground));
  CHECK(error.find("world (103.750, -49.750)") != std::string::npos);
  // No ground at all.
  CHECK_FALSE(water_live::domain_from_block(block, d, &error));
  CHECK(error.find("no ground") != std::string::npos);
}

TEST_CASE("water_live: the bed's own span is timed from the ground, and is zero for a floor") {
  // W240 (water_live.md, "When."): `DomainDesc::bed_ms` is the centres' reads of the host's ground
  // alone, which the host adds to its window's read as `bed_load_ms`: above zero where the bed is
  // the ground's (12,800 centres, each a read), exactly zero for a block whose bed is its floor.
  scene::LiveWater block = basin_block();
  block.size = Vec2{32.0f, 25.0f};
  block.cell_m = 0.25f;
  block.boxes.clear();
  block.ramps.clear();
  block.water.clear();
  block.bed_from_ground = true;
  u64 reads = 0;
  const auto counted = [](const void* context, f64 x, f64, f64& out) {
    ++*static_cast<u64*>(const_cast<void*>(context));
    out = 1.0 + 0.01 * (x - 100.0);
    return true;
  };
  water_live::DomainGround ground{counted, &reads};
  DomainDesc d;
  std::string error;
  REQUIRE_MESSAGE(water_live::domain_from_block(block, d, &error, &ground), error);
  CHECK(reads == 12800);
  // On the clock ticking over the reads, not on a count; the count is the line above.
  CHECK(d.bed_ms > 0.0);
  block.bed_from_ground = false;
  DomainDesc floor;
  REQUIRE_MESSAGE(water_live::domain_from_block(block, floor, &error), error);
  CHECK(floor.bed_ms == 0.0);
}

TEST_CASE("water_live: the first water from a baked body over its own outline") {
  scene::LiveWater block = basin_block();
  block.water.clear();
  block.start_body = "pond";
  std::vector<scene::WaterBody> bodies;
  // A circle 0.8 m round world (101, -49), its level 2.5: 0.5 above the datum.
  bodies.push_back(circle_body("pond", 101.0, -49.0, 0.8f, 2.5));
  water_live::DomainWaters waters;
  waters.bodies = {bodies.data(), bodies.size()};
  DomainDesc d;
  std::string error;
  REQUIRE_MESSAGE(water_live::domain_from_block(block, d, &error, nullptr, &waters), error);
  CHECK(d.start_body == "pond");
  // Cell (1, 1)'s centre is world (100.75, -49.25): inside; (4, 1)'s (102.25, -49.25): outside.
  CHECK(d.depth_m[1 * 8 + 1] == doctest::Approx(0.5));
  CHECK(d.depth_m[1 * 8 + 4] == 0.0);
  // A body the scene does not have.
  block.start_body = "lake";
  CHECK_FALSE(water_live::domain_from_block(block, d, &error, nullptr, &waters));
  CHECK(error.find("\"lake\"") != std::string::npos);
  // A body reaching past the domain.
  bodies[0] = circle_body("pond", 101.0, -49.0, 1.5f, 2.5);
  block.start_body = "pond";
  CHECK_FALSE(water_live::domain_from_block(block, d, &error, nullptr, &waters));
  CHECK(error.find("wholly inside") != std::string::npos);
}

TEST_CASE("water_live: a body that fills is flooded on the domain's grid from its seed") {
  scene::LiveWater block = basin_block();
  block.water.clear();
  block.boxes.clear();
  block.ramps.clear();
  block.size = Vec2{4.0f, 4.0f};
  // A rim one cell wide, 1 m high, round the domain's edge, and a wall across x = 2: the fill
  // from (100.75, -49.25) keeps to the west half.
  scene::LiveWaterBox rim;
  rim.height_m = 1.0f;
  rim.min = Vec2{0.0f, 0.0f};
  rim.max = Vec2{4.0f, 0.5f};
  block.boxes.push_back(rim);
  rim.min = Vec2{0.0f, 3.5f};
  rim.max = Vec2{4.0f, 4.0f};
  block.boxes.push_back(rim);
  rim.min = Vec2{0.0f, 0.0f};
  rim.max = Vec2{0.5f, 4.0f};
  block.boxes.push_back(rim);
  rim.min = Vec2{3.5f, 0.0f};
  rim.max = Vec2{4.0f, 4.0f};
  block.boxes.push_back(rim);
  rim.min = Vec2{2.0f, 0.0f};
  rim.max = Vec2{2.5f, 4.0f};
  block.boxes.push_back(rim);
  block.start_body = "hollow";
  std::vector<scene::WaterBody> bodies(1);
  bodies[0].name = "hollow";
  bodies[0].level_m = 2.4;
  scene::WaterFill fill;
  fill.seed = WorldPos{100.75, 0.0, -49.25};
  bodies[0].shape.fill = fill;
  water_live::DomainWaters waters;
  waters.bodies = {bodies.data(), bodies.size()};
  DomainDesc d;
  std::string error;
  REQUIRE_MESSAGE(water_live::domain_from_block(block, d, &error, nullptr, &waters), error);
  CHECK(d.depth_m[1 * 8 + 1] == doctest::Approx(0.4));
  CHECK(d.depth_m[6 * 8 + 3] == doctest::Approx(0.4));
  CHECK(d.depth_m[3 * 8 + 5] == 0.0);  // beyond the wall
  CHECK(d.depth_m[0] == 0.0);          // the rim
  // With the level over the rim, the flood reaches the edge: refused.
  bodies[0].level_m = 3.5;
  CHECK_FALSE(water_live::domain_from_block(block, d, &error, nullptr, &waters));
  CHECK(error.find("past the domain's edge") != std::string::npos);
}

TEST_CASE("water_live: a live domain over baked water it does not name is refused, naming both") {
  scene::LiveWater block = basin_block();
  std::vector<scene::WaterBody> bodies;
  bodies.push_back(circle_body("far", 200.0, 0.0, 5.0f, 1.0));
  bodies.push_back(circle_body("near", 104.5, -49.0, 1.0f, 1.0));  // crosses the east edge
  water_live::DomainWaters waters;
  waters.bodies = {bodies.data(), bodies.size()};
  DomainDesc d;
  std::string error;
  CHECK_FALSE(water_live::domain_from_block(block, d, &error, nullptr, &waters));
  CHECK(error.find("\"basin\"") != std::string::npos);
  CHECK(error.find("\"near\"") != std::string::npos);
  // Baked, the domain draws nothing live, and nothing is refused.
  block.tier = scene::LiveWaterTier::Baked;
  CHECK(water_live::domain_from_block(block, d, &error, nullptr, &waters));
  // A channel through it.
  block.tier = scene::LiveWaterTier::Live;
  bodies.pop_back();
  waters.bodies = {bodies.data(), bodies.size()};
  std::vector<scene::WaterChannel> channels(1);
  channels[0].name = "brook";
  channels[0].points.push_back(WorldPos{99.0, 1.0, -49.0});
  channels[0].points.push_back(WorldPos{105.0, 0.5, -49.0});
  channels[0].width_m.push_back(1.0f);
  channels[0].width_m.push_back(1.0f);
  waters.channels = {channels.data(), channels.size()};
  CHECK_FALSE(water_live::domain_from_block(block, d, &error, nullptr, &waters));
  CHECK(error.find("\"brook\"") != std::string::npos);
}

TEST_CASE("water_live: a baked block naming a body that fills loads, and floods nothing") {
  // The tier's documented fallback (water_live.md, "A domain over a scene's own ground"): a baked
  // block steps nothing, so its start body is never flooded over a floor it does not sample. Here
  // the fill's seed is outside the domain, which a live block refuses.
  scene::LiveWater block = basin_block();
  block.start_body = "pond";
  std::vector<scene::WaterBody> bodies(1);
  bodies[0].name = "pond";
  bodies[0].level_m = 5.0;
  scene::WaterFill fill;
  fill.seed = WorldPos{90.0, 0.0, -49.0};
  bodies[0].shape.fill = fill;
  water_live::DomainWaters waters;
  waters.bodies = {bodies.data(), bodies.size()};
  DomainDesc d;
  std::string error;
  CHECK_FALSE(water_live::domain_from_block(block, d, &error, nullptr, &waters));
  block.tier = scene::LiveWaterTier::Baked;
  REQUIRE_MESSAGE(water_live::domain_from_block(block, d, &error, nullptr, &waters), error);
  CHECK_FALSE(d.live);
  // The block's own region and nothing from the body: 0.75 m over the flat floor's first cell.
  CHECK(d.depth_m[0] == doctest::Approx(0.75));
  CHECK(d.depth_m[7] == 0.0);
}

TEST_CASE("water_live: a winding channel is judged segment by segment, not by its box") {
  // A stream round two sides of the domain (x 100 to 104, z -50 to -48): its centreline's box
  // covers the domain, no segment's reach does, so it loads; a reach that turns in across it is
  // refused.
  scene::LiveWater block = basin_block();
  std::vector<scene::WaterChannel> channels(1);
  channels[0].name = "brook";
  for (const WorldPos p :
       {WorldPos{98.0, 1.0, -52.0}, WorldPos{106.0, 0.8, -52.0}, WorldPos{106.0, 0.6, -46.0}}) {
    channels[0].points.push_back(p);
    channels[0].width_m.push_back(1.0f);
  }
  water_live::DomainWaters waters;
  waters.channels = {channels.data(), channels.size()};
  DomainDesc d;
  std::string error;
  CHECK_MESSAGE(water_live::domain_from_block(block, d, &error, nullptr, &waters), error);
  channels[0].points.push_back(WorldPos{102.0, 0.4, -46.0});
  channels[0].points.push_back(WorldPos{102.0, 0.2, -49.0});
  channels[0].width_m.push_back(1.0f);
  channels[0].width_m.push_back(1.0f);
  waters.channels = {channels.data(), channels.size()};
  CHECK_FALSE(water_live::domain_from_block(block, d, &error, nullptr, &waters));
  CHECK(error.find("\"brook\"") != std::string::npos);
}

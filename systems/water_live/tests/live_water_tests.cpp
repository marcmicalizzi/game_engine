// A scene's live domain without a device (docs/subsystems/water_live.md, "A scene's domain"): the
// block read into a grid, a bed and a start; the owed ticks and the owner's decision A; the tick
// system in an executor-less scheduler.
#include <domain/sim/scheduler.h>
#include <schemas/scene.h>
#include <systems/water_live/live_water.h>

#include <doctest/doctest.h>

#include <cmath>
#include <string>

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

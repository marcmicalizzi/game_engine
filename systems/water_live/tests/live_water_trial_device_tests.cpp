// W227 (docs/subsystems/water_live.md, "Beside baked water"; ADR-0081 decision 12): on a device,
// the trial the scene's read asks for makes the domain's step and lets it go, and the domain made
// after it is made as it was without one. The block is engine-view's claim scene's
// (apps/engine_view/tests/live_water_claim_tests.cpp): 16 m by 16 m at 0.25 m, a floor at -0.5 m.

#include "water_live_test_device.h"

#include <domain/gfx/device.h>
#include <systems/water_live/live_water.h>

#include <doctest/doctest.h>

#include <chrono>
#include <string>

using namespace engine;

namespace {
f64 ms_since(std::chrono::steady_clock::time_point start) {
  return std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - start).count();
}
}  // namespace

TEST_CASE("water_live: the trial makes the domain's step on a device and lets it go") {
  gfx::Device device;
  if (!water_live_test::open_device(device)) return;
  scene::LiveWater block;
  block.name = "claim";
  block.tier = scene::LiveWaterTier::Live;
  block.origin = WorldPos{-8.0, -0.5, -8.0};
  block.size = Vec2{16.0f, 16.0f};
  block.cell_m = 0.25f;
  block.manning = 0.03f;
  block.start_body = "pond";  // not the trial's: it makes the step from the grid and edges alone
  std::string why;
  // Each trial timed: what a load pays for it at this size (water_live.md, "Beside baked water").
  auto start = std::chrono::steady_clock::now();
  REQUIRE_MESSAGE(water_live::try_live_step(device, block, water_live::LiveOptions{}, &why), why);
  const f64 first_ms = ms_since(start);
  CHECK(why.empty());
  // Twice: the first trial kept nothing that stops a second.
  start = std::chrono::steady_clock::now();
  REQUIRE_MESSAGE(water_live::try_live_step(device, block, water_live::LiveOptions{}, &why), why);
  MESSAGE("the trial at 64 x 64: " << first_ms << " ms the first, " << ms_since(start)
                                   << " ms the second");
  // The domain proper is made after it, from the same grid, as the load makes it.
  block.start_body.clear();
  water_live::DomainDesc domain;
  REQUIRE_MESSAGE(water_live::domain_from_block(block, domain, &why), why);
  CHECK(domain.grid.nx == 64u);
  CHECK(domain.grid.ny == 64u);
  water_live::LiveWater water;
  REQUIRE_MESSAGE(water.create(device, domain, water_live::LiveOptions{}, &why), why);
  CHECK(water.stepping());
  water.destroy();
}

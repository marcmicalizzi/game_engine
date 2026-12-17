// W227 (docs/subsystems/water_live.md, "Beside baked water"; ADR-0081 decision 12): the trial the
// scene's read asks for before it claims a live domain's start body, `try_live_step`, refuses as
// `DeviceStep::create` refuses. These two refusals come before the device is touched, so the cases
// hand it a device that was never opened: a trial that reached the device would fail here, not
// pass. The device's own half is live_water_trial_device_tests.cpp.

#include <domain/gfx/device.h>
#include <systems/water_live/live_water.h>

#include <doctest/doctest.h>

#include <string>

using namespace engine;

TEST_CASE("water_live: the trial refuses an empty grid before it touches the device") {
  gfx::Device never_opened;       // not const: a const object needs a user-given constructor
  water_live::DomainDesc domain;  // a grid of no cells: DeviceStep::create's first refusal
  domain.name = "empty";
  domain.live = true;
  std::string why;
  CHECK_FALSE(water_live::try_live_step(never_opened, domain, water_live::LiveOptions{}, &why));
  CHECK(why == "water_live: an empty grid");
}

TEST_CASE("water_live: the trial refuses a block the domain refuses, with its sentence") {
  gfx::Device never_opened;  // not const: a const object needs a user-given constructor
  scene::LiveWater block;
  block.name = "uneven";
  block.tier = scene::LiveWaterTier::Live;
  block.origin = WorldPos{0.0, 0.0, 0.0};
  block.size = Vec2{1.1f, 1.0f};  // not a whole number of 0.25 m cells
  block.cell_m = 0.25f;
  std::string why;
  CHECK_FALSE(water_live::try_live_step(never_opened, block, water_live::LiveOptions{}, &why));
  CHECK(why == "live_water.size must be a whole number of cells each way, at least one");
  // The start body and the ground are not the trial's: a block naming a body no scene has and
  // asking for a bed from a ground nobody gave is refused for neither (domain_from_block refuses
  // both when the load reads the block), only for its grid.
  block.start_body = "pond";
  block.bed_from_ground = true;
  why.clear();
  CHECK_FALSE(water_live::try_live_step(never_opened, block, water_live::LiveOptions{}, &why));
  CHECK(why == "live_water.size must be a whole number of cells each way, at least one");
}

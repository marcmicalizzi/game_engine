// engine-lint: allow-test-device-profile what is under the water is seen by traced rays alone
// A wet surface seen under water, on a GPU (roadmap W408; docs/subsystems/materials.md, "A wet
// surface"): a slab on the bed of a pool (refract_shot.h) in a scene the rain has wet, through the
// pool's surface and by an eye in it. A file of its own because a wet scene's constant is a
// pipeline no other case of the pool compiles, minutes of a card that has not met it (T454).
#include "refract_shot.h"

#include <core/math/world.h>
#include <domain/gfx/device.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/scene.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cstdio>
#include <string>
#include <wet_surface_reference.h>  // domain/gfx/tests

using namespace engine;
using namespace engine::renderer;

#if ENGINE_WATER_TESTS_DUNES

using namespace engine::refract_test;

// W408, a wet surface under water (`wet_surface_under_water`; materials.md, "A wet surface"). The
// slab of vertex_colour_bed_tests.cpp in grey brick, in a scene whose rain has filled its pores,
// seen through the pool's surface and by an eye in the pool: both draw it as a dry slab of the
// colour the double mirror gives, darkened by its pores with the film's top taken back out, and as
// rough as it was. The third slab is the grey one dry: 0.4 becomes 0.278, so a lit pixel falls by
// 15 % of its code (the 1 / 2.2 power of 0.695), and 4 codes are asked. Through the surface the
// slab's top is about 7,500 pixels (that file's arithmetic); from the eye 5.8 m off, 59 degrees
// from its vertical, 9 m^2 x 0.51 / 34 m^2 is 0.136 sr, about 10,400. A quarter of the fewer is
// asked of each.
// Red with `wet_ground_untop` taken out of `wet_surface_under_water` (both views); the eye's alone
// with the resolve's `if (eye_wet)` line taken out, which leaves the film's top and its gloss on.
TEST_CASE("wet surface: a wet slab under still water keeps its darkening and has no film") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_refract_wet");
  Restore restore;
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(gfx::DeviceOptions{}, &error), error);
  const std::string scene =
      pool_scene(R"({"mesh": 0, "translation": [0, 0, 0], "ground": true})", true,
                 R"(, "absorption": [0.12, 0.05, 0.04], "scattering": [0.01, 0.012, 0.015])");
  namespace wet_ref = gfx::wet_surface_reference;
  constexpr f64 k_grey[3] = {0.4, 0.4, 0.4};
  constexpr f32 k_brick = 0.326f;
  // Two statements, not one call inside the other: MSVC 14.52 at `/O2` stops with an internal
  // compiler error (C1001) on the nested form here (docs/ci/hosted-ci.md, 2027-01-01).
  const wet_ref::Wet wetted =
      wet_ref::term(k_grey, 1.0, 0.0, 1.0, static_cast<f64>(k_brick));  // box_gltf: rough 1
  const wet_ref::Wet seen_as = wet_ref::under_water(wetted, 1.0);
  char twin_color[96];
  std::snprintf(twin_color, sizeof(twin_color), "%.9g, %.9g, %.9g", seen_as.albedo[0],
                seen_as.albedo[1], seen_as.albedo[2]);
  for (const bool in_water : {false, true}) {
    CAPTURE(in_water);
    ShotDesc d;
    d.scene = scene.c_str();
    d.eye = in_water ? WorldPos{0.0, -2.7, -5.0} : WorldPos{-5.0, -0.5, -5.0};
    d.target = in_water ? WorldPos{0.0, -5.7, 0.0} : WorldPos{0.0, -5.8, 0.0};
    d.objects = true;  // the default
    d.underwater = in_water;
    d.name_body = in_water;
    d.eye_water.in_water = in_water;
    d.eye_water.level = -2.0;
    d.log_hx = 1.5f;
    d.log_h = 0.3f;
    d.log_hz = 1.5f;
    d.log_color = "0.4, 0.4, 0.4";
    Shot dry[1], wet[1], twin[1];
    shoot(device, tmp, d, 1, dry);
    d.log_porosity = k_brick;
    d.surface_wetness = 1.0f;
    shoot(device, tmp, d, 1, wet);
    d.log_porosity = -1.0f;
    d.surface_wetness = 0.0f;
    d.log_color = twin_color;
    shoot(device, tmp, d, 1, twin);
    REQUIRE(wet[0].water_instance != ~0u);
    REQUIRE(wet[0].log_instance != ~0u);
    if (!in_water) REQUIRE(wet[0].stats.water_refract);
    CHECK(wet[0].frame.ids == dry[0].frame.ids);
    CHECK(wet[0].frame.ids == twin[0].frame.ids);
    // The slab's own pixels from the water, the pool's from over it.
    const u32 shown = in_water ? wet[0].log_instance : wet[0].water_instance;
    const auto apart = [](const CapturedFrame& a, const CapturedFrame& b, u32 p) {
      i32 most = 0;
      for (u32 c = 0; c < 3; ++c) {
        const i32 step = i32{a.color[p * 4 + c]} - i32{b.color[p * 4 + c]};
        most = std::max(most, step < 0 ? -step : step);
      }
      return most;
    };
    u32 darker = 0;
    i32 worst = 0;
    for (u32 p = 0; p < d.width * d.height; ++p) {
      if (wet[0].frame.ids[p * k_id_words] != shown) continue;
      if (apart(twin[0].frame, dry[0].frame, p) >= 4) ++darker;
      worst = std::max(worst, apart(wet[0].frame, twin[0].frame, p));
    }
    MESSAGE("a wet slab, the eye in the water "
            << in_water << ": " << darker << " pixels show the water in its pores, worst " << worst
            << " of 255 from its twin's");
    REQUIRE_MESSAGE(darker > 1900u, "the slab shows, and its wet colour is another than its dry");
    CHECK(worst <= 1);
  }
  device.destroy();
}

#endif  // ENGINE_WATER_TESTS_DUNES

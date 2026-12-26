// engine-lint: allow-test-device-profile every picture here is traced: titanxp has no ray queries
//
// A mesh's vertex colours at a hit under the water, on a GPU (roadmap R244;
// docs/subsystems/renderer.md): the resolve's hit shading under a pool (refract_shot.h) takes a
// bed's `COLOR_0` as the renderer's own cases take a surface's. A file of its own because the
// switch is a pipeline no other case of the suite compiles, minutes of a card that has not met it
// (T454).
#include "refract_shot.h"

#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/gfx/device.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/scene.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cstdio>
#include <string>

using namespace engine;
using namespace engine::renderer;

#if ENGINE_WATER_TESTS_DUNES

using namespace engine::refract_test;

// R244, the hit under the water. A bed of slabs 3 m square and 0.3 m thick stands in for the pool's
// bed under 4 m of still water, seen as the refraction's log on the bed is
// (refract_scene_tests.cpp): one whose mesh carries a colour, one whose base colour is the product,
// and one with neither. The ray through the surface shades the
// first as the second, to the byte's rounding the renderer's own cases allow (the two base colours
// are about 1e-6 apart), and the third is another picture. Its floor is by arithmetic: the slab's
// top is seen through the surface 66 degrees from the vertical over 9 m^2 x 0.129 x 0.085 rad^2 a
// square metre, about 7,500 of the picture's pixels at 277 pixels a radian, and a quarter is asked.
TEST_CASE("vertex colour: a coloured bed under still water is the product's bed") {
  const test::TempDir tmp("water_refract_vertex_color");
  Restore restore;
  const std::string scene =
      pool_scene(R"({"mesh": 0, "translation": [0, 0, 0], "ground": true})", true,
                 R"(, "absorption": [0.12, 0.05, 0.04], "scattering": [0.01, 0.012, 0.015])");
  // Bytes hold it exactly, so the product below is the file's to the float's rounding.
  const Vec3 tint{1.0f, 128.0f / 255.0f, 64.0f / 255.0f};
  char product[96];
  std::snprintf(product, sizeof(product), "0.8, %.9g, %.9g", 0.8 * 128.0 / 255.0,
                0.8 * 64.0 / 255.0);
  ShotDesc d;
  d.scene = scene.c_str();
  d.eye = WorldPos{-5.0, -0.5, -5.0};
  d.target = WorldPos{0.0, -5.8, 0.0};
  d.objects = true;  // the default
  d.vertex_color = true;
  d.log_hx = 1.5f;
  d.log_h = 0.3f;
  d.log_hz = 1.5f;
  d.log_color = "0.8, 0.8, 0.8";
  d.log_vertex_color = &tint;
  {
    SceneData data;  // no device: the load holds the slab's colours, and nothing for the rest
    load_shot(tmp, d, data);
    REQUIRE(data.vertex_colors.any());
    CHECK(data.vertex_colors.runs[0].vertex_count >= 24u);
    CHECK(data.vertex_colors.colors.size() == data.vertex_colors.runs[0].vertex_count);
  }
  if (!gpu_here()) return;
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(gfx::DeviceOptions{}, &error), error);
  Shot colored[1], baked[1], white[1];
  shoot(device, tmp, d, 1, colored);
  d.log_vertex_color = nullptr;
  shoot(device, tmp, d, 1, white);
  d.log_color = product;
  shoot(device, tmp, d, 1, baked);
  device.destroy();
  REQUIRE(colored[0].stats.water_refract);
  REQUIRE(colored[0].water_instance != ~0u);
  CHECK(colored[0].frame.ids == baked[0].frame.ids);
  CHECK(colored[0].frame.ids == white[0].frame.ids);
  const auto apart = [](const CapturedFrame& a, const CapturedFrame& b, u32 p) {
    i32 most = 0;
    for (u32 c = 0; c < 3; ++c) {
      const i32 step = i32{a.color[p * 4 + c]} - i32{b.color[p * 4 + c]};
      most = std::max(most, step < 0 ? -step : step);
    }
    return most;
  };
  u32 seen = 0;  // water pixels the slab's colour is plain in
  i32 worst = 0;
  for (u32 p = 0; p < d.width * d.height; ++p) {
    if (!is_water(colored[0].frame, p, colored[0].water_instance)) continue;
    if (apart(baked[0].frame, white[0].frame, p) >= 8) ++seen;
    worst = std::max(worst, apart(colored[0].frame, baked[0].frame, p));
  }
  MESSAGE("the coloured bed: " << seen << " water pixels show its colour, worst " << worst
                               << " of 255 from the product's");
  REQUIRE(seen > 1900u);
  CHECK(worst <= 1);
}

#endif  // ENGINE_WATER_TESTS_DUNES

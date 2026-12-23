// A decal at a hit under the water, on a GPU (roadmap R467; docs/subsystems/renderer.md,
// "Projected decals"): the resolve's hit shading under a pool (refract_shot.h) lays a scene's
// decals over what stands on the bed as the renderer's own cases lay them over a floor. A file of
// its own because a scene with a decal is a pipeline no other case of the suite compiles (T454).
#include "refract_shot.h"

#include <core/math/world.h>
#include <domain/gfx/device.h>
#include <systems/renderer/capture.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cstdio>
#include <decal_reference.h>  // domain/gfx/tests
#include <fstream>
#include <string>

using namespace engine;
using namespace engine::renderer;

#if ENGINE_WATER_TESTS_DUNES

using namespace engine::refract_test;

// R467, the hit under the water. The slab of R244's case (vertex_colour_bed_tests.cpp), red and
// under the same 4 m of still water, once under three decals and once of the material
// `decal_reference.h` makes of the two. A box each for the top and the two sides the eye sees, each
// whole on the face it is turned to and gone on the others, which stand at 90 degrees to it. Every
// scene holds the prop, so its clusters are counted in each and the ids are the same words. The
// pixel floor is that case's.
TEST_CASE("decals: a decal on what stands under still water is the blend's material") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_refract_decal");
  Restore restore;
  {
    std::ofstream file(tmp.file("paint.gltf"), std::ios::binary);
    file << box_gltf(0.5f, 0.1f, 0.5f, "0.8, 0.8, 0.8");
  }
  std::string plain =
      pool_scene(R"({"mesh": 0, "translation": [0, 0, 0], "ground": true})", true,
                 R"(, "absorption": [0.12, 0.05, 0.04], "scattering": [0.01, 0.012, 0.015])");
  plain.insert(plain.rfind('}'), R"(, "props": [{"name": "paint", "mesh": "paint.gltf"}])");
  // Each box holds the whole slab: 3 m square and 0.3 m thick, on the bed at -6 m.
  std::string painted = plain;
  painted.insert(painted.rfind('}'), R"(, "decals": [
    {"name": "top", "prop": "paint", "position": [0, -5.85, 0], "size": [4, 4, 4], "opacity": 0.6},
    {"name": "west", "prop": "paint", "position": [0, -5.85, 0], "size": [4, 4, 4], "opacity": 0.6,
     "rotation": [0, 0, 0.70710678, 0.70710678]},
    {"name": "north", "prop": "paint", "position": [0, -5.85, 0], "size": [4, 4, 4], "opacity": 0.6,
     "rotation": [-0.70710678, 0, 0, 0.70710678]}])");
  decal_ref::Box box;
  box.opacity = 0.6;
  decal_ref::Layer layer;
  layer.albedo = {0.8, 0.8, 0.8};
  decal_ref::Surface slab;
  slab.albedo = {0.85, 0.1, 0.05};
  slab.normal = {0.0, 1.0, 0.0};
  const decal_ref::Surface both =
      decal_ref::over(box, layer, false, {0.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, slab);
  char blend[96];
  std::snprintf(blend, sizeof(blend), "%.9g, %.9g, %.9g", both.albedo.x, both.albedo.y,
                both.albedo.z);
  ShotDesc d;
  d.scene = plain.c_str();
  d.eye = WorldPos{-5.0, -0.5, -5.0};
  d.target = WorldPos{0.0, -5.8, 0.0};
  d.objects = true;  // the default
  d.log_hx = 1.5f;
  d.log_h = 0.3f;
  d.log_hz = 1.5f;
  d.log_color = "0.85, 0.1, 0.05";
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(gfx::DeviceOptions{}, &error), error);
  Shot bare[1], decals[1], baked[1];
  shoot(device, tmp, d, 1, bare);
  d.scene = painted.c_str();
  shoot(device, tmp, d, 1, decals);
  d.scene = plain.c_str();
  d.log_color = blend;
  shoot(device, tmp, d, 1, baked);
  device.destroy();
  REQUIRE(decals[0].stats.water_refract);
  REQUIRE(decals[0].water_instance != ~0u);
  CHECK(decals[0].frame.ids == bare[0].frame.ids);
  CHECK(decals[0].frame.ids == baked[0].frame.ids);
  const auto apart = [](const CapturedFrame& a, const CapturedFrame& b, u32 p) {
    i32 most = 0;
    for (u32 c = 0; c < 3; ++c) {
      const i32 step = i32{a.color[p * 4 + c]} - i32{b.color[p * 4 + c]};
      most = std::max(most, step < 0 ? -step : step);
    }
    return most;
  };
  u32 seen = 0;  // water pixels the paint is plain in
  i32 worst = 0;
  for (u32 p = 0; p < d.width * d.height; ++p) {
    if (!is_water(decals[0].frame, p, decals[0].water_instance)) continue;
    if (apart(baked[0].frame, bare[0].frame, p) >= 8) ++seen;
    worst = std::max(worst, apart(decals[0].frame, baked[0].frame, p));
  }
  MESSAGE("the painted slab: " << seen << " water pixels show the paint, worst " << worst
                               << " of 255 from the material's");
  REQUIRE(seen > 1900u);
  CHECK(worst <= 1);
}

#endif  // ENGINE_WATER_TESTS_DUNES

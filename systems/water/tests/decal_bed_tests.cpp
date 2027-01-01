// engine-lint: allow-test-device-profile what is under the water is seen by traced rays alone
// A decal at a hit under the water, on a GPU (roadmap R467; docs/subsystems/renderer.md,
// "Projected decals"): the resolve's hit shading under a pool (refract_shot.h) lays a scene's
// decals over what stands on the bed as the renderer's own cases lay them over a floor, and lays
// them under the rain's wetness where the slab is wet (W408; materials.md, "A wet surface"). A file
// of its own because a scene with a decal is a pipeline no other case of the suite compiles (T454).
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
#include <wet_surface_reference.h>  // domain/gfx/tests

using namespace engine;
using namespace engine::renderer;

#if ENGINE_WATER_TESTS_DUNES

using namespace engine::refract_test;

namespace {

// The slab of R244's case (vertex_colour_bed_tests.cpp) under the same 4 m of still water, and the
// prop whose material the decals lay. Every scene holds the prop, so its clusters are counted in
// each and the ids are the same words.
std::string slab_scene(const test::TempDir& tmp, bool decals) {
  {
    std::ofstream file(tmp.file("paint.gltf"), std::ios::binary);
    file << box_gltf(0.5f, 0.1f, 0.5f, "0.8, 0.8, 0.8");
  }
  std::string scene =
      pool_scene(R"({"mesh": 0, "name": "slab", "translation": [0, 0, 0], "ground": true})", true,
                 R"(, "absorption": [0.12, 0.05, 0.04], "scattering": [0.01, 0.012, 0.015])");
  scene.insert(scene.rfind('}'), R"(, "props": [{"name": "paint", "mesh": "paint.gltf"}])");
  if (!decals) return scene;
  // A box each for the top and the two sides the eye sees, each whole on the face it is turned to
  // and gone on the others, which stand at 90 degrees to it. Each holds the whole slab: 3 m square
  // and 0.3 m thick, on the bed at -6 m.
  scene.insert(scene.rfind('}'), R"(, "decals": [
    {"name": "top", "prop": "paint", "position": [0, -5.85, 0], "size": [4, 4, 4], "opacity": 0.6},
    {"name": "west", "prop": "paint", "position": [0, -5.85, 0], "size": [4, 4, 4], "opacity": 0.6,
     "rotation": [0, 0, 0.70710678, 0.70710678]},
    {"name": "north", "prop": "paint", "position": [0, -5.85, 0], "size": [4, 4, 4], "opacity": 0.6,
     "rotation": [-0.70710678, 0, 0, 0.70710678]}])");
  return scene;
}

// The red slab from over the pool.
constexpr const char* k_red = "0.85, 0.1, 0.05";
ShotDesc slab_shot() {
  ShotDesc d;
  d.eye = WorldPos{-5.0, -0.5, -5.0};
  d.target = WorldPos{0.0, -5.8, 0.0};
  d.objects = true;  // the default
  d.log_hx = 1.5f;
  d.log_h = 0.3f;
  d.log_hz = 1.5f;
  d.log_color = k_red;
  return d;
}

// The dry material `decal_reference.h` makes of the red slab and the paint over it.
decal_ref::Surface painted_slab() {
  decal_ref::Box box;
  box.opacity = 0.6;
  decal_ref::Layer layer;
  layer.albedo = {0.8, 0.8, 0.8};
  decal_ref::Surface slab;
  slab.albedo = {0.85, 0.1, 0.05};
  slab.normal = {0.0, 1.0, 0.0};
  return decal_ref::over(box, layer, false, {0.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, slab);
}

// The most a channel of pixel `p` differs by, in codes.
i32 apart(const CapturedFrame& a, const CapturedFrame& b, u32 p) {
  i32 most = 0;
  for (u32 c = 0; c < 3; ++c) {
    const i32 step = i32{a.color[p * 4 + c]} - i32{b.color[p * 4 + c]};
    most = std::max(most, step < 0 ? -step : step);
  }
  return most;
}

}  // namespace

// R467, the hit under the water. The slab, red, once under three decals and once of the material
// `decal_reference.h` makes of the two. The pixel floor is that of R244's case.
TEST_CASE("decals: a decal on what stands under still water is the blend's material") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_refract_decal");
  Restore restore;
  const std::string plain = slab_scene(tmp, false);
  const std::string painted = slab_scene(tmp, true);
  const decal_ref::Surface both = painted_slab();
  char blend[96];
  std::snprintf(blend, sizeof(blend), "%.9g, %.9g, %.9g", both.albedo.x, both.albedo.y,
                both.albedo.z);
  ShotDesc d = slab_shot();
  d.scene = plain.c_str();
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

// R467 under W408: the paint on a wet slab under water is wet with it. The slab above in brick
// (porosity 0.326, its pores full), drawn five ways: bare, under the decals alone, wet alone, both,
// and a dry slab of the material the two double mirrors give in that order, the blend and then its
// wetness (`decal_ref::over`, then `wet_surface_reference.h`).
//
// **What the other order draws**, by water_refract.slang's code: wetting first and laying the paint
// after leaves the paint dry over a slab already dark. With the pores full and the top given back,
// an albedo a is drawn as 0.5628 a / (1 - 0.4744 a). The opacity is 0.6, so
//   the paint, then the wetness:  (0.820, 0.520, 0.500) becomes (0.755, 0.389, 0.369);
//   the wetness, then the paint:  0.4 (0.802, 0.059, 0.029) + 0.6 (0.8) is (0.801, 0.504, 0.492),
// which is the decal on the dry slab, (0.820, 0.520, 0.500), to a few hundredths.
//
// In codes, a reasoned guess and not a measurement: the default sun and the stand-in sky through
// 3.7 m of this water and back up the refracted view leave a white slab about 0.24 linear in green
// and 0.29 in blue, and the sky's reflection and the water's own light add about 0.07 and 0.09.
// Through the 1 / 2.2 power the right order is about 112 in green and 122 in blue, the other order
// 120 and 132, the decal alone 121 and 133. So the other order moves the slab's pixels by about 8
// codes and is about one code from the dry decal's: it fails both checks below, each allowing or
// asking a bound well inside that.
//
// The premises' bounds. The pixels: the slab's top is about 7,500 of them (R244's arithmetic) and a
// quarter is asked. The paint: 8 codes, the case's above; about 30 are expected in green. The
// wetness alone: green 0.100 becomes 0.059, about 4 codes by the same guess, and 2 are asked. The
// decal alone against the material's: about 9 codes by the same guess, and 4 are asked.
TEST_CASE("decals: a decal on a wet slab under still water is wet with the slab") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_refract_wet_decal");
  Restore restore;
  const std::string plain = slab_scene(tmp, false);
  const std::string painted = slab_scene(tmp, true);
  namespace wet_ref = gfx::wet_surface_reference;
  constexpr f32 k_brick = 0.326f;
  const decal_ref::Surface blend = painted_slab();
  const f64 dry_blend[3] = {blend.albedo.x, blend.albedo.y, blend.albedo.z};
  // Two statements, not one call inside the other: MSVC 14.52 at `/O2` stops with an internal
  // compiler error (C1001) on the nested form here (docs/ci/hosted-ci.md, 2027-01-01).
  const wet_ref::Wet wetted =
      wet_ref::term(dry_blend, blend.roughness, blend.metallic, 1.0, static_cast<f64>(k_brick));
  const wet_ref::Wet seen_as = wet_ref::under_water(wetted, blend.roughness);
  char twin_color[96];
  std::snprintf(twin_color, sizeof(twin_color), "%.9g, %.9g, %.9g", seen_as.albedo[0],
                seen_as.albedo[1], seen_as.albedo[2]);
  ShotDesc d = slab_shot();
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(gfx::DeviceOptions{}, &error), error);
  Shot bare[1], decal_alone[1], wet_alone[1], both[1], twin[1];
  d.scene = plain.c_str();
  shoot(device, tmp, d, 1, bare);
  d.scene = painted.c_str();
  shoot(device, tmp, d, 1, decal_alone);
  d.log_porosity = k_brick;
  d.surface_wetness = 1.0f;
  shoot(device, tmp, d, 1, both);
  d.scene = plain.c_str();
  shoot(device, tmp, d, 1, wet_alone);
  d.log_porosity = -1.0f;
  d.surface_wetness = 0.0f;
  d.log_color = twin_color;
  shoot(device, tmp, d, 1, twin);
  device.destroy();
  REQUIRE_MESSAGE(both[0].stats.water_refract, "the view through the water is traced");
  REQUIRE_MESSAGE(both[0].water_instance != ~0u, "the scene has a body of water");
  for (const Shot* other : {&bare[0], &decal_alone[0], &wet_alone[0], &twin[0]})
    REQUIRE_MESSAGE(both[0].frame.ids == other->frame.ids, "the five shots are of one view");
  u32 painted_px = 0;  // water pixels that show the paint on the dry slab
  u32 wetted_px = 0;   // of those, the ones the wetness alone reaches
  u32 told_apart = 0;  // of those, the ones a wet decal and a dry one differ in
  u32 not_dry = 0;     // of those, the ones drawn unlike the decal on the dry slab
  u32 not_bare = 0;    // and unlike the wet slab with no decal
  i32 worst = 0;
  for (u32 p = 0; p < d.width * d.height; ++p) {
    if (!is_water(both[0].frame, p, both[0].water_instance)) continue;
    worst = std::max(worst, apart(both[0].frame, twin[0].frame, p));
    if (apart(decal_alone[0].frame, bare[0].frame, p) < 8) continue;
    ++painted_px;
    if (apart(wet_alone[0].frame, bare[0].frame, p) < 2) continue;
    ++wetted_px;
    if (apart(twin[0].frame, decal_alone[0].frame, p) < 4) continue;
    ++told_apart;
    if (apart(both[0].frame, decal_alone[0].frame, p) >= 4) ++not_dry;
    if (apart(both[0].frame, wet_alone[0].frame, p) >= 8) ++not_bare;
  }
  MESSAGE("a decal on a wet slab: "
          << painted_px << " water pixels show the paint, " << wetted_px << " of them the wetness, "
          << told_apart << " tell a wet decal from a dry one; " << not_dry
          << " are not the dry decal's, " << not_bare << " not the bare wet slab's, worst " << worst
          << " of 255 from the wet blend's");
  REQUIRE_MESSAGE(painted_px > 1900u, "the decals cover the slab under the water");
  REQUIRE_MESSAGE(wetted_px > 1900u, "the wetness reaches the pixels the decals cover");
  REQUIRE_MESSAGE(told_apart > 1900u, "a wet decal and a dry one are two pictures here");
  CHECK(worst <= 1);
  CHECK(not_dry > 1900u);
  CHECK(not_bare > 1900u);
}

#endif  // ENGINE_WATER_TESTS_DUNES

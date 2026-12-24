// The resolve by pixel class on a scene with water (roadmap R151; docs/subsystems/renderer.md,
// "The resolve by pixel class"). Under `renderer.resolve.classes=modules` the pixels that cannot
// touch water are drawn by the resolve module that has none, and only the water class and the wet
// class by the scene's own. What is held here, on a basin with a wet band: `draws` is the one
// draw's bytes; `modules` is the one draw's picture to what two modules' arithmetic can differ by
// (a code on a handful of pixels, and none measured); the wet class holds every pixel the water
// module wets (drawn by the plain module it is not the picture, and only the wet class's pixels
// move); every pixel has a class that is drawn; and each class by a pipeline of its own (R287,
// `renderer.resolve.class_fold`) is the one draw's bytes. The same splits from under the basin's
// level are resolve_class_under_water_tests.cpp's, and the measurement words and the reflection's
// shortcut resolve_sweep_water_tests.cpp's (T454). The wet ground's walk, counted, is here.

#include "resolve_class_water.h"

#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/gfx/device.h>
#include <domain/gfx/resolve_classes.h>
#include <domain/gfx/visibility_resolve.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_device.h>
#include <test_temp_dir.h>

#include <fstream>
#include <string>

using namespace engine;
using namespace engine::renderer;

#if ENGINE_WATER_TESTS_DUNES

using namespace engine::resolve_water_test;

TEST_CASE("resolve classes: a basin's ground by the module without water is the one draw's") {
  gfx::Device device;
  std::string error;
  if (!device.create(gfx::DeviceOptions{}, &error)) {
    MESSAGE("renderer unavailable here: " << error);
    return;
  }
  if (!device.features().buffer_int64_atomics) {
    MESSAGE("no 64-bit buffer atomics here");
    return;
  }
  const test::TempDir tmp("resolve_class_water");
  const std::string path = tmp.file("basin.json");
  {
    std::ofstream file(path, std::ios::binary);
    file << k_basin;
  }
  // The pipelines are made under it: `cycle` makes the one draw's, the split's and the plain
  // module's, and such a renderer follows the tunable frame by frame once it names a mode.
  ScopedTunable mode("renderer.resolve.classes", "cycle");
  SceneDesc desc;
  REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
  desc.ddc = tmp.file("ddc");
  SceneData data;
  REQUIRE_MESSAGE(load_scene(desc, data, error), error);
  RenderSettings settings;
  ResolvedSettings resolved;
  resolve_settings(settings, device.features(), &data, resolved);
  REQUIRE(check_availability(resolved, device.features()) == RenderAvailability::Ok);
  GpuScene scene;
  REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
  REQUIRE(scene.has_water());
  REQUIRE(scene.water_shore_count() > 0);
  constexpr u32 k_width = 480;
  constexpr u32 k_height = 320;
  SceneRenderer renderer;
  SceneRenderer::Desc rd;
  rd.width = k_width;
  rd.height = k_height;
  REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);
  // R287 (`renderer.resolve.class_fold`): a second renderer on the same scene, each class drawn by
  // a pipeline of its own with the class a constant. The renderer's own case holds it under hills
  // and sky, which hold only the sky and rigid classes; here it is held on the water and wet
  // classes as well (the basin's ground is the rigid class: no layered, alpha-tested or deformed
  // pixel), and every class has its pipeline, the water classes included.
  ScopedTunable fold("renderer.resolve.class_fold", "true");
  SceneRenderer folded;
  REQUIRE_MESSAGE(folded.create(device, scene, resolved, rd, &error), error);
  CHECK(folded.resolve_classes_folded() == gfx::k_resolve_class_all);
  // R373 (`renderer.resolve.class_module`): a third, the classes that have a module of their own
  // drawn by it, the class folded by slangc (the traced water variant's sky and ground,
  // visibility_resolve_rt_water_sky.slang and _ground; the renderer's own case holds the layered
  // ground's). The basin's ground is the rigid class, so here the sky's module draws and the
  // ground's is made and holds no pixel. Without traced shadows no class has one.
  ScopedTunable own("renderer.resolve.class_module", "true");
  SceneRenderer owned;
  REQUIRE_MESSAGE(owned.create(device, scene, resolved, rd, &error), error);
  CHECK(owned.resolve_classes_folded() == gfx::k_resolve_class_all);
  constexpr u32 k_own = (1u << static_cast<u32>(gfx::ResolveClass::Sky)) |
                        (1u << static_cast<u32>(gfx::ResolveClass::Ground));
  CHECK(owned.resolve_classes_own_module() == (resolved.shadows ? k_own : 0u));

  constexpr u32 k_base = gfx::k_resolve_class_all & ~gfx::k_resolve_class_water_mask;
  const u32 water = static_cast<u32>(gfx::ResolveClass::Water);
  const u32 wet = static_cast<u32>(gfx::ResolveClass::Wet);
  // From 14 m up over the basin's rim looking down across it (the water, its wet band and dry
  // ground), and from the same place looking away over the plain (no water in view); then two
  // poses where the band is seen at a grazing angle, which is where the class's point (from the
  // pixel's depth) and the resolve's (from its triangle) are furthest apart along the ray: from
  // the rim at a walker's height, and from thirty metres back, a metre up, where the near rim
  // hides the water (the sight line over it reaches the level a metre short of the far bank's
  // waterline) and what shows is the far bank's band.
  struct Pose {
    const char* name;
    WorldPos position;
    WorldPos target;
    bool water;   // the band is in view
    u32 least;    // and at least this many pixels of it, and of the water where that is in view
    bool hidden;  // the water itself is not
  };
  const Pose poses[4] = {
      {"across the basin", WorldPos{-14.0, 12.0, -14.0}, WorldPos{2.0, -2.0, 2.0}, true, 1000,
       false},
      {"away from it", WorldPos{-14.0, 12.0, -14.0}, WorldPos{-60.0, 2.0, -60.0}, false, 0, true},
      {"from the rim", WorldPos{-17.0, 1.7, 0.0}, WorldPos{10.0, -1.5, 0.0}, true, 1, false},
      {"from thirty metres", WorldPos{-30.0, 1.0, -5.0}, WorldPos{0.0, -1.2, 0.0}, true, 1, true}};
  for (const Pose& pose : poses) {
    const std::string name = pose.name;
    CAPTURE(name);
    FrameDesc frame;
    frame.camera.position = pose.position;
    frame.camera.target = pose.target;
    frame.sky_time_s = 0.0;
    frame.world_time_s = 3.0;
    const auto shoot = [&](CapturedFrame& out) {
      REQUIRE_MESSAGE(renderer.capture(frame, CaptureChannels{}, out, &error), error);
    };

    mode.set("off");
    CapturedFrame one;
    shoot(one);
    CHECK(renderer.resolve_classes_drawn() == 0);

    // Every class by the scene's own module: the one draw's bytes.
    mode.set("draws");
    CapturedFrame draws;
    shoot(draws);
    CHECK(renderer.resolve_classes_drawn() == gfx::k_resolve_class_all);
    CHECK(renderer.resolve_classes_plain() == 0);
    CHECK(draws.color == one.color);

    // Every class by its own folded pipeline: the one draw's bytes, water and wet ground included.
    CapturedFrame by_fold;
    REQUIRE_MESSAGE(folded.capture(frame, CaptureChannels{}, by_fold, &error), error);
    CHECK(folded.resolve_classes_drawn() == gfx::k_resolve_class_all);
    const Apart fold_apart = apart(by_fold, one);
    MESSAGE(name << ": folded against the one draw, " << fold_apart.pixels
                 << " pixels differ, worst " << fold_apart.worst);
    REQUIRE(by_fold.color.size() == one.color.size());
    CHECK(by_fold.color == one.color);

    // R373: the classes with a module of their own by it, the rest as the fold draws them: the
    // one draw's colour and ids (the third renderer's own one draw, made under `cycle`).
    {
      CaptureChannels channels;
      channels.color = true;
      channels.ids = true;
      mode.set("off");
      CapturedFrame own_one;
      REQUIRE_MESSAGE(owned.capture(frame, channels, own_one, &error), error);
      CHECK(owned.resolve_classes_drawn() == 0);
      mode.set("draws");
      CapturedFrame by_own;
      REQUIRE_MESSAGE(owned.capture(frame, channels, by_own, &error), error);
      CHECK(owned.resolve_classes_drawn() == gfx::k_resolve_class_all);
      REQUIRE(by_own.color.size() == one.color.size());
      CHECK(by_own.color == one.color);
      CHECK(own_one.color == one.color);
      CHECK(by_own.ids == own_one.ids);
      CHECK(by_own.ids.size() == own_one.ids.size());
      CHECK(by_own.ids.size() > 0);
    }

    // The classes that cannot touch water by the module without it.
    mode.set("modules");
    CapturedFrame modules;
    shoot(modules);
    CHECK(renderer.resolve_classes_drawn() == gfx::k_resolve_class_all);
    CHECK(renderer.resolve_classes_plain() == k_base);
    SceneRenderer::ResolveClassCensus census;
    REQUIRE_MESSAGE(renderer.resolve_class_census(census, &error), error);
    u64 classed = 0;
    for (u32 c = 0; c < gfx::k_resolve_classes; ++c)
      classed += census.pixels[c];
    CHECK(census.unclassed == 0);
    CHECK(classed == u64{k_width} * k_height);
    if (pose.water) {
      if (!pose.hidden) CHECK(census.pixels[water] >= pose.least);
      CHECK(census.pixels[wet] >= pose.least);
    } else {
      CHECK(census.pixels[water] == 0);
      // The class asks the record's level, not its square alone: the plain is 1.5 m above the
      // basin's level and its fringe a metre, and at this pose the class's slack in height is
      // under 0.4 m (resolve_class.slang, `rise`), so no pixel of the plain is wet-class. By the
      // square alone 21,102 of these pixels were.
      CHECK(census.pixels[wet] == 0);
    }
    // Two modules are the same source compiled twice, and the driver may arrange a float
    // expression differently in each: a code on a few pixels in a hundred thousand at most (2 of
    // 8.3 million at one pose of seven at 3840 x 2160, none at the others; none here).
    const Apart by_module = apart(modules, one);
    MESSAGE(name << ": modules against the one draw, " << by_module.pixels
                 << " pixels differ, worst " << by_module.worst << "; water "
                 << census.pixels[water] << ", wet " << census.pixels[wet]);
    CHECK(by_module.worst <= 1);
    CHECK(by_module.pixels * 20000 <= k_width * k_height);

    // The wet class is what makes that so: with no pixel classed wet the band's ground falls to
    // the plain module and is not darkened, and no more pixels move than the wet class held —
    // every pixel the water module wets was in it.
    {
      ScopedTunable wet_plain("renderer.resolve.class_wet_plain", "true");
      CapturedFrame dry;
      shoot(dry);
      CHECK(renderer.resolve_classes_plain() == k_base);
      SceneRenderer::ResolveClassCensus none;
      REQUIRE_MESSAGE(renderer.resolve_class_census(none, &error), error);
      CHECK(none.pixels[wet] == 0);
      CHECK(none.pixels[water] == census.pixels[water]);
      const Apart band = apart(dry, one);
      MESSAGE(name << ": with no wet class " << band.pixels << " pixels differ, worst "
                   << band.worst);
      CHECK(band.pixels <= census.pixels[wet] + by_module.pixels);
      if (pose.water) CHECK(band.pixels >= pose.least);
      if (pose.least >= 1000) {
        CHECK(band.pixels > 200);
        CHECK(band.worst > 4);
      }
    }
  }
}

// **R330's count** (`gfx::k_resolve_diagnose_wet_count`; docs/experiments/resolve-in-passes.md,
// "The wet ground counted"): on the basin, with no traced shadows (the bit is the one measurement
// the untraced tier keeps, and the plain water module compiles in seconds), a renderer made with
// the bit writes the wet ground's walk into every pixel's codes and keeps the ids. Every ground
// pixel the walk asked is marked; a pixel the basin's record reaches lies in its box; the basin has
// one record and no banks' tree, so a pixel inside is in one box and tests no tree record; and a
// pixel not asked is black. Fails if the bit does not reach the pipeline's word on this tier, or
// the walk does not count.
TEST_CASE("resolve: the wet ground's walk counted into the pixels' codes") {
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    REQUIRE_MESSAGE(renderer_test::device_profile().empty(), error);
    MESSAGE("renderer unavailable here: " << error);
    return;
  }
  if (!device.features().buffer_int64_atomics) {
    MESSAGE("no 64-bit buffer atomics here");
    return;
  }
  const test::TempDir tmp("resolve_wet_count");
  ScopedTunable sweep("renderer.resolve.sweep", "0");
  ScopedTunable diagnose("renderer.resolve.diagnose", "0");
  const std::string path = tmp.file("basin.json");
  {
    std::ofstream file(path, std::ios::binary);
    file << k_basin;
  }
  SceneDesc desc;
  REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
  desc.ddc = tmp.file("ddc");
  SceneData data;
  REQUIRE_MESSAGE(load_scene(desc, data, error), error);
  RenderSettings settings;
  settings.shadows = ShadowMode::Off;
  ResolvedSettings resolved;
  resolve_settings(settings, device.features(), &data, resolved);
  REQUIRE(check_availability(resolved, device.features()) == RenderAvailability::Ok);
  REQUIRE(!resolved.shadows);
  GpuScene scene;
  REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
  REQUIRE(scene.has_water());
  SceneRenderer::Desc rd;
  rd.width = 480;
  rd.height = 320;
  SceneRenderer plain;
  REQUIRE_MESSAGE(plain.create(device, scene, resolved, rd, &error), error);
  diagnose.set("536870912");
  SceneRenderer counted;
  REQUIRE_MESSAGE(counted.create(device, scene, resolved, rd, &error), error);
  diagnose.set("0");
  CHECK((plain.resolve_diagnose() & gfx::k_resolve_diagnose_wet_count) == 0u);
  CHECK(counted.resolve_diagnose() ==
        (plain.resolve_diagnose() | gfx::k_resolve_diagnose_wet_count));
  FrameDesc frame;
  frame.camera.position = WorldPos{-14.0, 12.0, -14.0};
  frame.camera.target = WorldPos{40.0, -6.0, 40.0};
  frame.sky_time_s = 0.0;
  frame.world_time_s = 3.0;
  CaptureChannels channels;
  channels.ids = true;
  CapturedFrame picture;
  REQUIRE_MESSAGE(plain.capture(frame, channels, picture, &error), error);
  CapturedFrame codes;
  REQUIRE_MESSAGE(counted.capture(frame, channels, codes, &error), error);
  CHECK(codes.ids == picture.ids);
  const u32 pixels = codes.width * codes.height;
  REQUIRE(codes.color.size() == u64{pixels} * 4u);
  u32 ground = 0;
  u32 inside = 0;
  u32 reached = 0;
  u32 reached_outside = 0;    // a reached pixel in no record's box
  u32 marked_off_ground = 0;  // red or green on a pixel the walk did not ask
  u32 odd = 0;                // a box count other than the basin's one, or a tree record tested
  for (u32 p = 0; p < pixels; ++p) {
    const u8 r = codes.color[u64{p} * 4];
    const u8 g = codes.color[u64{p} * 4 + 1];
    const u8 b = codes.color[u64{p} * 4 + 2];
    const bool asked = b >= gfx::k_wet_count_ground;
    const bool in_box = r >= gfx::k_wet_count_inside;
    const bool wet = g >= gfx::k_wet_count_reached;
    ground += asked ? 1u : 0u;
    inside += in_box ? 1u : 0u;
    reached += wet ? 1u : 0u;
    reached_outside += wet && !in_box ? 1u : 0u;
    marked_off_ground += !asked && (r != 0u || g != 0u) ? 1u : 0u;
    if (asked && ((in_box && r != gfx::k_wet_count_inside + 1u) || (!in_box && r != 0u) ||
                  b != gfx::k_wet_count_ground))
      ++odd;
  }
  MESSAGE("wet count: " << ground << " ground px of " << pixels << ", " << inside
                        << " inside a box, " << reached << " reached; reached outside a box "
                        << reached_outside << ", marked off the ground " << marked_off_ground
                        << ", odd codes " << odd);
  CHECK(ground > 1000u);
  CHECK(inside > 100u);
  CHECK(reached > 100u);
  CHECK(inside < ground);
  CHECK(reached <= inside);
  CHECK(reached_outside == 0u);
  CHECK(marked_off_ground == 0u);
  CHECK(odd == 0u);
}

// The basin with a wind on it, so its record runs a swash (shore_scene_tests.cpp, swash_scene), and
// a brook beside it whose stretches make the banks' tree (S99): the brook of
// wet_ground_scene_tests.cpp moved to z = 20, across the middle of the counts' view.
constexpr const char* k_basin_and_brook = R"({
  "format": "engine.scene.v1",
  "name": "resolve-wet-count-banks-test",
  "terrain": {"size": 129, "extent": 64, "seed": 2, "dune_height": 0,
              "basins": [{"center": [0, 0], "radius": 14, "depth": 4}]},
  "water": [{"name": "basin", "level_m": -1.5, "open": true,
             "shape": {"fill": {"seed": [0, 0, 0], "max_extent_m": 30}},
             "wind_follow": false, "wave_amplitude_m": 0.03, "wave_length_m": 1.5,
             "wind_m_s": 8, "fetch_km": 2, "wet_m": 1.0, "foam_m": 0.6}],
  "water_channels": [{"name": "brook",
    "points": [[4, 0.5, 20], [16, 0.4, 20], [28, 0.3, 20]],
    "width_m": [3, 3, 3], "depth_m": [0.5, 0.5, 0.5], "slope": [0.008, 0.008, 0.008],
    "discharge_m3s": [1.5, 1.5, 1.5], "speed_mps": [1.0, 1.0, 1.0],
    "froude": [0.45, 0.45, 0.45], "wet_left_m": [1.5, 1.5, 1.5],
    "wet_right_m": [1.5, 1.5, 1.5], "flags": [0, 0, 0], "seed": 3}]
})";

// **R330's count over the banks' tree and a swash** (the second reader's point, 2026-12-16): the
// case above has one record and no tree, so it cannot tell whether the tree's tests, a stretch's
// square or a swash are counted. Here the basin's record runs a swash and a brook's stretches make
// a tree; the same renderer captures the codes with the banks walked and with them skipped
// (`renderer.water.banks`, read per frame). Fails, each check alone, if the tree's tests are not
// counted into blue (`++g_wet_tests`), a stretch's square into red (`++g_wet_boxes` in the tree's
// loop), or a swash into green's low bits (`++g_wet_swashes`).
TEST_CASE("resolve: the wet ground's walk counted over a banks' tree and a swash") {
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    REQUIRE_MESSAGE(renderer_test::device_profile().empty(), error);
    MESSAGE("renderer unavailable here: " << error);
    return;
  }
  if (!device.features().buffer_int64_atomics) {
    MESSAGE("no 64-bit buffer atomics here");
    return;
  }
  const test::TempDir tmp("resolve_wet_count_banks");
  ScopedTunable sweep("renderer.resolve.sweep", "0");
  ScopedTunable diagnose("renderer.resolve.diagnose", "0");
  ScopedTunable banks("renderer.water.banks", "on");
  const std::string path = tmp.file("basin_and_brook.json");
  {
    std::ofstream file(path, std::ios::binary);
    file << k_basin_and_brook;
  }
  SceneDesc desc;
  REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
  desc.ddc = tmp.file("ddc");
  SceneData data;
  REQUIRE_MESSAGE(load_scene(desc, data, error), error);
  RenderSettings settings;
  settings.shadows = ShadowMode::Off;
  ResolvedSettings resolved;
  resolve_settings(settings, device.features(), &data, resolved);
  REQUIRE(check_availability(resolved, device.features()) == RenderAvailability::Ok);
  REQUIRE(!resolved.shadows);
  GpuScene scene;
  REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
  REQUIRE(scene.has_water());
  SceneRenderer::Desc rd;
  rd.width = 480;
  rd.height = 320;
  diagnose.set("536870912");
  SceneRenderer counted;
  REQUIRE_MESSAGE(counted.create(device, scene, resolved, rd, &error), error);
  diagnose.set("0");
  REQUIRE((counted.resolve_diagnose() & gfx::k_resolve_diagnose_wet_count) != 0u);
  FrameDesc frame;
  frame.camera.position = WorldPos{-14.0, 12.0, -14.0};
  frame.camera.target = WorldPos{40.0, -6.0, 40.0};
  frame.sky_time_s = 0.0;
  frame.world_time_s = 3.0;
  CaptureChannels channels;
  CapturedFrame walked;
  REQUIRE_MESSAGE(counted.capture(frame, channels, walked, &error), error);
  banks.set("off");
  CapturedFrame skipped;
  REQUIRE_MESSAGE(counted.capture(frame, channels, skipped, &error), error);
  banks.set("on");
  const u32 pixels = walked.width * walked.height;
  REQUIRE(walked.color.size() == u64{pixels} * 4u);
  REQUIRE(skipped.color.size() == walked.color.size());
  u32 ground = 0;
  u32 tested = 0;          // blue past the ground's 1: a tree record tested
  u32 tested_skipped = 0;  // the same with the banks skipped
  u32 stretched = 0;       // more boxes with the tree walked than without: a stretch's square
  u32 swashed = 0;         // green's low bits: a swash asked
  for (u32 p = 0; p < pixels; ++p) {
    const u32 at = p * 4u;
    ground += walked.color[at + 2] >= gfx::k_wet_count_ground ? 1u : 0u;
    tested += walked.color[at + 2] > gfx::k_wet_count_ground ? 1u : 0u;
    tested_skipped += skipped.color[at + 2] > gfx::k_wet_count_ground ? 1u : 0u;
    stretched += walked.color[at] > skipped.color[at] ? 1u : 0u;
    swashed += (walked.color[at + 1] & 127u) != 0u ? 1u : 0u;
  }
  MESSAGE("wet count over the banks: "
          << ground << " ground px, " << tested << " testing the tree (" << tested_skipped
          << " with it skipped), " << stretched << " inside a stretch's square, " << swashed
          << " asking a swash");
  CHECK(ground > 1000u);
  CHECK(tested > 1000u);
  CHECK(tested_skipped == 0u);
  CHECK(stretched > 100u);
  CHECK(swashed > 100u);
}

#endif  // ENGINE_WATER_TESTS_DUNES

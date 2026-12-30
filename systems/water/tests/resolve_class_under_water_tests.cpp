// The resolve by pixel class from under the water (roadmap W370, R151; docs/subsystems/renderer.md,
// "The resolve by pixel class"). From under the basin's level with the medium on
// (`renderer.water.underwater`) every class is seen through the water, so there `modules` draws no
// class by the module without it, and each split is the one draw's bytes. A file of its own because
// the medium is a constant of every pipeline here: a card that has not met them compiles the one
// draw, the split, a pipeline a class and the classes' own modules, minutes that no other case
// shares (T454).

#include "resolve_class_water.h"

#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/gfx/device.h>
#include <domain/gfx/resolve_classes.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/water_eye.h>

#include <doctest/doctest.h>
#include <test_device.h>
#include <test_temp_dir.h>

#include <fstream>
#include <string>

using namespace engine;
using namespace engine::renderer;

#if ENGINE_WATER_TESTS_DUNES

using namespace engine::resolve_water_test;

// **Every class through the water** (W370; water.md, "An eye under the water"): the eye a metre
// under the basin's level, the medium's switch on. The sky's pixels are the surface overhead and
// the ground's are the bed, so a class drawn without the medium is a picture cut by class. Each
// split is the one draw's bytes: every class by the scene's module, by its own folded pipeline
// (`create_resolve_class_pipelines` sets the constant on each class), by the classes' own modules,
// and under `modules`, where the plan must keep the module without water out. The water is
// windless, so its clusters are dropped from below and the surface overhead is the sky class's.
TEST_CASE("resolve classes: under the water every class is seen through it") {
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
  const test::TempDir tmp("resolve_class_under_water");
  const std::string path = tmp.file("basin.json");
  {
    std::string text = k_basin;
    const std::string waves = R"("wave_amplitude_m": 0.03)";
    REQUIRE(text.find(waves) != std::string::npos);
    text.replace(text.find(waves), waves.size(), R"("wave_amplitude_m": 0)");
    std::ofstream file(path, std::ios::binary);
    file << text;
  }
  // Read where a pipeline is chosen, so set before any renderer is made.
  ScopedTunable under("renderer.water.underwater", "true");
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
  SceneRenderer::Desc rd;
  rd.width = 480;
  rd.height = 320;
  SceneRenderer renderer;
  REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);
  ScopedTunable fold("renderer.resolve.class_fold", "true");
  SceneRenderer folded;
  REQUIRE_MESSAGE(folded.create(device, scene, resolved, rd, &error), error);
  REQUIRE(folded.resolve_classes_folded() == gfx::k_resolve_class_all);
  ScopedTunable own("renderer.resolve.class_module", "true");
  SceneRenderer owned;
  REQUIRE_MESSAGE(owned.create(device, scene, resolved, rd, &error), error);
  constexpr u32 k_own = (1u << static_cast<u32>(gfx::ResolveClass::Sky)) |
                        (1u << static_cast<u32>(gfx::ResolveClass::Ground));
  CHECK(owned.resolve_classes_own_module() == (resolved.shadows ? k_own : 0u));

  // From the basin's middle, a metre under its level, 20 degrees up: the bed's far side, the
  // waterline and the surface overhead, the window's edge across it.
  FrameDesc frame;
  frame.camera.position = WorldPos{0.0, -2.5, 0.0};
  frame.camera.target = WorldPos{10.0, 1.1, 0.0};
  frame.sky_time_s = 0.0;
  frame.world_time_s = 3.0;
  frame.eye_water.in_water = true;
  frame.eye_water.level = -1.5;
  for (u32 m = 0; m < data.mesh_info.size(); ++m)
    if (data.mesh_info[m].water.has_value())
      frame.eye_water.instance = eye_water_instance_of(data.instances, m);
  REQUIRE(frame.eye_water.instance != k_eye_water_no_instance);
  const auto shoot = [&](SceneRenderer& by, const char* split, CapturedFrame& out) {
    mode.set(split);
    REQUIRE_MESSAGE(by.capture(frame, CaptureChannels{}, out, &error), error);
  };

  CapturedFrame one;
  shoot(renderer, "off", one);
  CHECK(renderer.resolve_classes_drawn() == 0);
  REQUIRE(one.color.size() == u64{rd.width} * rd.height * 4u);

  CapturedFrame draws;
  shoot(renderer, "draws", draws);
  CHECK(renderer.resolve_classes_drawn() == gfx::k_resolve_class_all);
  CHECK(draws.color == one.color);

  CapturedFrame by_fold;
  shoot(folded, "draws", by_fold);
  CHECK(folded.resolve_classes_drawn() == gfx::k_resolve_class_all);
  const Apart fold_apart = apart(by_fold, one);
  MESSAGE("folded against the one draw, " << fold_apart.pixels << " pixels differ, worst "
                                          << fold_apart.worst);
  CHECK(by_fold.color == one.color);

  CapturedFrame by_own;
  shoot(owned, "draws", by_own);
  CHECK(owned.resolve_classes_drawn() == gfx::k_resolve_class_all);
  const Apart own_apart = apart(by_own, one);
  MESSAGE("the classes' own modules against the one draw, " << own_apart.pixels
                                                            << " pixels differ, worst "
                                                            << own_apart.worst);
  CHECK(by_own.color == one.color);

  CapturedFrame modules;
  shoot(renderer, "modules", modules);
  CHECK(renderer.resolve_classes_drawn() == gfx::k_resolve_class_all);
  CHECK(renderer.resolve_classes_plain() == 0);  // no class is without water here
  CHECK(modules.color == one.color);

  // What makes those equalities say something: the classes the water is not in are in the frame,
  // the surface overhead and the bed, and the medium is what the frame shows.
  SceneRenderer::ResolveClassCensus census;
  REQUIRE_MESSAGE(renderer.resolve_class_census(census, &error), error);
  const u64 sky = census.pixels[static_cast<u32>(gfx::ResolveClass::Sky)];
  const u64 bed = census.pixels[static_cast<u32>(gfx::ResolveClass::Rigid)] +
                  census.pixels[static_cast<u32>(gfx::ResolveClass::Wet)];
  CHECK(sky > 1000);
  CHECK(bed > 1000);
  frame.eye_water = EyeWater{};
  CapturedFrame dry;
  shoot(renderer, "off", dry);
  const Apart medium = apart(dry, one);
  MESSAGE("under the level " << sky << " pixels of the sky class, " << bed
                             << " of the bed's; the medium moves " << medium.pixels);
  CHECK(medium.pixels > rd.width * rd.height / 2u);
}

#endif  // ENGINE_WATER_TESTS_DUNES

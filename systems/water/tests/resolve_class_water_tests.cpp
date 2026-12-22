// The resolve by pixel class on a scene with water (roadmap R151; docs/subsystems/renderer.md,
// "The resolve by pixel class"). Under `renderer.resolve.classes=modules` the pixels that cannot
// touch water are drawn by the resolve module that has none, and only the water class and the wet
// class by the scene's own. What is held here, on a basin with a wet band: `draws` is the one
// draw's bytes; `modules` is the one draw's picture to what two modules' arithmetic can differ by
// (a code on a handful of pixels, and none measured); the wet class holds every pixel the water
// module wets (drawn by the plain module it is not the picture, and only the wet class's pixels
// move); every pixel has a class that is drawn; and each class by a pipeline of its own (R287,
// `renderer.resolve.class_fold`) is the one draw's bytes. From under the basin's level with the
// medium on (W370, `renderer.water.underwater`) every class is seen through the water, so there
// `modules` draws no class by the module without it, and each split is the one draw's bytes.

#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/gfx/device.h>
#include <domain/gfx/resolve_classes.h>
#include <domain/gfx/visibility_resolve.h>
#include <domain/scene_gen/scene_gen.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/water_eye.h>

#include <doctest/doctest.h>
#include <test_device.h>
#include <test_temp_dir.h>

#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::renderer;

#if ENGINE_WATER_TESTS_DUNES

namespace {

// The shore test's basin (shore_scene_tests.cpp): a smooth bowl 4 m deep in a plain, filled to
// 1.5 m below the plain, with a wet band a metre high round the waterline.
constexpr const char* k_basin = R"({
  "format": "engine.scene.v1",
  "name": "resolve-class-water-test",
  "terrain": {"size": 129, "extent": 64, "seed": 2, "dune_height": 0,
              "basins": [{"center": [0, 0], "radius": 14, "depth": 4}]},
  "water": [{"name": "basin", "level_m": -1.5,
             "shape": {"fill": {"seed": [0, 0, 0], "max_extent_m": 30}},
             "wind_follow": false, "wave_amplitude_m": 0.03, "wave_length_m": 1.5,
             "wet_m": 1.0, "foam_m": 0}]
})";

struct ScopedTunable {
  tunables::Tunable* tunable = nullptr;
  std::string previous;
  ScopedTunable(const char* name, const char* value) {
    tunable = tunables::find(name);
    REQUIRE_MESSAGE(tunable != nullptr, name);
    tunable->append_value(previous);
    REQUIRE(tunable->set_from_text(value));
  }
  void set(const char* value) { REQUIRE(tunable->set_from_text(value)); }
  ~ScopedTunable() {
    if (tunable != nullptr) (void)tunable->set_from_text(previous);
  }
};

struct Apart {
  u32 pixels = 0;
  i32 worst = 0;
};

Apart apart(const CapturedFrame& a, const CapturedFrame& b) {
  Apart out;
  for (u32 p = 0; p * 4 + 3 < a.color.size(); ++p) {
    i32 worst = 0;
    for (u32 c = 0; c < 4; ++c) {
      const i32 d =
          std::abs(static_cast<i32>(a.color[p * 4 + c]) - static_cast<i32>(b.color[p * 4 + c]));
      worst = d > worst ? d : worst;
    }
    out.pixels += worst != 0 ? 1u : 0u;
    out.worst = worst > out.worst ? worst : out.worst;
  }
  return out;
}

// The long form of the reflection shortcut's case runs only when ENGINE_WATER_RESOLVE_LONG_CASES
// is 1, through CTest so that its timeout ends it (roadmap T325; docs/ci/what-to-run.md, "Every
// test has a timeout"): on a card that has not met its pipelines it compiles the layered ground's
// traced resolve three times over, about ten minutes in `msvc-debug`.
bool resolve_long_cases() {
  bool on = false;
#if defined(_WIN32)
  char* v = nullptr;
  std::size_t size = 0;
  if (_dupenv_s(&v, &size, "ENGINE_WATER_RESOLVE_LONG_CASES") == 0 && v != nullptr)
    on = std::string(v) == "1";
  std::free(v);
#else
  const char* v = std::getenv("ENGINE_WATER_RESOLVE_LONG_CASES");
  on = v != nullptr && std::string(v) == "1";
#endif
  return on;
}

}  // namespace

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

// **The water tier split** (R319; docs/experiments/resolve-in-passes.md, "The water tier split"):
// R316's measurement form (`renderer.resolve.sweep`) on the fold's basin with its body open, so its
// water, its wet band and the open sea past the plain's edge are all in view. The form at its word
// 0 draws the
// plain resolve's bytes and ids; every held term keeps the ids; each of R319's three parts reaches
// its own pixels, which the tier's word turns too; the wet ground's are none of the water's; and
// the three together draw the tier's word's bytes. Fails if a part's test is not in the resolve.
TEST_CASE("resolve sweep: the water tier's three parts reach their pixels and draw the tier") {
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
  const test::TempDir tmp("resolve_sweep_water");
  const std::string path = tmp.file("sea.json");
  {
    // The fold's basin (above), its body open: past the ground's edge the plane is the sea.
    std::string text = k_basin;
    const std::string body = R"("name": "basin",)";
    text.replace(text.find(body), body.size(), R"("name": "basin", "open": true,)");
    std::ofstream file(path, std::ios::binary);
    file << text;
  }
  ScopedTunable sweep("renderer.resolve.sweep", "0");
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
  REQUIRE(scene.water_open_instance() != gfx::k_no_water_open);
  SceneRenderer::Desc rd;
  rd.width = 480;
  rd.height = 320;
  SceneRenderer plain;
  REQUIRE_MESSAGE(plain.create(device, scene, resolved, rd, &error), error);
  CHECK((plain.resolve_diagnose() & gfx::k_resolve_diagnose_sweep) == 0u);
  sweep.set("1000000");  // the measurement form, holding the word 0 until a term is held
  SceneRenderer form;
  REQUIRE_MESSAGE(form.create(device, scene, resolved, rd, &error), error);
  CHECK((form.resolve_diagnose() & gfx::k_resolve_diagnose_sweep) != 0u);
  // From over the basin's rim across it towards the horizon: the water, its wet band, the plain,
  // and past the plain's edge the open sea up to the horizon.
  FrameDesc frame;
  frame.camera.position = WorldPos{-14.0, 12.0, -14.0};
  frame.camera.target = WorldPos{40.0, -6.0, 40.0};
  frame.sky_time_s = 0.0;
  frame.world_time_s = 3.0;
  CaptureChannels channels;
  channels.ids = true;
  sweep.set("0");
  CapturedFrame base;
  REQUIRE_MESSAGE(plain.capture(frame, channels, base, &error), error);
  sweep.set("1000000");
  CapturedFrame word0;
  REQUIRE_MESSAGE(form.capture(frame, channels, word0, &error), error);
  CHECK(word0.color == base.color);
  CHECK(word0.ids == base.ids);
  const u32 pixels = base.width * base.height;
  REQUIRE(word0.color.size() == u64{pixels} * 4u);
  // Each term held in turn: t is the term's place in `gfx::k_resolve_sweep_terms`, plus one.
  constexpr u32 k_terms = gfx::k_resolve_sweep_term_count;
  std::vector<CapturedFrame> held(k_terms + 1u);
  std::vector<std::vector<u8>> turned(k_terms + 1u, std::vector<u8>(pixels, 0u));
  std::vector<u32> count(k_terms + 1u, 0u);
  for (u32 t = 1; t <= k_terms; ++t) {
    sweep.set(("-" + std::to_string(t)).c_str());
    REQUIRE_MESSAGE(form.capture(frame, channels, held[t], &error), error);
    CHECK(held[t].ids == base.ids);
    for (u32 p = 0; p < pixels; ++p) {
      if (std::memcmp(&held[t].color[u64{p} * 4], &word0.color[u64{p} * 4], 4) != 0) {
        turned[t][p] = 1u;
        ++count[t];
      }
    }
    MESSAGE("term " << t << " (word " << gfx::k_resolve_sweep_terms[t - 1u] << ") turns "
                    << count[t] << " of " << pixels << " px");
  }
  constexpr u32 k_tier = 9;     // R316's water tier
  constexpr u32 k_pixels = 10;  // R319's: the water's own pixels
  constexpr u32 k_wet = 11;     // the wet ground
  constexpr u32 k_sea = 12;     // the open sea's test
  constexpr u32 k_parts = 15;   // the three together
  REQUIRE(gfx::k_resolve_sweep_terms[k_tier - 1u] == gfx::k_resolve_diagnose_water);
  REQUIRE(gfx::k_resolve_sweep_terms[k_pixels - 1u] == gfx::k_resolve_diagnose_water_pixels);
  REQUIRE(gfx::k_resolve_sweep_terms[k_wet - 1u] == gfx::k_resolve_diagnose_wet);
  REQUIRE(gfx::k_resolve_sweep_terms[k_sea - 1u] == gfx::k_resolve_diagnose_open_sea);
  CHECK(held[k_parts].color == held[k_tier].color);
  u32 outside = 0;  // a part's pixel the tier's word leaves as it was
  u32 both = 0;     // a wet pixel the water's own term turns too
  for (u32 p = 0; p < pixels; ++p) {
    for (const u32 t : {k_pixels, k_wet, k_sea})
      outside += turned[t][p] != 0u && turned[k_tier][p] == 0u ? 1u : 0u;
    both +=
        turned[k_wet][p] != 0u && (turned[k_pixels][p] != 0u || turned[k_sea][p] != 0u) ? 1u : 0u;
  }
  MESSAGE("parts outside the tier's pixels " << outside << ", wet pixels the water's terms turn "
                                             << both);
  CHECK(count[k_pixels] > 1000u);
  CHECK(count[k_wet] > 100u);
  CHECK(count[k_sea] > 1000u);
  CHECK(outside == 0u);
  CHECK(both == 0u);
  // R316's older bits where this fixture shows them: every material texture (32) and the lights
  // loop's shading (64) turn the ground on both tiers; the layered ground, foliage, the sky and the
  // bounce are not in the scene. Where the resolve traces rays, every ray's word turns the water's
  // pixels and so does that word less the sun's (bits 2 and 4: no light here, so bit 4, the hits),
  // which the sun's word alone does not draw.
  CHECK(count[5] > 1000u);
  CHECK(count[6] > 1000u);
  u32 hits = 0;
  for (u32 p = 0; p < pixels; ++p)
    hits += std::memcmp(&held[1].color[u64{p} * 4], &held[2].color[u64{p} * 4], 4) != 0 ? 1u : 0u;
  MESSAGE("every ray's word against the sun's: " << hits << " px apart; traced shadows "
                                                 << resolved.shadows);
  if (resolved.shadows) {
    CHECK(count[1] > 1000u);
    CHECK(hits > 1000u);
  } else {
    CHECK(count[1] == 0u);  // nothing traced: the rays' word draws the word 0
  }
  // R325's two words (docs/experiments/resolve-in-passes.md, "The water's own rays"): the water's
  // reflection not traced, and traced with what it met a constant, turn only water pixels, and the
  // second only pixels the first turns (where the ray met something); without rays, neither turns
  // any. Fails if either test of its bit is not in the water's reflection.
  constexpr u32 k_reflect = 16;
  constexpr u32 k_reflect_shade = 17;
  REQUIRE(gfx::k_resolve_sweep_terms[k_reflect - 1u] == gfx::k_resolve_diagnose_water_reflect);
  REQUIRE(gfx::k_resolve_sweep_terms[k_reflect_shade - 1u] ==
          gfx::k_resolve_diagnose_water_reflect_shade);
  u32 not_water = 0;    // a pixel either word turns that the water's own term does not
  u32 not_reflect = 0;  // a pixel the constant turns that the untraced reflection does not
  for (u32 p = 0; p < pixels; ++p) {
    const bool either = turned[k_reflect][p] != 0u || turned[k_reflect_shade][p] != 0u;
    not_water += either && turned[k_pixels][p] == 0u ? 1u : 0u;
    not_reflect += turned[k_reflect_shade][p] != 0u && turned[k_reflect][p] == 0u ? 1u : 0u;
  }
  MESSAGE("the reflection's words: outside the water " << not_water << ", the constant outside the "
                                                       << "untraced " << not_reflect);
  CHECK(not_water == 0u);
  CHECK(not_reflect == 0u);
  // R329's two words (terms 19 and 20): a pixel either turns is one whose reflection met something.
  u32 halves_outside = 0;
  for (u32 p = 0; p < pixels; ++p) {
    for (const u32 t : {19u, 20u})
      halves_outside += turned[t][p] != 0u && turned[k_reflect][p] == 0u ? 1u : 0u;
  }
  CHECK(halves_outside == 0u);
  if (resolved.shadows) {
    CHECK(count[k_reflect] > 100u);
    CHECK(count[k_reflect_shade] > 100u);
  } else {
    CHECK(count[k_reflect] == 0u);
    CHECK(count[k_reflect_shade] == 0u);
  }
}

// **R325's shortcut** (`renderer.water.reflect_lite`; docs/experiments/resolve-in-passes.md, "The
// water's own rays"), the standing form (roadmap T325): the switch keys the pipeline (bit 22 of the
// word the renderer is made with) where the device traces and off leaves that word as it was, and
// on the basin's own ground, with no layers and no bounce's cache, the shortcut draws the full
// form's ids and bytes. One renderer with the shortcut on the plain basin is the one pipeline it
// compiles that no other case does (the traced water module for bit 22, about 90 s cold in
// `msvc-debug`); the layered ground's three, which hold that the shader reads the bit and moves
// only what its reflection met, are the long form's below. Fails if the bit does not reach the
// pipeline's word, or if the shortcut moves a pixel of a ground it has nothing to drop from.
TEST_CASE("resolve: the water's reflection shortcut keys its pipeline and leaves a plain ground") {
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
  const test::TempDir tmp("resolve_water_reflect_lite");
  ScopedTunable sweep("renderer.resolve.sweep", "0");  // the plain word: no measurement form
  ScopedTunable lite("renderer.water.reflect_lite", "false");
  const std::string path = tmp.file("plain.json");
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
  ResolvedSettings resolved;
  resolve_settings(settings, device.features(), &data, resolved);
  REQUIRE(check_availability(resolved, device.features()) == RenderAvailability::Ok);
  GpuScene scene;
  REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
  REQUIRE(scene.has_water());
  SceneRenderer::Desc rd;
  rd.width = 480;
  rd.height = 320;
  SceneRenderer plain;
  REQUIRE_MESSAGE(plain.create(device, scene, resolved, rd, &error), error);
  // The shortcut keys the pipeline (gfx::k_resolve_diagnose_water_reflect_lite), so it is read
  // when a renderer is made: a renderer of its own, and the plain one's word without the bit.
  lite.set("true");
  SceneRenderer shortened;
  REQUIRE_MESSAGE(shortened.create(device, scene, resolved, rd, &error), error);
  lite.set("false");
  CHECK((plain.resolve_diagnose() & gfx::k_resolve_diagnose_water_reflect_lite) == 0u);
  CHECK(shortened.resolve_diagnose() ==
        (plain.resolve_diagnose() |
         (resolved.shadows ? gfx::k_resolve_diagnose_water_reflect_lite : 0u)));
  FrameDesc frame;
  frame.camera.position = WorldPos{-14.0, 12.0, -14.0};
  frame.camera.target = WorldPos{40.0, -6.0, 40.0};
  frame.sky_time_s = 0.0;
  frame.world_time_s = 3.0;
  CaptureChannels channels;
  channels.ids = true;
  CapturedFrame full;
  REQUIRE_MESSAGE(plain.capture(frame, channels, full, &error), error);
  CapturedFrame shortcut;
  REQUIRE_MESSAGE(shortened.capture(frame, channels, shortcut, &error), error);
  CHECK(shortcut.ids == full.ids);
  REQUIRE(full.color.size() == shortcut.color.size());
  const Apart moved = apart(shortcut, full);
  MESSAGE("plain ground: the shortcut moves " << moved.pixels << " px (worst " << moved.worst
                                              << "); traced " << resolved.shadows);
  CHECK(moved.pixels == 0u);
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

// **R325's shortcut**, the long form (ENGINE_WATER_RESOLVE_LONG_CASES=1; roadmap T325): a water
// pixel's reflected hit shaded by fewer terms. On the basin with a
// layered ground (one tinted layer, which the full form's hit takes through the layers' blend and
// the shortcut does not), it moves pixels where the device traces, and only pixels whose reflection
// met something (those R325's untraced word turns); on the basin's own ground, with no layers and
// no bounce's cache, it is the full form's bytes; without rays it moves nothing. The switch keys
// the pipeline (bit 22 of the word the renderer is made with) and off leaves that word as it was.
// Fails if the shortcut's bit does not reach the pipeline's word or the shader does not read it
// there.
TEST_CASE("resolve: the water's reflection shaded by fewer terms moves only what it met (long)" *
          doctest::skip(!resolve_long_cases())) {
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
  const test::TempDir tmp("resolve_water_reflect_lite");
  ScopedTunable sweep("renderer.resolve.sweep", "0");
  ScopedTunable lite("renderer.water.reflect_lite", "false");
  for (const bool layered : {false, true}) {
    const std::string path = tmp.file(layered ? "layered.json" : "plain.json");
    {
      std::string text = k_basin;
      if (layered) {
        const std::string at = R"("dune_height": 0,)";
        text.replace(text.find(at), at.size(),
                     R"("dune_height": 0, "materials": {"layers": [{"name": "red", )"
                     R"("tint": [0.8, 0.15, 0.1]}]},)");
      }
      std::ofstream file(path, std::ios::binary);
      file << text;
    }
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
    SceneRenderer plain;
    REQUIRE_MESSAGE(plain.create(device, scene, resolved, rd, &error), error);
    sweep.set("1000000");  // the measurement form, for R325's untraced word
    SceneRenderer form;
    REQUIRE_MESSAGE(form.create(device, scene, resolved, rd, &error), error);
    sweep.set("0");
    // The shortcut keys the pipeline (gfx::k_resolve_diagnose_water_reflect_lite), so it is read
    // when a renderer is made: a renderer of its own, and the plain one's word without the bit.
    lite.set("true");
    SceneRenderer shortened;
    REQUIRE_MESSAGE(shortened.create(device, scene, resolved, rd, &error), error);
    lite.set("false");
    CHECK((plain.resolve_diagnose() & gfx::k_resolve_diagnose_water_reflect_lite) == 0u);
    CHECK(shortened.resolve_diagnose() ==
          (plain.resolve_diagnose() |
           (resolved.shadows ? gfx::k_resolve_diagnose_water_reflect_lite : 0u)));
    FrameDesc frame;
    frame.camera.position = WorldPos{-14.0, 12.0, -14.0};
    frame.camera.target = WorldPos{40.0, -6.0, 40.0};
    frame.sky_time_s = 0.0;
    frame.world_time_s = 3.0;
    CaptureChannels channels;
    channels.ids = true;
    CapturedFrame full;
    REQUIRE_MESSAGE(plain.capture(frame, channels, full, &error), error);
    CapturedFrame shortcut;
    REQUIRE_MESSAGE(shortened.capture(frame, channels, shortcut, &error), error);
    sweep.set("-16");  // the water's reflection not traced
    CapturedFrame untraced;
    REQUIRE_MESSAGE(form.capture(frame, channels, untraced, &error), error);
    sweep.set("0");
    REQUIRE(gfx::k_resolve_sweep_terms[15] == gfx::k_resolve_diagnose_water_reflect);
    // **R329's halves**: the shortcut's each half a pipeline of its own (bits 22 and 26), and the
    // sweep's two words (terms 19 and 20, carried at bits 3 and 4 of the run-time word) drawing
    // the same half from the measurement form: each word draws its half's bytes, each half moves
    // only what the reflection met, and on the layered ground the root half moves pixels. Fails if
    // a word does not reach the shader unpacked, or a half's bit is not read by `shade_hit`.
    REQUIRE(gfx::k_resolve_sweep_terms[18] == gfx::k_resolve_diagnose_water_reflect_ambient);
    REQUIRE(gfx::k_resolve_sweep_terms[19] == gfx::k_resolve_diagnose_water_reflect_root);
    CapturedFrame half[2];
    CapturedFrame word[2];
    for (u32 h = 0; h < 2; ++h) {
      lite.set(h == 0 ? "ambient" : "root");
      SceneRenderer by_half;
      REQUIRE_MESSAGE(by_half.create(device, scene, resolved, rd, &error), error);
      lite.set("false");
      CHECK(by_half.resolve_diagnose() ==
            (plain.resolve_diagnose() |
             (resolved.shadows ? (h == 0 ? gfx::k_resolve_diagnose_water_reflect_lite_ambient
                                         : gfx::k_resolve_diagnose_water_reflect_lite_root)
                               : 0u)));
      REQUIRE_MESSAGE(by_half.capture(frame, channels, half[h], &error), error);
      sweep.set(h == 0 ? "-19" : "-20");
      REQUIRE_MESSAGE(form.capture(frame, channels, word[h], &error), error);
      sweep.set("0");
      CHECK(word[h].color == half[h].color);
      CHECK(half[h].ids == full.ids);
      u32 half_moved = 0;
      u32 half_outside = 0;
      for (u32 p = 0; p < full.width * full.height; ++p) {
        const bool m = std::memcmp(&half[h].color[u64{p} * 4], &full.color[u64{p} * 4], 4) != 0;
        const bool r = std::memcmp(&untraced.color[u64{p} * 4], &full.color[u64{p} * 4], 4) != 0;
        half_moved += m ? 1u : 0u;
        half_outside += m && !r ? 1u : 0u;
      }
      MESSAGE(std::string(layered ? "layered" : "plain")
              << " ground, the " << std::string(h == 0 ? "ambient" : "root") << " half moves "
              << half_moved << " px, outside what the reflection met " << half_outside);
      CHECK(half_outside == 0u);
      if (h == 1 && layered && resolved.shadows) CHECK(half_moved > 100u);
      if (!resolved.shadows || !layered) CHECK(half_moved == 0u);
    }
    CHECK(shortcut.ids == full.ids);
    const u32 pixels = full.width * full.height;
    REQUIRE(full.color.size() == u64{pixels} * 4u);
    u32 moved = 0;
    u32 met = 0;
    u32 outside = 0;  // a pixel the shortcut moves whose reflection met nothing
    for (u32 p = 0; p < pixels; ++p) {
      const bool m = std::memcmp(&shortcut.color[u64{p} * 4], &full.color[u64{p} * 4], 4) != 0;
      const bool r = std::memcmp(&untraced.color[u64{p} * 4], &full.color[u64{p} * 4], 4) != 0;
      moved += m ? 1u : 0u;
      met += r ? 1u : 0u;
      outside += m && !r ? 1u : 0u;
    }
    const Apart error_of = apart(shortcut, full);
    MESSAGE(std::string(layered ? "layered" : "plain")
            << " ground: the shortcut moves " << moved << " px (worst " << error_of.worst
            << "), the "
            << "reflection met something at " << met << ", moved outside it " << outside
            << "; traced " << resolved.shadows);
    CHECK(outside == 0u);
    if (layered && resolved.shadows) {
      CHECK(moved > 100u);
    } else {
      CHECK(moved == 0u);
    }
  }
}

#endif  // ENGINE_WATER_TESTS_DUNES

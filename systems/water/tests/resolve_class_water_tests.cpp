// The resolve by pixel class on a scene with water (roadmap R151; docs/subsystems/renderer.md,
// "The resolve by pixel class"). Under `renderer.resolve.classes=modules` the pixels that cannot
// touch water are drawn by the resolve module that has none, and only the water class and the wet
// class by the scene's own. What is held here, on a basin with a wet band: `draws` is the one
// draw's bytes; `modules` is the one draw's picture to what two modules' arithmetic can differ by
// (a code on a handful of pixels, and none measured); the wet class holds every pixel the water
// module wets (drawn by the plain module it is not the picture, and only the wet class's pixels
// move); every pixel has a class that is drawn; and each class by a pipeline of its own (R287,
// `renderer.resolve.class_fold`) is the one draw's bytes.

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
}

// **The wet ground's mask** (R324; water.md, "The wet ground's mask"): the fold's basin with a
// brook beside it, so the shore records hold a body's box and the banks' tree, each in its own
// instance's frame, drawn three ways from three loads (`renderer.water.wet_mask` is read where the
// records are uploaded): with the mask, without it (every ground pixel walks, as before R324), and
// with every cell clear (a measurement). With and without draw the same colour and ids at every
// pose: the mask is conservative. Every cell clear turns the band's and the banks' pixels, so the
// resolve reads the mask: the case fails with that read taken out. And the mask leaves cells clear
// (a tenth of its grid at least) where no record reaches.
TEST_CASE("resolve: the wet ground's mask draws the walk's bytes, and the resolve reads it") {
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
  const test::TempDir tmp("resolve_wet_mask");
  const std::string path = tmp.file("basin-brook.json");
  {
    // The basin on a plain four times as wide (256 m), and S106's brook (channel_scene_tests.cpp,
    // `k_brook`) laid on it 100 m north of the basin, its surface a few decimetres over the ground
    // so its banks wet the plain beside it. The basin's box (its map's square grown by 25 times
    // its metre of fringe, about 41 m from its centre) and the brook's squares leave the plain
    // between them, and past the brook, in no record's reach: cells the mask leaves clear.
    std::string text = k_basin;
    const std::string extent = R"("extent": 64)";
    text.replace(text.find(extent), extent.size(), R"("extent": 256)");
    text.insert(text.rfind('}'), R"(,
  "water_channels": [{"name": "brook",
    "points": [[-12, 0.3, 100], [0, 0.25, 100], [12, 0.2, 100]],
    "width_m": [3, 3, 2.74], "depth_m": [0.5, 0.4755, 0.35], "slope": [0.017, 0.03, 0.067],
    "discharge_m3s": [3.08, 3.08, 3.08], "speed_mps": [2.053, 2.159, 3.213],
    "froude": [0.927, 1.0, 1.734], "wet_left_m": [1.5, 1.5, 1.37],
    "wet_right_m": [1.5, 1.5, 1.37], "flags": [0, 1, 0], "seed": 3}]
)");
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
  // Across the basin (its band), and from the plain's west at the brook (its banks).
  struct Pose {
    WorldPos position;
    WorldPos target;
  };
  const Pose poses[2] = {{WorldPos{-14.0, 12.0, -14.0}, WorldPos{2.0, -2.0, 2.0}},
                         {WorldPos{-18.0, 5.0, 90.0}, WorldPos{0.0, 0.0, 100.0}}};
  const char* choices[3] = {"on", "off", "empty"};
  CapturedFrame shots[3][2];
  gfx::WetMask masks[3];
  u32 shores = 0;
  for (u32 c = 0; c < 3; ++c) {
    ScopedTunable choice("renderer.water.wet_mask", choices[c]);
    GpuScene scene;
    REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
    REQUIRE(scene.has_water());
    shores = scene.water_shore_count();
    masks[c] = scene.water_wet_mask();
    SceneRenderer renderer;
    SceneRenderer::Desc rd;
    rd.width = 480;
    rd.height = 320;
    REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);
    for (u32 p = 0; p < 2; ++p) {
      FrameDesc frame;
      frame.camera.position = poses[p].position;
      frame.camera.target = poses[p].target;
      frame.sky_time_s = 0.0;
      frame.world_time_s = 3.0;
      CaptureChannels channels;
      channels.ids = true;
      REQUIRE_MESSAGE(renderer.capture(frame, channels, shots[c][p], &error), error);
    }
  }
  // A body's record, then the banks' tree (its nodes and its stretches).
  CHECK(shores > 3u);
  const gfx::WetMask& on = masks[0];
  MESSAGE("wet mask: " << on.width << " x " << on.height << " cells, " << on.cells_set << " set, "
                       << shores << " records");
  CHECK(on.width > 0u);
  CHECK(on.height > 0u);
  CHECK(on.cells_set > 0u);
  CHECK(u64{on.cells_set} * 10u < u64{on.width} * on.height * 9u);  // a tenth of them clear
  CHECK(masks[1].width == 0u);
  CHECK(masks[2].width == on.width);
  CHECK(masks[2].cells_set == 0u);
  for (u32 p = 0; p < 2; ++p) {
    CAPTURE(p);
    CHECK(shots[0][p].color == shots[1][p].color);
    CHECK(shots[0][p].ids == shots[1][p].ids);
    const Apart dry = apart(shots[2][p], shots[1][p]);
    MESSAGE("pose " << p << ": every cell clear against the walk, " << dry.pixels
                    << " pixels differ, worst " << dry.worst);
    CHECK(shots[2][p].ids == shots[1][p].ids);
    CHECK(dry.pixels > 200u);
    CHECK(dry.worst > 4);
  }
}

#endif  // ENGINE_WATER_TESTS_DUNES

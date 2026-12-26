// The resolve's measurement words and the reflection's shortcut on a scene with water (roadmap
// R316, R319, R325, R329; docs/experiments/resolve-in-passes.md): the water tier's three parts
// reach their own pixels and draw the tier, and the shortcut keys its pipeline, leaves a ground
// with nothing to drop as it was, and in its long form moves only what its reflection met. The
// basin is resolve_class_water_tests.cpp's; the file is its own because the measurement form and
// the shortcut are pipelines no case there draws with (T454).

#include "resolve_class_water.h"

#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/gfx/device.h>
#include <domain/gfx/visibility_resolve.h>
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

using namespace engine::resolve_water_test;

namespace {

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
    // The fold's basin (resolve_class_water.h), its body open: past the ground's edge the plane is
    // the sea.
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

// **A scene with no glow draws exactly what it drew** (W350; renderer.md, "A city's glow"): the
// glow changed the push block and the SPIR-V of every one of the sky tables' entry points, so the
// promise is held here by bytes, not by argument. The built-in heightfield under the erg's sky, in
// the afternoon and at the full moon's midnight, is drawn and its colour hashed, and the hashes are
// held to the ones taken at the commit the glow was merged onto (f67c2f133) with this same file: it
// uses nothing that commit lacks, so it builds there unchanged. A pair is kept for an adapter and a
// device profile together, since another card rounds otherwise: on an adapter or profile with no
// pair the case prints what it drew and says it compared nothing, as the hash a pair would take.

#include "test_device.h"

#include <domain/gfx/device.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>

#include <string>

using namespace engine;
using namespace engine::renderer;

namespace {

struct BaseHashes {
  const char* adapter;  // the adapter's name as the device reports it
  const char* profile;  // ENGINE_GFX_TEST_DEVICE, empty for the card as it is
  u64 afternoon;
  u64 midnight;
};

// Taken 2026-12-16 at f67c2f133, the main the glow was merged onto, with this file and nothing else
// of the glow's, on an RTX 5090 as it is and under the titanxp profile, which drew the same bytes.
constexpr BaseHashes k_base[] = {
    {"NVIDIA GeForce RTX 5090", "", 8618703234377123487ull, 14052947876485693065ull},
    {"NVIDIA GeForce RTX 5090", "titanxp", 8618703234377123487ull, 14052947876485693065ull}};

u64 fnv1a(const Vector<u8>& bytes) {
  u64 h = 14695981039346656037ull;
  for (const u8 b : bytes) {
    h ^= b;
    h *= 1099511628211ull;
  }
  return h;
}

}  // namespace

TEST_CASE("sky bytes: a scene with no glow draws the bytes the commit before the glow drew") {
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("skipped: device unavailable: " << error);
    return;
  }
  if (!device.features().buffer_int64_atomics) {
    MESSAGE("skipped: device unavailable: no 64-bit buffer atomics");
    return;
  }
  // The erg's calendar (sky_scene_tests.cpp's `erg_sky`), clean air, the full moon.
  scene::Sky entry;
  entry.latitude_deg = 31.1f;
  entry.day_of_year = 100.0f;
  entry.moon_age_days = 14.0f;
  entry.turbidity = 1.6f;
  entry.ground_albedo = 0.38f;
  SceneDesc desc;
  desc.meshes.push_back("");
  desc.heightfield_grid = 65;
  desc.cache = false;
  desc.sky = entry;
  RenderSettings settings;
  settings.shadows = ShadowMode::Off;
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  REQUIRE_MESSAGE(load_scene(desc, data, error), error);
  resolve_settings(settings, device.features(), &data, resolved);
  REQUIRE(check_availability(resolved, device.features()) == RenderAvailability::Ok);
  REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
  SceneRenderer::Desc rd;
  rd.width = 96;
  rd.height = 54;
  REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);

  u64 drawn[2] = {0u, 0u};
  const f64 hours[2] = {15.5, 24.0};
  for (u32 i = 0; i < 2; ++i) {
    FrameDesc frame;
    const Vec3 eye{0.0f, 20.0f, 0.0f};
    const Vec3 towards = normalize(Vec3{1.0f, 0.25f, 0.5f});
    frame.camera.position = absolute(WorldPos::origin(), eye);
    frame.camera.target = absolute(WorldPos::origin(), eye + towards * 100.0f);
    frame.camera.fov_y = 60.0f * 3.14159265f / 180.0f;
    frame.camera.znear = 0.05f;
    frame.sky_time_s = hours[i] * 3600.0;
    CapturedFrame shot;
    REQUIRE_MESSAGE(renderer.capture(frame, CaptureChannels{}, shot, &error), error);
    drawn[i] = fnv1a(shot.color);
  }
  const std::string profile = test::detail::environment("ENGINE_GFX_TEST_DEVICE");
  const std::string adapter(device.adapter().name);
  const BaseHashes* base = nullptr;
  for (const BaseHashes& b : k_base) {
    if (profile == b.profile && adapter == b.adapter) base = &b;
  }
  MESSAGE("profile '" << profile << "' (" << adapter << "): afternoon " << drawn[0] << ", midnight "
                      << drawn[1]);
  if (base == nullptr) {
    MESSAGE(
        "no base pair for this adapter and profile: nothing compared (take the pair at the "
        "commit the glow was merged onto with this file)");
    return;
  }
  CHECK(drawn[0] == base->afternoon);
  CHECK(drawn[1] == base->midnight);
}

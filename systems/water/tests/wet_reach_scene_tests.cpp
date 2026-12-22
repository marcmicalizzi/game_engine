// The wet ground's reach table drawn (roadmap R330; docs/subsystems/water.md, "The wet ground's
// reach table"): with `renderer.water.wet_reach` on, a scene of a basin whose record runs a swash,
// a brook whose stretches make the banks' tree, and a live body with thin water on the ground draws
// the bytes and the ids it draws with it off, without rays and with them; and the walk's own count
// says the table is why: the same pixels wetted, fewer records tested. On a device.

#include <core/base/types.h>
#include <core/math/world.h>
#include <domain/gfx/device.h>
#include <domain/gfx/resources.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/tunables/tunables.h>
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
#include <utility>
#include <vector>

using namespace engine;
using namespace engine::renderer;

#if ENGINE_WATER_TESTS_DUNES

namespace {

// resolve_class_water_tests.cpp's basin and brook, and on the plain between them and the eye a
// 12 m by 8 m live body whose datum is the plain.
constexpr const char* k_scene = R"({
  "format": "engine.scene.v1",
  "name": "wet-reach-test",
  "terrain": {"size": 129, "extent": 64, "seed": 2, "dune_height": 0,
              "basins": [{"center": [0, 0], "radius": 14, "depth": 4}]},
  "water": [{"name": "basin", "level_m": -1.5, "open": true,
             "shape": {"fill": {"seed": [0, 0, 0], "max_extent_m": 30}},
             "wind_follow": false, "wave_amplitude_m": 0.03, "wave_length_m": 1.5,
             "wind_m_s": 8, "fetch_km": 2, "wet_m": 1.0, "foam_m": 0.6},
            {"name": "pan", "level_m": 0.4,
             "shape": {"grid": {"corner": [18, 0, -4], "nx": 48, "nz": 32, "cell_m": 0.25}},
             "wave_amplitude_m": 0, "wet_m": 0, "foam_m": 0}],
  "water_channels": [{"name": "brook",
    "points": [[4, 0.5, 20], [16, 0.4, 20], [28, 0.3, 20]],
    "width_m": [3, 3, 3], "depth_m": [0.5, 0.5, 0.5], "slope": [0.008, 0.008, 0.008],
    "discharge_m3s": [1.5, 1.5, 1.5], "speed_mps": [1.0, 1.0, 1.0],
    "froude": [0.45, 0.45, 0.45], "wet_left_m": [1.5, 1.5, 1.5],
    "wet_right_m": [1.5, 1.5, 1.5], "flags": [0, 0, 0], "seed": 3}]
})";
constexpr u32 k_nx = 48;
constexpr u32 k_nz = 32;

struct ScopedTunable {
  tunables::Tunable* tunable = nullptr;
  std::string previous;
  ScopedTunable(const char* name, const char* value) {
    tunable = tunables::find(name);
    REQUIRE_MESSAGE(tunable != nullptr, name);
    tunable->append_value(previous);
    REQUIRE(tunable->set_from_text(value));
  }
  ScopedTunable(const ScopedTunable&) = delete;
  ScopedTunable& operator=(const ScopedTunable&) = delete;
  void set(const char* value) { REQUIRE(tunable->set_from_text(value)); }
  ~ScopedTunable() {
    if (tunable != nullptr) (void)tunable->set_from_text(previous);
  }
};

struct Pose {
  const char* name;
  WorldPos position;
  WorldPos target;
};
// Over the rim across the basin to the brook and the pan; a walker's height along the plain, which
// is dry to the brook; and near the brook's bank at a low eye.
const Pose k_poses[3] = {
    {"across", WorldPos{-14.0, 12.0, -14.0}, WorldPos{40.0, -6.0, 40.0}},
    {"a walker", WorldPos{30.0, 1.7, -20.0}, WorldPos{16.0, 0.0, 20.0}},
    {"the bank", WorldPos{10.0, 1.2, 14.0}, WorldPos{18.0, 0.3, 21.0}},
};

// What one setting of the switch draws: the three poses, and each pose's count where asked.
struct Drawn {
  std::vector<CapturedFrame> pictures;
  std::vector<CapturedFrame> counts;
  gfx::WetReach reach;
};

void draw(const gfx::Device& device, const SceneData& data, const ResolvedSettings& resolved,
          bool counted, Drawn& out) {
  std::string error;
  // A film a centimetre or two deep over the pan's near half, dry past it.
  std::vector<f32> depth(usize{k_nx} * k_nz, 0.0f);
  for (u32 j = 0; j < k_nz; ++j)
    for (u32 i = 0; i < k_nx / 2u; ++i)
      depth[usize{j} * k_nx + i] = 0.01f + 0.0005f * static_cast<f32>(j);
  const std::vector<f32> bed(depth.size(), 0.0f);
  constexpr gfx::BufferUsage k_usage =
      gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress;
  gfx::BufferResource state_buffer;
  gfx::BufferResource bed_buffer;
  REQUIRE_MESSAGE(gfx::upload_buffer(device, depth.data(), depth.size() * sizeof(f32), k_usage,
                                     state_buffer, &error),
                  error);
  REQUIRE_MESSAGE(
      gfx::upload_buffer(device, bed.data(), bed.size() * sizeof(f32), k_usage, bed_buffer, &error),
      error);
  {
    GpuScene scene;
    REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
    REQUIRE(scene.has_water());
    REQUIRE(scene.water_shore_count() > 1u);
    REQUIRE(scene.water_live_count() == 1u);
    REQUIRE(scene.set_water_live_source(0, state_buffer.address, bed_buffer.address));
    out.reach = scene.water_reach();
    SceneRenderer::Desc rd;
    rd.width = 480;
    rd.height = 320;
    CaptureChannels channels;
    channels.ids = true;
    const auto shoot = [&](std::vector<CapturedFrame>& frames) {
      SceneRenderer renderer;
      REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);
      for (const Pose& pose : k_poses) {
        FrameDesc frame;
        frame.camera.position = pose.position;
        frame.camera.target = pose.target;
        frame.sky_time_s = 0.0;
        frame.world_time_s = 3.0;
        CapturedFrame shot;
        REQUIRE_MESSAGE(renderer.capture(frame, channels, shot, &error), error);
        frames.push_back(std::move(shot));
      }
    };
    shoot(out.pictures);
    if (counted) {
      ScopedTunable diagnose("renderer.resolve.diagnose", "536870912");
      shoot(out.counts);
    }
  }
  gfx::destroy_buffer(device, state_buffer);
  gfx::destroy_buffer(device, bed_buffer);
}

// The scene drawn with the switch off and on, under `shadows`.
void compare(ShadowMode shadows, bool counted) {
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
  const test::TempDir tmp("wet_reach_scene");
  ScopedTunable sweep("renderer.resolve.sweep", "0");
  ScopedTunable diagnose("renderer.resolve.diagnose", "0");
  ScopedTunable reach("renderer.water.wet_reach", "false");
  const std::string path = tmp.file("scene.json");
  {
    std::ofstream file(path, std::ios::binary);
    file << k_scene;
  }
  SceneDesc desc;
  REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
  desc.ddc = tmp.file("ddc");
  SceneData data;
  REQUIRE_MESSAGE(load_scene(desc, data, error), error);
  RenderSettings settings;
  settings.shadows = shadows;
  ResolvedSettings resolved;
  resolve_settings(settings, device.features(), &data, resolved);
  REQUIRE(check_availability(resolved, device.features()) == RenderAvailability::Ok);
  if (shadows != ShadowMode::Off && !resolved.shadows) {
    MESSAGE("no traced shadows here: the untraced case holds this tier");
    return;
  }
  Drawn off;
  draw(device, data, resolved, counted, off);
  reach.set("true");
  Drawn on;
  draw(device, data, resolved, counted, on);
  CHECK(off.reach.width == 0u);
  REQUIRE(on.reach.width > 0u);
  MESSAGE("the table: " << on.reach.width << " x " << on.reach.height << " cells, "
                        << on.reach.cells_held << " held");
  for (usize p = 0; p < off.pictures.size(); ++p) {
    const std::string pose = k_poses[p].name;
    CAPTURE(pose);
    REQUIRE(on.pictures[p].color.size() == off.pictures[p].color.size());
    CHECK(on.pictures[p].color == off.pictures[p].color);
    CHECK(on.pictures[p].ids == off.pictures[p].ids);
  }
  if (!counted) return;
  for (usize p = 0; p < off.counts.size(); ++p) {
    const std::string pose = k_poses[p].name;
    CAPTURE(pose);
    const CapturedFrame& a = off.counts[p];
    const CapturedFrame& b = on.counts[p];
    REQUIRE(a.color.size() == b.color.size());
    u32 ground = 0;        // pixels the walk was asked for: the switch leaves the question
    u32 ground_apart = 0;  // of one picture and not of the other
    u32 reached = 0;       // pixels it wet
    u32 reached_apart = 0;
    u64 tests_off = 0;  // tree records tested
    u64 tests_on = 0;
    u64 worse = 0;  // pixels testing more with the table than without
    for (u32 at = 0; at + 3 < a.color.size(); at += 4) {
      const bool asked = a.color[at + 2] >= gfx::k_wet_count_ground;
      const bool wet = a.color[at + 1] >= gfx::k_wet_count_reached;
      ground += asked ? 1u : 0u;
      reached += wet ? 1u : 0u;
      ground_apart += asked != (b.color[at + 2] >= gfx::k_wet_count_ground) ? 1u : 0u;
      reached_apart += wet != (b.color[at + 1] >= gfx::k_wet_count_reached) ? 1u : 0u;
      if (!asked) continue;
      tests_off += u32{a.color[at + 2]} - gfx::k_wet_count_ground;
      tests_on += u32{b.color[at + 2]} - gfx::k_wet_count_ground;
      worse += b.color[at + 2] > a.color[at + 2] ? 1u : 0u;
    }
    MESSAGE(pose << ": " << ground << " ground px, " << reached << " reached; tree records tested "
                 << tests_off << " without the table, " << tests_on << " with it");
    CHECK(ground > 1000u);
    if (p != 1u) CHECK(reached > 100u);  // the walker's bank is a line of pixels
    CHECK(ground_apart == 0u);
    CHECK(reached_apart == 0u);
    CHECK(worse == 0u);
    CHECK(tests_on <= tests_off);
    // The walker's plain lies past every record's reach (z -20 to 7.8, the brook's reach 12.2 m
    // from its line at z 20), so there the table has to have spared some. At the bank it cannot be
    // asked: every ground pixel of that view stands inside the brook's reach and heights, and a
    // table that is right walks them all.
    if (p == 1u) CHECK(tests_on < tests_off);
  }
}

}  // namespace

// Without rays, so the plain water module, which compiles in seconds: the picture, and R330's count
// of the walk with and without the table.
TEST_CASE("wet reach: the untraced picture is the same and fewer records are tested") {
  compare(ShadowMode::Off, true);
}

// The traced module, whose reflected hits ask the same walk (hit_shade.slang).
TEST_CASE("wet reach: the traced picture is the same") { compare(ShadowMode::Auto, false); }

#endif  // ENGINE_WATER_TESTS_DUNES

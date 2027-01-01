// The wet band a body of water states on a wall that stands in it (roadmap W408;
// docs/subsystems/materials.md, "Above a waterline"): the field and its refusals read from a file,
// and on a device a wall in a pond, wet from the water to the band's top and the same above it.
// Here and not in the renderer's tests because the scenes have water, which is this capability's.
#include <domain/gfx/device.h>
#include <foundation/io/vfs.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/wet_surfaces.h>

#include <doctest/doctest.h>
#include <test_device.h>
#include <test_temp_dir.h>

#include <cmath>
#include <cstdlib>
#include <string>

using namespace engine;
using namespace engine::renderer;

namespace {

// A wall 2 m wide and 3 m high facing +z, its foot 0.5 m under the ground's plane.
std::string wall_bin() {
  const f32 positions[12] = {-1, -0.5f, 0, 1, -0.5f, 0, 1, 2.5f, 0, -1, 2.5f, 0};
  const f32 normals[12] = {0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1};
  const u16 indices[6] = {0, 1, 2, 0, 2, 3};
  std::string bin;
  bin.append(reinterpret_cast<const char*>(positions), sizeof(positions));
  bin.append(reinterpret_cast<const char*>(normals), sizeof(normals));
  bin.append(reinterpret_cast<const char*>(indices), sizeof(indices));
  return bin;
}

void write_wall(const test::TempDir& tmp) {
  REQUIRE(io::write_file(tmp.file("wall.bin"), wall_bin()) == io::Status::Ok);
  REQUIRE(io::write_file(
              tmp.file("wall.gltf"),
              R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)"
              R"("meshes":[{"primitives":[{"attributes":{"POSITION":0,"NORMAL":1},"indices":2,)"
              R"("material":0}]}],"materials":[{"pbrMetallicRoughness":{)"
              R"("baseColorFactor":[0.3,0.3,0.3,1],"metallicFactor":0,"roughnessFactor":0.9}}],)"
              R"("accessors":[{"bufferView":0,"componentType":5126,"count":4,"type":"VEC3",)"
              R"("min":[-1,-0.5,0],"max":[1,2.5,0]},)"
              R"({"bufferView":1,"componentType":5126,"count":4,"type":"VEC3"},)"
              R"({"bufferView":2,"componentType":5123,"count":6,"type":"SCALAR"}],)"
              R"("bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":48},)"
              R"({"buffer":0,"byteOffset":48,"byteLength":48},)"
              R"({"buffer":0,"byteOffset":96,"byteLength":12}],)"
              R"("buffers":[{"uri":"wall.bin","byteLength":108}]})") == io::Status::Ok);
}

// The wall in the middle of a pond 3 m in radius, its level 0.2 m over flat ground. `sky` goes
// before the terrain, `water` into the body.
std::string scene_text(const char* sky, const char* water) {
  return std::string(R"({"format":"engine.scene.v1","name":"wet-wall",)") + sky +
         R"("terrain":{"size":65,"extent":32,"seed":4,"dune_height":0},)"
         R"("meshes":[{"name":"wall","path":"wall.gltf","wetting":[{"kind":"Brick"}]}],)"
         R"("instances":[{"mesh":0,"translation":[0,0,-0.75]}],)"
         R"("water":[{"name":"pond","level_m":0.2,"shape":{"circle":{"center":[0,0,0],)"
         R"("radius_m":3}},"wind_follow":false,"wave_amplitude_m":0)" +
         water + "}]}";
}

}  // namespace

TEST_CASE("scene file: a wall's wet band is read, and refused where the level moves") {
  const test::TempDir tmp("water_wet_wall_read");
  REQUIRE(tmp.ok());
  write_wall(tmp);
  const std::string path = tmp.file("scene.json");
  const auto read = [&](const char* sky, const char* water, SceneDesc& desc, std::string& error) {
    desc.ddc = tmp.file("ddc");
    REQUIRE(io::write_file(path, scene_text(sky, water)) == io::Status::Ok);
    return read_scene_file(path, desc, error);
  };
  std::string error;
  SceneDesc none;
  REQUIRE_MESSAGE(read("", "", none, error), error);
  CHECK_FALSE(wet_surfaces_held(none));  // no band stated: the wall is as dry as it was
  SceneDesc banded;
  REQUIRE_MESSAGE(read("", R"(,"wall_wet_m":0.5)", banded, error), error);
  CHECK(wet_surfaces_held(banded));
  CHECK(banded.surface_wetness == 0.0f);

  struct Refusal {
    const char* water;
    const char* says;
  };
  const Refusal refusals[] = {
      {R"(,"wall_wet_m":0)", "more than 0 and at most 10"},
      {R"(,"wall_wet_m":-0.1)", "more than 0 and at most 10"},
      {R"(,"wall_wet_m":11)", "more than 0 and at most 10"},
      {R"(,"wall_wet_m":0.5,"open":true,"tide_m":1)", "this body's level moves"}};
  for (const Refusal& refusal : refusals) {
    CAPTURE(std::string(refusal.water));
    SceneDesc refused;
    error.clear();
    CHECK_FALSE(read("", refusal.water, refused, error));
    CHECK_MESSAGE(error.find(refusal.says) != std::string::npos, error);
  }

#if ENGINE_WATER_TESTS_DUNES  // where the sky's provider is linked
  SceneDesc rained;
  REQUIRE_MESSAGE(read(R"("sky":{"latitude_deg":31.1,"surface_wetness":0.7},)", "", rained, error),
                  error);
  CHECK(rained.surface_wetness == 0.7f);
  CHECK(wet_surfaces_held(rained));
  SceneDesc soaked;
  error.clear();
  CHECK_FALSE(read(R"("sky":{"latitude_deg":31.1,"surface_wetness":1.2},)", "", soaked, error));
  CHECK_MESSAGE(error.find("surface_wetness must be within [0, 1]") != std::string::npos, error);
#else
  MESSAGE("not held here: the sky's surface_wetness, whose reading needs the sky capability");
#endif
}

// From an eye 1 m up and 6 m from the wall, looking level: a picture 160 high of the camera's 55
// degrees is 153.7 pixels to a metre's tangent, so 25.6 to a metre of the wall. The band, 0.2 to
// 0.7 m, is 12.8 rows of 51 pixels; the wall over it, to the picture's own reach, 46 rows.
//
// Between 0.4 and 0.55 m the fringe's saturation is 0.65 to 0.22 and no film stands (that begins at
// 0.85), so the brick keeps 1 - 0.43 s of its 0.3: 0.72 to 0.91 of its light, and no less of its
// codes than 0.86 to 0.96 (the display's root of 2.2). The rows together are asked to lose a
// fiftieth. Red with the bands' loop taken out of `wet_surface_saturation`.
TEST_CASE("water: a wall in a pond is wet to the band's top and dry above it") {
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("skipped: no Vulkan device: " << error);
    return;
  }
  if (!device.features().buffer_int64_atomics) {
    MESSAGE("skipped: no 64-bit buffer atomics");
    return;
  }
  struct Restore {
    ~Restore() { (void)tunables::apply_overrides("renderer.gi.mode=" + before); }
    std::string before;
  } restore;
  tunables::Tunable* mode = tunables::find("renderer.gi.mode");
  REQUIRE(mode != nullptr);
  mode->append_value(restore.before);
  REQUIRE(mode->set_from_text("off"));

  const test::TempDir tmp("water_wet_wall");
  REQUIRE(tmp.ok());
  write_wall(tmp);
  constexpr u32 k_width = 240, k_height = 160;
  CapturedFrame shot[2];
  for (u32 s = 0; s < 2; ++s) {
    const std::string path = tmp.file("scene-" + std::to_string(s) + ".json");
    REQUIRE(io::write_file(path, scene_text("", s == 0 ? "" : R"(,"wall_wet_m":0.5)")) ==
            io::Status::Ok);
    SceneDesc desc;
    desc.ddc = tmp.file("ddc");
    REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
    SceneData data;
    REQUIRE_MESSAGE(load_scene(desc, data, error), error);
    RenderSettings settings;
    settings.lights = false;
    ResolvedSettings resolved;
    resolve_settings(settings, device.features(), &data, resolved);
    if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
      MESSAGE("skipped: this device cannot draw the scene");
      return;
    }
    GpuScene scene;
    REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
    SceneRenderer renderer;
    SceneRenderer::Desc rd;
    rd.width = k_width;
    rd.height = k_height;
    REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);
    FrameDesc frame;
    frame.camera.position = WorldPos{0.0, 1.0, 5.25};
    frame.camera.target = WorldPos{0.0, 1.0, -0.75};
    frame.camera.znear = 0.05f;
    REQUIRE_MESSAGE(renderer.render_offscreen(frame, &error), error);
    frame.frame_index = 1;
    CaptureChannels channels;
    channels.ids = true;
    REQUIRE_MESSAGE(renderer.capture(frame, channels, shot[s], &error), error);
  }
  const f64 per_metre = 0.5 * k_height / std::tan(27.5 * 3.14159265358979 / 180.0) / 6.0;
  // The wall is what stands at the picture's middle, a metre up.
  const u32 middle = k_height / 2 * k_width + k_width / 2;
  const u32 wall = shot[0].ids[u64{middle} * k_id_words];
  REQUIRE(wall != ~0u);
  u64 dry = 0, wet = 0;
  u32 in_band = 0, above = 0, moved_above = 0;
  for (u32 y = 0; y < k_height; ++y) {
    const f64 height = 1.0 + (0.5 * k_height - (static_cast<f64>(y) + 0.5)) / per_metre;
    for (u32 x = 0; x < k_width; ++x) {
      const u32 p = y * k_width + x;
      if (shot[0].ids[u64{p} * k_id_words] != wall) continue;
      const bool band = height > 0.4 && height < 0.55;
      if (!band && height < 0.75) continue;
      ++(band ? in_band : above);
      for (u32 c = 0; c < 3; ++c) {
        const i32 a = shot[0].color[p * 4 + c];
        const i32 b = shot[1].color[p * 4 + c];
        if (band) {
          dry += static_cast<u64>(a);
          wet += static_cast<u64>(b);
        } else if (std::abs(a - b) > 1) {
          ++moved_above;
        }
      }
    }
  }
  MESSAGE("the band's rows: " << in_band << " pixels, " << dry << " codes dry and " << wet
                              << " wet; above them " << above << " pixels, " << moved_above
                              << " channels moved");
  REQUIRE(in_band >= 100u);  // three whole rows of the wall's 51 at the least
  REQUIRE(above >= 1000u);
  CHECK(wet * 50 < dry * 49);
  CHECK(moved_above == 0u);
}

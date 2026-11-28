// R235, glass seen through (docs/subsystems/renderer.md, "Glass seen through"): a thin-walled pane
// (`KHR_materials_transmission`, no volume) gives up its diffuse share to what one ray finds
// straight through it, under every tier that traces, and draws what it drew where the device has no
// ray queries.
//
// - The room's green is in the clear pane's pixels, by count, against none with the through ray
// off;
//   the tinted pane shows less of it; every pixel that changes is a pane's that is seen through;
//   the visibility ids do not move; the same frame twice is the same bytes.
// - A pane authored as an exporter writes it (a roughness factor of 1 times a map of 0.06, and its
//   transmission from `transmissionTexture` as well as its factor) is seen through as the plain one
//   is.
// - A scene with no such material compiles nothing of it: glass-street draws the same bytes with
// the
//   switch on and off, and its load says it has none.

#include "test_device.h"

#include <domain/gfx/device.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/image/png.h>
#include <foundation/io/vfs.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/camera_path.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <cstdint>
#include <span>
#include <string>

using namespace engine;
using namespace engine::renderer;

namespace {

// The scene file's meshes, in its order (content/test-scenes/glass-room/README.md).
constexpr i32 k_clear = 0;
constexpr i32 k_opaque = 1;
constexpr i32 k_tinted = 2;
constexpr f64 k_morning_s = 10.0 * 3600.0;

struct Gpu {
  gfx::Device device;
  std::string why;
  bool ok = false;
  Gpu() {
    std::string error;
    if (!device.create(renderer_test::device_options(), &error)) {
      why = "no Vulkan device: " + error;
      return;
    }
    if (!device.features().buffer_int64_atomics) {
      why = std::string(device.adapter().name) + " has no 64-bit buffer atomics";
      return;
    }
    ok = true;
  }
};

struct RestoreThrough {
  ~RestoreThrough() { (void)tunables::apply_overrides("renderer.glass.through=1"); }
};

std::string room_file(const std::string& name) {
  return test::data_path(ENGINE_SOURCE_DIR "/content/test-scenes/glass-room/" + name,
                         "content/test-scenes/glass-room/" + name);
}
std::string street_file(const std::string& name) {
  return test::data_path(ENGINE_SOURCE_DIR "/content/test-scenes/glass-street/" + name,
                         "content/test-scenes/glass-street/" + name);
}

struct Tier {
  std::string name;
  RenderSettings settings;
};
Vector<Tier> tiers() {
  Vector<Tier> out;
  out.push_back(Tier{"default raster", RenderSettings{}});
  RenderSettings rt;
  rt.raster = RasterMode::RayTrace;
  rt.shadows = ShadowMode::RayTraced;
  out.push_back(Tier{"--raster rt --shadows rt", rt});
  return out;
}

struct Room {
  SceneDesc desc;
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  Camera camera;
  std::string error;
  bool traced = false;

  bool build(const gfx::Device& device, const std::string& ddc, RenderSettings settings,
             const std::string& path) {
    if (!read_scene_file(path, desc, error)) return false;
    desc.ddc = ddc;
    if (!load_scene(desc, data, error)) return false;
    CameraPath camera_path;
    if (!read_camera_path(desc.camera_path, &desc.terrain, camera_path, error)) return false;
    camera = sample_camera_path(camera_path, 0.0);
    resolve_settings(settings, device.features(), &data, resolved);
    if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
      error = "unavailable";
      return false;
    }
    traced = resolved.shadows;
    if (!scene.create(device, data, resolved, &error)) return false;
    SceneRenderer::Desc rd;
    rd.width = 480;
    rd.height = 270;
    return renderer.create(device, scene, resolved, rd, &error);
  }

  i32 mesh_at(const CapturedFrame& shot, u32 p) const {
    const u32 instance = shot.ids[u64{p} * k_id_words];
    if (instance >= data.instances.size()) return -1;
    return static_cast<i32>(data.instances[instance].mesh);
  }

  bool shoot(CapturedFrame& shot) {
    FrameDesc frame;
    frame.camera = camera;
    frame.sky_time_s = k_morning_s;
    CaptureChannels channels;
    channels.ids = true;
    if (!renderer.render_offscreen(frame, &error)) return false;
    return renderer.capture(frame, channels, shot, &error);
  }
};

// The room's back wall seen through a pane: green over red and over blue by 16 codes.
bool green(const u8* a) { return a[1] >= a[0] + 16 && a[1] >= a[2] + 16; }

struct Counts {
  u32 clear = 0;          // the clear pane's pixels
  u32 clear_green = 0;    // ... showing the room's green
  u32 tinted = 0;         // the tinted pane's pixels
  u32 tinted_green = 0;   // ... showing it
  u32 opaque_green = 0;   // the curtain wall's pixels showing it (none: it is not seen through)
  u32 changed = 0;        // pixels that differ from the picture with the switch off
  u32 changed_other = 0;  // ... that are not a pane seen through
  u32 ids_moved = 0;
};

Counts count(const Room& room, const CapturedFrame& on, const CapturedFrame& off) {
  Counts c;
  const u32 pixels = on.width * on.height;
  for (u32 p = 0; p < pixels; ++p) {
    for (u32 w = 0; w < k_id_words; ++w) {
      if (on.ids[u64{p} * k_id_words + w] != off.ids[u64{p} * k_id_words + w]) {
        ++c.ids_moved;
        break;
      }
    }
    const i32 mesh = room.mesh_at(on, p);
    const u8* a = &on.color[u64{p} * 4];
    const u8* b = &off.color[u64{p} * 4];
    if (a[0] != b[0] || a[1] != b[1] || a[2] != b[2]) {
      ++c.changed;
      if (mesh != k_clear && mesh != k_tinted) ++c.changed_other;
    }
    if (mesh == k_clear) {
      ++c.clear;
      if (green(a)) ++c.clear_green;
    } else if (mesh == k_tinted) {
      ++c.tinted;
      if (green(a)) ++c.tinted_green;
    } else if (mesh == k_opaque && green(a)) {
      ++c.opaque_green;
    }
  }
  return c;
}

u32 count_green(const Room& room, const CapturedFrame& shot, i32 mesh) {
  u32 n = 0;
  for (u32 p = 0; p < shot.width * shot.height; ++p)
    if (room.mesh_at(shot, p) == mesh && green(&shot.color[u64{p} * 4])) ++n;
  return n;
}

bool write_png64(const std::string& path, const Vector<u8>& rgba) {
  return image::write_png(path, 64, 64, 4, std::span<const u8>(rgba.data(), rgba.size())) ==
         io::Status::Ok;
}

// The room with its clear pane written again as an exporter writes glass: a roughness factor of 1
// times a metallic-roughness map of 0.06 (G 15), and its transmission a factor of 1 times a
// `transmissionTexture` of 0.9 (R 230), each a 64 x 64 PNG the case writes into `dir`.
std::string write_exported_room(const std::string& dir, bool texture, std::string& error) {
  const auto copy = [&](const char* name) {
    std::string bytes;
    if (io::read_file(room_file(name), bytes) != io::Status::Ok) return false;
    return io::write_file(dir + "/" + name, bytes) == io::Status::Ok;
  };
  if (io::make_directories(dir) != io::Status::Ok || !copy("scene.json") ||
      !copy("camera-path.json") || !copy("opaque.gltf") || !copy("tinted.gltf") ||
      !copy("white.gltf") || !copy("green.gltf") || !copy("pavement.gltf")) {
    error = "the fixture could not be copied into " + dir;
    return {};
  }
  std::string clear;
  if (io::read_file(room_file("clear.gltf"), clear) != io::Status::Ok) {
    error = "no clear.gltf";
    return {};
  }
  const size_t from = clear.find("\"materials\"");
  const size_t to = clear.find("\"buffers\"");
  if (from == std::string::npos || to == std::string::npos || to < from) {
    error = "clear.gltf has no materials block before its buffers";
    return {};
  }
  const std::string through =
      texture ? "{\"transmissionFactor\": 1.0, \"transmissionTexture\": {\"index\": 1}}"
              : "{\"transmissionFactor\": 1.0}";
  const std::string material =
      "\"materials\": [{\"name\": \"exported clear pane\", \"pbrMetallicRoughness\": "
      "{\"baseColorFactor\": [0.92, 0.96, 0.95, 1], \"metallicFactor\": 0, \"roughnessFactor\": 1, "
      "\"metallicRoughnessTexture\": {\"index\": 0}}, \"extensions\": "
      "{\"KHR_materials_transmission\": " +
      through + "}}],\n  \"textures\": [{\"source\": 0}" +
      std::string(texture ? ", {\"source\": 1}" : "") + "],\n  \"images\": [{\"uri\": \"mr.png\"}" +
      std::string(texture ? ", {\"uri\": \"transmission.png\"}" : "") + "],\n  ";
  clear = clear.substr(0, from) + material + clear.substr(to);
  if (io::write_file(dir + "/clear.gltf", clear) != io::Status::Ok) {
    error = "clear.gltf not written";
    return {};
  }
  Vector<u8> mr(64 * 64 * 4);
  Vector<u8> transmission(64 * 64 * 4);
  for (u32 i = 0; i < 64 * 64; ++i) {
    mr[i * 4 + 0] = 255;
    mr[i * 4 + 1] = 15;  // 0.0588: curtain-wall glass
    mr[i * 4 + 2] = 0;   // a dielectric
    mr[i * 4 + 3] = 255;
    transmission[i * 4 + 0] = 230;
    transmission[i * 4 + 1] = 230;
    transmission[i * 4 + 2] = 230;
    transmission[i * 4 + 3] = 255;
  }
  if (!write_png64(dir + "/mr.png", mr) || !write_png64(dir + "/transmission.png", transmission)) {
    error = "a map's PNG not written";
    return {};
  }
  return dir + "/scene.json";
}

}  // namespace

TEST_CASE("glass seen through: the room's green is in the clear pane, and only the panes change") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const RestoreThrough restore;
  const test::TempDir tmp("renderer_glass_through");
  REQUIRE(tmp.ok());
  for (const Tier& tier : tiers()) {
    CAPTURE(tier.name);
    Room room;
    if (!room.build(gpu.device, tmp.file("ddc"), tier.settings, room_file("scene.json"))) {
      REQUIRE_MESSAGE(room.error == "unavailable", room.error);
      MESSAGE(tier.name << ": not on this device");
      continue;
    }
    // The load reads the two panes' transmission and the curtain wall's none.
    CHECK(room.scene.has_transmitting_materials());
    CapturedFrame off;
    CapturedFrame on;
    CapturedFrame again;
    REQUIRE(tunables::apply_overrides("renderer.glass.through=0"));
    REQUIRE_MESSAGE(room.shoot(off), room.error);
    REQUIRE_MESSAGE(room.shoot(off), room.error);
    REQUIRE(tunables::apply_overrides("renderer.glass.through=1"));
    REQUIRE_MESSAGE(room.shoot(on), room.error);
    REQUIRE_MESSAGE(room.shoot(again), room.error);
    if (!test::detail::environment("ENGINE_GLASS_KEEP_CAPTURE").empty()) {
      CaptureFiles files;
      std::string kept;
      write_capture(tmp.path(), "room-off", off, files, kept);
      write_capture(tmp.path(), "room-on", on, files, kept);
      tmp.keep();
    }
    if (!room.traced) {
      // No ray queries: the pane draws what it drew (renderer.md, "What the tiers draw").
      CHECK(on.color == off.color);
      MESSAGE(tier.name << ": this device does not trace: the panes are opaque, byte for byte");
      continue;
    }
    const Counts c = count(room, on, off);
    const u32 clear_green_off = count_green(room, off, k_clear);
    MESSAGE(tier.name << ": clear pane " << c.clear << " pixels, green in " << c.clear_green
                      << " (off: " << clear_green_off << "); tinted " << c.tinted << ", green in "
                      << c.tinted_green << "; curtain wall green " << c.opaque_green << "; changed "
                      << c.changed << ", elsewhere " << c.changed_other);
    REQUIRE(c.clear > 1000);
    // The room's back wall fills about 55 % of what the camera sees through the clear pane (the
    // floor and the roof the rest): at least 40 % of its pixels are green, and none with the ray
    // off.
    CHECK(c.clear_green * 5 > c.clear * 2);
    CHECK(clear_green_off == 0);
    // The tinted pane lets half through, blue: less of the green.
    CHECK(c.tinted_green < c.clear_green);
    // The curtain wall is not seen through, and nothing but a pane seen through changes.
    CHECK(c.opaque_green == 0);
    CHECK(c.changed > 0);
    CHECK(c.changed_other == 0);
    CHECK(c.ids_moved == 0);
    CHECK(again.color == on.color);
  }
}

TEST_CASE("glass seen through: a pane authored as an exporter writes it is seen through") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const RestoreThrough restore;
  const test::TempDir tmp("renderer_glass_exported");
  REQUIRE(tmp.ok());
  for (const bool texture : {false, true}) {
    CAPTURE(texture);
    std::string error;
    const std::string scene = write_exported_room(
        tmp.file(texture ? "exported-texture" : "exported-map"), texture, error);
    REQUIRE_MESSAGE(!scene.empty(), error);
    for (const Tier& tier : tiers()) {
      CAPTURE(tier.name);
      Room room;
      if (!room.build(gpu.device, tmp.file("ddc"), tier.settings, scene)) {
        REQUIRE_MESSAGE(room.error == "unavailable", room.error);
        MESSAGE(tier.name << ": not on this device");
        continue;
      }
      // The import keeps the factor and says the map is not read (assets.md).
      CHECK(room.scene.has_transmitting_materials());
      CapturedFrame off;
      CapturedFrame on;
      REQUIRE(tunables::apply_overrides("renderer.glass.through=0"));
      REQUIRE_MESSAGE(room.shoot(off), room.error);
      REQUIRE_MESSAGE(room.shoot(off), room.error);
      REQUIRE(tunables::apply_overrides("renderer.glass.through=1"));
      REQUIRE_MESSAGE(room.shoot(on), room.error);
      if (!test::detail::environment("ENGINE_GLASS_KEEP_CAPTURE").empty()) {
        CaptureFiles files;
        std::string kept;
        write_capture(tmp.path(), "exported-off", off, files, kept);
        write_capture(tmp.path(), "exported-on", on, files, kept);
        tmp.keep();
      }
      if (!room.traced) {
        CHECK(on.color == off.color);
        MESSAGE(tier.name << ": this device does not trace: the pane is opaque, byte for byte");
        continue;
      }
      const Counts c = count(room, on, off);
      MESSAGE(tier.name << std::string(texture ? " (map and texture)" : " (map)")
                        << ": exported pane " << c.clear << " pixels, green in " << c.clear_green
                        << "; changed " << c.changed << ", elsewhere " << c.changed_other);
      REQUIRE(c.clear > 1000);
      CHECK(c.clear_green * 5 > c.clear * 2);
      CHECK(c.changed_other == 0);
    }
  }
}

TEST_CASE("glass seen through: a scene with no pane seen through pays nothing for it") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const RestoreThrough restore;
  const test::TempDir tmp("renderer_glass_none");
  REQUIRE(tmp.ok());
  for (const Tier& tier : tiers()) {
    CAPTURE(tier.name);
    Room street;
    if (!street.build(gpu.device, tmp.file("ddc"), tier.settings, street_file("scene.json"))) {
      REQUIRE_MESSAGE(street.error == "unavailable", street.error);
      MESSAGE(tier.name << ": not on this device");
      continue;
    }
    // glass-street's panes reflect and are not seen through: the resolve's family is made with
    // `k_scene_transmit` unset, and the switch changes no byte.
    CHECK_FALSE(street.scene.has_transmitting_materials());
    CHECK(street.scene.has_reflective_materials());
    CapturedFrame off;
    CapturedFrame on;
    REQUIRE(tunables::apply_overrides("renderer.glass.through=0"));
    REQUIRE_MESSAGE(street.shoot(off), street.error);
    REQUIRE(tunables::apply_overrides("renderer.glass.through=1"));
    REQUIRE_MESSAGE(street.shoot(on), street.error);
    CHECK(on.color == off.color);
  }
}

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
//   the switch on and off, and its load says it has none.
// - **The switch is off by default** and read at the load: a scene that has panes, loaded with it
//   off, marks none, makes the resolve's family with last night's constants (the early compile's
//   key and the renderer's agree, `transmit` false) and draws the same bytes when the switch is
//   turned on after the load; turned off after a load with it on, the panes are opaque at once.
// - The mends of R235's review: a pane of metallic factor 1 over a map whose B is 0 (the
//   exporter's glass) shows the room; two box panes in a row show the wall behind them, not the
//   sky; a pane of the whole factor over a black room is its own shading and nothing more.
// - **A pane not seen through** (R270; renderer.md, "A pane not seen through"): with
//   `renderer.glass.share` off, the default, a scene with panes marks none and its early key says
//   so; on at the load, the room is byte for byte the room whose panes were painted 1 less their
//   transmission of their colour by hand, on both tiers and by the reference path tracer; a
//   metallic pane and a scene with no transmitting material draw what they drew; with both switches
//   on at the load the through ray's turned off leaves the share given up; and a mirror's hit and
//   a bounce's on the panes give up the same share, seen on the pavement before them.

#include "test_device.h"

#include <domain/gfx/device.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/image/png.h>
#include <foundation/io/vfs.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/camera_path.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/early_pipelines.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/reference.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <cstdint>
#include <initializer_list>
#include <span>
#include <string>

using namespace engine;
using namespace engine::renderer;

namespace {

// The scene file's meshes, in its order (content/test-scenes/glass-room/README.md).
constexpr i32 k_clear = 0;
constexpr i32 k_opaque = 1;
constexpr i32 k_tinted = 2;
constexpr i32 k_pavement = 5;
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

// Restores the switch's default, off (renderer.md, "Glass seen through"). Each case turns it on
// before its load: the load is what reads it.
struct RestoreThrough {
  ~RestoreThrough() { (void)tunables::apply_overrides("renderer.glass.through=0"); }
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
             const std::string& path, EarlyPipelines* early = nullptr) {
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
    if (early != nullptr) {
      // The early compile as a host starts it (early_pipelines.h): the scene file's variant, the
      // mesh files read on its worker.
      if (!early->start(device, predict_resolve_variant(desc, resolved, rd.color_format),
                        std::string(), &error, mesh_files_to_read(desc)))
        return false;
      rd.early = early;
    }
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
std::string write_exported_room(const std::string& dir, bool texture, std::string& error,
                                f32 metallic_factor = 0.0f) {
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
      "{\"baseColorFactor\": [0.92, 0.96, 0.95, 1], \"metallicFactor\": " +
      std::string(metallic_factor > 0.0f ? "1" : "0") +
      ", \"roughnessFactor\": 1, "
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

// A copy of glass-room in `dir` with each swap's text replaced in its file (every swap must find
// its text): the fixture's variants for the review's cases, written as text beside a copy of the
// scene, as the exporter's pane is.
struct Swap {
  const char* file;
  std::string from;
  std::string to;
};
std::string write_room_variant(const std::string& dir, std::initializer_list<Swap> swaps,
                               std::string& error) {
  if (io::make_directories(dir) != io::Status::Ok) {
    error = "no directory " + dir;
    return {};
  }
  for (const char* name : {"scene.json", "camera-path.json", "clear.gltf", "opaque.gltf",
                           "tinted.gltf", "white.gltf", "green.gltf", "pavement.gltf"}) {
    std::string bytes;
    if (io::read_file(room_file(name), bytes) != io::Status::Ok) {
      error = std::string("no ") + name;
      return {};
    }
    for (const Swap& swap : swaps) {
      if (std::string_view(swap.file) != name) continue;
      const size_t at = bytes.find(swap.from);
      if (at == std::string::npos) {
        error = std::string(name) + " has no " + swap.from;
        return {};
      }
      bytes.replace(at, swap.from.size(), swap.to);
    }
    if (io::write_file(dir + "/" + name, bytes) != io::Status::Ok) {
      error = std::string(name) + " not written";
      return {};
    }
  }
  return dir + "/scene.json";
}

// The sky's blue, over red and green by 16 codes.
bool sky_blue(const u8* a) { return a[2] >= a[0] + 16 && a[2] >= a[1] + 16; }

u32 channel_difference(const u8* a, const u8* b) {
  u32 most = 0;
  for (u32 c = 0; c < 3; ++c) {
    const u32 d = a[c] > b[c] ? a[c] - b[c] : b[c] - a[c];
    most = d > most ? d : most;
  }
  return most;
}

// The room's materials as a rough black metal (R235's review, finding 6): F0 0 and no diffuse, and
// at roughness 1 the ambient's specular fit is zero too.
Swap black_material(const char* file, const char* from) {
  return Swap{file, from,
              "\"baseColorFactor\": [0, 0, 0, 1], \"metallicFactor\": 1, \"roughnessFactor\": 1"};
}

// R270's cases set both glass switches, and leave both at their default, off.
struct RestoreGlass {
  ~RestoreGlass() {
    (void)tunables::apply_overrides("renderer.glass.through=0");
    (void)tunables::apply_overrides("renderer.glass.share=0");
  }
};
bool set_glass(bool through, bool share) {
  return tunables::apply_overrides(through ? "renderer.glass.through=1"
                                           : "renderer.glass.through=0") &&
         tunables::apply_overrides(share ? "renderer.glass.share=1" : "renderer.glass.share=0");
}

// The bounce's default, off (settings.cpp), after a case that turns it on.
struct RestoreBounce {
  ~RestoreBounce() { (void)tunables::apply_overrides("renderer.gi.mode=off"); }
};

// The two panes' colours as the fixture writes them, and as a hand would paint them for an engine
// that draws no transmission: 1 less the factor (1 and 0.5) of each channel. The half is exact in
// binary, so the painted record and the kept share meet at the same floats.
constexpr const char* k_clear_color = "\"baseColorFactor\": [0.92, 0.96, 0.95, 1]";
constexpr const char* k_tinted_color = "\"baseColorFactor\": [0.55, 0.72, 0.9, 1]";
std::string write_painted_room(const std::string& dir, std::string& error) {
  return write_room_variant(
      dir,
      {Swap{"clear.gltf", k_clear_color, "\"baseColorFactor\": [0, 0, 0, 1]"},
       Swap{"tinted.gltf", k_tinted_color, "\"baseColorFactor\": [0.275, 0.36, 0.45, 1]"}},
      error);
}

}  // namespace

TEST_CASE("glass seen through: off at the load, a scene with panes compiles and draws as before") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const RestoreThrough restore;
  const test::TempDir tmp("renderer_glass_default_off");
  REQUIRE(tmp.ok());
  for (const Tier& tier : tiers()) {
    CAPTURE(tier.name);
    // The default, off, at the load: nothing marked, and the early compile's key with `transmit`
    // false, which the renderer's agrees with (it took the pipeline, or it asked with a key that
    // differs only where the prediction cannot see: R71's `reflect`, which only the load reads), so
    // the specialization carries no constant 235: the module and the constants a scene compiled
    // before R235.
    REQUIRE(tunables::apply_overrides("renderer.glass.through=0"));
    EarlyPipelines early_off;
    Room off_room;
    if (!off_room.build(gpu.device, tmp.file("ddc"), tier.settings, room_file("scene.json"),
                        &early_off)) {
      REQUIRE_MESSAGE(off_room.error == "unavailable", off_room.error);
      MESSAGE(tier.name << ": not on this device");
      continue;
    }
    CHECK_FALSE(off_room.scene.has_transmitting_materials());
    CapturedFrame off;
    REQUIRE_MESSAGE(off_room.shoot(off), off_room.error);
    REQUIRE_MESSAGE(off_room.shoot(off), off_room.error);
    const EarlyPipelines::Stats off_stats = early_off.stats();
    CHECK((off_stats.taken || off_stats.mismatched > 0u));  // the renderer asked with its key
    CHECK(off_stats.reason.find("transmit") == std::string::npos);
    CHECK_FALSE(off_stats.key.transmit);
    // Turned on after that load, nothing changes until the next one: the same bytes.
    REQUIRE(tunables::apply_overrides("renderer.glass.through=1"));
    CapturedFrame later;
    REQUIRE_MESSAGE(off_room.shoot(later), off_room.error);
    CHECK(later.color == off.color);
    MESSAGE(tier.name << ": off at the load: module " << off_stats.key.module << ", transmit "
                      << off_stats.key.transmit << ", taken " << off_stats.taken << " ("
                      << off_stats.reason << ")");

    // On at the load: marked, and the key says so.
    EarlyPipelines early_on;
    Room on_room;
    REQUIRE_MESSAGE(on_room.build(gpu.device, tmp.file("ddc"), tier.settings,
                                  room_file("scene.json"), &early_on),
                    on_room.error);
    CHECK(on_room.scene.has_transmitting_materials());
    CapturedFrame on;
    REQUIRE_MESSAGE(on_room.shoot(on), on_room.error);
    REQUIRE_MESSAGE(on_room.shoot(on), on_room.error);
    const EarlyPipelines::Stats on_stats = early_on.stats();
    CHECK((on_stats.taken || on_stats.mismatched > 0u));
    CHECK(on_stats.reason.find("transmit") == std::string::npos);
    CHECK(on_stats.key.transmit);
    // Turned off after a load with it on: the panes are opaque at once, the off load's bytes.
    REQUIRE(tunables::apply_overrides("renderer.glass.through=0"));
    CapturedFrame now_off;
    REQUIRE_MESSAGE(on_room.shoot(now_off), on_room.error);
    REQUIRE_MESSAGE(on_room.shoot(now_off), on_room.error);
    CHECK(now_off.color == off.color);
    if (on_room.traced) CHECK_FALSE(on.color == off.color);
  }
}

TEST_CASE("glass seen through: two box panes in a row show the wall behind them, not the sky") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const RestoreThrough restore;
  const test::TempDir tmp("renderer_glass_two_panes");
  REQUIRE(tmp.ok());
  // A second clear box pane a metre behind the first and wider than the view through it (x = 3,
  // z -4 to 0): a room with windows front and back, a bus shelter. A view through the clear pane
  // passes four faces before the back wall.
  const std::string first =
      "{\"mesh\": 0, \"name\": \"clear pane\", \"translation\": [2, 1.5, -2], \"scale\": [0.02, 3, "
      "2]},";
  const std::string second =
      "\n    {\"mesh\": 0, \"name\": \"second clear pane\", \"translation\": [3, 1.5, -2], "
      "\"scale\": [0.02, 3, 4]},";
  std::string error;
  const std::string scene =
      write_room_variant(tmp.file("two-panes"), {Swap{"scene.json", first, first + second}}, error);
  REQUIRE_MESSAGE(!scene.empty(), error);
  for (const Tier& tier : tiers()) {
    CAPTURE(tier.name);
    Room room;
    REQUIRE(tunables::apply_overrides("renderer.glass.through=1"));  // at the load
    if (!room.build(gpu.device, tmp.file("ddc"), tier.settings, scene)) {
      REQUIRE_MESSAGE(room.error == "unavailable", room.error);
      MESSAGE(tier.name << ": not on this device");
      continue;
    }
    CapturedFrame on;
    REQUIRE_MESSAGE(room.shoot(on), room.error);
    REQUIRE_MESSAGE(room.shoot(on), room.error);
    if (!room.traced) {
      MESSAGE(tier.name << ": this device does not trace: the panes are opaque");
      continue;
    }
    // The fixture with its one box pane, to show the second is met: what comes through two is
    // darker by the second's tint.
    Room one;
    REQUIRE_MESSAGE(one.build(gpu.device, tmp.file("ddc"), tier.settings, room_file("scene.json")),
                    one.error);
    CapturedFrame single;
    REQUIRE_MESSAGE(one.shoot(single), one.error);
    REQUIRE_MESSAGE(one.shoot(single), one.error);
    u32 pane = 0;
    u32 green_px = 0;
    u32 sky_px = 0;
    u32 darker = 0;
    for (u32 p = 0; p < on.width * on.height; ++p) {
      // The primary meets the first pane (mesh 0 as well, the instance in front).
      if (room.mesh_at(on, p) != k_clear) continue;
      ++pane;
      const u8* a = &on.color[u64{p} * 4];
      if (green(a)) ++green_px;
      if (sky_blue(a)) ++sky_px;
      if (single.color[u64{p} * 4 + 1] > a[1] + 2) ++darker;
    }
    MESSAGE(tier.name << ": through two box panes " << pane << " pixels, green in " << green_px
                      << ", sky blue in " << sky_px << ", darker than through one " << darker);
    REQUIRE(pane > 1000u);
    // The wall's colour is in the pixels as it is through one pane (40 %), the sky's is not, and
    // the second pane was met on the way.
    CHECK(green_px * 5 > pane * 2);
    CHECK(sky_px == 0u);
    CHECK(darker * 2 > pane);
  }
}

TEST_CASE("glass seen through: a pane of the whole factor over a black room is its own shading") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const RestoreThrough restore;
  const test::TempDir tmp("renderer_glass_black_room");
  REQUIRE(tmp.ok());
  // The room, its floor and the street a rough black metal with the lamp out and the sun shut out
  // by the walls, so what the through ray meets returns nothing. The clear pane's whole factor
  // leaves it no diffuse, so its pixels are its reflection alone: the pixels of the same pane with
  // a black base colour, which reflects the same 4 % and lets nothing through. A diffuse counted
  // twice (the far face's, or a factor not taken off the near face's) is a difference, counted.
  const Swap white_walls = black_material(
      "white.gltf",
      "\"baseColorFactor\": [0.8, 0.8, 0.78, 1], \"metallicFactor\": 0, \"roughnessFactor\": 0.9");
  const Swap green_wall = black_material(
      "green.gltf",
      "\"baseColorFactor\": [0.08, 0.7, 0.12, 1], \"metallicFactor\": 0, \"roughnessFactor\": 0.9");
  const Swap floor = black_material("pavement.gltf",
                                    "\"baseColorFactor\": [0.45, 0.43, 0.4, 1],\n        "
                                    "\"metallicFactor\": 0,\n        \"roughnessFactor\": 0.9");
  const Swap lamp{
      "scene.json",
      "{\"name\": \"under the roof\", \"position\": [5, 2.7, 0], \"color\": [1.0, 0.85, "
      "0.65], \"intensity\": 400, \"radius_m\": 0.1}",
      ""};
  const Swap dark_pane{"clear.gltf", "\"baseColorFactor\": [0.92, 0.96, 0.95, 1]",
                       "\"baseColorFactor\": [0, 0, 0, 1]"};
  std::string error;
  const std::string white_pane =
      write_room_variant(tmp.file("white-pane"), {white_walls, green_wall, floor, lamp}, error);
  REQUIRE_MESSAGE(!white_pane.empty(), error);
  const std::string black_pane = write_room_variant(
      tmp.file("black-pane"), {white_walls, green_wall, floor, lamp, dark_pane}, error);
  REQUIRE_MESSAGE(!black_pane.empty(), error);
  for (const Tier& tier : tiers()) {
    CAPTURE(tier.name);
    REQUIRE(tunables::apply_overrides("renderer.glass.through=1"));  // at the load
    Room white;
    if (!white.build(gpu.device, tmp.file("ddc"), tier.settings, white_pane)) {
      REQUIRE_MESSAGE(white.error == "unavailable", white.error);
      MESSAGE(tier.name << ": not on this device");
      continue;
    }
    Room dark;
    REQUIRE_MESSAGE(dark.build(gpu.device, tmp.file("ddc"), tier.settings, black_pane), dark.error);
    CapturedFrame seen;
    CapturedFrame own;
    REQUIRE_MESSAGE(white.shoot(seen), white.error);
    REQUIRE_MESSAGE(white.shoot(seen), white.error);
    REQUIRE_MESSAGE(dark.shoot(own), dark.error);
    REQUIRE_MESSAGE(dark.shoot(own), dark.error);
    if (!white.traced) {
      MESSAGE(tier.name << ": this device does not trace: the pane is opaque");
      continue;
    }
    // With the switch off after the load the white pane takes its whole diffuse back: the count
    // below is not empty for want of a difference it could find. What the through ray does bring
    // from the black room is the air along its 6 to 10 m (surface_seen's in-scatter), which the
    // black pane, passing nothing, has not: measured at 3 codes at most (2026-11-28, both tiers),
    // where a diffuse counted twice is the whole pane's, tens of codes.
    constexpr u32 k_air_codes = 3;
    REQUIRE(tunables::apply_overrides("renderer.glass.through=0"));
    CapturedFrame opaque;
    REQUIRE_MESSAGE(white.shoot(opaque), white.error);
    REQUIRE(tunables::apply_overrides("renderer.glass.through=1"));
    u32 pane = 0;
    u32 differ = 0;
    u32 opaque_differ = 0;
    u32 most = 0;
    u32 opaque_most = 0;
    for (u32 p = 0; p < seen.width * seen.height; ++p) {
      if (white.mesh_at(seen, p) != k_clear) continue;
      ++pane;
      const u32 d = channel_difference(&seen.color[u64{p} * 4], &own.color[u64{p} * 4]);
      most = d > most ? d : most;
      if (d > k_air_codes) ++differ;
      const u32 o = channel_difference(&opaque.color[u64{p} * 4], &own.color[u64{p} * 4]);
      opaque_most = o > opaque_most ? o : opaque_most;
      if (o > k_air_codes) ++opaque_differ;
    }
    MESSAGE(tier.name << ": black room, clear pane " << pane << " pixels, past " << k_air_codes
                      << " codes from its own shading " << differ << " (largest " << most
                      << "); with its diffuse back (the switch off) " << opaque_differ
                      << " (largest " << opaque_most << ")");
    REQUIRE(pane > 1000u);
    CHECK(differ == 0u);
    CHECK(opaque_differ * 2 > pane);
  }
}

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
    REQUIRE(tunables::apply_overrides("renderer.glass.through=1"));  // at the load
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
      // No ray queries: the pane draws what it drew (renderer.md, "Glass seen through").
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
    // The tinted pane (0.5) is a closed thin box, tinted at both faces: about a quarter of what
    // lies behind it comes through, blue, so less of the green.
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
  // The map alone; the map and the transmission texture; and (R235's review, finding 1) the factor
  // left at its default of 1 over the same map, whose B is 0: glass as the Khronos FlightHelmet's
  // lens is written. The pixel and the through ray's passed faces both take the factor times B.
  for (const u32 form : {0u, 1u, 2u}) {
    const bool texture = form == 1u;
    CAPTURE(form);
    std::string error;
    const char* names[] = {"exported-map", "exported-texture", "exported-metallic-1"};
    const std::string scene =
        write_exported_room(tmp.file(names[form]), texture, error, form == 2u ? 1.0f : 0.0f);
    REQUIRE_MESSAGE(!scene.empty(), error);
    for (const Tier& tier : tiers()) {
      CAPTURE(tier.name);
      Room room;
      REQUIRE(tunables::apply_overrides("renderer.glass.through=1"));  // at the load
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
      MESSAGE(tier.name << std::string(form == 1u   ? " (map and texture)"
                                       : form == 2u ? " (metallic factor 1 over the map)"
                                                    : " (map)")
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
    REQUIRE(tunables::apply_overrides("renderer.glass.through=1"));  // at the load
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

TEST_CASE("a pane not seen through: off by default, and on it is the pane a hand would paint") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const RestoreGlass restore;
  const test::TempDir tmp("renderer_glass_share");
  REQUIRE(tmp.ok());
  std::string error;
  const std::string painted_scene = write_painted_room(tmp.file("painted"), error);
  REQUIRE_MESSAGE(!painted_scene.empty(), error);
  for (const Tier& tier : tiers()) {
    CAPTURE(tier.name);
    // The default: no pane marked for either switch, and the early compile's key without the
    // share, so no pipeline carries the constant.
    tunables::Tunable* share = tunables::find("renderer.glass.share");
    REQUIRE(share != nullptr);
    std::string value;
    share->append_value(value);
    CHECK(value == "0");
    EarlyPipelines early_off;
    Room off_room;
    if (!off_room.build(gpu.device, tmp.file("ddc"), tier.settings, room_file("scene.json"),
                        &early_off)) {
      REQUIRE_MESSAGE(off_room.error == "unavailable", off_room.error);
      MESSAGE(tier.name << ": not on this device");
      continue;
    }
    CHECK_FALSE(off_room.scene.gives_transmitted_share());
    CHECK_FALSE(off_room.scene.has_transmitting_materials());
    CapturedFrame off;
    REQUIRE_MESSAGE(off_room.shoot(off), off_room.error);
    REQUIRE_MESSAGE(off_room.shoot(off), off_room.error);
    CHECK_FALSE(early_off.stats().key.pane_share);
    CHECK(early_off.stats().reason.find("pane_share") == std::string::npos);
    // The load reads it: turned on now, this scene draws what it drew.
    REQUIRE(set_glass(false, true));
    CapturedFrame later;
    REQUIRE_MESSAGE(off_room.shoot(later), off_room.error);
    CHECK(later.color == off.color);

    // On at the load.
    EarlyPipelines early_on;
    Room on_room;
    REQUIRE_MESSAGE(on_room.build(gpu.device, tmp.file("ddc"), tier.settings,
                                  room_file("scene.json"), &early_on),
                    on_room.error);
    CHECK(on_room.scene.gives_transmitted_share());
    CHECK_FALSE(on_room.scene.has_transmitting_materials());  // nothing is traced through
    CapturedFrame on;
    REQUIRE_MESSAGE(on_room.shoot(on), on_room.error);
    REQUIRE_MESSAGE(on_room.shoot(on), on_room.error);
    const EarlyPipelines::Stats stats = early_on.stats();
    CHECK((stats.taken || stats.mismatched > 0u));
    CHECK(stats.reason.find("pane_share") == std::string::npos);
    CHECK(stats.key.pane_share);
    CHECK_FALSE(stats.key.transmit);

    // The room painted by hand, with the switch off.
    REQUIRE(set_glass(false, false));
    Room painted_room;
    REQUIRE_MESSAGE(
        painted_room.build(gpu.device, tmp.file("ddc"), tier.settings, painted_scene),
        painted_room.error);
    CHECK_FALSE(painted_room.scene.gives_transmitted_share());
    CapturedFrame painted;
    REQUIRE_MESSAGE(painted_room.shoot(painted), painted_room.error);
    REQUIRE_MESSAGE(painted_room.shoot(painted), painted_room.error);
    CHECK(on.color == painted.color);

    // And it is a change: each pane's pixels are darker and none is lighter by more than a code's
    // rounding. With no bounce (the default) and no mirror before the panes, nothing else changes.
    const Counts c = count(on_room, on, off);
    u32 clear_darker = 0;
    u32 tinted_darker = 0;
    u32 lighter = 0;
    for (u32 p = 0; p < on.width * on.height; ++p) {
      const i32 mesh = on_room.mesh_at(on, p);
      if (mesh != k_clear && mesh != k_tinted) continue;
      const u8* a = &on.color[u64{p} * 4];
      const u8* b = &off.color[u64{p} * 4];
      if (a[1] < b[1]) ++(mesh == k_clear ? clear_darker : tinted_darker);
      if (a[1] > b[1] + 1) ++lighter;
    }
    MESSAGE(tier.name << ": clear pane " << c.clear << " pixels, darker in " << clear_darker
                      << "; tinted " << c.tinted << ", darker in " << tinted_darker
                      << "; lighter in " << lighter << "; changed elsewhere " << c.changed_other);
    REQUIRE(c.clear > 1000u);
    REQUIRE(c.tinted > 1000u);
    CHECK(clear_darker * 10 > c.clear * 9);
    CHECK(tinted_darker * 10 > c.tinted * 9);
    CHECK(lighter == 0u);
    CHECK(c.changed_other == 0u);
    CHECK(c.ids_moved == 0u);
  }
}

TEST_CASE("a pane not seen through: a metal and a scene without a pane draw what they drew") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const RestoreGlass restore;
  const test::TempDir tmp("renderer_glass_share_none");
  REQUIRE(tmp.ok());
  // Both panes a metal that states the same transmission: a metal passes nothing and has no
  // diffuse to give up, so its reflection keeps its colour (the black mirror R235's review mended).
  const std::string dielectric = ", \"metallicFactor\": 0,";
  const std::string metal = ", \"metallicFactor\": 1,";
  std::string error;
  const std::string metal_scene = write_room_variant(
      tmp.file("metal"),
      {Swap{"clear.gltf", k_clear_color + dielectric, k_clear_color + metal},
       Swap{"tinted.gltf", k_tinted_color + dielectric, k_tinted_color + metal}},
      error);
  REQUIRE_MESSAGE(!metal_scene.empty(), error);
  for (const Tier& tier : tiers()) {
    CAPTURE(tier.name);
    for (const bool street : {false, true}) {
      CAPTURE(street);
      const std::string scene = street ? street_file("scene.json") : metal_scene;
      REQUIRE(set_glass(false, false));
      Room off_room;
      if (!off_room.build(gpu.device, tmp.file("ddc"), tier.settings, scene)) {
        REQUIRE_MESSAGE(off_room.error == "unavailable", off_room.error);
        MESSAGE(tier.name << ": not on this device");
        continue;
      }
      CapturedFrame off;
      REQUIRE_MESSAGE(off_room.shoot(off), off_room.error);
      REQUIRE_MESSAGE(off_room.shoot(off), off_room.error);
      REQUIRE(set_glass(false, true));
      Room on_room;
      REQUIRE_MESSAGE(on_room.build(gpu.device, tmp.file("ddc"), tier.settings, scene),
                      on_room.error);
      // The metal's record states a transmission, so its scene carries the constant and draws the
      // same; the street states none, so its pipelines are the ones it had.
      CHECK(on_room.scene.gives_transmitted_share() == !street);
      CapturedFrame on;
      REQUIRE_MESSAGE(on_room.shoot(on), on_room.error);
      REQUIRE_MESSAGE(on_room.shoot(on), on_room.error);
      CHECK(on.color == off.color);
      if (street) continue;
      // The metal panes are in the picture, so the equality is about them.
      const Counts c = count(on_room, on, off);
      REQUIRE(c.clear > 1000u);
      REQUIRE(c.tinted > 1000u);
    }
  }
}

TEST_CASE("a pane not seen through: the through ray turned off leaves the share given up") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const RestoreGlass restore;
  const test::TempDir tmp("renderer_glass_share_both");
  REQUIRE(tmp.ok());
  for (const Tier& tier : tiers()) {
    CAPTURE(tier.name);
    REQUIRE(set_glass(false, true));
    Room share_room;
    if (!share_room.build(gpu.device, tmp.file("ddc"), tier.settings, room_file("scene.json"))) {
      REQUIRE_MESSAGE(share_room.error == "unavailable", share_room.error);
      MESSAGE(tier.name << ": not on this device");
      continue;
    }
    CapturedFrame share;
    REQUIRE_MESSAGE(share_room.shoot(share), share_room.error);
    REQUIRE_MESSAGE(share_room.shoot(share), share_room.error);
    REQUIRE(set_glass(true, true));
    Room both_room;
    REQUIRE_MESSAGE(
        both_room.build(gpu.device, tmp.file("ddc"), tier.settings, room_file("scene.json")),
        both_room.error);
    CHECK(both_room.scene.gives_transmitted_share());
    CHECK(both_room.scene.has_transmitting_materials());
    CapturedFrame both;
    REQUIRE_MESSAGE(both_room.shoot(both), both_room.error);
    REQUIRE_MESSAGE(both_room.shoot(both), both_room.error);
    if (both_room.traced) {
      // Traced through, the room's green is in the clear pane as it is without this switch.
      const u32 green_px = count_green(both_room, both, k_clear);
      const Counts c = count(both_room, both, share);
      MESSAGE(tier.name << ": both on, clear pane " << c.clear << " pixels, green in " << green_px);
      REQUIRE(c.clear > 1000u);
      CHECK(green_px * 5 > c.clear * 2);
    } else {
      MESSAGE(tier.name << ": this device does not trace: the pane gives up its share alone");
    }
    REQUIRE(set_glass(false, true));
    CapturedFrame after;
    REQUIRE_MESSAGE(both_room.shoot(after), both_room.error);
    REQUIRE_MESSAGE(both_room.shoot(after), both_room.error);
    CHECK(after.color == share.color);
  }
}

// The panes as the other rays find them. The eye's own pixels are the case above; here the pavement
// before the front is what is read, once made a mirror, whose reflection rays meet the panes, and
// once as it is under the bounce, whose rays meet them and light it. The pavement changes only by
// what those hits shade, so a hit that kept the whole diffuse fails the comparison with the room
// painted by hand.
TEST_CASE("a pane not seen through: a mirror's hit and a bounce's give up the same share") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const RestoreGlass restore;
  const RestoreBounce restore_bounce;
  const test::TempDir tmp("renderer_glass_share_hits");
  REQUIRE(tmp.ok());
  for (const bool mirror : {true, false}) {
    CAPTURE(mirror);
    const std::string way = mirror ? "mirror" : "bounce";
    const Swap metal{"pavement.gltf", "\"metallicFactor\": 0,",
                     mirror ? "\"metallicFactor\": 1," : "\"metallicFactor\": 0,"};
    const Swap smooth{"pavement.gltf", "\"roughnessFactor\": 0.9",
                      mirror ? "\"roughnessFactor\": 0.05" : "\"roughnessFactor\": 0.9"};
    std::string error;
    const std::string plain_scene =
        write_room_variant(tmp.file(way + "-plain"), {metal, smooth}, error);
    REQUIRE_MESSAGE(!plain_scene.empty(), error);
    const std::string painted_scene = write_room_variant(
        tmp.file(way + "-painted"),
        {metal, smooth, Swap{"clear.gltf", k_clear_color, "\"baseColorFactor\": [0, 0, 0, 1]"},
         Swap{"tinted.gltf", k_tinted_color, "\"baseColorFactor\": [0.275, 0.36, 0.45, 1]"}},
        error);
    REQUIRE_MESSAGE(!painted_scene.empty(), error);
    REQUIRE(tunables::apply_overrides(mirror ? "renderer.gi.mode=off" : "renderer.gi.mode=bounce"));
    // The bounce's cells fill over frames, two a shot.
    const u32 shots = mirror ? 2u : 8u;
    // The room with the switch off, with it on, and painted by hand with it off.
    CapturedFrame frames[3];
    for (u32 k = 0; k < 3; ++k) {
      CAPTURE(k);
      REQUIRE(set_glass(false, k == 1));
      Room room;
      if (!room.build(gpu.device, tmp.file("ddc"), RenderSettings{},
                      k == 2 ? painted_scene : plain_scene)) {
        REQUIRE_MESSAGE((k == 0 && room.error == "unavailable"), room.error);
        MESSAGE("skipped: the default settings are not on this device");
        return;
      }
      if (!room.traced) {
        MESSAGE("skipped: this device traces no reflection and no bounce");
        return;
      }
      REQUIRE((room.resolved.gi_mode == GiMode::Bounce) == !mirror);
      for (u32 s = 0; s < shots; ++s) REQUIRE_MESSAGE(room.shoot(frames[k]), room.error);
      if (k != 1) continue;
      u32 pavement = 0;
      u32 changed = 0;
      for (u32 p = 0; p < frames[1].width * frames[1].height; ++p) {
        if (room.mesh_at(frames[1], p) != k_pavement) continue;
        ++pavement;
        if (channel_difference(&frames[1].color[u64{p} * 4], &frames[0].color[u64{p} * 4]) != 0u)
          ++changed;
      }
      MESSAGE(way << ": pavement " << pavement << " pixels, changed by the panes' share in "
                  << changed);
      // Without this the equality below would say nothing of a hit.
      CHECK(changed > 1000u);
    }
    CHECK(frames[1].color == frames[2].color);
  }
}

TEST_CASE("a pane not seen through: the reference path tracer gives up the same share") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  if (!gpu.device.features().cluster_acceleration_structure || !gpu.device.features().ray_query) {
    MESSAGE("skipped: " << gpu.device.adapter().name << " cannot run the reference path tracer");
    return;
  }
  const RestoreGlass restore;
  const test::TempDir tmp("renderer_glass_share_reference");
  REQUIRE(tmp.ok());
  std::string error;
  const std::string painted_scene = write_painted_room(tmp.file("painted"), error);
  REQUIRE_MESSAGE(!painted_scene.empty(), error);
  RenderSettings rt;
  rt.raster = RasterMode::RayTrace;
  rt.shadows = ShadowMode::RayTraced;
  // The fixture off and on, and the hand-painted room off, one seed.
  ReferenceFrame shots[3];
  for (u32 k = 0; k < 3; ++k) {
    CAPTURE(k);
    REQUIRE(set_glass(false, k == 1));
    const std::string scene = k == 2 ? painted_scene : room_file("scene.json");
    Room room;
    if (!room.build(gpu.device, tmp.file("ddc"), rt, scene)) {
      // Only the first load may find the device wanting: the other two ask the same of it.
      REQUIRE_MESSAGE((k == 0 && room.error == "unavailable"), room.error);
      MESSAGE("skipped: traced primaries and shadows are not on this device");
      return;
    }
    // The device's features are checked above and this room is traced, so a refusal is a fault.
    std::string why;
    REQUIRE_MESSAGE(reference_available(room.resolved, gpu.device, &why), why);
    ReferenceRenderer reference;
    REQUIRE_MESSAGE(reference.create(gpu.device, room.scene, room.renderer, {}, &error), error);
    ReferenceSettings settings;
    settings.spp = 8;
    settings.batch = 8;
    settings.max_bounces = 2;
    settings.pixel_center = true;
    settings.seed = 11;
    settings.sky_time_s = k_morning_s;
    REQUIRE_MESSAGE(reference.render(room.camera, settings, shots[k], &error), error);
  }
  const bool as_painted = shots[1].hdr == shots[2].hdr;
  const bool as_before = shots[1].hdr == shots[0].hdr;
  CHECK(as_painted);
  CHECK_FALSE(as_before);
}

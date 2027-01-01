// A smooth surface reflects the scene (roadmap R71; docs/subsystems/renderer.md, "Reflections on
// smooth surfaces"; surface_reflect.slang). On the tree's own fixture, content/test-scenes/
// glass-street: two walls of glass at roughness 0.06 across a street, a red box behind the eye and
// outside its view, and beside the near wall a honed panel in the fade (0.15) and a rough one past
// it (0.45). Every promise is held by a count of pixels, never by a clock.
#include "test_device.h"

#include <domain/gfx/device.h>
#include <domain/gfx/display.h>
#include <domain/gfx/reflect_cut.h>
#include <domain/gfx/sky.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/image/png.h>
#include <foundation/io/vfs.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/camera_path.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/reference.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <string>

using namespace engine;
using namespace engine::renderer;

namespace {

// The scene file's meshes, in its order.
constexpr u32 k_glass = 0;
constexpr u32 k_fade = 1;
constexpr u32 k_rough = 2;
// The sky's epoch is midnight: the street is drawn at 10:00 (the fixture's README; the cost was
// flown at 14:00), the morning sun from the east on the red box's face towards the panes, which
// stand in their own shade.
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

// Puts the switches back whatever a case does.
struct RestoreReflect {
  ~RestoreReflect() {
    (void)tunables::apply_overrides("renderer.reflect.surfaces=1");
    (void)tunables::apply_overrides("renderer.reflect.shell_m=32");
    (void)tunables::apply_overrides("renderer.reflect.cut_m=0");
    (void)tunables::apply_overrides("renderer.reflect.glossy=0");
  }
};

std::string fixture_file(const std::string& name) {
  return test::data_path(ENGINE_SOURCE_DIR "/content/test-scenes/glass-street/" + name,
                         "content/test-scenes/glass-street/" + name);
}

// The tiers a reflection is counted on (R71's mend, finding 6): the default raster mode, and the
// traced primaries with traced shadows, which is what the owner judges by. A device without ray
// queries has no second tier, and says so.
struct Tier {
  std::string name;  // streamed as text: a const char* member prints as its address in doctest
  RenderSettings settings;
};
Vector<Tier> tiers(RenderSettings base = {}) {
  Vector<Tier> out;
  out.push_back(Tier{"default raster", base});
  RenderSettings rt = base;
  rt.raster = RasterMode::RayTrace;
  rt.shadows = ShadowMode::RayTraced;
  out.push_back(Tier{"--raster rt --shadows rt", rt});
  return out;
}

struct Street {
  SceneDesc desc;
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  ReferenceRenderer reference;
  Camera camera;
  std::string error;
  bool traced = false;  // the device traces, so the reflection exists here

  bool build(const gfx::Device& device, const std::string& ddc, RenderSettings settings,
             const std::string& scene_file = {}) {
    const std::string path = !scene_file.empty() ? scene_file : fixture_file("scene.json");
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

  // The mesh a pixel's cluster belongs to, or -1 for the sky.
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
    // Two frames, so the counts the second reads back are the first's.
    if (!renderer.render_offscreen(frame, &error)) return false;
    return renderer.capture(frame, channels, shot, &error);
  }
};

bool reflective(i32 mesh) {
  return mesh == static_cast<i32>(k_glass) || mesh == static_cast<i32>(k_fade);
}

}  // namespace

TEST_CASE("surface reflect: the panes reflect the red box behind the eye, and nothing else moves") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const RestoreReflect restore;
  const test::TempDir tmp("renderer_surface_reflect");
  REQUIRE(tmp.ok());
  for (const Tier& tier : tiers()) {
    CAPTURE(tier.name);
    Street street;
    if (!street.build(gpu.device, tmp.file("ddc"), tier.settings)) {
      REQUIRE_MESSAGE(street.error == "unavailable", street.error);
      MESSAGE(tier.name << ": not on this device");
      continue;
    }
    // The fixture's materials are what the case is about: the glass and the honed stone are under
    // the fade's end, the rough stone is not.
    CHECK(street.scene.has_reflective_materials());

    CapturedFrame off;
    CapturedFrame on;
    CapturedFrame again;
    REQUIRE(tunables::apply_overrides("renderer.reflect.surfaces=0"));
    REQUIRE_MESSAGE(street.shoot(off), street.error);
    CHECK(street.renderer.stats().surface_reflect_rays == 0);
    REQUIRE(tunables::apply_overrides("renderer.reflect.surfaces=1"));
    REQUIRE_MESSAGE(street.shoot(on), street.error);
    REQUIRE_MESSAGE(street.shoot(again), street.error);
    if (!street.traced) {
      // The second tier: no ray queries, so the surface draws what it drew (renderer.md).
      CHECK(on.color == off.color);
      CHECK(street.renderer.stats().surface_reflect_rays == 0);
      MESSAGE("this device does not trace: the panes keep the ambient, byte for byte");
      continue;
    }
    // With ENGINE_REFLECT_KEEP_CAPTURE set, the two pictures are left in the scratch directory.
    if (!test::detail::environment("ENGINE_REFLECT_KEEP_CAPTURE").empty()) {
      CaptureFiles files;
      std::string kept;
      write_capture(tmp.path(), "street-off", off, files, kept);
      write_capture(tmp.path(), "street-on", on, files, kept);
      tmp.keep();
    }
    const u32 pixels = on.width * on.height;
    u32 glass = 0;
    u32 red_in_glass = 0;
    u32 red_in_glass_off = 0;
    u32 changed = 0;
    u32 changed_elsewhere = 0;
    u32 changed_rough = 0;
    u32 ids_moved = 0;
    for (u32 p = 0; p < pixels; ++p) {
      for (u32 w = 0; w < k_id_words; ++w) {
        if (on.ids[u64{p} * k_id_words + w] != off.ids[u64{p} * k_id_words + w]) {
          ++ids_moved;
          break;
        }
      }
      const i32 mesh = street.mesh_at(on, p);
      const u8* a = &on.color[u64{p} * 4];
      const u8* b = &off.color[u64{p} * 4];
      const bool moved = a[0] != b[0] || a[1] != b[1] || a[2] != b[2];
      if (moved) {
        ++changed;
        if (!reflective(mesh)) ++changed_elsewhere;
        if (mesh == static_cast<i32>(k_rough)) ++changed_rough;
      }
      if (mesh == static_cast<i32>(k_glass)) {
        ++glass;
        // The box's red: red over green by six codes more than the same pixel without the ray,
        // and red over green by eight codes in the picture without it (which no pixel of glass is).
        if ((a[0] - a[1]) - (b[0] - b[1]) >= 6) ++red_in_glass;
        if (b[0] - b[1] >= 8) ++red_in_glass_off;
      }
    }
    const u32 rays = street.renderer.stats().surface_reflect_rays;
    MESSAGE(tier.name << ": glass pixels " << glass << ", red in them " << red_in_glass
                      << " (off: " << red_in_glass_off << "), changed " << changed << ", rays "
                      << rays << ", casters " << street.renderer.stats().shadow_casters);
    // The box stands outside the view and is in the panes.
    CHECK(red_in_glass > 100);
    CHECK(red_in_glass_off == 0);
    // Every pixel that changes is a surface under the threshold; the rough stone keeps its ambient.
    CHECK(changed > 0);
    CHECK(changed_elsewhere == 0);
    CHECK(changed_rough == 0);
    CHECK(ids_moved == 0);
    // The rays are counted: at least one a glass pixel (the glass's share is over the floor at
    // every angle), at most one a pixel.
    CHECK(rays >= glass);
    CHECK(rays <= pixels);
    // The same frame twice is the same bytes.
    CHECK(again.color == on.color);
  }
}

TEST_CASE("surface reflect: the eye's shell holds what no view holds") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const RestoreReflect restore;
  const test::TempDir tmp("renderer_surface_shell");
  REQUIRE(tmp.ok());
  // Without the lights' off-frustum volumes, which would hold the box as a caster where it stands
  // in the sun's sweep: what the shell adds is then alone in the difference.
  RenderSettings settings;
  settings.off_frustum_casters = false;
  for (const Tier& tier : tiers(settings)) {
    CAPTURE(tier.name);
    Street street;
    if (!street.build(gpu.device, tmp.file("ddc"), tier.settings)) {
      REQUIRE_MESSAGE(street.error == "unavailable", street.error);
      MESSAGE(tier.name << ": not on this device");
      continue;
    }
    if (!street.traced) {
      MESSAGE("skipped: this device does not trace");
      continue;
    }
    // The picture without the ray, then with it and the shell at 0 and at 32 m; and the diagnostic
    // (each traced pixel red where its ray met nothing, green where it met) at both.
    REQUIRE(tunables::apply_overrides("renderer.reflect.surfaces=0"));
    CapturedFrame off;
    REQUIRE_MESSAGE(street.shoot(off), street.error);
    struct Count {
      u32 red = 0;  // pane pixels the box's red reached: red over green by ten codes more than off
      u32 met = 0;
      u32 missed = 0;
      u32 casters = 0;
      u32 views = 0;
    };
    const auto count = [&](const char* shell) {
      Count c;
      REQUIRE(tunables::apply_overrides(shell));
      CapturedFrame shot;
      REQUIRE(tunables::apply_overrides("renderer.reflect.surfaces=1"));
      REQUIRE_MESSAGE(street.shoot(shot), street.error);
      REQUIRE_MESSAGE(street.shoot(shot), street.error);
      for (u32 p = 0; p < shot.width * shot.height; ++p) {
        if (street.mesh_at(shot, p) != static_cast<i32>(k_glass)) continue;
        const u8* a = &shot.color[u64{p} * 4];
        const u8* b = &off.color[u64{p} * 4];
        if ((a[0] - a[1]) - (b[0] - b[1]) >= 10) ++c.red;
      }
      c.casters = street.renderer.stats().shadow_casters;
      c.views = street.renderer.stats().surface_reflect_views;
      REQUIRE(tunables::apply_overrides("renderer.reflect.surfaces=3"));
      REQUIRE_MESSAGE(street.shoot(shot), street.error);
      for (u32 p = 0; p < shot.width * shot.height; ++p) {
        if (street.mesh_at(shot, p) != static_cast<i32>(k_glass)) continue;
        const u8* a = &shot.color[u64{p} * 4];
        if (a[1] == 255 && a[0] < 200) ++c.met;
        if (a[0] == 255 && a[1] < 200) ++c.missed;
      }
      return c;
    };
    const Count without = count("renderer.reflect.shell_m=0");
    const Count with = count("renderer.reflect.shell_m=32");
    MESSAGE(tier.name << ": panes reddened by the box " << without.red << " without the shell, "
                      << with.red << " with it; rays met " << without.met << " / missed "
                      << without.missed << " without, " << with.met << " / " << with.missed
                      << " with; casters " << without.casters << " / " << with.casters);
    CHECK(without.views == 0);
    CHECK(with.views == 1);
    // The box stands behind the eye, outside every view and every light's volume: without the
    // shell the rays that would meet it meet the west panes behind it (so the diagnostic's counts
    // of rays that met something do not move: the frame's cut holds the west panes, whose bounds
    // cross the frustum), with it they meet the box.
    CHECK(without.red == 0);
    CHECK(with.red > 300);
    CHECK(with.casters > without.casters);
    CHECK(with.met >= without.met);
  }
}
TEST_CASE("surface reflect: the mirror pixels agree with the reference path tracer") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const RestoreReflect restore;
  const test::TempDir tmp("renderer_surface_reference");
  REQUIRE(tmp.ok());
  RenderSettings settings;
  settings.shadows = ShadowMode::RayTraced;
  Street street;
  if (!street.build(gpu.device, tmp.file("ddc"), settings)) {
    MESSAGE("skipped: " << street.error);
    return;
  }
  std::string error;
  if (!reference_available(street.resolved, gpu.device, &error)) {
    MESSAGE("skipped: " << error);
    return;
  }
  REQUIRE_MESSAGE(street.reference.create(gpu.device, street.scene, street.renderer, {}, &error),
                  error);
  // The panes without the ray too, to say what the ray bought.
  CapturedFrame ambient_only;
  REQUIRE(tunables::apply_overrides("renderer.reflect.surfaces=0"));
  REQUIRE_MESSAGE(street.shoot(ambient_only), street.error);
  REQUIRE(tunables::apply_overrides("renderer.reflect.surfaces=1"));
  CapturedFrame shot;
  REQUIRE_MESSAGE(street.shoot(shot), street.error);
  // Two bounces: the pane, then what it reflects lit by the sun and once by the sky, which is what
  // the reflection's hit is shaded with (`shade_hit`). No jitter, as the agreement case has it.
  ReferenceSettings rs;
  rs.spp = 256;
  rs.batch = 32;
  rs.max_bounces = 2;
  rs.pixel_center = true;
  rs.sky_time_s = k_morning_s;
  ReferenceFrame reference;
  REQUIRE_MESSAGE(street.reference.render(street.camera, rs, reference, &error), error);
  REQUIRE(reference.width == shot.width);
  // The mean code value over the panes' pixels, each channel, the two pictures against each other.
  f64 sum_a[3] = {0, 0, 0};
  f64 sum_b[3] = {0, 0, 0};
  f64 abs_diff = 0.0;
  f64 abs_diff_off = 0.0;
  u32 n = 0;
  for (u32 p = 0; p < shot.width * shot.height; ++p) {
    if (street.mesh_at(shot, p) != static_cast<i32>(k_glass)) continue;
    for (u32 c = 0; c < 3; ++c) {
      const f64 a = shot.color[u64{p} * 4 + c];
      const f64 b = reference.color[u64{p} * 4 + c];
      sum_a[c] += a;
      sum_b[c] += b;
      abs_diff += std::fabs(a - b) / 3.0;
      abs_diff_off += std::fabs(static_cast<f64>(ambient_only.color[u64{p} * 4 + c]) - b) / 3.0;
    }
    ++n;
  }
  REQUIRE(n > 0);
  MESSAGE("panes: " << n << " pixels, mean codes resolve (" << sum_a[0] / n << ", " << sum_a[1] / n
                    << ", " << sum_a[2] / n << ") reference (" << sum_b[0] / n << ", "
                    << sum_b[1] / n << ", " << sum_b[2] / n << "), mean |difference| "
                    << abs_diff / n << " (without the ray " << abs_diff_off / n << ")");
  // The bounds are the measurement with room for driver noise and another card, not targets: on
  // the RTX 5090 (2026-11-26, the panes in their own shade at 10:00) the channel means were 4.8,
  // 5.9 and 6.8 codes apart, the resolve the brighter, and the mean difference 5.9 codes against
  // 10.2 without the ray. What is left is the hit's shading, not the ray: `shade_hit` lights what
  // the ray met with the sky's whole harmonics where the cache is off (as here), where the
  // reference sees the street's walls take part of that sky and adds the street's bounce; and the
  // 256 samples' noise. The ray itself is the reference's lobe at 0.06, well under a pixel wide.
  for (u32 c = 0; c < 3; ++c)
    CHECK(std::fabs(sum_a[c] - sum_b[c]) / n < 9.0);
  CHECK(abs_diff / n < 8.0);
  // And the ray brings the panes nearer the reference than the ambient did.
  CHECK(abs_diff < abs_diff_off);
}

namespace {

// **A street whose panes are smooth by their map** (R71's mend, finding 1): the fixture's scene
// and cubes copied into the case's scratch directory, the honed stone's slot given the rough
// stone's cube (so the panes are the scene's only candidate), and the glass written again as an
// imported curtain wall is authored: a roughness factor of 1 and a metallic-roughness map, with an
// optional normal map and occlusion map, each a 64 x 64 PNG the case writes. No binary asset is
// committed: the glTF is text and the images are made here.
struct PaneMaps {
  // The map's G (roughness) at texel (x, y); B (metallic) is 0, R (the occlusion map's, when it
  // is one) is `occlusion`.
  u8 (*roughness)(u32 x, u32 y) = nullptr;
  u8 occlusion = 255;
  bool occlusion_map = false;  // the same image as the occlusion map (its R)
  bool normal_map = false;     // a steep, slow tilt along u (`steep_normal`)
};

// Tilts the normal by up to 70 degrees about the v axis, once over the image: slow enough that the
// normal map's variance chain widens no roughness past the fade, steep enough that the mirror of
// the view dips under the pane's plane over part of it at the camera path's pose.
void steep_normal(u32 x, u8* rgba) {
  const f32 u = (static_cast<f32>(x) + 0.5f) / 64.0f;
  const f32 theta = 1.2217305f * std::sin(6.2831853f * u);
  rgba[0] = static_cast<u8>(std::lround((std::sin(theta) * 0.5f + 0.5f) * 255.0f));
  rgba[1] = 128;
  rgba[2] = static_cast<u8>(std::lround((std::cos(theta) * 0.5f + 0.5f) * 255.0f));
  rgba[3] = 255;
}

bool write_png64(const std::string& path, const Vector<u8>& rgba) {
  return image::write_png(path, 64, 64, 4, std::span<const u8>(rgba.data(), rgba.size())) ==
         io::Status::Ok;
}

// Writes the street into `dir` and returns its scene file, or "" with `error` set.
std::string write_textured_street(const std::string& dir, const PaneMaps& maps,
                                  std::string& error) {
  const auto copy = [&](const char* name, const char* as) {
    std::string bytes;
    if (io::read_file(fixture_file(name), bytes) != io::Status::Ok) return false;
    return io::write_file(dir + "/" + as, bytes) == io::Status::Ok;
  };
  if (io::make_directories(dir) != io::Status::Ok || !copy("scene.json", "scene.json") ||
      !copy("rough.gltf", "fade.gltf") || !copy("rough.gltf", "rough.gltf") ||
      !copy("red.gltf", "red.gltf") || !copy("pavement.gltf", "pavement.gltf") ||
      !copy("camera-path.json", "camera-path.json")) {
    error = "the fixture could not be copied into " + dir;
    return {};
  }
  std::string glass;
  if (io::read_file(fixture_file("glass.gltf"), glass) != io::Status::Ok) {
    error = "no glass.gltf";
    return {};
  }
  const size_t from = glass.find("\"materials\"");
  const size_t to = glass.find("\"buffers\"");
  if (from == std::string::npos || to == std::string::npos || to < from) {
    error = "glass.gltf has no materials block before its buffers";
    return {};
  }
  std::string material =
      "\"materials\": [{\"name\": \"curtain wall by its map\", \"pbrMetallicRoughness\": "
      "{\"baseColorFactor\": [0.04, 0.05, 0.06, 1], \"metallicFactor\": 1, \"roughnessFactor\": 1, "
      "\"metallicRoughnessTexture\": {\"index\": 0}}";
  if (maps.occlusion_map) material += ", \"occlusionTexture\": {\"index\": 0}";
  if (maps.normal_map) material += ", \"normalTexture\": {\"index\": 1}";
  material += "}],\n  \"textures\": [{\"source\": 0}";
  if (maps.normal_map) material += ", {\"source\": 1}";
  material += "],\n  \"images\": [{\"uri\": \"mr.png\"}";
  if (maps.normal_map) material += ", {\"uri\": \"normal.png\"}";
  material += "],\n  ";
  glass = glass.substr(0, from) + material + glass.substr(to);
  if (io::write_file(dir + "/glass.gltf", glass) != io::Status::Ok) {
    error = "glass.gltf not written";
    return {};
  }
  Vector<u8> mr(64 * 64 * 4);
  Vector<u8> normal(64 * 64 * 4);
  for (u32 y = 0; y < 64; ++y) {
    for (u32 x = 0; x < 64; ++x) {
      u8* t = &mr[(y * 64 + x) * 4];
      t[0] = maps.occlusion;
      t[1] = maps.roughness(x, y);
      t[2] = 0;
      t[3] = 255;
      steep_normal(x, &normal[(y * 64 + x) * 4]);
    }
  }
  if (!write_png64(dir + "/mr.png", mr) ||
      (maps.normal_map && !write_png64(dir + "/normal.png", normal))) {
    error = "a map's PNG not written";
    return {};
  }
  return dir + "/scene.json";
}

u8 smooth_map(u32, u32) { return 15; }                                 // 0.0588: curtain-wall glass
u8 rough_map(u32, u32) { return 204; }                                 // 0.8: a rough wall
u8 mullion_map(u32 x, u32) { return (x / 8u) % 2u == 0u ? 15 : 204; }  // panes between mullions
// 0.10 to 0.30 along u: through the fade's end, and the floor on the reflected share just before
// it.
u8 ramp_map(u32 x, u32) {
  return static_cast<u8>(
      std::lround((0.10f + 0.20f * (static_cast<f32>(x) + 0.5f) / 64.0f) * 255.0f));
}

// The street from `scene` on each tier: `body(street, tier)` once a tier that builds.
template <typename Body>
void each_tier(const Gpu& gpu, const test::TempDir& tmp, const std::string& scene, Body&& body) {
  for (const Tier& tier : tiers()) {
    CAPTURE(tier.name);
    Street street;
    if (!street.build(gpu.device, tmp.file("ddc"), tier.settings, scene)) {
      REQUIRE_MESSAGE(street.error == "unavailable", street.error);
      MESSAGE(tier.name << ": not on this device");
      continue;
    }
    body(street, tier);
  }
}

// A pixel of the diagnostic (`renderer.reflect.surfaces=3`): a traced pixel's share is driven past
// any exposure, red where its ray met nothing and green where it met.
bool diagnosed(const u8* a) { return (a[0] == 255 && a[1] < 200) || (a[1] == 255 && a[0] < 200); }

}  // namespace

TEST_CASE("surface reflect: a pane smooth by its map, under a factor of 1, reflects the box") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const RestoreReflect restore;
  const test::TempDir tmp("renderer_surface_map");
  REQUIRE(tmp.ok());
  // The map at 0.06 alone, and again as the occlusion map at 0 (finding 5): the occlusion darkens
  // what the ambient brings, not what the ray saw, so the box is in the panes either way.
  for (const bool occluded : {false, true}) {
    CAPTURE(occluded);
    PaneMaps maps;
    maps.roughness = smooth_map;
    maps.occlusion_map = occluded;
    maps.occlusion = occluded ? 0 : 255;
    std::string error;
    const std::string scene =
        write_textured_street(tmp.file(occluded ? "occluded" : "smooth"), maps, error);
    REQUIRE_MESSAGE(!scene.empty(), error);
    each_tier(gpu, tmp, scene, [&](Street& street, const Tier& tier) {
      CHECK(street.scene.has_reflective_materials());
      CapturedFrame off;
      CapturedFrame on;
      REQUIRE(tunables::apply_overrides("renderer.reflect.surfaces=0"));
      REQUIRE_MESSAGE(street.shoot(off), street.error);
      REQUIRE(tunables::apply_overrides("renderer.reflect.surfaces=1"));
      REQUIRE_MESSAGE(street.shoot(on), street.error);
      if (!street.traced) {
        CHECK(on.color == off.color);
        CHECK(street.renderer.stats().surface_reflect_rays == 0);
        return;
      }
      u32 glass = 0;
      u32 red_in_glass = 0;
      for (u32 p = 0; p < on.width * on.height; ++p) {
        if (street.mesh_at(on, p) != static_cast<i32>(k_glass)) continue;
        ++glass;
        const u8* a = &on.color[u64{p} * 4];
        const u8* b = &off.color[u64{p} * 4];
        if ((a[0] - a[1]) - (b[0] - b[1]) >= 6) ++red_in_glass;
      }
      const u32 rays = street.renderer.stats().surface_reflect_rays;
      MESSAGE(tier.name << std::string(occluded ? ", occluded" : "") << ": glass pixels " << glass
                        << ", red in them " << red_in_glass << ", rays " << rays);
      CHECK(red_in_glass > 100);
      CHECK(rays >= glass);
    });
  }
}

TEST_CASE(
    "surface reflect: a rough map under a factor of 1 leaves the scene on the plain resolve") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const RestoreReflect restore;
  const test::TempDir tmp("renderer_surface_rough_map");
  REQUIRE(tmp.ok());
  PaneMaps maps;
  maps.roughness = rough_map;
  std::string error;
  const std::string scene = write_textured_street(tmp.file("rough"), maps, error);
  REQUIRE_MESSAGE(!scene.empty(), error);
  each_tier(gpu, tmp, scene, [&](Street& street, const Tier& tier) {
    // The variant's flag: no material may reflect, so the resolve's family is made with
    // `k_scene_reflect` unset (the plain resolve) and no frame traces or carries the shell.
    CHECK_FALSE(street.scene.has_reflective_materials());
    CapturedFrame shot;
    REQUIRE_MESSAGE(street.shoot(shot), street.error);
    REQUIRE_MESSAGE(street.shoot(shot), street.error);
    MESSAGE(tier.name << ": rays " << street.renderer.stats().surface_reflect_rays);
    CHECK_FALSE(street.renderer.stats().surface_reflect);
    CHECK(street.renderer.stats().surface_reflect_rays == 0);
    CHECK(street.renderer.stats().surface_reflect_views == 0);
  });
}

TEST_CASE("surface reflect: a map of panes between rough mullions traces the panes' pixels only") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const RestoreReflect restore;
  const test::TempDir tmp("renderer_surface_mullions");
  REQUIRE(tmp.ok());
  PaneMaps maps;
  maps.roughness = mullion_map;
  std::string error;
  const std::string scene = write_textured_street(tmp.file("mullions"), maps, error);
  REQUIRE_MESSAGE(!scene.empty(), error);
  each_tier(gpu, tmp, scene, [&](Street& street, const Tier& tier) {
    // The map's least at its 32 x 32 level is the panes' 0.06, so the material flags.
    CHECK(street.scene.has_reflective_materials());
    if (!street.traced) return;
    REQUIRE(tunables::apply_overrides("renderer.reflect.surfaces=3"));
    CapturedFrame shot;
    REQUIRE_MESSAGE(street.shoot(shot), street.error);
    u32 glass = 0;
    u32 traced = 0;
    u32 traced_elsewhere = 0;
    for (u32 p = 0; p < shot.width * shot.height; ++p) {
      const bool is_glass = street.mesh_at(shot, p) == static_cast<i32>(k_glass);
      const bool lit = diagnosed(&shot.color[u64{p} * 4]);
      glass += is_glass ? 1u : 0u;
      traced += is_glass && lit ? 1u : 0u;
      traced_elsewhere += !is_glass && lit ? 1u : 0u;
    }
    const u32 rays = street.renderer.stats().surface_reflect_rays;
    MESSAGE(tier.name << ": glass pixels " << glass << ", traced " << traced << ", rays " << rays);
    // Per pixel: the panes' pixels trace and the mullions' do not (half the map each; the
    // filtered edge between them is the fade's), and the rays counted are the traced pixels.
    CHECK(traced > glass / 4);
    CHECK(traced < glass * 3 / 4);
    CHECK(traced_elsewhere == 0);
    CHECK(rays == traced);
  });
}

TEST_CASE(
    "surface reflect: no step where a mirror dips under its plane or the share meets its floor") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const RestoreReflect restore;
  const test::TempDir tmp("renderer_surface_edges");
  REQUIRE(tmp.ok());
  // A steep normal map on a smooth pane (finding 4, the first edge): a mirror direction under the
  // geometric plane is brought up to graze it, so every pixel of the pane traces — before the mend
  // the pixels whose mirror dipped dropped to the ambient, a speckle at grazing angles.
  {
    PaneMaps maps;
    maps.roughness = smooth_map;
    maps.normal_map = true;
    std::string error;
    const std::string scene = write_textured_street(tmp.file("steep"), maps, error);
    REQUIRE_MESSAGE(!scene.empty(), error);
    each_tier(gpu, tmp, scene, [&](Street& street, const Tier& tier) {
      if (!street.traced) return;
      REQUIRE(tunables::apply_overrides("renderer.reflect.surfaces=3"));
      CapturedFrame shot;
      REQUIRE_MESSAGE(street.shoot(shot), street.error);
      u32 glass = 0;
      u32 traced = 0;
      for (u32 p = 0; p < shot.width * shot.height; ++p) {
        if (street.mesh_at(shot, p) != static_cast<i32>(k_glass)) continue;
        ++glass;
        traced += diagnosed(&shot.color[u64{p} * 4]) ? 1u : 0u;
      }
      MESSAGE(tier.name << ", steep normals: glass pixels " << glass << ", traced " << traced
                        << ", rays " << street.renderer.stats().surface_reflect_rays);
      CHECK(glass > 0);
      CHECK(traced == glass);
      CHECK(street.renderer.stats().surface_reflect_rays == glass);
    });
  }
  // A ramp of roughness through the fade's end (the second edge): the floor on the reflected share
  // fades the ray's weight in over the floor instead of switching it, so a pair of neighbouring
  // pixels of the pane, one traced and one not, differ by at most 2 codes a channel.
  {
    PaneMaps maps;
    maps.roughness = ramp_map;
    std::string error;
    const std::string scene = write_textured_street(tmp.file("ramp"), maps, error);
    REQUIRE_MESSAGE(!scene.empty(), error);
    each_tier(gpu, tmp, scene, [&](Street& street, const Tier& tier) {
      if (!street.traced) return;
      REQUIRE(tunables::apply_overrides("renderer.reflect.surfaces=3"));
      CapturedFrame diagnostic;
      REQUIRE_MESSAGE(street.shoot(diagnostic), street.error);
      REQUIRE(tunables::apply_overrides("renderer.reflect.surfaces=1"));
      CapturedFrame shot;
      REQUIRE_MESSAGE(street.shoot(shot), street.error);
      const u32 w = shot.width;
      const u32 n = w * shot.height;
      u32 pairs = 0;
      i32 worst = 0;
      for (u32 p = 0; p < n; ++p) {
        if (street.mesh_at(shot, p) != static_cast<i32>(k_glass)) continue;
        const bool a = diagnosed(&diagnostic.color[u64{p} * 4]);
        for (const u32 q : {p + 1, p + w}) {
          if (q >= n || (q == p + 1 && q % w == 0)) continue;
          if (street.mesh_at(shot, q) != static_cast<i32>(k_glass)) continue;
          if (diagnosed(&diagnostic.color[u64{q} * 4]) == a) continue;
          ++pairs;
          for (u32 c = 0; c < 3; ++c) {
            const i32 d =
                std::abs(i32{shot.color[u64{p} * 4 + c]} - i32{shot.color[u64{q} * 4 + c]});
            worst = d > worst ? d : worst;
          }
        }
      }
      MESSAGE(tier.name << ", ramp: pairs across the threshold " << pairs << ", worst step "
                        << worst << " codes");
      CHECK(pairs > 0);
      CHECK(worst <= 2);
    });
  }
}

namespace {

// The street drawn as `Street::shoot` draws it, with the depth beside the ids.
bool shoot_with_depth(Street& street, CapturedFrame& shot) {
  FrameDesc frame;
  frame.camera = street.camera;
  frame.sky_time_s = k_morning_s;
  CaptureChannels channels;
  channels.ids = true;
  channels.depth = true;
  if (!street.renderer.render_offscreen(frame, &street.error)) return false;
  return street.renderer.capture(frame, channels, shot, &street.error);
}

// How far pixel `p`'s surface stands from the eye, metres, from its reversed-Z depth (no far
// plane: the depth is the near plane over the distance along the view's axis).
f32 eye_distance(const Street& street, const CapturedFrame& shot, u32 p) {
  const f32 half = std::tan(street.camera.fov_y * 0.5f);
  const f32 aspect = static_cast<f32>(shot.width) / static_cast<f32>(shot.height);
  const f32 px = static_cast<f32>(p % shot.width) + 0.5f;
  const f32 py = static_cast<f32>(p / shot.width) + 0.5f;
  const f32 x = (2.0f * px / static_cast<f32>(shot.width) - 1.0f) * half * aspect;
  const f32 y = (2.0f * py / static_cast<f32>(shot.height) - 1.0f) * half;
  return street.camera.znear / shot.depth[p] * std::sqrt(1.0f + x * x + y * y);
}

// The light an 8-bit code stands for, a code of rounding and dither either way of it held inside
// the codes there are.
f32 light_of(i32 code) {
  const i32 held = code < 0 ? 0 : (code > 255 ? 255 : code);
  return gfx::sdr_decode(static_cast<f32>(held) / 255.0f);
}

}  // namespace

// R253. The panes stand 8.5 to 22 m from the eye and the honed stone beyond them to 32 m, so a cut
// of 16 m has its whole ray, its fade (12 to 16 m) and its sky all in the one picture. The switch
// is read when the pipelines are made, so each distance is a renderer of its own.
TEST_CASE("surface reflect: past the cut no ray is traced, and the sky alone fades in before it") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const RestoreReflect restore;
  const test::TempDir tmp("renderer_surface_cut");
  REQUIRE(tmp.ok());
  constexpr u32 k_cut = 16;
  constexpr f32 k_margin = 0.05f;  // metres a distance read off the depth is held to
  for (const Tier& tier : tiers()) {
    CAPTURE(tier.name);
    // A street under a cut of `cut_m`: its picture and the rays it counted, and under the
    // diagnostic too where `marked` is given. False where the device has no such tier or does not
    // trace.
    const auto draw = [&](u32 cut_m, Street& street, CapturedFrame& shot, u32& rays,
                          CapturedFrame* marked) {
      CAPTURE(cut_m);
      REQUIRE(tunables::apply_overrides("renderer.reflect.cut_m=" + std::to_string(cut_m)));
      REQUIRE(tunables::apply_overrides("renderer.reflect.surfaces=1"));
      if (!street.build(gpu.device, tmp.file("ddc"), tier.settings)) {
        REQUIRE_MESSAGE(street.error == "unavailable", street.error);
        return false;
      }
      REQUIRE_MESSAGE(shoot_with_depth(street, shot), street.error);
      rays = street.renderer.stats().surface_reflect_rays;
      if (marked != nullptr) {
        REQUIRE(tunables::apply_overrides("renderer.reflect.surfaces=3"));
        REQUIRE_MESSAGE(shoot_with_depth(street, *marked), street.error);
      }
      return street.traced;
    };
    Street street;
    CapturedFrame full;
    u32 full_rays = 0;
    if (!draw(0u, street, full, full_rays, nullptr)) {
      MESSAGE(tier.name << ": not on this device, or it does not trace");
      continue;
    }
    // A cut past everything in the scene: the variant with the cut compiled in, and the same bytes.
    {
      Street beyond;
      CapturedFrame shot;
      u32 rays = 0;
      REQUIRE(draw(4000u, beyond, shot, rays, nullptr));
      CHECK(shot.color == full.color);
      CHECK(rays == full_rays);
    }
    // A cut nearer than everything smooth: no ray at all, every pane under the sky alone.
    CapturedFrame sky;
    {
      Street none;
      u32 rays = 0;
      REQUIRE(draw(1u, none, sky, rays, nullptr));
      CHECK(rays == 0);
      CHECK(sky.ids == full.ids);
    }
    Street within;
    CapturedFrame shot;
    CapturedFrame marked;
    u32 rays = 0;
    REQUIRE(draw(k_cut, within, shot, rays, &marked));
    CHECK(shot.ids == full.ids);

    // Pixels of nothing smooth that moved.
    u32 elsewhere = 0;
    // Nearer than the fade, and of them those that moved.
    u32 inside = 0;
    u32 inside_moved = 0;
    // From the cut on: those that are not the sky's picture, and those the sky alone draws
    // otherwise than the ray did.
    u32 past = 0;
    u32 past_not_sky = 0;
    u32 past_differs = 0;
    // In the fade, and of them those off its law.
    u32 band = 0;
    u32 band_off = 0;
    // Pixels a ray left, and of them those from the cut on.
    u32 traced = 0;
    u32 traced_past = 0;
    const u32 pixels = shot.width * shot.height;
    const f32 cut = static_cast<f32>(k_cut);
    const f32 fade_from = cut * (1.0f - gfx::k_reflect_cut_fade);
    for (u32 p = 0; p < pixels; ++p) {
      const u8* now = &shot.color[u64{p} * 4];
      const u8* whole = &full.color[u64{p} * 4];
      const u8* alone = &sky.color[u64{p} * 4];
      const auto same = [](const u8* a, const u8* b) {
        return a[0] == b[0] && a[1] == b[1] && a[2] == b[2];
      };
      if (!reflective(street.mesh_at(shot, p))) {
        elsewhere += same(now, whole) ? 0u : 1u;
        continue;
      }
      const f32 d = eye_distance(within, shot, p);
      if (diagnosed(&marked.color[u64{p} * 4])) {
        ++traced;
        if (d > cut + k_margin) ++traced_past;
      }
      if (d < fade_from - k_margin) {
        ++inside;
        inside_moved += same(now, whole) ? 0u : 1u;
      } else if (d > cut + k_margin) {
        ++past;
        past_not_sky += same(now, alone) ? 0u : 1u;
        past_differs += same(alone, whole) ? 0u : 1u;
      } else if (d > fade_from + k_margin && d < cut - k_margin) {
        // In linear light the pixel is the sky's picture and the ray's mixed by the CPU's weight,
        // each of the three known to a code of its rounding and dither. That it is so to the
        // band's end is why there is no line at the cut: the weight there is zero. The sky's
        // shoulder bends a light over its knee, so a pixel over it is not asked.
        const f32 w0 = gfx::reflect_cut_weight(d + k_margin, k_cut);
        const f32 w1 = gfx::reflect_cut_weight(d - k_margin, k_cut);
        bool off = false;
        bool asked = true;
        for (u32 c = 0; c < 3; ++c) {
          const i32 a = alone[c];
          const i32 b = whole[c];
          if (light_of(a) > gfx::k_sky_shoulder || light_of(b) > gfx::k_sky_shoulder) {
            asked = false;
            break;
          }
          const auto mix = [&](i32 code, f32 w) {
            return light_of(a + code) * (1.0f - w) + light_of(b + code) * w;
          };
          const f32 least = std::fmin(mix(-1, w0), mix(-1, w1));
          const f32 most = std::fmax(mix(1, w0), mix(1, w1));
          const i32 n = now[c];
          off = off || light_of(n + 1) < least || light_of(n - 1) > most;
        }
        if (asked) {
          ++band;
          band_off += off ? 1u : 0u;
        }
      }
    }
    MESSAGE(tier.name << ": rays " << full_rays << " with no cut, " << rays << " at 16 m; inside "
                      << inside << " (moved " << inside_moved << "), the fade " << band << " (off "
                      << band_off << "), past " << past << " (not the sky's " << past_not_sky
                      << ", differing from the ray's " << past_differs << ")");
    CHECK(elsewhere == 0);
    // Each part of the picture is there, so none of the counts below is empty.
    CHECK(inside > 1000);
    CHECK(band > 1000);
    CHECK(past > 1000);
    CHECK(past_differs > 0);
    CHECK(inside_moved == 0);
    CHECK(band_off == 0);
    CHECK(past_not_sky == 0);
    // The rays are removed, not only hidden: the frame counts the pixels that traced and no more.
    CHECK(rays < full_rays);
    CHECK(rays == traced);
    CHECK(traced_past == 0);
  }
}

// The band past the mirror (R456, `renderer.reflect.glossy`) has a trace of its own, and the cut is
// its cut too: under one of a metre the honed panel, 0.15, sends no ray, as the panes send none.
// With the band off the panel traces as well, by the mirror's own fade, which has always taken the
// cut: so the panel must first differ from what it is with the band off, or the band never drew it.
TEST_CASE("surface reflect: past the cut the glossy band traces no ray either") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const RestoreReflect restore;
  const test::TempDir tmp("renderer_surface_cut_glossy");
  REQUIRE(tmp.ok());
  REQUIRE(tunables::apply_overrides("renderer.reflect.surfaces=1"));
  for (const Tier& tier : tiers()) {
    CAPTURE(tier.name);
    u32 rays[3] = {};
    CapturedFrame shots[3];
    u32 band_moved = 0;
    bool drawn = true;
    // No cut, a cut of a metre, and no cut with the band off.
    for (u32 k = 0; k < 3 && drawn; ++k) {
      CAPTURE(k);
      REQUIRE(tunables::apply_overrides(k == 1 ? "renderer.reflect.cut_m=1"
                                               : "renderer.reflect.cut_m=0"));
      REQUIRE(tunables::apply_overrides(k == 2 ? "renderer.reflect.glossy=0"
                                               : "renderer.reflect.glossy=3"));
      Street street;
      if (!street.build(gpu.device, tmp.file("ddc"), tier.settings)) {
        REQUIRE_MESSAGE(street.error == "unavailable", street.error);
        drawn = false;
        break;
      }
      drawn = street.traced;
      if (!drawn) break;
      CapturedFrame& shot = shots[k];
      REQUIRE_MESSAGE(shoot_with_depth(street, shot), street.error);
      rays[k] = street.renderer.stats().surface_reflect_rays;
      // The panel stands in the picture and past the cut, or its sending no ray says nothing.
      u32 honed = 0;
      u32 near_cut = 0;
      for (u32 p = 0; p < shot.width * shot.height; ++p) {
        if (street.mesh_at(shot, p) != static_cast<i32>(k_fade)) continue;
        ++honed;
        if (eye_distance(street, shot, p) < 1.5f) ++near_cut;
        if (k != 2) continue;
        bool same = true;
        for (u32 c = 0; c < 3; ++c)
          same = same && shot.color[u64{p} * 4 + c] == shots[0].color[u64{p} * 4 + c];
        if (!same) ++band_moved;
      }
      REQUIRE(honed > 0);
      REQUIRE(near_cut == 0);
    }
    if (!drawn) {
      MESSAGE(tier.name << ": not on this device, or it does not trace");
      continue;
    }
    MESSAGE(tier.name << ": rays " << rays[0] << " with no cut, " << rays[1] << " at 1 m; the band "
                      << "moved " << band_moved << " honed pixels");
    REQUIRE(band_moved > 0);  // the band drew the panel, so its silence under the cut is the band's
    CHECK(rays[0] > 0);
    CHECK(rays[1] == 0);
  }
}

namespace {

// The fixture with its panes' reflectance declared: an index of refraction of 2, whose dielectric
// reflects (1/3)^2 of what meets it face on where the undeclared one reflects 0.04 (R234). Returns
// the scene file, or "" with `error` set.
std::string write_declared_street(const std::string& dir, std::string& error) {
  if (io::make_directories(dir) != io::Status::Ok) {
    error = "no directory " + dir;
    return {};
  }
  for (const char* name : {"scene.json", "glass.gltf", "fade.gltf", "rough.gltf", "red.gltf",
                           "pavement.gltf", "camera-path.json"}) {
    std::string bytes;
    if (io::read_file(fixture_file(name), bytes) != io::Status::Ok) {
      error = std::string("no ") + name;
      return {};
    }
    if (std::string(name) == "glass.gltf") {
      const std::string from = "\"name\": \"curtain-wall glass\",";
      const size_t at = bytes.find(from);
      if (at == std::string::npos) {
        error = "glass.gltf has no curtain-wall glass";
        return {};
      }
      bytes.insert(at + from.size(), " \"extensions\": {\"KHR_materials_ior\": {\"ior\": 2.0}},");
    }
    if (io::write_file(dir + "/" + name, bytes) != io::Status::Ok) {
      error = std::string("not written: ") + name;
      return {};
    }
  }
  return dir + "/scene.json";
}

}  // namespace

// R253: R234's declared reflectance and R71's ray on one surface. Every fixture until this one had
// the one or the other, so nothing said the ray's picture is weighed by the declared share, once.
TEST_CASE("surface reflect: a pane that declares its reflectance shows what its ray met by it") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const RestoreReflect restore;
  const test::TempDir tmp("renderer_surface_declared");
  REQUIRE(tmp.ok());
  std::string error;
  const std::string declared_scene = write_declared_street(tmp.file("declared"), error);
  REQUIRE_MESSAGE(!declared_scene.empty(), error);
  for (const Tier& tier : tiers()) {
    CAPTURE(tier.name);
    CapturedFrame off[2];
    CapturedFrame on[2];
    bool drawn = true;
    for (u32 declared = 0; declared < 2 && drawn; ++declared) {
      CAPTURE(declared);
      Street street;
      if (!street.build(gpu.device, tmp.file("ddc"), tier.settings,
                        declared == 1 ? declared_scene : std::string())) {
        REQUIRE_MESSAGE(street.error == "unavailable", street.error);
        drawn = false;
        break;
      }
      CHECK(street.scene.has_reflective_materials());
      CHECK(street.scene.has_specular_materials() == (declared == 1));
      REQUIRE(tunables::apply_overrides("renderer.reflect.surfaces=0"));
      REQUIRE_MESSAGE(street.shoot(off[declared]), street.error);
      REQUIRE(tunables::apply_overrides("renderer.reflect.surfaces=1"));
      REQUIRE_MESSAGE(street.shoot(on[declared]), street.error);
      drawn = street.traced;
      if (!drawn) break;
      u32 glass = 0;
      for (u32 p = 0; p < on[declared].width * on[declared].height; ++p)
        glass += street.mesh_at(on[declared], p) == static_cast<i32>(k_glass) ? 1u : 0u;
      CHECK(glass > 0);
      CHECK(street.renderer.stats().surface_reflect_rays >= glass);
    }
    if (!drawn) {
      MESSAGE(tier.name << ": not on this device, or it does not trace");
      continue;
    }
    REQUIRE(on[0].ids == on[1].ids);
    // What the ray brought in place of the ambient, in linear red over the pixels the red box is
    // in both ways: the one thing that differs between the two panes there is the share it is
    // weighed by, F0 a + b against 0.04 a + b (brdf.slang, `brdf_env_specular_of`), so the declared
    // pane's is the larger, and by less than the two F0s' ratio.
    f64 gain[2] = {0.0, 0.0};
    u32 box = 0;
    for (u32 p = 0; p < on[0].width * on[0].height; ++p) {
      bool red = true;
      for (u32 k = 0; k < 2; ++k) {
        const u8* a = &on[k].color[u64{p} * 4];
        const u8* b = &off[k].color[u64{p} * 4];
        red = red && (a[0] - a[1]) - (b[0] - b[1]) >= 6;
      }
      if (!red) continue;
      ++box;
      for (u32 k = 0; k < 2; ++k) {
        gain[k] += static_cast<f64>(light_of(on[k].color[u64{p} * 4])) -
                   static_cast<f64>(light_of(off[k].color[u64{p} * 4]));
      }
    }
    MESSAGE(tier.name << ": the box in " << box << " pixels of both, linear red gained "
                      << gain[0] << " undeclared, " << gain[1] << " declared");
    CHECK(box > 100);
    CHECK(gain[0] > 0.0);
    CHECK(gain[1] > gain[0]);
    CHECK(gain[1] < gain[0] * (1.0 / 9.0) / 0.04);
  }
}

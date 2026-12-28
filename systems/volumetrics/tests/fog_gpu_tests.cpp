// The water fog on a GPU (R466; docs/subsystems/volumetrics.md, "Water fog"), offscreen: the
// grounding page's visibility read back out of the picture, the light it sends out held to what it
// took from the beam, a valley filled and its ridge clear, and a scene that asks for none made with
// none of it. The scene is a valley of this file's own, a ground provider registered as any other
// is.

#include <core/json/json.h>
#include <core/memory/memory.h>
#include <domain/gfx/device.h>
#include <domain/gfx/resources.h>
#include <domain/gfx/shader_library.h>
#include <domain/scene_gen/scene_gen.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/lighting.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>
#include <systems/volumetrics/volumetrics.h>

#include <doctest/doctest.h>
#include <test_gpu_device.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <string>

using namespace engine;
using namespace engine::renderer;
using namespace engine::volumetrics;

namespace {

constexpr u32 k_width = 320;
constexpr u32 k_height = 180;
constexpr f32 k_fov_y = 60.0f * 3.14159265f / 180.0f;
constexpr f32 k_znear = 0.05f;

// fog_tests.cpp's valley: a floor 200 m wide at 0, sides to 120 m at 300 m from its middle.
f32 valley(f64 x) noexcept {
  return static_cast<f32>(std::min(0.6 * std::max(std::fabs(x) - 100.0, 0.0), 120.0));
}
f32 valley_height(const void*, f32 x, f32) noexcept { return valley(static_cast<f64>(x)); }
f32 valley_height_mm(const void*, f64, i64 x, i64) noexcept {
  return valley(static_cast<f64>(x) * 0.001);
}
f32 valley_surface_mm(const void*, i64 x, i64) noexcept {
  return valley(static_cast<f64>(x) * 0.001);
}
constexpr scene_gen::GroundOps k_valley_ops{.destroy = nullptr,
                                            .height = &valley_height,
                                            .floor = nullptr,
                                            .grid = nullptr,
                                            .evaluate = nullptr,
                                            .travel_m = nullptr,
                                            .wind = nullptr,
                                            .transport = nullptr,
                                            .make_rings = nullptr,
                                            .open_tiles = nullptr,
                                            .record = nullptr,
                                            .height_mm = &valley_height_mm,
                                            .surface_mm = &valley_surface_mm,
                                            .floor_mm = &valley_surface_mm,
                                            .tile_source = nullptr,
                                            .masks = nullptr};
bool valley_make(const scene::Terrain&, const scene_gen::Context&, scene_gen::GroundProvider& out,
                 std::string*) {
  out = scene_gen::GroundProvider(&k_valley_ops, nullptr);
  return true;
}
constexpr scene_gen::GroundProviderDesc k_valley_provider{
    .name = "fog_valley_probe", .make = &valley_make, .flags = 0};
const scene_gen::Registrar k_valley_registrar{k_valley_provider};

constexpr const char* k_scene = R"({
  "format": "engine.scene.v1",
  "name": "fog-valley-test",
  "terrain": {"provider": "fog_valley_probe", "size": 257, "extent": 512}
})";

struct Rig {
  SceneData data;
  gfx::Device device;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  std::string error;
  std::string skipped;  // why this machine draws none of it

  bool build() {
    const test::TempDir tmp("volumetrics_fog");
    const std::string path = tmp.file("valley.json");
    {
      std::ofstream file(path, std::ios::binary);
      file << k_scene;
    }
    SceneDesc desc;
    if (!read_scene_file(path, desc, error)) return false;
    desc.ddc = tmp.file("ddc");
    desc.cache = false;
    // Before the device, which holds the machine's GPU lock while it is open.
    if (!load_scene(desc, data, error)) return false;
    if (!test::open_device(device, error)) {
      skipped = "no Vulkan device: " + error;
      return false;
    }
    if (!device.features().buffer_int64_atomics) {
      skipped = std::string(device.adapter().name) + " has no 64-bit buffer atomics";
      return false;
    }
    RenderSettings settings;
    settings.shadows = ShadowMode::Off;
    settings.lights = false;
    resolve_settings(settings, device.features(), &data, resolved);
    if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
      error = "unavailable";
      return false;
    }
    if (!scene.create(device, data, resolved, &error)) return false;
    SceneRenderer::Desc rd;
    rd.width = k_width;
    rd.height = k_height;
    rd.display = gfx::DisplayEncoding::Linear;
    rd.color_format = gfx::Format::R16G16B16A16Sfloat;
    return renderer.create(device, scene, resolved, rd, &error);
  }
};

struct Sight {
  Vec3 eye;
  Vec3 target;
};

FrameDesc frame_of(const Sight& v) {
  FrameDesc frame;
  frame.camera.position = absolute(WorldPos::origin(), v.eye);
  frame.camera.target = absolute(WorldPos::origin(), v.target);
  frame.camera.fov_y = k_fov_y;
  frame.camera.znear = k_znear;
  return frame;
}

bool shoot(Rig& rig, const Sight& v, CapturedFrame& out) {
  CaptureChannels channels;
  channels.color = false;
  channels.light = true;
  channels.depth = true;
  return rig.renderer.capture(frame_of(v), channels, out, &rig.error);
}

// One picture through a pass made for it and gone after it.
bool shoot_fog(Rig& rig, const Sight& v, const MediumDesc& desc, CapturedFrame& out,
               MediumStats* stats = nullptr) {
  MediumPass pass;
  if (!pass.create(rig.device, rig.renderer, rig.data, desc, {}, &rig.error)) return false;
  const bool ok = shoot(rig, v, out);
  if (stats != nullptr) *stats = pass.stats();
  return ok;
}

// A pixel's surface: its distance along its own ray and its height, from the reversed depth
// (`znear` over the depth in front of the eye).
struct Surface {
  f64 distance = 0.0;
  f64 height = 0.0;
};
Surface surface_at(const CapturedFrame& f, const Sight& v, u32 x, u32 y) {
  const f64 depth = static_cast<f64>(f.depth[y * f.width + x]);
  const f64 t = std::tan(0.5 * static_cast<f64>(k_fov_y));
  const f64 sx = ((x + 0.5) / f.width * 2.0 - 1.0) * t * f.width / f.height;
  const f64 sy = (1.0 - (y + 0.5) / f.height * 2.0) * t;
  const Vec3 ahead = normalize(v.target - v.eye);
  const f64 up_y =
      std::sqrt(std::max(1.0 - static_cast<f64>(ahead.y) * static_cast<f64>(ahead.y), 0.0));
  const f64 forward = static_cast<f64>(k_znear) / depth;
  Surface s;
  s.distance = forward * std::sqrt(1.0 + sx * sx + sy * sy);
  // The view's right is level and its up leans by the pitch.
  s.height = static_cast<f64>(v.eye.y) + forward * (static_cast<f64>(ahead.y) + sy * up_y);
  return s;
}

// The share of the bare picture's green a pixel keeps, the fog adding no light of its own; under
// nought for a pixel too dark to read one from.
f64 kept(const CapturedFrame& bare, const CapturedFrame& fogged, u32 x, u32 y) {
  const u32 i = (y * bare.width + x) * 3 + 1;
  const f64 was = static_cast<f64>(bare.light[i]);
  return was > 0.01 ? static_cast<f64>(fogged.light[i]) / was : -1.0;
}

// The fog alone, taking light out and sending none back, so a pixel's ratio is its transmittance.
MediumDesc black_fog(f32 water_g_m3) {
  MediumDesc desc;
  desc.dust = false;
  desc.plumes = false;
  desc.fog = true;
  desc.fog_water_g_m3 = water_g_m3;
  desc.fog_albedo = 0.0f;
  return desc;
}

}  // namespace

TEST_CASE("volumetrics fog: the picture's visibility is the grounding page's at its densities") {
  Rig rig;
  const bool built = rig.build();
  if (!rig.skipped.empty()) {
    MESSAGE("skipped: " << rig.skipped);
    return;
  }
  REQUIRE_MESSAGE(built, rig.error);
  // From the valley's floor at its side, in a fog far deeper than the valley.
  const Sight view{Vec3{0.0f, 2.0f, 0.0f}, Vec3{100.0f, 25.0f, 0.0f}};
  CapturedFrame bare;
  REQUIRE_MESSAGE(shoot(rig, view, bare), rig.error);
  const struct {
    f32 water_g_m3;
    f64 visibility_m;
  } rows[] = {{0.05f, 365.0}, {0.1f, 183.0}};
  for (const auto& row : rows) {
    MediumDesc desc = black_fog(row.water_g_m3);
    desc.fog_depth_m = 5000.0f;
    CapturedFrame fogged;
    MediumStats stats;
    REQUIRE_MESSAGE(shoot_fog(rig, view, desc, fogged, &stats), rig.error);
    CHECK(std::fabs(static_cast<f64>(stats.visibility_m) - row.visibility_m) < 1.0);
    REQUIRE(fogged.depth == bare.depth);
    u32 read = 0;
    f64 least = 1.0e30, most = 0.0;
    for (u32 y = 0; y < k_height; ++y) {
      for (u32 x = 0; x < k_width; ++x) {
        if (!(bare.depth[y * k_width + x] > 0.0f)) continue;
        const Surface s = surface_at(bare, view, x, y);
        const f64 t = kept(bare, fogged, x, y);
        if (s.distance < 60.0 || s.distance > 250.0 || t <= 0.0) continue;
        // The froxels begin at `near_m`: the air before it holds nothing.
        const f64 sigma = -std::log(t) / (s.distance - static_cast<f64>(stats.near_m));
        const f64 seen = 3.912 / sigma;
        least = std::min(least, seen);
        most = std::max(most, seen);
        ++read;
      }
    }
    MESSAGE(row.water_g_m3 << " g/m^3: " << read << " pixels see " << least << " to " << most
                           << " m, the page says " << row.visibility_m);
    CHECK(read >= 5000u);
    // The column is linear between slice boundaries an eighth of the distance apart, which keeps
    // up to (sigma l)^2 / 8 too much of the light: 1.2% of the visibility at the denser row's
    // farthest pixel, and the rest is the halves the light is stored in.
    CHECK(least > row.visibility_m * 0.98);
    CHECK(most < row.visibility_m * 1.03);
  }
}

// volumetrics.md, "Water fog", "The light": at an albedo of 1, the light a ray gains from the fog
// is the sky's ambient and the sun that reached the air it crosses, sent on by `fog_phase`, and no
// more. With `phase_g` 0 that light leaves the same every way, so one pixel says what the whole
// sphere gets: the bound itself.
TEST_CASE("volumetrics fog: it sends out no more of the sun than it took from the beam") {
  Rig rig;
  const bool built = rig.build();
  if (!rig.skipped.empty()) {
    MESSAGE("skipped: " << rig.skipped);
    return;
  }
  REQUIRE_MESSAGE(built, rig.error);
  constexpr f64 k_sphere = 12.566370614359172;
  // Level along the valley's floor, which is flat for as far as it is read.
  const Sight view{Vec3{0.0f, 2.0f, 0.0f}, Vec3{0.0f, 2.0f, 100.0f}};
  CapturedFrame bare;
  REQUIRE_MESSAGE(shoot(rig, view, bare), rig.error);
  const LightingOptions sun{};  // the stand-in's, which the rig's settings leave as it is
  const f64 ambient = 0.35 * static_cast<f64>(k_sky.y);
  const struct {
    f32 depth_m;
    f32 height_m;
    f32 phase_g;
  } rows[] = {{0.0f, 15.0f, 0.0f}, {60.0f, 5.0f, 0.0f}, {0.0f, 15.0f, 0.86f}};
  for (const auto& row : rows) {
    MediumDesc desc = black_fog(0.05f);
    desc.fog_depth_m = row.depth_m;
    desc.fog_height_m = row.height_m;
    desc.fog_phase_g = row.phase_g;
    CapturedFrame black;
    REQUIRE_MESSAGE(shoot_fog(rig, view, desc, black), rig.error);
    desc.fog_albedo = 1.0f;
    CapturedFrame lit;
    REQUIRE_MESSAGE(shoot_fog(rig, view, desc, lit), rig.error);
    const f64 sigma =
        static_cast<f64>(fog_extinction_per_m(desc.fog_water_g_m3, desc.fog_droplet_um));
    // The share of the sun left at a height over the floor, by the layer's own closed form.
    const auto beam = [&](f64 y) {
      const f64 over = y - static_cast<f64>(row.depth_m);
      const f64 height = static_cast<f64>(row.height_m);
      const f64 above = over <= 0.0 ? height - over : height * std::exp(-over / height);
      return std::exp(-sigma * above / static_cast<f64>(sun.sun.y));
    };
    f64 got = 0.0, want = 0.0;
    u32 read = 0;
    // The middle columns, whose rays all but lie in the plane of the view's axis.
    for (u32 y = 0; y < k_height; ++y) {
      for (u32 x = k_width / 2 - 16; x < k_width / 2 + 16; ++x) {
        if (!(bare.depth[y * k_width + x] > 0.0f)) continue;
        const Surface s = surface_at(bare, view, x, y);
        const f64 t = kept(bare, black, x, y);
        if (s.distance < 30.0 || s.distance > 100.0 || t <= 0.0) continue;
        const u32 i = (y * k_width + x) * 3 + 1;
        const f64 gained = static_cast<f64>(lit.light[i]) - static_cast<f64>(black.light[i]);
        // The ray falls from the eye's 2 m to the floor, and is taken at its middle.
        const f64 fall = (s.height - 2.0) / s.distance;
        const f64 mu = static_cast<f64>(sun.sun.y) * fall +
                       static_cast<f64>(sun.sun.z) * std::sqrt(1.0 - fall * fall);
        got += gained / (1.0 - t) - ambient;
        want += static_cast<f64>(sun.sun_intensity) * beam(1.0) *
                static_cast<f64>(fog_phase(static_cast<f32>(mu), row.phase_g, k_dust_multiple));
        ++read;
      }
    }
    REQUIRE(read >= 150u);
    got /= read;
    want /= read;
    MESSAGE("depth " << row.depth_m << " m, g " << row.phase_g << ": " << read << " pixels gain "
                     << got << " of the sun where the function says " << want);
    // The beam differs by under 3% between the floor and the eye, half of it either way; the rest
    // is the halves the light is stored in, averaged over the pixels, and the froxels' columns. The
    // share added to the beam and not taken out of it, dimmed by a quarter of the depth, would be
    // 40% over in the first row and 67% in the second.
    CHECK(std::fabs(got / want - 1.0) < 0.05);
    if (row.phase_g == 0.0f) {
      CHECK(got * k_sphere <= beam(2.0) * 1.05);
    }
  }
}

TEST_CASE("volumetrics fog: a pooled fog fills the valley and leaves the far ridge clear") {
  Rig rig;
  const bool built = rig.build();
  if (!rig.skipped.empty()) {
    MESSAGE("skipped: " << rig.skipped);
    return;
  }
  REQUIRE_MESSAGE(built, rig.error);
  // From 10 m over one ridge, across the valley at the other.
  const Sight view{Vec3{-320.0f, 130.0f, 0.0f}, Vec3{0.0f, 60.0f, 0.0f}};
  CapturedFrame bare;
  REQUIRE_MESSAGE(shoot(rig, view, bare), rig.error);
  MediumDesc desc = black_fog(0.2f);
  desc.fog_depth_m = 40.0f;
  desc.fog_height_m = 5.0f;
  struct Share {
    u32 pixels = 0;
    f64 least = 1.0e30, most = 0.0;
    void add(f64 t) {
      ++pixels;
      least = std::min(least, t);
      most = std::max(most, t);
    }
  };
  const auto shares = [&](f32 pool, Share& floor_share, Share& ridge_share) {
    desc.fog_pool = pool;
    CapturedFrame fogged;
    REQUIRE_MESSAGE(shoot_fog(rig, view, desc, fogged), rig.error);
    for (u32 y = 0; y < k_height; ++y) {
      for (u32 x = 0; x < k_width; ++x) {
        if (!(bare.depth[y * k_width + x] > 0.0f)) continue;
        const Surface s = surface_at(bare, view, x, y);
        const f64 t = kept(bare, fogged, x, y);
        if (t < 0.0 || s.distance < 150.0) continue;
        if (s.height < 15.0) floor_share.add(t);
        if (s.height > 105.0 && s.height < 119.0) ridge_share.add(t);
      }
    }
  };
  Share floor_level, ridge_level, floor_laid, ridge_laid;
  shares(1.0f, floor_level, ridge_level);
  shares(0.0f, floor_laid, ridge_laid);
  MESSAGE("pooled: " << floor_level.pixels << " floor pixels keep at most " << floor_level.most
                     << ", " << ridge_level.pixels << " ridge pixels at least " << ridge_level.least
                     << "; laid along the ground the ridge keeps at most " << ridge_laid.most);
  REQUIRE(floor_level.pixels >= 3000u);
  REQUIRE(ridge_level.pixels >= 500u);
  CHECK(floor_level.most < 0.2);
  CHECK(ridge_level.least > 0.97);
  // The other arm: the same fog laid along the ground covers the ridge it stands on.
  CHECK(ridge_laid.most < 0.2);
}

TEST_CASE(
    "volumetrics fog: a scene that asks for none is made with none of it, and one that asks "
    "is the same bytes twice") {
  Rig rig;
  const bool built = rig.build();
  if (!rig.skipped.empty()) {
    MESSAGE("skipped: " << rig.skipped);
    return;
  }
  REQUIRE_MESSAGE(built, rig.error);
  const Sight view{Vec3{0.0f, 2.0f, 0.0f}, Vec3{100.0f, 25.0f, 0.0f}};
  CapturedFrame bare;
  REQUIRE_MESSAGE(shoot(rig, view, bare), rig.error);

  // The block as a scene writes it: naming nothing, and naming a fog of no water.
  const auto read = [&](const char* text) {
    JsonValue json;
    REQUIRE(parse_json(text, json).ok);
    MediumDesc desc;
    bool present = false;
    REQUIRE_MESSAGE(read_medium(json, desc, present, &rig.error), rig.error);
    return desc;
  };
  // What the library says of a module it has loaded, "file" from the build's own or "embedded" (a
  // packaged run, which has no manifest); empty for one never loaded.
  const auto loaded_from = [&](const char* name) {
    std::string said;
    rig.renderer.shaders().describe(said);
    said.insert(0, "\n");  // a line a module, its name first
    const std::string start = "\n" + std::string(name) + " (";
    const usize at = said.find(start);
    if (at == std::string::npos) return std::string();
    const usize from = at + start.size();
    return said.substr(from, said.find(')', from) - from);
  };
  CapturedFrame dusty;
  CapturedFrame waterless;
  {
    MediumPass pass;
    const u64 buffers = gfx::buffers_created_on_thread();
    REQUIRE_MESSAGE(pass.create(rig.device, rig.renderer, rig.data, read("{}"), {}, &rig.error),
                    rig.error);
    CHECK(gfx::buffers_created_on_thread() == buffers);  // no ground map
    // Nor its shader. (`get` would load it: the build's manifest names every module.)
    CHECK(loaded_from("medium_fog").empty());
    CHECK_FALSE(loaded_from("medium").empty());
    REQUIRE_MESSAGE(shoot(rig, view, dusty), rig.error);
    CHECK_FALSE(pass.stats().fog_shader);
    CHECK(pass.stats().fog_extinction_per_m == 0.0f);
  }
  REQUIRE_MESSAGE(shoot_fog(rig, view, read(R"({"fog":{"water_g_m3":0}})"), waterless), rig.error);
  CHECK(waterless.light == dusty.light);
  CHECK(dusty.light != bare.light);

  // A fog that asks for everything, over a dust that follows the ground: drawn, the same twice, and
  // no allocation once its buffers are made.
  {
    MediumPass pass;
    const MediumDesc desc = read(
        R"({"dust":{"pool":1,"scale":5},
            "fog":{"water_g_m3":0.1,"depth_m":20,"pool":0.5,"noise":0.7,"noise_m":40}})");
    REQUIRE_MESSAGE(pass.create(rig.device, rig.renderer, rig.data, desc, {}, &rig.error),
                    rig.error);
    CapturedFrame first;
    CapturedFrame second;
    REQUIRE_MESSAGE(shoot(rig, view, first), rig.error);
    REQUIRE_MESSAGE(shoot(rig, view, second), rig.error);
    CHECK(first.light == second.light);
    CHECK(first.light != dusty.light);
    CHECK(pass.stats().fog_shader);
    // The other arm of the check above: loaded now.
    CHECK_FALSE(loaded_from("medium_fog").empty());
    MESSAGE("the fog's module drawn is the " << loaded_from("medium_fog") << " one");
    CHECK(pass.stats().fog_extinction_per_m > 0.0f);
    u32 broken = 0;
    for (const f32 v : first.light)
      broken += std::isfinite(v) && v >= 0.0f ? 0u : 1u;
    CHECK(broken == 0u);
    const FrameDesc frame = frame_of(view);
    for (u32 f = 0; f < 3; ++f)
      REQUIRE_MESSAGE(rig.renderer.render_offscreen(frame, &rig.error), rig.error);
    const u64 allocations = mem::allocations_on_thread();
    const u64 buffers = gfx::buffers_created_on_thread();
    for (u32 f = 0; f < 4; ++f) {
      rig.renderer.begin_frame();
      REQUIRE_MESSAGE(rig.renderer.submit_frame(frame, &rig.error) != 0, rig.error);
    }
    CHECK(gfx::buffers_created_on_thread() == buffers);
    CHECK(mem::allocations_on_thread() == allocations);
    rig.renderer.wait_idle();
  }
  CapturedFrame after;
  REQUIRE_MESSAGE(shoot(rig, view, after), rig.error);
  CHECK(after.light == bare.light);
}

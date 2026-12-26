// The resolve by pixel class (roadmap R151; docs/subsystems/renderer.md, "The resolve by pixel
// class"). Under `renderer.resolve.classes` a classify pass writes each pixel's class as depth and
// the resolve is drawn once per class, depth-equal. What must hold, and is held here: the picture
// and every capture channel are the bytes the one draw draws; every pixel of the target is given
// exactly one class; every class a pixel holds is drawn (a class left out leaves its pixels the
// clear, and the picture says so); and a renderer made with the split off builds none of it.

#include "test_device.h"

#include <core/containers/vector.h>
#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/gfx/device.h>
#include <domain/gfx/pipeline_batch.h>
#include <domain/gfx/resolve_classes.h>
#include <domain/scene_gen/scene_gen.h>
#include <foundation/image/png.h>
#include <foundation/io/vfs.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/frame_pass.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr u32 k_width = 320;
constexpr u32 k_height = 180;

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

// A tunable set for the length of a scope: `renderer.resolve.classes` is read when a renderer's
// pipelines are made, and again every frame.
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

// Hills from the renderer's own heightfield, under the stand-in sky or a physical one.
SceneDesc hills(bool sky) {
  SceneDesc desc;
  desc.meshes.push_back("");
  desc.heightfield_grid = 65;
  desc.cache = false;
  if (sky) {
    scene::Sky entry;
    entry.latitude_deg = 31.1f;
    entry.day_of_year = 100.0f;
    entry.turbidity = 1.6f;
    desc.sky = entry;
  }
  return desc;
}

struct Rig {
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  std::string error;

  bool build(const gfx::Device& device, bool sky, ShadowMode shadows) {
    if (!load_scene(hills(sky), data, error)) return false;
    RenderSettings settings;
    settings.shadows = shadows;
    resolve_settings(settings, device.features(), &data, resolved);
    if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
      error = "unavailable";
      return false;
    }
    if (!scene.create(device, data, resolved, &error)) return false;
    SceneRenderer::Desc rd;
    rd.width = k_width;
    rd.height = k_height;
    return renderer.create(device, scene, resolved, rd, &error);
  }
};

// Low over the hills towards the horizon, so the frame has ground and an uncovered sky.
FrameDesc looking() {
  FrameDesc frame;
  const Vec3 eye{0.0f, 3.0f, 0.0f};
  const Vec3 towards = normalize(Vec3{0.35f, -0.12f, -1.0f});
  frame.camera.position = absolute(WorldPos::origin(), eye);
  frame.camera.target = absolute(WorldPos::origin(), eye + towards * 100.0f);
  frame.camera.fov_y = 60.0f * 3.14159265f / 180.0f;
  frame.camera.znear = 0.05f;
  frame.dt_s = 1.0 / 60.0;
  return frame;
}

bool shoot(Rig& rig, CapturedFrame& out) {
  CaptureChannels channels;
  channels.color = true;
  channels.ids = true;
  channels.depth = true;
  return rig.renderer.capture(looking(), channels, out, &rig.error);
}

u32 pixels_apart(const CapturedFrame& a, const CapturedFrame& b) {
  u32 out = 0;
  for (u32 p = 0; p * 4 + 3 < a.color.size(); ++p) {
    bool differs = false;
    for (u32 c = 0; c < 4; ++c)
      differs = differs || a.color[p * 4 + c] != b.color[p * 4 + c];
    out += differs ? 1u : 0u;
  }
  return out;
}

bool null_pass(const FramePassContext&, void*, std::string*) { return true; }

// R373: a unit plane whose one material asks for stochastic sampling (the glTF's `extras`, as
// imported_stochastic_tests.cpp writes it), its base colour a 4x4 noise image beside it: a scene
// that holds it draws with the `_stochastic` variant of its combination.
bool write_stochastic_plane(const std::string& dir) {
  std::filesystem::create_directories(dir);
  std::vector<u8> bin;
  const f32 floats[32] = {-1, -1, 0, 1, -1, 0, 1, 1, 0, -1, 1, 0, 0, 0, 1, 0,
                          0,  1,  0, 0, 1,  0, 0, 1, 0, 1,  1, 1, 1, 0, 0, 0};
  for (const f32 v : floats) {
    u32 bits = 0;
    std::memcpy(&bits, &v, 4);
    for (u32 i = 0; i < 4; ++i)
      bin.push_back(static_cast<u8>((bits >> (8 * i)) & 0xffu));
  }
  const u8 indices[12] = {0, 0, 1, 0, 2, 0, 0, 0, 2, 0, 3, 0};
  bin.insert(bin.end(), indices, indices + 12);
  std::ofstream(dir + "/plane.bin", std::ios::binary)
      .write(reinterpret_cast<const char*>(bin.data()), static_cast<std::streamsize>(bin.size()));
  u8 rgba[4 * 4 * 4];
  for (u32 i = 0; i < 64; ++i)
    rgba[i] = (i & 3u) == 3u ? 255 : static_cast<u8>(60 + (i * 97u) % 150u);
  if (image::write_png(dir + "/image.png", 4, 4, 4, rgba) != io::Status::Ok) return false;
  const std::string json =
      "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,"
      "\"NORMAL\":1,\"TEXCOORD_0\":2},\"indices\":3,\"material\":0}]}],"
      "\"materials\":[{\"pbrMetallicRoughness\":{\"baseColorTexture\":{\"index\":0},"
      "\"metallicFactor\":0,\"roughnessFactor\":1},\"extras\":{\"sampling\":\"stochastic\"}}],"
      "\"textures\":[{\"source\":0}],\"images\":[{\"uri\":\"image.png\"}],\"accessors\":["
      "{\"bufferView\":0,\"componentType\":5126,\"count\":4,\"type\":\"VEC3\","
      "\"min\":[-1,-1,0],\"max\":[1,1,0]},"
      "{\"bufferView\":1,\"componentType\":5126,\"count\":4,\"type\":\"VEC3\"},"
      "{\"bufferView\":2,\"componentType\":5126,\"count\":4,\"type\":\"VEC2\"},"
      "{\"bufferView\":3,\"componentType\":5123,\"count\":6,\"type\":\"SCALAR\"}],"
      "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":48},"
      "{\"buffer\":0,\"byteOffset\":48,\"byteLength\":48},"
      "{\"buffer\":0,\"byteOffset\":96,\"byteLength\":32},"
      "{\"buffer\":0,\"byteOffset\":128,\"byteLength\":12}],"
      "\"buffers\":[{\"uri\":\"plane.bin\",\"byteLength\":140}]}";
  std::ofstream(dir + "/plane.gltf", std::ios::binary) << json;
  return std::filesystem::exists(dir + "/plane.gltf");
}

constexpr u32 bit(gfx::ResolveClass c) { return 1u << static_cast<u32>(c); }

// One scene, the one draw and the split alternated on one renderer: the same bytes, a whole
// census, every class with a pixel drawn, and a class left out seen in the picture.
void split_is_the_one_draw(bool sky, ShadowMode shadows, bool frame_pass) {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  if (shadows == ShadowMode::RayTraced && !gpu.device.features().ray_query) {
    MESSAGE("skipped: no ray queries on " << gpu.device.adapter().name);
    return;
  }
  // The pipelines are made under it: `cycle` makes the one draw's and the split's, and such a
  // renderer follows the tunable frame by frame once it names a mode.
  ScopedTunable mode("renderer.resolve.classes", "cycle");
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, sky, shadows), rig.error);
  if (frame_pass) {
    REQUIRE_MESSAGE(rig.renderer.add_frame_pass(FramePassStage::AfterResolve, null_pass, nullptr,
                                                "null pass", &rig.error),
                    rig.error);
  }

  mode.set("off");
  CapturedFrame one;
  REQUIRE_MESSAGE(shoot(rig, one), rig.error);
  CHECK(rig.renderer.resolve_classes_drawn() == 0);
  SceneRenderer::ResolveClassCensus none;
  CHECK_FALSE(rig.renderer.resolve_class_census(none));

  mode.set("draws");
  CapturedFrame split;
  REQUIRE_MESSAGE(shoot(rig, split), rig.error);
  const u32 drawn = rig.renderer.resolve_classes_drawn();
  // No water in the scene: the five classes a scene without it can hold, by its own module.
  CHECK(drawn == (gfx::k_resolve_class_all & ~gfx::k_resolve_class_water_mask));
  CHECK(rig.renderer.resolve_classes_plain() == 0);
  REQUIRE(split.color.size() == one.color.size());
  CHECK(pixels_apart(split, one) == 0);
  CHECK(split.color == one.color);
  CHECK(split.ids == one.ids);
  CHECK(split.depth == one.depth);

  // Every pixel of the target has exactly one class, and every class that has a pixel is drawn.
  SceneRenderer::ResolveClassCensus census;
  REQUIRE_MESSAGE(rig.renderer.resolve_class_census(census, &rig.error), rig.error);
  u64 classed = 0;
  for (u32 c = 0; c < gfx::k_resolve_classes; ++c) {
    classed += census.pixels[c];
    if (census.pixels[c] > 0) {
      CHECK_MESSAGE((drawn & (1u << c)) != 0, gfx::resolve_class_name(c) << " has pixels, undrawn");
    }
  }
  CHECK(census.unclassed == 0);
  CHECK(classed == u64{k_width} * k_height);
  const u64 sky_pixels = census.pixels[static_cast<u32>(gfx::ResolveClass::Sky)];
  const u64 rigid_pixels = census.pixels[static_cast<u32>(gfx::ResolveClass::Rigid)];
  CHECK(sky_pixels > 1000);
  CHECK(rigid_pixels > 1000);
  CHECK(sky_pixels + rigid_pixels == classed);  // hills and sky, nothing else
  CHECK(census.quads_total == u64{k_width / 2} * (k_height / 2));
  CHECK(census.quads_mixed > 0);  // the horizon
  CHECK(census.quads_mixed < census.quads_total / 8);
  // The covered pixels are the visibility buffer's: the classes agree with the id channel.
  u64 covered = 0;
  for (u32 p = 0; p < k_width * k_height; ++p)
    covered += split.depth[p] > 0.0f ? 1u : 0u;
  CHECK(covered == rigid_pixels);

  // A class left undrawn leaves its pixels the clear: the picture is not the one draw's, by that
  // class's pixels and no others. (Without frame passes and under the stand-in sky the clear is
  // the sky's own colour, so the sky's class is the one whose absence shows nothing.)
  {
    ScopedTunable mask("renderer.resolve.class_mask", "29");  // every class but the rigid one
    CapturedFrame holed;
    REQUIRE_MESSAGE(shoot(rig, holed), rig.error);
    CHECK((rig.renderer.resolve_classes_drawn() & bit(gfx::ResolveClass::Rigid)) == 0);
    const u32 apart = pixels_apart(holed, one);
    CHECK(apart > 0);
    CHECK(apart <= rigid_pixels);
    CHECK(apart * 10 >= rigid_pixels * 9);  // but for a hill pixel that is the clear's colour
  }

  // Back to the one draw: the bytes it drew before the split ran.
  mode.set("off");
  CapturedFrame again;
  REQUIRE_MESSAGE(shoot(rig, again), rig.error);
  CHECK(rig.renderer.resolve_classes_drawn() == 0);
  CHECK(again.color == one.color);
}

}  // namespace

TEST_CASE("resolve classes: the split draws the bytes the one draw draws, under the stand-in") {
  split_is_the_one_draw(false, ShadowMode::Off, false);
}

TEST_CASE("resolve classes: the split draws the bytes the one draw draws, under a sky") {
  split_is_the_one_draw(true, ShadowMode::Off, false);
}

TEST_CASE("resolve classes: the split draws the bytes the one draw draws, with traced shadows") {
  split_is_the_one_draw(true, ShadowMode::RayTraced, false);
}

TEST_CASE("resolve classes: the split draws the bytes the one draw draws, into a frame pass") {
  split_is_the_one_draw(true, ShadowMode::Off, true);
}

TEST_CASE("resolve classes: a renderer made with the split off builds none of it") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  ScopedTunable mode("renderer.resolve.classes", "off");
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, false, ShadowMode::Off), rig.error);
  CapturedFrame one;
  REQUIRE_MESSAGE(shoot(rig, one), rig.error);
  CHECK(rig.renderer.resolve_classes_drawn() == 0);
  // Asked for a frame later, there are no pipelines to draw it with: the one draw, as it was.
  mode.set("modules");
  CapturedFrame still;
  REQUIRE_MESSAGE(shoot(rig, still), rig.error);
  CHECK(rig.renderer.resolve_classes_drawn() == 0);
  CHECK(still.color == one.color);
}

TEST_CASE(
    "resolve classes: a renderer made to draw by class builds no one draw, and auto asks "
    "the scene") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  constexpr u32 k_five = gfx::k_resolve_class_all & ~gfx::k_resolve_class_water_mask;
  CapturedFrame one;
  {
    ScopedTunable mode("renderer.resolve.classes", "off");
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, false, ShadowMode::Off), rig.error);
    REQUIRE_MESSAGE(shoot(rig, one), rig.error);
  }
  {
    // Made under `draws`: the split's pipelines and not the one draw's (the same module twice in
    // one batch is the driver compiling it twice), so `off` asked of it later draws by class
    // still, and the bytes are the one draw's from a renderer that has it.
    ScopedTunable mode("renderer.resolve.classes", "draws");
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, false, ShadowMode::Off), rig.error);
    CapturedFrame split;
    REQUIRE_MESSAGE(shoot(rig, split), rig.error);
    CHECK(rig.renderer.resolve_classes_drawn() == k_five);
    CHECK(split.color == one.color);
    mode.set("off");
    CapturedFrame still;
    REQUIRE_MESSAGE(shoot(rig, still), rig.error);
    CHECK(rig.renderer.resolve_classes_drawn() == k_five);
    CHECK(still.color == one.color);
    // A mask that leaves nothing is not applied where there is no one draw to fall back to.
    ScopedTunable mask("renderer.resolve.class_mask", "0");
    CapturedFrame masked;
    REQUIRE_MESSAGE(shoot(rig, masked), rig.error);
    CHECK(rig.renderer.resolve_classes_drawn() == k_five);
    CHECK(masked.color == one.color);
  }
  {
    // `auto` on a scene with no alpha-tested material (hills and sky): the one draw, and none of
    // the split's pipelines.
    ScopedTunable mode("renderer.resolve.classes", "auto");
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, false, ShadowMode::Off), rig.error);
    CapturedFrame automatic;
    REQUIRE_MESSAGE(shoot(rig, automatic), rig.error);
    CHECK(rig.renderer.resolve_classes_drawn() == 0);
    CHECK(automatic.color == one.color);
    mode.set("draws");
    REQUIRE_MESSAGE(shoot(rig, automatic), rig.error);
    CHECK(rig.renderer.resolve_classes_drawn() == 0);
  }
}

// R406 (renderer.md, "The resolve by pixel class"): under `renderer.frame.zones` each class's draw
// is a timer zone of its own inside the resolve's, named by its class, and the classes' sum is
// inside the resolve's own zone; with the zones off, or the classes off, there is none.
TEST_CASE("resolve classes: each class's draw is a timer zone inside the resolve's (R406)") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  constexpr u32 k_five = gfx::k_resolve_class_all & ~gfx::k_resolve_class_water_mask;
  for (const bool zones_on : {false, true}) {
    for (const bool classes_on : {false, true}) {
      CAPTURE(zones_on);
      CAPTURE(classes_on);
      ScopedTunable zones("renderer.frame.zones", zones_on ? "true" : "false");
      ScopedTunable mode("renderer.resolve.classes", classes_on ? "draws" : "off");
      Rig rig;
      REQUIRE_MESSAGE(rig.build(gpu.device, false, ShadowMode::Off), rig.error);
      // The zones of a frame are read when its slot comes round again: a few frames, the same.
      CapturedFrame shot;
      for (u32 i = 0; i < 4; ++i)
        REQUIRE_MESSAGE(shoot(rig, shot), rig.error);
      CHECK(rig.renderer.resolve_classes_drawn() == (classes_on ? k_five : 0u));
      const std::span<const gfx::GpuTimer::Zone> list = rig.renderer.stats().last.gpu.zones;
      if (!zones_on) {
        CHECK(list.empty());
        continue;
      }
      const gfx::GpuTimer::Zone* resolve = nullptr;
      for (const gfx::GpuTimer::Zone& z : list)
        if (std::string(z.name) == "resolve") resolve = &z;
      REQUIRE(resolve != nullptr);
      CHECK(resolve->depth == 0u);
      u32 named = 0;
      u32 nested = 0;
      u64 sum_ns = 0;
      for (const gfx::GpuTimer::Zone& z : list) {
        CAPTURE(z.name);
        if (z.depth == 0) continue;
        ++nested;
        CHECK(z.depth == 1u);
        for (u32 c = 0; c < gfx::k_resolve_classes; ++c)
          if (std::string(z.name) == std::string("resolve ") + gfx::resolve_class_name(c))
            named |= 1u << c;
        // Inside the resolve's zone, to the timer's rounding.
        CHECK(z.start_ns + 1'000 >= resolve->start_ns);
        CHECK(z.start_ns + z.ns <= resolve->start_ns + resolve->ns + 1'000);
        sum_ns += z.ns;
      }
      MESSAGE("resolve " << resolve->ns << " ns, its " << nested << " classes' zones " << sum_ns
                         << " ns");
      if (!classes_on) {
        CHECK(nested == 0u);
        continue;
      }
      CHECK(nested == 5u);
      CHECK(named == k_five);  // a zone each class drawn, by its name
      CHECK(sum_ns <= resolve->ns + 5'000);
      // R408: and from below. What the resolve's zone holds outside its classes' is the pass's
      // begin and end and the stamps between the draws, no draw's work, so the classes hold at
      // least half of it; zones round less than their draws, or a draw outside every class's
      // zone, read short of that.
      CHECK(sum_ns * 2 >= resolve->ns);
    }
  }
}

// R287 (`renderer.resolve.class_fold`): each class drawn by a pipeline of its own, the class a
// constant of it, so the facts its exit proved decide every branch that asks them at the compile.
// The same bytes as the one draw, under the sky with and without traced shadows, and one pipeline
// for each class a scene without water can hold.
TEST_CASE("resolve classes: each class by a pipeline of its own draws the one draw's bytes") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  constexpr u32 k_five = gfx::k_resolve_class_all & ~gfx::k_resolve_class_water_mask;
  const ShadowMode modes[2] = {ShadowMode::Off, ShadowMode::RayTraced};
  for (const ShadowMode shadows : modes) {
    if (shadows == ShadowMode::RayTraced && !gpu.device.features().ray_query) {
      MESSAGE("traced shadows skipped: no ray queries on " << gpu.device.adapter().name);
      continue;
    }
    ScopedTunable mode("renderer.resolve.classes", "cycle");
    ScopedTunable fold("renderer.resolve.class_fold", "true");
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, true, shadows), rig.error);
    CHECK(rig.renderer.resolve_classes_folded() == k_five);
    mode.set("off");
    CapturedFrame one;
    REQUIRE_MESSAGE(shoot(rig, one), rig.error);
    CHECK(rig.renderer.resolve_classes_drawn() == 0);
    mode.set("draws");
    CapturedFrame folded;
    REQUIRE_MESSAGE(shoot(rig, folded), rig.error);
    CHECK(rig.renderer.resolve_classes_drawn() == k_five);
    REQUIRE(folded.color.size() == one.color.size());
    CHECK(pixels_apart(folded, one) == 0);
    CHECK(folded.color == one.color);
    CHECK(folded.ids == one.ids);
    CHECK(folded.depth == one.depth);
  }
  // Off by default: a renderer made without it makes no class a pipeline of its own.
  ScopedTunable mode("renderer.resolve.classes", "draws");
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, true, ShadowMode::Off), rig.error);
  CHECK(rig.renderer.resolve_classes_folded() == 0);
}

// R373 (`renderer.resolve.class_module`): under the fold, the sky and the ground of the traced
// layered-ground variant with stochastic mesh materials drawn by modules of their own (the class
// folded by slangc, visibility_resolve_rt_terrain_stochastic_sky.slang and _ground) and every
// other class as the fold draws it: the one draw's bytes on a layered ground under a sky, on each
// tier the classes run on. Only the traced variant has modules of its own, so without traced
// shadows the switch makes none and the case holds the fold's draw; off, nothing is made from
// such a module. The water variant's two are held by the water module's basin case.
TEST_CASE("resolve classes: a class drawn by its own module draws the one draw's bytes") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const test::TempDir tmp("resolve_class_module");
  const std::string colour = tmp.file("ground.png");
  {
    const u8 pixel[] = {120, 96, 64, 255};
    REQUIRE(image::write_png(colour, 1, 1, 4, pixel) == io::Status::Ok);
  }
  const std::string plane = tmp.file("plane");
  REQUIRE(write_stochastic_plane(plane));
  // A layered ground of 64 m with one layer, under a sky: the eye 3 m over it, towards the
  // horizon, sees the ground and, past its edge, the sky. A plane loaded beside it and placed
  // nowhere, whose material asks for stochastic sampling, makes the scene's variant the one with
  // the stochastic define (built textures, so through a derived-data root in the scratch
  // directory).
  const auto ground_scene = [&](SceneDesc& desc) {
    desc.meshes.push_back("");
    desc.meshes.push_back(plane + "/plane.gltf");
    desc.instances.push_back(SceneInstance{0, Transform3::identity()});  // the ground alone
    desc.terrain.enabled = true;
    desc.terrain.size = 33;
    desc.terrain.extent = 64;
    desc.terrain.dune_height = 0.4f;
    desc.terrain.materials.emplace();
    scene::TerrainMaterialLayer layer;
    layer.name = "ground";
    layer.base_color = colour;
    desc.terrain.materials->layers.push_back(layer);
    desc.cache = true;
    desc.ddc = tmp.file("ddc");
    scene::Sky entry;
    entry.latitude_deg = 31.1f;
    entry.day_of_year = 100.0f;
    entry.turbidity = 1.6f;
    desc.sky = entry;
  };
  const auto build = [&](Rig& rig, ShadowMode shadows) {
    SceneDesc desc;
    ground_scene(desc);
    if (!load_scene(desc, rig.data, rig.error)) return false;
    RenderSettings settings;
    settings.shadows = shadows;
    resolve_settings(settings, gpu.device.features(), &rig.data, rig.resolved);
    if (check_availability(rig.resolved, gpu.device.features()) != RenderAvailability::Ok) {
      rig.error = "unavailable";
      return false;
    }
    if (!rig.scene.create(gpu.device, rig.data, rig.resolved, &rig.error)) return false;
    SceneRenderer::Desc rd;
    rd.width = k_width;
    rd.height = k_height;
    return rig.renderer.create(gpu.device, rig.scene, rig.resolved, rd, &rig.error);
  };
  constexpr u32 k_five = gfx::k_resolve_class_all & ~gfx::k_resolve_class_water_mask;
  constexpr u32 k_own = bit(gfx::ResolveClass::Sky) | bit(gfx::ResolveClass::Ground);
  const bool traced = gpu.device.features().ray_query;
  const ShadowMode modes[2] = {ShadowMode::Off, ShadowMode::RayTraced};
  for (const ShadowMode shadows : modes) {
    if (shadows == ShadowMode::RayTraced && !traced) {
      MESSAGE("traced shadows skipped: no ray queries on " << gpu.device.adapter().name);
      continue;
    }
    CAPTURE(static_cast<u32>(shadows));
    ScopedTunable mode("renderer.resolve.classes", "cycle");
    ScopedTunable fold("renderer.resolve.class_fold", "true");
    ScopedTunable own("renderer.resolve.class_module", "true");
    Rig rig;
    REQUIRE_MESSAGE(build(rig, shadows), rig.error);
    REQUIRE(rig.scene.has_terrain_materials());
    REQUIRE(rig.scene.has_stochastic_materials());
    REQUIRE_FALSE(rig.scene.has_water());
    CHECK(rig.renderer.resolve_classes_folded() == k_five);
    CHECK(rig.renderer.resolve_classes_own_module() ==
          (shadows == ShadowMode::RayTraced ? k_own : 0u));
    mode.set("off");
    CapturedFrame one;
    REQUIRE_MESSAGE(shoot(rig, one), rig.error);
    CHECK(rig.renderer.resolve_classes_drawn() == 0);
    mode.set("draws");
    CapturedFrame owned;
    REQUIRE_MESSAGE(shoot(rig, owned), rig.error);
    CHECK(rig.renderer.resolve_classes_drawn() == k_five);
    REQUIRE(owned.color.size() == one.color.size());
    CHECK(pixels_apart(owned, one) == 0);
    CHECK(owned.color == one.color);
    CHECK(owned.ids == one.ids);
    CHECK(owned.depth == one.depth);
    // Both classes that have a module of their own hold pixels, so both modules drew.
    SceneRenderer::ResolveClassCensus census;
    REQUIRE_MESSAGE(rig.renderer.resolve_class_census(census, &rig.error), rig.error);
    CHECK(census.unclassed == 0);
    CHECK(census.pixels[static_cast<u32>(gfx::ResolveClass::Sky)] > 1000);
    CHECK(census.pixels[static_cast<u32>(gfx::ResolveClass::Ground)] > 1000);
  }
  // Off by default: the fold alone asks for no class's own module, and the device made no
  // pipeline from one.
  ScopedTunable mode("renderer.resolve.classes", "draws");
  ScopedTunable fold("renderer.resolve.class_fold", "true");
  Vector<gfx::PipelineCreation> creations;
  gfx::pipeline_creations(gpu.device, creations);
  const usize before = creations.size();
  Rig rig;
  REQUIRE_MESSAGE(build(rig, traced ? ShadowMode::RayTraced : ShadowMode::Off), rig.error);
  CHECK(rig.renderer.resolve_classes_folded() == k_five);
  CHECK(rig.renderer.resolve_classes_own_module() == 0);
  creations.clear();
  gfx::pipeline_creations(gpu.device, creations);
  REQUIRE(creations.size() > before);
  const std::string own_modules[4] = {"visibility_resolve_rt_terrain_stochastic_sky",
                                      "visibility_resolve_rt_terrain_stochastic_ground",
                                      "visibility_resolve_rt_water_sky",
                                      "visibility_resolve_rt_water_ground"};
  u32 from_own = 0;
  for (u32 i = static_cast<u32>(before); i < creations.size(); ++i) {
    for (const std::string& name : own_modules)
      from_own += creations[i].shader == name ? 1u : 0u;
  }
  CHECK(from_own == 0);
}

TEST_CASE("resolve classes: every class has its own exact depth, and none is 0 or 1") {
  for (u32 c = 0; c < gfx::k_resolve_classes; ++c) {
    const f32 depth = gfx::resolve_class_depth(c);
    CHECK(depth > 0.0f);
    CHECK(depth < 1.0f);
    CHECK(depth * 16.0f == static_cast<f32>(c + 1));
    CHECK(std::string(gfx::resolve_class_name(c)) != "none");
  }
  CHECK(std::string(gfx::resolve_class_name(gfx::k_resolve_classes)) == "none");
  CHECK((gfx::k_resolve_class_water_mask & gfx::k_resolve_class_all) ==
        gfx::k_resolve_class_water_mask);
}

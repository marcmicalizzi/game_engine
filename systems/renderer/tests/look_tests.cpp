// The look through the renderer (R472; systems/renderer/look.h; docs/subsystems/renderer.md, "The
// look"). The curve itself — its slopes, its hue ramps, its codes — is domain/gfx's
// (domain/gfx/tests/look_tests.cpp, no device). Here:
//
//   1. **Whose it is**, with no device: the scene's under the default, none where it names none, the
//      run's `off` over a scene's and its `on` over a scene that names none; and what a scene file
//      may say.
//   2. **Off is nothing**: a scene that names no look draws the bytes a run that says `off` draws,
//      through no linear image and no pass; a scene that names one adds no pass either.
//   3. **On is the mirror's curve**: every pixel of the encoded picture is `gfx::look_tone` of the
//      linear radiance the same frame has without it, for an SDR and for an HDR target.
//   4. **Beside an edge filter** (R478, `renderer.edge_filter`), which works in the encode too:
//      with both on, neither does nothing. A build that has no such setting has no such case, and
//      says so; one that has it holds both, with no edit here.

#include "test_device.h"

#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/gfx/device.h>
#include <domain/gfx/display.h>
#include <domain/gfx/look.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_pipeline_list.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr u32 k_width = 96;
constexpr u32 k_height = 64;

bool write_text(const std::string& path, const std::string& text) {
  std::ofstream f(path, std::ios::binary);
  f << text;
  return f.good();
}

std::string scene_with(const std::string& sky) {
  return R"({"format":"engine.scene.v1","name":"look",)"
         R"("meshes":[{"name":"marker","path":"marker.glb"}],)"
         R"("instances":[{"mesh":0,"translation":[0,0,0]}])" +
         sky + "}";
}

void put_u32(std::vector<u8>& out, u32 v) {
  for (u32 i = 0; i < 4; ++i)
    out.push_back(static_cast<u8>((v >> (8 * i)) & 0xffu));
}

void put_f32(std::vector<u8>& out, f32 v) {
  u32 bits = 0;
  std::memcpy(&bits, &v, 4);
  put_u32(out, bits);
}

std::string number(f32 v) { return std::to_string(static_cast<double>(v)); }

// A ground 120 m across facing up, one dielectric material of colour `albedo`: the white balance's
// own (white_balance_tests.cpp).
bool write_ground(const std::string& path, Vec3 albedo) {
  const f32 g = 60.0f;
  const Vec3 corners[4] = {{-g, 0.0f, -g}, {-g, 0.0f, g}, {g, 0.0f, g}, {g, 0.0f, -g}};
  std::vector<u8> bin;
  for (const Vec3& p : corners) {
    put_f32(bin, p.x);
    put_f32(bin, p.y);
    put_f32(bin, p.z);
  }
  for (u32 i = 0; i < 4; ++i) {
    put_f32(bin, 0.0f);
    put_f32(bin, 1.0f);
    put_f32(bin, 0.0f);
  }
  for (const Vec3& p : corners) {
    put_f32(bin, p.x);
    put_f32(bin, p.z);
  }
  for (const u32 i : {0u, 1u, 2u, 0u, 2u, 3u})
    put_u32(bin, i);
  std::string json =
      "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,"
      "\"NORMAL\":1,\"TEXCOORD_0\":2},\"indices\":3,\"material\":0}]}],"
      "\"materials\":[{\"pbrMetallicRoughness\":{\"baseColorFactor\":[" +
      number(albedo.x) + "," + number(albedo.y) + "," + number(albedo.z) +
      ",1],\"metallicFactor\":0,\"roughnessFactor\":1}}],"
      "\"accessors\":["
      "{\"bufferView\":0,\"componentType\":5126,\"count\":4,\"type\":\"VEC3\",\"min\":[-60,0,-60],"
      "\"max\":[60,0,60]},"
      "{\"bufferView\":1,\"componentType\":5126,\"count\":4,\"type\":\"VEC3\"},"
      "{\"bufferView\":2,\"componentType\":5126,\"count\":4,\"type\":\"VEC2\"},"
      "{\"bufferView\":3,\"componentType\":5125,\"count\":6,\"type\":\"SCALAR\"}],"
      "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":48},"
      "{\"buffer\":0,\"byteOffset\":48,\"byteLength\":48},"
      "{\"buffer\":0,\"byteOffset\":96,\"byteLength\":32},"
      "{\"buffer\":0,\"byteOffset\":128,\"byteLength\":24}],"
      "\"buffers\":[{\"byteLength\":152}]}";
  while (json.size() % 4 != 0)
    json += ' ';
  std::vector<u8> glb;
  put_u32(glb, 0x46546c67u);  // "glTF"
  put_u32(glb, 2u);
  put_u32(glb, static_cast<u32>(12 + 8 + json.size() + 8 + bin.size()));
  put_u32(glb, static_cast<u32>(json.size()));
  put_u32(glb, 0x4e4f534au);  // "JSON"
  glb.insert(glb.end(), json.begin(), json.end());
  put_u32(glb, static_cast<u32>(bin.size()));
  put_u32(glb, 0x004e4942u);  // "BIN\0"
  glb.insert(glb.end(), bin.begin(), bin.end());
  std::ofstream file(path, std::ios::binary);
  if (!file.is_open()) return false;
  file.write(reinterpret_cast<const char*>(glb.data()), static_cast<std::streamsize>(glb.size()));
  return file.good();
}

std::string slashes(const std::filesystem::path& p) {
  std::string s = p.string();
  for (char& c : s) {
    if (c == '\\') c = '/';
  }
  return s;
}

// A tunable set for the length of a scope: `renderer.display.*` is read when a renderer is made.
struct ScopedTunable {
  tunables::Tunable* tunable = nullptr;
  std::string previous;
  ScopedTunable(const char* name, const char* value) {
    tunable = tunables::find(name);
    REQUIRE_MESSAGE(tunable != nullptr, name);
    tunable->append_value(previous);
    REQUIRE(tunable->set_from_text(value));
  }
  ~ScopedTunable() {
    if (tunable != nullptr) (void)tunable->set_from_text(previous);
  }
};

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

SceneDesc ground_scene(const std::filesystem::path& dir, Vec3 albedo) {
  const std::string ground = slashes(dir / "ground.glb");
  REQUIRE(write_ground(ground, albedo));
  SceneDesc desc;
  desc.meshes.push_back(ground);
  desc.ddc = slashes(dir / "ddc");
  desc.instances.push_back(SceneInstance{0, Transform3{}});
  scene::Sky s;
  s.latitude_deg = 40.0f;
  s.day_of_year = 172.0f;
  s.turbidity = 2.5f;
  desc.sky = s;
  return desc;
}

struct Rig {
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  std::string error;

  bool build(const gfx::Device& device, const SceneDesc& desc, bool dither,
             gfx::DisplayEncoding display = gfx::DisplayEncoding::Sdr) {
    if (!load_scene(desc, data, error)) return false;
    RenderSettings settings;
    settings.shadows = ShadowMode::Auto;
    settings.lights = false;
    settings.dither = dither;
    resolve_settings(settings, device.features(), &data, resolved);
    const RenderAvailability availability = check_availability(resolved, device.features());
    if (availability != RenderAvailability::Ok) {
      error = unavailable_reason(availability, device);
      return false;
    }
    if (!scene.create(device, data, resolved, &error)) return false;
    SceneRenderer::Desc rd;
    rd.width = k_width;
    rd.height = k_height;
    if (display != gfx::DisplayEncoding::Sdr) {
      rd.color_format = gfx::Format::R16G16B16A16Sfloat;
      rd.display = display;
    }
    return renderer.create(device, scene, resolved, rd, &error);
  }
};

// Looking down at the ground from 3 m, steeply enough that it fills the view.
FrameDesc down_frame(f64 hour) {
  FrameDesc frame;
  frame.frame_index = 10;
  frame.camera.position = WorldPos{0.0, 3.0, 0.0};
  frame.camera.target = WorldPos{0.0, 0.0, -1.5};
  frame.camera.znear = 0.05f;
  frame.sky_time_s = hour * 3600.0;
  return frame;
}

bool same_bytes(const CapturedFrame& a, const CapturedFrame& b) {
  return a.color.size() > 0 && a.color.size() == b.color.size() &&
         std::memcmp(a.color.data(), b.color.data(), a.color.size()) == 0;
}

// The pixels of two pictures of one size that are not the same four bytes.
u32 pixels_apart(const CapturedFrame& a, const CapturedFrame& b) {
  constexpr u32 k_bytes = k_width * k_height * 4;
  REQUIRE(a.color.size() == k_bytes);
  REQUIRE(b.color.size() == k_bytes);
  u32 apart = 0;
  for (u32 at = 0; at < k_bytes; at += 4)
    apart += std::memcmp(a.color.data() + at, b.color.data() + at, 4) != 0 ? 1u : 0u;
  return apart;
}

// The module that draws the output encode in a list, once an encode: empty where there is none. It
// is the fragment stage's, the last of a name's two ("vertex+fragment", or the one both stages
// share); the vertex stage's draws the same triangle whichever module it is from.
std::string encodes_of(const Vector<ScenePipeline>& list) {
  std::string out;
  for (const ScenePipeline& p : list) {
    if (!p.entry.starts_with("vs_encode/")) continue;
    if (!out.empty()) out += ';';
    out += p.shader.substr(p.shader.rfind('+') + 1);  // the whole name without a '+'
  }
  return out;
}

// R478's setting, by its name alone, since this file is built with and without it.
constexpr const char* k_edge_filter = "renderer.edge_filter";
constexpr const char* k_no_edge_filter =
    "skipped: this build has no renderer.edge_filter, so nothing meets the look in the encode";

}  // namespace

TEST_CASE("look: the run's word wins over the scene's look, and a scene's over none") {
  // No device: what `resolve_settings` takes.
  RenderSettings settings;
  settings.raster = RasterMode::Vertex;
  gfx::DeviceFeatures features;
  const auto resolve = [&](const SceneData* data) {
    ResolvedSettings out;
    resolve_settings(settings, features, data, out);
    return out;
  };
  SceneData bare;  // no sky: nowhere to name a look
  SceneData none;
  none.sky = scene::Sky{};
  SceneData named;
  named.sky = scene::Sky{};
  scene::Look look;
  look.toe = 0.25f;
  look.contrast = 1.1f;
  look.shoulder = 0.7f;
  look.fade = 0.5f;
  named.sky->look = look;
  const gfx::LookNumbers numbers{0.25f, 1.1f, 0.7f, 0.5f};
  const SceneData* const unnamed[] = {nullptr, &bare, &none};
  for (const SceneData* data : unnamed) {
    const ResolvedSettings r = resolve(data);
    CHECK_FALSE(r.look);
    CHECK(r.look_numbers == gfx::LookNumbers{});
  }
  {
    const ResolvedSettings r = resolve(&named);
    CHECK(r.look);
    CHECK(r.look_numbers == numbers);
    CHECK_FALSE(r == resolve(&none));  // a load of the one is not a load of the other
  }
  {
    const ScopedTunable run("renderer.display.look", "off");
    CHECK_FALSE(resolve(&named).look);
    CHECK(resolve(&named) == resolve(&none));
  }
  {
    const ScopedTunable run("renderer.display.look", "on");
    CHECK(resolve(&named).look_numbers == numbers);
    for (const SceneData* data : unnamed) {
      const ResolvedSettings r = resolve(data);
      CHECK(r.look);
      CHECK(r.look_numbers == gfx::LookNumbers{});
    }
  }
  // Data that came past the reader with numbers that make no curve is no look.
  named.sky->look->contrast = 3.0f;
  CHECK_FALSE(resolve(&named).look);
  named.sky->look->contrast = 1.1f;
  features.mesh_shader = true;  // without it a direct run falls to the vertex tier
  settings.raster = RasterMode::Direct;
  CHECK_FALSE(resolve(&named).look);
}

TEST_CASE("look: a scene's look is read, and numbers that make no curve refused") {
  const test::TempDir tmp("renderer_look_read");
  std::string error;
  SceneDesc desc;
  const std::string none = tmp.file("none.json");
  REQUIRE(write_text(none, scene_with(R"(,"sky":{})")));
  REQUIRE_MESSAGE(read_scene_file(none, desc, error), error);
  REQUIRE(desc.sky.has_value());
  CHECK_FALSE(desc.sky->look.has_value());

  // An empty look is the default numbers, which are the curve's own.
  const std::string empty = tmp.file("empty.json");
  REQUIRE(write_text(empty, scene_with(R"(,"sky":{"look":{}})")));
  REQUIRE_MESSAGE(read_scene_file(empty, desc, error), error);
  REQUIRE(desc.sky.has_value());
  REQUIRE(desc.sky->look.has_value());
  const gfx::LookNumbers own;
  CHECK(desc.sky->look->toe == own.toe);
  CHECK(desc.sky->look->contrast == own.contrast);
  CHECK(desc.sky->look->shoulder == own.shoulder);
  CHECK(desc.sky->look->fade == own.fade);

  const std::string bad = tmp.file("bad.json");
  REQUIRE(write_text(bad, scene_with(R"(,"sky":{"look":{"toe":0.9,"contrast":1.2}})")));
  CHECK_FALSE(read_scene_file(bad, desc, error));
  CHECK(error.find("sky.look.contrast must be at most") != std::string::npos);
  REQUIRE(write_text(bad, scene_with(R"(,"sky":{"look":{"shoulder":1}})")));
  CHECK_FALSE(read_scene_file(bad, desc, error));
  CHECK(error.find("sky.look.shoulder must be within [0.18, 0.95]") != std::string::npos);
}

TEST_CASE("look: a scene that names none draws off's bytes, and one that names it adds no pass") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const test::TempDir tmp("engine_look_scene");
  const ScopedTunable gi("renderer.gi.mode", "off");
  SceneDesc desc = ground_scene(tmp.native(), Vec3{0.8f, 0.3f, 0.1f});
  const FrameDesc frame = down_frame(12.0);
  const auto draw = [&](CapturedFrame& out, bool look) {
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, desc, true), rig.error);
    CHECK(rig.renderer.frame_pass_count() == 0);  // the look is in the encode, not a pass
    // No encode is made without a look: the linear image is wanted by nothing (`linear_wanted`).
    CHECK(encodes_of(rig.renderer.pipeline_list()).empty() == !look);
    CaptureChannels channels;
    channels.color = true;
    REQUIRE_MESSAGE(rig.renderer.capture(frame, channels, out, &rig.error), rig.error);
  };
  CapturedFrame none, off, by_scene, by_run, silenced;
  draw(none, false);
  {
    const ScopedTunable run("renderer.display.look", "off");
    draw(off, false);
  }
  CHECK(same_bytes(none, off));
  {
    const ScopedTunable run("renderer.display.look", "on");
    draw(by_run, true);
  }
  desc.sky->look = scene::Look{};
  draw(by_scene, true);
  CHECK(same_bytes(by_scene, by_run));
  CHECK_FALSE(same_bytes(by_scene, none));  // and it is a look, not nothing twice
  {
    const ScopedTunable run("renderer.display.look", "off");
    draw(silenced, false);
  }
  CHECK(same_bytes(silenced, none));
}

TEST_CASE("look: beside an edge filter the encode named is neither one's alone") {
  // No device: the list a load is held to. Both settings choose the encode's module, so a build in
  // which one's choice hides the other's draws both with the module that draws that one. A name of
  // the filter's vertex stage and the look's fragment stage carries both words and filters nothing,
  // so what is compared is the module that draws.
  if (tunables::find(k_edge_filter) == nullptr) {
    MESSAGE(k_no_edge_filter);
    return;
  }
  const auto named = [](const char* look, const char* edges) {
    const ScopedTunable run("renderer.display.look", look);
    const ScopedTunable filter(k_edge_filter, edges);
    RenderSettings settings;
    settings.raster = RasterMode::Vertex;
    const gfx::DeviceFeatures features{};
    ResolvedSettings resolved;
    resolve_settings(settings, features, nullptr, resolved);
    ScenePipelineOptions options;
    options.frame_passes = true;
    return encodes_of(scene_pipeline_list(ScenePipelineFacts{}, resolved, options));
  };
  const std::string none = named("off", "false");
  const std::string look = named("on", "false");
  const std::string edges = named("off", "true");
  const std::string both = named("on", "true");
  CAPTURE(both);
  CHECK(none == "frame_encode");
  CHECK(look == "frame_encode_look");
  CHECK(edges != none);
  CHECK_FALSE(both.empty());
  CHECK(both != look);   // the filter is in it
  CHECK(both != edges);  // and so is the look
}

TEST_CASE("look: beside an edge filter the picture has both") {
  if (tunables::find(k_edge_filter) == nullptr) {
    MESSAGE(k_no_edge_filter);
    return;
  }
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const ScopedTunable gi("renderer.gi.mode", "off");
  // Hills under the stand-in sky, low over them towards the horizon: their ridges against the sky
  // are the staircases, and the sky's side of each is the clear, which the look does not tone.
  SceneDesc hills;
  hills.meshes.push_back("");
  hills.heightfield_grid = 65;
  hills.cache = false;
  FrameDesc frame;
  const Vec3 eye{0.0f, 3.0f, 0.0f};
  const Vec3 towards = normalize(Vec3{0.35f, -0.12f, -1.0f});
  frame.camera.position = absolute(WorldPos::origin(), eye);
  frame.camera.target = absolute(WorldPos::origin(), eye + towards * 100.0f);
  frame.camera.fov_y = 60.0f * 3.14159265f / 180.0f;
  frame.camera.znear = 0.05f;
  const auto draw = [&](const char* look, const char* edges, CapturedFrame& out) {
    const ScopedTunable run("renderer.display.look", look);
    const ScopedTunable filter(k_edge_filter, edges);
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, hills, false), rig.error);
    CaptureChannels channels;
    channels.color = true;
    REQUIRE_MESSAGE(rig.renderer.capture(frame, channels, out, &rig.error), rig.error);
  };
  CapturedFrame none;
  CapturedFrame look;
  CapturedFrame edges;
  CapturedFrame both;
  draw("off", "false", none);
  draw("on", "false", look);
  draw("off", "true", edges);
  draw("on", "true", both);
  const u32 filtered = pixels_apart(edges, none);
  const u32 filtered_under_look = pixels_apart(both, look);
  const u32 toned = pixels_apart(look, none);
  const u32 toned_under_filter = pixels_apart(both, edges);
  MESSAGE("the filter moves " << filtered << " pixels alone and " << filtered_under_look
                              << " under the look; the look " << toned << " alone and "
                              << toned_under_filter << " under the filter");
  // Each alone has something to do here, or the case holds nothing. Whichever does nothing beside
  // the other leaves two pictures the same to the byte, so its count is zero.
  REQUIRE(filtered > 0);
  REQUIRE(toned > 0);
  CHECK(filtered_under_look > 0);
  CHECK(toned_under_filter > 0);
}

TEST_CASE("look: the encoded picture is the mirror's curve of the frame's linear light") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const test::TempDir tmp("engine_look_curve");
  const ScopedTunable gi("renderer.gi.mode", "off");
  // An orange ground at noon: its red channel past the shoulder and the others under it, so the
  // curve, the shoulder and the way to white are all in the picture.
  SceneDesc desc = ground_scene(tmp.native(), Vec3{0.9f, 0.35f, 0.1f});
  const FrameDesc frame = down_frame(12.0);
  CaptureChannels lit;
  lit.color = false;
  lit.light = true;
  CapturedFrame linear;
  {
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, desc, false, gfx::DisplayEncoding::Linear), rig.error);
    REQUIRE_MESSAGE(rig.renderer.capture(frame, lit, linear, &rig.error), rig.error);
  }
  const u32 pixels = k_width * k_height;
  REQUIRE(linear.light.size() == pixels * 3);
  f32 peak = 0.0f;
  for (const f32 v : linear.light)
    peak = std::max(peak, v);
  MESSAGE("the brightest channel " << peak);
  CHECK(peak > gfx::LookNumbers{}.shoulder);
  desc.sky->look = scene::Look{};
  const gfx::LookTerms terms = gfx::look_terms(gfx::LookNumbers{});

  SUBCASE("an SDR target, to a code") {
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, desc, false), rig.error);
    CaptureChannels channels;
    channels.color = true;
    CapturedFrame shown;
    REQUIRE_MESSAGE(rig.renderer.capture(frame, channels, shown, &rig.error), rig.error);
    REQUIRE(shown.color.size() == pixels * 4);
    i32 worst = 0;
    for (u32 p = 0; p < pixels; ++p) {
      const f32 light[3] = {linear.light[p * 3], linear.light[p * 3 + 1], linear.light[p * 3 + 2]};
      f32 want[3];
      gfx::look_tone(light, 1.0f, terms, want);
      for (u32 c = 0; c < 3; ++c) {
        const i32 code =
            static_cast<i32>(gfx::display_code(std::pow(want[c], 1.0f / 2.2f), 255u));
        worst = std::max(worst, std::abs(static_cast<i32>(shown.color[p * 4 + c]) - code));
      }
    }
    MESSAGE("against the mirror: worst " << worst << " codes");
    CHECK(worst <= 1);
  }
  SUBCASE("an HDR target, in units of its paper white") {
    // scRGB, a float a channel: the light captured from it is the curve's own output over paper
    // white, with no code between.
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, desc, false, gfx::DisplayEncoding::ScRgb), rig.error);
    CapturedFrame shown;
    REQUIRE_MESSAGE(rig.renderer.capture(frame, lit, shown, &rig.error), rig.error);
    REQUIRE(shown.light.size() == pixels * 3);
    const f32 ceiling = gfx::k_default_peak_nits / gfx::k_default_paper_white_nits;
    f64 worst = 0.0;
    for (u32 p = 0; p < pixels; ++p) {
      const f32 light[3] = {linear.light[p * 3], linear.light[p * 3 + 1], linear.light[p * 3 + 2]};
      f32 want[3];
      gfx::look_tone(light, ceiling, terms, want);
      for (u32 c = 0; c < 3; ++c)
        worst = std::max(worst, std::fabs(static_cast<f64>(shown.light[p * 3 + c]) -
                                          static_cast<f64>(want[c])));
    }
    MESSAGE("against the mirror: worst " << worst << " of paper white");
    // Two halves were read, each within 2^-11 of itself, and the curve's slope is under 1.25.
    CHECK(worst <= 1.0 / 512.0);
  }
}

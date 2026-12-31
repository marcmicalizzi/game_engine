// The glare (R473; systems/renderer/glare.h, src/glare_pass.h, shaders/glare.slang;
// docs/subsystems/renderer.md, "Glare"; docs/experiments/glare-grounding.md).
//
// With no device: the law gives the figures its source prints; the shares add up; the chain keeps a
// picture's light and an even picture at any size, and spreads a point by the law; the settings;
// the pipelines. On a device: off is nothing; on, the picture is the mirror's (glare_reference.h)
// of the picture without it, its light kept, alone, over a reconstruction and on each monitor of a
// surround.

#include "glare_reference.h"
#include "test_device.h"

#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/gfx/device.h>
#include <domain/gfx/display.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/glare.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_pipeline_list.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cmath>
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

void put_u32(std::vector<u8>& out, u32 v) {
  for (u32 i = 0; i < 4; ++i)
    out.push_back(static_cast<u8>((v >> (8 * i)) & 0xffu));
}

void put_f32(std::vector<u8>& out, f32 v) {
  u32 bits = 0;
  std::memcpy(&bits, &v, 4);
  put_u32(out, bits);
}

// A square facing up, `half` metres each way from (x, z) at height `y`: a primitive, a material.
struct Square {
  f32 x = 0.0f;
  f32 y = 0.0f;
  f32 z = 0.0f;
  f32 half = 1.0f;
  const char* material = "";
};

bool write_squares(const std::string& path, const std::vector<Square>& squares) {
  std::vector<u8> bin;
  std::string primitives, materials, accessors, views;
  u32 index = 0;
  for (const Square& s : squares) {
    const u32 start = static_cast<u32>(bin.size());
    const Vec3 corners[4] = {{s.x - s.half, s.y, s.z - s.half},
                             {s.x - s.half, s.y, s.z + s.half},
                             {s.x + s.half, s.y, s.z + s.half},
                             {s.x + s.half, s.y, s.z - s.half}};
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
    const auto n = [](u32 v) { return std::to_string(v); };
    const auto f = [](f32 v) { return std::to_string(static_cast<double>(v)); };
    const std::string comma = index == 0 ? "" : ",";
    const u32 a = index * 4;
    primitives += comma + "{\"attributes\":{\"POSITION\":" + n(a) + ",\"NORMAL\":" + n(a + 1) +
                  ",\"TEXCOORD_0\":" + n(a + 2) + "},\"indices\":" + n(a + 3) +
                  ",\"material\":" + n(index) + "}";
    materials += comma + s.material;
    accessors += comma + "{\"bufferView\":" + n(a) +
                 ",\"componentType\":5126,\"count\":4,\"type\":\"VEC3\",\"min\":[" +
                 f(s.x - s.half) + "," + f(s.y) + "," + f(s.z - s.half) + "],\"max\":[" +
                 f(s.x + s.half) + "," + f(s.y) + "," + f(s.z + s.half) + "]}" +
                 ",{\"bufferView\":" + n(a + 1) +
                 ",\"componentType\":5126,\"count\":4,\"type\":\"VEC3\"}" +
                 ",{\"bufferView\":" + n(a + 2) +
                 ",\"componentType\":5126,\"count\":4,\"type\":\"VEC2\"}" +
                 ",{\"bufferView\":" + n(a + 3) +
                 ",\"componentType\":5125,\"count\":6,\"type\":\"SCALAR\"}";
    const u32 sizes[4] = {48, 48, 32, 24};
    u32 offset = start;
    for (u32 i = 0; i < 4; ++i) {
      views += (index == 0 && i == 0 ? std::string() : std::string(",")) +
               "{\"buffer\":0,\"byteOffset\":" + n(offset) + ",\"byteLength\":" + n(sizes[i]) + "}";
      offset += sizes[i];
    }
    ++index;
  }
  std::string json =
      "{\"asset\":{\"version\":\"2.0\"},"
      "\"extensionsUsed\":[\"KHR_materials_emissive_strength\"],"
      "\"scene\":0,\"scenes\":[{\"nodes\":[0]}],\"nodes\":[{\"mesh\":0}],"
      "\"meshes\":[{\"primitives\":[" +
      primitives + "]}],\"materials\":[" + materials + "],\"accessors\":[" + accessors +
      "],\"bufferViews\":[" + views +
      "],\"buffers\":[{\"byteLength\":" + std::to_string(bin.size()) + "}]}";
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

// A dark ground that fills the view, and on it a lamp: a small square that emits, off the middle.
SceneDesc lamp_scene(const std::filesystem::path& dir) {
  const std::string path = slashes(dir / "lamp.glb");
  const char* dark =
      "{\"pbrMetallicRoughness\":{\"baseColorFactor\":[0.02,0.02,0.02,1],\"metallicFactor\":0,"
      "\"roughnessFactor\":1}}";
  const char* lamp =
      "{\"pbrMetallicRoughness\":{\"baseColorFactor\":[0,0,0,1],\"metallicFactor\":0,"
      "\"roughnessFactor\":1},\"emissiveFactor\":[1,0.8,0.5],"
      "\"extensions\":{\"KHR_materials_emissive_strength\":{\"emissiveStrength\":20}}}";
  REQUIRE(write_squares(path, {Square{0.0f, 0.0f, 0.0f, 60.0f, dark},
                               Square{0.4f, 0.01f, -1.2f, 0.12f, lamp}}));
  SceneDesc desc;
  desc.meshes.push_back(path);
  desc.ddc = slashes(dir / "ddc");
  desc.instances.push_back(SceneInstance{0, Transform3{}});
  return desc;
}

struct Rig {
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  std::string error;

  // Drawn as the linear radiance (`DisplayEncoding::Linear`), so a capture's `light` is the
  // picture's with no curve and no 8-bit code between.
  bool build(const gfx::Device& device, const SceneDesc& desc, bool surround) {
    if (!load_scene(desc, data, error)) return false;
    RenderSettings settings;
    settings.shadows = ShadowMode::Auto;
    settings.lights = false;
    settings.dither = false;
    if (surround) {
      settings.views = ViewLayout::Surround3;
      settings.side_yaw = 0.6f;
    }
    resolve_settings(settings, device.features(), &data, resolved);
    const RenderAvailability availability = check_availability(resolved, device.features());
    if (availability != RenderAvailability::Ok) {
      error = unavailable_reason(availability, device);
      return false;
    }
    if (!scene.create(device, data, resolved, &error)) return false;
    SceneRenderer::Desc rd;
    rd.width = surround ? k_width * 3 : k_width;
    rd.height = k_height;
    rd.accumulation_budget = renderer_test::unstated_budget();
    rd.views.layout = resolved.settings.views;
    rd.views.surround.side_yaw = resolved.settings.side_yaw;
    rd.color_format = gfx::Format::R16G16B16A16Sfloat;
    rd.display = gfx::DisplayEncoding::Linear;
    return renderer.create(device, scene, resolved, rd, &error);
  }
};

// Looking down at the ground from 3 m, steeply enough that it fills a single view.
FrameDesc down_frame(u64 index) {
  FrameDesc frame;
  frame.frame_index = index;
  frame.camera.position = WorldPos{0.0, 3.0, 0.0};
  frame.camera.target = WorldPos{0.0, 0.0, -1.5};
  frame.camera.znear = 0.05f;
  return frame;
}

struct Difference {
  f64 worst = 0.0;     // over `want / 64`: 1 is the bound
  f64 moved = 0.0;     // the largest change the glare made to a pixel, over the pixel without it
  f64 total_off = 0.0;
  f64 total_on = 0.0;
};

// `on` against the mirror of `off`, view by view, with what `rig` laid out.
Difference against_mirror(const Rig& rig, const CapturedFrame& off, const CapturedFrame& on) {
  Difference out;
  REQUIRE(off.light.size() == on.light.size());
  REQUIRE(off.light.size() == off.width * off.height * 3);
  const GlareCurve curve;
  const ViewSet& views = rig.renderer.views();
  for (u32 v = 0; v < views.size(); ++v) {
    const ViewRect& rect = views[v].rect;
    const GlarePlan plan = glare_plan(curve, rig.resolved.glare_surfaces, rect.width, rect.height,
                                      glare_pixel(views[v].clip_to_ray, rect.height));
    REQUIRE(plan.levels > 0);
    for (u32 c = 0; c < 3; ++c) {
      const auto light = [&](const CapturedFrame& f, i32 x, i32 y) {
        return static_cast<f64>(
            f.light[((rect.y + static_cast<u32>(y)) * f.width + rect.x + static_cast<u32>(x)) * 3 +
                    c]);
      };
      glare_reference::Image picture = glare_reference::image_of(rect.width, rect.height, 0.0);
      for (i32 y = 0; y < picture.height; ++y)
        for (i32 x = 0; x < picture.width; ++x)
          picture.at(x, y) = light(off, x, y);
      const glare_reference::Image want = glare_reference::spread(picture, plan);
      out.total_off += glare_reference::total(picture);
      for (i32 y = 0; y < picture.height; ++y)
        for (i32 x = 0; x < picture.width; ++x) {
          const f64 got = light(on, x, y);
          const f64 expected = want.at(x, y);
          out.total_on += got;
          // A dozen half-float stores, each within a part in 1024 whichever way it rounds.
          out.worst = std::max(out.worst, std::fabs(got - expected) / (expected / 64.0 + 1e-6));
          out.moved =
              std::max(out.moved, std::fabs(got - picture.at(x, y)) / (picture.at(x, y) + 1e-3));
        }
    }
  }
  return out;
}

void hold(const Difference& d) {
  MESSAGE("glare against the mirror: worst " << d.worst << " of the bound, moved a pixel by "
                                             << d.moved << " of itself, total " << d.total_off
                                             << " to " << d.total_on);
  CHECK(d.worst <= 1.0);
  CHECK(d.total_off > 0.0);
  CHECK(std::fabs(d.total_on - d.total_off) <= d.total_off / 512.0);
  CHECK(d.moved > 0.1);  // the dark ground beside the lamp is lit by it
}

}  // namespace

TEST_CASE("glare: the law gives its source's figures") {
  const GlareCurve curve;
  // b0 = b (100 l)^s, printed as 6.92 a steradian (glare-grounding.md, "The lens").
  CHECK(curve.bsdf * std::pow(100.0 * curve.roll, curve.slope) ==
        doctest::Approx(6.92).epsilon(0.002));
  CHECK(glare_surface_share(curve) == doctest::Approx(1.785e-3).epsilon(0.002));
  CHECK(glare_lens_share(curve, 0) == 0.0);
  CHECK(glare_lens_share(curve, 10) == doctest::Approx(0.0177).epsilon(0.005));
  CHECK(glare_lens_share(curve, 12) == doctest::Approx(0.0212).epsilon(0.005));
  CHECK(glare_lens_share(curve, 14) == doctest::Approx(0.0247).epsilon(0.005));
  // The density is the derivative of the share within a distance, by rings.
  CHECK(glare_within(curve, 0.0) == 0.0);
  CHECK(glare_within(curve, 1.0) == doctest::Approx(1.0));
  f64 sum = 0.0;
  constexpr u32 k_rings = 20000;
  for (u32 i = 0; i < k_rings; ++i) {
    const f64 r = 0.1 * (i + 0.5) / k_rings;
    sum += glare_density(curve, r) * 2.0 * 3.14159265358979323846 * r * (0.1 / k_rings);
  }
  CHECK(sum == doctest::Approx(glare_within(curve, 0.1)).epsilon(1e-4));
}

TEST_CASE("glare: a view's shares add up to its light, and a view too small has none") {
  const GlareCurve curve;
  const f64 pixel = 2.0 * std::tan(0.5 * 60.0 * 3.14159265358979323846 / 180.0) / 2160.0;
  const GlarePlan plan = glare_plan(curve, 12, 3840, 2160, pixel);
  CHECK(plan.levels == k_glare_max_levels);
  f64 sum = plan.kept;
  for (u32 k = 0; k < plan.levels; ++k) {
    CHECK(plan.share[k] > 0.0);
    sum += plan.share[k];
  }
  CHECK(sum == doctest::Approx(1.0).epsilon(1e-12));
  // 71 % of what the lens scatters is placed (glare-grounding.md, "What it leaves at the source").
  CHECK((1.0 - plan.kept) / glare_lens_share(curve, 12) == doctest::Approx(0.711).epsilon(0.005));
  CHECK(glare_levels(3840, 2160) == 9);
  CHECK(glare_levels(2560, 1440) == 8);
  CHECK(glare_levels(96, 64) == 4);
  CHECK(glare_levels(4000, 7) == 0);
  CHECK(glare_plan(curve, 12, 4, 4, pixel).kept == 1.0);
  CHECK(glare_plan(curve, 12, 3840, 2160, 0.0).kept == 1.0);
  // No surface, no scatter.
  CHECK(glare_plan(curve, 0, 3840, 2160, pixel).kept == 1.0);
}

TEST_CASE("glare: a pixel's tangent is the view's, turned or off its axis") {
  const f32 fov = 1.0f;
  const f64 want = 2.0 * std::tan(0.5) / 1080.0;
  const auto view = [&](Vec3 forward, f32 off_axis) {
    // A clip-to-ray by its columns: the plane one unit ahead, `off_axis` of its width to a side.
    const Vec3 right = normalize(cross(forward, Vec3{0.0f, 1.0f, 0.0f}));
    const Vec3 up = cross(right, forward);
    const f32 tall = std::tan(0.5f * fov);
    const f32 wide = tall * 16.0f / 9.0f;
    const Vec3 columns[4] = {right * wide, up * tall, Vec3{},
                             forward + right * (wide * off_axis)};
    Mat4 m = Mat4::identity();
    for (u32 c = 0; c < 4; ++c) {
      m.at(0, c) = columns[c].x;
      m.at(1, c) = columns[c].y;
      m.at(2, c) = columns[c].z;
    }
    return m;
  };
  CHECK(glare_pixel(view(Vec3{0.0f, 0.0f, -1.0f}, 0.0f), 1080) ==
        doctest::Approx(want).epsilon(1e-5));
  CHECK(glare_pixel(view(normalize(Vec3{0.6f, -0.3f, 0.7f}), 0.4f), 1080) ==
        doctest::Approx(want).epsilon(1e-5));
  CHECK(glare_pixel(view(Vec3{0.0f, 0.0f, -1.0f}, 0.0f), 0) == 0.0);
}

TEST_CASE("glare: the chain keeps a picture's light and an even picture, whatever its size") {
  const GlareCurve curve;
  const u32 sizes[4][2] = {{96, 64}, {97, 61}, {33, 130}, {75, 35}};
  for (const auto& size : sizes) {
    CAPTURE(size[0]);
    CAPTURE(size[1]);
    // Many surfaces, so that an error in a weight is not hidden behind what the source keeps.
    const GlarePlan plan = glare_plan(curve, 40, size[0], size[1], 1.0 / 200.0);
    REQUIRE(plan.levels > 1);
    const glare_reference::Image even =
        glare_reference::spread(glare_reference::image_of(size[0], size[1], 3.0), plan);
    f64 worst = 0.0;
    for (const f64 v : even.texel)
      worst = std::max(worst, std::fabs(v - 3.0));
    CHECK(worst < 1e-12);
    // Points in a corner, on an edge and inside: each one's light comes back whole.
    const u32 places[3][2] = {{size[0] - 1, size[1] - 1}, {size[0] / 2, 0}, {5, size[1] / 3}};
    for (const auto& place : places) {
      glare_reference::Image point = glare_reference::image_of(size[0], size[1], 0.0);
      point.at(static_cast<i32>(place[0]), static_cast<i32>(place[1])) = 1000.0;
      CHECK(glare_reference::total(glare_reference::spread(point, plan)) ==
            doctest::Approx(1000.0).epsilon(1e-10));
    }
  }
}

TEST_CASE("glare: a point's light falls off round it as the law has it") {
  // A 301-pixel square at 1/935 a pixel, a point in its middle: the mean over each ring against the
  // law's. Worked beforehand (2026-12-23): 0.87 to 1.00 from 3 pixels to 30, where the widest image
  // is 45 wide; past two thirds of that the chain falls away from the law.
  const GlareCurve curve;
  constexpr u32 k_side = 301;
  constexpr i32 k_middle = 150;
  const f64 pixel = 1.0 / 935.0;
  const GlarePlan plan = glare_plan(curve, 12, k_side, k_side, pixel);
  REQUIRE(plan.levels == 6);
  glare_reference::Image point = glare_reference::image_of(k_side, k_side, 0.0);
  point.at(k_middle, k_middle) = 1.0;
  const glare_reference::Image out = glare_reference::spread(point, plan);
  const f64 all = glare_lens_share(curve, 12);
  for (const i32 ring : {3, 4, 6, 8, 12, 16, 24, 30}) {
    f64 sum = 0.0;
    u32 count = 0;
    for (i32 y = -ring; y <= ring; ++y)
      for (i32 x = -ring; x <= ring; ++x) {
        const f64 r = std::sqrt(static_cast<f64>(x * x + y * y));
        if (r < ring - 0.5 || r >= ring + 0.5) continue;
        sum += out.at(k_middle + x, k_middle + y) /
               (all * glare_density(curve, r * pixel) * pixel * pixel);
        ++count;
      }
    REQUIRE(count > 0);
    const f64 ratio = sum / count;
    CAPTURE(ring);
    CAPTURE(ratio);
    CHECK(ratio > 0.8);
    CHECK(ratio < 1.2);
  }
}

TEST_CASE("glare: off unless asked for, never on the direct path, and its pipelines with it") {
  RenderSettings settings;
  settings.raster = RasterMode::Vertex;
  gfx::DeviceFeatures features;
  const auto resolve = [&]() {
    ResolvedSettings out;
    resolve_settings(settings, features, nullptr, out);
    return out;
  };
  ScenePipelineFacts facts;
  ScenePipelineOptions options;
  const auto pipelines = [&](const ResolvedSettings& r) {
    u32 count = 0;
    for (const ScenePipeline& p : scene_pipeline_list(facts, r, options))
      count += p.shader == "glare" ? 1u : 0u;
    return count;
  };
  CHECK(resolve().glare == Glare::Off);
  CHECK(pipelines(resolve()) == 0);
  const ScopedTunable on("renderer.display.glare", "lens");
  CHECK(resolve().glare == Glare::Lens);
  CHECK(resolve().glare_surfaces == 12);
  CHECK(pipelines(resolve()) == 3);
  {
    const ScopedTunable surfaces("renderer.display.glare_surfaces", "28");
    CHECK(resolve().glare_surfaces == 28);
  }
  features.mesh_shader = true;  // without it a direct run falls to the vertex tier
  settings.raster = RasterMode::Direct;
  CHECK(resolve().glare == Glare::Off);
}

TEST_CASE("glare: off is no pass, and on is the mirror of the picture without it") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const test::TempDir tmp("engine_glare");
  const ScopedTunable gi("renderer.gi.mode", "off");
  const SceneDesc desc = lamp_scene(tmp.native());
  CaptureChannels channels;
  channels.color = false;
  channels.light = true;
  for (const bool surround : {false, true}) {
    CAPTURE(surround);
    CapturedFrame off;
    {
      Rig rig;
      REQUIRE_MESSAGE(rig.build(gpu.device, desc, surround), rig.error);
      CHECK(rig.renderer.frame_pass_count() == 0);
      REQUIRE_MESSAGE(rig.renderer.capture(down_frame(10), channels, off, &rig.error), rig.error);
    }
    const ScopedTunable glare("renderer.display.glare", "lens");
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, desc, surround), rig.error);
    CHECK(rig.renderer.frame_pass_count() == 1);
    CHECK(rig.renderer.views().size() == (surround ? 3u : 1u));
    CapturedFrame on;
    REQUIRE_MESSAGE(rig.renderer.capture(down_frame(10), channels, on, &rig.error), rig.error);
    hold(against_mirror(rig, off, on));
  }
}

TEST_CASE("glare: over a reconstruction it spreads the picture and never the history") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const test::TempDir tmp("engine_glare_history");
  const ScopedTunable gi("renderer.gi.mode", "off");
  const ScopedTunable mean("renderer.reconstruction.accumulation", "mean");
  const SceneDesc desc = lamp_scene(tmp.native());
  CaptureChannels channels;
  channels.color = false;
  channels.light = true;
  // Three frames, so the third reads what the second left: were the spread picture the history, its
  // light would have been spread three times.
  constexpr u64 k_frames = 3;
  CapturedFrame off;
  {
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, desc, false), rig.error);
    CHECK(rig.renderer.frame_pass_count() == 1);
    for (u64 i = 0; i < k_frames; ++i)
      REQUIRE_MESSAGE(rig.renderer.capture(down_frame(10 + i), channels, off, &rig.error),
                      rig.error);
  }
  const ScopedTunable glare("renderer.display.glare", "lens");
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, desc, false), rig.error);
  CHECK(rig.renderer.frame_pass_count() == 2);
  CapturedFrame on;
  for (u64 i = 0; i < k_frames; ++i)
    REQUIRE_MESSAGE(rig.renderer.capture(down_frame(10 + i), channels, on, &rig.error), rig.error);
  hold(against_mirror(rig, off, on));
}

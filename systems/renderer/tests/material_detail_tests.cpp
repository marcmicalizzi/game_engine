// A detail map on a mesh material (roadmap R468; renderer.md, "A detail map"): the scene's word
// read and refused, laid over a mesh's materials and built once however many wear it, the one
// constant it gives a pipeline; and, on a device, the bytes a scene draws with the switch off, a
// colour that is gone past the fade, the sun pass's answer for a tilted normal, the colour and the
// roughness each laid alike by the resolve and the reference path tracer, and a plane whose fine
// bumps are the detail's alone held to that path tracer from the distance they are drawn at to the
// one they are all roughness at. Every image and mesh is written by the test. The arithmetic is
// domain/gfx's (detail_map_tests.cpp).
#include "test_device.h"

#include <core/math/math.h>
#include <domain/gfx/device.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/image/png.h>
#include <foundation/io/vfs.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/early_pipelines.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/material_detail.h>
#include <systems/renderer/reference.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_pipeline_descs.h>
#include <systems/renderer/scene_pipeline_list.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <numbers>
#include <string>
#include <utility>
#include <vector>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr u32 k_width = 160;
constexpr u32 k_height = 120;
constexpr u32 k_side = 64;  // each detail image's
constexpr u32 k_shaded = static_cast<u32>(gfx::ResolveMode::Shaded);

bool write_bytes(const std::string& path, const void* data, usize size) {
  std::ofstream f(path, std::ios::binary);
  f.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
  return f.good();
}

// The switch set for one scope and put back after it.
struct DetailSwitch {
  tunables::Tunable* tunable = tunables::find("renderer.material.detail_map");
  std::string previous;
  explicit DetailSwitch(bool on) {
    REQUIRE(tunable != nullptr);
    tunable->append_value(previous);
    REQUIRE(tunable->set_from_text(on ? "true" : "false"));
  }
  ~DetailSwitch() {
    if (tunable != nullptr) (void)tunable->set_from_text(previous);
  }
  DetailSwitch(const DetailSwitch&) = delete;
  DetailSwitch& operator=(const DetailSwitch&) = delete;
};

// The files of every case: level ground 40 m a side with one dark, untextured material and its
// coordinates in metres (whole at the corners, so a half float holds them), and the detail's three
// images: 8 x 8 bumps of slope 0.35 at most (normal-filtering.md's plane), a checker of two cells a
// side, and a roughness in two halves.
struct Files {
  test::TempDir tmp;
  std::string mesh;
  std::string normal;
  std::string colour;
  std::string roughness;
  std::string ddc;

  explicit Files(const char* name) : tmp(name) {
    REQUIRE(tmp.ok());
    mesh = tmp.file("ground.gltf");
    normal = tmp.file("normal.png");
    colour = tmp.file("colour.png");
    roughness = tmp.file("roughness.png");
    ddc = tmp.file("ddc");
    write_ground();
    Vector<u8> bumps(k_side * k_side * 4u);
    Vector<u8> checker(k_side * k_side * 4u);
    Vector<u8> halves(k_side * k_side * 4u);
    for (u32 y = 0; y < k_side; ++y)
      for (u32 x = 0; x < k_side; ++x) {
        const u32 p = (y * k_side + x) * 4u;
        const f64 u = 2 * std::numbers::pi * (x + 0.5) / 8.0;
        const f64 v = 2 * std::numbers::pi * (y + 0.5) / 8.0;
        const f64 hu = 0.35 * std::cos(u) * std::sin(v);
        const f64 hv = 0.35 * std::sin(u) * std::cos(v);
        const f64 len = std::sqrt(hu * hu + hv * hv + 1);
        bumps[p] = static_cast<u8>(std::lround((-hu / len * 0.5 + 0.5) * 255));
        bumps[p + 1] = static_cast<u8>(std::lround((hv / len * 0.5 + 0.5) * 255));
        bumps[p + 2] = static_cast<u8>(std::lround((1 / len * 0.5 + 0.5) * 255));
        const u8 cell = ((x / 32) ^ (y / 32)) != 0 ? 220 : 60;
        checker[p] = checker[p + 1] = checker[p + 2] = cell;
        halves[p] = halves[p + 2] = 0;
        halves[p + 1] = x < k_side / 2 ? 100 : 200;
        bumps[p + 3] = checker[p + 3] = halves[p + 3] = 255;
      }
    const auto write = [](const std::string& path, const Vector<u8>& rgba) {
      REQUIRE(image::write_png(path, k_side, k_side, 4, {rgba.data(), rgba.size()}) ==
              io::Status::Ok);
    };
    write(normal, bumps);
    write(colour, checker);
    write(roughness, halves);
  }

  void write_ground() const {
    // Four vertices: position, normal, UV, each its own view; then the indices.
    const f32 h = 20.0f;
    const f32 positions[12] = {-h, 0, h, h, 0, h, h, 0, -h, -h, 0, -h};
    const f32 normals[12] = {0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0};
    const f32 uvs[8] = {0, 40, 40, 40, 40, 0, 0, 0};
    const u32 indices[6] = {0, 1, 2, 0, 2, 3};
    std::vector<u8> bin(152);
    std::memcpy(bin.data(), positions, 48);
    std::memcpy(bin.data() + 48, normals, 48);
    std::memcpy(bin.data() + 96, uvs, 32);
    std::memcpy(bin.data() + 128, indices, 24);
    REQUIRE(write_bytes(tmp.file("ground.bin"), bin.data(), bin.size()));
    const std::string json =
        R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)"
        R"("meshes":[{"primitives":[{"attributes":{"POSITION":0,"NORMAL":1,"TEXCOORD_0":2},)"
        R"("indices":3,"material":0}]}],)"
        R"("materials":[{"pbrMetallicRoughness":{"baseColorFactor":[0.2,0.2,0.2,1],)"
        R"("metallicFactor":0,"roughnessFactor":0.7}}],)"
        R"("accessors":[)"
        R"({"bufferView":0,"componentType":5126,"count":4,"type":"VEC3",)"
        R"("min":[-20,0,-20],"max":[20,0,20]},)"
        R"({"bufferView":1,"componentType":5126,"count":4,"type":"VEC3"},)"
        R"({"bufferView":2,"componentType":5126,"count":4,"type":"VEC2"},)"
        R"({"bufferView":3,"componentType":5125,"count":6,"type":"SCALAR"}],)"
        R"("bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":48},)"
        R"({"buffer":0,"byteOffset":48,"byteLength":48},)"
        R"({"buffer":0,"byteOffset":96,"byteLength":32},)"
        R"({"buffer":0,"byteOffset":128,"byteLength":24}],)"
        R"("buffers":[{"uri":"ground.bin","byteLength":152}]})";
    REQUIRE(write_bytes(mesh, json.data(), json.size()));
  }

  // The ground `count` times over (one file, so one description's worth of images), each with
  // `detail` on its material.
  SceneDesc scene(const Vector<MaterialDetail>& detail, u32 count = 1) const {
    SceneDesc desc;
    desc.cache = true;
    desc.ddc = ddc;
    for (u32 m = 0; m < count; ++m) {
      desc.meshes.push_back(mesh);
      SceneMeshInfo info;
      info.name = "ground" + std::to_string(m);
      info.detail = detail;
      desc.mesh_info.push_back(std::move(info));
      SceneInstance instance;
      instance.mesh = m;
      instance.origin = WorldPos{100.0 * m, 0.0, 0.0};
      desc.instances.push_back(instance);
    }
    return desc;
  }
};

// A repeat of the detail in half a metre: the bumps 6.25 cm across.
MaterialDetail bumps_of(const Files& files) {
  MaterialDetail detail;
  detail.normal = files.normal;
  detail.repeats = 2.0f;
  return detail;
}

u32 constant_of(const gfx::Specialization& spec, u32 id) {
  for (u32 i = 0; i < spec.count; ++i)
    if (spec.ids[i] == id) return spec.values[i];
  return ~0u;  // not given
}

struct Rig {
  SceneData data;
  GpuScene scene;
  SceneRenderer renderer;
  ResolvedSettings resolved;
  bool made = false;

  // False with a message where this device draws nothing the settings ask for.
  bool build(const gfx::Device& device, const SceneDesc& desc, const RenderSettings& settings) {
    std::string error;
    REQUIRE_MESSAGE(load_scene(desc, data, error), error);
    resolve_settings(settings, device.features(), &data, resolved);
    if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
      MESSAGE("rendering unavailable on this device");
      return false;
    }
    REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
    SceneRenderer::Desc rd;
    rd.width = k_width;
    rd.height = k_height;
    REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);
    made = true;
    return true;
  }
  CapturedFrame shot(const Camera& camera, u32 view_mode) {
    FrameDesc frame;
    frame.camera = camera;
    frame.view_mode = view_mode;
    CapturedFrame out;
    std::string error;
    REQUIRE_MESSAGE(renderer.capture(frame, CaptureChannels{}, out, &error), error);
    return out;
  }
  ~Rig() {
    if (!made) return;
    renderer.destroy();
    scene.destroy();
  }
};

u32 differing(const CapturedFrame& a, const CapturedFrame& b) {
  REQUIRE(a.color.size() == b.color.size());
  u32 count = 0;
  for (u32 p = 0; p + 3 < a.color.size(); p += 4)
    count += std::memcmp(&a.color[p], &b.color[p], 4) != 0 ? 1u : 0u;
  return count;
}

// The picture's linear light, every channel: both pictures end on the sRGB encode.
Vector<f64> linear_picture(const Vector<u8>& rgba) {
  Vector<f64> out;
  for (u32 i = 0; i < rgba.size(); ++i) {
    if (i % 4 == 3) continue;
    const f64 c = static_cast<f64>(rgba[i]) / 255.0;
    out.push_back(c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4));
  }
  return out;
}
f64 mean_of(const Vector<f64>& a) {
  f64 sum = 0.0;
  for (const f64 v : a)
    sum += v;
  return sum / static_cast<f64>(a.size());
}
f64 rmse(const Vector<f64>& a, const Vector<f64>& b) {
  REQUIRE(a.size() == b.size());
  f64 sum = 0.0;
  for (u32 i = 0; i < a.size(); ++i)
    sum += (a[i] - b[i]) * (a[i] - b[i]);
  return std::sqrt(sum / static_cast<f64>(a.size()));
}

// Almost straight down from `height`, so one footprint covers the picture.
Camera above(f64 height) {
  Camera camera;
  camera.position = WorldPos{0.0, height, 0.1 * height};
  camera.target = WorldPos{0.0, 0.0, 0.0};
  camera.fov_y = static_cast<f32>(20.0 * std::numbers::pi / 180.0);
  camera.znear = 0.01f;
  return camera;
}

}  // namespace

TEST_CASE("detail map: entries lie over a mesh's materials in order, one past the last refused") {
  Vector<MaterialDetail> asked;
  MaterialDetail every;
  every.normal = "a.png";
  MaterialDetail second = every;
  second.material = 1;
  asked.push_back(every);
  asked.push_back(second);
  Vector<u32> entry_of;
  std::string error;
  REQUIRE(apply_mesh_detail(asked, 3, entry_of, error));
  REQUIRE(entry_of.size() == 3);
  CHECK(entry_of[0] == 0u);
  CHECK(entry_of[1] == 1u);
  CHECK(entry_of[2] == 0u);
  REQUIRE(apply_mesh_detail({}, 2, entry_of, error));
  REQUIRE(entry_of.size() == 2);
  CHECK(entry_of[0] == ~0u);
  asked[1].material = 3;
  CHECK_FALSE(apply_mesh_detail(asked, 3, entry_of, error));
  CHECK(error.find("detail names material 3 of 3") != std::string::npos);
  CHECK(entry_of.size() == 2);  // untouched
}

TEST_CASE("scene file: a mesh's detail is read, and one out of its range refused by name") {
  const test::TempDir tmp("renderer_detail_read");
  REQUIRE(tmp.ok());
  const std::string path = tmp.file("scene.json");
  const auto read = [&](const std::string& entry, SceneDesc& desc, std::string& error) {
    const std::string text = R"({"format":"engine.scene.v1","name":"detail-read",)"
                             R"("meshes":[{"name":"a","path":"a.glb","detail":[)" +
                             entry + R"(]}],"instances":[{"mesh":0}]})";
    REQUIRE(write_bytes(path, text.data(), text.size()));
    return read_scene_file(path, desc, error);
  };
  std::string error;
  SceneDesc plain;
  REQUIRE_MESSAGE(read("", plain, error), error);
  REQUIRE(plain.mesh_info.size() == 1);
  CHECK(plain.mesh_info[0].detail.empty());
  SceneDesc asked;
  REQUIRE_MESSAGE(read(R"({"normal":"grain.png"},{"material":2,"base_color":"c.png",)"
                       R"("roughness":"r.png","repeats":6,"normal_scale":0.5,)"
                       R"("colour_strength":0.25,"roughness_strength":0.75,)"
                       R"("fade_start":0.01,"fade_end":0.1})",
                       asked, error),
                  error);
  REQUIRE(asked.mesh_info.size() == 1);
  REQUIRE(asked.mesh_info[0].detail.size() == 2);
  // The defaults of the schema are the struct's own.
  MaterialDetail expected;
  const MaterialDetail& first = asked.mesh_info[0].detail[0];
  expected.normal = first.normal;
  CHECK(first == expected);
  CHECK(first.normal.find("grain.png") != std::string::npos);
  CHECK(first.normal.size() > std::string("grain.png").size());  // beside the scene file
  const MaterialDetail& second = asked.mesh_info[0].detail[1];
  CHECK(second.material == 2);
  CHECK(second.normal.empty());
  CHECK(second.repeats == 6.0f);
  CHECK(second.normal_scale == 0.5f);
  CHECK(second.colour_strength == 0.25f);
  CHECK(second.roughness_strength == 0.75f);
  CHECK(second.fade_start == 0.01f);
  CHECK(second.fade_end == 0.1f);
  const std::pair<const char*, const char*> refused[] = {
      {R"({})", "at least one names an image"},
      {R"({"normal":"n.png","material":-2})", "material must be"},
      {R"({"normal":"n.png","repeats":0})", "repeats must be"},
      {R"({"normal":"n.png","repeats":2000})", "repeats must be"},
      {R"({"normal":"n.png","normal_scale":9})", "normal_scale must be"},
      {R"({"normal":"n.png","colour_strength":1.5})", "colour_strength must be"},
      {R"({"normal":"n.png","roughness_strength":-1})", "roughness_strength must be"},
      {R"({"normal":"n.png","fade_start":0.5,"fade_end":0.5})", "fade_start and fade_end"},
      {R"({"normal":"n.png","fade_end":1.5})", "fade_start and fade_end"},
  };
  for (const auto& [entry, reason] : refused) {
    CAPTURE(std::string(entry));
    SceneDesc bad;
    error.clear();
    CHECK_FALSE(read(entry, bad, error));
    CHECK_MESSAGE(error.find("detail.") != std::string::npos, error);
    CHECK_MESSAGE(error.find(reason) != std::string::npos, error);
  }
  MaterialDetail nan;
  nan.normal = "n.png";
  nan.repeats = std::numeric_limits<f32>::quiet_NaN();
  CHECK(check_material_detail(nan) != nullptr);
}

TEST_CASE("detail map: a scene with none gives no pipeline the constant, and one gives one") {
  for (const bool shadows : {false, true}) {
    for (const bool water : {false, true}) {
      CAPTURE(shadows);
      CAPTURE(water);
      ScenePipelineFacts facts;
      facts.water = water;
      const ResolvePipelineChoice off = resolve_pipeline_choice(facts, shadows, 0);
      const gfx::Specialization bounce_off = scene_gi_sample_specialization(facts, 0, 0);
      facts.detail_map = true;
      const ResolvePipelineChoice on = resolve_pipeline_choice(facts, shadows, 0);
      const gfx::Specialization bounce_on = scene_gi_sample_specialization(facts, 0, 0);
      CHECK(constant_of(off.specialization, gfx::k_spec_scene_detail_map) == ~0u);
      CHECK(constant_of(on.specialization, gfx::k_spec_scene_detail_map) == 1u);
      CHECK(std::string(on.module) == std::string(off.module));
      REQUIRE(on.specialization.count == off.specialization.count + 1u);
      for (u32 i = 0; i < off.specialization.count; ++i) {
        CHECK(constant_of(on.specialization, off.specialization.ids[i]) ==
              off.specialization.values[i]);
      }
      // The bounce reads the base alone, which is the detail's mean.
      CHECK(bounce_on.count == bounce_off.count);
      CHECK(constant_of(bounce_on, gfx::k_spec_scene_detail_map) == ~0u);
    }
  }
  // The sun pass leaves a pixel unasked by its normal, which a detail tilts; the half pass asks for
  // every block it takes, whatever the normal.
  for (const bool held : {false, true}) {
    CAPTURE(held);
    ScenePipelineFacts facts;
    facts.detail_map = held;
    ResolvedSettings traced;
    traced.shadows = true;
    ScenePipelineOptions options;
    options.diagnose = gfx::k_resolve_diagnose_sun_pass;
    u32 sun_passes = 0;
    for (const ScenePipelineDesc& d :
         describe_scene_pipelines(facts, traced, options, gfx::Format::R8G8B8A8Unorm)) {
      const u32 given = constant_of(d.specialization, gfx::k_spec_scene_detail_map);
      if (d.slot == ScenePipelineSlot::sun_pass) {
        ++sun_passes;
        CHECK(given == (held ? 1u : ~0u));
      }
      if (d.slot == ScenePipelineSlot::half_sun) CHECK(given == ~0u);
    }
    CHECK(sun_passes == 1u);
    // The pipeline queue, which makes the same pass again for a tile's facts, takes this word too.
    const gfx::Specialization word =
        sun_pass_specialization(scene_fact_specialization(facts), facts);
    CHECK(constant_of(word, gfx::k_spec_scene_detail_map) == (held ? 1u : ~0u));
  }
  // The early compile reads the switch and the scene's own list, as the load will.
  SceneDesc desc;
  desc.mesh_info.push_back(SceneMeshInfo{});
  ResolvedSettings resolved;
  const gfx::Format format = gfx::Format::R8G8B8A8Unorm;
  {
    const DetailSwitch on(true);
    CHECK_FALSE(predict_resolve_variant(desc, resolved, format).detail_map);
  }
  MaterialDetail detail;
  detail.normal = "n.png";
  desc.mesh_info[0].detail.push_back(detail);
  {
    const DetailSwitch off(false);
    CHECK_FALSE(predict_resolve_variant(desc, resolved, format).detail_map);
  }
  const DetailSwitch on(true);
  CHECK(predict_resolve_variant(desc, resolved, format).detail_map);
}

TEST_CASE("detail map: a load builds one set however many meshes wear it, and none when off") {
  const Files files("renderer_detail_load");
  MaterialDetail detail = bumps_of(files);
  detail.base_color = files.colour;
  detail.roughness = files.roughness;
  std::string error;
  {
    const DetailSwitch off(false);
    SceneData data;
    REQUIRE_MESSAGE(load_scene(files.scene({detail}, 2), data, error), error);
    CHECK(data.detail_maps.empty());
    for (const SourceMesh& source : data.sources)
      CHECK(source.material_detail.empty());
    // A wrong index is the scene's fault whether or not the switch is on.
    MaterialDetail past = detail;
    past.material = 1;
    SceneData refused;
    CHECK_FALSE(load_scene(files.scene({past}), refused, error));
    CHECK_MESSAGE(error.find("detail names material 1 of 1") != std::string::npos, error);
  }
  const DetailSwitch on(true);
  SceneData data;
  REQUIRE_MESSAGE(load_scene(files.scene({detail}, 2), data, error), error);
  REQUIRE(data.detail_maps.size() == 1);
  const SceneDetailMap& map = data.detail_maps[0];
  CHECK(map.ready);
  CHECK(map.base_color_key != 0u);
  CHECK(map.normal_key != 0u);
  CHECK(map.roughness_key != 0u);
  CHECK(map.base_color_key != map.roughness_key);
  REQUIRE(data.sources.size() == 2);
  for (const SourceMesh& source : data.sources) {
    REQUIRE(source.material_detail.size() >= 1);
    CHECK(source.material_detail[0] == 0u);
  }
  // An image that is not there leaves the set unready; the scene still loads.
  MaterialDetail missing = bumps_of(files);
  missing.normal = files.tmp.file("missing.png");
  SceneData without;
  const bool loaded = load_scene(files.scene({missing}), without, error);
  CHECK_MESSAGE(loaded, error);
  if (loaded) {
    REQUIRE(without.detail_maps.size() == 1);
    CHECK_FALSE(without.detail_maps[0].ready);
  }
}

TEST_CASE("renderer: a detail map off draws the bytes of a scene with none, and is gone when far") {
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("no device: " << error);
    return;
  }
  if (!device.features().texture_compression_bc) {
    MESSAGE("no BC textures: a detail map's images are built ones");
    device.destroy();
    return;
  }
  {
    const Files files("renderer_detail_bytes");
    MaterialDetail detail = bumps_of(files);
    detail.base_color = files.colour;
    detail.roughness = files.roughness;
    RenderSettings settings;
    settings.shadows = ShadowMode::Off;
    constexpr u32 k_albedo = static_cast<u32>(gfx::ResolveMode::Albedo);
    Rig none;
    Rig off;
    Rig on;
    bool built = false;
    {
      const DetailSwitch asked(true);
      built = none.build(device, files.scene({}), settings);
    }
    if (built) {
      {
        const DetailSwitch asked(false);
        REQUIRE(off.build(device, files.scene({detail}), settings));
      }
      {
        const DetailSwitch asked(true);
        REQUIRE(on.build(device, files.scene({detail}), settings));
      }
      CHECK_FALSE(none.scene.has_detail_maps());
      CHECK_FALSE(off.scene.has_detail_maps());
      REQUIRE(on.scene.has_detail_maps());
      CHECK(off.scene.texture_bytes() == none.scene.texture_bytes());
      CHECK(on.scene.texture_bytes() > none.scene.texture_bytes());
      // A pixel is 0.6 % of a repeat at 1 m, under the fade, and 4.7 % at 8 m, past it.
      for (const f64 height : {1.0, 8.0}) {
        CAPTURE(height);
        for (const u32 mode : {k_shaded, k_albedo}) {
          CAPTURE(mode);
          CHECK(differing(none.shot(above(height), mode), off.shot(above(height), mode)) == 0u);
        }
      }
      const u32 at_hand = differing(none.shot(above(1.0), k_albedo), on.shot(above(1.0), k_albedo));
      const u32 far_off = differing(none.shot(above(8.0), k_albedo), on.shot(above(8.0), k_albedo));
      MESSAGE("albedo that differs from the base's: at 1 m " << at_hand << " of "
                                                              << k_width * k_height << ", at 8 m "
                                                              << far_off);
      CHECK(at_hand > k_width * k_height / 2u);
      CHECK(far_off == 0u);
    }
  }
  device.destroy();
}

TEST_CASE("renderer: the sun pass asks for a normal a detail map tilted, byte for byte") {
  // The sun 6 degrees under level ground: the ground's own normal faces away from it, and the
  // detail's slopes (0.35 at most, 19 degrees) face it on a good part of the picture. Those pixels'
  // rays meet the ground itself. A pass that judged them by the ground's normal would leave them
  // unasked, which reads lit: the picture with no shadow at all, which is the witness here.
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("no device: " << error);
    return;
  }
  if (!device.features().texture_compression_bc) {
    MESSAGE("no BC textures: a detail map's images are built ones");
    device.destroy();
    return;
  }
  {
    struct Restore {
      ~Restore() { (void)tunables::apply_overrides("renderer.shadow.sun_pass=false"); }
    } restore;
    const Files files("renderer_detail_sun_pass");
    const DetailSwitch asked(true);
    RenderSettings settings;
    settings.lights = false;
    settings.shadows = ShadowMode::RayTraced;
    settings.sun_azimuth_deg = -90.0f;
    settings.sun_elevation_deg = -6.0f;
    Rig inside;
    Rig passed;
    Rig unshadowed;
    REQUIRE(tunables::apply_overrides("renderer.shadow.sun_pass=false"));
    if (inside.build(device, files.scene({bumps_of(files)}), settings)) {
      REQUIRE(tunables::apply_overrides("renderer.shadow.sun_pass=true"));
      REQUIRE(passed.build(device, files.scene({bumps_of(files)}), settings));
      REQUIRE(tunables::apply_overrides("renderer.shadow.sun_pass=false"));
      settings.shadows = ShadowMode::Off;
      REQUIRE(unshadowed.build(device, files.scene({bumps_of(files)}), settings));
      // The two pictures are the same bytes where the pass never ran, too: it is in one renderer,
      // and not in the other.
      REQUIRE(passed.renderer.sun_pass_built());
      REQUIRE_FALSE(inside.renderer.sun_pass_built());
      REQUIRE(passed.scene.has_detail_maps());
      const CapturedFrame own = inside.shot(above(1.0), k_shaded);
      const u32 leaked = differing(own, unshadowed.shot(above(1.0), k_shaded));
      const u32 moved = differing(own, passed.shot(above(1.0), k_shaded));
      MESSAGE("lit but for their own ground: " << leaked << " of " << k_width * k_height
                                               << "; moved by the sun pass: " << moved);
      REQUIRE_MESSAGE(leaked > k_width * k_height / 10u,
                      "the detail's slopes face a sun that the ground itself hides");
      CHECK(moved == 0u);
    }
  }
  device.destroy();
}

TEST_CASE("renderer: the path tracer lays a detail's colour and roughness as the resolve does") {
  // Each channel alone, at 1 m, where the detail is whole: what laying it changes in the traced
  // picture against what it changes in the drawn one. The change and not the picture, so that
  // whatever the two integrators already differ by on the bare ground is in neither. The sun stands
  // where level ground mirrors it into the eye, so the lobe's width shows as well as the colour.
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("no device: " << error);
    return;
  }
  if (!device.features().texture_compression_bc) {
    MESSAGE("no BC textures: a detail map's images are built ones");
    device.destroy();
    return;
  }
  {
    const Files files("renderer_detail_channels");
    const DetailSwitch asked(true);
    RenderSettings settings;
    settings.lights = false;
    settings.shadows = ShadowMode::RayTraced;  // so that the frame builds what the reference traces
    settings.sun_azimuth_deg = -90.0f;
    settings.sun_elevation_deg = 84.0f;
    Rig plain;
    bool built = plain.build(device, files.scene({}), settings);
    std::string why;
    if (built && !reference_available(plain.resolved, device, &why)) {
      MESSAGE("no reference here: " << why);
      built = false;
    }
    if (built) {
      const Camera camera = above(1.0);
      const auto drawn = [&](Rig& rig) { return linear_picture(rig.shot(camera, k_shaded).color); };
      const auto traced = [&](Rig& rig) {
        ReferenceRenderer reference;
        REQUIRE_MESSAGE(reference.create(device, rig.scene, rig.renderer, {}, &error), error);
        ReferenceSettings rs;
        rs.spp = 256;
        rs.max_bounces = 1;
        ReferenceFrame frame;
        REQUIRE_MESSAGE(reference.render(camera, rs, frame, &error), error);
        reference.destroy();
        return linear_picture(frame.color);
      };
      const auto change = [](const Vector<f64>& from, const Vector<f64>& to) {
        REQUIRE(from.size() == to.size());
        Vector<f64> out;
        for (u32 i = 0; i < from.size(); ++i)
          out.push_back(to[i] - from[i]);
        return out;
      };
      const Vector<f64> plain_drawn = drawn(plain);
      const Vector<f64> plain_traced = traced(plain);
      MaterialDetail colour;
      colour.base_color = files.colour;
      colour.repeats = 2.0f;
      MaterialDetail roughness;
      roughness.roughness = files.roughness;
      roughness.repeats = 2.0f;
      for (const bool tinted : {true, false}) {
        CAPTURE(tinted);
        Rig worn;
        REQUIRE(worn.build(device, files.scene({tinted ? colour : roughness}), settings));
        REQUIRE(worn.scene.has_detail_maps());
        const Vector<f64> worn_traced = traced(worn);
        const Vector<f64> in_trace = change(plain_traced, worn_traced);
        const Vector<f64> in_picture = change(plain_drawn, drawn(worn));
        const f64 size = rmse(worn_traced, plain_traced);
        const f64 apart = rmse(in_picture, in_trace);
        const std::string laid = tinted ? "colour" : "roughness";
        MESSAGE("mean linear, traced bare " << mean_of(plain_traced) << "; the " << laid
                                            << " changes it by " << size
                                            << " (RMS), and the drawn picture within " << apart
                                            << " of that");
        // A path tracer that left the channel out would change by its noise alone.
        CHECK(size > 0.05 * mean_of(plain_traced));
        CHECK(apart < 0.5 * size);
      }
    }
  }
  device.destroy();
}

TEST_CASE("renderer: a detail map is nearer the path tracer than its base alone at every distance") {
  // normal-filtering.md's plane with its bumps in the detail map and nothing in the base: level
  // ground under a low sun straight ahead, seen at the sun's own elevation, so the glint lies on
  // the picture. At 0.25 m the bumps are drawn whole, at 1 m most of the picture is inside the
  // fade, and from 4 m no map is read and the whole pattern is in the roughness. The truth reads
  // the detail at level 0, 256 jittered samples a pixel.
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("no device: " << error);
    return;
  }
  if (!device.features().texture_compression_bc) {
    MESSAGE("no BC textures: a detail map's images are built ones");
    device.destroy();
    return;
  }
  {
    const Files files("renderer_detail_reference");
    RenderSettings settings;
    settings.lights = false;
    settings.shadows = ShadowMode::RayTraced;  // so that the frame builds what the reference traces
    settings.sun_azimuth_deg = -90.0f;
    settings.sun_elevation_deg = 12.0f;
    Rig plain;
    Rig worn;
    bool built = plain.build(device, files.scene({}), settings);
    if (built) {
      const DetailSwitch on(true);
      built = worn.build(device, files.scene({bumps_of(files)}), settings);
    }
    std::string why;
    if (built && !reference_available(worn.resolved, device, &why)) {
      MESSAGE("no reference here: " << why);
      built = false;
    }
    if (built) {
      REQUIRE(worn.scene.has_detail_maps());
      ReferenceRenderer reference;
      REQUIRE_MESSAGE(reference.create(device, worn.scene, worn.renderer, {}, &error), error);
      const f64 tilt = std::tan(12.0 * std::numbers::pi / 180.0);
      for (const f64 distance : {0.25, 0.5, 1.0, 2.0, 4.0, 8.0}) {
        Camera camera;
        camera.position = WorldPos{0.0, distance * tilt, 0.0};
        camera.target = WorldPos{0.0, 0.0, -distance};
        camera.fov_y = static_cast<f32>(20.0 * std::numbers::pi / 180.0);
        camera.znear = 0.01f;
        ReferenceSettings rs;
        rs.spp = 256;
        rs.max_bounces = 1;
        ReferenceFrame traced;
        REQUIRE_MESSAGE(reference.render(camera, rs, traced, &error), error);
        const Vector<f64> truth = linear_picture(traced.color);
        const Vector<f64> with = linear_picture(worn.shot(camera, k_shaded).color);
        const Vector<f64> without = linear_picture(plain.shot(camera, k_shaded).color);
        const f64 light = mean_of(truth);
        const f64 off_with = std::abs(mean_of(with) - light);
        const f64 off_without = std::abs(mean_of(without) - light);
        MESSAGE("distance " << distance << " m: mean linear, traced " << light << ", with "
                            << mean_of(with) << ", without " << mean_of(without) << "; RMSE, with "
                            << rmse(with, truth) << ", without " << rmse(without, truth));
        CAPTURE(distance);
        CHECK(rmse(with, truth) < rmse(without, truth));
        // The picture's light too, which is what a step at the fade would move.
        CHECK(off_with < off_without);
      }
      reference.destroy();
    }
  }
  device.destroy();
}

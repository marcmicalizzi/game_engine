// A scene's projected decals (roadmap R467; docs/subsystems/renderer.md, "Projected decals").
//
// The promise every reader is held to is one sentence: **a surface under a decal is the surface of
// a material written with the blend**. So the device cases draw a scene twice, the floor's look
// given once by a decal over it and once by a material written with what `decal_reference.h` makes
// of the two, and compare the pictures: as the eye sees it by the rasterizer and by the rays, in
// the pane that reflects it, in the light it bounces, and through the reference path tracer.
//
// The other half needs no device: the scene file's list and its refusals, and that a scene with
// none gives no pipeline the constant and asks for no room.
#include "test_device.h"

#include <domain/gfx/decal.h>
#include <domain/gfx/device.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/image/png.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/decals.h>
#include <systems/renderer/early_pipelines.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/reference.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_pipeline_descs.h>
#include <systems/renderer/scene_pipeline_list.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <decal_reference.h>
#include <fstream>
#include <span>
#include <string>
#include <utility>
#include <vector>

using namespace engine;
using namespace engine::renderer;

namespace {

bool write_file(const std::string& path, const void* data, usize bytes) {
  std::ofstream f(path, std::ios::binary);
  f.write(static_cast<const char*>(data), static_cast<std::streamsize>(bytes));
  return f.good();
}
bool write_text(const std::string& path, const std::string& text) {
  return write_file(path, text.data(), text.size());
}

std::string slashes(std::string s) {
  for (char& c : s)
    if (c == '\\') c = '/';
  return s;
}

// A float in the digits that read back to it.
std::string exact(f32 v) {
  char text[32];
  std::snprintf(text, sizeof(text), "%.9g", static_cast<double>(v));
  return text;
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

struct Look {
  Vec3 color;
  f32 roughness = 0.9f;
  f32 metallic = 0.0f;
  const char* normal = nullptr;  // a normal map's file beside it
  const char* image = nullptr;   // a base colour image's, whose alpha is a decal's shape
};

// A square of half a unit's half-width at y = 0 facing up, its UV along +x and +z as a decal's box
// lays its image, of one material.
bool write_square(const test::TempDir& tmp, const std::string& name, const Look& look) {
  std::vector<u8> bin;
  const Vec3 corners[4] = {{-0.5f, 0.0f, 0.5f}, {0.5f, 0.0f, 0.5f}, {0.5f, 0.0f, -0.5f},
                           {-0.5f, 0.0f, -0.5f}};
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
    put_f32(bin, p.x + 0.5f);
    put_f32(bin, p.z + 0.5f);
  }
  for (const u32 i : {0u, 1u, 2u, 0u, 2u, 3u})
    put_u32(bin, i);
  if (!write_file(tmp.file(name + ".bin"), bin.data(), bin.size())) return false;

  std::string material = R"({"pbrMetallicRoughness":{"baseColorFactor":[)" + exact(look.color.x) +
                         "," + exact(look.color.y) + "," + exact(look.color.z) +
                         R"(,1],"metallicFactor":)" + exact(look.metallic) +
                         R"(,"roughnessFactor":)" + exact(look.roughness);
  std::string images;
  u32 textures = 0;
  const auto texture = [&](const char* file) {
    if (textures != 0) images += ",";
    images += std::string(R"({"uri":")") + file + R"("})";
    return std::to_string(textures++);
  };
  if (look.image != nullptr)
    material += R"(,"baseColorTexture":{"index":)" + texture(look.image) + "}";
  material += "}";
  if (look.normal != nullptr)
    material += R"(,"normalTexture":{"index":)" + texture(look.normal) + "}";
  if (look.image != nullptr) material += R"(,"alphaMode":"BLEND")";
  material += "}";
  std::string sources;
  for (u32 i = 0; i < textures; ++i)
    sources += (i != 0 ? "," : "") + std::string(R"({"source":)") + std::to_string(i) + "}";

  std::string json =
      R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)"
      R"("meshes":[{"primitives":[{"attributes":{"POSITION":0,"NORMAL":1,"TEXCOORD_0":2},)"
      R"("indices":3,"material":0}]}],"materials":[)" +
      material + "],";
  if (textures != 0) json += R"("textures":[)" + sources + R"(],"images":[)" + images + "],";
  json +=
      R"("accessors":[{"bufferView":0,"componentType":5126,"count":4,"type":"VEC3",)"
      R"("min":[-0.5,0,-0.5],"max":[0.5,0,0.5]},)"
      R"({"bufferView":1,"componentType":5126,"count":4,"type":"VEC3"},)"
      R"({"bufferView":2,"componentType":5126,"count":4,"type":"VEC2"},)"
      R"({"bufferView":3,"componentType":5125,"count":6,"type":"SCALAR"}],)"
      R"("bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":48},)"
      R"({"buffer":0,"byteOffset":48,"byteLength":48},)"
      R"({"buffer":0,"byteOffset":96,"byteLength":32},)"
      R"({"buffer":0,"byteOffset":128,"byteLength":24}],"buffers":[{"uri":")" +
      name + R"(.bin","byteLength":152}]})";
  return write_text(tmp.file(name + ".gltf"), json);
}

// An image of one texel's value all over.
bool write_flat(const std::string& path, u8 r, u8 g, u8 b, u8 a) {
  std::vector<u8> pixels;
  for (u32 i = 0; i < 16 * 16; ++i)
    pixels.insert(pixels.end(), {r, g, b, a});
  Vector<u8> png;
  if (!image::encode_png(16, 16, 4, std::span<const u8>(pixels.data(), pixels.size()), png))
    return false;
  return write_file(path, png.data(), png.size());
}

// ---- the scene ----------------------------------------------------------------------------------
//
// A floor, a smooth dark pane standing across its far end, and a pale wall beside it facing the
// eye, which no decal touches: what the floor's light falls on.

constexpr u32 k_floor = 0;
constexpr u32 k_pane = 1;
constexpr u32 k_wall = 2;

const Look k_stone{Vec3{0.6f, 0.55f, 0.5f}, 0.9f};
const Look k_red{Vec3{0.8f, 0.1f, 0.05f}, 0.7f};
const Look k_blue{Vec3{0.05f, 0.2f, 0.7f}, 0.8f};
constexpr f32 k_opacity = 0.6f;

// The meshes, each scene loading them all, so that two scenes differ by what is asked and not by
// what is loaded.
enum Mesh : u32 {
  k_mesh_stone,
  k_mesh_red,
  k_mesh_blue,
  k_mesh_red_on_stone,       // written with the reference's blend at `k_opacity`
  k_mesh_blue_on_red_stone,  // and of both, the blue one last
  k_mesh_bumped,             // the stone with a normal map
  k_mesh_clear,              // red whose image is clear all over
  k_mesh_pane,
  k_mesh_wall,
};

decal_ref::Surface surface_of(const Look& look) {
  decal_ref::Surface s;
  s.albedo = brdf_ref::dvec3(look.color);
  s.roughness = static_cast<double>(look.roughness);
  s.metallic = static_cast<double>(look.metallic);
  s.normal = {0.0, 1.0, 0.0};
  return s;
}
// What a surface of `below` is under a decal of `above`, as a material.
Look under(const Look& below, const Look& above, f32 opacity) {
  decal_ref::Box box;
  box.opacity = static_cast<double>(opacity);
  const decal_ref::Surface from = surface_of(above);
  decal_ref::Layer layer;
  layer.albedo = from.albedo;
  layer.roughness = from.roughness;
  layer.metallic = from.metallic;
  const decal_ref::Surface s =
      decal_ref::over(box, layer, false, {}, {0.0, 1.0, 0.0}, surface_of(below));
  Look out;
  out.color = Vec3{static_cast<f32>(s.albedo.x), static_cast<f32>(s.albedo.y),
                   static_cast<f32>(s.albedo.z)};
  out.roughness = static_cast<f32>(s.roughness);
  out.metallic = static_cast<f32>(s.metallic);
  return out;
}

DecalDesc decal_of(u32 mesh, Vec3 at, Vec3 size, f32 opacity) {
  DecalDesc d;
  d.name = "d" + std::to_string(mesh);
  d.mesh = mesh;
  d.position = WorldPos{static_cast<f64>(at.x), static_cast<f64>(at.y), static_cast<f64>(at.z)};
  d.size = size;
  d.opacity = opacity;
  return d;
}
// Over the whole floor and nothing else: the pane and the wall stand across its +y.
DecalDesc over_floor(u32 mesh, f32 opacity) {
  return decal_of(mesh, Vec3{0.0f, 0.0f, 0.0f}, Vec3{30.0f, 0.5f, 30.0f}, opacity);
}

struct Fixture {
  const test::TempDir& tmp;

  explicit Fixture(const test::TempDir& dir) : tmp(dir) {
    REQUIRE(write_flat(tmp.file("bump.png"), 66, 150, 230, 255));
    REQUIRE(write_flat(tmp.file("clear.png"), 255, 255, 255, 0));
    const Look once = under(k_stone, k_red, k_opacity);
    Look bumped = k_stone;
    bumped.normal = "bump.png";
    Look clear = k_red;
    clear.image = "clear.png";
    REQUIRE(write_square(tmp, "stone", k_stone));
    REQUIRE(write_square(tmp, "red", k_red));
    REQUIRE(write_square(tmp, "blue", k_blue));
    REQUIRE(write_square(tmp, "red_on_stone", once));
    REQUIRE(write_square(tmp, "blue_on_red_stone", under(once, k_blue, k_opacity)));
    REQUIRE(write_square(tmp, "bumped", bumped));
    REQUIRE(write_square(tmp, "clear", clear));
    REQUIRE(write_square(tmp, "pane", Look{Vec3{0.04f, 0.04f, 0.04f}, 0.05f}));
    REQUIRE(write_square(tmp, "wall", Look{Vec3{0.8f, 0.8f, 0.8f}, 0.9f}));
  }

  // The scene with a floor of `floor`, its origin at `at`.
  SceneDesc scene(u32 floor, WorldPos at = WorldPos{}) const {
    SceneDesc desc;
    for (const char* name : {"stone", "red", "blue", "red_on_stone", "blue_on_red_stone", "bumped",
                             "clear", "pane", "wall"})
      desc.meshes.push_back(slashes(tmp.file(std::string(name) + ".gltf")));
    desc.ddc = slashes(tmp.file("ddc"));
    const auto add = [&](u32 mesh, Vec3 place, Quat turn, Vec3 scale) {
      SceneInstance i;
      i.mesh = mesh;
      i.origin = at;
      i.transform.position = place;
      i.transform.rotation = turn;
      i.transform.scale = scale;
      desc.instances.push_back(i);
    };
    // Upright, facing +z: the square's up is turned to the eye.
    const Quat upright = quat_from_axis_angle(Vec3{1.0f, 0.0f, 0.0f}, 0.5f * k_pi);
    add(floor, Vec3{}, Quat{}, Vec3{24.0f, 1.0f, 24.0f});
    add(k_mesh_pane, Vec3{-2.5f, 1.5f, -6.0f}, upright, Vec3{5.0f, 1.0f, 3.0f});
    add(k_mesh_wall, Vec3{2.5f, 1.5f, -6.0f}, upright, Vec3{5.0f, 1.0f, 3.0f});
    return desc;
  }
};

Camera eye() {
  Camera c;
  c.position = WorldPos{0.0, 1.6, 1.0};
  c.target = WorldPos{0.0, 1.0, -6.0};
  c.znear = 0.05f;
  return c;
}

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

// A tunable set for the length of a scope: `renderer.gi.*` is read when a renderer is made.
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

struct Rig {
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  ReferenceRenderer reference;
  std::string error;
  bool unavailable = false;  // this device cannot draw the mode: a skip, and not a failure

  bool build(const gfx::Device& device, const SceneDesc& desc, RenderSettings settings,
             bool with_reference = false) {
    settings.lights = false;
    if (!load_scene(desc, data, error)) return false;
    resolve_settings(settings, device.features(), &data, resolved);
    const RenderAvailability can = check_availability(resolved, device.features());
    if (can != RenderAvailability::Ok) {
      unavailable = true;
      error = unavailable_reason(can, device);
      return false;
    }
    if (with_reference && !reference_available(resolved, device, &error)) {
      unavailable = true;
      return false;
    }
    if (!scene.create(device, data, resolved, &error)) return false;
    SceneRenderer::Desc rd;
    rd.width = 240;
    rd.height = 160;
    if (!renderer.create(device, scene, resolved, rd, &error)) return false;
    return !with_reference || reference.create(device, scene, renderer, {}, &error);
  }

  bool shoot(u32 frames, const Camera& camera, CapturedFrame& out) {
    FrameDesc frame;
    frame.camera = camera;
    for (u32 i = 0; i + 1 < frames; ++i) {
      frame.frame_index = i;
      if (!renderer.render_offscreen(frame, &error)) return false;
    }
    frame.frame_index = frames - 1;
    CaptureChannels channels;
    channels.ids = true;
    return renderer.capture(frame, channels, out, &error);
  }
};

struct Apart {
  u64 sum = 0;    // codes, over every channel
  u32 worst = 0;  // the largest step of one channel
};
constexpr u32 k_everything = ~0u;
// How far two pictures stand apart, over one instance's pixels (by `ids`) or over all of them.
Apart apart(const Vector<u8>& a, const Vector<u8>& b, const CapturedFrame& ids, u32 instance) {
  Apart out;
  REQUIRE(a.size() == b.size());
  for (u32 p = 0; p < a.size() / 4; ++p) {
    if (instance != k_everything && ids.ids[u64{p} * k_id_words] != instance) continue;
    for (u32 c = 0; c < 3; ++c) {
      const i32 step = static_cast<i32>(a[p * 4 + c]) - static_cast<i32>(b[p * 4 + c]);
      const u32 size = static_cast<u32>(std::abs(step));
      out.sum += size;
      out.worst = size > out.worst ? size : out.worst;
    }
  }
  return out;
}

u32 constant_of(const gfx::Specialization& spec, u32 id) {
  for (u32 i = 0; i < spec.count; ++i)
    if (spec.ids[i] == id) return spec.values[i];
  return ~0u;  // not given
}

// Draws every scene of `scenes` in turn, each with a renderer of its own; false with a message
// where the device cannot draw the mode.
bool shoot_all(const gfx::Device& device, const std::vector<SceneDesc>& scenes,
               const RenderSettings& settings, std::vector<CapturedFrame>& shots) {
  shots.clear();
  for (const SceneDesc& desc : scenes) {
    Rig rig;
    if (!rig.build(device, desc, settings)) {
      REQUIRE_MESSAGE(rig.unavailable, rig.error);
      MESSAGE("skipped: " << rig.error);
      return false;
    }
    CapturedFrame shot;
    REQUIRE_MESSAGE(rig.shoot(2, eye(), shot), rig.error);
    REQUIRE(shot.covered > 1000u);
    shots.push_back(std::move(shot));
  }
  return true;
}

}  // namespace

TEST_CASE("decals: a scene with none gives no pipeline the constant and asks for no room") {
  for (const bool shadows : {false, true}) {
    for (const bool water : {false, true}) {
      CAPTURE(shadows);
      CAPTURE(water);
      ScenePipelineFacts facts;
      facts.water = water;
      const ResolvePipelineChoice off = resolve_pipeline_choice(facts, shadows, 0);
      const gfx::Specialization bounce_off = scene_gi_sample_specialization(facts, 0, 0);
      facts.decals = true;
      const ResolvePipelineChoice on = resolve_pipeline_choice(facts, shadows, 0);
      const gfx::Specialization bounce_on = scene_gi_sample_specialization(facts, 0, 0);
      CHECK(constant_of(off.specialization, gfx::k_spec_scene_decals) == ~0u);
      CHECK(constant_of(bounce_off, gfx::k_spec_scene_decals) == ~0u);
      CHECK(constant_of(on.specialization, gfx::k_spec_scene_decals) == resolve_decals_offset());
      CHECK(constant_of(bounce_on, gfx::k_spec_scene_decals) == resolve_decals_offset());
      // One word more and nothing else moved.
      CHECK(std::string(on.module) == std::string(off.module));
      REQUIRE(on.specialization.count == off.specialization.count + 1u);
      for (u32 i = 0; i < off.specialization.count; ++i) {
        CHECK(constant_of(on.specialization, off.specialization.ids[i]) ==
              off.specialization.values[i]);
      }
      CHECK(bounce_on.count == bounce_off.count + 1u);
    }
  }
  CHECK(resolve_decals_offset() != 0u);  // 0 is a scene with none
  CHECK(resolve_decals_offset() % 16u == 0u);

  SceneDecals none;
  CHECK_FALSE(none.any());
  CHECK(none.room() == 0u);
  u8 untouched = 7;
  CHECK(none.write(to_eye(WorldPos{}), &untouched) == 0u);
  CHECK(untouched == 7u);

  // The early compile reads the scene description's own list, so the load finds the same key.
  SceneDesc desc;
  ResolvedSettings resolved;
  const gfx::Format format = gfx::Format::R8G8B8A8Unorm;
  CHECK_FALSE(predict_resolve_variant(desc, resolved, format).decals);
  desc.decals.push_back(DecalDesc{});
  CHECK(predict_resolve_variant(desc, resolved, format).decals);
}

// The load's whole list, the sun pass and the water's reflection in it. The pipeline queue makes
// the sun pass again for a tile's facts, by the function the list's takes, so the two are held here
// to one word.
TEST_CASE("decals: the constant goes to the pipelines that shade a surface and to no other") {
  const ScopedTunable bounce("renderer.gi.mode", "bounce");
  gfx::DeviceFeatures features;
  features.mesh_shader = true;
  features.buffer_int64_atomics = true;
  features.ray_query = true;
  features.acceleration_structure = true;
  features.cluster_acceleration_structure = true;
  RenderSettings asked;
  asked.shadows = ShadowMode::RayTraced;
  ResolvedSettings resolved;
  resolve_settings(asked, features, nullptr, resolved);
  REQUIRE(resolved.shadows);
  REQUIRE(resolved.gi_mode == GiMode::Bounce);
  ScenePipelineFacts facts;
  facts.water = true;
  facts.water_reflect_pass = true;
  ScenePipelineOptions options;
  options.diagnose = gfx::k_resolve_diagnose_sun_pass;
  const gfx::Format format = gfx::Format::R8G8B8A8Unorm;
  const Vector<ScenePipelineDesc> off = describe_scene_pipelines(facts, resolved, options, format);
  facts.decals = true;
  const Vector<ScenePipelineDesc> on = describe_scene_pipelines(facts, resolved, options, format);
  REQUIRE(on.size() == off.size());  // no pipeline more
  u32 shading = 0;
  for (u32 i = 0; i < on.size(); ++i) {
    CAPTURE(i);
    const ScenePipelineSlot slot = on[i].slot;
    REQUIRE(slot == off[i].slot);
    CHECK(std::string(on[i].module) == std::string(off[i].module));
    CHECK(std::string(on[i].entry) == std::string(off[i].entry));
    CHECK(constant_of(off[i].specialization, gfx::k_spec_scene_decals) == ~0u);
    const bool shades = slot == ScenePipelineSlot::resolve || slot == ScenePipelineSlot::sun_pass ||
                        slot == ScenePipelineSlot::gi_sample ||
                        slot == ScenePipelineSlot::water_reflect;
    shading += shades ? 1u : 0u;
    CHECK(constant_of(on[i].specialization, gfx::k_spec_scene_decals) ==
          (shades ? resolve_decals_offset() : ~0u));
    CHECK(on[i].specialization.count == off[i].specialization.count + (shades ? 1u : 0u));
    if (slot != ScenePipelineSlot::sun_pass) continue;
    const gfx::Specialization queued =
        sun_pass_specialization(scene_fact_specialization(facts), facts);
    REQUIRE(queued.count == on[i].specialization.count);
    for (u32 k = 0; k < queued.count; ++k)
      CHECK(constant_of(on[i].specialization, queued.ids[k]) == queued.values[k]);
  }
  CHECK(shading == 4u);
}

TEST_CASE("scene file: its decals are read in their order, and a bad one refused by name") {
  const test::TempDir tmp("renderer_decal_read");
  REQUIRE(tmp.ok());
  const std::string path = tmp.file("scene.json");
  const auto read = [&](const std::string& decals, SceneDesc& desc, std::string& error) {
    const std::string text =
        R"({"format":"engine.scene.v1","name":"decal-read",)"
        R"("meshes":[{"name":"a","path":"a.glb"}],"instances":[{"mesh":0,"translation":[0,0,0]}],)"
        R"("props":[{"name":"paint","mesh":"paint.glb"},{"name":"moss","mesh":"moss.glb"}])" +
        decals + "}";
    REQUIRE(write_text(path, text));
    error.clear();
    return read_scene_file(path, desc, error);
  };
  std::string error;
  SceneDesc plain;
  REQUIRE_MESSAGE(read("", plain, error), error);
  CHECK(plain.decals.empty());
  CHECK(plain.decals.capacity() == 0u);  // and nothing is kept for it

  SceneDesc two;
  REQUIRE_MESSAGE(
      read(R"(,"decals":[{"name":"stain","prop":"moss","material":2,"position":[1,2,3],)"
           R"("rotation":[0,0,0,2],"size":[2,0.5,3],"opacity":0.25,"fade_start_deg":30,)"
           R"("fade_end_deg":45},{"name":"line","prop":"paint","position":[0,0,0],)"
           R"("size":[1,1,1]}])",
           two, error),
      error);
  REQUIRE(two.decals.size() == 2);
  const DecalDesc& stain = two.decals[0];
  CHECK(stain.name == "stain");
  CHECK(stain.mesh == two.props[1].mesh);
  CHECK(stain.material == 2u);
  CHECK(stain.position == WorldPos{1.0, 2.0, 3.0});
  CHECK(stain.turn.w == doctest::Approx(1.0));  // of unit length, whatever the file's
  CHECK(stain.size == Vec3{2.0f, 0.5f, 3.0f});
  CHECK(stain.opacity == 0.25f);
  CHECK(stain.cos_full == doctest::Approx(0.8660254).epsilon(1e-6));
  CHECK(stain.cos_none == doctest::Approx(0.7071068).epsilon(1e-6));
  // The schema's defaults.
  const DecalDesc& line = two.decals[1];
  CHECK(line.mesh == two.props[0].mesh);
  CHECK(line.material == 0u);
  CHECK(line.opacity == 1.0f);
  CHECK(line.cos_full == doctest::Approx(0.5).epsilon(1e-6));
  CHECK(line.cos_none == doctest::Approx(0.1736482).epsilon(1e-5));

  const auto one = [](const std::string& fields) {
    return R"(,"decals":[{"name":"good","prop":"paint","position":[0,0,0],"size":[1,1,1]},)"
           R"({"name":"bad",)" +
           fields + "}]";
  };
  struct Refusal {
    const char* fields;
    const char* says;
  };
  const Refusal refusals[] = {
      {R"("position":[0,0,0],"size":[1,1,1])", "names no \"prop\""},
      {R"("prop":"nobody","position":[0,0,0],"size":[1,1,1])", "no prop named \"nobody\""},
      {R"("prop":"paint","position":[0,0,0],"size":[1,0,1])", "size is not"},
      {R"("prop":"paint","position":[0,0,0],"size":[1,1,2000])", "size is not"},
      {R"("prop":"paint","position":[0,0,0],"size":[1,1,1],"rotation":[0,0,0,0])",
       "rotation is not"},
      {R"("prop":"paint","position":[0,0,0],"size":[1,1,1],"opacity":1.5)", "opacity is not"},
      {R"("prop":"paint","position":[0,0,0],"size":[1,1,1],"fade_start_deg":70,"fade_end_deg":60)",
       "fade_start_deg and fade_end_deg"},
  };
  for (const Refusal& r : refusals) {
    CAPTURE(std::string(r.fields));
    SceneDesc refused;
    CHECK_FALSE(read(one(r.fields), refused, error));
    CHECK_MESSAGE(error.find("decals 1 (\"bad\")") != std::string::npos, error);
    CHECK_MESSAGE(error.find(r.says) != std::string::npos, error);
  }

  // The bound exactly is read; one past it is refused with both counts, never cut short.
  const auto many = [](u32 count) {
    std::string list = R"(,"decals":[)";
    for (u32 i = 0; i < count; ++i)
      list += std::string(i != 0 ? "," : "") +
              R"({"prop":"paint","position":[0,0,0],"size":[1,1,1]})";
    return list + "]";
  };
  SceneDesc full;
  REQUIRE_MESSAGE(read(many(gfx::k_max_decals), full, error), error);
  CHECK(full.decals.size() == gfx::k_max_decals);
  SceneDesc past;
  CHECK_FALSE(read(many(gfx::k_max_decals + 1), past, error));
  CHECK_MESSAGE(error.find(std::to_string(gfx::k_max_decals + 1) + " decals") != std::string::npos,
                error);
  CHECK(error.find(std::to_string(gfx::k_max_decals) + " a scene holds") != std::string::npos);
}

TEST_CASE("decals: the eye and a pane see the material the blend would be, in the scene's order") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_decal_picture");
  REQUIRE(tmp.ok());
  const Fixture fixture(tmp);
  const ScopedTunable no_bounce("renderer.gi.mode", "off");
  std::vector<SceneDesc> scenes;
  scenes.push_back(fixture.scene(k_mesh_stone));  // 0: bare
  scenes.push_back(fixture.scene(k_mesh_stone));  // 1: a red decal over the floor
  scenes.back().decals.push_back(over_floor(k_mesh_red, k_opacity));
  scenes.push_back(fixture.scene(k_mesh_red_on_stone));  // 2: and the material of the two
  scenes.push_back(fixture.scene(k_mesh_stone));         // 3: a blue one over it
  scenes.back().decals.push_back(over_floor(k_mesh_red, k_opacity));
  scenes.back().decals.push_back(over_floor(k_mesh_blue, k_opacity));
  scenes.push_back(fixture.scene(k_mesh_blue_on_red_stone));  // 4: and the material of the three
  scenes.push_back(fixture.scene(k_mesh_stone));              // 5: the same two the other way
  scenes.back().decals.push_back(over_floor(k_mesh_blue, k_opacity));
  scenes.back().decals.push_back(over_floor(k_mesh_red, k_opacity));
  scenes.push_back(fixture.scene(k_mesh_stone));  // 6: one in the air, over nothing
  scenes.back().decals.push_back(
      decal_of(k_mesh_red, Vec3{0.0f, 40.0f, 0.0f}, Vec3{4.0f, 1.0f, 4.0f}, 1.0f));
  scenes.push_back(fixture.scene(k_mesh_stone));  // 7: one whose image is clear all over
  scenes.back().decals.push_back(over_floor(k_mesh_clear, 1.0f));

  for (const bool traced : {false, true}) {
    CAPTURE(traced);
    RenderSettings settings;
    if (traced) {
      settings.raster = RasterMode::RayTrace;
      settings.shadows = ShadowMode::RayTraced;
    }
    std::vector<CapturedFrame> shots;
    if (!shoot_all(gpu.device, scenes, settings, shots)) continue;
    const auto between = [&](u32 a, u32 b, u32 instance) {
      return apart(shots[a].color, shots[b].color, shots[0], instance);
    };
    const Apart one = between(1, 2, k_everything);
    const Apart two = between(3, 4, k_everything);
    const Apart moved = between(1, 0, k_floor);
    const Apart pane = between(1, 0, k_pane);
    MESSAGE("traced " << traced << ": one decal against its material " << one.sum
                      << " codes, worst " << one.worst << "; two " << two.sum << ", worst "
                      << two.worst << "; the decal moved the floor " << moved.sum
                      << " and the pane, by what it reflects, " << pane.sum);
    REQUIRE_MESSAGE(moved.sum > 0u, "the decal paints the floor the eye sees");
    // One code of room: the material's product went through its file's text and the container.
    CHECK(one.worst <= 1u);
    CHECK(two.worst <= 1u);
    // The later lies over the earlier: the other order is another picture.
    CHECK(between(5, 3, k_floor).worst > 1u);
    // The pane and the wall stand across the boxes: none of either is painted. The wall reflects
    // nothing and nothing bounces, so it is the bare scene's.
    CHECK(between(1, 0, k_wall).worst <= 1u);
    // A decal over nothing, or clear, leaves the picture as it was.
    CHECK(between(6, 0, k_everything).worst <= 1u);
    CHECK(between(7, 0, k_everything).worst <= 1u);
    // Traced, the pane (roughness 0.05) sends its mirror ray, which meets the floor before it.
    if (traced) REQUIRE(pane.sum > 0u);
  }
}

TEST_CASE("decals: a decal's normal map turns the surface as the same map on the surface does") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_decal_normal");
  REQUIRE(tmp.ok());
  const Fixture fixture(tmp);
  const ScopedTunable no_bounce("renderer.gi.mode", "off");
  // The map leans away from its +u and up its image. The floor's UV runs along +x and +z, as the
  // box lays its image, so the decal's frame is the floor's own.
  std::vector<SceneDesc> scenes;
  scenes.push_back(fixture.scene(k_mesh_stone));
  scenes.back().decals.push_back(over_floor(k_mesh_bumped, 1.0f));
  scenes.push_back(fixture.scene(k_mesh_bumped));
  scenes.push_back(fixture.scene(k_mesh_stone));
  // And a decal with no map over the bumped floor keeps the floor's relief.
  scenes.push_back(fixture.scene(k_mesh_bumped));
  scenes.back().decals.push_back(over_floor(k_mesh_stone, 1.0f));
  std::vector<CapturedFrame> shots;
  if (!shoot_all(gpu.device, scenes, RenderSettings{}, shots)) return;
  const Apart same = apart(shots[0].color, shots[1].color, shots[0], k_floor);
  const Apart moved = apart(shots[1].color, shots[2].color, shots[0], k_floor);
  const Apart kept = apart(shots[3].color, shots[1].color, shots[0], k_floor);
  MESSAGE("the map by the decal against the floor's: worst "
          << same.worst << "; the floor's relief under a flat decal " << kept.worst
          << "; the map moved it by " << moved.worst);
  // The default sun's cosine is 0.799 on the flat floor and 0.414 on the leaned one, 16 to 20 codes
  // by the sun and the hemisphere alone; half of the 20 is asked, or the case holds nothing. A lean
  // towards +u would leave that cosine at 0.799 and hardly move the picture. A turned bitangent
  // gives 0.572, a turned tangent 0.799: both are several codes from 0.414.
  REQUIRE(moved.worst >= 10u);
  // One texel's value at every level, a flat floor and one frame: only last bits differ.
  CHECK(same.worst <= 1u);
  CHECK(kept.worst <= 1u);
}

TEST_CASE("decals: the bounce carries the colour the material would") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_decal_bounce");
  REQUIRE(tmp.ok());
  const Fixture fixture(tmp);
  const ScopedTunable bounce("renderer.gi.mode", "bounce");
  // Two pictures are compared: room for every cell, and no share of the rays whose takers are the
  // order the waves came in, so that they differ by the decal and the cache's own spread alone.
  const ScopedTunable room("renderer.gi.cache_mib", "1024");
  const ScopedTunable young("renderer.gi.young_rays", "false");
  RenderSettings settings;
  settings.shadows = ShadowMode::RayTraced;
  // The material's scene twice, 1 and 3: what they differ by is the cache's own spread.
  SceneDesc scenes[4] = {fixture.scene(k_mesh_stone), fixture.scene(k_mesh_red_on_stone),
                         fixture.scene(k_mesh_stone), fixture.scene(k_mesh_red_on_stone)};
  scenes[0].decals.push_back(over_floor(k_mesh_red, k_opacity));
  CapturedFrame shot[4];
  for (u32 s = 0; s < 4; ++s) {
    Rig rig;
    if (!rig.build(gpu.device, scenes[s], settings)) {
      REQUIRE_MESSAGE(rig.unavailable, rig.error);
      MESSAGE("skipped: " << rig.error);
      return;
    }
    if (rig.resolved.gi_mode != GiMode::Bounce) {
      MESSAGE("skipped: this device has no bounce");
      return;
    }
    REQUIRE_MESSAGE(rig.shoot(48, eye(), shot[s]), rig.error);
  }
  // On the wall, which no decal touches: whatever moves there is light off the floor. The cache's
  // cells are filled by threads in any order, so the two that should agree are held to that spread
  // and not to the byte. The control is a colour the bounce certainly has, the material's own.
  const Apart same = apart(shot[0].color, shot[1].color, shot[0], k_wall);
  const Apart moved = apart(shot[0].color, shot[2].color, shot[0], k_wall);
  const Apart control = apart(shot[1].color, shot[2].color, shot[0], k_wall);
  const Apart noise = apart(shot[1].color, shot[3].color, shot[0], k_wall);
  MESSAGE("the wall: decal against material " << same.sum << " codes, material against itself "
                                              << noise.sum << ", material against bare "
                                              << control.sum << ", decal against bare "
                                              << moved.sum);
  REQUIRE(control.sum > 6 * noise.sum);  // or the paint is not told from the noise
  REQUIRE_MESSAGE(moved.sum > 0u, "the decal's bounce moves the wall");
  // Three spreads, and a twentieth of the paint for the last bits of the two albedos.
  CHECK(same.sum <= 3 * noise.sum + control.sum / 20);
}

TEST_CASE("decals: the reference path tracer lays the decals the frame does") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_decal_reference");
  REQUIRE(tmp.ok());
  const Fixture fixture(tmp);
  const ScopedTunable no_bounce("renderer.gi.mode", "off");
  RenderSettings settings;
  settings.shadows = ShadowMode::RayTraced;
  SceneDesc scenes[3] = {fixture.scene(k_mesh_stone), fixture.scene(k_mesh_blue_on_red_stone),
                         fixture.scene(k_mesh_stone)};
  scenes[0].decals.push_back(over_floor(k_mesh_red, k_opacity));
  scenes[0].decals.push_back(over_floor(k_mesh_blue, k_opacity));
  ReferenceFrame traced[3];
  CapturedFrame ids;
  for (u32 s = 0; s < 3; ++s) {
    Rig rig;
    if (!rig.build(gpu.device, scenes[s], settings, true)) {
      REQUIRE_MESSAGE(rig.unavailable, rig.error);
      MESSAGE("skipped: " << rig.error);
      return;
    }
    if (s == 0) REQUIRE_MESSAGE(rig.shoot(1, eye(), ids), rig.error);
    ReferenceSettings rs;
    rs.spp = 32;
    rs.max_bounces = 2;
    rs.pixel_center = true;
    REQUIRE_MESSAGE(rig.reference.render(eye(), rs, traced[s], &rig.error), rig.error);
  }
  // One seed, so the same paths: the two agree but for a path a last bit of throughput turned.
  // With the picture case this ties the frame to its judge: each draws the decals as the one
  // material, and `reference_tests.cpp` holds the two to each other on materials.
  const Apart same = apart(traced[0].color, traced[1].color, ids, k_everything);
  const Apart moved = apart(traced[0].color, traced[2].color, ids, k_everything);
  // A wrong opacity moves the whole floor a little, which the sum forgives; a turned path moves its
  // own pixel alone. So the pixels past one code are counted as well.
  u32 past = 0;
  for (u32 p = 0; p < traced[0].color.size() / 4; ++p) {
    u32 most = 0;
    for (u32 c = 0; c < 3; ++c) {
      const i32 step = static_cast<i32>(traced[0].color[p * 4 + c]) -
                       static_cast<i32>(traced[1].color[p * 4 + c]);
      const u32 size = static_cast<u32>(std::abs(step));
      most = size > most ? size : most;
    }
    past += most > 1u ? 1u : 0u;
  }
  MESSAGE("the reference: decals against material " << same.sum << " codes, worst " << same.worst
                                                    << ", " << past << " of " << ids.covered
                                                    << " pixels past one; decals against bare "
                                                    << moved.sum);
  REQUIRE_MESSAGE(moved.sum > 0u, "the decals paint the floor in the traced picture");
  CHECK(same.sum * 50 < moved.sum);
  CHECK(past * 100u < ids.covered);  // under one covered pixel in a hundred: a judgement
}

// Without shadows and with traced ones a move by whole cells changes no operand of the picture, so
// its colour is the same bytes. **Moved under the sun's cascaded maps, the id words alone are held
// here**: a cascade's centre is snapped to a whole texel in the world's light space, so that no
// shadow steps as the eye moves, and a move by whole cells changes the phase of that grid under a
// shadow's edge (renderer.md, "Cascaded shadow maps"; the form before it, replaced on 2026-10-05,
// snapped from the eye's cell). Drawn twice in one place, the maps' colour is the same bytes too.
// Outside a band round the edges it holds under a move as well: world_translation_tests.cpp has
// that form, and its band.
TEST_CASE("decals: a scene drawn twice or moved by whole cells is the same bytes") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_decal_moved");
  REQUIRE(tmp.ok());
  const Fixture fixture(tmp);
  const ScopedTunable no_bounce("renderer.gi.mode", "off");
  const f64 shifts[4] = {0.0, 0.0, 6548.0, 1562500.0};
  for (const ShadowMode shadows : {ShadowMode::Off, ShadowMode::RayTraced, ShadowMode::Cascaded}) {
    const std::string leg = shadow_name(shadows);
    INFO("shadows: " << leg);
    RenderSettings settings;
    settings.shadows = shadows;
    CapturedFrame shot[4];
    for (u32 s = 0; s < 4; ++s) {
      CAPTURE(shifts[s]);
      const DVec3 by{shifts[s] * k_world_cell_m, 0.0, -shifts[s] * k_world_cell_m};
      SceneDesc desc = fixture.scene(k_mesh_stone, WorldPos::origin() + by);
      // Small boxes that overlap, turned, on the floor and against the pane's foot.
      for (u32 i = 0; i < 12; ++i) {
        const f32 k = static_cast<f32>(i);
        DecalDesc d = decal_of(i % 2 == 0 ? k_mesh_red : k_mesh_blue,
                               Vec3{0.75f * k - 4.0f, 0.0f, -2.0f - 0.375f * k},
                               Vec3{1.5f, 0.5f, 2.0f}, 0.75f);
        d.turn = quat_from_axis_angle(Vec3{0.0f, 1.0f, 0.0f}, 0.4f * k);
        d.position += by;
        desc.decals.push_back(d);
      }
      Camera camera = eye();
      camera.position += by;
      camera.target += by;
      Rig rig;
      if (!rig.build(gpu.device, desc, settings)) {
        REQUIRE_MESSAGE((rig.unavailable && s == 0 && shadows == ShadowMode::RayTraced), rig.error);
        MESSAGE("shadows " << leg << " not drawn: " << rig.error);
        break;
      }
      REQUIRE(rig.resolved.shadows == (shadows == ShadowMode::RayTraced));
      REQUIRE(rig.resolved.csm == (shadows == ShadowMode::Cascaded));
      REQUIRE_MESSAGE(rig.shoot(2, camera, shot[s]), rig.error);
      REQUIRE_MESSAGE(shot[s].covered > 1000u, "the scene stands in the picture");
      if (shadows == ShadowMode::Cascaded) {
        CHECK(shot[s].ids == shot[0].ids);
        if (s == 1) CHECK(shot[s].color == shot[0].color);  // drawn twice, not moved
      } else {
        CHECK(shot[s].color == shot[0].color);
      }
    }
  }
}

TEST_CASE("decals: a material its prop's file does not have is refused when the renderer is made") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_decal_material");
  REQUIRE(tmp.ok());
  const Fixture fixture(tmp);
  SceneDesc desc = fixture.scene(k_mesh_stone);
  desc.decals.push_back(over_floor(k_mesh_red, 1.0f));
  desc.decals.back().material = 7;
  Rig rig;
  CHECK_FALSE(rig.build(gpu.device, desc, RenderSettings{}));
  if (rig.unavailable) {
    MESSAGE("skipped: " << rig.error);
    return;
  }
  CHECK_MESSAGE(rig.error.find("decals 0 (\"d1\"): material 7") != std::string::npos, rig.error);
}

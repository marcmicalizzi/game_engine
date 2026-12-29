// An instance tints its material (roadmap R261; docs/subsystems/renderer.md, "An instance's tint").
//
// The promise every reader is held to is one sentence: **a tinted instance is the instance of a
// material whose base colour factor is the product**. So each device case draws a scene twice, the
// colour given once by the instance and once by a material written with the product, and compares
// the pictures: as the eye sees it, in a pane that reflects it, in the light it bounces on the
// floor, and through the reference path tracer. A reader that took the material's row without the
// tint differs from its own twin by the whole tint, so no case needs a measured bound.
//
// The other half needs no device: the code, the record's bits, the scene file's field and its
// refusals, and that a scene with no tint gives no pipeline the constant.
#include "test_device.h"

#include <domain/gfx/cluster_cull.h>
#include <domain/gfx/device.h>
#include <domain/gfx/visibility_resolve.h>
#include <domain/scene_gen/scene_gen.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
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
#include <fstream>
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

// A float in the digits that read back to it, so a material written with a product holds the
// product's own bits.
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

// A unit cube of one material, as a GLB of the case's own.
bool write_cube(const std::string& path, Vec3 color, f32 roughness) {
  const Vec3 face[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
  const Vec3 side[6] = {{0, 1, 0}, {0, 1, 0}, {0, 0, 1}, {0, 0, 1}, {1, 0, 0}, {1, 0, 0}};
  std::vector<u8> bin;
  for (u32 i = 0; i < 6; ++i) {
    const Vec3 t = side[i];
    const Vec3 b = cross(face[i], t);
    // Counter-clockwise seen from outside.
    const Vec3 corners[4] = {(face[i] - t - b) * 0.5f, (face[i] + t - b) * 0.5f,
                             (face[i] + t + b) * 0.5f, (face[i] - t + b) * 0.5f};
    for (const Vec3& p : corners) {
      put_f32(bin, p.x);
      put_f32(bin, p.y);
      put_f32(bin, p.z);
    }
  }
  for (const Vec3& n : face) {
    for (u32 c = 0; c < 4; ++c) {
      put_f32(bin, n.x);
      put_f32(bin, n.y);
      put_f32(bin, n.z);
    }
  }
  for (u32 i = 0; i < 6; ++i)
    for (const u32 c : {0u, 1u, 2u, 0u, 2u, 3u})
      put_u32(bin, i * 4 + c);
  std::string json =
      R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)"
      R"("meshes":[{"primitives":[{"attributes":{"POSITION":0,"NORMAL":1},"indices":2,)"
      R"("material":0}]}],"materials":[{"pbrMetallicRoughness":{"baseColorFactor":[)" +
      exact(color.x) + "," + exact(color.y) + "," + exact(color.z) +
      R"(,1],"metallicFactor":0,"roughnessFactor":)" + exact(roughness) +
      R"(}}],"accessors":[{"bufferView":0,"componentType":5126,"count":24,"type":"VEC3",)"
      R"("min":[-0.5,-0.5,-0.5],"max":[0.5,0.5,0.5]},)"
      R"({"bufferView":1,"componentType":5126,"count":24,"type":"VEC3"},)"
      R"({"bufferView":2,"componentType":5125,"count":36,"type":"SCALAR"}],)"
      R"("bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":288},)"
      R"({"buffer":0,"byteOffset":288,"byteLength":288},)"
      R"({"buffer":0,"byteOffset":576,"byteLength":144}],"buffers":[{"byteLength":720}]})";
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
  return write_file(path, glb.data(), glb.size());
}

// ---- the scene --------------------------------------------------------------------------------
//
// A floor, a smooth dark pane across the far end, a block and its untinted twin before it, and a
// block behind the eye that only the pane shows. The instances, in the scene's order (the last, the
// one behind the eye, owns no pixel).

constexpr u32 k_floor = 0;
constexpr u32 k_pane = 1;
constexpr u32 k_near = 2;
constexpr u32 k_plain = 3;

const Vec3 k_stone{0.8f, 0.7f, 0.6f};
const Vec3 k_tint{0.9f, 0.15f, 0.08f};

// Who gives a block its colour: nobody, the instance, or a material written with the product.
enum class Colour { None, Instance, Material };

struct Fixture {
  const test::TempDir& tmp;
  u32 code = gfx::pack_instance_tint(k_tint);

  explicit Fixture(const test::TempDir& dir) : tmp(dir) {
    // The product as the shader forms it: the factor the code stands for, not the one asked for.
    const Vec3 f = gfx::unpack_instance_tint(code);
    REQUIRE(write_cube(tmp.file("stone.glb"), k_stone, 0.9f));
    REQUIRE(write_cube(tmp.file("product.glb"),
                       Vec3{k_stone.x * f.x, k_stone.y * f.y, k_stone.z * f.z}, 0.9f));
    REQUIRE(write_cube(tmp.file("floor.glb"), Vec3{0.7f, 0.7f, 0.7f}, 0.9f));
    REQUIRE(write_cube(tmp.file("pane.glb"), Vec3{0.04f, 0.04f, 0.04f}, 0.05f));
  }

  SceneDesc scene(Colour near_block, Colour behind) const {
    SceneDesc desc;
    for (const char* name : {"stone.glb", "product.glb", "floor.glb", "pane.glb"})
      desc.meshes.push_back(slashes(tmp.file(name)));
    desc.ddc = slashes(tmp.file("ddc"));
    const auto add = [&](u32 mesh, Vec3 at, Vec3 scale, Colour colour) {
      SceneInstance i;
      i.mesh = colour == Colour::Material ? 1u : mesh;
      i.transform.position = at;
      i.transform.scale = scale;
      if (colour == Colour::Instance)
        desc.tints.push_back(InstanceTint{desc.instances.size(), code});
      desc.instances.push_back(i);
    };
    add(2, Vec3{0.0f, -0.25f, 0.0f}, Vec3{24.0f, 0.5f, 24.0f}, Colour::None);
    add(3, Vec3{0.0f, 1.5f, -6.0f}, Vec3{9.0f, 3.0f, 0.2f}, Colour::None);
    add(0, Vec3{-1.7f, 0.75f, -3.0f}, Vec3{1.5f, 1.5f, 1.5f}, near_block);
    add(0, Vec3{1.7f, 0.75f, -3.0f}, Vec3{1.5f, 1.5f, 1.5f}, Colour::None);
    add(0, Vec3{0.0f, 1.2f, 4.0f}, Vec3{3.0f, 2.4f, 1.0f}, behind);
    return desc;
  }
};

Camera eye() {
  Camera c;
  c.position = WorldPos{0.0, 1.6, 1.0};
  c.target = WorldPos{0.0, 1.2, -6.0};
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

  bool shoot(u32 frames, CapturedFrame& out) {
    FrameDesc frame;
    frame.camera = eye();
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

}  // namespace

TEST_CASE("instance tint: no bits are exactly one, and the record keeps what shares its word") {
  CHECK(gfx::pack_instance_tint(Vec3{1.0f, 1.0f, 1.0f}) == 0u);
  const Vec3 none = gfx::unpack_instance_tint(0u);
  CHECK(none.x == 1.0f);
  CHECK(none.y == 1.0f);
  CHECK(none.z == 1.0f);
  // Each channel lands in its own byte, and reads back within half a step of the root.
  CHECK(gfx::pack_instance_tint(Vec3{0.0f, 1.0f, 1.0f}) == 0x00ff0000u);
  CHECK(gfx::pack_instance_tint(Vec3{1.0f, 0.0f, 1.0f}) == 0xff000000u);
  CHECK(gfx::pack_instance_tint(Vec3{1.0f, 1.0f, 0.0f}) == 0x000000ffu);
  for (u32 i = 0; i <= 1000; ++i) {
    const f32 v = static_cast<f32>(i) / 1000.0f;
    const u32 code = gfx::pack_instance_tint(Vec3{v, 1.0f - v, v * v});
    CHECK((code & ~gfx::k_band_tint_mask) == 0u);
    const Vec3 back = gfx::unpack_instance_tint(code);
    CHECK(std::fabs(std::sqrt(back.x) - std::sqrt(v)) < 0.51f / 255.0f);
    CHECK(std::fabs(std::sqrt(back.y) - std::sqrt(1.0f - v)) < 0.51f / 255.0f);
    CHECK(std::fabs(std::sqrt(back.z) - v) < 0.51f / 255.0f);
    CHECK(gfx::pack_instance_tint(back) == code);  // a code is a fixed point
  }

  const u32 code = gfx::pack_instance_tint(k_tint);
  gfx::InstanceDesc instance;
  const u32 shared = gfx::k_band_thin_mask | gfx::k_band_edge;
  gfx::set_instance_handoff(instance, 0u, shared, 0u);  // a share and an edge, no role
  REQUIRE(gfx::set_instance_tint(instance, code));
  CHECK(gfx::instance_tint_code(instance) == code);
  CHECK((instance.band & shared) == shared);
  REQUIRE(gfx::set_instance_tint(instance, 0u));
  CHECK(instance.band == shared);

  // With a role the bits are its distances: refused, and read as no tint.
  gfx::set_instance_handoff(instance, gfx::k_instance_handoff_near, 0x12340056u, 7u);
  const gfx::InstanceDesc before = instance;
  CHECK_FALSE(gfx::set_instance_tint(instance, code));
  CHECK(instance.band == before.band);
  CHECK(gfx::instance_tint_code(instance) == 0u);
}

TEST_CASE("instance tint: a scene with none gives no pipeline the constant") {
  for (const bool shadows : {false, true}) {
    for (const bool water : {false, true}) {
      CAPTURE(shadows);
      CAPTURE(water);
      ScenePipelineFacts facts;
      facts.water = water;
      const ResolvePipelineChoice off = resolve_pipeline_choice(facts, shadows, 0);
      const gfx::Specialization bounce_off = scene_gi_sample_specialization(facts, 0, 0);
      facts.tint = true;
      const ResolvePipelineChoice on = resolve_pipeline_choice(facts, shadows, 0);
      const gfx::Specialization bounce_on = scene_gi_sample_specialization(facts, 0, 0);
      CHECK(constant_of(off.specialization, gfx::k_spec_scene_tint) == ~0u);
      CHECK(constant_of(bounce_off, gfx::k_spec_scene_tint) == ~0u);
      CHECK(constant_of(on.specialization, gfx::k_spec_scene_tint) == 1u);
      CHECK(constant_of(bounce_on, gfx::k_spec_scene_tint) == 1u);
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
  // The early compile reads the scene description's own list, so the load finds the same key.
  SceneDesc desc;
  ResolvedSettings resolved;
  const gfx::Format format = gfx::Format::R8G8B8A8Unorm;
  CHECK_FALSE(predict_resolve_variant(desc, resolved, format).tint);
  desc.tints.push_back(InstanceTint{0, 0x000000ffu});
  CHECK(predict_resolve_variant(desc, resolved, format).tint);
}

TEST_CASE("scene file: an instance's tint is read, and one outside its range refused") {
  const test::TempDir tmp("renderer_instance_tint_read");
  REQUIRE(tmp.ok());
  const std::string path = tmp.file("scene.json");
  const auto read_second = [&](const char* second, SceneDesc& desc, std::string& error) {
    const std::string text =
        std::string(R"({"format":"engine.scene.v1","name":"tint-read",)"
                    R"("meshes":[{"name":"a","path":"a.glb"}],"instances":[)"
                    R"({"mesh":0,"translation":[0,0,0]},{"mesh":0,"translation":[4,0,0])") +
        second + "}]}";
    REQUIRE(write_text(path, text));
    return read_scene_file(path, desc, error);
  };
  std::string error;
  SceneDesc tinted;
  REQUIRE_MESSAGE(read_second(R"(,"tint":[0.5,0.25,1])", tinted, error), error);
  REQUIRE(tinted.instances.size() == 2);
  REQUIRE(tinted.tints.size() == 1);  // an entry for the one that has a tint, none for the other
  CHECK(tinted.tints[0].instance == 1u);
  CHECK(tinted.tints[0].tint == gfx::pack_instance_tint(Vec3{0.5f, 0.25f, 1.0f}));
  // A white tint is none: the scene stays the one it was.
  for (const char* none : {"", R"(,"tint":[1,1,1])"}) {
    CAPTURE(std::string(none));
    SceneDesc plain;
    REQUIRE_MESSAGE(read_second(none, plain, error), error);
    CHECK(plain.tints.empty());
    CHECK(plain.tints.capacity() == 0u);  // and nothing is kept for it
  }
  for (const char* bad :
       {R"(,"tint":[1.5,1,1])", R"(,"tint":[1,-0.1,1])", R"(,"tint":[1,1,1e9])"}) {
    CAPTURE(std::string(bad));
    SceneDesc refused;
    error.clear();
    CHECK_FALSE(read_second(bad, refused, error));
    CHECK_MESSAGE(error.find("instance 1: tint") != std::string::npos, error);
    CHECK(error.find("not three factors in [0, 1]") != std::string::npos);
  }
}

TEST_CASE("instance tint: a load changes the tinted instance's word and nothing else") {
  const test::TempDir tmp("renderer_instance_tint_load");
  REQUIRE(tmp.ok());
  const Fixture fixture(tmp);
  std::string error;
  SceneData plain;
  REQUIRE_MESSAGE(load_scene(fixture.scene(Colour::None, Colour::None), plain, error), error);
  CHECK_FALSE(plain.tinted);
  SceneData tinted;
  REQUIRE_MESSAGE(load_scene(fixture.scene(Colour::Instance, Colour::None), tinted, error), error);
  CHECK(tinted.tinted);
  REQUIRE(plain.instances.size() == tinted.instances.size());
  for (u32 i = 0; i < plain.instances.size(); ++i) {
    CAPTURE(i);
    CHECK(plain.instances[i].band == 0u);
    CHECK(gfx::instance_tint_code(tinted.instances[i]) == (i == k_near ? fixture.code : 0u));
    gfx::InstanceDesc cleared = tinted.instances[i];
    cleared.band = 0u;
    CHECK(std::memcmp(&cleared, &plain.instances[i], sizeof(cleared)) == 0);
  }

  CHECK(tinted.tail_tints.empty());  // read whole: each is in its record, and none is kept twice

  // The list a load walks: out of order, twice, past the instances, on a grid or beside a hand-off,
  // refused by name and never drawn untinted in silence.
  const auto refusal = [&](const SceneDesc& desc) {
    SceneData refused;
    error.clear();
    CHECK_FALSE(load_scene(desc, refused, error));
    return error;
  };
  const std::string order = "SceneDesc::tints must name the scene's instances in their order";
  const SceneDesc given = fixture.scene(Colour::Instance, Colour::Instance);
  REQUIRE(given.tints.size() == 2);
  SceneDesc bad = given;
  std::swap(bad.tints[0], bad.tints[1]);
  CHECK(refusal(bad).find(order) != std::string::npos);
  bad = given;
  bad.tints[1] = bad.tints[0];
  CHECK(refusal(bad).find(order) != std::string::npos);
  bad = given;
  bad.tints[1].instance = bad.instances.size();
  CHECK(refusal(bad).find(order) != std::string::npos);
  bad = given;
  bad.grid_instances = 2;
  CHECK(refusal(bad).find("tints its own") != std::string::npos);
  bad = given;
  bad.instances[k_near].handoff = scene_gen::k_handoff_near;
  CHECK(refusal(bad).find("hand-off") != std::string::npos);

  // After the load, by the key a streamed instance carries: its own, and nobody else's. In a scene
  // that declared none it would be drawn by pipelines that read none, and beside a hand-off there
  // is no room for it: both refused.
  SceneInstance late;
  late.mesh = 0;
  late.motion_key = 11;
  gfx::InstanceDesc record;
  tinted.tail_tints.push_back(InstanceTint{11, fixture.code});
  REQUIRE_MESSAGE(make_instance(tinted, late, 0, record, &error), error);
  CHECK(gfx::instance_tint_code(record) == fixture.code);
  for (const u32 key : {10u, 12u, k_motion_key_load}) {
    CAPTURE(key);
    late.motion_key = key;
    REQUIRE_MESSAGE(make_instance(tinted, late, 0, record, &error), error);
    CHECK(record.band == 0u);
  }
  late.motion_key = 11;
  late.handoff = scene_gen::k_handoff_near;
  error.clear();
  CHECK_FALSE(make_instance(tinted, late, 0, record, &error));
  CHECK_MESSAGE(error.find("hand-off") != std::string::npos, error);
  late.handoff = 0;
  plain.tail_tints = tinted.tail_tints;
  error.clear();
  CHECK_FALSE(make_instance(plain, late, 0, record, &error));
  CHECK_MESSAGE(error.find("SceneData::tinted") != std::string::npos, error);
}

// W457: a grid's copies are not the instances a scene's tints name, so the two are refused
// together, and by the check a host asks before it loads (`check_instance_grid`), which is how
// `render.load` tells the grid's fault from a file's that does not load. The scene has no `world`:
// with one the check already refused the grid for what the world streams (R544).
TEST_CASE("instance tint: a grid over a tinted scene file with no world is refused as a grid") {
  const test::TempDir tmp("renderer_instance_tint_grid");
  REQUIRE(tmp.ok());
  REQUIRE(write_cube(tmp.file("block.glb"), k_stone, 0.9f));
  std::string error;
  const auto read_blocks = [&](const char* name, const char* tint, SceneDesc& desc) {
    const std::string text =
        std::string(R"({"format":"engine.scene.v1","name":"tint-grid",)"
                    R"("meshes":[{"name":"block","path":"block.glb"}],"instances":[)"
                    R"({"mesh":0,"translation":[0,0,0]},{"mesh":0,"translation":[4,0,0])") +
        tint + "}]}";
    const std::string path = tmp.file(name);
    REQUIRE(write_text(path, text));
    REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
    desc.ddc = slashes(tmp.file("ddc"));
  };
  SceneDesc tinted;
  read_blocks("tinted.json", R"(,"tint":[0.5,0.25,1])", tinted);
  SceneDesc plain;
  read_blocks("plain.json", "", plain);
  // What the case rests on: one file tints an instance, the other none, and neither has a world.
  REQUIRE(tinted.instances.size() == 2u);
  REQUIRE(tinted.tints.size() == 1u);
  REQUIRE_FALSE(tinted.world.enabled);
  REQUIRE(plain.instances.size() == 2u);
  REQUIRE(plain.tints.empty());
  REQUIRE_FALSE(plain.world.enabled);

  // Without a grid the tinted scene is taken, and loads with its tint. One copy is no grid.
  for (const u32 side : {0u, 1u}) {
    CAPTURE(side);
    tinted.grid_instances = side;
    error.clear();
    CHECK_MESSAGE(check_instance_grid(tinted, error), error);
  }
  tinted.grid_instances = 0;
  {
    SceneData loaded;
    REQUIRE_MESSAGE(load_scene(tinted, loaded, error), error);
    CHECK(loaded.tinted);
    CHECK(loaded.instances.size() == 2u);
  }

  // Under one it is refused, and the load's own refusal is the same sentence.
  tinted.grid_instances = 2;
  error.clear();
  CHECK_FALSE(check_instance_grid(tinted, error));
  const std::string asked = error;
  CHECK_MESSAGE(asked.find("tints its own") != std::string::npos, asked);
  CHECK_MESSAGE(asked.find("without a grid") != std::string::npos, asked);
  {
    SceneData refused;
    error.clear();
    CHECK_FALSE(load_scene(tinted, refused, error));
    CHECK(error == asked);
  }
  // With a world the answer is the same: the tint is asked before what the world streams.
  tinted.world.enabled = true;
  error.clear();
  CHECK_FALSE(check_instance_grid(tinted, error));
  CHECK(error == asked);

  // A grid over the same scene with no tint is taken as it was: four copies, none of them tinted.
  plain.grid_instances = 2;
  error.clear();
  CHECK_MESSAGE(check_instance_grid(plain, error), error);
  SceneData gridded;
  REQUIRE_MESSAGE(load_scene(plain, gridded, error), error);
  CHECK_FALSE(gridded.tinted);
  CHECK(gridded.instances.size() == 4u);
}

TEST_CASE("instance tint: the eye and a pane see the material the product would be") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_instance_tint_picture");
  REQUIRE(tmp.ok());
  const Fixture fixture(tmp);
  const ScopedTunable no_bounce("renderer.gi.mode", "off");
  for (const bool traced : {false, true}) {
    CAPTURE(traced);
    RenderSettings settings;
    if (traced) {
      settings.raster = RasterMode::RayTrace;
      settings.shadows = ShadowMode::RayTraced;
    }
    // By the instance, by a material, with the block behind the eye left plain, and with neither.
    const SceneDesc scenes[4] = {fixture.scene(Colour::Instance, Colour::Instance),
                                 fixture.scene(Colour::Material, Colour::Material),
                                 fixture.scene(Colour::Instance, Colour::None),
                                 fixture.scene(Colour::None, Colour::None)};
    CapturedFrame shot[4];
    bool drawn = true;
    bool reflects = false;
    for (u32 s = 0; s < 4 && drawn; ++s) {
      Rig rig;
      if (!rig.build(gpu.device, scenes[s], settings)) {
        REQUIRE_MESSAGE(rig.unavailable, rig.error);
        MESSAGE("skipped, traced " << traced << ": " << rig.error);
        drawn = false;
        break;
      }
      REQUIRE_MESSAGE(rig.shoot(2, shot[s]), rig.error);
      reflects = rig.renderer.stats().surface_reflect_rays > 0;
    }
    if (!drawn) continue;
    // The whole picture, the untinted twin beside the tinted block included. One code of room: the
    // material's factor went through its file's text and the container, the tint through its bits.
    const Apart same = apart(shot[0].color, shot[1].color, shot[0], k_everything);
    const Apart block = apart(shot[0].color, shot[3].color, shot[0], k_near);
    const Apart twin = apart(shot[2].color, shot[3].color, shot[0], k_plain);
    const Apart ground = apart(shot[2].color, shot[3].color, shot[0], k_floor);
    const Apart pane = apart(shot[0].color, shot[2].color, shot[0], k_pane);
    MESSAGE("traced " << traced << ": instance against material " << same.sum << " codes, worst "
                      << same.worst << "; the tint moved its block " << block.sum
                      << " and the pane, by the block behind the eye, " << pane.sum);
    CHECK(same.worst <= 1u);
    CHECK(block.sum > 0u);
    CHECK(twin.sum == 0u);
    CHECK(ground.sum == 0u);  // with no bounce, a tint reaches nothing that is not its own
    if (reflects) {
      CHECK(pane.sum > 0u);  // the block is seen nowhere but in the pane
    } else {
      MESSAGE("this device traces no reflection: the pane's half is not held here");
    }
  }
}

// The least a colour given to the block must move the floor, in codes: one at each pixel of floor
// the block's two sunlit sides face from close by. From `eye()` a metre at depth d is 154 / d
// pixels (80 over the tangent of half the camera's 55 degrees) and the picture's foot is the floor
// at 2.8 m, so before the block, to its face at 3.25 m, are 13 rows of about 77 pixels, and beside
// it, the nearer half of the gap to its twin, 24 rows of about 36: 1,865. At those pixels the light
// a tint of 0.15 and 0.08 takes away is several hundredths of the sun's, a few codes in green and
// in blue.
constexpr u64 k_floor_codes = 1800;

// Under `bounce` and not `sky`: a `sky` sample that meets a surface brings back nothing, so no
// hit's colour can reach the floor there, whoever gave it.
TEST_CASE("instance tint: the bounce carries the colour the material would") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_instance_tint_bounce");
  REQUIRE(tmp.ok());
  const Fixture fixture(tmp);
  const ScopedTunable bounce("renderer.gi.mode", "bounce");
  RenderSettings settings;
  settings.shadows = ShadowMode::RayTraced;
  const Colour given[3] = {Colour::Instance, Colour::Material, Colour::None};
  CapturedFrame shot[3];
  for (u32 s = 0; s < 3; ++s) {
    Rig rig;
    if (!rig.build(gpu.device, fixture.scene(given[s], Colour::None), settings)) {
      REQUIRE_MESSAGE(rig.unavailable, rig.error);
      MESSAGE("skipped: " << rig.error);
      return;
    }
    if (rig.resolved.gi_mode != GiMode::Bounce) {
      MESSAGE("skipped: this device has no bounce");
      return;
    }
    REQUIRE_MESSAGE(rig.shoot(48, shot[s]), rig.error);
  }
  // On the floor, which is no tinted instance: whatever moves there is light off the block. The
  // cache's cells are filled by threads in any order, so the two that should agree are held to an
  // eighth of what the tint does rather than to the byte.
  const Apart same = apart(shot[0].color, shot[1].color, shot[0], k_floor);
  const Apart moved = apart(shot[0].color, shot[2].color, shot[0], k_floor);
  // The control: a colour the bounce certainly has, the material's own. Without it a floor that no
  // colour reaches reads as a tint that was lost.
  const Apart control = apart(shot[1].color, shot[2].color, shot[0], k_floor);
  MESSAGE("the floor: instance against material " << same.sum << " codes, material against plain "
                                                  << control.sum << ", tinted against plain "
                                                  << moved.sum);
  REQUIRE(control.sum > k_floor_codes);
  CHECK(moved.sum > 0u);
  CHECK(same.sum * 8 < moved.sum);
}

TEST_CASE("instance tint: the reference path tracer reads the tint the frame does") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_instance_tint_reference");
  REQUIRE(tmp.ok());
  const Fixture fixture(tmp);
  const ScopedTunable no_bounce("renderer.gi.mode", "off");
  RenderSettings settings;
  settings.shadows = ShadowMode::RayTraced;
  const Colour given[3] = {Colour::Instance, Colour::Material, Colour::None};
  ReferenceFrame traced[3];
  CapturedFrame ids;
  for (u32 s = 0; s < 3; ++s) {
    Rig rig;
    if (!rig.build(gpu.device, fixture.scene(given[s], given[s]), settings, true)) {
      REQUIRE_MESSAGE(rig.unavailable, rig.error);
      MESSAGE("skipped: " << rig.error);
      return;
    }
    if (s == 0) REQUIRE_MESSAGE(rig.shoot(1, ids), rig.error);
    ReferenceSettings rs;
    rs.spp = 32;
    rs.max_bounces = 2;
    rs.pixel_center = true;
    REQUIRE_MESSAGE(rig.reference.render(eye(), rs, traced[s], &rig.error), rig.error);
  }
  // One seed, so the same paths: the two agree but for a path a last bit of throughput turned. With
  // the picture case this ties the frame to its judge: each draws the tint as the same material,
  // and `reference_tests.cpp` holds the two to each other on materials.
  const Apart same = apart(traced[0].color, traced[1].color, ids, k_everything);
  const Apart moved = apart(traced[0].color, traced[2].color, ids, k_everything);
  const Apart block = apart(traced[0].color, traced[2].color, ids, k_near);
  MESSAGE("the reference: instance against material " << same.sum << " codes, worst " << same.worst
                                                      << "; tinted against plain " << moved.sum);
  CHECK(block.sum > 0u);
  CHECK(same.sum * 50 < moved.sum);
}

TEST_CASE("instance tint: the constant with no instance tinted draws the same bytes") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_instance_tint_none");
  REQUIRE(tmp.ok());
  const Fixture fixture(tmp);
  const ScopedTunable no_bounce("renderer.gi.mode", "off");
  CapturedFrame shot[2];
  for (u32 s = 0; s < 2; ++s) {
    SceneDesc desc = fixture.scene(Colour::None, Colour::None);
    // An entry whose code is none: the pipelines read the bits, and every instance's are zero.
    if (s == 1) desc.tints.push_back(InstanceTint{k_near, 0u});
    Rig rig;
    if (!rig.build(gpu.device, desc, RenderSettings{})) {
      REQUIRE_MESSAGE(rig.unavailable, rig.error);
      MESSAGE("skipped: " << rig.error);
      return;
    }
    CHECK(rig.scene.data().tinted == (s == 1));
    REQUIRE_MESSAGE(rig.shoot(2, shot[s]), rig.error);
  }
  CHECK(shot[0].covered > 1000u);
  CHECK(shot[0].color == shot[1].color);
}

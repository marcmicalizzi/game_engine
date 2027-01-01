// A surface the rain has wet (roadmap W408; docs/subsystems/materials.md, "A wet surface").
//
// Every reader is held to one sentence, as an instance's tint is (instance_tint_tests.cpp): **a wet
// surface is the surface of a dry material whose colour and roughness are the term's**. So a device
// case draws a scene twice, the water given once by the scene and once by a material written with
// what gfx's double mirror says of it, and compares the pictures: as the eye sees it, in a pane
// that reflects it, in the light it bounces on the floor and through the reference path tracer.
//
// The other half needs no device: the kinds, the file's entries and their refusals, the record laid
// in a table made here, and that a dry scene gives no pipeline the constant and lays nothing.
#include "test_device.h"

#include <domain/gfx/device.h>
#include <domain/gfx/visibility_resolve.h>
#include <domain/gfx/wet_surface.h>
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
#include <systems/renderer/wet_surfaces.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>
#include <wet_surface_reference.h>

#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::renderer;

namespace {

bool write_file(const std::string& path, const void* data, usize bytes) {
  std::ofstream f(path, std::ios::binary);
  f.write(static_cast<const char*>(data), static_cast<std::streamsize>(bytes));
  return f.good();
}

std::string slashes(std::string s) {
  for (char& c : s)
    if (c == '\\') c = '/';
  return s;
}

// A float in the digits that read back to it.
std::string exact(f64 v) {
  char text[32];
  std::snprintf(text, sizeof(text), "%.9g", v);
  return text;
}

void put_u32(std::vector<u8>& out, u32 v) {
  for (u32 i = 0; i < 4; ++i)
    out.push_back(static_cast<u8>((v >> (8 * i)) & 0xffu));
}
void put_f32(std::vector<u8>& out, f32 v) { put_u32(out, std::bit_cast<u32>(v)); }

// A unit cube of one material, as a GLB of the case's own (instance_tint_tests.cpp's).
bool write_cube(const std::string& path, const f64 (&color)[3], f64 roughness) {
  const Vec3 face[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
  const Vec3 side[6] = {{0, 1, 0}, {0, 1, 0}, {0, 0, 1}, {0, 0, 1}, {1, 0, 0}, {1, 0, 0}};
  std::vector<u8> bin;
  for (u32 i = 0; i < 6; ++i) {
    const Vec3 t = side[i];
    const Vec3 b = cross(face[i], t);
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
      exact(color[0]) + "," + exact(color[1]) + "," + exact(color[2]) +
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
// The tint's: a floor, a smooth dark pane across the far end, a block and a block of the same stone
// the scene says nothing of, and a block behind the eye that only the pane shows.
constexpr u32 k_floor = 0;
constexpr u32 k_pane = 1;
constexpr u32 k_near = 2;
constexpr u32 k_plain = 3;

constexpr f64 k_stone[3] = {0.8, 0.7, 0.6};
constexpr f64 k_stone_roughness = 0.9;
constexpr f32 k_brick = 0.326f;

enum class Look { Dry, Wet, Twin };

struct Fixture {
  const test::TempDir& tmp;
  f32 wetness;

  Fixture(const test::TempDir& dir, f32 s) : tmp(dir), wetness(s) {
    const gfx::wet_surface_reference::Wet wet = gfx::wet_surface_reference::term(
        k_stone, k_stone_roughness, 0.0, static_cast<f64>(s), static_cast<f64>(k_brick));
    const f64 floor[3] = {0.7, 0.7, 0.7};
    const f64 pane[3] = {0.04, 0.04, 0.04};
    REQUIRE(write_cube(tmp.file("wet.glb"), k_stone, k_stone_roughness));
    REQUIRE(write_cube(tmp.file("twin.glb"), wet.albedo, wet.roughness));
    REQUIRE(write_cube(tmp.file("floor.glb"), floor, 0.9));
    REQUIRE(write_cube(tmp.file("pane.glb"), pane, 0.05));
    REQUIRE(write_cube(tmp.file("plain.glb"), k_stone, k_stone_roughness));
  }

  // Mesh 0 is the stone the scene says is brick; mesh 4 the same stone with nothing said.
  SceneDesc scene(Look near_block, Look behind) const {
    SceneDesc desc;
    for (const char* name : {"wet.glb", "twin.glb", "floor.glb", "pane.glb", "plain.glb"})
      desc.meshes.push_back(slashes(tmp.file(name)));
    desc.ddc = slashes(tmp.file("ddc"));
    const auto mesh_of = [](Look look) {
      return look == Look::Wet ? 0u : (look == Look::Twin ? 1u : 4u);
    };
    const auto add = [&](u32 mesh, Vec3 at, Vec3 scale) {
      SceneInstance i;
      i.mesh = mesh;
      i.transform.position = at;
      i.transform.scale = scale;
      desc.instances.push_back(i);
    };
    add(2, Vec3{0.0f, -0.25f, 0.0f}, Vec3{24.0f, 0.5f, 24.0f});
    add(3, Vec3{0.0f, 1.5f, -6.0f}, Vec3{9.0f, 3.0f, 0.2f});
    add(mesh_of(near_block), Vec3{-1.7f, 0.75f, -3.0f}, Vec3{1.5f, 1.5f, 1.5f});
    add(4, Vec3{1.7f, 0.75f, -3.0f}, Vec3{1.5f, 1.5f, 1.5f});
    add(mesh_of(behind), Vec3{0.0f, 1.2f, 4.0f}, Vec3{3.0f, 2.4f, 1.0f});
    if (near_block == Look::Wet || behind == Look::Wet) say_wet(desc, wetness);
    return desc;
  }

  static void say_wet(SceneDesc& desc, f32 s) {
    desc.mesh_info.resize(desc.meshes.size());
    desc.mesh_info[0].wetting.push_back(SceneMeshInfo::MaterialWetting{-1, k_brick});
    desc.surface_wetness = s;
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

// The grounding page's table (docs/experiments/wet-surfaces-grounding.md, "What the code takes").
TEST_CASE("wet surface: a kind is the porosity its page gives") {
  CHECK(wet_kind_porosity(scene::WetKind::Sealed) == 0.0f);
  CHECK(wet_kind_porosity(scene::WetKind::Brick) == 0.326f);
  CHECK(wet_kind_porosity(scene::WetKind::Sandstone) == 0.29f);
  CHECK(wet_kind_porosity(scene::WetKind::Limestone) == 0.352f);
  CHECK(wet_kind_porosity(scene::WetKind::Travertine) == 0.0391f);
  CHECK(wet_kind_porosity(scene::WetKind::Granite) == 0.017f);
  CHECK(wet_kind_porosity(scene::WetKind::Softwood) == 0.714f);
  CHECK(wet_kind_porosity(scene::WetKind::Hardwood) == 0.547f);
  CHECK(wet_kind_porosity(scene::WetKind::Cotton) == 0.63f);
}

TEST_CASE("scene file: a mesh's wetting is read in order, and a wrong entry refused") {
  const test::TempDir tmp("renderer_wet_read");
  REQUIRE(tmp.ok());
  const std::string path = tmp.file("scene.json");
  const auto read = [&](const char* wetting, SceneDesc& desc, std::string& error) {
    const std::string text =
        std::string(R"({"format":"engine.scene.v1","name":"wet-read",)"
                    R"("meshes":[{"name":"a","path":"a.glb")") +
        wetting + R"(}],"instances":[{"mesh":0,"translation":[0,0,0]}]})";
    REQUIRE(write_file(path, text.data(), text.size()));
    return read_scene_file(path, desc, error);
  };
  std::string error;
  SceneDesc said;
  const char* two = R"(,"wetting":[{"kind":"Brick"},{"material":1,"porosity":0.1}])";
  REQUIRE_MESSAGE(read(two, said, error), error);
  REQUIRE(said.mesh_info.size() == 1);
  REQUIRE(said.mesh_info[0].wetting.size() == 2);
  CHECK(said.mesh_info[0].wetting[0].material == -1);
  CHECK(said.mesh_info[0].wetting[0].porosity == 0.326f);
  CHECK(said.mesh_info[0].wetting[1].material == 1);
  CHECK(said.mesh_info[0].wetting[1].porosity == 0.1f);
  CHECK(said.surface_wetness == 0.0f);
  CHECK_FALSE(wet_surfaces_held(said));  // materials that would take water, and none falls
  SceneDesc silent;
  REQUIRE_MESSAGE(read("", silent, error), error);
  CHECK(silent.mesh_info[0].wetting.empty());

  struct Refusal {
    const char* entry;
    const char* says;
  };
  const Refusal refusals[] = {
      {R"(,"wetting":[{}])", "needs a porosity or a kind"},
      {R"(,"wetting":[{"kind":"Brick","porosity":0.3}])", "beside a kind"},
      {R"(,"wetting":[{"porosity":1.5}])", "within [0, 1]"},
      {R"(,"wetting":[{"porosity":-0.1}])", "within [0, 1]"},
      {R"(,"wetting":[{"material":-2,"kind":"Brick"}])", "-1 (every material) or an index"}};
  for (const Refusal& refusal : refusals) {
    CAPTURE(std::string(refusal.entry));
    SceneDesc refused;
    error.clear();
    CHECK_FALSE(read(refusal.entry, refused, error));
    CHECK_MESSAGE(error.find(refusal.says) != std::string::npos, error);
  }

  // The entries' one rule: a later entry wins, and an index past the materials moves nothing.
  Vector<f32> porosity;
  porosity.resize(3, -1.0f);
  Vector<SceneMeshInfo::MaterialWetting> asked;
  asked.push_back({-1, 0.3f});
  asked.push_back({1, 0.0f});
  REQUIRE(apply_mesh_wetting(asked, porosity, error));
  CHECK(porosity[0] == 0.3f);
  CHECK(porosity[1] == 0.0f);
  CHECK(porosity[2] == 0.3f);
  asked.push_back({3, 0.5f});
  CHECK_FALSE(apply_mesh_wetting(asked, porosity, error));
  CHECK_MESSAGE(error.find("material 3 of 3") != std::string::npos, error);
  CHECK(porosity[0] == 0.3f);
}

// Red with `if (held)` taken out of `scene_wet_specialize`, or a `scene_wet_specialize` left out of
// one of the choices.
TEST_CASE("wet surface: a dry scene gives no pipeline the constant") {
  for (const bool shadows : {false, true}) {
    for (const bool water : {false, true}) {
      CAPTURE(shadows);
      CAPTURE(water);
      ScenePipelineFacts facts;
      facts.water = water;
      const ResolvePipelineChoice off = resolve_pipeline_choice(facts, shadows, 0);
      const gfx::Specialization bounce_off = scene_gi_sample_specialization(facts, 0, 0);
      facts.wet = true;
      const ResolvePipelineChoice on = resolve_pipeline_choice(facts, shadows, 0);
      const gfx::Specialization bounce_on = scene_gi_sample_specialization(facts, 0, 0);
      CHECK(constant_of(off.specialization, gfx::k_spec_scene_wet) == ~0u);
      CHECK(constant_of(bounce_off, gfx::k_spec_scene_wet) == ~0u);
      CHECK(constant_of(on.specialization, gfx::k_spec_scene_wet) == 1u);
      CHECK(constant_of(bounce_on, gfx::k_spec_scene_wet) == 1u);
      CHECK(std::string(on.module) == std::string(off.module));
      REQUIRE(on.specialization.count == off.specialization.count + 1u);
      for (u32 i = 0; i < off.specialization.count; ++i) {
        CHECK(constant_of(on.specialization, off.specialization.ids[i]) ==
              off.specialization.values[i]);
      }
      CHECK(bounce_on.count == bounce_off.count + 1u);
    }
  }
  // Both a water and a material that takes it; and the early compile asks the load's question.
  SceneDesc desc;
  desc.meshes.push_back("a.glb");
  desc.mesh_info.resize(1);
  ResolvedSettings resolved;
  const auto predicted = [&] {
    const bool held = wet_surfaces_held(desc);
    CHECK(predict_resolve_variant(desc, resolved, gfx::Format::R8G8B8A8Unorm).wet == held);
    SceneData data;
    data.mesh_info = desc.mesh_info;
    data.surface_wetness = desc.surface_wetness;
    CHECK(wet_surfaces_held(data) == held);
    return held;
  };
  CHECK_FALSE(predicted());
  desc.surface_wetness = 0.5f;
  CHECK_FALSE(predicted());  // rain on a scene that says nothing of its materials
  desc.mesh_info[0].wetting.push_back({-1, k_brick});
  CHECK(predicted());
  desc.surface_wetness = 0.0f;
  CHECK_FALSE(predicted());
}

// The table by hand: four rows of a mesh, the second of them water's. Red for the dry half with the
// `wet_surfaces_held` test taken out of `seat_wet_surfaces`; for the wet with the class test taken
// out of `fill_wet_surfaces`.
TEST_CASE("wet surface: the record, the words and a band as the table holds them") {
  const auto lay = [](SceneData& data, Vector<gfx::ResolveMaterial>& table, Vector<u8>& marks) {
    seat_wet_surfaces(data, table, marks);
    Vector<u32> base;
    base.push_back(table.size());
    for (u32 k = 0; k < 4; ++k) {
      gfx::ResolveMaterial material;
      material.albedo.w = 0.9f;
      if (k == 1) material.flags = gfx::k_material_water;
      table.push_back(material);
      marks.push_back(u8{1});
    }
    fill_wet_surfaces(data, base, table, marks);
  };
  SceneData data;
  data.sources.resize(1);
  data.sources[0].data.materials.resize(3);  // and the default the upload appends
  data.mesh_info.resize(1);
  data.mesh_info[0].wetting.push_back({-1, k_brick});
  data.mesh_info[0].wetting.push_back({2, 0.0f});  // the last is sealed

  Vector<gfx::ResolveMaterial> dry, wet, damp;
  Vector<u8> dry_marks, wet_marks, damp_marks;
  lay(data, dry, dry_marks);
  REQUIRE(dry.size() == 4);  // no wetness: the four rows, untouched
  for (const gfx::ResolveMaterial& material : dry)
    CHECK((material.flags & gfx::k_material_may_reflect) == 0u);

  data.surface_wetness = 1.0f;
  lay(data, wet, wet_marks);
  REQUIRE(wet.size() == 6);
  REQUIRE(wet_marks.size() == 6);
  CHECK(wet_marks[0] == 0);
  CHECK(wet_marks[5] == 0);
  const auto record = std::bit_cast<gfx::WetSurfaceRecord>(wet[0]);
  CHECK(record.wetness == 1.0f);
  CHECK(record.first_word == 5u);
  CHECK(record.word_count == 5u);
  CHECK(record.band_count == 0u);
  const auto words = std::bit_cast<gfx::WetSurfaceWords>(wet[5]);
  CHECK(words.word[0] == 0.0f);
  CHECK(words.word[1] == gfx::wet_surface_word(k_brick));
  CHECK(words.word[2] == 0.0f);  // water's row keeps none, though the entry named it
  CHECK(words.word[3] == gfx::wet_surface_word(0.0f));
  CHECK(words.word[4] == 0.0f);  // the appended default is not the file's
  // A film mirrors, so both that carry a word may reflect, and nothing else gained a bit.
  CHECK(gfx::material_reflects(wet[1]));
  CHECK(wet[2].flags == gfx::k_material_water);
  CHECK(gfx::material_reflects(wet[3]));
  CHECK(wet[4].flags == 0u);

  // Damp, with no film: 0.9 falls to 0.68 at the most, and no ray is asked.
  data.surface_wetness = 0.8f;
  lay(data, damp, damp_marks);
  CHECK(damp[1].flags == 0u);
  CHECK(damp[3].flags == 0u);

  // A pond of 6 m about (3, -2), its level 0.2 and half a metre of band: a box from (-3, -8) to
  // (9, 4), from the corner of the cell (-1, 0, -1).
  data.surface_wetness = 0.0f;
  data.mesh_info.resize(2);
  SceneWater& pond = data.mesh_info[1].water.emplace();
  pond.body.level_m = 0.2;
  pond.body.wall_wet_m = 0.5f;
  scene::WaterCircle circle;
  circle.center = WorldPos{3.0, 0.0, -2.0};
  circle.radius_m = 6.0f;
  pond.body.shape.circle = circle;
  Vector<gfx::ResolveMaterial> banded;
  Vector<u8> banded_marks;
  lay(data, banded, banded_marks);
  REQUIRE(banded.size() == 7);
  const auto laid = std::bit_cast<gfx::WetSurfaceRecord>(banded[0]);
  CHECK(laid.wetness == 0.0f);
  REQUIRE(laid.band_count == 1u);
  REQUIRE(laid.first_band == 6u);
  const auto band = std::bit_cast<gfx::WetSurfaceBand>(banded[6]);
  CHECK(band.cell == Vec3i{-1, 0, -1});
  CHECK(band.level == 0.2f);
  CHECK(band.lo.x == 61.0f);
  CHECK(band.lo.y == 56.0f);
  CHECK(band.hi.x == 73.0f);
  CHECK(band.hi.y == 68.0f);
  CHECK(band.height == 0.5f);
  CHECK(gfx::material_reflects(banded[1]));  // whole at the waterline: a film there
}

TEST_CASE("wet surface: a load refuses a material its file does not have") {
  const test::TempDir tmp("renderer_wet_load");
  REQUIRE(tmp.ok());
  const Fixture fixture(tmp, 1.0f);
  SceneDesc desc = fixture.scene(Look::Wet, Look::Dry);
  std::string error;
  SceneData data;
  REQUIRE_MESSAGE(load_scene(desc, data, error), error);
  CHECK(data.surface_wetness == 1.0f);
  CHECK(wet_surfaces_held(data));
  desc.mesh_info[0].wetting.push_back({1, 0.3f});
  SceneData refused;
  CHECK_FALSE(load_scene(desc, refused, error));
  CHECK_MESSAGE(error.find("wetting names material 1 of 1") != std::string::npos, error);
}

// Red for the eye with the resolve's `if (k_scene_wet)` block taken out, for the pane with
// hit_shade.slang's.
TEST_CASE("wet surface: the eye and a pane see the material the water would make") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const ScopedTunable no_bounce("renderer.gi.mode", "off");
  // Damp under the rasterizer, and under a film, whose mirror is a ray, traced.
  for (const bool traced : {false, true}) {
    CAPTURE(traced);
    const test::TempDir tmp("renderer_wet_picture");
    REQUIRE(tmp.ok());
    const Fixture fixture(tmp, traced ? 1.0f : 0.8f);
    RenderSettings settings;
    if (traced) {
      settings.raster = RasterMode::RayTrace;
      settings.shadows = ShadowMode::RayTraced;
    }
    const SceneDesc scenes[4] = {
        fixture.scene(Look::Wet, Look::Wet), fixture.scene(Look::Twin, Look::Twin),
        fixture.scene(Look::Wet, Look::Dry), fixture.scene(Look::Dry, Look::Dry)};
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
    // One code of room: the twin's colour and roughness went through a file's text.
    const Apart same = apart(shot[0].color, shot[1].color, shot[0], k_everything);
    const Apart block = apart(shot[0].color, shot[3].color, shot[0], k_near);
    const Apart unsaid = apart(shot[2].color, shot[3].color, shot[0], k_plain);
    const Apart pane = apart(shot[0].color, shot[2].color, shot[0], k_pane);
    MESSAGE("traced " << traced << ": wet against its twin " << same.sum << " codes, worst "
                      << same.worst << "; the water moved its block " << block.sum
                      << " and the pane, by the block behind the eye, " << pane.sum);
    REQUIRE_MESSAGE(block.sum > 0u, "the water moves the near block the eye sees");
    CHECK(same.worst <= 1u);
    CHECK(unsaid.worst <= 1u);  // the stone the scene says nothing of, in a wet scene
    if (reflects) {
      CHECK(pane.sum > 0u);  // the block is seen nowhere but in the pane
    } else {
      MESSAGE("this device traces no reflection: the pane's half is not held here");
    }
  }
}

// The least the wet block must move the floor, in codes. An estimate by proportion and not this
// scene's measurement: the tint's own floor (instance_tint_tests.cpp, `k_floor_codes`, 1,800, a
// code a pixel over the same pixels) by the light this block takes away over what that tint did. At
// 0.8 a brick keeps 0.833, 0.788 and 0.749 of the stone's 0.8, 0.7 and 0.6, so 0.43 of reflectance
// goes over the three channels, where the tint took 1.23: 0.35 of 1,800 is 630. That is a third of
// a code a pixel, so it leans on the floor beside the block moving by whole codes, as it does under
// the tint; the message prints what it was.
constexpr u64 k_floor_codes = 600;

// Red with gi_update.slang's `if (k_scene_wet)` block taken out.
TEST_CASE("wet surface: the bounce carries the colour the water makes") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_wet_bounce");
  REQUIRE(tmp.ok());
  const Fixture fixture(tmp, 0.8f);
  const ScopedTunable bounce("renderer.gi.mode", "bounce");
  RenderSettings settings;
  settings.shadows = ShadowMode::RayTraced;
  const Look given[3] = {Look::Wet, Look::Twin, Look::Dry};
  CapturedFrame shot[3];
  for (u32 s = 0; s < 3; ++s) {
    Rig rig;
    if (!rig.build(gpu.device, fixture.scene(given[s], Look::Dry), settings)) {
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
  // On the floor alone. The cache's cells are filled by threads in any order, so the two that
  // should agree are held to a share of what the water does: the tint's eighth, by the same 0.35.
  const Apart same = apart(shot[0].color, shot[1].color, shot[0], k_floor);
  const Apart moved = apart(shot[0].color, shot[2].color, shot[0], k_floor);
  const Apart control = apart(shot[1].color, shot[2].color, shot[0], k_floor);
  MESSAGE("the floor: wet against its twin " << same.sum << " codes, twin against dry "
                                             << control.sum << ", wet against dry " << moved.sum);
  REQUIRE(control.sum > k_floor_codes);
  REQUIRE_MESSAGE(moved.sum > 0u, "the wet block's bounce moves the floor");
  CHECK(same.sum * 3 < moved.sum);
}

// Red with path_trace.slang's `if (k_scene_wet)` block taken out.
TEST_CASE("wet surface: the reference path tracer wets what the frame does") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_wet_reference");
  REQUIRE(tmp.ok());
  const Fixture fixture(tmp, 0.8f);
  const ScopedTunable no_bounce("renderer.gi.mode", "off");
  RenderSettings settings;
  settings.shadows = ShadowMode::RayTraced;
  const Look given[3] = {Look::Wet, Look::Twin, Look::Dry};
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
  // One seed, so the same paths; the share is the tint case's fiftieth by the same 0.35.
  const Apart same = apart(traced[0].color, traced[1].color, ids, k_everything);
  const Apart moved = apart(traced[0].color, traced[2].color, ids, k_everything);
  const Apart block = apart(traced[0].color, traced[2].color, ids, k_near);
  MESSAGE("the reference: wet against its twin " << same.sum << " codes, worst " << same.worst
                                                 << "; wet against dry " << moved.sum);
  REQUIRE_MESSAGE(block.sum > 0u, "the water moves the near block in the traced picture");
  CHECK(same.sum * 17 < moved.sum);
}

// A dry scene is the bytes it was, whatever it says its materials are made of; and with the
// constant on, a surface nobody described is unmoved: there the one mesh with a porosity has no
// instance. Red for the first with the wetness left out of `wet_surfaces_held`; for the second with
// `wet_surface_porosity` answering 0 for a row with no word.
TEST_CASE("wet surface: a dry scene is its bytes, and an unsaid surface unmoved in the rain") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_wet_none");
  REQUIRE(tmp.ok());
  const Fixture fixture(tmp, 1.0f);
  const ScopedTunable no_bounce("renderer.gi.mode", "off");
  CapturedFrame shot[3];
  for (u32 s = 0; s < 3; ++s) {
    SceneDesc desc = fixture.scene(Look::Dry, Look::Dry);
    if (s != 0) Fixture::say_wet(desc, s == 1 ? 0.0f : 1.0f);
    Rig rig;
    if (!rig.build(gpu.device, desc, RenderSettings{})) {
      REQUIRE_MESSAGE(rig.unavailable, rig.error);
      MESSAGE("skipped: " << rig.error);
      return;
    }
    CHECK(wet_surfaces_held(rig.scene.data()) == (s == 2));
    REQUIRE_MESSAGE(rig.shoot(2, shot[s]), rig.error);
  }
  REQUIRE_MESSAGE(shot[0].covered > 1000u, "the scene stands in the picture");
  CHECK(shot[0].color == shot[1].color);
  // Another pipeline, so its arithmetic may be the driver's own to a code.
  CHECK(apart(shot[0].color, shot[2].color, shot[0], k_everything).worst <= 1u);
}

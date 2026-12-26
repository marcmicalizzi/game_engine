// The ground's snow on the scene's meshes (roadmap W410; docs/subsystems/renderer.md, "Snow on
// things"). With no device: which pipelines are told of it, what a scene file may say, and the
// record against the ground's own rule. On one: a block beside snowy ground has the ground's colour
// on its top and its own on its sides, a flue that holds none is bare, the reference path tracer
// draws the same, and a scene that does not ask draws and uploads what it did.
#include "snow_cover_reference.h"
#include "test_device.h"

#include <domain/gfx/device.h>
#include <domain/gfx/snow_cover.h>
#include <domain/gfx/visibility_resolve.h>
#include <domain/scene_gen/ground_masks.h>
#include <domain/scene_gen/scene_gen.h>
#include <foundation/image/decode.h>
#include <foundation/image/metrics.h>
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
#include <systems/renderer/snow_cover.h>
#include <systems/renderer/wet_surfaces.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::renderer;

namespace {

// ---- a flat ground, all of it the palette's layer 1 ---------------------------------------------

constexpr u32 k_cells = 8;
f32 flat_height(const void*, f32, f32) noexcept { return 0.0f; }
f32 flat_height_mm(const void*, f64, i64, i64) noexcept { return 0.0f; }
f32 flat_surface_mm(const void*, i64, i64) noexcept { return 0.0f; }
void flat_grid(const void*, const scene_gen::Lattice&, i32, i32, u32 nx, u32 nz,
               std::span<f32> heights) noexcept {
  for (u32 i = 0; i < nx * nz; ++i)
    heights[i] = 0.0f;
}
bool snow_info(const void*, scene_gen::GroundMaskInfo& out) noexcept {
  out = scene_gen::GroundMaskInfo{};
  out.spacing_mm = 2000;
  out.cells = k_cells;
  out.tile_min_x = out.tile_min_z = -2;
  out.tile_max_x = out.tile_max_z = 1;
  out.palette = 2;
  out.budget = 2;
  return true;
}
bool snow_present(const void*, i32 tx, i32 tz) noexcept {
  return tx >= -2 && tx <= 1 && tz >= -2 && tz <= 1;
}
bool snow_tile(const void*, i32 tx, i32 tz, std::span<u32> words) noexcept {
  if (!snow_present(nullptr, tx, tz)) return false;
  for (u32& w : words)
    w = 0;
  words[0] = 0u | (1u << 8) | 0xFFFF0000u;
  for (u32 m = 0; m < scene_gen::mask_mips(k_cells); ++m) {
    const u32 side = scene_gen::mask_mip_side(k_cells, m);
    for (u32 p = 0; p < side * side; ++p)
      words[1 + scene_gen::mask_mip_offset(k_cells, m) + p] = 255u << 8;
  }
  return true;
}
constexpr scene_gen::GroundMaskOps k_snow_mask_ops{
    .present = &snow_present, .info = &snow_info, .tile = &snow_tile};
bool snow_masks(const void*, scene_gen::GroundMasks& out, std::string*) {
  out = scene_gen::GroundMasks{&k_snow_mask_ops, nullptr};
  return true;
}
constexpr scene_gen::GroundOps k_snow_ops{.destroy = nullptr,
                                          .height = &flat_height,
                                          .floor = nullptr,
                                          .grid = &flat_grid,
                                          .evaluate = nullptr,
                                          .travel_m = nullptr,
                                          .wind = nullptr,
                                          .transport = nullptr,
                                          .make_rings = nullptr,
                                          .open_tiles = nullptr,
                                          .record = nullptr,
                                          .height_mm = &flat_height_mm,
                                          .surface_mm = &flat_surface_mm,
                                          .floor_mm = &flat_surface_mm,
                                          .tile_source = nullptr,
                                          .masks = &snow_masks};
bool snow_make(const scene::Terrain&, const scene_gen::Context&, scene_gen::GroundProvider& out,
               std::string*) {
  out = scene_gen::GroundProvider(&k_snow_ops, nullptr);
  return true;
}
constexpr scene_gen::GroundProviderDesc k_snow_provider{
    .name = "snow_probe", .make = &snow_make, .flags = 0};
const scene_gen::Registrar k_snow_registrar{k_snow_provider};

// ---- the scene file -----------------------------------------------------------------------------

bool write_file(const std::string& path, const void* data, usize bytes) {
  std::ofstream f(path, std::ios::binary);
  f.write(static_cast<const char*>(data), static_cast<std::streamsize>(bytes));
  return f.good();
}
bool write_text(const std::string& path, const std::string& text) {
  return write_file(path, text.data(), text.size());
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

// A unit cube of one dark red material, as a GLB of the case's own.
bool write_block(const std::string& path) {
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
      R"("material":0}]}],"materials":[{"pbrMetallicRoughness":{"baseColorFactor":[)"
      R"(0.4,0.05,0.04,1],"metallicFactor":0,"roughnessFactor":0.9}}],"accessors":[)"
      R"({"bufferView":0,"componentType":5126,"count":24,"type":"VEC3",)"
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

// The scene's instances, in its order.
constexpr u32 k_block = 0;
constexpr u32 k_flue = 1;
constexpr u32 k_ground = 2;

// A block and a flue 1.5 m a side on 32 m of flat ground, all of it the snow layer. `flue` is what
// the file says of the second mesh after its path.
SceneDesc snowy_scene(const test::TempDir& tmp, bool on, const std::string& flue) {
  REQUIRE(write_block(tmp.file("block.glb")));
  REQUIRE(write_block(tmp.file("flue.glb")));
  const std::string path = tmp.file("scene.json");
  REQUIRE(write_text(
      path, std::string(R"({"format":"engine.scene.v1","name":"snowy","meshes":[)"
                        R"({"name":"block","path":"block.glb"},{"name":"flue","path":"flue.glb")") +
                flue +
                R"(}],"instances":[)"
                R"({"mesh":0,"translation":[-1.7,0.75,-3],"scale":[1.5,1.5,1.5]},)"
                R"({"mesh":1,"translation":[1.7,0.75,-3],"scale":[1.5,1.5,1.5]}],)"
                R"("terrain":{"size":17,"extent":16,"provider":"snow_probe","dune_height":0,)"
                R"("materials":{"layer_budget":2,"layers":[)"
                R"({"name":"soil","tint":[0.1,0.3,0.1]},)"
                R"({"name":"snow","tint":[0.85,0.87,0.9],"roughness_factor":0.7}]}}})"));
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
  desc.cache = false;
  desc.ddc = tmp.file("ddc");
  // The file's reader builds masks over an authored tile set alone; this ground answers its own.
  scene::TerrainMaskPriors priors;
  priors.snow = "snow";
  priors.snowline_m = -1000.0f;
  priors.snow_on_things = on;
  desc.terrain.masks.emplace();
  desc.terrain.masks->priors = priors;
  return desc;
}

Camera eye() {
  Camera c;
  c.position = WorldPos{0.0, 3.0, 2.5};
  c.target = WorldPos{0.0, 0.5, -3.0};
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

// `renderer.gi.mode` off for the length of a case: it is read when a renderer is made.
struct NoBounce {
  tunables::Tunable* tunable = tunables::find("renderer.gi.mode");
  std::string previous;
  NoBounce() {
    REQUIRE(tunable != nullptr);
    tunable->append_value(previous);
    REQUIRE(tunable->set_from_text("off"));
  }
  ~NoBounce() {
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

  bool shoot(gfx::ResolveMode mode, CapturedFrame& out) {
    FrameDesc frame;
    frame.camera = eye();
    frame.view_mode = static_cast<u32>(mode);
    if (!renderer.render_offscreen(frame, &error)) return false;
    frame.frame_index = 1;
    CaptureChannels channels;
    channels.ids = true;
    channels.normals = true;
    return renderer.capture(frame, channels, out, &error);
  }
};

// The colours of one instance's pixels that face up, or that face level: their count, and the least
// and the greatest code of each channel.
struct Seen {
  u32 pixels = 0;
  u32 least[3] = {255, 255, 255};
  u32 most[3] = {};
};
Seen seen(const CapturedFrame& f, u32 instance, bool up) {
  Seen out;
  for (u32 p = 0; p < f.color.size() / 4; ++p) {
    if (f.ids[u64{p} * k_id_words] != instance) continue;
    const u32 ny = f.normals[p * 3 + 1];
    if (up ? ny < 250u : ny < 126u || ny > 129u) continue;
    ++out.pixels;
    for (u32 c = 0; c < 3; ++c) {
      const u32 v = f.color[p * 4 + c];
      out.least[c] = v < out.least[c] ? v : out.least[c];
      out.most[c] = v > out.most[c] ? v : out.most[c];
    }
  }
  return out;
}

u32 constant_of(const gfx::Specialization& spec) {
  for (u32 i = 0; i < spec.count; ++i)
    if (spec.ids[i] == gfx::k_spec_scene_snow) return spec.values[i];
  return ~0u;  // not given
}

}  // namespace

// Turns red with `scene_snow_specialize` setting a 0 where there is no snow, or with the call left
// out of the resolve's choice or of the word the sun passes and the bounce share. The queue's sun
// passes take that word (`SceneRenderer::fact_specialization`). Two makers need a device and are not
// asked here: the class folds and the reference path tracer.
TEST_CASE("snow on things: a scene that lays none gives no pipeline the constant") {
  for (const bool shadows : {false, true}) {
    CAPTURE(shadows);
    ScenePipelineFacts facts;
    facts.terrain = true;
    const ResolvePipelineChoice off = resolve_pipeline_choice(facts, shadows, 0);
    const gfx::Specialization bounce_off = scene_gi_sample_specialization(facts, 0, 0);
    facts.snow = true;
    const ResolvePipelineChoice on = resolve_pipeline_choice(facts, shadows, 0);
    const gfx::Specialization bounce_on = scene_gi_sample_specialization(facts, 0, 0);
    CHECK(constant_of(off.specialization) == ~0u);
    CHECK(constant_of(bounce_off) == ~0u);
    CHECK(constant_of(on.specialization) == 1u);
    CHECK(constant_of(bounce_on) == 1u);
    CHECK(std::string(on.module) == std::string(off.module));  // the same module, one word more
    CHECK(on.specialization.count == off.specialization.count + 1u);
    CHECK(bounce_on.count == bounce_off.count + 1u);
  }
  // Over the whole list, the same pipelines either way, and with it both sun passes carry the word.
  ResolvedSettings resolved;
  resolved.shadows = true;
  ScenePipelineFacts facts;
  facts.terrain = true;
  CHECK(constant_of(scene_fact_specialization(facts)) == ~0u);
  ScenePipelineOptions options;
  options.diagnose = gfx::k_resolve_diagnose_sun_pass;  // the list describes the sun pass too
  const auto described = [&] {
    return describe_scene_pipelines(facts, resolved, options, gfx::Format::R8G8B8A8Unorm);
  };
  const Vector<ScenePipelineDesc> without = described();
  facts.snow = true;
  CHECK(constant_of(scene_fact_specialization(facts)) == 1u);
  const Vector<ScenePipelineDesc> with = described();
  REQUIRE(without.size() == with.size());
  bool half = false;
  bool sun = false;
  for (u32 i = 0; i < with.size(); ++i) {
    CHECK(with[i].slot == without[i].slot);
    CHECK(constant_of(without[i].specialization) == ~0u);
    const bool told = constant_of(with[i].specialization) == 1u;
    CHECK(with[i].specialization.count == without[i].specialization.count + (told ? 1u : 0u));
    half = half || (told && with[i].slot == ScenePipelineSlot::half_sun);
    sun = sun || (told && with[i].slot == ScenePipelineSlot::sun_pass);
  }
  CHECK(half);
  CHECK(sun);
}

// Turns red with the early prediction left out: a snowy scene's first pipeline is then thrown away.
TEST_CASE("snow on things: the switch is the ground's, and the early compile reads the same") {
  SceneDesc desc;
  const ResolvedSettings resolved;
  const auto predicted = [&] {
    return predict_resolve_variant(desc, resolved, gfx::Format::R8G8B8A8Unorm).snow;
  };
  CHECK_FALSE(scene_snow_on(desc.terrain));
  desc.terrain.enabled = true;
  desc.terrain.masks.emplace();
  desc.terrain.masks->priors.emplace();
  desc.terrain.masks->priors->snow = "snow";
  desc.terrain.masks->priors->snow_on_things = true;
  CHECK_FALSE(scene_snow_on(desc.terrain));  // no palette, so no snow to lay
  CHECK_FALSE(predicted());
  desc.terrain.materials.emplace();
  CHECK(scene_snow_on(desc.terrain));
  CHECK(predicted());
  desc.terrain.masks->priors->snow_on_things = false;
  CHECK_FALSE(scene_snow_on(desc.terrain));
  CHECK_FALSE(predicted());
}

// Turns red with the snowline's cell truncated towards zero, or the record's row counted from the
// first layer.
TEST_CASE("snow on things: the record names the ground's rows and holds the ground's rule") {
  TerrainDesc terrain;
  terrain.enabled = true;
  terrain.materials.emplace();
  for (const char* name : {"soil", "rock", "snow"}) {
    scene::TerrainMaterialLayer layer;
    layer.name = name;
    terrain.materials->layers.push_back(layer);
  }
  scene::TerrainMaskPriors priors;
  priors.snow = "snow";
  priors.snow_on_things = true;
  priors.pole_x = 3.0f;
  priors.pole_z = -4.0f;
  terrain.masks.emplace();
  std::string error;
  for (const f32 line : {1500.0f, 64.0f, 0.0f, -10.0f, -64.5f}) {
    CAPTURE(line);
    priors.snowline_m = line;
    terrain.masks->priors = priors;
    gfx::SnowCover cover;
    REQUIRE_MESSAGE(pack_scene_snow(terrain, 11, cover, &error), error);
    CHECK(cover.layer == 11u + 1u + 2u);   // the root, then the palette
    CHECK(cover.record == 11u + 1u + 3u);  // the record after the palette
    CHECK(cover.line_local >= 0.0f);
    CHECK(cover.line_local < 64.0f);
    CHECK(static_cast<f32>(cover.line_cell) * 64.0f + cover.line_local == line);
    CHECK(cover.pole_x == doctest::Approx(0.6f));
    CHECK(cover.pole_z == doctest::Approx(-0.8f));
    CHECK(cover.holds == 0u);
    CHECK(static_cast<double>(cover.sluff_lo) == doctest::Approx(snow_ref::slope_of(52.0)));
    CHECK(static_cast<double>(cover.sluff_hi) == doctest::Approx(snow_ref::slope_of(58.0)));
    // Unstated, a material holds as the ground does; stated, at its own angle by the same blend.
    const gfx::SnowHold plain = snow_hold_of({}, cover, priors.slope_blend_deg);
    CHECK(plain.hold == 1.0f);
    CHECK(plain.sluff_lo == cover.sluff_lo);
    CHECK(plain.sluff_hi == cover.sluff_hi);
    SceneMeshInfo::MaterialSnow slate;
    slate.hold = 0.5f;
    slate.slide_deg = 30.0f;
    const gfx::SnowHold held = snow_hold_of(slate, cover, priors.slope_blend_deg);
    CHECK(held.hold == 0.5f);
    CHECK(static_cast<double>(held.sluff_lo) == doctest::Approx(snow_ref::slope_of(27.0)));
    CHECK(static_cast<double>(held.sluff_hi) == doctest::Approx(snow_ref::slope_of(33.0)));
  }
  // A snowline the mask level's check lets through and no cell can hold: brought to its floor.
  terrain.masks->priors->snowline_m = -1.0e30f;
  gfx::SnowCover low;
  REQUIRE_MESSAGE(pack_scene_snow(terrain, 11, low, &error), error);
  CHECK(low.line_cell == -156250);  // ten million metres down, in cells of 64
  CHECK(low.line_local == 0.0f);
  terrain.masks->priors->snow = "ice";
  gfx::SnowCover none;
  CHECK_FALSE(pack_scene_snow(terrain, 11, none, &error));
  CHECK(error.find("\"ice\"") != std::string::npos);
}

// Turns red with either record moved: the wet surfaces' (W408) is entry 0 of the table it is in.
TEST_CASE("snow on things: the snow's record stands behind the wet surfaces' own") {
  for (const f32 wetness : {0.0f, 1.0f}) {
    CAPTURE(wetness);
    SceneData data;
    data.mesh_info.resize(1);
    data.mesh_info[0].wetting.push_back({-1, 0.326f});
    data.surface_wetness = wetness;
    CHECK(wet_surfaces_held(data) == (wetness > 0.0f));
    Vector<gfx::ResolveMaterial> table;
    Vector<u8> marks;
    seat_wet_surfaces(data, table, marks);
    CHECK(table.size() == gfx::snow_cover_row(wet_surfaces_held(data)));
  }
}

// Turns red with an entry the proxy box cannot take stopping the holds laid after it: a policy's box
// has one material, whatever its file had, and the load's check never saw the file.
TEST_CASE("snow on things: a mesh its policy withheld lays no hold and stops no other") {
  SceneData data;
  data.terrain.masks.emplace();
  data.terrain.masks->priors = scene::TerrainMaskPriors{};
  data.sources.resize(2);
  data.sources[0].data.materials.resize(1);  // the box
  data.sources[1].data.materials.resize(2);
  data.mesh_info.resize(2);
  data.mesh_info[0].snow.push_back({1, 0.0f, std::nullopt});  // the withheld file's second
  data.mesh_info[1].snow.push_back({1, 0.5f, std::nullopt});
  gfx::SnowCover cover;
  cover.sluff_lo = 1.25f;
  cover.sluff_hi = 1.5f;
  Vector<u32> bases;
  bases.push_back(2);
  bases.push_back(3);
  const Vector<gfx::SnowHold> holds = lay_snow_holds(data, bases, 5, cover);
  REQUIRE(holds.size() == 5u);
  for (u32 row = 0; row < 5; ++row) {
    CAPTURE(row);
    CHECK(holds[row].hold == (row == 4u ? 0.5f : 1.0f));
    CHECK(holds[row].sluff_lo == cover.sluff_lo);
    CHECK(holds[row].sluff_hi == cover.sluff_hi);
  }
  data.mesh_info[1].snow.clear();
  CHECK(lay_snow_holds(data, bases, 5, cover).empty());
}

// Turns red with a refusal left out, or with an earlier entry winning over a later one.
TEST_CASE("snow on things: a mesh says how its materials hold snow, and nonsense is refused") {
  const test::TempDir tmp("renderer_snow_read");
  REQUIRE(tmp.ok());
  const std::string path = tmp.file("scene.json");
  const auto read = [&](const std::string& said, SceneDesc& desc, std::string& error) {
    REQUIRE(write_text(path, R"({"format":"engine.scene.v1","name":"holds","meshes":[)"
                             R"({"name":"hut","path":"hut.glb")" +
                                 said + R"(}],"instances":[{"mesh":0,"translation":[0,0,0]}]})"));
    return read_scene_file(path, desc, error);
  };
  std::string error;
  SceneDesc silent;
  REQUIRE_MESSAGE(read("", silent, error), error);
  CHECK(silent.mesh_info[0].snow.empty());
  SceneDesc hut;
  REQUIRE_MESSAGE(
      read(R"(,"snow":[{"slide_deg":30},{"material":1,"hold":0},{"material":2,"hold":0.6}])", hut,
           error),
      error);
  REQUIRE(hut.mesh_info[0].snow.size() == 3);
  Vector<SceneMeshInfo::MaterialSnow> held;
  REQUIRE_MESSAGE(apply_mesh_snow(hut.mesh_info[0].snow, 3, held, error), error);
  REQUIRE(held.size() == 3);
  CHECK(held[0].hold == 1.0f);
  REQUIRE(held[0].slide_deg.has_value());
  CHECK(*held[0].slide_deg == 30.0f);
  CHECK(held[1].hold == 0.0f);
  CHECK_FALSE(held[1].slide_deg.has_value());  // a later entry is the material's whole word
  CHECK(held[2].hold == 0.6f);
  CHECK_FALSE(apply_mesh_snow(hut.mesh_info[0].snow, 2, held, error));
  CHECK(error.find("material 2 and the file has 2") != std::string::npos);
  for (const char* bad : {R"(,"snow":[{"material":-2}])", R"(,"snow":[{"hold":1.5}])",
                          R"(,"snow":[{"hold":-0.1}])", R"(,"snow":[{"slide_deg":0}])",
                          R"(,"snow":[{"slide_deg":120}])"}) {
    CAPTURE(std::string(bad));
    SceneDesc refused;
    error.clear();
    CHECK_FALSE(read(bad, refused, error));
    CHECK_MESSAGE(error.find("snow.") != std::string::npos, error);
  }
}

// **The row's clause, on the block**: its top is the ground's colour to a code, its sides its own,
// and the flue, which the file says holds none, is its own all over. Turns red with the hold's table
// left unread, with the up-turn's sign lost, or with the layer blended at under its whole share.
TEST_CASE("snow on things: a block's top is the ground's colour, its sides and a flue are bare") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_snow_picture");
  REQUIRE(tmp.ok());
  const NoBounce no_bounce;
  const SceneDesc desc = snowy_scene(tmp, true, R"(,"snow":[{"hold":0}])");
  for (const bool traced : {false, true}) {
    CAPTURE(traced);
    RenderSettings settings;
    if (traced) {
      settings.raster = RasterMode::RayTrace;
      settings.shadows = ShadowMode::RayTraced;
    }
    Rig rig;
    if (!rig.build(gpu.device, desc, settings)) {
      REQUIRE_MESSAGE(rig.unavailable, rig.error);
      MESSAGE("skipped, traced " << traced << ": " << rig.error);
      continue;
    }
    CHECK(rig.scene.has_snow_cover());
    CHECK_FALSE(rig.scene.has_water());  // the record's words are nobody's flags
    CHECK_FALSE(rig.scene.has_masked());
    CapturedFrame shot;
    REQUIRE_MESSAGE(rig.shoot(gfx::ResolveMode::Albedo, shot), rig.error);
    const Seen ground = seen(shot, k_ground, true);
    const Seen top = seen(shot, k_block, true);
    const Seen side = seen(shot, k_block, false);
    const Seen flue_top = seen(shot, k_flue, true);
    const Seen flue_side = seen(shot, k_flue, false);
    // From 3 m up and 5.5 m back, 55 degrees high, the block's top is about 41 pixels by 11 of the
    // 240 by 160, its front about 44 by 40.
    REQUIRE(ground.pixels > 5000u);
    REQUIRE(top.pixels > 200u);
    REQUIRE(side.pixels > 1000u);
    REQUIRE(flue_top.pixels > 200u);
    for (u32 c = 0; c < 3; ++c) {
      CAPTURE(c);
      // Within a code: a channel of the ground's is one blend's rounding away from the layer's.
      CHECK(std::abs(static_cast<i32>(top.least[c]) - static_cast<i32>(ground.least[c])) <= 1);
      CHECK(std::abs(static_cast<i32>(top.most[c]) - static_cast<i32>(ground.most[c])) <= 1);
      CHECK(side.most[c] == flue_side.most[c]);
      CHECK(flue_top.least[c] == flue_side.least[c]);
      CHECK(flue_top.most[c] == flue_side.most[c]);
    }
    CHECK(side.most[1] + 100u < top.least[1]);  // dark red against snow, in green
  }
}

// Rain and snow in one scene, each with a record in the one table: the block's side is darker than
// the dry scene's and its top is still the ground's snow. Turns red with the snow's record written
// over the wet surfaces', which dries the side, or read from their row, which bares the top.
TEST_CASE("snow on things: a wet block keeps its wet sides under the snow on its top") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_snow_wet");
  REQUIRE(tmp.ok());
  const NoBounce no_bounce;
  Seen side[2];
  for (const u32 wet : {0u, 1u}) {
    CAPTURE(wet);
    SceneDesc desc = snowy_scene(tmp, true, "");
    desc.mesh_info[0].wetting.push_back({-1, 0.326f});
    desc.surface_wetness = static_cast<f32>(wet);
    REQUIRE(wet_surfaces_held(desc) == (wet == 1u));
    Rig rig;
    if (!rig.build(gpu.device, desc, RenderSettings{})) {
      REQUIRE_MESSAGE(rig.unavailable, rig.error);
      MESSAGE("skipped: " << rig.error);
      return;
    }
    CapturedFrame shot;
    REQUIRE_MESSAGE(rig.shoot(gfx::ResolveMode::Albedo, shot), rig.error);
    const Seen ground = seen(shot, k_ground, true);
    const Seen top = seen(shot, k_block, true);
    side[wet] = seen(shot, k_block, false);
    REQUIRE(ground.pixels > 5000u);
    REQUIRE(top.pixels > 200u);
    REQUIRE(side[wet].pixels > 1000u);
    for (u32 c = 0; c < 3; ++c) {
      CAPTURE(c);
      CHECK(std::abs(static_cast<i32>(top.least[c]) - static_cast<i32>(ground.least[c])) <= 1);
      CHECK(std::abs(static_cast<i32>(top.most[c]) - static_cast<i32>(ground.most[c])) <= 1);
    }
  }
  // Wet through, a red of 0.4 is 0.606 of itself (wet_ground.slang): 170 codes fall to 135.
  CHECK(side[1].most[0] + 15u < side[0].most[0]);
}

// Turns red with the snow left out of either picture: a white top against a red one.
TEST_CASE("snow on things: the reference path tracer draws the snow the frame does") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_snow_reference");
  REQUIRE(tmp.ok());
  const NoBounce no_bounce;
  RenderSettings settings;
  settings.shadows = ShadowMode::RayTraced;
  settings.lights = false;
  ReferenceFrame traced[2];
  CapturedFrame shot[2];
  for (const u32 on : {0u, 1u}) {
    Rig rig;
    if (!rig.build(gpu.device, snowy_scene(tmp, on == 1u, R"(,"snow":[{"hold":0}])"), settings,
                   true)) {
      REQUIRE_MESSAGE(rig.unavailable, rig.error);
      MESSAGE("skipped: " << rig.error);
      return;
    }
    ReferenceSettings rs;
    rs.spp = 64;
    rs.max_bounces = 1;
    rs.pixel_center = true;
    REQUIRE_MESSAGE(rig.reference.render(eye(), rs, traced[on], &rig.error), rig.error);
    REQUIRE_MESSAGE(rig.shoot(gfx::ResolveMode::Shaded, shot[on]), rig.error);
  }
  image::Image a;
  image::Image b;
  a.width = b.width = shot[1].width;
  a.height = b.height = shot[1].height;
  a.channels = b.channels = 4;
  a.pixels = traced[1].color;
  b.pixels = shot[1].color;
  image::FloatImage map;
  std::string error;
  REQUIRE_MESSAGE(image::flip(a, b, map, image::FlipOptions{}, &error), error);
  const f32 mean = image::pool_mean(map);
  MESSAGE("FLIP mean, resolve against the path tracer over snowy things: " << mean);
  CHECK(mean < 0.05f);  // the masked ground's own bound (terrain_materials_tests.cpp)
  // The mean forgives a small block, so the block's top is asked in both, against its bare self.
  u64 sums[2][2] = {};
  u32 pixels = 0;
  for (u32 p = 0; p < shot[1].color.size() / 4; ++p) {
    if (shot[1].ids[u64{p} * k_id_words] != k_block || shot[1].normals[p * 3 + 1] < 250u) continue;
    ++pixels;
    for (const u32 on : {0u, 1u}) {
      sums[0][on] += shot[on].color[p * 4 + 1];
      sums[1][on] += traced[on].color[p * 4 + 1];
    }
  }
  REQUIRE(pixels > 200u);
  CHECK(sums[0][1] > sums[0][0] + u64{pixels} * 20u);
  CHECK(sums[1][1] > sums[1][0] + u64{pixels} * 20u);
}

// **Off costs nothing**: the switch off, the table is as long as it was, no buffer is held, and a
// mesh that states how it holds snow draws what a silent one does. Turns red with the row pushed
// whatever the switch says.
TEST_CASE("snow on things: with the switch off nothing is uploaded and nothing drawn moves") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_snow_off");
  REQUIRE(tmp.ok());
  const NoBounce no_bounce;
  u32 rows[3] = {};
  CapturedFrame shot[3];
  for (u32 s = 0; s < 3; ++s) {
    const SceneDesc desc = snowy_scene(tmp, s == 2, s == 0 ? "" : R"(,"snow":[{"hold":0}])");
    Rig rig;
    if (!rig.build(gpu.device, desc, RenderSettings{})) {
      REQUIRE_MESSAGE(rig.unavailable, rig.error);
      MESSAGE("skipped: " << rig.error);
      return;
    }
    CHECK(rig.scene.has_snow_cover() == (s == 2));
    CHECK((rig.scene.snow_holds.size != 0u) == (s == 2));
    rows[s] = rig.scene.material_count();
    REQUIRE_MESSAGE(rig.shoot(gfx::ResolveMode::Shaded, shot[s]), rig.error);
  }
  CHECK(rows[0] == rows[1]);
  CHECK(rows[2] == rows[0] + 1u);
  CHECK(shot[0].color == shot[1].color);
  CHECK_FALSE(shot[0].color == shot[2].color);  // the control: on, the block whitens
}

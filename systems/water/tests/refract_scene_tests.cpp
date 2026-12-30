// engine-lint: allow-test-device-profile every shot has traced shadows, on any rasterizer
//
// What is under the water is seen, on a GPU (docs/subsystems/water.md, "What is under the water";
// roadmap S86): a pool filling a basin of the renderer's ground, drawn through the renderer's
// reader and the resolve's ray-traced water module with the refraction ray on and off
// (`renderer.water.refract`). A pool over bare ground draws the same bytes either way (the ground
// stays the depth map's answer); a log on the bed is seen through the surface, on the water's
// pixels only, and the same frame twice is the same bytes; a log the frustum's bottom edge leaves
// out is still seen, because the submerged caster volume builds it into the frame's structures
// (`renderer.water.refract_volume`), as a caster and never drawn; and the sun that reaches a hit
// under the water is dimmed by Beer–Lambert over its refracted path up to the surface, against
// the double-precision reference (`water_reference.h`'s `submerged_sun`).
//
// W369 (`renderer.water.refract_objects`, on since 2026-12-20): with the switch, what stands in
// the water is whole to its waterline — a stone lower than the old ground margin, a post in water
// shallower than the old 0.15 m of path, a plank under a live body's 10 cm — and the bare pool
// still draws what it drew, its ground now told by what it is, as does a pool with no shore record
// and no live grid, whose ground the block names (`ResolveParams::water_ground_mesh`). Off, the
// pipelines and the pictures are the ones before. Every case sets the switch for each shot and
// puts it back to its default.
//
// W445 (`renderer.textures.hit_floor`, off): a plate on the bed whose UVs lie on a line reads no
// level of its texture that the texture bound has let go.
//
// The pool and its shots are refract_shot.h's, shared with the eye under the water
// (water_eye_scene_tests.cpp) and the vertex colours of a bed (vertex_colour_bed_tests.cpp).
#include "refract_shot.h"

#include <core/json/json.h>
#include <core/math/math.h>
#include <core/math/world.h>
#include <core/schema/json_reflect.h>
#include <domain/gfx/device.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/image/png.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/flythrough.h>
#include <systems/renderer/lighting.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_pipeline_list.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/water_refract.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>
#include <water_reference.h>  // domain/gfx/tests

using namespace engine;
using namespace engine::renderer;

TEST_CASE("water refract: the submerged volume is the frustum's water pushed out by the spread") {
  // A camera 2 m over a level at -2 m (the eye is the frame's origin), looking level along +z with
  // a 60-degree field of view: the frustum's bottom edge meets the level 3.46 m out.
  const Mat4 view_proj =
      perspective_reversed_z(60.0f * 3.14159265f / 180.0f, 1.5f, 0.1f) *
      look_at(Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.0f, 0.0f, 1.0f}, Vec3{0.0f, 1.0f, 0.0f});
  const CasterBounds bounds{Vec3{0.0f, 0.0f, 0.0f}, 200.0f};
  CasterVolume volume;
  REQUIRE(fit_water_refract_volume(view_proj, -2.0f, -6.0f, 2.0f, 500.0f, bounds, volume));
  CHECK(volume.plane_count >= 5u);
  const auto inside = [&](Vec3 p) {
    for (u32 i = 0; i < volume.plane_count; ++i)
      if (volume.planes[i].distance(p) < 0.0f) return false;
    return true;
  };
  // Under the frame's bottom edge, a metre nearer than where it meets the level, 3 m down: inside
  // (the spread reaches it), though the frustum does not hold it.
  CHECK(inside(Vec3{0.0f, -5.0f, 2.5f}));
  // Above the level, under the floor, or far out to the side past the spread: outside.
  CHECK(!inside(Vec3{0.0f, -1.0f, 10.0f}));
  CHECK(!inside(Vec3{0.0f, -6.5f, 10.0f}));
  CHECK(!inside(Vec3{-200.0f, -4.0f, 10.0f}));
  // Behind the eye, farther than the spread: outside.
  CHECK(!inside(Vec3{0.0f, -4.0f, -3.0f}));
  // The eye under the level, or a floor not below it: no volume.
  CHECK(!fit_water_refract_volume(view_proj, 1.0f, -6.0f, 2.0f, 500.0f, bounds, volume));
  CHECK(!fit_water_refract_volume(view_proj, -2.0f, -2.0f, 2.0f, 500.0f, bounds, volume));
  // The reach: ln 255 over the clearest channel's extinction.
  CHECK(water_refract_path_m(Vec3{0.5f, 0.1f, 0.2f}) == doctest::Approx(55.413).epsilon(1e-4));
}

TEST_CASE("water refract: the frame record carries the water's fields") {
  FrameStats stats;
  stats.water_reflect = true;
  stats.water_reflect_views = 1;
  stats.water_reflect_level_m = -1.5f;
  stats.water_refract = true;
  stats.water_refract_views = 1;
  stats.water_refract_floor_m = -6.25f;
  const scene::FrameRecord record = frame_record(stats, 0, 3, 0.1);
  std::string text;
  REQUIRE(write_json(schema::to_json(record), text, JsonWriteOptions{.pretty = false}));
  JsonValue json;
  REQUIRE(parse_json(text, json).ok);
  scene::FrameRecord back;
  schema::ReadContext ctx;
  REQUIRE(schema::from_json(back, json, ctx));
  REQUIRE(ctx.ok());
  CHECK(back.water_reflect);
  CHECK(back.water_reflect_views == 1u);
  CHECK(back.water_reflect_level_m == -1.5f);
  CHECK(back.water_refract);
  CHECK(back.water_refract_views == 1u);
  CHECK(back.water_refract_floor_m == -6.25f);
  CHECK(text.find("\"water_refract_floor_m\"") != std::string::npos);
}

namespace {

// The value `id` has in `spec`, or `none` where it is not set.
u32 spec_value(const gfx::Specialization& spec, u32 id, u32 none) {
  for (u32 i = 0; i < spec.count; ++i)
    if (spec.ids[i] == id) return spec.values[i];
  return none;
}

}  // namespace

TEST_CASE("water refract: the objects switch is on, and moves no pipeline while it is off") {
  struct Reset {
    ~Reset() { (void)tunables::apply_overrides("renderer.water.refract_objects=true"); }
  } reset;
  ScenePipelineFacts facts;
  facts.water = true;
  CHECK(water_refract_objects_tunable());  // the default (W369, 2026-12-20)
  REQUIRE(tunables::apply_overrides("renderer.water.refract_objects=false"));
  CHECK(!water_refract_objects_tunable());
  const ResolvePipelineChoice off = resolve_pipeline_choice(facts, true, 0);
  CHECK(spec_value(off.specialization, gfx::k_spec_water_refract_objects, ~0u) == ~0u);
  REQUIRE(tunables::apply_overrides("renderer.water.refract_objects=true"));
  const ResolvePipelineChoice on = resolve_pipeline_choice(facts, true, 0);
  CHECK(spec_value(on.specialization, gfx::k_spec_water_refract_objects, ~0u) == 1u);
  CHECK(on.specialization.count == off.specialization.count + 1u);
  CHECK(std::string(on.module) == std::string(off.module));  // one SPIR-V, folded by the driver
  // Untraced, or a scene with no water: no module that declares it, so no pipeline carries it.
  const ResolvePipelineChoice untraced = resolve_pipeline_choice(facts, false, 0);
  CHECK(spec_value(untraced.specialization, gfx::k_spec_water_refract_objects, ~0u) == ~0u);
  const ScenePipelineFacts dry;
  const ResolvePipelineChoice no_water = resolve_pipeline_choice(dry, true, 0);
  CHECK(spec_value(no_water.specialization, gfx::k_spec_water_refract_objects, ~0u) == ~0u);
  // The word with this switch beside six scene facts set away from their defaults, the diagnostic
  // word and the lamps' webs: nine, inside the room (eight before W369, where this case would stop
  // at the specialization's own check). The later switches (W373, R330, R380) are off here; the
  // fullest word, with them, is wet_reach_tests.cpp's.
  ScenePipelineFacts full;
  full.water = true;
  full.foliage = false;
  full.light_cap = false;
  full.specular = false;
  full.reflect = true;
  full.transmit = true;
  full.projection = false;
  const ResolvePipelineChoice most =
      resolve_pipeline_choice(full, true, gfx::k_resolve_diagnose_webs);
  CHECK(most.specialization.count == 9u);
  CHECK(most.specialization.count <= gfx::k_max_specialization);
}

// W369: the block's word for the scene's ground. Zeros say no ground, so a block a host never
// filled tells no mesh; mesh 0 is a mesh like any other and is told as 1; the word is the row's
// last, where the water modules' declaration of the block ends (visibility_resolve.slang).
TEST_CASE("water refract: the block names the scene's ground by its mesh plus one") {
  CHECK(gfx::water_ground_word(0xffffffffu) == 0u);
  CHECK(gfx::water_ground_word(0u) == 1u);
  CHECK(gfx::water_ground_word(7u) == 8u);
  const gfx::ResolveParams block{};
  CHECK(block.water_ground_mesh == 0u);
  const auto* base = reinterpret_cast<const u8*>(&block);
  const auto* word = reinterpret_cast<const u8*>(&block.water_ground_mesh);
  const usize at = static_cast<usize>(word - base);
  CHECK(at + sizeof(u32) == sizeof(gfx::ResolveParams));
}

#if ENGINE_WATER_TESTS_DUNES

using namespace engine::refract_test;

namespace {

// Water pixels whose colour moved from `a` to `b` towards the log's yellow: red and green each up
// by at least three codes more than blue.
u32 yellower(const CapturedFrame& a, const CapturedFrame& b, u32 water_instance) {
  u32 n = 0;
  for (u32 p = 0; p < a.width * a.height; ++p) {
    if (!is_water(a, p, water_instance)) continue;
    const i32 dr = i32{b.color[p * 4]} - i32{a.color[p * 4]};
    const i32 dg = i32{b.color[p * 4 + 1]} - i32{a.color[p * 4 + 1]};
    const i32 db = i32{b.color[p * 4 + 2]} - i32{a.color[p * 4 + 2]};
    if (dr - db >= 3 && dg - db >= 3) ++n;
  }
  return n;
}

// W369: water pixels whose colour moved from `a` to `b` towards the post's red: red up by at least
// three codes more than green and than blue (the bound `yellower` takes for its two channels).
u32 redder(const CapturedFrame& a, const CapturedFrame& b, u32 water_instance) {
  u32 n = 0;
  for (u32 p = 0; p < a.width * a.height; ++p) {
    if (!is_water(a, p, water_instance)) continue;
    const i32 dr = i32{b.color[p * 4]} - i32{a.color[p * 4]};
    const i32 dg = i32{b.color[p * 4 + 1]} - i32{a.color[p * 4 + 1]};
    const i32 db = i32{b.color[p * 4 + 2]} - i32{a.color[p * 4 + 2]};
    if (dr - dg >= 3 && dr - db >= 3) ++n;
  }
  return n;
}

// W369: the pixels whose id names `instance`.
u32 pixels_of(const CapturedFrame& f, u32 instance) {
  u32 n = 0;
  for (u32 p = 0; p < f.width * f.height; ++p)
    n += f.ids[p * k_id_words] == instance ? 1u : 0u;
  return n;
}

}  // namespace

TEST_CASE("water refract: a pool over bare ground draws what it drew") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_refract_bare");
  Restore restore;
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(gfx::DeviceOptions{}, &error), error);
  const std::string scene = pool_scene("", false);
  ShotDesc d;
  d.scene = scene.c_str();
  d.eye = WorldPos{-6.0, -0.5, -6.0};
  d.target = WorldPos{6.0, -5.0, 6.0};
  Shot off[1], on[1], objects[1];
  d.refract = false;
  shoot(device, tmp, d, 1, off);
  d.refract = true;
  shoot(device, tmp, d, 1, on);
  // W369: with the switch the ground is told by what it is, not by the margin: every ray that
  // meets the ground's mesh must still be rejected, or the ground is shaded as a hit here.
  d.objects = true;
  shoot(device, tmp, d, 1, objects);
  device.destroy();
  CHECK(off[0].frame.ids == objects[0].frame.ids);
  CHECK(off[0].frame.color == objects[0].frame.color);
  REQUIRE(off[0].water_instance != ~0u);
  u32 water = 0;
  for (u32 p = 0; p < off[0].frame.width * off[0].frame.height; ++p)
    water += is_water(off[0].frame, p, off[0].water_instance) ? 1u : 0u;
  const Changes c = changes(off[0].frame, on[0].frame, off[0].water_instance);
  MESSAGE("bare pool: " << water << " water pixels, " << c.changed
                        << " changed by the refraction ray; casters " << off[0].stats.shadow_casters
                        << " -> " << on[0].stats.shadow_casters);
  CHECK(!off[0].stats.water_refract);
  CHECK(on[0].stats.water_refract);
  CHECK(water > 20000u);
  CHECK(off[0].frame.ids == on[0].frame.ids);
  CHECK(off[0].frame.color == on[0].frame.color);  // the ground stays the depth map's, to the bit
}

// W369, the ground told in every scene. The bare pool with no shore band (`wet_m` 0), no wind and
// no tide, so the scene writes no shore record, and no live grid: until the block named the
// scene's terrain mesh (`ResolveParams::water_ground_mesh`) the refraction found it only through
// those records, so with the switch on every ray that met the plain ground under this pool (whose
// material carries no ground bit: no `detail` block, no layers) took it for something standing in
// the water and shaded it as one. The premise is asserted first: no record of either kind, the
// traced refraction on in both shots, and the pool in the picture. Then the switch on draws the
// switch off's bytes: every ground hit rejected as the ground, as the bare pool above with its
// record. Taking the block's word out of `water_refract_is_ground` makes the colour check fail.
TEST_CASE("water refract: a pool with no shore record still has its ground told") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_refract_unrecorded");
  Restore restore;
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(gfx::DeviceOptions{}, &error), error);
  const std::string scene = pool_scene("", false, R"(, "wet_m": 0)");
  ShotDesc d;
  d.scene = scene.c_str();
  d.eye = WorldPos{-6.0, -0.5, -6.0};
  d.target = WorldPos{6.0, -5.0, 6.0};
  Shot off[1], objects[1];
  shoot(device, tmp, d, 1, off);
  d.objects = true;
  shoot(device, tmp, d, 1, objects);
  device.destroy();
  REQUIRE(off[0].water_instance != ~0u);
  MESSAGE("the unrecorded pool: " << off[0].shores << " shore records, " << off[0].live
                                  << " live grids");
  REQUIRE(off[0].shores == 0u);
  REQUIRE(off[0].live == 0u);
  REQUIRE(objects[0].shores == 0u);
  REQUIRE(off[0].ground != 0u);  // the block names the terrain: a red below is its reader
  REQUIRE(off[0].stats.water_refract);
  REQUIRE(objects[0].stats.water_refract);
  u32 water = 0;
  for (u32 p = 0; p < off[0].frame.width * off[0].frame.height; ++p)
    water += is_water(off[0].frame, p, off[0].water_instance) ? 1u : 0u;
  const Changes c = changes(off[0].frame, objects[0].frame, off[0].water_instance);
  MESSAGE("the unrecorded pool: " << water << " water pixels, " << c.changed
                                  << " changed by the switch (" << c.off_water
                                  << " off the water)");
  REQUIRE(water > 20000u);
  CHECK(off[0].frame.ids == objects[0].frame.ids);
  CHECK(off[0].frame.color == objects[0].frame.color);
}

TEST_CASE("water refract: a log on the bed is seen through the surface") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_refract_log");
  Restore restore;
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(gfx::DeviceOptions{}, &error), error);
  // The log on the bed in the pool's middle, 4 m down; the eye 1.5 m over the water at the
  // south-west, looking down at it.
  const std::string scene =
      pool_scene(R"({"mesh": 0, "translation": [0, 0, 0], "ground": true})", false,
                 R"(, "absorption": [0.12, 0.05, 0.04], "scattering": [0.01, 0.012, 0.015])");
  ShotDesc d;
  d.scene = scene.c_str();
  d.eye = WorldPos{-5.0, -0.5, -5.0};
  d.target = WorldPos{0.0, -5.8, 0.0};
  Shot off[1], on[2];
  d.refract = false;
  shoot(device, tmp, d, 1, off);
  d.refract = true;
  shoot(device, tmp, d, 2, on);
  device.destroy();
  const Changes c = changes(off[0].frame, on[0].frame, off[0].water_instance);
  const u32 yellow = yellower(off[0].frame, on[0].frame, off[0].water_instance);
  MESSAGE("the log on the bed: the refraction ray changes " << c.changed << " pixels, " << yellow
                                                            << " of them towards its yellow");
  CHECK(off[0].frame.ids == on[0].frame.ids);     // shading: no surface moves
  CHECK(on[0].frame.color == on[1].frame.color);  // the same frame twice, the same bytes
  CHECK(c.off_water == 0u);                       // only the water's pixels change
  CHECK(yellow > 100u);
}

namespace {

constexpr u32 k_stripes = 1024;  // the plate's map, texels a side

// W445: a plate 2 m square, 0.3 m over its origin and facing up, of a texture `stripes.png` that
// goes 64 times across it and does not run along it: its UVs lie on a line.
std::string line_plate_gltf() {
  std::vector<u8> bin;
  const f32 positions[12] = {-1, 0.3f, -1, -1, 0.3f, 1, 1, 0.3f, 1, 1, 0.3f, -1};
  const f32 normals[12] = {0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0};
  const f32 uvs[8] = {0, 0, 0, 0, 64, 0, 64, 0};
  for (const f32 v : positions)
    refract_test::put(bin, v);
  for (const f32 v : normals)
    refract_test::put(bin, v);
  for (const f32 v : uvs)
    refract_test::put(bin, v);
  const u16 indices[6] = {0, 1, 2, 0, 2, 3};
  for (const u16 i : indices)
    refract_test::put(bin, i);
  return R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)"
         R"("meshes":[{"primitives":[{"attributes":{"POSITION":0,"NORMAL":1,"TEXCOORD_0":2},)"
         R"("indices":3,"material":0}]}],)"
         R"("materials":[{"pbrMetallicRoughness":{"baseColorTexture":{"index":0},)"
         R"("metallicFactor":0,"roughnessFactor":1},"doubleSided":true}],)"
         R"("textures":[{"source":0}],"images":[{"uri":"stripes.png"}],"accessors":[)"
         R"({"bufferView":0,"componentType":5126,"count":4,"type":"VEC3",)"
         R"("min":[-1,0.3,-1],"max":[1,0.3,1]},)"
         R"({"bufferView":1,"componentType":5126,"count":4,"type":"VEC3"},)"
         R"({"bufferView":2,"componentType":5126,"count":4,"type":"VEC2"},)"
         R"({"bufferView":3,"componentType":5123,"count":6,"type":"SCALAR"}],"bufferViews":[)"
         R"({"buffer":0,"byteOffset":0,"byteLength":48},)"
         R"({"buffer":0,"byteOffset":48,"byteLength":48},)"
         R"({"buffer":0,"byteOffset":96,"byteLength":32},)"
         R"({"buffer":0,"byteOffset":128,"byteLength":12}],"buffers":[{"byteLength":140,)"
         R"("uri":"data:application/octet-stream;base64,)" +
         refract_test::base64(bin) + "\"}]}";
}

// Black and white across, `k_stripe` texels each. A stripe is 8 texels at level 0, 4 at level 1, 2
// at level 2 and 1 at level 3, and from level 4 on the map is one grey: each of levels 0 to 3 looks
// unlike the next, so a hit that asks finer than the level kept (level 2) shows. A stripe of one
// texel is grey from level 1 on, where an ask between 1 and the level kept would not.
constexpr u32 k_stripe = 8;

void write_stripes(const test::TempDir& tmp) {
  std::vector<u8> rgba(std::size_t{k_stripes} * k_stripes * 4);
  for (std::size_t t = 0; t < rgba.size() / 4; ++t) {
    const u8 value = t / k_stripe % 2 == 0 ? u8{255} : u8{0};  // a row is a whole count of pairs
    for (std::size_t c = 0; c < 3; ++c)
      rgba[t * 4 + c] = value;
    rgba[t * 4 + 3] = 255;
  }
  Vector<u8> png;
  REQUIRE(image::encode_png(k_stripes, k_stripes, 4, {rgba.data(), rgba.size()}, png));
  std::ofstream file(tmp.file("stripes.png"), std::ios::binary);
  file.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
}

struct TextureSwitches {
  TextureSwitches(bool bound, bool hit_floor) {
    REQUIRE(tunables::apply_overrides(bound ? "renderer.textures.bound=true"
                                            : "renderer.textures.bound=false"));
    REQUIRE(tunables::apply_overrides(hit_floor ? "renderer.textures.hit_floor=true"
                                                : "renderer.textures.hit_floor=false"));
  }
  ~TextureSwitches() {
    tunables::find("renderer.textures.bound")->reset();
    tunables::find("renderer.textures.hit_floor")->reset();
  }
};

ShotDesc plate_shot(const std::string& scene, const std::string& gltf) {
  ShotDesc d;
  d.scene = scene.c_str();
  d.log_gltf = &gltf;
  d.eye = WorldPos{-5.0, -0.5, -5.0};
  d.target = WorldPos{0.0, -5.8, 0.0};
  return d;
}

constexpr const char* k_plate_instance =
    R"({"name": "plate", "mesh": 0, "translation": [0, 0, 0], "ground": true})";

}  // namespace

// The premises of the case after it, with no device: 32 repeats a metre one way and none the other
// is 32 over the root of 2 over 16 with the switch, and 0 without; and the plate's map is the only
// one of the scene's of its extent, which is what `log_texture_top` tells it from the ground's by.
TEST_CASE("water refract: a plate with its UVs on a line has a density with the hit's floor on") {
  const test::TempDir tmp("water_refract_line_density");
  const std::string scene = pool_scene(k_plate_instance, true);
  const std::string gltf = line_plate_gltf();
  write_stripes(tmp);
  const ShotDesc d = plate_shot(scene, gltf);
  for (const bool floored : {false, true}) {
    CAPTURE(floored);
    const TextureSwitches with(true, floored);
    SceneData data;
    refract_test::load_shot(tmp, d, data);
    REQUIRE(!data.sources.empty());
    REQUIRE(data.sources[0].texture_least_density.size() == 1);
    CHECK(data.sources[0].texture_least_density[0] ==
          doctest::Approx(floored ? 1.4142135623730951 : 0.0).epsilon(1e-4));
    REQUIRE(data.sources[0].textures.size() == 1);
    u32 maps = 0;
    u32 of_its_extent = 0;
    for (const SourceMesh& mesh : data.sources) {
      for (u32 i = 0; i < mesh.textures.size(); ++i) {
        texture::TextureData built;
        REQUIRE(refract_test::read_built_texture(mesh, i, built));
        ++maps;
        of_its_extent += built.width == k_stripes && built.height == k_stripes ? 1u : 0u;
      }
    }
    CAPTURE(maps);
    CHECK(of_its_extent == 1u);
  }
}

// **What is seen through the water reads no level the bound has let go** (W445; texture.md, "Stage
// 1: the bound, built", item 6). `water_refraction` has its own copy of the lines that take a
// hit's width, and this is the case that holds it to the floor. The plate lies on the bed 4 m down,
// some 9 m from the eye. Whole, with the floor and without: without it every hit on the plate reads
// level 0, black or white by the stripe. Then with the bound on, which keeps the plate's map from
// level 1 or coarser: the picture is the whole scene's to the byte. Both of those have the floor
// on, so the last check sees a floor too weak for the bound: a hit that asks finer than the level
// kept reads it in the whole scene and not in the held one, and the stripes differ between the two
// (`write_stripes`). It does not see an ask at the level kept or coarser, for which nothing is
// missing, nor one finer by less than the picture's rounding. That there is a floor at all is the
// first premise's to hold, the pixels it moves in the whole scene.
TEST_CASE("water refract: a plate with its UVs on a line is the same with the bound on") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_refract_line");
  Restore restore;
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(gfx::DeviceOptions{}, &error), error);
  if (!device.features().texture_compression_bc) {
    MESSAGE("skipped: no block-compressed textures here, and the bound holds no other");
    device.destroy();
    return;
  }
  const std::string scene = pool_scene(k_plate_instance, true);
  const std::string gltf = line_plate_gltf();
  write_stripes(tmp);
  const ShotDesc d = plate_shot(scene, gltf);
  Shot whole[1], sharp[1], held[1];
  {
    const TextureSwitches with(false, true);
    shoot(device, tmp, d, 1, whole);
  }
  {
    const TextureSwitches with(false, false);
    shoot(device, tmp, d, 1, sharp);
  }
  {
    const TextureSwitches with(true, true);
    shoot(device, tmp, d, 1, held);
  }
  device.destroy();
  const Changes floor = changes(whole[0].frame, sharp[0].frame, whole[0].water_instance);
  // First, so that a red premise below still leaves the picture's figures (a level of ~0u: the
  // plate's record is not told).
  MESSAGE("the plate under the water: the floor changes "
          << floor.changed << " pixels (" << floor.off_water << " off the water); the bound holds "
          << held[0].texture_managed << " textures, the plate's from level "
          << held[0].log_texture_top << "; with the bound off " << whole[0].texture_managed
          << ", from level " << whole[0].log_texture_top);
  CHECK(whole[0].texture_managed == 0u);  // drawn with the bound off
  // The scene has the ground's two maps beside the plate's, and the bound holds none of a
  // terrain's: it holds one texture, and the record read below is the plate's.
  const bool one_held = held[0].texture_managed == 1u;
  const bool told = held[0].log_texture_top != ~0u;
  CHECK_MESSAGE(one_held, "the bound holds the plate's map and no other");
  CHECK_MESSAGE(told, "the plate's map is told from the ground's");
  REQUIRE((one_held && told));
  // The premises: hits on the plate are in the picture and the floor decides what they read, and a
  // level they would read without it is not resident. A texture the bound does not hold is resident
  // from level 0, as is one of density 0, so the second says the held one is the plate's too.
  REQUIRE(floor.changed > 100u);
  REQUIRE(held[0].log_texture_top >= 1u);
  CHECK(floor.off_water == 0u);
  CHECK(held[0].texture_late == 0u);
  CHECK(held[0].frame.ids == whole[0].frame.ids);
  CHECK(held[0].frame.color == whole[0].frame.color);
}

// W369, the margin. A stone 1.2 m square and 6 cm tall on the bed in the pool's middle, under 4 m
// of water, seen as the log above is. The view to it meets the surface about 3.3 m out from the
// eye (Snell at 1.33 over a 1.5 m drop and 7.07 m across), so the old margin there is 8 cm plus
// 0.5 % of 3.62 m, 9.8 cm: every hit on the stone, 6 cm at most over the bed, is within it and is
// taken for the ground, so today the stone is not seen at all — the switch off draws the bytes the
// ray off does. With the switch its top is seen: more than 100 water pixels move towards its
// yellow (the log above, a quarter of its top's area, moves more than 100), where off moves none.
TEST_CASE("water refract: a stone 6 cm tall on the bed is seen through the surface") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_refract_stone");
  Restore restore;
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(gfx::DeviceOptions{}, &error), error);
  const std::string scene =
      pool_scene(R"({"mesh": 0, "translation": [0, 0, 0], "ground": true})", false,
                 R"(, "absorption": [0.12, 0.05, 0.04], "scattering": [0.01, 0.012, 0.015])");
  ShotDesc d;
  d.scene = scene.c_str();
  d.eye = WorldPos{-5.0, -0.5, -5.0};
  d.target = WorldPos{0.0, -5.8, 0.0};
  d.log_hx = 0.6f;
  d.log_h = 0.06f;
  d.log_hz = 0.6f;
  Shot no_ray[1], today[1], whole[1];
  d.refract = false;
  shoot(device, tmp, d, 1, no_ray);
  d.refract = true;
  shoot(device, tmp, d, 1, today);
  d.objects = true;
  shoot(device, tmp, d, 1, whole);
  device.destroy();
  const u32 seen_today = yellower(no_ray[0].frame, today[0].frame, today[0].water_instance);
  const u32 seen = yellower(today[0].frame, whole[0].frame, today[0].water_instance);
  const Changes c = changes(today[0].frame, whole[0].frame, today[0].water_instance);
  MESSAGE("the stone on the bed: " << seen_today << " pixels towards its yellow today, " << seen
                                   << " with the switch; " << c.changed << " changed");
  CHECK(no_ray[0].frame.color == today[0].frame.color);  // off: the margin hides it, as before
  CHECK(today[0].frame.ids == whole[0].frame.ids);       // shading: no surface moves
  CHECK(c.off_water == 0u);
  CHECK(seen > 100u);
}

// W369, the skip. A red post 0.6 m square and 3 m tall standing through the middle of a bowl only
// 8 cm deep there (the basin 2.08 m under a plain whose pool stands at -2 m), seen from 3 m over
// the water and 4 m off: the view comes down at 36.9 degrees and is refracted to 36.9 degrees from
// the vertical (sin 53.1 / 1.33 = 0.60), so its path to the ground is 0.08 / 0.80 = 0.10 m, under
// the old 0.15 m everywhere in the pool: today no water pixel asks a ray, and the switch off draws
// the bytes the ray off does. With the switch the post's submerged faces are seen under its
// waterline: a strip of surface 0.08 x tan 36.9 = 6 cm in front of each of the two faces seen,
// about 2 rows at this distance across about 26 columns each, so of the order of 100 water pixels
// turn towards its red; the bound is a fifth of that, where off turns none.
TEST_CASE("water refract: a post standing in shallow water is whole at its waterline") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_refract_post");
  Restore restore;
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(gfx::DeviceOptions{}, &error), error);
  const char* optics = R"(, "absorption": [0.12, 0.05, 0.04], "scattering": [0.01, 0.012, 0.015])";
  const std::string scene =
      pool_scene(R"({"mesh": 0, "translation": [0, 0, 0], "ground": true})", true, optics, 2.08);
  ShotDesc d;
  d.scene = scene.c_str();
  d.eye = WorldPos{-2.83, 1.0, -2.83};
  d.target = WorldPos{0.0, -2.0, 0.0};
  d.log_color = "0.8, 0.1, 0.1";
  d.log_hx = 0.3f;
  d.log_h = 3.0f;
  d.log_hz = 0.3f;
  Shot no_ray[1], today[1], whole[1];
  d.refract = false;
  shoot(device, tmp, d, 1, no_ray);
  d.refract = true;
  shoot(device, tmp, d, 1, today);
  d.objects = true;
  shoot(device, tmp, d, 1, whole);
  device.destroy();
  const u32 red = redder(today[0].frame, whole[0].frame, today[0].water_instance);
  const Changes c = changes(today[0].frame, whole[0].frame, today[0].water_instance);
  MESSAGE("the post in 8 cm of water: " << red << " water pixels towards its red with the switch, "
                                        << c.changed << " changed");
  CHECK(no_ray[0].frame.color == today[0].frame.color);  // off: no ray under 0.15 m, as before
  CHECK(today[0].frame.ids == whole[0].frame.ids);
  CHECK(c.off_water == 0u);
  CHECK(red > 20u);
}

// W369 on a live body, and W368's visibility held. A yellow plank 2 m by 1 m and 3 cm thick on the
// flat bed under a live body's 10 cm of state water, seen from 1.6 m up and 5 m off: the view's
// path to the ground is under 0.15 m (0.10 / cos of the refracted angle, at most 0.13 m), so today
// no ray is asked and the plank is not seen, and the baked rule and the live one are one rule
// with the switch: more than 200 water pixels move towards its yellow (its top is of the order of
// 2,000 pixels here), where off moves none. Then a plank 15 cm thick, its top 5 cm over the state's
// surface: its own pixels over its top are its own on the mesh path, the vertex path and the ray
// path, each more than 1,000 and the three within 15 % of each other (silhouettes; the top is
// about 2,000 pixels and its outline about 300). That half passes today; it holds the visibility
// W368's log is about, so a change that draws the water over a thing above it goes red here.
TEST_CASE("water refract: what lies under a live body's shallow water is seen, what stands above "
          "it is its own") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_refract_live");
  Restore restore;
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(gfx::DeviceOptions{}, &error), error);
  const std::vector<f32> depths(u64{k_live_nx} * k_live_nz, 0.10f);
  const std::string scene = live_scene(R"({"mesh": 0, "translation": [0, 0, 0]})");
  ShotDesc d;
  d.scene = scene.c_str();
  d.eye = WorldPos{-4.0, 1.6, -3.0};
  d.target = WorldPos{0.0, 0.0, 0.0};
  d.live_depths = &depths;
  d.log_hx = 1.0f;
  d.log_h = 0.03f;
  d.log_hz = 0.5f;
  Shot today[1], whole[1];
  shoot(device, tmp, d, 1, today);
  d.objects = true;
  shoot(device, tmp, d, 1, whole);
  const u32 seen = yellower(today[0].frame, whole[0].frame, today[0].water_instance);
  MESSAGE("the plank under 10 cm of live water: " << seen << " water pixels towards its yellow");
  CHECK(today[0].frame.ids == whole[0].frame.ids);
  CHECK(seen > 200u);

  // The plank above the surface, on the three paths (the switch off: it is not what this holds).
  d.objects = false;
  d.log_h = 0.15f;
  d.set_raster = true;
  const RasterMode paths[3] = {RasterMode::Hardware, RasterMode::Vertex, RasterMode::RayTrace};
  u32 own[3] = {0, 0, 0};
  for (u32 k = 0; k < 3; ++k) {
    d.raster = paths[k];
    Shot above[1];
    shoot(device, tmp, d, 1, above);
    REQUIRE(above[0].log_instance != ~0u);
    own[k] = pixels_of(above[0].frame, above[0].log_instance);
  }
  device.destroy();
  MESSAGE("the plank above the surface, its own pixels: mesh " << own[0] << ", vertex " << own[1]
                                                               << ", ray " << own[2]);
  for (u32 k = 0; k < 3; ++k) {
    CHECK(own[k] > 1000u);
    const bool close = own[k] * 100u <= own[0] * 115u && own[0] * 100u <= own[k] * 115u;
    CHECK(close);
  }
}

TEST_CASE("water refract: the submerged volume puts what is under the frame in the water") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_refract_volume");
  Restore restore;
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(gfx::DeviceOptions{}, &error), error);
  // The eye 2 m over the water, 7 m from the log in the pool's middle, looking level at a 60-degree
  // field of view: the frame's bottom edge meets the log's depth 9.7 m out and the log, 3.6 m under
  // the surface 7 m out, is wholly below it (its sphere 1.3 m from the bottom plane), while the
  // view refracted at the bottom rows lands on the bed 6.5 to 7.6 m out.
  const std::string scene =
      pool_scene(R"({"mesh": 0, "translation": [0, 0, 0], "ground": true})", true,
                 R"(, "absorption": [0.12, 0.05, 0.04], "scattering": [0.01, 0.012, 0.015])");
  ShotDesc d;
  d.scene = scene.c_str();
  d.eye = WorldPos{0.0, 0.0, -7.0};
  d.target = WorldPos{0.0, 0.0, 10.0};
  d.light_volumes = false;  // the sun's sweep would build the log as a caster anyway
  Shot cut[1], submerged[1];
  d.volume = false;
  shoot(device, tmp, d, 1, cut);
  d.volume = true;
  shoot(device, tmp, d, 1, submerged);
  device.destroy();
  const Changes c = changes(cut[0].frame, submerged[0].frame, cut[0].water_instance);
  const u32 yellow = yellower(cut[0].frame, submerged[0].frame, cut[0].water_instance);
  MESSAGE("the log under the frame: the volume changes "
          << c.changed << " pixels, " << yellow << " towards its yellow; casters "
          << cut[0].stats.shadow_casters << " -> " << submerged[0].stats.shadow_casters
          << ", drawn " << cut[0].stats.visible_pairs() << " -> "
          << submerged[0].stats.visible_pairs());
  CHECK(cut[0].stats.water_refract_views == 0u);
  CHECK(submerged[0].stats.water_refract_views == 1u);
  CHECK(submerged[0].stats.water_refract_floor_m < -2.0f);
  CHECK(cut[0].frame.ids == submerged[0].frame.ids);
  CHECK(c.off_water == 0u);
  CHECK(yellow > 20u);
  CHECK(submerged[0].stats.shadow_casters > cut[0].stats.shadow_casters);
  CHECK(submerged[0].stats.visible_pairs() == cut[0].stats.visible_pairs());
}

TEST_CASE("water refract: the sun under the water is dimmed as the reference says") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_refract_sun");
  Restore restore;
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(gfx::DeviceOptions{}, &error), error);
  // The log's top, 3 m under a flat, clear, unscattering surface, seen straight
  // down in linear light, with and without a plate high in the sun's direction shadowing where its
  // refracted beam leaves the surface. The difference is the sun's share alone, and its channels'
  // ratios are e^(-(sigma_c - sigma_g) (t + d / cos l)): the BSDF, the Fresnel terms, the sun's
  // strength and the exposure all cancel (the log's colour is in both captures and divided out by
  // the same ratio of the sky's light, which the plate does not touch).
  const f64 level = -2.0;
  const f64 top = level - 3.0;
  // The stand-in's sun (lighting.h), which a scene with no sky has at its own hour.
  const Vec3 sun = sun_direction(k_default_sun_azimuth_deg, k_default_sun_elevation_deg);
  const water_ref::Dvec3 sun_dir{static_cast<f64>(sun.x), static_cast<f64>(sun.y),
                                 static_cast<f64>(sun.z)};
  f64 cos_l = 1.0;
  const water_ref::Dvec3 l = water_ref::sun_under(sun_dir, cos_l);
  // Where the beam to the log's top leaves the surface, and the plate 8 m up the sun from there.
  const f64 run = 3.0 / cos_l;
  const f64 ex = l.x * run, ez = l.z * run;
  const f64 px = ex + sun_dir.x * (8.0 / sun_dir.y), pz = ez + sun_dir.z * (8.0 / sun_dir.y);
  char log_only[256];
  std::snprintf(log_only, sizeof(log_only), R"({"mesh": 0, "translation": [0, %.3f, 0]})",
                top - 0.3);
  char with_plate[512];
  std::snprintf(
      with_plate, sizeof(with_plate),
      R"({"mesh": 0, "translation": [0, %.3f, 0]}, {"mesh": 1, "translation": [%.3f, %.3f, %.3f]})",
      top - 0.3, px, level + 8.0, pz);
  const char* optics = R"(, "absorption": [0.3, 0.1, 0.05], "scattering": [0, 0, 0])";
  const std::string bright = pool_scene(log_only, true, optics);
  const std::string shaded = pool_scene(with_plate, true, optics);
  ShotDesc d;
  d.linear = true;
  d.log_color = "0.6, 0.6, 0.6";  // grey: the BSDF's two lobes the same in every channel
  d.eye = WorldPos{0.0, level + 3.0, 0.0};
  d.target = WorldPos{0.0, level - 10.0, 0.001};
  Shot lit[1], dark[1];
  d.scene = bright.c_str();
  shoot(device, tmp, d, 1, lit);
  d.scene = shaded.c_str();
  shoot(device, tmp, d, 1, dark);
  device.destroy();
  REQUIRE(!lit[0].frame.light.empty());
  // The middle 5 x 5 pixels: the log's top, seen through the water.
  const u32 w = lit[0].frame.width, h = lit[0].frame.height;
  f64 diff[3] = {0.0, 0.0, 0.0};
  for (u32 y = h / 2 - 2; y <= h / 2 + 2; ++y) {
    for (u32 x = w / 2 - 2; x <= w / 2 + 2; ++x) {
      const u32 p = y * w + x;
      REQUIRE(is_water(lit[0].frame, p, lit[0].water_instance));
      for (u32 c = 0; c < 3; ++c)
        diff[c] += static_cast<f64>(lit[0].frame.light[p * 3 + c]) -
                   static_cast<f64>(dark[0].frame.light[p * 3 + c]);
    }
  }
  REQUIRE(diff[1] > 0.0);
  // The eye's path to the top is the depth, straight down; the sun's beam has come d / cos l.
  const water_ref::Dvec3 extinction{0.3, 0.1, 0.05};
  const water_ref::Dvec3 beam =
      water_ref::submerged_sun(extinction, sun_dir, water_ref::Dvec3{1.0, 1.0, 1.0}, 3.0, cos_l);
  const water_ref::Dvec3 seen{beam.x * std::exp(-0.3 * 3.0), beam.y * std::exp(-0.1 * 3.0),
                              beam.z * std::exp(-0.05 * 3.0)};
  const f64 want_rg = seen.x / seen.y, want_bg = seen.z / seen.y;
  const f64 got_rg = diff[0] / diff[1];
  const f64 got_bg = diff[2] / diff[1];
  MESSAGE("the sun's share at the log's top, 3 m down: red/green "
          << got_rg << " (reference " << want_rg << "), blue/green " << got_bg << " (reference "
          << want_bg << ")");
  CHECK(got_rg == doctest::Approx(want_rg).epsilon(0.01));
  CHECK(got_bg == doctest::Approx(want_bg).epsilon(0.01));
}

#endif

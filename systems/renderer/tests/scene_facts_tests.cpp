// A scene's facts, a derived node (roadmap R378; scene_facts.h; renderer.md, "The scene's facts at
// the content build"). What must hold, held by counts and bytes, never by a clock: the record is
// the same bytes for the same facts and reads back; its key follows the mesh files' bytes and the
// scene's own and nothing else; a worker with no record reads each file once and writes it, and
// one with the record opens no mesh file and declares what the files would have; a streamed
// world's own instances are filed by region, floor-divided on both sides of zero; and a tile's mesh
// whose stochastic material the scene was not made for is counted once, recorded, and made by the
// next load before its first frame. The first four open no device.

#include "test_device.h"

#include <core/math/world.h>
#include <domain/geometry/material_sampling.h>
#include <domain/gfx/device.h>
#include <domain/gfx/pipeline_batch.h>
#include <foundation/io/vfs.h>
#include <systems/renderer/early_pipelines.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_facts.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <string>
#include <tile_mesh_fixture.h>

using namespace engine;
using namespace engine::renderer;

namespace {

// A glTF's JSON with the materials `materials` and nothing to draw: what the worker reads.
std::string gltf_with(const char* materials) {
  return std::string(R"({"asset": {"version": "2.0"}, "materials": [)") + materials + "]}";
}
constexpr const char* k_plain = "{}";
constexpr const char* k_stochastic = R"({"extras": {"sampling": "stochastic"}})";
constexpr const char* k_specular = R"({"extensions": {"KHR_materials_ior": {"ior": 2.0}}})";

std::string write(const test::TempDir& tmp, const char* name, const std::string& bytes) {
  const std::string path = tmp.file(name);
  REQUIRE(io::write_file(path, bytes) == io::Status::Ok);
  return path;
}

SceneInstance at(u32 mesh, f64 x, f64 z) {
  SceneInstance instance;
  instance.mesh = mesh;
  instance.origin = WorldPos{x, 0.0, z};
  return instance;
}

}  // namespace

TEST_CASE("renderer: a scene's facts record is canonical bytes and reads back") {
  SceneFactsRecord record;
  record.blades = false;
  record.meshes = 3;
  record.facts = k_scene_fact_specular | k_scene_fact_stochastic;
  record.resident = k_scene_fact_specular;
  record.undeclared = k_scene_fact_projection;
  record.region_tiles = 4;
  record.tile_mm = 32000;
  record.regions.push_back(SceneFactsRegion{-1, -1, k_scene_fact_specular});
  record.regions.push_back(SceneFactsRegion{1, 0, k_scene_fact_stochastic});
  const std::string bytes = scene_facts_json(record);
  // The keys sorted, the names in their order, no float, no space: the one spelling of this
  // record (the compact writer, `JsonWriteOptions::pretty` false).
  CHECK(bytes ==
        R"({"blades":false,"facts":["specular","stochastic"],"format":"engine.scene_facts/1",)"
        R"("meshes":3,"region_tiles":4,"regions":[{"facts":["specular"],"x":-1,"z":-1},)"
        R"({"facts":["stochastic"],"x":1,"z":0}],"resident":["specular"],"tile_mm":32000,)"
        R"("undeclared":["projection"]})"
        "\n");
  SceneFactsRecord back;
  std::string error;
  REQUIRE_MESSAGE(parse_scene_facts(bytes, back, error), error);
  CHECK(back == record);
  CHECK(scene_facts_json(back) == bytes);

  // Append-only: a fact name and a field this build does not know are ignored, not refused.
  const std::string later =
      R"({"format":"engine.scene_facts/1","meshes":2,"facts":["stochastic","glitter"],)"
      R"("added_later":{"any":1}})";
  REQUIRE_MESSAGE(parse_scene_facts(later, back, error), error);
  CHECK(back.facts == k_scene_fact_stochastic);
  CHECK(back.meshes == 2);
  // Another format, no mesh count, or a list that is not names: no record.
  CHECK_FALSE(parse_scene_facts(R"({"format":"engine.scene_facts/2","meshes":2})", back, error));
  CHECK_FALSE(parse_scene_facts(R"({"format":"engine.scene_facts/1"})", back, error));
  const std::string not_names = R"({"format":"engine.scene_facts/1","meshes":1,"facts":[3]})";
  CHECK_FALSE(parse_scene_facts(not_names, back, error));

  // Each name is its bit's, in the bits' order.
  for (u32 bit = 0; bit + 1 < k_scene_fact_count; ++bit) {
    const std::string a = scene_fact_name(bit);
    const std::string b = scene_fact_name(bit + 1);
    CHECK(a < b);
  }
  CHECK(scene_fact_name(k_scene_fact_count) == nullptr);
}

TEST_CASE("renderer: a scene's facts key follows its mesh files' bytes and its own") {
  const test::TempDir tmp{"renderer_scene_facts_key"};
  SceneDesc desc;
  desc.meshes.push_back(write(tmp, "plain.gltf", gltf_with(k_plain)));
  desc.meshes.push_back(write(tmp, "stochastic.gltf", gltf_with(k_stochastic)));
  desc.file_hash = 7;
  const auto key_of = [](const SceneDesc& d, bool blades) {
    u64 key = 0;
    const bool ok = scene_facts_key(scene_facts_input(d, false), blades, key);
    CHECK(ok);
    return key;
  };
  const u64 first = key_of(desc, false);
  CHECK(key_of(desc, false) == first);
  CHECK(key_of(desc, true) != first);  // the blades' switch reads a container's records otherwise
  SceneDesc other = desc;
  other.file_hash = 8;  // the scene file's own bytes
  CHECK(key_of(other, false) != first);
  // A file's bytes: changed, another key; put back, the same one.
  const std::string path = desc.meshes[1];
  REQUIRE(io::write_file(path, gltf_with(k_specular)) == io::Status::Ok);
  CHECK(key_of(desc, false) != first);
  REQUIRE(io::write_file(path, gltf_with(k_stochastic)) == io::Status::Ok);
  CHECK(key_of(desc, false) == first);
  // A file the worker would read and cannot: no key, so no record is read or written.
  SceneDesc missing = desc;
  missing.meshes.push_back(tmp.file("absent.gltf"));
  u64 key = 0;
  CHECK_FALSE(scene_facts_key(scene_facts_input(missing, false), false, key));
}

// The acceptance's "a load with it opens no mesh file for its prediction and mismatches nothing",
// off any device: the worker's reads with the record are its reads without one, with no file
// opened. Taken out (`read_declarations_with_facts` building whenever it is called), the second
// call opens the two files again and `opened` is 2, not 0.
TEST_CASE("renderer: with its facts record the early compile opens no mesh file") {
  const test::TempDir tmp{"renderer_scene_facts_reads"};
  SceneDesc desc;
  desc.meshes.push_back(write(tmp, "plain.gltf", gltf_with(k_plain)));
  desc.meshes.push_back(write(tmp, "stochastic.gltf", gltf_with(k_stochastic)));
  desc.meshes.push_back(write(tmp, "specular.gltf", gltf_with(k_specular)));
  desc.file_hash = 11;
  desc.cache = true;
  desc.ddc = tmp.file("ddc");
  const SceneFactsLookup lookup = scene_facts_lookup(desc, false);
  REQUIRE(lookup.root == desc.ddc);
  const Vector<MeshFileToRead> files = mesh_files_to_read(desc);
  REQUIRE(files.size() == 3);
  // What the worker declares reading the files itself, with no record (R205's path).
  const DeclarationReads plain = read_declarations(files, ReflectRecords{}, {}, true, false);
  CHECK(plain.declared.stochastic);
  CHECK(plain.declared.specular);

  const u64 opened_before = mesh_declaration_reads();
  const SceneFactsReads first =
      read_declarations_with_facts(files, ReflectRecords{}, {}, true, false, lookup);
  CHECK(first.state == SceneFactsState::written);
  CHECK(first.reads.opened == 3);  // each file once, on its own
  CHECK(mesh_declaration_reads() - opened_before == 3);
  CHECK(first.reads.declared == plain.declared);
  CHECK(io::exists(first.path));

  const u64 reads_before = scene_facts_reads();
  const u64 second_before = mesh_declaration_reads();
  const SceneFactsReads second =
      read_declarations_with_facts(files, ReflectRecords{}, {}, true, false, lookup);
  CHECK(second.state == SceneFactsState::read);
  CHECK(second.reads.opened == 0);
  CHECK(mesh_declaration_reads() == second_before);
  CHECK(scene_facts_reads() - reads_before == 1);
  CHECK(second.reads.declared == plain.declared);
  CHECK(second.path == first.path);
  // The record on disk is the content build's bytes: one builder, one spelling.
  std::string held;
  REQUIRE(io::read_file(first.path, held) == io::Status::Ok);
  CHECK(held == scene_facts_json(build_scene_facts(lookup.input, ReflectRecords{}, false)));

  // The switch gates transmission where the record is read, never in it: with it off a record that
  // says `transmit` declares none.
  MeshDeclarations gated;
  apply_scene_fact_bits(k_scene_fact_transmit, false, gated);
  CHECK_FALSE(gated.transmit);
  apply_scene_fact_bits(k_scene_fact_transmit, true, gated);
  CHECK(gated.transmit);

  // No root: the files, as before, and no record.
  SceneFactsLookup none = lookup;
  none.root.clear();
  const SceneFactsReads off =
      read_declarations_with_facts(files, ReflectRecords{}, {}, true, false, none);
  CHECK(off.state == SceneFactsState::off);
  CHECK(off.reads.opened >= 1);
  CHECK(off.path.empty());
}

// R398's first stage: a streamed world's own instances filed by region, each region's facts the
// union of the meshes its instances place, the rest of the scene's meshes the start's. The tile at
// x = -0.5 m is tile -1 and region -1 (a floor on both axes, as `authored::anchor_tile`'s); a
// truncating division would file it in region 0 with the plain mesh, and the list would read
// (-1,-1), (0,0), (1,0) instead.
TEST_CASE("renderer: a streamed world's facts are declared by region as well as their union") {
  const test::TempDir tmp{"renderer_scene_facts_regions"};
  SceneDesc desc;
  desc.meshes.push_back(write(tmp, "plain.gltf", gltf_with(k_plain)));
  desc.meshes.push_back(write(tmp, "stochastic.gltf", gltf_with(k_stochastic)));
  desc.meshes.push_back(write(tmp, "specular.gltf", gltf_with(k_specular)));
  desc.meshes.push_back(write(tmp, "landmark.gltf", gltf_with(k_specular)));
  desc.world.enabled = true;
  desc.world.tile_size = 32.0f;
  desc.authored.enabled = true;
  desc.instances.push_back(at(3, 0.0, 0.0));    // before the run: the start's
  desc.instances.push_back(at(1, 200.0, 40.0));  // tile (6, 1), region (1, 0)
  desc.instances.push_back(at(2, -40.0, -10.0));  // tile (-2, -1), region (-1, -1)
  desc.instances.push_back(at(0, 100.0, 100.0));  // tile (3, 3), region (0, 0): no fact
  desc.instances.push_back(at(1, -0.5, 0.5));     // tile (-1, 0), region (-1, 0)
  desc.authored_first = 1;
  desc.authored_count = 4;

  const SceneFactsInput input = scene_facts_input(desc);
  CHECK(input.streams);
  CHECK(input.tile_mm == 32000);
  u32 opened = 0;
  const SceneFactsRecord record = build_scene_facts(input, ReflectRecords{}, false, &opened);
  CHECK(opened == 4);
  CHECK(record.facts == (k_scene_fact_specular | k_scene_fact_stochastic));
  CHECK(record.region_tiles == k_scene_facts_region_tiles);
  CHECK(record.tile_mm == 32000);
  // The landmark's mesh is placed outside the run: the start's. The plain mesh is in the run only
  // and has no fact; the other two are in the run only.
  CHECK(record.resident == k_scene_fact_specular);
  REQUIRE(record.regions.size() == 3);
  CHECK(record.regions[0] == SceneFactsRegion{-1, -1, k_scene_fact_specular});
  CHECK(record.regions[1] == SceneFactsRegion{-1, 0, k_scene_fact_stochastic});
  CHECK(record.regions[2] == SceneFactsRegion{1, 0, k_scene_fact_stochastic});

  // The world not streaming its own instances: no region, every mesh the start's.
  SceneDesc whole = desc;
  whole.authored.enabled = false;
  const SceneFactsRecord read_whole = build_scene_facts(scene_facts_input(whole), {}, false);
  CHECK(read_whole.regions.empty());
  CHECK(read_whole.region_tiles == 0);
  CHECK(read_whole.resident == read_whole.facts);
  // And another key: the streaming is a term of it.
  u64 streamed_key = 0;
  u64 whole_key = 0;
  REQUIRE(scene_facts_key(input, false, streamed_key));
  REQUIRE(scene_facts_key(scene_facts_input(whole, false), false, whole_key));
  CHECK(streamed_key != whole_key);
}

namespace {

constexpr u32 k_width = 160;
constexpr u32 k_height = 100;
constexpr u32 k_grid = 12;

struct Gpu {
  gfx::Device device;
  std::string why;
  bool ok = false;
  Gpu() {
    test::register_tile_rocks();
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

scene_gen::PlacementMesh rock(i32 x, i32 z) {
  scene_gen::PlacementMesh mesh;
  mesh.path = test::tile_rock_path(x, z);
  mesh.name = "rock";
  mesh.recipe = test::tile_rock_recipe(x, z, k_grid);
  return mesh;
}

// The scene's own mesh (a slab) and a spare it places nowhere, as mesh_room_tests.cpp's: handed
// recipes, so the record's key is their bytes and no file is read.
SceneDesc slab_scene(const test::TempDir& tmp) {
  SceneDesc desc;
  const scene_gen::PlacementMesh base = rock(100, 100);
  desc.meshes.push_back(base.path);
  desc.recipes.push_back(MeshRecipe{base.path, base.recipe});
  const scene_gen::PlacementMesh spare = rock(7, 7);
  desc.meshes.push_back(spare.path);
  desc.recipes.push_back(MeshRecipe{spare.path, spare.recipe});
  SceneInstance ground;
  ground.mesh = 0;
  ground.transform.scale = Vec3{9.0f, 0.15f, 9.0f};
  desc.instances.push_back(ground);
  desc.ddc = tmp.file("ddc");
  desc.cache = true;
  return desc;
}

// The device's creations of a stochastic resolve's one draw.
u32 stochastic_resolves(const gfx::Device& device) {
  Vector<gfx::PipelineCreation> all;
  gfx::pipeline_creations(device, all);
  u32 n = 0;
  for (const gfx::PipelineCreation& c : all) {
    const bool stochastic = c.shader.find("_stochastic") != std::string::npos;
    if (stochastic && c.entry == "vs_fullscreen/fs_resolve") ++n;
  }
  return n;
}

struct Rig {
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  std::string error;

  bool build(const gfx::Device& device, const SceneDesc& desc) {
    if (!load_scene(desc, data, error)) return false;
    // What the scene file sets for a world one of whose generators hands meshes with its tiles, and
    // what `load_scene` then does for such a scene (scene.cpp, R378).
    data.dynamic = true;
    data.tile_meshes = true;
    if (!read_undeclared_facts(desc, desc.ddc, data)) {
      error = "no facts record under the scene's root";
      return false;
    }
    RenderSettings settings;
    settings.shadows = ShadowMode::Off;
    settings.occlusion = false;
    resolve_settings(settings, device.features(), &data, resolved);
    if (!scene.create(device, data, resolved, &error)) return false;
    SceneRenderer::Desc rd;
    rd.width = k_width;
    rd.height = k_height;
    return renderer.create(device, scene, resolved, rd, &error);
  }

  // A tile's rock whose every material asks for stochastic sampling, into slot `slot`.
  bool admit_stochastic(u32 slot) {
    PlacementMeshData built;
    if (!load_placement_mesh(rock(0, 0), data.mesh_options, built, error)) return false;
    const u32 materials = built.source.data.materials.size();
    built.source.material_sampling_flags.assign(materials,
                                                geometry::k_material_sampling_stochastic);
    for (assets::Material& material : built.source.data.materials)
      material.stochastic = true;  // kept equal to the flags (scene.h, T150)
    return renderer.admit_mesh(scene.mesh_room().first_mesh + slot, built, &error);
  }
};

}  // namespace

// The acceptance's case: a tile with an undeclared stochastic material is drawn by its fallback,
// counted once (a second admission of the same mesh is the same mesh), recorded when the scene
// goes, and the next load makes the stochastic resolve before its first frame, so the same tile
// admitted again is undeclared no more. Taken out (`take_undeclared_facts` not called), the second
// load's scene has no stochastic material, its resolve is the plain one, and the count after the
// admission is 1, not 0.
TEST_CASE("renderer: a tile's undeclared stochastic material is counted once and made next load") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const test::TempDir tmp{"renderer_scene_facts_undeclared"};
  const SceneDesc desc = slab_scene(tmp);
  std::string record;
  {
    Rig first;
    REQUIRE_MESSAGE(first.build(gpu.device, desc), first.error);
    REQUIRE(first.scene.mesh_room().slots >= 2);
    CHECK_FALSE(first.scene.has_stochastic_materials());
    CHECK(first.data.undeclared_facts == 0);
    record = first.data.facts_record;
    REQUIRE_FALSE(record.empty());
    REQUIRE_MESSAGE(first.admit_stochastic(0), first.error);
    CHECK(first.scene.undeclared_count() == 1);
    CHECK(first.scene.undeclared_facts() == k_scene_fact_stochastic);
    REQUIRE_MESSAGE(first.admit_stochastic(1), first.error);
    CHECK(first.scene.undeclared_count() == 1);  // the same mesh: one
  }  // the scene goes, and records what its tile brought
  SceneFactsRecord held;
  REQUIRE(read_scene_facts(record, desc.meshes.size(), held));
  CHECK(held.undeclared == k_scene_fact_stochastic);

  const u32 before = stochastic_resolves(gpu.device);
  Rig second;
  REQUIRE_MESSAGE(second.build(gpu.device, desc), second.error);
  CHECK(second.data.facts_record == record);
  CHECK(second.data.undeclared_facts == k_scene_fact_stochastic);
  CHECK(second.scene.has_stochastic_materials());
  // Made at the renderer's creation, before any frame was drawn.
  CHECK(stochastic_resolves(gpu.device) > before);
  REQUIRE_MESSAGE(second.admit_stochastic(0), second.error);
  CHECK(second.scene.undeclared_count() == 0);
}

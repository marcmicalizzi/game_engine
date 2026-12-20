// A scene's facts, a derived node (roadmap R378; scene_facts.h; renderer.md, "The scene's facts at
// the content build"). What must hold, held by counts and bytes, never by a clock: the record is
// the same bytes for the same facts and reads back; its key follows the mesh files' bytes and the
// scene's own and nothing else; a worker with no record reads each file once and writes it, and
// one with the record parses no mesh file and declares what the files would have, R263's reflect
// records read beside it; its undeclared facts apply under a mesh room alone; a load whose tiles
// hand meshes reads the record the worker writes and builds none; a streamed world's own
// instances are filed by region, floor-divided on both sides of zero; and a tile's mesh
// whose stochastic material the scene was not made for is counted once, recorded, and made by the
// next load before its first frame. All but the last open no device.

#include "test_device.h"

#include <core/math/world.h>
#include <domain/geometry/material_sampling.h>
#include <domain/gfx/device.h>
#include <domain/gfx/pipeline_batch.h>
#include <foundation/io/vfs.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/early_pipelines.h>
#include <systems/renderer/flora_motion.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_facts.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <cstdio>
#include <string>
#include <tile_mesh_fixture.h>

using namespace engine;
using namespace engine::renderer;

namespace {

// A glTF's JSON with the materials `materials` and nothing to draw: what the worker reads.
std::string gltf_with(const char* materials) {
  return std::string(R"({"asset": {"version": "2.0"}, "materials": [)") + materials + "]}";
}
// One plain triangle a load can build (early_pipelines_tests.cpp's `triangle_gltf`).
std::string triangle_gltf() {
  return std::string(R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],)") +
         R"("nodes":[{"mesh":0}],"materials":[{}],)" +
         R"("meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":1,"material":0}]}],)"
         R"("accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3",)"
         R"("min":[0,0,0],"max":[1,1,0]},{"bufferView":1,"componentType":5123,"count":3,)"
         R"("type":"SCALAR"}],"bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36},)"
         R"({"buffer":0,"byteOffset":36,"byteLength":6}],)"
         R"("buffers":[{"byteLength":44,"uri":"data:application/octet-stream;base64,)"
         R"(AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAAAAABAAIAAAA="}]})";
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
// off any device, as far as it is true: the worker's reads with the record are its reads without
// one, with no file parsed for its declarations; what it still reads is each file's identity for
// the key, one read of each `.gltf` whole, which the byte reads hold to exactly that. Taken out
// (`read_declarations_with_facts` building whenever it is called), the second call opens the three
// files again and `opened` is 3, not 0.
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
  const u64 bytes_before = mesh_declaration_byte_reads();
  const SceneFactsReads second =
      read_declarations_with_facts(files, ReflectRecords{}, {}, true, false, lookup);
  CHECK(second.state == SceneFactsState::read);
  CHECK(second.reads.opened == 0);
  CHECK(mesh_declaration_reads() == second_before);
  CHECK(mesh_declaration_byte_reads() - bytes_before == 3);  // the key's three identities alone
  CHECK(scene_facts_reads() - reads_before == 1);
  CHECK(second.reads.declared == plain.declared);
  CHECK(second.path == first.path);
  // The record on disk is the content build's bytes: one builder, one spelling.
  std::string held;
  REQUIRE(io::read_file(first.path, held) == io::Status::Ok);
  CHECK(held == scene_facts_json(build_scene_facts(lookup.input, false)));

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

// R263's records with a facts record (the R378 read's finding, 2026-12-14): the first load writes
// the facts record before the load finds that a map makes a material reflect and writes the reflect
// record, so a facts record holding R263's answer would miss it on every later load. The record is
// read beside the facts on every load instead, as the worker read it without facts: the second
// load declares what reading the files with the record declares (R263's own path, the one that
// matched the load), names the record so `take` can remove it if it proves wrong, and the facts
// record itself never says `reflect`. Taken out (the loop after `read_declarations` in
// `read_declarations_with_facts`), `second.reads.declared.reflect` is false.
TEST_CASE("renderer: a reflect record written after the facts record is read beside it") {
  const test::TempDir tmp{"renderer_scene_facts_reflect"};
  SceneDesc desc;
  desc.meshes.push_back(write(tmp, "plain.gltf", gltf_with(k_plain)));
  desc.meshes.push_back(write(tmp, "mapped.gltf", gltf_with(k_plain)));
  desc.file_hash = 13;
  desc.cache = true;
  desc.ddc = tmp.file("ddc");
  const SceneFactsLookup lookup = scene_facts_lookup(desc, false);
  const Vector<MeshFileToRead> files = mesh_files_to_read(desc);
  REQUIRE(files.size() == 2);
  const ReflectRecords records = reflect_records_of(desc);
  const SceneFactsReads first =
      read_declarations_with_facts(files, records, {}, true, false, lookup);
  CHECK(first.state == SceneFactsState::written);
  CHECK_FALSE(first.reads.declared.reflect);

  // The load's half, as `record_reflecting_mesh` writes it: the record of the second file, holding
  // the file's identity now (early_pipelines.cpp's `record_bytes`).
  u64 identity = 0;
  REQUIRE(mesh_file_identity(files[1].path, identity));
  char hex[17];
  std::snprintf(hex, sizeof hex, "%016llx", static_cast<unsigned long long>(identity));
  const std::string reflect = reflect_record_path(desc.ddc, files[1].path);
  const usize slash = reflect.find_last_of("/\\");
  REQUIRE(slash != std::string::npos);
  REQUIRE(io::make_directories(std::string_view(reflect).substr(0, slash)) == io::Status::Ok);
  REQUIRE(io::write_file(reflect, std::string("engine.early.reflect/1\n") + hex + "\n") ==
          io::Status::Ok);

  const DeclarationReads with_record = read_declarations(files, records, {}, true, false);
  REQUIRE(with_record.declared.reflect);  // R263's path sees it: the fixture is right
  const SceneFactsReads second =
      read_declarations_with_facts(files, records, {}, true, false, lookup);
  CHECK(second.state == SceneFactsState::read);
  CHECK(second.reads.opened == 0);
  CHECK(second.reads.declared == with_record.declared);
  CHECK(second.reads.reflect_from == files[1].path);
  CHECK(second.reads.reflect_record == reflect);
  SceneFactsRecord held;
  REQUIRE(read_scene_facts(second.path, 2, held));
  CHECK((held.facts & k_scene_fact_reflect) == 0u);
}

// R411: the worker forms the key once a load and hands the load what its own thread used to read
// again (`read_undeclared_facts`): the record's path and its undeclared facts. Held by counts: the
// worker reads each mesh file's identity once (its key; R263's records list none here), what it
// hands is what the load's own read would have given, and a file whose bytes changed is another
// key, so the record is not taken and a new one is written. Taken out (`out.undeclared` in
// `read_declarations_with_facts`), the second read hands 0 where the load's own reads `stochastic`.
// An early compile that was never started hands nothing, and nothing is handed to a desc the host
// did not mark or a scene whose tiles hand no mesh.
TEST_CASE("renderer: the worker's facts key is read once a load and handed to the load") {
  const test::TempDir tmp{"renderer_scene_facts_handed"};
  SceneDesc desc;
  const std::string a = write(tmp, "a.gltf", gltf_with(k_plain));
  desc.meshes.push_back(a);
  desc.meshes.push_back(write(tmp, "b.gltf", gltf_with(k_specular)));
  desc.file_hash = 29;
  desc.cache = true;
  desc.ddc = tmp.file("ddc");
  const Vector<MeshFileToRead> files = mesh_files_to_read(desc);
  REQUIRE(files.size() == 2);
  const bool blades = sward_transmission_tunable();

  u64 before = mesh_identity_reads();
  const SceneFactsReads first = read_declarations_with_facts(
      files, ReflectRecords{}, {}, true, blades, scene_facts_lookup(desc, true));
  CHECK(first.state == SceneFactsState::written);
  CHECK(mesh_identity_reads() - before == 2);  // each file's identity once, for the key
  CHECK(first.undeclared == 0u);
  REQUIRE_FALSE(first.path.empty());

  // A session met an undeclared fact and recorded it; the next load's worker reads the record and
  // hands its undeclared facts, which are what the load's own thread would have read.
  REQUIRE(record_undeclared_facts(first.path, k_scene_fact_stochastic));
  before = mesh_identity_reads();
  const SceneFactsReads second = read_declarations_with_facts(
      files, ReflectRecords{}, {}, true, blades, scene_facts_lookup(desc, true));
  CHECK(second.state == SceneFactsState::read);
  CHECK(second.reads.opened == 0);
  CHECK(mesh_identity_reads() - before == 2);
  CHECK(second.path == first.path);
  CHECK(second.undeclared == k_scene_fact_stochastic);
  SceneData own;
  REQUIRE(read_undeclared_facts(desc, desc.ddc, own));
  CHECK(own.facts_record == second.path);
  CHECK(own.undeclared_facts == second.undeclared);

  // One file's bytes change: another key, the record is not taken, a new one is written.
  REQUIRE(io::write_file(a, gltf_with(k_stochastic)) == io::Status::Ok);
  const SceneFactsReads third = read_declarations_with_facts(
      files, ReflectRecords{}, {}, true, blades, scene_facts_lookup(desc, true));
  CHECK(third.state == SceneFactsState::written);
  CHECK(third.path != first.path);
  CHECK(third.undeclared == 0u);
  CHECK(third.reads.declared.stochastic);

  // Nothing started, or not handed: the load's data stays as the load left it.
  EarlyPipelines idle;
  SceneData data;
  data.tile_meshes = true;
  data.facts_record = "kept";
  CHECK_FALSE(hand_early_facts(desc, idle, data));  // `facts_from_early` not set
  CHECK(data.facts_record == "kept");
  SceneDesc handed = desc;
  handed.facts_from_early = true;
  data.tile_meshes = false;
  CHECK_FALSE(hand_early_facts(handed, idle, data));  // no mesh handed with a tile
  CHECK(data.facts_record == "kept");
  data.tile_meshes = true;
  CHECK_FALSE(hand_early_facts(handed, idle, data));  // never started: no key, no record
  CHECK(data.facts_record.empty());
  CHECK(data.undeclared_facts == 0u);
}

// A record's `undeclared` facts are made only by a scene with a mesh room, on the worker as on the
// GPU scene (`GpuScene::take_undeclared_facts`), so the two keys agree; a scene the prediction
// reads without a room takes the union alone.
TEST_CASE("renderer: a record's undeclared facts are taken under a mesh room alone") {
  const test::TempDir tmp{"renderer_scene_facts_room"};
  SceneDesc desc;
  desc.meshes.push_back(write(tmp, "plain.gltf", gltf_with(k_plain)));
  desc.file_hash = 17;
  desc.cache = true;
  desc.ddc = tmp.file("ddc");
  const Vector<MeshFileToRead> files = mesh_files_to_read(desc);
  const SceneFactsLookup without = scene_facts_lookup(desc, false);
  const SceneFactsLookup with = scene_facts_lookup(desc, true);
  const SceneFactsReads built =
      read_declarations_with_facts(files, ReflectRecords{}, {}, true, false, without);
  REQUIRE(built.state == SceneFactsState::written);
  CHECK_FALSE(built.reads.declared.stochastic);
  REQUIRE(record_undeclared_facts(built.path, k_scene_fact_stochastic));
  // Writing the same bits again writes nothing.
  const u64 writes_before = scene_facts_writes();
  CHECK(record_undeclared_facts(built.path, k_scene_fact_stochastic));
  CHECK(scene_facts_writes() == writes_before);

  const SceneFactsReads no_room =
      read_declarations_with_facts(files, ReflectRecords{}, {}, true, false, without);
  CHECK(no_room.state == SceneFactsState::read);
  CHECK_FALSE(no_room.reads.declared.stochastic);
  const SceneFactsReads room =
      read_declarations_with_facts(files, ReflectRecords{}, {}, true, false, with);
  CHECK(room.state == SceneFactsState::read);
  CHECK(room.reads.declared.stochastic);
  // A content build of the same key keeps them.
  SceneFactsRecord rebuilt = build_scene_facts(with.input, false);
  REQUIRE(write_scene_facts(built.path, rebuilt));
  SceneFactsRecord held;
  REQUIRE(read_scene_facts(built.path, 1, held));
  CHECK(held.undeclared == k_scene_fact_stochastic);
}

// `load_scene`'s own call (scene.cpp): a scene one of whose streamed entries hands meshes with its
// tiles keys the record the early compile's worker writes, reads its undeclared facts, and builds
// none itself (the worker is the one builder). Taken out (the call, or its `tile_meshes` test),
// `data.facts_record` is empty and the second load's `undeclared_facts` is 0.
TEST_CASE("renderer: a load whose tiles hand meshes reads the record the early compile writes") {
  const test::TempDir tmp{"renderer_scene_facts_load"};
  SceneDesc desc;
  desc.meshes.push_back(write(tmp, "triangle.gltf", triangle_gltf()));
  desc.instances.push_back(SceneInstance{});
  StreamedPlacements entry;
  entry.generator = "test";
  entry.meshes.push_back(0);
  entry.tile_meshes = true;
  desc.streamed.push_back(std::move(entry));
  desc.file_hash = 19;
  desc.cache = true;
  desc.ddc = tmp.file("ddc");

  SceneData before;
  std::string error;
  REQUIRE_MESSAGE(load_scene(desc, before, error), error);
  REQUIRE(before.tile_meshes);
  REQUIRE_FALSE(before.facts_record.empty());
  CHECK(before.undeclared_facts == 0u);
  CHECK_FALSE(io::exists(before.facts_record));  // read, never built, on the load's thread

  // The worker's record, at the same path from the same description.
  const SceneFactsReads worker =
      read_declarations_with_facts(mesh_files_to_read(desc), ReflectRecords{}, {}, true,
                                   sward_transmission_tunable(), scene_facts_lookup(desc, true));
  CHECK(worker.path == before.facts_record);
  REQUIRE(record_undeclared_facts(worker.path, k_scene_fact_stochastic));

  SceneData after;
  REQUIRE_MESSAGE(load_scene(desc, after, error), error);
  CHECK(after.facts_record == before.facts_record);
  CHECK(after.undeclared_facts == k_scene_fact_stochastic);
}

// R398's first stage: a streamed world's own instances filed by region, each region's facts the
// union of the meshes its instances place, the rest of the scene's meshes the start's. The tile at
// x = -0.5 m is tile -1 and region -1 (a floor on both axes, as `authored::anchor_tile`'s); a
// truncating division would file it, and the specular tile (-2, -1), in region (0, 0) with the
// plain mesh, and the list would read (0,0), (1,0) instead.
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
  desc.instances.push_back(at(3, 0.0, 0.0));      // before the run: the start's
  desc.instances.push_back(at(1, 200.0, 40.0));   // tile (6, 1), region (1, 0)
  desc.instances.push_back(at(2, -40.0, -10.0));  // tile (-2, -1), region (-1, -1)
  desc.instances.push_back(at(0, 100.0, 100.0));  // tile (3, 3), region (0, 0): no fact
  desc.instances.push_back(at(1, -0.5, 0.5));     // tile (-1, 0), region (-1, 0)
  desc.authored_first = 1;
  desc.authored_count = 4;

  const SceneFactsInput input = scene_facts_input(desc);
  CHECK(input.streams);
  CHECK(input.tile_mm == 32000);
  u32 opened = 0;
  const SceneFactsRecord record = build_scene_facts(input, false, &opened);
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
  const SceneFactsRecord read_whole = build_scene_facts(scene_facts_input(whole), false);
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
      error = "no key for the scene's facts record";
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

// `renderer.pipelines.queue` set to `value` for one case, put back after it: on is the default
// since batch 100, so the fallback's case sets it off and the queue's cases set it on outright.
struct QueueSet {
  tunables::Tunable* tunable = nullptr;
  std::string previous;
  explicit QueueSet(const char* value) {
    tunable = tunables::find("renderer.pipelines.queue");
    REQUIRE(tunable != nullptr);
    tunable->append_value(previous);
    REQUIRE(tunable->set_from_text(value));
  }
  ~QueueSet() {
    if (tunable != nullptr) (void)tunable->set_from_text(previous);
  }
};

}  // namespace

// The acceptance's case: a tile with an undeclared stochastic material is drawn by its fallback,
// counted once (a second admission of the same mesh is the same mesh), recorded when the scene
// goes, and the next load makes the stochastic resolve before its first frame, so the same tile
// admitted again is undeclared no more. Taken out (`take_undeclared_facts` not called), the second
// load's scene has no stochastic material, its resolve is the plain one, and the count after the
// admission is 1, not 0. The fallback is the queue's off side since batch 100 turned the queue on
// by default (the owner, 2026-12-19), so the case sets it off: on, the first admission is held.
TEST_CASE("renderer: a tile's undeclared stochastic material is counted once and made next load") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const QueueSet queue{"false"};
  const test::TempDir tmp{"renderer_scene_facts_undeclared"};
  const SceneDesc desc = slab_scene(tmp);
  // The record the early compile's worker writes at the load (its one builder): a load's own
  // thread only reads it (`read_undeclared_facts`).
  const SceneFactsReads worker =
      read_declarations_with_facts(mesh_files_to_read(desc), reflect_records_of(desc), {}, true,
                                   sward_transmission_tunable(), scene_facts_lookup(desc, true));
  REQUIRE(worker.state == SceneFactsState::written);
  std::string record;
  {
    Rig first;
    REQUIRE_MESSAGE(first.build(gpu.device, desc), first.error);
    REQUIRE(first.scene.mesh_room().slots >= 2);
    CHECK_FALSE(first.scene.has_stochastic_materials());
    CHECK(first.data.undeclared_facts == 0);
    record = first.data.facts_record;
    CHECK(record == worker.path);  // the load keys the record the worker wrote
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

namespace {

// The stochastic resolves made so far, and of them those the queue's thread made.
u32 queued_stochastic_resolves(const gfx::Device& device) {
  Vector<gfx::PipelineCreation> all;
  gfx::pipeline_creations(device, all);
  u32 n = 0;
  for (const gfx::PipelineCreation& c : all) {
    const bool stochastic = c.shader.find("_stochastic") != std::string::npos;
    if (stochastic && c.entry == "vs_fullscreen/fs_resolve" && c.queued) ++n;
  }
  return n;
}

}  // namespace

// R402 (ADR-0087 decisions 4 and 6): with the queue on, the same tile is held rather than drawn by
// its fallback — nothing of it staged, the fact recorded for the next load all the same — while
// the stochastic resolve is made by the queue's thread (counted queued); it is not drawn until a
// frame's boundary puts it in, and then the mesh is admitted with its own materials. Three arms go
// red: the gate taken out of `GpuScene::admit_mesh` admits the mesh at once (the first
// CHECK_FALSE), the swap without `adopt_facts` leaves the scene's stochastic fact off after the
// frame, and `adopt_facts` without the swap of the handles leaves the plain resolve drawn (the
// two CHECKs after `abort_frame`).
TEST_CASE("renderer: with the pipeline queue a tile's new fact holds its mesh until it is made") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const QueueSet queue{"true"};
  const test::TempDir tmp{"renderer_scene_facts_queue"};
  const SceneDesc desc = slab_scene(tmp);
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, desc), rig.error);
  REQUIRE(rig.renderer.pipeline_queue_on());
  REQUIRE(rig.scene.mesh_room().slots >= 1);
  CHECK_FALSE(rig.scene.has_stochastic_materials());
  const u32 first = rig.scene.mesh_room().first_mesh;
  const u32 made_before = stochastic_resolves(gpu.device);
  const u32 queued_before = queued_stochastic_resolves(gpu.device);

  CHECK_FALSE(rig.admit_stochastic(0));  // held: the gate's
  CHECK(rig.scene.admit_held() == k_scene_fact_stochastic);
  CHECK(rig.scene.undeclared_facts() == k_scene_fact_stochastic);  // recorded all the same
  CHECK_FALSE(rig.scene.mesh_resident(first));
  rig.renderer.drain_pipeline_queue();  // the cases' wait; never the frame's thread
  CHECK(stochastic_resolves(gpu.device) == made_before + 1);
  CHECK(queued_stochastic_resolves(gpu.device) == queued_before + 1);  // by the queue's thread
  CHECK_FALSE(rig.scene.has_stochastic_materials());                   // made, not yet drawn
  CHECK_FALSE(rig.admit_stochastic(0));  // held still, by `mesh_held`: no second request
  const gfx::PipelineHandle plain = rig.renderer.drawn_resolve_pipeline();

  rig.renderer.begin_frame();  // the frame's boundary puts the set in
  rig.renderer.abort_frame();
  CHECK(rig.scene.has_stochastic_materials());
  CHECK(rig.renderer.drawn_resolve_pipeline().valid());
  CHECK(rig.renderer.drawn_resolve_pipeline() != plain);  // the queue's, drawn from now
  REQUIRE_MESSAGE(rig.admit_stochastic(0), rig.error);
  CHECK(rig.scene.admit_held() == 0);
  CHECK(rig.scene.mesh_resident(first));
  // Nothing more was made, on any thread, for the admission.
  CHECK(stochastic_resolves(gpu.device) == made_before + 1);
}

// R402: a reload (a changed shader) between a set's making and its swap forgets the set; the held
// mesh asks again under the same modules and facts, and the set is made again rather than
// answered by the forgotten entry, which stands `ready` with its pipelines destroyed. The arm:
// `fact_generation_` taken out of the key gives the second request the first one's entry, no
// second creation is counted, and the frame swaps in a null resolve (the last three CHECKs).
TEST_CASE("renderer: a reload while the queue makes a set makes it again for the same facts") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const QueueSet queue{"true"};
  const test::TempDir tmp{"renderer_scene_facts_queue_reload"};
  const SceneDesc desc = slab_scene(tmp);
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, desc), rig.error);
  REQUIRE(rig.renderer.pipeline_queue_on());
  REQUIRE(rig.scene.mesh_room().slots >= 1);
  const u32 queued_before = queued_stochastic_resolves(gpu.device);

  CHECK_FALSE(rig.admit_stochastic(0));  // held, and its set asked for
  rig.renderer.drain_pipeline_queue();
  CHECK(queued_stochastic_resolves(gpu.device) == queued_before + 1);
  REQUIRE_MESSAGE(rig.renderer.reload_pipelines(&rig.error), rig.error);  // forgets the set
  CHECK_FALSE(rig.scene.has_stochastic_materials());
  const gfx::PipelineHandle plain = rig.renderer.drawn_resolve_pipeline();

  CHECK_FALSE(rig.admit_stochastic(0));  // held again: asked for again, same modules and facts
  rig.renderer.drain_pipeline_queue();
  rig.renderer.begin_frame();
  rig.renderer.abort_frame();
  CHECK(rig.scene.has_stochastic_materials());
  CHECK(queued_stochastic_resolves(gpu.device) == queued_before + 2);  // made again
  CHECK(rig.renderer.drawn_resolve_pipeline().valid());
  CHECK(rig.renderer.drawn_resolve_pipeline() != plain);
  REQUIRE_MESSAGE(rig.admit_stochastic(0), rig.error);
}

// R383: an alpha-tested material and morph targets are facts of the record, read from a glTF's
// JSON by the import's rules: `alphaMode` "MASK", or "BLEND" over a base colour texture whose
// image is the file's own `source` (`blend_read_as_mask`); a mesh's first primitive's non-empty
// `targets` (`begin_mesh_morph`). With either line of `read_gltf_json` taken out its CHECK goes
// red; the glass, the basis texture and the second primitive hold the rules' other halves.
TEST_CASE("renderer: a scene's facts carry its masked and morphed meshes") {
  const test::TempDir tmp{"renderer_scene_facts_masked"};
  const auto declared = [&tmp](const char* name, const std::string& json) {
    const std::string path = tmp.file(name);
    REQUIRE(io::write_file(path, json) == io::Status::Ok);
    MeshDeclarations d;
    CHECK(read_mesh_declarations(path, d));
    return d;
  };
  const std::string head = R"({"asset":{"version":"2.0"},)";
  const MeshDeclarations mask =
      declared("mask.gltf", head + R"("materials":[{"alphaMode":"MASK"}]})");
  CHECK(mask.masked);
  CHECK_FALSE(mask.morphed);
  const MeshDeclarations leaf =
      declared("leaf.gltf", head + R"("textures":[{"source":0}],)"
                                   R"("materials":[{"alphaMode":"BLEND",)"
                                   R"("pbrMetallicRoughness":{"baseColorTexture":{"index":0}}}]})");
  CHECK(leaf.masked);
  // A texture whose image is only an extension's (KHR_texture_basisu): the import keeps BLEND.
  const MeshDeclarations basis = declared(
      "basis.gltf", head + R"("textures":[{"extensions":{"KHR_texture_basisu":{"source":0}}}],)"
                           R"("materials":[{"alphaMode":"BLEND","pbrMetallicRoughness":)"
                           R"({"baseColorTexture":{"index":0}}}]})");
  CHECK_FALSE(basis.masked);
  const MeshDeclarations glass =
      declared("glass.gltf", head + R"("materials":[{"alphaMode":"BLEND"}]})");
  CHECK_FALSE(glass.masked);
  const MeshDeclarations morph =
      declared("morph.gltf", head + R"("meshes":[{"primitives":[{"attributes":{"POSITION":0},)"
                                    R"("targets":[{"POSITION":1}]}]}]})");
  CHECK(morph.morphed);
  CHECK_FALSE(morph.masked);
  // Targets past the first primitive make no channel (`begin_mesh_morph`).
  const MeshDeclarations second = declared(
      "second.gltf", head + R"("meshes":[{"primitives":[{"attributes":{"POSITION":0}},)"
                            R"({"attributes":{"POSITION":0},"targets":[{"POSITION":1}]}]}]})");
  CHECK_FALSE(second.morphed);
  const MeshDeclarations still =
      declared("still.gltf", head + R"("meshes":[{"primitives":[{"attributes":{"POSITION":0},)"
                                    R"("targets":[]}]}],"materials":[{}]})");
  CHECK_FALSE(still.masked);
  CHECK_FALSE(still.morphed);

  // Through the record: the bits, their names in order, and back.
  const u32 bits = scene_fact_bits(mask) | scene_fact_bits(morph);
  CHECK(bits == (k_scene_fact_masked | k_scene_fact_morphed));
  SceneFactsRecord record;
  record.meshes = 2;
  record.facts = bits;
  const std::string text = scene_facts_json(record);
  CHECK(text.find(R"("facts":["masked","morphed"])") != std::string::npos);
  SceneFactsRecord back;
  std::string error;
  REQUIRE_MESSAGE(parse_scene_facts(text, back, error), error);
  CHECK(back.facts == bits);
  MeshDeclarations applied;
  apply_scene_fact_bits(back.facts, false, applied);
  CHECK(applied.masked);
  CHECK(applied.morphed);
}

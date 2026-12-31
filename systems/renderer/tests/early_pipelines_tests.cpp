// The resolve's pipeline started when the scene file has been read (roadmap R205, second leg;
// docs/subsystems/renderer.md, "The resolve compiles from the scene file"). What must hold, and is
// held here by counts, never by a clock: the pipeline a scene file names is compiled once, early,
// and the renderer's creation compiles none of it; a variant the file did not name costs one more
// compile and never a wrong pipeline; and the renderer that took the early pipeline draws the bytes
// one that made its own draws. Each device has a pipeline cache of the case's own, so the counts
// are the device's creations and not another run's cache. Since G237 and R267: a sward's blades are
// foliage exactly when the load makes them so, and the stochastic module is guessed both ways
// round. Since R590: a switch changed after the early compile's choice is another key, named by its
// constant.

#include "test_device.h"

#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/assets/gltf.h>
#include <domain/assets/mesh_generator.h>
#include <domain/geometry/cluster_file.h>
#include <domain/geometry/flora_species.h>
#include <domain/gfx/depth_march.h>
#include <domain/gfx/device.h>
#include <domain/gfx/highlight_occlusion.h>
#include <domain/gfx/pipeline_batch.h>
#include <domain/gfx/reflect_cut.h>
#include <domain/gfx/sward_card.h>
#include <domain/gfx/visibility_resolve.h>
#include <domain/materials/materials.h>
#include <foundation/image/png.h>
#include <foundation/io/vfs.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/early_pipelines.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_facts.h>
#include <systems/renderer/scene_pipeline_list.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_environment.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <cstring>
#include <span>
#include <string>
#include <utility>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr u32 k_width = 256;
constexpr u32 k_height = 144;

struct Gpu {
  test::TempDir tmp{"renderer_early_pipelines"};
  // The test main keeps caches off (test_environment.h); this one is the case's own, in its
  // scratch.
  test::ScopedEnv cache_on{test::k_pipeline_cache_env, "1"};
  gfx::Device device;
  std::string why;
  bool ok = false;
  Gpu() {
    gfx::DeviceOptions options = renderer_test::device_options();
    options.pipeline_cache_dir = tmp.file("pipeline-cache");
    std::string error;
    if (!device.create(options, &error)) {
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

// The renderer's own heightfield: a scene file's description that names no water, no layered
// ground, no generated mesh and no world, so every flag of its variant is the file's to say.
SceneDesc hills() {
  SceneDesc desc;
  desc.meshes.push_back("");
  desc.heightfield_grid = 65;
  desc.cache = false;
  return desc;
}

FrameDesc looking() {
  FrameDesc frame;
  const Vec3 eye{0.0f, 3.0f, 0.0f};
  const Vec3 towards = normalize(Vec3{0.35f, -0.12f, -1.0f});
  frame.camera.position = absolute(WorldPos::origin(), eye);
  frame.camera.target = absolute(WorldPos::origin(), eye + towards * 100.0f);
  frame.camera.fov_y = 60.0f * 3.14159265f / 180.0f;
  frame.camera.znear = 0.05f;
  frame.dt_s = 1.0 / 60.0;
  return frame;
}

// The device's creations of the resolve's one-draw pipeline from `module`: every compile, early
// (on the worker, outside any batch) or at the renderer's creation (in its batch).
struct Compiles {
  u32 early = 0;
  u32 at_creation = 0;
};
Compiles resolve_compiles(const gfx::Device& device, const std::string& module) {
  Vector<gfx::PipelineCreation> all;
  gfx::pipeline_creations(device, all);
  Compiles out;
  for (const gfx::PipelineCreation& c : all) {
    if (c.shader != module || c.entry != "vs_fullscreen/fs_resolve") continue;
    ++(c.batched ? out.at_creation : out.early);
  }
  return out;
}

struct Rig {
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  std::string error;

  bool load(const gfx::Device& device) {
    if (!load_scene(hills(), data, error)) return false;
    resolve_settings(RenderSettings{}, device.features(), &data, resolved);
    if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
      error = "unavailable";
      return false;
    }
    return scene.create(device, data, resolved, &error);
  }
  bool render(const gfx::Device& device, EarlyPipelines* early, CapturedFrame& out) {
    SceneRenderer renderer;
    SceneRenderer::Desc rd;
    rd.width = k_width;
    rd.height = k_height;
    rd.early = early;
    if (!renderer.create(device, scene, resolved, rd, &error)) return false;
    CaptureChannels channels;
    channels.color = true;
    channels.ids = true;
    return renderer.capture(looking(), channels, out, &error);
  }
};

// The variant the file names, under the settings resolved before the scene was read.
ResolveVariant named_variant(const gfx::Device& device) {
  ResolvedSettings early;
  resolve_settings(RenderSettings{}, device.features(), nullptr, early);
  return predict_resolve_variant(hills(), early, gfx::Format::R8G8B8A8Unorm);
}

// A glTF's JSON with a plain material and one whose `extensions` are `extensions`.
std::string gltf_text(const char* extensions) {
  return std::string(R"({"asset": {"version": "2.0"}, "materials": [{}, )") + R"({"extensions": )" +
         extensions + "}]}";
}

// A `.glb` of one JSON chunk (padded to four bytes, as the format asks).
std::string glb_bytes(std::string json) {
  while (json.size() % 4 != 0)
    json.push_back(' ');
  const u32 head[5] = {0x46546C67u, 2u, static_cast<u32>(20 + json.size()),
                       static_cast<u32>(json.size()), 0x4E4F534Au};
  std::string out(reinterpret_cast<const char*>(head), sizeof(head));
  return out + json;
}

// A container of one section, 55, holding `record`: what the reader reads, and nothing else.
std::string clusters_bytes(const geometry::ClusterFileMaterialSpecular& record,
                           u32 version = geometry::k_cluster_file_version) {
  geometry::ClusterFileHeader header;
  header.version = version;
  header.section_count = 1;
  geometry::ClusterFileSection section;
  section.kind = static_cast<u32>(geometry::ClusterSection::MaterialSpecular);
  section.element_size = sizeof(record);
  section.element_count = 1;
  section.offset = 64;  // past the header and the table, on the format's alignment
  std::string out(64 + sizeof(record), '\0');
  std::memcpy(out.data(), &header, sizeof(header));
  std::memcpy(out.data() + sizeof(header), &section, sizeof(section));
  std::memcpy(out.data() + 64, &record, sizeof(record));
  header.total_bytes = out.size();
  std::memcpy(out.data(), &header, sizeof(header));
  return out;
}

// R240: one triangle as a glTF of the test's own (its buffer a `data:` URI), its one material
// `material`: what the load can draw, so the GPU scene's flag is the load's and not a guess.
std::string triangle_gltf(const std::string& material) {
  return std::string(R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],)") +
         R"("nodes":[{"mesh":0}],"materials":[)" + material + "]," +
         R"("meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":1,"material":0}]}],)"
         R"("accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3",)"
         R"("min":[0,0,0],"max":[1,1,0]},{"bufferView":1,"componentType":5123,"count":3,)"
         R"("type":"SCALAR"}],"bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36},)"
         R"({"buffer":0,"byteOffset":36,"byteLength":6}],)"
         R"("buffers":[{"byteLength":44,"uri":"data:application/octet-stream;base64,)"
         R"(AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAAAAABAAIAAAA="}]})";
}

// A leaf as an exporter states one: two-sided, a roughness factor of 1 with a metallic factor of
// 0, and `KHR_materials_diffuse_transmission`'s factor (the import's foliage, R164-3).
std::string leaf_material(const char* factor, bool two_sided = true) {
  return std::string(R"({"name":"leaf","doubleSided":)") + (two_sided ? "true" : "false") +
         R"(,"pbrMetallicRoughness":{"baseColorFactor":[0.2,0.4,0.1,1],"metallicFactor":0,)"
         R"("roughnessFactor":1},"extensions":{"KHR_materials_diffuse_transmission":)"
         R"({"diffuseTransmissionFactor":)" +
         factor + "}}}";
}

// A container of one section, the materials, holding `record` (R240: its alpha word).
std::string material_container(const geometry::ClusterFileMaterial& record) {
  geometry::ClusterFileHeader header;
  header.section_count = 1;
  geometry::ClusterFileSection section;
  section.kind = static_cast<u32>(geometry::ClusterSection::Materials);
  section.element_size = sizeof(record);
  section.element_count = 1;
  section.offset = 64;
  std::string out(64 + sizeof(record), '\0');
  header.total_bytes = out.size();
  std::memcpy(out.data(), &header, sizeof(header));
  std::memcpy(out.data() + sizeof(header), &section, sizeof(section));
  std::memcpy(out.data() + 64, &record, sizeof(record));
  return out;
}

// What the worker would read of a scene's mesh files: the same function, the same list.
MeshDeclarations declares(const SceneDesc& desc) {
  MeshDeclarations d;
  for (const MeshFileToRead& file : mesh_files_to_read(desc))
    (void)read_mesh_declarations(file.path, d, file.sampling);
  return d;
}

}  // namespace

TEST_CASE("renderer: the resolve a scene file names compiles once, early, and is the one drawn") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const ResolveVariant variant = named_variant(gpu.device);
  CHECK_FALSE(variant.water);
  CHECK_FALSE(variant.terrain);
  CHECK_FALSE(variant.stochastic);
  CHECK_FALSE(variant.foliage);

  // Two mesh files that declare nothing, handed to the worker: it reads both (only a declared one
  // stops the loop early) and the key stays the scene's.
  Vector<MeshFileToRead> files(2);
  files[0].path = gpu.tmp.file("plain.gltf");
  files[1].path = gpu.tmp.file("plain.glb");
  REQUIRE(io::write_file(files[0].path, gltf_text("{}")) == io::Status::Ok);
  REQUIRE(io::write_file(files[1].path, glb_bytes(gltf_text("{}"))) == io::Status::Ok);

  EarlyPipelines early;
  std::string error;
  REQUIRE_MESSAGE(early.start(gpu.device, variant, std::string(), &error, files), error);

  Rig rig;
  REQUIRE_MESSAGE(rig.load(gpu.device), rig.error);
  CapturedFrame taken;
  REQUIRE_MESSAGE(rig.render(gpu.device, &early, taken), rig.error);
  const EarlyPipelines::Stats stats = early.stats();
  // The module is the worker's to take after its reads (the join of R234 and T150: a file's
  // stochastic request picks it), so it is read once the key is final.
  const std::string module = stats.key.module;
  CHECK(module == (variant.shadows ? "visibility_resolve_rt" : "visibility_resolve"));
  CHECK(stats.started);
  CHECK(stats.done);
  CHECK(stats.ok);
  CHECK(stats.taken);
  CHECK(stats.mismatched == 0);
  CHECK(stats.read);
  CHECK(stats.mesh_files == 2);
  CHECK(stats.mesh_files_read == 2);
  CHECK_FALSE(stats.key.specular);
  // One compile for one key: the worker's, and none at the renderer's creation.
  const Compiles with_early = resolve_compiles(gpu.device, module);
  CHECK(with_early.early == 1);
  CHECK(with_early.at_creation == 0);
  // The prediction is what the GPU scene decided, flag for flag.
  const GpuScene& scene = rig.scene;
  CHECK(variant.water == scene.has_water());
  CHECK(variant.terrain == scene.has_terrain_materials());
  CHECK(variant.stochastic == scene.has_stochastic_materials());
  CHECK(variant.foliage == scene.has_foliage_materials());
  CHECK(variant.specular == scene.has_specular_materials());
  CHECK_FALSE(scene.has_specular_materials());  // R234: the hills declare no reflectance
  // One shape of the bindless set (M1): the early layout's capacity is the scene's, and it is in
  // the key, so a set of another shape is another key and never takes this pipeline.
  CHECK(stats.key.layout == scene.bindless().capacity());
  CHECK(stats.key.layout.sampled_images <= GpuScene::bindless_config().sampled_images);
  ResolveKey other = stats.key;
  other.layout.sampled_images = stats.key.layout.sampled_images / 2;
  CHECK_FALSE(other == stats.key);

  // A second renderer handed the same object after the take (a shader reload's re-create) makes
  // its own, at creation, draws the same bytes, and is not counted as a wrong guess.
  CapturedFrame made;
  REQUIRE_MESSAGE(rig.render(gpu.device, &early, made), rig.error);
  CHECK(early.stats().mismatched == 0);
  const Compiles both = resolve_compiles(gpu.device, module);
  CHECK(both.early == 1);
  CHECK(both.at_creation == 1);
  REQUIRE(made.color.size() == taken.color.size());
  CHECK(std::memcmp(made.color.data(), taken.color.data(), made.color.size()) == 0);
  REQUIRE(made.ids.size() == taken.ids.size());
  CHECK(std::memcmp(made.ids.data(), taken.ids.data(), made.ids.size() * sizeof(u32)) == 0);
}

TEST_CASE("renderer: a variant the scene did not name costs one more compile, not a wrong one") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  // The guess says foliage where the scene has none: another key (the specialization), so the
  // renderer makes its own pipeline and the early one is destroyed untaken.
  ResolveVariant wrong = named_variant(gpu.device);
  wrong.foliage = !wrong.foliage;
  EarlyPipelines early;
  std::string error;
  REQUIRE_MESSAGE(early.start(gpu.device, wrong, std::string(), &error), error);

  Rig rig;
  REQUIRE_MESSAGE(rig.load(gpu.device), rig.error);
  CapturedFrame drawn;
  REQUIRE_MESSAGE(rig.render(gpu.device, &early, drawn), rig.error);
  const std::string module = early.stats().key.module;  // the worker's, once the reads are done
  // An untaken compile runs to its end on its worker (a driver's compile cannot be called off):
  // `destroy` waits for it and destroys its pipeline, the device still open, before it is counted.
  early.destroy();
  const EarlyPipelines::Stats stats = early.stats();
  CHECK(stats.started);
  CHECK(stats.done);
  CHECK_FALSE(stats.taken);
  CHECK(stats.mismatched == 1);
  CHECK(stats.reason.find("foliage") != std::string::npos);
  CHECK(stats.reason.find("module") == std::string::npos);
  const Compiles compiles = resolve_compiles(gpu.device, module);
  CHECK(compiles.early == 1);
  CHECK(compiles.at_creation == 1);

  // A start is refused where the split's pipelines would be made instead: those are other keys.
  EarlyPipelines refused;
  tunables::Tunable* classes = tunables::find("renderer.resolve.classes");
  REQUIRE(classes != nullptr);
  std::string previous;
  classes->append_value(previous);
  REQUIRE(classes->set_from_text("draws"));
  CHECK_FALSE(refused.start(gpu.device, named_variant(gpu.device), std::string(), &error));
  CHECK_FALSE(refused.stats().started);
  CHECK(refused.stats().reason == error);
  (void)classes->set_from_text(previous);

  // A mesh file that declares a reflectance the scene's load does not have: the worker's read
  // joins the key (`specular`), the loop reads on for the facts still unknown, and the renderer's
  // other key is one more compile, never a wrong pipeline.
  Vector<MeshFileToRead> files(2);
  files[0].path = gpu.tmp.file("declared.gltf");
  files[1].path = gpu.tmp.file("after.gltf");
  REQUIRE(io::write_file(files[0].path, gltf_text(R"({"KHR_materials_ior": {"ior": 2.0}})")) ==
          io::Status::Ok);
  REQUIRE(io::write_file(files[1].path, gltf_text("{}")) == io::Status::Ok);
  EarlyPipelines read;
  REQUIRE_MESSAGE(read.start(gpu.device, named_variant(gpu.device), std::string(), &error, files),
                  error);
  Rig again;
  REQUIRE_MESSAGE(again.load(gpu.device), again.error);
  CapturedFrame redrawn;
  REQUIRE_MESSAGE(again.render(gpu.device, &read, redrawn), again.error);
  read.destroy();
  // Both files are read: since the join of R234 and T150 the loop stops once every fact the key
  // takes from the files is known, and neither file asks for stochastic sampling.
  CHECK(read.stats().mesh_files_read == 2);
  CHECK(read.stats().key.specular);
  CHECK(read.stats().mismatched == 1);
  CHECK(read.stats().reason.find("specular") != std::string::npos);
  REQUIRE(redrawn.color.size() == drawn.color.size());
  CHECK(std::memcmp(redrawn.color.data(), drawn.color.data(), drawn.color.size()) == 0);
}

// R411's hand-off on its positive path: a worker started as the hosts start it
// (`start_early_resolve`) reads the scene's facts record, a load marked `facts_from_early` forms no
// key of its own, and `hand_early_facts` gives the load the record's path and the undeclared facts
// the worker read, each mesh file's identity read once in the process, on the worker. Taken out
// (the worker's `stats_.facts_undeclared` write), the handed facts are 0 where the record holds
// `stochastic`; taken out (`load_scene`'s `!desc.facts_from_early`), the load forms the key itself
// and the identities are read twice.
TEST_CASE("renderer: a started worker hands the load its facts record and its undeclared facts") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  // One triangle a load can build, placed once, and a streamed entry whose tiles hand meshes.
  SceneDesc desc;
  desc.meshes.push_back(gpu.tmp.file("triangle.gltf"));
  REQUIRE(io::write_file(desc.meshes[0], triangle_gltf("{}")) == io::Status::Ok);
  desc.instances.push_back(SceneInstance{});
  StreamedPlacements entry;
  entry.generator = "test";
  entry.meshes.push_back(0);
  entry.tile_meshes = true;
  desc.streamed.push_back(std::move(entry));
  desc.file_hash = 31;
  desc.cache = true;
  desc.ddc = gpu.tmp.file("ddc");

  // The first load's worker writes the record (its one builder); a session then records in it a
  // fact a tile brought undeclared.
  std::string record;
  {
    EarlyPipelines first;
    REQUIRE(start_early_resolve(first, gpu.device, desc, RenderSettings{},
                                gfx::Format::R8G8B8A8Unorm, std::string()));
    const EarlyPipelines::Stats stats = first.stats_after_reads();
    CHECK(stats.facts == "written");
    CHECK(stats.facts_undeclared == 0u);
    record = stats.facts_record;
    first.destroy();
  }
  REQUIRE_FALSE(record.empty());
  REQUIRE(record_undeclared_facts(record, k_scene_fact_stochastic));

  // The next load: the worker reads the record, the load forms no key, the host hands it over.
  SceneDesc handed = desc;
  const u64 before = mesh_identity_reads();
  EarlyPipelines early;
  handed.facts_from_early = start_early_resolve(early, gpu.device, handed, RenderSettings{},
                                                gfx::Format::R8G8B8A8Unorm, std::string());
  REQUIRE(handed.facts_from_early);
  SceneData data;
  std::string error;
  REQUIRE_MESSAGE(load_scene(handed, data, error), error);
  REQUIRE(data.tile_meshes);
  CHECK(data.facts_record.empty());  // the load's own pass did not run
  CHECK(data.undeclared_facts == 0u);
  REQUIRE(hand_early_facts(handed, early, data));
  CHECK(data.facts_record == record);
  CHECK(data.undeclared_facts == k_scene_fact_stochastic);
  const EarlyPipelines::Stats stats = early.stats_after_reads();
  CHECK(stats.facts == "read");
  CHECK(stats.mesh_files_read == 0);  // the record answered: no mesh file parsed
  CHECK(stats.key_identities == 1u);  // the one file's identity, for the key
  CHECK(mesh_identity_reads() - before == stats.key_identities);  // none on the load's thread
  early.destroy();
}

// The prediction's rules off any device: each flag the file can name, read as the GPU scene's own
// rule reads it (M2 of R205's second leg). Against the GPU scene's flags for the hills above, and
// for a water body in the water suite (water_scene_tests.cpp), and for foliage by content below
// (R240); the scenes that set a layered ground and stochastic by content are owed a case of their
// own (renderer.md, "The resolve compiles from the scene file").
TEST_CASE("renderer: the resolve's prediction reads the file by the renderer's own rules") {
  ResolvedSettings resolved;
  const auto predict = [&resolved](const SceneDesc& desc) {
    return predict_resolve_variant(desc, resolved, gfx::Format::R8G8B8A8Unorm);
  };
  const test::TempDir tmp{"renderer_early_prediction"};
  SceneDesc base = hills();
  base.materials = tmp.file("no-pack");  // no pack: the recipes' own words only
  CHECK(predict(base) == ResolveVariant{});

  // A streamed world whose tiles hand meshes: the mesh room, by `GpuScene::wants_mesh_room`.
  SceneDesc world = base;
  world.world.enabled = true;
  world.streamed.emplace_back();
  world.streamed.back().tile_meshes = true;
  CHECK(predict(world).foliage ==
        GpuScene::wants_mesh_room(world_is_dynamic(world.world, true), false, true));
  CHECK(predict(world).foliage);
  resolved.stream = true;  // paged streaming has no mesh room
  CHECK_FALSE(predict(world).foliage);
  resolved.stream = false;
  world.streamed.back().tile_meshes = false;
  CHECK_FALSE(predict(world).foliage);

  // A recipe's `material.sampling` is read as the field it is, never matched as text.
  SceneDesc rock = base;
  rock.recipes.push_back(MeshRecipe{"rock", R"({"material": {"sampling": "Stochastic"}})"});
  CHECK(predict(rock).stochastic);
  rock.recipes.back().bytes = R"({"material": {"sampling": "Tiled"}, "stochastic": false})";
  CHECK_FALSE(predict(rock).stochastic);
  rock.recipes.back().bytes = R"({"parts": [{"material": {"sampling": "Stochastic"}}]})";
  CHECK(predict(rock).stochastic);

  // A scene `Mesh.sampling` that asks (T150) is read; one that says `Tiled` is not a request.
  SceneDesc asked = base;
  asked.mesh_info.resize(asked.meshes.size());
  REQUIRE_FALSE(asked.mesh_info.empty());
  asked.mesh_info[0].sampling.push_back({-1, false});
  CHECK_FALSE(predict(asked).stochastic);
  asked.mesh_info[0].sampling.push_back({0, true});
  CHECK(predict(asked).stochastic);
  // In order, by the load's own rule (`apply_mesh_sampling`), not as a set: `[{}, {"sampling":
  // "Tiled"}]` asks and then takes it back, and loads plain, so it predicts plain.
  asked.mesh_info[0].sampling.clear();
  asked.mesh_info[0].sampling.push_back({-1, true});
  asked.mesh_info[0].sampling.push_back({-1, false});
  CHECK_FALSE(predict(asked).stochastic);
  asked.mesh_info[0].sampling.push_back({0, true});  // and one material asked again
  CHECK(predict(asked).stochastic);
  // An entry the load refuses predicts nothing.
  asked.mesh_info[0].sampling.clear();
  asked.mesh_info[0].sampling.push_back({-2, true});
  CHECK_FALSE(predict(asked).stochastic);
  // A declared reflectance (R234): a generator's `tile_meshes_specular` under the mesh room, as
  // the GPU scene reads it, and a mesh file whose material packs one — by the record's packer, so
  // the defaults stated are no declaration.
  SceneDesc told = world;
  told.streamed.back().tile_meshes = true;
  told.streamed.back().tile_meshes_specular = true;
  CHECK(predict(told).specular);
  CHECK_FALSE(predict(world).specular);
  resolved.stream = true;
  CHECK_FALSE(predict(told).specular);
  resolved.stream = false;
  // The mesh files are not the prediction's to read (the early compile's worker reads them): a
  // file that declares one leaves the prediction as it was, and the prediction opens nothing.
  const auto gltf = [&](const char* name, const char* extensions) {
    const std::string path = tmp.file(name);
    REQUIRE(io::write_file(path, gltf_text(extensions)) == io::Status::Ok);
    SceneDesc desc = base;
    desc.meshes.push_back(path);
    const u64 reads = mesh_declaration_reads();
    CHECK_FALSE(predict(desc).specular);
    CHECK(mesh_declaration_reads() == reads);
    return declares(desc).specular;
  };
  CHECK(gltf("ior.gltf", R"({"KHR_materials_ior": {"ior": 2.0}})"));
  CHECK(gltf("specular.gltf", R"({"KHR_materials_specular": {"specularFactor": 0.5}})"));
  CHECK_FALSE(gltf("defaults.gltf", R"({"KHR_materials_ior": {"ior": 1.5}, )"
                                    R"("KHR_materials_specular": {}})"));
  CHECK_FALSE(gltf("none.gltf", R"({})"));
  SceneDesc missing = base;
  missing.meshes.push_back(tmp.file("absent.gltf"));
  CHECK_FALSE(declares(missing).specular);
}

// The worker's reads, off any device (R234's mend): each kind of mesh file by its suffix in any
// case, a truncated file of each, a `.glb` whose lengths claim more than it holds, a container of
// another version, and a recipe's path never touched — every refusal declaring nothing.
TEST_CASE("renderer: the mesh files' declarations are read by suffix and within their size") {
  const test::TempDir tmp{"renderer_early_mesh_reads"};
  const std::string declared_json = gltf_text(R"({"KHR_materials_ior": {"ior": 2.0}})");
  const std::string plain_json = gltf_text(R"({})");
  const auto read = [](const std::string& path) {
    MeshDeclarations d;
    const u64 before = mesh_declaration_reads();
    const bool opened = read_mesh_declarations(path, d);
    CHECK(mesh_declaration_reads() - before == (opened ? 1u : 0u));
    return std::pair<bool, bool>{opened, d.specular};
  };
  const auto write = [&tmp](const char* name, const std::string& bytes) {
    const std::string path = tmp.file(name);
    REQUIRE(io::write_file(path, bytes) == io::Status::Ok);
    return path;
  };

  // A `.glb`: its JSON chunk, by an upper-case suffix as well.
  CHECK(read(write("declared.glb", glb_bytes(declared_json))) == std::pair{true, true});
  CHECK(read(write("upper.GLB", glb_bytes(declared_json))) == std::pair{true, true});
  CHECK(read(write("plain.glb", glb_bytes(plain_json))) == std::pair{true, false});
  CHECK(read(write("Upper.GlTf", declared_json)) == std::pair{true, true});
  // Truncated: the chunk is cut short, and a 30-byte file claims a 64 MiB chunk; neither is read
  // past its size (nothing is allocated for a length the file does not hold).
  const std::string whole = glb_bytes(declared_json);
  CHECK(read(write("cut.glb", whole.substr(0, whole.size() - 7))) == std::pair{true, false});
  std::string claims = whole.substr(0, 30);
  const u32 huge = 64u << 20;
  std::memcpy(claims.data() + 12, &huge, sizeof(huge));
  CHECK(read(write("claims.glb", claims)) == std::pair{true, false});

  // A container's section 55, at this build's version only.
  geometry::ClusterFileMaterialSpecular stated;
  stated.extensions = assets::k_ext_ior;
  stated.ior = 2.0f;
  CHECK(read(write("declared.clusters", clusters_bytes(stated))) == std::pair{true, true});
  CHECK(read(write("upper.CLUSTERS", clusters_bytes(stated))) == std::pair{true, true});
  geometry::ClusterFileMaterialSpecular defaults;
  defaults.extensions = assets::k_ext_ior;  // stated, at the default: no declaration
  CHECK(read(write("defaults.clusters", clusters_bytes(defaults))) == std::pair{true, false});
  const std::string container = clusters_bytes(stated);
  CHECK(read(write("cut.clusters", container.substr(0, container.size() - 4))) ==
        std::pair{true, false});
  CHECK(read(write("headless.clusters", container.substr(0, 20))) == std::pair{true, false});
  CHECK(read(write("other.clusters", clusters_bytes(stated, geometry::k_cluster_file_version +
                                                                1))) == std::pair{true, false});

  // A glTF material's `extras.sampling` (T150, read in the same pass as the reflectance, the join
  // of the two rows): "stochastic" in any case asks, any other value asks nothing and refuses
  // nothing, and the scene's `Mesh.sampling` is applied over the file's own materials in order,
  // an entry past them declaring nothing, as the load refuses it.
  const auto stochastic = [&write](const char* name, const char* materials,
                                   const Vector<SceneMeshInfo::MaterialSampling>& sampling) {
    const std::string path = write(
        name, std::string(R"({"asset": {"version": "2.0"}, "materials": [)") + materials + "]}");
    MeshDeclarations d;
    CHECK(read_mesh_declarations(path, d, sampling));
    CHECK_FALSE(d.specular);
    return d.stochastic;
  };
  const char* asks = R"({}, {"extras": {"sampling": "STOCHASTIC"}})";
  const char* foreign = R"({"extras": {"sampling": "hex"}}, {"extras": {"sampling": 1}})";
  CHECK(stochastic("asks.gltf", asks, {}));
  CHECK_FALSE(stochastic("foreign.gltf", foreign, {}));
  CHECK_FALSE(stochastic("plain.gltf", "{}", {}));
  CHECK_FALSE(stochastic("taken.gltf", asks, {{1, false}}));
  CHECK(stochastic("given.gltf", foreign, {{1, true}}));
  CHECK_FALSE(stochastic("later.gltf", foreign, {{-1, true}, {-1, false}}));
  CHECK_FALSE(stochastic("past.gltf", "{}", {{1, true}}));  // one material: the load refuses
  CHECK(stochastic("again.gltf", asks, {{-1, false}, {1, true}}));
  {
    MeshDeclarations d;
    CHECK(read_mesh_declarations(
        write("asks.glb", glb_bytes(std::string(R"({"asset": {"version": "2.0"}, )"
                                                R"("materials": [)") +
                                    asks + "]}")),
        d));
    CHECK(d.stochastic);
  }

  // Neither a suffix it does not know nor a missing file is opened.
  CHECK(read(write("declared.json", declared_json)) == std::pair{false, false});
  CHECK(read(tmp.file("absent.glb")) == std::pair{false, false});

  // The files the worker is handed: by suffix, less the procedural path and every recipe's path,
  // decided without the disk (the recipe's path need not exist).
  SceneDesc desc;
  desc.meshes.push_back("");
  desc.meshes.push_back(tmp.file("declared.glb"));
  desc.meshes.push_back(tmp.file("handed.glb"));
  desc.meshes.push_back(tmp.file("declared.json"));
  desc.meshes.push_back(tmp.file("upper.CLUSTERS"));
  desc.recipes.push_back(MeshRecipe{tmp.file("handed.glb"), "{}"});
  const u64 before = mesh_declaration_reads();
  const Vector<MeshFileToRead> files = mesh_files_to_read(desc);
  CHECK(mesh_declaration_reads() == before);
  REQUIRE(files.size() == 2);
  CHECK(files[0].path == tmp.file("declared.glb"));
  CHECK(files[1].path == tmp.file("upper.CLUSTERS"));
}

// A refused start reads none of its files (R234's mend): the reads are the worker's, and a start
// refused before any device call never makes one. Off any device: the refusal comes first.
TEST_CASE("renderer: a refused early compile reads no mesh file") {
  const test::TempDir tmp{"renderer_early_refused_reads"};
  const std::string path = tmp.file("declared.gltf");
  REQUIRE(io::write_file(path, gltf_text(R"({"KHR_materials_ior": {"ior": 2.0}})")) ==
          io::Status::Ok);
  SceneDesc desc = hills();
  desc.meshes.push_back(path);
  tunables::Tunable* classes = tunables::find("renderer.resolve.classes");
  REQUIRE(classes != nullptr);
  std::string previous;
  classes->append_value(previous);
  REQUIRE(classes->set_from_text("draws"));
  const gfx::Device never;  // never created: the refusal comes before any use of it
  EarlyPipelines refused;
  std::string error;
  const u64 before = mesh_declaration_reads();
  CHECK_FALSE(
      refused.start(never, ResolveVariant{}, std::string(), &error, mesh_files_to_read(desc)));
  CHECK(mesh_declaration_reads() == before);
  CHECK_FALSE(refused.stats().started);
  CHECK(refused.stats().mesh_files_read == 0);
  (void)classes->set_from_text(previous);
}

// R240: the foliage specialization off any device, each kind of file by the load's own rule (the
// GPU scene's, `has_foliage_materials`: a two-sided material whose optics code to other than zero):
// a glTF's diffuse transmission, a container's alpha word, a generator's own word on its file and
// on a handed recipe. Where the prediction stands on the calling thread it opens nothing.
TEST_CASE("renderer: the foliage the load will find is the early compile's, by the load's rule") {
  const test::TempDir tmp{"renderer_early_foliage"};
  const auto write = [&tmp](const char* name, const std::string& bytes) {
    const std::string path = tmp.file(name);
    REQUIRE(io::write_file(path, bytes) == io::Status::Ok);
    return path;
  };
  const auto foliage = [](const std::string& path) {
    MeshDeclarations d;
    CHECK(read_mesh_declarations(path, d));
    CHECK_FALSE(d.specular);
    CHECK_FALSE(d.stochastic);
    return d.foliage;
  };
  // A glTF's leaf, as an exporter states it, in a `.gltf` and a `.glb`; one-sided, a factor of
  // zero, and one so small it codes to zero (t / (1 - t) under 1/30) declare none, as the load.
  CHECK(foliage(write("leaf.gltf", triangle_gltf(leaf_material("0.4")))));
  CHECK(foliage(write("leaf.glb", glb_bytes(triangle_gltf(leaf_material("0.4"))))));
  CHECK_FALSE(foliage(write("one-sided.gltf", triangle_gltf(leaf_material("0.4", false)))));
  CHECK_FALSE(foliage(write("zero.gltf", triangle_gltf(leaf_material("0")))));
  CHECK_FALSE(foliage(write("faint.gltf", triangle_gltf(leaf_material("0.02")))));
  CHECK_FALSE(foliage(write("plain.gltf", triangle_gltf("{}"))));
  // A container's material record: its alpha word's two codes on a two-sided material.
  geometry::ClusterFileMaterial leaf;
  leaf.alpha = geometry::alpha_word_with_foliage(
      geometry::encode_alpha_word(assets::k_alpha_mask, true, 0.5f), 0.8f, 0.0f);
  CHECK(foliage(write("leaf.clusters", material_container(leaf))));
  geometry::ClusterFileMaterial needles = leaf;
  needles.alpha = geometry::alpha_word_with_foliage(
      geometry::encode_alpha_word(assets::k_alpha_opaque, true, 0.5f), 0.0f, 0.8f);
  CHECK(foliage(write("needles.clusters", material_container(needles))));
  geometry::ClusterFileMaterial sheet = leaf;
  sheet.alpha = geometry::alpha_word_with_foliage(
      geometry::encode_alpha_word(assets::k_alpha_opaque, false, 0.5f), 0.8f, 0.0f);
  CHECK_FALSE(foliage(write("sheet.clusters", material_container(sheet))));
  CHECK_FALSE(foliage(write("bark.clusters", material_container(geometry::ClusterFileMaterial{}))));
  const std::string cut = material_container(leaf);
  MeshDeclarations truncated;
  CHECK(read_mesh_declarations(write("cut.clusters", cut.substr(0, cut.size() - 8)), truncated));
  CHECK_FALSE(truncated.foliage);

#if ENGINE_RENDERER_TESTS_FLORA
  // A generator's file (R240): the flora generator's word, a tree's leaves and a grass's blades.
  const std::string spruce =
      test::data_path(ENGINE_SOURCE_DIR "/content/flora/spruce-tall.flora.json",
                      "content/flora/spruce-tall.flora.json");
  const std::string fescue = test::data_path(ENGINE_SOURCE_DIR "/content/flora/fescue.flora.json",
                                             "content/flora/fescue.flora.json");
  CHECK(foliage(spruce));
  CHECK_FALSE(foliage(fescue));
  // The date palm's solver makes its own materials, with no optics (palm.cpp): the device case's
  // whole recipe, which the generator reads (a file it refused would declare nothing either way).
  const std::string palm_bytes =
      R"({"species":"date_palm","palm":{"seed":9,"height_m":5,"frond_count":8,)"
      R"("leaflet_count":12,"dead_skirt_fronds":2,"triangle_budget":8000}})";
  {
    const assets::MeshGeneratorDesc* flora = assets::MeshGeneratorRegistry::global().find("flora");
    REQUIRE(flora != nullptr);
    u64 hash = 0;
    std::string error;
    REQUIRE_MESSAGE(
        flora->source_hash(
            std::span<const u8>(reinterpret_cast<const u8*>(palm_bytes.data()), palm_bytes.size()),
            hash, error),
        error);
  }
  CHECK_FALSE(foliage(write("palm.flora.json", palm_bytes)));
  // A fact already known is not read for again (R240): a generator's file is not read at all
  // once foliage is known, and a container's material records are not.
  {
    MeshDeclarations known;
    known.foliage = true;
    u64 before = mesh_declaration_byte_reads();
    CHECK(read_mesh_declarations(spruce, known));
    CHECK(mesh_declaration_byte_reads() == before);
    MeshDeclarations unknown;
    before = mesh_declaration_byte_reads();
    CHECK(read_mesh_declarations(spruce, unknown));
    CHECK(mesh_declaration_byte_reads() == before + 1);
    CHECK(unknown.foliage);
  }
#endif
  {
    // The container of a leaf: its header, its section table and its material records; with
    // foliage known, the header and the table alone.
    const std::string path = write("known.clusters", material_container(leaf));
    MeshDeclarations unknown;
    u64 before = mesh_declaration_byte_reads();
    CHECK(read_mesh_declarations(path, unknown));
    CHECK(mesh_declaration_byte_reads() == before + 3);
    CHECK(unknown.foliage);
    MeshDeclarations known;
    known.foliage = true;
    known.reflect = true;  // R263: the records say a factor's reflection too
    before = mesh_declaration_byte_reads();
    CHECK(read_mesh_declarations(path, known));
    CHECK(mesh_declaration_byte_reads() == before + 2);
    MeshDeclarations reflect_unknown;
    reflect_unknown.foliage = true;
    before = mesh_declaration_byte_reads();
    CHECK(read_mesh_declarations(path, reflect_unknown));
    CHECK(mesh_declaration_byte_reads() == before + 3);
    // Section 55 the same way once a reflectance and a transmission are known.
    geometry::ClusterFileMaterialSpecular stated;
    stated.extensions = assets::k_ext_ior;
    stated.ior = 1.8f;
    const std::string spec = write("known-specular.clusters", clusters_bytes(stated));
    MeshDeclarations plain;
    before = mesh_declaration_byte_reads();
    CHECK(read_mesh_declarations(spec, plain));
    CHECK(plain.specular);
    const u64 reading = mesh_declaration_byte_reads() - before;
    MeshDeclarations specular;
    specular.specular = true;
    specular.transmit = true;  // section 55 holds R235's transmission too (the join)
    before = mesh_declaration_byte_reads();
    CHECK(read_mesh_declarations(spec, specular));
    CHECK(mesh_declaration_byte_reads() - before == reading - 1);
  }
#if ENGINE_RENDERER_TESTS_FLORA
  // The worker is handed a generator's file by its name; the prediction itself opens nothing.
  SceneDesc desc = hills();
  desc.materials = tmp.file("no-pack");
  desc.meshes.push_back(spruce);
  REQUIRE(mesh_files_to_read(desc).size() == 1);
  ResolvedSettings resolved;
  const u64 before = mesh_declaration_reads();
  CHECK_FALSE(predict_resolve_variant(desc, resolved, gfx::Format::R8G8B8A8Unorm).foliage);
  CHECK(mesh_declaration_reads() == before);
  CHECK(declares(desc).foliage);
  // A handed recipe is the bytes in hand: the prediction asks its generator, and the worker is
  // handed nothing for it.
  std::string tree_bytes;
  REQUIRE(io::read_file(spruce, tree_bytes) == io::Status::Ok);
  std::string grass_bytes;
  REQUIRE(io::read_file(fescue, grass_bytes) == io::Status::Ok);
  SceneDesc handed = hills();
  handed.materials = tmp.file("no-pack");
  handed.meshes.push_back("trees/0.flora.json");
  handed.recipes.push_back(MeshRecipe{"trees/0.flora.json", tree_bytes});
  CHECK(mesh_files_to_read(handed).empty());
  CHECK(predict_resolve_variant(handed, resolved, gfx::Format::R8G8B8A8Unorm).foliage);
  handed.recipes.back().bytes = grass_bytes;
  CHECK_FALSE(predict_resolve_variant(handed, resolved, gfx::Format::R8G8B8A8Unorm).foliage);
#endif
}

namespace {

// R240: a scene of the test's own through the hosts' path — the prediction and the worker's reads
// at the file, the load, the GPU scene, the renderer's creation — and what the early compile came
// to: taken with no mismatch, one compile of the resolve and none at creation, and the key's
// foliage the GPU scene's.
void loads_with_one_compile(const gfx::Device& device, const SceneDesc& desc, bool foliage) {
  ResolvedSettings early_resolved;
  resolve_settings(RenderSettings{}, device.features(), nullptr, early_resolved);
  const ResolveVariant variant =
      predict_resolve_variant(desc, early_resolved, gfx::Format::R8G8B8A8Unorm);
  Vector<gfx::PipelineCreation> before;
  gfx::pipeline_creations(device, before);
  EarlyPipelines early;
  std::string error;
  REQUIRE_MESSAGE(early.start(device, variant, std::string(), &error, mesh_files_to_read(desc)),
                  error);
  SceneData data;
  REQUIRE_MESSAGE(load_scene(desc, data, error), error);
  ResolvedSettings resolved;
  resolve_settings(RenderSettings{}, device.features(), &data, resolved);
  REQUIRE(check_availability(resolved, device.features()) == RenderAvailability::Ok);
  GpuScene scene;
  REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
  SceneRenderer renderer;
  SceneRenderer::Desc rd;
  rd.width = k_width;
  rd.height = k_height;
  rd.early = &early;
  REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);
  const EarlyPipelines::Stats stats = early.stats();
  CHECK(scene.has_foliage_materials() == foliage);
  CHECK(stats.key.foliage == scene.has_foliage_materials());
  CHECK(stats.taken);
  CHECK(stats.mismatched == 0);
  CHECK_MESSAGE(stats.reason.empty(), stats.reason);
  Vector<gfx::PipelineCreation> after;
  gfx::pipeline_creations(device, after);
  u32 early_compiles = 0;
  u32 at_creation = 0;
  for (u32 i = before.size(); i < after.size(); ++i) {
    if (after[i].shader != stats.key.module || after[i].entry != "vs_fullscreen/fs_resolve")
      continue;
    ++(after[i].batched ? at_creation : early_compiles);
  }
  CHECK(early_compiles == 1);
  CHECK(at_creation == 0);
}

}  // namespace

// R240 (the Toronto proof of concept's G-T35): each kind of scene the table on renderer.md names —
// a glTF's leaf, the container its load wrote, a generator's tree by file and by handed recipe, and
// a plain one — loads with the early compile taken and the resolve compiled once.
TEST_CASE("renderer: a scene's foliage is known when its early compile starts") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const auto scene_of = [&gpu](const std::string& mesh) {
    SceneDesc desc;
    desc.meshes.push_back(mesh);
    desc.ddc = gpu.tmp.file("ddc");
    desc.cache = true;
    desc.materials = gpu.tmp.file("no-pack");
    return desc;
  };
  const std::string leaf = gpu.tmp.file("leaf.gltf");
  REQUIRE(io::write_file(leaf, triangle_gltf(leaf_material("0.4"))) == io::Status::Ok);
  const std::string plain = gpu.tmp.file("plain.gltf");
  REQUIRE(io::write_file(plain, triangle_gltf("{}")) == io::Status::Ok);
  {
    INFO("a glTF's two-sided leaf");
    loads_with_one_compile(gpu.device, scene_of(leaf), true);
  }
  {
    INFO("a plain glTF");
    loads_with_one_compile(gpu.device, scene_of(plain), false);
  }
  {
    INFO("the container the leaf's load wrote");
    SceneData built;
    std::string error;
    REQUIRE_MESSAGE(load_scene(scene_of(leaf), built, error), error);
    REQUIRE(built.sources.size() == 1);
    REQUIRE_FALSE(built.sources[0].container.empty());
    loads_with_one_compile(gpu.device, scene_of(built.sources[0].container), true);
  }
#if ENGINE_RENDERER_TESTS_FLORA
  // A fern (determinism_tests.cpp's), whose fronds carry the kit's optics, and a small palm
  // (flora_scene_tests.cpp's), whose solver's own materials carry none: both a debug build solves
  // in a moment.
  const std::string fern_bytes =
      R"({"species":"fern","fern":{"arching":true,"rhizome_length_m":0.8,"dead_fronds":4}})";
  const std::string palm_bytes =
      R"({"species":"date_palm","palm":{"seed":9,"height_m":5,"frond_count":8,)"
      R"("leaflet_count":12,"dead_skirt_fronds":2,"triangle_budget":8000}})";
  const std::string fern = gpu.tmp.file("fern.flora.json");
  REQUIRE(io::write_file(fern, fern_bytes) == io::Status::Ok);
  const std::string palm = gpu.tmp.file("small.flora.json");
  REQUIRE(io::write_file(palm, palm_bytes) == io::Status::Ok);
  {
    INFO("a generator's file");
    loads_with_one_compile(gpu.device, scene_of(fern), true);
  }
  {
    INFO("a generator's file that declares none");
    loads_with_one_compile(gpu.device, scene_of(palm), false);
  }
  {
    INFO("a generator's recipe, handed");
    SceneDesc handed = scene_of("ferns/0.flora.json");
    handed.recipes.push_back(MeshRecipe{"ferns/0.flora.json", fern_bytes});
    loads_with_one_compile(gpu.device, handed, true);
  }
#endif
}

namespace {

// R263: one triangle with UVs whose one material is `material`, its images `images` (a glTF's
// `textures` and `images` blocks, or empty).
std::string uv_triangle_gltf(const std::string& material, const std::string& images) {
  return std::string(R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],)") +
         R"("nodes":[{"mesh":0}],"materials":[)" + material + "]," + images +
         R"("meshes":[{"primitives":[{"attributes":{"POSITION":0,"TEXCOORD_0":2},"indices":1,)"
         R"("material":0}]}],"accessors":[{"bufferView":0,"componentType":5126,"count":3,)"
         R"("type":"VEC3","min":[0,0,0],"max":[1,1,0]},{"bufferView":1,"componentType":5123,)"
         R"("count":3,"type":"SCALAR"},{"bufferView":2,"componentType":5126,"count":3,)"
         R"("type":"VEC2"}],"bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36},)"
         R"({"buffer":0,"byteOffset":36,"byteLength":6},{"buffer":0,"byteOffset":44,)"
         R"("byteLength":24}],"buffers":[{"byteLength":68,"uri":"data:application/)"
         R"(octet-stream;base64,AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAAAAABAAIAAAAAAAAAAAAAAA)"
         R"(AAgD8AAAAAAAAAAAAAgD8="}]})";
}

// A pane as an exporter writes curtain-wall glass: a roughness factor of 1, the value in the
// metallic-roughness map (G 15, 0.06: surface_reflect_tests.cpp's smooth map), beside the glTF.
std::string map_smooth_material() {
  return R"({"name":"pane","pbrMetallicRoughness":{"baseColorFactor":[0.04,0.05,0.06,1],)"
         R"("metallicFactor":1,"roughnessFactor":1,"metallicRoughnessTexture":{"index":0}}})";
}
const char* k_map_images = R"("textures":[{"source":0}],"images":[{"uri":"mr.png"}],)";

bool write_map(const std::string& path, u8 green) {
  Vector<u8> rgba(64 * 64 * 4);
  for (u32 i = 0; i < 64 * 64; ++i) {
    rgba[i * 4 + 0] = 255;
    rgba[i * 4 + 1] = green;
    rgba[i * 4 + 2] = 0;
    rgba[i * 4 + 3] = 255;
  }
  return image::write_png(path, 64, 64, 4, std::span<const u8>(rgba.data(), rgba.size())) ==
         io::Status::Ok;
}

// What one load of `desc` came to, through the hosts' path: the early compile and its counts,
// the GPU scene's flag, and the records the worker read.
struct LoadOutcome {
  EarlyPipelines::Stats stats;
  bool reflective = false;
  u32 early_compiles = 0;
  u32 at_creation = 0;
  u64 record_reads = 0;
};
LoadOutcome load_once(const gfx::Device& device, const SceneDesc& desc) {
  LoadOutcome out;
  ResolvedSettings early_resolved;
  resolve_settings(RenderSettings{}, device.features(), nullptr, early_resolved);
  Vector<gfx::PipelineCreation> before;
  gfx::pipeline_creations(device, before);
  const u64 reads = reflect_record_reads();
  EarlyPipelines early;
  std::string error;
  REQUIRE_MESSAGE(
      early.start(device, predict_resolve_variant(desc, early_resolved, gfx::Format::R8G8B8A8Unorm),
                  std::string(), &error, mesh_files_to_read(desc), reflect_records_of(desc)),
      error);
  SceneData data;
  REQUIRE_MESSAGE(load_scene(desc, data, error), error);
  ResolvedSettings resolved;
  resolve_settings(RenderSettings{}, device.features(), &data, resolved);
  REQUIRE(check_availability(resolved, device.features()) == RenderAvailability::Ok);
  GpuScene scene;
  REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
  SceneRenderer renderer;
  SceneRenderer::Desc rd;
  rd.width = k_width;
  rd.height = k_height;
  rd.early = &early;
  REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);
  out.stats = early.stats();
  out.reflective = scene.has_reflective_materials();
  early.destroy();  // an untaken compile is waited for, so the creations below count it
  out.record_reads = reflect_record_reads() - reads;
  Vector<gfx::PipelineCreation> after;
  gfx::pipeline_creations(device, after);
  for (u32 i = before.size(); i < after.size(); ++i) {
    if (after[i].entry != "vs_fullscreen/fs_resolve") continue;
    ++(after[i].batched ? out.at_creation : out.early_compiles);
  }
  return out;
}

}  // namespace

// R263 (the forest proof of concept's need 186): the reflecting constant by the load's own rule —
// a factor alone read from the file, a map's least from the record the first load wrote — and the
// record's bytes, which are a function of the mesh file alone. Off any device.
TEST_CASE("renderer: what may reflect is the file's factor, or an earlier load's record") {
  const test::TempDir tmp{"renderer_early_reflect"};
  const auto write = [&tmp](const char* name, const std::string& bytes) {
    const std::string path = tmp.file(name);
    REQUIRE(io::write_file(path, bytes) == io::Status::Ok);
    return path;
  };
  const auto reflects = [](const std::string& path) {
    MeshDeclarations d;
    CHECK(read_mesh_declarations(path, d));
    return d.reflect;
  };
  // A glTF's factor under the reflection's end with no map; a map, or a factor of 1, is not the
  // file's to say; a two-sided leaf's foliage byte keeps it out of the surface class.
  const auto gltf = [](const char* rough, const char* more) {
    return uv_triangle_gltf(
        std::string(R"({"pbrMetallicRoughness":{"roughnessFactor":)") + rough + more + "}}", "");
  };
  CHECK(reflects(write("smooth.gltf", gltf("0.05", ""))));
  CHECK(reflects(write("smooth.glb", glb_bytes(gltf("0.05", "")))));
  CHECK_FALSE(
      reflects(write("mapped.gltf", gltf("0.05", R"(,"metallicRoughnessTexture":{"index":0})"))));
  CHECK_FALSE(reflects(write("rough.gltf", gltf("1", ""))));
  CHECK_FALSE(reflects(write("plain.gltf", triangle_gltf("{}"))));
  CHECK_FALSE(reflects(write("leaf.gltf", triangle_gltf(leaf_material("0.4")))));
  // A container's records the same way: a factor alone, a one-based map slot, a leaf's alpha word.
  geometry::ClusterFileMaterial pane;
  pane.roughness = 0.05f;
  CHECK(reflects(write("smooth.clusters", material_container(pane))));
  geometry::ClusterFileMaterial mapped = pane;
  mapped.metallic_roughness_image = geometry::encode_optional_image(0);
  CHECK_FALSE(reflects(write("mapped.clusters", material_container(mapped))));
  geometry::ClusterFileMaterial leaf = pane;
  leaf.alpha = geometry::alpha_word_with_foliage(
      geometry::encode_alpha_word(assets::k_alpha_opaque, true, 0.5f), 0.8f, 0.0f);
  CHECK_FALSE(reflects(write("leaf.clusters", material_container(leaf))));
  CHECK_FALSE(
      reflects(write("bark.clusters", material_container(geometry::ClusterFileMaterial{}))));
  // A water body's mesh is the water class at the load, however smooth its factor: the worker is
  // told so with the file, and leaves what it says of reflection out.
  {
    SceneDesc lake = hills();
    lake.meshes.push_back(tmp.file("smooth.clusters"));
    lake.mesh_info.resize(lake.meshes.size());
    lake.mesh_info.back().water.emplace();
    const Vector<MeshFileToRead> files = mesh_files_to_read(lake);
    REQUIRE(files.size() == 1);
    CHECK(files[0].water);
  }

  // The load's half: the first mesh one of whose rows may reflect, under its root.
  const std::string mesh =
      write("pane.gltf", uv_triangle_gltf(map_smooth_material(), k_map_images));
  SceneData data;
  data.sources.resize(2);
  data.sources[0].path = write("plain-first.gltf", triangle_gltf("{}"));
  data.sources[1].path = mesh;
  Vector<gfx::ResolveMaterial> table(2);
  table[1].albedo.w = 1.0f;
  gfx::set_may_reflect(table[1], 15.0f / 255.0f);  // the factor of 1 times the map's least
  REQUIRE(gfx::material_reflects(table[1]));
  const Vector<u32> base{0u, 1u};
  const Vector<u8> marks{1u, 1u};
  const auto record_under = [&](const std::string& root) {
    for (SourceMesh& source : data.sources)
      source.texture_ddc = root;
    record_reflecting_mesh(data, base, table, marks);
    std::string bytes;
    (void)io::read_file(reflect_record_path(root, mesh), bytes);
    return bytes;
  };
  // No derived-data root: nothing written (an empty root would be a path under the working
  // directory), and nothing to read.
  const u64 writes = reflect_record_writes();
  record_reflecting_mesh(data, base, table, marks);
  CHECK(reflect_record_writes() == writes);
  CHECK_FALSE(io::exists(reflect_record_path("", mesh)));
  const std::string first = record_under(tmp.file("ddc-a"));
  CHECK(first.starts_with("engine.early.reflect/1\n"));
  CHECK(reflect_record_writes() == writes + 1);
  CHECK_FALSE(io::exists(reflect_record_path(tmp.file("ddc-a"), data.sources[0].path)));
  // Two writers of one mesh write the same bytes, and a second write under one root is not made:
  // the record already holds them.
  CHECK(record_under(tmp.file("ddc-b")) == first);
  CHECK(reflect_record_writes() == writes + 2);
  CHECK(record_under(tmp.file("ddc-a")) == first);
  CHECK(reflect_record_writes() == writes + 2);
  {
    INFO("a recipe handed by its path's end is passed over for a mesh the worker can confirm");
    SceneData handed;
    handed.sources.resize(3);
    handed.sources[0].path = "trees/0.flora.json";
    handed.sources[0].handed = true;  // by its end: no identity the worker could form
    handed.sources[1].path = data.sources[0].path;
    handed.sources[2].path = mesh;
    const std::string root = tmp.file("ddc-handed");
    for (SourceMesh& source : handed.sources)
      source.texture_ddc = root;
    Vector<gfx::ResolveMaterial> rows(3);
    rows[0] = rows[2] = table[1];
    const Vector<u32> bases{0u, 1u, 2u};
    const Vector<u8> all{1u, 1u, 1u};
    record_reflecting_mesh(handed, bases, rows, all);
    CHECK_FALSE(io::exists(reflect_record_path(root, "trees/0.flora.json")));
    std::string bytes;
    CHECK(io::read_file(reflect_record_path(root, mesh), bytes) == io::Status::Ok);
    CHECK(bytes == first);
  }
  {
    // The worker's reads, counted off any device: a water body's file says nothing of reflection,
    // neither by its factor nor through a record that names it; the same files as surfaces do.
    const std::string root = tmp.file("ddc-water");
    const std::string mapped_pane = tmp.file("mapped.clusters");  // a map: the record's to say
    SceneData lake;
    lake.sources.resize(1);
    lake.sources[0].path = mapped_pane;
    lake.sources[0].texture_ddc = root;
    const Vector<u32> one{0u};
    const Vector<u8> marked{1u};
    Vector<gfx::ResolveMaterial> row(1, table[1]);
    record_reflecting_mesh(lake, one, row, marked);
    REQUIRE(io::exists(reflect_record_path(root, mapped_pane)));
    ReflectRecords records;
    records.cache = true;
    records.ddc = root;
    const auto files_of = [&](bool water) {
      Vector<MeshFileToRead> files(3);
      files[0].path = tmp.file("smooth.clusters");  // a factor alone under the end
      files[1].path = mapped_pane;                  // named by the record
      files[2].path = tmp.file("rough.gltf");
      files[0].water = files[1].water = water;
      return files;
    };
    const u64 reads = reflect_record_reads();
    const DeclarationReads water = read_declarations(files_of(true), records, {}, false);
    CHECK_FALSE(water.declared.reflect);
    CHECK(water.reflect_record.empty());
    CHECK(water.reflect_from.empty());
    CHECK(water.opened == 3);
    CHECK(water.listed == 1);
    CHECK(reflect_record_reads() == reads);  // the water's record is never read
    // The same files as surfaces: the factor says it first, and no record is read.
    const DeclarationReads surfaces = read_declarations(files_of(false), records, {}, false);
    CHECK(surfaces.declared.reflect);
    CHECK(surfaces.reflect_from == tmp.file("smooth.clusters"));
    CHECK(surfaces.reflect_record.empty());
    // The mapped pane alone as a surface: its record says it, and is the one named.
    Vector<MeshFileToRead> pane_only(1);
    pane_only[0].path = mapped_pane;
    const DeclarationReads recorded = read_declarations(pane_only, records, {}, false);
    CHECK(recorded.declared.reflect);
    CHECK(recorded.reflect_record == reflect_record_path(root, mapped_pane));
    CHECK(reflect_record_reads() == reads + 1);
  }
  // Its identity is the file's bytes: the same file, the same identity; another, another.
  u64 identity = 0;
  u64 again = 0;
  REQUIRE(mesh_file_identity(mesh, identity));
  REQUIRE(mesh_file_identity(mesh, again));
  CHECK(identity == again);
  u64 other = 0;
  REQUIRE(mesh_file_identity(data.sources[0].path, other));
  CHECK(other != identity);
  CHECK_FALSE(mesh_file_identity(tmp.file("absent.gltf"), other));
  // A mesh none of whose rows may reflect records nothing.
  table[1] = gfx::ResolveMaterial{};
  const std::string none = tmp.file("ddc-none");
  for (SourceMesh& source : data.sources)
    source.texture_ddc = none;
  record_reflecting_mesh(data, base, table, marks);
  CHECK_FALSE(io::exists(reflect_record_path(none, mesh)));
}

// R263: a scene whose only smooth surface is a map's compiles the resolve twice on its first load
// (the map's least is the load's to find), writes the record, and takes its early pipeline on the
// second; a factor alone is predicted on the first; a scene with none reads no record.
TEST_CASE("renderer: a map's reflection is predicted from the record of the load before") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const auto scene_of = [&gpu](const std::string& mesh) {
    SceneDesc desc;
    desc.meshes.push_back(mesh);
    desc.ddc = gpu.tmp.file("ddc");
    desc.cache = true;
    desc.materials = gpu.tmp.file("no-pack");
    return desc;
  };
  const std::string dir = gpu.tmp.file("pane");
  REQUIRE(io::make_directories(dir) == io::Status::Ok);
  REQUIRE(write_map(dir + "/mr.png", 15));
  const std::string pane = dir + "/pane.gltf";
  REQUIRE(io::write_file(pane, uv_triangle_gltf(map_smooth_material(), k_map_images)) ==
          io::Status::Ok);
  {
    INFO("the first load: the map's least is the load's, so the early guess is the plain one");
    const LoadOutcome first = load_once(gpu.device, scene_of(pane));
    CHECK(first.reflective);
    CHECK_FALSE(first.stats.key.reflect);
    CHECK_FALSE(first.stats.taken);
    CHECK(first.stats.mismatched == 1);
    CHECK(first.early_compiles == 1);
    CHECK(first.at_creation == 1);
    CHECK(first.record_reads == 0);
    CHECK(io::exists(reflect_record_path(gpu.tmp.file("ddc"), pane)));
  }
  {
    INFO("the second load: the record names the pane, and the early pipeline is the one drawn");
    const LoadOutcome second = load_once(gpu.device, scene_of(pane));
    CHECK(second.reflective);
    CHECK(second.stats.key.reflect);
    CHECK(second.stats.taken);
    CHECK(second.stats.mismatched == 0);
    CHECK_MESSAGE(second.stats.reason.empty(), second.stats.reason);
    CHECK(second.early_compiles == 1);
    CHECK(second.at_creation == 0);
    CHECK(second.record_reads == 1);
  }
  {
    INFO("the pane's file changed: its record is not taken, and the next load records it again");
    std::string bytes;
    REQUIRE(io::read_file(pane, bytes) == io::Status::Ok);
    REQUIRE(io::write_file(pane, bytes + "\n") == io::Status::Ok);
    const LoadOutcome changed = load_once(gpu.device, scene_of(pane));
    CHECK(changed.reflective);
    CHECK_FALSE(changed.stats.key.reflect);
    CHECK(changed.stats.mismatched == 1);
    CHECK(changed.record_reads == 1);
    const LoadOutcome after = load_once(gpu.device, scene_of(pane));
    CHECK(after.stats.taken);
    CHECK(after.stats.key.reflect);
  }
  {
    INFO("a factor alone, on the first load, with no record read");
    const std::string smooth = gpu.tmp.file("smooth.gltf");
    REQUIRE(io::write_file(smooth,
                           uv_triangle_gltf(R"({"pbrMetallicRoughness":{"roughnessFactor":0.05}})",
                                            "")) == io::Status::Ok);
    const LoadOutcome first = load_once(gpu.device, scene_of(smooth));
    CHECK(first.reflective);
    CHECK(first.stats.key.reflect);
    CHECK(first.stats.taken);
    CHECK(first.stats.mismatched == 0);
    CHECK(first.early_compiles == 1);
    CHECK(first.at_creation == 0);
    CHECK(first.record_reads == 0);
  }
  {
    INFO("a scene with none: no record read, the plain resolve compiled once");
    const std::string rough_dir = gpu.tmp.file("rough");
    REQUIRE(io::make_directories(rough_dir) == io::Status::Ok);
    REQUIRE(write_map(rough_dir + "/mr.png", 204));
    // Not the pane's bytes: since F27 a cache hit reads its images beside its own glTF, so a copy
    // would sample its own map; the bytes differ only to keep the pane's record apart.
    const std::string rough = rough_dir + "/rough.gltf";
    REQUIRE(io::write_file(rough, uv_triangle_gltf(map_smooth_material(), k_map_images) + "\n\n") ==
            io::Status::Ok);
    for (u32 load = 0; load < 2; ++load) {
      CAPTURE(load);
      const LoadOutcome plain = load_once(gpu.device, scene_of(rough));
      CHECK_FALSE(plain.reflective);
      CHECK_FALSE(plain.stats.key.reflect);
      CHECK(plain.stats.taken);
      CHECK(plain.early_compiles == 1);
      CHECK(plain.at_creation == 0);
      CHECK(plain.record_reads == 0);
    }
    CHECK_FALSE(io::exists(reflect_record_path(gpu.tmp.file("ddc"), rough)));
  }
}

// R263: a record goes wrong when an input its identity does not cover changes (here the map a
// glTF names by path, repainted rough under the same JSON). The load it misleads compiles twice and
// removes it; the load after guesses from the file again and is right. Held by counts.
TEST_CASE("renderer: a reflect record a repainted map made wrong misleads one load") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const std::string ddc = gpu.tmp.file("ddc");
  SceneDesc desc;
  const std::string dir = gpu.tmp.file("pane");
  REQUIRE(io::make_directories(dir) == io::Status::Ok);
  REQUIRE(write_map(dir + "/mr.png", 15));
  const std::string pane = dir + "/pane.gltf";
  REQUIRE(io::write_file(pane, uv_triangle_gltf(map_smooth_material(), k_map_images)) ==
          io::Status::Ok);
  desc.meshes.push_back(pane);
  desc.ddc = ddc;
  desc.cache = true;
  desc.materials = gpu.tmp.file("no-pack");
  const std::string record = reflect_record_path(ddc, pane);
  {
    INFO("the smooth map's load writes the record");
    const LoadOutcome smooth = load_once(gpu.device, desc);
    CHECK(smooth.reflective);
    CHECK(io::exists(record));
  }
  REQUIRE(write_map(dir + "/mr.png", 204));  // the same JSON; the map now rough
  {
    INFO("the load the record misleads: one mismatch, the resolve made again, the record gone");
    const LoadOutcome misled = load_once(gpu.device, desc);
    CHECK_FALSE(misled.reflective);
    CHECK(misled.stats.key.reflect);
    CHECK(misled.stats.reflect_record == record);
    CHECK_FALSE(misled.stats.taken);
    CHECK(misled.stats.mismatched == 1);
    CHECK(misled.early_compiles == 1);
    CHECK(misled.at_creation == 1);
    CHECK(misled.record_reads == 1);
    CHECK_FALSE(io::exists(record));
  }
  {
    INFO("the load after: no record, the plain guess, taken");
    const LoadOutcome after = load_once(gpu.device, desc);
    CHECK_FALSE(after.reflective);
    CHECK_FALSE(after.stats.key.reflect);
    CHECK(after.stats.reflect_record.empty());
    CHECK(after.stats.taken);
    CHECK(after.stats.mismatched == 0);
    CHECK(after.early_compiles == 1);
    CHECK(after.at_creation == 0);
    CHECK(after.record_reads == 0);
    CHECK_FALSE(io::exists(record));
  }
}

// ---- G237 and R267: the blades' switch, and the stochastic module both ways round ---------------

namespace {

// G237: a container of two sections, what generated it (generator "flora", kind `kind`, no
// parameters) and one material record: what the worker reads of a cooked sward, and nothing else.
std::string generated_container(const char* kind, const geometry::ClusterFileMaterial& record) {
  const std::string text = std::string("flora") + '\0' + kind + '\0' + '\0';
  geometry::ClusterFileHeader header;
  header.section_count = 2;
  geometry::ClusterFileSection sections[2];
  const u64 table = sizeof(header) + sizeof(sections);
  sections[0].kind = static_cast<u32>(geometry::ClusterSection::Generator);
  sections[0].element_size = 1;
  sections[0].element_count = text.size();
  sections[0].offset = (table + 15) / 16 * 16;
  sections[1].kind = static_cast<u32>(geometry::ClusterSection::Materials);
  sections[1].element_size = sizeof(record);
  sections[1].element_count = 1;
  sections[1].offset = (sections[0].offset + text.size() + 15) / 16 * 16;
  std::string out(static_cast<usize>(sections[1].offset + sizeof(record)), '\0');
  header.total_bytes = out.size();
  std::memcpy(out.data(), &header, sizeof(header));
  std::memcpy(out.data() + sizeof(header), sections, sizeof(sections));
  std::memcpy(out.data() + sections[0].offset, text.data(), text.size());
  std::memcpy(out.data() + sections[1].offset, &record, sizeof(record));
  return out;
}

// A tunable set for a scope, and given back after it.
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

// R267: a pack of one role, sampled stochastically (the generated pack's `rock/granite`), its one
// map a 2 x 2 image; R396 names another role in a directory of its own (`dir`), since a pack is
// read once a directory.
std::string stochastic_pack(const test::TempDir& tmp, const std::string& role = "rock/granite",
                            const char* dir_name = "pack") {
  const std::string dir = tmp.file(dir_name);
  REQUIRE(io::make_directories(dir + "/" + role) == io::Status::Ok);
  Vector<u8> png;
  const Vector<u8> pixels(16, u8{128});
  REQUIRE(image::encode_png(2, 2, 4, pixels, png));
  const std::string image = role + "/base_color.png";
  REQUIRE(io::write_file(dir + "/" + image, std::string(reinterpret_cast<const char*>(png.data()),
                                                        png.size())) == io::Status::Ok);
  const std::string map = R"({"file":")" + image + R"("})";
  REQUIRE(io::write_file(dir + "/pack.json",
                         R"({"format":"engine.materials.pack/1","name":"t","version":"1",)"
                         R"("roles":{")" +
                             role +
                             R"(":{"tile_m":1,"sampling":"stochastic",)"
                             R"("normal_convention":"opengl","maps":{"base_color":)" +
                             map + R"(,"normal":)" + map + R"(,"roughness":)" + map +
                             R"(,"metallic":)" + map + R"(,"height":)" + map + "}}}}") ==
          io::Status::Ok);
  return dir;
}

// R590: a switch the resolve's choice reads when it is asked, at two values, over content that
// makes the choice read it; the facts of the two are the same.
struct ConstantRow {
  const char* tunable;
  const char* before;
  const char* after;
  u32 id;  // the constant that is another
  bool water;
  bool reflect;
  bool shadows;
};
constexpr ConstantRow k_constant_rows[] = {
    // Held by one of the two alone.
    {"renderer.ambient.highlight", "off", "along_lobe", gfx::k_spec_highlight_occlusion, false,
     false, false},
    {"renderer.sward.card_law", "false", "true", gfx::k_spec_sward_card_law, false, false, false},
    {"renderer.water.refract_objects", "true", "false", gfx::k_spec_water_refract_objects, true,
     false, true},
    {"renderer.reflect.cut_m", "0", "40", gfx::k_spec_reflect_cut, false, true, true},
    // Held by both, with two values.
    {"renderer.ambient.highlight", "along_lobe", "horizon", gfx::k_spec_highlight_occlusion, false,
     false, false},
    {"renderer.water.march_steps", "16", "24", gfx::k_spec_water_march, true, false, false}};

}  // namespace

// R590: the key the early compile and the renderer's creation share holds every constant the
// pipeline is given, so a switch changed between the two is another key and the pipeline made under
// the old one is not handed over. No device: the keys are filled here, from the choice both sides
// ask, so this holds the choice and the comparison and stays green with both sides' fill taken out.
// That each side does fill its key is the next case's alone, which needs a device.
TEST_CASE("renderer: the early compile's key holds every constant its pipeline is given") {
  for (const ConstantRow& row : k_constant_rows) {
    CAPTURE(std::string(row.tunable));  // as text: a bare `const char*` prints its address
    CAPTURE(std::string(row.after));
    ScenePipelineFacts facts;
    facts.water = row.water;
    facts.reflect = row.reflect;
    const ScopedTunable before(row.tunable, row.before);
    const ResolvePipelineChoice early = resolve_pipeline_choice(facts, row.shadows, 0u);
    const ResolvePipelineChoice again = resolve_pipeline_choice(facts, row.shadows, 0u);
    const ScopedTunable after(row.tunable, row.after);
    const ResolvePipelineChoice asked = resolve_pipeline_choice(facts, row.shadows, 0u);
    // The premise: one module, so nothing the key held before says the two are not one pipeline.
    REQUIRE(std::string(early.module) == asked.module);

    ResolveKey started;
    started.module = early.module;
    started.constants = early.specialization;
    ResolveKey same = started;
    same.constants = again.specialization;
    CHECK(started == same);
    CHECK(differing_constants(started.constants, same.constants).empty());
    ResolveKey other = started;
    other.constants = asked.specialization;
    CHECK_FALSE(started == other);
    // Named by its id, from either side, and nothing else is.
    const std::string named = "constant " + std::to_string(row.id);
    CHECK(differing_constants(started.constants, other.constants) == named);
    CHECK(differing_constants(other.constants, started.constants) == named);
  }
}

// R590, on a device: the switch changed after the worker made its choice. The renderer makes its
// own pipeline, the line says which constant it was, and the picture is the one a renderer with no
// early compile draws. Red with the key's constants left out on both sides, by the count, the
// reason and the compiles: whether this scene's picture shows the switch is not asked.
TEST_CASE("renderer: a switch changed after the early compile's choice is another pipeline") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  EarlyPipelines early;
  std::string error;
  REQUIRE_MESSAGE(early.start(gpu.device, named_variant(gpu.device), std::string(), &error), error);
  // The choice is made once the worker's reads are done: only then is the switch moved.
  REQUIRE(early.stats_after_reads().read);
  const ScopedTunable highlight("renderer.ambient.highlight", "along_lobe");

  Rig rig;
  REQUIRE_MESSAGE(rig.load(gpu.device), rig.error);
  CapturedFrame drawn;
  REQUIRE_MESSAGE(rig.render(gpu.device, &early, drawn), rig.error);
  const std::string module = early.stats().key.module;
  early.destroy();  // the untaken compile run to its end, before it is counted
  const EarlyPipelines::Stats stats = early.stats();
  CHECK_FALSE(stats.taken);
  CHECK(stats.mismatched == 1);
  CHECK_MESSAGE(stats.reason.find("differs in constant 458") != std::string::npos, stats.reason);
  const Compiles compiles = resolve_compiles(gpu.device, module);
  CHECK(compiles.early == 1);
  CHECK(compiles.at_creation == 1);

  CapturedFrame alone;
  REQUIRE_MESSAGE(rig.render(gpu.device, nullptr, alone), rig.error);
  REQUIRE_FALSE(alone.color.empty());
  REQUIRE(alone.color.size() == drawn.color.size());
  CHECK(std::memcmp(alone.color.data(), drawn.color.data(), alone.color.size()) == 0);
}

// G237: a sward's blades are foliage to the early compile exactly when the load makes them so — the
// switch on, a two-sided material that declares no optics, in a container its generator section
// names a sward — and the kind is read only with the switch on.
TEST_CASE("renderer: a sward's blades are the early compile's foliage when they transmit") {
  const test::TempDir tmp{"renderer_early_blades"};
  geometry::ClusterFileMaterial blade;
  blade.alpha = geometry::encode_alpha_word(assets::k_alpha_opaque, true, 0.5f);
  geometry::ClusterFileMaterial sheet = blade;
  sheet.alpha = geometry::encode_alpha_word(assets::k_alpha_opaque, false, 0.5f);
  const std::string sward = tmp.file("patch.clusters");
  const std::string tuft = tmp.file("tuft.clusters");
  const std::string one_sided = tmp.file("one-sided.clusters");
  REQUIRE(io::write_file(sward, generated_container("sward", blade)) == io::Status::Ok);
  REQUIRE(io::write_file(tuft, generated_container("tuft", blade)) == io::Status::Ok);
  REQUIRE(io::write_file(one_sided, generated_container("sward", sheet)) == io::Status::Ok);
  const auto blades_foliage = [](const std::string& path, bool on, u64& reads) {
    MeshDeclarations d;
    const u64 before = mesh_declaration_byte_reads();
    CHECK(read_mesh_declarations(path, d, {}, {}, on));
    reads = mesh_declaration_byte_reads() - before;
    return d.foliage;
  };
  u64 off_reads = 0;
  u64 on_reads = 0;
  CHECK_FALSE(blades_foliage(sward, false, off_reads));
  CHECK(blades_foliage(sward, true, on_reads));
  CHECK(on_reads == off_reads + 1);  // the generator section, with the switch on alone
  CHECK_FALSE(blades_foliage(tuft, true, on_reads));
  CHECK_FALSE(blades_foliage(one_sided, true, on_reads));
  // The load's rule and the worker's are the one function.
  CHECK(geometry::flora_blade_transmission("sward", true, 0.0f, 0.0f) ==
        geometry::k_grass_blade_transmission);
  CHECK(geometry::flora_blade_transmission("sward", true, 0.3f, 0.0f) == 0.3f);
  CHECK(geometry::flora_blade_transmission("sward", false, 0.0f, 0.0f) == 0.0f);
  CHECK(geometry::flora_blade_transmission("broadleaf", true, 0.0f, 0.0f) == 0.0f);
  // Through the worker's one pass, with the switch as the worker is handed it.
  Vector<MeshFileToRead> files(1);
  files[0].path = sward;
  CHECK_FALSE(read_declarations(files, ReflectRecords{}, {}, false, false).declared.foliage);
  CHECK(read_declarations(files, ReflectRecords{}, {}, false, true).declared.foliage);
}

// A generator registered by the case alone that declares no roles (`takes_role` null), as the
// rocks' does: its files may take any role of the pack (R396). Never built from.
namespace {
bool no_roles_hash(std::span<const u8>, u64& out, std::string&) {
  out = 0;
  return true;
}
bool no_roles_build(std::span<const u8>, const assets::MeshGeneratorInputs&,
                    const geometry::ClusterLodOptions&, u32, geometry::ClusterFileData&,
                    std::string& error) {
  error = "the case's generator builds nothing";
  return false;
}
const assets::MeshGeneratorDesc k_no_roles{
    .name = "r396noroles", .source_hash = no_roles_hash, .build = no_roles_build};
}  // namespace

// R267, the meadow's way round: a world's placement of built containers (the meadow's sward
// families) generates nothing, so the pack's stochastic role is not guessed to reach it; a
// placement whose tiles hand meshes still is, and so is a generator's file whose generator does
// not say which roles its files take (an unknown one, the rocks'). Since R396 a generator that
// says (flora's `<species>/<part>`) is reached by those roles alone.
TEST_CASE("renderer: the stochastic guess reaches generated meshes and not placed containers") {
  const test::TempDir tmp{"renderer_early_r267"};
  const std::string pack = stochastic_pack(tmp);
  REQUIRE(materials::pack_at(pack) != nullptr);
  ResolvedSettings resolved;
  SceneDesc placed = hills();
  placed.materials = pack;
  placed.meshes.push_back(tmp.file("d100-v0/patch.clusters"));
  StreamedPlacements entry;
  entry.generator = "sward";
  entry.meshes.push_back(1);
  placed.streamed.push_back(entry);
  CHECK_FALSE(predict_resolve_variant(placed, resolved, gfx::Format::R8G8B8A8Unorm).stochastic);
  SceneDesc tiled = placed;
  tiled.streamed[0].tile_meshes = true;
  CHECK(predict_resolve_variant(tiled, resolved, gfx::Format::R8G8B8A8Unorm).stochastic);
  // A recipe of a generator this build does not carry: its roles are unknown, so it may take any.
  SceneDesc handed = placed;
  handed.recipes.push_back(MeshRecipe{"rocks/0.unknown.json", "{}"});
  CHECK(predict_resolve_variant(handed, resolved, gfx::Format::R8G8B8A8Unorm).stochastic);
  // A generator this build carries that declares no roles (the rocks'): any, the guess as it was.
  REQUIRE(assets::MeshGeneratorRegistry::global().add(k_no_roles));
  SceneDesc silent = placed;
  silent.recipes.push_back(MeshRecipe{"rocks/0.r396noroles.json", "{}"});
  CHECK(predict_resolve_variant(silent, resolved, gfx::Format::R8G8B8A8Unorm).stochastic);
  SceneDesc silent_named = hills();
  silent_named.materials = pack;
  silent_named.meshes.push_back(tmp.file("boulder.r396noroles.json"));
  CHECK(predict_resolve_variant(silent_named, resolved, gfx::Format::R8G8B8A8Unorm).stochastic);
#if ENGINE_RENDERER_TESTS_FLORA
  // R396: a flora file, named or handed, takes `<species>/<part>` roles alone
  // (`MeshGeneratorDesc::takes_role`), so the pack's rock never reaches it (wind-street's oaks)...
  SceneDesc named = hills();
  named.materials = pack;
  named.meshes.push_back(tmp.file("oak.flora.json"));
  CHECK_FALSE(predict_resolve_variant(named, resolved, gfx::Format::R8G8B8A8Unorm).stochastic);
  SceneDesc tree = placed;
  tree.recipes.push_back(MeshRecipe{"trees/0.flora.json", "{}"});
  CHECK_FALSE(predict_resolve_variant(tree, resolved, gfx::Format::R8G8B8A8Unorm).stochastic);
  // ...and a pack whose stochastic role is a tree's part reaches both.
  const std::string bark = stochastic_pack(tmp, "broadleaf/bark", "bark-pack");
  REQUIRE(materials::pack_at(bark) != nullptr);
  named.materials = bark;
  CHECK(predict_resolve_variant(named, resolved, gfx::Format::R8G8B8A8Unorm).stochastic);
  tree.materials = bark;
  CHECK(predict_resolve_variant(tree, resolved, gfx::Format::R8G8B8A8Unorm).stochastic);
#endif
}

#if ENGINE_RENDERER_TESTS_FLORA
// R267, ground-by-place's way round: an oak said foliage, so the worker passed the boulder's
// generator file over, and with it the scene's `sampling: Stochastic` over the boulder's material:
// a file the scene's entry samples or projects is never passed over.
TEST_CASE("renderer: a generator's file the scene samples is read after foliage is known") {
  const std::string spruce =
      test::data_path(ENGINE_SOURCE_DIR "/content/flora/spruce-tall.flora.json",
                      "content/flora/spruce-tall.flora.json");
  const std::string fescue = test::data_path(ENGINE_SOURCE_DIR "/content/flora/fescue.flora.json",
                                             "content/flora/fescue.flora.json");
  Vector<MeshFileToRead> files(2);
  files[0].path = spruce;
  files[1].path = fescue;
  files[1].sampling.push_back(SceneMeshInfo::MaterialSampling{-1, true});
  const DeclarationReads reads = read_declarations(files, ReflectRecords{}, {}, false);
  CHECK(reads.declared.foliage);
  CHECK(reads.declared.stochastic);
  CHECK(reads.opened == 2);
  // The same file with no word of the scene's over it is passed over once foliage is known.
  files[1].sampling.clear();
  const DeclarationReads passed = read_declarations(files, ReflectRecords{}, {}, false);
  CHECK_FALSE(passed.declared.stochastic);
  CHECK(passed.opened == 1);
}
#endif

// R267: a wrong guess's line names the fact the module differed in, not only the module.
TEST_CASE("renderer: an early compile of the wrong module names the fact that differed") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  ResolveVariant variant = named_variant(gpu.device);
  REQUIRE_FALSE(variant.stochastic);
  variant.stochastic = true;  // the guess the meadow's worker made: the stochastic module
  EarlyPipelines early;
  std::string error;
  REQUIRE_MESSAGE(early.start(gpu.device, variant, std::string(), &error), error);
  Rig rig;
  REQUIRE_MESSAGE(rig.load(gpu.device), rig.error);
  CapturedFrame made;
  REQUIRE_MESSAGE(rig.render(gpu.device, &early, made), rig.error);
  const EarlyPipelines::Stats stats = early.stats();
  CHECK(stats.mismatched == 1);
  CHECK_FALSE(stats.taken);
  CHECK_MESSAGE(stats.reason.find("differs in module, stochastic") != std::string::npos,
                stats.reason);
  CHECK(stats.reason.find("water") == std::string::npos);
}

#if ENGINE_RENDERER_TESTS_FLORA
// G237 through the hosts' path: the container a sward's load wrote, loaded with the switch off and
// on — the early compile taken with no mismatch and the resolve compiled once both times, the
// switch on making the scene's foliage.
TEST_CASE("renderer: a sward's scene compiles the variant its blades draw, once") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const std::string recipe = gpu.tmp.file("patch.flora.json");
  REQUIRE(io::write_file(
              recipe,
              R"({"species":"sward","sward":{"species":"perennial_ryegrass","blades_m2":192,)"
              R"("density":0.5,"tillers_per_clump":4,"leaves_per_tiller":3,"clumpiness":0.6,)"
              R"("seed":8801,"triangle_budget":2400,"card_px":32}})") == io::Status::Ok);
  SceneDesc desc;
  desc.meshes.push_back(recipe);
  desc.ddc = gpu.tmp.file("ddc");
  desc.cache = true;
  desc.materials = gpu.tmp.file("no-pack");
  SceneData built;
  std::string error;
  REQUIRE_MESSAGE(load_scene(desc, built, error), error);
  REQUIRE(built.sources.size() == 1);
  REQUIRE_FALSE(built.sources[0].container.empty());
  SceneDesc cooked = desc;
  cooked.meshes[0] = built.sources[0].container;
  {
    INFO("the switch off: the blades as sheets, the plain variant");
    loads_with_one_compile(gpu.device, cooked, false);
  }
  {
    INFO("the switch on: the blades transmit, the foliage variant");
    const ScopedTunable on{"renderer.sward.transmission", "true"};
    loads_with_one_compile(gpu.device, cooked, true);
  }
}
#endif

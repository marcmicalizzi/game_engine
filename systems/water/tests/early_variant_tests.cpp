// The water module the early compile starts is the one the load draws (roadmap R396; renderer.md,
// "The resolve compiles from the scene file"). On wind-street the early compile used to read its
// oaks as reaching the pack's stochastic roles (a rock's, a plaster's) and start
// `visibility_resolve_rt_water_stochastic`, about 106 s of cold compile, while the load drew
// `visibility_resolve_rt_water`. A flora file now reaches only the roles its generator declares
// (`MeshGeneratorDesc::takes_role`). Held here: wind-street's prediction is the plain module and
// the stochastic one when the scene's own word asks for it, off any device; and on a device a small
// scene with a pool, a tree and a plane loads with its early pipeline taken and compiled once, the
// plain water module and then, with the scene's `Mesh.sampling` asking, the stochastic one. Here
// and not in the renderer's tests because the scenes have water, which is this capability's; built
// only where the flora capability is, whose generator the scenes name, and wind-street's case only
// where the dunes, the sky and the wind field its scene names are as well (T508).
#include <domain/gfx/device.h>
#include <domain/gfx/pipeline_batch.h>
#include <domain/materials/materials.h>
#include <foundation/image/png.h>
#include <foundation/io/vfs.h>
#include <systems/renderer/early_pipelines.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_pipeline_list.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_device.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <cstring>
#include <string>

using namespace engine;
using namespace engine::renderer;

namespace {

// A pack of one role sampled stochastically, the generated pack's `rock/granite`: what a checkout's
// generated sets hold beside every tree role (the plasters too), its five maps one 2 x 2 image.
std::string rock_pack(const test::TempDir& tmp) {
  const std::string dir = tmp.file("pack");
  REQUIRE(io::make_directories(dir + "/rock/granite") == io::Status::Ok);
  Vector<u8> png;
  const Vector<u8> pixels(16, u8{128});
  REQUIRE(image::encode_png(2, 2, 4, pixels, png));
  REQUIRE(io::write_file(dir + "/rock/granite/base_color.png",
                         std::string(reinterpret_cast<const char*>(png.data()), png.size())) ==
          io::Status::Ok);
  const std::string map = R"({"file":"rock/granite/base_color.png"})";
  REQUIRE(io::write_file(dir + "/pack.json",
                         R"({"format":"engine.materials.pack/1","name":"t","version":"1",)"
                         R"("roles":{"rock/granite":{"tile_m":1,"sampling":"stochastic",)"
                         R"("normal_convention":"opengl","maps":{"base_color":)" +
                             map + R"(,"normal":)" + map + R"(,"roughness":)" + map +
                             R"(,"metallic":)" + map + R"(,"height":)" + map + "}}}}") ==
          io::Status::Ok);
  REQUIRE(materials::pack_at(dir) != nullptr);
  return dir;
}

// A plane of half-width 4 facing +y, its one material's base colour `image.png` beside it (16 x
// 16, a ramp): what the load can sample stochastically once its texture is built.
void write_plane(const std::string& dir) {
  REQUIRE(io::make_directories(dir) == io::Status::Ok);
  Vector<u8> rgba(16 * 16 * 4);
  for (u32 i = 0; i < rgba.size(); ++i)
    rgba[i] = static_cast<u8>((i * 37u) & 0xffu);
  Vector<u8> png;
  REQUIRE(image::encode_png(16, 16, 4, rgba, png));
  REQUIRE(io::write_file(dir + "/image.png", std::string(reinterpret_cast<const char*>(png.data()),
                                                         png.size())) == io::Status::Ok);
  // Positions, normals, UVs and six u16 indices: 48 + 48 + 32 + 12 bytes, base64 below.
  const f32 positions[12] = {-4, 0, -4, 4, 0, -4, 4, 0, 4, -4, 0, 4};
  const f32 normals[12] = {0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0};
  const f32 uvs[8] = {0, 0, 4, 0, 4, 4, 0, 4};
  const u16 indices[6] = {0, 2, 1, 0, 3, 2};
  std::string bin;
  bin.append(reinterpret_cast<const char*>(positions), sizeof(positions));
  bin.append(reinterpret_cast<const char*>(normals), sizeof(normals));
  bin.append(reinterpret_cast<const char*>(uvs), sizeof(uvs));
  bin.append(reinterpret_cast<const char*>(indices), sizeof(indices));
  REQUIRE(io::write_file(dir + "/plane.bin", bin) == io::Status::Ok);
  const std::string json =
      R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)"
      R"("meshes":[{"primitives":[{"attributes":{"POSITION":0,"NORMAL":1,"TEXCOORD_0":2},)"
      R"("indices":3,"material":0}]}],"materials":[{"pbrMetallicRoughness":{)"
      R"("baseColorTexture":{"index":0},"metallicFactor":0,"roughnessFactor":1}}],)"
      R"("textures":[{"source":0}],"images":[{"uri":"image.png"}],"accessors":[)"
      R"({"bufferView":0,"componentType":5126,"count":4,"type":"VEC3","min":[-4,0,-4],)"
      R"("max":[4,0,4]},{"bufferView":1,"componentType":5126,"count":4,"type":"VEC3"},)"
      R"({"bufferView":2,"componentType":5126,"count":4,"type":"VEC2"},)"
      R"({"bufferView":3,"componentType":5123,"count":6,"type":"SCALAR"}],"bufferViews":[)"
      R"({"buffer":0,"byteOffset":0,"byteLength":48},{"buffer":0,"byteOffset":48,"byteLength":48},)"
      R"({"buffer":0,"byteOffset":96,"byteLength":32},{"buffer":0,"byteOffset":128,"byteLength":12}],)"
      R"("buffers":[{"uri":"plane.bin","byteLength":140}]})";
  REQUIRE(io::write_file(dir + "/plane.gltf", json) == io::Status::Ok);
}

}  // namespace

#if ENGINE_WATER_TESTS_WIND_STREET

namespace {

// The resolve's module the early compile's worker takes: the scene file's prediction, the mesh
// files' declarations read over it, and the one choice (`resolve_pipeline_choice`), as
// `EarlyPipelines::start` makes it.
std::string early_module(const SceneDesc& desc, const ResolvedSettings& resolved) {
  const ResolveVariant v = predict_resolve_variant(desc, resolved, gfx::Format::R8G8B8A8Unorm);
  MeshDeclarations declared;
  declared.specular = v.specular;
  declared.stochastic = v.stochastic;
  declared.foliage = v.foliage;
  declared.projection = v.projection;
  declared.reflect = v.reflect;
  const MeshDeclarations read =
      read_declarations(mesh_files_to_read(desc), ReflectRecords{}, declared, false).declared;
  ScenePipelineFacts facts;
  facts.water = v.water;
  facts.terrain = v.terrain;
  facts.stochastic = read.stochastic;
  return resolve_pipeline_choice(facts, v.shadows, 0).module;
}

}  // namespace

TEST_CASE("water: wind-street's early compile names the water module its load draws") {
  const test::TempDir tmp("water_early_wind_street");
  const std::string path =
      test::data_path(ENGINE_SOURCE_DIR "/content/test-scenes/wind-street/scene.json",
                      "content/test-scenes/wind-street/scene.json");
  SceneDesc desc;
  desc.ddc = tmp.file("ddc");  // the pools' meshes under the case's own root, not the checkout's
  std::string error;
  REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
  desc.materials = rock_pack(tmp);
  ResolvedSettings resolved;
  resolved.shadows = true;  // the owner's settings: the traced shadows' module
  {
    INFO("the oaks take a tree's roles, never the pack's rock: the plain module");
    CHECK_FALSE(predict_resolve_variant(desc, resolved, gfx::Format::R8G8B8A8Unorm).stochastic);
    CHECK(early_module(desc, resolved) == "visibility_resolve_rt_water");
  }
  {
    INFO("the scene's word over the blocks' material asks: the stochastic module");
    SceneDesc asked = desc;
    if (asked.mesh_info.size() < asked.meshes.size()) asked.mesh_info.resize(asked.meshes.size());
    u32 block = asked.meshes.size();
    for (u32 m = 0; m < asked.meshes.size(); ++m) {
      if (asked.meshes[m].ends_with("block.gltf") && block == asked.meshes.size()) block = m;
    }
    REQUIRE(block < asked.meshes.size());
    asked.mesh_info[block].sampling.push_back(SceneMeshInfo::MaterialSampling{-1, true});
    CHECK(early_module(asked, resolved) == "visibility_resolve_rt_water_stochastic");
  }
}

#endif  // ENGINE_WATER_TESTS_WIND_STREET

// The hosts' path on a device: the prediction and the worker's reads at the file, the load, the GPU
// scene and the renderer's creation, counted by the device's creations. A pool over the renderer's
// waves, a small palm (the flora generator's file) and a textured plane, beside the rock pack.
TEST_CASE("water: a scene with water takes the early water module its load draws, either variant") {
  const test::TempDir tmp("water_early_variant");
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("skipped: no Vulkan device: " << error);
    return;
  }
  if (!device.features().buffer_int64_atomics) {
    MESSAGE("skipped: no 64-bit buffer atomics");
    return;
  }
  write_plane(tmp.file("plane"));
  REQUIRE(io::write_file(tmp.file("palm.flora.json"),
                         R"({"species":"date_palm","palm":{"seed":9,"height_m":5,)"
                         R"("frond_count":8,"leaflet_count":12,"dead_skirt_fronds":2,)"
                         R"("triangle_budget":8000}})") == io::Status::Ok);
  const std::string pack = rock_pack(tmp);
  const auto scene_text = [](const char* plane_sampling) {
    return std::string(R"({"format":"engine.scene.v1","name":"early-water",)"
                       R"("terrain":{"size":65,"extent":32,"seed":4,"dune_height":0.6,)"
                       R"("dune_wavelength":12},"meshes":[)"
                       R"({"name":"plane","path":"plane/plane.gltf")") +
           plane_sampling +
           R"(},{"name":"palm","path":"palm.flora.json"}],"instances":[)"
           R"({"mesh":0,"translation":[-8,1,4]},{"mesh":1,"translation":[8,0,6]}],)"
           R"("water":[{"name":"pool","level_m":0.2,"shape":{"circle":{"center":[3,0,-2],)"
           R"("radius_m":6}},"wind_follow":false,"direction_deg":90}]})";
  };
  u32 loads = 0;
  // One load with its early compile; `stochastic`: whether the scene asks for the module.
  const auto load_with_early = [&](const char* plane_sampling, bool stochastic) {
    const std::string scene = tmp.file("scene-" + std::to_string(loads++) + ".json");
    REQUIRE(io::write_file(scene, scene_text(plane_sampling)) == io::Status::Ok);
    SceneDesc desc;
    desc.ddc = tmp.file("ddc");
    REQUIRE_MESSAGE(read_scene_file(scene, desc, error), error);
    desc.cache = true;  // built textures: the stochastic path takes its means from their mips
    desc.ddc = tmp.file("ddc");
    desc.materials = pack;
    ResolvedSettings early_resolved;
    resolve_settings(RenderSettings{}, device.features(), nullptr, early_resolved);
    const ResolveVariant variant =
        predict_resolve_variant(desc, early_resolved, gfx::Format::R8G8B8A8Unorm);
    CHECK(variant.water);
    Vector<gfx::PipelineCreation> before;
    gfx::pipeline_creations(device, before);
    EarlyPipelines early;
    REQUIRE_MESSAGE(early.start(device, variant, std::string(), &error, mesh_files_to_read(desc)),
                    error);
    SceneData data;
    REQUIRE_MESSAGE(load_scene(desc, data, error), error);
    ResolvedSettings resolved;
    resolve_settings(RenderSettings{}, device.features(), &data, resolved);
    REQUIRE(check_availability(resolved, device.features()) == RenderAvailability::Ok);
    GpuScene gpu_scene;
    REQUIRE_MESSAGE(gpu_scene.create(device, data, resolved, &error), error);
    SceneRenderer renderer;
    SceneRenderer::Desc rd;
    rd.width = 128;
    rd.height = 72;
    rd.early = &early;
    REQUIRE_MESSAGE(renderer.create(device, gpu_scene, resolved, rd, &error), error);
    const EarlyPipelines::Stats stats = early.stats();
    CHECK(gpu_scene.has_water());
    CHECK(gpu_scene.has_stochastic_materials() == stochastic);
    const std::string module =
        std::string(resolved.shadows ? "visibility_resolve_rt_water" : "visibility_resolve_water") +
        (stochastic ? "_stochastic" : "");
    CHECK(stats.key.module == module);
    CHECK(stats.taken);
    CHECK(stats.mismatched == 0);
    CHECK_MESSAGE(stats.reason.empty(), stats.reason);
    Vector<gfx::PipelineCreation> after;
    gfx::pipeline_creations(device, after);
    u32 early_compiles = 0;
    u32 at_creation = 0;
    for (u32 i = before.size(); i < after.size(); ++i) {
      if (after[i].entry != "vs_fullscreen/fs_resolve" ||
          !after[i].shader.starts_with("visibility_resolve"))
        continue;
      CHECK(after[i].shader == module);  // no other variant compiled, early or at creation
      ++(after[i].batched ? at_creation : early_compiles);
    }
    CHECK(early_compiles == 1);
    CHECK(at_creation == 0);
  };
  {
    INFO("nothing asks: the plain water module, the tree's no reach of the pack's rock");
    load_with_early("", false);
  }
  {
    INFO("the scene's Mesh.sampling asks over the plane: the stochastic water module");
    load_with_early(R"(,"sampling":[{}])", true);
  }
}

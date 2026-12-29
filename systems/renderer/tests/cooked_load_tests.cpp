// A cooked load reads derived data only (renderer.md, "What the load reads"; roadmap W75): a scene
// whose textures are all built opens no source image — a material pack's files answered from the
// pack's index, every `.tex` trusted from its header — a missing `.tex` is rebuilt once and then
// trusted, two meshes naming one image hash it once, a recipe's own image is still hashed each
// load so a repainted one finds its new texture, and the per-mesh loads on the job system give the
// same tables at one worker as at every one.
#include <core/hash/hash.h>
#include <core/platform/process.h>
#include <domain/assets/mesh_generator.h>
#include <domain/content_build/content_build.h>
#include <domain/geometry/cluster_file.h>
#include <domain/materials/materials.h>
#include <foundation/image/png.h>
#include <foundation/io/vfs.h>
#include <systems/renderer/scene.h>

#include <doctest/doctest.h>
#include <test_environment.h>
#include <test_temp_dir.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <system_error>

using namespace engine;
using namespace engine::renderer;

#if ENGINE_RENDERER_TESTS_FLORA

namespace {

bool write_text(const std::string& path, const std::string& text) {
  std::ofstream f(path, std::ios::binary);
  f << text;
  return f.good();
}

// A 32 x 32 map of the test's own, so every image has bytes of its own.
bool write_stripes(const std::string& path, u8 a, u8 b) {
  Vector<u8> pixels(32u * 32u * 4u);
  for (u32 y = 0; y < 32; ++y) {
    for (u32 x = 0; x < 32; ++x) {
      const u8 v = (x / 4u) % 2u == 0 ? a : b;
      u8* p = pixels.data() + (y * 32u + x) * 4u;
      p[0] = v;
      p[1] = static_cast<u8>(v / 2u + 64u);
      p[2] = 128u;
      p[3] = 255u;
    }
  }
  Vector<u8> png;
  if (!image::encode_png(32, 32, 4, std::span<const u8>(pixels.data(), pixels.size()), png))
    return false;
  std::ofstream f(path, std::ios::binary);
  f.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
  return f.good();
}

// A pack with the palm's three roles, every map a file of its own.
void make_pack(const test::TempDir& tmp) {
  const char* roles[] = {"palm/bark", "palm/frond", "palm/skirt"};
  const char* maps[] = {"base_color", "normal", "roughness", "metallic", "height"};
  std::string pack = R"({"format":"engine.materials.pack/1","name":"t","version":"1","roles":{)";
  for (u32 r = 0; r < 3; ++r) {
    const std::string dir = std::string("pack/") + roles[r];
    std::filesystem::create_directories(tmp.native_file(dir));
    pack += std::string(r > 0 ? "," : "") + "\"" + roles[r] +
            R"(":{"tile_m":0.25,"normal_convention":"opengl","maps":{)";
    for (u32 i = 0; i < 5; ++i) {
      REQUIRE(write_stripes(tmp.file(dir + "/" + maps[i] + ".png"),
                            static_cast<u8>(10 + 30 * i + r), static_cast<u8>(20 + 30 * i)));
      pack += std::string(i > 0 ? "," : "") + "\"" + maps[i] + "\":{\"file\":\"" +
              std::string(roles[r]) + "/" + maps[i] + ".png\"}";
    }
    pack += "}}";
  }
  pack += "}}";
  REQUIRE(write_text(tmp.file("pack/pack.json"), pack));
}

std::string palm_recipe(u32 seed, const std::string& extra = "") {
  return R"({"species":"date_palm","palm":{"seed":)" + std::to_string(seed) +
         R"(,"height_m":5,"frond_count":8,"leaflet_count":12,"dead_skirt_fronds":2,)"
         R"("triangle_budget":6000})" +
         extra + "}";
}

SceneDesc scene_of(const test::TempDir& tmp, std::initializer_list<const char*> meshes) {
  SceneDesc desc;
  for (const char* mesh : meshes)
    desc.meshes.push_back(tmp.file(mesh));
  // The first mesh alone is placed: these cases read the load's tables and draw nothing.
  desc.instances.push_back(SceneInstance{0, Transform3::identity()});
  desc.ddc = tmp.file("ddc");
  desc.cache = true;
  desc.materials = tmp.file("pack");
  return desc;
}

// What the GPU upload reads from a loaded scene, hashed: the merged DAG, the parts, the instances
// and every mesh's material map and texture records.
u64 tables_hash(const SceneData& data) {
  auto bytes = [](const auto& v) { return hash_bytes(v.data(), v.size() * sizeof(*v.data())); };
  u64 h = bytes(data.lod.mesh.clusters);
  h = hash_combine(h, bytes(data.lod.mesh.vertices));
  h = hash_combine(h, bytes(data.lod.mesh.triangles));
  h = hash_combine(h, bytes(data.lod.lod));
  h = hash_combine(h, bytes(data.instances));
  for (const geometry::ClusterMeshPart& part : data.parts) {
    h = hash_combine(h, part.first_cluster);
    h = hash_combine(h, part.cluster_count);
    h = hash_combine(h, part.first_vertex);
  }
  for (const SourceMesh& source : data.sources) {
    h = hash_combine(h, bytes(source.part_of_cluster));
    h = hash_combine(h, bytes(source.part_material));
    h = hash_combine(h, bytes(source.textures));
    for (const assets::ImageRef& image : source.data.images)
      h = hash_combine(h, hash_bytes(image.uri.data(), image.uri.size()));
  }
  return h;
}

}  // namespace

TEST_CASE("cooked load: a scene whose textures are built reads no source image") {
  const test::TempDir tmp("renderer_cooked_load");
  REQUIRE(tmp.ok());
  make_pack(tmp);
  REQUIRE(write_text(tmp.file("a.flora.json"), palm_recipe(9)));
  REQUIRE(write_text(tmp.file("b.flora.json"), palm_recipe(10)));
  std::string error;

  // Cold: everything built, every pack file the palms sample read and hashed once — however many
  // meshes name it.
  SceneData cold;
  REQUIRE_MESSAGE(load_scene(scene_of(tmp, {"a.flora.json", "b.flora.json"}), cold, error), error);
  const SceneLoadReport& c = cold.load;
  REQUIRE(c.references > 0);
  CHECK(c.textures * 2 == c.references);  // the two palms sample the same images
  CHECK(c.built == c.textures);
  CHECK(c.trusted == 0);
  CHECK(c.images_hashed == c.textures);  // one hash per distinct image, not one per mesh
  CHECK(c.unbuilt == 0);

  // Warm: no source image opened, every texture trusted, nothing built.
  SceneData warm;
  REQUIRE_MESSAGE(load_scene(scene_of(tmp, {"a.flora.json", "b.flora.json"}), warm, error), error);
  const SceneLoadReport& w = warm.load;
  CHECK(w.source_image_reads == 0);
  CHECK(w.source_image_bytes == 0);
  CHECK(w.images_hashed == 0);
  CHECK(w.images_from_index == c.textures);
  CHECK(w.trusted == c.textures);
  CHECK(w.built == 0);
  // The same keys the cold load built, in every mesh's records: what the upload looks up.
  CHECK(tables_hash(warm) == tables_hash(cold));

  // A missing `.tex` is built once, from the one file it needs, and then trusted.
  const std::string textures = tmp.file("ddc/textures");
  std::string removed;
  for (const auto& entry : std::filesystem::directory_iterator(textures)) {
    if (entry.path().extension() == ".tex") {
      removed = entry.path().string();
      break;
    }
  }
  REQUIRE_FALSE(removed.empty());
  std::filesystem::remove(removed);
  SceneData repaired;
  REQUIRE_MESSAGE(load_scene(scene_of(tmp, {"a.flora.json", "b.flora.json"}), repaired, error),
                  error);
  CHECK(repaired.load.built == 1);
  CHECK(repaired.load.trusted == c.textures - 1);
  CHECK(repaired.load.source_image_reads == 1);
  CHECK(std::filesystem::exists(removed));
  SceneData after;
  REQUIRE_MESSAGE(load_scene(scene_of(tmp, {"a.flora.json", "b.flora.json"}), after, error), error);
  CHECK(after.load.built == 0);
  CHECK(after.load.source_image_reads == 0);

  // A torn `.tex` (one byte short of what its header says) is not trusted: rebuilt the same way.
  {
    std::string bytes;
    REQUIRE(io::read_file(removed, bytes) == io::Status::Ok);
    bytes.pop_back();
    REQUIRE(io::write_file(removed, bytes) == io::Status::Ok);
  }
  SceneData torn;
  REQUIRE_MESSAGE(load_scene(scene_of(tmp, {"a.flora.json", "b.flora.json"}), torn, error), error);
  CHECK(torn.load.built == 1);
}

// G360 (materials.md, "A pack's image is named from its root"): one derived-data root, and the pack
// somewhere else at the second load. Its containers, its textures and its pack's index are all
// found, and every image it names is a file of the pack that is there now.
TEST_CASE("cooked load: a pack that moved is read from the entries its first place built") {
  const test::TempDir tmp("renderer_cooked_moved_pack");
  REQUIRE(tmp.ok());
  make_pack(tmp);
  REQUIRE(write_text(tmp.file("a.flora.json"), palm_recipe(9)));
  std::string error;
  SceneDesc desc = scene_of(tmp, {"a.flora.json"});
  SceneData first;
  REQUIRE_MESSAGE(load_scene(desc, first, error), error);
  REQUIRE(std::string(first.sources[0].cache) == "miss");

  std::filesystem::create_directories(tmp.native_file("moved"));
  std::filesystem::rename(tmp.native_file("pack"), tmp.native_file("moved/pack"));
  desc.materials = tmp.file("moved/pack");
  SceneData second;
  REQUIRE_MESSAGE(load_scene(desc, second, error), error);
  CHECK(std::string(second.sources[0].cache) == "hit");
  CHECK(second.sources[0].container == first.sources[0].container);
  CHECK(second.load.built == 0);
  CHECK(second.load.source_image_reads == 0);
  CHECK(second.load.images_from_index == second.load.textures);
  CHECK(tables_hash(second) == tables_hash(first));  // the records and the names, the same

  u32 named = 0;
  for (const assets::ImageRef& image : second.sources[0].data.images) {
    if (image.uri.empty()) continue;
    ++named;
    CAPTURE(image.uri);
    CHECK(materials::is_pack_image(image.uri));
    const std::string file = source_image_file(second.sources[0], image);
    CHECK_MESSAGE(io::exists(file), file);
    CHECK(file.find("moved/pack/palm/") != std::string::npos);
    CHECK_FALSE(io::exists(source_image_file(first.sources[0], image)));  // where it was
  }
  CHECK(named == 9);
}

TEST_CASE("cooked load: a recipe's own image is hashed each load, so a repainted one is rebuilt") {
  const test::TempDir tmp("renderer_cooked_recipe");
  REQUIRE(tmp.ok());
  make_pack(tmp);
  std::filesystem::create_directories(tmp.native_file("sets"));
  REQUIRE(write_stripes(tmp.file("sets/bark_c.png"), 90, 140));
  REQUIRE(write_text(tmp.file("own.flora.json"),
                     palm_recipe(9, R"(,"materials":{"bark":{"base_color":"sets/bark_c.png",)"
                                    R"("tile_m":0.5}})")));
  std::string error;
  SceneData first;
  REQUIRE_MESSAGE(load_scene(scene_of(tmp, {"own.flora.json"}), first, error), error);
  SceneData second;
  REQUIRE_MESSAGE(load_scene(scene_of(tmp, {"own.flora.json"}), second, error), error);
  // The recipe's file is covered by nothing the load reads, so it is read (once) every load; the
  // pack's files are not.
  CHECK(second.load.source_image_reads == 1);
  CHECK(second.load.images_hashed == 1);
  CHECK(second.load.built == 0);
  REQUIRE(write_stripes(tmp.file("sets/bark_c.png"), 30, 220));  // repainted
  SceneData third;
  REQUIRE_MESSAGE(load_scene(scene_of(tmp, {"own.flora.json"}), third, error), error);
  CHECK(third.load.built == 1);
  CHECK(tables_hash(third) != tables_hash(second));  // a new key in the bark's record
}

TEST_CASE("cooked load: the meshes load on the job system into the tables one worker gives") {
  const test::TempDir tmp("renderer_cooked_jobs");
  REQUIRE(tmp.ok());
  make_pack(tmp);
  REQUIRE(write_text(tmp.file("a.flora.json"), palm_recipe(9)));
  REQUIRE(write_text(tmp.file("b.flora.json"), palm_recipe(10)));
  REQUIRE(write_text(tmp.file("c.flora.json"), palm_recipe(11)));
  std::string error;
  // Built cold at every worker, read at one, read at every one, and a repeated path: one table.
  SceneDesc desc = scene_of(tmp, {"a.flora.json", "b.flora.json", "c.flora.json", "a.flora.json"});
  SceneData cold;
  REQUIRE_MESSAGE(load_scene(desc, cold, error), error);
  CHECK(cold.load.meshes == 4);
  CHECK(std::string(cold.sources[3].cache) == "hit");  // the repeat waited for the first's entry
  desc.load_jobs = 1;
  SceneData one;
  REQUIRE_MESSAGE(load_scene(desc, one, error), error);
  desc.load_jobs = 0;
  SceneData every;
  REQUIRE_MESSAGE(load_scene(desc, every, error), error);
  CHECK(every.load.threads >= one.load.threads);
  CHECK(tables_hash(one) == tables_hash(every));
  CHECK(tables_hash(one) == tables_hash(cold));
  // The first failure is the lowest mesh's, whatever finished first.
  REQUIRE(write_text(tmp.file("bad1.flora.json"),
                     R"({"species":"date_palm","palm":{"frond_count":0}})"));
  REQUIRE(write_text(tmp.file("bad2.flora.json"), R"({"species":"nothing"})"));
  SceneData refused;
  CHECK_FALSE(load_scene(scene_of(tmp, {"a.flora.json", "bad1.flora.json", "bad2.flora.json"}),
                         refused, error));
  CHECK(error.find("frond_count") != std::string::npos);
}

// C64: a generated mesh whose recipe's sidecar declares a class is built into an entry of its own,
// the content build's key for it (the class by name), carrying section 54; the same recipe with no
// sidecar keeps the key it had. `violence: mild` is a name only, within `agent-default`'s cap.
TEST_CASE("cooked load: a classified recipe has a cache entry of its own, carrying its class") {
  const test::TempDir tmp("renderer_cooked_classified");
  REQUIRE(tmp.ok());
  make_pack(tmp);
  REQUIRE(write_text(tmp.file("a.flora.json"), palm_recipe(9)));
  std::string error;
  SceneData plain;
  REQUIRE_MESSAGE(load_scene(scene_of(tmp, {"a.flora.json"}), plain, error), error);
  // With no sidecar the recipe's entry is the generator's own key, no class term in it (C64).
  const std::string plain_entry = geometry::cluster_cache_path(
      tmp.file("ddc"),
      assets::generated_mesh_build_key(
          plain.sources[0].source_hash,
          assets::MeshGeneratorInputs{materials::pack_at(tmp.file("pack")), nullptr},
          SceneDesc{}.lod, geometry::ClusterPagesOptions{}.page_bytes));
  CHECK(plain.sources[0].container == plain_entry);
  CHECK(io::exists(plain_entry));
  REQUIRE(write_text(tmp.file("a.flora.provenance.json"),
                     R"({"content_classes":{"violence":"mild"}})"));
  SceneData classified;
  REQUIRE_MESSAGE(load_scene(scene_of(tmp, {"a.flora.json"}), classified, error), error);
  CHECK(classified.instances.size() == 1);                    // within the cap: admitted
  CHECK(std::string(classified.sources[0].cache) == "miss");  // not the neutral recipe's entry
  REQUIRE_FALSE(classified.sources[0].container.empty());
  CHECK(classified.sources[0].container != plain.sources[0].container);
  // The content build's key, term for term: the generator's key moved by the class hash its own
  // reader gives (`classified_build_key`'s rule for a recipe).
  content_build::MeshOptions options;
  options.materials = materials::pack_at(tmp.file("pack"));
  content_build::SourceClasses classes;
  content_build::Diagnostic why;
  REQUIRE_MESSAGE(
      content_build::read_source_classes(tmp.file("a.flora.json"), options, classes, why),
      why.message);
  CHECK(classified.sources[0].container ==
        geometry::cluster_cache_path(
            tmp.file("ddc"), content_class::classified_key(
                                 assets::generated_mesh_build_key(
                                     classified.sources[0].source_hash,
                                     assets::MeshGeneratorInputs{options.materials, nullptr},
                                     SceneDesc{}.lod, geometry::ClusterPagesOptions{}.page_bytes),
                                 classes.hash)));
  geometry::ClusterFileData entry;
  REQUIRE_MESSAGE(geometry::read_cluster_file(classified.sources[0].container, entry, &error),
                  error);
  CHECK_FALSE(entry.content_classes.empty());
  SceneData again;
  REQUIRE_MESSAGE(load_scene(scene_of(tmp, {"a.flora.json"}), again, error), error);
  CHECK(std::string(again.sources[0].cache) == "hit");
}

#endif  // ENGINE_RENDERER_TESTS_FLORA

// **More meshes than the pool's queues hold load on every thread** (T73): the job system queues
// 4,096 jobs in the caller's deque and 4,096 in the inbox and runs a job that fits neither on the
// submitter, before it wakes a worker, so a job a mesh ran v35's 16,351 meshes' last 8,159 one
// after another on the load thread. 10,000 references to one container are 9,999 in the second
// wave: a job each overflowed by 1,807; the load's runners never overflow, and give the tables one
// worker does.
TEST_CASE("cooked load: a scene of more meshes than the job queues hold runs nothing inline") {
  const test::TempDir tmp("renderer_cooked_many");
  REQUIRE(tmp.ok());
  std::string error;
  SceneDesc grid;
  grid.meshes.push_back("");
  grid.heightfield_grid = 9;
  grid.cache = false;
  SceneData made;
  REQUIRE_MESSAGE(load_scene(grid, made, error), error);
  geometry::ClusterFileData file;
  file.mesh = std::move(made.lod);
  const std::string container = tmp.file("tile.clusters");
  REQUIRE_MESSAGE(geometry::write_cluster_file(container, file, &error), error);
  SceneDesc desc;
  desc.cache = false;  // named outright; nothing goes near a cache
  for (u32 i = 0; i < 10000; ++i)
    desc.meshes.push_back(container);
  desc.instances.push_back(SceneInstance{0, Transform3::identity()});
  SceneData every;
  REQUIRE_MESSAGE(load_scene(desc, every, error), error);
  CHECK(every.load.meshes == 10000);
  CHECK(every.load.inline_jobs == 0);
  CHECK(every.parts.size() == 10000);
  desc.load_jobs = 1;
  SceneData one;
  REQUIRE_MESSAGE(load_scene(desc, one, error), error);
  CHECK(one.load.inline_jobs == 0);
  CHECK(hash_bytes(one.lod.mesh.clusters.data(),
                   one.lod.mesh.clusters.size() * sizeof(*one.lod.mesh.clusters.data())) ==
        hash_bytes(every.lod.mesh.clusters.data(),
                   every.lod.mesh.clusters.size() * sizeof(*every.lod.mesh.clusters.data())));
}

// **A description of several meshes names its instances** (W444; renderer.md, "What the load
// reads"): with none named the load placed mesh 0 alone and drew nothing of the rest, and a case
// that compared two such pictures held nothing of its second mesh. Refused, with both counts; one
// mesh with no instance is still placed once, named instances are the caller's, and a streamed
// world's list may be empty, since the entries in `streamed` place its meshes by tile. No device.
TEST_CASE("load: several meshes with no instance are refused unless a streamed world places them") {
  const test::TempDir tmp("load_no_instance");
  REQUIRE(tmp.ok());
  std::string error;
  SceneDesc one;
  one.meshes.push_back("");
  one.heightfield_grid = 9;
  one.cache = false;
  SceneData alone;
  REQUIRE_MESSAGE(load_scene(one, alone, error), error);
  REQUIRE(alone.instances.size() == 1u);
  CHECK(alone.instances[0].mesh == 0u);

  geometry::ClusterFileData file;
  file.mesh = std::move(alone.lod);
  const std::string container = tmp.file("tile.clusters");
  REQUIRE_MESSAGE(geometry::write_cluster_file(container, file, &error), error);
  SceneDesc two;
  two.cache = false;
  two.meshes.push_back(container);
  two.meshes.push_back(container);
  SceneData refused;
  CHECK_FALSE(load_scene(two, refused, error));
  CHECK(error ==
        "SceneDesc::instances must name every instance of a scene of more than one mesh: "
        "2 meshes and 0 instances");
  SceneDesc grid = two;
  grid.grid_instances = 2;  // copies of mesh 0 alone
  CHECK_FALSE(load_scene(grid, refused, error));

  SceneDesc named = two;
  named.instances.push_back(SceneInstance{0, Transform3::identity()});
  named.instances.push_back(SceneInstance{1, Transform3::identity()});
  SceneData placed;
  REQUIRE_MESSAGE(load_scene(named, placed, error), error);
  REQUIRE(placed.instances.size() == 2u);
  CHECK(placed.instances[0].mesh == 0u);
  CHECK(placed.instances[1].mesh == 1u);

  // As a scene file's reader leaves a streamed entry, as far as the list goes: its meshes loaded,
  // none of its instances.
  SceneDesc world = two;
  StreamedPlacements entry;
  entry.generator = "test";
  entry.meshes.push_back(0);
  entry.meshes.push_back(1);
  world.streamed.push_back(std::move(entry));
  SceneData streamed;
  REQUIRE_MESSAGE(load_scene(world, streamed, error), error);
  CHECK(streamed.parts.size() == 2u);
  CHECK(streamed.instances.size() == 1u);  // mesh 0's, the load's own, as before
}

// T103 (materials.md, "Where the hosts find it"): the load resolves its material pack whatever the
// derived-data root — named or looked up, kept or not — and its report says which it used: the
// named one, or the default lookup's, which inside a test is none (the test main's switch). Until
// T103 a named root skipped the lookup, and every picture taken with `--ddc` drew flat. The
// procedural heightfield keeps no cache entry, so the looked-up root is only found, never written.
TEST_CASE("load: the material pack is resolved whatever the derived-data root, and reported") {
  const test::TempDir tmp("load_pack_root");
  REQUIRE(tmp.ok());
  for (const bool cache : {true, false}) {
    for (const bool named_root : {true, false}) {
      CAPTURE(cache);
      CAPTURE(named_root);
      SceneDesc desc;
      desc.meshes.push_back(std::string());
      desc.heightfield_grid = 33;
      desc.cache = cache;
      if (named_root) desc.ddc = tmp.file("ddc");
      std::string error;
      SceneData unnamed;
      REQUIRE_MESSAGE(load_scene(desc, unnamed, error), error);
      CHECK(unnamed.load.materials.empty());
      CHECK(unnamed.mesh_options.materials.empty());
      {
        // The lookup switched back on: the repository's pack, a named root or not. The assertion
        // is on the path alone; a heightfield samples nothing of the pack (its manifest is read).
        const test::ScopedEnv on(test::k_default_materials_env, "1");
        SceneData looked_up;
        REQUIRE_MESSAGE(load_scene(desc, looked_up, error), error);
        CHECK(looked_up.load.materials ==
              materials::repository_pack_dir(platform::executable_directory()));
      }
      desc.materials = tmp.file("pack");
      SceneData named;
      REQUIRE_MESSAGE(load_scene(desc, named, error), error);
      CHECK(named.load.materials == tmp.file("pack"));
      CHECK(named.mesh_options.materials == tmp.file("pack"));
    }
  }
}

// **The caches' stale temporaries** (roadmap F53; io.md, "Writing a file"): a load with the cache
// on sweeps the cluster and texture caches of the temporaries a killed or held publish left, once
// they are older than `io::k_publish_temp_age_ms`, and leaves a young one, an entry, and either
// cache's file under the other's suffix. A sweep given the wrong directory or suffix leaves an old
// one; a load with the cache off touches nothing.
TEST_CASE("load: a cached load sweeps the cluster and texture caches' stale temporaries") {
  namespace fs = std::filesystem;
  const test::TempDir tmp("load_cache_temps");
  REQUIRE(tmp.ok());
  const std::string ddc = tmp.file("ddc");
  const char* old_names[] = {"clusters/00000000000000aa.clusters.4812.3.tmp",
                             "textures/00000000000000bb.tex.4812.4.tmp"};
  const char* kept_names[] = {
      "clusters/00000000000000aa.clusters", "clusters/00000000000000cc.clusters.4812.5.tmp",
      "clusters/00000000000000bb.tex.4812.6.tmp", "textures/00000000000000aa.clusters.4812.7.tmp"};
  const auto plant = [&](const char* name, bool old) {
    const std::string path = io::join_path(ddc, name);
    REQUIRE(io::make_directories(io::parent_path(path)) == io::Status::Ok);
    REQUIRE(io::write_file(path, "x") == io::Status::Ok);
    if (old) {
      std::error_code ec;
      fs::last_write_time(tmp.native_file(std::string("ddc/") + name),
                          fs::file_time_type::clock::now() - std::chrono::hours(2), ec);
      REQUIRE_FALSE(ec);
    }
  };
  for (const char* name : old_names)
    plant(name, true);
  plant(kept_names[0], true);
  plant(kept_names[1], false);
  plant(kept_names[2], true);
  plant(kept_names[3], true);
  for (const bool cache : {false, true}) {
    CAPTURE(cache);
    SceneDesc desc;
    desc.meshes.push_back(std::string());
    desc.heightfield_grid = 33;
    desc.cache = cache;
    desc.ddc = ddc;
    std::string error;
    SceneData data;
    REQUIRE_MESSAGE(load_scene(desc, data, error), error);
    for (const char* name : old_names)
      CHECK(io::exists(io::join_path(ddc, name)) == !cache);
    for (const char* name : kept_names)
      CHECK(io::exists(io::join_path(ddc, name)));
  }
}

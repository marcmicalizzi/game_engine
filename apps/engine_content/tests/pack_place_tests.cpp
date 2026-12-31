// A material pack that moved is the same pack to the content build (docs/subsystems/materials.md,
// "A pack's image is named from its root"; roadmap G360), end to end: two repositories of the
// test's own hold one pack at two places, and engine-content, copied into each, finds its own as an
// installed one finds the real one (the content-build parity test's way). What one built the other
// skips and would have written byte for byte; no file it wrote says where the pack stood; and the
// images it names are found where the pack stands now, the first place gone. And a recipe that
// bakes the pack's images is hashed with the pack it is built with (roadmap G363; a wetland plant's
// too, G369). No GPU.
#if ENGINE_CONTENT_FLORA

#include <core/json/json.h>
#include <core/platform/process.h>
#include <domain/assets/mesh_generator.h>
#include <domain/flora/flora.h>
#include <domain/geometry/cluster_file.h>
#include <domain/materials/materials.h>
#include <foundation/image/png.h>
#include <foundation/io/vfs.h>

#include <doctest/doctest.h>
#include <test_environment.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

using namespace engine;

namespace {

struct Run {
  i32 exit_code = -1;
  std::string out;
  std::vector<JsonValue> lines;  // build-all's: one a mesh, then the summary
};

Run run(std::vector<std::string> args) {
  std::vector<std::string_view> argv(args.begin(), args.end());
  platform::Process p;
  std::string error;
  Run r;
  if (!p.spawn(std::span<const std::string_view>(argv.data(), argv.size()), &error)) {
    FAIL("cannot spawn " << args[0] << ": " << error);
    return r;
  }
  p.close_stdin();
  p.read_all(r.out);
  r.exit_code = p.wait();
  usize at = 0;
  while (at < r.out.size()) {
    const usize end = std::min(r.out.find('\n', at), r.out.size());
    JsonValue line;
    if (r.out[at] == '{' && parse_json(r.out.substr(at, end - at), line).ok)
      r.lines.push_back(std::move(line));
    at = end + 1;
  }
  return r;
}

u64 count(const Run& r, const char* key) {
  u64 v = 0;
  const JsonValue* value = r.lines.empty() ? nullptr : r.lines.back().find(key);
  return value != nullptr && value->get_u64(v) ? v : ~u64{0};
}

std::string bytes_of(const std::string& path) {
  std::string bytes;
  REQUIRE_MESSAGE(io::read_file(path, bytes) == io::Status::Ok, path);
  return bytes;
}

// The palm's three roles, the conifer's two and the reed's two, every map a 16 x 16 image of its
// own.
void write_pack(const std::string& dir, const char* version) {
  constexpr u32 k_roles = 7;
  const char* roles[k_roles] = {"palm/bark",       "palm/frond", "palm/skirt", "conifer/bark",
                                "conifer/needles", "reed/dead",  "reed/leaf"};
  const char* maps[] = {"base_color", "normal", "roughness", "metallic", "height"};
  std::string pack = std::string(R"({"format":"engine.materials.pack/1","name":"t","version":")") +
                     version + R"(","roles":{)";
  for (u32 r = 0; r < k_roles; ++r) {
    REQUIRE(io::make_directories(io::join_path(dir, roles[r])) == io::Status::Ok);
    pack += std::string(r > 0 ? "," : "") + "\"" + roles[r] +
            R"(":{"tile_m":0.25,"normal_convention":"opengl","maps":{)";
    for (u32 i = 0; i < 5; ++i) {
      std::vector<u8> pixels(16u * 16u * 4u, 255u);
      for (u32 p = 0; p < 16u * 16u; ++p) {
        pixels[p * 4u] = static_cast<u8>(10u + 30u * i + r + (p / 4u) % 2u * 40u);
        pixels[p * 4u + 1u] = static_cast<u8>(100u + p % 16u);
        pixels[p * 4u + 2u] = 128u;
      }
      Vector<u8> png;
      REQUIRE(image::encode_png(16, 16, 4, std::span<const u8>(pixels.data(), pixels.size()), png));
      const std::string file = std::string(roles[r]) + "/" + maps[i] + ".png";
      REQUIRE(io::write_file(io::join_path(dir, file),
                             std::string(reinterpret_cast<const char*>(png.data()), png.size())) ==
              io::Status::Ok);
      pack += std::string(i > 0 ? "," : "") + "\"" + maps[i] + "\":{\"file\":\"" + file + "\"}";
    }
    pack += "}}";
  }
  pack += "}}";
  REQUIRE(io::write_file(io::join_path(dir, "pack.json"), pack) == io::Status::Ok);
}

// A repository of the test's own at `name`, with the pack and an engine-content; the executable.
std::string make_repository(const test::TempDir& tmp, const std::string& name) {
  REQUIRE(io::make_directories(tmp.file(name + "/bin")) == io::Status::Ok);
  REQUIRE(io::write_file(tmp.file(name + "/AGENTS.md"), "a repository of the test's own\n") ==
          io::Status::Ok);
  write_pack(tmp.file(name + "/content/materials"), "1");
#if defined(_WIN32)
  const std::string exe = name + "/bin/engine-content.exe";
#else
  const std::string exe = name + "/bin/engine-content";
#endif
  std::filesystem::copy_file(test::app_path(ENGINE_APP_PATH), tmp.native_file(exe));
  return tmp.file(exe);
}

// The file names under a derived-data root's textures, sorted: each is its image's key.
std::vector<std::string> textures_in(const std::string& ddc) {
  std::vector<std::string> names;
  std::error_code ec;
  for (const auto& entry : std::filesystem::directory_iterator(ddc + "/textures", ec))
    if (entry.path().extension() == ".tex") names.push_back(entry.path().filename().string());
  std::sort(names.begin(), names.end());
  return names;
}

}  // namespace

TEST_CASE(
    "engine-content build-all: a pack that moved is the same pack, and no file names either") {
  const test::TempDir tmp("engine_content_pack_place");
  REQUIRE(tmp.ok());
  const test::ScopedEnv default_materials(test::k_default_materials_env, "1");
  const std::string at_a = make_repository(tmp, "first_place");
  const std::string at_b = make_repository(tmp, "second_place");
  const std::string materials_a = tmp.file("first_place/content/materials");
  const std::string materials_b = tmp.file("second_place/content/materials");

  // The recipes stand in neither, so what the two hosts are given differs by the pack's place
  // alone.
  REQUIRE(io::make_directories(tmp.file("work")) == io::Status::Ok);
  const char* names[] = {"one", "two"};
  std::string meshes_a, meshes_b;
  for (u32 i = 0; i < 2; ++i) {
    const std::string recipe = std::string(names[i]) + ".flora.json";
    REQUIRE(io::write_file(tmp.file("work/" + recipe),
                           R"({"species":"date_palm","palm":{"seed":)" + std::to_string(9 + i) +
                               R"(,"height_m":5,"frond_count":8,"leaflet_count":12,)"
                               R"("dead_skirt_fronds":2,"triangle_budget":2000}})") ==
            io::Status::Ok);
    const std::string entry =
        std::string(i > 0 ? "," : "") + R"({"source":")" + recipe + R"(","output":")" + names[i];
    meshes_a += entry + "_a.clusters\"}";
    meshes_b += entry + "_b.clusters\"}";
  }
  const std::string manifest_a = tmp.file("work/a.json");
  const std::string manifest_b = tmp.file("work/b.json");
  REQUIRE(io::write_file(manifest_a, "{\"meshes\":[" + meshes_a + "]}") == io::Status::Ok);
  REQUIRE(io::write_file(manifest_b, "{\"meshes\":[" + meshes_b + "]}") == io::Status::Ok);
  const std::string ddc_a = tmp.file("ddc_a");
  const std::string ddc_b = tmp.file("ddc_b");

  const Run built = run({at_a, "build-all", manifest_a, "--ddc", ddc_a});
  REQUIRE_MESSAGE(built.exit_code == 0, built.out);
  REQUIRE_MESSAGE(count(built, "built") == 2, built.out);
  // What the first host wrote, kept: the second writes over it if the key holds the place.
  for (const char* mesh : names) {
    const std::string name = mesh;
    std::filesystem::copy_file(tmp.native_file("work/" + name + "_a.clusters"),
                               tmp.native_file("work/" + name + "_first.clusters"));
  }

  // The first place goes, so nothing below can be answered from it.
  std::filesystem::rename(tmp.native_file("first_place/content"), tmp.native_file("gone"));

  // (e) The same manifest, by the host whose pack is somewhere else: every entry is up to date, and
  // the skipped containers' images are found in its own pack and built from there.
  const Run skipped = run({at_b, "build-all", manifest_a, "--ddc", ddc_b});
  REQUIRE_MESSAGE(skipped.exit_code == 0, skipped.out);
  CHECK_MESSAGE(count(skipped, "skipped") == 2, skipped.out);
  CHECK_MESSAGE(count(skipped, "built") == 0, skipped.out);
  const std::vector<std::string> textures = textures_in(ddc_a);
  CHECK(!textures.empty());
  CHECK(textures_in(ddc_b) == textures);

  // (a) What that host builds itself is the same key and the same bytes.
  const Run again = run({at_b, "build-all", manifest_b, "--ddc", ddc_b});
  REQUIRE_MESSAGE(again.exit_code == 0, again.out);
  REQUIRE_MESSAGE(count(again, "built") == 2, again.out);
  for (const char* mesh : names) {
    const std::string name = mesh;
    CAPTURE(name);
    const std::string path_a = tmp.file("work/" + name + "_first.clusters");
    const std::string path_b = tmp.file("work/" + name + "_b.clusters");
    geometry::ClusterFileData a, b;
    std::string error;
    REQUIRE_MESSAGE(geometry::read_cluster_file(path_a, a, &error), error);
    REQUIRE_MESSAGE(geometry::read_cluster_file(path_b, b, &error), error);
    CHECK(a.build_key == b.build_key);
    const std::string bytes_a = bytes_of(path_a);
    const std::string bytes_b = bytes_of(path_b);
    const bool same = bytes_a == bytes_b;  // not the bytes themselves into a failure's message
    CHECK_MESSAGE(same, "the containers differ: " << bytes_a.size() << " and " << bytes_b.size());

    // (d) No place in it: the strings it records, and every byte of the file (which does hold its
    // own recipe's path, under `work`).
    REQUIRE(a.image_paths.size() == 9);  // three parts of a colour, a normal and a roughness
    for (const std::string& path : a.image_paths) {
      CAPTURE(path);
      CHECK(materials::is_pack_image(path));
      CHECK_FALSE(io::is_absolute_path(path));
      CHECK(path.find('\\') == std::string::npos);
      // (c) And each is a file of the pack that is here, with the bytes the first one had.
      const std::string here = materials::image_file(path, tmp.file("work"), materials_b);
      const std::string then =
          materials::image_file(path, tmp.file("work"), tmp.file("gone/materials"));
      REQUIRE_MESSAGE(io::exists(here), here);
      CHECK(bytes_of(here) == bytes_of(then));
      CHECK_FALSE(io::exists(materials::image_file(path, tmp.file("work"), materials_a)));
    }
    CHECK(bytes_a.find("first_place") == std::string::npos);
    CHECK(bytes_a.find("second_place") == std::string::npos);
  }

  // (b) A manifest that says one character else is another pack: both are built again.
  write_pack(materials_b, "2");
  const Run changed = run({at_b, "build-all", manifest_a, "--ddc", ddc_b});
  REQUIRE_MESSAGE(changed.exit_code == 0, changed.out);
  CHECK_MESSAGE(count(changed, "built") == 2, changed.out);
}

// G363 (content_build.md, "A generated mesh is not a derived step"): a conifer bakes its far cards
// from the pack's bark and needles, so their bytes are in its source hash. The hash was taken with
// no pack and the tree built with the repository's, and both commands refused it: "the generator
// built under another identity than it hashed".
TEST_CASE("engine-content build-all: a conifer that bakes its pack's needles builds once") {
  const test::TempDir tmp("engine_content_pack_bake");
  REQUIRE(tmp.ok());
  const test::ScopedEnv default_materials(test::k_default_materials_env, "1");
  const std::string content = make_repository(tmp, "here");

  // The premises: the pack has both of the tree's roles, and the recipe is one the solver reads.
  const materials::Pack* pack = materials::pack_at(tmp.file("here/content/materials"));
  REQUIRE(pack != nullptr);
  REQUIRE(materials::find_role(pack, "conifer/bark") != nullptr);
  REQUIRE(materials::find_role(pack, "conifer/needles") != nullptr);
  const std::string text =
      R"({"species":"conifer","conifer":{"height_m":8,"trunk_radius_m":0.15,"crown_radius_m":1.8,)"
      R"("whorls":12,"triangle_budget":20000,"card_bake_px":32,"impostor_px":64}})";
  flora::FloraFile file;
  std::string error;
  REQUIRE_MESSAGE(flora::read_flora_file(text, file, error), error);
  u64 without_images = 0;
  REQUIRE_MESSAGE(flora::flora_source_hash_with(file, {}, without_images, error), error);

  REQUIRE(io::write_file(tmp.file("tree.flora.json"), text) == io::Status::Ok);
  const std::string manifest = tmp.file("trees.json");
  const std::string entry = R"({"source":"tree.flora.json","output":"tree.clusters"})";
  REQUIRE(io::write_file(manifest, "{\"meshes\":[" + entry + "]}") == io::Status::Ok);

  const Run built = run({content, "build-all", manifest});
  REQUIRE_MESSAGE(built.exit_code == 0, built.out);
  CHECK_MESSAGE(count(built, "built") == 1, built.out);

  // It took the pack's images: a colour, a normal and a roughness for each of its two parts, and
  // their bytes are in the identity it records.
  geometry::ClusterFileData tree;
  REQUIRE_MESSAGE(geometry::read_cluster_file(tmp.file("tree.clusters"), tree, &error), error);
  u32 pack_images = 0;
  for (const std::string& path : tree.image_paths)
    pack_images += materials::is_pack_image(path) ? 1u : 0u;
  REQUIRE(pack_images == 6);
  CHECK(tree.source_hash != without_images);

  // The second run finds it up to date.
  const Run again = run({content, "build-all", manifest});
  REQUIRE_MESSAGE(again.exit_code == 0, again.out);
  CHECK_MESSAGE(count(again, "skipped") == 1, again.out);
  CHECK_MESSAGE(count(again, "built") == 0, again.out);

  // And `build`, the hash's other caller, makes it under the same identity.
  const std::string alone = tmp.file("alone.clusters");
  const Run single = run({content, "build", tmp.file("tree.flora.json"), alone});
  REQUIRE_MESSAGE(single.exit_code == 0, single.out);
  u64 source_hash = 0, build_key = 0;
  REQUIRE_MESSAGE(geometry::read_cluster_file_identity(alone, source_hash, build_key, &error),
                  error);
  CHECK(source_hash == tree.source_hash);
  CHECK(build_key == tree.build_key);
}

#if ENGINE_CONTENT_WETLAND

// G369: the wetland's plants take their pack's images into their source hash too, `<species>/dead`
// and `<species>/leaf`, so the hash without the pack that refused the conifer refused them. The
// last build is after one of those images was written over under an unchanged pack: were the bytes
// not in the hash, it would be up to date.
TEST_CASE("engine-content build-all: a wetland plant that bakes its pack's leaf builds once") {
  const test::TempDir tmp("engine_content_wetland_bake");
  REQUIRE(tmp.ok());
  const test::ScopedEnv default_materials(test::k_default_materials_env, "1");
  const std::string content = make_repository(tmp, "here");

  // The premise: the pack has both of the plant's roles.
  const std::string materials_dir = tmp.file("here/content/materials");
  const materials::Pack* pack = materials::pack_at(materials_dir);
  REQUIRE(pack != nullptr);
  REQUIRE(materials::find_role(pack, "reed/dead") != nullptr);
  REQUIRE(materials::find_role(pack, "reed/leaf") != nullptr);

  REQUIRE(io::write_file(tmp.file("reed.wetland.json"),
                         R"({"species":"reed","seed":1,"collider":false})") == io::Status::Ok);
  const std::string manifest = tmp.file("plants.json");
  const std::string entry = R"({"source":"reed.wetland.json","output":"reed.clusters"})";
  REQUIRE(io::write_file(manifest, "{\"meshes\":[" + entry + "]}") == io::Status::Ok);

  const Run built = run({content, "build-all", manifest});
  REQUIRE_MESSAGE(built.exit_code == 0, built.out);
  CHECK_MESSAGE(count(built, "built") == 1, built.out);

  // It took the pack's images: a colour, a normal and a roughness for each of its two materials.
  geometry::ClusterFileData reed;
  std::string error;
  REQUIRE_MESSAGE(geometry::read_cluster_file(tmp.file("reed.clusters"), reed, &error), error);
  u32 pack_images = 0;
  for (const std::string& path : reed.image_paths)
    pack_images += materials::is_pack_image(path) ? 1u : 0u;
  REQUIRE(pack_images == 6);

  // The second run finds it up to date.
  const Run again = run({content, "build-all", manifest});
  REQUIRE_MESSAGE(again.exit_code == 0, again.out);
  CHECK_MESSAGE(count(again, "skipped") == 1, again.out);
  CHECK_MESSAGE(count(again, "built") == 0, again.out);

  // And `build`, the hash's other caller, makes it under the same identity.
  const std::string alone = tmp.file("alone.clusters");
  const Run single = run({content, "build", tmp.file("reed.wetland.json"), alone});
  REQUIRE_MESSAGE(single.exit_code == 0, single.out);
  u64 source_hash = 0, build_key = 0;
  REQUIRE_MESSAGE(geometry::read_cluster_file_identity(alone, source_hash, build_key, &error),
                  error);
  CHECK(source_hash == reed.source_hash);
  CHECK(build_key == reed.build_key);

  // The leaf's colour written over with another of the pack's maps, its manifest as it was.
  const std::string leaf = io::join_path(materials_dir, "reed/leaf/base_color.png");
  const std::string other = bytes_of(io::join_path(materials_dir, "reed/leaf/height.png"));
  REQUIRE(bytes_of(leaf) != other);
  REQUIRE(io::write_file(leaf, other) == io::Status::Ok);
  const Run repainted = run({content, "build-all", manifest});
  REQUIRE_MESSAGE(repainted.exit_code == 0, repainted.out);
  CHECK_MESSAGE(count(repainted, "built") == 1, repainted.out);
}

#endif  // ENGINE_CONTENT_WETLAND

TEST_CASE("engine-content info: a pack's image that is not here is counted and named") {
  const test::TempDir tmp("engine_content_pack_info");
  REQUIRE(tmp.ok());
  const test::ScopedEnv default_materials(test::k_default_materials_env, "1");
  const std::string content = make_repository(tmp, "here");
  REQUIRE(io::write_file(tmp.file("palm.flora.json"),
                         R"({"species":"date_palm","palm":{"seed":9,"height_m":5,"frond_count":8,)"
                         R"("leaflet_count":12,"dead_skirt_fronds":2,"triangle_budget":2000}})") ==
          io::Status::Ok);
  const std::string container = tmp.file("palm.clusters");
  const Run built = run({content, "build", tmp.file("palm.flora.json"), container});
  REQUIRE_MESSAGE(built.exit_code == 0, built.out);

  // The pack here, then gone: the same nine images, sized and then said to be missing.
  for (const bool here : {true, false}) {
    CAPTURE(here);
    if (!here) std::filesystem::rename(tmp.native_file("here/content"), tmp.native_file("gone"));
    const Run info = run({content, "info", container});
    REQUIRE_MESSAGE(info.exit_code == 0, info.out);
    REQUIRE_MESSAGE(info.lines.size() == 1, info.out);
    const JsonValue* cost = info.lines[0].find("cost");
    REQUIRE(cost != nullptr);
    u64 unresolved = ~u64{0}, texture_bytes = ~u64{0};
    REQUIRE(cost->find("unresolved_pack_images") != nullptr);
    REQUIRE(cost->find("unresolved_pack_images")->get_u64(unresolved));
    REQUIRE(cost->find("texture_bytes")->get_u64(texture_bytes));
    CHECK(unresolved == (here ? 0u : 9u));
    CHECK((texture_bytes > 0) == here);
    const JsonValue* images = cost->find("images");
    REQUIRE((images != nullptr && images->size() == 9));
    for (usize i = 0; i < images->size(); ++i) {
      CAPTURE(i);
      CHECK(((*images)[i].find("width") != nullptr) == here);
      const JsonValue* named = (*images)[i].find("unresolved");
      CHECK((named == nullptr) == here);
      if (named != nullptr) CHECK(materials::is_pack_image(named->as_string()));
    }
  }
}

#endif  // ENGINE_CONTENT_FLORA

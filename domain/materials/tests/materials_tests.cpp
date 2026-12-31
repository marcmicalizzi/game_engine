// Material sets and packs (docs/subsystems/materials.md): a set written into a container's
// materials, the override order, and a pack's manifest — read, refused, found once per process.
#include <core/platform/process.h>
#include <domain/geometry/material_sampling.h>
#include <domain/materials/materials.h>
#include <foundation/io/vfs.h>

#include <doctest/doctest.h>
#include <test_environment.h>
#include <test_temp_dir.h>

#include <filesystem>
#include <string>
#include <string_view>

using namespace engine;

namespace {

materials::MaterialSet bark_set() {
  materials::MaterialSet set;
  set.base_color = "bark/base_color.png";
  set.normal = "bark/normal.png";
  set.roughness = "bark/roughness.png";
  set.metallic = "bark/metallic.png";
  set.height = "bark/height.png";
  set.tile_m = 0.5f;
  set.normal_scale = 0.4f;
  return set;
}

// A container with `count` flat materials, as a solver leaves it before a set is applied.
geometry::ClusterFileData flat(u32 count) {
  geometry::ClusterFileData data;
  for (u32 i = 0; i < count; ++i) {
    geometry::ClusterFileMaterial m;
    m.base_color = Vec4{0.3f, 0.2f, 0.1f, 1.0f};
    m.metallic = 0.0f;
    m.roughness = 0.9f;
    data.materials.push_back(m);
    data.material_sampling.push_back(geometry::ClusterFileMaterialSampling{});
  }
  return data;
}

std::string pack_text(std::string_view role, std::string_view extra = "") {
  std::string text =
      R"({"format":"engine.materials.pack/1","name":"test","version":"1","roles":{")";
  text += role;
  text += R"(":{"tile_m":0.35,"normal_scale":0.4,"normal_convention":"opengl",)";
  text += extra;
  text += R"("maps":{"base_color":{"file":"r/b.png"},"normal":{"file":"r/n.png"},)"
          R"("roughness":{"file":"r/r.png"},"metallic":{"file":"r/m.png"},)"
          R"("height":{"file":"r/h.png"}}}}})";
  return text;
}

}  // namespace

TEST_CASE("materials: a set's images go into the slots, roughness alone and metallic zero") {
  geometry::ClusterFileData data = flat(2);
  materials::apply_set(bark_set(), materials::UvLayout::metres, data, 0);
  REQUIRE(data.image_paths.size() == 3);  // base colour, roughness, normal; metallic and height
                                          // are carried and read by nothing yet
  CHECK(data.images.size() == data.image_paths.size());
  const geometry::ClusterFileMaterial& m = data.materials[0];
  CHECK(data.image_paths[static_cast<u32>(m.base_color_image)] == "bark/base_color.png");
  CHECK(data.image_paths[static_cast<u32>(m.normal_image)] == "bark/normal.png");
  CHECK(data.image_paths[static_cast<u32>(
            geometry::decode_optional_image(m.metallic_roughness_image))] == "bark/roughness.png");
  CHECK(m.base_color.x == 1.0f);
  CHECK(m.roughness == 1.0f);
  CHECK(m.metallic == 0.0f);
  CHECK(m.normal_scale == 0.4f);
  // Metres of surface: the set's repeat is a transform of 1 / tile_m on every slot it samples.
  geometry::TextureSlotSampling slots[geometry::k_material_slots];
  f32 occlusion = 0.0f;
  geometry::decode_material_sampling(data.material_sampling[0], slots, occlusion);
  CHECK(slots[geometry::k_slot_base_color].transform.scale.x == doctest::Approx(2.0f));
  CHECK(slots[geometry::k_slot_normal].transform.scale.y == doctest::Approx(2.0f));
  CHECK(slots[geometry::k_slot_metallic_roughness].transform.scale.x == doctest::Approx(2.0f));
  // The untouched material is untouched.
  CHECK(data.materials[1].base_color_image == -1);
  CHECK(data.materials[1].base_color.x == 0.3f);

  // A second part sampling the same images shares them; a card or a part in repeats has no
  // transform.
  materials::apply_set(bark_set(), materials::UvLayout::card, data, 1);
  CHECK(data.image_paths.size() == 3);
  geometry::decode_material_sampling(data.material_sampling[1], slots, occlusion);
  CHECK(slots[geometry::k_slot_base_color].transform.identity());
  // A card is a cutout at glTF's default cutoff (renderer.md, "Alpha-tested geometry"); a part in
  // metres is not.
  CHECK(geometry::alpha_word_mode(data.materials[1].alpha) == 1);  // MASK
  CHECK(geometry::alpha_word_cutoff(data.materials[1].alpha) ==
        doctest::Approx(0.5f).epsilon(0.01));
  CHECK(geometry::alpha_word_mode(data.materials[0].alpha) == 0);

  // A set that names nothing changes nothing.
  geometry::ClusterFileData untouched = flat(1);
  materials::apply_set(materials::MaterialSet{}, materials::UvLayout::metres, untouched, 0);
  CHECK(untouched.image_paths.empty());
  CHECK(untouched.materials[0].base_color.x == 0.3f);
}

TEST_CASE("materials: the recipe's set, else the pack's role, else none") {
  materials::Pack pack;
  std::string error;
  REQUIRE_MESSAGE(materials::parse_pack(pack_text("palm/bark"), "C:/packs/p", pack, error), error);
  const materials::MaterialSet recipe = bark_set();
  bool from_pack = true;
  CHECK(materials::resolve_set(&recipe, &pack, "palm/bark", &from_pack) == &recipe);
  CHECK_FALSE(from_pack);
  const materials::MaterialSet empty;  // a block with a tile_m and no images is no set
  const materials::MaterialSet* found =
      materials::resolve_set(&empty, &pack, "palm/bark", &from_pack);
  REQUIRE(found != nullptr);
  CHECK(from_pack);
  CHECK(found->base_color == "pack:r/b.png");  // from the pack's root, never where it stands
  CHECK(found->tile_m == doctest::Approx(0.35f));
  CHECK(materials::resolve_set(nullptr, &pack, "palm/skirt", &from_pack) == nullptr);
  CHECK(materials::resolve_set(nullptr, nullptr, "palm/skirt", &from_pack) == nullptr);
  CHECK(materials::pack_key(&pack) != 0);
  CHECK(materials::pack_key(nullptr) == 0);
}

TEST_CASE("materials: a pack's manifest is read whole or refused with the role named") {
  std::string error;
  materials::Pack pack;
  REQUIRE_MESSAGE(materials::parse_pack(pack_text("rock/granite"), "D:/p", pack, error), error);
  CHECK(pack.name == "test");
  REQUIRE(pack.roles.size() == 1);
  CHECK(pack.roles[0].set.normal_scale == doctest::Approx(0.4f));
  CHECK(pack.roles[0].set.height == "pack:r/h.png");
  CHECK(pack.root == "D:/p");
  CHECK(pack.dir == "D:/p");

  // The key moves with the text and never with where the pack is (G360): one text under two roots,
  // however the root is spelled, is one key and one set of names.
  materials::Pack moved;
  for (const char* root : {"D:/q", "d:\\p", "/srv/materials", "relative/materials", ""}) {
    CAPTURE(root);
    REQUIRE(materials::parse_pack(pack_text("rock/granite"), root, moved, error));
    CHECK(moved.hash == pack.hash);
    CHECK(materials::pack_key(&moved) == materials::pack_key(&pack));
    CHECK(moved.roles[0].set.base_color == pack.roles[0].set.base_color);
  }
  // One byte of the manifest is another key.
  std::string changed = pack_text("rock/granite");
  changed.replace(changed.find("0.35"), 4, "0.36");
  REQUIRE(materials::parse_pack(changed, "D:/p", moved, error));
  CHECK(moved.hash != pack.hash);
  // The manifest in the generated sets' folder names other files, so it is another key.
  REQUIRE(materials::parse_pack(pack_text("rock/granite"), "D:/p", moved, error,
                                materials::k_generated_pack_dir));
  CHECK(moved.hash != pack.hash);
  CHECK(moved.root == "D:/p");
  CHECK(moved.dir == "D:/p/generated");
  CHECK(moved.roles[0].set.height == "pack:generated/r/h.png");

  CHECK_FALSE(materials::parse_pack(pack_text("granite"), "D:/p", pack, error));
  CHECK(error.find("granite") != std::string::npos);
  CHECK_FALSE(materials::parse_pack(R"({"format":"other","roles":{}})", "D:/p", pack, error));
  std::string directx = pack_text("rock/granite");
  directx.replace(directx.find("\"opengl\""), 8, "\"directx\"");
  CHECK_FALSE(materials::parse_pack(directx, "D:/p", pack, error));
  CHECK(error.find("normal_convention") != std::string::npos);
  std::string missing = pack_text("rock/granite");
  missing.replace(missing.find(R"("height":{"file":"r/h.png"})"), 27, R"("height":{})");
  CHECK_FALSE(materials::parse_pack(missing, "D:/p", pack, error));
  CHECK(error.find("height") != std::string::npos);
  std::string tile = pack_text("rock/granite");
  tile.replace(tile.find("0.35"), 4, "40.0");
  CHECK_FALSE(materials::parse_pack(tile, "D:/p", pack, error));
  CHECK(error.find("tile_m") != std::string::npos);
}

TEST_CASE("materials hostile: a map's file climbing out of its pack is refused") {
  // T191: a pack's manifest is bytes a scene's `load.materials` may point anywhere; a map is held
  // under its pack by the rule a document holds a layer's file to.
  // As JSON text: `\\` is one backslash once read.
  for (const char* climbing :
       {"../r/b.png", "r/../../b.png", R"(r\\..\\..\\b.png)", "C:b.png", "/r/b.png", "r//b.png"}) {
    CAPTURE(climbing);
    std::string text = pack_text("rock/granite");
    text.replace(text.find("r/b.png"), 7, climbing);
    std::string error;
    materials::Pack pack;
    CHECK_FALSE(materials::parse_pack(text, "D:/p", pack, error));
    CHECK(error.find("base_color names no file in the pack") != std::string::npos);
  }
  // A map in a directory of the pack, `\` or `/`, reads as before.
  std::string nested = pack_text("rock/granite");
  nested.replace(nested.find("r/b.png"), 7, R"(r\\deep\\b.png)");
  std::string error;
  materials::Pack pack;
  REQUIRE_MESSAGE(materials::parse_pack(nested, "D:/p", pack, error), error);
  CHECK(pack.roles[0].set.base_color == "pack:r/deep/b.png");
}

// G360 (materials.md, "A pack's image is named from its root"): the one rule every reader of a
// container's image paths resolves by.
TEST_CASE("materials: an image's file is under the pack's root, or beside its source") {
  CHECK(materials::is_pack_image("pack:r/b.png"));
  CHECK_FALSE(materials::is_pack_image("r/b.png"));
  CHECK_FALSE(materials::is_pack_image("./pack:r/b.png"));
  CHECK_FALSE(materials::is_pack_image("pack"));
  CHECK_FALSE(materials::is_pack_image(""));

  // One recorded name, two hosts, two places: the source's folder has no part in it.
  CHECK(materials::image_file("pack:r/b.png", "D:/scene", "D:/a") == "D:/a/r/b.png");
  CHECK(materials::image_file("pack:r/b.png", "D:/scene", "/srv/b") == "/srv/b/r/b.png");
  // A plain path is beside its source, itself when absolute, and never the pack's.
  CHECK(materials::image_file("r/b.png", "D:/scene", "D:/a") == "D:/scene/r/b.png");
  CHECK(materials::image_file("r/b.png", "", "D:/a") == "r/b.png");
  CHECK(materials::image_file("/abs/b.png", "D:/scene", "D:/a") == "/abs/b.png");
  // No root to stand under, or a name that would leave it (a container is bytes from anywhere): as
  // recorded, a file that is not there.
  CHECK(materials::image_file("pack:r/b.png", "D:/scene", "") == "pack:r/b.png");
  for (const char* climbing : {"pack:../b.png", "pack:r/../../b.png", "pack:/etc/b.png",
                               "pack:C:/b.png", "pack:r\\..\\..\\b.png", "pack:"}) {
    CAPTURE(climbing);
    CHECK(materials::image_file(climbing, "D:/scene", "D:/a") == climbing);
    CHECK_FALSE(materials::stays_in_pack(climbing));
  }
  CHECK(materials::stays_in_pack("pack:r/b.png"));
  CHECK_FALSE(materials::stays_in_pack("r/b.png"));
  CHECK(materials::root_of(nullptr).empty());
}

TEST_CASE("materials: a role's sampling places its texels, and the container records it") {
  std::string error;
  materials::Pack pack;
  // Absent: tiled, as every pack before the key (R131).
  REQUIRE(materials::parse_pack(pack_text("rock/granite"), "D:/p", pack, error));
  CHECK_FALSE(pack.roles[0].set.stochastic);
  REQUIRE_MESSAGE(materials::parse_pack(pack_text("rock/granite", R"("sampling":"stochastic",)"),
                                        "D:/p", pack, error),
                  error);
  CHECK(pack.roles[0].set.stochastic);
  REQUIRE(materials::parse_pack(pack_text("rock/granite", R"("sampling":"tiled",)"), "D:/p", pack,
                                error));
  CHECK_FALSE(pack.roles[0].set.stochastic);
  CHECK_FALSE(materials::parse_pack(pack_text("rock/granite", R"("sampling":"hex",)"), "D:/p", pack,
                                    error));
  CHECK(error.find("sampling") != std::string::npos);

  // The set's bit in the material's sampling record; a tiled set leaves the word zero, so its
  // container is the bytes it always was.
  geometry::ClusterFileData data = flat(1);
  materials::MaterialSet set = bark_set();
  materials::apply_set(set, materials::UvLayout::repeats, data, 0);
  CHECK(data.material_sampling[0].flags == 0u);
  set.stochastic = true;
  geometry::ClusterFileData flagged = flat(1);
  materials::apply_set(set, materials::UvLayout::repeats, flagged, 0);
  CHECK(flagged.material_sampling[0].flags == geometry::k_material_sampling_stochastic);
}

TEST_CASE("materials: pack_at reads a directory's pack once and none where there is none") {
  engine::test::TempDir tmp("materials");
  const std::string dir = tmp.file("pack");
  REQUIRE(io::make_directories(dir) == io::Status::Ok);
  CHECK(materials::pack_at(dir) == nullptr);  // no pack.json: none, and remembered
  const std::string other = tmp.file("other");
  REQUIRE(io::make_directories(other) == io::Status::Ok);
  REQUIRE(io::write_file(io::join_path(other, "pack.json"), pack_text("palm/frond")) ==
          io::Status::Ok);
  const materials::Pack* pack = materials::pack_at(other);
  REQUIRE(pack != nullptr);
  CHECK(materials::pack_at(other) == pack);
  REQUIRE(materials::find_role(pack, "palm/frond") != nullptr);
  CHECK(materials::find_role(pack, "palm/frond")->base_color == "pack:r/b.png");
  CHECK(std::filesystem::equivalent(std::string(materials::root_of(pack)), other));
  CHECK(materials::pack_at("") == nullptr);

  // The same manifest in another folder is another pack to ask for and the same key (G360).
  const std::string moved = tmp.file("Moved Pack");
  REQUIRE(io::make_directories(moved) == io::Status::Ok);
  REQUIRE(io::write_file(io::join_path(moved, "pack.json"), pack_text("palm/frond")) ==
          io::Status::Ok);
  const materials::Pack* there = materials::pack_at(moved);
  REQUIRE(there != nullptr);
  CHECK(there != pack);
  CHECK(there->root != pack->root);
  CHECK(materials::pack_key(there) == materials::pack_key(pack));
}

TEST_CASE("materials: a generated pack stands behind the fetched one, role by role") {
  // merge_packs: the first pack's roles are its own, the roles it lacks are the second's, and the
  // hash moves with either (a build key over the pack must).
  materials::Pack fetched, generated;
  std::string error;
  REQUIRE(materials::parse_pack(pack_text("rock/granite"), "D:/p", fetched, error));
  REQUIRE(materials::parse_pack(pack_text("gravel/bed"), "D:/p", generated, error,
                                materials::k_generated_pack_dir));
  const materials::Pack merged = materials::merge_packs(fetched, generated);
  REQUIRE(merged.roles.size() == 2u);
  CHECK(merged.roles[0].role == "gravel/bed");
  CHECK(merged.roles[1].role == "rock/granite");
  CHECK(merged.dir == fetched.dir);
  CHECK(merged.hash != fetched.hash);
  materials::Pack same_role;
  REQUIRE(materials::parse_pack(pack_text("rock/granite"), "D:/p", same_role, error,
                                materials::k_generated_pack_dir));
  const materials::Pack kept = materials::merge_packs(fetched, same_role);
  REQUIRE(kept.roles.size() == 1u);
  CHECK(kept.roles[0].set.base_color == fetched.roles[0].set.base_color);

  // pack_at: `<dir>/generated/pack.json` alone is the pack; beside `<dir>/pack.json` it fills the
  // roles that one lacks and never replaces one it has.
  engine::test::TempDir tmp("materials-generated");
  const std::string alone = tmp.file("alone");
  const std::string alone_generated = io::join_path(alone, materials::k_generated_pack_dir);
  REQUIRE(io::make_directories(alone_generated) == io::Status::Ok);
  REQUIRE(io::write_file(io::join_path(alone_generated, "pack.json"), pack_text("gravel/bed")) ==
          io::Status::Ok);
  const materials::Pack* only = materials::pack_at(alone);
  REQUIRE(only != nullptr);
  REQUIRE(materials::find_role(only, "gravel/bed") != nullptr);
  CHECK(materials::find_role(only, "gravel/bed")->base_color == "pack:generated/r/b.png");
  CHECK(std::filesystem::equivalent(std::string(materials::root_of(only)), alone));
  CHECK(materials::pack_key(only) != 0u);

  const std::string both = tmp.file("both");
  const std::string both_generated = io::join_path(both, materials::k_generated_pack_dir);
  REQUIRE(io::make_directories(both_generated) == io::Status::Ok);
  REQUIRE(io::write_file(io::join_path(both, "pack.json"), pack_text("rock/granite")) ==
          io::Status::Ok);
  REQUIRE(io::write_file(io::join_path(both_generated, "pack.json"), pack_text("gravel/bed")) ==
          io::Status::Ok);
  const materials::Pack* pack = materials::pack_at(both);
  REQUIRE(pack != nullptr);
  REQUIRE(materials::find_role(pack, "rock/granite") != nullptr);
  REQUIRE(materials::find_role(pack, "gravel/bed") != nullptr);
  // Both manifests say `r/b.png`; the names tell the two files apart.
  CHECK(materials::find_role(pack, "rock/granite")->base_color == "pack:r/b.png");
  CHECK(materials::find_role(pack, "gravel/bed")->base_color == "pack:generated/r/b.png");
}

// T103 (materials.md, "Where the hosts find it"): the default lookup asks only for the repository
// above where it starts — no derived-data root of anyone's goes in — and answers none inside a
// test, whose main sets the switch for itself and every child; `1` or no value turns it back on.
// The repository's directory, where `engine-content matgen` writes, is found either way.
TEST_CASE("materials: the default pack is the repository's, and a test reads none") {
  CHECK(std::string_view(test::k_default_materials_env) == materials::k_default_materials_env);
  test::TempDir tmp("materials_default");
  REQUIRE(tmp.ok());
  std::filesystem::create_directories(tmp.native_file("bin"));
  std::filesystem::create_directories(tmp.native_file("content/materials"));
  REQUIRE(io::write_file(tmp.file("AGENTS.md"), "a repository of the test's own\n") ==
          io::Status::Ok);
  const std::string start = tmp.file("bin");
  const std::string repository = materials::repository_pack_dir(start);
  REQUIRE_FALSE(repository.empty());
  CHECK(std::filesystem::equivalent(repository, tmp.native_file("content/materials")));

  // The test main's switch: none, from the test's repository and from the checkout's alike.
  CHECK(materials::default_pack_dir(start).empty());
  CHECK(materials::default_pack_dir(platform::executable_directory()).empty());
  {
    const test::ScopedEnv on(test::k_default_materials_env, "1");
    CHECK(materials::default_pack_dir(start) == repository);
    const test::ScopedEnv unset(test::k_default_materials_env, "");
    CHECK(materials::default_pack_dir(start) == repository);
  }
  CHECK(materials::default_pack_dir(start).empty());

  // No repository above: none, whatever the switch.
  test::TempDir bare("materials_default_bare");
  REQUIRE(bare.ok());
  const test::ScopedEnv on(test::k_default_materials_env, "1");
  CHECK(materials::repository_pack_dir(bare.file("x")).empty());
  CHECK(materials::default_pack_dir(bare.file("x")).empty());
}

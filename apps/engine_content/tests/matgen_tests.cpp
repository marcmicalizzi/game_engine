// `engine-content matgen` end to end (docs/subsystems/matgen.md, "The command"): the sets built
// into a pack directory, read back the way every host reads its default pack, skipped when their
// key is already there, and refused for a role with no default. And the pack's key, which moves
// with an image's bytes once a run has hashed them (G362).
#include <core/platform/process.h>
#if ENGINE_CONTENT_MATGEN
#include <core/hash/sha256.h>
#include <core/json/json.h>
#include <domain/materials/materials.h>
#include <foundation/image/png.h>
#include <foundation/io/vfs.h>
#endif

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace engine;

namespace {

struct Output {
  i32 code = -1;
  std::string text;
};

Output run_matgen(const std::vector<std::string>& args) {
  const std::string exe = test::app_path(ENGINE_APP_PATH);
  std::vector<std::string_view> argv{exe};
  for (const auto& a : args)
    argv.push_back(a);
  platform::Process p;
  std::string error;
  Output result;
  if (!p.spawn(argv, &error, /*merge_stderr=*/true)) {
    FAIL(error);
    return result;
  }
  p.close_stdin();
  p.read_all(result.text);
  result.code = p.wait();
  return result;
}

}  // namespace

TEST_CASE("engine-content matgen builds a pack every host reads, and builds a set once") {
#if ENGINE_CONTENT_MATGEN
  test::TempDir tmp("matgen_command");
  REQUIRE(tmp.ok());
  // A pack directory with no fetched pack: the generated one, in its `generated` folder, is it.
  const std::string pack = tmp.file("pack");
  const std::string out = io::join_path(pack, materials::k_generated_pack_dir);
  const std::vector<std::string> two = {"matgen", "--out",      out,      "--texels",    "64",
                                        "--role", "gravel/bed", "--role", "rock/granite"};
  const Output first = run_matgen(two);
  REQUIRE_MESSAGE(first.code == 0, first.text);
  CHECK(first.text.find("\"built\":true") != std::string::npos);
  CHECK(first.text.find("\"built\":false") == std::string::npos);
  for (const char* file : {"base_color.png", "normal.png", "roughness.png", "height.png",
                           "metallic.png", "set.json"}) {
    CAPTURE(file);
    CHECK(io::exists(io::join_path(io::join_path(out, "gravel/bed"), file)));
    CHECK(io::exists(io::join_path(io::join_path(out, "rock/granite"), file)));
  }

  // Built again, nothing is: each set's sidecar records the key its images were built for.
  const Output second = run_matgen(two);
  REQUIRE_MESSAGE(second.code == 0, second.text);
  CHECK(second.text.find("\"built\":true") == std::string::npos);
  CHECK(second.text.find("\"built\":false") != std::string::npos);
  // A recipe that moved is rebuilt (other texels are another key), and --force rebuilds any.
  const Output other =
      run_matgen({"matgen", "--out", out, "--texels", "128", "--role", "gravel/bed"});
  REQUIRE_MESSAGE(other.code == 0, other.text);
  CHECK(other.text.find("\"built\":true") != std::string::npos);
  // A third role joins the two already in the manifest.
  const Output third = run_matgen({"matgen", "--out", out, "--texels", "64", "--role", "sand/bar"});
  REQUIRE_MESSAGE(third.code == 0, third.text);
  CHECK(third.text.find("\"roles\":3") != std::string::npos);

  // Read as a host reads its default pack: by the pack's directory, the generated sets behind.
  const materials::Pack* read = materials::pack_at(pack);
  REQUIRE(read != nullptr);
  CHECK(read->roles.size() == 3u);
  const materials::MaterialSet* bed = materials::find_role(read, "gravel/bed");
  REQUIRE(bed != nullptr);
  // The bed's recipe tile (2 m since G153, matgen.md "Repetition") reaches the pack's role.
  CHECK(bed->tile_m == doctest::Approx(2.0f));
  CHECK_FALSE(bed->stochastic);
  for (const std::string* map : {&bed->base_color, &bed->normal, &bed->roughness}) {
    CAPTURE(*map);
    CHECK(materials::is_pack_image(*map));  // named from the pack's root, never its place (G360)
    CHECK(io::exists(materials::image_file(*map, "", read->root)));
  }
  const materials::MaterialSet* granite = materials::find_role(read, "rock/granite");
  REQUIRE(granite != nullptr);
  CHECK(granite->stochastic);  // a rock set is laid over faces many times its repeat (R131)
  CHECK(materials::pack_key(read) != 0u);

  // A needle spray (G203) is a set with an outline: its base colour is written with the outline
  // as alpha — colour type 6 in the PNG's header, where an opaque set's is 2 — because a card's
  // cutout reads the outline there; its tile is the card's length.
  const Output spray =
      run_matgen({"matgen", "--out", out, "--texels", "64", "--role", "pine/needles"});
  REQUIRE_MESSAGE(spray.code == 0, spray.text);
  CHECK(spray.text.find("\"spray_cover\"") != std::string::npos);
  const auto colour_type = [&](const char* role) {
    std::string png;
    REQUIRE(io::read_file(io::join_path(io::join_path(out, role), "base_color.png"), png) ==
            io::Status::Ok);
    REQUIRE(png.size() > 25);
    return static_cast<int>(static_cast<unsigned char>(png[25]));
  };
  CHECK(colour_type("pine/needles") == 6);
  CHECK(colour_type("gravel/bed") == 2);

  // Refusals: a role with no default, a recipe file that is not one, a bad flag.
  const Output unknown = run_matgen({"matgen", "--out", out, "--role", "rock/unobtainium"});
  CHECK(unknown.code == 1);
  CHECK(unknown.text.find("rock/unobtainium") != std::string::npos);
  CHECK(run_matgen({"matgen", "--out", out, "--set", tmp.file("absent.json")}).code == 1);
  CHECK(run_matgen({"matgen", "--texels"}).code == 2);
#else
  const Output result = run_matgen({"matgen"});
  CHECK(result.code != 0);
  CHECK(result.text.find("matgen") != std::string::npos);
#endif
}

#if ENGINE_CONTENT_MATGEN
// G362. An image that differs under a recipe and a generator version that do not is what a
// generator changed without its version leaves, and what a painted file is: here a flat colour is
// written over one.
TEST_CASE("engine-content matgen records each image's SHA-256 and a changed image is another key") {
  test::TempDir tmp("matgen_image_hashes");
  REQUIRE(tmp.ok());
  const std::string out_a = io::join_path(tmp.file("a"), materials::k_generated_pack_dir);
  const std::string out_b = io::join_path(tmp.file("b"), materials::k_generated_pack_dir);
  const auto run = [](const std::string& out, const std::vector<std::string>& more) {
    std::vector<std::string> args = {"matgen", "--out", out, "--texels", "64"};
    args.insert(args.end(), more.begin(), more.end());
    return run_matgen(args);
  };
  const std::vector<std::string> both = {"--role", "gravel/bed", "--role", "sand/bar"};
  const std::vector<std::string> bed_only = {"--role", "gravel/bed"};
  const auto file_bytes = [](const std::string& path) {
    std::string bytes;
    REQUIRE_MESSAGE(io::read_file(path, bytes) == io::Status::Ok, path);
    return bytes;
  };
  const auto manifest_of = [&](const std::string& out) {
    return file_bytes(io::join_path(out, "pack.json"));
  };
  // The key a host takes for the pack with this manifest, parsed here because `pack_at` keeps what
  // it read once for the process.
  const auto key_of = [&](const std::string& out) {
    materials::Pack pack;
    std::string error;
    const bool parsed = materials::parse_pack(manifest_of(out), io::parent_path(out), pack, error,
                                              materials::k_generated_pack_dir);
    REQUIRE_MESSAGE(parsed, error);
    return materials::pack_key(&pack);
  };
  // Every map of the two roles names the SHA-256 of its file as the file is now.
  const auto check_recorded = [&](const std::string& out) {
    JsonValue pack;
    REQUIRE(parse_json(manifest_of(out), pack).ok);
    const JsonValue* roles = pack.find("roles");
    REQUIRE(roles != nullptr);
    REQUIRE(roles->is_object());
    u32 maps_seen = 0;
    for (const auto& [role, entry] : roles->as_object()) {
      const JsonValue* maps = entry.find("maps");
      REQUIRE(maps != nullptr);
      REQUIRE(maps->is_object());
      for (const auto& [name, map] : maps->as_object()) {
        const std::string where = role + " " + name;
        CAPTURE(where);
        const JsonValue* file = map.find("file");
        REQUIRE(file != nullptr);
        REQUIRE(file->is_string());
        const std::string bytes = file_bytes(io::join_path(out, file->as_string()));
        const std::string held = sha256_hex(sha256(bytes));
        const JsonValue* sha = map.find("sha256");
        const bool recorded = sha != nullptr && sha->is_string() && sha->as_string() == held;
        CHECK(recorded);
        ++maps_seen;
      }
    }
    CHECK(maps_seen == 10u);
  };
  const auto paint = [&](const std::string& path) {
    const std::string before = file_bytes(path);
    const std::vector<u8> grey(usize{64} * 64 * 3, u8{200});
    REQUIRE(image::write_png(path, 64, 64, 3, std::span<const u8>(grey.data(), grey.size())) ==
            io::Status::Ok);
    REQUIRE(file_bytes(path) != before);
  };

  // The same sets built twice, in two places, are one manifest and one key.
  const Output built_a = run(out_a, both);
  REQUIRE_MESSAGE(built_a.code == 0, built_a.text);
  const Output built_b = run(out_b, both);
  REQUIRE_MESSAGE(built_b.code == 0, built_b.text);
  const std::string manifest = manifest_of(out_a);
  const u64 key = key_of(out_a);
  REQUIRE(key != 0u);
  CHECK(manifest_of(out_b) == manifest);
  CHECK(key_of(out_b) == key);
  check_recorded(out_a);

  // An image changed: unseen while nothing has written the manifest again, and another key once a
  // run has gone over the folder, though the set's own key matches and it is not built again.
  paint(io::join_path(out_b, "gravel/bed/base_color.png"));
  CHECK(key_of(out_b) == key);
  const Output seen = run(out_b, bed_only);
  REQUIRE_MESSAGE(seen.code == 0, seen.text);
  CHECK(seen.text.find("\"built\":true") == std::string::npos);
  const u64 painted = key_of(out_b);
  CHECK(painted != key);
  check_recorded(out_b);

  // So is one of a set the run does not name, which stays in the manifest.
  paint(io::join_path(out_b, "sand/bar/normal.png"));
  const Output beside = run(out_b, bed_only);
  REQUIRE_MESSAGE(beside.code == 0, beside.text);
  CHECK(key_of(out_b) != painted);
  CHECK(key_of(out_b) != key);
  check_recorded(out_b);

  // Built again, the images are the generator's and the key is the first one.
  std::vector<std::string> forced = both;
  forced.push_back("--force");
  const Output again = run(out_b, forced);
  REQUIRE_MESSAGE(again.code == 0, again.text);
  CHECK(manifest_of(out_b) == manifest);

  // A manifest from before there were hashes is written anew by the next run, the role it builds
  // and the role it leaves alone alike, and no image is built for it.
  JsonValue old;
  REQUIRE(parse_json(manifest, old).ok);
  JsonValue* old_roles = old.find("roles");
  REQUIRE(old_roles != nullptr);
  for (const char* role : {"gravel/bed", "sand/bar"}) {
    JsonValue* entry = old_roles->find(role);
    REQUIRE(entry != nullptr);
    JsonValue* maps = entry->find("maps");
    REQUIRE(maps != nullptr);
    for (const char* name : {"base_color", "normal", "roughness", "metallic", "height"}) {
      const JsonValue* map = maps->find(name);
      REQUIRE(map != nullptr);
      JsonValue bare = JsonValue::object();
      for (const char* field : {"file", "width", "height"}) {
        const JsonValue* value = map->find(field);
        REQUIRE(value != nullptr);
        bare.set(field, *value);
      }
      maps->set(name, bare);
    }
  }
  const std::string old_text = write_json(old);
  REQUIRE(old_text != manifest);
  REQUIRE(io::write_file(io::join_path(out_a, "pack.json"), old_text) == io::Status::Ok);
  const Output anew = run(out_a, bed_only);
  REQUIRE_MESSAGE(anew.code == 0, anew.text);
  CHECK(anew.text.find("\"built\":true") == std::string::npos);
  CHECK(manifest_of(out_a) == manifest);

  // A role the run does not build whose image is gone has no hash to record: the run says which,
  // and leaves the manifest as it was.
  REQUIRE(io::remove_file(io::join_path(out_b, "sand/bar/height.png")) == io::Status::Ok);
  const Output gone = run(out_b, bed_only);
  CHECK(gone.code == 1);
  CHECK(gone.text.find("sand/bar") != std::string::npos);
  CHECK(manifest_of(out_b) == manifest);
}
#endif

// End to end (T78; docs/subsystems/apps.md, "engine-content" and "content.build"): **one manifest
// built by `engine-content build-all` and by engine-host's `content.build` gives the same bytes.**
// The two hosts run one build (domain/content_build), but each hands it what a host hands it — and
// until T78 engine-host handed a generated mesh no material pack, so a palm a manifest names was
// built with flat colours and another key by the protocol, and with the repository's pack by the
// command line.
//
// The repository's pack is `<repo>/content/materials`, found by walking up from the executable to
// the directory holding AGENTS.md (`materials::default_pack_dir`), and a test may not write into
// the repository. So the test makes a repository of its own in its scratch directory — an
// AGENTS.md, a pack of five roles with a striped map each, and copies of the two executables
// under `bin/` — and the copies find that pack as the installed ones find the real one. The palm
// is the cooked-load test's (systems/renderer/tests/cooked_load_tests.cpp) at the palm's smallest
// budget, 2,000 triangles. The conifer (G369) is the one of engine-content's pack tests, whose far
// cards are baked from the pack's images, so their bytes are in its key. No GPU.
#include <core/json/json.h>
#include <core/platform/process.h>
#include <foundation/image/png.h>

#include <doctest/doctest.h>
#include <cstdio>
#include <test_environment.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace engine;

#if defined(ENGINE_CLI_TESTS_FLORA)

namespace {

struct Run {
  i32 exit_code = -1;
  std::string out;
};

Run run(std::vector<std::string> args) {
  // A host engine-cli starts reaches the tests' scratch directories through their root (paths.h).
  if (args[0].find("engine-cli") != std::string::npos)
    args.insert(args.begin() + 1, {"--root", test::scratch_root_spec()});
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
  return r;
}

bool write_text(const std::filesystem::path& path, const std::string& text) {
  std::ofstream f(path, std::ios::binary);
  f << text;
  return f.good();
}

std::string read_bytes(const std::filesystem::path& path) {
  std::ifstream f(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

std::string json_string(const std::string& s) { return write_json(JsonValue(s)); }

// A 32 x 32 map of stripes of the test's own, so every image has bytes of its own.
bool write_stripes(const std::filesystem::path& path, u8 a, u8 b) {
  std::vector<u8> pixels(32u * 32u * 4u);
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

// The palm's three roles (the cooked-load test's pack) and the conifer's two, every map a file of
// its own.
// `bark_classes`, when given, is the bark role's `content_classes` (C62): a pack set's entry
// declaring a class.
void write_pack(const std::filesystem::path& dir, const char* bark_classes = nullptr) {
  const char* roles[] = {"palm/bark", "palm/frond", "palm/skirt", "conifer/bark",
                         "conifer/needles"};
  const char* maps[] = {"base_color", "normal", "roughness", "metallic", "height"};
  std::string pack = R"({"format":"engine.materials.pack/1","name":"t","version":"1","roles":{)";
  for (u32 r = 0; r < 5; ++r) {
    std::filesystem::create_directories(dir / roles[r]);
    pack += std::string(r > 0 ? "," : "") + "\"" + roles[r] +
            R"(":{"tile_m":0.25,"normal_convention":"opengl",)";
    if (r == 0 && bark_classes != nullptr)
      pack += std::string("\"content_classes\":") + bark_classes + ",";
    pack += R"("maps":{)";
    for (u32 i = 0; i < 5; ++i) {
      REQUIRE(write_stripes(dir / roles[r] / (std::string(maps[i]) + ".png"),
                            static_cast<u8>(10 + 30 * i + r), static_cast<u8>(20 + 30 * i)));
      pack += std::string(i > 0 ? "," : "") + "\"" + maps[i] + "\":{\"file\":\"" +
              std::string(roles[r]) + "/" + maps[i] + ".png\"}";
    }
    pack += "}}";
  }
  pack += "}}";
  REQUIRE(write_text(dir / "pack.json", pack));
}

// The test's repository, under its scratch directory **by the name the system gives that**
// (links followed; on Windows a short 8.3 component written out). A container records its source's
// path as the builder was handed it (geometry's `source_path`), engine-content hands the builder
// the path it was given and engine-host the one its roots admitted, which is the system's name
// for it; so the two hosts' bytes are the same only for a manifest named that way. On a machine
// whose temporary directory is spelled otherwise (a hosted Windows runner's `RUNNER~1`, roadmap
// T385; a link on Linux) the two containers differed in that one section and nothing else.
std::filesystem::path repository_under(const test::TempDir& tmp) {
  std::error_code error;
  const std::filesystem::path named = std::filesystem::canonical(tmp.native(), error);
  return (error ? tmp.native() : named) / "repo";
}

std::string exe_name(const char* name) {
#if defined(_WIN32)
  return std::string(name) + ".exe";
#else
  return name;
#endif
}

}  // namespace

TEST_CASE("content build: build-all and content.build give one manifest's palm the same bytes") {
  const test::TempDir tmp("cli_content_parity");
  REQUIRE(tmp.ok());
  // The one test that wants the default lookup, which the test main switches off (T103): the
  // pack it finds is the test's own repository's, never the machine's.
  const test::ScopedEnv default_materials(test::k_default_materials_env, "1");
  const std::filesystem::path repo = repository_under(tmp);
  std::filesystem::create_directories(repo / "bin");
  REQUIRE(write_text(repo / "AGENTS.md", "a repository of the test's own\n"));
  write_pack(repo / "content" / "materials");
  // The two hosts, copied where they find that pack.
  const std::filesystem::path content = repo / "bin" / exe_name("engine-content");
  const std::filesystem::path host = repo / "bin" / exe_name("engine-host");
  std::filesystem::copy_file(test::app_path(ENGINE_CONTENT_PATH), content);
  std::filesystem::copy_file(test::app_path(ENGINE_HOST_PATH), host);

  // One recipe, and the same manifest twice, each building into its own directory.
  REQUIRE(write_text(repo / "palm.flora.json",
                     R"({"species":"date_palm","palm":{"seed":9,"height_m":5,"frond_count":8,)"
                     R"("leaflet_count":12,"dead_skirt_fronds":2,"triangle_budget":2000}})"));
  const std::string manifest_text =
      R"({"meshes":[{"source":"../palm.flora.json","output":"palm.clusters"}]})";
  for (const char* side : {"cli", "host"}) {
    std::filesystem::create_directories(repo / side);
    REQUIRE(write_text(repo / side / "meshes.json", manifest_text));
  }

  const Run by_cli = run({content.string(), "build-all", (repo / "cli" / "meshes.json").string()});
  REQUIRE_MESSAGE(by_cli.exit_code == 0, by_cli.out);
  const Run by_host =
      run({test::app_path(ENGINE_APP_PATH), "--host", host.string(), "--compact", "content.build",
           "{\"manifest\":" + json_string((repo / "host" / "meshes.json").generic_string()) +
               ",\"stats\":false}"});
  REQUIRE_MESSAGE(by_host.exit_code == 0, by_host.out);

  // The host's account of the build: one output, built, under the key build-all recorded.
  JsonValue result;
  REQUIRE(parse_json(by_host.out, result).ok);
  const JsonValue* outputs = result.find("outputs");
  REQUIRE((outputs != nullptr && outputs->size() == 1));
  const JsonValue* status = (*outputs)[0].find("status");
  REQUIRE(status != nullptr);
  CHECK(status->as_string() == "built");
  u64 host_key = 0;
  REQUIRE((*outputs)[0].find("build_key") != nullptr);
  REQUIRE((*outputs)[0].find("build_key")->get_u64(host_key));
  // build-all's line for the mesh, the first of its JSON lines.
  JsonValue line;
  REQUIRE(parse_json(by_cli.out.substr(0, by_cli.out.find('\n')), line).ok);
  u64 cli_key = 0;
  REQUIRE(line.find("build_key") != nullptr);
  REQUIRE(line.find("build_key")->get_u64(cli_key));
  CHECK_MESSAGE(host_key == cli_key,
                "content.build keyed the palm without the pack build-all used");

  const std::string a = read_bytes(repo / "cli" / "palm.clusters");
  const std::string b = read_bytes(repo / "host" / "palm.clusters");
  REQUIRE(!a.empty());
  REQUIRE(!b.empty());
  const bool same = a == b;  // not the bytes themselves into a failure's message
  CHECK_MESSAGE(
      same, "the two hosts' containers differ: " << a.size() << " and " << b.size() << " bytes");
}

// G369 (content_build.md, "A generated mesh is not a derived step"): the palm above takes no image
// into its hash, and a conifer does, so `content.build` refused one whose needles are in the pack
// for as long as the hash was taken with no pack (G363): "the generator built under another
// identity than it hashed". The host is asked first, so a refusal here is its own.
TEST_CASE("content build: content.build builds a conifer that bakes its pack's needles") {
  const test::TempDir tmp("cli_content_bake");
  REQUIRE(tmp.ok());
  const test::ScopedEnv default_materials(test::k_default_materials_env, "1");
  const std::filesystem::path repo = tmp.native() / "repo";
  std::filesystem::create_directories(repo / "bin");
  REQUIRE(write_text(repo / "AGENTS.md", "a repository of the test's own\n"));
  const std::filesystem::path materials = repo / "content" / "materials";
  write_pack(materials);
  const std::filesystem::path content = repo / "bin" / exe_name("engine-content");
  const std::filesystem::path host = repo / "bin" / exe_name("engine-host");
  std::filesystem::copy_file(test::app_path(ENGINE_CONTENT_PATH), content);
  std::filesystem::copy_file(test::app_path(ENGINE_HOST_PATH), host);
  REQUIRE(write_text(
      repo / "tree.flora.json",
      R"({"species":"conifer","conifer":{"height_m":8,"trunk_radius_m":0.15,"crown_radius_m":1.8,)"
      R"("whorls":12,"triangle_budget":20000,"card_bake_px":32,"impostor_px":64}})"));
  for (const char* side : {"cli", "host"}) {
    std::filesystem::create_directories(repo / side);
    REQUIRE(write_text(repo / side / "meshes.json",
                       R"({"meshes":[{"source":"../tree.flora.json","output":"tree.clusters"}]})"));
  }

  // content.build's one output: its status, and its key into `key`.
  const auto by_host = [&](u64& key) {
    const Run r =
        run({test::app_path(ENGINE_APP_PATH), "--host", host.string(), "--compact", "content.build",
             "{\"manifest\":" + json_string((repo / "host" / "meshes.json").generic_string()) +
                 ",\"stats\":false}"});
    REQUIRE_MESSAGE(r.exit_code == 0, r.out);
    JsonValue result;
    REQUIRE_MESSAGE(parse_json(r.out, result).ok, r.out);
    const JsonValue* outputs = result.find("outputs");
    REQUIRE_MESSAGE((outputs != nullptr && outputs->size() == 1), r.out);
    const JsonValue* status = (*outputs)[0].find("status");
    const JsonValue* build_key = (*outputs)[0].find("build_key");
    REQUIRE_MESSAGE((status != nullptr && build_key != nullptr), r.out);
    REQUIRE_MESSAGE(status->as_string() != "failed", r.out);
    REQUIRE(build_key->get_u64(key));
    return std::string(status->as_string());
  };
  u64 host_key = 0;
  CHECK(by_host(host_key) == "built");

  // The premise: what it wrote names both of the tree's sets by the pack's own names.
  const std::string b = read_bytes(repo / "host" / "tree.clusters");
  REQUIRE(b.find("pack:conifer/bark/base_color.png") != std::string::npos);
  REQUIRE(b.find("pack:conifer/needles/base_color.png") != std::string::npos);

  // build-all makes the same container under the same key.
  const Run by_cli = run({content.string(), "build-all", (repo / "cli" / "meshes.json").string()});
  REQUIRE_MESSAGE(by_cli.exit_code == 0, by_cli.out);
  JsonValue line;
  REQUIRE(parse_json(by_cli.out.substr(0, by_cli.out.find('\n')), line).ok);
  u64 cli_key = 0;
  REQUIRE(line.find("build_key") != nullptr);
  REQUIRE(line.find("build_key")->get_u64(cli_key));
  CHECK(host_key == cli_key);
  const std::string a = read_bytes(repo / "cli" / "tree.clusters");
  REQUIRE(!a.empty());
  const bool same = a == b;  // not the bytes themselves into a failure's message
  CHECK_MESSAGE(
      same, "the two hosts' containers differ: " << a.size() << " and " << b.size() << " bytes");
  {
    // Temporary (T385): where the two differ, and whether each host agrees with itself.
    const auto differ = [](const char* what, const std::string& x, const std::string& y) {
      size_t first = static_cast<size_t>(-1), last = 0, count = 0;
      const size_t n = x.size() < y.size() ? x.size() : y.size();
      for (size_t i = 0; i < n; ++i) {
        if (x[i] != y[i]) {
          if (first == static_cast<size_t>(-1)) first = i;
          last = i;
          ++count;
        }
      }
      std::printf("CDIAG %s: sizes %zu %zu, differing bytes %zu, first %zu, last %zu\n", what,
                  x.size(), y.size(), count, first, last);
      size_t shown = 0;
      for (size_t i = 0; i < n && shown < 48; ++i) {
        if (x[i] != y[i]) {
          std::printf("CDIAG   at %zu: %02x %02x\n", i, static_cast<unsigned>(x[i]) & 0xffu,
                      static_cast<unsigned>(y[i]) & 0xffu);
          ++shown;
        }
      }
    };
    differ("cli vs host", a, b);
    for (const char* side : {"cli2", "host2"}) {
      std::filesystem::create_directories(repo / side);
      REQUIRE(write_text(repo / side / "meshes.json",
                         R"({"meshes":[{"source":"../tree.flora.json","output":"tree.clusters"}]})"));
    }
    const Run cli2 = run({content.string(), "build-all", (repo / "cli2" / "meshes.json").string()});
    std::printf("CDIAG cli2 exit %d\n", cli2.exit_code);
    const Run host2 =
        run({test::app_path(ENGINE_APP_PATH), "--host", host.string(), "--compact", "content.build",
             "{\"manifest\":" + json_string((repo / "host2" / "meshes.json").generic_string()) +
                 ",\"stats\":false}"});
    std::printf("CDIAG host2 exit %d\n", host2.exit_code);
    differ("cli vs cli2", a, read_bytes(repo / "cli2" / "tree.clusters"));
    differ("host vs host2", b, read_bytes(repo / "host2" / "tree.clusters"));
    for (const char* side : {"cli", "host", "cli2", "host2"}) {
      const Run info = run({content.string(), "info", (repo / side / "tree.clusters").string()});
      std::printf("CDIAG info %s: %s\n", side, info.out.c_str());
    }
    std::fflush(stdout);
  }

  // Asked again it is up to date, and with the needles' colour written over under an unchanged
  // pack it is not: the image's bytes are in the key the host takes.
  u64 again_key = 0;
  CHECK(by_host(again_key) == "skipped");
  CHECK(again_key == host_key);
  REQUIRE(write_stripes(materials / "conifer/needles/base_color.png", 200, 90));
  u64 repainted_key = 0;
  CHECK(by_host(repainted_key) == "built");
  CHECK(repainted_key != host_key);
}

// C62 (content_build.md, "Content classes"): a generated mesh is the join of the pack sets its key
// covers, so a pack whose bark role declares a class (an engine category as a name, on striped
// maps) classes the palm. Both hosts key it alike, write the same bytes with section 54, and
// content.build's result (ContentBuildOutput version 2) names the class by name.
TEST_CASE("content build: a classified pack set classes the palm the same through both hosts") {
  const test::TempDir tmp("cli_content_classes");
  REQUIRE(tmp.ok());
  const test::ScopedEnv default_materials(test::k_default_materials_env, "1");
  const std::filesystem::path repo = repository_under(tmp);
  std::filesystem::create_directories(repo / "bin");
  REQUIRE(write_text(repo / "AGENTS.md", "a repository of the test's own\n"));
  write_pack(repo / "content" / "materials", R"({"violence":"mild"})");
  const std::filesystem::path content = repo / "bin" / exe_name("engine-content");
  const std::filesystem::path host = repo / "bin" / exe_name("engine-host");
  std::filesystem::copy_file(test::app_path(ENGINE_CONTENT_PATH), content);
  std::filesystem::copy_file(test::app_path(ENGINE_HOST_PATH), host);
  REQUIRE(write_text(repo / "palm.flora.json",
                     R"({"species":"date_palm","palm":{"seed":9,"height_m":5,"frond_count":8,)"
                     R"("leaflet_count":12,"dead_skirt_fronds":2,"triangle_budget":2000}})"));
  for (const char* side : {"cli", "host"}) {
    std::filesystem::create_directories(repo / side);
    REQUIRE(write_text(repo / side / "meshes.json",
                       R"({"meshes":[{"source":"../palm.flora.json","output":"palm.clusters"}]})"));
  }
  const Run by_cli = run({content.string(), "build-all", (repo / "cli" / "meshes.json").string()});
  REQUIRE_MESSAGE(by_cli.exit_code == 0, by_cli.out);
  const Run by_host =
      run({test::app_path(ENGINE_APP_PATH), "--host", host.string(), "--compact", "content.build",
           "{\"manifest\":" + json_string((repo / "host" / "meshes.json").generic_string()) +
               ",\"stats\":false}"});
  REQUIRE_MESSAGE(by_host.exit_code == 0, by_host.out);

  JsonValue result;
  REQUIRE(parse_json(by_host.out, result).ok);
  const JsonValue* outputs = result.find("outputs");
  REQUIRE((outputs != nullptr && outputs->size() == 1));
  const JsonValue* classes = (*outputs)[0].find("content_classes");
  REQUIRE_MESSAGE((classes != nullptr && classes->is_object()), by_host.out);
  CHECK(classes->find("levels")->find("violence")->as_string() == "mild");
  JsonValue line;
  REQUIRE(parse_json(by_cli.out.substr(0, by_cli.out.find('\n')), line).ok);
  REQUIRE(line.find("content_classes") != nullptr);
  u64 host_key = 0;
  u64 cli_key = 0;
  REQUIRE((*outputs)[0].find("build_key")->get_u64(host_key));
  REQUIRE(line.find("build_key")->get_u64(cli_key));
  CHECK(host_key == cli_key);
  const std::string a = read_bytes(repo / "cli" / "palm.clusters");
  const std::string b = read_bytes(repo / "host" / "palm.clusters");
  REQUIRE(!a.empty());
  const bool same = a == b;
  CHECK_MESSAGE(same, "the two hosts' classified containers differ");
}

// G360 (protocol.md, "The day-one operations"): a container built with a pack this host does not
// look in keeps its images' names and loses their files, and `content.images` counts them as a
// pack's, apart from an image that is missing beside its own source.
TEST_CASE("content checks: a pack's image this host has no file for is counted as one") {
  const test::TempDir tmp("cli_content_pack_images");
  REQUIRE(tmp.ok());
  const test::ScopedEnv default_materials(test::k_default_materials_env, "1");
  const std::filesystem::path repo = tmp.native() / "repo";
  std::filesystem::create_directories(repo / "bin");
  REQUIRE(write_text(repo / "AGENTS.md", "a repository of the test's own\n"));
  write_pack(repo / "content" / "materials");
  const std::filesystem::path content = repo / "bin" / exe_name("engine-content");
  const std::filesystem::path host = repo / "bin" / exe_name("engine-host");
  std::filesystem::copy_file(test::app_path(ENGINE_CONTENT_PATH), content);
  std::filesystem::copy_file(test::app_path(ENGINE_HOST_PATH), host);
  REQUIRE(write_text(repo / "palm.flora.json",
                     R"({"species":"date_palm","palm":{"seed":9,"height_m":5,"frond_count":8,)"
                     R"("leaflet_count":12,"dead_skirt_fronds":2,"triangle_budget":2000}})"));
  const std::string container = (repo / "palm.clusters").generic_string();
  const Run built =
      run({content.string(), "build", (repo / "palm.flora.json").string(), container});
  REQUIRE_MESSAGE(built.exit_code == 0, built.out);

  // Every image here, then the pack's folder empty of one role's images, then no pack at all.
  const std::filesystem::path materials = repo / "content" / "materials";
  const u64 expected[] = {0, 3, 9};
  const char* said[] = {"each carried or found", "not in the pack this host reads",
                        "this host found no pack"};
  for (u32 step = 0; step < 3; ++step) {
    CAPTURE(step);
    if (step == 1) std::filesystem::rename(materials / "palm/bark", tmp.native() / "bark");
    if (step == 2) std::filesystem::rename(materials, tmp.native() / "gone");
    const Run checked =
        run({test::app_path(ENGINE_APP_PATH), "--host", host.string(), "--compact",
             "engine.run_tests", "{\"containers\":[" + json_string(container) + "]}"});
    REQUIRE_MESSAGE(checked.exit_code == 0, checked.out);
    JsonValue result;
    REQUIRE_MESSAGE(parse_json(checked.out, result).ok, checked.out);
    const JsonValue* checks = result.find("checks");
    REQUIRE((checks != nullptr && checks->size() == 6));
    const JsonValue& images = (*checks)[5];
    REQUIRE(images.find("id")->as_string() == "content.images");
    CHECK(images.find("verdict")->as_string() == (step == 0 ? "pass" : "fail"));
    const std::string message(images.find("message")->as_string());
    CHECK_MESSAGE(message.find(said[step]) != std::string::npos, message);
    const JsonValue* value = images.find("value");
    REQUIRE_MESSAGE((value != nullptr && value->find("unresolved_pack_images") != nullptr),
                    checked.out);
    u64 unresolved = ~u64{0};
    REQUIRE(value->find("unresolved_pack_images")->get_u64(unresolved));
    CHECK(unresolved == expected[step]);
  }
}

#endif

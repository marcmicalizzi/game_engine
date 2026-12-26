// engine-content micromaps prune end to end (roadmap R432; docs/subsystems/apps.md,
// "engine-content micromaps prune"): a dry run that names the superseded pack and removes nothing,
// the run that removes it alone, the run after that finds none, a root with no store, and the
// refusals. What the store's rule marks, and what a load reads before and after, are the renderer's
// cases (systems/renderer/tests/micromap_cache_tests.cpp). Opens no device.
#include <core/json/json.h>
#include <core/platform/process.h>
#include <systems/renderer/micromap_cache.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <filesystem>
#include <span>
#include <string>
#include <vector>

using namespace engine;

namespace {

struct Output {
  i32 exit_code = -1;
  std::string text;
};

Output run(std::vector<std::string> args) {
  static const std::string exe = test::app_path(ENGINE_APP_PATH);
  std::vector<std::string_view> argv;
  argv.push_back(exe);
  for (const std::string& a : args)
    argv.push_back(a);
  platform::Process p;
  std::string error;
  Output out;
  if (!p.spawn(std::span<const std::string_view>(argv.data(), argv.size()), &error)) {
    FAIL("cannot spawn engine-content: " << error);
    return out;
  }
  p.close_stdin();
  p.read_all(out.text);
  out.exit_code = p.wait();
  return out;
}

// The last line of `text` that is a JSON object: the command's one line, whatever a log wrote.
JsonValue last_object(const std::string& text) {
  JsonValue out;
  usize at = 0;
  while (at < text.size()) {
    usize end = text.find('\n', at);
    if (end == std::string::npos) end = text.size();
    const std::string line = text.substr(at, end - at);
    JsonValue v;
    if (!line.empty() && line[0] == '{' && parse_json(line, v).ok && v.is_object()) out = v;
    at = end + 1;
  }
  REQUIRE_MESSAGE(out.is_object(), text);
  return out;
}

i64 integer(const JsonValue& v, const char* key) {
  const JsonValue* f = v.find(key);
  i64 n = -1;
  if (f != nullptr) (void)f->get_i64(n);
  return n;
}

// A list's packs by name, joined; "<none>" when the line has no such list.
std::string packs(const JsonValue& v, const char* key) {
  const JsonValue* list = v.find(key);
  if (list == nullptr || !list->is_array()) return "<none>";
  std::string out;
  for (const JsonValue& one : list->as_array()) {
    const JsonValue* pack = one.find("pack");
    if (!out.empty()) out += ",";
    out += pack != nullptr && pack->is_string() ? std::string(pack->as_string()) : std::string("?");
  }
  return out;
}

// A pack of the parts with these keys, a fully opaque triangle each: no entry and no states.
std::string store(const std::string& ddc, u64 generation, const std::vector<u64>& keys) {
  std::vector<renderer::MicromapPackPart> parts;
  std::vector<i32> indices;
  for (const u64 key : keys) {
    renderer::MicromapPackPart part;
    part.key = key;
    part.triangle_count = 1;
    parts.push_back(part);
    indices.push_back(gfx::k_micromap_fully_opaque);
  }
  renderer::MicromapPackView view;
  view.parts = parts;
  view.indices = indices;
  const std::string path = renderer::micromap_pack_path(ddc, generation, view.parts);
  std::string error;
  REQUIRE_MESSAGE(renderer::write_micromap_pack(path, generation, view, &error), error);
  return path;
}

bool there(const std::string& path) { return std::filesystem::exists(std::filesystem::path(path)); }

}  // namespace

TEST_CASE("engine-content micromaps prune: names the superseded pack, then removes it alone") {
  const test::TempDir tmp{"engine_content_micromaps"};
  const std::string ddc = tmp.file("ddc");
  constexpr u64 k_generation = 0x4320;
  const std::string both = store(ddc, k_generation, {1, 2});
  const std::string one = store(ddc, k_generation, {1});
  const std::string other = store(ddc, k_generation, {3});
  const std::string named =
      "0000000000004320/" + std::filesystem::path(one).filename().string();
  const i64 bytes = static_cast<i64>(std::filesystem::file_size(std::filesystem::path(one)));

  const Output dry = run({"micromaps", "prune", "--ddc", ddc, "--dry-run"});
  REQUIRE_MESSAGE(dry.exit_code == 0, dry.text);
  const JsonValue would = last_object(dry.text);
  CHECK(packs(would, "removed") == named);
  CHECK(integer(would, "bytes_freed") == bytes);
  CHECK(integer(would, "kept") == 2);
  CHECK(integer(would, "generations") == 1);
  CHECK(packs(would, "left").empty());
  const JsonValue* flag = would.find("dry_run");
  REQUIRE(flag != nullptr);
  CHECK((flag->is_bool() && flag->as_bool()));
  CHECK(there(one));

  const Output wet = run({"micromaps", "prune", "--ddc", ddc});
  REQUIRE_MESSAGE(wet.exit_code == 0, wet.text);
  const JsonValue did = last_object(wet.text);
  CHECK(packs(did, "removed") == named);
  CHECK(integer(did, "bytes_freed") == bytes);
  CHECK(integer(did, "kept") == 2);
  CHECK_FALSE(there(one));
  CHECK(there(both));
  CHECK(there(other));

  const Output again = run({"micromaps", "prune", "--ddc", ddc});
  REQUIRE_MESSAGE(again.exit_code == 0, again.text);
  const JsonValue none = last_object(again.text);
  CHECK(packs(none, "removed").empty());
  CHECK(integer(none, "bytes_freed") == 0);
  CHECK(integer(none, "kept") == 2);
}

TEST_CASE("engine-content micromaps prune: a root is named, and is one") {
  const test::TempDir tmp{"engine_content_micromaps_usage"};
  CHECK(run({"micromaps", "prune"}).exit_code == 2);
  CHECK(run({"micromaps", "prune", "--dry-run"}).exit_code == 2);
  CHECK(run({"micromaps", "prune", "--ddc"}).exit_code == 2);
  CHECK(run({"micromaps", "prune", "--ddc", tmp.path(), "--force"}).exit_code == 2);
  CHECK(run({"micromaps"}).exit_code == 2);
  CHECK(run({"micromaps", "--ddc", tmp.path()}).exit_code == 2);
  // A root that is not there: the line is printed all the same, with why and nothing removed.
  const Output wrong = run({"micromaps", "prune", "--ddc", tmp.file("nowhere")});
  CHECK(wrong.exit_code == 1);
  const JsonValue refused = last_object(wrong.text);
  CHECK(refused.find("error") != nullptr);
  CHECK(integer(refused, "generations") == 0);
  CHECK(integer(refused, "bytes_freed") == 0);
  CHECK(packs(refused, "removed").empty());
  // A root no load stored a micromap under: nothing to do, and the line says no folder was found.
  const Output empty = run({"micromaps", "prune", "--ddc", tmp.path()});
  REQUIRE_MESSAGE(empty.exit_code == 0, empty.text);
  const JsonValue line = last_object(empty.text);
  CHECK(line.find("error") == nullptr);
  CHECK(integer(line, "generations") == 0);
  CHECK(integer(line, "kept") == 0);
  CHECK(packs(line, "removed").empty());
}

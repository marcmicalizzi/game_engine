// engine-content facts end to end (roadmap R378; docs/subsystems/apps.md, "engine-content facts"):
// the committed scene-facts scene's record written under a scratch root, its union and its two
// regions read back from the file itself, the same bytes and no write the second time, and the
// usage refusals. Opens no device.
#include <core/json/json.h>
#include <core/platform/process.h>
#include <foundation/io/vfs.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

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
bool last_object(const std::string& text, JsonValue& out) {
  bool found = false;
  usize at = 0;
  while (at < text.size()) {
    usize end = text.find('\n', at);
    if (end == std::string::npos) end = text.size();
    const std::string line = text.substr(at, end - at);
    JsonValue v;
    if (!line.empty() && line[0] == '{' && parse_json(line, v).ok && v.is_object()) {
      out = v;
      found = true;
    }
    at = end + 1;
  }
  return found;
}

std::string names(const JsonValue& v, const char* key) {
  std::string out;
  const JsonValue* list = v.find(key);
  if (list == nullptr || !list->is_array()) return "<none>";
  for (const JsonValue& name : list->as_array()) {
    if (!out.empty()) out += ",";
    out += name.is_string() ? std::string(name.as_string()) : std::string("?");
  }
  return out;
}

i64 integer(const JsonValue& v, const char* key) {
  const JsonValue* f = v.find(key);
  i64 n = -1;
  if (f != nullptr) (void)f->get_i64(n);
  return n;
}

}  // namespace

TEST_CASE("engine-content facts: the scene's union and its regions, written once") {
  const test::TempDir tmp{"engine_content_facts"};
  const std::string scene =
      test::data_path(ENGINE_SOURCE_DIR "/content/test-scenes/scene-facts/scene.json",
                      "content/test-scenes/scene-facts/scene.json");
  const std::string ddc = tmp.file("ddc");
  const Output first = run({"facts", scene, "--ddc", ddc});
  REQUIRE_MESSAGE(first.exit_code == 0, first.text);
  JsonValue line;
  REQUIRE_MESSAGE(last_object(first.text, line), first.text);
  CHECK(names(line, "facts") == "specular,stochastic");
  CHECK(integer(line, "meshes") == 3);
  CHECK(integer(line, "opened") == 3);
  CHECK(integer(line, "regions") == 2);
  const JsonValue* written = line.find("written");
  bool wrote = false;
  REQUIRE(written != nullptr);
  REQUIRE(written->get_bool(wrote));
  CHECK(wrote);
  const JsonValue* path = line.find("record");
  REQUIRE(path != nullptr);
  REQUIRE(path->is_string());
  const std::string record_path(path->as_string());

  // The file itself: the union, nothing of the start's (every mesh is the streamed run's), and
  // the two regions in their order, floored on both sides of zero.
  std::string bytes;
  REQUIRE(io::read_file(record_path, bytes) == io::Status::Ok);
  JsonValue record;
  REQUIRE_MESSAGE(parse_json(bytes, record).ok, bytes);
  CHECK(names(record, "facts") == "specular,stochastic");
  CHECK(names(record, "resident").empty());
  CHECK(integer(record, "region_tiles") == 4);
  CHECK(integer(record, "tile_mm") == 32000);
  const JsonValue* regions = record.find("regions");
  REQUIRE(regions != nullptr);
  REQUIRE(regions->is_array());
  REQUIRE(regions->as_array().size() == 2);
  const JsonValue& west = regions->as_array()[0];
  const JsonValue& east = regions->as_array()[1];
  CHECK(integer(west, "x") == -1);
  CHECK(integer(west, "z") == -1);
  CHECK(names(west, "facts") == "specular");
  CHECK(integer(east, "x") == 1);
  CHECK(integer(east, "z") == 0);
  CHECK(names(east, "facts") == "stochastic");
  // Its format, and no path in it (a mesh's name, the scene's): names, integers and booleans.
  const JsonValue* format = record.find("format");
  REQUIRE(format != nullptr);
  REQUIRE(format->is_string());
  CHECK(format->as_string() == "engine.scene_facts/1");
  const bool names_a_file = bytes.find(".gltf") != std::string::npos ||
                            bytes.find("scene.json") != std::string::npos;
  CHECK_FALSE(names_a_file);

  // Again: the same key, the same bytes, and nothing written.
  const Output second = run({"facts", scene, "--ddc", ddc});
  REQUIRE_MESSAGE(second.exit_code == 0, second.text);
  JsonValue again;
  REQUIRE_MESSAGE(last_object(second.text, again), second.text);
  const JsonValue* key_first = line.find("key");
  const JsonValue* key_second = again.find("key");
  REQUIRE(key_first != nullptr);
  REQUIRE(key_second != nullptr);
  CHECK(key_first->as_string() == key_second->as_string());
  bool wrote_again = true;
  REQUIRE(again.find("written") != nullptr);
  REQUIRE(again.find("written")->get_bool(wrote_again));
  CHECK_FALSE(wrote_again);
  std::string bytes_again;
  REQUIRE(io::read_file(record_path, bytes_again) == io::Status::Ok);
  CHECK(bytes_again == bytes);
}

TEST_CASE("engine-content facts: usage and a scene that does not read") {
  const test::TempDir tmp{"engine_content_facts_usage"};
  CHECK(run({"facts"}).exit_code == 2);
  CHECK(run({"facts", tmp.file("scene.json"), "--sideways"}).exit_code == 2);
  CHECK(run({"facts", tmp.file("absent.json"), "--ddc", tmp.file("ddc")}).exit_code == 1);
}

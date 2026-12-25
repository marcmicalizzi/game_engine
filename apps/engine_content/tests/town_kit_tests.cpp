// engine-content town-kit end to end (town_kit_commands.cpp; docs/experiments/static-town.md;
// roadmap W433): small kits written into the test's scratch directory and read back as files. What
// the kit promises whoever measures a load with it: the same files for a seed, no two meshes
// alike, several parts a mesh that meet without a crack, the spread the page states, and an entry
// of its own in the derived-data cache for every mesh. No case opens a device.
#include <core/json/json.h>
#include <core/platform/process.h>
#include <foundation/io/vfs.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace engine;

namespace {

struct Output {
  i32 exit_code = -1;
  std::string text;
};

Output run(const std::vector<std::string>& args) {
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

// Every line of `text` that is a JSON object, in order.
std::vector<JsonValue> json_lines(const std::string& text) {
  std::vector<JsonValue> lines;
  usize at = 0;
  while (at < text.size()) {
    usize end = text.find('\n', at);
    if (end == std::string::npos) end = text.size();
    JsonValue value;
    const std::string line = text.substr(at, end - at);
    if (!line.empty() && line[0] == '{' && parse_json(line, value).ok)
      lines.push_back(std::move(value));
    at = end + 1;
  }
  return lines;
}

std::string file_text(const std::string& path) {
  std::string text;
  if (io::read_file(path, text) != io::Status::Ok) FAIL("cannot read " << path);
  return text;
}

u64 number(const JsonValue& object, std::string_view key) {
  const JsonValue* value = object.find(key);
  u64 out = 0;
  if (value == nullptr || !value->get_u64(out)) FAIL("no whole number called " << key);
  return out;
}

std::string town_stem(u32 index) {
  char name[32];
  std::snprintf(name, sizeof(name), "town-%05u", index);
  return name;
}

std::string mesh_file(const std::string& dir, u32 index, const char* extension) {
  return dir + "/meshes/" + town_stem(index) + extension;
}

using Point = std::array<f32, 3>;

struct PartRead {
  std::vector<Point> positions;
  std::vector<u32> indices;
};

// The parts of a mesh the kit wrote: POSITION and the indices, found through the file's own
// accessors, which are tight here (no stride, no accessor offset).
std::vector<PartRead> read_parts(const std::string& dir, u32 index) {
  std::vector<PartRead> parts;
  JsonValue gltf;
  if (!parse_json(file_text(mesh_file(dir, index, ".gltf")), gltf).ok) {
    FAIL("mesh " << index << " is not JSON");
    return parts;
  }
  const std::string bin = file_text(mesh_file(dir, index, ".bin"));
  const JsonValue& accessors = *gltf.find("accessors");
  const JsonValue& views = *gltf.find("bufferViews");
  auto copy = [&](u64 accessor, void* out, usize bytes) {
    const JsonValue& view = views[static_cast<usize>(
        number(accessors[static_cast<usize>(accessor)], "bufferView"))];
    const usize offset = static_cast<usize>(number(view, "byteOffset"));
    if (number(view, "byteLength") != bytes || offset + bytes > bin.size()) {
      FAIL("mesh " << index << " has a view outside its buffer");
      return;
    }
    std::memcpy(out, bin.data() + offset, bytes);
  };
  const JsonValue& primitives = *(*gltf.find("meshes"))[0].find("primitives");
  for (usize i = 0; i < primitives.size(); ++i) {
    PartRead part;
    const u64 position = number(*primitives[i].find("attributes"), "POSITION");
    const u64 indices = number(primitives[i], "indices");
    part.positions.resize(
        static_cast<usize>(number(accessors[static_cast<usize>(position)], "count")));
    part.indices.resize(
        static_cast<usize>(number(accessors[static_cast<usize>(indices)], "count")));
    copy(position, part.positions.data(), part.positions.size() * sizeof(Point));
    copy(indices, part.indices.data(), part.indices.size() * sizeof(u32));
    parts.push_back(std::move(part));
  }
  return parts;
}

// The page's table (docs/experiments/static-town.md): each class's share of a hundred meshes, and
// the triangles aimed at.
struct Expected {
  const char* name;
  u32 share;
  u64 fewest;
  u64 most;
};
constexpr Expected k_expected[] = {{"shell", 7, 8192, 32768},
                                   {"bay", 18, 4096, 8192},
                                   {"element", 30, 1024, 4096},
                                   {"fitting", 45, 256, 1024}};

}  // namespace

TEST_CASE("engine-content town-kit: a seed's files are the same files, and a small kit starts a "
          "larger one") {
  const test::TempDir tmp("engine_content_town_kit_same");
  const std::string first = tmp.file("first");
  const std::string again = tmp.file("again");
  const std::string fewer = tmp.file("fewer");
  const std::string other = tmp.file("other");
  REQUIRE(run({"town-kit", first, "--meshes", "12"}).exit_code == 0);
  REQUIRE(run({"town-kit", again, "--meshes", "12"}).exit_code == 0);
  REQUIRE(run({"town-kit", fewer, "--meshes", "5"}).exit_code == 0);
  REQUIRE(run({"town-kit", other, "--meshes", "5", "--seed", "7"}).exit_code == 0);
  for (const char* name : {"kit.json", "manifest.json", "scene.json", "camera-path.json",
                           "meshes/ground.bin", "meshes/ground.gltf", "meshes/brick.png"}) {
    CAPTURE(name);
    CHECK(file_text(first + "/" + name) == file_text(again + "/" + name));
  }
  std::set<std::string> buffers;
  for (u32 i = 0; i < 12; ++i) {
    CAPTURE(i);
    const std::string bin = file_text(mesh_file(first, i, ".bin"));
    const std::string gltf = file_text(mesh_file(first, i, ".gltf"));
    CHECK(bin == file_text(mesh_file(again, i, ".bin")));
    CHECK(gltf == file_text(mesh_file(again, i, ".gltf")));
    CHECK_MESSAGE(buffers.insert(bin).second, "a mesh repeats another's geometry");
    if (i < 5) {
      CHECK(bin == file_text(mesh_file(fewer, i, ".bin")));
      CHECK(gltf == file_text(mesh_file(fewer, i, ".gltf")));
      CHECK(bin != file_text(mesh_file(other, i, ".bin")));
    }
  }
  JsonValue record;
  REQUIRE(parse_json(file_text(first + "/kit.json"), record).ok);
  bool complete = false;
  REQUIRE(record.find("complete") != nullptr);
  CHECK((record.find("complete")->get_bool(complete) && complete));
  CHECK(number(record, "meshes") == 12u);
}

TEST_CASE("engine-content town-kit: every mesh is closed over its parts, and every part shares a "
          "border") {
  const test::TempDir tmp("engine_content_town_kit_parts");
  const std::string dir = tmp.file("kit");
  constexpr u32 k_meshes = 24;
  REQUIRE(run({"town-kit", dir, "--meshes", std::to_string(k_meshes)}).exit_code == 0);
  for (u32 i = 0; i < k_meshes; ++i) {
    CAPTURE(i);
    const std::vector<PartRead> parts = read_parts(dir, i);
    CHECK(parts.size() >= 2);
    CHECK(parts.size() <= 5);
    // A directed edge by its two positions, bit for bit, to the part that has it. Closed and wound
    // one way: each is there once, and its opposite too.
    std::map<Point, u32> ids;
    std::map<std::pair<u32, u32>, u32> edges;
    u32 repeated = 0;
    for (u32 part = 0; part < parts.size(); ++part) {
      const PartRead& read = parts[part];
      REQUIRE(read.indices.size() % 3 == 0);
      for (usize t = 0; t < read.indices.size(); t += 3) {
        u32 corner[3] = {0, 0, 0};
        for (usize k = 0; k < 3; ++k) {
          REQUIRE(read.indices[t + k] < read.positions.size());
          const Point& at = read.positions[read.indices[t + k]];
          corner[k] = ids.emplace(at, static_cast<u32>(ids.size())).first->second;
        }
        for (usize k = 0; k < 3; ++k)
          repeated +=
              edges.emplace(std::make_pair(corner[k], corner[(k + 1) % 3]), part).second ? 0u : 1u;
      }
    }
    u32 open = 0;
    std::vector<u32> borders(parts.size(), 0u);
    for (const auto& [edge, part] : edges) {
      const auto opposite = edges.find(std::make_pair(edge.second, edge.first));
      if (opposite == edges.end())
        ++open;
      else if (opposite->second != part)
        ++borders[part];
    }
    CHECK(repeated == 0);
    CHECK(open == 0);
    for (u32 part = 0; part < parts.size(); ++part) {
      CAPTURE(part);
      CHECK(borders[part] >= 3);
    }
  }
}

TEST_CASE("engine-content town-kit: a hundred meshes hold the page's spread, each placed once") {
  const test::TempDir tmp("engine_content_town_kit_spread");
  const std::string dir = tmp.file("kit");
  REQUIRE(run({"town-kit", dir, "--meshes", "100"}).exit_code == 0);
  JsonValue record;
  REQUIRE(parse_json(file_text(dir + "/kit.json"), record).ok);
  const JsonValue* classes = record.find("classes");
  REQUIRE(classes != nullptr);
  u64 triangles = 0;
  for (const Expected& e : k_expected) {
    CAPTURE(e.name);
    const JsonValue* c = classes->find(e.name);
    REQUIRE(c != nullptr);
    CHECK(number(*c, "meshes") == e.share);
    // What is aimed at is rounded to whole cells, at least four by four by two, which moves a mesh
    // by less than a factor of two.
    CHECK(2 * number(*c, "fewest") >= e.fewest);
    CHECK(number(*c, "most") <= 2 * e.most);
    CHECK(number(*c, "fewest") < number(*c, "most"));
    triangles += number(*c, "triangles");
  }
  CHECK(number(record, "triangles") == triangles);

  // The scene: the ground and every mesh, each once, and a manifest of the same files in the order.
  JsonValue scene;
  JsonValue manifest;
  REQUIRE(parse_json(file_text(dir + "/scene.json"), scene).ok);
  REQUIRE(parse_json(file_text(dir + "/manifest.json"), manifest).ok);
  const JsonValue& meshes = *scene.find("meshes");
  const JsonValue& sources = *manifest.find("meshes");
  const JsonValue& instances = *scene.find("instances");
  REQUIRE(meshes.size() == 101);
  REQUIRE(sources.size() == 101);
  REQUIRE(instances.size() == 101);
  for (usize i = 0; i < 101; ++i) {
    CAPTURE(i);
    CHECK(meshes[i].find("path")->as_string() == sources[i].find("source")->as_string());
    CHECK(number(instances[i], "mesh") == i);
  }
}

TEST_CASE("engine-content town-kit: build-all gives every mesh a cache entry of its own, then has "
          "nothing to do") {
  const test::TempDir tmp("engine_content_town_kit_build");
  const std::string dir = tmp.file("kit");
  const std::string ddc = tmp.file("ddc");
  REQUIRE(run({"town-kit", dir, "--meshes", "6"}).exit_code == 0);
  const std::vector<std::string> build = {"build-all", dir + "/manifest.json", "--cache",
                                          "--ddc",     ddc,                    "--no-textures"};
  const Output built = run(build);
  REQUIRE_MESSAGE(built.exit_code == 0, built.text);
  const std::vector<JsonValue> lines = json_lines(built.text);
  REQUIRE(lines.size() == 8);  // the ground, six meshes and the summary
  std::set<u64> keys;
  for (usize i = 0; i + 1 < lines.size(); ++i) {
    CAPTURE(i);
    CHECK(lines[i].find("status")->as_string() == "built");
    CHECK(keys.insert(number(lines[i], "build_key")).second);
    // A part is a material, and both reach the container.
    if (i > 0)
      CHECK(number(lines[i], "materials") == read_parts(dir, static_cast<u32>(i - 1)).size());
  }
  CHECK(number(lines.back(), "built") == 7);
  CHECK(number(lines.back(), "failed") == 0);

  const Output again = run(build);
  REQUIRE_MESSAGE(again.exit_code == 0, again.text);
  const std::vector<JsonValue> second = json_lines(again.text);
  REQUIRE(!second.empty());
  CHECK(number(second.back(), "built") == 0);
  CHECK(number(second.back(), "skipped") == 7);
}

TEST_CASE("engine-content town-kit: the same bytes from every toolchain") {
  const test::TempDir tmp("engine_content_town_kit_golden");
  const std::string dir = tmp.file("kit");
  REQUIRE(run({"town-kit", dir, "--meshes", "12"}).exit_code == 0);
  JsonValue record;
  REQUIRE(parse_json(file_text(dir + "/kit.json"), record).ok);
  REQUIRE(record.find("hash") != nullptr);
  const std::string hash(record.find("hash")->as_string());
  CHECK(hash.size() == 16);
  FAIL("pin owed: kit.json's hash for 12 meshes at the default seed; this build says " << hash);
}

TEST_CASE("engine-content town-kit: a whole kit is left alone, an unfinished one is made again") {
  const test::TempDir tmp("engine_content_town_kit_kept");
  const std::string dir = tmp.file("kit");
  const std::string touched = mesh_file(dir, 1, ".bin");
  auto kept = [](const Output& out) {
    const std::vector<JsonValue> lines = json_lines(out.text);
    bool value = false;
    REQUIRE_MESSAGE((out.exit_code == 0 && lines.size() == 1 && lines[0].find("kept") != nullptr),
                    out.text);
    REQUIRE(lines[0].find("kept")->get_bool(value));
    return value;
  };
  CHECK_FALSE(kept(run({"town-kit", dir, "--meshes", "3"})));
  const std::string whole = file_text(touched);
  // A mark in a mesh says whether the next call wrote it.
  REQUIRE(io::write_file(touched, "mark") == io::Status::Ok);
  CHECK(kept(run({"town-kit", dir, "--meshes", "3"})));
  CHECK(file_text(touched) == "mark");
  // A record without the end of the work is what a call that was stopped leaves.
  JsonValue record;
  REQUIRE(parse_json(file_text(dir + "/kit.json"), record).ok);
  record.set("complete", JsonValue(false));
  REQUIRE(io::write_file(dir + "/kit.json", write_json(record)) == io::Status::Ok);
  CHECK_FALSE(kept(run({"town-kit", dir, "--meshes", "3"})));
  CHECK(file_text(touched) == whole);
  // Another count is another kit.
  CHECK_FALSE(kept(run({"town-kit", dir, "--meshes", "4"})));
}

TEST_CASE("engine-content town-kit: what it refuses") {
  const test::TempDir tmp("engine_content_town_kit_usage");
  const std::string dir = tmp.file("kit");
  CHECK(run({"town-kit"}).exit_code == 2);
  CHECK(run({"town-kit", dir, "--bogus"}).exit_code == 2);
  CHECK(run({"town-kit", dir, "--meshes"}).exit_code == 2);
  CHECK(run({"town-kit", dir, "--meshes", "0"}).exit_code == 2);
  CHECK(run({"town-kit", dir, "--meshes", "12x"}).exit_code == 2);
  CHECK(run({"town-kit", dir, tmp.file("another")}).exit_code == 2);
}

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
#include <functional>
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
    const JsonValue& view =
        views[static_cast<usize>(number(accessors[static_cast<usize>(accessor)], "bufferView"))];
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

// The town's: its shares of thirty meshes, the triangles aimed at, how often each mesh is placed,
// and the parts one may have.
struct ExpectedTown {
  Expected spread;
  u32 copies;
  u64 fewest_parts;
  u64 most_parts;
};
constexpr ExpectedTown k_expected_town[] = {{{"house", 23, 5300, 21200}, 13, 10, 14},
                                            {{"landmark", 1, 18750, 150000}, 1, 10, 14},
                                            {{"small", 6, 150, 600}, 117, 2, 4}};

// A small town: `n` meshes, its pictures no larger than a test needs.
std::vector<std::string> town(const std::string& dir, u32 n) {
  return {"town-kit",       dir, "--setting", "town", "--meshes", std::to_string(n),
          "--picture-side", "16"};
}

// A mesh is closed and wound one way over all its parts, and every part shares a border with
// another.
void check_closed(const std::vector<PartRead>& parts) {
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

std::string kit_hash(const std::string& dir) {
  JsonValue record;
  REQUIRE(parse_json(file_text(dir + "/kit.json"), record).ok);
  REQUIRE(record.find("hash") != nullptr);
  return std::string(record.find("hash")->as_string());
}

}  // namespace

TEST_CASE(
    "engine-content town-kit: a seed's files are the same files, and a small kit starts a "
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

TEST_CASE(
    "engine-content town-kit: every mesh is closed over its parts, and every part shares a "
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
    check_closed(parts);
  }
}

TEST_CASE(
    "engine-content town-kit: the town's houses are closed over ten to fourteen parts, and "
    "the same bytes from every toolchain") {
  const test::TempDir tmp("engine_content_town_kit_houses");
  const std::string dir = tmp.file("kit");
  const std::string fewer = tmp.file("fewer");
  REQUIRE(run(town(dir, 12)).exit_code == 0);
  REQUIRE(run(town(fewer, 3)).exit_code == 0);
  // What the case and its pin rest on: twelve meshes hold every class.
  JsonValue record;
  REQUIRE(parse_json(file_text(dir + "/kit.json"), record).ok);
  const JsonValue* classes = record.find("classes");
  REQUIRE(classes != nullptr);
  constexpr std::pair<const char*, u32> k_premise[] = {{"house", 9}, {"small", 2}, {"landmark", 1}};
  for (const auto& [name, meshes] : k_premise) {
    CAPTURE(std::string(name));  // a pointer is printed as an address
    const JsonValue* c = classes->find(name);
    REQUIRE(c != nullptr);
    REQUIRE(number(*c, "meshes") == meshes);
  }
  std::set<std::string> buffers;
  for (u32 i = 0; i < 12; ++i) {
    CAPTURE(i);
    const std::string bin = file_text(mesh_file(dir, i, ".bin"));
    CHECK_MESSAGE(buffers.insert(bin).second, "a mesh repeats another's geometry");
    if (i < 3) {
      CHECK(bin == file_text(mesh_file(fewer, i, ".bin")));
      CHECK(file_text(mesh_file(dir, i, ".gltf")) == file_text(mesh_file(fewer, i, ".gltf")));
    }
    const std::vector<PartRead> parts = read_parts(dir, i);
    const bool small_piece = i == 2 || i == 9;
    CHECK(parts.size() >= (small_piece ? 2u : 10u));
    CHECK(parts.size() <= (small_piece ? 4u : 14u));
    check_closed(parts);
  }
  // Moving this moves `k_town_kit_version` (town_kit_commands.cpp).
  CHECK(kit_hash(dir) == "ebf4e8f7c107f1cd");
}

TEST_CASE(
    "engine-content town-kit: thirty of the town's meshes hold its spread, placed as often as "
    "a town has them") {
  const test::TempDir tmp("engine_content_town_kit_town");
  const std::string dir = tmp.file("kit");
  REQUIRE(run(town(dir, 30)).exit_code == 0);
  JsonValue record;
  REQUIRE(parse_json(file_text(dir + "/kit.json"), record).ok);
  CHECK(record.find("setting")->as_string() == "town");
  CHECK(number(record, "picture_side") == 16);
  // Sixty to a hundred pictures, in fifteen to twenty-five families.
  const u64 pictures = number(record, "pictures");
  CHECK(pictures >= 60);
  CHECK(pictures <= 100);
  CHECK(number(record, "pictures_named") <= pictures);
  const JsonValue* classes = record.find("classes");
  REQUIRE(classes != nullptr);
  u64 placed = 0;
  for (const ExpectedTown& e : k_expected_town) {
    CAPTURE(e.spread.name);
    const JsonValue* c = classes->find(e.spread.name);
    REQUIRE(c != nullptr);
    CHECK(number(*c, "meshes") == e.spread.share);
    CHECK(number(*c, "placed") == u64{e.spread.share} * e.copies);
    // Rounding to whole cells, twelve an axis or more, moves a house by less than a tenth, and a
    // small piece by less than a factor of two, as above.
    const u64 slack = e.spread.fewest > 1000 ? 1 : 10;  // tenths
    CHECK((10 + slack) * number(*c, "fewest") >= 10 * e.spread.fewest);
    CHECK(10 * number(*c, "most") <= (10 + slack) * e.spread.most);
    CHECK(number(*c, "fewest_parts") >= e.fewest_parts);
    CHECK(number(*c, "most_parts") <= e.most_parts);
    placed += number(*c, "placed");
  }
  CHECK(number(record, "placed") == placed);
  CHECK(5 * placed == 5010);  // of the 150 meshes the setting stands for
  CHECK(number(*classes->find("house"), "triangles") * 2 > number(record, "triangles"));

  // A house's materials are its own library's: each part another one, and a family's colours share
  // its normal and its surface picture. Most houses have thirteen parts.
  std::set<std::string> families;
  std::map<usize, u32> houses_with;
  // Each mesh's class, told from its files: a small piece by its few materials, and the one
  // landmark by the triangles the record gives it.
  const u64 landmark_triangles = number(*classes->find("landmark"), "most");
  std::map<std::string, std::vector<u32>> of_class;
  for (u32 i = 0; i < 30; ++i) {
    CAPTURE(i);
    JsonValue gltf;
    REQUIRE(parse_json(file_text(mesh_file(dir, i, ".gltf")), gltf).ok);
    const JsonValue& materials = *gltf.find("materials");
    const JsonValue& images = *gltf.find("images");
    const JsonValue& textures = *gltf.find("textures");
    auto picture = [&](const JsonValue* reference) {
      REQUIRE(reference != nullptr);
      const JsonValue& texture = textures[static_cast<usize>(number(*reference, "index"))];
      const usize source = static_cast<usize>(number(texture, "source"));
      return std::string(images[source].find("uri")->as_string());
    };
    std::set<std::string> names;
    std::set<std::string> uris;
    for (usize m = 0; m < materials.size(); ++m) {
      const std::string name(materials[m].find("name")->as_string());
      const std::string family = name.substr(0, name.find('-'));
      families.insert(family);
      CHECK_MESSAGE(names.insert(name).second, "two parts share " << name);
      const JsonValue& pbr = *materials[m].find("pbrMetallicRoughness");
      CHECK(picture(pbr.find("baseColorTexture")) == name + ".png");
      CHECK(picture(pbr.find("metallicRoughnessTexture")) == family + "-surface.png");
      CHECK(picture(materials[m].find("occlusionTexture")) == family + "-surface.png");
      CHECK(picture(materials[m].find("normalTexture")) == family + "-normal.png");
    }
    for (usize k = 0; k < images.size(); ++k)
      CHECK(uris.insert(std::string(images[k].find("uri")->as_string())).second);
    if (materials.size() >= 10) ++houses_with[materials.size()];
    u64 triangles = 0;
    for (const PartRead& part : read_parts(dir, i))
      triangles += part.indices.size() / 3;
    of_class[materials.size() < 10             ? "small"
             : triangles == landmark_triangles ? "landmark"
                                               : "house"]
        .push_back(i);
  }
  CHECK(families.size() >= 15);
  CHECK(families.size() <= 25);
  const u32 with_thirteen = houses_with[13];
  for (const auto& [parts, count] : houses_with)
    CHECK_MESSAGE((parts == 13 || count < with_thirteen), count << " houses have " << parts);

  // The scene: every instance under a name of its own, each mesh as often as its class says, and
  // no two houses on a plot.
  JsonValue scene;
  REQUIRE(parse_json(file_text(dir + "/scene.json"), scene).ok);
  const JsonValue& instances = *scene.find("instances");
  REQUIRE(instances.size() == placed + 1);
  std::set<std::string> names;
  std::set<std::pair<f64, f64>> spots;
  std::vector<u32> times(31, 0u);
  for (usize i = 0; i < instances.size(); ++i) {
    CHECK(names.insert(std::string(instances[i].find("name")->as_string())).second);
    ++times[static_cast<usize>(number(instances[i], "mesh"))];
    f64 x = 0.0;
    f64 z = 0.0;
    REQUIRE((*instances[i].find("translation"))[0].get_f64(x));
    REQUIRE((*instances[i].find("translation"))[2].get_f64(z));
    if (i > 0) CHECK_MESSAGE(spots.insert({x, z}).second, "two pieces stand on one spot");
  }
  CHECK(times[0] == 1);
  for (const ExpectedTown& e : k_expected_town) {
    CAPTURE(std::string(e.spread.name));
    const std::vector<u32>& members = of_class[e.spread.name];
    REQUIRE(members.size() == e.spread.share);
    for (const u32 i : members) {
      CAPTURE(i);
      CHECK(times[i + 1] == e.copies);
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
  std::set<usize> geometry;
  for (usize i = 0; i < 101; ++i) {
    CAPTURE(i);
    CHECK(meshes[i].find("path")->as_string() == sources[i].find("source")->as_string());
    CHECK(number(instances[i], "mesh") == i);
    if (i == 0) continue;
    const std::string bin = file_text(mesh_file(dir, static_cast<u32>(i - 1), ".bin"));
    CHECK_MESSAGE(geometry.insert(std::hash<std::string>{}(bin)).second,
                  "a mesh repeats another's geometry");
  }
}

TEST_CASE(
    "engine-content town-kit: build-all gives every mesh a cache entry of its own, then has "
    "nothing to do") {
  const test::TempDir tmp("engine_content_town_kit_build");
  const std::string dir = tmp.file("kit");
  const std::string ddc = tmp.file("ddc");
  REQUIRE(run({"town-kit", dir, "--meshes", "6"}).exit_code == 0);
  const std::vector<std::string> build = {"build-all", dir + "/manifest.json", "--cache", "--ddc",
                                          ddc,         "--no-textures"};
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

TEST_CASE(
    "engine-content town-kit: the town's houses build with their pictures, a material a "
    "part") {
  const test::TempDir tmp("engine_content_town_kit_town_build");
  const std::string dir = tmp.file("kit");
  REQUIRE(run(town(dir, 2)).exit_code == 0);
  const Output built =
      run({"build-all", dir + "/manifest.json", "--cache", "--ddc", tmp.file("ddc")});
  REQUIRE_MESSAGE(built.exit_code == 0, built.text);
  const std::vector<JsonValue> lines = json_lines(built.text);
  REQUIRE(lines.size() == 4);  // the ground, two houses and the summary
  for (u32 i = 0; i < 2; ++i) {
    CAPTURE(i);
    const usize parts = read_parts(dir, i).size();
    CHECK(number(lines[i + 1], "materials") == parts);
    // Every picture the house names was read: built, or the same as one another mesh had built. It
    // names a colour a part, and a normal and a surface picture a family.
    JsonValue gltf;
    REQUIRE(parse_json(file_text(mesh_file(dir, i, ".gltf")), gltf).ok);
    const usize pictures = gltf.find("images")->size();
    REQUIRE(pictures >= parts + 2);
    CHECK(number(lines[i + 1], "images") == pictures);
    const JsonValue* textures = lines[i + 1].find("textures");
    REQUIRE(textures != nullptr);
    CHECK(number(*textures, "built") + number(*textures, "shared") == pictures);
  }
  CHECK(number(lines.back(), "built") == 3);
  CHECK(number(lines.back(), "failed") == 0);
}

TEST_CASE("engine-content town-kit: the same bytes from every toolchain") {
  const test::TempDir tmp("engine_content_town_kit_golden");
  const std::string dir = tmp.file("kit");
  REQUIRE(run({"town-kit", dir, "--meshes", "12"}).exit_code == 0);
  // Moving this moves `k_town_kit_version` (town_kit_commands.cpp).
  CHECK(kit_hash(dir) == "ab1989de2f8b521b");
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
  // Another count is another kit, and so are another setting and pictures of another size.
  CHECK_FALSE(kept(run({"town-kit", dir, "--meshes", "4"})));
  CHECK_FALSE(kept(run({"town-kit", dir, "--meshes", "4", "--picture-side", "16"})));
  CHECK_FALSE(kept(run(town(dir, 4))));
  CHECK(kept(run(town(dir, 4))));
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
  CHECK(run({"town-kit", dir, "--setting"}).exit_code == 2);
  CHECK(run({"town-kit", dir, "--setting", "village"}).exit_code == 2);
  CHECK(run({"town-kit", dir, "--picture-side", "100"}).exit_code == 2);
  CHECK(run({"town-kit", dir, "--picture-side", "8"}).exit_code == 2);
  CHECK(run({"town-kit", dir, "--picture-side", "8192"}).exit_code == 2);
}

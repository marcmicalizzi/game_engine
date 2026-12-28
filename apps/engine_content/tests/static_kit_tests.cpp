// engine-content static-kit end to end (static_kit_commands.cpp; content/test-scenes/static-world/,
// roadmap T130): the kit written into the test's scratch directory, every mesh of it built by the
// ordinary `build` path, and the containers read back with `info`. What this holds is the scene's
// premise — **an imported asset carries nothing a generator adds** — so a world built from the kit
// measures what the renderer does for such an asset: no generator section, no motion or structural
// table, no impostor chain or coverage errors, no seat. The branch cards are alpha-tested and
// two-sided as a bought tree's are, and their cut keeps the share of the card the kit says.
//
// And `piece-kit` (roadmap R546): that the building's placed and merged forms are the same
// triangles in the same places, so a difference between their flights is the clusters' alone.
#include <core/json/json.h>
#include <core/platform/process.h>
#include <foundation/io/vfs.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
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

// The last line that parses as a JSON object: `build` may log before its summary.
bool last_json(const std::string& text, JsonValue& out) {
  usize end = text.size();
  while (end > 0) {
    const usize start = text.rfind('\n', end - 1);
    const usize from = start == std::string::npos ? 0 : start + 1;
    const std::string line = text.substr(from, end - from);
    if (!line.empty() && line[0] == '{' && parse_json(line, out).ok) return true;
    if (start == std::string::npos) break;
    end = start;
  }
  return false;
}

}  // namespace

TEST_CASE("engine-content static-kit: plain glTF meshes that carry nothing a generator adds") {
  const test::TempDir tmp("engine_content_static_kit");
  const std::string dir = tmp.file("kit");
  const Output kit = run({"static-kit", dir});
  REQUIRE_MESSAGE(kit.exit_code == 0, kit.text);
  JsonValue summary;
  REQUIRE_MESSAGE(last_json(kit.text, summary), kit.text);
  const JsonValue* triangles = summary.find("triangles");
  REQUIRE(triangles != nullptr);
  // The shapes the scene's page describes: a ground of 160 x 160 quads, a tree of 117 cards over
  // its wood, 24 cards of shrub, three of grass, a sphere of 48 x 24 facets.
  u64 v = 0;
  CHECK((triangles->find("ground")->get_u64(v) && v == 2u * 160u * 160u));
  CHECK((triangles->find("bush")->get_u64(v) && v == 48u));
  CHECK((triangles->find("grass")->get_u64(v) && v == 6u));
  CHECK((triangles->find("rock")->get_u64(v) && v == 2u * 48u * 24u));
  REQUIRE(triangles->find("tree")->get_u64(v));
  CHECK(v == 2u * 117u + 2u * 16u * 8u + 6u * 2u * 8u * 3u);
  // A branch card is about a third leaf: what a crown prior keyed on the card's own alpha reads.
  f64 coverage = 0.0;
  REQUIRE(summary.find("alpha_coverage")->find("branch-card.png")->get_f64(coverage));
  CHECK(coverage > 0.25);
  CHECK(coverage < 0.6);

  for (const char* stem : {"ground", "tree", "bush", "grass", "rock"}) {
    CAPTURE(stem);
    const std::string out = tmp.file(std::string(stem) + ".clusters");
    const Output built = run({"build", dir + "/" + stem + ".gltf", out, "--no-textures"});
    REQUIRE_MESSAGE(built.exit_code == 0, built.text);
    const Output info = run({"info", out});
    REQUIRE_MESSAGE(info.exit_code == 0, info.text);
    JsonValue read;
    REQUIRE_MESSAGE(last_json(info.text, read), info.text);
    CHECK(read.find("generator") == nullptr);
    CHECK(read.find("seat") == nullptr);
    CHECK(read.find("impostors") == nullptr);
    const JsonValue* sections = read.find("sections");
    REQUIRE(sections != nullptr);
    bool coverage_errors = false;
    for (usize s = 0; s < sections->size(); ++s) {
      const std::string_view name = (*sections)[s].find("name")->as_string();
      CAPTURE(name);
      for (const char* generated :
           {"generator", "motion_parts", "motion_vertices", "structural_parts", "impostors",
            "cover_mask", "sward_vertex", "seat"})
        CHECK(name != generated);
      coverage_errors = coverage_errors || name == "lod_coverage";
    }
    // Coverage errors are no longer a generator's alone (T147's second leg; geometry.md, "Coverage
    // errors for an imported alpha-tested part"): an import whose material is `MASK` carries them,
    // measured from its own mask, and one with none does not. The kit's tree, bush and grass are
    // cards under a masked material; its ground and its rock are opaque.
    const std::string_view kit_mesh = stem;
    CHECK(coverage_errors == (kit_mesh == "tree" || kit_mesh == "bush" || kit_mesh == "grass"));
  }
  CHECK(run({"static-kit"}).exit_code == 2);
  CHECK(run({"static-kit", dir, "--bogus"}).exit_code == 2);
}

namespace {

// --- the building of small pieces (`piece-kit`, roadmap R546) ------------------------------------

using Point = std::array<f64, 3>;

// One triangle on the building's lattice of 1,024ths of a metre: each corner's three numbers in one
// word, 16 bits each, the least corner first and the winding kept, so equal triangles are equal
// keys in whatever order a form wrote its corners. The first word's upper 16 bits are the
// triangle's material (`material_code`), so equal keys are equal in material too.
using TriangleKey = std::array<u64, 3>;

JsonValue read_json(const std::string& path) {
  std::string text;
  REQUIRE_MESSAGE(io::read_file(path, text) == io::Status::Ok, path);
  JsonValue out;
  REQUIRE_MESSAGE(parse_json(text, out).ok, path);
  return out;
}

u64 whole(const JsonValue& object, const char* key) {
  const JsonValue* value = object.find(key);
  REQUIRE_MESSAGE(value != nullptr, key);
  u64 out = 0;
  REQUIRE_MESSAGE(value->get_u64(out), key);
  return out;
}

f64 real(const JsonValue& value) {
  f64 out = 0.0;
  REQUIRE(value.get_f64(out));
  return out;
}

const JsonValue& member(const JsonValue& object, const char* key) {
  const JsonValue* value = object.find(key);
  REQUIRE_MESSAGE(value != nullptr, key);
  return *value;
}

// A material by its name, since a piece's file has the one and a merged one's all three.
u64 material_code(std::string_view name) {
  constexpr std::string_view k_names[] = {"pale stone", "dark stone", "painted metal"};
  for (u64 i = 0; i < std::size(k_names); ++i)
    if (name == k_names[i]) return i;
  FAIL("a material the building does not have: " << std::string(name));
  return 0;
}

// The corners of every triangle of a glTF file the kit wrote, three points a triangle, over all its
// primitives, and each triangle's material; and how many primitives it has.
struct KitMesh {
  std::vector<Point> corners;
  std::vector<u64> materials;  // one a triangle
  usize primitives = 0;
};

KitMesh read_kit_mesh(const std::string& path) {
  const JsonValue gltf = read_json(path);
  std::string bin;
  const std::string bin_path = path.substr(0, path.size() - 5) + ".bin";  // ".gltf"
  REQUIRE_MESSAGE(io::read_file(bin_path, bin) == io::Status::Ok, bin_path);
  const JsonValue& accessors = member(gltf, "accessors");
  const JsonValue& views = member(gltf, "bufferViews");
  // Where an accessor's data starts, once it is known to lie inside the file.
  const auto data_of = [&](const JsonValue& accessor, usize element) {
    const JsonValue& view = views[static_cast<usize>(whole(accessor, "bufferView"))];
    const usize offset = static_cast<usize>(whole(view, "byteOffset"));
    REQUIRE(offset + static_cast<usize>(whole(accessor, "count")) * element <= bin.size());
    return bin.data() + offset;
  };
  KitMesh out;
  const JsonValue& primitives = member(member(gltf, "meshes")[0], "primitives");
  out.primitives = primitives.size();
  for (usize p = 0; p < primitives.size(); ++p) {
    const JsonValue& attributes = member(primitives[p], "attributes");
    const JsonValue& at = accessors[static_cast<usize>(whole(attributes, "POSITION"))];
    const JsonValue& order = accessors[static_cast<usize>(whole(primitives[p], "indices"))];
    const char* positions = data_of(at, 12);
    const char* indices = data_of(order, 4);
    const u64 vertices = whole(at, "count");
    const u64 count = whole(order, "count");
    const JsonValue& material =
        member(gltf, "materials")[static_cast<usize>(whole(primitives[p], "material"))];
    out.materials.insert(out.materials.end(), static_cast<usize>(count / 3),
                         material_code(member(material, "name").as_string()));
    bool in_range = true;
    for (u64 i = 0; i < count; ++i) {
      u32 index = 0;
      std::memcpy(&index, indices + i * 4, 4);
      if (index >= vertices) {
        in_range = false;
        break;
      }
      f32 v[3];
      std::memcpy(v, positions + usize{index} * 12, 12);
      out.corners.push_back(
          Point{static_cast<f64>(v[0]), static_cast<f64>(v[1]), static_cast<f64>(v[2])});
    }
    REQUIRE(in_range);
  }
  return out;
}

// What one of the kit's scenes draws of the building.
struct KitForm {
  std::vector<TriangleKey> triangles;  // sorted
  usize instances = 0;
  usize meshes = 0;
  usize primitives = 0;
  f64 farthest_off = 0.0;  // of a corner from its lattice point, in steps
};

// Every instance's corners in the scene, by its translation and its turn about +y, then turned back
// by the building's own `turn_deg`, and rounded to the lattice. The ground and the core, which
// stand in every scene alike, are left out.
KitForm read_form(const std::string& dir, const std::string& stem, f64 turn_deg) {
  constexpr f64 k_radians = 3.14159265358979323846 / 180.0;
  const JsonValue scene = read_json(dir + "/" + stem + ".json");
  const JsonValue& meshes = member(scene, "meshes");
  const JsonValue& instances = member(scene, "instances");
  KitForm out;
  std::vector<KitMesh> loaded(meshes.size());
  std::vector<bool> of_building(meshes.size(), false);
  for (usize m = 0; m < meshes.size(); ++m) {
    const std::string path(member(meshes[m], "path").as_string());
    if (path.rfind("setting/", 0) == 0) continue;
    of_building[m] = true;
    loaded[m] = read_kit_mesh(dir + "/" + path);
    ++out.meshes;
    out.primitives += loaded[m].primitives;
  }
  const f64 back_c = std::cos(turn_deg * k_radians);
  const f64 back_s = std::sin(turn_deg * k_radians);
  bool in_word = true;
  for (usize i = 0; i < instances.size(); ++i) {
    const usize m = static_cast<usize>(whole(instances[i], "mesh"));
    REQUIRE(m < loaded.size());
    if (!of_building[m]) continue;
    ++out.instances;
    const JsonValue& at = member(instances[i], "translation");
    const Point origin{real(at[0]), real(at[1]), real(at[2])};
    const f64 yaw = real(member(instances[i], "yaw_deg")) * k_radians;
    const f64 c = std::cos(yaw);
    const f64 s = std::sin(yaw);
    const std::vector<Point>& corners = loaded[m].corners;
    for (usize t = 0; t + 2 < corners.size(); t += 3) {
      TriangleKey key{};
      for (usize k = 0; k < 3; ++k) {
        const Point& p = corners[t + k];
        const f64 x = p[0] * c + p[2] * s + origin[0];
        const f64 z = p[2] * c - p[0] * s + origin[2];
        const Point q{x * back_c - z * back_s, p[1] + origin[1], z * back_c + x * back_s};
        for (const f64 v : q) {
          const f64 steps = v * 1024.0;
          const f64 rounded = std::floor(steps + 0.5);
          const f64 off = std::fabs(steps - rounded);
          out.farthest_off = off > out.farthest_off ? off : out.farthest_off;
          in_word = in_word && rounded > -32768.0 && rounded < 32768.0;
          key[k] = key[k] << 16 | static_cast<u64>(static_cast<i64>(rounded) + 32768);
        }
      }
      const auto least = std::min_element(key.begin(), key.end());
      std::rotate(key.begin(), least, key.end());
      key[0] |= loaded[m].materials[t / 3] << 48;
      out.triangles.push_back(key);
    }
  }
  REQUIRE(in_word);
  std::sort(out.triangles.begin(), out.triangles.end());
  return out;
}

}  // namespace

TEST_CASE("engine-content piece-kit: one building in five forms over the same triangles") {
  // **The counts, by hand.** 4 facades of 12 storeys by 14 bays: 672 pieces. A piece whose face is
  // n quads a side has 2 n^2 of them in front, 8 n round its four sides and 2 behind; n is 9, 11,
  // 15, 19 with one pane and 11, 13, 17, 21 with three, so
  //   236 + 332 + 572 + 876 + 332 + 444 + 716 + 1052 = 4,560 triangles over one material's eight
  // kinds, 13,680 over the 24, and with each kind standing 672 / 24 = 28 times, 383,040.
  // A merged mesh is 3 storeys of 7 bays, so 4 bands by 2 halves by 4 facades is 32 of them, with 3
  // primitives each where a primitive is a material, 96, and 21 where it is a piece, 672.
  constexpr usize k_triangles = 383040;
  const test::TempDir tmp("engine_content_piece_kit");
  const std::string dir = tmp.file("kit");
  const Output kit = run({"piece-kit", dir});
  REQUIRE_MESSAGE(kit.exit_code == 0, kit.text);
  JsonValue summary;
  REQUIRE_MESSAGE(last_json(kit.text, summary), kit.text);
  CHECK(whole(summary, "pieces") == 672);
  CHECK(whole(summary, "kinds") == 24);
  const f64 turn = real(member(summary, "turn_deg"));
  CHECK(turn == 16.11);

  struct Expected {
    const char* stem;
    f64 turn;
    usize meshes, instances, primitives;
  };
  const Expected forms[] = {{"placed", turn, 24, 672, 24},
                            {"merged", turn, 32, 32, 96},
                            {"split", turn, 32, 32, 672},
                            {"placed-straight", 0.0, 24, 672, 24},
                            {"merged-straight", 0.0, 32, 32, 96}};
  std::vector<TriangleKey> first;
  for (const Expected& form : forms) {
    CAPTURE(std::string(form.stem));
    const JsonValue& said = member(member(summary, "forms"), form.stem);
    const KitForm read = read_form(dir, form.stem, form.turn);
    CHECK(read.meshes == form.meshes);
    CHECK(read.instances == form.instances);
    CHECK(read.primitives == form.primitives);
    CHECK(read.triangles.size() == k_triangles);
    CHECK(whole(said, "meshes") == form.meshes);
    CHECK(whole(said, "instances") == form.instances);
    CHECK(whole(said, "primitives") == form.primitives);
    CHECK(whole(said, "triangles") == k_triangles);
    // A baked corner is a float under 32 m, off by at most half its step, 9.5e-7 m; turned back,
    // by 1.24 of that (the turn's cosine and sine added), 1.2e-3 of a lattice step. Far from the
    // half step where two corners could be taken for one another.
    CHECK(read.farthest_off < 0.01);
    // The same triangles in the same places and the same materials, whoever holds them.
    if (first.empty())
      first = read.triangles;
    else
      CHECK(read.triangles == first);
  }
  // No two of them are one triangle twice.
  CHECK(std::adjacent_find(first.begin(), first.end()) == first.end());

  // What it writes names no place on the machine it was written on.
  for (const char* file : {"placed.json", "merged.json", "camera-held.json", "camera-path.json",
                           "camera-held-straight.json", "camera-path-straight.json",
                           "merged/facade-0-0.gltf", "pieces/piece-00.gltf"}) {
    CAPTURE(std::string(file));
    std::string text;
    REQUIRE(io::read_file(dir + "/" + file, text) == io::Status::Ok);
    CHECK(text.find(dir) == std::string::npos);
  }
  CHECK(run({"piece-kit"}).exit_code == 2);
  CHECK(run({"piece-kit", dir, "--bogus"}).exit_code == 2);
}

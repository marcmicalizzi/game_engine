// engine-content flora end to end (docs/subsystems/flora.md, "The build"; apps.md): a flora file
// written into the test's scratch directory, built into a named container and into a derived-data
// root, built again as a cache hit, read back by `info` with what generated it; the key's
// canonicalization; a sward cook's cover figures (G255); and, without the capability, the refusal.
#include <core/json/json.h>
#include <core/platform/process.h>
#if ENGINE_CONTENT_FLORA
#include <domain/flora/flora.h>
#include <domain/flora/sward.h>
#endif

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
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

void write_text(const std::string& path, const std::string& text) {
  std::ofstream out(path, std::ios::binary);
  out << text;
}

}  // namespace

#if ENGINE_CONTENT_FLORA

namespace {

JsonValue line_of(const Output& o) {
  JsonValue v;
  REQUIRE_MESSAGE(parse_json(o.text, v).ok, o.text);
  return v;
}

u64 number(const JsonValue& object, const char* key) {
  u64 v = 0;
  const JsonValue* value = object.find(key);
  return value != nullptr && value->get_u64(v) ? v : ~u64{0};
}

bool flag(const JsonValue& object, const char* key) {
  const JsonValue* value = object.find(key);
  return value != nullptr && value->is_bool() && value->as_bool();
}

// A small palm, so a debug build makes it in a moment; the build is the same code at any size.
constexpr const char* k_palm =
    "{\"species\":\"date_palm\",\"palm\":{\"seed\":7,\"height_m\":6,\"frond_count\":8,"
    "\"leaflet_count\":16,\"dead_skirt_fronds\":3,\"triangle_budget\":12000}}";

}  // namespace

TEST_CASE("engine-content flora: root tree binding is keyed and changes with the trunk") {
  const test::TempDir tmp("engine_content_root_stem");
  REQUIRE(tmp.ok());
  const std::string roots = tmp.file("roots.flora.json");
  const std::string tree = tmp.file("tree.flora.json");
  const std::string output = tmp.file("roots.clusters");
  write_text(roots, R"({"species":"roots","roots":{"max_radius_m":2}})");
  write_text(tree, R"({"species":"oak","tree":{"height_m":8,"trunk_radius_m":0.3}})");
  const Output first = run({"flora", roots, output, "--root-tree", tree, "--no-materials"});
  REQUIRE_MESSAGE(first.exit_code == 0, first.text);
  const auto a = line_of(first);
  CHECK(number(a, "flora_version") == 3);
  const Output second = run({"flora", roots, output, "--root-tree", tree, "--no-materials"});
  REQUIRE_MESSAGE(second.exit_code == 0, second.text);
  CHECK(flag(line_of(second), "cached"));
  write_text(tree, R"({"species":"oak","tree":{"height_m":8,"trunk_radius_m":0.4}})");
  const Output changed = run({"flora", roots, output, "--root-tree", tree, "--no-materials"});
  REQUIRE_MESSAGE(changed.exit_code == 0, changed.text);
  CHECK(number(line_of(changed), "build_key") != number(a, "build_key"));
  CHECK(run({"flora", tree, output, "--root-tree", tree}).exit_code == 2);
  CHECK(run({"flora", roots, output, "--root-tree"}).exit_code == 2);
}
TEST_CASE(
    "engine-content flora: built once per parameter set, through a named output and the cache") {
  const test::TempDir tmp("engine_content_flora");
  REQUIRE(tmp.ok());
  const std::string params = tmp.file("small.flora.json");
  write_text(params, k_palm);

  // A named output, then the same again: the second finds the identity it would write.
  const std::string out = tmp.file("small.clusters");
  const Output first = run({"flora", params, out});
  REQUIRE_MESSAGE(first.exit_code == 0, first.text);
  const JsonValue a = line_of(first);
  CHECK_FALSE(flag(a, "cached"));
  CHECK(number(a, "triangles") > 1000);
  CHECK(number(a, "triangles") <= 12000);
  CHECK(number(a, "materials") == 3);
  REQUIRE(a.find("budget") != nullptr);
  const Output second = run({"flora", params, out});
  REQUIRE_MESSAGE(second.exit_code == 0, second.text);
  const JsonValue b = line_of(second);
  CHECK(flag(b, "cached"));
  CHECK(number(b, "build_key") == number(a, "build_key"));
  CHECK(number(b, "clusters") == number(a, "clusters"));

  // Into a derived-data root, at the key's path, and a hit the second time.
  const std::string ddc = tmp.file("ddc");
  const Output cache_first = run({"flora", params, "--ddc", ddc});
  REQUIRE_MESSAGE(cache_first.exit_code == 0, cache_first.text);
  const JsonValue c = line_of(cache_first);
  CHECK_FALSE(flag(c, "cached"));
  CHECK(number(c, "build_key") == number(a, "build_key"));
  const JsonValue* path = c.find("path");
  REQUIRE(path != nullptr);
  CHECK(std::string(path->as_string()).find("clusters") != std::string::npos);
  const Output cache_second = run({"flora", params, "--ddc", ddc});
  REQUIRE_MESSAGE(cache_second.exit_code == 0, cache_second.text);
  CHECK(flag(line_of(cache_second), "cached"));

  // `info` says what made it: the generator, the species and the canonical parameters.
  const Output info = run({"info", out});
  REQUIRE_MESSAGE(info.exit_code == 0, info.text);
  const JsonValue i = line_of(info);
  const JsonValue* generator = i.find("generator");
  REQUIRE_MESSAGE(generator != nullptr, info.text);
  CHECK(std::string(generator->find("name")->as_string()) == "flora");
  CHECK(std::string(generator->find("kind")->as_string()) == "date_palm");
  const JsonValue* palm = generator->find("params")->find("palm");
  REQUIRE(palm != nullptr);
  CHECK(number(*palm, "seed") == 7);
  CHECK(number(*palm, "frond_count") == 8);
  // Every parameter is there, the defaults the file left out included.
  CHECK(palm->find("frond_droop") != nullptr);
}

// A branching species' line says what its crown is (flora.md, "Allometry"): the twigs, the orders,
// the cards and the realised leaf area index, within a fifth of the field's on a small broadleaf.
TEST_CASE("engine-content flora: a broadleaf's line reports its crown and its leaf area index") {
  const test::TempDir tmp("engine_content_flora_crown");
  REQUIRE(tmp.ok());
  const std::string params = tmp.file("young.flora.json");
  write_text(params,
             "{\"species\":\"broadleaf\",\"broadleaf\":{\"height_m\":6,"
             "\"leaf_area_index\":4,\"triangle_budget\":30000}}");
  const Output built = run({"flora", params, tmp.file("young.clusters")});
  REQUIRE_MESSAGE(built.exit_code == 0, built.text);
  const JsonValue line = line_of(built);
  const JsonValue* crown = line.find("crown");
  REQUIRE_MESSAGE(crown != nullptr, built.text);
  CHECK(number(*crown, "twigs") > 100);
  CHECK(number(*crown, "orders") >= 4);
  CHECK(number(*crown, "merge_level") == 0);
  f64 lai = 0.0;
  REQUIRE(crown->find("leaf_area_index") != nullptr);
  REQUIRE(crown->find("leaf_area_index")->get_f64(lai));
  CHECK(lai > 3.2);
  CHECK(lai < 4.8);
}

TEST_CASE("engine-content flora: the key is the parameters, not the file's spelling of them") {
  const test::TempDir tmp("engine_content_flora_key");
  REQUIRE(tmp.ok());
  const std::string a = tmp.file("a.flora.json");
  const std::string b = tmp.file("b.flora.json");
  const std::string c = tmp.file("c.flora.json");
  write_text(a, k_palm);
  // The same parameters, spaced and ordered differently and with a default spelled out.
  write_text(b,
             "{\n  \"palm\": {\"triangle_budget\": 12000, \"dead_skirt_fronds\": 3,\n"
             "    \"leaflet_count\": 16, \"frond_count\": 8, \"height_m\": 6.0, \"seed\": 7,\n"
             "    \"curve\": 0.5},\n  \"species\": \"date_palm\"\n}\n");
  // Another seed: another palm.
  write_text(c,
             "{\"species\":\"date_palm\",\"palm\":{\"seed\":8,\"height_m\":6,\"frond_count\":8,"
             "\"leaflet_count\":16,\"dead_skirt_fronds\":3,\"triangle_budget\":12000}}");
  const Output ra = run({"flora", a, tmp.file("a.clusters")});
  const Output rb = run({"flora", b, tmp.file("b.clusters")});
  const Output rc = run({"flora", c, tmp.file("c.clusters")});
  REQUIRE_MESSAGE(ra.exit_code == 0, ra.text);
  REQUIRE_MESSAGE(rb.exit_code == 0, rb.text);
  REQUIRE_MESSAGE(rc.exit_code == 0, rc.text);
  CHECK(number(line_of(ra), "build_key") == number(line_of(rb), "build_key"));
  CHECK(number(line_of(ra), "build_key") != number(line_of(rc), "build_key"));

  // A parameter out of range, an unknown field and an unknown species are refused with a sentence.
  write_text(c, "{\"species\":\"date_palm\",\"palm\":{\"height_m\":90}}");
  const Output range = run({"flora", c, tmp.file("x.clusters")});
  CHECK(range.exit_code == 1);
  write_text(c, "{\"species\":\"date_palm\",\"palm\":{\"heigth_m\":9}}");
  CHECK(run({"flora", c, tmp.file("x.clusters")}).exit_code == 1);
  write_text(c, "{\"species\":\"baobab\"}");
  CHECK(run({"flora", c, tmp.file("x.clusters")}).exit_code == 1);
  CHECK(run({"flora", c}).exit_code == 2);
}

// docs/subsystems/materials.md: `--materials` names the pack a part with no set falls back to,
// which moves the key and names the pack's images; `--no-materials` is the flat palm. The pack's
// images are not there, so the texture step finds them missing — a warning, as a glTF's missing
// image is, and the build still succeeds.
TEST_CASE("engine-content flora: a material pack's roles fill the parts and move the key") {
  const test::TempDir tmp("engine_content_flora_pack");
  REQUIRE(tmp.ok());
  const std::string params = tmp.file("palm.flora.json");
  write_text(params, k_palm);
  const std::string pack_dir = tmp.file("pack");
  REQUIRE(std::filesystem::create_directories(tmp.native_file("pack")));
  write_text(pack_dir + "/pack.json",
             R"({"format":"engine.materials.pack/1","name":"stand-in","version":"7","roles":{)"
             R"("palm/bark":{"tile_m":0.35,"normal_convention":"opengl","maps":{)"
             R"("base_color":{"file":"b/c.png"},"normal":{"file":"b/n.png"},)"
             R"("roughness":{"file":"b/r.png"},"metallic":{"file":"b/m.png"},)"
             R"("height":{"file":"b/h.png"}}}}})");
  const Output plain = run({"flora", params, "--ddc", tmp.file("ddc"), "--no-materials"});
  REQUIRE_MESSAGE(plain.exit_code == 0, plain.text);
  const Output packed = run({"flora", params, "--ddc", tmp.file("ddc"), "--materials", pack_dir});
  REQUIRE_MESSAGE(packed.exit_code == 0, packed.text);
  const JsonValue a = line_of(plain);
  const JsonValue b = line_of(packed);
  CHECK(number(a, "images") == 0);
  CHECK(number(b, "images") == 3);
  CHECK(number(a, "source_hash") == number(b, "source_hash"));
  CHECK(number(a, "build_key") != number(b, "build_key"));
  const JsonValue* pack = b.find("pack");
  REQUIRE(pack != nullptr);
  REQUIRE(pack->is_string());
  CHECK(pack->as_string() == "stand-in 7");
  const JsonValue* textures = b.find("textures");
  REQUIRE(textures != nullptr);
  CHECK(flag(*textures, "enabled"));
}

// G255 (grass-kinds.md, section 6, "The measure"): a sward cook writes into its provenance the
// canopy's cover from straight above that its ground stands for, and the drawn leaves a square
// metre this recipe's leaf would need to reach it. A small patch is cooked, and both keys (and the
// drawn cover they rest on) are held to what flora's own helpers give for the same recipe: the
// solve, the bake over the form's floor, and the gap law's count.
TEST_CASE("engine-content flora: a sward cook's provenance holds its cover target (G255)") {
  const test::TempDir tmp("engine_content_sward_cover");
  REQUIRE(tmp.ok());
  // Cocksfoot is broad-leaved, so even a few drawn leaves hide some ground and a count follows.
  const std::string recipe =
      R"({"species":"sward","sward":{"species":"cocksfoot","seed":8801,"blades_m2":64,)"
      R"("growth":1}})";
  const std::string params = tmp.file("patch.flora.json");
  write_text(params, recipe);
  const std::string out_dir = tmp.file("sward");
  const Output built = run(
      {"flora", params, tmp.file("patch.clusters"), "--no-materials", "--sward-assets", out_dir});
  REQUIRE_MESSAGE(built.exit_code == 0, built.text);
  std::ifstream in(out_dir + "/provenance.json", std::ios::binary);
  REQUIRE(in.good());
  const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  JsonValue provenance;
  REQUIRE_MESSAGE(parse_json(text, provenance).ok, text);

  // The same recipe through the helpers the cook calls, with the cook's floor and no pack.
  flora::FloraFile file;
  std::string error;
  REQUIRE_MESSAGE(flora::read_flora_file(recipe, file, error), error);
  assets::MeshData mesh;
  flora::Motion motion;
  flora::TreeLevels levels;
  flora::TreeReport report;
  REQUIRE_MESSAGE(flora::solve_sward(file.sward, mesh, &report, &error, &motion, &levels), error);
  flora::SwardFloor bed = flora::sward_default_floor(flora::sward_recipe_form(file.sward));
  bed.seed = file.sward.seed ^ (static_cast<u64>(file.sward.variant) << 48);
  flora::SwardGround ground;
  REQUIRE_MESSAGE(flora::bake_sward_ground_over(file.sward, mesh, levels,
                                                static_cast<f64>(report.leaf_area_index), bed, 256,
                                                ground, &error),
                  error);
  REQUIRE(ground.blade_cover > 0);  // a count follows only where the drawn leaves hide something
  const f64 drawn =
      static_cast<f64>(report.sprays) / static_cast<f64>(file.sward.cell_m * file.sward.cell_m);
  const f64 needed = flora::sward_blades_for_cover(drawn, ground.blade_cover, ground.target_cover);
  // A key the cook did not write reads as -1, which no cover and no count is.
  const auto written = [&provenance](const char* name) {
    f64 v = -1;
    const JsonValue* found = provenance.find(name);
    return found != nullptr && found->get_f64(v) ? v : -1.0;
  };
  CHECK(written("blade_cover_from_above") == doctest::Approx(ground.blade_cover).epsilon(1e-12));
  CHECK(written("target_cover_from_above") == doctest::Approx(ground.target_cover).epsilon(1e-12));
  CHECK(written("blades_m2_for_target_cover") == doctest::Approx(needed).epsilon(1e-12));
  // G298 (docs/experiments/sward-leaf-floor.md): the leaves and triangles a patch beside the
  // cover, and the floor they were drawn to (the engine's, for a recipe that names none).
  CHECK(written("rendered_blades") == static_cast<f64>(report.sprays));
  CHECK(written("near_triangles") == static_cast<f64>(levels.leaf_index_end / 3));
  CHECK(written("leaf_floor_m") == doctest::Approx(flora::k_sward_leaf_floor_m).epsilon(1e-12));
  CHECK(written("drawn_width_scale") ==
        doctest::Approx(flora::sward_drawn_width_scale(file.sward)).epsilon(1e-12));
  // G246 (docs/experiments/sward-band-by-leaf-width.md): the width a placement entry's band reads.
  CHECK(written("drawn_leaf_width_mm") ==
        doctest::Approx(1000.0 * flora::sward_drawn_leaf_width_m(file.sward)).epsilon(1e-12));
}

// G275 (docs/experiments/grass-sward.md, "The far card's steps (G275)"): a recipe that names
// `card_steps` cooks that many thinner cards beside `distance.clusters`, the top sixteenths, and
// says in its provenance what each kept; one that names none writes none and says nothing.
TEST_CASE("engine-content flora: a sward cook writes the far card's steps it is asked for (G275)") {
  const test::TempDir tmp("engine_content_sward_steps");
  REQUIRE(tmp.ok());
  const auto cook = [&tmp](const char* name, const char* steps) {
    const std::string params = tmp.file(std::string(name) + ".flora.json");
    write_text(params, std::string(R"({"species":"sward","sward":{"seed":8801,"blades_m2":64,)") +
                           R"("card_px":32,"fit_lods":false)" + steps + "}}");
    const std::string dir = tmp.file(name);
    const Output built = run({"flora", params, tmp.file(std::string(name) + ".clusters"),
                              "--no-materials", "--sward-assets", dir});
    REQUIRE_MESSAGE(built.exit_code == 0, built.text);
    return dir;
  };
  const std::string none = cook("none", ""), some = cook("some", R"(,"card_steps":2)");
  const auto bytes = [](const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  };
  CHECK_FALSE(std::filesystem::exists(none + "/distance-s15.clusters"));
  CHECK_FALSE(std::filesystem::exists(some + "/distance-s13.clusters"));
  CHECK(bytes(none + "/provenance.json").find("card_steps") == std::string::npos);
  JsonValue provenance;
  REQUIRE(parse_json(bytes(some + "/provenance.json"), provenance).ok);
  const JsonValue* steps = provenance.find("card_steps");
  REQUIRE(steps != nullptr);
  REQUIRE(steps->is_array());
  REQUIRE(steps->size() == 2);
  u64 groups = 0;
  for (usize i = 0; i < 2; ++i) {
    const JsonValue& row = (*steps)[i];
    CHECK(number(row, "sixteenths") == 14 + i);
    CHECK(number(row, "triangles") == 6 * number(row, "groups"));
    CHECK(number(row, "groups") >= groups);  // the finer step holds the coarser one's groups
    groups = number(row, "groups");
    const std::string path = some + (i == 0 ? "/distance-s14.clusters" : "/distance-s15.clusters");
    const Output info = run({"info", path});
    CHECK_MESSAGE(info.exit_code == 0, info.text);
  }
}

// G168 (docs/experiments/meadow-community.md, "The wet margin's colour (G168)"): a cook of a recipe
// that names its ground's wetness bakes over that ground's floor, and its provenance says so.
TEST_CASE("engine-content flora: a wet recipe's floor is the wet ground's (G168)") {
  const test::TempDir tmp("engine_content_sward_wet");
  REQUIRE(tmp.ok());
  const std::string recipe =
      R"({"species":"sward","sward":{"species":"cocksfoot","seed":8801,"blades_m2":64,)"
      R"("growth":1,"site_wet":0.5}})";
  const std::string params = tmp.file("patch.flora.json");
  write_text(params, recipe);
  const std::string out_dir = tmp.file("sward");
  const Output built = run(
      {"flora", params, tmp.file("patch.clusters"), "--no-materials", "--sward-assets", out_dir});
  REQUIRE_MESSAGE(built.exit_code == 0, built.text);
  std::ifstream in(out_dir + "/provenance.json", std::ios::binary);
  REQUIRE(in.good());
  const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  JsonValue provenance;
  REQUIRE_MESSAGE(parse_json(text, provenance).ok, text);
  flora::FloraFile file;
  std::string error;
  REQUIRE_MESSAGE(flora::read_flora_file(recipe, file, error), error);
  const flora::SwardFloor bed =
      flora::sward_default_floor(flora::sward_recipe_form(file.sward), .5);
  const auto written = [](const JsonValue& from, const char* name) {
    f64 v = -1;
    const JsonValue* found = from.find(name);
    return found != nullptr && found->get_f64(v) ? v : -1.0;
  };
  const JsonValue* under = provenance.find("floor");
  REQUIRE(under != nullptr);
  CHECK(written(*under, "site_wet") == doctest::Approx(.5).epsilon(1e-12));
  CHECK(written(*under, "moss") == doctest::Approx(bed.mix.moss).epsilon(1e-12));
  CHECK(written(*under, "soil") == doctest::Approx(bed.mix.soil).epsilon(1e-12));
  CHECK(written(provenance, "standing_dead") ==
        doctest::Approx(bed.standing_dead).epsilon(1e-12));
}

namespace {
struct SectionHash {
  u32 kind;
  u64 hash;
};
// A cooked container's sections as `info` hashes them, less the three that name the build rather
// than its bytes: the source path (14), the source's hash with the build key over it (15), and the
// generator's record of the recipe's parameters (34, where a floor named is written and none is
// not), which differ whenever the recipe's text does.
std::vector<SectionHash> cooked_sections(const test::TempDir& tmp, const char* name,
                                         const std::string& recipe) {
  const std::string params = tmp.file(std::string(name) + ".flora.json");
  const std::string out = tmp.file(std::string(name) + ".clusters");
  write_text(params, recipe);
  const Output built = run({"flora", params, out, "--no-materials"});
  REQUIRE_MESSAGE(built.exit_code == 0, built.text);
  const Output info = run({"info", out});
  REQUIRE_MESSAGE(info.exit_code == 0, info.text);
  const JsonValue summary = line_of(info);
  const JsonValue* sections = summary.find("sections");
  REQUIRE(sections != nullptr);
  REQUIRE(sections->is_array());
  std::vector<SectionHash> got;
  for (usize i = 0; i < sections->size(); ++i) {
    const u64 kind = number((*sections)[i], "kind");
    const u64 hash = number((*sections)[i], "hash");
    REQUIRE(kind != ~u64{0});
    if (kind == 14 || kind == 15 || kind == 34) continue;
    got.push_back(SectionHash{static_cast<u32>(kind), hash});
  }
  return got;
}
std::string section_table(const std::vector<SectionHash>& sections) {
  std::string table;
  for (const SectionHash& s : sections) {
    char line[64];
    std::snprintf(line, sizeof(line), "    {%u, 0x%016llxull},\n", s.kind,
                  static_cast<unsigned long long>(s.hash));
    table += line;
  }
  return table;
}
bool same_sections(const std::vector<SectionHash>& a, const std::vector<SectionHash>& b) {
  bool same = a.size() == b.size();
  for (usize i = 0; same && i < a.size(); ++i)
    same = a[i].kind == b[i].kind && a[i].hash == b[i].hash;
  return same;
}
}  // namespace

// G302 (docs/experiments/sward-leaf-floor.md, "The rule: 8 mm, 5 mm where the sward is short"):
// the engine's near-leaf floor is 8 mm, or 5 mm for a sward under 10 cm, so a recipe that names no
// floor cooks the bytes one naming the floor the rule chose cooks, and one naming G265's 2.5 mm,
// the least a recipe may name, cooks the bytes the engine's floor cooked before G302. Red fescue
// (0.75 mm at its mean, grown to 21.5 cm here) is widened at every floor, 3.33, 6.67 and 10.67
// times; mown to 5 cm it is short. The old bytes' recipe names G248's `card_tile_coverage` false
// as well since G266 made true the default (batch 100): on, the card atlas's colour record moves
// and section 32 with it, and off is the atlas the old binary built.
TEST_CASE("engine-content flora: a sward naming no floor cooks the rule's bytes, 2.5 mm the old") {
  const test::TempDir tmp("engine_content_sward_floor");
  REQUIRE(tmp.ok());
  const auto recipe = [](const char* floor) {
    return std::string(R"({"species":"sward","sward":{"species":"red_fescue","seed":8801,)") +
           R"("blades_m2":256,"card_px":32)" + floor + "}}";
  };
  const auto none = cooked_sections(tmp, "none", recipe(""));
  const auto eight = cooked_sections(tmp, "eight", recipe(R"(,"leaf_floor_mm":8)"));
  const auto least = cooked_sections(
      tmp, "least", recipe(R"(,"leaf_floor_mm":2.5,"card_tile_coverage":false)"));
  REQUIRE(!none.empty());
  CHECK_MESSAGE(same_sections(none, eight), "no floor:\n"
                                                << section_table(none) << "8 mm:\n"
                                                << section_table(eight));
  CHECK_FALSE(same_sections(none, least));
  // The mown ones with the cook's coverage fit off, which is most of a cook's time and decides
  // nothing the floor does.
  const auto mown =
      cooked_sections(tmp, "mown", recipe(R"(,"fit_lods":false,"cut_height_m":0.05)"));
  const auto mown_five = cooked_sections(
      tmp, "mown_five", recipe(R"(,"fit_lods":false,"cut_height_m":0.05,"leaf_floor_mm":5)"));
  const auto mown_eight = cooked_sections(
      tmp, "mown_eight", recipe(R"(,"fit_lods":false,"cut_height_m":0.05,"leaf_floor_mm":8)"));
  CHECK_MESSAGE(same_sections(mown, mown_five), "mown, no floor:\n"
                                                    << section_table(mown) << "5 mm:\n"
                                                    << section_table(mown_five));
  CHECK_FALSE(same_sections(mown, mown_eight));
  // The recipe that names no floor, cooked by batch 95's gated engine-content (main 08f994c3a,
  // the engine's floor 2.5 mm) on 2026-12-15 and read by its `info`: every section but 14, 15
  // and 34 (<L>\coordinator\b96\G302\scripts\before.ps1, outside the repository).
  const std::vector<SectionHash> before_g302 = {
      {1, 251154442077367932ull},    {2, 3120889519812744173ull},   {3, 16511652674622854033ull},
      {4, 13486163951119816728ull},  {5, 6121014685222364255ull},   {6, 863815826812777929ull},
      {7, 2364559935327174504ull},   {8, 387960398856818865ull},    {9, 13670979115905741769ull},
      {10, 7194313974491807813ull},  {11, 5548898143458058874ull},  {12, 18300840198551113584ull},
      {13, 15773078411273832115ull}, {16, 17350771000513460488ull}, {17, 11286133854226296554ull},
      {18, 2109641525972868851ull},  {19, 11286133854226296554ull}, {20, 2178056141641829995ull},
      {21, 7779304842396962804ull},  {22, 4177799947393615627ull},  {23, 11286133854226296554ull},
      {24, 11286133854226296554ull}, {25, 11286133854226296554ull}, {26, 11286133854226296554ull},
      {27, 11286133854226296554ull}, {28, 11286133854226296554ull}, {29, 618043750719974539ull},
      {30, 11286133854226296554ull}, {31, 2178056141641829995ull},  {32, 7683550817619809432ull},
      {33, 6064714319750809941ull},  {35, 12514178737850221148ull}, {36, 7849390249924513135ull},
      {37, 7642266271108834999ull},  {38, 13691414481874360732ull}, {39, 7346608846408145783ull},
      {41, 5944041974522460727ull},
  };
  CHECK_MESSAGE(same_sections(least, before_g302), "2.5 mm named:\n" << section_table(least));
}

#else

TEST_CASE("engine-content flora: refused with a sentence where the capability is off") {
  const test::TempDir tmp("engine_content_flora_off");
  REQUIRE(tmp.ok());
  const std::string params = tmp.file("p.flora.json");
  write_text(params, "{\"species\":\"date_palm\"}");
  const Output o = run({"flora", params, tmp.file("p.clusters")});
  CHECK(o.exit_code == 1);
}

#endif

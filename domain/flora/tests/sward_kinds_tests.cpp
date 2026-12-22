#include <core/hash/hash.h>
#include <domain/flora/flora.h>
#include <domain/flora/sward.h>

#include <doctest/doctest.h>
#include <test_paths.h>

#include <cmath>
#include <fstream>
#include <sstream>
#include <string>

// G240: the open grasslands' kinds as rows of the profile table and recipes of
// content/test-scenes/grass-kinds (docs/experiments/grass-kinds-profiles.md). That no patch of the
// fifteen species before them moved is held by the byte pins every sward case already takes
// (`sward_tests.cpp`'s family, container and ground pins, `sward_mix_tests.cpp`'s triangles); what
// is held here is that their rows read what they read, which is all a patch takes from the table.
using namespace engine;

namespace {
// A value the first build measures. Zero is no patch's hash, so a case that compares with it fails
// until the builder writes the measured one in its place.
constexpr u64 G240_PIN_OWED = 0;

flora::Sward kind_recipe(const std::string& file) {
  const std::string dir = test::data_path(ENGINE_SOURCE_DIR "/content/test-scenes/grass-kinds",
                                          "content/test-scenes/grass-kinds");
  const std::string path = dir + "/" + file;
  std::ifstream in(path, std::ios::binary);
  REQUIRE_MESSAGE(in.good(), path);
  std::stringstream text;
  text << in.rdbuf();
  flora::FloraFile parsed;
  std::string error;
  REQUIRE_MESSAGE(flora::read_flora_file(text.str(), parsed, error), error);
  REQUIRE(parsed.species == "sward");
  return parsed.sward;
}
}  // namespace

TEST_CASE("sward kinds: the profiles before G240 read what they read") {
  struct Row {
    const char* name;
    f32 length_min_m, length_max_m, width_min_m, width_max_m;
    u32 tillers_min_m2, tillers_max_m2;
    const char* seed_head;
  };
  constexpr Row k_before[] = {
      {"tall_fescue", .05f, .70f, .003f, .013f, 3080, 3093, "open panicle"},
      {"perennial_ryegrass", .03f, .20f, .002f, .006f, 5815, 7414, "spike"},
      {"timothy", .04f, .20f, .003f, .009f, 0, 0, "spiciform panicle"},
      {"cocksfoot", .10f, .45f, .002f, .014f, 0, 0, "fascicled panicle"},
      {"wood_melick", .05f, .20f, .003f, .007f, 0, 0, "open panicle"},
      {"wavy_hairgrass", .05f, .20f, .0003f, .0008f, 0, 0, "open panicle"},
      {"bent", .02f, .15f, .001f, .004f, 0, 0, "open panicle"},
      {"red_fescue", .03f, .40f, .0005f, .001f, 0, 0, "panicle"},
      {"tufted_hairgrass", .10f, .60f, .002f, .005f, 0, 0, "open panicle"},
      {"mat_grass", .04f, .30f, .0005f, .001f, 0, 0, "one-sided spike"},
      {"kentucky_bluegrass", .05f, .30f, .002f, .004f, 0, 0, "panicle"},
      {"creeping_bentgrass", .02f, .10f, .002f, .005f, 0, 0, "panicle"},
      {"chewings_fescue", .02f, .25f, .0003f, .0007f, 0, 0, "panicle"},
      {"hard_fescue", .08f, .30f, .0004f, .0006f, 0, 0, "panicle"},
      {"annual_bluegrass", .01f, .10f, .001f, .006f, 0, 0, "panicle"}};
  for (const Row& row : k_before) {
    INFO(std::string(row.name));
    const flora::SwardProfile* p = flora::sward_profile(row.name);
    REQUIRE(p != nullptr);
    CHECK(p->length_min_m == row.length_min_m);
    CHECK(p->length_max_m == row.length_max_m);
    CHECK(p->width_min_m == row.width_min_m);
    CHECK(p->width_max_m == row.width_max_m);
    CHECK(p->tillers_min_m2 == row.tillers_min_m2);
    CHECK(p->tillers_max_m2 == row.tillers_max_m2);
    const bool same_head = p->seed_head == row.seed_head;
    CHECK(same_head);
  }
}

TEST_CASE("sward kinds: a name is one profile, and each fact is a range in order (G240)") {
  for (const flora::SwardProfile& p : flora::sward_profiles()) {
    INFO(std::string(p.name));
    // The look-up takes the first row of a name, so a second would never be drawn.
    CHECK(flora::sward_profile(p.name) == &p);
    CHECK(p.length_min_m > 0);
    CHECK(p.length_min_m <= p.length_max_m);
    CHECK(p.width_min_m > 0);
    CHECK(p.width_min_m <= p.width_max_m);
    CHECK(p.culm_min_m <= p.culm_max_m);
    CHECK(p.head_min_m <= p.head_max_m);
    CHECK(p.flower_first_month <= 12);
    CHECK(p.flower_last_month <= 12);
    if (p.flower_last_month != 0) {
      CHECK(p.flower_first_month != 0);
    }
    // A head stands on a culm, so a head's length is read with a culm's height.
    if (p.head_max_m > 0) {
      CHECK(p.culm_max_m > p.head_max_m);
    }
  }
  // G240's ten and timothy name what a seed head needs (G241): a culm and a head. By name and not
  // by count, so a species added later fails nothing here.
  for (const char* name :
       {"false_oatgrass", "timothy", "big_bluestem", "little_bluestem", "indiangrass",
        "switchgrass", "marram", "bluebunch_wheatgrass", "idaho_fescue", "reed_canarygrass",
        "pennsylvania_sedge"}) {
    INFO(std::string(name));
    const flora::SwardProfile* p = flora::sward_profile(name);
    REQUIRE(p != nullptr);
    CHECK(p->culm_min_m > 0);
    CHECK(p->head_min_m > 0);
  }
}

TEST_CASE("sward kinds: each recipe draws the leaves the page works by hand (G240)") {
  // grass-kinds-profiles.md, "The recipes": the leaves solved, one kept in 8 mm over the species'
  // mean width (floor((n - 1) / widen) + 1; all where the mean is 8 mm or over), a ribbon 5
  // triangles near and 3 coarse, and 6 of cards for each of the 16 bake groups that holds a leaf.
  // Idaho fescue is slivers: one triangle a leaf, and one a shoot, whose kept leaves are at least
  // 16 apart and so never share one.
  struct Row {
    const char* name;
    u32 solved, drawn, triangles_a_leaf;
  };
  u64 pin = k_hash_seed;
  for (const Row& row :
       {Row{"false_oatgrass", 768, 672, 8}, Row{"timothy", 768, 576, 8},
        Row{"big_bluestem", 1024, 768, 8}, Row{"little_bluestem", 576, 378, 8},
        Row{"indiangrass", 512, 480, 8}, Row{"switchgrass", 512, 512, 8},
        Row{"marram", 1024, 211, 8}, Row{"bluebunch_wheatgrass", 576, 216, 8},
        Row{"idaho_fescue", 8192, 487, 2}, Row{"reed_canarygrass", 768, 768, 8},
        Row{"pennsylvania_sedge", 1024, 224, 8}}) {
    INFO(std::string(row.name));
    flora::Sward p = kind_recipe(std::string(row.name) + ".flora.json");
    REQUIRE(p.species == row.name);
    CHECK(p.blades_m2 == row.solved);
    CHECK(flora::sward_leaf_floor_m(p) == flora::k_sward_leaf_floor_m);
    p.fit_lods = false;  // the fit moves widths and the cards' cutoff, and no count
    assets::MeshData mesh;
    flora::Motion motion;
    flora::TreeReport report;
    flora::TreeLevels levels;
    std::string error;
    REQUIRE_MESSAGE(flora::solve_sward(p, mesh, &report, &error, &motion, &levels), error);
    CHECK(report.sprays == row.drawn);
    REQUIRE(report.triangles >= row.drawn * row.triangles_a_leaf);
    const u32 cards = report.triangles - row.drawn * row.triangles_a_leaf;
    CHECK(cards % 6 == 0u);
    CHECK(cards <= 96u);
    CHECK(cards > 0u);
    MESSAGE(row.name << ": " << report.sprays << " leaves, " << report.triangles << " triangles");
    pin = hash_combine(pin,
                       hash_bytes(mesh.positions.data(), mesh.positions.size() * sizeof(Vec3)));
    pin = hash_combine(pin, hash_bytes(mesh.indices.data(), mesh.indices.size() * sizeof(u32)));
  }
  // The eleven patches' positions and near indices, one pin for every toolchain.
  MESSAGE("the kinds' pin: " << pin);
  CHECK(pin == G240_PIN_OWED);
}

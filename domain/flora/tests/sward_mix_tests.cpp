#include <domain/flora/flora.h>
#include <domain/flora/sward.h>

#include <doctest/doctest.h>
#include <test_paths.h>

#include <cmath>
#include <fstream>
#include <sstream>
#include <string>

// G238: a lawn of several kinds in one sward, a seed mix of up to four profiles by their shares of
// the patch's crowns (docs/experiments/grass-kinds.md, "A lawn of several kinds (G238)"). A recipe
// that names no mix draws what it drew: that side is held by the pins every sward case already
// takes (`sward_tests.cpp`'s family pins and the forms' and cover cases), which run its code with
// one kind.
using namespace engine;

namespace {
flora::SwardShare share_of(const char* species, f32 share) {
  flora::SwardShare s;
  s.species = species;
  s.share = share;
  return s;
}
// The leaves `sward_leaf_kept` keeps of `n` at `widen`: the first, then the first past each further
// multiple, floor((n - 1) / widen) + 1 (the G265 cases' count).
u32 kept_of(u32 n, f64 widen) {
  if (n == 0) return 0;
  if (!(widen > 1)) return n;
  return static_cast<u32>(std::floor(static_cast<f64>(n - 1) / widen)) + 1;
}
}  // namespace

TEST_CASE("sward mix: a recipe naming none is the lead alone, and out of the key (G238)") {
  flora::FloraFile file;
  file.species = "sward";
  file.sward.species = "kentucky_bluegrass";
  CHECK(flora::canonical_flora_json(file).find("\"mix\"") == std::string::npos);
  Vector<u8> kinds;
  REQUIRE(flora::sward_crown_kinds(file.sward, kinds));
  CHECK(kinds.size() == 16u);  // 256 leaves, 16 to a crown at the default recipe
  u32 lead = 0;
  for (const u8 k : kinds)
    lead += k == 0 ? 1u : 0u;
  CHECK(lead == kinds.size());
  CHECK(flora::sward_height_scale_m(file.sward) == static_cast<f64>(.30f));
  file.sward.mix.push_back(share_of("perennial_ryegrass", .2f));
  CHECK(flora::canonical_flora_json(file).find("\"mix\"") != std::string::npos);
}

TEST_CASE("sward mix: each kind holds its share of the crowns to one, dealt by the seed (G238)") {
  // Guelph's sunny lawn, 60 / 20 / 20: 1,024 leaves at 16 a crown are 64 crowns, and 0.6, 0.2 and
  // 0.2 of 64 are 38.4, 12.8 and 12.8, so 38, 12 and 12 and the two left to the two largest
  // remainders, the companions: 38, 13, 13. A draw by leaf or by shoot would miss by a few.
  flora::Sward p;
  p.species = "kentucky_bluegrass";
  p.blades_m2 = 1024;
  p.mix.push_back(share_of("perennial_ryegrass", .2f));
  p.mix.push_back(share_of("red_fescue", .2f));
  Vector<u8> kinds;
  REQUIRE(flora::sward_crown_kinds(p, kinds));
  REQUIRE(kinds.size() == 64u);
  u32 of[3]{};
  for (const u8 k : kinds) {
    REQUIRE(k < 3);
    ++of[k];
  }
  CHECK(of[0] == 38u);
  CHECK(of[1] == 13u);
  CHECK(of[2] == 13u);
  // The same recipe deals the same crowns; another seed deals them elsewhere, in the same counts.
  Vector<u8> again;
  REQUIRE(flora::sward_crown_kinds(p, again));
  bool same = true;
  for (u32 c = 0; c < kinds.size(); ++c)
    same = same && kinds[c] == again[c];
  CHECK(same);
  flora::Sward other = p;
  other.seed = 2;
  Vector<u8> dealt;
  REQUIRE(flora::sward_crown_kinds(other, dealt));
  u32 moved = 0, ryegrass = 0;
  for (u32 c = 0; c < dealt.size(); ++c) {
    moved += dealt[c] != kinds[c] ? 1u : 0u;
    ryegrass += dealt[c] == 1 ? 1u : 0u;
  }
  CHECK(moved > 0u);
  CHECK(ryegrass == 13u);
}

TEST_CASE("sward mix: a leaf takes its crown's kind's length and width (G238)") {
  // Tall fescue (5-70 cm, 3-13 mm) with chewings fescue (2-25 cm, 0.3-0.7 mm) at half the crowns,
  // each at its species' own width so leaf i is drawn as leaf i: the two width ranges do not meet,
  // so a leaf drawn from the wrong kind is out of its range by at least 2.3 mm.
  flora::Sward p;
  p.species = "tall_fescue";
  p.species_width = true;
  p.fit_lods = false;
  p.mix.push_back(share_of("chewings_fescue", .5f));
  Vector<u8> kinds;
  REQUIRE(flora::sward_crown_kinds(p, kinds));
  REQUIRE(kinds.size() == 16u);
  assets::MeshData mesh;
  flora::Motion motion;
  flora::TreeReport report;
  std::string error;
  REQUIRE_MESSAGE(flora::solve_sward(p, mesh, &report, &error, &motion), error);
  REQUIRE(report.sprays == 256u);
  const flora::SwardProfile* profile[2] = {flora::sward_profile("tall_fescue"),
                                           flora::sward_profile("chewings_fescue")};
  REQUIRE(profile[0] != nullptr);
  REQUIRE(profile[1] != nullptr);
  u32 of[2]{};
  for (u32 i = 0; i < report.sprays; ++i) {
    const u32 k = kinds[i / 16];
    REQUIRE(k < 2);
    ++of[k];
    INFO("leaf " << i << " of kind " << k);
    CHECK(motion.parts[i].length >= profile[k]->length_min_m);
    CHECK(motion.parts[i].length <= profile[k]->length_max_m);
    // An uncut three-segment ribbon is seven vertices, its base pair first.
    const f32 width = length(mesh.positions[i * 7] - mesh.positions[i * 7 + 1]);
    CHECK(width >= profile[k]->width_min_m - 1e-7f);
    CHECK(width <= profile[k]->width_max_m + 1e-7f);
  }
  CHECK(of[0] == 128u);
  CHECK(of[1] == 128u);
}

TEST_CASE("sward mix: each kind keeps its own one leaf in its widening at the floor (G238)") {
  // A mown lawn: Kentucky bluegrass with chewings fescue at a fifth of the crowns, cut at 5 cm, so
  // the floor is the short sward's 5 mm. 64 crowns: 51.2 and 12.8, so 51 and 13, 816 and 208
  // leaves. Bluegrass (3 mm at its mean) is drawn 5/3 wider, one in 1.67, floor(815 / 1.667) + 1 =
  // 490; chewings (0.5 mm) 10 times wider, one in 10, floor(207 / 10) + 1 = 21: 511 drawn. One
  // widening for the patch would draw 614 (the lead's) or 103 (chewings').
  flora::Sward p;
  p.species = "kentucky_bluegrass";
  p.blades_m2 = 1024;
  p.cut_height_m = .05f;
  p.triangle_budget = 6000;
  p.fit_lods = false;
  p.mix.push_back(share_of("chewings_fescue", .2f));
  const f64 floor_m = flora::sward_leaf_floor_m(p);
  CHECK(floor_m == flora::k_sward_short_leaf_floor_m);
  Vector<u8> kinds;
  REQUIRE(flora::sward_crown_kinds(p, kinds));
  u32 leaves[2]{};
  for (const u8 k : kinds)
    leaves[k] += 16;
  CHECK(leaves[0] == 816u);
  CHECK(leaves[1] == 208u);
  const f64 widen[2] = {
      flora::sward_drawn_width_scale(*flora::sward_profile("kentucky_bluegrass"), floor_m),
      flora::sward_drawn_width_scale(*flora::sward_profile("chewings_fescue"), floor_m)};
  const u32 expected = kept_of(leaves[0], widen[0]) + kept_of(leaves[1], widen[1]);
  CHECK(expected == 511u);
  assets::MeshData mesh;
  flora::Motion motion;
  flora::TreeReport report;
  std::string error;
  REQUIRE_MESSAGE(flora::solve_sward(p, mesh, &report, &error, &motion), error);
  CHECK(report.sprays == expected);
}

TEST_CASE(
    "sward mix: the levels' errors are the kinds' at their shares, the ground the longest's "
    "(G238)") {
  // Red fescue (1 mm at its widest, 40 cm at its longest) with tall fescue (13 mm, 70 cm) at 0.3:
  // the coarse rung's error is twice the shares' mean widest leaf, 2 (0.7 x 1 + 0.3 x 13) = 9.2 mm,
  // the card's half their mean longest, (0.7 x 40 + 0.3 x 70) / 2 = 24.5 cm; the ground's height
  // image is scaled to the longest leaf of either, 70 cm.
  flora::Sward p;
  p.species = "red_fescue";
  p.fit_lods = false;
  p.mix.push_back(share_of("tall_fescue", .3f));
  CHECK(flora::sward_height_scale_m(p) == static_cast<f64>(.70f));
  assets::MeshData mesh;
  flora::Motion motion;
  flora::TreeReport report;
  flora::TreeLevels levels;
  std::string error;
  REQUIRE_MESSAGE(flora::solve_sward(p, mesh, &report, &error, &motion, &levels), error);
  REQUIRE(levels.levels.size() == 2);
  CHECK(levels.levels[0].error == doctest::Approx(.0092).epsilon(1e-5));
  CHECK(levels.levels[1].error == doctest::Approx(.245).epsilon(1e-5));
  // With no mix the errors are the lead's own, as before G238.
  flora::Sward alone = p;
  alone.mix.clear();
  assets::MeshData lead_mesh;
  flora::Motion lead_motion;
  flora::TreeReport lead_report;
  flora::TreeLevels lead_levels;
  REQUIRE_MESSAGE(
      flora::solve_sward(alone, lead_mesh, &lead_report, &error, &lead_motion, &lead_levels),
      error);
  REQUIRE(lead_levels.levels.size() == 2);
  CHECK(lead_levels.levels[0].error == .001f * 2);
  CHECK(lead_levels.levels[1].error == .40f * .5f);
  // The ground bakes over the mix: its undrawn leaves are both kinds' at their shares.
  const flora::SwardFloor bed = flora::sward_default_floor(flora::sward_recipe_form(p));
  flora::SwardGround ground;
  REQUIRE_MESSAGE(
      flora::bake_sward_ground_over(p, mesh, levels, static_cast<f64>(report.leaf_area_index), bed,
                                    64, ground, &error),
      error);
  CHECK(ground.live_cover > 0);
  CHECK(ground.live_cover <= 1);
}

TEST_CASE("sward mix: what a mix may not name (G238)") {
  const auto refused = [](const flora::Sward& p) {
    std::string error;
    const bool in = flora::sward_in_range(p, error);
    INFO(error);
    const bool named = error.find("mix") != std::string::npos;
    return !in && named;
  };
  flora::Sward p;
  p.species = "kentucky_bluegrass";
  flora::Sward four = p;  // four kinds beside the lead
  for (const char* s : {"perennial_ryegrass", "red_fescue", "hard_fescue", "annual_bluegrass"})
    four.mix.push_back(share_of(s, .1f));
  CHECK(refused(four));
  flora::Sward twice = p;
  twice.mix.push_back(share_of("red_fescue", .1f));
  twice.mix.push_back(share_of("red_fescue", .1f));
  CHECK(refused(twice));
  flora::Sward lead = p;
  lead.mix.push_back(share_of("kentucky_bluegrass", .1f));
  CHECK(refused(lead));
  flora::Sward none = p;
  none.mix.push_back(share_of("red_fescue", 0.0f));
  CHECK(refused(none));
  flora::Sward all = p;  // the lead keeps nothing
  all.mix.push_back(share_of("red_fescue", .5f));
  all.mix.push_back(share_of("perennial_ryegrass", .5f));
  CHECK(refused(all));
  flora::Sward unknown = p;
  unknown.mix.push_back(share_of("white_clover", .1f));
  CHECK(refused(unknown));
  flora::Sward tussock = p;
  tussock.tussock_spacing_m = .5f;
  tussock.mix.push_back(share_of("red_fescue", .1f));
  CHECK(refused(tussock));
  flora::Sward fine = p;
  fine.mix.push_back(share_of("red_fescue", .2f));
  fine.mix.push_back(share_of("perennial_ryegrass", .2f));
  fine.mix.push_back(share_of("annual_bluegrass", .05f));
  std::string error;
  CHECK(flora::sward_in_range(fine, error));
  // Two-decimal shares summing to 0.99 are in range, though their f32s sum a hair over it.
  flora::Sward thirds = p;
  for (const char* s : {"perennial_ryegrass", "red_fescue", "hard_fescue"})
    thirds.mix.push_back(share_of(s, .33f));
  CHECK_MESSAGE(flora::sward_in_range(thirds, error), error);
  flora::Sward halves = p;
  halves.mix.push_back(share_of("perennial_ryegrass", .49f));
  halves.mix.push_back(share_of("red_fescue", .5f));
  CHECK_MESSAGE(flora::sward_in_range(halves, error), error);
  flora::Sward over = p;  // 0.991: the lead would keep 0.009
  over.mix.push_back(share_of("perennial_ryegrass", .491f));
  over.mix.push_back(share_of("red_fescue", .5f));
  CHECK(refused(over));
}

namespace {
flora::Sward lawn_recipe(const char* file) {
  const std::string dir =
      test::data_path(ENGINE_SOURCE_DIR "/content/test-scenes/lawn", "content/test-scenes/lawn");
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

TEST_CASE("sward mix: the lawn recipes cost what the page works by hand (G238)") {
  // content/test-scenes/lawn/, cut at 7.5 cm (4 cm for sports), so the floor is 5 mm:
  // grass-kinds.md, "The cost, worked by hand". A leaf the cut reaches is 6 triangles near and 4
  // coarse, one that leans under it 5 and 3, and 16 bake groups carry 96 card triangles. Each kind
  // keeps its own one in its widening: bluegrass alone 614 of 1,024; Guelph's sunny lawn
  // 365 + 166 + 32 = 563 of 608 + 208 + 208. The triangles are the first build's (msvc-debug,
  // 2026-12-17): the page's hand count took every drawn leaf as cut, where 74 of bluegrass's and
  // 107 of Guelph's lean under 7.5 cm.
  struct Row {
    const char* file;
    u32 drawn;      // 0: counted from the kinds and their widening only
    u32 triangles;  // every rung's, as the solve reports them
  };
  for (const Row row :
       {Row{"bluegrass.flora.json", 614, 6088}, Row{"guelph-sun.flora.json", 563, 5512},
        Row{"guelph-shade.flora.json", 0, 3428}, Row{"sports.flora.json", 0, 6582}}) {
    INFO(std::string(row.file));
    const flora::Sward p = lawn_recipe(row.file);
    Vector<u8> kinds;
    REQUIRE(flora::sward_crown_kinds(p, kinds));
    u32 leaves[flora::k_sward_mix_most + 1]{};
    for (const u8 k : kinds)
      leaves[k] += p.leaves_per_tiller * p.tillers_per_clump;
    u32 expected = 0;
    for (u32 k = 0; k <= p.mix.size(); ++k)
      expected += kept_of(leaves[k], flora::sward_kind_drawn_width_scale(p, k));
    if (row.drawn != 0) {
      CHECK(expected == row.drawn);
    }
    assets::MeshData mesh;
    flora::Motion motion;
    flora::TreeReport report;
    std::string error;
    REQUIRE_MESSAGE(flora::solve_sward(p, mesh, &report, &error, &motion), error);
    CHECK(report.sprays == expected);
    CHECK(report.triangles <= expected * (6 + 4) + 96);
    CHECK(report.triangles >= expected * (5 + 3));
    CHECK(report.triangles == row.triangles);
  }
}

#include <domain/flora/flora.h>
#include <domain/flora/sward.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>
#include <vector>

// G255: what a sward hides of its ground from straight above, against what the real canopy it
// stands for hides (grass-kinds.md, section 6, "The measure"). The cook writes both figures into a
// patch's provenance (`blade_cover_from_above`, `target_cover_from_above`) and the leaves a square
// metre the recipe's leaf would need (`blades_m2_for_target_cover`); this case holds them, profile
// by profile, at the range's ceiling of 1,024 leaves a square metre.
using namespace engine;

namespace {
flora::Sward ceiling_recipe(const char* species) {
  // The meadow's dense recipe (content/test-scenes/meadow/dense.flora.json) with the species
  // swapped: a full-grown stand at the ceiling, as the forest proof of concept cooks its swards.
  flora::Sward p;
  p.species = species;
  p.seed = 8801;
  p.blades_m2 = 1024;
  p.growth = 1;
  p.growth_min = .45f;
  p.leaves_per_tiller = 4;
  p.tillers_per_clump = 4;
  p.clumpiness = .2f;
  p.clump_radius_m = .06f;
  p.triangle_budget = 8500;
  p.fit_lods = false;  // the ground bakes the near form, which the fit does not move
  return p;
}
struct Cover {
  f64 blade = 0, target = 0, needed = 0, lai = 0;
};
Cover cover_of(const flora::Sward& p) {
  assets::MeshData mesh;
  flora::TreeLevels levels;
  flora::TreeReport report;
  std::string error;
  REQUIRE_MESSAGE(flora::solve_sward(p, mesh, &report, &error, nullptr, &levels), error);
  const flora::SwardFloor bed = flora::sward_default_floor(flora::sward_recipe_form(p));
  flora::SwardGround ground;
  REQUIRE_MESSAGE(
      flora::bake_sward_ground_over(p, mesh, levels, static_cast<f64>(report.leaf_area_index), bed,
                                    256, ground, &error),
      error);
  // The target is the gap law for the canopy the bake stands for (the form's, or the drawn one's
  // where that is more).
  const f64 canopy = std::max(bed.canopy_lai, static_cast<f64>(report.leaf_area_index));
  CHECK(ground.target_cover == doctest::Approx(1 - std::exp(-.5 * canopy)).epsilon(1e-12));
  const f64 blades = static_cast<f64>(report.sprays) / static_cast<f64>(p.cell_m * p.cell_m);
  Cover c;
  c.blade = ground.blade_cover;
  c.target = ground.target_cover;
  c.needed = flora::sward_blades_for_cover(blades, ground.blade_cover, ground.target_cover);
  c.lai = static_cast<f64>(report.leaf_area_index);
  // The count is the gap law's: that many leaves of this shape hide the target.
  if (c.blade > 0 && c.blade < 1)
    CHECK(1 - std::pow(1 - c.blade, c.needed / blades) == doctest::Approx(c.target).epsilon(1e-9));
  MESSAGE(p.species << ": drawn LAI " << c.lai << ", cover " << c.blade << " of " << c.target
                    << ", " << c.needed << " leaves a m2 for it");
  return c;
}
// G256: red fescue at 16,384 sliver leaves a square metre, four a shoot, solved.
void solve_crowns(const flora::Sward& recipe, assets::MeshData& out_mesh,
                  flora::TreeLevels& out_levels) {
  flora::TreeReport report;
  std::string error;
  REQUIRE_MESSAGE(flora::solve_sward(recipe, out_mesh, &report, &error, nullptr, &out_levels),
                  error);
  CHECK(report.sprays == 16384);
}
// G261: each near sliver leaf's chord, base midpoint to tip, as degrees from upright, by the
// leaf's rank in its shoot (0 the youngest), each rank sorted so its middle is its median. One
// uncut leaf is one triangle, base first.
std::vector<std::vector<f64>> chord_degrees_by_rank(const flora::Sward& recipe) {
  assets::MeshData mesh;
  flora::TreeLevels levels;
  flora::TreeReport report;
  std::string error;
  REQUIRE_MESSAGE(flora::solve_sward(recipe, mesh, &report, &error, nullptr, &levels), error);
  REQUIRE(levels.leaf_index_end / 3 == recipe.blades_m2);
  std::vector<std::vector<f64>> by_rank(recipe.leaves_per_tiller);
  for (u32 leaf = 0; leaf < recipe.blades_m2; ++leaf) {
    const Vec3 a = mesh.positions[mesh.indices[leaf * 3]];
    const Vec3 b = mesh.positions[mesh.indices[leaf * 3 + 1]];
    const Vec3 tip = mesh.positions[mesh.indices[leaf * 3 + 2]];
    const f64 x = static_cast<f64>(tip.x - (a.x + b.x) * .5f);
    const f64 y = static_cast<f64>(tip.y - (a.y + b.y) * .5f);
    const f64 z = static_cast<f64>(tip.z - (a.z + b.z) * .5f);
    by_rank[leaf % recipe.leaves_per_tiller].push_back(std::atan2(std::sqrt(x * x + z * z), y) *
                                                       57.29577951308232);
  }
  for (auto& rank : by_rank)
    std::sort(rank.begin(), rank.end());
  return by_rank;
}
// A case of minutes runs only when ENGINE_SWARD_LONG_CASES is 1 (flora.md, "Grass sward").
bool sward_long_cases() {
  bool on = false;
#if defined(_WIN32)
  char* v = nullptr;
  std::size_t size = 0;
  if (_dupenv_s(&v, &size, "ENGINE_SWARD_LONG_CASES") == 0 && v != nullptr)
    on = std::string(v) == "1";
  std::free(v);
#else
  const char* v = std::getenv("ENGINE_SWARD_LONG_CASES");
  on = v != nullptr && std::string(v) == "1";
#endif
  return on;
}
}  // namespace

TEST_CASE("sward cover: the ceiling's cover from above, and the leaves the target needs (G255)") {
  CHECK(flora::sward_blades_for_cover(1024, 0, .6) == 0);  // hides nothing: no count follows
  CHECK(flora::sward_blades_for_cover(1024, .5, .75) == doctest::Approx(2048).epsilon(1e-12));
  // The fine-leaved grasses the meadow communities are made of hide a tenth of their ground or
  // less at the ceiling, and need ten times the ceiling's leaves or more to hide what the canopy
  // does; the broad-leaved ones come within reach of it. The page's table is these numbers.
  for (const char* fine : {"red_fescue", "mat_grass", "wavy_hairgrass"}) {
    const Cover c = cover_of(ceiling_recipe(fine));
    CHECK(c.blade < .12);
    CHECK(c.target > .5);
    CHECK(c.needed > 10 * 1024);
  }
  const Cover bent = cover_of(ceiling_recipe("bent"));
  CHECK(bent.blade < .2);
  CHECK(bent.needed > 4 * 1024);
  for (const char* broad : {"cocksfoot", "tall_fescue"}) {
    const Cover c = cover_of(ceiling_recipe(broad));
    CHECK(c.blade > .4);
    CHECK(c.needed < 3 * 1024);
  }
}

TEST_CASE("sward cover: sliver leaves, one triangle each, and a coarse blade a shoot (G255)") {
  // Off, the field enters no key: a recipe that does not name it keeps its source text.
  flora::FloraFile file;
  file.species = "sward";
  file.sward = ceiling_recipe("red_fescue");
  CHECK(flora::canonical_flora_json(file).find("sliver") == std::string::npos);
  file.sward.sliver = true;
  CHECK(flora::canonical_flora_json(file).find("\"sliver\":true") != std::string::npos);
  // The ceiling is 1,024 a square metre for ribbons and 32,768 for slivers.
  std::string why;
  flora::Sward p = ceiling_recipe("red_fescue");
  p.blades_m2 = 2048;
  CHECK_FALSE(flora::sward_in_range(p, why));
  p.sliver = true;
  CHECK(flora::sward_in_range(p, why));
  p.blades_m2 = 32768;
  CHECK(flora::sward_in_range(p, why));
  p.blades_m2 = 32769;
  CHECK_FALSE(flora::sward_in_range(p, why));
  // A 2 m cell at the sliver ceiling names more motion parts than a vertex's 16 bits hold.
  p.blades_m2 = 32768;
  p.cell_m = 2;
  p.triangle_budget = 100000;
  {
    assets::MeshData mesh;
    flora::TreeReport report;
    std::string error;
    CHECK_FALSE(flora::solve_sward(p, mesh, &report, &error, nullptr));
    CHECK(error.find("motion parts") != std::string::npos);
  }
  // Red fescue at 16,384 sliver leaves a square metre: one triangle a leaf near, one a shoot of
  // four leaves coarse, so the near rung is the leaves and the coarse a quarter of them; and the
  // cover from above several times the ribbons' at the ceiling.
  p = ceiling_recipe("red_fescue");
  p.sliver = true;
  p.blades_m2 = 16384;
  p.triangle_budget = 21000;
  assets::MeshData mesh;
  flora::TreeLevels levels;
  flora::TreeReport report;
  std::string error;
  REQUIRE_MESSAGE(flora::solve_sward(p, mesh, &report, &error, nullptr, &levels), error);
  CHECK(report.sprays == 16384);
  CHECK(levels.leaf_index_end / 3 == 16384);
  REQUIRE(levels.levels.size() == 2);
  CHECK(levels.levels[0].indices.size() / 3 == 16384 / 4);
  const Cover ribbons = cover_of(ceiling_recipe("red_fescue"));
  const Cover slivers = cover_of(p);
  CHECK(slivers.blade > 3 * ribbons.blade);
  // A sliver hides less than a ribbon leaf (a chord, no shoulder), so more of them are needed, but
  // the sliver ceiling holds them: at 32,768 a square metre red fescue's tall sod comes within 0.02
  // of its form's cover by the gap law.
  CHECK(slivers.needed > ribbons.needed);
  CHECK(1 - (1 - slivers.blade) * (1 - slivers.blade) > slivers.target - .02);
  // The coarse slivers cover from a 30 degree view what the near leaves do, within the fit's
  // quarter.
  p.fit_lods = true;
  REQUIRE_MESSAGE(flora::solve_sward(p, mesh, &report, &error, nullptr, &levels), error);
  const auto measured = flora::measure_sward_coverage(mesh, levels);
  for (u32 view = 0; view < 4; ++view) {
    const f64 near = static_cast<f64>(measured.fraction[0][view]);
    const f64 coarse = static_cast<f64>(measured.fraction[1][view]);
    MESSAGE("view " << view << " near " << near << " coarse " << coarse);
    CHECK(coarse > .7 * near);
    CHECK(coarse < 1.3 * near);
  }
}

TEST_CASE("sward cover: a coarse blade a crown, and a shoot's leaves on one base edge (G256)") {
  // Off, neither field enters the key: a sliver recipe that names neither keeps G255's text.
  flora::FloraFile file;
  file.species = "sward";
  file.sward = ceiling_recipe("red_fescue");
  file.sward.sliver = true;
  const std::string g255 = flora::canonical_flora_json(file);
  CHECK(g255.find("coarse_crown") == std::string::npos);
  CHECK(g255.find("shared_base") == std::string::npos);
  file.sward.coarse_crown = true;
  file.sward.shared_base = true;
  const std::string g256 = flora::canonical_flora_json(file);
  CHECK(g256.find("\"coarse_crown\":true") != std::string::npos);
  CHECK(g256.find("\"shared_base\":true") != std::string::npos);
  // Each needs sliver.
  std::string why;
  flora::Sward p = ceiling_recipe("red_fescue");
  p.coarse_crown = true;
  CHECK_FALSE(flora::sward_in_range(p, why));
  CHECK(why.find("coarse_crown") != std::string::npos);
  p.coarse_crown = false;
  p.shared_base = true;
  CHECK_FALSE(flora::sward_in_range(p, why));
  CHECK(why.find("shared_base") != std::string::npos);
  p.sliver = true;
  CHECK(flora::sward_in_range(p, why));
  // Red fescue at 16,384 sliver leaves a square metre, four leaves a shoot and four shoots a crown:
  // 4,096 shoots in 1,024 crowns. The counts are the mesh's and need no fit (the covers, which do,
  // are the long form below).
  p = ceiling_recipe("red_fescue");
  p.sliver = true;
  p.blades_m2 = 16384;
  p.triangle_budget = 21000;
  // The candidate recipe, the crown alone: G255's near leaves, the coarse rung held as below.
  p.coarse_crown = true;
  assets::MeshData crown_mesh;
  flora::TreeLevels crown_levels;
  solve_crowns(p, crown_mesh, crown_levels);
  CHECK(crown_levels.leaf_index_end / 3 == 16384);
  REQUIRE(crown_levels.levels.size() == 2);
  const u32 crown_coarse = static_cast<u32>(crown_levels.levels[0].indices.size() / 3);
  MESSAGE("crown alone: coarse blades " << crown_coarse << " for 1024 crowns");
  CHECK(crown_coarse >= 1024);
  CHECK(crown_coarse < 1024 * 3 / 2);
  p.shared_base = true;
  assets::MeshData mesh;
  flora::TreeLevels levels;
  solve_crowns(p, mesh, levels);
  // Still one triangle a near leaf; a shoot of four leaves is six vertices, its base edge and four
  // tips, where G255's is twelve.
  CHECK(levels.leaf_index_end / 3 == 16384);
  std::vector<bool> used(mesh.positions.size(), false);
  for (u32 i = 0; i < levels.leaf_index_end; ++i)
    used[mesh.indices[i]] = true;
  CHECK(std::count(used.begin(), used.end(), true) == 4096 * 2 + 16384);
  // The coarse rung is one blade a crown, and one more for each bake group a crown reaches past
  // its first: between the 1,024 crowns and G255's 4,096 (G255's case holds its 4,096), near the
  // crowns (a crown spreads about 3 cm, so a fifth to a quarter of them stand on a 25 cm group's
  // edge).
  REQUIRE(levels.levels.size() == 2);
  const u32 coarse = static_cast<u32>(levels.levels[0].indices.size() / 3);
  MESSAGE("coarse blades " << coarse << " for 1024 crowns");
  CHECK(coarse >= 1024);
  CHECK(coarse < 1024 * 3 / 2);
}

// The long form (about five minutes in msvc-debug, so not a suite's case): the covers, which need
// the cook's fit and four views of every rung. ENGINE_SWARD_LONG_CASES=1 runs it.
TEST_CASE("sward cover: the crowns' and the shared base's covers from four views (G256, long)" *
          doctest::skip(!sward_long_cases())) {
  flora::Sward p = ceiling_recipe("red_fescue");
  p.sliver = true;
  p.blades_m2 = 16384;
  p.triangle_budget = 21000;
  p.fit_lods = true;
  assets::MeshData before_mesh;
  flora::TreeLevels before_levels;
  solve_crowns(p, before_mesh, before_levels);
  p.coarse_crown = true;
  assets::MeshData crown_mesh;
  flora::TreeLevels crown_levels;
  solve_crowns(p, crown_mesh, crown_levels);
  p.shared_base = true;
  assets::MeshData mesh;
  flora::TreeLevels levels;
  solve_crowns(p, mesh, levels);
  // The near leaves on one base edge hide what G255's did within a tenth, and the crowns' coarse
  // blades what the near leaves do within G255's bounds (the fit moves a width by a quarter at
  // most), from every view; so do the crown alone's.
  const auto before = flora::measure_sward_coverage(before_mesh, before_levels);
  const auto alone = flora::measure_sward_coverage(crown_mesh, crown_levels);
  const auto measured = flora::measure_sward_coverage(mesh, levels);
  for (u32 view = 0; view < 4; ++view) {
    const f64 g255_near = static_cast<f64>(before.fraction[0][view]);
    const f64 alone_near = static_cast<f64>(alone.fraction[0][view]);
    const f64 alone_crown = static_cast<f64>(alone.fraction[1][view]);
    MESSAGE("view " << view << " crown alone: near " << alone_near << " crowns " << alone_crown);
    CHECK(alone_near > .9 * g255_near);
    CHECK(alone_near < 1.1 * g255_near);
    CHECK(alone_crown > .7 * alone_near);
    CHECK(alone_crown < 1.3 * alone_near);
    const f64 near = static_cast<f64>(measured.fraction[0][view]);
    const f64 crown = static_cast<f64>(measured.fraction[1][view]);
    MESSAGE("view " << view << " G255 near " << g255_near << " near " << near << " crowns "
                    << crown);
    CHECK(near > .9 * g255_near);
    CHECK(near < 1.1 * g255_near);
    CHECK(crown > .7 * near);
    CHECK(crown < 1.3 * near);
  }
}

TEST_CASE("sward habit: a shoot's leaves stand on its sheath at their species' angles (G261)") {
  // Off, the field enters no key: a recipe that does not name it keeps its text.
  flora::FloraFile file;
  file.species = "sward";
  file.sward = ceiling_recipe("bent");
  CHECK(flora::canonical_flora_json(file).find("species_habit") == std::string::npos);
  file.sward.species_habit = true;
  CHECK(flora::canonical_flora_json(file).find("\"species_habit\":true") != std::string::npos);
  // Only for a species whose stance was read, and bent, which takes red fescue's.
  std::string why;
  flora::Sward p = ceiling_recipe("tall_fescue");
  p.species_habit = true;
  CHECK_FALSE(flora::sward_in_range(p, why));
  CHECK(why.find("species_habit") != std::string::npos);
  p.species = "mat_grass";
  CHECK(flora::sward_in_range(p, why));
  // The meadow's short sod (bent, three leaves a shoot, grown 0.15-0.5) as slivers. Today a
  // shoot's oldest leaf lies 60 degrees or more from upright, round its root: the rosette.
  p = ceiling_recipe("bent");
  p.sliver = true;
  p.leaves_per_tiller = 3;
  p.growth_min = .15f;
  p.growth = .5f;
  p.species_habit = false;
  const auto today = chord_degrees_by_rank(p);
  CHECK(today[2].front() > 60);
  // With its habit (red fescue's chosen 5 and 40 degrees at the collar, spread 8, on a sheath a
  // quarter of the leaf) every leaf's chord from its root stands within 45 degrees of upright and
  // the youngest's within 15; the oldest still leaves its sheath, its median chord between 20
  // and 40 (about 30 for a straight blade at 40 off a quarter's sheath), so an upright leaf fails.
  p.species_habit = true;
  const auto bent = chord_degrees_by_rank(p);
  for (const auto& rank : bent)
    CHECK(rank.back() < 45);
  CHECK(bent[0].back() < 15);
  CHECK(bent[2][bent[2].size() / 2] > 20);
  CHECK(bent[2][bent[2].size() / 2] < 40);
  // Mat-grass's oldest blades spread from the sheath near a right angle and its youngest stand,
  // so its oldest leaves' chords lie past 45 degrees and its youngest under 20.
  p = ceiling_recipe("mat_grass");
  p.sliver = true;
  p.species_habit = true;
  const auto mat = chord_degrees_by_rank(p);
  CHECK(mat[3].front() > 45);
  CHECK(mat[0].back() < 20);
  MESSAGE("oldest leaf's chord, median: bent today "
          << today[2][today[2].size() / 2] << ", bent " << bent[2][bent[2].size() / 2]
          << ", mat-grass " << mat[3][mat[3].size() / 2]);
}

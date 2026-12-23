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
  // G255's, G256's and G261's figures are the species' own leaves (grass-kinds.md, section 6);
  // G265's floor, which widens the fine ones, is held by its own case below.
  p.species_width = true;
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
    // G265: drawn at G265's near leaf's floor (2.5 mm, the engine's until G302), fewer and wider;
    // their drawn leaf area and cover from above are the species' own within the floor case's
    // margins. The engine's floor since G302 is held for every profile by its own case below.
    flora::Sward at_floor = ceiling_recipe(fine);
    at_floor.species_width = false;
    at_floor.leaf_floor_mm = flora::k_sward_leaf_floor_min_mm;
    const Cover drawn = cover_of(at_floor);
    CHECK(drawn.lai == doctest::Approx(c.lai).epsilon(.03));
    CHECK(std::abs(drawn.blade - c.blade) < .03);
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
  // G265: at its floor (2.5 mm, named since G302 made the engine's 8 mm) the near leaves are one
  // in 10/3 at 10/3 the width and a coarse blade is its shoot's summed drawn width; the near rung
  // covers what the species' did within a tenth, and the coarse rung what the near rung does
  // within the bounds above, from every view.
  p.species_width = false;
  p.leaf_floor_mm = flora::k_sward_leaf_floor_min_mm;
  REQUIRE_MESSAGE(flora::solve_sward(p, mesh, &report, &error, nullptr, &levels), error);
  CHECK(report.sprays == 4915);
  const auto at_floor = flora::measure_sward_coverage(mesh, levels);
  for (u32 view = 0; view < 4; ++view) {
    const f64 species = static_cast<f64>(measured.fraction[0][view]);
    const f64 near = static_cast<f64>(at_floor.fraction[0][view]);
    const f64 coarse = static_cast<f64>(at_floor.fraction[1][view]);
    MESSAGE("view " << view << " at the floor: near " << near << " coarse " << coarse);
    CHECK(near > .9 * species);
    CHECK(near < 1.1 * species);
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

namespace {
// G258: a recipe solved with its motion, whose parts are the drawn near leaves in their order.
struct SolvedSward {
  assets::MeshData mesh;
  flora::Motion motion;
  flora::TreeLevels levels;
};
void solve_with_parts(const flora::Sward& recipe, SolvedSward& out) {
  flora::TreeReport report;
  std::string error;
  REQUIRE_MESSAGE(
      flora::solve_sward(recipe, out.mesh, &report, &error, &out.motion, &out.levels), error);
  REQUIRE(out.levels.levels.size() == 2);
  REQUIRE(!out.levels.levels[0].indices.empty());
}
// The area a rung's triangles show a far eye `elevation` degrees up, square metres, none hiding
// another: the mean over eight azimuths of the sum of each triangle's area across the view.
f64 shown_area(const assets::MeshData& mesh, const Vector<u32>& indices, u32 end, f64 elevation) {
  constexpr f64 k_degree = 3.14159265358979323846 / 180;
  constexpr u32 k_azimuths = 8;
  const f64 across = std::cos(elevation * k_degree), up = std::sin(elevation * k_degree);
  f64 view_x[k_azimuths], view_z[k_azimuths];
  for (u32 a = 0; a < k_azimuths; ++a) {
    view_x[a] = std::cos(a * 45 * k_degree) * across;
    view_z[a] = std::sin(a * 45 * k_degree) * across;
  }
  f64 sum = 0;
  for (u32 t = 0; t + 2 < end; t += 3) {
    const Vec3 p = mesh.positions[indices[t]];
    const Vec3 q = mesh.positions[indices[t + 1]], r = mesh.positions[indices[t + 2]];
    const Vec3 twice = cross(q - p, r - p);
    const f64 x = static_cast<f64>(twice.x), y = static_cast<f64>(twice.y),
              z = static_cast<f64>(twice.z);
    for (u32 a = 0; a < k_azimuths; ++a)
      sum += std::abs(x * view_x[a] + y * up + z * view_z[a]) * .5;
  }
  return sum / k_azimuths;
}
// The coarse rung's shown area over the near rung's, neither fitted.
f64 coarse_over_near(const SolvedSward& s, f64 elevation) {
  const Vector<u32>& coarse = s.levels.levels[0].indices;
  const f64 near = shown_area(s.mesh, s.mesh.indices, s.levels.leaf_index_end, elevation);
  REQUIRE(near > 0);
  return shown_area(s.mesh, coarse, static_cast<u32>(coarse.size()), elevation) / near;
}
}  // namespace

TEST_CASE("sward cover: coarse blades on drawn leaves show what the near leaves do (G258)") {
  // Off, the field enters no key, so a recipe that does not name it keeps its text.
  flora::FloraFile file;
  file.species = "sward";
  file.sward = ceiling_recipe("red_fescue");
  file.sward.sliver = true;
  file.sward.coarse_crown = true;
  CHECK(flora::canonical_flora_json(file).find("coarse_drawn_axis") == std::string::npos);
  file.sward.coarse_drawn_axis = true;
  CHECK(flora::canonical_flora_json(file).find("\"coarse_drawn_axis\":true") != std::string::npos);
  std::string why;
  flora::Sward p = ceiling_recipe("red_fescue");
  p.coarse_drawn_axis = true;
  CHECK_FALSE(flora::sward_in_range(p, why));
  CHECK(why.find("coarse_drawn_axis") != std::string::npos);
  p.sliver = true;
  CHECK(flora::sward_in_range(p, why));

  // Red fescue at its own width, sixteen leaves a crown, four a shoot, so a leaf's rank in its
  // shoot is its index over four: rank 0 the most upright.
  p.blades_m2 = 16384;
  p.triangle_budget = 21000;
  p.coarse_crown = true;
  p.coarse_drawn_axis = false;
  SolvedSward first, drawn;
  solve_with_parts(p, first);
  p.coarse_drawn_axis = true;
  solve_with_parts(p, drawn);
  // The near leaves are the same, and the blades as many.
  REQUIRE(first.levels.leaf_index_end == 16384u * 3u);
  REQUIRE(drawn.levels.leaf_index_end == first.levels.leaf_index_end);
  u32 moved = 0;
  for (u32 i = 0; i < first.levels.leaf_index_end; ++i) {
    const Vec3 a = first.mesh.positions[first.mesh.indices[i]];
    const Vec3 b = drawn.mesh.positions[drawn.mesh.indices[i]];
    moved += a.x == b.x && a.y == b.y && a.z == b.z ? 0u : 1u;
  }
  CHECK(moved == 0);
  CHECK(drawn.levels.levels[0].indices.size() == first.levels.levels[0].indices.size());
  // Every coarse blade ends at the tip of the leaf whose part it moves with: a shoot's first leaf
  // with the field off, a leaf of any rank as often as another with it on (their widths are drawn
  // from one range). A quarter each, 1.3 points of deviation over some 1,130 blades.
  for (const SolvedSward* s : {&first, &drawn}) {
    const Vector<u32>& coarse = s->levels.levels[0].indices;
    const u32 blades = static_cast<u32>(coarse.size() / 3);
    REQUIRE(blades >= 1024);
    u32 of_rank[4]{}, astray = 0;
    f32 near_top = 0, coarse_top = 0;
    for (u32 b = 0; b < blades; ++b) {
      const u32 tip = coarse[b * 3 + 2];
      const u32 leaf = s->motion.vertex_part[tip];
      REQUIRE(leaf < 16384u);
      const Vec3 at = s->mesh.positions[tip];
      const Vec3 own = s->mesh.positions[s->mesh.indices[leaf * 3 + 2]];
      astray += at.x == own.x && at.y == own.y && at.z == own.z ? 0u : 1u;
      ++of_rank[leaf % 4];
      coarse_top = std::max(coarse_top, at.y);
    }
    for (u32 leaf = 0; leaf < 16384u; ++leaf)
      near_top = std::max(near_top, s->mesh.positions[s->mesh.indices[leaf * 3 + 2]].y);
    CHECK(astray == 0);
    MESSAGE("coarse blades by their leaf's rank: " << of_rank[0] << ", " << of_rank[1] << ", "
                                                   << of_rank[2] << ", " << of_rank[3] << "; top "
                                                   << coarse_top << " m of the near leaves' "
                                                   << near_top);
    // The stand keeps its height: a blade on the leaves' mean axis would end two thirds of the
    // way up it.
    CHECK(coarse_top > .9f * near_top);
    if (s == &first) {
      CHECK(of_rank[0] == blades);
    } else {
      for (const u32 n : of_rank)
        CHECK(std::abs(static_cast<f64>(n) / blades - .25) < .06);
    }
  }
  // What the blades show, over what the near leaves do. Off, half as much again level and little
  // over half from above; on, the same from every elevation, within the draw's own deviation (1.4
  // points at a blade a crown).
  for (const f64 elevation : {0.0, 6.0, 22.0, 30.0, 60.0, 90.0}) {
    const f64 was = coarse_over_near(first, elevation), is = coarse_over_near(drawn, elevation);
    MESSAGE("crown blades over near leaves at " << elevation << " degrees: first leaf " << was
                                                << ", drawn leaf " << is);
    CHECK(std::abs(is - 1) < .06);
  }
  CHECK(coarse_over_near(first, 0) > 1.35);
  CHECK(coarse_over_near(first, 90) < .7);
  // A blade a shoot, four times as many: off, each on its shoot's first leaf; on, the same rule.
  p.coarse_crown = false;
  p.coarse_drawn_axis = false;
  solve_with_parts(p, first);
  const Vector<u32>& shoots = first.levels.levels[0].indices;
  REQUIRE(shoots.size() == 4096u * 3u);
  u32 elsewhere = 0;
  for (u32 b = 0; b < 4096u; ++b) {
    const u32 tip = shoots[b * 3 + 2];
    const Vec3 at = first.mesh.positions[tip];
    const Vec3 own = first.mesh.positions[first.mesh.indices[b * 4 * 3 + 2]];
    const bool on_first = first.motion.vertex_part[tip] == b * 4 && at.x == own.x &&
                          at.y == own.y && at.z == own.z;
    elsewhere += on_first ? 0u : 1u;
  }
  CHECK(elsewhere == 0);
  p.coarse_drawn_axis = true;
  solve_with_parts(p, drawn);
  CHECK(drawn.levels.levels[0].indices.size() / 3 == 4096);
  for (const f64 elevation : {0.0, 30.0, 90.0})
    CHECK(std::abs(coarse_over_near(drawn, elevation) - 1) < .04);
  // A mown stand, whose leaves end flat where the cut meets them and pointed where they lie under
  // it: the blade ends as its own leaf does.
  p.coarse_crown = true;
  p.cut_height_m = .1f;
  p.triangle_budget = 42000;
  solve_with_parts(p, drawn);
  REQUIRE(drawn.levels.leaf_index_end > 16384u * 3u);      // some flat
  REQUIRE(drawn.levels.leaf_index_end < 2 * 16384u * 3u);  // and some not
  for (const f64 elevation : {0.0, 90.0})
    CHECK(std::abs(coarse_over_near(drawn, elevation) - 1) < .1);
  // A blade that stands for one leaf is that leaf: every position as it was.
  p = ceiling_recipe("red_fescue");
  p.sliver = true;
  p.coarse_crown = true;
  p.leaves_per_tiller = 1;
  p.tillers_per_clump = 1;
  solve_with_parts(p, first);
  p.coarse_drawn_axis = true;
  solve_with_parts(p, drawn);
  REQUIRE(first.mesh.positions.size() == drawn.mesh.positions.size());
  moved = 0;
  for (u32 v = 0; v < first.mesh.positions.size(); ++v) {
    const Vec3 a = first.mesh.positions[v], b = drawn.mesh.positions[v];
    moved += a.x == b.x && a.y == b.y && a.z == b.z ? 0u : 1u;
  }
  CHECK(moved == 0);
}

// The long form, as G256's: the covers after the cook's fit, which scales the coarse blades' widths
// by one factor for the patch so that they hide what the near leaves do from 30 degrees.
TEST_CASE("sward cover: the fitted crown blades' cover at a walker's elevation (G258, long)" *
          doctest::skip(!sward_long_cases())) {
  flora::Sward p = ceiling_recipe("red_fescue");
  p.sliver = true;
  p.blades_m2 = 16384;
  p.triangle_budget = 21000;
  p.coarse_crown = true;
  p.fit_lods = true;
  SolvedSward first, drawn;
  solve_with_parts(p, first);
  p.coarse_drawn_axis = true;
  solve_with_parts(p, drawn);
  for (const f64 elevation : {6.0, 22.0, 30.0, 60.0}) {
    f64 cover[2][2]{};  // the field off and on; the near rung and the coarse
    for (u32 on = 0; on < 2; ++on) {
      const SolvedSward& s = on == 0 ? first : drawn;
      const auto measured = flora::measure_sward_coverage_at(s.mesh, s.levels, elevation);
      for (u32 tier = 0; tier < 2; ++tier)
        for (u32 view = 0; view < 4; ++view)
          cover[on][tier] += static_cast<f64>(measured.fraction[tier][view]) / 4;
      REQUIRE(cover[on][0] > 0);
    }
    const f64 was = cover[0][1] / cover[0][0], is = cover[1][1] / cover[1][0];
    MESSAGE("crown blades' cover over the near leaves' at "
            << elevation << " degrees: first leaf " << was << ", drawn leaf " << is);
    if (elevation == 6.0 || elevation == 60.0) CHECK(std::abs(is - 1) < std::abs(was - 1));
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

namespace {
// G265: each near leaf's drawn width, the distance between the first two vertices its motion part
// emits (a ribbon's base row and a sliver's base edge alike, both at the leaf's full width).
std::vector<f64> near_leaf_widths(const assets::MeshData& mesh, const flora::Motion& motion,
                                  u32 leaves) {
  std::vector<f64> widths(leaves, 0.0);
  std::vector<u32> first(leaves, ~0u);
  for (u32 v = 0; v < motion.vertex_part.size(); ++v) {
    const u32 part = motion.vertex_part[v];
    if (part >= leaves || widths[part] > 0) continue;
    if (first[part] == ~0u) {
      first[part] = v;
      continue;
    }
    const Vec3 d = mesh.positions[v] - mesh.positions[first[part]];
    widths[part] = std::sqrt(static_cast<f64>(d.x * d.x + d.y * d.y + d.z * d.z));
  }
  return widths;
}
}  // namespace

TEST_CASE("sward floor: no profile's drawn near leaf is finer than the short sod's (G265)") {
  // G265's floor is the short sod's leaf as drawn (bent's mean, 2.5 mm), so bent is drawn as it
  // was; the field that asks for the species' own width enters the key only when on. Since G302
  // the engine's floor is 8 mm and G265's is the least a recipe names, so this case names it.
  const f64 floor_m = static_cast<f64>(flora::k_sward_leaf_floor_min_mm) / 1000.0;
  CHECK(floor_m == .0025);
  const flora::SwardProfile* bent = flora::sward_profile("bent");
  REQUIRE(bent != nullptr);
  CHECK(flora::sward_drawn_width_scale(*bent, floor_m) == 1.0);
  flora::FloraFile file;
  file.species = "sward";
  file.sward.species = "red_fescue";
  CHECK(flora::canonical_flora_json(file).find("species_width") == std::string::npos);
  file.sward.species_width = true;
  CHECK(flora::canonical_flora_json(file).find("\"species_width\":true") != std::string::npos);
  // Every profile, ribbons and slivers: the drawn leaves' mean width is the floor or the species'
  // own where that is wider, every leaf inside the species' range times the scale, and the leaves
  // drawn one in that many by index (the first, then the first past each multiple of the scale).
  u32 widened = 0;
  for (const flora::SwardProfile& profile : flora::sward_profiles()) {
    const f64 scale = flora::sward_drawn_width_scale(profile, floor_m);
    const f64 mean_m =
        .5 * (static_cast<f64>(profile.width_min_m) + static_cast<f64>(profile.width_max_m));
    INFO(profile.name << ": scale " << scale);
    CHECK(scale * mean_m >= floor_m * (1 - 1e-12));
    CHECK(scale >= 1.0);
    if (scale > 1) {
      ++widened;
      CHECK(scale * mean_m == doctest::Approx(floor_m).epsilon(1e-12));
    }
    for (const bool sliver : {false, true}) {
      flora::Sward p;
      p.species = std::string(profile.name);
      p.leaf_floor_mm = flora::k_sward_leaf_floor_min_mm;
      p.seed = 26501;
      p.blades_m2 = 1024;
      p.leaves_per_tiller = 3;
      p.sliver = sliver;
      p.triangle_budget = 9000;
      p.fit_lods = false;
      assets::MeshData mesh;
      flora::Motion motion;
      flora::TreeReport report;
      std::string error;
      REQUIRE_MESSAGE(flora::solve_sward(p, mesh, &report, &error, &motion), error);
      const u32 expected = scale > 1 ? static_cast<u32>(std::floor(1023 / scale)) + 1 : 1024u;
      CHECK(report.sprays == expected);
      const auto widths = near_leaf_widths(mesh, motion, report.sprays);
      f64 sum = 0;
      for (const f64 w : widths) {
        CHECK(w >= scale * static_cast<f64>(profile.width_min_m) * (1 - 1e-5));
        CHECK(w <= scale * static_cast<f64>(profile.width_max_m) * (1 + 1e-5));
        sum += w;
      }
      const f64 mean = sum / static_cast<f64>(widths.size());
      MESSAGE(profile.name << (sliver ? " slivers" : " ribbons") << ": " << widths.size()
                           << " leaves drawn, mean width " << mean * 1000 << " mm");
      CHECK(mean > .95 * floor_m);
      if (!sliver || scale <= 1) continue;
      // Each drawn leaf is the species' leaf at its kept index, where it was: the same tip and
      // base midpoint, its base `scale` times as wide (an uncut sliver is one triangle, base
      // first, the near leaves first and in order).
      flora::Sward species = p;
      species.species_width = true;
      species.leaf_floor_mm = 0;  // a floor beside `species_width` is refused
      assets::MeshData reference;
      flora::TreeReport reference_report;
      REQUIRE_MESSAGE(flora::solve_sward(species, reference, &reference_report, &error, nullptr),
                      error);
      REQUIRE(reference_report.sprays == 1024);
      u32 k = 0;
      for (u32 i = 0; i < 1024; ++i) {
        if (i > 0 &&
            std::floor(static_cast<f64>(i) / scale) == std::floor(static_cast<f64>(i - 1) / scale))
          continue;
        REQUIRE(k < report.sprays);
        const Vec3 a = mesh.positions[mesh.indices[k * 3]];
        const Vec3 b = mesh.positions[mesh.indices[k * 3 + 1]];
        const Vec3 tip = mesh.positions[mesh.indices[k * 3 + 2]];
        const Vec3 ra = reference.positions[reference.indices[i * 3]];
        const Vec3 rb = reference.positions[reference.indices[i * 3 + 1]];
        const Vec3 rtip = reference.positions[reference.indices[i * 3 + 2]];
        CHECK(tip.x == rtip.x);
        CHECK(tip.y == rtip.y);
        CHECK(tip.z == rtip.z);
        const Vec3 mid = (a + b) * .5f - (ra + rb) * .5f;
        CHECK(length(mid) < 1e-6f);
        CHECK(static_cast<f64>(length(a - b)) ==
              doctest::Approx(scale * static_cast<f64>(length(ra - rb))).epsilon(1e-3));
        ++k;
      }
      CHECK(k == report.sprays);
    }
  }
  // red fescue, wavy hair-grass and mat-grass; G238's chewings and hard fescue (0.5 mm at their
  // mean)
  CHECK(widened == 5);
}

TEST_CASE("sward floor: the tall sod's fewer, wider leaves keep its leaf area and cover (G265)") {
  // The meadow's tall-sod-crown recipe (content/test-scenes/meadow/tall-sod-crown.flora.json): red
  // fescue, 16,384 sliver leaves a square metre, three a shoot and four shoots a crown, a coarse
  // blade a crown. Drawn at the floor against its species' own width.
  flora::Sward p;
  p.species = "red_fescue";
  p.seed = 13701;
  p.blades_m2 = 16384;
  p.sliver = true;
  p.coarse_crown = true;
  p.growth_min = .55f;
  p.growth = 1;
  p.leaves_per_tiller = 3;
  p.tillers_per_clump = 4;
  p.clumpiness = .1f;
  p.clump_radius_m = .04f;
  p.triangle_budget = 22000;
  p.card_px = 128;
  p.fit_lods = false;  // the ground bakes the near form, which the fit does not move
  flora::Sward species = p;
  species.species_width = true;
  // G265's floor, named since G302 made the engine's 8 mm (the case below holds 8 mm).
  p.leaf_floor_mm = flora::k_sward_leaf_floor_min_mm;
  const Cover before = cover_of(species);
  const Cover after = cover_of(p);
  assets::MeshData mesh_before, mesh_after;
  flora::TreeLevels levels_before, levels_after;
  flora::TreeReport report;
  std::string error;
  REQUIRE_MESSAGE(
      flora::solve_sward(species, mesh_before, &report, &error, nullptr, &levels_before), error);
  REQUIRE_MESSAGE(flora::solve_sward(p, mesh_after, &report, &error, nullptr, &levels_after),
                  error);
  const u32 near_before = levels_before.leaf_index_end / 3;
  const u32 near_after = levels_after.leaf_index_end / 3;
  REQUIRE(levels_before.levels.size() == 2);
  REQUIRE(levels_after.levels.size() == 2);
  const u32 coarse_before = static_cast<u32>(levels_before.levels[0].indices.size() / 3);
  const u32 coarse_after = static_cast<u32>(levels_after.levels[0].indices.size() / 3);
  MESSAGE("near leaves " << near_before << " -> " << near_after << ", coarse blades "
                         << coarse_before << " -> " << coarse_after << ", drawn LAI " << before.lai
                         << " -> " << after.lai << ", cover from above " << before.blade << " -> "
                         << after.blade);
  // One leaf in 10/3, a triangle each: 4,915 of 16,384.
  CHECK(near_before == 16384);
  CHECK(near_after == 4915);
  // The leaf area is the species' within 3 %, and so the cover from above within 0.03.
  CHECK(after.lai == doctest::Approx(before.lai).epsilon(.03));
  CHECK(std::abs(after.blade - before.blade) < .03);
  // The coarse rung draws a blade a crown in each bake group the crown's drawn leaves reach: no
  // more blades than before, and nearly as many (a crown keeps three or four of its twelve).
  CHECK(coarse_after <= coarse_before);
  CHECK(coarse_after * 10 >= coarse_before * 9);
}

namespace {
// The meadow's tall-sod-crown recipe, as G265's case above cooks it.
flora::Sward tall_sod_crown() {
  flora::Sward p;
  p.species = "red_fescue";
  p.seed = 13701;
  p.blades_m2 = 16384;
  p.sliver = true;
  p.coarse_crown = true;
  p.growth_min = .55f;
  p.growth = 1;
  p.leaves_per_tiller = 3;
  p.tillers_per_clump = 4;
  p.clumpiness = .1f;
  p.clump_radius_m = .04f;
  p.triangle_budget = 22000;
  p.card_px = 128;
  p.fit_lods = false;
  return p;
}
}  // namespace

TEST_CASE("sward floor: a recipe names its floor, never under the owner's, out of the key at 0") {
  // G298 (docs/experiments/sward-leaf-floor.md). The key: the canonical text of the patch the
  // walked `g265-crown` cook wrote on 2026-12-05 (its provenance's `recipe`), which a recipe that
  // names no floor must keep word for word, and a floor that is named enters. G266 moved it once:
  // `card_tile_coverage` is on by default since, so the recipe's key carries it.
  const std::string recipe =
      R"({"species":"sward","sward":{"species":"red_fescue","seed":8801,"blades_m2":16384,)"
      R"("sliver":true,"coarse_crown":true,"segments":3,"growth_min":0.55,"growth":1.0,)"
      R"("leaves_per_tiller":3,"tillers_per_clump":4,"clumpiness":0.1,"clump_radius_m":0.04,)"
      R"("triangle_budget":22000,"card_px":128,"variant":0,"density":1.0}})";
  flora::FloraFile file;
  std::string error;
  REQUIRE_MESSAGE(flora::read_flora_file(recipe, file, error), error);
  CHECK(flora::canonical_flora_json(file) ==
        R"({"species":"sward","sward":{"between_growth":0.25,"between_share":0.0,)"
        R"("blades_m2":16384,"card_cutoff":0.5,"card_px":128,"card_tile_coverage":true,)"
        R"("cell_m":1.0,)"
        R"("clump_radius_m":0.03999999910593033,"clumpiness":0.10000000149011612,)"
        R"("coarse_crown":true,"crown_base_m":0.0,"cut_height_m":0.0,"cut_variation":0.0,)"
        R"("density":1.0,"detail_tier":"rich","fit_lods":true,"growth":1.0,)"
        R"("growth_min":0.550000011920929,"leaves_per_tiller":3,"seed":8801,"segments":3,)"
        R"("sliver":true,"species":"red_fescue","straw_share":0.10000000149011612,)"
        R"("tillers_per_clump":4,"triangle_budget":22000,"tussock_spacing_m":0.0,"variant":0}})");
  file.sward.leaf_floor_mm = 5;
  CHECK(flora::canonical_flora_json(file).find("\"leaf_floor_mm\":5") != std::string::npos);

  // The range: 0 (the engine's floor) or 2.5 to 16 mm; under the owner's floor is refused, and so
  // is a floor beside `species_width`, which asks for the species' own leaf.
  flora::Sward p = tall_sod_crown();
  for (const f32 mm : {0.0f, 2.5f, 5.0f, 8.0f, 16.0f}) {
    p.leaf_floor_mm = mm;
    CHECK_MESSAGE(flora::sward_in_range(p, error), mm << " mm: " << error);
  }
  for (const f32 mm : {-1.0f, .75f, 2.4f, 16.5f}) {
    p.leaf_floor_mm = mm;
    CHECK_FALSE_MESSAGE(flora::sward_in_range(p, error), mm << " mm accepted");
    CHECK(error.find("leaf_floor_mm") != std::string::npos);
  }
  p.leaf_floor_mm = 5;
  p.species_width = true;
  CHECK_FALSE(flora::sward_in_range(p, error));
  CHECK(error.find("species_width") != std::string::npos);

  // G302: 8 mm named is the engine's floor to the bit, so it draws the bytes no floor draws; the
  // least a recipe names is G265's 2.5 mm, the engine's floor before G302, to the bit as well (the
  // bytes that floor draws are the old default's, held by the pins of sward_tests.cpp).
  flora::Sward none = tall_sod_crown();
  flora::Sward named = none;
  named.leaf_floor_mm = 8;
  CHECK(flora::k_sward_leaf_floor_m == .008);
  CHECK(flora::k_sward_leaf_floor_min_mm == 2.5f);
  CHECK(flora::sward_leaf_floor_m(none) == flora::k_sward_leaf_floor_m);
  CHECK(flora::sward_leaf_floor_m(named) == flora::k_sward_leaf_floor_m);
  flora::Sward least = none;
  least.leaf_floor_mm = flora::k_sward_leaf_floor_min_mm;
  CHECK(flora::sward_leaf_floor_m(least) == .0025);
  assets::MeshData a, b;
  flora::TreeReport report;
  REQUIRE_MESSAGE(flora::solve_sward(none, a, &report, &error, nullptr), error);
  REQUIRE_MESSAGE(flora::solve_sward(named, b, &report, &error, nullptr), error);
  CHECK(report.sprays == 1536);  // one leaf in 10.67 of 16,384 (sward-leaf-floor.md)
  const auto same_mesh = [](const assets::MeshData& x, const assets::MeshData& y) {
    bool same = x.positions.size() == y.positions.size() && x.indices.size() == y.indices.size() &&
                std::equal(x.indices.begin(), x.indices.end(), y.indices.begin());
    for (u32 v = 0; same && v < x.positions.size(); ++v)
      same = x.positions[v].x == y.positions[v].x && x.positions[v].y == y.positions[v].y &&
             x.positions[v].z == y.positions[v].z;
    return same;
  };
  CHECK(same_mesh(a, b));
  // A short sward, the tall sod mown to 5 cm: no floor named draws 5 mm's bytes, the short
  // sward's floor to the bit, and 8 mm named is kept as named and draws other leaves.
  flora::Sward mown = tall_sod_crown();
  mown.cut_height_m = .05f;
  CHECK(flora::sward_drawn_height_m(mown) == static_cast<f64>(.05f));
  CHECK(flora::sward_leaf_floor_m(mown) == flora::k_sward_short_leaf_floor_m);
  CHECK(flora::k_sward_short_leaf_floor_m == .005);
  flora::Sward mown_five = mown;
  mown_five.leaf_floor_mm = 5;
  flora::Sward mown_eight = mown;
  mown_eight.leaf_floor_mm = 8;
  CHECK(flora::sward_leaf_floor_m(mown_five) == flora::k_sward_short_leaf_floor_m);
  CHECK(flora::sward_leaf_floor_m(mown_eight) == flora::k_sward_leaf_floor_m);
  assets::MeshData c, d, e;
  REQUIRE_MESSAGE(flora::solve_sward(mown, c, &report, &error, nullptr), error);
  CHECK(report.sprays == 2458);  // one leaf in 6.67 of 16,384
  REQUIRE_MESSAGE(flora::solve_sward(mown_five, d, &report, &error, nullptr), error);
  REQUIRE_MESSAGE(flora::solve_sward(mown_eight, e, &report, &error, nullptr), error);
  CHECK(same_mesh(c, d));
  CHECK_FALSE(same_mesh(c, e));
}

TEST_CASE("sward floor: the engine's floor is 8 mm, 5 mm where the drawn sward is short (G302)") {
  // The owner's side-by-side pictures of turf at real density (sward-leaf-floor.md, "The rule: 8
  // mm, 5 mm where the sward is short"): the uncut stands at 8 mm, the mown, grazed and trodden
  // turf and the short bent at 5 mm. The height read is the cut where one is named and lower, else
  // the profile's leaf length at the middle of the growth range; the rule is a step at
  // `k_sward_short_height_m`.
  CHECK(flora::k_sward_short_height_m == .10);
  struct Named {
    const char* name;
    const char* species;
    f32 cut_m, cut_variation, growth_min, growth;
    f64 floor_m;
  };
  // The dense recipes looked at (the meadow's tall-sod-crown with the species swapped, the cut
  // ryegrass as mown and grazed, the trodden turf's cut, the short sod's bent).
  constexpr Named k_nine[] = {
      {"ryegrass", "perennial_ryegrass", 0, 0, .55f, 1, .008},
      {"timothy", "timothy", 0, 0, .55f, 1, .008},
      {"wood melick", "wood_melick", 0, 0, .55f, 1, .008},
      {"red fescue", "red_fescue", 0, 0, .55f, 1, .008},
      {"wavy hair-grass", "wavy_hairgrass", 0, 0, .55f, 1, .008},
      {"ryegrass mown to 5 cm", "perennial_ryegrass", .05f, 0, .55f, 1, .005},
      {"ryegrass grazed to 8 cm", "perennial_ryegrass", .08f, .5f, .55f, 1, .005},
      {"ryegrass trodden to 3.5 cm", "perennial_ryegrass", .035f, .4f, .3f, 1, .005},
      {"short bent", "bent", 0, 0, .15f, .5f, .005},
  };
  for (const Named& n : k_nine) {
    flora::Sward p = tall_sod_crown();
    p.species = n.species;
    p.cut_height_m = n.cut_m;
    p.cut_variation = n.cut_variation;
    p.growth_min = n.growth_min;
    p.growth = n.growth;
    INFO(std::string(n.name));
    MESSAGE(n.name << ": height " << flora::sward_drawn_height_m(p) * 100 << " cm, floor "
                   << flora::sward_leaf_floor_m(p) * 1000 << " mm");
    CHECK(flora::sward_leaf_floor_m(p) == n.floor_m);
    // A named floor is kept whatever the height.
    p.leaf_floor_mm = n.floor_m == .008 ? 5.0f : 8.0f;
    CHECK(flora::sward_leaf_floor_m(p) != n.floor_m);
  }
  // The step and its edges: a cut at the height is not short, one a hair under it is.
  flora::Sward p = tall_sod_crown();
  p.species = "perennial_ryegrass";
  p.cut_height_m = .1f;
  CHECK(flora::sward_drawn_height_m(p) >= flora::k_sward_short_height_m);
  CHECK(flora::sward_default_leaf_floor_m(p) == flora::k_sward_leaf_floor_m);
  p.cut_height_m = .099f;
  CHECK(flora::sward_default_leaf_floor_m(p) == flora::k_sward_short_leaf_floor_m);
  // A cut above the grown leaf cuts nothing: the leaf's length is read.
  p.cut_height_m = .5f;
  CHECK(flora::sward_drawn_height_m(p) < .5);
  CHECK(flora::sward_default_leaf_floor_m(p) == flora::k_sward_leaf_floor_m);
  // A recipe naming no profile reads no height (and widens nothing).
  p.species = "no such grass";
  CHECK(flora::sward_drawn_height_m(p) == 0);
}

TEST_CASE("sward floor: the tall sod at 5 mm keeps its leaf area and cover with half the leaves") {
  // G298: G265's rule at a recipe's floor. The tall sod against its species' own leaves at G265's
  // floor (2.5 mm, G265's figures), at 5 mm (the row's acceptance) and at 8 mm, which is the
  // engine's since G302 (named, and not named).
  flora::Sward species = tall_sod_crown();
  species.species_width = true;
  const Cover reference = cover_of(species);
  struct At {
    f32 mm = 0;
    Cover cover;
    u32 near = 0, coarse = 0, triangles = 0;
  };
  At at[4];
  at[0].mm = flora::k_sward_leaf_floor_min_mm;
  at[1].mm = 5;
  at[2].mm = 8;
  at[3].mm = 0;
  for (At& x : at) {
    flora::Sward p = tall_sod_crown();
    p.leaf_floor_mm = x.mm;
    x.cover = cover_of(p);
    assets::MeshData mesh;
    flora::TreeLevels levels;
    flora::TreeReport report;
    std::string error;
    REQUIRE_MESSAGE(flora::solve_sward(p, mesh, &report, &error, nullptr, &levels), error);
    REQUIRE(levels.levels.size() == 2);
    x.near = levels.leaf_index_end / 3;
    x.coarse = static_cast<u32>(levels.levels[0].indices.size() / 3);
    x.triangles = report.triangles;
    // One leaf in floor/mean, a triangle each (uncut slivers), by G265's rule.
    const f64 scale = flora::sward_drawn_width_scale(p);
    CHECK(x.near == static_cast<u32>(std::floor(16383 / scale)) + 1);
    MESSAGE((x.mm == 0.0f ? "the engine's " : "")
            << flora::sward_leaf_floor_m(p) * 1000 << " mm: drawn " << scale
            << " times the species' width, near leaves " << x.near << ", coarse blades " << x.coarse
            << ", triangles all rungs " << x.triangles << ", drawn LAI " << x.cover.lai
            << " (species " << reference.lai << "), cover from above " << x.cover.blade
            << " (species " << reference.blade << ")");
  }
  CHECK(at[0].near == 4915);
  // At 5 mm about half the engine floor's near leaves...
  CHECK(at[1].near * 2 >= at[0].near - 1);
  CHECK(at[1].near * 2 <= at[0].near + 1);
  // ...the leaf area within 3 % of the species' and the cover from above within 0.03, as G265's
  // case holds the engine's floor (its fixture read 0.5 % and 0.011)...
  CHECK(at[1].cover.lai == doctest::Approx(reference.lai).epsilon(.03));
  CHECK(std::abs(at[1].cover.blade - reference.blade) < .03);
  // ...and the coarse rung no more blades than at the engine's floor (its error is the species'
  // widest leaf's at every floor, so the hand-off stays where it was).
  CHECK(at[1].coarse <= at[0].coarse);
  CHECK(at[2].near < at[1].near);
  // G302: at the engine's floor, 8 mm, G265's bounds hold too (the page's 0.2 % and 0.014), and a
  // recipe that names no floor draws what one naming 8 mm draws.
  CHECK(at[2].cover.lai == doctest::Approx(reference.lai).epsilon(.03));
  CHECK(std::abs(at[2].cover.blade - reference.blade) < .03);
  CHECK(at[2].coarse <= at[1].coarse);
  CHECK(at[3].near == at[2].near);
  CHECK(at[3].coarse == at[2].coarse);
  CHECK(at[3].triangles == at[2].triangles);
  CHECK(at[3].cover.lai == at[2].cover.lai);
  CHECK(at[3].cover.blade == at[2].cover.blade);
}

TEST_CASE(
    "sward floor: every profile's turf at real density keeps its leaf area and cover (G302)") {
  // The engine's floor (sward-leaf-floor.md, "The rule: 8 mm, 5 mm where the sward is short"),
  // against each species' own leaves, on
  // turf at real density, 16,384 sliver leaves a square metre: each profile's dense recipe of the
  // owner's pictures (the meadow's tall-sod-crown with the species swapped, 12 cm or taller, so
  // 8 mm; bent's the short sod's, 6 cm, so 5 mm; tufted hair-grass and mat-grass, which the
  // pictures did not have, as tall-sod-crown), and the cut turf the owner looked at, 5 mm. G265's
  // bounds: the drawn leaf area within 3 % and the cover from above within 0.03. Measured on the
  // 1,024-leaf specimens at 8 mm, ryegrass and timothy missed the cover by 0.035 and 0.054
  // (sward-leaf-floor.md has why the measure moved, and the bent grown to 12 cm it does not hold).
  // Every recipe's floor is checked in the suite; the cover of three of them (below).
  struct Turf {
    flora::Sward recipe;
    f64 floor_m;
  };
  std::vector<Turf> turf;
  flora::Sward bent = tall_sod_crown();  // the short sod's bent, standing as its species does
  bent.species = "bent";
  bent.segments = 2;
  bent.growth_min = .15f;
  bent.growth = .5f;
  bent.clump_radius_m = .03f;
  bent.species_habit = true;
  u32 widened = 0;
  for (const flora::SwardProfile& profile : flora::sward_profiles()) {
    flora::Sward p = tall_sod_crown();
    p.species = std::string(profile.name);
    // Bent is drawn by its own short recipe; G238's two short lawn kinds (creeping bentgrass at
    // 8.2 cm and annual bluegrass at 8.0 cm in this recipe) fall under the rule's 10 cm as well.
    const flora::Sward& recipe = p.species == "bent" ? bent : p;
    const bool short_sod = flora::sward_drawn_height_m(recipe) < flora::k_sward_short_height_m;
    const f64 floor_m = short_sod ? flora::k_sward_short_leaf_floor_m : flora::k_sward_leaf_floor_m;
    const f64 scale = flora::sward_drawn_width_scale(profile, floor_m);
    const f64 mean_m =
        .5 * (static_cast<f64>(profile.width_min_m) + static_cast<f64>(profile.width_max_m));
    CHECK(scale * mean_m >= floor_m * (1 - 1e-12));
    // At a scale of 1 the drawn leaves are the species' own, so there is nothing to measure.
    if (!(scale > 1)) continue;
    ++widened;
    turf.push_back({recipe, floor_m});
  }
  CHECK(widened == 13);  // all but tall fescue and cocksfoot (G238's five lawn kinds among them)
  flora::Sward cut = tall_sod_crown();
  cut.species = "perennial_ryegrass";
  cut.segments = 2;
  cut.triangle_budget = 44000;
  cut.cut_height_m = .05f;  // mown
  turf.push_back({cut, flora::k_sward_short_leaf_floor_m});
  cut.cut_height_m = .08f;  // grazed
  cut.cut_variation = .5f;
  turf.push_back({cut, flora::k_sward_short_leaf_floor_m});
  cut.cut_height_m = .035f;  // trodden
  cut.cut_variation = .4f;
  turf.push_back({cut, flora::k_sward_short_leaf_floor_m});
  CHECK(turf.size() == 16);
  // The suite measures three, a pair of bakes about ten seconds in debug: the two batch 96's
  // specimens missed by (ryegrass and timothy at 8 mm) and the mown turf at 5 mm.
  // ENGINE_SWARD_LONG_CASES=1 measures all sixteen (the page's table's eleven and G238's five).
  const bool all = sward_long_cases();
  for (const Turf& t : turf) {
    const flora::Sward& drawn = t.recipe;
    const bool standing = (drawn.cut_height_m == 0 &&
                           (drawn.species == "perennial_ryegrass" || drawn.species == "timothy")) ||
                          drawn.cut_height_m == .05f;
    INFO(drawn.species << " cut " << drawn.cut_height_m);
    CHECK(flora::sward_leaf_floor_m(drawn) == t.floor_m);
    if (!all && !standing) continue;
    flora::Sward species = drawn;
    species.species_width = true;
    const Cover own = cover_of(species);
    const Cover at = cover_of(drawn);
    const std::string cut_to =
        drawn.cut_height_m > 0 ? " cut to " + std::to_string(drawn.cut_height_m) + " m" : "";
    MESSAGE(drawn.species << cut_to << " at " << t.floor_m * 1000 << " mm, drawn "
                          << flora::sward_drawn_width_scale(drawn) << " times: drawn LAI " << at.lai
                          << " (species " << own.lai << "), cover from above " << at.blade
                          << " (species " << own.blade << "), off by "
                          << std::abs(at.blade - own.blade));
    CHECK(at.lai == doctest::Approx(own.lai).epsilon(.03));
    CHECK(std::abs(at.blade - own.blade) < .03);
  }
}

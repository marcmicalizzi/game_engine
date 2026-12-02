#include <domain/flora/sward.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <string>

// G255: what a sward hides of its ground from straight above, against what the real canopy it stands
// for hides (grass-kinds.md, section 6, "The measure"). The cook writes both figures into a patch's
// provenance (`blade_cover_from_above`, `target_cover_from_above`) and the leaves a square metre the
// recipe's leaf would need (`blades_m2_for_target_cover`); this case holds them, profile by profile,
// at the range's ceiling of 1,024 leaves a square metre.
using namespace engine;

namespace {
flora::Sward ceiling_recipe(const char* species) {
  // The meadow's dense recipe (content/test-scenes/meadow/dense.flora.json) with the species swapped:
  // a full-grown stand at the ceiling, as the forest proof of concept cooks its swards.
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
  REQUIRE_MESSAGE(flora::bake_sward_ground_over(p, mesh, levels,
                                                static_cast<f64>(report.leaf_area_index), bed, 256,
                                                ground, &error),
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

// The laws' own numbers, and that nothing without a source hides behind a default.
#include <domain/fracture/fracture.h>

#include <doctest/doctest.h>

using namespace engine;
using namespace engine::fracture;

TEST_CASE("fracture: the chance to halve is two to the D minus three") {
  CHECK(split_chance(3.0) == 1.0);
  CHECK(split_chance(2.0) == doctest::Approx(0.5).epsilon(1.0e-12));
  CHECK(split_chance(2.48) == doctest::Approx(0.69737183).epsilon(1.0e-7));
}

TEST_CASE("fracture: the blocks a top block becomes") {
  CHECK(graded_blocks_per_top(2.56, 0) == 1.0);
  CHECK(graded_blocks_per_top(3.0, 2) == 64.0);
  // Half the blocks halve: a half stays, four come, and of those two stay and sixteen come.
  CHECK(graded_blocks_per_top(2.0, 1) == doctest::Approx(4.5).epsilon(1.0e-12));
  CHECK(graded_blocks_per_top(2.0, 2) == doctest::Approx(18.5).epsilon(1.0e-12));
}

TEST_CASE("fracture: a material's law says what a source says and leaves the rest at zero") {
  const FractureLaw stone = law_of(FractureMaterial::stone);
  CHECK(stone.kind == SiteLaw::graded);
  CHECK(stone.dimension == 2.56f);
  CHECK(stone.top_size_m == 0.0f);
  CHECK(stone.levels == 0);
  CHECK(stone.grain_stretch == 1.0f);
  CHECK(law_of(FractureMaterial::concrete).dimension == 2.48f);

  // No source, no direction: the isotropic law with every number the caller's.
  const FractureLaw unknown = law_of(FractureMaterial::ungrounded);
  CHECK(unknown.kind == SiteLaw::graded);
  CHECK(unknown.grain_stretch == 1.0f);
  CHECK(unknown.dimension == 0.0f);

  const FractureLaw brick = law_of(FractureMaterial::brickwork);
  CHECK(brick.kind == SiteLaw::units);
  CHECK(brick.unit_m.x == doctest::Approx(0.2032f));
  CHECK(3.0f * brick.unit_m.y == doctest::Approx(0.2032f));
  CHECK(brick.unit_m.z == doctest::Approx(0.1016f));

  const FractureLaw glass = law_of(FractureMaterial::annealed_glass);
  CHECK(glass.kind == SiteLaw::radial);
  CHECK(glass.sectors == 0);
  CHECK(glass.first_ring_m == 0.0f);
  CHECK(glass.ring_growth == 0.0f);

  CHECK(law_of(FractureMaterial::timber).grain_stretch == 0.0f);
  CHECK(law_of(FractureMaterial::metal).kind == SiteLaw::none);
}

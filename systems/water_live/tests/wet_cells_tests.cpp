// A live domain's wet cells at tick 0 as a ground mask region's outline (W224; live_water.h,
// `wet_cells`; docs/subsystems/water_live.md, "A mask region over a live domain"): the cells whose
// depth is above zero, run by run over the domain's own grid, so a box standing out of the water is
// a hole in the outline and the dry cells round the water are out.
#include <systems/water_live/live_water.h>

#include <doctest/doctest.h>

#include <schemas/scene.h>
#include <string>
#include <vector>

using namespace engine;

TEST_CASE("water_live: a domain's wet cells at tick 0 are a mask outline's runs (W224)") {
  // 8 by 6 cells of 0.5 m. Water at 0.5 m over x in (0.5, 3), z in (0.5, 2.5): the centres of
  // cells x 1..5, z 1..4 (no centre lies on a bound). A box 1 m high over x in (1, 2), z in (1, 2)
  // stands out of it at the centres of cells x 2..3, z 2..3. Wet: 20 cells less 4.
  scene::LiveWater block;
  block.name = "pool";
  block.tier = scene::LiveWaterTier::Live;
  block.origin = WorldPos{-3.0, 1.0, 7.0};
  block.size = Vec2{4.0f, 3.0f};
  block.cell_m = 0.5f;
  scene::LiveWaterBox island;
  island.min = Vec2{1.0f, 1.0f};
  island.max = Vec2{2.0f, 2.0f};
  island.height_m = 1.0f;
  block.boxes.push_back(island);
  scene::LiveWaterRegion water;
  water.min = Vec2{0.5f, 0.5f};
  water.max = Vec2{3.0f, 2.5f};
  water.level_m = 0.5f;
  block.water.push_back(water);
  water_live::DomainDesc d;
  std::string error;
  REQUIRE_MESSAGE(water_live::domain_from_block(block, d, &error), error);
  REQUIRE(d.grid.nx == 8);
  REQUIRE(d.grid.ny == 6);
  scene::TerrainMaskCells cells;
  const u64 wet = water_live::wet_cells(d, cells);
  CHECK(wet == 16);
  CHECK(cells.nx == 8);
  CHECK(cells.nz == 6);
  CHECK(cells.cell_m == 0.5f);
  CHECK(cells.corner.x == -3.0);
  CHECK(cells.corner.z == 7.0);
  // Row by row from the corner: out, in, out, ... A depth taken as wet at zero would mark every
  // cell in ({0, 48}); the box's cells taken as wet would close the hole
  // ({9, 5, 3, 5, 3, 5, 3, 5, 10}).
  const std::vector<u32> expected = {9, 5, 3, 1, 2, 2, 3, 1, 2, 2, 3, 5, 10};
  const std::vector<u32> runs(cells.runs.begin(), cells.runs.end());
  CHECK(runs == expected);
  u64 sum = 0;
  for (const u32 r : cells.runs)
    sum += r;
  CHECK(sum == 48);
}

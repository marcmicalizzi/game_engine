// One pool of a live area as a ground mask region's outline (W372; live_water.h, `wet_piece`;
// docs/subsystems/water_live.md, "A mask region over a live domain"): an area whose water at tick 0
// stands in two pools gives each pool's seed the cells of that pool and of no other, the two
// pieces together are the area's whole outline as `wet_cells` writes it, and a seed over a dry
// cell or off the area is refused by name. No device.
#include <systems/water_live/live_water.h>

#include <doctest/doctest.h>

#include <schemas/scene.h>
#include <string>
#include <vector>

using namespace engine;

namespace {

// Two pools in one area, 16 by 8 cells of 0.5 m: a wall 1 m high round the edge and a ridge across
// x in [3, 4.5) part the water a rectangle at 0.5 m lays: the west pool, cells x 1..5 by z 1..6
// (30), and the east pool, cells x 9..11 by z 1..6 (18).
water_live::DomainDesc two_pools() {
  scene::LiveWater block;
  block.name = "camp";
  block.tier = scene::LiveWaterTier::Live;
  block.origin = WorldPos{10.0, 2.0, -4.0};
  block.size = Vec2{8.0f, 4.0f};
  block.cell_m = 0.5f;
  const Vec2 walls[5][2] = {{{0.0f, 0.0f}, {8.0f, 0.5f}}, {{0.0f, 3.5f}, {8.0f, 4.0f}},
                            {{0.0f, 0.0f}, {0.5f, 4.0f}}, {{3.0f, 0.0f}, {4.5f, 4.0f}},
                            {{6.0f, 0.0f}, {8.0f, 4.0f}}};
  for (const auto& w : walls) {
    scene::LiveWaterBox box;
    box.min = w[0];
    box.max = w[1];
    box.height_m = 1.0f;
    block.boxes.push_back(box);
  }
  scene::LiveWaterRegion water;
  water.min = Vec2{0.0f, 0.0f};
  water.max = Vec2{8.0f, 4.0f};
  water.level_m = 0.5f;
  block.water.push_back(water);
  water_live::DomainDesc d;
  std::string error;
  const bool made = water_live::domain_from_block(block, d, &error);
  REQUIRE_MESSAGE(made, error);
  return d;
}

// The cells a mask outline marks in, one flag a cell, row by row.
std::vector<bool> marked(const scene::TerrainMaskCells& c) {
  std::vector<bool> in;
  bool now = false;
  for (const u32 run : c.runs) {
    for (u32 k = 0; k < run; ++k)
      in.push_back(now);
    now = !now;
  }
  return in;
}

}  // namespace

TEST_CASE("water_live: a seed names one pool of an area's wet cells, and no other's (W372)") {
  const water_live::DomainDesc d = two_pools();
  scene::TerrainMaskCells all;
  REQUIRE(water_live::wet_cells(d, all) == 48u);
  const std::vector<bool> whole = marked(all);
  REQUIRE(whole.size() == 128u);
  scene::TerrainMaskCells west;
  scene::TerrainMaskCells east;
  u64 west_cells = 0;
  u64 east_cells = 0;
  std::string why;
  // World (11.5, -2) is cell (3, 4) of the west pool; (15.25, -3) is cell (10, 2) of the east.
  REQUIRE_MESSAGE(water_live::wet_piece(d, 11.5, -2.0, west, west_cells, &why), why);
  REQUIRE_MESSAGE(water_live::wet_piece(d, 15.25, -3.0, east, east_cells, &why), why);
  CHECK(west_cells == 30u);
  CHECK(east_cells == 18u);
  // Each piece is written over the area's whole grid, as the whole outline is.
  CHECK(west.nx == all.nx);
  CHECK(west.nz == all.nz);
  CHECK(west.cell_m == all.cell_m);
  CHECK(west.corner.x == all.corner.x);
  CHECK(west.corner.z == all.corner.z);
  const std::vector<bool> a = marked(west);
  const std::vector<bool> b = marked(east);
  REQUIRE(a.size() == whole.size());
  REQUIRE(b.size() == whole.size());
  u32 both = 0, union_differs = 0, west_out_of_west = 0;
  for (u32 i = 0; i < whole.size(); ++i) {
    both += a[i] && b[i] ? 1u : 0u;
    union_differs += (a[i] || b[i]) == whole[i] ? 0u : 1u;
    west_out_of_west += a[i] && (i % 16 > 5) ? 1u : 0u;
  }
  CHECK(both == 0u);
  CHECK(union_differs == 0u);
  CHECK(west_out_of_west == 0u);
  // A point over the ridge, which is dry, and one off the area, are refused by name.
  scene::TerrainMaskCells refused;
  u64 n = 0;
  CHECK_FALSE(water_live::wet_piece(d, 13.75, -2.0, refused, n, &why));
  CHECK(why.find("dry cell (7, 4)") != std::string::npos);
  CHECK(why.find("\"camp\"") != std::string::npos);
  CHECK_FALSE(water_live::wet_piece(d, 9.0, -2.0, refused, n, &why));
  CHECK(why.find("lies off the live water \"camp\"") != std::string::npos);
}

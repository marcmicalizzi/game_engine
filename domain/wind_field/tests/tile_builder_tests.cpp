// The tile's build in gfx's format (src/tile_builder.cpp, W215; docs/subsystems/wind_field.md,
// "The tile's build"): registered by name, sixteen sectors resampled onto the tile's cells, a lee
// behind a block for the wind that makes it and not for the wind across it, and an empty box list
// the open response with nothing solved.
#include <domain/gfx/wind_place.h>
#include <domain/wind_field/wind_field.h>

#include <doctest/doctest.h>

#include <cstring>
#include <string>

using namespace engine;

namespace {

// A 64 m tile of 4 m cells from (0, 0), a 16 m square block 12 m high at its middle; the slices at
// 2 m (the pedestrian layer) and 6 m (a crown's).
constexpr f64 k_layers[2] = {2.0, 6.0};
gfx::WindFieldBuildDesc block_tile(const gfx::WindFieldBox* box, u32 count) {
  gfx::WindFieldBuildDesc d;
  d.layers_m = std::span<const f64>(k_layers, 2);
  d.boxes = std::span<const gfx::WindFieldBox>(box, count);
  d.nx = 16;
  d.nz = 16;
  d.cell_m = 4.0;
  d.z0_m = 0.3;
  return d;
}

}  // namespace

TEST_CASE("wind_field: the tile's builder is registered, and a lee turns with the wind") {
  REQUIRE(wind_field::tile_builder_registered());
  const gfx::WindFieldBuilder* builder = gfx::find_wind_field_builder("field");
  REQUIRE(builder != nullptr);
  const gfx::WindFieldBox block{32.0, 32.0, 8.0, 8.0, 1.0, 0.0, 0.0, 12.0};
  gfx::WindFieldTile tile;
  gfx::WindFieldBuildReport report;
  std::string error;
  REQUIRE(builder->build(block_tile(&block, 1), tile, &report, &error));
  CHECK(tile.cells.size() == 2u * 16u * 16u * gfx::k_wind_place_sectors);
  CHECK(report.cells_solved > 0u);
  CHECK(report.clamped == 0u);
  MESSAGE("a 64 m tile, one block: ", report.cells_solved, " cells solved, ", report.sweeps_max,
          " sweeps at most, ", report.seconds, " s, ", tile.bytes(), " bytes kept");
  const gfx::WindFieldView view{std::span<const gfx::WindFieldTile>(&tile, 1)};
  // Wind to +x: 6 m behind the block's lee face (x 46, z 32) is its cavity; 6 m off its side
  // (x 32, z 46) is beside it; the same lee place with the wind to +z is beside it.
  const WorldPos lee{46.0, 2.0, 32.0};
  const gfx::WindResponse behind = gfx::wind_response(view, Vec2{1.0f, 0.0f}, lee, 2.0);
  const gfx::WindResponse crown = gfx::wind_response(view, Vec2{1.0f, 0.0f}, lee, 6.0);
  const gfx::WindResponse across = gfx::wind_response(view, Vec2{0.0f, 1.0f}, lee, 2.0);
  const gfx::WindResponse upwind =
      gfx::wind_response(view, Vec2{1.0f, 0.0f}, WorldPos{2, 2, 2}, 2.0);
  MESSAGE("behind the block, wind along: at 2 m ", behind.along, " along ", behind.across,
          " across, at 6 m ", crown.along, ", ", behind.turbulence,
          " gusts; wind across it: ", across.along, "; the tile's far corner: ", upwind.along);
  CHECK(behind.inside);
  // The cavity: at its floor the reversed wind of the reference's profile, a crown's height half
  // the roof's nearly still (the 2.5-D form's known wrong answer, read at its own slice instead).
  CHECK(behind.along < 0.0);
  CHECK(std::fabs(crown.along) < 0.5);
  CHECK(behind.turbulence > 1.0);
  CHECK(across.along > 0.6);
  CHECK(upwind.along > 0.8);
  // Inside the block the cells are solid: the response is nothing.
  const gfx::WindCell inside = tile.cells[(8u * 16u + 8u) * gfx::k_wind_place_sectors];  // 2 m
  CHECK(inside.along == 0);
  CHECK(inside.turbulence == 0);
  // A build is the same bytes twice.
  gfx::WindFieldTile again;
  REQUIRE(builder->build(block_tile(&block, 1), again, nullptr, nullptr));
  CHECK(std::memcmp(tile.cells.data(), again.cells.data(),
                    tile.cells.size() * sizeof(gfx::WindCell)) == 0);
}

TEST_CASE("wind_field: a tile with no box is the open response, nothing solved") {
  const gfx::WindFieldBuilder* builder = gfx::find_wind_field_builder("field");
  REQUIRE(builder != nullptr);
  gfx::WindFieldTile tile;
  gfx::WindFieldBuildReport report;
  REQUIRE(builder->build(block_tile(nullptr, 0), tile, &report, nullptr));
  CHECK(report.cells_solved == 0u);
  u32 open = 0;
  for (const gfx::WindCell& c : tile.cells)
    open += c.along == 32 && c.across == 0 && c.up == 0 && c.turbulence == 64 ? 1u : 0u;
  CHECK(open == tile.cells.size());
  gfx::WindFieldBuildDesc bad = block_tile(nullptr, 0);
  bad.nx = 0;
  std::string error;
  CHECK_FALSE(builder->build(bad, tile, nullptr, &error));
  CHECK(error == "the tile has no cells");
}

// **The build's own memory and time are bounded** (gfx::k_wind_field_max_sector_cells;
// wind_field.md, "What it costs"): a sector's grid past the desc's ceiling is refused with a
// sentence naming both, before anything is allocated. The small tile at one cell under its own
// largest grid comes first, so a build that lost the check stops there rather than reaching the
// tower.
TEST_CASE("wind_field: a sector grid past the ceiling is refused before anything is allocated") {
  const gfx::WindFieldBuilder* builder = gfx::find_wind_field_builder("field");
  REQUIRE(builder != nullptr);
  REQUIRE(builder->sector_cells != nullptr);
  const gfx::WindFieldBox block{32.0, 32.0, 8.0, 8.0, 1.0, 0.0, 0.0, 12.0};
  gfx::WindFieldBuildDesc small = block_tile(&block, 1);
  const u64 wanted = builder->sector_cells(small);
  CHECK(wanted > 0u);
  CHECK(wanted < gfx::k_wind_field_max_sector_cells);
  small.max_sector_cells = wanted - 1u;
  gfx::WindFieldTile tile;
  std::string error;
  REQUIRE_FALSE(builder->build(small, tile, nullptr, &error));
  CHECK(error == "a sector's grid wants " + std::to_string(wanted) +
                     " cells, over the ceiling of " + std::to_string(wanted - 1u));
  CHECK(tile.cells.empty());
  CHECK(tile.blend_m.empty());
  // A 200 m tower in a tile of 512 cells of 2 m: about 4.4e8 cells a sector, 22 GB at the build's
  // 50 bytes a cell, where the tile kept would be 16 MiB.
  const gfx::WindFieldBox tower{512.0, 512.0, 10.0, 10.0, 1.0, 0.0, 0.0, 200.0};
  gfx::WindFieldBuildDesc tall = block_tile(&tower, 1);
  tall.nx = 512;
  tall.nz = 512;
  tall.cell_m = 2.0;
  const u64 tall_cells = builder->sector_cells(tall);
  MESSAGE("a 200 m tower in a 1024 m tile at 2 m: ", tall_cells, " cells in its largest sector");
  CHECK(tall_cells > gfx::k_wind_field_max_sector_cells);
  REQUIRE_FALSE(builder->build(tall, tile, nullptr, &error));
  CHECK(error.find(std::to_string(tall_cells) + " cells, over the ceiling of " +
                   std::to_string(gfx::k_wind_field_max_sector_cells)) != std::string::npos);
  CHECK(tile.cells.empty());
}

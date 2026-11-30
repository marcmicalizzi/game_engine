// The tile's build in gfx's format (src/tile_builder.cpp, W215; docs/subsystems/wind_field.md,
// "The tile's build"): registered by name, sixteen sectors resampled onto the tile's cells, a lee
// behind a block for the wind that makes it and not for the wind across it, and an empty box list
// the open response with nothing solved.
#include <domain/gfx/wind_place.h>
#include <domain/wind_field/wind_field.h>

#include <doctest/doctest.h>

#include <cstring>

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

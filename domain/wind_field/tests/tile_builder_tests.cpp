// The tile's build in gfx's format (src/tile_builder.cpp, W215; docs/subsystems/wind_field.md,
// "The tile's build"): registered by name, sixteen sectors resampled onto the tile's cells, a lee
// behind a block for the wind that makes it and not for the wind across it, and an empty box list
// the open response with nothing solved.
#include <core/hash/hash.h>
#include <domain/gfx/wind_place.h>
#include <domain/wind_field/wind_field.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <span>
#include <string>
#include <utility>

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

namespace {

// A street across the seam x = 64 m between two tiles of 16 cells of 4 m (W271): four blocks, two
// straddling the seam's neighbourhood, on one ground.
const gfx::WindFieldBox k_street[4] = {{56.0, 20.0, 6.0, 6.0, 1.0, 0.0, 0.0, 12.0},
                                       {74.0, 44.0, 8.0, 6.0, 1.0, 0.0, 0.0, 15.0},
                                       {30.0, 34.0, 6.0, 10.0, 1.0, 0.0, 0.0, 10.0},
                                       {100.0, 30.0, 6.0, 6.0, 0.8, 0.6, 0.0, 18.0}};

gfx::WindFieldBuildDesc reach_tile(std::span<const gfx::WindFieldBox> boxes, i64 corner_x_mm,
                                   u32 nx) {
  gfx::WindFieldBuildDesc d;
  d.layers_m = std::span<const f64>(k_layers, 2);
  d.boxes = boxes;
  d.corner_x_mm = corner_x_mm;
  d.nx = nx;
  d.nz = 16;
  d.cell_m = 4.0;
  d.z0_m = 0.3;
  d.reach = true;
  return d;
}

}  // namespace

// **A field over many tiles: what a tile reads, and what a seam promises** (W271; wind_field.md, "A
// field over a city"). Each tile's grids hold every box whose zones reach it, on the sector's
// lattice from the world's origin, so the zones' field on a tile is the one a build of the whole
// street makes there, cell for cell; what can differ is the mass-consistent step's correction,
// which a smaller domain changes. The promise, held here against one build of both tiles together
// (the whole street, the same lattice): every cell of either tile within `k_seam_bound` of the
// whole's along and across, and the solid cells the same. A box 2 km away reaches neither tile and
// changes no byte of it.
TEST_CASE("wind_field: two tiles of a street agree with one build of both, within the bound") {
  const gfx::WindFieldBuilder* builder = gfx::find_wind_field_builder("field");
  REQUIRE(builder != nullptr);
  const std::span<const gfx::WindFieldBox> street(k_street, 4);
  gfx::WindFieldTile whole, west, east;
  gfx::WindFieldBuildReport rw, ra, rb;
  std::string error;
  REQUIRE(builder->build(reach_tile(street, 0, 32), whole, &rw, &error));
  REQUIRE(builder->build(reach_tile(street, 0, 16), west, &ra, &error));
  REQUIRE(builder->build(reach_tile(street, 64000, 16), east, &rb, &error));
  f64 most = 0.0, seam = 0.0, sum = 0.0;
  u32 n = 0, solid_differ = 0;
  for (u32 l = 0; l < 2; ++l)
    for (u32 k = 0; k < 16; ++k)
      for (u32 i = 0; i < 32; ++i)
        for (u32 s = 0; s < gfx::k_wind_place_sectors; ++s) {
          const gfx::WindFieldTile& part = i < 16 ? west : east;
          const u32 pi = i < 16 ? i : i - 16;
          const gfx::WindCell a = whole.cells[((l * 16 + k) * 32 + i) * 16 + s];
          const gfx::WindCell b = part.cells[((l * 16 + k) * 16 + pi) * 16 + s];
          solid_differ += (a.turbulence == 0) != (b.turbulence == 0) ? 1u : 0u;
          const f64 d = std::max(std::fabs(a.along - b.along), std::fabs(a.across - b.across)) /
                        gfx::k_wind_place_steps;
          most = std::max(most, d);
          if (i == 15 || i == 16) seam = std::max(seam, d);
          sum += d;
          ++n;
        }
  MESSAGE("two tiles against one build of both: the largest difference ", most,
          " of the free wind (", seam, " at the seam's two columns), the mean ", sum / n,
          "; cells solved ", ra.cells_solved + rb.cells_solved, " against ", rw.cells_solved, ", ",
          ra.seconds + rb.seconds, " s against ", rw.seconds, " s");
  CHECK(solid_differ == 0u);
  // Two of the encoding's steps, a bound this row chose and not one the model gives: the zones are
  // the same cells and values on both sides, and what is left is the mass-consistent step's
  // correction on two smaller domains, measured at one step at most and none at the seam.
  constexpr f64 k_seam_bound = 2.0 / gfx::k_wind_place_steps;
  CHECK(most <= k_seam_bound);
  // A box 2 km away reaches neither tile: the west tile is the same bytes with it.
  gfx::WindFieldBox more[5];
  for (u32 b = 0; b < 4; ++b)
    more[b] = k_street[b];
  more[4] = gfx::WindFieldBox{2000.0, 30.0, 10.0, 10.0, 1.0, 0.0, 0.0, 30.0};
  gfx::WindFieldTile west_again;
  REQUIRE(builder->build(reach_tile(std::span<const gfx::WindFieldBox>(more, 5), 0, 16), west_again,
                         nullptr, &error));
  CHECK(std::memcmp(west.cells.data(), west_again.cells.data(),
                    west.cells.size() * sizeof(gfx::WindCell)) == 0);
  // A tile no box reaches is the open response, nothing solved.
  gfx::WindFieldBuildReport far;
  gfx::WindFieldTile open;
  REQUIRE(builder->build(reach_tile(street, 1024000, 16), open, &far, &error));
  CHECK(far.cells_solved == 0u);
  CHECK(builder->sector_cells(reach_tile(street, 1024000, 16)) == 0u);
  // A tile with no box of its own in the wake of a slab whose footprint stands 95 m upwind of it,
  // past URock's 60 m: only the first pick, the boxes whose zones reach the tile, brings the slab
  // into the tile's grids (its cavity is about 190 m, its wake three of them), so the tile has a
  // grid to solve where a rule of footprints alone would leave it open.
  const gfx::WindFieldBox slab[1] = {{-100.0, 32.0, 5.0, 60.0, 1.0, 0.0, 0.0, 40.0}};
  CHECK(builder->sector_cells(reach_tile(std::span<const gfx::WindFieldBox>(slab, 1), 0, 16)) > 0u);
  // And the sector that carries a slab's lee onto the tile (sector 0, the wind to +x) is the one
  // that solved it: the same slab at half the height (a cavity of about 109 m, its grids about a
  // quarter of the 40 m slab's, so the case stays seconds in msvc-debug), and at the tile's first
  // column, 97 m behind its lee face, the floor reads under half the free wind where the open
  // response is 1 along. A pick of footprints alone leaves sector 0 open there while other
  // sectors' grids still take the slab (batch 84's read: `sector_cells` alone, the largest over
  // sixteen, did not see it).
  const gfx::WindFieldBox low[1] = {{-100.0, 32.0, 5.0, 60.0, 1.0, 0.0, 0.0, 20.0}};
  gfx::WindFieldTile lee;
  REQUIRE(builder->build(reach_tile(std::span<const gfx::WindFieldBox>(low, 1), 0, 16), lee,
                         nullptr, &error));
  const gfx::WindCell behind = lee.cells[((0u * 16u + 8u) * 16u + 0u) * 16u + 0u];
  MESSAGE("97 m behind a 20 m slab, sector 0, at 2 m: along ", static_cast<int>(behind.along),
          " of ", gfx::k_wind_place_steps, " a free wind");
  CHECK(static_cast<int>(behind.along) < 16);
}

// **A tile's stop reaches its solve** (W271; wind_field.md, "What a load waits for"): the tile
// builder hands the desc's stop to each sector's solve, which asks it before each sweep, so a stop
// already answering true gives the tile up before its first sweep, with the error saying so, having
// asked once; the renderer's release sets its flag while a tile of a city builds.
TEST_CASE("wind_field: a tile whose stop is set gives up at its first sweep") {
  const gfx::WindFieldBuilder* builder = gfx::find_wind_field_builder("field");
  REQUIRE(builder != nullptr);
  u32 asked = 0;
  gfx::WindFieldBuildDesc d = reach_tile(std::span<const gfx::WindFieldBox>(k_street, 4), 0, 16);
  d.stop = [](const void* context) {
    ++*static_cast<u32*>(const_cast<void*>(context));
    return true;
  };
  d.stop_context = &asked;
  gfx::WindFieldTile tile;
  std::string error;
  CHECK_FALSE(builder->build(d, tile, nullptr, &error));
  CHECK(error == "the build was stopped");
  CHECK(asked == 1u);
}

// **A tile by multigrid is the line solve's tile within a step** (W298; wind_field.md, "The solve
// by multigrid"): the desc's switch reaches every sector's solve, the report counts its cycles and
// the cells it relaxed, every cell and sector of the tile is within one of the encoding's steps of
// the line solve's with the gusts the same bytes (the zones', which no solve moves), and the build
// is the same bytes twice.
TEST_CASE("wind_field: a tile built by multigrid is the line solve's within one step") {
  const gfx::WindFieldBuilder* builder = gfx::find_wind_field_builder("field");
  REQUIRE(builder != nullptr);
  const gfx::WindFieldBox block{32.0, 32.0, 8.0, 8.0, 1.0, 0.0, 0.0, 12.0};
  gfx::WindFieldBuildDesc d = block_tile(&block, 1);
  gfx::WindFieldTile line, cycled, again;
  gfx::WindFieldBuildReport by_line, by_cycles;
  std::string error;
  REQUIRE(builder->build(d, line, &by_line, &error));
  d.multigrid = true;
  REQUIRE(builder->build(d, cycled, &by_cycles, &error));
  REQUIRE(builder->build(d, again, nullptr, &error));
  REQUIRE(cycled.cells.size() == line.cells.size());
  u32 stepped = 0, beyond = 0, gusts = 0;
  for (u32 n = 0; n < line.cells.size(); ++n) {
    const gfx::WindCell a = line.cells[n], b = cycled.cells[n];
    const i32 most = std::max({std::abs(i32{a.along} - i32{b.along}),
                               std::abs(i32{a.across} - i32{b.across}),
                               std::abs(i32{a.up} - i32{b.up})});
    stepped += most == 1 ? 1u : 0u;
    beyond += most > 1 ? 1u : 0u;
    gusts += a.turbulence != b.turbulence ? 1u : 0u;
  }
  u32 without = 0, cycles = 0;
  for (u32 s = 0; s < gfx::k_wind_place_sectors; ++s) {
    CHECK(by_line.sector_cycles[s] == 0u);
    without += by_cycles.sector_cycles[s] == 0u ? 1u : 0u;
    cycles = std::max(cycles, by_cycles.sector_cycles[s]);
  }
  MESSAGE("a 64 m tile, one block: multigrid ", cycles, " cycles at most, ", by_cycles.sweeps_max,
          " sweeps, ", by_cycles.cell_sweeps, " cells relaxed; line ", by_line.sweeps_max,
          " sweeps, ", by_line.cell_sweeps, "; cells a step apart ", stepped, ", more than a step ",
          beyond, " of ", line.cells.size());
  CHECK(by_line.cell_sweeps > 0u);
  CHECK(by_cycles.cell_sweeps > 0u);
  CHECK(by_cycles.capped == 0u);
  CHECK(without == 0u);
  CHECK(beyond == 0u);
  CHECK(gusts == 0u);
  CHECK(std::memcmp(cycled.cells.data(), again.cells.data(),
                    cycled.cells.size() * sizeof(gfx::WindCell)) == 0);
}

namespace {

// The key of a desc from the registered builder (its registration is the first case's to hold).
u64 key_of(const gfx::WindFieldBuildDesc& d) {
  const gfx::WindFieldBuilder* builder = gfx::find_wind_field_builder("field");
  if (builder == nullptr || builder->tile_key == nullptr) return 0;
  return builder->tile_key(d).key;
}

}  // namespace

// **A tile's key is everything its build reads** (W216; wind_field.md, "A built tile kept and read
// back"): each input `tile_key` takes, moved alone, is another key, in the one-tile form and in the
// form of a tile of many. An input the build gains has a line here in the same commit.
TEST_CASE("wind_field: a tile's key moves with each input its build reads") {
  const gfx::WindFieldBuilder* builder = gfx::find_wind_field_builder("field");
  REQUIRE(builder != nullptr);
  REQUIRE(builder->tile_key != nullptr);
  for (const bool reach : {false, true}) {
    INFO("reach ", reach);
    gfx::WindFieldBuildDesc base =
        reach_tile(std::span<const gfx::WindFieldBox>(k_street, 4), 0, 16);
    base.reach = reach;
    const u64 key = key_of(base);
    CHECK(key != 0u);
    CHECK(key_of(base) == key);
    CHECK(builder->tile_key(base).version == wind_field::k_tile_version);
    const auto moves = [&](const char* what, const auto& change) {
      INFO(what);
      gfx::WindFieldBuildDesc d = base;
      change(d);
      CHECK(key_of(d) != key);
    };
    using Desc = gfx::WindFieldBuildDesc;
    moves("corner x", [](Desc& d) { d.corner_x_mm += 4000; });
    moves("corner z", [](Desc& d) { d.corner_z_mm += 4000; });
    moves("cells along x", [](Desc& d) { d.nx = 17; });
    moves("cells along z", [](Desc& d) { d.nz = 17; });
    moves("the cell", [](Desc& d) { d.cell_m = 5.0; });
    moves("the ground", [](Desc& d) { d.ground_y = 0.5; });
    moves("the roughness", [](Desc& d) { d.z0_m = 0.5; });
    moves("the ceiling", [](Desc& d) { d.max_sector_cells -= 1u; });
    moves("the form", [](Desc& d) { d.reach = !d.reach; });
    moves("the solve", [](Desc& d) { d.multigrid = !d.multigrid; });
    constexpr f64 k_higher[2] = {2.0, 7.0};
    constexpr f64 k_three[3] = {2.0, 6.0, 9.0};
    moves("a slice's height", [&](Desc& d) { d.layers_m = std::span<const f64>(k_higher, 2); });
    moves("a slice more", [&](Desc& d) { d.layers_m = std::span<const f64>(k_three, 3); });
    moves("a slice fewer", [](Desc& d) { d.layers_m = std::span<const f64>(k_layers, 1); });
    // The boxes: each number of one that stands in the tile, their count and their order.
    const auto box_moves = [&](const char* what, const auto& change) {
      INFO(what);
      gfx::WindFieldBox street[4] = {k_street[0], k_street[1], k_street[2], k_street[3]};
      change(street);
      gfx::WindFieldBuildDesc d = base;
      d.boxes = std::span<const gfx::WindFieldBox>(street, 4);
      CHECK(key_of(d) != key);
    };
    using Street = gfx::WindFieldBox[4];
    box_moves("a box's x", [](Street& s) { s[2].x += 0.25; });
    box_moves("a box's z", [](Street& s) { s[2].z += 0.25; });
    box_moves("a box's half x", [](Street& s) { s[2].half_x += 0.25; });
    box_moves("a box's half z", [](Street& s) { s[2].half_z += 0.25; });
    box_moves("a box's height", [](Street& s) { s[2].top_y += 0.25; });
    box_moves("a box's base alone", [](Street& s) { s[2].base_y += 0.25; });
    box_moves("a box's turn", [](Street& s) { s[2].axis_x = 0.6, s[2].axis_z = 0.8; });
    // Each axis number alone, the turned box's: a mirrored turn is another box.
    box_moves("a box's axis x alone", [](Street& s) { s[3].axis_x = -s[3].axis_x; });
    box_moves("a box's axis z alone", [](Street& s) { s[3].axis_z = -s[3].axis_z; });
    box_moves("the boxes' order", [](Street& s) { std::swap(s[0], s[2]); });
    moves("a box fewer", [](Desc& d) { d.boxes = d.boxes.first(3); });
  }
}

// **And nothing else**: what the build does not read moves no key, or a kept tile would be built
// again for a change that cannot show in it.
TEST_CASE("wind_field: what a tile's build does not read moves no key") {
  gfx::WindFieldBuildDesc base = reach_tile(std::span<const gfx::WindFieldBox>(k_street, 4), 0, 16);
  const u64 key = key_of(base);
  REQUIRE(key != 0u);
  gfx::WindFieldBuildDesc d = base;
  int unread = 0;
  d.stop = [](const void*) { return false; };
  d.stop_context = &unread;
  d.sector_done = [](const void*, u32, const gfx::WindFieldBuildReport&) {};
  d.sector_context = &unread;
  CHECK(key_of(d) == key);
  // A box raised whole: the build takes its height from its own base.
  gfx::WindFieldBox street[6] = {k_street[0], k_street[1], k_street[2], k_street[3]};
  street[1].base_y += 30.0, street[1].top_y += 30.0;
  d.boxes = std::span<const gfx::WindFieldBox>(street, 4);
  CHECK(key_of(d) == key);
  street[1] = k_street[1];
  // A box with no height, which the build leaves out, and one 2 km off, which reaches no sector.
  street[4] = gfx::WindFieldBox{40.0, 50.0, 4.0, 4.0, 1.0, 0.0, 3.0, 3.0};
  street[5] = gfx::WindFieldBox{2000.0, 30.0, 20.0, 20.0, 1.0, 0.0, 0.0, 60.0};
  d.boxes = std::span<const gfx::WindFieldBox>(street, 6);
  CHECK(key_of(d) == key);
  // The one-tile form's apron is the tallest box's anywhere, so there the far one is read.
  d.reach = false;
  base.reach = false;
  CHECK(key_of(d) != key_of(base));
  d.boxes = std::span<const gfx::WindFieldBox>(street, 5);
  CHECK(key_of(d) == key_of(base));
  // No slice named is the pedestrian layer named.
  constexpr f64 k_pedestrian[1] = {2.0};
  gfx::WindFieldBuildDesc none = base, named = base;
  none.layers_m = {};
  named.layers_m = std::span<const f64>(k_pedestrian, 1);
  CHECK(key_of(none) == key_of(named));
  // A desc the build refuses for having no cells is kept under nothing.
  none.nx = 0;
  CHECK(key_of(none) == 0u);
}

// **One key is one tile's bytes**, at the edge of what the key leaves out: a tower walked away from
// a small tile 20 m a step until the key is the key without it, and the tile built with it there is
// the tile built with none. A box left out of the key one step too soon fails here. The tower
// leaves the sectors' grids last; a slender mast, whose zones are short and whose blending reach is
// three of its heights, leaves the blending heights last, so each of the two readings is an edge.
TEST_CASE("wind_field: a box the key leaves out changes no byte of the tile") {
  const gfx::WindFieldBuilder* builder = gfx::find_wind_field_builder("field");
  REQUIRE(builder != nullptr);
  constexpr gfx::WindFieldBox k_walked[2] = {{16.0, 16.0, 6.0, 6.0, 1.0, 0.0, 0.0, 16.0},
                                             {16.0, 16.0, 2.0, 2.0, 1.0, 0.0, 0.0, 60.0}};
  for (const gfx::WindFieldBox& walked : k_walked) {
    INFO("a box ", walked.top_y, " m tall");
    gfx::WindFieldBox boxes[2] = {{16.0, 16.0, 4.0, 4.0, 1.0, 0.0, 0.0, 8.0}, walked};
    gfx::WindFieldBuildDesc one = reach_tile(std::span<const gfx::WindFieldBox>(boxes, 1), 0, 8);
    one.nz = 8;
    gfx::WindFieldBuildDesc two = one;
    two.boxes = std::span<const gfx::WindFieldBox>(boxes, 2);
    const u64 alone = key_of(one);
    REQUIRE(alone != 0u);
    u32 read_at = 0;
    for (u32 step = 2; step < 100; ++step) {
      boxes[1].x = 16.0 + 20.0 * step;
      if (key_of(two) == alone) break;
      read_at = step;
    }
    REQUIRE(key_of(two) == alone);
    CHECK(read_at >= 2u);  // the walk began where the box is read
    MESSAGE("a box ", walked.top_y, " m tall is in a 32 m tile's key to ", 20u * read_at,
            " m from its middle");
    gfx::WindFieldTile a, b;
    std::string error;
    REQUIRE(builder->build(one, a, nullptr, &error));
    REQUIRE(builder->build(two, b, nullptr, &error));
    REQUIRE(a.cells.size() == b.cells.size());
    REQUIRE(a.blend_m.size() == b.blend_m.size());
    CHECK(std::memcmp(a.cells.data(), b.cells.data(), a.cells.size() * sizeof(gfx::WindCell)) == 0);
    CHECK(std::memcmp(a.blend_m.data(), b.blend_m.data(), a.blend_m.size()) == 0);
  }
}

// **The key is the same number from every toolchain**, since a derived-data root is shared between
// them: the street's tile in both forms. Taken on MSVC 14.51 (msvc-debug) and reproduced by
// GCC 13 (linux-gcc-release) and Clang 18 (linux-clang-debug), 2026-12-28. It moves with
// `k_tile_version` and with an input the build gains, and with nothing else.
TEST_CASE("wind_field: a tile's key is one number on every toolchain") {
  gfx::WindFieldBuildDesc d = reach_tile(std::span<const gfx::WindFieldBox>(k_street, 4), 0, 16);
  const u64 of_many = key_of(d);
  d.reach = false;
  const u64 of_one = key_of(d);
  // The first values, W216's: `k_tile_version` 1 as MSVC 14.51 gave them (msvc-debug, 2026-12-28).
  constexpr u64 k_of_many = 0x31bd1e4db101f25full;
  constexpr u64 k_of_one = 0xb2409f4055334a76ull;
  CHECK_MESSAGE(of_many == k_of_many, "a tile of many's key is ", of_many);
  CHECK_MESSAGE(of_one == k_of_one, "the one-tile form's key is ", of_one);
}

// **A built tile's bytes, pinned**: a kept tile is found by its key alone, so a change of the build
// that moves its bytes and not `k_tile_version` would leave every kept tile stale and unseen. A
// small tile of two boxes, one turned: a tile of many by the line solve, and the one-tile form by
// multigrid, so both forms and both solves are in it. **When a hash here moves, `k_tile_version`
// goes up in the same commit**, then the pins are taken again; a hash that holds is no proof that
// no tile moved, two boxes being two boxes. Taken on MSVC 14.51 (msvc-debug) and reproduced by
// GCC 13 (linux-gcc-release) and Clang 18 (linux-clang-debug), 2026-12-28: a root is shared
// between them.
TEST_CASE("wind_field: a built tile's bytes are the version's, on every toolchain") {
  const gfx::WindFieldBuilder* builder = gfx::find_wind_field_builder("field");
  REQUIRE(builder != nullptr);
  constexpr gfx::WindFieldBox k_pair[2] = {{12.0, 12.0, 4.0, 4.0, 1.0, 0.0, 0.0, 8.0},
                                           {23.0, 20.0, 3.0, 5.0, 0.8, 0.6, 0.0, 6.0}};
  gfx::WindFieldBuildDesc d = reach_tile(std::span<const gfx::WindFieldBox>(k_pair, 2), 0, 8);
  d.nz = 8;
  const auto built_hash = [builder](const gfx::WindFieldBuildDesc& desc) {
    gfx::WindFieldTile tile;
    gfx::WindFieldBuildReport report;
    std::string error;
    REQUIRE_MESSAGE(builder->build(desc, tile, &report, &error), error);
    CHECK(report.cells_solved > 0u);
    REQUIRE(tile.cells.size() == 2u * 8u * 8u * gfx::k_wind_place_sectors);
    REQUIRE(tile.blend_m.size() == 8u * 8u);
    const u64 cells = hash_bytes(tile.cells.data(), tile.cells.size() * sizeof(gfx::WindCell));
    return hash_bytes(tile.blend_m.data(), tile.blend_m.size(), cells);
  };
  const u64 of_many = built_hash(d);
  d.reach = false;
  d.multigrid = true;
  const u64 of_one = built_hash(d);
  // The first values, W216's: `k_tile_version` 1 as MSVC 14.51 built them (msvc-debug, 2026-12-28).
  constexpr u64 k_of_many = 0x74e828b0f4f80783ull;
  constexpr u64 k_of_one = 0xd19f5318d24114c0ull;
  CHECK_MESSAGE(of_many == k_of_many, "a tile of many's bytes hash to ", of_many);
  CHECK_MESSAGE(of_one == k_of_one, "the one-tile form's bytes hash to ", of_one);
}

// **Each sector says where it is** (W277; wind_field.md, "What a city tile costs"): the report
// carries each solved sector's cells, sweeps and divergence, and `sector_done` is called once a
// solved sector, in the sectors' order, with the report so far.
TEST_CASE("wind_field: a tile reports each sector's solve as it ends") {
  const gfx::WindFieldBuilder* builder = gfx::find_wind_field_builder("field");
  REQUIRE(builder != nullptr);
  struct Seen {
    u32 calls = 0;
    u32 last = 0;
    bool ordered = true;
  } seen;
  gfx::WindFieldBuildDesc d = reach_tile(std::span<const gfx::WindFieldBox>(k_street, 4), 0, 16);
  d.sector_done = [](const void* context, u32 sector, const gfx::WindFieldBuildReport& so_far) {
    Seen& s = *static_cast<Seen*>(const_cast<void*>(context));
    if ((s.calls > 0 && sector <= s.last) || so_far.sector_sweeps[sector] == 0) s.ordered = false;
    s.last = sector;
    ++s.calls;
  };
  d.sector_context = &seen;
  gfx::WindFieldTile tile;
  gfx::WindFieldBuildReport report;
  std::string error;
  REQUIRE(builder->build(d, tile, &report, &error));
  u32 solved = 0;
  u64 cells = 0;
  for (u32 s = 0; s < gfx::k_wind_place_sectors; ++s) {
    solved += report.sector_cells[s] > 0 ? 1u : 0u;
    cells += report.sector_cells[s];
  }
  CHECK(solved > 0u);
  CHECK(seen.calls == solved);
  CHECK(seen.ordered);
  CHECK(cells == report.cells_solved);
  CHECK(report.capped == 0u);
}

// A tile's live body (roadmap W335, W254's first stage; docs/experiments/water-tile-bodies.md). No
// device: which body draws which tile as W253's tiles wake and retire, the bed and depths a body is
// handed, and the area's account over the wakes and retirements a walker causes. Every case holds
// a property (a count, a square, an account closing within a rounding bound), never a hash.

#include <systems/water_live/tile_bodies.h>
#include <systems/water_live/tiles.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

using namespace engine;
using water_live::DomainDesc;
using water_live::k_tile_cells;
using water_live::TileBodies;
using water_live::TileBodyGrid;
using water_live::TiledArea;
using water_live::TileObserver;
using water_live::TileTick;

namespace {

constexpr f64 k_tick_s = 1.0 / 60.0;
constexpr f32 k_cell = 0.25f;
constexpr f64 k_tile_m = 16.0;  // a tile's side: 64 cells of 0.25 m

// A flat-floored lake of `nx` x `ny` cells of 0.25 m, 0.2 m deep, its corner at world cell (cx,
// cz) and its datum `datum`, walls all round, Manning's n 0.03.
DomainDesc lake(u32 nx, u32 ny, i32 cx, i32 cz, f64 datum) {
  DomainDesc d;
  d.name = "lake";
  d.live = true;
  d.grid.nx = nx;
  d.grid.ny = ny;
  d.grid.cell_m = k_cell;
  d.grid.origin = WorldPos{cx * 0.25, datum, cz * 0.25};
  d.manning = 0.03;
  d.bed_m.resize(nx * ny);
  d.depth_m.resize(nx * ny);
  for (u32 i = 0; i < d.bed_m.size(); ++i) {
    d.bed_m[i] = 0.5;
    d.depth_m[i] = 0.2;
  }
  return d;
}

// The rounding an account may carry, as W253's cases bound it (tiles_tests.cpp): at most four
// roundings of each wet cell's water a sub-step and one a cell in a sum, so |error| <= (4 s + n)
// eps V over s sub-steps, eps = 2^-53.
f64 rounding_bound(u64 substeps, u64 cells, f64 volume) {
  const f64 eps = 1.1102230246251565e-16;
  return (4.0 * static_cast<f64>(substeps) + static_cast<f64>(cells)) * eps * volume;
}

// The bodies a scene would author for a row of `count` tiles from world x `x0`: 64 x 64 cells of
// 0.25 m at each square's corner, at the datum.
std::vector<TileBodyGrid> row_bodies(f64 x0, u32 count, f64 datum) {
  std::vector<TileBodyGrid> out;
  for (u32 k = 0; k < count; ++k)
    out.push_back(
        TileBodyGrid{WorldPos{x0 + k * k_tile_m, datum, 0.0}, k_tile_cells, k_tile_cells, k_cell});
  return out;
}

}  // namespace

TEST_CASE(
    "water_live: a body is drawn for each awake tile and no other as a walker crosses tiles") {
  // Four tiles in a row (64 m of 0.25 m cells, one tile across), a walker along z = 8 m from far
  // west to far east and back: 64 m to wake, 16 m to hold. A mound of 2 cm in the first tile keeps
  // water moving across the seams while tiles wake and retire. At every tick each awake tile's body
  // is drawn and no other is, and the area's account closes.
  DomainDesc d = lake(4 * k_tile_cells, k_tile_cells, 0, 0, -1.0);
  TiledArea tiles;
  std::string error;
  REQUIRE_MESSAGE(tiles.create(d, {}, &error), error);
  REQUIRE(tiles.tile_count() == 4u);
  const std::vector<TileBodyGrid> grids = row_bodies(0.0, 4, -1.0);
  TileBodies bodies;
  REQUIRE_MESSAGE(bodies.create(tiles, d, {grids.data(), grids.size()}, &error), error);
  REQUIRE(bodies.bodied() == 4u);
  for (u32 t = 0; t < 4; ++t) {
    CHECK(bodies.body_of(t) == t);
    CHECK(bodies.tile_of(t) == t);
    // Each body at its tile's square, and the tile's levels the lake's: 0.5 m of bed and 0.2 m of
    // water over a datum a metre down.
    CHECK(bodies.square(t).x0 == i64{t} * k_tile_cells);
    CHECK(bodies.square(t).y0 == 0);
    CHECK(bodies.square(t).wet);
    CHECK(bodies.square(t).level_min_m == doctest::Approx(-0.3));
    CHECK(bodies.square(t).level_max_m == doctest::Approx(-0.3));
  }
  // The walk: x from -90 m to 154 m and back, a metre a tick, the mound laid once tile 0 wakes.
  std::vector<f64> path;
  for (f64 x = -90.0; x <= 154.0; x += 1.0)
    path.push_back(x);
  for (f64 x = 154.0; x >= -90.0; x -= 1.0)
    path.push_back(x);
  // A second and a half's rest far to the west, so every decision read on the way is applied.
  for (u32 k = 0; k < 90; ++k)
    path.push_back(-90.0);
  bool mound = false;
  u32 mismatches = 0;
  u32 most_awake = 0;
  f64 worst = 0.0;
  for (u64 k = 0; k < path.size(); ++k) {
    const TileObserver o{path[k], 8.0};
    TileTick t;
    t.tick = k + 1;
    t.length_s = k_tick_s;
    t.world_rate = 1.0;
    t.observers = {&o, 1};
    tiles.tick(t);
    if (!mound && tiles.awake(0)) {
      std::span<f64> h = tiles.page_depth(0);
      for (u32 y = 28; y < 36; ++y)
        for (u32 x = 28; x < 36; ++x)
          h[y * 64 + x] += 0.02;
      mound = true;
    }
    bodies.place(tiles);
    // A body for each awake tile, at its square, and for no other.
    for (u32 i = 0; i < tiles.tile_count(); ++i)
      if (bodies.drawn(i) != tiles.awake(i)) ++mismatches;
    if (bodies.drawn_count() != tiles.awake_count()) ++mismatches;
    most_awake = std::max(most_awake, tiles.awake_count());
    // The account (tiles.h): volume == woken - retired + source - edge_out - seam_out + roundoff,
    // the mound added by hand counted beside what was woken.
    const water_live::TileAccount& a = tiles.account();
    const f64 laid = mound ? 64.0 * 0.02 * 0.0625 : 0.0;
    const f64 expect = laid + a.woken_m3 - a.retired_m3 + a.source_m3 - a.edge_out_m3 -
                       a.seam_out_m3 + a.roundoff_m3;
    const f64 bound = rounding_bound(a.substeps, 4u * 64u * 64u, a.woken_m3 + laid);
    const f64 error_m3 = std::fabs(tiles.volume_m3() - expect);
    worst = std::max(worst, error_m3 / (bound > 0.0 ? bound : 1.0));
    if (error_m3 > bound) {
      FAIL_CHECK("the account does not close at tick " << t.tick << ": " << error_m3 << " m3 over "
                                                       << bound);
      break;
    }
  }
  const water_live::TileAccount& a = tiles.account();
  MESSAGE("ticks " << path.size() << ", wakes " << a.wakes << ", retires " << a.retires
                   << ", bodies appeared " << bodies.appeared() << " and left " << bodies.left()
                   << ", most drawn " << bodies.most_drawn() << ", the account's worst " << worst
                   << " of its bound");
  CHECK(mismatches == 0u);
  // Every wake the walker's: the mound wakes nothing by need (a tile woken by need retires only
  // once settled, which the counts below do not wait for).
  CHECK(a.wakes_by[static_cast<u32>(water_live::TileWake::need)] == 0u);
  // Every tile woke and retired on the way out and again on the way back.
  CHECK(a.wakes >= 8u);
  CHECK(a.retires >= 8u);
  // A body appears at a wake and leaves at a retirement (a tile retired and woken again in one tick
  // keeps its body, so neither count passes the tiles').
  CHECK(bodies.appeared() >= 8u);
  CHECK(bodies.left() >= 8u);
  CHECK(bodies.appeared() <= a.wakes);
  CHECK(bodies.left() <= a.retires);
  CHECK(bodies.appeared() == bodies.left());
  CHECK(bodies.most_drawn() == most_awake);
  CHECK(tiles.awake_count() == 0u);
  CHECK(bodies.drawn_count() == 0u);
}

TEST_CASE("water_live: a tile's body is its square's, and a tile with none is counted") {
  // An area whose corner is 16 cells into its first tile (world cell 16), three tiles long and one
  // across. Bodies: the second and third tiles' squares, one at the wrong height and one of the
  // wrong size on the first tile's square (neither is its body), and one that is no tile's.
  DomainDesc d = lake(144, 64, 16, 0, 2.0);
  // A dry strip at the west end, so a tile's levels are read over its wet cells only.
  for (u32 y = 0; y < 64; ++y)
    for (u32 x = 0; x < 8; ++x)
      d.depth_m[y * 144 + x] = 0.0;
  TiledArea tiles;
  std::string error;
  REQUIRE_MESSAGE(tiles.create(d, {}, &error), error);
  REQUIRE(tiles.tile_count() == 3u);
  std::vector<TileBodyGrid> grids;
  grids.push_back(TileBodyGrid{WorldPos{16.0, 2.0, 0.0}, 64, 64, k_cell});   // tile 1
  grids.push_back(TileBodyGrid{WorldPos{0.0, 2.5, 0.0}, 64, 64, k_cell});    // wrong height
  grids.push_back(TileBodyGrid{WorldPos{0.0, 2.0, 0.0}, 32, 64, k_cell});    // wrong size
  grids.push_back(TileBodyGrid{WorldPos{32.0, 2.0, 0.0}, 64, 64, k_cell});   // tile 2
  grids.push_back(TileBodyGrid{WorldPos{100.0, 2.0, 0.0}, 64, 64, k_cell});  // no tile's
  TileBodies bodies;
  REQUIRE_MESSAGE(bodies.create(tiles, d, {grids.data(), grids.size()}, &error), error);
  CHECK(bodies.bodied() == 2u);
  CHECK(bodies.unbodied() == 1u);
  CHECK(bodies.body_of(0) == ~0u);
  CHECK(bodies.body_of(1) == 0u);
  CHECK(bodies.body_of(2) == 3u);
  CHECK(bodies.tile_of(1) == ~0u);
  CHECK(bodies.tile_of(2) == ~0u);
  CHECK(bodies.tile_of(4) == ~0u);
  // The first tile's square starts 16 cells west of the area.
  CHECK(bodies.square(0).x0 == -16);
  CHECK(bodies.square(1).x0 == 48);
  // Every tile awake (an observer in the middle holds all three): the tile with no body draws none.
  const TileObserver o{20.0, 8.0};
  TileTick t;
  t.tick = 1;
  t.length_s = k_tick_s;
  t.observers = {&o, 1};
  tiles.tick(t);
  REQUIRE(tiles.awake_count() == 3u);
  bodies.place(tiles);
  CHECK(bodies.drawn_count() == 2u);
  CHECK(!bodies.drawn(0));
  CHECK(bodies.drawn(1));
  CHECK(bodies.drawn(2));
  // A body's depths and bed are the area's at its cells and zero outside the area: the first
  // tile's square has 16 columns west of the area and 8 dry ones inside it.
  std::vector<f32> h(64 * 64, -1.0f);
  std::vector<f32> bed(64 * 64, -1.0f);
  bodies.depths(tiles, 0, {h.data(), h.size()});
  bodies.beds(d, 0, {bed.data(), bed.size()});
  for (u32 j = 0; j < 64; ++j) {
    for (u32 i = 0; i < 64; ++i) {
      const f32 want_h = i < 16 ? 0.0f : static_cast<f32>(tiles.depth(i - 16, j));
      const f32 want_bed = i < 16 ? 0.0f : 0.5f;
      if (h[j * 64 + i] != want_h || bed[j * 64 + i] != want_bed) {
        FAIL_CHECK("cell (" << i << ", " << j << "): depth " << h[j * 64 + i] << ", bed "
                            << bed[j * 64 + i]);
        j = 64;
        break;
      }
    }
  }
  CHECK(h[5 * 64 + 20] == 0.0f);  // dry inside the area
  CHECK(h[5 * 64 + 30] == 0.2f);  // the lake
  // A tile's levels over its wet cells: 2 + 0.5 + 0.2.
  CHECK(bodies.square(0).wet);
  CHECK(bodies.square(0).level_min_m == doctest::Approx(2.7));
  // Two bodies on one square are refused by name.
  grids.push_back(TileBodyGrid{WorldPos{32.0, 2.0, 0.0}, 64, 64, k_cell});
  TileBodies twice;
  CHECK(!twice.create(tiles, d, {grids.data(), grids.size()}, &error));
  CHECK(error.find("two grid bodies") != std::string::npos);
}

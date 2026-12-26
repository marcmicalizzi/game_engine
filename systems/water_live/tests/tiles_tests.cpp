// Tiles that wake and retire, the reference's form (roadmap W253; docs/experiments/water-tiles.md).
// No device. Every case holds a property (one grid against the tiles, an account closing, a count
// of wakes and retirements, a bound from the mechanics with room), never a hash of a moving state.

#include "mixed_stream.h"

#include <systems/water_live/mixed_area.h>
#include <systems/water_live/tiles.h>

#include <doctest/doctest.h>

#include <cmath>
#include <string>

using namespace engine;
using water_live::DomainDesc;
using water_live::SeamRun;
using water_live::TiledArea;
using water_live::TileEvent;
using water_live::TileObserver;
using water_live::TileTick;
using water_live::TileWake;

namespace {

constexpr f64 k_tick_s = 1.0 / 60.0;

// A flat-floored area of `nx` x `ny` cells of 0.25 m with its corner at world cell (cx, cz), walls
// all round, Manning's n 0.03, dry.
DomainDesc flat_area(u32 nx, u32 ny, i32 cx, i32 cz) {
  DomainDesc d;
  d.name = "tiles";
  d.live = true;
  d.grid.nx = nx;
  d.grid.ny = ny;
  d.grid.cell_m = 0.25f;
  d.grid.origin = WorldPos{cx * 0.25, 0.0, cz * 0.25};
  d.manning = 0.03;
  d.bed_m.resize(nx * ny);
  d.depth_m.resize(nx * ny);
  for (u32 i = 0; i < d.bed_m.size(); ++i) {
    d.bed_m[i] = 0.0;
    d.depth_m[i] = 0.0;
  }
  return d;
}

// The rounding an account may carry, a bound derived and never tuned: a sub-step rounds each wet
// cell's water at most four times (the faces' fluxes, the source, the clamp, the ledger's term),
// each by at most eps of that cell's water, so at most 4 eps V a sub-step over water V; and a sum
// of n cells' water adds at most n eps V. So |error| <= (4 s + n) eps V over s sub-steps, eps =
// 2^-53.
f64 rounding_bound(u64 substeps, u64 cells, f64 volume) {
  const f64 eps = 1.1102230246251565e-16;
  return (4.0 * static_cast<f64>(substeps) + static_cast<f64>(cells)) * eps * volume;
}

TileTick at(u64 tick) {
  TileTick t;
  t.tick = tick;
  t.length_s = k_tick_s;
  t.world_rate = 1.0;
  return t;
}

// A flowing reach of `nx` x `ny` cells with its corner at world cell (cx, cz), walls along it: a
// flux edge west of a third of a m^2/s in every cell, a critical edge east, 0.35 m deep.
constexpr f64 k_reach_m2s = 1.0 / 3.0;
DomainDesc fed_reach(u32 nx, u32 ny, i32 cx, i32 cz) {
  DomainDesc d = flat_area(nx, ny, cx, cz);
  d.depth_m.assign(nx * ny, 0.35);
  d.hu_m2s.assign(nx * ny, k_reach_m2s);
  d.hv_m2s.assign(nx * ny, 0.0);
  d.edges.west = water_state::Edge::flux;
  d.edges.east = water_state::Edge::critical;
  d.edge_discharge_m3s[water_live::k_edge_west] =
      k_reach_m2s * static_cast<f64>(ny) * static_cast<f64>(d.grid.cell_m);
  return d;
}

// The run of a seam the baked answer is wet over, for a seam that has one such run.
SeamRun wet_run(const water_live::TileEdges& edges, u32 side) {
  SeamRun found;
  u32 wet = 0;
  for (const SeamRun& run : edges.seam[side]) {
    if (run.kind == water_state::Edge::outflow) continue;
    found = run;
    ++wet;
  }
  CHECK(wet == 1u);
  return found;
}

// Two tiles of 64 x 64 cells side by side on a flat floor, the baked answer dry but for what
// `lay_patch` lays: `rows` rows from `row` over the whole width, h deep over a bed at `bed`,
// running hu along x (positive is east).
DomainDesc two_tiles() {
  DomainDesc d = flat_area(128, 64, 0, 0);
  d.hu_m2s.assign(128u * 64u, 0.0);
  d.hv_m2s.assign(128u * 64u, 0.0);
  return d;
}

void lay_patch(DomainDesc& d, u32 row, u32 rows, f64 bed, f64 h, f64 hu) {
  for (u32 y = row; y < row + rows; ++y) {
    for (u32 x = 0; x < 128; ++x) {
      d.bed_m[y * 128 + x] = bed;
      d.depth_m[y * 128 + x] = h;
      d.hu_m2s[y * 128 + x] = hu;
    }
  }
}

}  // namespace

TEST_CASE("water_live: every tile awake steps as one grid over the area, to the bit") {
  // 150 x 90 cells with its corner off the tiles' grid (world cells 30 and -10), so its nine tiles
  // are cut at its edges: tile 0 is the cells x < 34, y < 10, and the seams stand at x = 34 and 98
  // and y = 10 and 74. A dam fills tile 0 to 0.4 m against the area's west and south walls; rain
  // falls on the strip y in [60, 66), across the three tiles of the middle row.
  // Where the water is at the last tick: a dam break on a dry bed spreads at most 2 sqrt(g h0) =
  // 3.96 m/s, and the water moving at x / t = 1 m/s stands (2 sqrt(g h0) - 1)^2 / 9g = 0.10 m deep
  // (Ritter, no friction). After 90 ticks (1.5 s) that water is 1.5 m, 6 cells, past each of the
  // dam's two faces, which are the seams x = 34 and y = 10, and it has turned the corner (34, 10)
  // into tile 4. The checks ask for a millimetre where that arithmetic gives centimetres, since
  // Manning's n slows the tip: 6 cells into tile 1 and tile 3, 3 cells each way into tile 4.
  DomainDesc d = flat_area(150, 90, 30, -10);
  d.source_m_per_s.resize(d.bed_m.size());
  for (u32 y = 0; y < 90; ++y) {
    for (u32 x = 0; x < 150; ++x) {
      const u32 i = y * 150 + x;
      d.depth_m[i] = x < 34 && y < 10 ? 0.4 : 0.0;
      d.source_m_per_s[i] = y >= 60 && y < 66 ? 2e-4 : 0.0;
    }
  }
  TiledArea tiles;
  std::string error;
  REQUIRE_MESSAGE(tiles.create(d, {}, &error), error);
  CHECK(tiles.tiles_x() == 3u);
  CHECK(tiles.tiles_y() == 3u);
  CHECK(tiles.rect(0).nx == 34u);  // 64 less the corner's 30
  CHECK(tiles.rect(0).ny == 10u);  // 64 less the corner's 54
  for (u32 t = 0; t < tiles.tile_count(); ++t)
    tiles.wake(t, TileWake::event);
  CHECK(tiles.pages_made() == 9u);

  water_state::Config c;
  c.nx = 150;
  c.ny = 90;
  c.cell_m = static_cast<f64>(d.grid.cell_m);
  water_state::Solver one(c);
  Vector<f64> manning(d.bed_m.size(), d.manning);
  for (u32 i = 0; i < d.bed_m.size(); ++i)
    one.depth()[i] = d.depth_m[i];
  water_state::Inputs in;
  in.bed_m = {d.bed_m.data(), d.bed_m.size()};
  in.manning = {manning.data(), manning.size()};
  in.source_m_per_s = {d.source_m_per_s.data(), d.source_m_per_s.size()};

  u64 one_steps = 0;
  u64 tile_steps = 0;
  for (u32 k = 0; k < 90; ++k) {
    one_steps += one.advance(in, k_tick_s);
    tile_steps += tiles.advance(k_tick_s);
  }
  CHECK(one_steps == tile_steps);
  CHECK(tile_steps >= 90u);
  u32 differ = 0;
  for (u32 y = 0; y < 90; ++y) {
    for (u32 x = 0; x < 150; ++x) {
      const u32 i = y * 150 + x;
      differ += tiles.depth(x, y) != one.depth()[i] ? 1u : 0u;
      differ += tiles.momentum_x(x, y) != one.momentum_x()[i] ? 1u : 0u;
      differ += tiles.momentum_y(x, y) != one.momentum_y()[i] ? 1u : 0u;
    }
  }
  CHECK(differ == 0u);
  // The water has crossed both of tile 0's seams and its corner (the arithmetic above).
  CHECK(tiles.depth(40, 5) > 1e-3);   // tile 1, east of x = 34
  CHECK(tiles.depth(17, 16) > 1e-3);  // tile 3, north of y = 10
  CHECK(tiles.depth(37, 13) > 1e-3);  // tile 4, across the corner
  // The account: the tiles hold what was laid and rained, to the rounding; walls pass nothing.
  const water_live::TileAccount& a = tiles.account();
  CHECK(a.retries == 0u);
  CHECK(a.seam_out_m3 == 0.0);
  CHECK(a.edge_out_m3 == 0.0);
  // The same rain summed in two orders (by tile, by row): each sum of a sub-step's n terms errs by
  // at most n eps of it, and the running total by eps a sub-step, so the two differ by at most
  // 2 (n + s) eps of the total, within twice the rounding bound.
  CHECK(std::fabs(a.source_m3 - one.ledger().source_m3) <=
        2.0 * rounding_bound(tile_steps, 150u * 90u, a.source_m3));
  const f64 expect = a.woken_m3 + a.source_m3 + a.roundoff_m3;
  CHECK(std::fabs(tiles.volume_m3() - expect) <= rounding_bound(tile_steps, 150u * 90u, expect));
}

TEST_CASE("water_live: a front that nears a sleeping tile wakes it before it arrives") {
  // Two tiles side by side, dry. The west one is woken by an event at tick 0 and a dam's water put
  // in it; the east one sleeps behind an outflow-only seam (the baked answer is dry there). The
  // front runs at most 2 sqrt(g h) = 3.4 m/s (Ritter's frictionless tip), under the 4 m/s the
  // margin is sized for.
  DomainDesc d = flat_area(128, 32, 0, 0);
  TiledArea tiles;
  std::string error;
  REQUIRE_MESSAGE(tiles.create(d, {}, &error), error);
  REQUIRE(tiles.tile_count() == 2u);
  const TileEvent whole_west{0.0, 0.0, 15.9, 8.0};
  // The same floor and dam as one grid with no tiles, stepped beside them.
  water_state::Config c;
  c.nx = 128;
  c.ny = 32;
  c.cell_m = static_cast<f64>(d.grid.cell_m);
  water_state::Solver one(c);
  Vector<f64> manning(d.bed_m.size(), d.manning);
  water_state::Inputs in;
  in.bed_m = {d.bed_m.data(), d.bed_m.size()};
  in.manning = {manning.data(), manning.size()};
  u64 woke_east = 0;
  u64 seam_wet = 0;  // the first tick the seam's cells hold the bound's millimetre
  u64 substeps_at_wake = 0;
  f64 laid = 0.0;
  for (u64 k = 0; k <= 600; ++k) {
    TileTick t = at(k);
    if (k == 0) t.events = {&whole_west, 1};
    if (k == 0) {
      // The event's own boundary, before its first sub-step: the dam is put in the woken tile.
      tiles.tick(TileTick{0, 0.0, 1.0, {}, t.events});
      std::span<f64> h = tiles.page_depth(0);
      for (u32 y = 0; y < 32; ++y) {
        for (u32 x = 0; x < 24; ++x) {
          h[y * 64 + x] = 0.3;
          one.depth()[y * 128 + x] = 0.3;
        }
      }
      laid = tiles.volume_m3();
      continue;
    }
    tiles.tick(t);
    one.advance(in, k_tick_s);
    if (woke_east == 0 && tiles.awake(1)) {
      woke_east = k;
      substeps_at_wake = tiles.account().substeps;
      // From the wake on the two tiles are one grid: the untiled grid starts from the tiles' state
      // at the end of the wake's tick, so what crossed the seam before it does not enter.
      for (u32 i = 0; i < 128u * 32u; ++i) {
        one.depth()[i] = tiles.depth(i % 128, i / 128);
        one.momentum_x()[i] = tiles.momentum_x(i % 128, i / 128);
        one.momentum_y()[i] = tiles.momentum_y(i % 128, i / 128);
      }
    }
    if (seam_wet == 0 && tiles.depth(63, 16) >= water_live::k_settle_floor_m) seam_wet = k;
  }
  REQUIRE(woke_east > 0u);
  CHECK(tiles.woken_by(1) == TileWake::need);
  // Woken at a check's tick plus the period: the decision is the reduction's, never a frame's.
  CHECK(woke_east % water_live::k_check_ticks == 0u);
  // The rule: the front runs at most 2 sqrt(g 0.3) = 3.43 m/s, so it is in the 4 m band for at
  // least 4 / 3.43 = 1.17 s = 70 ticks before it reaches the seam; a need is read at the first
  // check after it enters (within 30 ticks) and applied 30 ticks later. So the wake comes at least
  // 10 ticks before the seam's cells hold the bound (the dam spans the area's width: one row
  // tells).
  MESSAGE("east woke at tick " << woke_east << ", the seam wet at tick " << seam_wet
                               << "; seam out " << tiles.account().seam_out_m3 << " m3 of "
                               << laid);
  REQUIRE(seam_wet > 0u);
  CHECK(woke_east < seam_wet);
  // Before the wake the seam's 32 cells held under a millimetre, and a sub-step at a stable length
  // takes from a cell no more than it holds: at most 32 cells of 1 mm a sub-step crossed.
  CHECK(std::fabs(tiles.account().seam_out_m3) <=
        static_cast<f64>(substeps_at_wake) * 32.0 * water_live::k_settle_floor_m * 0.0625);
  // No line where the seam stood: from the wake on the two tiles step as one grid (the first case's
  // property), so started from the tiles' state at the wake's tick, one grid over the whole floor
  // holds what the tiles hold, cell for cell and to the bit, through tick 600, and whatever that
  // grid's front does at x = 16 m, the tiles' does. Before the wake the design allows a crossing
  // under the bound's millimetre, which the bound above holds; nothing here asks for less.
  // (Ritter's 3.43 m/s is the frictionless tip's and no measure of where the front is: under
  // Manning's n a tip that thins to nothing runs far slower, and a cell 9 m past the seam, picked
  // by that arithmetic, was still dry at tick 600.)
  u32 differ = 0;
  f64 east = 0.0;
  for (u32 y = 0; y < 32; ++y) {
    for (u32 x = 0; x < 128; ++x) {
      const u32 i = y * 128 + x;
      differ += tiles.depth(x, y) != one.depth()[i] ? 1u : 0u;
      differ += tiles.momentum_x(x, y) != one.momentum_x()[i] ? 1u : 0u;
      differ += tiles.momentum_y(x, y) != one.momentum_y()[i] ? 1u : 0u;
      if (x >= 64) east += tiles.depth(x, y);
    }
  }
  CHECK(differ == 0u);
  // A smoke check, no measure of the front: some water lies east of the seam at tick 600 (the
  // seam's own cells held a millimetre at seam_wet, before it).
  CHECK(east > 0.0);
  // A closed basin: what the tiles hold is what was laid, less what crossed the seam while it was
  // an outflow-only edge, plus the clamped round-off, to the rounding.
  const water_live::TileAccount& a = tiles.account();
  const f64 expect =
      laid + a.woken_m3 + a.source_m3 - a.edge_out_m3 - a.seam_out_m3 + a.roundoff_m3;
  CHECK(std::fabs(tiles.volume_m3() - expect) <= rounding_bound(a.substeps, 128u * 32u, laid));
  CHECK(a.retires == 0u);
}

TEST_CASE("water_live: a settled tile retires and what it held over the baked answer is counted") {
  // A lake at rest 0.2 m deep over two tiles. The west tile is woken by an event and a mound of
  // 2 cm over 2 m x 2 m laid in it; the east one sleeps behind a stage edge at the lake's level.
  // The mound spreads and leaves through the seam or stays; the tile settles within W176's bound
  // (10 mm at 0.2 m) and retires, and the account closes: the mound is what left and what the
  // balance holds. Why it settles: the stage edge reflects and Manning's n damps a millimetre's
  // wave over some 15 minutes, so the case relies on neither. The mound's energy, g (0.02^2 x 4
  // m^2) / 2, spread over the tile's 256 m^2 is an r.m.s. level of sqrt(0.02^2 x 4 / 256) = 2.5 mm,
  // and three times that is under the bound; a crossing at c = sqrt(g 0.2) = 1.4 m/s over 16 m is
  // 11 s, 680 ticks. So the tile should retire within about 1,500 ticks; the limit is 3,600 (one
  // minute of state, under a second of CPU a hundred ticks here).
  DomainDesc d = flat_area(128, 64, 0, 0);
  for (u32 i = 0; i < d.depth_m.size(); ++i)
    d.depth_m[i] = 0.2;
  TiledArea tiles;
  std::string error;
  REQUIRE_MESSAGE(tiles.create(d, {}, &error), error);
  REQUIRE(tiles.tile_count() == 2u);
  REQUIRE(tiles.tile_edges(0).seam[water_live::k_edge_east].size() == 1u);
  REQUIRE(wet_run(tiles.tile_edges(0), water_live::k_edge_east).kind == water_state::Edge::stage);
  const TileEvent west{1.0, 1.0, 2.0, 2.0};
  f64 mound = 0.0;
  tiles.tick(TileTick{0, 0.0, 1.0, {}, {&west, 1}});
  {
    std::span<f64> h = tiles.page_depth(0);
    for (u32 y = 28; y < 36; ++y) {
      for (u32 x = 28; x < 36; ++x) {
        h[y * 64 + x] += 0.02;
        mound += 0.02 * 0.0625;
      }
    }
  }
  u64 retired_at = 0;
  for (u64 k = 1; k <= 3600 && retired_at == 0; ++k) {
    tiles.tick(at(k));
    if (tiles.awake_count() == 0) retired_at = k;
  }
  const water_live::TileAccount& a = tiles.account();
  MESSAGE("all retired at tick " << retired_at << ": wakes " << a.wakes << ", retires " << a.retires
                                 << ", balance " << a.balance_m3 << " m3, seam out "
                                 << a.seam_out_m3 << " m3, mound " << mound << " m3");
  REQUIRE(retired_at > 0u);
  CHECK(a.retires == a.wakes);
  CHECK(a.retires_settled == a.retires);
  CHECK(retired_at % water_live::k_check_ticks == 0u);
  // Every wake retired once: the mound is what left through seams and edges and what the balance
  // holds, to the rounding.
  CHECK(std::fabs(mound - (a.balance_m3 + a.seam_out_m3 + a.edge_out_m3 - a.roundoff_m3)) <=
        rounding_bound(a.substeps, 2u * 64u * 64u, a.woken_m3));
  // Retired within the bound: the balance is at most the bound over the tiles it was taken from.
  CHECK(std::fabs(a.balance_m3) <= f64(a.retires) * 64.0 * 64.0 * 0.0625 * 0.01);
}

TEST_CASE("water_live: a walker's ring wakes, holds and retires tiles by distance") {
  // The generated stream of W252 (100 m of 0.25 m cells: seven tiles along it, the last 16 cells
  // wide, one across), a walker along its axis at z = 4.25 m: 64 m to wake, 16 m of hysteresis. The
  // property is the counts; no volume is checked here, the account being the other cases'.
  const water_live_test::MixedStream s = water_live_test::make_mixed_stream();
  water_live::DomainWaters waters;
  waters.channels = {&s.channel, 1};
  waters.bodies = {&s.pool, 1};
  waters.drawn = water_live::BakedDrawn{&water_live_test::mixed_stream_drawn, &s};
  const water_live::DomainGround ground{&water_live_test::mixed_stream_ground, &s};
  // The one reach `mixed_reaches` finds in the area, as a host makes it (W306).
  const scene::LiveWater area = water_live_test::mixed_stream_area();
  Vector<water_live::MixedReach> reaches;
  water_live::mixed_reaches(area, waters.channels, reaches);
  REQUIRE(!reaches.empty());
  DomainDesc d;
  std::string error;
  REQUIRE_MESSAGE(water_live::mixed_domain(area, reaches, 0, waters, ground, d, nullptr, &error),
                  error);
  TiledArea tiles;
  REQUIRE_MESSAGE(tiles.create(d, {}, &error), error);
  REQUIRE(tiles.tiles_x() == 7u);
  REQUIRE(tiles.tiles_y() == 1u);
  const auto walk = [&tiles](u64 tick, f64 x) {
    const TileObserver o{x, 4.25};
    TileTick t = at(tick);
    t.observers = {&o, 1};
    tiles.tick(t);
  };
  const auto awake = [&tiles] {
    u32 mask = 0;
    for (u32 i = 0; i < tiles.tile_count(); ++i)
      mask |= tiles.awake(i) ? 1u << i : 0u;
    return mask;
  };
  walk(1, -56.0);  // tile 0 at 56 m; tile 1 at 72 m
  CHECK(awake() == 0x01u);
  walk(2, -8.0);  // tiles 0 to 3 within 64 m (tile 3 at 56 m); tile 4 at 72 m
  CHECK(awake() == 0x0fu);
  walk(3, -56.0);  // held to 80 m: tile 1 at 72 m stays, tiles 2 and 3 go
  CHECK(awake() == 0x03u);
  walk(4, -100.0);  // beyond every hold
  CHECK(awake() == 0u);
  const water_live::TileAccount& a = tiles.account();
  CHECK(a.wakes_by[static_cast<u32>(TileWake::observer)] == 4u);
  CHECK(a.retires_unheld == 4u);
  CHECK(a.retires_settled == 0u);
  CHECK(tiles.pages_made() == 4u);
  walk(5, -8.0);  // the same four again: their pages were kept
  CHECK(awake() == 0x0fu);
  CHECK(tiles.pages_made() == 4u);
  // The memory a tile takes, and the worst case this area can reach: every tile awake.
  MESSAGE("a tile's pages: " << tiles.page_bytes() << " bytes here, "
                             << TiledArea::card_tile_bytes()
                             << " on the card; the area's worst case "
                             << tiles.tile_count() * TiledArea::card_tile_bytes() << " bytes");
  CHECK(TiledArea::card_tile_bytes() == 180736u);
}

TEST_CASE("water_live: a tile beside a sleeping one meets the baked answer through W251's edges") {
  const water_live_test::MixedStream s = water_live_test::make_mixed_stream();
  water_live::DomainWaters waters;
  waters.channels = {&s.channel, 1};
  waters.bodies = {&s.pool, 1};
  waters.drawn = water_live::BakedDrawn{&water_live_test::mixed_stream_drawn, &s};
  const water_live::DomainGround ground{&water_live_test::mixed_stream_ground, &s};
  // The one reach `mixed_reaches` finds in the area, as a host makes it (W306).
  const scene::LiveWater area = water_live_test::mixed_stream_area();
  Vector<water_live::MixedReach> reaches;
  water_live::mixed_reaches(area, waters.channels, reaches);
  REQUIRE(!reaches.empty());
  DomainDesc d;
  std::string error;
  REQUIRE_MESSAGE(water_live::mixed_domain(area, reaches, 0, waters, ground, d, nullptr, &error),
                  error);
  TiledArea tiles;
  REQUIRE_MESSAGE(tiles.create(d, {}, &error), error);
  const f64 q = d.edge_discharge_m3s[water_live::k_edge_west];
  // The head tile takes the area's flux edge, its whole discharge across its own cells.
  const water_live::TileEdges head = tiles.tile_edges(0);
  CHECK(head.area_edge[water_live::k_edge_west]);
  CHECK(head.edges.west == water_state::Edge::flux);
  CHECK(head.discharge_m3s[water_live::k_edge_west] == doctest::Approx(q).epsilon(1e-9));
  CHECK(head.edges.south == water_state::Edge::outflow);
  // A tile in the run, its neighbours asleep: the stream runs in over its west seam (a flux run of
  // the baked discharge) and out over its east one, subcritical (a stage run at the baked level
  // there), each over the stream's own 14 cells with a dry bank, outflow-only, either side (W381).
  const water_live::TileEdges mid = tiles.tile_edges(2);
  CHECK_FALSE(mid.area_edge[water_live::k_edge_west]);
  const SeamRun in = wet_run(mid, water_live::k_edge_west);
  CHECK(in.kind == water_state::Edge::flux);
  CHECK(in.cells == 14u);
  CHECK(in.discharge_m3s == doctest::Approx(q).epsilon(1e-9));
  const SeamRun out = wet_run(mid, water_live::k_edge_east);
  CHECK(out.kind == water_state::Edge::stage);
  CHECK(out.cells == 14u);
  CHECK(out.level_datum_m > 0.0);
  CHECK(mid.seam[water_live::k_edge_west].size() == 3u);
  CHECK(mid.seam[water_live::k_edge_east].size() == 3u);
  // Its east neighbour awake: that seam is a halo.
  tiles.wake(3, TileWake::event);
  CHECK(tiles.tile_edges(2).halo[water_live::k_edge_east]);
  CHECK(tiles.tile_edges(2).seam[water_live::k_edge_east].empty());
  CHECK(wet_run(tiles.tile_edges(2), water_live::k_edge_west).kind == water_state::Edge::flux);

  // Woken alone from the baked answer, the tile stands within the bound and retires settled, the
  // stream passing through it: what it held over the baked answer is within the bound's volume.
  TiledArea alone;
  REQUIRE(alone.create(d, {}, &error));
  const TileEvent mid_tile{40.0, 1.0, 41.0, 2.0};
  alone.tick(TileTick{0, 0.0, 1.0, {}, {&mid_tile, 1}});
  REQUIRE(alone.awake(2));
  u64 retired_at = 0;
  for (u64 k = 1; k <= 2400 && retired_at == 0; ++k) {
    alone.tick(at(k));
    if (!alone.awake(2)) retired_at = k;
  }
  const water_live::TileAccount& a = alone.account();
  MESSAGE("the run's tile retired at tick " << retired_at << ", balance " << a.balance_m3
                                            << " m3, seam out " << a.seam_out_m3 << " m3");
  REQUIRE(retired_at > 0u);
  CHECK(a.retires_settled == 1u);
  CHECK(a.wakes_by[static_cast<u32>(TileWake::need)] == 0u);
  // The stream crossed it: in at its west seam, out at its east, the same to within the volume the
  // bound allows it to have stored (14 wet cells across, 64 along, 1 cm at most each).
  const f64 bound_m3 = 64.0 * 14.0 * 0.0625 * 0.01;
  CHECK(std::fabs(a.balance_m3) <= bound_m3);
  // And it did run through: its west seam's flux edge imposes the baked discharge q, so in a steady
  // run q t enters there and leaves at the east; half of it each way is far beyond any loss to the
  // ghosts' approximation of q, and nothing at all would cross if the tile did not step.
  const f64 through = q * static_cast<f64>(retired_at) / 60.0;
  CHECK(a.seam_in_by_side_m3[water_live::k_edge_west] >= 0.5 * through);
  CHECK(a.seam_out_by_side_m3[water_live::k_edge_east] >= 0.5 * through);
  CHECK(std::fabs(a.woken_m3 - a.retired_m3 - a.seam_out_m3 - a.edge_out_m3 + a.roundoff_m3) <=
        rounding_bound(a.substeps, 64u * 64u, a.woken_m3));
}

TEST_CASE("water_live: a reach cut by a tile line settles to the uncut flow") {
  // W378. A reach 4 m long and twelve cells (3 m) across, fed 1 m^3/s by a flux edge, settled by
  // itself for 30 s from a depth that is not its own: once as one grid with no tiles and once cut
  // along its length into two tiles of 6 and 6 cells, 3 and 9, 1 and 11. Each tile's grid reaches
  // one cell into the other. Were that cell a cell of the flux edge too, a tile of n cells would
  // keep n / (n + 1) of its share, and the cut reach would settle to 0.857, 0.863 and 0.882 of the
  // discharge: at least 118 times the thousandth asked here. The answer is the same in every row,
  // so the tiles' shares are the uncut edge's own and only rounding parts the two flows.
  // Settled: the reach relaxes in S / 1.5 Q = 2.8 s behind a critical outlet, so 30 s is over ten
  // times that and e^-10 of the start is left; the last second's inflow and outflow say so.
  const DomainDesc whole = fed_reach(16, 12, 0, 0);
  const f64 q = whole.edge_discharge_m3s[water_live::k_edge_west];
  water_state::Config c;
  c.nx = 16;
  c.ny = 12;
  c.cell_m = static_cast<f64>(whole.grid.cell_m);
  c.edges = whole.edges;
  water_state::Solver one(c);
  Vector<f64> manning(whole.bed_m.size(), whole.manning);
  for (u32 i = 0; i < whole.bed_m.size(); ++i) {
    one.depth()[i] = whole.depth_m[i];
    one.momentum_x()[i] = whole.hu_m2s[i];
  }
  water_state::Inputs in;
  in.bed_m = {whole.bed_m.data(), whole.bed_m.size()};
  in.manning = {manning.data(), manning.size()};
  in.edge_discharge_m3_per_s[water_live::k_edge_west] = q;
  for (u32 k = 0; k < 1740; ++k)
    one.advance(in, k_tick_s);
  one.reset_ledger();
  for (u32 k = 0; k < 60; ++k)
    one.advance(in, k_tick_s);
  const f64 entered = -one.ledger().edge_out_m3[water_live::k_edge_west];
  const f64 left = one.ledger().edge_out_m3[water_live::k_edge_east];
  MESSAGE("the uncut reach's last second: " << entered << " m3 in, " << left << " m3 out");
  // The flux edge passes its discharge to the ghosts' approximation (0.05 % where W255 read it).
  REQUIRE(std::fabs(entered - q) <= 1e-2 * q);
  REQUIRE(std::fabs(entered - left) <= 1e-3 * q);

  f64 worst = 0.0;
  for (const u32 low : {6u, 3u, 1u}) {
    CAPTURE(low);
    // The tile line stands `low` cells in: the corner at world cell 64 - low across the flow.
    const DomainDesc cut = fed_reach(16, 12, 0, 64 - static_cast<i32>(low));
    TiledArea tiles;
    std::string error;
    REQUIRE_MESSAGE(tiles.create(cut, {}, &error), error);
    REQUIRE(tiles.tile_count() == 2u);
    REQUIRE(tiles.rect(0).ny == low);
    tiles.wake(0, TileWake::event);
    tiles.wake(1, TileWake::event);
    for (u32 k = 0; k < 1800; ++k)
      tiles.advance(k_tick_s);
    // The tiles stepped: 1800 ticks, each at least one sub-step.
    REQUIRE(tiles.account().substeps >= 1800u);
    f64 depth_off = 0.0;
    f64 flow_off = 0.0;
    for (u32 y = 0; y < 12; ++y) {
      for (u32 x = 0; x < 16; ++x) {
        const u32 i = y * 16 + x;
        const f64 h = one.depth()[i];
        const f64 hu = one.momentum_x()[i];
        depth_off = std::fmax(depth_off, std::fabs(tiles.depth(x, y) - h) / h);
        flow_off = std::fmax(flow_off, std::fabs(tiles.momentum_x(x, y) - hu) / hu);
      }
    }
    MESSAGE("cut at " << low << " of 12 cells, " << tiles.account().substeps
                      << " sub-steps: the worst cell's depth is off by " << depth_off
                      << " of the uncut flow's and its discharge by " << flow_off);
    CHECK(depth_off <= 1e-3);
    CHECK(flow_off <= 1e-3);
    worst = std::fmax(worst, std::fmax(depth_off, flow_off));
  }
  MESSAGE("the worst cell of the three cuts is off by " << worst << " of the uncut flow");
  // The thousandth is what the row asks. The two flows differ by rounding alone, 7e-16 when this
  // first ran (2026-12-22, msvc-debug), so a fault far under the thousandth is caught here.
  CHECK(worst <= 1e-13);
}

TEST_CASE("water_live: the account closes where a halo ends on an edge that is not a wall") {
  // W378. A reach of 32 x 66 cells whose tile lines cut it into two tiles along the flow and three
  // across, one, 64 and one cell wide, so the middle row's grids have a halo at both ends of their
  // sides and the outer rows' at one. The water runs east and slants south, out over an
  // outflow-only bank. With every tile awake, halos end on the flux edge, the critical one and the
  // bank; with the middle east tile (3) asleep they end on its three seams too: a stage edge east
  // of tile 2, a flux edge north of tile 1, a stage edge south of tile 5. A crossing counted by two
  // tiles, or one counted and thrown away with a halo's update, is a cell's share of a side's
  // discharge, hundredths of a m^3 in the second this runs; the bound is the rounding's.
  DomainDesc d = fed_reach(32, 66, 48, 63);
  d.hv_m2s.assign(32u * 66u, -0.05);
  d.edges.south = water_state::Edge::outflow;
  for (const bool asleep : {false, true}) {
    CAPTURE(asleep);
    TiledArea tiles;
    std::string error;
    REQUIRE_MESSAGE(tiles.create(d, {}, &error), error);
    REQUIRE(tiles.tiles_x() == 2u);
    REQUIRE(tiles.tiles_y() == 3u);
    REQUIRE(tiles.rect(0).nx == 16u);
    REQUIRE(tiles.rect(0).ny == 1u);
    REQUIRE(tiles.rect(2).ny == 64u);
    REQUIRE(tiles.rect(4).ny == 1u);
    for (u32 t = 0; t < tiles.tile_count(); ++t)
      if (!asleep || t != 3) tiles.wake(t, TileWake::event);
    const water_live::TileEdges west = tiles.tile_edges(2);
    REQUIRE(west.edges.west == water_state::Edge::flux);
    REQUIRE(west.halo[water_live::k_edge_south]);
    REQUIRE(west.halo[water_live::k_edge_north]);
    if (asleep) {
      REQUIRE(wet_run(west, water_live::k_edge_east).kind == water_state::Edge::stage);
      REQUIRE(wet_run(tiles.tile_edges(1), water_live::k_edge_north).kind ==
              water_state::Edge::flux);
      REQUIRE(wet_run(tiles.tile_edges(5), water_live::k_edge_south).kind ==
              water_state::Edge::stage);
    } else {
      REQUIRE(tiles.tile_edges(3).edges.east == water_state::Edge::critical);
    }
    for (u32 k = 0; k < 60; ++k)
      tiles.advance(k_tick_s);
    const water_live::TileAccount& a = tiles.account();
    // The tiles stepped: sixty ticks, each at least one sub-step. An area that never stepped would
    // close its account at nothing crossed.
    REQUIRE(a.substeps >= 60u);
    const f64 expect =
        a.woken_m3 - a.retired_m3 + a.source_m3 - a.edge_out_m3 - a.seam_out_m3 + a.roundoff_m3;
    const f64 error_m3 = tiles.volume_m3() - expect;
    // The rounding of the water laid and of what ran through in the second, a discharge in and as
    // much out at most twice over, the crossings being rounded once more by the edges' sums.
    const f64 through = 4.0 * d.edge_discharge_m3s[water_live::k_edge_west];
    const f64 bound = 2.0 * rounding_bound(a.substeps, 32u * 66u, a.woken_m3 + through);
    MESSAGE("tile 3 " << std::string(asleep ? "asleep" : "awake") << ": edges out " << a.edge_out_m3
                      << " m3, seams out " << a.seam_out_m3 << " m3, the account off by "
                      << error_m3 << " m3 of " << bound);
    CHECK(std::fabs(error_m3) <= bound);
    if (asleep) {
      // The seams were crossed: 0.2 m^3/s in north of tile 1, over 5 m^3/s out east of tile 2.
      CHECK(a.seam_in_by_side_m3[water_live::k_edge_north] > 0.1);
      CHECK(a.seam_out_by_side_m3[water_live::k_edge_east] > 1.0);
    } else {
      CHECK(a.seam_out_m3 == 0.0);
      // The area's own edge was crossed: tile 2's share of the flux edge is 64/66 of 5.5 m^3/s, in,
      // so negative out. `advance` never clears the side's sum (a tick does): it is the second's.
      CHECK(tiles.lip_out_m3(2, water_live::k_edge_west) < -1.0);
    }
  }
}

TEST_CASE("water_live: a cut flux edge brings in the declared discharge whatever the baked sum") {
  // W380. The reach of twelve cells across cut by a tile line into 3 and 9, its baked momenta 0.9
  // of the discharge its flux edge declares, as a baked answer that is not quite the area's own
  // leaves them. The tiles' parts are the declared discharge's, 3 and 9 twelfths, and add up to it;
  // taken from the momenta themselves they would be 0.9 of it, and so would the water.
  DomainDesc d = fed_reach(16, 12, 0, 61);
  const f64 q = d.edge_discharge_m3s[water_live::k_edge_west];
  d.hu_m2s.assign(16u * 12u, 0.9 * k_reach_m2s);
  TiledArea tiles;
  std::string error;
  REQUIRE_MESSAGE(tiles.create(d, {}, &error), error);
  REQUIRE(tiles.tile_count() == 2u);
  REQUIRE(tiles.rect(0).ny == 3u);
  // Each tile's own part: its edge while the other sleeps.
  const water_live::TileEdges low = tiles.tile_edges(0);
  const water_live::TileEdges high = tiles.tile_edges(1);
  tiles.wake(0, TileWake::event);
  tiles.wake(1, TileWake::event);
  REQUIRE(low.edges.west == water_state::Edge::flux);
  REQUIRE(high.edges.west == water_state::Edge::flux);
  // Twelve equal terms summed in two groups, a division and a product: a few roundings each.
  const f64 low_q = low.discharge_m3s[water_live::k_edge_west];
  const f64 high_q = high.discharge_m3s[water_live::k_edge_west];
  CHECK(std::fabs(low_q - 0.25 * q) <= 1e-14 * q);
  CHECK(std::fabs(high_q - 0.75 * q) <= 1e-14 * q);
  CHECK(std::fabs(low_q + high_q - q) <= 1e-14 * q);
  // And the water: a second of it, counted at the edge (`advance` never clears a side's sum). The
  // flux edge passes its discharge to the ghosts' approximation, a hundredth allowed; the momenta's
  // sum would be a tenth short.
  for (u32 k = 0; k < 60; ++k)
    tiles.advance(k_tick_s);
  REQUIRE(tiles.account().substeps >= 60u);
  const f64 entered = -tiles.lip_out_m3(0, water_live::k_edge_west) -
                      tiles.lip_out_m3(1, water_live::k_edge_west);
  MESSAGE("a second's inflow over the cut edge: " << entered << " m3 of " << q << " declared");
  CHECK(std::fabs(entered - q) <= 1e-2 * q);

  // A baked answer that runs out over the low tile's cells gives that tile no part, and the other
  // the whole discharge, to the bit.
  for (u32 y = 0; y < 3; ++y)
    d.hu_m2s[y * 16u] = -0.1;
  TiledArea turned;
  REQUIRE_MESSAGE(turned.create(d, {}, &error), error);
  CHECK(turned.tile_edges(0).edges.west == water_state::Edge::outflow);
  CHECK(turned.tile_edges(1).edges.west == water_state::Edge::flux);
  CHECK(turned.tile_edges(1).discharge_m3s[water_live::k_edge_west] == q);
  // One that stands still along the edge splits nothing: the tiles take their cells' parts.
  d.hu_m2s.assign(16u * 12u, 0.0);
  TiledArea still;
  REQUIRE_MESSAGE(still.create(d, {}, &error), error);
  CHECK(still.tile_edges(0).edges.west == water_state::Edge::flux);
  CHECK(still.tile_edges(0).discharge_m3s[water_live::k_edge_west] == 0.25 * q);
  CHECK(still.tile_edges(1).discharge_m3s[water_live::k_edge_west] == 0.75 * q);
}

TEST_CASE("water_live: a cut flux edge steps as one grid while the live depths are not the baked") {
  // W379. The reach of twelve cells across, cut by a tile line into 6 and 6 cells, 3 and 9, 1 and
  // 11, every tile awake, beside the uncut grid from the same state, compared to the bit at every
  // tick of two seconds. Two states whose depths across the flux edge the baked answer does not
  // have, so that shares taken from it would part the two at the first tick:
  //   - leaning: a level baked answer 0.35 m deep, and live water a centimetre deeper a cell across
  //     the flow (0.35 m to 0.46 m), which then sloshes from bank to bank;
  //   - a dry low tile: the baked answer 0.2 m deep over the high tile alone. The live water runs
  //     out over the low tile's dry floor, and once it is wet there the edge feeds it too, where
  //     the baked answer's part for it is nothing for good.
  // One sub-step a tick, as both ran on 2026-12-24: by hand the limit is about 0.0187 s in the first
  // (|u| + c 3.6 m/s at the critical edge's ghosts and |v| + c 2.45) and 0.0218 s in the second
  // (2.4, and 2.8 at Ritter's tip), over the tick's 0.0167. Past the limit the tiles take the length
  // of the slowest tile and one grid that of its cells and ghosts together, which need not be one
  // figure, so a sub-step a tick is required of both.
  for (const bool dry_low : {false, true}) {
    CAPTURE(dry_low);
    for (const u32 low : {6u, 3u, 1u}) {
      CAPTURE(low);
      DomainDesc d = fed_reach(16, 12, 0, 64 - static_cast<i32>(low));
      if (dry_low) {
        for (u32 i = 0; i < 16u * 12u; ++i) {
          d.depth_m[i] = i / 16 < low ? 0.0 : 0.2;
          d.hu_m2s[i] = i / 16 < low ? 0.0 : 0.1;
        }
        d.edge_discharge_m3s[water_live::k_edge_west] = 0.1 * 12.0 * 0.25;
      }
      const f64 q = d.edge_discharge_m3s[water_live::k_edge_west];
      TiledArea tiles;
      std::string error;
      REQUIRE_MESSAGE(tiles.create(d, {}, &error), error);
      REQUIRE(tiles.tile_count() == 2u);
      REQUIRE(tiles.rect(0).ny == low);
      tiles.wake(0, TileWake::event);
      tiles.wake(1, TileWake::event);
      if (!dry_low) {
        for (u32 t = 0; t < 2; ++t) {
          const water_live::TileRect r = tiles.rect(t);
          std::span<f64> h = tiles.page_depth(t);
          for (u32 y = 0; y < r.ny; ++y)
            for (u32 x = 0; x < r.nx; ++x)
              h[y * r.nx + x] += 0.01 * static_cast<f64>(r.y0 + y);
        }
      }
      // Both tiles are flux edges handed the whole discharge, which the step shares.
      for (u32 t = 0; t < 2; ++t) {
        REQUIRE(tiles.tile_edges(t).edges.west == water_state::Edge::flux);
        REQUIRE(tiles.tile_edges(t).discharge_m3s[water_live::k_edge_west] == q);
      }

      water_state::Config c;
      c.nx = 16;
      c.ny = 12;
      c.cell_m = static_cast<f64>(d.grid.cell_m);
      c.edges = d.edges;
      water_state::Solver one(c);
      Vector<f64> manning(d.bed_m.size(), d.manning);
      for (u32 i = 0; i < 16u * 12u; ++i) {
        one.depth()[i] = tiles.depth(i % 16, i / 16);
        one.momentum_x()[i] = d.hu_m2s[i];
      }
      water_state::Inputs in;
      in.bed_m = {d.bed_m.data(), d.bed_m.size()};
      in.manning = {manning.data(), manning.size()};
      in.edge_discharge_m3_per_s[water_live::k_edge_west] = q;
      u64 one_steps = 0;
      u64 tile_steps = 0;
      u32 differ = 0;       // cells and values apart, over every tick
      u32 first_apart = 0;  // the first tick with one, from 1
      f64 low_part = 0.0;   // the low tile's part of the first tick's inflow
      for (u32 k = 1; k <= 120; ++k) {
        one_steps += one.advance(in, k_tick_s);
        tile_steps += tiles.advance(k_tick_s);
        for (u32 i = 0; i < 16u * 12u; ++i) {
          differ += tiles.depth(i % 16, i / 16) != one.depth()[i] ? 1u : 0u;
          differ += tiles.momentum_x(i % 16, i / 16) != one.momentum_x()[i] ? 1u : 0u;
          differ += tiles.momentum_y(i % 16, i / 16) != one.momentum_y()[i] ? 1u : 0u;
        }
        if (differ != 0 && first_apart == 0) first_apart = k;
        if (k == 1) {
          const f64 low_in = -tiles.lip_out_m3(0, water_live::k_edge_west);
          low_part = low_in / (low_in - tiles.lip_out_m3(1, water_live::k_edge_west));
        }
      }
      MESSAGE("cut at " << low << " of 12 cells: " << differ << " values apart, the first at tick "
                        << first_apart << "; the low tile took " << low_part
                        << " of the first tick's inflow, " << tile_steps << " sub-steps");
      REQUIRE(one_steps == 120u);
      REQUIRE(tile_steps == 120u);
      CHECK(differ == 0u);
      // The subject is there: the live depths split the inflow unlike the baked answer's low / 12
      // (by h^(5/3), 0.88, 0.82 and 0.78 of it in the leaning state), and the tile the baked answer
      // is dry over is fed in the end.
      if (dry_low) {
        CHECK(low_part == 0.0);
        CHECK(tiles.lip_out_m3(0, water_live::k_edge_west) < 0.0);
      } else {
        CHECK(low_part < 0.95 * static_cast<f64>(low) / 12.0);
      }
    }
  }
}

TEST_CASE("water_live: a sleeping tile keeps its part of a flux edge and the rest is shared") {
  // W379. A reach of 66 cells across in three tiles of one, 64 and one cell, a sixty-sixth of the
  // discharge a cell by the baked answer. The two outer tiles are no neighbours, so what one of
  // them wakes to must reach the other over the sleeping tile between them. Every inflow is a
  // second's, counted at the edge: `advance` never clears a side's sum.
  const DomainDesc d = fed_reach(16, 66, 0, 63);
  const f64 q = d.edge_discharge_m3s[water_live::k_edge_west];
  TiledArea tiles;
  std::string error;
  REQUIRE_MESSAGE(tiles.create(d, {}, &error), error);
  REQUIRE(tiles.tile_count() == 3u);
  REQUIRE(tiles.rect(0).ny == 1u);
  REQUIRE(tiles.rect(1).ny == 64u);
  const auto handed = [&tiles](u32 tile) {
    return tiles.tile_edges(tile).discharge_m3s[water_live::k_edge_west];
  };
  const auto second = [&tiles] {
    f64 before = 0.0;
    f64 after = 0.0;
    for (u32 t = 0; t < 3; ++t)
      before += tiles.lip_out_m3(t, water_live::k_edge_west);
    for (u32 k = 0; k < 60; ++k)
      tiles.advance(k_tick_s);
    for (u32 t = 0; t < 3; ++t)
      after += tiles.lip_out_m3(t, water_live::k_edge_west);
    return before - after;
  };
  const f64 cell_q = q / 66.0;
  tiles.wake(0, TileWake::event);
  CHECK(std::fabs(handed(0) - cell_q) <= 1e-14 * q);
  const f64 alone = second();
  CHECK(std::fabs(alone - cell_q) <= 1e-2 * cell_q);
  tiles.wake(2, TileWake::event);
  CHECK(std::fabs(handed(0) - 2.0 * cell_q) <= 1e-14 * q);
  CHECK(handed(2) == handed(0));
  // Tile 0 left with the edge it had would bring in half its part: 1.5 cells' for the two.
  const f64 outer = second();
  CHECK(std::fabs(outer - 2.0 * cell_q) <= 1e-2 * 2.0 * cell_q);
  tiles.wake(1, TileWake::event);
  for (u32 t = 0; t < 3; ++t)
    CHECK(handed(t) == q);
  const f64 all = second();
  CHECK(std::fabs(all - q) <= 1e-2 * q);
  MESSAGE("a second's inflow: one outer tile " << alone << ", both " << outer << ", all three "
                                               << all << " m3 of " << q);
  REQUIRE(tiles.account().substeps >= 180u);
  tiles.retire(2, false);
  CHECK(std::fabs(handed(0) - 65.0 * cell_q) <= 1e-14 * q);
  CHECK(handed(1) == handed(0));
}

TEST_CASE("water_live: a tile woken alone beside a bank leaves the bank's hollow dry") {
  // W381. A stream 14 cells wide runs from the area's flux edge through the west tile, woken alone,
  // and out over its seam with the sleeping east one. Beside it stands a bank a metre high and
  // behind the bank a hollow twelve cells wide, its floor 0.2 m under the stream's level, dry in
  // the baked answer. A seam of one kind held the stream's level outside the hollow too, and 0.2 m
  // of water ran in from nowhere; its cells are outflow-only now. Nothing else can wet it: the
  // bank's crest stands 0.7 m over the baked level, and the stream's friction asks a rise of about
  // 0.07 m over the tile's 16 m (n^2 u^2 / h^(4/3), n 0.03, 1 m/s, 0.3 m).
  DomainDesc d = two_tiles();
  for (u32 i = 0; i < d.bed_m.size(); ++i)
    d.bed_m[i] = 1.0;
  lay_patch(d, 0, 14, 0.0, 0.3, 0.3);
  lay_patch(d, 18, 12, 0.1, 0.0, 0.0);  // the hollow
  d.edges.west = water_state::Edge::flux;
  const f64 q = 0.3 * 14.0 * 0.25;
  d.edge_discharge_m3s[water_live::k_edge_west] = q;
  TiledArea tiles;
  std::string error;
  REQUIRE_MESSAGE(tiles.create(d, {}, &error), error);
  REQUIRE(tiles.tile_count() == 2u);
  tiles.wake(0, TileWake::event);
  const water_live::TileEdges edges = tiles.tile_edges(0);
  const SeamRun stream = wet_run(edges, water_live::k_edge_east);
  REQUIRE(stream.kind == water_state::Edge::stage);
  CHECK(stream.cells == 14u);
  CHECK(edges.seam[water_live::k_edge_east].size() == 2u);
  // The case's subject: the level held outside the stream's cells would stand over the hollow.
  REQUIRE(stream.level_datum_m - 0.1 > 0.19);
  f64 deepest = 0.0;
  for (u32 k = 0; k < 600; ++k) {
    tiles.advance(k_tick_s);
    for (u32 y = 18; y < 30; ++y)
      for (u32 x = 0; x < 64; ++x)
        deepest = std::fmax(deepest, tiles.depth(x, y));
  }
  CHECK(deepest == 0.0);
  // And the stream ran: ten seconds of it entered, and at least half left over the seam.
  const water_live::TileAccount& a = tiles.account();
  MESSAGE("ten seconds: " << a.seam_out_by_side_m3[water_live::k_edge_east] << " m3 out of "
                          << q * 10.0 << " in, " << a.substeps << " sub-steps");
  REQUIRE(a.substeps >= 600u);
  CHECK(a.seam_out_by_side_m3[water_live::k_edge_east] >= 0.5 * q * 10.0);
  const f64 expect = a.woken_m3 - a.edge_out_m3 - a.seam_out_m3 + a.roundoff_m3;
  CHECK(std::fabs(tiles.volume_m3() - expect) <=
        2.0 * rounding_bound(a.substeps, 64u * 64u, a.woken_m3 + 4.0 * q * 10.0));
}

TEST_CASE("water_live: a seam a stream enters and leaves by passes each as the baked answer does") {
  // W381. The west tile's seam with the sleeping east one, by rows from the south: dry; a stream
  // in; dry; a stream out over two beds 0.2 m apart, so at two levels; dry; a thin sheet out faster
  // than its waves (Froude 1.6); dry. While the tile stands at the baked answer each run's ghost is
  // the edge cell itself: a flux run's shares are its cells' own, since the depths are level; a
  // stage run's level is theirs; the copying edge copies. So one short sub-step crosses each run by
  // the baked momenta, to the ghosts' rounding (1e-9 of it allowed). As one kind a side the net
  // flow chose: 1.2 m^3/s in and 1.18 out here came to a flux edge of 0.02 over all four waters.
  // The same at twice the cell, whose cells the runs' ends stand between.
  DomainDesc d = two_tiles();
  lay_patch(d, 8, 12, 0.0, 0.4, -0.4);
  lay_patch(d, 32, 6, 0.0, 0.3, 0.3);
  lay_patch(d, 38, 6, 0.2, 0.3, 0.46);
  lay_patch(d, 52, 4, 0.0, 0.04, 0.04);
  const f64 in_m3s = 0.4 * 12.0 * 0.25;
  const f64 out_m3s = (0.3 * 6.0 + 0.46 * 6.0 + 0.04 * 4.0) * 0.25;
  struct Want {
    water_state::Edge kind;
    u32 cells;
    f64 discharge_m3s;
    f64 level_m;
  };
  const Want want[8] = {
      {water_state::Edge::outflow, 8, 0.0, 0.0},  {water_state::Edge::flux, 12, in_m3s, 0.0},
      {water_state::Edge::outflow, 12, 0.0, 0.0}, {water_state::Edge::stage, 6, 0.0, 0.3},
      {water_state::Edge::stage, 6, 0.0, 0.5},    {water_state::Edge::outflow, 8, 0.0, 0.0},
      {water_state::Edge::open, 4, 0.0, 0.0},     {water_state::Edge::outflow, 8, 0.0, 0.0},
  };
  for (const u32 each : {1u, 2u}) {  // the area's cells in one of the tile's
    CAPTURE(each);
    TiledArea tiles;
    std::string error;
    REQUIRE_MESSAGE(tiles.create(d, {}, &error), error);
    tiles.wake(0, TileWake::event);
    if (each == 2) REQUIRE(tiles.set_coarse(0, true));
    const water_live::TileEdges edges = tiles.tile_edges(0);
    REQUIRE(edges.seam[water_live::k_edge_east].size() == 8u);
    for (u32 k = 0; k < 8; ++k) {
      CAPTURE(k);
      const SeamRun& run = edges.seam[water_live::k_edge_east][k];
      CHECK(run.kind == want[k].kind);
      CHECK(run.cells == want[k].cells / each);
      CHECK(std::fabs(run.discharge_m3s - want[k].discharge_m3s) <= 1e-12);
      CHECK(std::fabs(run.level_datum_m - want[k].level_m) <= 1e-12);
    }
    constexpr f64 dt = 1e-4;
    REQUIRE(tiles.advance(dt) == 1u);
    const water_live::TileAccount& a = tiles.account();
    const f64 in = a.seam_in_by_side_m3[water_live::k_edge_east];
    const f64 out = a.seam_out_by_side_m3[water_live::k_edge_east];
    MESSAGE("one sub-step: in " << in / dt << " of " << in_m3s << " m3/s, out " << out / dt
                                << " of " << out_m3s);
    CHECK(std::fabs(in - in_m3s * dt) <= 1e-9 * in_m3s * dt);
    CHECK(std::fabs(out - out_m3s * dt) <= 1e-9 * out_m3s * dt);
    CHECK(std::fabs(a.seam_out_m3 - (out - in)) <= 1e-12 * out_m3s * dt);
  }
}

TEST_CASE("water_live: a seam's runs keep the baked discharge and its levels at either cell") {
  // W381. Two waters whose rows begin and end inside a coarse cell. A tile at twice the cell reads
  // each pair of border cells as one, so its runs are fewer and wider, and what they bring in is
  // the same sum of the baked momenta. Then a still surface that falls 0.4 mm a row along the seam:
  // a run holds one level, so it is cut wherever its cells' levels would part by more than the
  // settling bound's floor, a millimetre, and no cell is held off its own by more than that.
  DomainDesc d = two_tiles();
  lay_patch(d, 9, 12, 0.0, 0.4, -0.4);
  lay_patch(d, 33, 8, 0.0, 0.4, -0.1);
  const f64 whole = (0.4 * 12.0 + 0.1 * 8.0) * 0.25;
  for (const u32 each : {1u, 2u}) {
    CAPTURE(each);
    TiledArea tiles;
    std::string error;
    REQUIRE_MESSAGE(tiles.create(d, {}, &error), error);
    tiles.wake(0, TileWake::event);
    if (each == 2) REQUIRE(tiles.set_coarse(0, true));
    const water_live::TileEdges edges = tiles.tile_edges(0);
    u32 cells = 0;
    f64 discharge = 0.0;
    for (const SeamRun& run : edges.seam[water_live::k_edge_east]) {
      cells += run.cells;
      discharge += run.discharge_m3s;
    }
    CHECK(cells == 64u / each);
    CHECK(edges.seam[water_live::k_edge_east].size() == 5u);
    CHECK(edges.seam[water_live::k_edge_east][1].cells == (each == 1 ? 12u : 7u));
    CHECK(std::fabs(discharge - whole) <= 1e-12 * whole);
  }

  DomainDesc sloping = two_tiles();
  for (u32 y = 0; y < 64; ++y)
    lay_patch(sloping, y, 1, 0.0, 0.5 - 0.0004 * y, 0.0);
  TiledArea tiles;
  std::string error;
  REQUIRE_MESSAGE(tiles.create(sloping, {}, &error), error);
  tiles.wake(0, TileWake::event);
  const water_live::TileEdges edges = tiles.tile_edges(0);
  u32 row = 0;
  f64 worst = 0.0;
  for (const SeamRun& run : edges.seam[water_live::k_edge_east]) {
    CHECK(run.kind == water_state::Edge::stage);
    for (u32 k = 0; k < run.cells; ++k, ++row)
      worst = std::fmax(worst, std::fabs(run.level_datum_m - (0.5 - 0.0004 * row)));
  }
  CHECK(row == 64u);
  // Three rows a run (0.8 mm across; a fourth would make it 1.2): 21 runs and one of the last row.
  CHECK(edges.seam[water_live::k_edge_east].size() == 22u);
  CHECK(worst <= water_live::k_settle_floor_m);
}

TEST_CASE(
    "water_live: an event on a tile an observer holds makes it the event's and restarts its "
    "settling") {
  // One tile, a lake at rest 0.2 m deep behind walls: every cell stands within the bound at every
  // check, so only the decisions' timing decides when it retires. An observer inside the tile wakes
  // it at tick 1 and a settled run begins at the check at tick 30; an event touches it at tick 100;
  // the observer leaves at tick 110. The tile is then the event's: the observers leaving does not
  // retire it, and its run begins again at a check after the event, so it retires settled no sooner
  // than a crossing after the event. A crossing is the tile's 16 m at the lake's wave speed,
  // sqrt(g 0.2) = 1.40 m/s: 686 ticks. Had the event left the run begun at tick 30 standing, the
  // settle would be read at the check at 720 and applied at 750, before 100 + 686 = 786.
  DomainDesc d = flat_area(64, 64, 0, 0);
  for (u32 i = 0; i < d.depth_m.size(); ++i)
    d.depth_m[i] = 0.2;
  TiledArea tiles;
  std::string error;
  REQUIRE_MESSAGE(tiles.create(d, {}, &error), error);
  REQUIRE(tiles.tile_count() == 1u);
  const TileObserver inside{8.0, 8.0};
  const TileEvent touch{4.0, 4.0, 5.0, 5.0};
  const f64 wave = std::sqrt(water_state::Config{}.gravity * 0.2);
  const u64 crossing = static_cast<u64>(std::ceil(16.0 / wave * 60.0));
  u64 retired_at = 0;
  for (u64 k = 1; k <= 1800 && retired_at == 0; ++k) {
    TileTick t = at(k);
    if (k < 110) t.observers = {&inside, 1};
    if (k == 100) t.events = {&touch, 1};
    tiles.tick(t);
    if (k == 1) CHECK(tiles.woken_by(0) == TileWake::observer);
    if (k == 200) {
      CHECK(tiles.awake(0));
      CHECK(tiles.woken_by(0) == TileWake::event);
    }
    if (k > 1 && !tiles.awake(0)) retired_at = k;
  }
  const water_live::TileAccount& a = tiles.account();
  MESSAGE("crossing " << crossing << " ticks; retired at tick " << retired_at);
  REQUIRE(retired_at > 0u);
  CHECK(retired_at >= 100u + crossing);
  CHECK(a.wakes == 1u);
  CHECK(a.retires_settled == 1u);
  CHECK(a.retires_unheld == 0u);
}

TEST_CASE("water_live: a need's margin is 4 m times the world rate in cells, at most a tile") {
  // ceil(4 m x rate / cell), capped at the tile's 64 cells; nothing at a rate of 0.
  DomainDesc coarse = flat_area(64, 64, 0, 0);
  coarse.grid.cell_m = 0.5f;
  TiledArea a;
  std::string error;
  REQUIRE_MESSAGE(a.create(coarse, {}, &error), error);
  CHECK(a.need_margin(1.0) == 8u);
  TiledArea b;
  REQUIRE_MESSAGE(b.create(flat_area(64, 64, 0, 0), {}, &error), error);
  CHECK(b.need_margin(1.0) == 16u);
  CHECK(b.need_margin(2.0) == 32u);
  CHECK(b.need_margin(20.0) == 64u);
  CHECK(b.need_margin(0.0) == 0u);
}

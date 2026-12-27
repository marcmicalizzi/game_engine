// A tile nobody observes, at a longer interval, the reference's form (roadmap W436;
// docs/experiments/water-tiles.md, "A tile nobody observes"). No device. Each case holds one of the
// page's statements: the water through a seam between two rates and through every change of a rate,
// a lake at rest through one, a run's length under its limit, deep water stepped as if no tile were
// slow, a wave in and out of a slow tile against a bound derived beside it, which tiles are
// refused, and that with the setting off no byte moves.

#include <core/memory/memory.h>
#include <systems/water_live/live_fall.h>
#include <systems/water_live/tiles.h>

#include <doctest/doctest.h>

#include <array>
#include <cmath>
#include <numbers>
#include <span>
#include <string>

using namespace engine;
using water_live::DomainDesc;
using water_live::TiledArea;
using water_live::TileEvent;
using water_live::TileRanges;
using water_live::TileTick;
using water_live::TileWake;

namespace {

constexpr f64 k_tick_s = 1.0 / 60.0;
constexpr f64 k_cell = 0.25;
constexpr f64 k_g = 9.81;
constexpr f64 k_cfl = 0.45;                    // water_state::Config's
constexpr f64 k_eps = 1.1102230246251565e-16;  // 2^-53

u32 mix(u32 x, u32 y) {
  u32 h = x * 0x9e3779b1u ^ (y + 0x7f4a7c15u) * 0x85ebca77u;
  h ^= h >> 15;
  h *= 0x2c1b3c6du;
  h ^= h >> 12;
  return h;
}

// A dry, flat, walled area of `nx` x `ny` cells of 0.25 m with its corner on the tiles' grid.
DomainDesc area_of(u32 nx, u32 ny) {
  DomainDesc d;
  d.name = "rates";
  d.live = true;
  d.grid.nx = nx;
  d.grid.ny = ny;
  d.grid.cell_m = 0.25f;
  d.grid.origin = WorldPos{0.0, 0.0, 0.0};
  d.manning = 0.0;
  d.bed_m.assign(nx * ny, 0.0);
  d.depth_m.assign(nx * ny, 0.0);
  return d;
}

TileRanges ticks_of(u32 slow_ticks) {
  TileRanges r;
  r.slow_ticks = slow_ticks;
  return r;
}

void make(TiledArea& tiles, const DomainDesc& d, const TileRanges& ranges) {
  std::string error;
  REQUIRE_MESSAGE(tiles.create(d, ranges, &error), error);
  for (u32 t = 0; t < tiles.tile_count(); ++t)
    tiles.wake(t, TileWake::event);
}

// The rounding an area's account may carry with slow tiles in it. A sub-step rounds each cell's
// water at most four times (tiles_tests.cpp's count); a seam's sum is a product and an addition
// more, and the run's step a division and a product, so eight. A coarse cell's change of level or
// laying is 32 at most (levels_tests.cpp), and a sum over n cells n. So |error| <=
// (8 s + 32 c + n) eps V over s sub-steps and c layings.
f64 rounding_bound(u64 substeps, u64 layings, u64 cells, f64 volume) {
  return (8.0 * static_cast<f64>(substeps) + 32.0 * static_cast<f64>(layings) +
          static_cast<f64>(cells)) *
         k_eps * volume;
}

// What the account says the awake tiles hold, and what they hold with what is on its way.
f64 accounted(const TiledArea& tiles) {
  const water_live::TileAccount& a = tiles.account();
  return a.woken_m3 - a.retired_m3 + a.source_m3 - a.edge_out_m3 - a.seam_out_m3 + a.roundoff_m3;
}

f64 held(const TiledArea& tiles) { return tiles.volume_m3() + tiles.crossing_m3(); }

u32 cells_that_differ(const TiledArea& a, const TiledArea& b, u32 nx, u32 ny) {
  u32 differ = 0;
  for (u32 y = 0; y < ny; ++y) {
    for (u32 x = 0; x < nx; ++x) {
      const bool same = a.depth(x, y) == b.depth(x, y) &&
                        a.momentum_x(x, y) == b.momentum_x(x, y) &&
                        a.momentum_y(x, y) == b.momentum_y(x, y);
      differ += same ? 0u : 1u;
    }
  }
  return differ;
}

u32 cells_under_zero(const TiledArea& tiles, u32 nx, u32 ny) {
  u32 count = 0;
  for (u32 y = 0; y < ny; ++y)
    for (u32 x = 0; x < nx; ++x)
      count += tiles.depth(x, y) >= 0.0 ? 0u : 1u;
  return count;
}

// Four tiles in a square, walls all round, over a bed of 2 cm lumps; a dam of 5 cm stands where the
// four meet, across every seam and further into tile 0 than into the others, and rain falls on a
// strip across tiles 0 and 1. Shallow, so that a run may span ticks: a dam break's fastest wave is
// 2 sqrt(g H) = 1.66 m/s over the 7 cm from its surface to the lowest bed, so its speeds along x
// and along y add up to 3.3 at most, and 0.45 x 0.25 / 3.3 s is two ticks.
DomainDesc shallow_square() {
  DomainDesc d = area_of(128, 128);
  d.manning = 0.03;
  d.source_m_per_s.assign(d.bed_m.size(), 0.0);
  for (u32 y = 0; y < 128; ++y) {
    for (u32 x = 0; x < 128; ++x) {
      const u32 i = y * 128 + x;
      d.bed_m[i] = 0.02 * static_cast<f64>(mix(x, y) % 1001u) / 1001.0;
      if (x >= 40 && x < 76 && y >= 40 && y < 76) d.depth_m[i] = 0.05;
      if (y >= 30 && y < 34) d.source_m_per_s[i] = 2e-4;
    }
  }
  return d;
}

}  // namespace

TEST_CASE("water_live: water crossing seams to slow tiles is neither made nor lost") {
  // Tiles 1 and 2 are slow for the first half (they meet at the corner alone, so every seam is
  // between the two rates), then tiles 1 and 3 (which share a seam, slow to slow). At every tick
  // the cells and what is on its way across the seams hold what was laid and rained, to the
  // rounding: a slow tile is given the sum of what its neighbour's own steps sent.
  const DomainDesc d = shallow_square();
  TiledArea tiles;
  make(tiles, d, ticks_of(4));
  REQUIRE(tiles.tile_count() == 4u);
  REQUIRE(tiles.set_slow(1, true));
  REQUIRE(tiles.set_slow(2, true));
  CHECK(tiles.slow_count() == 2u);
  f64 most_crossing = 0.0;
  u32 under_zero = 0;
  u32 open_ticks = 0;
  for (u32 k = 0; k < 360; ++k) {
    if (k == 180) {
      REQUIRE(tiles.set_slow(2, false));
      REQUIRE(tiles.set_slow(3, true));
    }
    tiles.advance(k_tick_s);
    const f64 expect = accounted(tiles);
    INFO("tick " << k);
    CHECK(std::fabs(held(tiles) - expect) <=
          rounding_bound(tiles.account().substeps, 0, 2u * 128u * 128u, expect));
    most_crossing = std::fmax(most_crossing, std::fabs(tiles.crossing_m3()));
    open_ticks += tiles.behind_s() > 0.0 ? 1u : 0u;
    under_zero += cells_under_zero(tiles, 128, 128);
  }
  tiles.catch_up();
  CHECK(tiles.behind_s() == 0.0);
  CHECK(tiles.crossing_m3() == 0.0);
  const water_live::TileAccount& a = tiles.account();
  const f64 expect = accounted(tiles);
  MESSAGE("held " << tiles.volume_m3() << " m3 of " << expect << " accounted, " << a.substeps
                  << " sub-steps, " << a.runs << " runs of " << a.run_substeps << ", at most "
                  << most_crossing << " m3 on its way");
  CHECK(std::fabs(tiles.volume_m3() - expect) <=
        rounding_bound(a.substeps, 0, 2u * 128u * 128u, expect));
  CHECK(under_zero == 0u);
  // The solver sets a cell it overdrew to zero and books the water as rounding, so that sum, and
  // not the depth's sign, is what says no slow cell gave more than it held.
  CHECK(std::fabs(a.roundoff_m3) <= rounding_bound(a.substeps, 0, 2u * 128u * 128u, expect));
  CHECK(a.source_m3 > 0.0);
  CHECK(a.edge_out_m3 == 0.0);
  CHECK(a.seam_out_m3 == 0.0);
  // The runs did span ticks, and water was between the two rates while they did.
  CHECK(open_ticks > 0u);
  CHECK(a.run_substeps > a.runs);
  CHECK(most_crossing > 1e-6);
  CHECK(a.slowed == 3u);
  CHECK(a.resumed == 1u);
  // Every sub-step stepped the two fast tiles, every run the two slow ones, 64 x 64 cells each.
  CHECK(a.run_substeps == a.substeps);
  CHECK(a.cell_steps == (a.substeps + a.runs) * 2u * 64u * 64u);
  // The water passed the dam's sides inside each tile: over the column and the row a cell beyond
  // them, since a lump may stand dry.
  f64 east = 0.0;
  f64 north = 0.0;
  for (u32 k = 48; k < 64; ++k) {
    east += tiles.depth(77, k);
    north += tiles.depth(k, 77);
  }
  CHECK(east > 1e-3);
  CHECK(north > 1e-3);
}

TEST_CASE("water_live: a tile that changes its rate with a run open keeps the water") {
  // The same water, and every change that finds a run open: a slow tile retired and woken again, a
  // tile made slow beside a fast one, one stepped with the rest again and one slow once more, and
  // a tile taken to twice the cell, which takes its slow neighbour off the longer interval. Each
  // closes the run first, so no tile is behind after it and nothing is left on its way.
  const DomainDesc d = shallow_square();
  TiledArea tiles;
  make(tiles, d, ticks_of(4));
  REQUIRE(tiles.set_slow(1, true));
  REQUIRE(tiles.set_slow(2, true));
  u32 done = 0;
  for (u32 k = 0; k < 480; ++k) {
    tiles.advance(k_tick_s);
    const u64 cells = 2u * 128u * 128u;
    if (tiles.behind_s() > 0.0 && k >= 30 * (done + 1) && done < 7) {
      INFO("change " << done << " at tick " << k);
      switch (done) {
        case 0: tiles.retire(2, false); break;
        case 1: tiles.wake(2, TileWake::event); break;
        case 2: CHECK(tiles.set_slow(3, true)); break;
        case 3: CHECK(tiles.set_slow(1, false)); break;
        case 4: CHECK(tiles.set_slow(1, true)); break;
        case 5: CHECK(tiles.set_coarse(0, true)); break;
        default: CHECK(tiles.set_coarse(0, false)); break;
      }
      ++done;
      CHECK(tiles.behind_s() == 0.0);
      CHECK(tiles.crossing_m3() == 0.0);
      if (done == 1) CHECK(tiles.slow_count() == 1u);  // tile 1 alone: tile 2 sleeps
      if (done == 6) {
        CHECK_FALSE(tiles.slow(1));
        CHECK_FALSE(tiles.can_slow(1));
        CHECK(tiles.slow(3));  // it meets the coarse tile at a corner, and may stay slow
      }
    }
    const f64 expect = accounted(tiles);
    INFO("tick " << k);
    CHECK(std::fabs(held(tiles) - expect) <=
          rounding_bound(tiles.account().substeps, k + 1, cells,
                         tiles.account().woken_m3 + tiles.account().source_m3));
  }
  CHECK(done == 7u);
  CHECK(cells_under_zero(tiles, 128, 128) == 0u);
  CHECK(std::fabs(tiles.account().roundoff_m3) <=
        rounding_bound(tiles.account().substeps, 480, 2u * 128u * 128u,
                       tiles.account().woken_m3 + tiles.account().source_m3));
  CHECK(tiles.account().run_substeps > tiles.account().runs);
}

TEST_CASE("water_live: a slow tile's run is held to the ghosts of its seam with a sleeping one") {
  // Two tiles of still water 0.1 m deep. The first wakes, its water is lowered to 0.05 m, and it is
  // made slow; the second sleeps, so the seam is a stage edge at the baked level. The cells alone
  // allow 0.45 x 0.25 / (2 x 0.700) = 80 ms, four ticks. The ghost outside the seam stands 0.1 m
  // deep and moves in at 2 (0.990 - 0.700) = 0.580 m/s (the cell's outgoing characteristic kept),
  // so its speed is 1.571 m/s and the length 0.45 x 0.25 / (1.571 + 0.700) = 49.5 ms: two ticks,
  // and never three, which are 50. The water that comes in keeps the characteristic, so the
  // ghost's speed stays what it is, and the cells' along the seam can only shorten the length, at
  // most to 0.45 x 0.25 / (1.571 + 0.990) = 43.9 ms: two ticks still.
  DomainDesc d = area_of(128, 8);
  d.depth_m.assign(d.depth_m.size(), 0.1);
  TiledArea tiles;
  std::string error;
  REQUIRE_MESSAGE(tiles.create(d, ticks_of(8), &error), error);
  tiles.wake(0, TileWake::event);
  for (f64& h : tiles.page_depth(0))
    h = 0.05;
  REQUIRE(tiles.set_slow(0, true));
  const f64 start = tiles.volume_m3();
  const f64 inside = std::sqrt(k_g * 0.05);
  const f64 outside = std::sqrt(k_g * 0.1);
  const f64 limit = k_cfl * k_cell / (2.0 * (outside - inside) + outside + inside);
  REQUIRE(limit > 2.0 * k_tick_s);
  REQUIRE(limit < 3.0 * k_tick_s);
  for (u32 k = 0; k < 120; ++k) {
    INFO("tick " << k);
    CHECK(tiles.advance(k_tick_s) == 1u);
    // Nothing wakes the second: awake, its seam would be another's and every figure below too.
    REQUIRE_FALSE(tiles.awake(1));
    // A run left open has room for one more tick.
    const f64 next = tiles.behind_s() > 0.0 ? tiles.behind_s() + k_tick_s : 0.0;
    CHECK(next <= limit);
    const water_live::TileAccount& a = tiles.account();
    CHECK(std::fabs(held(tiles) - (start - a.seam_out_m3 + a.roundoff_m3)) <=
          rounding_bound(a.substeps, 0, 128u * 8u, start - a.seam_out_m3));
  }
  const water_live::TileAccount& a = tiles.account();
  CHECK(a.runs == 60u);
  CHECK(a.run_substeps == 120u);
  // Water came in over the seam, 0.05 m deeper outside it, and the slow tile's own step took it.
  CHECK(a.seam_out_m3 < -0.1);
  CHECK(a.edge_out_m3 == 0.0);
  CHECK(tiles.crossing_m3() == 0.0);
}

TEST_CASE("water_live: with the interval at one tick no tile is slow and no byte moves") {
  // A dam over three tiles, ticked as the area always was; beside it the same told which tiles
  // nobody observes, at the default interval; and the same at an interval of four with every tile
  // observed. The bytes are the same cell for cell. That they are one grid's is tiles_tests.cpp's
  // first case, whose numbers this row does not touch.
  CHECK(TileRanges{}.slow_ticks == 1u);
  CHECK(water_live::tile_ranges().slow_ticks == TileRanges{}.slow_ticks);
  DomainDesc d = area_of(192, 8);
  d.manning = 0.03;
  for (u32 i = 0; i < d.bed_m.size(); ++i)
    d.depth_m[i] = i % 192 < 40 ? 0.4 : 0.1;
  TiledArea before;
  TiledArea off;
  TiledArea observed;
  make(before, d, TileRanges{});
  make(off, d, TileRanges{});
  make(observed, d, ticks_of(4));
  const std::array<u8, 3> nobody{1, 1, 1};
  for (u64 k = 1; k <= 120; ++k) {
    TileTick t;
    t.tick = k;
    t.length_s = k_tick_s;
    before.tick(t);
    observed.tick(t);
    t.unobserved = nobody;
    off.tick(t);
  }
  CHECK_FALSE(off.can_slow(1));
  CHECK_FALSE(off.set_slow(1, true));
  CHECK(observed.can_slow(1));
  for (const TiledArea* a : {&before, &off, &observed}) {
    CHECK(a->slow_count() == 0u);
    CHECK(a->kept_fast_count() == 0u);
    CHECK(a->account().slowed == 0u);
    CHECK(a->account().runs == 0u);
    CHECK(a->account().cell_steps == a->account().substeps * 192u * 8u);
  }
  CHECK(cells_that_differ(before, off, 192, 8) == 0u);
  CHECK(cells_that_differ(before, observed, 192, 8) == 0u);
}

TEST_CASE("water_live: where the water allows one sub-step a slow tile steps as the others do") {
  // Over a metre of water the condition gives 0.45 x 0.25 / (2 x 3.13) = 18 ms, one tick and not
  // two, whatever interval is asked. Every run is then one sub-step long and closes with it, the
  // seam's faces are the neighbour's own numbers, and the slow tiles, two side by side, hold the
  // bytes of the area with none, at every tick.
  DomainDesc d = area_of(256, 8);
  d.manning = 0.03;
  for (u32 i = 0; i < d.bed_m.size(); ++i)
    d.depth_m[i] = i % 256 < 60 ? 1.0 : 0.95;
  TiledArea together;
  TiledArea slowed;
  make(together, d, TileRanges{});
  make(slowed, d, ticks_of(8));
  REQUIRE(slowed.set_slow(1, true));
  REQUIRE(slowed.set_slow(2, true));
  u32 differ = 0;
  u32 behind = 0;
  for (u32 k = 0; k < 600; ++k) {
    together.advance(k_tick_s);
    slowed.advance(k_tick_s);
    differ += cells_that_differ(together, slowed, 256, 8);
    behind += slowed.behind_s() > 0.0 ? 1u : 0u;
  }
  CHECK(differ == 0u);
  CHECK(behind == 0u);
  CHECK(slowed.account().runs == slowed.account().substeps);
  CHECK(slowed.account().cell_steps == together.account().cell_steps);
  // The wave, at some 3 m/s, has crossed the first slow tile in these 10 s and the seam between the
  // two, 17 m from the dam.
  CHECK(slowed.depth(130, 4) != 0.95);
}

TEST_CASE("water_live: a lake at rest through a seam between two rates stays at rest to the bit") {
  // Four tiles in a row, the middle two slow, over a bed in 256ths of a metre with the surface at
  // an eighth and islands across the seams. Every sum the reconstruction takes is exact, and at a
  // face the two sides are one state twice: the mass passed is zero and the pressure cancels, to
  // the bit, so the seam's sums stay zero however long the run. The bound is zero, as on one grid.
  DomainDesc d = area_of(256, 32);
  u32 dry = 0;
  for (u32 y = 0; y < 32; ++y) {
    for (u32 x = 0; x < 256; ++x) {
      const u32 i = y * 256 + x;
      const bool island = mix(x, y + 77u) % 5u == 0u;
      d.bed_m[i] = static_cast<f64>(mix(x, y) % 32u) / 256.0 + (island ? 0.125 : 0.0);
      d.depth_m[i] = island ? 0.0 : 0.125 - d.bed_m[i];
      if (island && (x == 63 || x == 64 || x == 191 || x == 192)) ++dry;
    }
  }
  REQUIRE(dry > 8u);
  TiledArea tiles;
  make(tiles, d, ticks_of(4));
  REQUIRE(tiles.set_slow(1, true));
  REQUIRE(tiles.set_slow(2, true));
  for (u32 k = 0; k < 120; ++k)
    tiles.advance(k_tick_s);
  tiles.catch_up();
  // The deepest cell is 1/8 m: 0.45 x 0.25 / (2 x 1.107) = 51 ms, three ticks a run.
  CHECK(tiles.account().substeps == 120u);
  CHECK(tiles.account().runs == 40u);
  CHECK(tiles.account().roundoff_m3 == 0.0);
  u32 moved = 0;
  for (u32 y = 0; y < 32; ++y)
    for (u32 x = 0; x < 256; ++x)
      moved += tiles.depth(x, y) != d.depth_m[y * 256 + x] || tiles.momentum_x(x, y) != 0.0 ||
                       tiles.momentum_y(x, y) != 0.0
                   ? 1u
                   : 0u;
  CHECK(moved == 0u);
}

TEST_CASE("water_live: a run is no longer than the cells on both sides of its seam allow") {
  // A slow tile of still water 2 cm deep beside a tile where a dam of 40 cm is let go 6 m from the
  // seam. By its own cells the slow tile could wait 0.45 x 0.25 / (2 x 0.443) = 127 ms, seven
  // ticks, and at first it does. Once the bore stands at the seam its cells' speeds are the run's
  // too. The limit is read here from the cells as they stood before each tick, by the step's own
  // condition over the slow tile's cells and the column beside it; a tick is one sub-step, so no
  // run may stand further behind than that after it. And no cell is asked for more than it holds:
  // nothing is clamped, and none is under zero.
  DomainDesc d = area_of(128, 4);
  for (u32 i = 0; i < d.bed_m.size(); ++i)
    d.depth_m[i] = i % 128 < 40 ? 0.4 : 0.02;
  TiledArea tiles;
  make(tiles, d, ticks_of(8));
  REQUIRE(tiles.set_slow(1, true));
  const auto allowed = [&tiles]() {
    f64 a = 0.0;
    f64 b = 0.0;
    for (u32 y = 0; y < 4; ++y) {
      for (u32 x = 63; x < 128; ++x) {
        const f64 h = tiles.depth(x, y);
        const f64 c = std::sqrt(k_g * h);
        const f64 u = h > 1e-3 ? tiles.momentum_x(x, y) / h : 0.0;
        const f64 v = h > 1e-3 ? tiles.momentum_y(x, y) / h : 0.0;
        a = std::fmax(a, std::fabs(u) + c);
        b = std::fmax(b, std::fabs(v) + c);
      }
    }
    return k_cfl * k_cell / (a + b);
  };
  f64 most_behind = 0.0;
  f64 least_allowed = 1.0;
  u32 over = 0;
  u32 split = 0;
  u32 under_zero = 0;
  for (u32 k = 0; k < 480; ++k) {
    const f64 limit = allowed();
    split += tiles.advance(k_tick_s) == 1u ? 0u : 1u;
    over += tiles.behind_s() <= limit * (1.0 + 1e-12) ? 0u : 1u;
    most_behind = std::fmax(most_behind, tiles.behind_s());
    least_allowed = std::fmin(least_allowed, limit);
    under_zero += cells_under_zero(tiles, 128, 4);
  }
  MESSAGE("at most " << most_behind << " s behind; the least the cells allowed " << least_allowed);
  CHECK(split == 0u);
  CHECK(over == 0u);
  CHECK(under_zero == 0u);
  CHECK(most_behind > 4.0 * k_tick_s);    // the still water was left standing for ticks
  CHECK(least_allowed < 3.0 * k_tick_s);  // and the bore did come
  CHECK(std::fabs(tiles.account().roundoff_m3) <=
        rounding_bound(tiles.account().substeps, 0, 2u * 128u * 4u, accounted(tiles)));
}

TEST_CASE("water_live: a small wave crosses a slow tile within a longer step's error of all fast") {
  // One crest of 1 mm and 32 m over 0.25 m of water, running east (a simple wave, whose u is
  // 2 (sqrt(g h) - sqrt(g h0))), from 24 m to 88 m over a row of seven tiles, the fourth (48 m to
  // 64 m) slow: in and out of it in one run. The water allows 0.45 x 0.25 / 3.14 = 36 ms, so a run
  // is two ticks, D = 2 dt.
  // The scheme is first order: a wave at speed c spreads at c (dx - c dt) / 2, less for a longer
  // step, so over the tile's L = 16 m the slow tile's surface differs by at most
  // c (D - dt) / 2 * L * max|eta''|. And the tile beyond reads the slow one's edge as it stood up
  // to D - dt before, which shifts the wave by at most c (D - dt) * max|eta'|. For the crest
  // A / 2 (1 + cos k x) the two are A c (D - dt) (k^2 L / 4 + k / 2) = 0.0066 A; a quarter over it
  // is allowed for the terms after the first, as over a coarse tile (tile_levels_tests.cpp). While
  // a run is open the slow tile's own cells are old by what it owes, one tick here:
  // c dt max|eta'| more.
  constexpr u32 k_row = 448;
  constexpr f64 k_h = 0.25;
  constexpr f64 k_a = 0.001;
  constexpr f64 k_length = 32.0;
  constexpr f64 k_k = 2.0 * std::numbers::pi / k_length;
  DomainDesc d = area_of(k_row, 2);
  d.hu_m2s.assign(d.bed_m.size(), 0.0);
  d.hv_m2s.assign(d.bed_m.size(), 0.0);
  for (u32 i = 0; i < d.bed_m.size(); ++i) {
    const f64 x = (static_cast<f64>(i % k_row) + 0.5) * k_cell - 24.0;
    const f64 eta = std::fabs(x) < 0.5 * k_length ? 0.5 * k_a * (1.0 + std::cos(k_k * x)) : 0.0;
    d.depth_m[i] = k_h + eta;
    d.hu_m2s[i] = d.depth_m[i] * 2.0 * (std::sqrt(k_g * (k_h + eta)) - std::sqrt(k_g * k_h));
  }
  TiledArea fast;
  TiledArea mixed;
  make(fast, d, TileRanges{});
  make(mixed, d, ticks_of(2));
  REQUIRE(fast.tile_count() == 7u);
  REQUIRE(mixed.set_slow(3, true));
  const auto most_apart = [&fast, &mixed]() {
    f64 most = 0.0;
    for (u32 x = 0; x < k_row; ++x)
      most = std::fmax(most, std::fabs(fast.depth(x, 0) - mixed.depth(x, 0)));
    return most;
  };
  const f64 c = std::sqrt(k_g * k_h);
  const f64 shift = c * k_tick_s;  // c (D - dt), and c times what is owed at an odd tick
  const f64 bound = 1.25 * k_a * shift * (0.25 * k_k * k_k * 16.0 + 0.5 * k_k);
  const f64 bound_open = bound + 1.25 * k_a * shift * 0.5 * k_k;
  const u32 in_tile = 2u * static_cast<u32>(16.0 / c / k_tick_s);  // the crest at 56 m
  const u32 past = 2u * static_cast<u32>(32.0 / c / k_tick_s);     // and at 88 m
  f64 inside = 0.0;
  for (u32 k = 1; k <= past; ++k) {
    fast.advance(k_tick_s);
    mixed.advance(k_tick_s);
    if (k == in_tile) {
      CHECK(mixed.behind_s() == 0.0);
      inside = most_apart();
      CHECK(inside <= bound);
    } else if (k == in_tile + 1) {
      CHECK(mixed.behind_s() == k_tick_s);
      CHECK(most_apart() <= bound_open);
    }
  }
  const f64 outside = most_apart();
  f64 crest = 0.0;
  for (u32 x = 0; x < k_row; ++x)
    crest = std::fmax(crest, fast.depth(x, 0) - k_h);
  CHECK(outside <= bound);
  CHECK(outside > 0.0);      // the two are not the same steps
  CHECK(crest > 0.5 * k_a);  // the wave is still there to be compared
  // Two ticks a run, and the slow tile's 128 cells of 896 stepped once in each.
  const water_live::TileAccount& a = mixed.account();
  CHECK(a.substeps == past);
  CHECK(a.runs == past / 2u);
  CHECK(a.cell_steps == a.substeps * 768u + a.runs * 128u);
  MESSAGE("the bound " << bound / k_a << " of the wave's height; with the crest in the slow tile "
                       << inside / k_a << " apart, past it " << outside / k_a << "; the crest "
                       << crest / k_a);
  // The two as parts of the wave's height, read on 2026-12-27, to a ten-thousandth of themselves:
  // a third of the bound each. (doctest's Approx adds one to what its epsilon multiplies.)
  constexpr f64 k_inside = 0.00275033;
  constexpr f64 k_outside = 0.00306824;
  CHECK(std::fabs(inside / k_a - k_inside) <= 1e-4 * k_inside);
  CHECK(std::fabs(outside / k_a - k_outside) <= 1e-4 * k_outside);
}

TEST_CASE("water_live: which tiles may be slow, and that a tick's set alone makes them so") {
  // A reach of three tiles between a flux edge and a critical one: its two ends keep the tick, and
  // the tile between may be slow. A whole set marked unobserved makes that one slow and no other;
  // an empty set puts it back.
  DomainDesc reach = area_of(192, 8);
  reach.depth_m.assign(reach.depth_m.size(), 0.1);
  reach.edges.west = water_state::Edge::flux;
  reach.edges.east = water_state::Edge::critical;
  reach.edges.north = water_state::Edge::outflow;
  reach.edge_discharge_m3s[water_live::k_edge_west] = 0.02;
  TiledArea tiles;
  std::string error;
  REQUIRE_MESSAGE(tiles.create(reach, ticks_of(4), &error), error);
  CHECK_FALSE(tiles.can_slow(1));  // asleep
  CHECK_FALSE(tiles.set_slow(1, true));
  for (u32 i = 0; i < 3; ++i)
    tiles.wake(i, TileWake::event);
  CHECK_FALSE(tiles.can_slow(0));
  CHECK(tiles.can_slow(1));
  CHECK_FALSE(tiles.can_slow(2));
  const std::array<u8, 3> nobody{1, 1, 1};
  TileTick t;
  t.tick = 1;
  t.length_s = k_tick_s;
  t.unobserved = nobody;
  tiles.tick(t);
  CHECK(tiles.slow(1));
  CHECK(tiles.slow_count() == 1u);
  CHECK(tiles.kept_fast_count() == 2u);  // the two ends, asked for and refused
  CHECK(tiles.behind_s() > 0.0);
  // What writes a tile's cells finds them at this tick.
  CHECK(tiles.page_depth(1).size() == 64u * 8u);
  CHECK(tiles.behind_s() == 0.0);
  t.tick = 2;
  t.unobserved = {};
  tiles.tick(t);
  CHECK(tiles.slow_count() == 0u);
  CHECK(tiles.kept_fast_count() == 0u);  // nobody is asked for: nobody is refused
  CHECK(tiles.behind_s() == 0.0);
  // A fall lands on cells that stand at its tick: an area that takes one has no slow tile.
  REQUIRE(tiles.set_slow(1, true));
  tiles.accept_feet();
  CHECK_FALSE(tiles.slow(1));
  CHECK_FALSE(tiles.can_slow(1));
  t.tick = 3;
  t.unobserved = nobody;
  tiles.tick(t);
  CHECK(tiles.kept_fast_count() == 3u);
  // A fall reads its lip at the end of every tick. Until one is made over it an outflow-only bank
  // refuses nothing; from then on the lip's tiles, here all three along the north side, keep the
  // tick, one already slow among them, and a tile behind them does not.
  DomainDesc above = area_of(192, 72);
  above.depth_m.assign(above.depth_m.size(), 0.1);
  above.edges.north = water_state::Edge::outflow;
  TiledArea upper;
  make(upper, above, ticks_of(4));
  REQUIRE(upper.tile_count() == 6u);
  REQUIRE(upper.set_slow(1, true));
  REQUIRE(upper.set_slow(4, true));
  DomainDesc below = area_of(24, 12);
  below.depth_m.assign(below.depth_m.size(), 1.5);
  TiledArea lower;
  make(lower, below, TileRanges{});
  water_live::LiveFallDesc over;
  over.id = 1;
  over.upper = &upper;
  over.side = water_live::k_edge_north;
  over.lower = &lower;
  over.cells.push_back(30u);
  over.drop_m = 10.0;
  over.width_m = 48.0;
  over.solved_m3s = 1.0;
  over.direction_z = 1.0;
  water_live::LiveFall fall;
  REQUIRE_MESSAGE(fall.create(over, &error), error);
  CHECK(upper.slow(1));
  CHECK_FALSE(upper.slow(4));
  for (u32 i = 0; i < 6; ++i)
    CHECK(upper.can_slow(i) == (i < 3));
  // A tile one cell wide has a seam and a wall on the same cell, which the limit's proof leaves
  // out; a tile at twice the cell, and one beside it, keep the tick.
  DomainDesc sliver = area_of(193, 8);
  sliver.depth_m.assign(sliver.depth_m.size(), 0.1);
  TiledArea thin;
  make(thin, sliver, ticks_of(4));
  REQUIRE(thin.rect(3).nx == 1u);
  CHECK_FALSE(thin.can_slow(3));
  CHECK(thin.can_slow(1));
  REQUIRE(thin.set_coarse(0, true));
  CHECK_FALSE(thin.can_slow(0));
  CHECK_FALSE(thin.can_slow(1));
  CHECK(thin.can_slow(2));
}

TEST_CASE("water_live: the same ticks make the same tiles slow and leave the same bytes") {
  // Shallow water let go over four tiles, the caller's set changing twice while it moves; the ticks
  // again give the same state and account. A check's tick leaves no tile behind, and a tick that
  // wakes, retires or changes no rate allocates nothing with a slow tile awake and its runs open
  // and closed inside it. Every tile of the first area is read after every tick and nothing of the
  // second, and the bytes are the same: a reader closes no run.
  DomainDesc d = area_of(256, 16);
  d.manning = 0.03;
  for (u32 i = 0; i < d.bed_m.size(); ++i)
    d.depth_m[i] = i % 256 < 100 ? 0.06 : 0.03;
  const std::array<u8, 4> east{0, 0, 1, 1};
  const std::array<u8, 4> middle{0, 1, 1, 0};
  TiledArea runs[2];
  u64 steady_allocations = 0;
  u64 steady_with_slow = 0;
  u32 behind_at_check = 0;
  u32 read_behind = 0;
  u32 bad_reads = 0;
  for (TiledArea& tiles : runs) {
    std::string error;
    REQUIRE_MESSAGE(tiles.create(d, ticks_of(4), &error), error);
    const TileEvent everywhere{0.0, 0.0, 64.0, 4.0};
    for (u64 k = 1; k <= 360; ++k) {
      TileTick t;
      t.tick = k;
      t.length_s = k_tick_s;
      if (k == 1) t.events = {&everywhere, 1};
      if (k > 100) t.unobserved = middle;
      if (k <= 100 || k > 230) t.unobserved = east;
      const water_live::TileAccount& a = tiles.account();
      const u64 changes = a.wakes + a.retires + a.slowed + a.resumed;
      const u64 before = mem::allocations_on_thread();
      tiles.tick(t);
      const u64 made = mem::allocations_on_thread() - before;
      if (&tiles == &runs[0]) {
        read_behind += tiles.behind_s() > 0.0 ? 1u : 0u;
        bad_reads += cells_under_zero(tiles, 256, 16);
        bad_reads += std::isfinite(held(tiles)) ? 0u : 1u;
      }
      if (k % water_live::k_check_ticks == 0) behind_at_check += tiles.behind_s() > 0.0 ? 1u : 0u;
      if (a.wakes + a.retires + a.slowed + a.resumed != changes) continue;
      steady_allocations += made;
      steady_with_slow += tiles.slow_count() > 0 ? 1u : 0u;
    }
  }
  const water_live::TileAccount& a = runs[0].account();
  const water_live::TileAccount& b = runs[1].account();
  MESSAGE(a.slowed << " made slow, " << a.resumed << " with the rest again, " << a.runs
                   << " runs of " << a.run_substeps << " sub-steps");
  CHECK(a.slowed >= 4u);
  CHECK(a.resumed >= 2u);
  CHECK(a.run_substeps > a.runs);
  CHECK(a.runs == b.runs);
  CHECK(a.cell_steps == b.cell_steps);
  CHECK(cells_that_differ(runs[0], runs[1], 256, 16) == 0u);
  CHECK(read_behind > 0u);  // it was read with a run open
  CHECK(bad_reads == 0u);
  CHECK(behind_at_check == 0u);
  CHECK(steady_with_slow > 300u);
  CHECK(steady_allocations == 0u);
  const f64 expect = accounted(runs[0]);
  CHECK(std::fabs(held(runs[0]) - expect) <=
        rounding_bound(a.substeps, 0, 2u * 256u * 16u, a.woken_m3));
}

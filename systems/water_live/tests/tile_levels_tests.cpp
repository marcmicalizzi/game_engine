// A far tile at twice the cell, the reference's form (roadmap W195;
// docs/experiments/water-nested-tiles.md). No device. Each case holds one of the page's statements
// against a bound derived beside it: the water over a seam, a lake at rest through one, a wave and
// a bore across two, a shore that wets and dries past one, a uniform reach, the levels the
// observers give, and that with the range at 0 no tile is coarse and no byte moves.

#include <core/memory/memory.h>
#include <systems/water_live/tiles.h>

#include <doctest/doctest.h>

#include <cmath>
#include <numbers>
#include <span>
#include <string>
#include <vector>

using namespace engine;
using water_live::DomainDesc;
using water_live::TiledArea;
using water_live::TileEvent;
using water_live::TileObserver;
using water_live::TileRanges;
using water_live::TileTick;
using water_live::TileWake;

namespace {

constexpr f64 k_tick_s = 1.0 / 60.0;
constexpr f64 k_cell = 0.25;
constexpr f64 k_g = 9.81;
constexpr f64 k_eps = 1.1102230246251565e-16;  // 2^-53

u32 mix(u32 x, u32 y) {
  u32 h = x * 0x9e3779b1u ^ (y + 0x7f4a7c15u) * 0x85ebca77u;
  h ^= h >> 15;
  h *= 0x2c1b3c6du;
  h ^= h >> 12;
  return h;
}

// A dry, flat, walled area of `nx` x `ny` cells of 0.25 m with its corner at world cell (cx, 0).
DomainDesc area_of(u32 nx, u32 ny, i32 cx) {
  DomainDesc d;
  d.name = "levels";
  d.live = true;
  d.grid.nx = nx;
  d.grid.ny = ny;
  d.grid.cell_m = 0.25f;
  d.grid.origin = WorldPos{cx * k_cell, 0.0, 0.0};
  d.manning = 0.0;
  d.bed_m.assign(nx * ny, 0.0);
  d.depth_m.assign(nx * ny, 0.0);
  return d;
}

void make(TiledArea& tiles, const DomainDesc& d, const TileRanges& ranges = {}) {
  std::string error;
  REQUIRE_MESSAGE(tiles.create(d, ranges, &error), error);
}

void wake_all(TiledArea& tiles) {
  for (u32 t = 0; t < tiles.tile_count(); ++t)
    tiles.wake(t, TileWake::event);
}

// The rounding an area's account may carry. A sub-step rounds each cell's water at most four times
// (tiles_tests.cpp's count), and a coarse cell's twice more for the halves its faces are joined
// from; a change of level or a laying of the pages rounds it 32 times at most (levels_tests.cpp);
// a sum over n cells n times. So |error| <= (6 s + 32 c + n) eps V over s sub-steps and c layings.
f64 rounding_bound(u64 substeps, u64 layings, u64 cells, f64 volume) {
  return (6.0 * static_cast<f64>(substeps) + 32.0 * static_cast<f64>(layings) +
          static_cast<f64>(cells)) *
         k_eps * volume;
}

// What the account says the awake tiles hold.
f64 accounted(const TiledArea& tiles) {
  const water_live::TileAccount& a = tiles.account();
  return a.woken_m3 - a.retired_m3 + a.source_m3 - a.edge_out_m3 - a.seam_out_m3 + a.roundoff_m3;
}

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

}  // namespace

TEST_CASE("water_live: water crossing seams to coarse tiles is neither made nor lost") {
  // Four tiles in a square, walls all round, over a lumpy bed; a dam of 0.5 m stands in the corner
  // where the four meet, across every seam, and rain falls on a strip across two of them. Tiles 1
  // and 2 step at twice the cell for the first half (they meet only at the corner, so every seam is
  // fine to coarse); then tiles 1 and 3 do (they share a seam, coarse to coarse, and tile 2 has
  // gone fine again with water in it). What the area holds is what was laid and rained, to the
  // rounding: the coarse face is given the fine faces' own numbers, and a change of level keeps
  // each coarse cell's water.
  DomainDesc d = area_of(128, 128, 0);
  d.manning = 0.03;
  d.source_m_per_s.assign(d.bed_m.size(), 0.0);
  for (u32 y = 0; y < 128; ++y) {
    for (u32 x = 0; x < 128; ++x) {
      const u32 i = y * 128 + x;
      d.bed_m[i] = 0.05 * static_cast<f64>(mix(x, y) % 1001u) / 1001.0;
      if (x >= 52 && x < 76 && y >= 52 && y < 76) d.depth_m[i] = 0.5;
      if (y >= 30 && y < 34) d.source_m_per_s[i] = 2e-4;
    }
  }
  TiledArea tiles;
  make(tiles, d);
  REQUIRE(tiles.tile_count() == 4u);
  wake_all(tiles);
  REQUIRE(tiles.set_coarse(1, true));
  REQUIRE(tiles.set_coarse(2, true));
  CHECK(tiles.coarse_count() == 2u);
  u64 layings = 2;
  for (u32 k = 0; k < 180; ++k) {
    if (k == 90) {
      REQUIRE(tiles.set_coarse(2, false));
      REQUIRE(tiles.set_coarse(3, true));
      layings += 2;
    }
    tiles.advance(k_tick_s);
    ++layings;
    const f64 held = tiles.volume_m3();
    const f64 expect = accounted(tiles);
    if (k % 30 == 29) {
      INFO("tick " << k);
      CHECK(std::fabs(held - expect) <=
            rounding_bound(tiles.account().substeps, layings, 2u * 128u * 128u, expect));
    }
  }
  const water_live::TileAccount& a = tiles.account();
  MESSAGE("held " << tiles.volume_m3() << " m3 of " << accounted(tiles) << " accounted, "
                  << a.substeps << " sub-steps, " << a.cell_steps << " cell steps");
  CHECK(a.seam_out_m3 == 0.0);
  CHECK(a.edge_out_m3 == 0.0);
  CHECK(a.source_m3 > 0.0);
  CHECK(a.coarsened == 3u);
  CHECK(a.refined == 1u);
  // The water did cross: 2 m past the dam's sides and past its corner, inside each tile (a front
  // faster than 1 m/s from a 0.5 m dam, over 3 s).
  CHECK(tiles.depth(84, 60) > 1e-3);
  CHECK(tiles.depth(60, 84) > 1e-3);
  CHECK(tiles.depth(84, 84) > 1e-3);
  u32 negative = 0;
  for (u32 y = 0; y < 128; ++y)
    for (u32 x = 0; x < 128; ++x)
      negative += tiles.depth(x, y) >= 0.0 ? 0u : 1u;
  CHECK(negative == 0u);
}

TEST_CASE("water_live: a lake at rest through a seam stays at rest to the bit") {
  // Three tiles in a row, the middle one at twice the cell, over a bed in 64ths of a metre with the
  // surface at 1 and islands across both seams. The islands are whole coarse cells, so no coarse
  // cell is part dry (the next case's). A coarse bed is then a multiple of 1/256, every sum the
  // reconstruction takes is exact, and at each face the two sides stand at the same level over the
  // higher bed: one state twice, whose flux is its pressure and cancels the correction to the bit.
  // The bound is zero, as on one grid.
  DomainDesc d = area_of(192, 32, 0);
  u32 dry = 0;
  for (u32 y = 0; y < 32; ++y) {
    for (u32 x = 0; x < 192; ++x) {
      const u32 i = y * 192 + x;
      const bool island = mix(x / 2, y / 2) % 5u == 0u;
      d.bed_m[i] = static_cast<f64>(mix(x, y) % 63u) / 64.0 + (island ? 1.0 : 0.0);
      d.depth_m[i] = island ? 0.0 : 1.0 - d.bed_m[i];
      if (island && (x == 63 || x == 64 || x == 127 || x == 128)) ++dry;
    }
  }
  REQUIRE(dry > 8u);  // of the 128 cells along the two seams, a fifth
  TiledArea tiles;
  make(tiles, d);
  REQUIRE(tiles.tile_count() == 3u);
  wake_all(tiles);
  REQUIRE(tiles.set_coarse(1, true));
  for (u32 k = 0; k < 120; ++k)
    tiles.advance(k_tick_s);
  CHECK(tiles.account().substeps >= 120u);
  CHECK(tiles.account().roundoff_m3 == 0.0);
  u32 moved = 0;
  for (u32 y = 0; y < 32; ++y)
    for (u32 x = 0; x < 192; ++x)
      moved += tiles.depth(x, y) != d.depth_m[y * 192 + x] || tiles.momentum_x(x, y) != 0.0 ||
                       tiles.momentum_y(x, y) != 0.0
                   ? 1u
                   : 0u;
  CHECK(moved == 0u);
}

TEST_CASE("water_live: a lake at rest over an inexact bed keeps its level through a seam") {
  // The same over heights no binary fraction holds: the two sides of a face differ by an ulp or two
  // of the level and that is the only force. The reference's own bounds for one grid
  // (water_state_tests.cpp): 1e-13 m of level and 1e-11 m/s, a thousand times what starts it.
  DomainDesc d = area_of(192, 32, 0);
  constexpr f64 k_level = 0.9;
  for (u32 y = 0; y < 32; ++y) {
    for (u32 x = 0; x < 192; ++x) {
      const u32 i = y * 192 + x;
      d.bed_m[i] = 0.731 * static_cast<f64>(mix(x, y) % 1001u) / 1001.0;
      d.depth_m[i] = k_level - d.bed_m[i];
    }
  }
  TiledArea tiles;
  make(tiles, d);
  wake_all(tiles);
  REQUIRE(tiles.set_coarse(1, true));
  for (u32 k = 0; k < 120; ++k)
    tiles.advance(k_tick_s);
  f64 drift = 0.0;
  f64 fastest = 0.0;
  for (u32 y = 0; y < 32; ++y) {
    for (u32 x = 0; x < 192; ++x) {
      const f64 h = tiles.depth(x, y);
      REQUIRE(h > 0.0);
      drift = std::fmax(drift, std::fabs(h + d.bed_m[y * 192 + x] - k_level));
      fastest = std::fmax(fastest, std::fabs(tiles.momentum_x(x, y)) / h);
      fastest = std::fmax(fastest, std::fabs(tiles.momentum_y(x, y)) / h);
    }
  }
  MESSAGE("inexact lake through a seam: level drift " << drift << " m, fastest " << fastest
                                                      << " m/s");
  CHECK(drift <= 1e-13);
  CHECK(fastest <= 1e-11);
}

TEST_CASE("water_live: a lake whose shore crosses coarse cells stirs within a bound") {
  // Where a lake's edge runs through a coarse cell the four cells' mean water stands on their mean
  // bed, over the lake's level by the mean of what the dry ones rise above it: e = mean of
  // max(0, bed - level). No level a cell can hold is the lake's there, so taking such a tile coarse
  // stirs it, and this bounds by how much: over the lake at rest with the same water the raised
  // cells hold at most g e^2 / 2 of energy each, a unit of area; the step makes none; and twice
  // their sum is asked. A beach of 1 in 16 over the coarse tile, its waterline at the middle of a
  // coarse cell, between the fine cells 96 and 97.
  DomainDesc d = area_of(128, 16, 0);
  constexpr f64 k_level = 33.0 / 64.0;
  f64 raised = 0.0;  // the sum over coarse cells of g e^2 / 2, times a coarse cell's area
  for (u32 y = 0; y < 16; ++y) {
    for (u32 x = 0; x < 128; ++x) {
      const u32 i = y * 128 + x;
      d.bed_m[i] = x < 64 ? 0.0 : (static_cast<f64>(x) - 63.5) * k_cell / 16.0;
      d.depth_m[i] = std::fmax(0.0, k_level - d.bed_m[i]);
    }
  }
  u32 part_dry = 0;
  for (u32 y = 0; y < 16; y += 2) {
    for (u32 x = 64; x < 128; x += 2) {
      const f64 over = std::fmax(0.0, d.bed_m[y * 128 + x + 1] - k_level);
      const bool wet = d.depth_m[y * 128 + x] > 0.0;
      if (!wet || !(over > 0.0)) continue;
      ++part_dry;
      const f64 e = 0.5 * over;  // the two cells of the column up the beach
      raised += 0.5 * k_g * e * e * 4.0 * k_cell * k_cell;
    }
  }
  REQUIRE(part_dry > 0u);
  TiledArea tiles;
  make(tiles, d);
  wake_all(tiles);
  REQUIRE(tiles.set_coarse(1, true));
  f64 most = 0.0;
  for (u32 k = 0; k < 300; ++k) {
    tiles.advance(k_tick_s);
    f64 moving = 0.0;
    for (u32 y = 0; y < 16; ++y) {
      for (u32 x = 0; x < 128; ++x) {
        const f64 h = tiles.depth(x, y);
        if (!(h >= 1e-9)) continue;
        const f64 u = tiles.momentum_x(x, y) / h;
        const f64 v = tiles.momentum_y(x, y) / h;
        moving += 0.5 * h * (u * u + v * v) * k_cell * k_cell;
      }
    }
    most = std::fmax(most, moving);
  }
  MESSAGE("a shore through coarse cells: at most " << most << " m^5/s^2 of motion, " << raised
                                                   << " raised by the change of level");
  CHECK(most <= 2.0 * raised);
}

namespace {

// A row of seven tiles, 112 m, frictionless and flat, tile 3 (48 m to 64 m) at twice the cell or
// not: what crosses it goes fine to coarse and coarse to fine in one run.
constexpr u32 k_row = 448;

void step_row(TiledArea& fine, TiledArea& mixed, const DomainDesc& d) {
  make(fine, d);
  make(mixed, d);
  REQUIRE(fine.tile_count() == 7u);
  wake_all(fine);
  wake_all(mixed);
  REQUIRE(mixed.set_coarse(3, true));
}

f64 most_apart(const TiledArea& fine, const TiledArea& mixed, u32 from, u32 to) {
  f64 most = 0.0;
  for (u32 x = from; x < to; ++x)
    most = std::fmax(most, std::fabs(fine.depth(x, 0) - mixed.depth(x, 0)));
  return most;
}

}  // namespace

TEST_CASE("water_live: a small wave crosses a coarse tile within its spreading of all fine") {
  // One crest of 2 mm and 32 m over 0.5 m of water, running east (a simple wave, whose u is
  // 2 (sqrt(g h) - sqrt(g h0))), from 24 m to 88 m: into the coarse tile and out of it. The scheme
  // is first order, so a wave at speed c spreads at D = c (dx - c dt) / 2, whatever the cell; over
  // the coarse tile's 16 m, 16 / c seconds, cells twice as wide spread it c dx / 2 more, which
  // moves the surface by dx / 2 * 16 m * max|eta''| at most. While the crest is in the tile a
  // coarse cell also stands for two fine ones, half a cell from each: dx / 2 * max|eta'|. For the
  // crest A / 2 (1 + cos k x) that is A (k^2 dx L + k dx) / 4 = 0.051 A; a quarter over it is
  // allowed for the terms after the first. Behind the wave nothing should be left: each of the
  // linear system's two waves is taken upwind by itself at a face, seam or not, so a seam throws
  // back only what the wave's own steepness mixes, A / h of it. 1 % of A is asked.
  constexpr f64 k_h = 0.5;
  constexpr f64 k_a = 0.002;
  constexpr f64 k_length = 32.0;
  constexpr f64 k_k = 2.0 * std::numbers::pi / k_length;
  DomainDesc d = area_of(k_row, 2, 0);
  d.hu_m2s.assign(d.bed_m.size(), 0.0);
  d.hv_m2s.assign(d.bed_m.size(), 0.0);
  for (u32 i = 0; i < d.bed_m.size(); ++i) {
    const f64 x = (static_cast<f64>(i % k_row) + 0.5) * k_cell - 24.0;
    const f64 eta = std::fabs(x) < 0.5 * k_length ? 0.5 * k_a * (1.0 + std::cos(k_k * x)) : 0.0;
    d.depth_m[i] = k_h + eta;
    d.hu_m2s[i] = d.depth_m[i] * 2.0 * (std::sqrt(k_g * (k_h + eta)) - std::sqrt(k_g * k_h));
  }
  TiledArea fine;
  TiledArea mixed;
  step_row(fine, mixed, d);
  const f64 bound = 1.25 * 0.25 * k_a * (k_k * k_k * k_cell * 16.0 + k_k * k_cell);
  const f64 c = std::sqrt(k_g * k_h);
  const u32 in_tile = static_cast<u32>(32.0 / c / k_tick_s);  // the crest at 56 m
  const u32 past = static_cast<u32>(64.0 / c / k_tick_s);     // and at 88 m
  for (u32 k = 0; k < past; ++k) {
    fine.advance(k_tick_s);
    mixed.advance(k_tick_s);
    if (k + 1 != in_tile) continue;
    const f64 apart = most_apart(fine, mixed, 0, k_row);
    MESSAGE("the crest in the coarse tile: at most " << apart / k_a << " of its height apart");
    CHECK(apart <= bound);
  }
  const f64 apart = most_apart(fine, mixed, 0, k_row);
  // The crest's own 32 m are 72 m to 104 m; what is left west of 64 m is what the tile threw back.
  const f64 behind = most_apart(fine, mixed, 0, 256);
  f64 crest = 0.0;
  for (u32 x = 0; x < k_row; ++x)
    crest = std::fmax(crest, fine.depth(x, 0) - k_h);
  MESSAGE("past it: at most " << apart / k_a << " of its height apart, " << behind / k_a
                              << " left behind; the all-fine crest " << crest / k_a);
  CHECK(apart <= bound);
  CHECK(behind <= 0.01 * k_a);
  CHECK(crest > 0.5 * k_a);  // the wave is still there to be compared
}

TEST_CASE("water_live: a bore crosses a coarse tile and stands where the all-fine one does") {
  // A dam of 1 m over 0.5 m of still water sends a bore of some 0.73 m east at about 3 m/s. A
  // front's speed is the jump's (mass and momentum across it), which a conservative seam cannot
  // change; its width is the scheme's, some cells, and wider on coarse cells. So the place where
  // the surface passes halfway up the bore may differ by the width's asymmetry and no more: four
  // fine cells, two coarse, are asked, 16 m and more past the tile. (The fan's reflection from the
  // west wall runs at most 0.7 m/s faster than the bore and starts 30 m behind it: it is still far
  // behind at 24 s.)
  DomainDesc d = area_of(k_row, 2, 0);
  for (u32 i = 0; i < d.bed_m.size(); ++i)
    d.depth_m[i] = i % k_row < 64 ? 1.0 : 0.5;
  TiledArea fine;
  TiledArea mixed;
  step_row(fine, mixed, d);
  for (u32 k = 0; k < 1440; ++k) {
    fine.advance(k_tick_s);
    mixed.advance(k_tick_s);
  }
  const auto front = [](const TiledArea& t) {
    u32 at = 0;
    for (u32 x = 0; x < k_row; ++x)
      if (t.depth(x, 0) > 0.615) at = x;
    return at;
  };
  const u32 a = front(fine);
  const u32 b = front(mixed);
  MESSAGE("the bore's middle at cell " << a << " all fine, " << b << " through the coarse tile");
  REQUIRE(a > 256u + 32u);
  REQUIRE(a < k_row - 8u);
  CHECK((a > b ? a - b : b - a) <= 4u);
}

TEST_CASE("water_live: a shore past a seam wets and dries, whichever side is coarse") {
  // Two tiles: a flat floor 16 m long, then a beach of 1 in 20 over the second. A dam of 0.6 m over
  // the first 8 m runs up the beach and back; at rest its 4.8 m^2 would stand 0.26 m deep on the
  // floor and end 5.2 m up the beach, so the front passes that and falls back, over the seam's own
  // neighbourhood and beyond. With the beach coarse, then with the floor coarse: no depth goes
  // under zero, the water is all there, and cells past the seam that stood a centimetre deep are
  // seen under a millimetre again. The run-up against all fine cells is reported, not held: a
  // first-order front on dry ground has no bound here to hold it to.
  DomainDesc d = area_of(128, 2, 0);
  for (u32 i = 0; i < d.bed_m.size(); ++i) {
    const u32 x = i % 128;
    d.bed_m[i] = x < 64 ? 0.0 : (static_cast<f64>(x) - 63.5) * k_cell / 20.0;
    d.depth_m[i] = x < 32 ? 0.6 : 0.0;
  }
  for (const u32 coarse_tile : {2u, 1u, 0u}) {  // 2: none, all fine
    INFO("coarse tile " << coarse_tile);
    TiledArea tiles;
    make(tiles, d);
    REQUIRE(tiles.tile_count() == 2u);
    wake_all(tiles);
    if (coarse_tile < 2) {
      REQUIRE(tiles.set_coarse(coarse_tile, true));
    }
    std::vector<f64> most(128, 0.0);
    std::vector<f64> least_after(128, 1.0);
    u32 negative = 0;
    for (u32 k = 0; k < 1200; ++k) {
      tiles.advance(k_tick_s);
      for (u32 x = 0; x < 128; ++x) {
        const f64 h = tiles.depth(x, 0);
        negative += h >= 0.0 ? 0u : 1u;
        most[x] = std::fmax(most[x], h);
        if (most[x] > 0.01) least_after[x] = std::fmin(least_after[x], h);
      }
    }
    u32 wet_then_dry = 0;
    u32 reach = 0;
    for (u32 x = 64; x < 128; ++x) {
      if (most[x] > 0.01) reach = x;
      wet_then_dry += most[x] > 0.01 && least_after[x] < 1e-3 ? 1u : 0u;
    }
    const f64 expect = accounted(tiles);
    MESSAGE("coarse tile " << coarse_tile << " (2: none): a centimetre reached cell " << reach
                           << ", " << wet_then_dry << " cells past the seam wet then dry");
    CHECK(negative == 0u);
    CHECK(wet_then_dry > 0u);
    CHECK(std::fabs(tiles.volume_m3() - expect) <=
          rounding_bound(tiles.account().substeps, 1201u, 2u * 256u, expect));
  }
}

TEST_CASE("water_live: a uniform reach runs through a coarse tile without a step at its seams") {
  // 24 m of channel at 1 in 256, a third of a m^2/s at Manning's n 0.03: normal depth 0.333 m,
  // Froude 0.55. Its corner is at world cell 48, so its tiles are 16, 64 and 16 cells long, the
  // middle one coarse. Three things part it from the all-fine reach. A coarse cell's level is one
  // over two fine cells whose beds differ by S dx: S dx / 2 off each, 0.49 mm. The constant ghost
  // puts a seam's pressure S dx / 4 of level from where a fine cell would, and a subcritical flow
  // answers a push by its level over 1 - Fr^2: 0.35 mm. And the coarse cells' own first-order error
  // is larger, by an amount not derived here. So what is allowed, one fine cell's fall so answered,
  // S dx / (1 - Fr^2) = 1.41 mm, is a round allowance over the first two's 0.84 mm and no derived
  // bound (docs/experiments/water-nested-tiles.md, "The cases").
  constexpr f64 k_slope = 1.0 / 256.0;
  constexpr f64 k_q = 1.0 / 3.0;
  const f64 normal = std::pow(k_q * 0.03 / std::sqrt(k_slope), 0.6);
  const f64 speed = k_q / normal;
  const f64 froude2 = speed * speed / (k_g * normal);
  REQUIRE(froude2 < 0.5);
  DomainDesc d = area_of(96, 4, 48);
  d.manning = 0.03;
  d.hu_m2s.assign(d.bed_m.size(), k_q);
  d.hv_m2s.assign(d.bed_m.size(), 0.0);
  for (u32 i = 0; i < d.bed_m.size(); ++i) {
    d.bed_m[i] = k_slope * k_cell * static_cast<f64>(96 - i % 96);
    d.depth_m[i] = normal;
  }
  d.edges.west = water_state::Edge::flux;
  d.edges.east = water_state::Edge::stage;
  d.edge_discharge_m3s[water_live::k_edge_west] = k_q;  // over 4 cells of 0.25 m
  d.edge_level_m[water_live::k_edge_east] = d.bed_m[95] + normal;
  TiledArea fine;
  TiledArea mixed;
  make(fine, d);
  make(mixed, d);
  REQUIRE(fine.tile_count() == 3u);
  REQUIRE(fine.rect(1).nx == 64u);
  wake_all(fine);
  wake_all(mixed);
  REQUIRE(mixed.set_coarse(1, true));
  f64 most = 0.0;
  for (u32 k = 0; k < 1800; ++k) {
    fine.advance(k_tick_s);
    mixed.advance(k_tick_s);
    if (k % 60 != 59) continue;
    for (u32 x = 0; x < 96; ++x)
      most = std::fmax(most, std::fabs(fine.depth(x, 1) - mixed.depth(x, 1)));
  }
  const f64 bound = k_slope * k_cell / (1.0 - froude2);
  MESSAGE("a uniform reach through a coarse tile: at most " << most * 1e3 << " mm apart, "
                                                            << bound * 1e3 << " mm allowed");
  CHECK(most <= bound);
}

TEST_CASE("water_live: a flux edge over a coarse tile and a fine one feeds each its half") {
  // A flat, frictionless floor 32 cells long and two tiles across, half a metre of water running
  // east at 0.4 m/s: fed over its whole west side, 32 m, and held at its level in the east. The
  // flow is uniform, so each edge's ghost is the cell beside it and passes the flow's own flux, to
  // rounding. A second of it is Q m^3, and each tile's half is its own whether it steps 64 cells of
  // the edge or 32 twice as wide. What it holds: a coarse cell of a flux edge stands for two fine
  // ones, in its width and in every share taken across tiles. A coarse tile handed the whole edge's
  // discharge lets in Q and not Q / 2, and one whose cells count once each lets in too little.
  constexpr f64 k_h = 0.5;
  constexpr f64 k_q = 0.2;
  const f64 whole = k_q * 128.0 * k_cell;
  DomainDesc d = area_of(32, 128, 0);
  d.depth_m.assign(d.bed_m.size(), k_h);
  d.hu_m2s.assign(d.bed_m.size(), k_q);
  d.hv_m2s.assign(d.bed_m.size(), 0.0);
  d.edges.west = water_state::Edge::flux;
  d.edges.east = water_state::Edge::stage;
  d.edge_discharge_m3s[water_live::k_edge_west] = whole;
  d.edge_level_m[water_live::k_edge_east] = k_h;
  for (const u32 coarse_tile : {0u, 1u}) {
    INFO("coarse tile " << coarse_tile);
    TiledArea tiles;
    make(tiles, d);
    REQUIRE(tiles.tile_count() == 2u);
    wake_all(tiles);
    REQUIRE(tiles.set_coarse(coarse_tile, true));
    for (u32 k = 0; k < 60; ++k)
      tiles.advance(k_tick_s);
    REQUIRE(tiles.account().substeps >= 60u);
    // `advance` never clears a side's sum (a tick does), so these are the second's.
    const f64 low = -tiles.lip_out_m3(0, water_live::k_edge_west);
    const f64 high = -tiles.lip_out_m3(1, water_live::k_edge_west);
    MESSAGE("a second's inflow: tile 0 " << low << " m3, tile 1 " << high << " m3 of " << whole);
    CHECK(std::fabs(low - 0.5 * whole) <= 1e-9 * whole);
    CHECK(std::fabs(high - 0.5 * whole) <= 1e-9 * whole);
    // The flow is still uniform: neither tile was fed more than the other.
    f64 off = 0.0;
    for (u32 y = 0; y < 128; ++y)
      for (u32 x = 0; x < 32; ++x)
        off = std::fmax(off, std::fabs(tiles.depth(x, y) - k_h));
    CHECK(off <= 1e-9);
  }
}

TEST_CASE("water_live: a coarse tile on a flux edge takes its part of the declared discharge") {
  // W380 with W195: a tile's part is read from the area's own cells, which a level does not change,
  // so a coarse tile is declared the same part as a fine one. The floor above, 96 cells across in
  // tiles of 64 and 32, its baked momenta 0.9 of what its west side declares: two thirds and one
  // third of the declared discharge, whichever is coarse. The momenta's own sum would be a tenth
  // short. The first cell starts a tenth slow. Its ghost carries the part in at the depth the cell's
  // own outgoing wave gives it, so the face between the two passes the part itself but for the
  // square of the step between them, 0.04 of 2.2 m/s: 3 in 10,000. A thousandth is allowed.
  constexpr f64 k_h = 0.5;
  constexpr f64 k_q = 0.2;
  const f64 whole = k_q * 96.0 * k_cell;
  DomainDesc d = area_of(32, 96, 0);
  d.depth_m.assign(d.bed_m.size(), k_h);
  d.hu_m2s.assign(d.bed_m.size(), 0.9 * k_q);
  d.hv_m2s.assign(d.bed_m.size(), 0.0);
  d.edges.west = water_state::Edge::flux;
  d.edges.east = water_state::Edge::stage;
  d.edge_discharge_m3s[water_live::k_edge_west] = whole;
  d.edge_level_m[water_live::k_edge_east] = k_h;
  const f64 parts[2] = {2.0 / 3.0, 1.0 / 3.0};
  for (const u32 coarse_tile : {0u, 1u}) {
    INFO("coarse tile " << coarse_tile);
    TiledArea tiles;
    make(tiles, d);
    REQUIRE(tiles.tile_count() == 2u);
    REQUIRE(tiles.rect(1).ny == 32u);
    // Each tile's own part: its edge while the other sleeps (W379 hands the awake ones their sum).
    for (u32 t = 0; t < 2; ++t) {
      const f64 declared = tiles.tile_edges(t).discharge_m3s[water_live::k_edge_west];
      CHECK(std::fabs(declared - parts[t] * whole) <= 1e-13 * whole);
    }
    wake_all(tiles);
    REQUIRE(tiles.set_coarse(coarse_tile, true));
    for (u32 k = 0; k < 60; ++k)
      tiles.advance(k_tick_s);
    REQUIRE(tiles.coarse(coarse_tile));
    // The two together: awake, they share the edge by their live depths (W379), which the two cells
    // part a little, so neither's inflow is its baked part to a thousandth.
    const f64 low = -tiles.lip_out_m3(0, water_live::k_edge_west);
    const f64 high = -tiles.lip_out_m3(1, water_live::k_edge_west);
    MESSAGE("a second's inflow: tile 0 " << low << " m3, tile 1 " << high << " m3, of " << whole);
    CHECK(std::fabs(low + high - whole) <= 1e-3 * whole);
  }
}

namespace {

// The case above's floor: 32 cells long, 96 across in tiles of 64 and 32, fed 0.2 m^2/s over its
// west side, 0.5 m deep, its baked momenta 0.9 of what that side declares.
constexpr f64 k_uneven_m3s = 0.2 * 96.0 * k_cell;

DomainDesc uneven_floor() {
  DomainDesc d = area_of(32, 96, 0);
  d.depth_m.assign(d.bed_m.size(), 0.5);
  d.hu_m2s.assign(d.bed_m.size(), 0.9 * 0.2);
  d.hv_m2s.assign(d.bed_m.size(), 0.0);
  d.edges.west = water_state::Edge::flux;
  d.edges.east = water_state::Edge::stage;
  d.edge_discharge_m3s[water_live::k_edge_west] = k_uneven_m3s;
  d.edge_level_m[water_live::k_edge_east] = 0.5;
  return d;
}

f64 handed_west(const TiledArea& tiles, u32 tile) {
  return tiles.tile_edges(tile).discharge_m3s[water_live::k_edge_west];
}

f64 entered_west(const TiledArea& tiles, u32 tile) {
  return -tiles.lip_out_m3(tile, water_live::k_edge_west);
}

// Tile 0's part of the west side by the law itself, h^(5/3) over the area's own cells, which a
// coarse tile's water is laid back on: nothing here knows a tile's level.
f64 low_part_by_depth(const TiledArea& tiles, u32 low_cells, u32 cells) {
  f64 low = 0.0;
  f64 all = 0.0;
  for (u32 y = 0; y < cells; ++y) {
    const f64 k = std::pow(tiles.depth(0, y), 5.0 / 3.0);
    all += k;
    low += y < low_cells ? k : 0.0;
  }
  return low / all;
}

}  // namespace

TEST_CASE("water_live: a coarse tile awake alone on a flux edge takes its own part of it") {
  // W380 with W195, tiles of unequal length. Beside a sleeping tile the awake one is handed its own
  // part, two thirds or one third of the declared discharge, and at twice the cell it is handed the
  // same; a second of it enters within the thousandth the case above derives. Once the other wakes
  // the coarse tile is handed the declared discharge to the bit, for its cells to take a share of.
  const DomainDesc d = uneven_floor();
  const f64 parts[2] = {2.0 / 3.0, 1.0 / 3.0};
  for (const u32 t : {0u, 1u}) {
    INFO("tile " << t << " awake and coarse");
    TiledArea tiles;
    make(tiles, d);
    REQUIRE(tiles.tile_count() == 2u);
    REQUIRE(tiles.rect(0).ny == 64u);
    REQUIRE(tiles.rect(1).ny == 32u);
    tiles.wake(t, TileWake::event);
    REQUIRE(tiles.set_coarse(t, true));
    CHECK(std::fabs(handed_west(tiles, t) - parts[t] * k_uneven_m3s) <= 1e-13 * k_uneven_m3s);
    for (u32 k = 0; k < 60; ++k)
      tiles.advance(k_tick_s);
    REQUIRE(tiles.account().substeps >= 60u);
    REQUIRE(tiles.coarse(t));
    REQUIRE(tiles.awake_count() == 1u);
    const f64 entered = entered_west(tiles, t);
    MESSAGE("a second's inflow: " << entered << " m3 of " << parts[t] * k_uneven_m3s);
    CHECK(std::fabs(entered - parts[t] * k_uneven_m3s) <= 1e-3 * parts[t] * k_uneven_m3s);
    tiles.wake(1 - t, TileWake::event);
    REQUIRE(tiles.coarse(t));
    CHECK(handed_west(tiles, t) == k_uneven_m3s);
    CHECK(handed_west(tiles, 1 - t) == k_uneven_m3s);
  }
}

TEST_CASE("water_live: coarse and fine tiles of unequal length each take their own share") {
  // W379 with W195: the two tiles above awake together, either coarse, both, or neither. The first
  // sub-step's inflow a tile is the all-fine area's to rounding, since the water is level. After it
  // a tile's share is its cells' part of the live conveyance, summed here by the law over the
  // area's own cells before each tick, and a second of it enters within the same thousandth. The
  // two inflows' sum alone does not see a wrong split of the right discharge: 0.7 and 0.3 of it.
  const DomainDesc d = uneven_floor();
  f64 fine[2] = {};
  for (const u32 coarse : {0u, 1u, 2u, 3u}) {  // a bit a coarse tile
    INFO("coarse tiles " << coarse);
    TiledArea tiles;
    make(tiles, d);
    REQUIRE(tiles.tile_count() == 2u);
    REQUIRE(tiles.rect(1).ny == 32u);
    wake_all(tiles);
    for (u32 t = 0; t < 2; ++t) {
      if (((coarse >> t) & 1u) == 0) continue;
      REQUIRE(tiles.set_coarse(t, true));
    }
    f64 share[2] = {};
    for (u32 k = 0; k < 60; ++k) {
      const f64 low = low_part_by_depth(tiles, 64, 96);
      share[0] += low * k_uneven_m3s * k_tick_s;
      share[1] += (1.0 - low) * k_uneven_m3s * k_tick_s;
      tiles.advance(k_tick_s);
      if (k != 0) continue;
      for (u32 t = 0; t < 2; ++t) {
        if (coarse == 0) fine[t] = entered_west(tiles, t);
        CHECK(std::fabs(entered_west(tiles, t) - fine[t]) <= 1e-12 * k_uneven_m3s * k_tick_s);
      }
    }
    REQUIRE(tiles.account().substeps == 60u);  // a sub-step a tick: each share was the step's own
    for (u32 t = 0; t < 2; ++t) {
      const f64 entered = entered_west(tiles, t);
      MESSAGE("tile " << t << ": a second's inflow " << entered << " m3, " << share[t]
                      << " by its depths");
      CHECK(std::fabs(entered - share[t]) <= 1e-3 * share[t]);
    }
  }
}

TEST_CASE("water_live: a dry flux edge is shared by the cells' width whichever tile is coarse") {
  // W379 with W195: with no wet cell along the edge there is no conveyance to share by, and the
  // discharge goes over the edge's cells alike, a coarse one counting for two. Tiles of 64 and 32
  // cells of a dry floor: two thirds and one third of the first tick, whichever is coarse. A ghost
  // on a dry cell stands at a Froude number of 2 (its depth is where 2 sqrt(g h) carries the
  // share), so the face takes its flux and nothing else, and the share enters to rounding. A
  // coarse grid told the count in the area's cells would let in half its part.
  DomainDesc d = area_of(32, 96, 0);
  d.edges.west = water_state::Edge::flux;
  d.edge_discharge_m3s[water_live::k_edge_west] = k_uneven_m3s;
  const f64 parts[2] = {2.0 / 3.0, 1.0 / 3.0};
  for (const u32 coarse : {0u, 1u, 2u, 3u}) {  // a bit a coarse tile
    INFO("coarse tiles " << coarse);
    TiledArea tiles;
    make(tiles, d);
    REQUIRE(tiles.tile_count() == 2u);
    REQUIRE(tiles.rect(1).ny == 32u);
    wake_all(tiles);
    for (u32 t = 0; t < 2; ++t) {
      if (((coarse >> t) & 1u) == 0) continue;
      REQUIRE(tiles.set_coarse(t, true));
    }
    REQUIRE(tiles.volume_m3() == 0.0);
    tiles.advance(k_tick_s);
    REQUIRE(tiles.account().substeps == 1u);  // the one sub-step that starts from a dry edge
    for (u32 t = 0; t < 2; ++t) {
      const f64 entered = entered_west(tiles, t) / (k_uneven_m3s * k_tick_s);
      MESSAGE("tile " << t << " took " << entered << " of the first tick's discharge");
      CHECK(std::fabs(entered - parts[t]) <= 1e-12);
    }
  }
}

TEST_CASE("water_live: a flux edge is shared by the live depths whichever tile is coarse") {
  // W379 with W195: the awake tiles' one sum counts a coarse cell for the two it is wide. The floor
  // above, two tiles of 64 cells, the baked answer 0.5 m deep over both and the live water 0.7 m
  // over the second: by h^(5/3) the first takes 1 / (1 + 1.4^(5/3)) = 0.3634 of the discharge and
  // not the baked half. Each tile is level, so its coarse cells hold what its fine ones do, and the
  // first sub-step's inflow is the all-fine area's to rounding, one tile coarse or both. A coarse
  // cell counted once would leave the sum short, and the edge would bring in more than it declares.
  constexpr f64 k_h = 0.5;
  constexpr f64 k_q = 0.2;
  const f64 whole = k_q * 128.0 * k_cell;
  DomainDesc d = area_of(32, 128, 0);
  d.depth_m.assign(d.bed_m.size(), k_h);
  d.hu_m2s.assign(d.bed_m.size(), k_q);
  d.hv_m2s.assign(d.bed_m.size(), 0.0);
  d.edges.west = water_state::Edge::flux;
  d.edges.east = water_state::Edge::stage;
  d.edge_discharge_m3s[water_live::k_edge_west] = whole;
  d.edge_level_m[water_live::k_edge_east] = k_h;
  const f64 part = 1.0 / (1.0 + std::pow(1.4, 5.0 / 3.0));
  f64 fine[2] = {};
  for (const u32 coarse : {0u, 1u, 2u, 3u}) {  // a bit a coarse tile
    INFO("coarse tiles " << coarse);
    TiledArea tiles;
    make(tiles, d);
    REQUIRE(tiles.tile_count() == 2u);
    wake_all(tiles);
    for (f64& h : tiles.page_depth(1))
      h = 0.7;
    for (u32 t = 0; t < 2; ++t) {
      if (((coarse >> t) & 1u) == 0) continue;
      REQUIRE(tiles.set_coarse(t, true));
    }
    tiles.advance(k_tick_s);
    REQUIRE(tiles.account().substeps == 1u);
    f64 entered[2] = {};
    for (u32 t = 0; t < 2; ++t) {
      entered[t] = -tiles.lip_out_m3(t, water_live::k_edge_west);
      if (coarse == 0) fine[t] = entered[t];
      CHECK(std::fabs(entered[t] - fine[t]) <= 1e-12 * whole * k_tick_s);
    }
    const f64 took = entered[0] / (entered[0] + entered[1]);
    MESSAGE("the first tile took " << took << " of the first tick's inflow, " << part
                                   << " by its depth");
    CHECK(std::fabs(took - part) <= 1e-2);
    // And a second of it is the declared discharge, the two together.
    for (u32 k = 1; k < 60; ++k)
      tiles.advance(k_tick_s);
    const f64 second = -tiles.lip_out_m3(0, water_live::k_edge_west) -
                       tiles.lip_out_m3(1, water_live::k_edge_west);
    CHECK(std::fabs(second - whole) <= 1e-2 * whole);
  }
}

TEST_CASE("water_live: the observers give a tile its level at the tick's start") {
  // Four tiles in a row over still water, woken by an event at the first tick, so that no observer
  // has to hold them. Coarse past 20 m and 4 m more; an observer at x stands 0, 16 - x, 32 - x and
  // 48 - x metres from the four.
  DomainDesc d = area_of(256, 32, 0);
  for (f64& h : d.depth_m)
    h = 0.25;
  TiledArea tiles;
  make(tiles, d, TileRanges{64.0, 4.0, 20.0});
  REQUIRE(tiles.tile_count() == 4u);
  const TileEvent all{0.0, 0.0, 64.0, 8.0};
  u64 tick = 0;
  const auto coarse_after = [&](std::span<const TileObserver> observers) {
    TileTick t;
    t.tick = ++tick;
    t.length_s = k_tick_s;
    t.observers = observers;
    if (tick == 1) t.events = {&all, 1};
    tiles.tick(t);
    u32 mask = 0;
    for (u32 i = 0; i < 4; ++i)
      mask |= tiles.coarse(i) ? 1u << i : 0u;
    return mask;
  };
  const auto stand = [&](f64 x) {
    const TileObserver o{x, 4.0};
    return coarse_after({&o, 1});
  };
  CHECK(coarse_after({}) == 0x0u);  // no observer: nothing says which tile is far
  CHECK(stand(0.0) == 0xcu);        // 0, 16, 32 and 48 m
  CHECK(tiles.account().substeps == 2u);
  CHECK(tiles.account().cell_steps == 4u * 2048u + (2u * 2048u + 2u * 512u));
  CHECK(stand(10.0) == 0xcu);  // tile 2 at 22 m: inside the hysteresis, as it was
  CHECK(stand(13.0) == 0x8u);  // at 19 m: fine
  CHECK(stand(10.0) == 0x8u);  // at 22 m again: as it was
  CHECK(stand(7.0) == 0xcu);   // at 25 m: coarse
  const TileObserver two[2] = {{0.0, 4.0}, {64.0, 4.0}};
  CHECK(coarse_after({two, 2}) == 0x0u);  // each tile by its nearest
  CHECK(tiles.account().coarsened == 3u);
  CHECK(tiles.account().refined == 3u);
  // Still water, a quarter of a metre: the changes of level left every byte of it.
  u32 moved = 0;
  for (u32 y = 0; y < 32; ++y)
    for (u32 x = 0; x < 256; ++x)
      moved += tiles.depth(x, y) != 0.25 || tiles.momentum_x(x, y) != 0.0 ? 1u : 0u;
  CHECK(moved == 0u);
}

TEST_CASE("water_live: a tile cut at an odd cell or asleep and an area with feet stay fine") {
  DomainDesc d = area_of(128, 4, 1);  // tiles of 63, 64 and 1 cells
  TiledArea tiles;
  make(tiles, d);
  REQUIRE(tiles.tile_count() == 3u);
  CHECK_FALSE(tiles.can_coarsen(0));
  CHECK(tiles.can_coarsen(1));
  CHECK_FALSE(tiles.can_coarsen(2));
  CHECK_FALSE(tiles.set_coarse(1, true));  // asleep
  wake_all(tiles);
  CHECK_FALSE(tiles.set_coarse(0, true));
  CHECK(tiles.set_coarse(1, true));
  CHECK(tiles.coarse(1));
  tiles.retire(1, false);
  CHECK_FALSE(tiles.coarse(1));  // a tile wakes fine
  CHECK(tiles.coarse_count() == 0u);
  tiles.wake(1, TileWake::event);
  CHECK(tiles.set_coarse(1, true));
  tiles.accept_feet();
  CHECK_FALSE(tiles.coarse(1));
  CHECK_FALSE(tiles.set_coarse(1, true));
}

TEST_CASE("water_live: with the coarse range at 0 no tile is coarse and no byte moves") {
  // A dam over three tiles with an observer at one end, 40 m from the last: ticked with the ranges'
  // defaults, and beside it the same area told of a coarse range no tile is past, which walks the
  // levels' code every tick and takes none coarse. The bytes are the same cell for cell; that they
  // are also one grid's is tiles_tests.cpp's first case.
  CHECK(TileRanges{}.coarse_m == 0.0);
  CHECK(water_live::tile_ranges().coarse_m == 0.0);
  CHECK(water_live::tile_ranges().wake_m == TileRanges{}.wake_m);
  CHECK(water_live::tile_ranges().hysteresis_m == TileRanges{}.hysteresis_m);
  DomainDesc d = area_of(192, 8, 0);
  d.manning = 0.03;
  for (u32 i = 0; i < d.bed_m.size(); ++i)
    d.depth_m[i] = i % 192 < 40 ? 0.4 : 0.1;
  TiledArea off;
  TiledArea unused;
  make(off, d);
  make(unused, d, TileRanges{64.0, 16.0, 1000.0});
  const TileObserver o{-8.0, 1.0};
  for (u64 k = 1; k <= 120; ++k) {
    TileTick t;
    t.tick = k;
    t.length_s = k_tick_s;
    t.observers = {&o, 1};
    off.tick(t);
    unused.tick(t);
  }
  CHECK(off.awake_count() == 3u);
  CHECK(off.account().coarsened == 0u);
  CHECK(unused.account().coarsened == 0u);
  CHECK(off.account().cell_steps == off.account().substeps * 192u * 8u);
  CHECK(cells_that_differ(off, unused, 192, 8) == 0u);
}

TEST_CASE("water_live: the same ticks take the same tiles coarse and leave the same bytes") {
  // An observer walks along four tiles with a dam loose in them, so levels change while the water
  // moves; the walk again gives the same state, the same account and the same levels. The account
  // closes over the changes, and a tick that changes no level, wake or retirement allocates nothing
  // with a coarse tile awake.
  DomainDesc d = area_of(256, 16, 0);
  d.manning = 0.03;
  for (u32 i = 0; i < d.bed_m.size(); ++i)
    d.depth_m[i] = i % 256 < 100 ? 0.4 : 0.1;
  TiledArea runs[2];
  u64 steady_allocations = 0;
  u64 steady_with_coarse = 0;
  for (TiledArea& tiles : runs) {
    make(tiles, d, TileRanges{64.0, 4.0, 12.0});
    for (u64 k = 1; k <= 360; ++k) {
      const TileObserver o{static_cast<f64>(k) * 64.0 / 360.0, 2.0};
      TileTick t;
      t.tick = k;
      t.length_s = k_tick_s;
      t.observers = {&o, 1};
      const water_live::TileAccount& a = tiles.account();
      const u64 changes = a.wakes + a.retires + a.coarsened + a.refined;
      const u64 before = mem::allocations_on_thread();
      tiles.tick(t);
      const u64 made = mem::allocations_on_thread() - before;
      if (a.wakes + a.retires + a.coarsened + a.refined != changes) continue;
      steady_allocations += made;
      steady_with_coarse += tiles.coarse_count() > 0 ? 1u : 0u;
    }
  }
  const water_live::TileAccount& a = runs[0].account();
  const water_live::TileAccount& b = runs[1].account();
  MESSAGE(a.coarsened << " taken coarse, " << a.refined << " fine again, " << a.cell_steps
                      << " cell steps of " << a.substeps * 256u * 16u << " all fine");
  CHECK(a.coarsened > 2u);
  CHECK(a.refined > 1u);
  CHECK(a.coarsened == b.coarsened);
  CHECK(a.cell_steps == b.cell_steps);
  CHECK(a.cell_steps < a.substeps * 256u * 16u);
  CHECK(cells_that_differ(runs[0], runs[1], 256, 16) == 0u);
  for (u32 i = 0; i < 4; ++i)
    CHECK(runs[0].coarse(i) == runs[1].coarse(i));
  CHECK(steady_with_coarse > 300u);
  CHECK(steady_allocations == 0u);
  const f64 expect = accounted(runs[0]);
  CHECK(std::fabs(runs[0].volume_m3() - expect) <=
        rounding_bound(a.substeps, 360u + a.coarsened + a.refined, 2u * 256u * 16u, expect));
}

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
  d.bed_m.resize(usize{nx} * ny);
  d.depth_m.resize(usize{nx} * ny);
  for (usize i = 0; i < d.bed_m.size(); ++i) {
    d.bed_m[i] = 0.0;
    d.depth_m[i] = 0.0;
  }
  return d;
}

TileTick at(u64 tick) {
  TileTick t;
  t.tick = tick;
  t.length_s = k_tick_s;
  t.world_rate = 1.0;
  return t;
}

}  // namespace

TEST_CASE("water_live: every tile awake steps as one grid over the area, to the bit") {
  // 150 x 90 cells with its corner off the tiles' grid (world cells 30 and -10), so its nine tiles
  // are cut at its edges: a bed with a ramp and a block, a dam's water against the west, rain on a
  // strip across four tiles.
  DomainDesc d = flat_area(150, 90, 30, -10);
  d.source_m_per_s.resize(d.bed_m.size());
  for (u32 y = 0; y < 90; ++y) {
    for (u32 x = 0; x < 150; ++x) {
      const u32 i = y * 150 + x;
      d.bed_m[i] = x > 100 ? (x - 100) * 0.004 : 0.0;
      if (x >= 70 && x < 80 && y >= 30 && y < 50) d.bed_m[i] = 0.3;
      d.depth_m[i] = x < 45 ? 0.4 - d.bed_m[i] : 0.0;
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
  c.cell_m = d.grid.cell_m;
  water_state::Solver one(c);
  Vector<f64> manning(d.bed_m.size(), d.manning);
  for (usize i = 0; i < d.bed_m.size(); ++i)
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
  // The front has crossed the seams at x = 34 and 98 and the rain fell on four tiles.
  CHECK(tiles.depth(120, 20) > 0.0);
  // The account: the tiles hold what was laid and rained, to the rounding; walls pass nothing.
  const water_live::TileAccount& a = tiles.account();
  CHECK(a.retries == 0u);
  CHECK(a.seam_out_m3 == 0.0);
  CHECK(a.edge_out_m3 == 0.0);
  CHECK(a.source_m3 == doctest::Approx(one.ledger().source_m3).epsilon(1e-12));
  const f64 expect = a.woken_m3 + a.source_m3 + a.roundoff_m3;
  CHECK(std::fabs(tiles.volume_m3() - expect) <= 1e-12 * expect);
}

TEST_CASE("water_live: a front that nears a sleeping tile wakes it before it arrives") {
  // Two tiles side by side, dry. The west one is woken by an event at tick 0 and a dam's water put
  // in it; the east one sleeps behind an outflow-only seam (the baked answer is dry there). The
  // front runs at 2 sqrt(g h) = 3.4 m/s, under the 4 m/s the margin is sized for.
  DomainDesc d = flat_area(128, 32, 0, 0);
  TiledArea tiles;
  std::string error;
  REQUIRE_MESSAGE(tiles.create(d, {}, &error), error);
  REQUIRE(tiles.tile_count() == 2u);
  const TileEvent whole_west{0.0, 0.0, 15.9, 8.0};
  u64 woke_east = 0;
  f64 laid = 0.0;
  for (u64 k = 0; k <= 600; ++k) {
    TileTick t = at(k);
    if (k == 0) t.events = {&whole_west, 1};
    if (k == 0) {
      // The event's own boundary, before its first sub-step: the dam is put in the woken tile.
      tiles.tick(TileTick{0, 0.0, 1.0, {}, t.events});
      std::span<f64> h = tiles.page_depth(0);
      for (u32 y = 0; y < 32; ++y)
        for (u32 x = 0; x < 24; ++x)
          h[y * 64 + x] = 0.3;
      laid = tiles.volume_m3();
      continue;
    }
    tiles.tick(t);
    if (woke_east == 0 && tiles.awake(1)) woke_east = k;
  }
  REQUIRE(woke_east > 0u);
  CHECK(tiles.woken_by(1) == TileWake::need);
  // Woken at a check's tick plus the period: the decision is the reduction's, never a frame's.
  CHECK(woke_east % water_live::k_check_ticks == 0u);
  // Nothing crossed into the sleeping tile before it woke: the seam took nothing measurable out
  // (a leak from a late wake is of the front's volume, centimetres over metres).
  MESSAGE("east woke at tick " << woke_east << "; seam out " << tiles.account().seam_out_m3
                               << " m3 of " << laid);
  CHECK(std::fabs(tiles.account().seam_out_m3) <= 1e-6);
  // The water runs on past the seam: no line in sight where it stood.
  CHECK(tiles.depth(100, 16) > 1e-3);
  // A closed basin: what was laid is held, to the rounding.
  CHECK(std::fabs(tiles.volume_m3() - laid) <=
        1e-12 * laid + std::fabs(tiles.account().seam_out_m3) + tiles.account().roundoff_m3);
  CHECK(tiles.account().retires == 0u);
}

TEST_CASE("water_live: a settled tile retires and what it held over the baked answer is counted") {
  // A lake at rest 0.2 m deep over two tiles. The west tile is woken by an event and a mound of
  // 5 cm laid in it; the east one sleeps behind a stage edge at the lake's level. The mound spreads
  // and leaves through the seam or stays; the tile settles within W176's bound (10 mm at 0.2 m) and
  // retires, and the account closes: the mound is what left and what the balance holds.
  DomainDesc d = flat_area(128, 64, 0, 0);
  for (usize i = 0; i < d.depth_m.size(); ++i)
    d.depth_m[i] = 0.2;
  TiledArea tiles;
  std::string error;
  REQUIRE_MESSAGE(tiles.create(d, {}, &error), error);
  REQUIRE(tiles.tile_count() == 2u);
  REQUIRE(tiles.tile_edges(0).edges.east == water_state::Edge::stage);
  const TileEvent west{1.0, 1.0, 2.0, 2.0};
  f64 mound = 0.0;
  tiles.tick(TileTick{0, 0.0, 1.0, {}, {&west, 1}});
  {
    std::span<f64> h = tiles.page_depth(0);
    for (u32 y = 24; y < 40; ++y) {
      for (u32 x = 24; x < 40; ++x) {
        h[y * 64 + x] += 0.05;
        mound += 0.05 * 0.0625;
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
        1e-12 * a.woken_m3);
  // Retired within the bound: the balance is at most the bound over the tiles it was taken from.
  CHECK(std::fabs(a.balance_m3) <= f64(a.retires) * 64.0 * 64.0 * 0.0625 * 0.01);
}

TEST_CASE("water_live: a walker's ring wakes, holds and retires tiles by distance") {
  // The generated stream of W252 (100 m of 0.25 m cells: seven tiles along it, the last 16 cells
  // wide, one across), a walker along its axis at z = 4.25 m: 64 m to wake, 16 m of hysteresis.
  const water_live_test::MixedStream s = water_live_test::make_mixed_stream();
  water_live::DomainWaters waters;
  waters.channels = {&s.channel, 1};
  waters.bodies = {&s.pool, 1};
  waters.drawn = water_live::BakedDrawn{&water_live_test::mixed_stream_drawn, &s};
  const water_live::DomainGround ground{&water_live_test::mixed_stream_ground, &s};
  DomainDesc d;
  std::string error;
  REQUIRE_MESSAGE(water_live::mixed_domain(water_live_test::mixed_stream_area(), waters, ground, d,
                                           nullptr, nullptr, &error),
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
  DomainDesc d;
  std::string error;
  REQUIRE_MESSAGE(water_live::mixed_domain(water_live_test::mixed_stream_area(), waters, ground, d,
                                           nullptr, nullptr, &error),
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
  // A tile in the run, its neighbours asleep: the stream runs in over its west seam (a flux edge
  // of the baked discharge) and out over its east one, subcritical (a stage edge at the baked
  // level there).
  const water_live::TileEdges mid = tiles.tile_edges(2);
  CHECK_FALSE(mid.area_edge[water_live::k_edge_west]);
  CHECK(mid.edges.west == water_state::Edge::flux);
  CHECK(mid.discharge_m3s[water_live::k_edge_west] == doctest::Approx(q).epsilon(1e-9));
  CHECK(mid.edges.east == water_state::Edge::stage);
  CHECK(mid.level_datum_m[water_live::k_edge_east] > 0.0);
  // Its east neighbour awake: that seam is a halo.
  tiles.wake(3, TileWake::event);
  CHECK(tiles.tile_edges(2).halo[water_live::k_edge_east]);
  CHECK(tiles.tile_edges(2).edges.west == water_state::Edge::flux);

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
  CHECK(std::fabs(a.woken_m3 - a.retired_m3 - a.seam_out_m3 - a.edge_out_m3 + a.roundoff_m3) <=
        1e-12 * a.woken_m3);
}

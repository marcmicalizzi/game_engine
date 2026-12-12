// A steady tick of the tiles allocates nothing (roadmap W336;
// docs/experiments/water-tile-bodies.md, "What it costs";
// docs/subsystems/renderer.md, "The frame loop allocates nothing"). No device. W253's check every
// `k_check_ticks` ticks once made three lists of a tile each, so a host stepping the tiles
// allocated in a steady frame; they are made at `create` now and refilled. The count is the calling
// thread's engine allocations (`mem::allocations_on_thread`), which every `Vector`'s storage goes
// through; a tick that wakes or retires a tile may allocate (pages at a first wake, the grids of
// the tile and its awake neighbours made again) and is told apart by the area's own count of wakes
// and retirements, never by a tick number.

#include <core/memory/memory.h>
#include <systems/water_live/tiles.h>

#include <doctest/doctest.h>

#include <span>
#include <string>

using namespace engine;
using water_live::DomainDesc;
using water_live::TiledArea;
using water_live::TileObserver;
using water_live::TileTick;

namespace {

// A lake at rest 0.2 m deep on a flat floor, `nx` x `ny` cells of 0.25 m with its corner at the
// world's origin, walls all round, Manning's n 0.03: a lake at rest stays within W176's bound, so
// every awake tile settles and the checks queue settle decisions that the observers' hold drops.
DomainDesc still_lake(u32 nx, u32 ny) {
  DomainDesc d;
  d.name = "steady";
  d.live = true;
  d.grid.nx = nx;
  d.grid.ny = ny;
  d.grid.cell_m = 0.25f;
  d.grid.origin = WorldPos{0.0, 0.0, 0.0};
  d.manning = 0.03;
  d.bed_m.resize(nx * ny);
  d.depth_m.resize(nx * ny);
  for (u32 i = 0; i < d.bed_m.size(); ++i) {
    d.bed_m[i] = 0.0;
    d.depth_m[i] = 0.2;
  }
  return d;
}

// What a run of ticks allocated, split by whether the tick woke or retired a tile.
struct Counted {
  u64 steady_ticks = 0;
  u64 steady_allocations = 0;
  u64 changing_ticks = 0;
  u64 changing_allocations = 0;
  u64 checks = 0;
  u32 most_pending = 0;  // the decisions waiting after a tick, at most
  std::string first;     // the first steady ticks that allocated, for the message
};

void run_ticks(TiledArea& tiles, u64 from, u64 to, std::span<const TileObserver> observers,
               Counted& out) {
  u32 listed = 0;
  for (u64 k = from; k <= to; ++k) {
    TileTick t;
    t.tick = k;
    t.length_s = 1.0 / 60.0;
    t.world_rate = 1.0;
    t.observers = observers;
    const u64 changes = tiles.account().wakes + tiles.account().retires;
    const u64 before = mem::allocations_on_thread();
    tiles.tick(t);
    const u64 made = mem::allocations_on_thread() - before;
    out.checks += k % water_live::k_check_ticks == 0 ? 1u : 0u;
    out.most_pending = tiles.pending() > out.most_pending ? tiles.pending() : out.most_pending;
    if (tiles.account().wakes + tiles.account().retires != changes) {
      ++out.changing_ticks;
      out.changing_allocations += made;
      continue;
    }
    ++out.steady_ticks;
    out.steady_allocations += made;
    if (made > 0 && listed < 8)
      out.first += (listed++ > 0 ? ", " : "") + std::string("tick ") + std::to_string(k) + ": " +
                   std::to_string(made);
  }
}

}  // namespace

TEST_CASE("water_live: a steady run of tile ticks through several checks allocates nothing") {
  // Two tiles of 64 x 64 cells side by side, as engine-view's look switch runs the fixture's reach:
  // an observer at each tile's centre wakes both at the first tick and holds them. Then 900 ticks,
  // thirty checks, with both awake. The lake stays at rest, so each tile's settled run begins at
  // tick 30 and, a crossing later (16 m at sqrt(g 0.2) = 1.40 m/s: 686 ticks), every check from
  // tick 720 queues a settle decision a tile, which the observers' hold drops when it falls due:
  // the check's three readings and the decisions' list are both exercised, none of those ticks
  // wakes or retires anything, and none may allocate. The first tick woke both and made their
  // pages and grids, so it is counted apart and must have allocated, which shows the count sees
  // this code. Ranges of 4 m and 4 m of hysteresis, so that one observer can later hold one tile
  // and leave the other.
  const DomainDesc d = still_lake(128, 64);
  TiledArea tiles;
  std::string error;
  REQUIRE_MESSAGE(tiles.create(d, water_live::TileRanges{4.0, 4.0}, &error), error);
  REQUIRE(tiles.tile_count() == 2u);
  const TileObserver both[2] = {{8.0, 8.0}, {24.0, 8.0}};
  Counted held;
  run_ticks(tiles, 1, 901, {both, 2}, held);
  MESSAGE("held: " << held.changing_ticks << " ticks woke or retired (" << held.changing_allocations
                   << " allocations), " << held.steady_ticks << " steady ticks through "
                   << held.checks << " checks made " << held.steady_allocations << " allocations"
                   << (held.first.empty() ? std::string() : " (" + held.first + ")"));
  CHECK(tiles.awake_count() == 2u);
  CHECK(tiles.account().wakes == 2u);
  CHECK(tiles.account().retires == 0u);
  CHECK(held.changing_ticks == 1u);
  CHECK(held.changing_allocations > 0u);
  CHECK(held.checks == 30u);
  CHECK(held.most_pending > 0u);  // settle decisions were queued (and dropped by the hold)
  CHECK(held.steady_ticks == 900u);
  CHECK(held.steady_allocations == 0u);

  // The observers become one, 4 m into tile 0: tile 1, 12 m off, is no longer held (4 + 4 m) and
  // retires at the next tick, and tile 0's grid is made again beside a sleeping tile, behind a
  // stage edge at the lake's level. That tick may allocate. Then the lone tile runs on through four
  // more checks, its need looked for along the seam with the sleeping one and its settle decisions
  // still dropped by the hold, and allocates nothing.
  const TileObserver one[1] = {{4.0, 8.0}};
  Counted alone;
  run_ticks(tiles, 902, 1022, {one, 1}, alone);
  MESSAGE("alone: " << alone.changing_ticks << " ticks woke or retired ("
                    << alone.changing_allocations << " allocations), " << alone.steady_ticks
                    << " steady ticks through " << alone.checks << " checks made "
                    << alone.steady_allocations << " allocations"
                    << (alone.first.empty() ? std::string() : " (" + alone.first + ")"));
  CHECK(tiles.awake(0));
  CHECK_FALSE(tiles.awake(1));
  CHECK(tiles.account().retires_unheld == 1u);
  CHECK(alone.changing_ticks == 1u);
  CHECK(alone.checks == 4u);
  CHECK(alone.steady_ticks == 120u);
  CHECK(alone.steady_allocations == 0u);
}

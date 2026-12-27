// The tiles' table without a card (roadmap W253; docs/experiments/water-tiles.md, "The card's
// table"): the rules held to TiledArea's over the same water, a decision that arrives late, a wake
// refused, and what a tick may allocate. The card's cases are device_tiles_tests.cpp.

#include "tile_cases.h"

#include <core/memory/memory.h>
#include <systems/water_live/tile_table.h>
#include <systems/water_live/tiles.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <span>
#include <string>
#include <vector>

using namespace engine;
using water_live::DomainDesc;
using water_live::TileChange;
using water_live::TileChangeKind;
using water_live::TileCheck;
using water_live::TiledArea;
using water_live::TileDue;
using water_live::TileEntry;
using water_live::TileEvent;
using water_live::TilePageGrower;
using water_live::TileReading;
using water_live::TileTable;
using water_live::TileTick;
using water_live_test::reference_page;
using water_live_test::tile_floor;

namespace {

constexpr f64 k_tick = 1.0 / 60.0;

// A check taken out of a table's plan, which the next recording clears, and what it read.
struct Read {
  TileCheck check;
  std::vector<u32> tiles;
  std::vector<TileReading> readings;
};

Read take_check(const TileTable& table, usize c) {
  Read r;
  r.check = table.checks()[c];
  const std::span<const u32> tiles = table.check_tiles().subspan(r.check.first, r.check.count);
  r.tiles.assign(tiles.begin(), tiles.end());
  return r;
}

// Records that say the same of every tile the check read: `flags` beside the mark of a record
// written, and one speed.
void say(Read& r, u32 flags, f32 speed = 1.0f) {
  r.readings.clear();
  for (const u32 tile : r.tiles) {
    TileReading one;
    one.tile = tile;
    one.tick_lo = static_cast<u32>(r.check.tick);
    one.flags = flags | water_live::k_reading_read;
    one.speed_x = speed;
    r.readings.push_back(one);
  }
}

bool fold(TileTable& table, const Read& r) { return table.fold(r.check, r.tiles, r.readings); }

TileDue due(u64 tick, std::span<const TileEvent> events = {}) {
  TileDue d;
  d.tick = tick;
  d.length_s = k_tick;
  d.events = events;
  return d;
}

// The event where `now` says so, and none otherwise.
std::span<const TileEvent> when(bool now, const TileEvent& event) {
  return {&event, now ? usize{1} : usize{0}};
}

// One tick as a recording of its own.
void one_tick(TileTable& table, u64 tick, std::span<const TileEvent> events = {}) {
  table.begin_recording();
  table.decide(due(tick, events));
}

constexpr u32 k_need_west = 1u << water_live::k_edge_west;
constexpr u32 k_need_east = 1u << water_live::k_edge_east;

// The middle tile of a row of three of 64 x 64 cells of 0.25 m, 16 m a side: inside it.
constexpr TileEvent k_middle{20.0, 4.0, 24.0, 8.0};

// The reference's area and tables beside it that read each check `lag` ticks after its own.
struct Beside {
  TileTable table;
  u64 lag = 0;
  std::vector<Read> waiting;
};

void step_beside(const DomainDesc& d, TiledArea& reference, std::vector<Beside>& all, u64 tick,
                 std::span<const TileEvent> events) {
  for (Beside& b : all) {
    while (!b.waiting.empty() && b.waiting.front().check.tick + b.lag <= tick) {
      CHECK(fold(b.table, b.waiting.front()));
      b.waiting.erase(b.waiting.begin());
    }
    one_tick(b.table, tick, events);
  }
  TileTick t;
  t.tick = tick;
  t.length_s = k_tick;
  t.events = events;
  reference.tick(t);
  std::vector<u32> awake;
  for (u32 i = 0; i < reference.tile_count(); ++i) {
    if (reference.awake(i)) awake.push_back(i);
    for (const Beside& b : all)
      REQUIRE_MESSAGE(b.table.awake(i) == reference.awake(i),
                      "tile " << i << " at tick " << tick << ", read " << b.lag << " ticks late");
  }
  if (tick % water_live::k_check_ticks != 0 || awake.empty()) return;
  Read r = take_check(all.front().table, 0);
  REQUIRE(r.tiles == awake);
  for (const u32 i : awake) {
    const std::vector<f32> page = reference_page(d, reference, i);
    TileEntry entry;
    entry.nx = reference.rect(i).nx;
    entry.ny = reference.rect(i).ny;
    entry.awake = 1;
    r.readings.push_back(water_live::read_tile(page, entry, i, tick, r.check.margin));
  }
  for (Beside& b : all) {
    REQUIRE(b.table.checks().size() == 1u);
    b.waiting.push_back(r);
  }
}

std::vector<Beside> beside(const DomainDesc& d) {
  std::vector<Beside> all(4);
  const u64 lags[4] = {1, 8, 29, 30};
  std::string error;
  for (u32 k = 0; k < 4; ++k) {
    all[k].lag = lags[k];
    REQUIRE_MESSAGE(all[k].table.create(d, &error), error);
  }
  return all;
}

void same_counts(const TiledArea& reference, const std::vector<Beside>& all) {
  for (const Beside& b : all) {
    const water_live::TileTableStats& s = b.table.stats();
    CHECK(s.wakes == reference.account().wakes);
    CHECK(s.wakes_by_need ==
          reference.account().wakes_by[static_cast<u32>(water_live::TileWake::need)]);
    CHECK(s.retires == reference.account().retires);
    CHECK(s.late == 0u);
    CHECK(s.checks_refused == 0u);
    CHECK(s.wakes_refused == 0u);
  }
}

}  // namespace

TEST_CASE("water_live: the table's tiles are the reference's") {
  // The rectangles and the margin are two copies of one arithmetic. 150 x 90 cells with the corner
  // off the tiles' grid, on both sides of zero.
  for (const i32 cx : {0, 30, -10}) {
    const DomainDesc d = tile_floor(150, 90, cx, -10, 0.0);
    TiledArea reference;
    TileTable table;
    std::string error;
    REQUIRE_MESSAGE(reference.create(d, {}, &error), error);
    REQUIRE_MESSAGE(table.create(d, &error), error);
    REQUIRE(table.tile_count() == reference.tile_count());
    CHECK(table.tiles_x() == reference.tiles_x());
    for (u32 i = 0; i < table.tile_count(); ++i) {
      const water_live::TileRect a = table.rect(i);
      const water_live::TileRect b = reference.rect(i);
      CHECK(a.x0 == b.x0);
      CHECK(a.y0 == b.y0);
      CHECK(a.nx == b.nx);
      CHECK(a.ny == b.ny);
    }
    for (const f64 rate : {0.0, 0.5, 1.0, 2.0, 20.0})
      CHECK(table.need_margin(rate) == reference.need_margin(rate));
  }
  DomainDesc off = tile_floor(64, 64, 0, 0, 0.0);
  off.grid.origin.x = 0.1;
  TileTable table;
  std::string error;
  CHECK_FALSE(table.create(off, &error));
  CHECK_FALSE(error.empty());
}

TEST_CASE("water_live: a dam's front wakes the table's tile at the reference's tick") {
  // tiles_tests.cpp's dam: two tiles, the west one woken by an event at tick 0 and 0.3 m of water
  // put in 24 of its columns once that tick is done; the front's need wakes the east one. The same
  // checks are read by `read_tile` in single precision and folded 1, 8, 29 and 30 ticks after their
  // own tick: every wake at the reference's tick whichever, which is what the label is for. Single
  // and double precision could part only where a cell stands within 1e-7 or so of the bound at a
  // check and no other cell of the tile decides it.
  const DomainDesc d = tile_floor(128, 32, 0, 0, 0.0);
  TiledArea reference;
  std::string error;
  REQUIRE_MESSAGE(reference.create(d, {}, &error), error);
  std::vector<Beside> all = beside(d);
  const TileEvent west{0.0, 0.0, 15.9, 8.0};
  for (u64 k = 0; k <= 360; ++k) {
    step_beside(d, reference, all, k, when(k == 0, west));
    if (k != 0) continue;
    std::span<f64> h = reference.page_depth(0);
    for (u32 y = 0; y < 32; ++y)
      for (u32 x = 0; x < 24; ++x)
        h[y * 64 + x] = 0.3;
  }
  REQUIRE(reference.awake(1));  // at tick 270 on 2026-12-09 (water-tiles.md)
  CHECK(all.front().table.stats().wakes_by_need == 1u);
  same_counts(reference, all);
}

TEST_CASE("water_live: a settled tile retires from the table at the reference's tick") {
  // tiles_tests.cpp's mound: a lake 0.2 m deep over two tiles, 2 cm over 2 m square laid in the
  // west one. It spreads, stands within the bound and retires a crossing later.
  const DomainDesc d = tile_floor(128, 64, 0, 0, 0.2);
  TiledArea reference;
  std::string error;
  REQUIRE_MESSAGE(reference.create(d, {}, &error), error);
  std::vector<Beside> all = beside(d);
  const TileEvent west{1.0, 1.0, 2.0, 2.0};
  bool retired = false;
  for (u64 k = 0; k <= 3600 && !retired; ++k) {
    step_beside(d, reference, all, k, when(k == 0, west));
    retired = k != 0 && reference.awake_count() == 0;
    if (k != 0) continue;
    std::span<f64> h = reference.page_depth(0);
    for (u32 y = 28; y < 36; ++y)
      for (u32 x = 28; x < 36; ++x)
        h[y * 64 + x] += 0.02;
  }
  REQUIRE(retired);
  same_counts(reference, all);
}

TEST_CASE("water_live: decisions read late are applied in their checks' order, and counted") {
  // Three tiles in a row, the middle one awake. The check at 0 needs the west one and the check at
  // 30 the east one; both are read only before tick 70. The west one was due at 30, 40 ticks late,
  // the east one at 60, 10 late: both wake at 70, the earlier check's first.
  TileTable table;
  std::string error;
  REQUIRE_MESSAGE(table.create(tile_floor(192, 64, 0, 0, 0.0), &error), error);
  std::vector<Read> reads;
  for (u64 k = 0; k < 70; ++k) {
    one_tick(table, k, when(k == 0, k_middle));
    if (!table.checks().empty()) reads.push_back(take_check(table, 0));
  }
  REQUIRE(reads.size() == 3u);  // 0, 30 and 60
  say(reads[0], water_live::k_reading_outside | k_need_west);
  say(reads[1], water_live::k_reading_outside | k_need_east);
  say(reads[2], water_live::k_reading_outside);
  CHECK(fold(table, reads[0]));
  CHECK(fold(table, reads[1]));
  CHECK(table.pending() == 2u);
  CHECK(table.awake_count() == 1u);  // a fold applies nothing: a tick does
  one_tick(table, 70);
  REQUIRE(table.changes().size() == 2u);
  CHECK(table.changes()[0].tile == 0u);
  CHECK(table.changes()[1].tile == 2u);
  for (const TileChange& c : table.changes()) {
    CHECK(c.kind == TileChangeKind::wake);
    CHECK(c.tick_lo == 70u);
  }
  CHECK(table.stats().late == 2u);
  CHECK(table.stats().most_late_ticks == 40u);
  // A check read behind a newer one decides nothing.
  CHECK(fold(table, reads[2]));
  CHECK_FALSE(fold(table, reads[1]));
  CHECK(table.stats().checks_refused == 1u);
  CHECK(table.pending() == 0u);
  // Nor does a record of another tick, or of a tile that slept on the card.
  one_tick(table, 90);
  Read wrong = take_check(table, 0);
  say(wrong, 0);
  wrong.readings[1].tick_lo = 60;
  CHECK_FALSE(fold(table, wrong));
  say(wrong, water_live::k_reading_asleep);
  CHECK_FALSE(fold(table, wrong));
  say(wrong, 0);
  CHECK(fold(table, wrong));
  CHECK(table.stats().checks_refused == 3u);
}

TEST_CASE("water_live: a decision is late when a frame's ticks times its slots and one pass 30") {
  // DeviceTiles' order over the frames: a frame decides its ticks, then reads what its slot's last
  // recording left. The check at tick 0 is read in frame `slots` and meets the ticks of the frame
  // after it, whose first is n (slots + 1): on time to 30, and that many ticks past 30 late.
  struct Pace {
    u32 slots;
    u32 ticks;
    u64 wakes_at;
  };
  for (const Pace p : {Pace{2, 1, 30}, Pace{2, 10, 30}, Pace{2, 11, 33}, Pace{4, 6, 30},
                       Pace{4, 7, 35}}) {
    CAPTURE(p.slots);
    CAPTURE(p.ticks);
    TileTable table;
    std::string error;
    REQUIRE_MESSAGE(table.create(tile_floor(192, 64, 0, 0, 0.0), &error), error);
    std::vector<std::vector<Read>> slots(p.slots);
    u64 tick = 0;
    u64 woke = 0;
    for (u32 frame = 0; tick < 60; ++frame) {
      table.begin_recording();
      for (u32 k = 0; k < p.ticks; ++k, ++tick)
        table.decide(due(tick, when(tick == 0, k_middle)));
      for (const TileChange& c : table.changes())
        if (c.tile == 0) woke = c.tick_lo;
      std::vector<Read>& slot = slots[frame % p.slots];
      for (const Read& r : slot)
        CHECK(fold(table, r));
      slot.clear();
      for (usize c = 0; c < table.checks().size(); ++c) {
        slot.push_back(take_check(table, c));
        say(slot.back(), slot.back().check.tick == 0 ? k_need_west : 0u);
      }
    }
    CHECK(woke == p.wakes_at);
    CHECK(table.stats().late == (p.wakes_at == 30 ? 0u : 1u));
    CHECK(table.stats().most_late_ticks == p.wakes_at - 30);
  }
}

TEST_CASE("water_live: a settle read late is dropped once a later check finds the tile disturbed") {
  // A tile 16 m long at 16 m/s crosses in 60 ticks, so a run begun at 30 settles at 90, due at 120.
  // Both that check and the one at 120 are read before tick 126. Where the later one finds the tile
  // outside the bound the settle goes with its run; where it does not, the tile retires, 6 late.
  for (const bool disturbed : {true, false}) {
    CAPTURE(disturbed);
    TileTable table;
    std::string error;
    REQUIRE_MESSAGE(table.create(tile_floor(64, 64, 0, 0, 0.2), &error), error);
    const TileEvent event{1.0, 1.0, 2.0, 2.0};
    std::vector<Read> reads;
    for (u64 k = 0; k < 126; ++k) {
      one_tick(table, k, when(k == 0, event));
      if (!table.checks().empty()) reads.push_back(take_check(table, 0));
    }
    REQUIRE(reads.size() == 5u);  // 0, 30, 60, 90, 120
    for (Read& r : reads) {
      const bool last = r.check.tick == 120;
      say(r, last && disturbed ? water_live::k_reading_outside : 0u, 16.0f);
      CHECK(fold(table, r));
    }
    one_tick(table, 126);
    CHECK(table.awake(0) == disturbed);
    CHECK(table.stats().retires == (disturbed ? 0u : 1u));
    CHECK(table.stats().late == (disturbed ? 0u : 1u));
    CHECK(table.pending() == 0u);
  }
}

TEST_CASE("water_live: a tile a late settle retired is woken by the need read before it did") {
  // Twenty ticks a frame over two slots, so a frame's checks are met three frames on. Two tiles
  // 16 m long, awake from tick 0, the west one never within the bound; at 32 m/s a crossing is one
  // period, so the east one's run begun at 30 settles at 60, the first tick of its frame: due at
  // 90, met at 120. The check at 90 read the east tile awake and needs it, and is folded once it
  // has retired. It is woken for that need, due at 120, at 140: 20 late. The reference retires it
  // at 90, ahead of that tick's check, and wakes it at 120. Taken for a tile that is awake, it
  // would sleep until the check at 120 is met, at 180, and nothing would have counted it.
  TileTable table;
  std::string error;
  REQUIRE_MESSAGE(table.create(tile_floor(128, 64, 0, 0, 0.2), &error), error);
  const TileEvent both{1.0, 1.0, 31.0, 2.0};
  std::vector<Read> slots[2];
  std::vector<TileChange> east;
  u64 tick = 0;
  for (u32 frame = 0; frame < 10; ++frame) {
    table.begin_recording();
    for (u32 k = 0; k < 20; ++k, ++tick)
      table.decide(due(tick, when(tick == 0, both)));
    for (const TileChange& c : table.changes())
      if (c.tile == 1) east.push_back(c);
    std::vector<Read>& slot = slots[frame % 2];
    for (const Read& r : slot)
      CHECK(fold(table, r));
    slot.clear();
    for (usize c = 0; c < table.checks().size(); ++c) {
      Read r = take_check(table, c);
      say(r, 0, 32.0f);
      r.readings[0].flags |= water_live::k_reading_outside;
      if (r.check.tick >= 90) r.readings[0].flags |= k_need_east;
      slot.push_back(r);
    }
  }
  REQUIRE(east.size() == 3u);
  CHECK(east[0].kind == TileChangeKind::wake);
  CHECK(east[0].tick_lo == 0u);
  CHECK(east[1].kind == TileChangeKind::retire);
  CHECK(east[1].tick_lo == 120u);
  CHECK(east[2].kind == TileChangeKind::wake);
  CHECK(east[2].tick_lo == 140u);
  CHECK(table.stats().wakes_by_need == 1u);
  CHECK(table.stats().late == 2u);
  CHECK(table.stats().most_late_ticks == 30u);
}

TEST_CASE("water_live: a tile that retires and wakes at one tick is one change") {
  // The settle of the case above read in time, due at 120, and an event at 120: the reference
  // retires the tile and wakes it. On the card the two would be two groups of one dispatch over one
  // page, so the tick carries the wake alone.
  TileTable table;
  std::string error;
  REQUIRE_MESSAGE(table.create(tile_floor(64, 64, 0, 0, 0.2), &error), error);
  const TileEvent event{1.0, 1.0, 2.0, 2.0};
  for (u64 k = 0; k <= 120; ++k) {
    one_tick(table, k, when(k == 0 || k == 120, event));
    if (k == 120 || table.checks().empty()) continue;
    Read r = take_check(table, 0);
    say(r, 0, 16.0f);
    CHECK(fold(table, r));
  }
  REQUIRE(table.changes().size() == 1u);
  CHECK(table.changes()[0].kind == TileChangeKind::wake);
  CHECK(table.stats().retires == 1u);
  CHECK(table.stats().wakes == 2u);
  CHECK(table.awake(0));
}

TEST_CASE("water_live: a refused page leaves its tile asleep, asked for once, the others awake") {
  // ADR-0081 decision 12. The west tile's page is refused; an event wakes the west and the middle
  // tile at tick 0, again at tick 1, and the check at 0 needs the west one.
  struct Asked {
    u32 west = 0;
    u32 other = 0;
    static bool grow(void* context, u32 tile) {
      Asked& a = *static_cast<Asked*>(context);
      ++(tile == 0 ? a.west : a.other);
      return tile != 0;
    }
  } asked;
  const TilePageGrower pages{&Asked::grow, &asked};
  TileTable table;
  std::string error;
  REQUIRE_MESSAGE(table.create(tile_floor(192, 64, 0, 0, 0.0), &error), error);
  const TileEvent both{12.0, 4.0, 20.0, 8.0};
  table.decide(due(0, {&both, 1}), pages);
  REQUIRE(table.changes().size() == 1u);  // the tick goes without the refused wake
  CHECK(table.changes()[0].tile == 1u);
  Read r = take_check(table, 0);
  REQUIRE(r.tiles.size() == 1u);
  say(r, k_need_west);
  CHECK(fold(table, r));
  for (u64 k = 1; k <= 31; ++k) {
    table.begin_recording();
    table.decide(due(k, when(k == 1, both)), pages);
  }
  CHECK_FALSE(table.awake(0));
  CHECK(table.awake(1));
  CHECK(asked.west == 1u);
  CHECK(asked.other == 1u);
  CHECK(table.stats().wakes_refused == 1u);
  CHECK(table.stats().wakes == 1u);
}

TEST_CASE("water_live: a recording with more checks than it holds skips the rest, counted") {
  // Ticks with gaps between them, every one a check's: four in one recording, which holds three.
  TileTable table;
  std::string error;
  REQUIRE_MESSAGE(table.create(tile_floor(192, 64, 0, 0, 0.0), &error), error);
  for (u64 k = 0; k < 4; ++k)
    table.decide(due(30 * k, when(k == 0, k_middle)));
  CHECK(table.checks().size() == water_live::k_recording_checks);
  REQUIRE(table.ticks().size() == 4u);
  CHECK(table.ticks()[2].check == 2);
  CHECK(table.ticks()[3].check == -1);
  CHECK(table.stats().checks_skipped == 1u);
}

TEST_CASE("water_live: a check reads a page's needs by side, its bound and its wet cells") {
  // A lake 0.4 m deep: the bound is 5 % of it, 0.02 m. One cell at a time stands off it, in a tile
  // 40 cells by 64, whose east side is its own and not the page's.
  const DomainDesc d = tile_floor(40, 64, 0, 0, 0.4);
  TiledArea reference;
  std::string error;
  REQUIRE_MESSAGE(reference.create(d, {}, &error), error);
  TileEntry entry;
  entry.nx = 40;
  entry.ny = 64;
  entry.awake = 1;
  struct Case {
    u32 x, y;
    f32 depth;
    u32 flags;
  };
  constexpr u32 k_out = water_live::k_reading_outside;
  constexpr u32 k_south = 1u << water_live::k_edge_south;
  constexpr u32 k_north = 1u << water_live::k_edge_north;
  const Case cases[] = {
      {20, 30, 0.40f, 0u},                       // at rest
      {20, 30, 0.415f, 0u},                      // over, within the bound
      {20, 30, 0.43f, k_out},                    // over the bound, 16 cells from no side
      {15, 30, 0.43f, k_out | k_need_west},      // the last column of the west margin
      {16, 30, 0.43f, k_out},                    // the first past it
      {24, 30, 0.43f, k_out | k_need_east},      // 40 - 1 - 24 = 15
      {23, 30, 0.43f, k_out},                    // 16
      {3, 2, 0.43f, k_out | k_need_west | k_south},
      {30, 60, 0.43f, k_out | k_need_east | k_north},
      {3, 2, 0.37f, k_out},                      // under the bound: no need
      {3, 2, 0.0f, k_out},                       // dry where the baked answer is wet
  };
  for (const Case& c : cases) {
    CAPTURE(c.x);
    CAPTURE(c.y);
    CAPTURE(c.depth);
    std::vector<f32> page = reference_page(d, reference, 0);
    page[c.y * water_live::k_tile_cells + c.x] = c.depth;
    const TileReading r = water_live::read_tile(page, entry, 0, (u64{3} << 32) | 90u, 16);
    CHECK(r.flags == (c.flags | water_live::k_reading_read));
    CHECK(r.wet_cells == 40u * 64u);
    CHECK(r.tick_lo == 90u);
    CHECK(r.tick_hi == 3u);
    // sqrt(9.81 x 0.4) = 1.98091 m/s, or the deeper cell's: the last Newton step, the products
    // round it and the two inputs' own rounding are eight of at most 6e-8, under 5e-7 of it.
    const f64 deepest = std::max(0.4, static_cast<f64>(c.depth));
    CHECK(static_cast<f64>(r.speed_x) == doctest::Approx(std::sqrt(9.81 * deepest)).epsilon(1e-6));
    CHECK(r.speed_x == r.speed_y);
  }
  entry.awake = 0;
  const std::vector<f32> page = reference_page(d, reference, 0);
  const TileReading asleep = water_live::read_tile(page, entry, 0, 90, 16);
  CHECK(asleep.flags == (water_live::k_reading_read | water_live::k_reading_asleep));
}

TEST_CASE("water_live: a steady run of the table's ticks and checks allocates nothing") {
  // Nine hundred ticks in recordings of four with the middle tile awake and never settling, each
  // check read: the plan's lists and the checks' marks are made at `create`.
  TileTable table;
  std::string error;
  REQUIRE_MESSAGE(table.create(tile_floor(192, 64, 0, 0, 0.0), &error), error);
  one_tick(table, 1, {&k_middle, 1});
  std::vector<TileReading> readings(1);
  readings[0].tile = 1;
  readings[0].flags = water_live::k_reading_read | water_live::k_reading_outside;
  u64 made = 0;
  u64 checks = 0;
  for (u64 k = 2; k < 902; k += 4) {
    const u64 before = mem::allocations_on_thread();
    table.begin_recording();
    for (u64 t = k; t < k + 4; ++t)
      table.decide(due(t));
    for (const TileCheck& c : table.checks()) {
      readings[0].tick_lo = static_cast<u32>(c.tick);
      checks += table.fold(c, table.check_tiles(), readings) ? 1u : 0u;
    }
    made += mem::allocations_on_thread() - before;
  }
  CHECK(checks == 30u);
  CHECK(table.awake_count() == 1u);
  CHECK(made == 0u);
}

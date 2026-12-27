// The tiles' table on the card (roadmap W253; docs/experiments/water-tiles.md, "The card's table"):
// a wake laid at its tick, a check's record held to `read_tile` to the bit, the wakes of a dam held
// to the reference's ticks, a recording that was lost, a page refused, and a steady frame's
// allocations. The table's own rules need no card: tile_table_tests.cpp.
//
// Nothing here steps on the card. Where a case needs moving water it copies the reference's state
// into the pages at each tick, in the place the step will have.

#include "tile_cases.h"
#include "water_live_test_device.h"

#include <core/memory/memory.h>
#include <domain/gfx/commands.h>
#include <domain/gfx/device.h>
#include <domain/gfx/render_graph.h>
#include <domain/gfx/resources.h>
#include <systems/water_live/device_tiles.h>
#include <systems/water_live/tiles.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <bit>
#include <span>
#include <string>
#include <utility>
#include <vector>

using namespace engine;
using water_live::DeviceTiles;
using water_live::DeviceTilesOptions;
using water_live::DomainDesc;
using water_live::TiledArea;
using water_live::TileDue;
using water_live::TileEntry;
using water_live::TileEvent;
using water_live::TileReading;
using water_live::TilesImports;
using water_live::TilesStep;
using water_live::TileTick;
using water_live::TileTickPlan;
using water_live_test::open_device;
using water_live_test::tile_floor;

namespace {

constexpr u32 k_cells = water_live::k_page_plane;
constexpr usize k_floats = water_live::k_tile_page_bytes / sizeof(f32);

TileDue due(u64 tick, std::span<const TileEvent> events = {}) {
  TileDue d;
  d.tick = tick;
  d.length_s = 1.0 / 60.0;
  d.events = events;
  return d;
}

// Records what `prepare` decided, submits it, waits and commits it.
void frame(const gfx::Device& device, gfx::RenderGraph& graph, DeviceTiles& tiles, u32 slot,
           const TilesStep& step = {}) {
  std::string error;
  graph.reset();
  REQUIRE_MESSAGE(tiles.record(graph, slot, step, &error), error);
  REQUIRE_MESSAGE(graph.compile(&error), error);
  REQUIRE_MESSAGE(
      gfx::submit_immediate(device, [&](gfx::CommandList c) { graph.execute(c); }, &error), error);
  tiles.commit(slot);
}

std::vector<f32> page_of(const DeviceTiles& tiles, u32 tile) {
  std::vector<f32> page(k_floats);
  std::string error;
  REQUIRE_MESSAGE(tiles.read_page(tile, page, &error), error);
  return page;
}

TileEntry entry_of(const DeviceTiles& tiles, u32 tile) {
  TileEntry entry;
  std::string error;
  REQUIRE_MESSAGE(tiles.read_entry(tile, entry, &error), error);
  return entry;
}

// Values of `a` and `b` that are not the same bits, over `n` floats from each offset.
u32 differ(std::span<const f32> a, usize at_a, std::span<const f32> b, usize at_b, usize n) {
  u32 off = 0;
  for (usize i = 0; i < n; ++i)
    off += std::bit_cast<u32>(a[at_a + i]) != std::bit_cast<u32>(b[at_b + i]) ? 1u : 0u;
  return off;
}

// Water that is different in every cell, some of them dry, running both ways: a hash of the cell
// into a few depths and momenta.
u32 cell_hash(u32 i) {
  u32 h = i * 2654435761u;
  h ^= h >> 15;
  return h;
}

DomainDesc uneven(u32 nx, u32 ny, i32 cx, i32 cz) {
  DomainDesc d = tile_floor(nx, ny, cx, cz, 0.0);
  d.hu_m2s.assign(nx * ny, 0.0);
  d.hv_m2s.assign(nx * ny, 0.0);
  d.source_m_per_s.assign(nx * ny, 0.0);
  for (u32 i = 0; i < nx * ny; ++i) {
    const u32 h = cell_hash(i);
    d.bed_m[i] = 0.01 * (h % 17);
    d.depth_m[i] = 0.05 * ((h >> 5) % 9);
    d.source_m_per_s[i] = 1e-5 * ((h >> 9) % 3);
    if (d.depth_m[i] == 0.0) continue;
    d.hu_m2s[i] = 0.02 * (static_cast<f64>((h >> 12) % 7) - 3.0);
    d.hv_m2s[i] = 0.03 * (static_cast<f64>((h >> 16) % 5) - 2.0);
  }
  return d;
}

// Copies planes into the pages of the tiles named, at one tick.
struct Poured {
  u64 tick = 0;
  std::vector<u32> tiles;
  std::vector<std::vector<f32>> planes;  // depth and momenta, three planes a tile

  static void record(void* context, gfx::RenderGraph& graph, const TilesImports& imports,
                     const TileTickPlan& plan) {
    const Poured& p = *static_cast<const Poured*>(context);
    if (plan.tick != p.tick) return;
    for (usize k = 0; k < p.tiles.size(); ++k) {
      const gfx::RgBuffer page = imports.pages[p.tiles[k]];
      if (!page.valid()) continue;  // asleep: the case finds nothing poured
      const f32* from = p.planes[k].data();
      graph.add_pass(
          "test.pour", gfx::PassKind::Transfer,
          [&](gfx::PassBuilder& b) { b.write(page, gfx::Access::TransferWrite); },
          [page, from](gfx::CommandList commands, gfx::RenderGraph& g) {
            commands.update_buffer(g.buffer(page).buffer, 0, 3 * u64{k_cells} * sizeof(f32), from);
          });
    }
  }
};

}  // namespace

TEST_CASE("water_live: a tile's wake lays its baked answer on the card at its tick") {
  // 150 x 90 cells with the corner off the tiles' grid (nine tiles, tile 0 of 34 x 10 cells and
  // tile 4 a whole one). An event at tick 6 of four in the recording touches tiles 0 and 1. Each
  // page then holds the domain's planes in single precision to the bit, its state the baked answer
  // and its remainder zero, and the table says which tick; no other tile has a page or an entry.
  gfx::Device device;
  if (!open_device(device)) return;
  const DomainDesc d = uneven(150, 90, 30, -10);
  DeviceTiles tiles;
  std::string error;
  REQUIRE_MESSAGE(tiles.create(device, d, DeviceTilesOptions{}, &error), error);
  REQUIRE(tiles.table().tile_count() == 9u);
  // Tile 0 ends at x = 34 cells, 8.5 m from the corner at (7.5, -2.5) m.
  const TileEvent event{15.0, -2.0, 17.0, -1.0};
  const TileDue ticks[4] = {due(5), due(6, {&event, 1}), due(7), due(8)};
  CHECK(tiles.prepare(ticks) == 4u);
  CHECK(tiles.pages_made() == 2u);  // made in prepare, not in the recording
  gfx::RenderGraph graph(device);
  frame(device, graph, tiles, 0);
  for (u32 tile = 0; tile < 9; ++tile) {
    CAPTURE(tile);
    const TileEntry entry = entry_of(tiles, tile);
    if (tile > 1) {
      CHECK(entry.page == 0u);
      CHECK(entry.awake == 0u);
      continue;
    }
    const water_live::TileRect r = tiles.table().rect(tile);
    CHECK(entry.page == tiles.page_buffer(tile).address);
    CHECK(entry.nx == r.nx);
    CHECK(entry.ny == r.ny);
    CHECK(entry.awake == 1u);
    CHECK(entry.copy == 0u);
    CHECK(entry.tick_lo == 6u);
    const std::vector<f32> page = page_of(tiles, tile);
    std::vector<f32> want(k_floats, 0.0f);
    const std::span<f32> laid(want);
    water_live::lay_tile_inputs(d, r, laid.subspan(water_live::k_page_bed, 3 * k_cells),
                                laid.subspan(water_live::k_page_baked, 3 * k_cells));
    CHECK(differ(page, water_live::k_page_bed, want, water_live::k_page_bed, 3 * k_cells) == 0u);
    CHECK(differ(page, water_live::k_page_baked, want, water_live::k_page_baked, 3 * k_cells) ==
          0u);
    CHECK(differ(page, 0, want, water_live::k_page_baked, 3 * k_cells) == 0u);
    CHECK(differ(page, 3 * k_cells, want, 3 * k_cells, k_cells) == 0u);  // the remainder: zero
  }
}

TEST_CASE("water_live: a check's record on the card is read_tile's to the bit") {
  // Water over, under and within the bound, cells dry that were wet and wet that were dry, in a
  // partial tile and a whole one. The check at tick 30 reads what is poured in at tick 30, after
  // that tick's apply. Every operation of the reduction is an add, a subtract, a multiply or a
  // comparison with contraction off, and nothing in a record depends on the order of the cells, so
  // the two agree in every bit and the case asks for it.
  gfx::Device device;
  if (!open_device(device)) return;
  const DomainDesc d = uneven(150, 90, 30, -10);
  DeviceTiles tiles;
  std::string error;
  REQUIRE_MESSAGE(tiles.create(device, d, DeviceTilesOptions{}, &error), error);
  const TileEvent all{-100.0, -100.0, 100.0, 100.0};
  Poured poured;
  poured.tick = 30;
  poured.tiles = {0, 4};
  for (const u32 tile : poured.tiles) {
    std::vector<f32> inputs(6 * k_cells);
    water_live::lay_tile_inputs(d, tiles.table().rect(tile),
                                std::span<f32>(inputs).first(3 * k_cells),
                                std::span<f32>(inputs).last(3 * k_cells));
    std::vector<f32> planes(inputs.begin() + 3 * k_cells, inputs.end());
    for (u32 i = 0; i < k_cells; ++i) {
      const u32 h = cell_hash(i + tile * k_cells);
      planes[i] = std::max(0.0f, planes[i] + 0.006f * (static_cast<f32>(h % 9) - 4.0f));
      planes[k_cells + i] += 0.01f * static_cast<f32>((h >> 6) % 5);
    }
    poured.planes.push_back(std::move(planes));
  }
  gfx::RenderGraph graph(device);
  const TileDue first[1] = {due(1, {&all, 1})};
  REQUIRE(tiles.prepare(first) == 1u);
  frame(device, graph, tiles, 0);
  const TileDue second[2] = {due(29), due(30)};
  REQUIRE(tiles.prepare(second) == 2u);
  frame(device, graph, tiles, 1, TilesStep{&Poured::record, &poured});
  CHECK(tiles.table().stats().checks_read == 0u);  // read when its slot comes round, or here
  tiles.finish();
  CHECK(tiles.table().stats().checks_read == 1u);
  CHECK(tiles.table().stats().checks_refused == 0u);
  REQUIRE(tiles.last_readings().size() == 9u);
  u32 flagged = 0;
  for (u32 tile = 0; tile < 9; ++tile) {
    CAPTURE(tile);
    const TileReading got = tiles.last_readings()[tile];
    const TileReading want = water_live::read_tile(page_of(tiles, tile), entry_of(tiles, tile),
                                                   tile, 30, tiles.table().need_margin(1.0));
    CHECK(got.tile == want.tile);
    CHECK(got.tick_lo == want.tick_lo);
    CHECK(got.tick_hi == want.tick_hi);
    CHECK(got.flags == want.flags);
    CHECK(got.wet_cells == want.wet_cells);
    CHECK(std::bit_cast<u32>(got.speed_x) == std::bit_cast<u32>(want.speed_x));
    CHECK(std::bit_cast<u32>(got.speed_y) == std::bit_cast<u32>(want.speed_y));
    CHECK(std::bit_cast<u32>(got.most_over_m) == std::bit_cast<u32>(want.most_over_m));
    CHECK(got.wet_cells > 0u);
    flagged += (got.flags & water_live::k_reading_outside) != 0 ? 1u : 0u;
  }
  CHECK(flagged == 2u);  // the two poured into; the others hold the baked answer they were laid
}

namespace {

// The reference's area stepped at each tick of a recording, its awake tiles copied into the card's
// pages. The planes are kept until the recording has run.
struct Followed {
  TiledArea reference;
  TileEvent event;
  std::vector<std::vector<f32>> planes;
  usize used = 0;
  u64 east_woke = 0;

  static void record(void* context, gfx::RenderGraph& graph, const TilesImports& imports,
                     const TileTickPlan& plan) {
    Followed& f = *static_cast<Followed*>(context);
    TileTick t;
    t.tick = plan.tick;
    t.length_s = plan.length_s;
    if (plan.tick == 0) t.events = {&f.event, 1};
    f.reference.tick(t);
    if (f.east_woke == 0 && f.reference.awake(1)) f.east_woke = plan.tick;
    for (u32 tile = 0; tile < f.reference.tile_count(); ++tile) {
      // Awake there and not here: the wakes have parted, which the case reports.
      if (!f.reference.awake(tile) || !imports.pages[tile].valid()) continue;
      if (f.used == f.planes.size()) f.planes.emplace_back();
      std::vector<f32>& copied = f.planes[f.used++];
      copied.assign(3 * k_cells, 0.0f);
      water_live_test::lay_live(f.reference, tile, copied);
      const f32* from = copied.data();
      const gfx::RgBuffer page = imports.pages[tile];
      graph.add_pass(
          "test.follow", gfx::PassKind::Transfer,
          [&](gfx::PassBuilder& b) { b.write(page, gfx::Access::TransferWrite); },
          [page, from](gfx::CommandList commands, gfx::RenderGraph& g) {
            commands.update_buffer(g.buffer(page).buffer, 0, 3 * u64{k_cells} * sizeof(f32), from);
          });
    }
    // The dam is put in after tick 0's own check, as tiles_tests.cpp puts it.
    if (plan.tick != 0) return;
    std::span<f64> h = f.reference.page_depth(0);
    for (u32 y = 0; y < 32; ++y)
      for (u32 x = 0; x < 24; ++x)
        h[y * 64 + x] = 0.3;
  }
};

}  // namespace

TEST_CASE("water_live: the card's checks wake a dam's next tile at the reference's tick") {
  // tiles_tests.cpp's dam, the reference stepping beside and its state copied to the card at every
  // tick. The card reads it, the read-back comes a slot late, and the east tile wakes at the
  // reference's tick at one, four and ten ticks a frame over two slots, the last the most that is
  // never late (tile_table_tests.cpp holds the pace); at twelve it wakes six ticks later, and is
  // counted. (Eleven a frame can be late too, by three at most, but not on this dam: its check at
  // 240 is the tenth of a frame's ticks there, and is met before 270.)
  gfx::Device device;
  if (!open_device(device)) return;
  const DomainDesc d = tile_floor(128, 32, 0, 0, 0.0);
  for (const u32 ticks : {1u, 4u, 10u, 12u}) {
    CAPTURE(ticks);
    Followed f;
    f.event = {0.0, 0.0, 15.9, 8.0};
    DeviceTiles tiles;
    std::string error;
    REQUIRE_MESSAGE(f.reference.create(d, {}, &error), error);
    REQUIRE_MESSAGE(tiles.create(device, d, DeviceTilesOptions{}, &error), error);
    gfx::RenderGraph graph(device);
    u64 tick = 0;
    for (u32 k = 0; tick < 400 && !tiles.table().awake(1); ++k) {
      std::vector<TileDue> owed;
      for (u32 i = 0; i < ticks; ++i, ++tick)
        owed.push_back(due(tick, {&f.event, tick == 0 ? usize{1} : usize{0}}));
      REQUIRE(tiles.prepare(owed) == ticks);
      f.used = 0;
      frame(device, graph, tiles, k % 2, TilesStep{&Followed::record, &f});
    }
    REQUIRE(f.east_woke != 0u);
    REQUIRE(tiles.table().awake(1));
    const u64 woke = entry_of(tiles, 1).tick_lo;
    MESSAGE(ticks << " ticks a frame: the reference woke at " << f.east_woke << ", the card at "
                  << woke << ", " << tiles.table().stats().late << " late");
    CHECK(tiles.table().stats().checks_refused == 0u);
    if (ticks <= 10) {
      CHECK(woke == f.east_woke);
      CHECK(tiles.table().stats().late == 0u);
    } else {
      // At twelve a frame a check at tick T of a frame's ticks T - j to T - j + 11 is met by the
      // frame three on, whose first tick is T - j + 36: late, by 6 - j, for a j under 6. The dam's
      // check is at 240 and its j is 0: met at 276, 6 late, the one decision that is.
      const u64 check = f.east_woke - water_live::k_check_ticks;
      CHECK(check % 12 == 0u);
      CHECK(woke == check - check % 12 + 36);
      CHECK(tiles.table().stats().late == 1u);
      CHECK(tiles.table().stats().most_late_ticks == 6u);
    }
  }
}

TEST_CASE("water_live: a recording of the tiles that was lost is recorded again") {
  // The wake's tick is decided once: recorded and never submitted, it is not committed, `prepare`
  // takes no other tick, and the next recording carries it with the page's inputs again.
  gfx::Device device;
  if (!open_device(device)) return;
  const DomainDesc d = uneven(64, 64, 0, 0);
  DeviceTiles tiles;
  std::string error;
  REQUIRE_MESSAGE(tiles.create(device, d, DeviceTilesOptions{}, &error), error);
  const TileEvent event{1.0, 1.0, 2.0, 2.0};
  const TileDue ticks[1] = {due(30, {&event, 1})};
  REQUIRE(tiles.prepare(ticks) == 1u);
  gfx::RenderGraph graph(device);
  REQUIRE_MESSAGE(tiles.record(graph, 0, TilesStep{}, &error), error);
  const TileDue next[1] = {due(31)};
  CHECK(tiles.prepare(next) == 0u);
  tiles.finish();
  CHECK(tiles.table().stats().checks_read == 0u);  // nothing was committed: nothing is read
  frame(device, graph, tiles, 1);
  CHECK(tiles.prepare(next) == 1u);
  tiles.finish();
  CHECK(tiles.table().stats().checks_read == 1u);
  CHECK(tiles.table().stats().wakes == 1u);
  CHECK(tiles.pages_made() == 1u);
  CHECK(entry_of(tiles, 0).tick_lo == 30u);
  const std::vector<f32> page = page_of(tiles, 0);
  CHECK(differ(page, 0, page, water_live::k_page_baked, 3 * k_cells) == 0u);
  CHECK(static_cast<f64>(page[water_live::k_page_baked + 1]) ==
        doctest::Approx(d.depth_m[1]).epsilon(1e-6));
}

TEST_CASE("water_live: a page past the budget is refused and its tile sleeps") {
  // Room for one page of two: an event over both tiles wakes the first, and the recording runs.
  gfx::Device device;
  if (!open_device(device)) return;
  DeviceTiles tiles;
  std::string error;
  DeviceTilesOptions options;
  options.page_budget_bytes = 2 * water_live::k_tile_page_bytes - 1;
  REQUIRE_MESSAGE(tiles.create(device, tile_floor(128, 64, 0, 0, 0.2), options, &error), error);
  const TileEvent both{1.0, 1.0, 31.0, 2.0};
  const TileDue ticks[2] = {due(1, {&both, 1}), due(2, {&both, 1})};
  REQUIRE(tiles.prepare(ticks) == 2u);
  gfx::RenderGraph graph(device);
  frame(device, graph, tiles, 0);
  CHECK(tiles.table().awake(0));
  CHECK_FALSE(tiles.table().awake(1));
  CHECK(tiles.table().stats().wakes_refused == 1u);
  CHECK(tiles.pages_made() == 1u);
  CHECK(entry_of(tiles, 0).awake == 1u);
  CHECK(entry_of(tiles, 1).awake == 0u);
}

TEST_CASE("water_live: a steady frame of the tiles allocates nothing and makes no buffer") {
  // ADR-0081 decision 11. Two tiles of a lake at rest awake, four ticks a frame over two slots,
  // through checks: once both slots have held one and the graph's own lists have grown, prepare,
  // record and commit make no engine allocation and no device buffer. The run is shorter than the
  // 686 ticks a crossing takes, so nothing settles.
  gfx::Device device;
  if (!open_device(device)) return;
  DeviceTiles tiles;
  std::string error;
  REQUIRE_MESSAGE(tiles.create(device, tile_floor(128, 64, 0, 0, 0.2), DeviceTilesOptions{},
                               &error),
                  error);
  const TileEvent both{1.0, 1.0, 31.0, 2.0};
  gfx::RenderGraph graph(device);
  u64 made = 0;
  u64 buffers = 0;
  for (u32 k = 0; k < 100; ++k) {
    TileDue ticks[4];
    for (u32 i = 0; i < 4; ++i)
      ticks[i] = due(4 * k + i, {&both, k == 0 && i == 0 ? usize{1} : usize{0}});
    const u64 allocations = mem::allocations_on_thread();
    const u64 buffers_before = gfx::buffers_created_on_thread();
    const u32 taken = tiles.prepare(ticks);
    graph.reset();
    const bool ok = tiles.record(graph, k % 2, TilesStep{}, &error);
    const u64 recorded = mem::allocations_on_thread() - allocations;
    const u64 made_buffers = gfx::buffers_created_on_thread() - buffers_before;
    REQUIRE(taken == 4u);
    REQUIRE_MESSAGE(ok, error);
    REQUIRE(graph.compile(&error));
    REQUIRE(gfx::submit_immediate(device, [&](gfx::CommandList c) { graph.execute(c); }, &error));
    const u64 before_commit = mem::allocations_on_thread();
    tiles.commit(k % 2);
    if (k < 40) continue;
    made += recorded + (mem::allocations_on_thread() - before_commit);
    buffers += made_buffers;
  }
  // The checks are 0 to 390 by thirties, fourteen; the last is in frame 97, whose slot comes round
  // in frame 99, the run's last.
  CHECK(tiles.table().stats().checks_read == 14u);
  CHECK(tiles.table().awake_count() == 2u);
  CHECK(made == 0u);
  CHECK(buffers == 0u);
}

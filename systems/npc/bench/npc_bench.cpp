// Micro-benchmarks for the npc capability (docs/plan/11-performance-principles.md §11.8,
// docs/experiments/e38-scheduled-npcs.md): what a resident costs where 05 §5.6's table puts a cost
// — a tick with 10^3..10^5 held at LOD2 (transitions only), the same with an observer in their
// midst (the LOD1 band moving its trips and the tier pass every sixth tick), one transition off the
// wheel, the summary of a game week, the first materialization, and the generator. And three costs
// that are not this capability's but that 10^5 residents put in front of it, so E38 can be re-taken
// with one command: the write-back's scan of every watched entity, one tile's activation and let-go
// (in a world holding that tile alone, and in one holding every other), and a 10^5-resident
// document's load.
#include "npc_bench_world.h"

#include <domain/doc/document.h>
#include <domain/doc/document_store.h>
#include <domain/ecs/materialize.h>
#include <domain/ecs/scheduled_tick.h>
#include <domain/ecs/sim_world.h>
#include <domain/sim/materialize.h>
#include <foundation/bench/bench.h>
#include <foundation/io/vfs.h>
#include <systems/npc/generator.h>
#include <systems/npc/npc.h>
#include <systems/npc/routine.h>

#include <test_temp_dir.h>

#include <memory>
#include <string>

using namespace engine;
using namespace engine::npc;
using namespace engine::npc::bench_fixture;

// One fixed step with every resident held at LOD2: the wheel pumped, whatever transitions fall in
// the step, the two systems' early outs. Items are residents, so the rate column is ns a resident a
// tick.
ENGINE_BENCH_ARGS(npc_tick, "npc.tick", 1000, 10000, 100000) {
  const u32 residents = population(state);
  World world(residents);
  world.driver.materialize(world.document);
  while (state.keep_running()) {
    world.tick->step();
    bench::keep(world.npc.stats().transitions);
  }
  state.set_items(residents);
}

// The same with one observer at the centre: the LOD0-1 band's trips move every tick and the tier
// pass runs every sixth (npc.lod.every_ticks) over every held resident.
ENGINE_BENCH_ARGS(npc_tick_observed, "npc.tick.observed", 1000, 10000, 100000) {
  const u32 residents = population(state);
  World world(residents);
  sim::ObserverSet observers;
  observers.add(WorldPos{}, 1.0f);
  world.npc.set_observers(&observers);
  world.driver.materialize(world.document);
  // Let the rate limits settle the tiers before timing.
  for (u32 i = 0; i < 6 * 400; ++i)
    world.tick->step();
  while (state.keep_running()) {
    world.tick->step();
    bench::keep(world.npc.stats().moved);
  }
  u32 counts[4] = {};
  world.npc.tier_counts(counts);
  bench::keep(counts[1]);
  state.set_items(residents);
}

// One transition: a game day of 10^4 residents executed off the wheel under a budget that never
// trips, per event delivered — the closed form, the components written, the next timer armed.
ENGINE_BENCH_ARGS(npc_transition, "npc.transition", 10000) {
  const u32 residents = population(state);
  World world(residents);
  world.driver.materialize(world.document);
  u64 delivered = 0;
  i64 at = k_morning;
  while (state.keep_running()) {
    at += k_day_us;
    const sim::FastForwardResult r = world.npc.fast_forward(GameTime{at}, u64{1} << 40);
    delivered = r.delivered;
    bench::keep(delivered);
  }
  state.set_items(delivered);
}

// The same with an override to come on every resident (npc.md, "An override"), a hundred years on:
// every closed form looks its resident up and finds one, and no transition is the override's. The
// row above is what a world with no override pays.
ENGINE_BENCH_ARGS(npc_transition_overridden, "npc.transition.overridden", 10000) {
  const u32 residents = population(state);
  World world(residents);
  world.driver.materialize(world.document);
  RoutineOverride later;
  later.from_us = 36'500 * k_day_us;  // inside `k_until_cleared`, which is 285 years
  later.until_us = later.from_us + k_day_us;
  for (u32 i = 0; i < residents; ++i)
    (void)world.npc.set_override(resident_id(1, i), later);
  u64 delivered = 0;
  i64 at = k_morning;
  while (state.keep_running()) {
    at += k_day_us;
    const sim::FastForwardResult r = world.npc.fast_forward(GameTime{at}, u64{1} << 40);
    delivered = r.delivered;
    bench::keep(delivered);
  }
  state.set_items(delivered);
}

// The summary of a game week over every held resident; items are residents.
ENGINE_BENCH_ARGS(npc_summarize, "npc.summarize", 1000, 10000, 100000) {
  const u32 residents = population(state);
  World world(residents);
  world.driver.materialize(world.document);
  i64 at = k_morning;
  while (state.keep_running()) {
    const i64 from = at;
    at += 7 * k_day_us;
    bench::keep(world.npc.summarize(GameTime{from}, GameTime{at}));
  }
  state.set_items(residents);
}

// The first materialization of a document of places and residents into an empty world, through the
// entity store's hook and this capability's; items are records.
ENGINE_BENCH_ARGS(npc_materialize, "npc.materialize", 1000, 10000) {
  const u32 residents = population(state);
  World world(residents);
  while (state.keep_running()) {
    world.driver.materialize(world.document);
    state.pause_timing();
    world.driver.dematerialize_all();
    state.resume_timing();
  }
  state.set_items(world.document.object_count());
}

// The generator on this thread; items are records.
ENGINE_BENCH_ARGS(npc_generate, "npc.generate", 1000, 10000, 100000) {
  const GeneratorParams p = bench_world(population(state));
  u32 records = 0;
  while (state.keep_running()) {
    const doc::Layer layer = generate_layer(p);
    records = layer.size();
    bench::keep(records);
  }
  state.set_items(records);
}

// The write-back flush with nothing changed, over every held resident's three watched fields: the
// scan sim.md and ecs.md warn about (E38, "The write-back scan"). Items are residents.
ENGINE_BENCH_ARGS(npc_writeback_scan, "npc.writeback_scan", 10000, 100000) {
  const u32 residents = population(state);
  World world(residents);
  world.driver.materialize(world.document);
  sim::WriteBackSink sink;
  sink.commit = [](void*, const sim::WriteBackBatch&) { return true; };
  world.driver.set_writeback_sink(sink);
  while (state.keep_running())
    bench::keep(world.driver.flush_writeback(world.scheduler.tick(), world.scheduler.game_time()));
  state.set_items(residents);
}

// One tile of the partitioned layer materialized and let go again, in a document of 10^4 or 10^5
// residents. The driver takes the tile's records from the document's tile index (sim.md, "The
// contract as implemented"), so this is the tile's cost; it used to classify every live record of
// the document to find them, and grew with the document (E38: 37 ms a tile at 10^5, and the
// follow-up's before and after).
ENGINE_BENCH_ARGS(npc_tile_pass, "npc.tile_pass", 10000, 100000) {
  const u32 residents = population(state);
  World world(residents);
  const doc::TileCoord tile{0, 0};
  while (state.keep_running()) {
    bench::keep(
        world.driver.materialize(world.document, sim::MaterializeScope::of_tile(tile)).created);
    state.pause_timing();
    world.driver.dematerialize(sim::MaterializeScope::of_tile(tile));
    state.resume_timing();
  }
  state.set_items(1);
}

// The same tile let go: the mirror of the row above, timed the other way round.
ENGINE_BENCH_ARGS(npc_tile_leave, "npc.tile_leave", 10000, 100000) {
  const u32 residents = population(state);
  World world(residents);
  const doc::TileCoord tile{0, 0};
  while (state.keep_running()) {
    state.pause_timing();
    world.driver.materialize(world.document, sim::MaterializeScope::of_tile(tile));
    state.resume_timing();
    bench::keep(world.driver.dematerialize(sim::MaterializeScope::of_tile(tile)));
  }
  state.set_items(1);
}

// The two rows above in the world a stream actually has: every other tile held (materialized whole
// first, so each record is filed under its tile), and one tile brought in again and let go. What
// the driver holds is then the whole document, and a pass or a let-go that walks everything held
// to find its tile's records pays for it here and not in the rows above.
ENGINE_BENCH_ARGS(npc_tile_pass_held, "npc.tile_pass.held", 10000, 100000) {
  const u32 residents = population(state);
  World world(residents);
  world.driver.materialize(world.document);
  const doc::TileCoord tile{0, 0};
  while (state.keep_running()) {
    state.pause_timing();
    world.driver.dematerialize(sim::MaterializeScope::of_tile(tile));
    state.resume_timing();
    bench::keep(
        world.driver.materialize(world.document, sim::MaterializeScope::of_tile(tile)).created);
  }
  state.set_items(1);
}

ENGINE_BENCH_ARGS(npc_tile_leave_held, "npc.tile_leave.held", 10000, 100000) {
  const u32 residents = population(state);
  World world(residents);
  world.driver.materialize(world.document);
  const doc::TileCoord tile{0, 0};
  while (state.keep_running()) {
    state.pause_timing();
    world.driver.materialize(world.document, sim::MaterializeScope::of_tile(tile));
    state.resume_timing();
    bench::keep(world.driver.dematerialize(sim::MaterializeScope::of_tile(tile)));
  }
  state.set_items(1);
}

// The let-go as the world's document consumer makes it (`world::DocumentTiles`): the write-back
// flushed first, so what the tile's residents changed is in the document before they go, then the
// tile dematerialized. The rows above time the second half alone; these are what a let-go with the
// store (npc_store_bench.cpp, `npc.tile_leave.store`) is read against, since the store consumer
// flushes too and whichever consumer flushes first pays for it. In the held world the flush is
// not small: the tile's records were materialized since the last one, which is a tracked write to
// the residents' one table, so the flush compares every held resident (ecs.md, "Write-back by
// change detection").
ENGINE_BENCH_ARGS(npc_tile_leave_flush, "npc.tile_leave.flush", 10000, 100000) {
  const u32 residents = population(state);
  World world(residents);
  const doc::TileCoord tile{0, 0};
  while (state.keep_running()) {
    state.pause_timing();
    world.driver.materialize(world.document, sim::MaterializeScope::of_tile(tile));
    state.resume_timing();
    bench::keep(world.driver.flush_writeback(world.scheduler.tick(), world.scheduler.game_time()));
    bench::keep(world.driver.dematerialize(sim::MaterializeScope::of_tile(tile)));
  }
  state.set_items(1);
}

ENGINE_BENCH_ARGS(npc_tile_leave_flush_held, "npc.tile_leave.flush.held", 10000, 100000) {
  const u32 residents = population(state);
  World world(residents);
  world.driver.materialize(world.document);
  const doc::TileCoord tile{0, 0};
  while (state.keep_running()) {
    state.pause_timing();
    world.driver.materialize(world.document, sim::MaterializeScope::of_tile(tile));
    state.resume_timing();
    bench::keep(world.driver.flush_writeback(world.scheduler.tick(), world.scheduler.game_time()));
    bench::keep(world.driver.dematerialize(sim::MaterializeScope::of_tile(tile)));
  }
  state.set_items(1);
}

// ---- the schedule index (docs/subsystems/npc.md, "The schedule index") -----------------------

// `npc.tile_pass` with the capability's tile source registered, as engine-host registers it: the
// pass also asks which residents' routines visit the tile, puts each at its closed form to find the
// ones in it now, and watches the rest. The difference from `npc.tile_pass` is the index's cost per
// activation.
ENGINE_BENCH_ARGS(npc_tile_pass_scheduled, "npc.tile_pass.scheduled", 10000, 100000) {
  const u32 residents = population(state);
  World world(residents);
  world.driver.add_tile_source(world.npc.tile_source());
  world.npc.refresh_places(world.document);
  const doc::TileCoord tile{0, 0};
  while (state.keep_running()) {
    bench::keep(
        world.driver.materialize(world.document, sim::MaterializeScope::of_tile(tile)).created);
    state.pause_timing();
    world.driver.dematerialize(sim::MaterializeScope::of_tile(tile));
    state.resume_timing();
  }
  state.set_items(1);
}

// A game day of 10^4 residents executed off the wheel with one tile live: the residents held in it
// transition, and — with the tile source (arg 1) — the residents whose routines visit it but who
// are elsewhere are watched, each watch a timer at its next transition that puts the resident at
// its closed form and looks again. Arg 0 is the same day without the source. Items are the events
// delivered; the difference between the two rows over the watches' firings is the cost of one.
ENGINE_BENCH_ARGS(npc_watch, "npc.watch", 0, 1) {
  World world(bench::smoke_mode() ? 1000u : 10000u);
  if (state.arg() == 1) world.driver.add_tile_source(world.npc.tile_source());
  world.npc.refresh_places(world.document);
  world.driver.materialize(world.document, sim::MaterializeScope::of_tile(doc::TileCoord{0, 0}));
  u64 delivered = 0;
  u64 wakes = 0;
  i64 at = k_morning;
  while (state.keep_running()) {
    at += k_day_us;
    const u64 before = world.npc.schedule_stats().wakes;
    delivered = world.npc.fast_forward(GameTime{at}, u64{1} << 40).delivered;
    wakes = world.npc.schedule_stats().wakes - before;
    bench::keep(delivered);
  }
  bench::keep(wakes);
  state.set_items(delivered);
}

// The schedule index built whole from a document of 10^4 or 10^5 residents and their places: the
// place index read (as `refresh_places` does first) and every resident's routine, clock and four
// places' tiles. Once per document and whenever a place moves; items are residents.
ENGINE_BENCH_ARGS(npc_schedule_build, "npc.schedule.build", 10000, 100000) {
  const u32 residents = population(state);
  World world(residents);
  u32 scheduled = 0;
  while (state.keep_running()) {
    state.pause_timing();
    auto npc = std::make_unique<NpcSystem>(World::npc_config());
    state.resume_timing();
    scheduled = npc->refresh_schedule(world.document);
    state.pause_timing();
    npc.reset();
    state.resume_timing();
  }
  bench::keep(scheduled);
  state.set_items(residents);
}

// The place index alone, which the row above includes: every live record's type asked, the places'
// positions and roles read.
ENGINE_BENCH_ARGS(npc_places_build, "npc.places.build", 10000, 100000) {
  const u32 residents = population(state);
  World world(residents);
  u32 places = 0;
  while (state.keep_running()) {
    PlaceIndex index;
    places = index.refresh(world.document);
  }
  bench::keep(places);
  state.set_items(residents);
}

// A generated document of 10^4 or 10^5 residents and their places loaded from its directory: the
// document part of a save's load time (E38). Items are records.
ENGINE_BENCH_ARGS(npc_document_load, "npc.document_load", 10000, 100000) {
  const test::TempDir tmp("npc_bench_document_load");
  io::Vfs vfs;
  std::string error;
  const std::string dir = tmp.file("world");
  generate_document(vfs, dir, bench_world(population(state)), nullptr, error);
  u32 records = 0;
  while (state.keep_running()) {
    doc::Document loaded;
    doc::DocumentManifest manifest;
    bench::keep(doc::DocumentStore::load(vfs, dir, loaded, manifest, &error));
    records = loaded.object_count();
  }
  state.set_items(records);
}

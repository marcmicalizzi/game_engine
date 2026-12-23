// The store's share of the residents' costs (roadmap S15; docs/experiments/e38-scheduled-npcs.md,
// "Follow-up (2026-12-23): the store's share"): what E38's first run could not measure, in a build
// with no store. Each row here stands beside a row of npc_bench.cpp over the same fixture
// (npc_bench_world.h), in this one executable, so the two are one machine and one run and their
// ratio is the store's share:
//
//   npc.tile_pass.store[.held]   npc.tile_pass[.held] and then the store consumer's activation:
//                                the tile reconciled from the projections and the snapshot it left
//   npc.tile_pass.store.gap      the same in the held world with game time passed since the tile
//                                went, so reconciliation's step 3 summarizes
//   npc.tile_leave.store[.held]  npc.tile_leave.flush[.held] with the store consumer's deactivation
//                                between the flush and the let-go: the tile's projections and its
//                                snapshot written
//   npc.store.project            every tile of the world let go into a new store: a write per
//                                record (items) and the bytes the database grew by (bytes)
//   npc.save, .no_store, .backup a save of a world an hour played and wholly projected: whole,
//                                without the store, and the store's backup alone
//
// The rows are in this bench and not the world's because the world capability is declared before
// this one (systems/CMakeLists.txt), so only this target can link both; the file is compiled only
// where the world capability, and so the store, is in the build.
#include "npc_bench_world.h"

#include <core/json/json.h>
#include <core/schema/json_reflect.h>
#include <core/schema/type_info.h>
#include <core/time/time.h>
#include <domain/doc/document.h>
#include <domain/doc/document_store.h>
#include <domain/doc/partition.h>
#include <foundation/bench/bench.h>
#include <foundation/io/vfs.h>
#include <foundation/store/database.h>
#include <foundation/store/event_log.h>
#include <systems/npc/generator.h>
#include <systems/npc/npc.h>
#include <systems/world/save_game.h>
#include <systems/world/store_tiles.h>
#include <systems/world/tile_ring.h>
#include <systems/world/tile_store.h>

#include <test_temp_dir.h>

#include <cstdio>
#include <filesystem>
#include <memory>
#include <schemas/world.h>
#include <schemas/world_save.h>
#include <schemas/world_tiles.h>
#include <string>
#include <utility>

using namespace engine;
using namespace engine::npc;
using namespace engine::npc::bench_fixture;

namespace {

constexpr f64 k_tile_m = 32.0;  // the generator's partition, and the ring's default tile

sim::MaterializeScope scope_of(doc::TileCoord tile) { return sim::MaterializeScope::of_tile(tile); }

// The event a ring would hand a consumer for `tile`: into ring 0, or out of it.
world::TileEvent event_of(doc::TileCoord tile, bool in) {
  world::TileEvent e;
  e.tile = world::TileCoord{tile.x, tile.y};
  e.kind = in ? world::TileEventKind::Activate : world::TileEventKind::Deactivate;
  e.from = in ? world::k_inactive : u8{0};
  e.to = in ? u8{0} : world::k_inactive;
  return e;
}

// The tiles of the fixture's square that hold a record, in tile order.
Vector<doc::TileCoord> occupied_tiles(const doc::Document& document, u32 residents) {
  const GeneratorParams p = bench_world(residents);
  const i32 lo = static_cast<i32>(p.min_x / k_tile_m) - 1;
  const i32 hi = static_cast<i32>(p.max_x / k_tile_m) + 1;
  Vector<doc::TileCoord> out;
  for (i32 x = lo; x <= hi; ++x) {
    for (i32 y = lo; y <= hi; ++y) {
      const doc::TileCoord tile{x, y};
      if (!document.ids_in_tile(tile).empty()) out.push_back(tile);
    }
  }
  return out;
}

// A write-back sink that commits the batch to the document, as engine-host's commits to a session.
struct DocumentSink {
  doc::Document* document = nullptr;
  static bool commit(void* context, const sim::WriteBackBatch& batch) {
    auto* self = static_cast<DocumentSink*>(context);
    doc::Transaction transaction = self->document->begin(batch.attribution);
    for (const doc::Command& command : batch.commands) {
      if (!transaction.apply(command)) return false;
    }
    return transaction.commit();
  }
};

// The store consumer over a database file of its own, bound to a runtime world's scheduler, driver
// and document as engine-host binds it — with no ring: the rows call the consumer's two callbacks
// for the tile they time, which is all a ring's update does with them, and no observer promotes.
struct StoreRig {
  world::WorldStore store;
  world::StoreTiles tiles;
  world::TileConsumer consumer;

  static world::StoreTilesBinding binding(world::WorldStore& store, sim::SimScheduler& scheduler,
                                          sim::Materializer& driver,
                                          const doc::Document& document) {
    world::StoreTilesBinding b;
    b.store = &store;
    b.scheduler = &scheduler;
    b.driver = &driver;
    b.document = &document;
    return b;
  }
  StoreRig(sim::SimScheduler& scheduler, sim::Materializer& driver, const doc::Document& document,
           const std::string& path)
      : tiles(binding(store, scheduler, driver, document)), consumer(tiles.consumer(0x1)) {
    const store::Status status = store.open(path);
    ENGINE_VERIFY(status == store::Status::Ok, "npc store bench: the store did not open");
  }
  // The tile reconciled from what the store kept of it (05 §5.5), after its records are entities.
  bool come_in(doc::TileCoord tile) {
    return consumer.activate(consumer.context, event_of(tile, true));
  }
  // The tile's projections and snapshot written, while the driver still holds its records.
  void let_go(doc::TileCoord tile) { consumer.deactivate(consumer.context, event_of(tile, false)); }
  i64 bytes() {
    i64 out = 0;
    ENGINE_VERIFY(store.database().file_size_bytes(out) == store::Status::Ok,
                  "npc store bench: the store's size was not read");
    return out;
  }
};

// True the first time a measured run asks for (`row`, `residents`): the harness calls a row's body
// once to calibrate, once to warm and once a repeat, and a line of sizes is wanted once. Never in a
// smoke run, which measures nothing.
bool first_report(const char* row, u32 residents) {
  if (bench::smoke_mode()) return false;
  static Vector<std::string> seen;
  std::string key = std::string(row) + "/" + std::to_string(residents);
  for (const std::string& k : seen) {
    if (k == key) return false;
  }
  seen.push_back(std::move(key));
  return true;
}

f64 us(i64 ns, u64 calls) {
  return calls != 0 ? static_cast<f64>(ns) / 1e3 / static_cast<f64>(calls) : 0.0;
}

// **The share, paired.** A tile row's two halves — the document's and the store's — are timed
// apart inside the same iterations, the store's by the consumer's own clock (`StoreTilesStats`),
// and each call of the body prints their ratio on stderr (the last calls of a measured run are its
// repeats). On a machine other work shares, a ratio of two rows taken minutes apart moves with
// whatever ran beside each; a ratio of two halves a fraction of a millisecond apart does not, and
// it is the ratio this bench is for (bench.md, "Measuring on a shared machine").

// `npc.tile_pass` (or its `.held` form) and then the store's share of the same activation. The tile
// goes once before the loop, so the store holds its projections and its snapshot, and nothing is
// written again: every iteration reads the same rows. With `gap`, the world steps one tick while
// the tile is away, so game time has passed since the snapshot and reconciliation summarizes.
void tile_pass_store(bench::State& state, const char* row, bool held, bool gap) {
  const u32 residents = population(state);
  World w(residents);
  DocumentSink sink{&w.document};
  w.driver.set_writeback_sink(sim::WriteBackSink{&sink, &DocumentSink::commit});
  const test::TempDir tmp("npc_bench_tile_pass_store");
  StoreRig rig(w.scheduler, w.driver, w.document, tmp.file("world.db"));
  const doc::TileCoord tile{0, 0};
  if (held) {
    w.driver.materialize(w.document);
  } else {
    w.driver.materialize(w.document, scope_of(tile));
  }
  rig.let_go(tile);
  w.driver.dematerialize(scope_of(tile));
  i64 pass_ns = 0;
  while (state.keep_running()) {
    if (gap) {
      state.pause_timing();
      w.tick->step();
      state.resume_timing();
    }
    const i64 start = time::monotonic_ns();
    bench::keep(w.driver.materialize(w.document, scope_of(tile)).created);
    pass_ns += time::monotonic_ns() - start;
    bench::keep(rig.come_in(tile));
    state.pause_timing();
    w.driver.dematerialize(scope_of(tile));
    state.resume_timing();
  }
  state.set_items(1);
  const world::StoreTilesStats& s = rig.tiles.stats();
  ENGINE_VERIFY(s.failures == 0 && s.rows != 0 && s.records == s.rows * s.reconciled,
                "npc store bench: an activation did not read the rows its tile wrote");
  ENGINE_VERIFY(gap == (s.summarized != 0), "npc store bench: the gap row is the one summarized");
  if (bench::smoke_mode()) return;
  std::fprintf(stderr,
               "%s/%u: %llu activations of %llu records: the document's pass %.1f us, the store's "
               "reconciliation %.1f us, the store over the document %.3f\n",
               row, residents, static_cast<unsigned long long>(s.reconciled),
               static_cast<unsigned long long>(s.records / s.reconciled), us(pass_ns, s.reconciled),
               us(s.reconcile_ns, s.reconciled),
               static_cast<f64>(s.reconcile_ns) / static_cast<f64>(pass_ns));
}

// A tile's let-go with the store, in the order a ring's update makes it and with the write-back's
// flush taken out in front: the flush (which the first consumer to go pays, the store's when there
// is one and the document's when there is not — `npc.tile_leave.flush`), then the store consumer's
// deactivation, whose own flush then finds nothing — the tile's projections and its snapshot
// written — then `npc.tile_leave` (or its `.held` form).
void tile_leave_store(bench::State& state, const char* row, bool held) {
  const u32 residents = population(state);
  World w(residents);
  const test::TempDir tmp("npc_bench_tile_leave_store");
  StoreRig rig(w.scheduler, w.driver, w.document, tmp.file("world.db"));
  const doc::TileCoord tile{0, 0};
  if (held) w.driver.materialize(w.document);
  i64 flush_ns = 0;
  i64 leave_ns = 0;
  while (state.keep_running()) {
    state.pause_timing();
    w.driver.materialize(w.document, scope_of(tile));
    state.resume_timing();
    const i64 start = time::monotonic_ns();
    bench::keep(w.driver.flush_writeback(w.scheduler.tick(), w.scheduler.game_time()));
    const i64 flushed = time::monotonic_ns();
    rig.let_go(tile);
    const i64 written = time::monotonic_ns();
    bench::keep(w.driver.dematerialize(scope_of(tile)));
    leave_ns += time::monotonic_ns() - written;
    flush_ns += flushed - start;
  }
  state.set_items(1);
  const world::StoreTilesStats& s = rig.tiles.stats();
  ENGINE_VERIFY(s.failures == 0 && s.rows != 0, "npc store bench: a let-go wrote no row");
  if (bench::smoke_mode()) return;
  std::fprintf(stderr,
               "%s/%u: %llu let-gos of %llu records: the flush %.1f us, the document's let-go "
               "%.1f us, the store's write %.1f us (%.2f us a record), the store over the flush "
               "and the let-go %.3f\n",
               row, residents, static_cast<unsigned long long>(s.written),
               static_cast<unsigned long long>(s.rows / s.written), us(flush_ns, s.written),
               us(leave_ns, s.written), us(s.write_ns, s.written), us(s.write_ns, s.rows),
               static_cast<f64>(s.write_ns) / static_cast<f64>(flush_ns + leave_ns));
}

}  // namespace

ENGINE_BENCH_ARGS(npc_tile_pass_store, "npc.tile_pass.store", 10000, 100000) {
  tile_pass_store(state, "npc.tile_pass.store", false, false);
}
ENGINE_BENCH_ARGS(npc_tile_pass_store_held, "npc.tile_pass.store.held", 10000, 100000) {
  tile_pass_store(state, "npc.tile_pass.store.held", true, false);
}
ENGINE_BENCH_ARGS(npc_tile_pass_store_gap, "npc.tile_pass.store.gap", 10000, 100000) {
  tile_pass_store(state, "npc.tile_pass.store.gap", true, true);
}
ENGINE_BENCH_ARGS(npc_tile_leave_store, "npc.tile_leave.store", 10000, 100000) {
  tile_leave_store(state, "npc.tile_leave.store", false);
}
ENGINE_BENCH_ARGS(npc_tile_leave_store_held, "npc.tile_leave.store.held", 10000, 100000) {
  tile_leave_store(state, "npc.tile_leave.store.held", true);
}

// Every tile of a held world let go into a store that starts empty: one projection a record and
// one snapshot a tile, which packs the tile's projections again (store.md, "Tiles: projections and
// snapshots"). Items are the records written, so the rate is a record's write at a tile's batch
// size; bytes are what the database grew by — its page count times its page size, after against
// before — so bytes over items is the store's size a resident projected. The driver keeps holding
// every record, so each iteration writes the same rows into a new file.
ENGINE_BENCH_ARGS(npc_store_project, "npc.store.project", 10000, 100000) {
  const u32 residents = population(state);
  World w(residents);
  w.driver.materialize(w.document);
  const Vector<doc::TileCoord> tiles = occupied_tiles(w.document, residents);
  const test::TempDir tmp("npc_bench_store_project");
  const std::string path = tmp.file("world.db");
  u64 rows = 0;
  i64 grew = 0;
  while (state.keep_running()) {
    state.pause_timing();
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    auto rig = std::make_unique<StoreRig>(w.scheduler, w.driver, w.document, path);
    const i64 before = rig->bytes();
    state.resume_timing();
    for (const doc::TileCoord tile : tiles)
      rig->let_go(tile);
    state.pause_timing();
    grew = rig->bytes() - before;
    rows = rig->tiles.stats().rows;
    ENGINE_VERIFY(rig->tiles.stats().failures == 0 && rows == w.document.object_count(),
                  "npc store bench: not every record was projected");
    rig.reset();
    state.resume_timing();
  }
  state.set_items(rows);
  state.set_bytes(static_cast<u64>(grew));
  if (!first_report("npc.store.project", residents)) return;

  // The same rows once more, apart: read back from a store the tiles went into and written into a
  // second as projections alone (`write_projections`, no snapshot), with the canonical JSON each
  // projection is counted — what the growth above is made of.
  std::error_code ignored;
  std::filesystem::remove(path, ignored);
  StoreRig whole(w.scheduler, w.driver, w.document, path);
  const i64 whole_before = whole.bytes();
  for (const doc::TileCoord tile : tiles)
    whole.let_go(tile);
  const i64 whole_grew = whole.bytes() - whole_before;
  world::WorldStore alone;
  ENGINE_VERIFY(alone.open(tmp.file("projections.db")) == store::Status::Ok,
                "npc store bench: the second store did not open");
  i64 alone_before = 0;
  i64 alone_after = 0;
  alone.database().file_size_bytes(alone_before);
  u64 json_bytes = 0;
  u64 records = 0;
  Vector<world::TileRow> read;
  Vector<u64> ids;
  for (const doc::TileCoord tile : tiles) {
    bool has_snapshot = false;
    store::SnapshotInfo info;
    const world::TileCoord at{tile.x, tile.y};
    whole.store.read_tile(at, read, has_snapshot, info);
    ids.clear();
    for (const world::TileRow& r : read) {
      world::TileProjection projection;
      projection.record = r.record;
      projection.type = r.type;
      projection.position = r.position;
      projection.importance = r.importance;
      json_bytes += write_json(schema::to_json(projection)).size();
      ids.push_back(world::store_tile(at));
    }
    records += read.size();
    alone.write_projections(std::span<const world::TileRow>(read.data(), read.size()),
                            std::span<const u64>(ids.data(), ids.size()));
  }
  alone.database().file_size_bytes(alone_after);
  std::fprintf(stderr,
               "npc.store.project/%u: %llu records in %u tiles; the database grew %lld B with the "
               "tiles' snapshots (%.1f a record), %lld B as projections alone (%.1f a record); "
               "their canonical JSON is %llu B (%.1f a record)\n",
               residents, static_cast<unsigned long long>(records), tiles.size(),
               static_cast<long long>(whole_grew),
               static_cast<f64>(whole_grew) / static_cast<f64>(records),
               static_cast<long long>(alone_after - alone_before),
               static_cast<f64>(alone_after - alone_before) / static_cast<f64>(records),
               static_cast<unsigned long long>(json_bytes),
               static_cast<f64>(json_bytes) / static_cast<f64>(records));
}

// ---- a save's parts
// ------------------------------------------------------------------------------

namespace {

// The world a save is taken of: the generated document in its directory, the store beside it as a
// session keeps it (`world.db`), the residents held and **one game hour played** — a write-back
// flush every game minute, each committed to the document (a journal entry), logged in the store
// as one `engine.world.WriteBack` event a record and projected, as engine-host's sink does — and
// then **every tile let go**, so every record has its projection and every tile its snapshot: the
// most a store of this world holds standing, since a tile no ring ever let go has none. Built once
// a size and shared by the three rows, which only read it.
struct SavedWorld {
  test::TempDir tmp{"npc_bench_save"};
  io::Vfs vfs;
  std::string dir;
  doc::Document document;
  doc::DocumentManifest manifest;
  world::WorldStore store;            // the session's store, open once the world is built
  world::WorldStore* live = nullptr;  // the store the hour is played against
  u32 records = 0;
  u64 changes = 0;  // fields the hour wrote back
  u64 events = 0;   // records the hour's flushes changed: one event each
  u32 patch = 0;
  u32 saves = 0;  // save directories written so far: each row's iteration takes a new one
  // What the store's three tables hold, as the bytes of their blobs (asked of the store in SQL,
  // which is what it is for): the rest of the file is keys, the index by entity and page slack.
  i64 event_bytes = 0;
  i64 projection_bytes = 0;
  i64 snapshot_bytes = 0;

  i64 sum(const char* sql) {
    store::Statement statement;
    bool row = false;
    ENGINE_VERIFY(store.database().prepare(sql, statement) == store::Status::Ok &&
                      statement.step(row) == store::Status::Ok && row,
                  "npc store bench: the store did not answer");
    return statement.column_i64(0);
  }

  static bool commit(void* context, const sim::WriteBackBatch& batch) {
    auto* self = static_cast<SavedWorld*>(context);
    doc::Transaction transaction = self->document.begin(batch.attribution);
    for (const doc::Command& command : batch.commands) {
      if (!transaction.apply(command)) return false;
    }
    if (!transaction.commit()) return false;
    self->changes += batch.changes.size();
    self->log(batch);
    world::project_writeback(*self->live, self->document, batch);
    ++self->patch;
    return true;
  }
  // engine-host's `log_writeback`: one event a record the flush changed, its properties by name.
  void log(const sim::WriteBackBatch& batch) {
    const u32 type = schema::stable_type_id(schema::type_of<world::WriteBack>().qualified_name);
    Vector<std::string> payloads;
    Vector<store::EventRecord> out;
    for (u32 i = 0; i < batch.changes.size();) {
      world::WriteBack event;
      event.record = batch.changes[i].record;
      event.type = std::string(document.type_of(event.record));
      event.patch = patch;
      u32 j = i;
      for (; j < batch.changes.size() && batch.changes[j].record == event.record; ++j) {
        const sim::WriteBackChange& change = batch.changes[j];
        event.properties.insert_or_assign(std::string(change.mapping->fields[change.row].property),
                                          change.value);
      }
      payloads.push_back(write_json(schema::to_json(event)));
      store::EventRecord record;
      doc::TileCoord tile;
      if (document.object_tile(event.record, tile))
        record.tile = world::store_tile(world::TileCoord{tile.x, tile.y});
      record.sim_tick = batch.tick.value;
      record.game_time_us = batch.time.us;
      record.type = type;
      record.payload_version = world::WriteBack::k_schema_version;
      record.subject = event.record;
      out.push_back(record);
      i = j;
    }
    for (u32 i = 0; i < out.size(); ++i) {
      out[i].payload =
          std::span<const u8>(reinterpret_cast<const u8*>(payloads[i].data()), payloads[i].size());
    }
    const store::Status status =
        live->log().append(std::span<store::EventRecord>(out.data(), out.size()));
    ENGINE_VERIFY(status == store::Status::Ok, "npc store bench: the events were not logged");
    events += out.size();
  }

  explicit SavedWorld(u32 residents) {
    std::string error;
    dir = tmp.file("session");
    ENGINE_VERIFY(generate_document(vfs, dir, bench_world(residents), nullptr, error),
                  "npc store bench: the document was not generated");
    ENGINE_VERIFY(doc::DocumentStore::load(vfs, dir, document, manifest, &error),
                  "npc store bench: the document did not load");
    records = document.object_count();

    ecs::SimWorld sim;
    sim::SimScheduler scheduler(World::scheduler_config());
    ecs::RecordMaterializer entity_records(sim.world());
    NpcSystem npc(World::npc_config());
    sim::Materializer driver(scheduler);
    npc.install(sim, scheduler);
    scheduler.add_hooks(entity_records.hooks());
    scheduler.add_hooks(npc.hooks());
    driver.set_target(entity_records.target());
    auto tick = std::make_unique<ecs::ScheduledTick>(sim, scheduler);
    npc.places().refresh(document);
    driver.set_writeback_sink(sim::WriteBackSink{this, &SavedWorld::commit});

    StoreRig rig(scheduler, driver, document, dir + "/" + world::k_save_store_file);
    live = &rig.store;
    driver.materialize(document);
    // The hour: 07:00 to 08:00, a flush a game minute, which is where a routine's transitions fall.
    for (u32 minute = 1; minute <= 60; ++minute) {
      const GameTime at{k_morning + static_cast<i64>(minute) * k_us_per_minute};
      npc.fast_forward(at, u64{1} << 40);
      driver.flush_writeback(SimTick{u64{minute} * 3600}, at);
    }
    // Every tile goes: its projections and its snapshot.
    for (const doc::TileCoord tile : occupied_tiles(document, residents))
      rig.let_go(tile);
    ENGINE_VERIFY(rig.tiles.stats().failures == 0, "npc store bench: a tile was not written");
    driver.dematerialize_all();
    tick.reset();
    live = nullptr;
    rig.store.close();

    // The document as a session leaves it: the journal appended, then the changed tiles saved.
    ENGINE_VERIFY(doc::DocumentStore::append_journal(vfs, dir, document, &error),
                  "npc store bench: the journal was not written");
    ENGINE_VERIFY(doc::DocumentStore::save(vfs, dir, document, manifest, &error),
                  "npc store bench: the document was not saved");
    ENGINE_VERIFY(store.open(dir + "/" + world::k_save_store_file, false) == store::Status::Ok,
                  "npc store bench: the store did not open again");
    event_bytes = sum("SELECT coalesce(sum(length(payload)),0) FROM events");
    projection_bytes = sum("SELECT coalesce(sum(length(blob)),0) FROM projections");
    snapshot_bytes = sum("SELECT coalesce(sum(length(blob)),0) FROM snapshots");
  }

  world::SaveManifest save_manifest() const {
    world::SaveManifest m;
    m.tick = u64{60} * 3600;
    m.game_time_us = k_morning + 60 * k_us_per_minute;
    m.state_hash = "0000000000000000";
    return m;
  }
  std::string next_save() { return tmp.file("save-" + std::to_string(saves++)); }
};

SavedWorld& saved_world(u32 residents) {
  // One a size for the process: 1,000 in a smoke run, 10^4 and 10^5 in a measured one.
  static std::unique_ptr<SavedWorld> worlds[3];
  const u32 slot = residents >= 100'000 ? 2u : residents >= 10'000 ? 1u : 0u;
  if (worlds[slot] == nullptr) worlds[slot] = std::make_unique<SavedWorld>(residents);
  return *worlds[slot];
}

struct SaveBytes {
  u64 store = 0;     // world.db
  u64 journal = 0;   // document/journal.jsonl
  u64 document = 0;  // the rest of document/
  u64 manifest = 0;  // save.json
  u64 total() const noexcept { return store + journal + document + manifest; }
};

SaveBytes measure(const std::string& save) {
  SaveBytes out;
  std::error_code error;
  const std::filesystem::path root(save);
  for (std::filesystem::recursive_directory_iterator it(root, error), end; !error && it != end;
       it.increment(error)) {
    if (!it->is_regular_file(error)) continue;
    const u64 size = it->file_size(error);
    const std::string relative = it->path().lexically_relative(root).generic_string();
    if (relative == world::k_save_store_file) {
      out.store += size;
    } else if (relative == world::k_save_manifest_file) {
      out.manifest += size;
    } else if (relative == std::string(world::k_save_document_dir) + "/" +
                               std::string(doc::DocumentStore::k_journal_file)) {
      out.journal += size;
    } else {
      out.document += size;
    }
  }
  return out;
}

// A save written into a new directory an iteration, removed again untimed. Items are the
// document's records; bytes are the save's files together.
void save_row(bench::State& state, const char* row, bool with_store) {
  const u32 residents = population(state);
  SavedWorld& w = saved_world(residents);
  SaveBytes bytes;
  while (state.keep_running()) {
    state.pause_timing();
    const std::string target = w.next_save();
    world::SaveInputs inputs;
    inputs.document_dir = w.dir;
    inputs.document = &w.document;
    inputs.store = with_store ? &w.store.database() : nullptr;
    world::SaveManifest manifest = w.save_manifest();
    std::string error;
    state.resume_timing();
    const bool ok = world::write_save(target, inputs, manifest, error);
    state.pause_timing();
    if (!ok) std::fprintf(stderr, "%s: %s\n", row, error.c_str());
    ENGINE_VERIFY(ok, "npc store bench: the save was not written");
    bytes = measure(target);
    std::error_code ignored;
    std::filesystem::remove_all(target, ignored);
    state.resume_timing();
  }
  state.set_items(w.records);
  state.set_bytes(bytes.total());
  if (!first_report(row, residents)) return;
  std::fprintf(
      stderr,
      "%s/%u: %u records, an hour of %llu fields written back in %llu events and %u "
      "journal entries; the save is %llu B: store %llu, journal %llu, the document's "
      "other files %llu, manifest %llu; the store's blobs are %lld B of events, %lld of "
      "projections and %lld of snapshots\n",
      row, residents, w.records, static_cast<unsigned long long>(w.changes),
      static_cast<unsigned long long>(w.events), w.patch,
      static_cast<unsigned long long>(bytes.total()), static_cast<unsigned long long>(bytes.store),
      static_cast<unsigned long long>(bytes.journal),
      static_cast<unsigned long long>(bytes.document),
      static_cast<unsigned long long>(bytes.manifest), static_cast<long long>(w.event_bytes),
      static_cast<long long>(w.projection_bytes), static_cast<long long>(w.snapshot_bytes));
}

}  // namespace

// The whole save: the document's tree copied, the store backed up, every file hashed, the manifest.
ENGINE_BENCH_ARGS(npc_save, "npc.save", 10000, 100000) { save_row(state, "npc.save", true); }

// The same save of a session with no store (`SaveInputs::store` null): what `write_save` does for
// the document and the manifest alone. `write_save` times no part of itself, so the store's share
// of a save's time is the row above less this one, and the row below is its backup by itself.
ENGINE_BENCH_ARGS(npc_save_no_store, "npc.save.no_store", 10000, 100000) {
  save_row(state, "npc.save.no_store", false);
}

// The store's backup alone (`Database::backup_to`, the call `write_save` makes): a `VACUUM INTO`
// of the database into a new file. Bytes are the backup's.
ENGINE_BENCH_ARGS(npc_save_backup, "npc.save.backup", 10000, 100000) {
  const u32 residents = population(state);
  SavedWorld& w = saved_world(residents);
  u64 bytes = 0;
  while (state.keep_running()) {
    state.pause_timing();
    const std::string target = w.next_save() + ".db";
    state.resume_timing();
    const store::Status status = w.store.database().backup_to(target);
    state.pause_timing();
    ENGINE_VERIFY(status == store::Status::Ok, "npc store bench: the backup was not written");
    std::error_code ignored;
    bytes = std::filesystem::file_size(target, ignored);
    std::filesystem::remove(target, ignored);
    state.resume_timing();
  }
  state.set_items(w.records);
  state.set_bytes(bytes);
}

#include <core/containers/vector.h>
#include <foundation/store/event_log.h>

#include <doctest/doctest.h>
#include <sqlite3.h>
#include <test_temp_dir.h>

#include <string>

using namespace engine;
using namespace engine::store;

// One unguessable scratch directory per object, so a second copy of this binary cannot delete
// this one's databases (tests/support/test_temp_dir.h).
using TempDir = test::TempDir;

namespace {

struct Seen {
  Vector<u64> sequences;
  Vector<u32> types;
  Vector<std::string> payloads;
  Vector<TileId> tiles;
  Vector<Id128> entities;
  Vector<u64> versions;
};

void collect_event(const EventRecord& record, void* user) {
  auto* seen = static_cast<Seen*>(user);
  seen->sequences.push_back(record.sequence);
  seen->types.push_back(record.type);
  seen->payloads.push_back(
      std::string(reinterpret_cast<const char*>(record.payload.data()), record.payload.size()));
}

void collect_projection(const ProjectionRecord& record, void* user) {
  auto* seen = static_cast<Seen*>(user);
  seen->entities.push_back(record.entity);
  seen->tiles.push_back(record.tile);
  seen->versions.push_back(record.version);
  seen->payloads.push_back(
      std::string(reinterpret_cast<const char*>(record.blob.data()), record.blob.size()));
}

std::span<const u8> bytes_of(std::string_view text) {
  return {reinterpret_cast<const u8*>(text.data()), text.size()};
}

EventRecord make_event(TileId tile, u32 type, std::string_view payload) {
  EventRecord record;
  record.tile = tile;
  record.type = type;
  record.sim_tick = 100 + type;
  record.game_time_us = 1'000'000 * static_cast<i64>(type);
  record.subject = Id128::from_seed(7, type);
  record.payload = bytes_of(payload);
  return record;
}

}  // namespace

TEST_CASE("store: the event log creates its schema and reports its version") {
  Database db;
  REQUIRE(db.open_memory() == Status::Ok);
  EventLog log(db);
  REQUIRE(log.open() == Status::Ok);
  i32 version = 0;
  REQUIRE(db.user_version(version) == Status::Ok);
  CHECK(version == EventLog::schema_version());
  // Idempotent: a second open finds the tables and changes nothing.
  REQUIRE(log.open() == Status::Ok);
  REQUIRE(db.user_version(version) == Status::Ok);
  CHECK(version == EventLog::schema_version());
}

TEST_CASE("store: appends get ascending per-tile sequences and replay in order") {
  Database db;
  REQUIRE(db.open_memory() == Status::Ok);
  EventLog log(db);
  REQUIRE(log.open() == Status::Ok);

  EventRecord a = make_event(10, 1, "first");
  EventRecord b = make_event(10, 2, "second");
  EventRecord other = make_event(11, 3, "other tile");
  REQUIRE(log.append(a) == Status::Ok);
  REQUIRE(log.append(b) == Status::Ok);
  REQUIRE(log.append(other) == Status::Ok);
  CHECK(a.sequence == 1);
  CHECK(b.sequence == 2);
  CHECK(other.sequence == 1);  // sequences are per tile, so tile 11 starts at 1 again

  EventRecord batch[] = {make_event(10, 4, "third"), make_event(10, 5, "fourth")};
  REQUIRE(log.append(std::span<EventRecord>(batch, 2)) == Status::Ok);
  CHECK(batch[0].sequence == 3);
  CHECK(batch[1].sequence == 4);

  u64 next = 0;
  REQUIRE(log.next_sequence(10, next) == Status::Ok);
  CHECK(next == 5);

  Seen seen;
  REQUIRE(log.replay(10, 1, &collect_event, &seen) == Status::Ok);
  REQUIRE(seen.sequences.size() == 4);
  CHECK(seen.sequences[0] == 1);
  CHECK(seen.sequences[3] == 4);
  CHECK(seen.types[0] == 1);
  CHECK(seen.types[3] == 5);
  CHECK(seen.payloads[0] == "first");
  CHECK(seen.payloads[3] == "fourth");

  // Replay from the middle: the tail only, which is what reconciliation after a snapshot reads.
  Seen tail;
  REQUIRE(log.replay(10, 3, &collect_event, &tail) == Status::Ok);
  REQUIRE(tail.sequences.size() == 2);
  CHECK(tail.sequences[0] == 3);

  // A tile with nothing in it replays nothing rather than failing.
  Seen empty;
  REQUIRE(log.replay(99, 1, &collect_event, &empty) == Status::Ok);
  CHECK(empty.sequences.empty());
}

namespace {

struct Scanned {
  Vector<LogPosition> positions;
  Vector<u32> types;
};

void collect_position(const EventRecord& record, void* user) {
  auto* seen = static_cast<Scanned*>(user);
  seen->positions.push_back(LogPosition{record.sim_tick, record.tile, record.sequence});
  seen->types.push_back(record.type);
}

}  // namespace

TEST_CASE("store: scan walks the whole log by tick, tile and sequence, and resumes after a place") {
  Database db;
  REQUIRE(db.open_memory() == Status::Ok);
  EventLog log(db);
  REQUIRE(log.open() == Status::Ok);

  // Three tiles, appended out of tile order; ticks 101, 102, 102, 103, 104 (make_event puts the
  // tick at 100 + type), so the order the scan must give is by tick first and tile second.
  EventRecord events[] = {make_event(20, 1, "a"), make_event(10, 2, "b"), make_event(5, 2, "c"),
                          make_event(10, 3, "d"), make_event(20, 4, "e")};
  REQUIRE(log.append(std::span<EventRecord>(events, 5)) == Status::Ok);
  u64 count = 0;
  REQUIRE(log.count_events(count) == Status::Ok);
  CHECK(count == 5);

  Scanned all;
  REQUIRE(log.scan(nullptr, 0, 100, &collect_position, &all) == Status::Ok);
  REQUIRE(all.positions.size() == 5);
  CHECK(all.positions[0].tile == 20);
  CHECK(all.positions[1].tile == 5);  // tick 102: tile 5 before tile 10
  CHECK(all.positions[2].tile == 10);
  CHECK(all.positions[3].sim_tick == 103);
  CHECK(all.positions[4].sim_tick == 104);

  // Two at a time, each page resuming after the last event of the one before, visits the same
  // five in the same order and nothing twice.
  Scanned paged;
  const LogPosition* after = nullptr;
  LogPosition at;
  for (u32 page = 0; page < 4; ++page) {
    Scanned one;
    REQUIRE(log.scan(after, 0, 2, &collect_position, &one) == Status::Ok);
    for (u32 i = 0; i < one.positions.size(); ++i) {
      paged.positions.push_back(one.positions[i]);
      at = one.positions[i];
      after = &at;
    }
    if (one.positions.empty()) break;
  }
  REQUIRE(paged.positions.size() == 5);
  for (u32 i = 0; i < 5; ++i) {
    CHECK(paged.positions[i].tile == all.positions[i].tile);
    CHECK(paged.positions[i].sequence == all.positions[i].sequence);
  }

  // `since_tick` starts a fresh read at a tick; an event appended later at a later tick is found
  // after the place a reader stopped at, whatever tile it lands in.
  Scanned late;
  REQUIRE(log.scan(nullptr, 103, 100, &collect_position, &late) == Status::Ok);
  CHECK(late.positions.size() == 2);
  EventRecord later = make_event(1, 9, "later");  // tile 1 sorts first, but its tick is 109
  REQUIRE(log.append(later) == Status::Ok);
  Scanned tail;
  REQUIRE(log.scan(&all.positions[4], 0, 100, &collect_position, &tail) == Status::Ok);
  REQUIRE(tail.positions.size() == 1);
  CHECK(tail.types[0] == 9);
  // A limit of zero visits nothing and is not an error.
  Scanned none;
  REQUIRE(log.scan(nullptr, 0, 0, &collect_position, &none) == Status::Ok);
  CHECK(none.positions.empty());
}

TEST_CASE("store: a failed batch append leaves the log untouched") {
  Database db;
  REQUIRE(db.open_memory() == Status::Ok);
  EventLog log(db);
  REQUIRE(log.open() == Status::Ok);

  EventRecord first = make_event(3, 1, "one");
  REQUIRE(log.append(first) == Status::Ok);

  // The second record of the batch reuses a sequence that is already taken.
  EventRecord batch[] = {make_event(3, 2, "two"), make_event(3, 3, "collides")};
  batch[1].sequence = 1;
  CHECK(log.append(std::span<EventRecord>(batch, 2)) == Status::Constraint);

  Seen seen;
  REQUIRE(log.replay(3, 1, &collect_event, &seen) == Status::Ok);
  REQUIRE(seen.sequences.size() == 1);
  CHECK(seen.payloads[0] == "one");
}

TEST_CASE("store: the log survives a reopen and keeps counting where it left off") {
  TempDir dir("engine_store_event");
  const std::string path = dir.file("events.db");
  {
    Database db;
    REQUIRE(db.open(path) == Status::Ok);
    EventLog log(db);
    REQUIRE(log.open() == Status::Ok);
    EventRecord a = make_event(5, 1, "before");
    REQUIRE(log.append(a) == Status::Ok);
    CHECK(a.sequence == 1);
  }
  {
    Database db;
    REQUIRE(db.open(path) == Status::Ok);
    EventLog log(db);
    REQUIRE(log.open() == Status::Ok);
    EventRecord b = make_event(5, 2, "after");
    REQUIRE(log.append(b) == Status::Ok);
    CHECK(b.sequence == 2);  // read back from the file, not from a counter that reset
    Seen seen;
    REQUIRE(log.replay(5, 1, &collect_event, &seen) == Status::Ok);
    CHECK(seen.sequences.size() == 2);
  }
}

TEST_CASE("store: projections are read back by tile in key order") {
  Database db;
  REQUIRE(db.open_memory() == Status::Ok);
  EventLog log(db);
  REQUIRE(log.open() == Status::Ok);

  for (u32 i = 0; i < 6; ++i) {
    ProjectionRecord record;
    record.entity = Id128::from_seed(42, i);
    record.tile = i % 2 == 0 ? 100 : 200;
    record.kind = 1;
    record.version = i;
    const std::string payload = "p" + std::to_string(i);
    record.blob = bytes_of(payload);
    REQUIRE(log.upsert_projection(record) == Status::Ok);
  }

  u64 count = 0;
  REQUIRE(log.count_projections(100, count) == Status::Ok);
  CHECK(count == 3);
  REQUIRE(log.count_projections(200, count) == Status::Ok);
  CHECK(count == 3);

  Seen seen;
  REQUIRE(log.projections_by_tile(100, &collect_projection, &seen) == Status::Ok);
  REQUIRE(seen.entities.size() == 3);
  for (const TileId tile : seen.tiles)
    CHECK(tile == 100);
  // Key order, which is what makes a tile load one contiguous scan. SQLite orders the two id
  // halves as signed integers, so the comparison mirrors that rather than Id128's own.
  const auto key_less = [](const Id128& a, const Id128& b) {
    const i64 a_hi = static_cast<i64>(a.hi);
    const i64 b_hi = static_cast<i64>(b.hi);
    if (a_hi != b_hi) return a_hi < b_hi;
    return static_cast<i64>(a.lo) < static_cast<i64>(b.lo);
  };
  CHECK(key_less(seen.entities[0], seen.entities[1]));
  CHECK(key_less(seen.entities[1], seen.entities[2]));

  // A tile nobody wrote to is empty, not an error.
  Seen none;
  REQUIRE(log.projections_by_tile(7, &collect_projection, &none) == Status::Ok);
  CHECK(none.entities.empty());
}

TEST_CASE("store: a projection is replaced in place and follows an entity between tiles") {
  Database db;
  REQUIRE(db.open_memory() == Status::Ok);
  EventLog log(db);
  REQUIRE(log.open() == Status::Ok);

  const Id128 entity = Id128::from_seed(1, 1);
  ProjectionRecord record;
  record.entity = entity;
  record.tile = 10;
  record.kind = 3;
  record.version = 1;
  record.blob = bytes_of("alive");
  REQUIRE(log.upsert_projection(record) == Status::Ok);

  record.version = 2;
  record.blob = bytes_of("hurt");
  REQUIRE(log.upsert_projection(record) == Status::Ok);

  ProjectionRecord loaded;
  REQUIRE(log.load_projection(entity, 3, loaded) == Status::Ok);
  CHECK(loaded.version == 2);
  CHECK(loaded.tile == 10);
  CHECK(std::string(reinterpret_cast<const char*>(loaded.blob.data()), loaded.blob.size()) ==
        "hurt");

  u64 count = 0;
  REQUIRE(log.count_projections(10, count) == Status::Ok);
  CHECK(count == 1);

  // Moving tiles is a delete and an insert, because the tile is part of the key; one row, in
  // the new tile.
  record.tile = 11;
  record.version = 3;
  record.blob = bytes_of("moved");
  REQUIRE(log.upsert_projection(record) == Status::Ok);
  REQUIRE(log.count_projections(10, count) == Status::Ok);
  CHECK(count == 0);
  REQUIRE(log.count_projections(11, count) == Status::Ok);
  CHECK(count == 1);
  REQUIRE(log.load_projection(entity, 3, loaded) == Status::Ok);
  CHECK(loaded.tile == 11);
  CHECK(loaded.version == 3);

  // A different kind on the same entity is a separate row.
  record.kind = 4;
  REQUIRE(log.upsert_projection(record) == Status::Ok);
  REQUIRE(log.count_projections(11, count) == Status::Ok);
  CHECK(count == 2);

  REQUIRE(log.erase_projection(entity, 3) == Status::Ok);
  CHECK(log.load_projection(entity, 3, loaded) == Status::NotFound);
  REQUIRE(log.count_projections(11, count) == Status::Ok);
  CHECK(count == 1);

  CHECK(log.load_projection(Id128::from_seed(9, 9), 1, loaded) == Status::NotFound);
}

TEST_CASE("store: a snapshot round-trips a tile's projections and bounds replay") {
  Database db;
  REQUIRE(db.open_memory() == Status::Ok);
  EventLog log(db);
  REQUIRE(log.open() == Status::Ok);

  Vector<std::string> payloads;
  payloads.reserve(16);
  for (u32 i = 0; i < 16; ++i) {
    payloads.push_back(std::string(64 + i, static_cast<char>('a' + (i % 26))));
    ProjectionRecord record;
    record.entity = Id128::from_seed(11, i);
    record.tile = 77;
    record.kind = i % 3;
    record.version = i + 1;
    record.blob = bytes_of(payloads[i]);
    REQUIRE(log.insert_projection(record) == Status::Ok);
  }
  for (u32 i = 0; i < 5; ++i) {
    EventRecord event = make_event(77, i, "e");
    REQUIRE(log.append(event) == Status::Ok);
  }

  SnapshotInfo info;
  REQUIRE(log.snapshot(77, 4242, 99'000'000, info) == Status::Ok);
  CHECK(info.record_count == 16);
  CHECK(info.sequence == 5);  // the last event the snapshot covers
  CHECK(info.sim_tick == 4242);
  CHECK(info.blob_bytes > 16 * 64);

  Seen seen;
  SnapshotInfo read;
  REQUIRE(log.load_snapshot(77, read, &collect_projection, &seen) == Status::Ok);
  CHECK(read.record_count == 16);
  CHECK(read.sequence == info.sequence);
  CHECK(read.game_time_us == 99'000'000);
  REQUIRE(seen.entities.size() == 16);
  CHECK(seen.versions[0] >= 1);
  CHECK(seen.payloads[0].size() >= 64);

  // Load: wipe the tile, restore the snapshot, replay only what came after it.
  REQUIRE(db.exec("DELETE FROM projections WHERE tile=77") == Status::Ok);
  u64 count = 0;
  REQUIRE(log.count_projections(77, count) == Status::Ok);
  CHECK(count == 0);
  SnapshotInfo restored;
  REQUIRE(log.restore_snapshot(77, restored) == Status::Ok);
  REQUIRE(log.count_projections(77, count) == Status::Ok);
  CHECK(count == 16);
  CHECK(restored.sequence == info.sequence);

  Seen tail;
  REQUIRE(log.replay(77, restored.sequence + 1, &collect_event, &tail) == Status::Ok);
  CHECK(tail.sequences.empty());  // the snapshot covers everything written so far

  EventRecord later = make_event(77, 9, "after the snapshot");
  REQUIRE(log.append(later) == Status::Ok);
  Seen after;
  REQUIRE(log.replay(77, restored.sequence + 1, &collect_event, &after) == Status::Ok);
  REQUIRE(after.sequences.size() == 1);
  CHECK(after.payloads[0] == "after the snapshot");

  // A tile with no snapshot says so.
  SnapshotInfo missing;
  CHECK(log.load_snapshot(1234, missing, &collect_projection, &seen) == Status::NotFound);

  // Snapshotting again replaces the old one rather than accumulating.
  SnapshotInfo second;
  REQUIRE(log.snapshot(77, 4243, 100'000'000, second) == Status::Ok);
  CHECK(second.sequence == 6);
  Statement stmt;
  REQUIRE(db.prepare("SELECT count(*) FROM snapshots WHERE tile=77", stmt) == Status::Ok);
  bool row = false;
  REQUIRE(stmt.step(row) == Status::Ok);
  CHECK(stmt.column_i64(0) == 1);
}

// store.md, "Migrations": table version 2 added `events.payload_version`. A file a version 1 build
// wrote — the tables as that build created them, at user_version 1 — opens, migrates in one step,
// reads every old event as payload version 1, and takes new ones at the version they say.
TEST_CASE("store: a version 1 file migrates, and its events read as payload version 1") {
  TempDir dir("engine_store_event");
  const std::string path = dir.file("v1.db");
  {
    Database db;
    REQUIRE(db.open(path) == Status::Ok);
    // What a version 1 build created, verbatim.
    REQUIRE(db.exec("CREATE TABLE events (tile INTEGER NOT NULL, seq INTEGER NOT NULL, sim_tick "
                    "INTEGER NOT NULL, game_time INTEGER NOT NULL, type INTEGER NOT NULL, depth "
                    "INTEGER NOT NULL, origin INTEGER NOT NULL, subject_hi INTEGER NOT NULL, "
                    "subject_lo INTEGER NOT NULL, cause INTEGER NOT NULL, payload BLOB, PRIMARY "
                    "KEY (tile, seq)) WITHOUT ROWID;"
                    "CREATE TABLE projections (tile INTEGER NOT NULL, entity_hi INTEGER NOT NULL, "
                    "entity_lo INTEGER NOT NULL, kind INTEGER NOT NULL, version INTEGER NOT NULL, "
                    "blob BLOB, PRIMARY KEY (tile, entity_hi, entity_lo, kind)) WITHOUT ROWID;"
                    "CREATE INDEX projections_by_entity ON projections(entity_hi, entity_lo, kind);"
                    "CREATE TABLE snapshots (tile INTEGER PRIMARY KEY, seq INTEGER NOT NULL, "
                    "sim_tick INTEGER NOT NULL, game_time INTEGER NOT NULL, record_count INTEGER "
                    "NOT NULL, blob BLOB NOT NULL);"
                    "INSERT INTO events VALUES (4, 1, 30, 500000, 7, 0, 0, 1, 2, 0, x'7b7d');"
                    "INSERT INTO events VALUES (4, 2, 60, 1000000, 7, 0, 0, 1, 2, 0, x'7b7d');") ==
            Status::Ok);
    REQUIRE(db.set_user_version(1) == Status::Ok);
  }
  Database db;
  REQUIRE(db.open(path) == Status::Ok);
  EventLog log(db);
  REQUIRE(log.open() == Status::Ok);
  i32 version = 0;
  REQUIRE(db.user_version(version) == Status::Ok);
  CHECK(version == 2);
  CHECK(EventLog::schema_version() == 2);

  struct Versions {
    Vector<u16> seen;
    static void visit(const EventRecord& record, void* user) {
      static_cast<Versions*>(user)->seen.push_back(record.payload_version);
    }
  };
  Versions old;
  REQUIRE(log.replay(4, 1, &Versions::visit, &old) == Status::Ok);
  REQUIRE(old.seen.size() == 2);
  CHECK(old.seen[0] == 1);
  CHECK(old.seen[1] == 1);

  // A new event says its own version, and reads back through every reader with it.
  EventRecord upcast = make_event(4, 7, "{\"v\":3}");
  upcast.payload_version = 3;
  REQUIRE(log.append(upcast) == Status::Ok);
  CHECK(upcast.sequence == 3);
  Versions replayed;
  REQUIRE(log.replay(4, 3, &Versions::visit, &replayed) == Status::Ok);
  REQUIRE(replayed.seen.size() == 1);
  CHECK(replayed.seen[0] == 3);
  Versions scanned;
  REQUIRE(log.scan(nullptr, 0, 10, &Versions::visit, &scanned) == Status::Ok);
  REQUIRE(scanned.seen.size() == 3);
  CHECK(scanned.seen[2] == 3);
  Versions visited;
  REQUIRE(log.visit_events(&Versions::visit, &visited) == Status::Ok);
  CHECK(visited.seen.size() == 3);
}

TEST_CASE("store: origins have names") {
  CHECK(std::string_view(origin_name(EventOrigin::Deterministic)) == "deterministic");
  CHECK(std::string_view(origin_name(EventOrigin::Llm)) == "llm");
}

// store.md, "Two connections, one file": engine-host kept one connection for the write-back's
// events and the world another for its tiles, and the world's snapshot trusted its own append
// cache for the sequence it covers. Events the other connection appended to the tile after that
// were then claimed by no snapshot — and a world loaded from a save, whose cache starts empty,
// wrote a different sequence than the run that never stopped. A snapshot reads the file.
TEST_CASE("store: a snapshot covers events another connection appended to its tile") {
  TempDir dir("engine_store_event");
  const std::string path = dir.file("world.db");
  Database a;
  Database b;
  REQUIRE(a.open(path) == Status::Ok);
  REQUIRE(b.open(path) == Status::Ok);
  EventLog world(a);
  EventLog writer(b);
  REQUIRE(world.open() == Status::Ok);
  REQUIRE(writer.open() == Status::Ok);

  EventRecord first = make_event(3, 1, "one");
  REQUIRE(world.append(first) == Status::Ok);
  SnapshotInfo before;
  REQUIRE(world.snapshot(3, 10, 10, before) == Status::Ok);
  CHECK(before.sequence == 1);

  // The other connection appends twice to the same tile.
  EventRecord second = make_event(3, 2, "two");
  EventRecord third = make_event(3, 3, "three");
  REQUIRE(writer.append(second) == Status::Ok);
  REQUIRE(writer.append(third) == Status::Ok);
  CHECK(third.sequence == 3);

  SnapshotInfo after;
  REQUIRE(world.snapshot(3, 20, 20, after) == Status::Ok);
  CHECK(after.sequence == 3);
  // And this connection's next append follows them instead of colliding with one.
  EventRecord fourth = make_event(3, 4, "four");
  REQUIRE(world.append(fourth) == Status::Ok);
  CHECK(fourth.sequence == 4);
}

namespace {

// SQLite's commit hook (set through `Database::handle()`, the connection the wrapper hands out):
// returning non-zero turns the COMMIT into a rollback, as a full disk or a lock held past the busy
// timeout would refuse it. SQLite's own public API, so the store carries no hook for its tests.
int refuse_commit(void*) { return 1; }

void projection_at(EventLog& log, TileId tile, u64 entity, std::string_view blob) {
  ProjectionRecord record;
  record.entity = Id128::from_seed(21, entity);
  record.tile = tile;
  record.kind = 1;
  record.version = entity;
  record.blob = bytes_of(blob);
  REQUIRE(log.upsert_projection(record) == Status::Ok);
}

}  // namespace

// F35 (store.md, "Sequences after a rollback"): the per-tile sequence cache is a count of rows the
// file holds, and a rollback takes rows back. A batch whose COMMIT failed, and a caller's own
// transaction of single appends rolled back, each used to leave the cache past the file, so the
// next append numbered the tile past a gap.
TEST_CASE("store: a failed commit or a rolled-back append leaves no gap in a tile's sequences") {
  Database db;
  REQUIRE(db.open_memory() == Status::Ok);
  EventLog log(db);
  REQUIRE(log.open() == Status::Ok);

  EventRecord first[] = {make_event(5, 1, "one"), make_event(5, 2, "two")};
  REQUIRE(log.append(std::span<EventRecord>(first, 2)) == Status::Ok);
  CHECK(first[1].sequence == 2);

  // The batch's own commit fails: nothing of it is in the file, and the tile's next sequence is the
  // one the batch was given first.
  const u64 rollbacks_before = db.rollbacks();
  sqlite3_commit_hook(db.handle(), &refuse_commit, nullptr);
  EventRecord refused[] = {make_event(5, 3, "refused"), make_event(5, 4, "refused too")};
  CHECK(log.append(std::span<EventRecord>(refused, 2)) != Status::Ok);
  sqlite3_commit_hook(db.handle(), nullptr, nullptr);
  CHECK(refused[1].sequence == 4);  // it was given 3 and 4, which now name nothing
  CHECK(db.rollbacks() > rollbacks_before);
  u64 count = 0;
  REQUIRE(log.count_events(count) == Status::Ok);
  CHECK(count == 2);
  u64 next = 0;
  REQUIRE(log.next_sequence(5, next) == Status::Ok);
  CHECK(next == 3);
  EventRecord third = make_event(5, 5, "three");
  REQUIRE(log.append(third) == Status::Ok);
  CHECK(third.sequence == 3);

  // A tick's own transaction around single appends, rolled back by its owner: the log never sees
  // the rollback except through the connection's count.
  {
    Transaction tick;
    REQUIRE(db.begin(tick, true) == Status::Ok);
    EventRecord a = make_event(5, 6, "taken back");
    EventRecord b = make_event(5, 7, "taken back too");
    REQUIRE(log.append(a) == Status::Ok);
    REQUIRE(log.append(b) == Status::Ok);
    CHECK(a.sequence == 4);
    CHECK(b.sequence == 5);
    tick.rollback();
  }
  EventRecord fourth = make_event(5, 8, "four");
  REQUIRE(log.append(fourth) == Status::Ok);
  CHECK(fourth.sequence == 4);

  Seen seen;
  REQUIRE(log.replay(5, 1, &collect_event, &seen) == Status::Ok);
  REQUIRE(seen.sequences.size() == 4);
  for (u32 i = 0; i < 4; ++i)
    CHECK(seen.sequences[i] == i + 1);
  CHECK(seen.payloads[2] == "three");
  CHECK(seen.payloads[3] == "four");
}

// F35: a snapshot's sequence, the projections it packs and the row it writes are one transaction of
// its own. The race that made it one (another connection writing between the statements) cannot be
// staged on one thread without a hook in the store; what a case can hold is that it is a
// transaction: inside a caller's, which the store does not nest, it is refused and writes nothing.
TEST_CASE("store: a snapshot is one transaction of its own") {
  Database db;
  REQUIRE(db.open_memory() == Status::Ok);
  EventLog log(db);
  REQUIRE(log.open() == Status::Ok);
  projection_at(log, 4, 1, "one");
  EventRecord event = make_event(4, 1, "e");
  REQUIRE(log.append(event) == Status::Ok);

  {
    Transaction outer;
    REQUIRE(db.begin(outer, true) == Status::Ok);
    SnapshotInfo refused;
    CHECK(log.snapshot(4, 1, 1, refused) == Status::InvalidArgument);
    CHECK(refused.record_count == 0);
    outer.rollback();
  }
  SnapshotInfo none;
  CHECK(log.load_snapshot(4, none, nullptr, nullptr) == Status::NotFound);

  SnapshotInfo info;
  REQUIRE(log.snapshot(4, 2, 2, info) == Status::Ok);
  CHECK(info.sequence == 1);
  CHECK(info.record_count == 1);
  SnapshotInfo read;
  REQUIRE(log.load_snapshot(4, read, nullptr, nullptr) == Status::Ok);
  CHECK(read.sequence == 1);
  CHECK(read.sim_tick == 2);
}

// F35 (store.md, "Restoring a snapshot"): a restore leaves the tile exactly as the snapshot has it.
// It used to write the snapshot's rows over the table and leave the rest: a projection that came
// into the tile after the snapshot stayed, and an entity that left the tile since was filed twice,
// once under each tile, against "one (entity, kind) is one row".
TEST_CASE("store: restoring a snapshot leaves the tile exactly as the snapshot has it") {
  Database db;
  REQUIRE(db.open_memory() == Status::Ok);
  EventLog log(db);
  REQUIRE(log.open() == Status::Ok);
  projection_at(log, 30, 1, "stays");
  projection_at(log, 30, 2, "leaves");
  projection_at(log, 31, 9, "elsewhere");  // another tile's row, which the restore never touches
  SnapshotInfo info;
  REQUIRE(log.snapshot(30, 1, 1, info) == Status::Ok);
  REQUIRE(info.record_count == 2);

  // Since the snapshot: entity 1 changed in place, entity 2 moved to tile 31, entity 3 came in.
  projection_at(log, 30, 1, "changed");
  projection_at(log, 31, 2, "moved");
  projection_at(log, 30, 3, "came in");

  // A restore that fails changes nothing, the rows it cleared first included: tile 31 has rows and
  // no snapshot, so its restore clears them and then finds nothing to write.
  SnapshotInfo missing;
  CHECK(log.restore_snapshot(31, missing) == Status::NotFound);
  u64 count = 0;
  REQUIRE(log.count_projections(31, count) == Status::Ok);
  CHECK(count == 2);

  SnapshotInfo restored;
  REQUIRE(log.restore_snapshot(30, restored) == Status::Ok);
  CHECK(restored.sequence == info.sequence);

  Seen tile;
  REQUIRE(log.projections_by_tile(30, &collect_projection, &tile) == Status::Ok);
  REQUIRE(tile.entities.size() == 2);
  ProjectionRecord loaded;
  REQUIRE(log.load_projection(Id128::from_seed(21, 1), 1, loaded) == Status::Ok);
  CHECK(loaded.tile == 30);
  CHECK(std::string(reinterpret_cast<const char*>(loaded.blob.data()), loaded.blob.size()) ==
        "stays");
  REQUIRE(log.load_projection(Id128::from_seed(21, 2), 1, loaded) == Status::Ok);
  CHECK(loaded.tile == 30);
  CHECK(std::string(reinterpret_cast<const char*>(loaded.blob.data()), loaded.blob.size()) ==
        "leaves");
  CHECK(log.load_projection(Id128::from_seed(21, 3), 1, loaded) == Status::NotFound);

  // Tile 31 holds its own row and no longer the entity that came back.
  REQUIRE(log.count_projections(31, count) == Status::Ok);
  CHECK(count == 1);
  REQUIRE(log.load_projection(Id128::from_seed(21, 9), 1, loaded) == Status::Ok);
  CHECK(loaded.tile == 31);
  u64 total = 0;
  Statement rows;
  REQUIRE(db.prepare("SELECT count(*) FROM projections", rows) == Status::Ok);
  bool row = false;
  REQUIRE(rows.step(row) == Status::Ok);
  REQUIRE(row);
  total = static_cast<u64>(rows.column_i64(0));
  CHECK(total == 3);
}

namespace {

struct Dump {
  Vector<std::string> rows;
};

void dump_event(const EventRecord& r, void* user) {
  static_cast<Dump*>(user)->rows.push_back(
      "e " + std::to_string(r.tile) + ":" + std::to_string(r.sequence) + " t" +
      std::to_string(r.sim_tick) + " " +
      std::string(reinterpret_cast<const char*>(r.payload.data()), r.payload.size()));
}

void dump_projection(const ProjectionRecord& r, void* user) {
  char hex[Id128::k_hex_length + 1];
  r.entity.to_hex(hex);
  static_cast<Dump*>(user)->rows.push_back(
      "p " + std::to_string(r.tile) + ":" + hex + ":" + std::to_string(r.kind) + " " +
      std::string(reinterpret_cast<const char*>(r.blob.data()), r.blob.size()));
}

void dump_snapshot(const SnapshotInfo& info, std::span<const u8> blob, void* user) {
  static_cast<Dump*>(user)->rows.push_back(
      "s " + std::to_string(info.tile) + ":" + std::to_string(info.sequence) + " n" +
      std::to_string(info.record_count) + " b" + std::to_string(blob.size()));
}

}  // namespace

// The whole store in key order (store.md, "Reading the whole store"): what the persistent-state
// hash reads. The order is the tables' keys, never the order the rows were written in, so two
// stores holding the same rows written in different orders read the same.
TEST_CASE("store: the whole store is visited in key order, whatever order it was written in") {
  auto fill = [](EventLog& log, bool reversed) {
    const TileId tiles[3] = {9, 2, 5};
    for (u32 k = 0; k < 3; ++k) {
      const TileId tile = tiles[reversed ? 2 - k : k];
      for (u32 i = 0; i < 3; ++i) {
        EventRecord e = make_event(tile, i, "p");
        REQUIRE(log.append(e) == Status::Ok);
        ProjectionRecord p;
        p.entity = Id128::from_seed(tile, reversed ? 2 - i : i);
        p.tile = tile;
        p.kind = 1;
        p.blob = bytes_of("blob");
        REQUIRE(log.upsert_projection(p) == Status::Ok);
      }
      SnapshotInfo info;
      REQUIRE(log.snapshot(tile, 1, 1, info) == Status::Ok);
    }
  };
  Dump dumps[2];
  for (u32 pass = 0; pass < 2; ++pass) {
    Database db;
    REQUIRE(db.open_memory() == Status::Ok);
    EventLog log(db);
    REQUIRE(log.open() == Status::Ok);
    fill(log, pass == 1);
    REQUIRE(log.visit_events(&dump_event, &dumps[pass]) == Status::Ok);
    REQUIRE(log.visit_projections(&dump_projection, &dumps[pass]) == Status::Ok);
    REQUIRE(log.visit_snapshots(&dump_snapshot, &dumps[pass]) == Status::Ok);
  }
  REQUIRE(dumps[0].rows.size() == 9 + 9 + 3);
  CHECK(dumps[0].rows[0].rfind("e 2:1 ", 0) == 0);
  CHECK(dumps[0].rows[8].rfind("e 9:3 ", 0) == 0);
  CHECK(dumps[0].rows[18].rfind("s 2:3 n3 b", 0) == 0);
  CHECK(dumps[0].rows[20].rfind("s 9:3 n3 b", 0) == 0);
  for (u32 i = 0; i < dumps[0].rows.size(); ++i) {
    CAPTURE(i);
    CHECK(dumps[0].rows[i] == dumps[1].rows[i]);
  }
  Database closed;
  EventLog nothing(closed);
  CHECK(nothing.visit_events(&dump_event, nullptr) == Status::NotOpen);
}

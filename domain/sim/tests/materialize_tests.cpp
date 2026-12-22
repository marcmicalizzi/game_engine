// The materialization driver (domain/sim/materialize.h; docs/subsystems/sim.md, "The driver"):
// the walk, its order, what is skipped and why, incremental passes, tiles, write-back, and the
// hooks' order. The world here is a fake that keeps plain structs, because the driver's contract is
// what it hands the hooks; the entity store's hook is tested against flecs in domain/ecs.
#include <core/json/json.h>
#include <core/log/log.h>
#include <core/memory/memory.h>
#include <core/schema/materialize.h>
#include <domain/doc/document.h>
#include <domain/doc/partition.h>
#include <domain/sim/materialize.h>
#include <domain/sim/scheduler.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <map>
#include <schemas/sim_world.h>
#include <string>
#include <utility>
#include <vector>

using namespace engine;
using namespace engine::sim;
namespace t = engine::sim::test;

namespace {

const char* const k_crate = "engine.sim.test.Crate";
const char* const k_shelf = "engine.sim.test.Shelf";
const char* const k_fact = "engine.sim.test.Fact";

Id128 id_of(u64 n) { return Id128::from_parts(0x5151, n); }

JsonValue vec3(f64 x, f64 y, f64 z) {
  JsonValue v = JsonValue::array();
  v.push_back(JsonValue(x));
  v.push_back(JsonValue(y));
  v.push_back(JsonValue(z));
  return v;
}

JsonValue props(std::initializer_list<std::pair<const char*, JsonValue>> list) {
  JsonValue out = JsonValue::object();
  for (const auto& [key, value] : list)
    out.set(key, value);
  return out;
}

// A world that keeps what the hooks were handed. One entity per record, keyed by the record's id
// exactly as the entity store keys its entities, and the handles are its own numbers.
struct FakeWorld {
  struct Entity {
    u64 handle = 0;
    Id128 parent;
    u8 tier = 0;
    u32 writes = 0;
    t::Body body;
    t::Label label;
  };
  std::map<Id128, Entity> entities;
  std::map<u64, Id128> by_handle;
  u64 next_handle = 1;
  bool has_label = true;
  std::vector<WriteBackChange> pending;
  std::vector<std::string>* log = nullptr;
  // With `knowing`, the target says what it last knew of a record's position (row 0), as the entity
  // store does of every row; `asked` and `returned` are the records it was asked about and handed
  // back. What it is handed back it says again (`pending`), or keeps to itself (`quiet`).
  bool knowing = false;
  std::map<Id128, JsonValue> known;
  std::vector<Id128> asked;
  std::vector<Id128> returned;
  std::map<Id128, WriteBackChange> said;
  std::map<Id128, WriteBackChange> quiet;

  static EntityHandle materialize(void* context, const EntityRecord& record, u8 tier) {
    auto* self = static_cast<FakeWorld*>(context);
    if (record.source == nullptr) return {};
    const RecordSource& source = *record.source;
    Entity& e = self->entities[record.entity];
    if (e.handle == 0) {
      e.handle = self->next_handle++;
      self->by_handle[e.handle] = record.entity;
    }
    self->quiet.erase(record.entity);
    e.parent = source.parent;
    e.tier = tier;
    ++e.writes;
    for (u32 i = 0; i < source.mapping->fields.size(); ++i) {
      const schema::MaterializeField& row = source.mapping->fields[i];
      void* component = row.component == &schema::type_of<t::Body>() ? static_cast<void*>(&e.body)
                                                                     : static_cast<void*>(&e.label);
      schema::ReadContext ctx;
      REQUIRE(schema::read_mapped(row, *row.component->find_field(row.field), component,
                                  *source.values[i], ctx));
    }
    return EntityHandle{e.handle};
  }
  static void dematerialize(void* context, EntityHandle handle, LeaveReason) {
    auto* self = static_cast<FakeWorld*>(context);
    if (self->log != nullptr) self->log->push_back("world");
    const auto it = self->by_handle.find(handle.value);
    if (it == self->by_handle.end()) return;
    self->entities.erase(it->second);
    self->by_handle.erase(it);
  }
  static bool has_component(void* context, const schema::TypeInfo& component) {
    auto* self = static_cast<FakeWorld*>(context);
    return &component != &schema::type_of<t::Label>() || self->has_label;
  }
  static EntityHandle resolve(void* context, const Id128& id) {
    auto* self = static_cast<FakeWorld*>(context);
    const auto it = self->entities.find(id);
    return it != self->entities.end() ? EntityHandle{it->second.handle} : EntityHandle{};
  }
  static void collect(void* context, Vector<WriteBackChange>& out) {
    auto* self = static_cast<FakeWorld*>(context);
    if (self->knowing) {
      std::sort(self->pending.begin(), self->pending.end(),
                [](const WriteBackChange& a, const WriteBackChange& b) {
                  return a.record < b.record;
                });
      self->said.clear();
      for (const WriteBackChange& change : self->pending)
        self->said[change.record] = change;
    }
    for (WriteBackChange& change : self->pending)
      out.push_back(std::move(change));
    self->pending.clear();
  }
  static bool knew(void* context, const Id128& record, u32 row, const JsonValue& value) {
    auto* self = static_cast<FakeWorld*>(context);
    REQUIRE(row == 0);
    self->asked.push_back(record);
    return self->known.at(record) == value;
  }
  static void put_back(void* context, const Id128& record, u32 row, PutBack why) {
    auto* self = static_cast<FakeWorld*>(context);
    REQUIRE(row == 0);
    if (why == PutBack::Ask) {
      const auto it = self->quiet.find(record);
      if (it == self->quiet.end()) return;
      self->pending.push_back(it->second);
      self->quiet.erase(it);
      return;
    }
    self->returned.push_back(record);
    if (why == PutBack::Refused) {
      self->pending.push_back(self->said.at(record));
    } else {
      self->quiet[record] = self->said.at(record);
    }
  }

  MaterializationHooks hooks() {
    MaterializationHooks row;
    row.name = "fake";
    row.context = this;
    row.materialize = &materialize;
    row.dematerialize = &dematerialize;
    return row;
  }
  MaterializeTarget target() {
    MaterializeTarget target;
    target.context = this;
    target.name = "fake";
    target.has_component = &has_component;
    target.resolve = &resolve;
    target.collect_writeback = &collect;
    if (knowing) {
      target.knew = &knew;
      target.put_back = &put_back;
    }
    return target;
  }
};

// A scheduler, a fake world with its hooks registered first, and the driver bound to both.
struct Rig {
  SimScheduler scheduler;
  FakeWorld world;
  Materializer driver;

  explicit Rig(u8 tier = 0) : driver(scheduler, config(tier)) {
    scheduler.add_hooks(world.hooks());
    driver.set_target(world.target());
  }
  static MaterializeConfig config(u8 tier) {
    MaterializeConfig c;
    c.tier = tier;
    return c;
  }
};

doc::Document base_document() {
  doc::Document d;
  d.add_layer("base", doc::LayerRole::Base);
  return d;
}

void create(doc::Document& d, u64 n, const char* type, u64 parent = 0, JsonValue initial = {}) {
  Vector<doc::Diagnostic> diagnostics;
  const bool ok = d.apply(
      doc::cmd_create(id_of(n), type, parent != 0 ? id_of(parent) : Id128{}, std::move(initial)),
      nullptr, &diagnostics);
  REQUIRE_MESSAGE(ok, (diagnostics.empty() ? std::string() : diagnostics[0].message));
}

// Ids chosen so that id order is not depth order: a child with a smaller id than its parent is
// what makes "parents before children" a rule the test can see being kept.
//
//   S 50 Shelf (root)     B 20 Crate (root)
//   └ A 10 Crate          F  1 Fact (root, document-only)
//     └ C 5 Crate
doc::Document yard() {
  doc::Document d = base_document();
  create(d, 50, k_shelf, 0, props({{"position", vec3(1, 0, 1)}}));
  create(d, 20, k_crate, 0, props({{"position", vec3(2, 0, 0)}, {"label", JsonValue("b")}}));
  create(d, 10, k_crate, 50, props({{"position", vec3(3, 0, 0)}}));
  create(d, 5, k_crate, 10, props({{"speed", JsonValue(72.0)}}));
  create(d, 1, k_fact, 0, props({{"claim", JsonValue("the yard is old")}}));
  return d;
}

const MaterializedType* type_row(const MaterializeReport& report, const char* type) {
  for (const MaterializedType& row : report.types) {
    if (row.type == type) return &row;
  }
  return nullptr;
}

// Commits a write-back the way a session would: one transaction, the batch's attribution.
struct DocumentSink {
  doc::Document* document = nullptr;
  u32 commits = 0;
  static bool commit(void* context, const WriteBackBatch& batch) {
    auto* self = static_cast<DocumentSink*>(context);
    doc::Transaction transaction = self->document->begin(batch.attribution);
    for (const doc::Command& command : batch.commands) {
      if (!transaction.apply(command)) return false;
    }
    ++self->commits;
    return transaction.commit();
  }
};

}  // namespace

TEST_CASE("sim: the driver materializes parents before children, then by id, the same every run") {
  Vector<Id128> orders[2];
  u64 hashes[2] = {};
  for (u32 run = 0; run < 2; ++run) {
    doc::Document d = yard();
    Rig rig;
    const MaterializeReport report = rig.driver.materialize(d);
    CHECK(report.full);
    CHECK(report.visited == 5);
    CHECK(report.created == 4);
    CHECK(report.skipped == 1);
    CHECK(report.live == 4);
    CHECK(report.orphans == 0);
    for (const Id128& id : rig.driver.last_order())
      orders[run].push_back(id);
    hashes[run] = rig.driver.last_order_hash();

    // Depth 0 in id order (B 20, S 50), then A 10, then C 5.
    REQUIRE(orders[run].size() == 4);
    CHECK(orders[run][0] == id_of(20));
    CHECK(orders[run][1] == id_of(50));
    CHECK(orders[run][2] == id_of(10));
    CHECK(orders[run][3] == id_of(5));

    // What the hooks were handed: the composed property, or the type's default converted from km/h.
    const FakeWorld::Entity& a = rig.world.entities.at(id_of(10));
    CHECK(a.parent == id_of(50));
    CHECK(a.body.position == Vec3{3.0f, 0.0f, 0.0f});
    CHECK(a.body.speed == doctest::Approx(10.0f));  // the default 36 km/h
    CHECK(a.label.text == "crate");                 // the default label
    CHECK(rig.world.entities.at(id_of(5)).body.speed == doctest::Approx(20.0f));
    CHECK(rig.world.entities.at(id_of(20)).label.text == "b");
    CHECK(rig.world.entities.at(id_of(20)).parent.is_null());

    const MaterializedType* crates = type_row(report, k_crate);
    REQUIRE(crates != nullptr);
    CHECK(crates->mapped);
    CHECK(crates->records == 3);
    CHECK(crates->materialized == 3);
    const MaterializedType* facts = type_row(report, k_fact);
    REQUIRE(facts != nullptr);
    CHECK_FALSE(facts->mapped);
    CHECK(facts->skipped == 1);
    CHECK(facts->reason == SkipReason::NoMapping);
  }
  CHECK(orders[0] == orders[1]);
  CHECK(hashes[0] == hashes[1]);
  // Pinned: the order is a function of the document alone, so its hash is a constant of this test.
  CHECK(hashes[0] == 14571387425004446014ull);
}

TEST_CASE("sim: later passes follow the change feed, and an unchanged record costs no hook call") {
  doc::Document d = yard();
  Rig rig;
  rig.driver.materialize(d);
  const u64 calls = rig.driver.stats().hook_calls;
  CHECK(calls == 4);

  // Nothing changed: nothing visited, no hook called.
  MaterializeReport again = rig.driver.materialize(d);
  CHECK_FALSE(again.full);
  CHECK(again.visited == 0);
  CHECK(rig.driver.stats().hook_calls == calls);
  CHECK(again.live == 4);

  // One property of one record: that record, and only it.
  REQUIRE(d.apply(doc::cmd_set(id_of(10), "position", vec3(9, 0, 0)), nullptr, nullptr));
  MaterializeReport changed = rig.driver.materialize(d);
  CHECK_FALSE(changed.full);
  CHECK(changed.visited == 1);
  CHECK(changed.updated == 1);
  CHECK(rig.driver.stats().hook_calls == calls + 1);
  CHECK(rig.world.entities.at(id_of(10)).body.position == Vec3{9.0f, 0.0f, 0.0f});
  CHECK(rig.world.entities.at(id_of(10)).writes == 2);
  CHECK(rig.world.entities.at(id_of(20)).writes == 1);

  // A deletion dematerializes; a creation creates; a document-only record is visited and skipped.
  REQUIRE(d.apply(doc::cmd_delete(id_of(20)), nullptr, nullptr));
  create(d, 30, k_crate);
  create(d, 2, k_fact);
  MaterializeReport third = rig.driver.materialize(d);
  CHECK(third.dematerialized == 1);
  CHECK(third.created == 1);
  CHECK(third.skipped == 1);
  CHECK(third.live == 4);
  CHECK(rig.world.entities.count(id_of(20)) == 0);
  CHECK(rig.world.entities.count(id_of(30)) == 1);
  CHECK(rig.driver.stats().hook_calls == calls + 2);
}

TEST_CASE("sim: a record the world cannot hold is skipped whole, and the report says why") {
  SUBCASE("a tier the mapping does not materialize at, and the orphan it leaves") {
    doc::Document d = yard();
    Rig rig(2);  // shelves materialize at LOD0 and LOD1 only
    const MaterializeReport report = rig.driver.materialize(d);
    const MaterializedType* shelves = type_row(report, k_shelf);
    REQUIRE(shelves != nullptr);
    CHECK(shelves->skipped == 1);
    CHECK(shelves->reason == SkipReason::Tier);
    CHECK(report.live == 3);
    // A's parent has no entity, so A is an orphan until it does.
    CHECK(report.orphans == 1);
    CHECK(rig.world.entities.at(id_of(10)).parent == id_of(50));  // what the hook was told
  }
  SUBCASE("a component this world does not have") {
    doc::Document d = yard();
    Rig rig;
    rig.world.has_label = false;
    const MaterializeReport report = rig.driver.materialize(d);
    const MaterializedType* crates = type_row(report, k_crate);
    REQUIRE(crates != nullptr);
    CHECK(crates->skipped == 3);
    CHECK(crates->reason == SkipReason::MissingComponent);
    CHECK(crates->detail == "engine.sim.test.Label");
    CHECK(report.live == 1);  // the shelf, which needs no label
    // Listed by id, in walk order: the fact (id 1, no mapping) first, then the crates.
    REQUIRE(report.skips.size() == 4);
    CHECK(report.skips[0].reason == SkipReason::NoMapping);
    CHECK(report.skips[1].id == id_of(5));
    CHECK(report.skips[1].reason == SkipReason::MissingComponent);
  }
  SUBCASE("a world with no entity store") {
    doc::Document d = yard();
    SimScheduler scheduler;
    Materializer driver(scheduler);
    const MaterializeReport report = driver.materialize(d);
    CHECK(report.live == 0);
    CHECK(report.skipped == 5);
    CHECK(type_row(report, k_crate)->reason == SkipReason::NoEntityStore);
  }
  SUBCASE("a type this build has never heard of") {
    doc::Document d = base_document();
    create(d, 7, "engine.nowhere.Thing");
    Rig rig;
    const MaterializeReport report = rig.driver.materialize(d);
    REQUIRE(report.types.size() == 1);
    CHECK(report.types[0].reason == SkipReason::UnknownType);
  }
}

TEST_CASE("sim: a tile is materialized on its own, and a parent in another tile relinks") {
  doc::Document d;
  d.add_layer("base", doc::LayerRole::Base);
  doc::LayerPartition partition;
  partition.tile_size = 10.0;
  d.set_layer_partition(0, partition);
  // A shelf in tile (0, 0) and its crate in tile (1, 0); a loose crate in tile (1, 0).
  create(d, 50, k_shelf, 0, props({{"position", vec3(5, 0, 5)}}));
  create(d, 10, k_crate, 50, props({{"position", vec3(15, 0, 5)}}));
  create(d, 11, k_crate, 0, props({{"position", vec3(12, 0, 1)}}));

  Rig rig;
  MaterializeReport east = rig.driver.materialize(d, MaterializeScope::of_tile({1, 0}));
  CHECK(east.visited == 2);
  CHECK(east.created == 2);
  CHECK(east.orphans == 1);  // the crate whose shelf is in the other tile
  CHECK_FALSE(rig.driver.holds(id_of(50)));

  MaterializeReport west = rig.driver.materialize(d, MaterializeScope::of_tile({0, 0}));
  CHECK(west.visited == 1);
  CHECK(west.created == 1);
  CHECK(west.relinked == 1);
  CHECK(west.orphans == 0);
  CHECK(rig.world.entities.at(id_of(10)).writes == 2);

  // A whole pass afterwards finds everything in sync.
  MaterializeReport whole = rig.driver.materialize(d);
  CHECK(whole.full);
  CHECK(whole.unchanged == 3);
  CHECK(whole.created + whole.updated == 0);

  // A crate moved to another tile leaves the tile it was filed under.
  REQUIRE(d.apply(doc::cmd_set(id_of(11), "position", vec3(-3, 0, 1)), nullptr, nullptr));
  MaterializeReport moved = rig.driver.materialize(d, MaterializeScope::of_tile({1, 0}));
  CHECK(moved.dematerialized == 1);
  CHECK_FALSE(rig.driver.holds(id_of(11)));
}

TEST_CASE("sim: a tile is dematerialized on its own, and its children elsewhere wait for it") {
  // The mirror of a tile pass, which a tile that goes inactive needs (docs/subsystems/world.md):
  // only what was filed under the tile goes, deepest first, and a child in another tile whose
  // parent went is an orphan until the parent's tile comes back.
  doc::Document d;
  d.add_layer("base", doc::LayerRole::Base);
  doc::LayerPartition partition;
  partition.tile_size = 10.0;
  d.set_layer_partition(0, partition);
  create(d, 50, k_shelf, 0, props({{"position", vec3(5, 0, 5)}}));    // tile (0, 0)
  create(d, 10, k_crate, 50, props({{"position", vec3(15, 0, 5)}}));  // tile (1, 0), child of 50
  create(d, 11, k_crate, 0, props({{"position", vec3(12, 0, 1)}}));   // tile (1, 0)
  create(d, 12, k_crate, 50, props({{"position", vec3(4, 0, 4)}}));   // tile (0, 0), child of 50

  Rig rig;
  rig.driver.materialize(d, MaterializeScope::of_tile({0, 0}));
  rig.driver.materialize(d, MaterializeScope::of_tile({1, 0}));
  REQUIRE(rig.driver.live() == 4);
  Vector<Id128> west;
  rig.driver.held(MaterializeScope::of_tile({0, 0}), west);
  REQUIRE(west.size() == 2);
  CHECK(west[0] == id_of(12));  // sorted
  CHECK(west[1] == id_of(50));

  std::vector<std::string> log;
  rig.world.log = &log;
  CHECK(rig.driver.dematerialize(MaterializeScope::of_tile({0, 0})) == 2);
  CHECK(log.size() == 2);
  CHECK_FALSE(rig.driver.holds(id_of(50)));
  CHECK_FALSE(rig.driver.holds(id_of(12)));
  CHECK(rig.driver.holds(id_of(10)));
  CHECK(rig.driver.holds(id_of(11)));
  CHECK(rig.world.entities.count(id_of(10)) == 1);

  // The tile comes back: the shelf and its crate are created again, the other tile's crate relinks.
  const MaterializeReport back = rig.driver.materialize(d, MaterializeScope::of_tile({0, 0}));
  CHECK(back.created == 2);
  CHECK(back.relinked == 1);
  CHECK(back.orphans == 0);
  // Dematerializing a tile nothing is filed under is nothing.
  CHECK(rig.driver.dematerialize(MaterializeScope::of_tile({7, 7})) == 0);
  CHECK(rig.driver.live() == 4);
}

TEST_CASE("sim: the live scope brings a live tile's edits and deletions in at once, and no other") {
  // A streamed world's pass between calls (docs/subsystems/world.md, "Edits between calls"): the
  // untiled records and every live tile's, following the change feed after its first call, so an
  // edit in a live tile reaches the world on the next call and one in a tile nobody simulates waits
  // for that tile's own pass.
  doc::Document d;
  d.add_layer("base", doc::LayerRole::Base);
  doc::LayerPartition partition;
  partition.tile_size = 10.0;
  d.set_layer_partition(0, partition);
  create(d, 50, k_shelf, 0, props({{"position", vec3(5, 0, 5)}}));   // tile (0, 0)
  create(d, 12, k_crate, 50, props({{"position", vec3(4, 0, 4)}}));  // tile (0, 0), child of 50
  create(d, 13, k_crate, 0, props({{"position", vec3(3, 0, 3)}}));   // tile (0, 0)
  create(d, 11, k_crate, 0, props({{"position", vec3(12, 0, 1)}}));  // tile (1, 0)
  create(d, 5, k_crate, 0, props({{"speed", JsonValue(72.0)}}));     // in no tile

  Rig rig;
  // The first live pass is a full one: the untiled crate, and no tile is live yet.
  const MaterializeReport first = rig.driver.materialize(d, MaterializeScope::live());
  CHECK(first.full);
  CHECK(first.created == 1);
  CHECK(rig.driver.holds(id_of(5)));
  rig.driver.materialize(d, MaterializeScope::of_tile({0, 0}));
  REQUIRE(rig.driver.live() == 4);
  const u64 calls = rig.driver.stats().hook_calls;

  // Nothing changed: nothing visited, no hook called.
  MaterializeReport still = rig.driver.materialize(d, MaterializeScope::live());
  CHECK_FALSE(still.full);
  CHECK(still.visited == 0);
  CHECK(rig.driver.stats().hook_calls == calls);

  // An edit in the live tile reaches the world now; one in the tile nobody simulates does not.
  REQUIRE(d.apply(doc::cmd_set(id_of(12), "position", vec3(6, 0, 6)), nullptr, nullptr));
  REQUIRE(d.apply(doc::cmd_set(id_of(11), "position", vec3(13, 0, 1)), nullptr, nullptr));
  MaterializeReport edited = rig.driver.materialize(d, MaterializeScope::live());
  CHECK_FALSE(edited.full);
  CHECK(edited.visited == 1);
  CHECK(edited.updated == 1);
  CHECK(rig.world.entities.at(id_of(12)).body.position == Vec3{6.0f, 0.0f, 6.0f});
  CHECK_FALSE(rig.driver.holds(id_of(11)));

  // A deletion in the live tile, and an edit that moves a record out of every live tile, both let
  // their record go; an edit that moves one into the live tile brings it in, filed there.
  REQUIRE(d.apply(doc::cmd_delete(id_of(12)), nullptr, nullptr));
  REQUIRE(d.apply(doc::cmd_set(id_of(13), "position", vec3(23, 0, 3)), nullptr, nullptr));
  REQUIRE(d.apply(doc::cmd_set(id_of(11), "position", vec3(2, 0, 1)), nullptr, nullptr));
  MaterializeReport moved = rig.driver.materialize(d, MaterializeScope::live());
  CHECK_FALSE(moved.full);
  CHECK(moved.dematerialized == 2);
  CHECK(moved.created == 1);
  CHECK(rig.world.entities.count(id_of(12)) == 0);
  CHECK(rig.world.entities.count(id_of(13)) == 0);
  CHECK(rig.driver.holds(id_of(11)));
  Vector<Id128> west;
  rig.driver.held(MaterializeScope::of_tile({0, 0}), west);
  REQUIRE(west.size() == 2);
  CHECK(west[0] == id_of(11));
  CHECK(west[1] == id_of(50));

  // The tile goes: an edit in it waits for its next pass, which brings the edit in.
  CHECK(rig.driver.dematerialize(MaterializeScope::of_tile({0, 0})) == 2);
  REQUIRE(d.apply(doc::cmd_set(id_of(11), "position", vec3(1, 0, 1)), nullptr, nullptr));
  MaterializeReport away = rig.driver.materialize(d, MaterializeScope::live());
  CHECK(away.created + away.updated == 0);
  CHECK_FALSE(rig.driver.holds(id_of(11)));
  rig.driver.materialize(d, MaterializeScope::of_tile({0, 0}));
  CHECK(rig.world.entities.at(id_of(11)).body.position == Vec3{1.0f, 0.0f, 1.0f});

  // After a let-go of everything the next live pass is full again, and what it holds is what a
  // pass of the untiled records and each live tile holds: here the untiled crate alone, as the
  // let-go took the tile with it.
  rig.driver.dematerialize_all();
  const MaterializeReport again = rig.driver.materialize(d, MaterializeScope::live());
  CHECK(again.full);
  CHECK(again.live == 1);
  CHECK(rig.driver.holds(id_of(5)));
}

TEST_CASE("sim: write-back commits one attributed transaction and the next pass leaves it alone") {
  doc::Document d = yard();
  Rig rig;
  DocumentSink sink;
  sink.document = &d;
  rig.driver.set_writeback_sink(WriteBackSink{&sink, &DocumentSink::commit});
  rig.driver.materialize(d);
  const u64 calls = rig.driver.stats().hook_calls;

  const schema::MaterializeInfo* crate = schema::MaterializeRegistry::global().find(k_crate);
  REQUIRE(crate != nullptr);
  WriteBackChange change;
  change.record = id_of(10);
  change.mapping = crate;
  change.row = 0;  // Body.position <- position
  change.value = vec3(4, 5, 6);
  rig.world.pending.push_back(change);

  CHECK(rig.driver.flush_writeback(SimTick{7}, GameTime{1000}) == 1);
  CHECK(sink.commits == 1);
  const doc::Patch& patch = d.journal().back();
  CHECK(patch.attribution.actor == "system");
  CHECK(patch.attribution.role == "system");
  CHECK(patch.attribution.task == "sim.write_back");
  CHECK(patch.attribution.rationale.find("tick 7") != std::string::npos);
  REQUIRE(patch.forward.size() == 1);
  CHECK(patch.forward[0].kind == doc::CommandKind::SetProperty);
  CHECK(*d.property(id_of(10), "position") == vec3(4, 5, 6));

  // The world wrote it, so the world is already in sync with it: no hook call.
  MaterializeReport after = rig.driver.materialize(d);
  CHECK(after.unchanged == 1);
  CHECK(after.updated == 0);
  CHECK(rig.driver.stats().hook_calls == calls);
  CHECK(rig.driver.stats().writeback_fields == 1);

  // An edit by someone else before the flush still reaches the world after it.
  REQUIRE(d.apply(doc::cmd_set(id_of(10), "label", JsonValue("mine")), nullptr, nullptr));
  change.value = vec3(7, 7, 7);
  rig.world.pending.push_back(change);
  CHECK(rig.driver.flush_writeback(SimTick{8}, GameTime{2000}) == 1);
  MaterializeReport edited = rig.driver.materialize(d);
  CHECK(edited.updated == 1);
  CHECK(rig.world.entities.at(id_of(10)).label.text == "mine");
}

// Records that move (sim.md): a write-back that puts a record in another tile of the document's is
// reported by `take_moved`, once, and the world decides — `refile` it under the tile it is in now,
// or let it go with `dematerialize(ids)`. The driver itself decides neither.
TEST_CASE("sim: a record the world moved into another tile is reported, and refiled or let go") {
  doc::Document d;
  d.add_layer("base", doc::LayerRole::Base);
  doc::LayerPartition partition;
  partition.tile_size = 10.0;
  d.set_layer_partition(0, partition);
  create(d, 10, k_crate, 0, props({{"position", vec3(5, 0, 5)}}));  // tile (0, 0)
  create(d, 11, k_crate, 0, props({{"position", vec3(6, 0, 5)}}));  // tile (0, 0)
  create(d, 12, k_crate, 0, props({{"position", vec3(7, 0, 5)}}));  // tile (0, 0)

  Rig rig;
  DocumentSink sink;
  sink.document = &d;
  rig.driver.set_writeback_sink(WriteBackSink{&sink, &DocumentSink::commit});
  rig.driver.materialize(d, MaterializeScope::of_tile({0, 0}));
  REQUIRE(rig.driver.live() == 3);
  Vector<TileMove> moves;
  rig.driver.take_moved(moves);
  CHECK(moves.empty());

  // The world moves two of them out of the tile, and one within it.
  const schema::MaterializeInfo* crate = schema::MaterializeRegistry::global().find(k_crate);
  REQUIRE(crate != nullptr);
  auto move_to = [&](u64 n, f64 x) {
    WriteBackChange change;
    change.record = id_of(n);
    change.mapping = crate;
    change.row = 0;
    change.value = vec3(x, 0, 5);
    rig.world.pending.push_back(change);
  };
  move_to(10, 14.0);  // into (1, 0)
  move_to(11, 8.0);   // still (0, 0)
  move_to(12, 23.0);  // into (2, 0)
  REQUIRE(rig.driver.flush_writeback(SimTick{3}, GameTime{50000}) == 3);
  rig.driver.take_moved(moves);
  REQUIRE(moves.size() == 2);
  CHECK(moves[0].id == id_of(10));
  CHECK(moves[0].from_tiled);
  CHECK(moves[0].from == doc::TileCoord{0, 0});
  CHECK(moves[0].to == doc::TileCoord{1, 0});
  CHECK(moves[1].id == id_of(12));
  CHECK(moves[1].to == doc::TileCoord{2, 0});
  // Reported once.
  Vector<TileMove> again;
  rig.driver.take_moved(again);
  CHECK(again.empty());

  // One follows its tile, the other is let go; the tile it was filed under no longer holds either.
  CHECK(rig.driver.refile(id_of(10), true, doc::TileCoord{1, 0}));
  const Id128 gone[] = {id_of(12), id_of(99)};
  CHECK(rig.driver.dematerialize(std::span<const Id128>(gone, 2)) == 1);
  CHECK_FALSE(rig.driver.holds(id_of(12)));
  CHECK(rig.world.entities.count(id_of(12)) == 0);
  Vector<Id128> held;
  rig.driver.held(MaterializeScope::of_tile({0, 0}), held);
  REQUIRE(held.size() == 1);
  CHECK(held[0] == id_of(11));
  rig.driver.held(MaterializeScope::of_tile({1, 0}), held);
  REQUIRE(held.size() == 1);
  CHECK(held[0] == id_of(10));
  // The tile it went to lets it go with itself, and a pass of it afterwards finds it in sync.
  CHECK(rig.driver.dematerialize(MaterializeScope::of_tile({1, 0})) == 1);
  CHECK_FALSE(rig.driver.refile(id_of(10), true, doc::TileCoord{1, 0}));
  const MaterializeReport back = rig.driver.materialize(d, MaterializeScope::of_tile({1, 0}));
  CHECK(back.created == 1);
  CHECK(rig.world.entities.at(id_of(10)).body.position == Vec3{14.0f, 0.0f, 5.0f});
}

TEST_CASE("sim: write-back is a system in the scheduler's table at Persist, on its cadence") {
  doc::Document d = yard();
  Rig rig;
  DocumentSink sink;
  sink.document = &d;
  rig.driver.set_writeback_sink(WriteBackSink{&sink, &DocumentSink::commit});
  rig.driver.set_writeback_every(2);
  rig.driver.install_writeback();
  rig.driver.materialize(d);
  REQUIRE(rig.scheduler.system_count() == 1);
  CHECK(rig.scheduler.system(0).phase == TickPhase::Persist);
  CHECK(std::string(rig.scheduler.system(0).name) == "sim.write_back");

  const schema::MaterializeInfo* crate = schema::MaterializeRegistry::global().find(k_crate);
  WriteBackChange change;
  change.record = id_of(20);
  change.mapping = crate;
  change.row = 0;
  change.value = vec3(1, 1, 1);
  rig.world.pending.push_back(change);
  rig.scheduler.step();  // tick 1: not on the cadence
  CHECK(sink.commits == 0);
  rig.scheduler.step();  // tick 2
  CHECK(sink.commits == 1);
  CHECK(*d.property(id_of(20), "position") == vec3(1, 1, 1));
}

TEST_CASE("sim: dematerialization walks the hooks backwards, deepest record first") {
  doc::Document d = yard();
  std::vector<std::string> log;
  Rig rig;
  rig.world.log = &log;
  // A second hook that attaches to what the first created, as a capability's does.
  struct Observer {
    std::vector<std::string>* log;
    static void dematerialize(void* context, EntityHandle, LeaveReason) {
      static_cast<Observer*>(context)->log->push_back("observer");
    }
  } observer{&log};
  MaterializationHooks row;
  row.name = "observer";
  row.context = &observer;
  row.dematerialize = &Observer::dematerialize;
  rig.scheduler.add_hooks(row);

  rig.driver.materialize(d);
  CHECK(rig.driver.dematerialize_all() == 4);
  REQUIRE(log.size() == 8);
  for (u32 i = 0; i < 8; i += 2) {
    CHECK(log[i] == "observer");
    CHECK(log[i + 1] == "world");
  }
  CHECK(rig.world.entities.empty());
}

namespace {

// Hears why each entity goes. Registered after the fake world, so it is told before the world
// forgets which record the handle was.
struct Leavers {
  using Heard = std::vector<std::pair<Id128, LeaveReason>>;
  const FakeWorld* world = nullptr;
  Heard heard;

  static void dematerialize(void* context, EntityHandle entity, LeaveReason reason) {
    auto* self = static_cast<Leavers*>(context);
    self->heard.emplace_back(self->world->by_handle.at(entity.value), reason);
  }
  MaterializationHooks hooks() {
    MaterializationHooks row;
    row.name = "leavers";
    row.context = this;
    row.dematerialize = &dematerialize;
    return row;
  }
  // Whether exactly `expected` was heard since the last call, in that order.
  bool took(const Heard& expected) {
    const bool same = heard == expected;
    heard.clear();
    return same;
  }
};

}  // namespace

TEST_CASE("sim: the hooks are told whether what goes is gone or only not simulated any more") {
  constexpr LeaveReason k_removed = LeaveReason::Removed;
  constexpr LeaveReason k_unloaded = LeaveReason::Unloaded;
  const MaterializeScope west = MaterializeScope::of_tile({0, 0});
  const MaterializeScope east = MaterializeScope::of_tile({1, 0});

  doc::Document d = base_document();
  doc::LayerPartition partition;
  partition.tile_size = 10.0;
  d.set_layer_partition(0, partition);
  create(d, 5, k_crate, 0, props({{"position", vec3(5, 0, 5)}}));
  create(d, 9, k_crate, 5, props({{"position", vec3(4, 0, 5)}}));  // a child of 5: the deepest
  create(d, 6, k_crate, 0, props({{"position", vec3(6, 0, 5)}}));
  create(d, 7, k_crate, 0, props({{"position", vec3(7, 0, 5)}}));
  create(d, 8, k_crate, 0, props({{"position", vec3(15, 0, 5)}}));  // alone in the east tile

  Rig rig;
  Leavers leavers;
  leavers.world = &rig.world;
  rig.scheduler.add_hooks(leavers.hooks());
  DocumentSink sink;
  sink.document = &d;
  rig.driver.set_writeback_sink(WriteBackSink{&sink, &DocumentSink::commit});

  // A tile let go: its records are where they were.
  rig.driver.materialize(d, west);
  rig.driver.materialize(d, east);
  REQUIRE(rig.driver.live() == 5);
  CHECK(rig.driver.dematerialize(west) == 4);
  const bool tile = leavers.took({{id_of(9), k_unloaded},
                                  {id_of(5), k_unloaded},
                                  {id_of(6), k_unloaded},
                                  {id_of(7), k_unloaded}});
  CHECK(tile);

  // One pass that follows the feed, and three ways to go: 9 deleted, 6 edited out of every live
  // tile, 7 taken out by the world itself. The order is still deepest first and then by id.
  rig.driver.materialize(d, west);
  rig.driver.materialize(d, MaterializeScope::live());
  REQUIRE(rig.driver.live() == 5);
  WriteBackChange change;
  change.record = id_of(7);
  change.mapping = schema::MaterializeRegistry::global().find(k_crate);
  change.row = 0;
  change.value = vec3(305, 0, 5);
  rig.world.pending.push_back(change);
  REQUIRE(rig.driver.flush_writeback(SimTick{1}, GameTime{16667}) == 1);
  REQUIRE(d.apply(doc::cmd_delete(id_of(9)), nullptr, nullptr));
  REQUIRE(d.apply(doc::cmd_set(id_of(6), "position", vec3(205, 0, 5)), nullptr, nullptr));
  const MaterializeReport live = rig.driver.materialize(d, MaterializeScope::live());
  CHECK_FALSE(live.full);
  CHECK(live.dematerialized == 3);
  const bool mixed =
      leavers.took({{id_of(9), k_removed}, {id_of(6), k_removed}, {id_of(7), k_unloaded}});
  CHECK(mixed);

  // A tile's own pass that finds a record edited into another tile.
  REQUIRE(d.apply(doc::cmd_set(id_of(5), "position", vec3(16, 0, 5)), nullptr, nullptr));
  CHECK(rig.driver.materialize(d, west).dematerialized == 1);
  const bool edited = leavers.took({{id_of(5), k_removed}});
  CHECK(edited);

  // Let go by name, and by tile, with a record in each that was deleted before any pass saw it go.
  // 5 has an edit no pass has read either, which is no reason to call it gone.
  rig.driver.materialize(d, east);
  REQUIRE(rig.driver.live() == 2);
  REQUIRE(d.apply(doc::cmd_set(id_of(5), "label", JsonValue("repainted")), nullptr, nullptr));
  REQUIRE(d.apply(doc::cmd_delete(id_of(8)), nullptr, nullptr));
  const Id128 both[] = {id_of(5), id_of(8)};
  CHECK(rig.driver.dematerialize(std::span<const Id128>(both, 2)) == 2);
  const bool named = leavers.took({{id_of(5), k_unloaded}, {id_of(8), k_removed}});
  CHECK(named);
  rig.driver.materialize(d, east);
  REQUIRE(rig.driver.live() == 1);
  REQUIRE(d.apply(doc::cmd_delete(id_of(5)), nullptr, nullptr));
  CHECK(rig.driver.dematerialize(east) == 1);
  const bool unseen = leavers.took({{id_of(5), k_removed}});
  CHECK(unseen);

  // Everything at once is every tile let go.
  create(d, 11, k_crate, 0, props({{"position", vec3(15, 0, 5)}}));
  rig.driver.materialize(d, east);
  CHECK(rig.driver.dematerialize_all() == 1);
  const bool all = leavers.took({{id_of(11), k_unloaded}});
  CHECK(all);
}

namespace {

// The path a tile pass took before the document kept a tile index, kept here as the oracle and
// nowhere at run time: every live record of the document, its defining record found by visiting its
// layers, classified by that record's tile under its layer's partition.
Vector<Id128> classified(const doc::Document& d, const MaterializeScope& scope) {
  Vector<Id128> out;
  for (const Id128& id : d.objects()) {
    const doc::ObjectRecord* defining = nullptr;
    u32 layer = 0;
    d.visit_records(id, [&](u32 i, const doc::ObjectRecord& r) {
      if (r.type.empty()) return;
      defining = &r;
      layer = i;
    });
    doc::TileCoord tile;
    bool tiled = false;
    if (defining != nullptr && d.layer(layer).partitioned())
      tiled = doc::tile_of(*defining, d.layer(layer).partition(), tile);
    const bool in =
        scope.kind == MaterializeScope::Kind::Whole ||
        (scope.kind == MaterializeScope::Kind::Tile ? tiled && tile == scope.tile : !tiled);
    if (in) out.push_back(id);
  }
  return out;
}

struct Equivalence {
  u32 passes = 0;
  u32 records = 0;
  std::string first;
};

// One pass of `scope` against the oracle: it looked at exactly the records the classification
// finds, every one of them the world can hold is held after it, and nothing filed under the scope
// is a record the classification would not have put there.
void check_pass(Rig& rig, const doc::Document& d, const MaterializeScope& scope, Equivalence& e) {
  const Vector<Id128> want = classified(d, scope);
  const MaterializeReport report = rig.driver.materialize(d, scope);
  ++e.passes;
  e.records += want.size();
  auto fail = [&](const std::string& what) {
    if (e.first.empty()) {
      e.first = "pass " + std::to_string(e.passes) + " of " +
                (scope.kind == MaterializeScope::Kind::Tile
                     ? "tile " + std::to_string(scope.tile.x) + "_" + std::to_string(scope.tile.y)
                     : std::string("the untiled records")) +
                ": " + what;
    }
  };
  if (report.visited != want.size())
    fail("visited " + std::to_string(report.visited) + ", the classification finds " +
         std::to_string(want.size()));
  for (const Id128& id : want) {
    const bool holdable = d.type_of(id) != k_fact;
    if (holdable && !rig.driver.holds(id)) fail("a record of the scope is not held");
  }
  Vector<Id128> held;
  rig.driver.held(scope, held);
  for (const Id128& id : held) {
    if (std::find(want.begin(), want.end(), id) == want.end())
      fail("the scope holds a record the classification puts elsewhere");
  }
}

}  // namespace

TEST_CASE("sim: a tile pass through the document's tile index takes what a classification takes") {
  // Four layers: two partitioned on one grid (one naming the property, one letting the type say),
  // an unpartitioned layer of overrides, and a partitioned edit layer. Crates and shelves defined
  // in each, some in parent chains across tiles, some with no position, facts that never
  // materialize; then three hundred seeded rounds of moves, overrides of the position in the
  // unpartitioned layer (which move nothing), tombstones, removed records, redefinitions in a
  // stronger layer, and new records — each followed by passes of random tiles and of the untiled
  // records, a let-go of a random tile, and now and then a whole pass, every tile or untiled pass
  // held to the oracle.
  doc::Document d;
  d.add_layer("base", doc::LayerRole::Base);
  d.add_layer("props", doc::LayerRole::Feature);
  d.add_layer("overrides", doc::LayerRole::Session);
  d.add_layer("edits", doc::LayerRole::Session);
  doc::LayerPartition by_type;
  by_type.tile_size = 10.0;
  doc::LayerPartition named;
  named.property = "position";
  named.tile_size = 10.0;
  d.set_layer_partition(0, by_type);
  d.set_layer_partition(1, named);
  d.set_layer_partition(3, by_type);

  u64 rng = 0x51de'7115'eed0'0001ull;
  auto next = [&](u32 bound) {
    rng = rng * 6364136223846793005ull + 1442695040888963407ull;
    return static_cast<u32>((rng >> 33) % bound);
  };
  auto somewhere = [&]() {
    return vec3(static_cast<f64>(next(60)) - 30.0, 0.0, static_cast<f64>(next(60)) - 30.0);
  };
  constexpr u32 k_ids = 90;
  auto create_in = [&](u32 layer, u64 n) {
    d.set_edit_layer(layer);
    const u32 kind = next(10);
    const char* type = kind < 6 ? k_crate : kind < 9 ? k_shelf : k_fact;
    JsonValue initial = JsonValue::object();
    if (type != k_fact && next(5) != 0) initial.set("position", somewhere());
    const u64 parent = type == k_crate && next(3) == 0 ? 1 + next(k_ids) : 0;
    const Id128 p = parent != 0 && d.exists(id_of(parent)) ? id_of(parent) : Id128{};
    (void)d.apply(doc::cmd_create(id_of(n), type, p, std::move(initial)), nullptr, nullptr);
  };
  for (u64 n = 1; n <= 60; ++n)
    create_in(n % 3 == 0 ? 1 : (n % 5 == 0 ? 3 : 0), n);

  Rig rig;
  Equivalence e;
  for (u32 round = 0; round < 300 && e.first.empty(); ++round) {
    for (u32 k = 0; k < 4; ++k) {
      const u64 n = 1 + next(k_ids);
      const u32 what = next(10);
      if (what < 4) {
        // A move where the record is defined, or an override where it is not.
        d.set_edit_layer(next(4));
        (void)d.apply(doc::cmd_set(id_of(n), "position", somewhere()), nullptr, nullptr, false);
      } else if (what < 5) {
        d.set_edit_layer(next(4));
        (void)d.apply(doc::cmd_clear(id_of(n), "position"), nullptr, nullptr);
      } else if (what < 6) {
        d.set_edit_layer(next(4));
        (void)d.apply(doc::cmd_delete(id_of(n)), nullptr, nullptr);
      } else if (what < 7) {
        d.set_edit_layer(next(4));
        (void)d.apply(doc::cmd_remove_record(id_of(n)), nullptr, nullptr);
      } else {
        create_in(next(4), n);
      }
    }
    for (u32 k = 0; k < 3; ++k) {
      const doc::TileCoord tile{static_cast<i32>(next(6)) - 3, static_cast<i32>(next(6)) - 3};
      check_pass(rig, d, MaterializeScope::of_tile(tile), e);
    }
    check_pass(rig, d, MaterializeScope::untiled(), e);
    rig.driver.dematerialize(MaterializeScope::of_tile(
        doc::TileCoord{static_cast<i32>(next(6)) - 3, static_cast<i32>(next(6)) - 3}));
    if (round % 50 == 49) rig.driver.materialize(d);
    CHECK(d.validate_index());
  }
  INFO(e.first);
  CHECK(e.first.empty());
  CHECK(e.passes >= 1200);
  CHECK(e.records > 1000);  // the scopes the passes covered were not empty
}

namespace {

// A capability that knows where some records are before their document does (TileSource): a map of
// where it places each, and a log of what the driver told it.
struct FakeSource {
  std::map<Id128, doc::TileCoord> at;
  std::vector<doc::TileCoord> ins;
  std::vector<doc::TileCoord> outs;
  std::vector<Id128> arriving;

  static bool where(void* context, const doc::Document&, const Id128& id, doc::TileCoord& out) {
    auto* self = static_cast<FakeSource*>(context);
    const auto it = self->at.find(id);
    if (it == self->at.end()) return false;
    out = it->second;
    return true;
  }
  static void tile_in(void* context, const doc::Document&, doc::TileCoord tile,
                      Vector<Id128>& out) {
    auto* self = static_cast<FakeSource*>(context);
    self->ins.push_back(tile);
    for (const auto& [id, t] : self->at) {
      if (t == tile) out.push_back(id);
    }
  }
  static void tile_out(void* context, doc::TileCoord tile) {
    static_cast<FakeSource*>(context)->outs.push_back(tile);
  }
  static void arrivals(void* context, Vector<Id128>& out) {
    auto* self = static_cast<FakeSource*>(context);
    for (const Id128& id : self->arriving)
      out.push_back(id);
    self->arriving.clear();
  }
  TileSource source() {
    TileSource s;
    s.context = this;
    s.name = "fake";
    s.where = &where;
    s.tile_in = &tile_in;
    s.tile_out = &tile_out;
    s.arrivals = &arrivals;
    return s;
  }
};

doc::Document yard_on_a_grid() {
  doc::Document d;
  d.add_layer("base", doc::LayerRole::Base);
  doc::LayerPartition partition;
  partition.tile_size = 10.0;
  d.set_layer_partition(0, partition);
  create(d, 1, k_crate, 0, props({{"position", vec3(5, 0, 5)}}));   // A: its record in (0, 0)
  create(d, 2, k_crate, 0, props({{"position", vec3(15, 0, 5)}}));  // B: (1, 0)
  create(d, 3, k_crate, 0, props({{"position", vec3(25, 0, 5)}}));  // C: (2, 0)
  return d;
}

}  // namespace

TEST_CASE("sim: a tile source places records the document has not caught up with") {
  // Records the document has not caught up with (sim.md): the source has A in tile (1, 0) although
  // its record is in (0, 0), and C in a tile nobody passes. Two orders of the same two passes end
  // with the same records held under the same tiles.
  const Id128 a = id_of(1), b = id_of(2), c = id_of(3);
  for (u32 order = 0; order < 2; ++order) {
    CAPTURE(order);
    doc::Document d = yard_on_a_grid();
    Rig rig;
    FakeSource source;
    source.at[a] = doc::TileCoord{1, 0};
    source.at[c] = doc::TileCoord{5, 5};
    rig.driver.add_tile_source(source.source());
    const doc::TileCoord first = order == 0 ? doc::TileCoord{0, 0} : doc::TileCoord{1, 0};
    const doc::TileCoord second = order == 0 ? doc::TileCoord{1, 0} : doc::TileCoord{0, 0};
    const MaterializeReport r1 = rig.driver.materialize(d, MaterializeScope::of_tile(first));
    const MaterializeReport r2 = rig.driver.materialize(d, MaterializeScope::of_tile(second));
    // A is placed once: created under (1, 0) when that tile came first, refiled there when (0, 0)
    // did and had filed it under its record's tile, (1, 0) not being live then.
    CHECK(r1.placed + r2.placed == 1);
    CHECK(rig.driver.tile_live(doc::TileCoord{0, 0}));
    CHECK(rig.driver.tile_live(doc::TileCoord{1, 0}));
    CHECK_FALSE(rig.driver.tile_live(doc::TileCoord{2, 0}));
    REQUIRE(source.ins.size() == 2);
    Vector<Id128> held;
    rig.driver.held(MaterializeScope::of_tile({0, 0}), held);
    CHECK(held.empty());
    rig.driver.held(MaterializeScope::of_tile({1, 0}), held);
    CHECK(held == (Vector<Id128>{a, b}));
    CHECK_FALSE(rig.driver.holds(c));

    // (0, 0) goes: the source hears it, and A stays, filed under the tile it is in.
    CHECK(rig.driver.dematerialize(MaterializeScope::of_tile({0, 0})) == 0);
    REQUIRE(source.outs.size() == 1);
    CHECK(source.outs[0] == doc::TileCoord{0, 0});
    CHECK_FALSE(rig.driver.tile_live(doc::TileCoord{0, 0}));
    CHECK(rig.driver.holds(a));

    // An arrival in a tile nobody passed is left alone; one in a live tile comes in there.
    source.arriving.push_back(c);
    CHECK(rig.driver.materialize_arrivals(d).created == 0);
    source.at[c] = doc::TileCoord{1, 0};
    source.arriving.push_back(c);
    source.arriving.push_back(c);  // reported twice, brought in once
    const MaterializeReport arrived = rig.driver.materialize_arrivals(d);
    CHECK(arrived.created == 1);
    CHECK(arrived.placed == 1);
    rig.driver.held(MaterializeScope::of_tile({1, 0}), held);
    CHECK(held == (Vector<Id128>{a, b, c}));
    // An arrival already held is the business of the tile it is filed under.
    source.arriving.push_back(b);
    CHECK(rig.driver.materialize_arrivals(d).created == 0);

    // The source now has A where nothing is simulated, and (1, 0) passes again: A is filed under
    // (1, 0) by neither its record nor its source, so the pass lets it go.
    source.at[a] = doc::TileCoord{7, 7};
    const MaterializeReport again = rig.driver.materialize(d, MaterializeScope::of_tile({1, 0}));
    CHECK(again.dematerialized == 1);
    CHECK_FALSE(rig.driver.holds(a));
    CHECK(rig.driver.holds(c));

    // Everything goes, and the source hears every live tile go first.
    rig.driver.dematerialize_all();
    CHECK(source.outs.size() == 2);
    CHECK(source.outs[1] == doc::TileCoord{1, 0});
    CHECK_FALSE(rig.driver.tile_live(doc::TileCoord{1, 0}));
  }
}

namespace {

// A capability that knows something of records nothing holds (WriteBackSource).
struct FakeWriteBackSource {
  std::vector<WriteBackChange> pending;
  static void collect(void* context, Vector<WriteBackChange>& out) {
    auto* self = static_cast<FakeWriteBackSource*>(context);
    for (const WriteBackChange& change : self->pending)
      out.push_back(change);
    self->pending.clear();
  }
};

}  // namespace

TEST_CASE("sim: a write-back source's changes join the target's transaction, in one order") {
  // Write-back (sim.md): the target holds A (10) and reports it; the source knows of records the
  // driver does not hold, one before A in id order and one after, given out of order, and one the
  // document no longer has.
  doc::Document d = yard_on_a_grid();
  create(d, 10, k_crate, 0, props({{"position", vec3(5, 0, 5)}}));
  Rig rig;
  DocumentSink sink;
  sink.document = &d;
  FakeWriteBackSource source;
  rig.driver.set_writeback_sink(WriteBackSink{&sink, &DocumentSink::commit});
  rig.driver.add_writeback_source(
      WriteBackSource{&source, "fake", &FakeWriteBackSource::collect, nullptr});
  rig.driver.materialize(d, MaterializeScope::of_tile(doc::TileCoord{0, 0}));
  REQUIRE(rig.driver.holds(id_of(10)));
  REQUIRE_FALSE(rig.driver.holds(id_of(2)));
  REQUIRE_FALSE(rig.driver.holds(id_of(3)));
  // Nothing to say costs no commit.
  CHECK(rig.driver.flush_writeback(SimTick{1}, GameTime{1}) == 0);
  CHECK(sink.commits == 0);

  const schema::MaterializeInfo* crate = schema::MaterializeRegistry::global().find(k_crate);
  REQUIRE(crate != nullptr);
  auto change_of = [&](u64 n, JsonValue value) {
    WriteBackChange change;
    change.record = id_of(n);
    change.mapping = crate;
    change.row = 0;  // Body.position <- position
    change.value = std::move(value);
    return change;
  };
  rig.world.pending.push_back(change_of(10, vec3(6, 0, 6)));
  source.pending.push_back(change_of(77, vec3(0, 0, 0)));  // never in the document
  source.pending.push_back(change_of(3, vec3(26, 0, 6)));
  source.pending.push_back(change_of(2, vec3(16, 0, 6)));
  CHECK(rig.driver.flush_writeback(SimTick{2}, GameTime{2}) == 3);
  CHECK(sink.commits == 1);
  const doc::Patch& patch = d.journal().back();
  CHECK(patch.attribution.actor == "system");
  REQUIRE(patch.forward.size() == 3);
  CHECK(patch.forward[0].id == id_of(2));
  CHECK(patch.forward[1].id == id_of(3));
  CHECK(patch.forward[2].id == id_of(10));
  CHECK(*d.property(id_of(3), "position") == vec3(26, 0, 6));
  // A record nothing holds is not reported as one the world moved, and is not brought in.
  Vector<TileMove> moves;
  rig.driver.take_moved(moves);
  CHECK(moves.empty());
  CHECK_FALSE(rig.driver.holds(id_of(3)));

  // The source alone, with nothing from the target.
  source.pending.push_back(change_of(2, vec3(17, 0, 6)));
  CHECK(rig.driver.flush_writeback(SimTick{3}, GameTime{3}) == 1);
  CHECK(*d.property(id_of(2), "position") == vec3(17, 0, 6));
}

namespace {

// A source that forgets a change once the document has it, and not before.
struct KeepingSource {
  std::vector<WriteBackChange> pending;
  u32 committed = 0;
  u32 refused = 0;
  static void collect(void* context, Vector<WriteBackChange>& out) {
    for (const WriteBackChange& change : static_cast<KeepingSource*>(context)->pending)
      out.push_back(change);
  }
  static void settled(void* context, bool ok) {
    auto* self = static_cast<KeepingSource*>(context);
    if (ok) self->pending.clear();
    ++(ok ? self->committed : self->refused);
  }
};

// A document that refuses for as long as it is told to.
struct RefusingSink {
  DocumentSink inner;
  bool refuse = false;
  static bool commit(void* context, const WriteBackBatch& batch) {
    auto* self = static_cast<RefusingSink*>(context);
    return !self->refuse && DocumentSink::commit(&self->inner, batch);
  }
};

}  // namespace

TEST_CASE("sim: a write-back source hears whether the document took what it said") {
  doc::Document d = yard_on_a_grid();
  create(d, 10, k_crate, 0, props({{"position", vec3(5, 0, 5)}}));
  Rig rig;
  RefusingSink sink;
  sink.inner.document = &d;
  KeepingSource source;
  rig.driver.set_writeback_sink(WriteBackSink{&sink, &RefusingSink::commit});
  rig.driver.add_writeback_source(
      WriteBackSource{&source, "keeping", &KeepingSource::collect, &KeepingSource::settled});
  rig.driver.materialize(d, MaterializeScope::of_tile(doc::TileCoord{0, 0}));
  REQUIRE(rig.driver.holds(id_of(10)));
  REQUIRE_FALSE(rig.driver.holds(id_of(2)));
  // A flush with nothing to commit ends well.
  CHECK(rig.driver.flush_writeback(SimTick{1}, GameTime{1}) == 0);
  CHECK(source.committed == 1);

  const schema::MaterializeInfo* crate = schema::MaterializeRegistry::global().find(k_crate);
  REQUIRE(crate != nullptr);
  auto change_of = [&](u64 n, JsonValue value) {
    WriteBackChange change;
    change.record = id_of(n);
    change.mapping = crate;
    change.row = 0;  // Body.position <- position
    change.value = std::move(value);
    return change;
  };
  source.pending.push_back(change_of(2, vec3(16, 0, 6)));
  sink.refuse = true;
  CHECK(rig.driver.flush_writeback(SimTick{2}, GameTime{2}) == 0);
  CHECK(rig.driver.stats().writeback_refused == 1);
  CHECK(source.refused == 1);
  CHECK(source.committed == 1);
  REQUIRE(source.pending.size() == 1);

  // Said again and taken, with a row the target reports as well: written once, the source's value.
  sink.refuse = false;
  rig.world.pending.push_back(change_of(10, vec3(6, 0, 6)));
  source.pending.push_back(change_of(10, vec3(7, 0, 7)));
  CHECK(rig.driver.flush_writeback(SimTick{3}, GameTime{3}) == 2);
  CHECK(source.committed == 2);
  CHECK(source.pending.empty());
  CHECK(d.journal().back().forward.size() == 2);
  CHECK(*d.property(id_of(2), "position") == vec3(16, 0, 6));
  CHECK(*d.property(id_of(10), "position") == vec3(7, 0, 7));
}

namespace {

// A source that reads the document as a flush begins, and leaves it a record's position when that
// is no longer the one the source last knew (WriteBackSource::look).
struct LookingSource {
  const FakeWorld* world = nullptr;
  Id128 record;
  JsonValue known;
  WriteBackChange change;  // what it has to say of `record`, on row 0
  u32 looks = 0;
  usize waiting = 0;  // what the target had yet to be asked for at the last look
  u32 committed = 0;
  static void look(void* context, const doc::Document& document) {
    auto* self = static_cast<LookingSource*>(context);
    ++self->looks;
    self->waiting = self->world->pending.size();
    const JsonValue* now = document.property(self->record, "position");
    self->change.leave = now != nullptr && !(*now == self->known);
  }
  static void collect(void* context, Vector<WriteBackChange>& out) {
    out.push_back(static_cast<LookingSource*>(context)->change);
  }
  static void settled(void* context, bool ok) {
    static_cast<LookingSource*>(context)->committed += ok ? 1u : 0u;
  }
};

}  // namespace

TEST_CASE("sim: a source leaves a row to the document, and the target's change with it") {
  // Write-back (sim.md, roadmap S141): record A (10) is held and the target has a change to it; the
  // source speaks for the same row, and reads the document before either is asked.
  doc::Document d = yard_on_a_grid();
  create(d, 10, k_crate, 0, props({{"position", vec3(5, 0, 5)}}));
  Rig rig;
  DocumentSink sink;
  sink.document = &d;
  const schema::MaterializeInfo* crate = schema::MaterializeRegistry::global().find(k_crate);
  REQUIRE(crate != nullptr);
  auto change_of = [&](u64 n, JsonValue value) {
    WriteBackChange change;
    change.record = id_of(n);
    change.mapping = crate;
    change.row = 0;  // Body.position <- position
    change.value = std::move(value);
    return change;
  };
  LookingSource source;
  source.world = &rig.world;
  source.record = id_of(10);
  source.known = vec3(5, 0, 5);
  source.change = change_of(10, vec3(7, 0, 7));
  rig.driver.set_writeback_sink(WriteBackSink{&sink, &DocumentSink::commit});
  rig.driver.add_writeback_source(WriteBackSource{&source, "looking", &LookingSource::collect,
                                                  &LookingSource::settled, &LookingSource::look});
  rig.driver.materialize(d, MaterializeScope::of_tile(doc::TileCoord{0, 0}));
  REQUIRE(rig.driver.holds(id_of(10)));

  // Edited since the world read it: the document keeps its own, and the rest of the flush is
  // written as one transaction.
  REQUIRE(d.apply(doc::cmd_set(id_of(10), "position", vec3(8, 0, 8)), nullptr, nullptr));
  rig.world.pending.push_back(change_of(1, vec3(4, 0, 4)));
  rig.world.pending.push_back(change_of(10, vec3(6, 0, 6)));
  CHECK(rig.driver.flush_writeback(SimTick{1}, GameTime{1}) == 1);
  CHECK(source.looks == 1);
  CHECK(source.waiting == 2);
  CHECK(sink.commits == 1);
  REQUIRE(d.journal().back().forward.size() == 1);
  CHECK(d.journal().back().forward[0].id == id_of(1));
  CHECK(*d.property(id_of(10), "position") == vec3(8, 0, 8));

  // With nothing else to say there is no transaction, and the source hears a flush that ended well.
  rig.world.pending.push_back(change_of(10, vec3(6, 0, 6)));
  CHECK(rig.driver.flush_writeback(SimTick{2}, GameTime{2}) == 0);
  CHECK(sink.commits == 1);
  CHECK(source.committed == 2);
  CHECK(*d.property(id_of(10), "position") == vec3(8, 0, 8));

  // The edit is the world's to read at its next pass, which it still does.
  rig.driver.materialize(d, MaterializeScope::of_tile(doc::TileCoord{0, 0}));
  CHECK(rig.world.entities.at(id_of(10)).body.position == Vec3{8.0f, 0.0f, 8.0f});

  // One the source finds as it knew it is written over, as before there was a look.
  source.known = vec3(8, 0, 8);
  CHECK(rig.driver.flush_writeback(SimTick{3}, GameTime{3}) == 1);
  CHECK(*d.property(id_of(10), "position") == vec3(7, 0, 7));
}

TEST_CASE("sim: a document that goes on refusing is asked less often, and logged once") {
  doc::Document d = yard_on_a_grid();
  Rig rig;
  RefusingSink sink;
  sink.inner.document = &d;
  KeepingSource source;
  rig.driver.set_writeback_sink(WriteBackSink{&sink, &RefusingSink::commit});
  rig.driver.add_writeback_source(
      WriteBackSource{&source, "keeping", &KeepingSource::collect, &KeepingSource::settled});
  rig.driver.install_writeback();  // every tick
  rig.driver.materialize(d);
  WriteBackChange change;
  change.record = id_of(2);
  change.mapping = schema::MaterializeRegistry::global().find(k_crate);
  change.row = 0;  // Body.position <- position
  change.value = vec3(16, 0, 6);
  REQUIRE(change.mapping != nullptr);
  for (u32 i = 0; i < 4; ++i)
    rig.scheduler.step();

  log::RingSink ring(64);
  log::add_sink(&ring);
  auto warnings = [&ring]() {
    u32 count = 0;
    ring.for_each(0, [&count](const log::RingSink::Entry& entry) {
      if (entry.message == "write-back refused") ++count;
    });
    return count;
  };
  source.pending.push_back(change);
  sink.refuse = true;
  rig.scheduler.step();
  CHECK(source.refused == 1);
  CHECK(warnings() == 1);
  // The next flush that is due is not made: it allocates nothing and logs nothing.
  const u64 before = mem::allocation_counter();
  rig.scheduler.step();
  CHECK(mem::allocation_counter() == before);
  CHECK(source.refused == 1);
  // Asked again 2, 4 and 8 ticks after the time before.
  for (u32 i = 0; i < 13; ++i)
    rig.scheduler.step();
  CHECK(source.refused == 4);
  CHECK(rig.driver.stats().writeback_refused == 4);
  CHECK(warnings() == 1);

  // A flush the host asks for is made at once, and one that is taken ends it.
  sink.refuse = false;
  CHECK(rig.driver.flush_writeback(rig.scheduler.tick(), rig.scheduler.game_time()) == 1);
  CHECK(*d.property(id_of(2), "position") == vec3(16, 0, 6));
  source.pending.push_back(change);
  sink.refuse = true;
  rig.scheduler.step();
  CHECK(source.refused == 5);
  CHECK(warnings() == 2);
  log::remove_sink(&ring);
}

TEST_CASE("sim: a flush with nothing to write ends a run of refusals") {
  doc::Document d = yard_on_a_grid();
  Rig rig;
  RefusingSink sink;
  sink.inner.document = &d;
  KeepingSource source;
  rig.driver.set_writeback_sink(WriteBackSink{&sink, &RefusingSink::commit});
  rig.driver.add_writeback_source(
      WriteBackSource{&source, "keeping", &KeepingSource::collect, &KeepingSource::settled});
  rig.driver.install_writeback();  // every tick
  rig.driver.materialize(d);
  WriteBackChange change;
  change.record = id_of(2);
  change.mapping = schema::MaterializeRegistry::global().find(k_crate);
  change.row = 0;  // Body.position <- position
  change.value = vec3(16, 0, 6);
  REQUIRE(change.mapping != nullptr);

  log::RingSink ring(64);
  log::add_sink(&ring);
  auto warnings = [&ring]() {
    u32 count = 0;
    ring.for_each(0, [&count](const log::RingSink::Entry& entry) {
      if (entry.message == "write-back refused") ++count;
    });
    return count;
  };
  // Every tick is due: 1 is refused, 2 skipped, 3 asks again; were 3 a refusal, the next is 3 + 4.
  source.pending.push_back(change);
  sink.refuse = true;
  rig.scheduler.step();
  rig.scheduler.step();
  // The premise: one refusal, and a wait of two due flushes in force.
  CHECK(source.refused == 1);
  CHECK(source.committed == 0);
  CHECK(warnings() == 1);
  // What was refused is withdrawn, so the retry has nothing to write.
  source.pending.clear();
  rig.scheduler.step();
  CHECK(source.refused == 1);
  CHECK(source.committed == 1);

  // Tick 4: a new change is written at the next due flush, not at 7.
  sink.refuse = false;
  change.value = vec3(17, 0, 6);
  source.pending.push_back(change);
  rig.scheduler.step();
  CHECK(source.committed == 2);
  CHECK(*d.property(id_of(2), "position") == vec3(17, 0, 6));
  // Tick 5: a refusal now is a new run, asked at once and logged.
  source.pending.push_back(change);
  sink.refuse = true;
  rig.scheduler.step();
  CHECK(source.refused == 2);
  CHECK(warnings() == 2);
  log::remove_sink(&ring);
}

namespace {

// Two crates in one tile, A (1) and B (10), under a target that knows where the document had them.
struct KnowingYard {
  doc::Document d = yard_on_a_grid();
  Rig rig;
  RefusingSink sink;
  KnowingYard() {
    create(d, 10, k_crate, 0, props({{"position", vec3(5, 0, 5)}}));
    sink.inner.document = &d;
    rig.world.knowing = true;
    rig.driver.set_target(rig.world.target());
    rig.driver.set_writeback_sink(WriteBackSink{&sink, &RefusingSink::commit});
    pass();
    REQUIRE(rig.driver.holds(id_of(1)));
    REQUIRE(rig.driver.holds(id_of(10)));
    rig.world.known[id_of(1)] = vec3(5, 0, 5);
    rig.world.known[id_of(10)] = vec3(5, 0, 5);
  }
  void pass() { rig.driver.materialize(d, MaterializeScope::of_tile(doc::TileCoord{0, 0})); }
  // The world has moved crate `n` to `value`, which it says at the next flush unless the crate's
  // position is one it keeps quiet about.
  void moved(u64 n, JsonValue value) {
    WriteBackChange change;
    change.record = id_of(n);
    change.mapping = schema::MaterializeRegistry::global().find(k_crate);
    REQUIRE(change.mapping != nullptr);
    change.row = 0;  // Body.position <- position
    change.value = std::move(value);
    const auto it = rig.world.quiet.find(change.record);
    if (it != rig.world.quiet.end()) {
      it->second = std::move(change);
    } else {
      rig.world.pending.push_back(std::move(change));
    }
  }
  void author(const doc::Command& command) { REQUIRE(d.apply(command, nullptr, nullptr)); }
  u32 flush() { return rig.driver.flush_writeback(SimTick{1}, GameTime{1}); }
};

}  // namespace

TEST_CASE("sim: an edit the world has not read stands, and holds back nothing else") {
  // Write-back (sim.md, roadmap S142). With nobody editing, the target is asked nothing.
  KnowingYard y;
  FakeWorld& world = y.rig.world;
  y.moved(1, vec3(4, 0, 4));
  y.moved(10, vec3(6, 0, 6));
  CHECK(y.flush() == 2);
  CHECK(world.asked.empty());
  CHECK(world.returned.empty());
  world.known[id_of(1)] = vec3(4, 0, 4);
  world.known[id_of(10)] = vec3(6, 0, 6);

  // A is renamed and B moved between the pass and the flush. Both records are behind; only B's
  // position is an edit of what the world is about to write.
  y.author(doc::cmd_set(id_of(1), "name", JsonValue("oak")));
  y.author(doc::cmd_set(id_of(10), "position", vec3(8, 0, 8)));
  y.moved(1, vec3(3, 0, 3));
  y.moved(10, vec3(7, 0, 7));
  CHECK(y.flush() == 1);
  CHECK(world.asked == std::vector<Id128>{id_of(1), id_of(10)});
  CHECK(world.returned == std::vector<Id128>{id_of(10)});
  REQUIRE(y.d.journal().back().forward.size() == 1);
  CHECK(y.d.journal().back().forward[0].id == id_of(1));
  CHECK(*y.d.property(id_of(1), "position") == vec3(3, 0, 3));
  CHECK(*y.d.property(id_of(10), "position") == vec3(8, 0, 8));

  // With nothing else to write there is no transaction, and the edit is not asked about again.
  const u32 commits = y.sink.inner.commits;
  y.moved(10, vec3(6, 0, 7));
  CHECK(y.flush() == 0);
  CHECK(y.sink.inner.commits == commits);
  CHECK(y.rig.driver.stats().writeback_refused == 0);
  CHECK(world.asked.size() == 2);
  // Until the document changes the record once more: a rename, and the edit still stands.
  y.author(doc::cmd_set(id_of(10), "name", JsonValue("elm")));
  CHECK(y.flush() == 0);
  CHECK(world.asked.size() == 3);
  CHECK(world.returned.size() == 2);
  CHECK(y.flush() == 0);
  CHECK(world.asked.size() == 3);

  // The next pass reads the edit, and the world is in sync again: what it moves is written unasked.
  y.pass();
  CHECK(world.entities.at(id_of(10)).body.position == Vec3{8.0f, 0.0f, 8.0f});
  world.asked.clear();
  y.moved(10, vec3(9, 0, 9));
  CHECK(y.flush() == 1);
  CHECK(world.asked.empty());
  CHECK(*y.d.property(id_of(10), "position") == vec3(9, 0, 9));
}

TEST_CASE("sim: a property cleared since is an edit, and a record deleted since is left out") {
  KnowingYard y;
  FakeWorld& world = y.rig.world;
  // Cleared, the property is its type's default, which is not where the world knew B to be.
  y.author(doc::cmd_clear(id_of(10), "position"));
  y.moved(10, vec3(6, 0, 6));
  CHECK(y.flush() == 0);
  CHECK(y.d.property(id_of(10), "position") == nullptr);
  CHECK(world.returned == std::vector<Id128>{id_of(10)});
  // Where the default is what the world knew, there was no edit of it. The rename has it asked.
  world.known[id_of(10)] = vec3(0, 0, 0);
  y.author(doc::cmd_set(id_of(10), "name", JsonValue("elm")));
  CHECK(y.flush() == 1);
  REQUIRE(y.d.property(id_of(10), "position") != nullptr);
  CHECK(*y.d.property(id_of(10), "position") == vec3(6, 0, 6));

  // A deleted record the world still holds: a command to it would have B's refused as well. A stood
  // at its type's default, which is what a property of a record that is gone reads as, so the value
  // alone would say that nobody edited it.
  world.known[id_of(10)] = vec3(6, 0, 6);
  y.moved(1, vec3(0, 0, 0));
  CHECK(y.flush() == 1);
  world.known[id_of(1)] = vec3(0, 0, 0);
  world.returned.clear();
  y.author(doc::cmd_delete(id_of(1)));
  y.moved(1, vec3(4, 0, 4));
  y.moved(10, vec3(7, 0, 7));
  CHECK(y.flush() == 1);
  CHECK(y.rig.driver.stats().writeback_refused == 0);
  CHECK(world.returned == std::vector<Id128>{id_of(1)});
  CHECK_FALSE(y.d.exists(id_of(1)));
  CHECK(*y.d.property(id_of(10), "position") == vec3(7, 0, 7));
}

TEST_CASE("sim: what the document refused is handed back to the target") {
  KnowingYard y;
  y.sink.refuse = true;
  y.moved(1, vec3(4, 0, 4));
  y.moved(10, vec3(6, 0, 6));
  CHECK(y.flush() == 0);
  CHECK(y.rig.driver.stats().writeback_refused == 1);
  CHECK(y.rig.world.returned == std::vector<Id128>{id_of(1), id_of(10)});
  CHECK(y.rig.world.asked.empty());
  // The world has not moved since, and says both again.
  y.sink.refuse = false;
  CHECK(y.flush() == 2);
  CHECK(y.rig.world.returned.size() == 2);
}

TEST_CASE("sim: a held record's refused change is said again at the back-off's pace, no faster") {
  // sim.md, "Write-back". One change, made once, keeps a run of refusals open for as long as the
  // document refuses, so the pace is all that bounds what it costs: asked again 2, 4, 8, 16, 32 and
  // 64 due flushes after the time before, then every 64.
  KnowingYard y;
  y.rig.driver.install_writeback();  // every tick
  const MaterializeStats& stats = y.rig.driver.stats();
  const auto ticks = [&y](u32 n) {
    for (u32 i = 0; i < n; ++i)
      y.rig.scheduler.step();
  };
  y.sink.refuse = true;
  y.moved(10, vec3(6, 0, 6));
  ticks(1);
  REQUIRE(stats.writeback_refused == 1);
  ticks(1);
  CHECK(stats.writeback_refused == 1);
  ticks(125);
  CHECK(stats.writeback_refused == 7);
  ticks(63);
  CHECK(stats.writeback_refused == 7);
  ticks(1);
  CHECK(stats.writeback_refused == 8);
  ticks(64);
  CHECK(stats.writeback_refused == 9);
  // The document takes it at the next flush that is made, and the run is over.
  y.sink.refuse = false;
  ticks(63);
  CHECK(*y.d.property(id_of(10), "position") == vec3(5, 0, 5));
  ticks(1);
  CHECK(*y.d.property(id_of(10), "position") == vec3(6, 0, 6));
  CHECK(stats.writeback_refused == 9);

  // An author's edit of the refused property ends a run as well: the row is left, nothing is to be
  // written, and what the world does next goes at the next due flush.
  y.rig.world.known[id_of(10)] = vec3(6, 0, 6);
  y.sink.refuse = true;
  y.moved(10, vec3(7, 0, 7));
  ticks(1);
  REQUIRE(stats.writeback_refused == 10);
  y.author(doc::cmd_set(id_of(10), "position", vec3(8, 0, 8)));
  ticks(2);
  CHECK(stats.writeback_refused == 10);
  y.sink.refuse = false;
  y.moved(1, vec3(4, 0, 4));
  ticks(1);
  CHECK(*y.d.property(id_of(1), "position") == vec3(4, 0, 4));
  CHECK(*y.d.property(id_of(10), "position") == vec3(8, 0, 8));
}

// A layer a game can switch (systems/world/layer_switches.h; docs/subsystems/world.md, "A layer a
// game can switch"; roadmap W412): a document with no switch is walked and stored as it was; a
// switched layer changes at once in a live tile and at its load in one that is not; what the world
// did to a thing about to go is kept; the state is the store's, so a save has it and a replay makes
// it again; and what cannot be done is refused whole. Over the real driver, document consumer, ring
// and store, with a fake world that keeps an entity a record; the bodies that stand on a switched
// layer are `layer_switch_bodies_tests.cpp`'s.
//
// The place: a rock (1) and the switches in the base; before the fire a hut (10) beside the origin
// and one 40 m east (11); after it a ruin of each (20, 21); and over them the layer the world
// writes back to.
#include <core/ids/id128.h>
#include <core/json/json.h>
#include <core/json/json_value.h>
#include <core/schema/json_reflect.h>
#include <core/schema/materialize.h>
#include <core/time/time.h>
#include <domain/doc/document.h>
#include <domain/doc/document_store.h>
#include <domain/sim/door.h>
#include <domain/sim/materialize.h>
#include <domain/sim/scheduler.h>
#include <foundation/io/vfs.h>
#include <foundation/store/database.h>
#include <foundation/store/event_log.h>
#include <systems/world/document_tiles.h>
#include <systems/world/layer_switches.h>
#include <systems/world/save_game.h>
#include <systems/world/state_hash.h>
#include <systems/world/tile_store.h>
#include <systems/world/world.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <filesystem>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace engine;
using namespace engine::world;

namespace {

const char* const k_node = "engine.world.Node";

constexpr u32 k_base = 0;
constexpr u32 k_before = 1;
constexpr u32 k_after = 2;
constexpr u32 k_run = 3;

constexpr u64 k_rock = 1;
constexpr u64 k_hut = 10;
constexpr u64 k_east_hut = 11;
constexpr u64 k_ruin = 20;
constexpr u64 k_east_ruin = 21;
constexpr u64 k_before_switch = 100;
constexpr u64 k_after_switch = 101;

Id128 id_of(u64 n) { return Id128::from_parts(0x1A7E, n); }

JsonValue vec3(f64 x, f64 y, f64 z) {
  JsonValue v = JsonValue::array();
  v.push_back(JsonValue(x));
  v.push_back(JsonValue(y));
  v.push_back(JsonValue(z));
  return v;
}

// Creates a record in `layer` and leaves the edit layer where it was.
void create_in(doc::Document& d, u32 layer, u64 n, const char* type, JsonValue initial) {
  const u32 edit = d.edit_layer();
  d.set_edit_layer(layer);
  Vector<doc::Diagnostic> diagnostics;
  const bool ok =
      d.apply(doc::cmd_create(id_of(n), type, Id128{}, std::move(initial)), nullptr, &diagnostics);
  d.set_edit_layer(edit);
  REQUIRE_MESSAGE(ok, (diagnostics.empty() ? std::string() : diagnostics[0].message));
}

void set_in(doc::Document& d, u32 layer, u64 n, const char* name, JsonValue value) {
  const u32 edit = d.edit_layer();
  d.set_edit_layer(layer);
  Vector<doc::Diagnostic> diagnostics;
  const bool ok = d.apply(doc::cmd_set(id_of(n), name, std::move(value)), nullptr, &diagnostics);
  d.set_edit_layer(edit);
  REQUIRE_MESSAGE(ok, (diagnostics.empty() ? std::string() : diagnostics[0].message));
}

void node(doc::Document& d, u32 layer, u64 n, f64 x, f64 z) {
  JsonValue props = JsonValue::object();
  props.set("name", JsonValue("n" + std::to_string(n)));
  props.set("position", vec3(x, 1.0, z));
  create_in(d, layer, n, k_node, std::move(props));
}

void layer_switch(doc::Document& d, u64 n, const char* name, const char* layer, bool shown,
                  const char* timing = nullptr) {
  JsonValue props = JsonValue::object();
  props.set("name", JsonValue(name));
  props.set("layer", JsonValue(layer));
  props.set("shown", JsonValue(shown));
  if (timing != nullptr) props.set("timing", JsonValue(timing));
  create_in(d, k_base, n, k_layer_switch_type, std::move(props));
}

// The layers and the things, without a switch.
void fill_place(doc::Document& d) {
  if (d.layer_count() == 0) d.add_layer("base", doc::LayerRole::Base);
  d.add_layer("before", doc::LayerRole::Feature);
  d.add_layer("after", doc::LayerRole::Feature);
  d.add_layer("run", doc::LayerRole::Feature);
  doc::LayerPartition partition;
  partition.tile_size = 32.0;
  for (const u32 layer : {k_base, k_before, k_after})
    d.set_layer_partition(layer, partition);
  node(d, k_base, k_rock, 5.0, 5.0);
  node(d, k_before, k_hut, 8.0, 8.0);
  node(d, k_before, k_east_hut, 40.0, 8.0);
  node(d, k_after, k_ruin, 8.0, 8.0);
  node(d, k_after, k_east_ruin, 40.0, 8.0);
  // The write-back's commands are written where the document is edited, so that layer is over every
  // layer whose things the world moves.
  d.set_edit_layer(k_run);
}

void fill_village(doc::Document& d) {
  fill_place(d);
  layer_switch(d, k_before_switch, "village.before", "before", true);
  layer_switch(d, k_after_switch, "village.after", "after", false);
}

doc::Document village() {
  doc::Document d;
  fill_village(d);
  return d;
}

// What came into the world and what left it: +n and -n, the record's number.
using Trace = std::vector<i64>;

struct FakeWorld {
  std::map<Id128, u64> entities;
  std::map<u64, Id128> by_handle;
  u64 next = 1;
  Trace trace;
  std::map<Id128, f64> made_at;          // the x a record's entity was last made or updated with
  Vector<sim::WriteBackChange> pending;  // what a system moved since the last flush

  static sim::EntityHandle materialize(void* c, const sim::EntityRecord& record, u8) {
    auto* self = static_cast<FakeWorld*>(c);
    if (record.source == nullptr) return {};
    auto it = self->entities.find(record.entity);
    if (it == self->entities.end()) {
      it = self->entities.emplace(record.entity, self->next).first;
      self->by_handle[self->next++] = record.entity;
    }
    const sim::RecordSource& source = *record.source;
    for (usize i = 0; i < source.values.size(); ++i) {
      if (std::string_view(source.mapping->fields[i].property) != "position") continue;
      f64 x = 0.0;
      if ((*source.values[i])[0].get_f64(x)) self->made_at[record.entity] = x;
    }
    self->trace.push_back(static_cast<i64>(record.entity.lo));
    return sim::EntityHandle{it->second};
  }
  static void dematerialize(void* c, sim::EntityHandle handle, sim::LeaveReason) {
    auto* self = static_cast<FakeWorld*>(c);
    const auto it = self->by_handle.find(handle.value);
    if (it == self->by_handle.end()) return;
    self->trace.push_back(-static_cast<i64>(it->second.lo));
    self->entities.erase(it->second);
    self->by_handle.erase(it);
  }
  static bool has_component(void*, const schema::TypeInfo&) { return true; }
  static sim::EntityHandle resolve(void* c, const Id128& id) {
    auto* self = static_cast<FakeWorld*>(c);
    const auto it = self->entities.find(id);
    return it != self->entities.end() ? sim::EntityHandle{it->second} : sim::EntityHandle{};
  }
  static void collect(void* c, Vector<sim::WriteBackChange>& out) {
    auto* self = static_cast<FakeWorld*>(c);
    for (sim::WriteBackChange& change : self->pending)
      out.push_back(std::move(change));
    self->pending.clear();
  }
};

// The write-back as a session commits it, one transaction, or refused.
struct Sink {
  doc::Document* document = nullptr;
  bool refuse = false;
  static bool commit(void* c, const sim::WriteBackBatch& batch) {
    auto* self = static_cast<Sink*>(c);
    if (self->refuse) return false;
    doc::Transaction transaction = self->document->begin(batch.attribution);
    for (const doc::Command& command : batch.commands) {
      if (!transaction.apply(command)) return false;
    }
    return transaction.commit();
  }
};

sim::ObserverSet at(f32 x, f32 z) {
  sim::ObserverSet set;
  set.add(WorldPos{static_cast<f64>(x), 0.0, static_cast<f64>(z)}, 1.0f);
  return set;
}

// A streamed world on 32 m tiles, simulated in the ring's inner 1.5: from the origin the tiles
// (-1..0, -1..0), so the huts' and ruins' first is live and the one 40 m east is not.
struct Rig {
  static sim::MaterializeConfig config() {
    sim::MaterializeConfig c;
    c.writeback_every = 0;
    return c;
  }
  static RingParams ring() {
    RingParams p;
    p.ring_count = 2;
    p.radius[0] = 1.5f;
    p.radius[1] = 3.0f;
    p.max_activations = 0;
    p.max_deactivations = 0;
    return p;
  }

  explicit Rig(doc::Document& d, const std::string& path = std::string())
      : document(&d),
        driver(scheduler, config()),
        sink{&d, false},
        world(ring()),
        document_tiles(driver, scheduler, 32.0f) {
    sim::MaterializationHooks row;
    row.name = "fake";
    row.context = &fake;
    row.materialize = &FakeWorld::materialize;
    row.dematerialize = &FakeWorld::dematerialize;
    scheduler.add_hooks(row);
    sim::MaterializeTarget target;
    target.context = &fake;
    target.name = "fake";
    target.has_component = &FakeWorld::has_component;
    target.resolve = &FakeWorld::resolve;
    target.collect_writeback = &FakeWorld::collect;
    driver.set_target(target);
    driver.set_writeback_sink(sim::WriteBackSink{&sink, &Sink::commit});
    REQUIRE((path.empty() ? store.open_memory() : store.open(path)) == store::Status::Ok);
    document_tiles.bind(&d);
    world.add_consumer(document_tiles.consumer(0x1, &world.ring()));
  }

  LayerSwitchesBinding binding() {
    LayerSwitchesBinding b;
    b.document = document;
    b.driver = &driver;
    b.document_tiles = &document_tiles;
    b.ring = &world.ring();
    b.store = &store;
    return b;
  }
  void bind() {
    std::string error;
    REQUIRE_MESSAGE(switches.bind(binding(), error), error);
  }
  void look_from(f32 x, f32 z) { world.update(at(x, z), scheduler.tick().value); }

  // The fire: the huts go and the ruins come, in one call. `back` is the other way.
  static std::vector<LayerChange> fire(bool back = false) {
    return {LayerChange{id_of(k_before_switch), back}, LayerChange{id_of(k_after_switch), !back}};
  }
  LayerSwitchReport apply(const std::vector<LayerChange>& changes) {
    LayerSwitchReport report;
    std::string error;
    const bool ok = switches.apply(changes, scheduler.tick(), scheduler.game_time(),
                                   store::EventOrigin::Deterministic, report, error);
    REQUIRE_MESSAGE(ok, error);
    return report;
  }
  // The sentence a call is refused with.
  std::string refused(const std::vector<LayerChange>& changes) {
    LayerSwitchReport report;
    std::string error;
    CHECK_FALSE(switches.apply(changes, scheduler.tick(), scheduler.game_time(),
                               store::EventOrigin::Deterministic, report, error));
    CHECK(report.switched == 0);
    return error;
  }

  bool holds(u64 n) const { return driver.holds(id_of(n)); }
  Trace take() { return std::exchange(fake.trace, {}); }

  // The world moved record `n` to (x, z), for the next flush to write back.
  void move(u64 n, f64 x, f64 z) {
    const schema::MaterializeInfo* mapping = schema::MaterializeRegistry::global().find(k_node);
    REQUIRE(mapping != nullptr);
    u32 row = 0;
    while (std::string_view(mapping->fields[row].property) != "position")
      ++row;
    sim::WriteBackChange change;
    change.record = id_of(n);
    change.mapping = mapping;
    change.row = row;
    change.value = vec3(x, 1.0, z);
    fake.pending.push_back(change);
  }

  u64 states() {
    u64 rows = 0;
    REQUIRE(store.log().count_projections(k_layer_switch_tile, rows) == store::Status::Ok);
    return rows;
  }
  StateHash hash() {
    StateHash h;
    REQUIRE(state_hash(scheduler.tick().value, scheduler.game_time().us, *document, &store.log(),
                       h) == store::Status::Ok);
    return h;
  }

  doc::Document* document;
  sim::SimScheduler scheduler;
  FakeWorld fake;
  sim::Materializer driver;
  WorldStore store;
  Sink sink;
  World world;
  DocumentTiles document_tiles;
  LayerSwitches switches;  // last: it takes its gate off the driver as it goes
};

f64 x_of(const doc::Document& d, u64 n) {
  const JsonValue* position = d.property(id_of(n), "position");
  REQUIRE(position != nullptr);
  f64 x = 0.0;
  REQUIRE((*position)[0].get_f64(x));
  return x;
}

bool says(const std::string& sentence, const char* words) {
  return sentence.find(words) != std::string::npos;
}

}  // namespace

TEST_CASE("world layers: a document with no switch streams and is stored as it was") {
  doc::Document plain;
  fill_place(plain);
  doc::Document same;
  fill_place(same);
  Rig bare(plain);
  Rig bound(same);
  bound.bind();
  REQUIRE(bound.switches.size() == 0);  // the premise: bound, and nothing to switch
  CHECK_FALSE(bound.driver.gated());    // not even a gate that admits everything

  LayerSwitchReport report;
  std::string error;
  for (const f32 x : {0.0f, 40.0f, 1000.0f, 0.0f}) {
    CAPTURE(x);
    bare.scheduler.step();
    bound.scheduler.step();
    bare.look_from(x, 0.0f);
    REQUIRE(bound.switches.refresh(bound.scheduler.tick(), bound.scheduler.game_time(), report,
                                   error));
    REQUIRE(bound.switches.apply_requested(bound.scheduler.tick(), bound.scheduler.game_time(),
                                           report, error));
    bound.look_from(x, 0.0f);
    CHECK(bound.driver.last_order_hash() == bare.driver.last_order_hash());
    CHECK(bound.take() == bare.take());
  }
  CHECK(bound.driver.stats().hook_calls == bare.driver.stats().hook_calls);
  CHECK(bound.driver.stats().hook_calls > 0);
  // Both sides of a place nobody made switchable are in the world, as they always were.
  CHECK(bound.holds(k_hut));
  CHECK(bound.holds(k_ruin));
  CHECK(bound.states() == 0);
  CHECK(bound.hash().value == bare.hash().value);
}

TEST_CASE("world layers: a tile comes in on the side that is shown") {
  doc::Document d = village();
  Rig rig(d);
  rig.bind();
  REQUIRE(rig.switches.size() == 2);
  const Id128* before = rig.switches.find("village.before");
  REQUIRE(before != nullptr);
  CHECK(*before == id_of(k_before_switch));
  CHECK(rig.switches.find("village") == nullptr);
  CHECK(rig.switches.shown(id_of(k_before_switch)));
  CHECK_FALSE(rig.switches.shown(id_of(k_after_switch)));

  rig.look_from(0.0f, 0.0f);
  CHECK(rig.holds(k_rock));
  CHECK(rig.holds(k_hut));
  CHECK_FALSE(rig.holds(k_ruin));
  CHECK(rig.states() == 0);  // authored: nothing is the world's yet
}

TEST_CASE("world layers: a live tile changes at the switch and one that is not at its load") {
  doc::Document d = village();
  Rig rig(d);
  rig.bind();
  rig.look_from(0.0f, 0.0f);
  REQUIRE(rig.holds(k_hut));
  REQUIRE_FALSE(rig.holds(k_east_hut));  // its tile is outside the simulated ring
  rig.take();

  const LayerSwitchReport report = rig.apply(Rig::fire());
  CHECK(report.switched == 2);
  CHECK(report.world.dematerialized == 1);
  CHECK(report.world.created == 1);
  const Trace seen = rig.take();
  // The hut goes before the ruin comes, and the rock is not touched.
  CHECK(seen == Trace{-static_cast<i64>(k_hut), static_cast<i64>(k_ruin)});
  CHECK(rig.states() == 2);

  // The one 40 m east has the side that is shown when somebody comes to it.
  rig.look_from(40.0f, 0.0f);
  CHECK(rig.holds(k_east_ruin));
  CHECK_FALSE(rig.holds(k_east_hut));
  // And back again, both tiles live now.
  CHECK(rig.apply(Rig::fire(true)).world.created == 2);
  CHECK(rig.holds(k_east_hut));
  CHECK(rig.holds(k_hut));
  CHECK_FALSE(rig.holds(k_ruin));
}

TEST_CASE("world layers: a switch to the state it has does nothing at all") {
  doc::Document d = village();
  Rig rig(d);
  rig.bind();
  rig.look_from(0.0f, 0.0f);
  rig.move(k_hut, 9.0, 8.0);
  const u64 before = rig.hash().value;
  CHECK(rig.apply(Rig::fire(true)).switched == 0);
  CHECK(rig.states() == 0);
  CHECK(rig.fake.pending.size() == 1);  // not even the flush
  CHECK(rig.hash().value == before);
}

TEST_CASE("world layers: what the world moved is in the document before its layer is hidden") {
  doc::Document d = village();
  Rig rig(d);
  rig.bind();
  rig.look_from(0.0f, 0.0f);
  REQUIRE(rig.holds(k_hut));
  rig.move(k_hut, 12.0, 8.0);
  REQUIRE(x_of(d, k_hut) == 8.0);
  REQUIRE(rig.fake.made_at.at(id_of(k_hut)) == 8.0);

  rig.apply(Rig::fire());
  CHECK_FALSE(rig.holds(k_hut));
  CHECK(x_of(d, k_hut) == 12.0);
  rig.fake.made_at.clear();
  // It comes back where the world left it, not where it was authored.
  rig.apply(Rig::fire(true));
  CHECK(rig.holds(k_hut));
  REQUIRE(rig.fake.made_at.count(id_of(k_hut)) == 1);
  CHECK(rig.fake.made_at.at(id_of(k_hut)) == 12.0);
}

TEST_CASE("world layers: a switch writes no command to the document") {
  doc::Document d = village();
  Rig rig(d);
  rig.bind();
  rig.look_from(0.0f, 0.0f);
  REQUIRE(rig.fake.pending.empty());
  const u64 revision = d.revision();
  const u32 patches = d.journal().size();
  const u64 document = rig.hash().document;
  rig.apply(Rig::fire());
  CHECK(d.revision() == revision);
  CHECK(d.journal().size() == patches);
  const StateHash after = rig.hash();
  CHECK(after.document == document);
  CHECK(after.projection_count == 2);
  CHECK(after.event_count == 2);
}

TEST_CASE("world layers: a property a hidden layer sets on another layer's thing still composes") {
  doc::Document d = village();
  set_in(d, k_after, k_rock, "name", JsonValue("scorched"));
  doc::ResolvedObject rock;
  REQUIRE(d.resolve(id_of(k_rock), rock));
  REQUIRE(rock.defining_layer == k_base);
  Rig rig(d);
  rig.bind();
  REQUIRE_FALSE(rig.switches.shown(id_of(k_after_switch)));
  rig.look_from(0.0f, 0.0f);
  CHECK(rig.holds(k_rock));
  const JsonValue* name = d.property(id_of(k_rock), "name");
  REQUIRE(name != nullptr);
  CHECK(name->as_string() == "scorched");
  // Shown and hidden again with the rock in the world: a gate that asked which layers have a record
  // of it, and not which one defines it, would let it go here.
  rig.apply(Rig::fire());
  rig.take();
  rig.apply(Rig::fire(true));
  CHECK(rig.holds(k_rock));
  CHECK(rig.take() == Trace{-static_cast<i64>(k_ruin), static_cast<i64>(k_hut)});
}

TEST_CASE("world layers: an edit in a hidden layer is unmade until the layer is shown") {
  doc::Document d = village();
  Rig rig(d);
  rig.bind();
  rig.look_from(0.0f, 0.0f);
  rig.driver.materialize(d, sim::MaterializeScope::live());
  rig.take();
  set_in(d, k_after, k_ruin, "name", JsonValue("the inn"));
  node(d, k_after, 22, 12.0, 12.0);
  const sim::MaterializeReport pass = rig.driver.materialize(d, sim::MaterializeScope::live());
  CHECK(pass.created == 0);
  CHECK(rig.take().empty());
  rig.apply(Rig::fire());
  CHECK(rig.holds(k_ruin));
  CHECK(rig.holds(22));
}

TEST_CASE("world layers: a save between the sides loads to the same world") {
  const test::TempDir tmp("engine_world_layer_save");
  const std::string dir = tmp.file("doc");
  io::Vfs vfs;
  doc::Document d;
  doc::DocumentManifest doc_manifest;
  std::string error;
  REQUIRE_MESSAGE(doc::DocumentStore::create(vfs, dir, "Village", d, doc_manifest, &error), error);
  fill_village(d);
  REQUIRE_MESSAGE(doc::DocumentStore::save(vfs, dir, d, doc_manifest, &error), error);

  Rig rig(d, dir + "/world.db");
  rig.bind();
  rig.look_from(0.0f, 0.0f);

  // The formats a save names: the state's two only once there is a state.
  auto save = [&](const char* name) {
    SaveManifest manifest;
    manifest.tick = rig.scheduler.tick().value;
    manifest.game_time_us = rig.scheduler.game_time().us;
    manifest.world_seed = 1;
    manifest.state_hash = hash_hex(rig.hash().value);
    SaveInputs inputs;
    inputs.document_dir = dir;
    inputs.document = &d;
    inputs.store = &rig.store.database();
    std::string why;
    REQUIRE_MESSAGE(write_save(tmp.file(name), inputs, manifest, why), why);
    SaveManifest read;
    SaveCheck check;
    REQUIRE_MESSAGE(read_save(tmp.file(name), read, check, why), why);
    return read;
  };
  auto names = [](const SaveManifest& manifest, const char* type) {
    return std::any_of(manifest.versions.begin(), manifest.versions.end(),
                       [&](const SaveVersion& v) { return v.name == type; });
  };
  const SaveManifest first = save("save-before");
  CHECK(names(first, "engine.world.LayerSwitch"));
  CHECK_FALSE(names(first, "engine.world.LayerSwitchState"));
  CHECK_FALSE(names(first, "engine.world.LayerSwitched"));

  rig.apply(Rig::fire());
  REQUIRE(rig.states() == 2);
  REQUIRE_MESSAGE(doc::DocumentStore::save(vfs, dir, d, doc_manifest, &error), error);
  const SaveManifest second = save("save-after");
  CHECK(names(second, "engine.world.LayerSwitchState"));
  CHECK(names(second, "engine.world.LayerSwitched"));

  const std::string restored = tmp.file("restored");
  REQUIRE(std::filesystem::create_directories(restored));
  REQUIRE_MESSAGE(restore_save_files(tmp.file("save-after"), second, restored, error), error);
  doc::Document loaded;
  doc::DocumentManifest loaded_manifest;
  REQUIRE_MESSAGE(doc::DocumentStore::load(vfs, restored, loaded, loaded_manifest, &error), error);
  Rig again(loaded, restored + "/world.db");
  CHECK(again.hash().value == rig.hash().value);
  again.bind();
  CHECK_FALSE(again.switches.shown(id_of(k_before_switch)));
  again.look_from(0.0f, 0.0f);
  CHECK(again.holds(k_ruin));
  CHECK_FALSE(again.holds(k_hut));
  // The huts were never made, where a side read late would be made and let go.
  for (const i64 n : again.take())
    CHECK(n != static_cast<i64>(k_hut));

  // And the two go on alike.
  const LayerSwitchReport went = rig.apply(Rig::fire(true));
  const LayerSwitchReport goes = again.apply(Rig::fire(true));
  CHECK(went.world.created == goes.world.created);
  CHECK(again.hash().value == rig.hash().value);
  CHECK(again.driver.last_order_hash() == rig.driver.last_order_hash());
}

TEST_CASE("world layers: a replay switches at the recorded tick from the door alone") {
  doc::Document d = village();
  Rig run(d);
  run.bind();
  sim::Door door;
  door.install(run.scheduler);
  door.on(LayerSwitches::door_kind(), run.switches.door_handler());
  run.look_from(0.0f, 0.0f);
  std::vector<u64> held;  // whether the hut stands in each tick, a bit a tick
  auto note = [](Rig& rig, std::vector<u64>& out) { out.push_back(rig.holds(k_hut) ? 1u : 0u); };
  LayerSwitchReport report;
  std::string error;
  for (u64 t = 1; t <= 30; ++t) {
    run.scheduler.step();
    note(run, held);
    if (t != 10 && t != 20 && t != 30) continue;
    REQUIRE_MESSAGE(run.switches.apply_through(door, sim::DoorOrigin::Player, Rig::fire(t == 20),
                                               run.scheduler.tick(), run.scheduler.game_time(),
                                               report, error),
                    error);
    CHECK(report.switched == 2);
  }
  REQUIRE(door.entries().size() == 3);
  CHECK(door.entries()[0].tick == 11);
  // One that changes nothing is no entry.
  REQUIRE(run.switches.apply_through(door, sim::DoorOrigin::Player, Rig::fire(),
                                     run.scheduler.tick(), run.scheduler.game_time(), report,
                                     error));
  CHECK(door.entries().size() == 3);

  doc::Document e = village();
  Rig replay(e);
  replay.bind();
  sim::Door back;
  back.install(replay.scheduler);
  back.on(LayerSwitches::door_kind(), replay.switches.door_handler());
  for (const sim::DoorEntry& entry : door.entries())
    REQUIRE(back.add_recorded(entry, door.payload(entry)));
  back.begin_replay();
  replay.look_from(0.0f, 0.0f);
  std::vector<u64> held_again;
  for (u64 t = 1; t <= 30; ++t) {
    replay.scheduler.step();
    note(replay, held_again);
  }
  // Its own calls are refused: the record says when.
  CHECK_FALSE(replay.switches.apply_through(back, sim::DoorOrigin::Player, Rig::fire(true),
                                            replay.scheduler.tick(), replay.scheduler.game_time(),
                                            report, error));
  CHECK(says(error, "replaying"));
  CHECK(back.replay_pending() == 1);  // the one after the last tick
  CHECK(held_again == held);
  CHECK(replay.switches.stats().replayed == 3);
  CHECK(back.stats().unhandled == 0);
  // The same rows with the same ticks and times, whoever applied them.
  CHECK(replay.hash().value == run.hash().value);
  CHECK(replay.hash().event_count == 6);
  CHECK(replay.driver.last_order_hash() == run.driver.last_order_hash());
}

TEST_CASE("world layers: what a system asks for is applied after its tick and is in no door") {
  doc::Document d = village();
  Rig rig(d);
  rig.bind();
  sim::Door door;
  door.install(rig.scheduler);
  sim::SystemDesc fire;
  fire.name = "test.fire";
  fire.phase = sim::TickPhase::Input;
  fire.writes_resources = sim::resource_mask("world.layer_switches");
  fire.context = &rig.switches;
  fire.begin_tick = [](sim::SystemContext& c) {
    if (c.tick.value != 5) return;
    auto* switches = static_cast<LayerSwitches*>(c.context);
    switches->request(id_of(k_before_switch), true);  // and thinks again: the last word stands
    switches->request(id_of(k_before_switch), false);
    switches->request(id_of(k_after_switch), true);
  };
  rig.scheduler.add_system(fire);
  rig.look_from(0.0f, 0.0f);
  LayerSwitchReport report;
  std::string error;
  for (u64 t = 1; t <= 8; ++t) {
    rig.scheduler.step();
    CHECK(rig.holds(k_hut) == (t <= 5));  // nothing changes inside the tick that asked
    REQUIRE_MESSAGE(rig.switches.apply_requested(rig.scheduler.tick(), rig.scheduler.game_time(),
                                                 report, error),
                    error);
    CHECK(report.switched == (t == 5 ? 2u : 0u));
  }
  CHECK(rig.holds(k_ruin));
  CHECK(door.entries().empty());
  struct Seen {
    u32 rows = 0;
    u32 computed = 0;
    u64 tick = 0;
  } seen;
  REQUIRE(rig.store.log().replay(
              k_layer_switch_tile, 0,
              [](const store::EventRecord& row, void* user) {
                auto* s = static_cast<Seen*>(user);
                ++s->rows;
                if (row.origin == store::EventOrigin::Deterministic) ++s->computed;
                s->tick = row.sim_tick;
              },
              &seen) == store::Status::Ok);
  CHECK(seen.rows == 2);
  CHECK(seen.computed == 2);
  CHECK(seen.tick == 5);
}

TEST_CASE("world layers: a refused switch changes nothing and says why") {
  doc::Document d = village();
  layer_switch(d, 102, "village.rebuilt", "rebuilt", false);
  Rig rig(d);
  rig.bind();
  REQUIRE(rig.switches.size() == 3);
  rig.look_from(0.0f, 0.0f);
  rig.take();
  const u64 before = rig.hash().value;

  // Whole: a good change beside a bad one is not made either.
  const LayerChange good{id_of(k_before_switch), false};
  CHECK(says(rig.refused({good, LayerChange{id_of(k_hut), false}}), "no layer switch"));
  CHECK(says(rig.refused({good, good}), "named twice"));
  CHECK(says(rig.refused({good, LayerChange{id_of(102), true}}), "'rebuilt'"));
  CHECK(rig.hash().value == before);

  // The document refuses the world's write-back: the hut would lose what was done to it.
  rig.move(k_hut, 12.0, 8.0);
  rig.sink.refuse = true;
  CHECK(says(rig.refused({good}), "write-back"));
  CHECK(rig.hash().value == before);
  rig.sink.refuse = false;

  CHECK(rig.holds(k_hut));
  CHECK_FALSE(rig.holds(k_ruin));
  CHECK(rig.take().empty());
  CHECK(rig.states() == 0);
  CHECK(rig.switches.stats().refused == 4);
  CHECK(rig.switches.stats().switched == 0);

  // No store: every switch stands as it was authored.
  LayerSwitchesBinding none = rig.binding();
  none.store = nullptr;
  std::string error;
  REQUIRE_MESSAGE(rig.switches.bind(none, error), error);
  CHECK(says(rig.refused({good}), "no store"));
  // One that was given and is not open is a fault of the order things were done in.
  WorldStore closed;
  none.store = &closed;
  CHECK_FALSE(rig.switches.bind(none, error));
  CHECK(says(error, "not open"));
}

TEST_CASE("world layers: a store that does not take the state refuses the switch") {
  doc::Document d = village();
  Rig rig(d);
  rig.bind();
  rig.look_from(0.0f, 0.0f);
  rig.take();
  const u64 before = rig.hash().value;
  {
    // Somebody else's transaction is open, so the switch's cannot begin.
    store::Transaction other;
    REQUIRE(rig.store.database().begin(other) == store::Status::Ok);
    CHECK(says(rig.refused(Rig::fire()), "the store did not take"));
  }
  CHECK(rig.take().empty());
  CHECK(rig.holds(k_hut));
  CHECK_FALSE(rig.holds(k_ruin));
  CHECK(rig.switches.shown(id_of(k_before_switch)));
  CHECK_FALSE(rig.switches.shown(id_of(k_after_switch)));
  CHECK(rig.states() == 0);
  CHECK(rig.hash().value == before);
  // Nothing of the refused call is in the way of the next.
  CHECK(rig.apply(Rig::fire()).switched == 2);
  CHECK(rig.holds(k_ruin));
}

TEST_CASE("world layers: the driver has a gate only while a layer is hidden") {
  doc::Document d = village();
  Rig rig(d);
  rig.bind();
  CHECK(rig.driver.gated());
  rig.look_from(0.0f, 0.0f);
  rig.apply({LayerChange{id_of(k_after_switch), true}});
  CHECK_FALSE(rig.driver.gated());
  CHECK(rig.holds(k_hut));
  CHECK(rig.holds(k_ruin));
  rig.apply({LayerChange{id_of(k_before_switch), false}});
  CHECK(rig.driver.gated());
  rig.switches.unbind();
  CHECK_FALSE(rig.driver.gated());
}

TEST_CASE("world layers: there and back in one tick is the same world and not the same store") {
  doc::Document d = village();
  Rig rig(d);
  rig.bind();
  rig.look_from(0.0f, 0.0f);
  rig.take();
  const StateHash before = rig.hash();
  rig.apply(Rig::fire());
  rig.apply(Rig::fire(true));
  CHECK(rig.take() == Trace{-static_cast<i64>(k_hut), static_cast<i64>(k_ruin),
                            -static_cast<i64>(k_ruin), static_cast<i64>(k_hut)});
  const StateHash after = rig.hash();
  CHECK(after.document == before.document);
  CHECK(after.event_count == 4);  // each change happened
  CHECK(after.projection_count == 2);
  CHECK(after.value != before.value);
}

TEST_CASE("world layers: a switch before the first pass makes nothing to let go") {
  doc::Document d = village();
  Rig rig(d);
  rig.bind();
  const LayerSwitchReport report = rig.apply(Rig::fire());
  CHECK(report.switched == 2);
  CHECK(report.world.created == 0);
  CHECK(rig.take().empty());
  rig.look_from(0.0f, 0.0f);
  CHECK(rig.holds(k_ruin));
  const Trace seen = rig.take();
  CHECK(std::count(seen.begin(), seen.end(), static_cast<i64>(k_hut)) == 0);
}

TEST_CASE("world layers: bound in a running world it lets go what is hidden and no more") {
  doc::Document d = village();
  Rig rig(d);
  rig.look_from(0.0f, 0.0f);
  REQUIRE(rig.holds(k_hut));
  REQUIRE(rig.holds(k_ruin));
  rig.take();
  rig.bind();
  CHECK(rig.take() == Trace{-static_cast<i64>(k_ruin)});
  rig.apply(Rig::fire());
  rig.take();
  // Bound again, the state read back from the store is the one it had.
  rig.switches.unbind();
  rig.bind();
  CHECK_FALSE(rig.switches.shown(id_of(k_before_switch)));
  CHECK(rig.take().empty());
  CHECK(rig.holds(k_ruin));
}

TEST_CASE("world layers: a state in the store that does not fit the document is said or waits") {
  doc::Document d = village();
  layer_switch(d, 102, "village.rebuilt", "rebuilt", false);
  Rig rig(d);
  const u32 kind = schema::stable_type_id(schema::type_of<LayerSwitchState>().qualified_name);
  auto put = [&](u64 n, const std::string& blob) {
    store::ProjectionRecord row;
    row.entity = id_of(n);
    row.tile = k_layer_switch_tile;
    row.kind = kind;
    row.blob = std::span<const u8>(reinterpret_cast<const u8*>(blob.data()), blob.size());
    REQUIRE(rig.store.log().upsert_projection(row) == store::Status::Ok);
  };
  auto put_shown = [&](u64 n) {
    LayerSwitchState state;
    state.record = id_of(n);
    state.shown = true;
    put(n, write_json(schema::to_json(state)));
  };
  // Of a switch the document no longer has, and of one whose layer it does not have.
  put_shown(999);
  put_shown(102);
  rig.bind();
  CHECK(rig.switches.size() == 3);
  CHECK(rig.switches.shown(id_of(102)));  // the game's word, for when the layer is there
  rig.look_from(0.0f, 0.0f);
  CHECK(rig.holds(k_hut));
  CHECK_FALSE(rig.holds(k_ruin));
  CHECK(rig.states() == 2);  // read, and neither row is dropped

  // One that does not read refuses the bind: a guess would show the wrong side.
  put(k_before_switch, "not a state");
  std::string error;
  CHECK_FALSE(rig.switches.bind(rig.binding(), error));
  CHECK(says(error, "does not read"));
  CHECK_FALSE(rig.driver.gated());
}

TEST_CASE("world layers: a switch that asks for OnceLeft is refused by name on every road") {
  // As it is read for a world: nothing is bound.
  doc::Document asks = village();
  layer_switch(asks, 103, "camp", "base", true, "OnceLeft");
  Rig none(asks);
  // The premises: no gate and no state yet, and a side that a bind which held would hide.
  REQUIRE_FALSE(none.driver.gated());
  REQUIRE(none.states() == 0);
  const JsonValue* after_shown = asks.property(id_of(k_after_switch), "shown");
  REQUIRE(after_shown != nullptr);
  REQUIRE(write_json(*after_shown) == "false");
  const u64 revision = asks.revision();
  const StateHash before = none.hash();
  std::string error;
  CHECK_FALSE(none.switches.bind(none.binding(), error));
  CHECK(says(error, "OnceLeft"));
  CHECK(says(error, "'camp'"));
  CHECK(none.switches.size() == 0);
  CHECK_FALSE(none.driver.gated());
  CHECK(asks.revision() == revision);
  CHECK(none.states() == 0);
  CHECK(none.hash().value == before.value);  // the document and every row of the store
  // No switch is half in force: both sides of the place come in.
  none.look_from(0.0f, 0.0f);
  CHECK(none.holds(k_hut));
  CHECK(none.holds(k_ruin));

  // And as an author's edit of a running world's document, with a change of `shown` beside it: the
  // edit is not half taken, and the hut stands.
  doc::Document d = village();
  Rig rig(d);
  rig.bind();
  rig.look_from(0.0f, 0.0f);
  REQUIRE(rig.holds(k_hut));
  rig.take();
  set_in(d, k_base, k_before_switch, "timing", JsonValue("OnceLeft"));
  set_in(d, k_base, k_before_switch, "shown", JsonValue(false));
  LayerSwitchReport report;
  for (u32 call = 0; call < 2; ++call) {
    CAPTURE(call);  // the second is refused as well: a refused edit is not forgotten
    error.clear();
    CHECK_FALSE(rig.switches.refresh(rig.scheduler.tick(), rig.scheduler.game_time(), report,
                                     error));
    CHECK(says(error, "OnceLeft"));
    CHECK(says(error, "'village.before'"));
    CHECK(rig.switches.shown(id_of(k_before_switch)));
    CHECK(rig.holds(k_hut));
    CHECK(rig.take().empty());
  }
  // With the policy that is built, the rest of the edit is followed.
  set_in(d, k_base, k_before_switch, "timing", JsonValue("AtOnce"));
  REQUIRE_MESSAGE(rig.switches.refresh(rig.scheduler.tick(), rig.scheduler.game_time(), report,
                                       error),
                  error);
  CHECK(report.switched == 1);
  CHECK_FALSE(rig.holds(k_hut));
}

TEST_CASE("world layers: two switches on one layer are refused naming both") {
  doc::Document d = village();
  layer_switch(d, 104, "the.other", "before", true);
  Rig rig(d);
  std::string error;
  CHECK_FALSE(rig.switches.bind(rig.binding(), error));
  CHECK(says(error, "village.before"));
  CHECK(says(error, "the.other"));
  // And the world is as if nobody had asked: every layer is there.
  rig.look_from(0.0f, 0.0f);
  CHECK(rig.holds(k_hut));
  CHECK(rig.holds(k_ruin));
}

TEST_CASE("world layers: an edit of a switch is followed and the game's word stands over it") {
  doc::Document d = village();
  Rig rig(d);
  rig.bind();
  rig.look_from(0.0f, 0.0f);
  REQUIRE(rig.holds(k_hut));
  LayerSwitchReport report;
  std::string error;
  auto refresh = [&] {
    REQUIRE_MESSAGE(rig.switches.refresh(rig.scheduler.tick(), rig.scheduler.game_time(), report,
                                         error),
                    error);
  };
  // An edit of something else is not one.
  set_in(d, k_base, k_rock, "name", JsonValue("boulder"));
  refresh();
  CHECK(report.switched == 0);

  // Authored the other way before any game has said.
  set_in(d, k_base, k_after_switch, "shown", JsonValue(true));
  refresh();
  CHECK(report.switched == 1);
  CHECK(rig.holds(k_ruin));
  CHECK(rig.states() == 0);  // authored still, and nothing of the world's

  // The game hides the huts; an author's later edit of that switch does not bring them back.
  rig.apply({LayerChange{id_of(k_before_switch), false}});
  REQUIRE_FALSE(rig.holds(k_hut));
  set_in(d, k_base, k_before_switch, "shown", JsonValue(true));
  refresh();
  CHECK(report.switched == 0);
  CHECK_FALSE(rig.holds(k_hut));

  // Deleted, it leaves a layer like any other.
  const u32 edit = d.edit_layer();
  d.set_edit_layer(k_base);
  REQUIRE(d.apply(doc::cmd_delete(id_of(k_before_switch)), nullptr, nullptr));
  d.set_edit_layer(edit);
  refresh();
  CHECK(rig.switches.size() == 1);
  CHECK(report.switched == 1);
  CHECK(rig.holds(k_hut));
}

// The driver's gate (domain/sim/materialize.h, `MaterializeGate` and `regate`; docs/subsystems/
// sim.md, "A gate"; roadmap W412): with none, or with one that refuses nothing, the walk is the one
// it was; a refused record is skipped with its reason and let go where it was held; and `regate`
// asks again about the records it is given and no others. Over the driver's own test types
// (sim_world.schema) and a fake world that notes what comes and what goes, in order.
#include <core/ids/id128.h>
#include <core/json/json_value.h>
#include <domain/doc/document.h>
#include <domain/doc/partition.h>
#include <domain/sim/materialize.h>
#include <domain/sim/scheduler.h>

#include <doctest/doctest.h>

#include <map>
#include <schemas/sim_world.h>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

using namespace engine;
using namespace engine::sim;

namespace {

const char* const k_crate = "engine.sim.test.Crate";
const char* const k_shelf = "engine.sim.test.Shelf";

Id128 id_of(u64 n) { return Id128::from_parts(0x6A7E, n); }

// What came into the world and what left it: +n and -n, the record's number.
using Trace = std::vector<i64>;

struct FakeWorld {
  std::map<Id128, u64> entities;
  std::map<u64, Id128> by_handle;
  u64 next = 1;
  Trace trace;
  u32 removed = 0;   // left as gone from where they were
  u32 unloaded = 0;  // left as there still, and not simulated

  static EntityHandle materialize(void* context, const EntityRecord& record, u8) {
    auto* self = static_cast<FakeWorld*>(context);
    if (record.source == nullptr) return {};
    auto it = self->entities.find(record.entity);
    if (it == self->entities.end()) {
      it = self->entities.emplace(record.entity, self->next).first;
      self->by_handle[self->next++] = record.entity;
    }
    self->trace.push_back(static_cast<i64>(record.entity.lo));
    return EntityHandle{it->second};
  }
  static void dematerialize(void* context, EntityHandle handle, LeaveReason reason) {
    auto* self = static_cast<FakeWorld*>(context);
    ++(reason == LeaveReason::Removed ? self->removed : self->unloaded);
    const auto it = self->by_handle.find(handle.value);
    if (it == self->by_handle.end()) return;
    self->trace.push_back(-static_cast<i64>(it->second.lo));
    self->entities.erase(it->second);
    self->by_handle.erase(it);
  }
  static bool has_component(void*, const schema::TypeInfo&) { return true; }
  static EntityHandle resolve(void* context, const Id128& id) {
    auto* self = static_cast<FakeWorld*>(context);
    const auto it = self->entities.find(id);
    return it != self->entities.end() ? EntityHandle{it->second} : EntityHandle{};
  }
};

// A gate that refuses a set of records, and counts how often it is asked.
struct Refusals {
  std::set<Id128> refused;
  u32 asked = 0;
  static bool admits(void* context, const doc::Document&, const Id128& id) {
    auto* self = static_cast<Refusals*>(context);
    ++self->asked;
    return self->refused.count(id) == 0;
  }
  MaterializeGate gate() { return MaterializeGate{this, "test.refusals", &admits}; }
};

struct Rig {
  SimScheduler scheduler;
  FakeWorld world;
  Materializer driver;

  Rig() : driver(scheduler, config()) {
    MaterializationHooks row;
    row.name = "fake";
    row.context = &world;
    row.materialize = &FakeWorld::materialize;
    row.dematerialize = &FakeWorld::dematerialize;
    scheduler.add_hooks(row);
    MaterializeTarget target;
    target.context = &world;
    target.name = "fake";
    target.has_component = &FakeWorld::has_component;
    target.resolve = &FakeWorld::resolve;
    driver.set_target(target);
  }
  static MaterializeConfig config() {
    MaterializeConfig c;
    c.tier = 0;
    c.writeback_every = 0;
    return c;
  }
  Trace take() { return std::exchange(world.trace, {}); }
};

void create(doc::Document& d, u64 n, const char* type, f64 x, u64 parent = 0) {
  JsonValue position = JsonValue::array();
  position.push_back(JsonValue(x));
  position.push_back(JsonValue(0.0));
  position.push_back(JsonValue(1.0));
  JsonValue initial = JsonValue::object();
  initial.set("position", std::move(position));
  Vector<doc::Diagnostic> diagnostics;
  const bool ok = d.apply(
      doc::cmd_create(id_of(n), type, parent != 0 ? id_of(parent) : Id128{}, std::move(initial)),
      nullptr, &diagnostics);
  REQUIRE_MESSAGE(ok, (diagnostics.empty() ? std::string() : diagnostics[0].message));
}

doc::Document one_layer() {
  doc::Document d;
  d.add_layer("base", doc::LayerRole::Base);
  return d;
}

// A shelf at 50 with crate 10 on it and crate 5 on that; crate 20 alone. No id is in depth order.
doc::Document yard() {
  doc::Document d = one_layer();
  create(d, 50, k_shelf, 1.0);
  create(d, 20, k_crate, 2.0);
  create(d, 10, k_crate, 3.0, 50);
  create(d, 5, k_crate, 4.0, 10);
  return d;
}

const SkippedRecord* skip_of(const MaterializeReport& report, u64 n) {
  for (const SkippedRecord& s : report.skips) {
    if (s.id == id_of(n)) return &s;
  }
  return nullptr;
}

}  // namespace

TEST_CASE("sim gate: a gate with no opinion changes no order and no hook call") {
  const doc::Document d = yard();
  Rig bare;
  const MaterializeReport plain = bare.driver.materialize(d);
  REQUIRE(plain.created == 4);

  Rig gated;
  Refusals none;
  gated.driver.set_gate(none.gate());
  const MaterializeReport asked = gated.driver.materialize(d);
  CHECK(none.asked == 4);  // the premise: the gate was there, and every record passed it
  CHECK(asked.created == plain.created);
  CHECK(asked.skipped == plain.skipped);
  CHECK(gated.driver.last_order_hash() == bare.driver.last_order_hash());
  CHECK(gated.driver.stats().hook_calls == bare.driver.stats().hook_calls);
  CHECK(gated.take() == bare.take());

  // Taken off, it is not asked: a full pass over a document the driver has not seen.
  gated.driver.set_gate(MaterializeGate{});
  const doc::Document other = yard();
  gated.driver.dematerialize_all();
  gated.driver.materialize(other);
  CHECK(none.asked == 4);
  CHECK(gated.driver.last_order_hash() == bare.driver.last_order_hash());
}

TEST_CASE("sim gate: a refused record is skipped with its reason and let go where it was held") {
  doc::Document d = yard();
  Rig rig;
  Refusals gate;
  gate.refused.insert(id_of(20));
  rig.driver.set_gate(gate.gate());
  const MaterializeReport first = rig.driver.materialize(d);
  CHECK(first.created == 3);
  CHECK(first.skipped == 1);
  const SkippedRecord* skipped = skip_of(first, 20);
  REQUIRE(skipped != nullptr);
  CHECK(skipped->reason == SkipReason::SwitchedOff);
  CHECK(std::string(skip_reason_name(skipped->reason)) == "switched off");
  CHECK_FALSE(rig.driver.holds(id_of(20)));

  // An edit of a refused record is looked at by the next pass and makes nothing.
  REQUIRE(d.apply(doc::cmd_set(id_of(20), "label", JsonValue("b")), nullptr, nullptr));
  const MaterializeReport edited = rig.driver.materialize(d);
  CHECK_FALSE(edited.full);
  CHECK(edited.visited == 1);
  CHECK(edited.skipped == 1);
  CHECK(edited.created + edited.updated == 0);

  // One held when its answer changes stays until somebody asks: a pass does, of a record it meets.
  rig.take();
  gate.refused.insert(id_of(5));
  CHECK(rig.driver.materialize(d).visited == 0);
  CHECK(rig.driver.holds(id_of(5)));
  REQUIRE(d.apply(doc::cmd_set(id_of(5), "label", JsonValue("c")), nullptr, nullptr));
  CHECK(rig.driver.materialize(d).dematerialized == 1);
  CHECK(rig.take() == Trace{-5});
  CHECK(rig.world.removed == 1);

  // A pass over everything meets one nobody edited, and it leaves as gone all the same: its record
  // is as the entity had it, which alone would say that it is only not simulated any more.
  gate.refused.insert(id_of(10));
  const MaterializeReport all = rig.driver.materialize(d, MaterializeScope::untiled());
  CHECK(all.full);
  CHECK(all.dematerialized == 1);
  CHECK(rig.take() == Trace{-10});
  CHECK(rig.world.removed == 2);
  CHECK(rig.world.unloaded == 0);
}

TEST_CASE("sim gate: regate lets go before it brings in and asked twice it does nothing") {
  const doc::Document d = yard();
  Rig rig;
  Refusals gate;
  gate.refused.insert(id_of(20));
  rig.driver.set_gate(gate.gate());
  rig.driver.materialize(d);
  REQUIRE(rig.driver.holds(id_of(5)));
  REQUIRE_FALSE(rig.driver.holds(id_of(20)));
  rig.take();

  // 20 takes the place of the pile: 5 and 10 and the shelf under them go, deepest first, then it
  // comes. The ids are given in no order and one of them twice, and one names no record.
  gate.refused = {id_of(5), id_of(10), id_of(50)};
  const Id128 ids[] = {id_of(50), id_of(20), id_of(5), id_of(20), id_of(10), id_of(999)};
  const MaterializeReport report = rig.driver.regate(d, ids);
  CHECK(report.dematerialized == 3);
  CHECK(report.created == 1);
  CHECK(report.live == 1);
  CHECK(rig.take() == Trace{-5, -10, -50, 20});
  CHECK(rig.world.removed == 3);  // what is switched off is gone from where it was
  CHECK(rig.world.unloaded == 0);

  const u64 calls = rig.driver.stats().hook_calls;
  const MaterializeReport again = rig.driver.regate(d, ids);
  CHECK(again.dematerialized == 0);
  CHECK(again.created == 0);
  CHECK(rig.driver.stats().hook_calls == calls);
  CHECK(rig.take().empty());

  // The next pass has nothing to do: what `regate` brought in reflects the document already.
  const MaterializeReport next = rig.driver.materialize(d);
  CHECK_FALSE(next.full);
  CHECK(next.visited == 0);
}

TEST_CASE("sim gate: regate reads no feed and the next pass still hears of an edit") {
  doc::Document d = yard();
  Rig rig;
  Refusals gate;
  gate.refused.insert(id_of(20));
  rig.driver.set_gate(gate.gate());
  rig.driver.materialize(d);
  rig.take();
  // One edit of a held record and one of a refused one, neither read by a pass yet.
  REQUIRE(d.apply(doc::cmd_set(id_of(5), "label", JsonValue("x")), nullptr, nullptr));
  REQUIRE(d.apply(doc::cmd_set(id_of(20), "label", JsonValue("y")), nullptr, nullptr));

  gate.refused.clear();
  const Id128 ids[] = {id_of(5), id_of(20)};
  rig.driver.regate(d, ids);
  CHECK(rig.take() == Trace{20});  // the held one is left as it is
  const MaterializeReport next = rig.driver.materialize(d);
  CHECK_FALSE(next.full);
  CHECK(next.updated == 1);
  CHECK(next.unchanged == 1);  // 20 came in with its edit
  CHECK(rig.take() == Trace{5});
}

TEST_CASE("sim gate: a record of a tile that is not live waits for its tile") {
  doc::Document d = one_layer();
  doc::LayerPartition partition;
  partition.tile_size = 10.0;
  d.set_layer_partition(0, partition);
  create(d, 1, k_crate, 5.0);   // tile (0, 0)
  create(d, 2, k_crate, 15.0);  // tile (1, 0)
  doc::TileCoord tile;
  REQUIRE(d.object_tile(id_of(2), tile));
  REQUIRE(tile == doc::TileCoord{1, 0});

  Rig rig;
  Refusals gate;
  gate.refused = {id_of(1), id_of(2)};
  rig.driver.set_gate(gate.gate());
  rig.driver.materialize(d, MaterializeScope::of_tile({0, 0}));
  REQUIRE(rig.driver.tile_live({0, 0}));
  REQUIRE_FALSE(rig.driver.tile_live({1, 0}));
  REQUIRE(rig.driver.live() == 0);

  gate.refused.clear();
  const Id128 ids[] = {id_of(1), id_of(2)};
  const MaterializeReport report = rig.driver.regate(d, ids, MaterializeScope::live());
  CHECK(report.created == 1);
  CHECK(rig.driver.holds(id_of(1)));
  CHECK_FALSE(rig.driver.holds(id_of(2)));
  // Its tile's own pass brings it in, and the tile's let-go takes what `regate` brought.
  rig.driver.materialize(d, MaterializeScope::of_tile({1, 0}));
  CHECK(rig.driver.holds(id_of(2)));
  CHECK(rig.driver.dematerialize(MaterializeScope::of_tile({0, 0})) == 1);
  CHECK_FALSE(rig.driver.holds(id_of(1)));
  CHECK(rig.world.unloaded == 1);  // a gate that admits a record says nothing of why it goes
  CHECK(rig.world.removed == 0);
}

TEST_CASE("sim gate: a child of a refused parent is an orphan and links when the parent comes") {
  const doc::Document d = yard();
  Rig rig;
  Refusals gate;
  gate.refused.insert(id_of(10));
  rig.driver.set_gate(gate.gate());
  const MaterializeReport first = rig.driver.materialize(d);
  REQUIRE(rig.driver.holds(id_of(5)));  // the gate answers for a record, never for its children
  REQUIRE_FALSE(rig.driver.holds(id_of(10)));
  CHECK(first.orphans == 1);

  gate.refused.clear();
  const Id128 ids[] = {id_of(10)};
  const MaterializeReport shown = rig.driver.regate(d, ids);
  CHECK(shown.created == 1);
  CHECK(shown.relinked == 1);
  CHECK(shown.orphans == 0);

  gate.refused.insert(id_of(10));
  const MaterializeReport hidden = rig.driver.regate(d, ids);
  CHECK(hidden.dematerialized == 1);
  CHECK(hidden.orphans == 1);
  CHECK(rig.driver.holds(id_of(5)));
}

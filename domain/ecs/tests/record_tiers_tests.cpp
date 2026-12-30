// The tier pass over materialized records (domain/ecs/record_tiers.h, roadmap S9): any record with
// a transform changes tier as the observers move, each change heard once by every hook, and the
// result a function of the world alone. `engine.world.Node` is the record with a `Transform`; the
// demo schema's `Stall` and `Market` are the ones without.
#include <core/json/json.h>
#include <core/memory/memory.h>
#include <domain/doc/document.h>
#include <domain/ecs/components.h>
#include <domain/ecs/identity.h>
#include <domain/ecs/materialize.h>
#include <domain/ecs/record_tiers.h>
#include <domain/ecs/scheduled_tick.h>
#include <domain/ecs/sim_world.h>
#include <domain/sim/materialize.h>
#include <domain/sim/scheduler.h>

#include <doctest/doctest.h>

#include <schemas/ecs_demo.h>
#include <schemas/ecs_demo_ecs.h>
#include <schemas/world.h>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

using namespace engine;
using namespace engine::ecs;

namespace {

const char* const k_node = "engine.world.Node";

Id128 rid(u64 n) { return Id128::from_parts(0x59, n); }

JsonValue vec3(f64 x, f64 y, f64 z) {
  JsonValue v = JsonValue::array();
  v.push_back(JsonValue(x));
  v.push_back(JsonValue(y));
  v.push_back(JsonValue(z));
  return v;
}

void place(doc::Document& d, u64 n, const char* type, f64 x, f64 z = 0.0) {
  JsonValue p = JsonValue::object();
  p.set("position", vec3(x, 0, z));
  REQUIRE(d.apply(doc::cmd_create(rid(n), type, Id128{}, std::move(p)), nullptr, nullptr));
}

void take_away(doc::Document& d, u64 n) {
  REQUIRE(d.apply(doc::cmd_delete(rid(n)), nullptr, nullptr));
}

doc::Document empty_document() {
  doc::Document d;
  d.add_layer("base", doc::LayerRole::Base);
  return d;
}

// One tier change, as a capability's hook hears it.
struct Heard {
  u64 n = 0;
  u32 from = 0;
  u32 to = 0;
  bool operator==(const Heard&) const = default;
};

// A capability that wants to know: a hooks row after the pass's own.
struct Listener {
  flecs::world* world = nullptr;
  std::vector<Heard> heard;
  u32 wrong_way = 0;  // a promotion through `demote`, or the reverse

  static void hear(void* context, sim::EntityHandle entity, u8 from, u8 to) {
    auto* self = static_cast<Listener*>(context);
    self->heard.push_back(Heard{id_of(entity_of(*self->world, entity)).lo, from, to});
  }
  static void promote(void* context, sim::EntityHandle entity, u8 from, u8 to) {
    if (to >= from) ++static_cast<Listener*>(context)->wrong_way;
    hear(context, entity, from, to);
  }
  static void demote(void* context, sim::EntityHandle entity, u8 from, u8 to) {
    if (to <= from) ++static_cast<Listener*>(context)->wrong_way;
    hear(context, entity, from, to);
  }
  sim::MaterializationHooks hooks() {
    sim::MaterializationHooks row;
    row.name = "test.listener";
    row.context = this;
    row.promote = &Listener::promote;
    row.demote = &Listener::demote;
    return row;
  }
};

RecordTiersConfig every_tick() {
  RecordTiersConfig c;
  c.every = 1;
  return c;
}

// What a host assembles: the entity store's row first, the tier pass, then a capability's.
struct Rig {
  SimWorld world;
  sim::SimScheduler scheduler;
  RecordMaterializer records;
  RecordTiers tiers;
  Listener listener;
  sim::ObserverSet observers;
  sim::Materializer driver;
  ScheduledTick tick;

  explicit Rig(const RecordTiersConfig& config = every_tick())
      : records(world.world()),
        tiers(world.world(), config),
        driver(scheduler, driver_config()),
        tick(world, scheduler) {
    demo::register_ecs_demo_components(world.world());
    scheduler.add_hooks(records.hooks());
    tiers.install(scheduler);
    listener.world = &world.world();
    scheduler.add_hooks(listener.hooks());
    driver.set_target(records.target());
    tiers.set_observers(&observers);
  }
  // Everything comes in at LOD0, as in a host with no observer at its load.
  static sim::MaterializeConfig driver_config() {
    sim::MaterializeConfig c;
    c.tier = 0;
    return c;
  }
  void observe(f64 x) {
    observers.clear();
    observers.add(WorldPos{x, 0.0, 0.0}, 1.0f);
  }
  void step(u32 ticks = 1) {
    for (u32 i = 0; i < ticks; ++i)
      tick.step();
  }
  // The record's tier, or 99 when the pass does not hold it.
  u32 tier(u64 n) {
    u8 out = 0;
    return tiers.tier_of(rid(n), out) ? u32{out} : 99u;
  }
};

// Records 1 to 10 along x, none inside a band's hysteresis from either end.
constexpr f64 k_line[] = {0, 10, 30, 50, 100, 120, 200, 500, 1000, 2000};
constexpr u32 k_line_tiers[] = {0, 0, 0, 1, 1, 1, 2, 2, 2, 3};

doc::Document line(f64 origin) {
  doc::Document d = empty_document();
  u64 n = 0;
  for (const f64 x : k_line)
    place(d, ++n, k_node, origin + x);
  return d;
}

}  // namespace

TEST_CASE("ecs: record tiers fall with distance from the observer as assign_tiers says") {
  doc::Document d = line(0.0);
  Rig rig;
  CHECK(rig.driver.materialize(d).created == 10);
  CHECK(rig.tiers.members() == 10);
  rig.observe(0.0);
  rig.step();
  const sim::TierParams params;
  for (u32 i = 0; i < 10; ++i) {
    CAPTURE(i);
    CHECK(rig.tier(i + 1u) == k_line_tiers[i]);
    const f32 score = sim::TierAssignment::score(WorldPos{k_line[i], 0.0, 0.0}, 1.0f, rig.observers,
                                                 params);
    CHECK(rig.tier(i + 1u) == u32{sim::TierAssignment::tier_of(score, params)});
  }
  // Seven left LOD0, each told once, in id order.
  const std::vector<Heard> expected = {{4, 0, 1}, {5, 0, 1}, {6, 0, 1}, {7, 0, 2},
                                       {8, 0, 2}, {9, 0, 2}, {10, 0, 3}};
  CHECK(rig.listener.heard == expected);
  CHECK(rig.listener.wrong_way == 0);
  const RecordTiersStats& stats = rig.tiers.stats();
  CHECK(stats.runs == 1);
  CHECK(stats.evaluated == 10);
  CHECK(stats.demoted == 7);
  CHECK(stats.promoted == 0);
  CHECK(stats.deferred == 0);
  CHECK(stats.merges == 1);
  // What a host hands the scheduler to filter systems by.
  CHECK(sim::occupied_tiers(rig.tiers.tiers()) == 0x0Fu);
}

TEST_CASE("ecs: record tiers follow an observer that moves and each change is heard once") {
  doc::Document d = line(0.0);
  Rig rig;
  rig.driver.materialize(d);
  rig.observe(0.0);
  rig.step();
  rig.listener.heard.clear();

  // To the far end: 1 to 8 are at least 1,500 m away, 9 is 1,000 m from both ends, 10 is here.
  rig.observe(2000.0);
  rig.step();
  const std::vector<Heard> expected = {{1, 0, 3}, {2, 0, 3}, {3, 0, 3}, {4, 1, 3}, {5, 1, 3},
                                       {6, 1, 3}, {7, 2, 3}, {8, 2, 3}, {10, 3, 0}};
  CHECK(rig.listener.heard == expected);
  CHECK(rig.listener.wrong_way == 0);
  CHECK(rig.tier(9) == 2);
  CHECK(rig.tiers.stats().promoted == 1);
  CHECK(rig.tiers.stats().demoted == 7u + 8u);

  // And nothing is said twice.
  rig.step(3);
  CHECK(rig.listener.heard == expected);
}

TEST_CASE("ecs: record tiers do not flip when an observer shuffles over a boundary") {
  doc::Document d = empty_document();
  place(d, 1, k_node, 0.0);
  Rig rig;
  rig.driver.materialize(d);
  // LOD0 ends at 32 m and is kept to 36.8 m.
  for (const f64 x : {31.0, 33.0, 31.0, 36.0, 33.0}) {
    rig.observe(x);
    rig.step();
  }
  CHECK(rig.listener.heard.empty());
  CHECK(rig.tier(1) == 0);
  rig.observe(37.0);
  rig.step();
  CHECK(rig.tier(1) == 1);
  // Once out, it is not back until it is inside 32 m again.
  for (const f64 x : {33.0, 36.0, 33.0}) {
    rig.observe(x);
    rig.step();
  }
  CHECK(rig.listener.heard == std::vector<Heard>{{1, 0, 1}});
  rig.observe(31.0);
  rig.step();
  CHECK(rig.listener.heard == std::vector<Heard>{{1, 0, 1}, {1, 1, 0}});
}

TEST_CASE("ecs: record tiers never name a record deleted between passes") {
  doc::Document d = empty_document();
  place(d, 1, k_node, 0.0);
  place(d, 2, k_node, 50.0);
  place(d, 3, k_node, 200.0);
  Rig rig;
  rig.driver.materialize(d);
  rig.observe(0.0);
  rig.step();
  CHECK(rig.listener.heard == std::vector<Heard>{{2, 0, 1}, {3, 0, 2}});
  rig.listener.heard.clear();

  take_away(d, 2);
  CHECK(rig.driver.materialize(d).dematerialized == 1);
  CHECK(rig.tiers.members() == 2);
  CHECK(rig.tier(2) == 99);
  rig.observe(2000.0);
  rig.step();
  CHECK(rig.listener.heard == std::vector<Heard>{{1, 0, 3}, {3, 2, 3}});
  CHECK(rig.tiers.stats().dropped == 0);
  rig.listener.heard.clear();

  // An entity deleted behind the hooks' back is found by the pass, and is no longer a member.
  const flecs::entity gone = entity_for(rig.world.world(), rid(1));
  REQUIRE(gone.is_valid());
  gone.destruct();
  rig.observe(0.0);
  rig.step();
  CHECK(rig.listener.heard == std::vector<Heard>{{3, 3, 2}});
  CHECK(rig.tiers.stats().dropped == 1);
  CHECK(rig.tiers.members() == 1);
}

TEST_CASE("ecs: record tiers change in the same order however the world was built") {
  // Eight records 50 m from the observer, so every score ties, and a budget of three: which three
  // go first is the row order and nothing else.
  RecordTiersConfig config = every_tick();
  config.params.max_demotions = 3;
  const auto put = [](doc::Document& d, u64 n) {
    if (n % 2 != 0) {
      place(d, n, k_node, 50.0);
    } else {
      place(d, n, k_node, 0.0, -50.0);
    }
  };

  doc::Document whole = empty_document();
  for (u64 n = 1; n <= 8; ++n)
    put(whole, n);
  Rig a(config);
  a.driver.materialize(whole);

  // The same eight in four visits, with 20 come and gone and 3 gone and come back.
  doc::Document grown = empty_document();
  Rig b(config);
  for (const u64 n : {8u, 3u, 20u})
    put(grown, n);
  b.driver.materialize(grown);
  take_away(grown, 20);
  for (const u64 n : {5u, 1u, 6u})
    put(grown, n);
  b.driver.materialize(grown);
  CHECK(b.tiers.members() == 5);  // merges here, so the next visits land among rows
  put(grown, 7);
  take_away(grown, 3);
  b.driver.materialize(grown);
  for (const u64 n : {4u, 3u, 2u})
    put(grown, n);
  b.driver.materialize(grown);
  CHECK(b.tiers.members() == 8);

  a.observe(0.0);
  b.observe(0.0);
  a.step(4);
  b.step(4);
  const std::vector<Heard> expected = {{1, 0, 1}, {2, 0, 1}, {3, 0, 1}, {4, 0, 1},
                                       {5, 0, 1}, {6, 0, 1}, {7, 0, 1}, {8, 0, 1}};
  CHECK(a.listener.heard == expected);
  CHECK(b.listener.heard == expected);
  CHECK(a.tiers.stats().deferred == 5u + 2u);
  CHECK(b.tiers.stats().deferred == 5u + 2u);
}

TEST_CASE("ecs: record tiers stand still when nobody observes") {
  doc::Document d = line(0.0);
  Rig rig;
  rig.driver.materialize(d);
  rig.step(3);  // a set with nobody in it
  rig.tiers.set_observers(nullptr);
  rig.step(3);
  CHECK(rig.listener.heard.empty());
  CHECK(rig.tiers.stats().runs == 0);
  CHECK(rig.tiers.stats().evaluated == 0);
  CHECK(rig.tiers.members() == 10);
  for (u64 n = 1; n <= 10; ++n)
    CHECK(rig.tier(n) == 0);
}

TEST_CASE("ecs: record tiers leave alone a type the host names") {
  doc::Document d = line(0.0);
  RecordTiersConfig config = every_tick();
  const std::string_view nodes[] = {"engine.ecs.demo.Stall", "engine.world.Node"};
  config.leave_out = nodes;
  Rig without(config);
  CHECK(without.driver.materialize(d).created == 10);
  CHECK(without.tiers.members() == 0);
  without.observe(0.0);
  without.step();
  CHECK(without.listener.heard.empty());
  CHECK(without.tiers.stats().runs == 0);

  // Naming another type leaves this one a member.
  config.leave_out = std::span<const std::string_view>(nodes, 1);
  Rig with(config);
  with.driver.materialize(d);
  CHECK(with.tiers.members() == 10);
}

TEST_CASE("ecs: record tiers pass over a record with no transform") {
  doc::Document d = empty_document();
  place(d, 1, "engine.ecs.demo.Stall", 500.0);
  place(d, 2, k_node, 500.0);
  place(d, 3, "engine.ecs.demo.Market", 500.0);
  Rig rig;
  CHECK(rig.driver.materialize(d).created == 3);
  CHECK(rig.tiers.members() == 1);
  rig.observe(0.0);
  rig.step();
  CHECK(rig.listener.heard == std::vector<Heard>{{2, 0, 2}});
  CHECK(rig.tier(1) == 99);
  CHECK(rig.tier(3) == 99);
  CHECK(rig.tiers.stats().dropped == 0);
  CHECK(rig.tiers.stats().foreign == 0);

  // The hook is told of its departure all the same, and the report is counted and thrown away.
  take_away(d, 1);
  CHECK(rig.driver.materialize(d).dematerialized == 1);
  CHECK(rig.tiers.members() == 1);
  CHECK(rig.tiers.stats().foreign == 1);
}

TEST_CASE("ecs: record tiers under a budget of one all arrive one a pass") {
  doc::Document d = empty_document();
  place(d, 1, k_node, 200.0);
  place(d, 2, k_node, 300.0);
  place(d, 3, k_node, 400.0);
  place(d, 4, k_node, 500.0);
  RecordTiersConfig config = every_tick();
  config.params.max_promotions = 1;
  config.params.max_demotions = 1;
  Rig rig(config);
  rig.driver.materialize(d);
  rig.observe(0.0);
  std::vector<Heard> expected;
  for (const u64 n : {4u, 3u, 2u, 1u}) {  // the farthest first
    rig.step();
    expected.push_back(Heard{n, 0, 2});
    CHECK(rig.listener.heard == expected);
  }
  CHECK(rig.tiers.stats().deferred == 3u + 2u + 1u);
  rig.step();
  CHECK(rig.listener.heard == expected);

  // Between 2 and 3, 50 m from each: a tie, so the lower id, then the other.
  rig.observe(350.0);
  rig.step();
  expected.push_back(Heard{2, 2, 1});
  CHECK(rig.listener.heard == expected);
  rig.step();
  expected.push_back(Heard{3, 2, 1});
  CHECK(rig.listener.heard == expected);
  rig.step();
  CHECK(rig.listener.heard == expected);
  CHECK(rig.tiers.stats().deferred == 7);
}

namespace {

constexpr u32 k_alloc_records = 64;

// Engine allocations over twenty steady ticks, and over the one tick after them.
struct Allocations {
  u64 steady = 0;
  u64 moved = 0;
};

// The same world and the same ticks with the pass at work or idle. The counter is the process's and
// a tick is more than the pass, so what a count means is its difference from the idle one.
Allocations count_allocations(const doc::Document& d, bool idle) {
  Rig rig;
  rig.driver.materialize(d);
  rig.listener.heard.reserve(k_alloc_records);
  rig.observe(0.0);
  rig.step();  // merges the 64 and reserves for them; all are within 16 m, so nothing changes
  CHECK(rig.tiers.stats().merges == 1);
  CHECK(rig.listener.heard.empty());
  if (idle) rig.tiers.set_observers(nullptr);

  Allocations made;
  u64 before = mem::allocation_counter();
  rig.step(20);
  made.steady = mem::allocation_counter() - before;
  CHECK(rig.tiers.stats().runs == (idle ? 1u : 21u));
  CHECK(rig.tiers.stats().merges == 1);

  // Every member changes, for the first time: the lists that takes have their room already.
  rig.observe(2000.0);
  before = mem::allocation_counter();
  rig.step();
  made.moved = mem::allocation_counter() - before;
  CHECK(rig.tiers.stats().demoted == (idle ? 0u : k_alloc_records));
  return made;
}

}  // namespace

TEST_CASE("ecs: record tiers add no allocation to a tick over a world that has not grown") {
  doc::Document d = empty_document();
  for (u32 n = 1; n <= k_alloc_records; ++n)
    place(d, n, k_node, 0.25 * n);
  // Once unread, so that what a process allocates the first time only is in neither count below.
  (void)count_allocations(d, true);
  const Allocations idle = count_allocations(d, true);
  const Allocations pass = count_allocations(d, false);
  MESSAGE("record_tiers.allocations: 20 steady ticks " << pass.steady << " with the pass, "
                                                       << idle.steady << " idle; the tick all 64 "
                                                       << "change in " << pass.moved << ", idle "
                                                       << idle.moved);
  CHECK(pass.steady == idle.steady);
  CHECK(pass.moved == idle.moved);
}

TEST_CASE("ecs: record tiers 420 km out are the tiers by the origin") {
  // 6,548 cells of 64 m; a float32 steps by 1/32 m here. Record 11 is a millimetre inside the 36.8
  // m to which LOD0 is kept, and a position narrowed on the way would put it outside.
  constexpr f64 k_far = 419072.0;
  constexpr f64 k_edge = 36.799;
  std::vector<Heard> heard[2];
  for (u32 where = 0; where < 2; ++where) {
    CAPTURE(where);
    const f64 origin = where == 0 ? 0.0 : k_far;
    doc::Document d = line(origin);
    place(d, 11, k_node, origin + k_edge);
    Rig rig;
    rig.driver.materialize(d);
    rig.observe(origin);
    rig.step();
    for (u32 i = 0; i < 10; ++i)
      CHECK(rig.tier(i + 1u) == k_line_tiers[i]);
    CHECK(rig.tier(11) == 0);
    rig.observe(origin + 2000.0);
    rig.step();
    heard[where] = rig.listener.heard;
  }
  CHECK(heard[0].size() == 7u + 10u);
  CHECK(heard[0] == heard[1]);
}

TEST_CASE("ecs: record tiers keep an edited record where it was") {
  doc::Document d = empty_document();
  place(d, 1, k_node, 50.0);
  Rig rig;
  rig.driver.materialize(d);
  rig.observe(0.0);
  rig.step();
  const std::vector<Heard> once = {{1, 0, 1}};
  CHECK(rig.listener.heard == once);

  // The driver hands the record over again at its one configured tier, LOD0.
  REQUIRE(d.apply(doc::cmd_set(rid(1), "position", vec3(60, 0, 0)), nullptr, nullptr));
  CHECK(rig.driver.materialize(d).updated == 1);
  CHECK(rig.tier(1) == 1);
  rig.step();
  CHECK(rig.listener.heard == once);
  CHECK(rig.tiers.stats().merges == 1);
}

TEST_CASE("ecs: record tiers follow a change somebody else applied") {
  doc::Document d = empty_document();
  place(d, 1, k_node, 50.0);
  Rig rig;
  rig.driver.materialize(d);
  rig.observe(0.0);
  rig.step();
  CHECK(rig.tier(1) == 1);

  // As `reconcile_tile` does: a tier array of its own, through the same table.
  const sim::EntityHandle entity = handle_for(rig.world.world(), rid(1));
  const sim::TierChange change{0, 1, 0};
  rig.scheduler.apply_tier_changes(std::span<const sim::TierChange>(&change, 1),
                                   std::span<const sim::EntityHandle>(&entity, 1));
  CHECK(rig.tier(1) == 0);
  rig.step();
  CHECK(rig.listener.heard == std::vector<Heard>{{1, 0, 1}, {1, 1, 0}, {1, 0, 1}});

  // What is reported between two passes is bounded, however long the wait.
  std::vector<sim::TierChange> back_and_forth;
  for (u32 i = 0; i < 2500; ++i) {
    back_and_forth.push_back(sim::TierChange{0, 1, 0});
    back_and_forth.push_back(sim::TierChange{0, 0, 1});
  }
  const auto apply = [&] {
    rig.scheduler.apply_tier_changes(
        std::span<const sim::TierChange>(back_and_forth.data(), back_and_forth.size()),
        std::span<const sim::EntityHandle>(&entity, 1));
  };
  apply();
  const usize held = rig.tiers.bytes_held();
  for (u32 i = 0; i < 4; ++i)
    apply();
  CHECK(rig.tiers.bytes_held() == held);
  CHECK(rig.tier(1) == 1);
}

namespace {

f32 four_for_the_second(void* context, flecs::entity entity) {
  ++*static_cast<u32*>(context);
  return id_of(entity) == rid(2) ? 4.0f : 1.0f;
}

}  // namespace

TEST_CASE("ecs: record tiers divide the distance by the importance the host gives") {
  doc::Document d = empty_document();
  place(d, 1, k_node, 100.0);
  place(d, 2, k_node, 100.0);
  u32 asked = 0;
  RecordTiersConfig config;  // the default period, 6
  config.importance = &four_for_the_second;
  config.importance_context = &asked;
  Rig rig(config);
  rig.driver.materialize(d);
  rig.observe(0.0);
  rig.step(5);
  CHECK(rig.tiers.stats().runs == 0);
  rig.step();
  CHECK(rig.tiers.stats().runs == 1);
  CHECK(asked == 2);
  CHECK(rig.tier(1) == 1);
  CHECK(rig.tier(2) == 0);  // 100 m at four times the importance is 25
}

TEST_CASE("ecs: record tiers never share a wave with another tier pass") {
  Rig rig;
  sim::SystemDesc named;  // one that claims what it does by the resource, and no component
  named.name = "test.tier_pass";
  named.phase = sim::TickPhase::Lod;
  named.writes_resources = sim::resource_mask("sim.tier_changes");
  REQUIRE(named.writes_resources.any());
  REQUIRE(rig.scheduler.add_system(named) == 1);  // the pass is the rig's one system
  sim::SystemDesc mover;  // one that claims `Transform` alone, as npc's does
  mover.name = "test.mover";
  mover.phase = sim::TickPhase::Lod;
  mover.writes = mask_of<world::Transform>(rig.world.world());
  REQUIRE(rig.scheduler.add_system(mover) == 2);
  CHECK(rig.scheduler.wave_of(0) == 0);
  CHECK(rig.scheduler.wave_of(1) == 1);
  CHECK(rig.scheduler.wave_of(2) == 1);

  // A system that only reads transforms waits for nothing, while no hook writes them.
  Rig beside;
  sim::SystemDesc reader;
  reader.name = "test.reader";
  reader.phase = sim::TickPhase::Lod;
  reader.reads = mask_of<world::Transform>(beside.world.world());
  REQUIRE(beside.scheduler.add_system(reader) == 1);
  CHECK(beside.scheduler.wave_of(1) == 0);
}

TEST_CASE("ecs: record tiers keep a row when an earlier holder of its id lets go") {
  // Two live entities under one id, which the world counts as a collision and survives: the last
  // to claim the id holds it. No entity store's row here, so nothing deletes either.
  SimWorld store;
  sim::SimScheduler scheduler;
  RecordTiers tiers(store.world(), every_tick());
  tiers.install(scheduler);
  sim::EntityRecord record;
  record.entity = rid(1);
  const flecs::entity first = create_entity(store.world(), rid(1));
  first.set<world::Transform>(world::Transform{});
  (void)scheduler.materialize(record, 0);
  const flecs::entity second = store.world().entity();
  second.set<Identity>(Identity{rid(1)});
  second.set<world::Transform>(world::Transform{});
  (void)scheduler.materialize(record, 2);

  const sim::EntityHandle before = handle_of(first);
  const sim::EntityHandle now = handle_of(second);
  const sim::TierChange change{0, 0, 3};
  scheduler.apply_tier_changes(std::span<const sim::TierChange>(&change, 1),
                               std::span<const sim::EntityHandle>(&before, 1));
  scheduler.dematerialize(std::span<const sim::EntityHandle>(&before, 1),
                          sim::LeaveReason::Removed);
  u8 tier = 99;
  CHECK(tiers.members() == 1);
  REQUIRE(tiers.tier_of(rid(1), tier));
  CHECK(tier == 2);
  CHECK(tiers.stats().foreign == 2);

  // The one that holds the row now takes it away.
  scheduler.dematerialize(std::span<const sim::EntityHandle>(&now, 1), sim::LeaveReason::Unloaded);
  CHECK(tiers.members() == 0);
  CHECK(tiers.stats().foreign == 2);
}

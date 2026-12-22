// The tick scheduler (docs/plan/05-simulation.md §5.2), the materialization contract
// (03 §3.4) and tile reconciliation (§5.5), against a fake store and fake systems.

#include <core/containers/vector.h>
#include <core/jobs/job_system.h>
#include <core/log/log.h>
#include <domain/sim/scheduler.h>

#include <doctest/doctest.h>

#include <cstring>
#include <mutex>
#include <string>

using namespace engine;
using namespace engine::sim;

namespace {

// Component ids. In a real build these come from the schema registry; here they are just
// numbers, which is the point of the mask being opaque to the scheduler.
constexpr u32 k_position = 0;
constexpr u32 k_velocity = 1;
constexpr u32 k_health = 2;

ComponentMask mask_of(u32 a) {
  ComponentMask mask;
  mask.set(a);
  return mask;
}

// Every system appends its name, so the assertions are about order and not about arithmetic.
struct Trace {
  std::mutex mutex;
  Vector<u16> order;
  Vector<u8> phases;
  Vector<u64> ticks;
  u32 begins = 0;
  u32 ends = 0;
};

struct SystemStub {
  Trace* trace = nullptr;
  u32 batches_seen = 0;

  // A wave's invocations genuinely run in parallel, so the bookkeeping takes the trace's lock.
  // The lock is the test harness's, not the scheduler's: what is being checked is that the
  // *result* does not depend on the threading, not that unsynchronized writes happen to work.
  static void tick(SystemContext& context, Batch batch) {
    auto* self = static_cast<SystemStub*>(context.context);
    (void)batch;
    std::lock_guard lock(self->trace->mutex);
    self->trace->order.push_back(context.system);
    self->trace->phases.push_back(static_cast<u8>(context.phase));
    self->trace->ticks.push_back(context.tick.value);
    ++self->batches_seen;
  }
  static void begin(SystemContext& context) {
    auto* self = static_cast<SystemStub*>(context.context);
    std::lock_guard lock(self->trace->mutex);
    ++self->trace->begins;
  }
  static void end(SystemContext& context) {
    auto* self = static_cast<SystemStub*>(context.context);
    std::lock_guard lock(self->trace->mutex);
    ++self->trace->ends;
  }
};

SystemDesc describe(const char* name, TickPhase phase, ComponentMask reads, ComponentMask writes,
                    SystemStub& stub) {
  SystemDesc desc;
  desc.name = name;
  desc.phase = phase;
  desc.reads = reads;
  desc.writes = writes;
  desc.context = &stub;
  desc.tick = &SystemStub::tick;
  return desc;
}

// ---- the fake store ---------------------------------------------------------------------------

struct FakeStore {
  GameTime last_active;
  u64 seed = 0;
  bool known = true;
  Vector<EntityRecord> records;
  u32 state_calls = 0;
  u32 load_calls = 0;

  static bool tile_state(void* context, u64 tile, TileState& out) {
    auto* self = static_cast<FakeStore*>(context);
    ++self->state_calls;
    (void)tile;
    if (!self->known) return false;
    out.last_active = self->last_active;
    out.seed = self->seed;
    return true;
  }
  static void load_records(void* context, u64 tile, Vector<EntityRecord>& out) {
    auto* self = static_cast<FakeStore*>(context);
    ++self->load_calls;
    (void)tile;
    for (u32 i = 0; i < self->records.size(); ++i)
      out.push_back(self->records[i]);
  }

  TileStore interface_for() {
    TileStore store;
    store.context = this;
    store.tile_state = &FakeStore::tile_state;
    store.load_records = &FakeStore::load_records;
    return store;
  }
};

// ---- the fake system that implements the whole contract ---------------------------------------

// The persistent name a record carries, and the runtime handle this fake hands back for it. Two
// different numbers on purpose: a test that used the same value for both would pass with the two
// confused, which is the mistake the strong type exists to make impossible.
Id128 record_id(u64 n) noexcept { return Id128::from_parts(0xA55E, n); }
EntityHandle record_handle(u64 n) noexcept { return EntityHandle{0x1000 + n}; }

struct FakeSystem {
  Vector<Id128> materialized;
  Vector<EntityHandle> promoted;
  Vector<EntityHandle> demoted;
  Vector<EntityHandle> dropped;
  u64 summarized_from = 0;
  u64 summarized_to = 0;
  u64 summarized_seed = 0;
  u64 summarized_tile = 0;
  u32 summarize_calls = 0;
  // The summary is a deterministic function of the seed and the gap, and of nothing else.
  u64 drift = 0;

  // A record arrives with the name that survived the store, and the hook answers with the runtime
  // handle it now has — which is what step 5's promotions act on.
  static EntityHandle materialize(void* context, const EntityRecord& record, u8 tier) {
    auto* self = static_cast<FakeSystem*>(context);
    (void)tier;
    self->materialized.push_back(record.entity);
    return EntityHandle{0x1000 + record.entity.lo};
  }
  static void promote(void* context, EntityHandle entity, u8 from, u8 to) {
    auto* self = static_cast<FakeSystem*>(context);
    (void)from;
    (void)to;
    self->promoted.push_back(entity);
  }
  static void demote(void* context, EntityHandle entity, u8 from, u8 to) {
    auto* self = static_cast<FakeSystem*>(context);
    (void)from;
    (void)to;
    self->demoted.push_back(entity);
  }
  static void dematerialize(void* context, EntityHandle entity) {
    static_cast<FakeSystem*>(context)->dropped.push_back(entity);
  }
  static void summarize(void* context, const SummarizeInterval& interval) {
    auto* self = static_cast<FakeSystem*>(context);
    ++self->summarize_calls;
    self->summarized_from = static_cast<u64>(interval.from.us);
    self->summarized_to = static_cast<u64>(interval.to.us);
    self->summarized_seed = interval.seed;
    self->summarized_tile = interval.tile;
    const u64 days =
        static_cast<u64>((interval.to.us - interval.from.us) / GameTime::from_days(1).us);
    self->drift += days * (interval.seed % 97u + 1u);
  }

  MaterializationHooks hooks_for() {
    MaterializationHooks hooks;
    hooks.name = "fake";
    hooks.context = this;
    hooks.materialize = &FakeSystem::materialize;
    hooks.promote = &FakeSystem::promote;
    hooks.demote = &FakeSystem::demote;
    hooks.dematerialize = &FakeSystem::dematerialize;
    return hooks;
  }
  Summarizer summarizer_for(u16 system) {
    Summarizer summarizer;
    summarizer.name = "fake";
    summarizer.fn = &FakeSystem::summarize;
    summarizer.context = this;
    summarizer.system = system;
    summarizer.tiers = 0x08u;  // LOD3 only
    return summarizer;
  }
};

}  // namespace

TEST_CASE("scheduler: the eight phases run in the order of plan 05 section 5.2") {
  SimScheduler scheduler;
  Trace trace;
  SystemStub stubs[k_phase_count];
  // Registered back to front, so the order that comes out is the phases' and not the
  // registration's.
  for (u32 i = k_phase_count; i > 0; --i) {
    const auto phase = static_cast<TickPhase>(i - 1);
    stubs[i - 1].trace = &trace;
    scheduler.add_system(
        describe(phase_name(phase), phase, ComponentMask{}, ComponentMask{}, stubs[i - 1]));
  }
  scheduler.step();
  REQUIRE(trace.phases.size() == k_phase_count);
  for (u32 i = 0; i < k_phase_count; ++i)
    CHECK(static_cast<u32>(trace.phases[i]) == i);
  for (u32 i = 0; i < k_phase_count; ++i)
    CHECK(trace.ticks[i] == 1u);

  CHECK(std::string(phase_name(TickPhase::Input)) == "input");
  CHECK(std::string(phase_name(TickPhase::Persist)) == "persist");
  CHECK(std::string(phase_name(TickPhase::Lod)) == "lod");
}

TEST_CASE("scheduler: conflicting systems keep declaration order, the rest share a wave") {
  SimScheduler scheduler;
  Trace trace;
  SystemStub a;
  SystemStub b;
  SystemStub c;
  SystemStub d;
  a.trace = &trace;
  b.trace = &trace;
  c.trace = &trace;
  d.trace = &trace;

  // a writes position; b reads position (conflict with a); c writes health (no conflict with
  // either); d writes position (conflict with a and b).
  const u16 ia = scheduler.add_system(
      describe("a", TickPhase::Systems, ComponentMask{}, mask_of(k_position), a));
  const u16 ib = scheduler.add_system(
      describe("b", TickPhase::Systems, mask_of(k_position), ComponentMask{}, b));
  const u16 ic = scheduler.add_system(
      describe("c", TickPhase::Systems, mask_of(k_velocity), mask_of(k_health), c));
  const u16 id = scheduler.add_system(
      describe("d", TickPhase::Systems, ComponentMask{}, mask_of(k_position), d));

  CHECK(scheduler.wave_of(ia) == 0);
  CHECK(scheduler.wave_of(ib) == 1);
  CHECK(scheduler.wave_of(ic) == 0);  // conflicts with nobody, so it goes in the first wave
  CHECK(scheduler.wave_of(id) == 2);
  CHECK(scheduler.wave_count(TickPhase::Systems) == 3);
  CHECK(scheduler.wave_count(TickPhase::Physics) == 0);

  const std::span<const ScheduleEntry> plan = scheduler.schedule(TickPhase::Systems);
  REQUIRE(plan.size() == 4);
  CHECK(plan[0].wave == 0);
  CHECK(plan[1].wave == 0);
  CHECK(plan[2].wave == 1);
  CHECK(plan[3].wave == 2);

  scheduler.step();
  REQUIRE(trace.order.size() == 4);
  // a and c may come out in either order relative to each other on a threaded run; what the
  // plan promises is that a precedes b and b precedes d.
  u32 position_of[4] = {0, 0, 0, 0};
  for (u32 i = 0; i < trace.order.size(); ++i)
    position_of[trace.order[i]] = i;
  CHECK(position_of[ia] < position_of[ib]);
  CHECK(position_of[ib] < position_of[id]);
}

TEST_CASE("scheduler: the schedule is a function of the registration and nothing else") {
  auto build = [](SimScheduler& scheduler, SystemStub* stubs) {
    scheduler.add_system(
        describe("a", TickPhase::Systems, ComponentMask{}, mask_of(k_position), stubs[0]));
    scheduler.add_system(
        describe("b", TickPhase::Lod, mask_of(k_position), mask_of(k_health), stubs[1]));
    scheduler.add_system(
        describe("c", TickPhase::Systems, mask_of(k_position), ComponentMask{}, stubs[2]));
  };

  SystemStub first_stubs[3];
  SystemStub second_stubs[3];
  SimScheduler first;
  SimScheduler second;
  build(first, first_stubs);
  build(second, second_stubs);
  CHECK(first.schedule_hash() == second.schedule_hash());

  // A different registration order is a different schedule, and says so.
  SystemStub third_stubs[3];
  SimScheduler third;
  third.add_system(
      describe("c", TickPhase::Systems, mask_of(k_position), ComponentMask{}, third_stubs[2]));
  third.add_system(
      describe("a", TickPhase::Systems, ComponentMask{}, mask_of(k_position), third_stubs[0]));
  third.add_system(
      describe("b", TickPhase::Lod, mask_of(k_position), mask_of(k_health), third_stubs[1]));
  CHECK(first.schedule_hash() != third.schedule_hash());
}

TEST_CASE("scheduler: eight workers produce the same tick as one and as none") {
  auto run = [](jobs::JobSystem* system, Vector<u64>& out) {
    SimSchedulerConfig config;
    config.job_system = system;
    SimScheduler scheduler(config);
    Trace trace;
    // Sixteen systems that do not conflict, each split into four batches: the widest wave the
    // scheduler will ever build in this test is 64 parallel invocations.
    Vector<SystemStub> stubs;
    stubs.resize(16);
    Vector<std::string> names;
    names.resize(16);
    for (u32 i = 0; i < 16; ++i) {
      stubs[i].trace = &trace;
      names[i] = std::string("system_") + std::to_string(i);
      SystemDesc desc = describe(names[i].c_str(), TickPhase::Systems, ComponentMask{},
                                 ComponentMask{}, stubs[i]);
      desc.batches = 4;
      scheduler.add_system(desc);
    }
    for (u32 tick = 0; tick < 8; ++tick)
      scheduler.step();
    out.clear();
    for (u32 i = 0; i < 16; ++i)
      out.push_back(stubs[i].batches_seen);
    out.push_back(static_cast<u64>(trace.order.size()));
    out.push_back(scheduler.tick().value);
    out.push_back(static_cast<u64>(scheduler.game_time().us));
    out.push_back(scheduler.schedule_hash());
  };

  Vector<u64> serial;
  run(nullptr, serial);

  jobs::JobSystemConfig config;
  config.performance_workers = 1;
  config.efficiency_workers = 1;
  jobs::JobSystem one(config);
  Vector<u64> with_one;
  run(&one, with_one);

  config.performance_workers = 8;
  jobs::JobSystem eight(config);
  Vector<u64> with_eight;
  run(&eight, with_eight);

  REQUIRE(serial.size() == with_one.size());
  REQUIRE(serial.size() == with_eight.size());
  const usize bytes = static_cast<usize>(serial.size()) * sizeof(u64);
  CHECK(std::memcmp(serial.data(), with_one.data(), bytes) == 0);
  CHECK(std::memcmp(serial.data(), with_eight.data(), bytes) == 0);
  CHECK(serial[0] == 32);    // 8 ticks of 4 batches
  CHECK(serial[16] == 512);  // 16 systems x 4 batches x 8 ticks
}

TEST_CASE("scheduler: begin_tick and end_tick run once a tick, around the parallel waves") {
  SimScheduler scheduler;
  Trace trace;
  SystemStub stub;
  stub.trace = &trace;
  SystemDesc desc =
      describe("bracketed", TickPhase::Systems, ComponentMask{}, ComponentMask{}, stub);
  desc.batches = 8;
  desc.begin_tick = &SystemStub::begin;
  desc.end_tick = &SystemStub::end;
  scheduler.add_system(desc);

  scheduler.step();
  scheduler.step();
  CHECK(trace.begins == 2);
  CHECK(trace.ends == 2);
  CHECK(stub.batches_seen == 16);
}

TEST_CASE("scheduler: the fixed step drives game time and the timing wheel") {
  SimSchedulerConfig config;
  config.hz = 60;
  config.game_seconds_per_real_second = 60.0;  // one game minute a real second
  SimScheduler scheduler(config);

  Vector<i64> fired;
  auto body = [&](const TimerEvent& event) { fired.push_back(event.at.us); };
  EventSink sink = make_sink(body);
  scheduler.set_event_sink(sink);
  scheduler.wheel().schedule_periodic(0, GameTime::from_seconds(10), GameTime{0});

  // One game minute: six firings of a ten-game-second periodic.
  for (u32 i = 0; i < 60; ++i)
    scheduler.step();
  CHECK(scheduler.tick().value == 60);
  CHECK(scheduler.game_time().whole_seconds() == 60);  // 60 ticks of one game second
  CHECK(fired.size() == 6);

  // advance() is the same machinery fed by real time instead of by a caller counting ticks.
  const u32 steps = scheduler.advance(1'000'000'000);  // one real second
  CHECK(steps == 8);                                   // capped by max_steps_per_advance
  CHECK(scheduler.tick().value == 68);
}

// A world loaded from a save starts its clock where the save was taken (world.md, "Save and
// load"): the tick counter and the game time go on from there, and so does every periodic, on the
// same instants it would have fired at in the run that never stopped.
TEST_CASE("scheduler: a scheduler configured to start at a tick counts on from it") {
  const auto run = [](SimScheduler& scheduler, u32 ticks, Vector<i64>& fired) {
    auto body = [&](const TimerEvent& event) { fired.push_back(event.at.us); };
    EventSink sink = make_sink(body);
    scheduler.set_event_sink(sink);
    for (u32 i = 0; i < ticks; ++i)
      scheduler.step();
  };
  // Through: 300 ticks from the start, the periodic registered at the start.
  SimScheduler through;
  through.wheel().schedule_periodic(0, GameTime::from_seconds(1), GameTime{0});
  Vector<i64> fired_through;
  run(through, 300, fired_through);

  // Resumed at tick 120: the counter and the clock carry on, and the periodic, registered again at
  // the resumed world's start, fires on the same instants from there on.
  SimScheduler first_half;
  first_half.wheel().schedule_periodic(0, GameTime::from_seconds(1), GameTime{0});
  Vector<i64> fired_resumed;
  run(first_half, 120, fired_resumed);
  SimSchedulerConfig config;
  config.start_tick = first_half.tick();
  config.epoch = first_half.game_time();
  SimScheduler resumed(config);
  CHECK(resumed.tick().value == 120);
  CHECK(resumed.game_time().us == first_half.game_time().us);
  resumed.wheel().schedule_periodic(0, GameTime::from_seconds(1), GameTime{0});
  run(resumed, 180, fired_resumed);
  CHECK(resumed.tick().value == 300);
  CHECK(resumed.game_time().us == through.game_time().us);
  CHECK(fired_resumed == fired_through);
}

TEST_CASE("scheduler: the persistence hook closes the tick") {
  struct Flush {
    u32 calls = 0;
    u64 last_tick = 0;
    static void run(void* context, SimTick at_tick, GameTime at_time) {
      auto* self = static_cast<Flush*>(context);
      (void)at_time;
      ++self->calls;
      self->last_tick = at_tick.value;
    }
  };
  Flush flush;
  SimScheduler scheduler;
  scheduler.set_persist_hook(&Flush::run, &flush);
  scheduler.step();
  scheduler.step();
  CHECK(flush.calls == 2);
  CHECK(flush.last_tick == 2);
}

TEST_CASE("scheduler: tier changes drive the materialization hooks") {
  SimScheduler scheduler;
  FakeSystem system;
  scheduler.add_hooks(system.hooks_for());

  Vector<EntityHandle> entities;
  entities.push_back(EntityHandle{100});
  entities.push_back(EntityHandle{200});
  entities.push_back(EntityHandle{300});
  entities.push_back(EntityHandle{});  // a row nothing materialized
  Vector<TierChange> changes;
  changes.push_back(TierChange{0, 2, 1});  // promotion
  changes.push_back(TierChange{1, 1, 3});  // demotion
  changes.push_back(TierChange{2, 2, 2});  // no transition at all
  changes.push_back(TierChange{3, 2, 1});  // a promotion of nothing

  scheduler.apply_tier_changes(std::span<const TierChange>(changes.data(), changes.size()),
                               std::span<const EntityHandle>(entities.data(), entities.size()));
  REQUIRE(system.promoted.size() == 1);
  CHECK(system.promoted[0] == EntityHandle{100});
  REQUIRE(system.demoted.size() == 1);
  CHECK(system.demoted[0] == EntityHandle{200});

  scheduler.dematerialize(std::span<const EntityHandle>(entities.data(), entities.size()));
  CHECK(system.dropped.size() == 3);  // the null handle is not a row to tear down
}

TEST_CASE("scheduler: a hook only sees the tiers it declared") {
  SimScheduler scheduler;
  FakeSystem near_only;
  MaterializationHooks hooks = near_only.hooks_for();
  hooks.tiers = 0x03u;  // LOD0 and LOD1 only
  scheduler.add_hooks(hooks);

  Vector<EntityHandle> entities;
  entities.push_back(EntityHandle{7});
  entities.push_back(EntityHandle{8});
  Vector<TierChange> changes;
  changes.push_back(TierChange{0, 3, 2});  // entirely outside the hook's tiers
  changes.push_back(TierChange{1, 2, 1});  // ends inside them
  scheduler.apply_tier_changes(std::span<const TierChange>(changes.data(), changes.size()),
                               std::span<const EntityHandle>(entities.data(), entities.size()));
  CHECK(near_only.demoted.empty());
  REQUIRE(near_only.promoted.size() == 1);
  CHECK(near_only.promoted[0] == EntityHandle{8});
}

TEST_CASE("scheduler: reconcile_tile runs the five steps of plan 05 section 5.5") {
  SimScheduler scheduler;
  FakeSystem system;
  scheduler.add_hooks(system.hooks_for());
  scheduler.wheel().add_summarizer(system.summarizer_for(0));

  FakeStore store;
  store.seed = 0x5EED;
  store.last_active = GameTime::from_days(10);
  for (u32 i = 0; i < 8; ++i) {
    EntityRecord record;
    record.entity = record_id(1000 + i);
    record.seed = store.seed ^ i;
    // The first two are inside the observer's LOD0 radius; the rest are far away.
    record.position = WorldPos{i < 2 ? 5.0 : 4000.0, 0.0, 0.0};
    record.importance = 1.0f;
    record.tier = 3;
    store.records.push_back(record);
  }

  ObserverSet observers;
  observers.add(WorldPos{0.0, 0.0, 0.0}, 1.0f);
  TierParams tier_params;
  tier_params.max_promotions = 1000;
  tier_params.max_demotions = 1000;

  ReconcileParams params;
  params.tile = 77;
  params.now = GameTime::from_days(40);

  const ReconcileResult result =
      scheduler.reconcile_tile(params, store.interface_for(), observers, tier_params);

  CHECK(result.known);
  CHECK(result.gap.us == GameTime::from_days(30).us);  // step 2
  CHECK(result.summarized == 1);                       // step 3
  CHECK(system.summarize_calls == 1);
  CHECK(system.summarized_seed == 0x5EED);  // from the tile's seed, as the plan says
  CHECK(system.summarized_tile == 77);
  CHECK(system.summarized_from == static_cast<u64>(GameTime::from_days(10).us));
  CHECK(system.summarized_to == static_cast<u64>(GameTime::from_days(40).us));
  CHECK(result.records == 8);
  CHECK(result.materialized == 8);  // step 4, all at LOD2
  REQUIRE(system.materialized.size() == 8);
  // The record is named by the id that survived the store...
  CHECK(system.materialized[0] == record_id(1000));
  CHECK(result.promoted == 2);  // step 5, by observer distance
  REQUIRE(system.promoted.size() == 2);
  // ...and the promotion by the runtime handle materializing it produced, which is a different
  // number and a different type. Before this, both were a `u64` and a capability had to guess.
  CHECK(system.promoted[0] == record_handle(1000));
  CHECK(system.promoted[1] == record_handle(1001));
  CHECK(system.demoted.size() == 6);  // the rest fall to LOD3
}

TEST_CASE("scheduler: a record no hook materialized is not promoted into nothing") {
  SimScheduler scheduler;
  FakeSystem absent;
  MaterializationHooks hooks = absent.hooks_for();
  // A hook that gives the record no runtime existence answers with a null handle. Registration
  // order decides which hook's answer wins; a record nobody answered for has none.
  hooks.materialize = [](void*, const EntityRecord&, u8) { return EntityHandle{}; };
  scheduler.add_hooks(hooks);

  FakeStore store;
  store.known = false;
  EntityRecord record;
  record.entity = record_id(42);
  record.position = WorldPos{1.0, 0.0, 0.0};
  store.records.push_back(record);

  ObserverSet observers;
  observers.add(WorldPos{0.0, 0.0, 0.0}, 1.0f);
  ReconcileParams params;
  params.now = GameTime::from_days(1);
  const ReconcileResult result =
      scheduler.reconcile_tile(params, store.interface_for(), observers, TierParams{});
  CHECK(result.materialized == 1);
  CHECK(absent.promoted.empty());
  CHECK(absent.demoted.empty());
}

TEST_CASE("scheduler: reconciling the same tile twice is the same summary") {
  auto run = [](u64 seed, i64 gap_days) {
    SimScheduler scheduler;
    FakeSystem system;
    scheduler.wheel().add_summarizer(system.summarizer_for(0));
    FakeStore store;
    store.seed = seed;
    store.last_active = GameTime{0};
    ObserverSet observers;
    observers.add(WorldPos{0.0, 0.0, 0.0}, 1.0f);
    ReconcileParams params;
    params.tile = 3;
    params.now = GameTime::from_days(gap_days);
    scheduler.reconcile_tile(params, store.interface_for(), observers, TierParams{});
    return system.drift;
  };
  CHECK(run(1234, 30) == run(1234, 30));
  CHECK(run(1234, 30) != run(1235, 30));
}

TEST_CASE("scheduler: an unknown tile is materialized without a summary") {
  SimScheduler scheduler;
  FakeSystem system;
  scheduler.add_hooks(system.hooks_for());
  scheduler.wheel().add_summarizer(system.summarizer_for(0));

  FakeStore store;
  store.known = false;
  EntityRecord record;
  record.entity = record_id(5);
  record.position = WorldPos{1.0, 0.0, 0.0};
  store.records.push_back(record);

  ObserverSet observers;
  observers.add(WorldPos{0.0, 0.0, 0.0}, 1.0f);
  ReconcileParams params;
  params.now = GameTime::from_days(3);
  const ReconcileResult result =
      scheduler.reconcile_tile(params, store.interface_for(), observers, TierParams{});
  CHECK_FALSE(result.known);
  CHECK(result.gap.us == 0);
  CHECK(result.summarized == 0);
  CHECK(system.summarize_calls == 0);
  CHECK(result.materialized == 1);
}

TEST_CASE("scheduler: a named resource orders two systems a component mask cannot") {
  // The gap `systems/animation` found: two systems of one capability share a pool, plan 03 §3.4
  // says the pool must *not* be a component, and before this there was nothing to declare.
  SimScheduler scheduler;
  Trace trace;
  SystemStub fill;
  SystemStub consume;
  SystemStub unrelated;
  fill.trace = &trace;
  consume.trace = &trace;
  unrelated.trace = &trace;

  const ResourceMask pool = resource_mask("sim.tests.pool");
  const ResourceMask other = resource_mask("sim.tests.other_pool");
  CHECK(pool.any());
  CHECK_FALSE(pool.intersects(other));

  SystemDesc writer = describe("fill", TickPhase::Systems, ComponentMask{}, ComponentMask{}, fill);
  writer.writes_resources = pool;
  SystemDesc reader =
      describe("consume", TickPhase::Systems, ComponentMask{}, ComponentMask{}, consume);
  reader.reads_resources = pool;
  SystemDesc elsewhere =
      describe("unrelated", TickPhase::Systems, ComponentMask{}, ComponentMask{}, unrelated);
  elsewhere.writes_resources = other;

  const u16 iw = scheduler.add_system(writer);
  const u16 ir = scheduler.add_system(reader);
  const u16 iu = scheduler.add_system(elsewhere);

  CHECK(scheduler.wave_of(iw) == 0);
  CHECK(scheduler.wave_of(ir) == 1);  // read-after-write on the resource, exactly like a component
  CHECK(scheduler.wave_of(iu) == 0);  // a different resource is not a conflict
  CHECK(scheduler.wave_count(TickPhase::Systems) == 2);

  // Two readers of one resource are not a conflict, which is the whole point of declaring the
  // direction rather than just the name.
  SystemStub second_reader;
  second_reader.trace = &trace;
  SystemDesc also_reads =
      describe("also_consume", TickPhase::Systems, ComponentMask{}, ComponentMask{}, second_reader);
  also_reads.reads_resources = pool;
  const u16 ir2 = scheduler.add_system(also_reads);
  CHECK(scheduler.wave_of(ir2) == 1);

  scheduler.step();
  u32 position_of[4] = {0, 0, 0, 0};
  for (u32 i = 0; i < trace.order.size(); ++i)
    position_of[trace.order[i]] = i;
  CHECK(position_of[iw] < position_of[ir]);
  CHECK(position_of[iw] < position_of[ir2]);
}

TEST_CASE("scheduler: a resource declaration is in the schedule hash") {
  auto build = [](SimScheduler& scheduler, SystemStub* stubs, bool declare) {
    SystemDesc a = describe("a", TickPhase::Systems, ComponentMask{}, ComponentMask{}, stubs[0]);
    SystemDesc b = describe("b", TickPhase::Systems, ComponentMask{}, ComponentMask{}, stubs[1]);
    if (declare) {
      a.writes_resources = resource_mask("sim.tests.hashed_pool");
      b.reads_resources = resource_mask("sim.tests.hashed_pool");
    }
    scheduler.add_system(a);
    scheduler.add_system(b);
  };

  SystemStub declared_stubs[2];
  SystemStub silent_stubs[2];
  SystemStub again_stubs[2];
  SimScheduler declared;
  SimScheduler silent;
  SimScheduler again;
  build(declared, declared_stubs, true);
  build(silent, silent_stubs, false);
  build(again, again_stubs, true);

  // Over-declaring costs parallelism and is visible; under-declaring is invisible at run time and
  // is what the hash is for.
  CHECK(declared.schedule_hash() == again.schedule_hash());
  CHECK(declared.schedule_hash() != silent.schedule_hash());
  CHECK(declared.wave_count(TickPhase::Systems) == 2);
  CHECK(silent.wave_count(TickPhase::Systems) == 1);
}

TEST_CASE("scheduler: the resource registry interns by name and states its cap") {
  CHECK(k_max_resources == 64);
  ResourceRegistry& registry = ResourceRegistry::global();

  const u32 first = registry.id("sim.tests.interned");
  CHECK(first != k_invalid_resource);
  CHECK(registry.id("sim.tests.interned") == first);
  // By text and not by pointer: a second copy of the same literal is the same resource.
  const char* copy = "sim.tests.interned";
  CHECK(registry.find(copy) == first);
  CHECK(std::string(registry.name_of(first)) == "sim.tests.interned");
  CHECK(registry.find("sim.tests.never.registered") == k_invalid_resource);
  CHECK(registry.name_of(k_max_resources) == nullptr);

  ResourceMask mask;
  CHECK_FALSE(mask.any());
  mask.set(0);
  mask.set(k_max_resources - 1);
  CHECK(mask.test(0));
  CHECK(mask.test(k_max_resources - 1));
  CHECK_FALSE(mask.test(1));
  ResourceMask other;
  other.set(1);
  CHECK_FALSE(mask.intersects(other));
  other.set(0);
  CHECK(mask.intersects(other));
}

// Roadmap T412. A registry of the case's own, so the process's keeps its room.
TEST_CASE("scheduler: a system claiming a resource with no room is refused by name") {
  std::string names[k_max_resources];  // before the registry, which keeps their pointers
  ResourceRegistry registry;
  for (u32 i = 0; i < k_max_resources; ++i) {
    names[i] = "sim.tests.room." + std::to_string(i);
    REQUIRE(registry.id(names[i].c_str()) == i);
  }

  // Past the room: the claim names the first resource refused and keeps the bits that had room.
  const char* const mixed[] = {"sim.tests.room.3", "sim.tests.past", "sim.tests.past.too"};
  const ResourceMask past = registry.mask(mixed);
  REQUIRE(past.refused != nullptr);
  CHECK(std::string(past.refused) == "sim.tests.past");
  CHECK(past.test(3));
  CHECK(registry.overflowed() == 2);
  CHECK(registry.size() == k_max_resources);
  CHECK(registry.find("sim.tests.past") == k_invalid_resource);
  // The refusal handed on by its id alone is a refusal too, and claims no bit.
  ResourceMask by_id;
  by_id.set(registry.id("sim.tests.past"));
  CHECK(by_id.refused != nullptr);
  CHECK_FALSE(by_id.any());
  // A name that already has its bit still answers in a full registry.
  const char* const held[] = {"sim.tests.room.3"};
  const ResourceMask whole = registry.mask(held);
  CHECK(whole.refused == nullptr);
  CHECK(whole.test(3));
  // Equality is the bits': the name a claim was refused is not part of it.
  CHECK(past == whole);
  CHECK(by_id == ResourceMask{});
  CHECK_FALSE(past == by_id);

  Trace trace;
  SystemStub stubs[3] = {{&trace}, {&trace}, {&trace}};
  SystemDesc kept = describe("kept", TickPhase::Systems, {}, {}, stubs[0]);
  kept.writes_resources = whole;
  SystemDesc writer = describe("writer", TickPhase::Systems, {}, {}, stubs[1]);
  writer.writes_resources = past;
  SystemDesc reader = describe("reader", TickPhase::Systems, {}, {}, stubs[2]);
  reader.reads_resources = past;

  SimScheduler scheduler;
  // Nothing that can leave the case stands between adding the sink and removing it.
  log::RingSink ring(16);
  log::add_sink(&ring);
  const u16 kept_index = scheduler.add_system(kept);
  const u16 writer_index = scheduler.add_system(writer);
  const u16 reader_index = scheduler.add_system(reader);
  log::remove_sink(&ring);

  REQUIRE(kept_index == 0);
  CHECK(writer_index == k_no_system);
  CHECK(reader_index == k_no_system);
  CHECK(scheduler.system_count() == 1);
  REQUIRE(scheduler.refused_systems().size() == 2);
  CHECK(std::string(scheduler.refused_systems()[0].system) == "writer");
  CHECK(std::string(scheduler.refused_systems()[0].resource) == "sim.tests.past");
  CHECK(std::string(scheduler.refused_systems()[1].system) == "reader");

  // Each refusal is one error naming the system and the resource.
  std::string said;
  ring.for_each(0, [&said](const log::RingSink::Entry& entry) {
    if (entry.level != log::Level::Error) return;
    for (const log::Field& field : entry.fields) {
      if (field.kind == log::Field::Kind::String) said += std::string(field.string()) + ";";
    }
  });
  CHECK(said == "writer;sim.tests.past;reader;sim.tests.past;");

  scheduler.step();
  CHECK(stubs[0].batches_seen == 1);
  CHECK(stubs[1].batches_seen == 0);
  CHECK(stubs[2].batches_seen == 0);
}

// The other half of T412: with room nothing moved, the schedule's identity included. The hash is
// worked out here from the bytes it is defined over, so no number is pinned.
TEST_CASE("scheduler: a claim with room is its bits and hashes as eight bytes") {
  ResourceRegistry registry;
  const char* const names[] = {"sim.tests.a", "sim.tests.b", "sim.tests.a"};
  const ResourceMask claim = registry.mask(names);
  CHECK(registry.size() == 2);
  CHECK(registry.overflowed() == 0);
  ResourceMask by_hand;
  by_hand.set(0);
  by_hand.set(1);
  CHECK(claim == by_hand);
  CHECK(claim.words[0] == 3u);

  Trace trace;
  SystemStub stub{&trace};
  SystemDesc desc = describe("claims", TickPhase::Input, {}, {}, stub);
  desc.reads_resources = claim;
  SimScheduler scheduler;
  REQUIRE(scheduler.add_system(desc) == 0);
  CHECK(scheduler.refused_systems().empty());

  u64 hash = 1469598103934665603ull;
  const auto bytes = [&hash](const void* data, usize size) {
    const auto* at = static_cast<const u8*>(data);
    for (usize i = 0; i < size; ++i) {
      hash ^= static_cast<u64>(at[i]);
      hash *= 1099511628211ull;
    }
  };
  const u64 read_bits = 3;
  const u64 written_bits = 0;
  const u16 wave = 0;
  for (u32 phase = 0; phase < k_phase_count; ++phase) {
    const char* name = phase_name(static_cast<TickPhase>(phase));
    bytes(name, std::strlen(name));
    if (static_cast<TickPhase>(phase) != TickPhase::Input) continue;
    bytes("claims", 6);
    bytes(&wave, sizeof(wave));
    bytes(&desc.batches, sizeof(desc.batches));
    bytes(&desc.reads, sizeof(desc.reads));
    bytes(&desc.writes, sizeof(desc.writes));
    bytes(&read_bits, sizeof(read_bits));
    bytes(&written_bits, sizeof(written_bits));
    bytes(&desc.tiers, sizeof(desc.tiers));
  }
  CHECK(scheduler.schedule_hash() == hash);
}

TEST_CASE("scheduler: the component mask is 256 wide and says so") {
  CHECK(k_max_components == 256);
  ComponentMask mask;
  CHECK_FALSE(mask.any());
  mask.set(0);
  mask.set(255);
  CHECK(mask.test(0));
  CHECK(mask.test(255));
  CHECK_FALSE(mask.test(1));
  CHECK(mask.any());

  ComponentMask other;
  other.set(128);
  CHECK_FALSE(mask.intersects(other));
  other.set(255);
  CHECK(mask.intersects(other));
  CHECK(mask == mask);
  CHECK_FALSE(mask == other);
}

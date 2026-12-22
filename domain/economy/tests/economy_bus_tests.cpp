// The economy on the world event bus (docs/subsystems/economy.md; docs/subsystems/events.md): the
// game's rules, what it says of itself, the guards that end a chain between two economies, and the
// same bytes on any number of workers.

#include <core/containers/vector.h>
#include <core/ids/id128.h>
#include <core/jobs/job_system.h>
#include <core/time/time.h>
#include <domain/economy/economy.h>
#include <domain/events/events.h>
#include <domain/sim/scheduler.h>

#include <doctest/doctest.h>

#include <schemas/economy.h>
#include <schemas/economy_test.h>

using namespace engine;
using namespace engine::economy;
namespace test = engine::economy_test;

namespace {

constexpr Id128 id(u64 n) { return Id128::from_parts(0x5354ull, n); }

VariableRef variable(Economy& economy, u64 n, i64 band) {
  VariableDesc desc;
  desc.id = id(n);
  desc.low = -10'000;
  desc.high = 10'000;
  desc.half_life = GameTime::from_hours(24);
  desc.band = band;
  VariableRef out;
  REQUIRE(economy.define_variable(desc, out));
  return out;
}

void raise_push(events::EventBus& bus, u32 source, u64 target, i64 amount) {
  Push push;
  push.target = id(target);
  push.amount = amount;
  events::Emitter emit = bus.emitter(source);
  REQUIRE(emit.raise(bus.register_type<Push>(), push));
}

// Takes a `Changed` of one variable when it rose.
struct Rise {
  events::EventType<Changed> type;
  Id128 subject;
  static bool accepts(void* context, const events::Event& event) {
    const auto* self = static_cast<const Rise*>(context);
    const Changed& changed = event.as(self->type);
    return changed.subject == self->subject && changed.band > changed.previous_band;
  }
};

// The same when it fell.
struct Fall {
  events::EventType<Changed> type;
  Id128 subject;
  static bool accepts(void* context, const events::Event& event) {
    const auto* self = static_cast<const Fall*>(context);
    const Changed& changed = event.as(self->type);
    return changed.subject == self->subject && changed.band < changed.previous_band;
  }
};

// What a game would hang on `Changed`.
struct Listener {
  events::EventType<Changed> type;
  Vector<Changed> heard;
  static void handle(void* context, const events::Event& event, events::Emitter&) {
    auto* self = static_cast<Listener*>(context);
    self->heard.push_back(event.as(self->type));
  }
  void listen(events::EventBus& bus) {
    type = bus.register_type<Changed>();
    const u16 types[] = {type.index};
    events::SubscriberDesc desc;
    desc.name = "listener";
    desc.context = this;
    desc.types = types;
    desc.handle = &Listener::handle;
    bus.subscribe(desc);
  }
};

}  // namespace

TEST_CASE("bus: a push is heard, and the crossing is said with its cause") {
  events::EventBus bus;
  Economy economy;
  const VariableRef v = variable(economy, 1, 1'000);
  REQUIRE(economy.attach(bus));
  Listener listener;
  listener.listen(bus);
  const u32 game = bus.add_source("game");

  raise_push(bus, game, 1, 900);  // inside the first band: nothing to say
  bus.deliver(sim::TickPhase::EventsIn, 1);
  CHECK(economy.value(v) == 900);
  CHECK(listener.heard.empty());

  raise_push(bus, game, 1, 1'700);
  bus.deliver(sim::TickPhase::EventsIn, 2);
  REQUIRE(listener.heard.size() == 1u);  // the same phase: the economy does not hear `Changed`
  CHECK(listener.heard[0].subject == id(1));
  CHECK(listener.heard[0].value == 2'600);
  CHECK(listener.heard[0].target == 0);
  CHECK(listener.heard[0].band == 2);
  CHECK(listener.heard[0].previous_band == 0);
  CHECK(bus.current_report().max_depth == 1u);

  raise_push(bus, game, 77, 5);  // nobody's
  bus.deliver(sim::TickPhase::EventsIn, 3);
  CHECK(economy.counters().unknown_targets == 1u);
}

TEST_CASE("bus: a game's event pushes what its rules say") {
  events::EventBus bus;
  Economy economy;
  AccountDesc granary;
  granary.id = id(10);
  granary.good = id(20);
  granary.opening = 5'000;
  AccountRef flour;
  REQUIRE(economy.define_account(granary, flour));
  const VariableRef fear = variable(economy, 1, 0);
  const events::EventType<test::MillBurned> burned = bus.register_type<test::MillBurned>();
  struct Severe {
    events::EventType<test::MillBurned> type;
    static bool accepts(void* context, const events::Event& event) {
      return event.as(static_cast<const Severe*>(context)->type).severity >= 2u;
    }
  };
  Severe severe{burned};
  Rule rules[2];
  rules[0].id = id(101);
  rules[0].type = burned.index;
  rules[0].target = id(10);
  rules[0].amount = -3'000;
  rules[1].id = id(102);
  rules[1].type = burned.index;
  rules[1].target = id(1);
  rules[1].amount = 400;
  rules[1].accepts = &Severe::accepts;
  rules[1].context = &severe;

  Rule wrong = rules[1];
  wrong.type = 999;
  const char* why = nullptr;
  CHECK_FALSE(economy.attach(bus, std::span<const Rule>(&wrong, 1), &why));
  CHECK(why != nullptr);
  wrong = rules[1];
  wrong.id = Id128{};
  CHECK_FALSE(economy.attach(bus, std::span<const Rule>(&wrong, 1)));
  const Rule twice[] = {rules[1], rules[0], rules[1]};
  CHECK_FALSE(economy.attach(bus, twice));
  REQUIRE(economy.attach(bus, rules));

  events::Emitter emit = bus.emitter(bus.add_source("game"));
  test::MillBurned event;
  event.severity = 1;
  emit.raise(burned, event);
  event.severity = 2;
  emit.raise(burned, event);
  bus.deliver(sim::TickPhase::EventsIn, 1);
  CHECK(economy.stock(flour) == 0);  // 5,000 less 3,000, and then the 2,000 that were left
  CHECK(economy.value(fear) == 400);
  GoodTotals totals;
  REQUIRE(economy.totals(id(20), totals));
  CHECK(totals.lost == 1'000u);
  CHECK(economy.conserved());
}

TEST_CASE("bus: an economy's answer to a `Changed` it said from a handler waits a tick") {
  events::EventBus bus;
  Economy economy;
  const VariableRef a = variable(economy, 1, 1'000);
  const VariableRef b = variable(economy, 2, 0);
  Rise a_rose{bus.register_type<Changed>(), id(1)};
  Rule rule;
  rule.id = id(101);
  rule.type = a_rose.type.index;
  rule.target = id(2);
  rule.amount = 500;
  rule.accepts = &Rise::accepts;
  rule.context = &a_rose;
  REQUIRE(economy.attach(bus, std::span<const Rule>(&rule, 1)));
  raise_push(bus, bus.add_source("game"), 1, 1'000);

  bus.deliver(sim::TickPhase::EventsIn, 1);
  CHECK(economy.value(a) == 1'000);
  CHECK(economy.value(b) == 0);
  CHECK(bus.current_report().trips.self_loops == 1u);
  bus.deliver(sim::TickPhase::EventsIn, 2);
  CHECK(economy.value(b) == 500);
  CHECK(bus.pending() == 0u);
}

namespace {

struct Answered {
  Vector<u64> said;  // the subjects of the `Changed` heard, in the order they were heard
  i64 pushed_twice = 0;
  u64 lost = 0;
  u64 state = 0;
  u64 deliveries = 0;
};

// Five rules that answer one word, a's rise, listed in the order given. In the order of their ids
// they push 4, 2 and 3 up a band each, and then 5 by 15,000 and by -4,000.
Answered answer_in(std::span<const u32> order) {
  events::EventBus bus;
  Economy economy;
  for (u64 n = 1; n <= 4u; ++n)
    variable(economy, n, 1'000);
  const VariableRef twice = variable(economy, 5, 0);
  Rise a_rose{bus.register_type<Changed>(), id(1)};
  constexpr u64 k_targets[] = {4, 2, 3, 5, 5};
  constexpr i64 k_amounts[] = {1'000, 1'000, 1'000, 15'000, -4'000};
  Vector<Rule> rules;
  for (const u32 i : order) {
    Rule rule;
    rule.id = id(101u + i);
    rule.type = a_rose.type.index;
    rule.target = id(k_targets[i]);
    rule.amount = k_amounts[i];
    rule.accepts = &Rise::accepts;
    rule.context = &a_rose;
    rules.push_back(rule);
  }
  REQUIRE(economy.attach(bus, rules));
  Listener listener;
  listener.listen(bus);
  raise_push(bus, bus.add_source("game"), 1, 1'000);
  // a's word is heard in the second tick, and what its answers say in the third.
  for (u64 tick = 1; tick <= 3u; ++tick)
    bus.deliver(sim::TickPhase::EventsIn, tick);
  CHECK(bus.pending() == 0u);
  CHECK(bus.total_trips().key_ties == 0u);
  Answered answered;
  for (const Changed& changed : listener.heard)
    answered.said.push_back(changed.subject.lo);
  answered.pushed_twice = economy.value(twice);
  answered.lost = economy.lost(twice);
  answered.state = economy.state_hash();
  answered.deliveries = bus.delivery_hash();
  return answered;
}

}  // namespace

TEST_CASE("bus: the rules that answer one word do it in the order of their ids") {
  const u32 k_one[] = {4, 2, 0, 3, 1};
  const u32 k_other[] = {1, 0, 4, 3, 2};
  const Answered one = answer_in(k_one);
  const Answered other = answer_in(k_other);
  // By the order they were listed in, the first would say 3, 4, 2 and the second 2, 4, 3.
  REQUIRE(one.said.size() == 4u);
  CHECK(one.said[0] == 1u);
  CHECK(one.said[1] == 4u);
  CHECK(one.said[2] == 2u);
  CHECK(one.said[3] == 3u);
  // 15,000 is held at the bound of 10,000 and loses 5,000, then 4,000 come off. The other way
  // round, which is how both lists have it, is 10,000 with 1,000 lost.
  CHECK(one.pushed_twice == 6'000);
  CHECK(one.lost == 5'000u);
  CHECK(other.pushed_twice == 6'000);
  CHECK(other.lost == 5'000u);
  CHECK(one.state == other.state);
  CHECK(one.deliveries == other.deliveries);
}

TEST_CASE("bus: two economies that push each other are cut at the depth cap, and then settle") {
  events::EventBus bus;  // max_depth 8
  Economy first;
  Economy second;
  const VariableRef a = variable(first, 1, 1'000);
  const VariableRef b = variable(second, 2, 1'000);
  const events::EventType<Changed> changed = bus.register_type<Changed>();
  Rise a_rose{changed, id(1)};
  Rise b_rose{changed, id(2)};
  // Each rise of one band pushes the other up one band: a chain with no end of its own.
  Rule on_b;  // one id does for both: each economy has a table of its own
  on_b.id = id(101);
  on_b.type = changed.index;
  on_b.target = id(1);
  on_b.amount = 1'000;
  on_b.accepts = &Rise::accepts;
  on_b.context = &b_rose;
  Rule on_a = on_b;
  on_a.target = id(2);
  on_a.context = &a_rose;
  REQUIRE(first.attach(bus, std::span<const Rule>(&on_b, 1)));
  REQUIRE(second.attach(bus, std::span<const Rule>(&on_a, 1)));
  raise_push(bus, bus.add_source("game"), 1, 1'000);

  // The push has depth 0. Each `Changed` is one deeper and a tick later: a at depths 1, 3, 5, 7
  // and b at 2, 4, 6, 8. Hearing the last, `first` pushes a to 5,000 and its word is refused.
  for (u64 tick = 1; tick <= 20u; ++tick)
    bus.deliver(sim::TickPhase::EventsIn, tick);
  CHECK(bus.pending() == 0u);
  CHECK(bus.carried() == 0u);
  CHECK(first.value(a) == 5'000);
  CHECK(second.value(b) == 4'000);
  CHECK(first.counters().changed_raised == 4u);
  CHECK(second.counters().changed_raised == 4u);
  CHECK(first.counters().changed_refused == 1u);
  CHECK(bus.total_trips().depth_dropped == 1u);
  CHECK(bus.total_trips().self_loops == 8u);

  // An hour on, a is 4,857: back in the band last said, so there is nothing left to say of it.
  // b is 3,886, a band down, and a fall pushes nobody.
  first.step(GameTime::from_hours(1));
  second.step(GameTime::from_hours(1));
  bus.deliver(sim::TickPhase::EventsIn, 21);
  bus.deliver(sim::TickPhase::EventsIn, 22);
  CHECK(first.value(a) == 4'857);
  CHECK(second.value(b) == 3'886);
  CHECK(first.counters().changed_raised == 4u);
  CHECK(second.counters().changed_raised == 5u);
  CHECK(bus.total_trips().depth_dropped == 1u);
  CHECK(bus.pending() == 0u);

  // And with nothing pushing, both come to rest. 5,000 is under 2^13: thirteen days.
  u64 tick = 23;
  for (i64 hour = 2; hour <= 13 * 24; ++hour, ++tick) {
    first.step(GameTime::from_hours(hour));
    second.step(GameTime::from_hours(hour));
    bus.deliver(sim::TickPhase::EventsIn, tick);
  }
  CHECK(first.active() == 0u);
  CHECK(second.active() == 0u);
  CHECK(first.value(a) == 0);
  CHECK(second.value(b) == 0);
}

TEST_CASE("scheduler: the step runs on the hour and says each band once on the way down") {
  sim::SimSchedulerConfig config;
  // An hour a tick, to the microsecond: a 50 Hz step is a whole number of nanoseconds, a 60 Hz one
  // is not.
  config.hz = 50;
  config.game_seconds_per_real_second = 180'000.0;
  sim::SimScheduler scheduler(config);
  events::EventBus bus;
  Economy economy;
  const VariableRef v = variable(economy, 1, 500);
  REQUIRE(economy.attach(bus));
  Listener listener;
  listener.listen(bus);
  economy.install(scheduler);
  bus.install(scheduler);
  auto deliver = [&economy](const sim::TimerEvent& event) { economy.on_timer(event); };
  scheduler.set_event_sink(sim::make_sink(deliver));

  raise_push(bus, bus.add_source("game"), 1, 1'000);
  for (u32 tick = 0; tick < 260u; ++tick)
    scheduler.step();
  CHECK(economy.counters().steps == 260u);
  CHECK(economy.value(v) == 0);
  CHECK(economy.active() == 0u);
  REQUIRE(listener.heard.size() == 3u);
  CHECK(listener.heard[0].band == 2);  // the push
  CHECK(listener.heard[1].band == 1);  // under 1,000, an hour on
  CHECK(listener.heard[2].band == 0);  // under 500, after a day
  CHECK(listener.heard[2].previous_band == 1);
}

TEST_CASE("scheduler: the step's own word is answered in its tick, and the answer's word waits") {
  sim::SimSchedulerConfig config;
  config.hz = 50;  // an hour a tick, as above
  config.game_seconds_per_real_second = 180'000.0;
  sim::SimScheduler scheduler(config);
  events::EventBus bus;
  Economy economy;
  const VariableRef a = variable(economy, 1, 500);
  const VariableRef b = variable(economy, 2, 500);
  const VariableRef c = variable(economy, 3, 0);
  const events::EventType<Changed> changed = bus.register_type<Changed>();
  Fall a_fell{changed, id(1)};
  Rise b_rose{changed, id(2)};
  Rule rules[2];
  rules[0].id = id(101);
  rules[1].id = id(102);
  rules[0].type = changed.index;  // a's fall pushes b
  rules[0].target = id(2);
  rules[0].amount = 900;
  rules[0].accepts = &Fall::accepts;
  rules[0].context = &a_fell;
  rules[1].type = changed.index;  // b's rise pushes c
  rules[1].target = id(3);
  rules[1].amount = 100;
  rules[1].accepts = &Rise::accepts;
  rules[1].context = &b_rose;
  REQUIRE(economy.attach(bus, rules));
  economy.install(scheduler);
  bus.install(scheduler);
  auto deliver = [&economy](const sim::TimerEvent& event) { economy.on_timer(event); };
  scheduler.set_event_sink(sim::make_sink(deliver));
  raise_push(bus, bus.add_source("game"), 1, 1'000);

  // The push is heard after the first tick's step. What it says (band 2) is a handler's: carried.
  scheduler.step();
  CHECK(economy.value(a) == 1'000);
  CHECK(bus.current_report().delivered == 1u);
  CHECK(bus.current_report().trips.self_loops == 1u);

  // The second step finds a at 971, band 1, and says so with no event behind it. That word is heard
  // in this tick beside the carried one, and pushes b. b's own word is a handler's again: carried.
  scheduler.step();
  CHECK(economy.value(a) == 971);
  CHECK(economy.value(b) == 900);
  CHECK(economy.value(c) == 0);
  CHECK(bus.current_report().delivered == 2u);
  CHECK(bus.current_report().trips.self_loops == 1u);

  // b's word arrives. b is at 874 and a at 943, each in the band last said: the step says nothing.
  scheduler.step();
  CHECK(economy.value(c) == 100);
  CHECK(bus.current_report().delivered == 1u);
  CHECK(bus.current_report().trips.self_loops == 0u);

  // In any tick, at most one word from the step and one carried for each of the two with a band.
  u32 most = 0;
  for (u32 tick = 3; tick < 330u; ++tick) {
    scheduler.step();
    const u32 delivered = bus.current_report().delivered;
    if (delivered > most) most = delivered;
  }
  CHECK(most <= 4u);
  CHECK(bus.total_trips().depth_dropped == 0u);
  CHECK(bus.carried() == 0u);
  CHECK(economy.active() == 0u);
}

namespace {

struct Raiser {
  events::EventBus* bus = nullptr;
  events::EventType<Push> type;
  static void tick(sim::SystemContext& context, sim::Batch batch) {
    auto* self = static_cast<Raiser*>(context.context);
    events::Emitter emit = self->bus->emitter(context, batch);
    // Batches of different lengths, so that they finish in different orders.
    const u32 count = 5u + (static_cast<u32>(context.tick.value) * 7u + batch.begin * 3u) % 11u;
    for (u32 i = 0; i < count; ++i) {
      Push push;
      push.target = id(1u + (batch.begin + i) % 6u);
      push.amount = static_cast<i64>((context.tick.value * 131u + batch.begin * 37u + i * 17u) %
                                     4'001u) -
                    2'000;
      emit.raise(self->type, push);
    }
  }
};

struct Run {
  u64 state = 0;
  u64 deliveries = 0;
  u64 pushes = 0;
  u64 clamped = 0;
};

Run run_workers(jobs::JobSystem* jobs) {
  sim::SimSchedulerConfig config;
  config.job_system = jobs;
  config.hz = 50;
  config.game_seconds_per_real_second = 180'000.0;
  sim::SimScheduler scheduler(config);
  events::EventBus bus;
  Economy economy;
  for (u64 n = 1; n <= 4u; ++n)
    variable(economy, n, 700);
  for (u64 n = 5; n <= 6u; ++n) {
    AccountDesc desc;
    desc.id = id(n);
    desc.good = id(50);
    desc.opening = 3'000;
    AccountRef out;
    REQUIRE(economy.define_account(desc, out));
  }
  REQUIRE(economy.attach(bus));
  Raiser raiser{&bus, bus.register_type<Push>()};
  sim::SystemDesc system;
  system.name = "raiser";
  system.phase = sim::TickPhase::Systems;
  system.batches = 8;
  system.context = &raiser;
  system.tick = &Raiser::tick;
  scheduler.add_system(system);
  economy.install(scheduler);
  bus.install(scheduler);
  auto deliver = [&economy](const sim::TimerEvent& event) { economy.on_timer(event); };
  scheduler.set_event_sink(sim::make_sink(deliver));
  for (u32 tick = 0; tick < 200u; ++tick)
    scheduler.step();
  // No two events share a whole key, so no order here was an arrival's. Batches raising under one
  // key would tie on every run, whatever order they landed in.
  CHECK(bus.total_trips().key_ties == 0u);
  CHECK(economy.conserved());
  Run run;
  run.state = economy.state_hash();
  run.deliveries = bus.delivery_hash();
  run.pushes = economy.counters().pushes;
  run.clamped = economy.counters().clamped;
  return run;
}

}  // namespace

TEST_CASE("scheduler: the same events leave the same bytes on one worker and on four") {
  jobs::JobSystemConfig config;
  config.performance_workers = 1;
  config.efficiency_workers = 1;
  jobs::JobSystem one(config);
  config.performance_workers = 4;
  jobs::JobSystem four(config);
  const Run on_one = run_workers(&one);
  const Run on_four = run_workers(&four);
  const Run serial = run_workers(nullptr);
  CHECK(on_one.pushes > 10'000u);  // 200 ticks of 8 batches of 5 to 15
  CHECK(on_one.clamped > 0u);
  CHECK(on_one.state == on_four.state);
  CHECK(on_one.state == serial.state);
  CHECK(on_one.deliveries == on_four.deliveries);
  CHECK(on_one.pushes == on_four.pushes);
  CHECK(on_one.clamped == on_four.clamped);
}

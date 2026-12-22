// npc capability (docs/subsystems/npc.md): residents through the materialization driver and the
// entity store's hook into a flecs world the engine's scheduler ticks. The routine's transitions on
// the wheel, the fast-forward executed and summarized, the summarizer's five conditions
// (docs/subsystems/sim.md), the same resident however and whenever it is materialized, promotion
// and demotion by the observer set, and residents that move between tiles.
#include <core/json/json.h>
#include <core/schema/json_reflect.h>
#include <core/schema/materialize.h>
#include <domain/doc/document.h>
#include <domain/doc/document_store.h>
#include <domain/doc/partition.h>
#include <domain/ecs/identity.h>
#include <domain/ecs/materialize.h>
#include <domain/ecs/scheduled_tick.h>
#include <domain/ecs/sim_world.h>
#include <domain/sim/materialize.h>
#include <foundation/io/vfs.h>
#include <systems/npc/generator.h>
#include <systems/npc/npc.h>
#include <systems/npc/routine.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cstring>
#include <limits>
#include <memory>
#include <schemas/npc.h>
#include <schemas/world.h>
#include <string>

using namespace engine;
using namespace engine::npc;

namespace {

// One hertz: a tick is a game second, so a test walks game hours in thousands of ticks. The routine
// is in minutes and the wheel in microseconds; nothing here depends on the step.
constexpr u32 k_hz = 1;
constexpr u64 k_seed = 42;
// Monday 06:00, when the day workers are getting up.
constexpr i64 k_morning = 6 * 60 * k_us_per_minute;

GeneratorParams small_world(u32 residents, i64 time_us) {
  GeneratorParams p;
  p.seed = k_seed;
  p.residents = residents;
  p.min_x = -96.0;
  p.min_z = -64.0;
  p.max_x = 160.0;
  p.max_z = 96.0;
  p.time_us = time_us;
  return p;
}

struct Rig {
  ecs::SimWorld sim;
  sim::SimScheduler scheduler;
  ecs::RecordMaterializer records;
  NpcSystem npc;
  sim::Materializer driver;
  std::unique_ptr<ecs::ScheduledTick> tick;

  static ecs::SimWorldConfig world_config() {
    ecs::SimWorldConfig c;
    c.hz = k_hz;
    return c;
  }
  static sim::SimSchedulerConfig scheduler_config(i64 epoch) {
    sim::SimSchedulerConfig c;
    c.hz = k_hz;
    c.epoch = GameTime{epoch};
    return c;
  }
  static sim::MaterializeConfig driver_config() {
    sim::MaterializeConfig c;
    c.tier = 2;
    return c;
  }
  static NpcConfig npc_config(u32 lod_every) {
    NpcConfig c;
    c.world_seed = k_seed;
    c.lod_every = lod_every;
    return c;
  }

  explicit Rig(i64 epoch, u32 lod_every = 1, sim::EventSink next = {})
      : sim(world_config()),
        scheduler(scheduler_config(epoch)),
        records(sim.world()),
        npc(npc_config(lod_every)),
        driver(scheduler, driver_config()) {
    npc.install(sim, scheduler, next);
    scheduler.add_hooks(records.hooks());
    scheduler.add_hooks(npc.hooks());
    driver.set_target(records.target());
    tick = std::make_unique<ecs::ScheduledTick>(sim, scheduler);
  }
  ~Rig() {
    driver.dematerialize_all();
    tick.reset();
  }

  void run(u32 ticks) {
    for (u32 i = 0; i < ticks; ++i)
      tick->step();
  }

  const NpcState* state(const Id128& id) {
    const flecs::entity e = ecs::entity_for(sim.world(), id);
    return e.is_valid() ? e.try_get<NpcState>() : nullptr;
  }
  WorldPos transform(const Id128& id) {
    const flecs::entity e = ecs::entity_for(sim.world(), id);
    const world::Transform* t = e.is_valid() ? e.try_get<world::Transform>() : nullptr;
    return t != nullptr ? t->position : WorldPos{};
  }
};

doc::Document make_document(const GeneratorParams& params) {
  doc::Document d;
  d.add_layer("base", doc::LayerRole::Base);
  const u32 layer = d.add_layer(generate_layer(params));
  d.set_edit_layer(layer);
  d.rebuild_index();
  return d;
}

// Everything the routine decided about a resident, as bytes: its point, its components' routine
// fields and the due time of its timer.
struct Snapshot {
  RoutinePoint point;
  ResidentState state = ResidentState::Sleeping;
  i64 next_event = 0;
  WorldPos anchor;
  bool held = false;
  bool timer_live = false;
};

Snapshot snapshot(Rig& rig, const Id128& id) {
  Snapshot s;
  ResidentView view;
  s.held = rig.npc.find(id, view);
  if (!s.held) return s;
  s.point = view.point;
  s.timer_live = view.timer_live;
  if (const NpcState* state = rig.state(id)) {
    s.state = state->state;
    s.next_event = state->next_event;
    s.anchor = state->anchor;
  }
  return s;
}

bool same(const Snapshot& a, const Snapshot& b) {
  return a.held == b.held && std::memcmp(&a.point, &b.point, sizeof(RoutinePoint)) == 0 &&
         a.state == b.state && a.next_event == b.next_event && a.anchor == b.anchor &&
         a.timer_live == b.timer_live;
}

// The closed form, as the resident's components should hold it at `t`.
void check_closed_form(Rig& rig, const Id128& id, Routine routine, i64 t) {
  const RoutinePoint expected = routine_at(draw_variation(routine, k_seed, id), t);
  ResidentView view;
  REQUIRE(rig.npc.find(id, view));
  CHECK(std::memcmp(&view.point, &expected, sizeof(RoutinePoint)) == 0);
  const NpcState* state = rig.state(id);
  REQUIRE(state != nullptr);
  CHECK(state->state == expected.state);
  CHECK(state->next_event == expected.end_us);
  CHECK(state->next_event > t);
  CHECK(view.timer_live);
}

Routine routine_of(Rig& rig, const Id128& id) {
  const flecs::entity e = ecs::entity_for(rig.sim.world(), id);
  const NpcRoutine* r = e.try_get<NpcRoutine>();
  return r != nullptr ? r->routine : Routine::Idle;
}

// A write-back sink that applies the batch to a document, as engine-host's commits to a session.
struct DocumentSink {
  doc::Document* document = nullptr;
  u32 commits = 0;
  static bool commit(void* context, const sim::WriteBackBatch& batch) {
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

TEST_CASE("npc: residents materialize where their routine has them, and nothing needs writing") {
  const GeneratorParams params = small_world(200, k_morning);
  doc::Document d = make_document(params);
  Rig rig(k_morning);
  CHECK(rig.npc.places().refresh(d) == resolved(params).homes + resolved(params).workplaces +
                                           resolved(params).services + resolved(params).leisure);
  const sim::MaterializeReport report = rig.driver.materialize(d);
  CHECK(rig.npc.residents() == 200);
  CHECK(report.skipped == 0);
  for (u32 i = 0; i < 200; ++i) {
    const Id128 id = resident_id(k_seed, i);
    check_closed_form(rig, id, routine_of(rig, id), k_morning);
  }
  // The generator wrote the closed form at the same instant, so the world agrees with its document.
  DocumentSink sink{&d};
  rig.driver.set_writeback_sink(sim::WriteBackSink{&sink, &DocumentSink::commit});
  CHECK(rig.driver.flush_writeback(rig.scheduler.tick(), rig.scheduler.game_time()) == 0);
  CHECK(rig.npc.stats().materialized == 200);
  // A place is a transform and what it is for; it is not a resident.
  const flecs::entity place = ecs::entity_for(rig.sim.world(), place_id(k_seed, 0));
  REQUIRE(place.is_valid());
  CHECK(place.try_get<NpcPlace>() != nullptr);
}

TEST_CASE("npc: the wheel moves every resident on at its transitions, and the document follows") {
  const GeneratorParams params = small_world(120, k_morning);
  doc::Document d = make_document(params);
  Rig rig(k_morning);
  rig.npc.places().refresh(d);
  DocumentSink sink{&d};
  rig.driver.set_writeback_sink(sim::WriteBackSink{&sink, &DocumentSink::commit});
  rig.driver.set_writeback_every(60);
  rig.driver.install_writeback();
  rig.driver.materialize(d);
  // Three game hours: the day workers get up, travel and start work.
  rig.run(3 * 3600);
  const i64 now = rig.scheduler.game_time().us;
  CHECK(now == k_morning + 3 * 3600 * i64{1'000'000});
  CHECK(rig.npc.stats().transitions > 120);
  for (u32 i = 0; i < 120; ++i) {
    const Id128 id = resident_id(k_seed, i);
    check_closed_form(rig, id, routine_of(rig, id), now);
  }
  // What the wheel decided is in the document at the last Persist: state, next event, and the
  // anchor as the record's position.
  CHECK(sink.commits > 0);
  rig.driver.flush_writeback(rig.scheduler.tick(), rig.scheduler.game_time());
  for (u32 i = 0; i < 120; ++i) {
    const Id128 id = resident_id(k_seed, i);
    const NpcState* state = rig.state(id);
    REQUIRE(state != nullptr);
    i64 next = 0;
    REQUIRE(d.property(id, "next_event") != nullptr);
    CHECK(d.property(id, "next_event")->get_i64(next));
    CHECK(next == state->next_event);
    f64 x = 0.0;
    CHECK((*d.property(id, "position"))[0].get_f64(x));
    CHECK(static_cast<f32>(x) == state->anchor.x);
  }
}

TEST_CASE("npc: a resident is the same however, whenever and in whatever order it materializes") {
  const GeneratorParams params = small_world(150, k_morning);
  const u32 n = 150;
  // (a) whole, at the morning; (b) tile by tile in reverse tile order; (c) twice over;
  // (d) from the same stale document at noon, against (e) the morning run on to noon.
  doc::Document d = make_document(params);
  Rig a(k_morning);
  a.npc.places().refresh(d);
  a.driver.materialize(d);

  Rig b(k_morning);
  b.npc.places().refresh(d);
  Vector<doc::TileCoord> tiles;
  const doc::Layer& layer = d.layer(static_cast<u32>(d.find_layer("residents")));
  for (u32 i = 0; i < layer.records().size(); ++i) {
    doc::TileCoord t;
    if (!doc::tile_of(layer.records().value_at(i), layer.partition(), t)) continue;
    if (std::find(tiles.begin(), tiles.end(), t) == tiles.end()) tiles.push_back(t);
  }
  std::sort(tiles.begin(), tiles.end());
  CHECK(tiles.size() > 4);
  for (usize i = tiles.size(); i-- > 0;)
    b.driver.materialize(d, sim::MaterializeScope::of_tile(tiles[static_cast<u32>(i)]));
  CHECK(b.npc.residents() == n);

  Rig c(k_morning);
  c.npc.places().refresh(d);
  c.driver.materialize(d);
  c.driver.dematerialize_all();
  CHECK(c.npc.residents() == 0);
  c.driver.materialize(d);

  for (u32 i = 0; i < n; ++i) {
    const Id128 id = resident_id(k_seed, i);
    CAPTURE(i);
    CHECK(same(snapshot(a, id), snapshot(b, id)));
    CHECK(same(snapshot(a, id), snapshot(c, id)));
  }

  constexpr u32 k_ticks = 6 * 3600;
  Rig later(k_morning + i64{k_ticks} * 1'000'000);
  later.npc.places().refresh(d);
  later.driver.materialize(d);  // the document still says 06:00
  a.run(k_ticks);
  CHECK(a.scheduler.game_time() == later.scheduler.game_time());
  for (u32 i = 0; i < n; ++i) {
    const Id128 id = resident_id(k_seed, i);
    CAPTURE(i);
    CHECK(same(snapshot(a, id), snapshot(later, id)));
  }
}

TEST_CASE("npc: a game week executed under a large budget and summarized under a small one agree") {
  const GeneratorParams params = small_world(100, k_morning);
  doc::Document d = make_document(params);
  const GameTime week{k_morning + 7 * k_day_us};

  Rig executed(k_morning);
  executed.npc.places().refresh(d);
  executed.driver.materialize(d);
  const sim::FastForwardResult run = executed.npc.fast_forward(week, 10'000'000);
  CHECK_FALSE(run.over_budget);
  CHECK(run.summarized == 0);
  CHECK(run.delivered > 100 * 7 * 5);
  CHECK(executed.npc.stats().transitions == run.delivered);

  Rig summarized(k_morning);
  summarized.npc.places().refresh(d);
  summarized.driver.materialize(d);
  const sim::FastForwardResult skip = summarized.npc.fast_forward(week, 16);
  CHECK(skip.over_budget);
  CHECK(skip.summarized == 1);
  // Condition 4: nothing of the residents is delivered from inside the gap.
  CHECK(skip.delivered == 0);
  CHECK(summarized.npc.stats().transitions == 0);
  CHECK(summarized.npc.stats().summarized == 100);

  for (u32 i = 0; i < 100; ++i) {
    const Id128 id = resident_id(k_seed, i);
    CAPTURE(i);
    CHECK(same(snapshot(executed, id), snapshot(summarized, id)));
    check_closed_form(summarized, id, routine_of(summarized, id), week.us);
  }
}

TEST_CASE("npc: the summarizer meets sim.md's five conditions") {
  const GeneratorParams params = small_world(80, k_morning);
  doc::Document d = make_document(params);
  const GameTime a{k_morning};
  const GameTime b{k_morning + 2 * k_day_us + 17 * k_us_per_minute};
  const GameTime c{k_morning + 9 * k_day_us + 301 * k_us_per_minute};

  // 3. Idempotence over a partition: (a, b] then (b, c] is (a, c].
  Rig split(k_morning);
  split.npc.places().refresh(d);
  split.driver.materialize(d);
  split.npc.summarize(a, b);
  split.npc.summarize(b, c);
  Rig whole(k_morning);
  whole.npc.places().refresh(d);
  whole.driver.materialize(d);
  whole.npc.summarize(a, c);
  for (u32 i = 0; i < 80; ++i) {
    const Id128 id = resident_id(k_seed, i);
    CAPTURE(i);
    CHECK(same(snapshot(split, id), snapshot(whole, id)));
    // 1. Equivalence, exact: the closed form at c, which is what executing gets to (above).
    check_closed_form(whole, id, routine_of(whole, id), c.us);
  }

  // 2. Determinism from stated inputs: a rig built the other way round — materialized tile by
  // tile, with a different world before it on the wheel — summarizes to the same bytes.
  Rig other(k_morning, 1);
  other.npc.places().refresh(d);
  sim::TimerPayload noise;
  noise.kind = 99;
  for (u32 i = 0; i < 50; ++i)
    other.scheduler.wheel().schedule(GameTime{k_morning + i * 7919 * i64{1'000'000}}, noise);
  const doc::Layer& layer = d.layer(static_cast<u32>(d.find_layer("residents")));
  for (u32 i = layer.records().size(); i-- > 0;) {
    doc::TileCoord t;
    if (doc::tile_of(layer.records().value_at(i), layer.partition(), t))
      other.driver.materialize(d, sim::MaterializeScope::of_tile(t));
  }
  other.npc.summarize(a, c);
  for (u32 i = 0; i < 80; ++i) {
    const Id128 id = resident_id(k_seed, i);
    CHECK(same(snapshot(other, id), snapshot(whole, id)));
  }

  // 5. Bounded cost: a summary visits every held resident once, whatever the gap — a day or a
  // decade — and never a skipped transition.
  Rig day(k_morning);
  day.npc.places().refresh(d);
  day.driver.materialize(d);
  CHECK(day.npc.summarize(a, GameTime{a.us + k_day_us}) == 80);
  Rig decade(k_morning);
  decade.npc.places().refresh(d);
  decade.driver.materialize(d);
  CHECK(decade.npc.summarize(a, GameTime{a.us + 3650 * k_day_us}) == 80);
  CHECK(day.npc.stats().summary_visits == decade.npc.stats().summary_visits);
  CHECK(decade.npc.stats().summarized <= 80);

  // 4. No events out: every resident's timer is past `to` after a summary, and the wheel has
  // nothing of theirs to deliver inside the gap.
  CHECK(decade.scheduler.wheel().count_due(GameTime{a.us + 3650 * k_day_us}, 1'000'000) == 0);
}

TEST_CASE("npc: the fast-forward routes other timers on and never summarizes them away") {
  u32 foreign = 0;
  auto counter = [&foreign](const sim::TimerEvent& event) {
    if (event.payload.kind == 7) ++foreign;
  };
  const GeneratorParams params = small_world(40, k_morning);
  doc::Document d = make_document(params);
  Rig rig(k_morning, 1, sim::make_sink(counter));
  rig.npc.places().refresh(d);
  rig.driver.materialize(d);
  sim::TimerPayload payload;
  payload.kind = 7;
  rig.scheduler.wheel().schedule(GameTime{k_morning + 3600 * i64{1'000'000}}, payload);
  const sim::FastForwardResult r = rig.npc.fast_forward(GameTime{k_morning + 3 * k_day_us}, 4);
  CHECK(r.over_budget);
  CHECK(r.delivered == 1);  // the one-shot that is not a resident's: it has no coarse form
  CHECK(foreign == 1);
}

TEST_CASE("npc: the observer set promotes and demotes residents, and a tier changes nothing true") {
  const GeneratorParams params = small_world(200, 8 * 60 * k_us_per_minute + 5 * k_us_per_minute);
  doc::Document d = make_document(params);
  const i64 t0 = params.time_us;
  Rig observed(t0, 1);
  Rig unobserved(t0, 1);
  for (Rig* rig : {&observed, &unobserved}) {
    rig->npc.places().refresh(d);
    rig->driver.materialize(d);
  }
  // Someone on their way somewhere, and an observer standing at where they are going.
  Id128 traveller;
  for (u32 i = 0; i < 200 && traveller.is_null(); ++i) {
    ResidentView view;
    REQUIRE(observed.npc.find(resident_id(k_seed, i), view));
    if (view.point.state == ResidentState::Travelling && view.point.end_us - t0 > 5 * 60'000'000)
      traveller = view.id;
  }
  REQUIRE_FALSE(traveller.is_null());
  ResidentView start;
  REQUIRE(observed.npc.find(traveller, start));
  // Materialized with observers present: at LOD2 (05 §5.5 step 4), drawn at its destination.
  sim::ObserverSet observers;
  observers.add(start.anchor, 1.0f);
  observed.npc.set_observers(&observers);
  observed.driver.materialize(d);  // unchanged: nothing is re-materialized
  CHECK(start.tier == 2);
  CHECK(start.drawn == start.anchor);

  observed.run(2);
  unobserved.run(2);
  ResidentView near;
  REQUIRE(observed.npc.find(traveller, near));
  CHECK(near.tier == 0);
  // Near, a trip is drawn on its segment by elapsed fraction; the anchor is unchanged.
  CHECK(near.anchor == start.anchor);
  CHECK_FALSE(near.drawn == near.anchor);
  CHECK(observed.transform(traveller) == near.drawn);
  u32 counts[4] = {};
  observed.npc.tier_counts(counts);
  CHECK(counts[0] + counts[1] > 0);
  CHECK(counts[2] > 0);
  CHECK(counts[3] == 0);
  CHECK(observed.npc.stats().promotions > 0);
  // A still observer and settled tiers: the next passes change (almost) nothing — a trip that
  // crosses a band still may — so the hooks are not handed the same changes again.
  observed.run(20);  // past the rate limits' 64 a pass
  unobserved.run(20);
  const u64 promoted = observed.npc.stats().promotions;
  const u64 demoted = observed.npc.stats().demotions;
  observed.run(10);
  unobserved.run(10);
  CHECK(observed.npc.stats().promotions + observed.npc.stats().demotions - promoted - demoted < 10);

  // The observer goes: everything demotes, the trip is drawn at its destination again.
  observers.clear();
  observers.add(WorldPos{10'000.0, 0.0, 10'000.0}, 1.0f);
  observed.run(30);
  unobserved.run(30);
  ResidentView far;
  REQUIRE(observed.npc.find(traveller, far));
  CHECK(far.tier == 2);
  CHECK(observed.npc.stats().demotions > 0);
  if (far.point.state == ResidentState::Travelling) CHECK(far.drawn == far.anchor);

  // What is true — the point, the state, the next event, the anchor — is the same observed or not.
  for (u32 i = 0; i < 200; ++i) {
    const Id128 id = resident_id(k_seed, i);
    CHECK(same(snapshot(observed, id), snapshot(unobserved, id)));
  }
}

TEST_CASE("npc: a resident stepped a second far out moves as it does by the origin") {
  // ADR-0053's far sites (the owner's 419 km, 10,000 km, 1e8 m), whole metres. The generator puts
  // places on a quarter-metre lattice from the window's corner, so the same world moved by a site
  // is the same places moved exactly, and the sim scores the observer and the residents in f64:
  // what differs is where the drawn trip rounds, and nothing else.
  const DVec3 sites[] = {
      DVec3{0.0, 0.0, 0.0},
      DVec3{419072.0, 0.0, -419072.0},
      DVec3{10000000.0, 0.0, 10000000.0},
      DVec3{100000000.0, 0.0, -100000000.0},
  };
  struct Step {
    Id128 id;
    RoutinePoint point;
    WorldPos anchor;
    WorldPos before;
    WorldPos after;
    u8 tier = 3;
  };
  const auto step_at = [](const DVec3& site) {
    GeneratorParams params = small_world(200, 8 * 60 * k_us_per_minute + 5 * k_us_per_minute);
    params.min_x += site.x;
    params.max_x += site.x;
    params.min_z += site.z;
    params.max_z += site.z;
    doc::Document d = make_document(params);
    Rig rig(params.time_us, 1);
    rig.npc.places().refresh(d);
    rig.driver.materialize(d);
    Step out;
    for (u32 i = 0; i < 200 && out.id.is_null(); ++i) {
      ResidentView view;
      REQUIRE(rig.npc.find(resident_id(k_seed, i), view));
      if (view.point.state == ResidentState::Travelling &&
          view.point.end_us - params.time_us > 5 * 60'000'000)
        out.id = view.id;
    }
    REQUIRE_FALSE(out.id.is_null());
    ResidentView start;
    REQUIRE(rig.npc.find(out.id, start));
    // An observer where the trip ends: tier 0 within the pass's first two ticks, so the trip is
    // drawn along its segment, which is the motion compared.
    sim::ObserverSet observers;
    observers.add(start.anchor, 1.0f);
    rig.npc.set_observers(&observers);
    rig.run(2);
    ResidentView before;
    REQUIRE(rig.npc.find(out.id, before));
    rig.run(1);  // one tick is one game second (k_hz)
    ResidentView after;
    REQUIRE(rig.npc.find(out.id, after));
    out.point = after.point;
    out.anchor = after.anchor;
    out.before = before.drawn;
    out.after = after.drawn;
    out.tier = after.tier;
    rig.npc.set_observers(nullptr);
    return out;
  };

  const Step origin = step_at(sites[0]);
  REQUIRE(origin.tier == 0);
  const DVec3 moved = origin.after - origin.before;
  // It walked: a trip is drawn on its segment at tier 0. This one is 13 m over 49 game minutes, so
  // a second is 1.2 cm — below the float32 step at every far site (3.1 cm, 1 m, 8 m), where a
  // float32 world position would have drawn it standing still or jumping a whole step.
  REQUIRE(length(moved) > 0.005);
  for (u32 s = 1; s < 4; ++s) {
    CAPTURE(s);
    const Step there = step_at(sites[s]);
    // The same resident on the same trip, decided the same way: the routine reads no position.
    CHECK(there.id == origin.id);
    CHECK(there.tier == origin.tier);
    CHECK(there.point.start_us == origin.point.start_us);
    CHECK(there.point.end_us == origin.point.end_us);
    CHECK(there.anchor == origin.anchor + sites[s]);
    // Displaced as by the origin, to two f64 steps at the site (|site| * 2^-51: 0.09 nm at 419 km,
    // 0.07 um at 1e8 m): each drawn point rounds once where it lands, and the trip's own segment is
    // exact. A float32 world position steps by 3.1 cm, 1 m and 8 m at the three sites.
    const f64 site =
        std::abs(sites[s].x) > std::abs(sites[s].z) ? std::abs(sites[s].x) : std::abs(sites[s].z);
    const f64 tolerance = site * 0x1p-51;
    const DVec3 there_moved = there.after - there.before;
    CHECK(std::abs(there_moved.x - moved.x) <= tolerance);
    CHECK(std::abs(there_moved.y - moved.y) <= tolerance);
    CHECK(std::abs(there_moved.z - moved.z) <= tolerance);
  }
}

TEST_CASE("npc: a resident that walks into another tile is reported, refiled or let go") {
  // Tile by tile, with a write-back that commits to the document: a resident whose anchor moved to
  // a place in another tile is a record that moved (docs/subsystems/world.md, "Records that move").
  const GeneratorParams params = small_world(150, k_morning);
  doc::Document d = make_document(params);
  Rig rig(k_morning);
  rig.npc.places().refresh(d);
  DocumentSink sink{&d};
  rig.driver.set_writeback_sink(sim::WriteBackSink{&sink, &DocumentSink::commit});
  rig.driver.set_writeback_every(60);
  rig.driver.install_writeback();
  const doc::Layer& layer = d.layer(static_cast<u32>(d.find_layer("residents")));
  Vector<doc::TileCoord> tiles;
  for (u32 i = 0; i < layer.records().size(); ++i) {
    doc::TileCoord t;
    if (doc::tile_of(layer.records().value_at(i), layer.partition(), t) &&
        std::find(tiles.begin(), tiles.end(), t) == tiles.end())
      tiles.push_back(t);
  }
  for (const doc::TileCoord& t : tiles)
    rig.driver.materialize(d, sim::MaterializeScope::of_tile(t));
  REQUIRE(rig.npc.residents() == 150);

  rig.run(4 * 3600);  // to 10:00: the workers are at work, most of them in another tile
  rig.driver.flush_writeback(rig.scheduler.tick(), rig.scheduler.game_time());
  Vector<sim::TileMove> moved;
  rig.driver.take_moved(moved);
  CHECK(moved.size() > 10);
  // Half are refiled (their new tile is live), half let go (it is not).
  u32 kept = 0;
  Vector<Id128> gone;
  for (usize i = 0; i < moved.size(); ++i) {
    const sim::TileMove& m = moved[static_cast<u32>(i)];
    CHECK(m.to_tiled);
    if (i % 2 == 0) {
      CHECK(rig.driver.refile(m.id, true, m.to));
      ++kept;
    } else {
      gone.push_back(m.id);
    }
  }
  CHECK(rig.driver.dematerialize(std::span<const Id128>(gone.data(), gone.size())) == gone.size());
  CHECK(rig.npc.residents() == 150 - gone.size());
  // A refiled resident is held under the tile its document now puts it in.
  const sim::TileMove& refiled = moved[0];
  Vector<Id128> held;
  rig.driver.held(sim::MaterializeScope::of_tile(refiled.to), held);
  CHECK(std::find(held.begin(), held.end(), refiled.id) != held.end());

  // A resident let go comes back when its tile does, where its routine has it by then.
  rig.run(1800);
  const sim::TileMove& back = moved[1];
  rig.driver.materialize(d, sim::MaterializeScope::of_tile(back.to));
  ResidentView view;
  REQUIRE(rig.npc.find(back.id, view));
  check_closed_form(rig, back.id, routine_of(rig, back.id), rig.scheduler.game_time().us);
  (void)kept;
}

TEST_CASE("npc: a record that is not a resident is left to the other hooks") {
  doc::Document d;
  d.add_layer("base", doc::LayerRole::Base);
  JsonValue props = JsonValue::object();
  REQUIRE(d.apply(doc::cmd_create(Id128::from_parts(1, 2), "engine.world.Node", Id128{}, props),
                  nullptr, nullptr));
  Rig rig(0);
  const sim::MaterializeReport report = rig.driver.materialize(d);
  CHECK(report.created == 1);
  CHECK(rig.npc.residents() == 0);
  CHECK(rig.npc.stats().materialized == 0);
}

TEST_CASE("npc: a place that moves moves the residents at it, found through the document") {
  const GeneratorParams params = small_world(60, k_morning);
  doc::Document d = make_document(params);
  Rig rig(k_morning);
  const u32 places = rig.npc.refresh_places(d);
  CHECK(places > 0);
  rig.driver.materialize(d);
  // Somebody at home, and their home moved ten metres east by an edit.
  Id128 who;
  ResidentView before;
  for (u32 i = 0; i < 60 && who.is_null(); ++i) {
    REQUIRE(rig.npc.find(resident_id(k_seed, i), before));
    if (before.point.place == PlaceRole::Home) who = before.id;
  }
  REQUIRE_FALSE(who.is_null());
  const flecs::entity e = ecs::entity_for(rig.sim.world(), who);
  const Id128 home = e.try_get<NpcRoutine>()->home;
  JsonValue position = JsonValue::array();
  position.push_back(JsonValue(before.anchor.x + 10.0));
  position.push_back(JsonValue(0.0));
  position.push_back(JsonValue(before.anchor.z));
  REQUIRE(d.apply(doc::cmd_set(home, "position", std::move(position)), nullptr, nullptr));
  const u64 generation = rig.npc.places().generation();
  CHECK(rig.npc.refresh_places(d) == places);
  CHECK(rig.npc.places().generation() != generation);
  ResidentView after;
  REQUIRE(rig.npc.find(who, after));
  CHECK(after.anchor.x == before.anchor.x + 10.0);
  CHECK(rig.state(who)->anchor.x == after.anchor.x);
  // Nothing changed since: the same generation, nothing looked up again.
  CHECK(rig.npc.refresh_places(d) == places);
}

TEST_CASE("npc: a resident's clock offset puts game time 0 at any time of its day") {
  // A world whose clock starts at 0 but whose residents' day is at 07:00 — what a headless run that
  // starts at tick 0 needs to see anyone travel in its first game minutes.
  GeneratorParams params = small_world(100, 0);
  params.clock_offset_us = 7 * 60 * k_us_per_minute;
  doc::Document d = make_document(params);
  Rig rig(0);
  rig.npc.refresh_places(d);
  DocumentSink sink{&d};
  rig.driver.set_writeback_sink(sim::WriteBackSink{&sink, &DocumentSink::commit});
  rig.driver.materialize(d);
  // The generator wrote the same closed form on the same clock: nothing to write back.
  CHECK(rig.driver.flush_writeback(rig.scheduler.tick(), rig.scheduler.game_time()) == 0);
  u32 awake = 0;
  for (u32 i = 0; i < 100; ++i) {
    const Id128 id = resident_id(k_seed, i);
    ResidentView view;
    REQUIRE(rig.npc.find(id, view));
    const RoutinePoint expected = routine_at_offset(draw_variation(routine_of(rig, id), k_seed, id),
                                                    0, params.clock_offset_us);
    CHECK(std::memcmp(&view.point, &expected, sizeof(RoutinePoint)) == 0);
    CHECK(view.point.end_us > 0);
    awake += view.point.state != ResidentState::Sleeping ? 1u : 0u;
  }
  CHECK(awake > 10);
  rig.run(1800);
  CHECK(rig.npc.stats().transitions > 0);
}

// ---- the schedule index (docs/subsystems/npc.md, "The schedule index") ------------------------

namespace {

constexpr f64 k_tile_size = 32.0;  // GeneratorParams' default grid
constexpr i64 k_hour = 60 * k_us_per_minute;

bool tile_of_vec(WorldPos at, doc::TileCoord& out) {
  JsonValue position = JsonValue::array();
  position.push_back(JsonValue(at.x));
  position.push_back(JsonValue(at.y));
  position.push_back(JsonValue(at.z));
  return doc::tile_of_position(position, k_tile_size, out);
}

// A resident as the test reads it from the document, independently of the capability: its routine
// and its four places' tiles (a role with no place has none).
struct Reading {
  Routine routine = Routine::Idle;
  Id128 places[4];
  doc::TileCoord tiles[4];
  bool tiled[4] = {};
};

Reading read_resident(const doc::Document& d, const PlaceIndex& places, const Id128& id) {
  Reading r;
  schema::ReadContext ctx;
  if (const JsonValue* v = d.property(id, "routine")) (void)schema::from_json(r.routine, *v, ctx);
  const char* const keys[4] = {"home", "job", "service", "leisure"};
  for (u32 k = 0; k < 4; ++k) {
    std::string_view hex;
    const JsonValue* v = d.property(id, keys[k]);
    if (v == nullptr || !v->get_string(hex) || !Id128::from_hex(hex, r.places[k])) continue;
    const u32 p = places.find(r.places[k]);
    if (p != k_no_place) r.tiled[k] = tile_of_vec(places.position(p), r.tiles[k]);
  }
  return r;
}

// Where the routine has a resident at `t`: the tile of its row's place. The closed form the
// capability uses, called here on the test's own reading of the document.
bool anchor_at(const Reading& r, const Id128& id, i64 t, doc::TileCoord& out) {
  const RoutinePoint p = routine_at(draw_variation(r.routine, k_seed, id), t);
  const u32 role = static_cast<u32>(p.place) & 3u;
  if (!r.tiled[role]) return false;
  out = r.tiles[role];
  return true;
}

// Every tile that holds a record of the layer, sorted: the tiles a world could activate.
Vector<doc::TileCoord> occupied(const doc::Document& d) {
  Vector<doc::TileCoord> tiles;
  for (const Id128& id : d.objects()) {
    doc::TileCoord t;
    if (d.object_tile(id, t) && std::find(tiles.begin(), tiles.end(), t) == tiles.end())
      tiles.push_back(t);
  }
  std::sort(tiles.begin(), tiles.end());
  return tiles;
}

// What engine-host's document consumer does between ticks (world.md, `DocumentTiles::settle`),
// against the driver's own live tiles: arrivals in, then the records a write-back moved refiled
// under a live tile or let go.
void settle(Rig& rig, const doc::Document& d) {
  rig.driver.materialize_arrivals(d);
  Vector<sim::TileMove> moves;
  rig.driver.take_moved(moves);
  Vector<Id128> gone;
  for (const sim::TileMove& m : moves) {
    if (m.to_tiled && rig.driver.tile_live(m.to)) {
      rig.driver.refile(m.id, true, m.to);
    } else {
      gone.push_back(m.id);
    }
  }
  rig.driver.dematerialize(std::span<const Id128>(gone.data(), gone.size()));
}

void run_settled(Rig& rig, const doc::Document& d, u32 ticks) {
  for (u32 i = 0; i < ticks; ++i) {
    rig.tick->step();
    settle(rig, d);
  }
}

// The residents a driver holds, sorted.
Vector<Id128> held_residents(Rig& rig, u32 n) {
  Vector<Id128> out;
  for (u32 i = 0; i < n; ++i) {
    if (rig.driver.holds(resident_id(k_seed, i))) out.push_back(resident_id(k_seed, i));
  }
  std::sort(out.begin(), out.end());
  return out;
}

}  // namespace

TEST_CASE("npc: the schedule index lists the residents whose routines visit a tile") {
  const u32 n = 150;
  doc::Document d = make_document(small_world(n, k_morning));
  Rig rig(k_morning);
  rig.npc.refresh_places(d);
  CHECK(rig.npc.scheduled() == n);
  CHECK(rig.npc.schedule_stats().builds == 1);

  // Every occupied tile's list against the test's own reading of every resident's four places.
  auto check_lists = [&]() {
    u32 listed = 0;
    for (const doc::TileCoord& t : occupied(d)) {
      Vector<Id128> want;
      for (const Id128& id : d.objects()) {
        if (d.type_of(id) != k_resident_type) continue;
        const Reading r = read_resident(d, rig.npc.places(), id);
        for (u32 k = 0; k < 4; ++k) {
          if (r.tiled[k] && r.tiles[k] == t) {
            want.push_back(id);
            break;
          }
        }
      }
      std::sort(want.begin(), want.end());
      Vector<Id128> have;
      rig.npc.visiting(t, have);
      CAPTURE(t.x);
      CAPTURE(t.y);
      CHECK(have == want);
      listed += have.size();
    }
    return listed;
  };
  CHECK(check_lists() > n);  // a resident's places are in more than one tile

  // A resident given another home: read again from the change feed, not rebuilt.
  const Id128 who = resident_id(k_seed, 3);
  const Id128 elsewhere = place_id(k_seed, 7);
  char hex[33];
  elsewhere.to_hex(hex);
  REQUIRE(d.apply(doc::cmd_set(who, "home", JsonValue(std::string(hex, 32))), nullptr, nullptr));
  // A resident removed from the document.
  REQUIRE(d.apply(doc::cmd_delete(resident_id(k_seed, 4)), nullptr, nullptr));
  rig.npc.refresh_places(d);
  CHECK(rig.npc.schedule_stats().builds == 1);
  CHECK(rig.npc.schedule_stats().updates >= 2);
  CHECK(rig.npc.scheduled() == n - 1);
  check_lists();

  // A place moved into another tile: the tiles of every resident change, so the index is built
  // again.
  const Id128 place = place_id(k_seed, 0);
  JsonValue far = JsonValue::array();
  far.push_back(JsonValue(155.25));
  far.push_back(JsonValue(0.0));
  far.push_back(JsonValue(90.25));
  REQUIRE(d.apply(doc::cmd_set(place, "position", std::move(far)), nullptr, nullptr));
  rig.npc.refresh_places(d);
  CHECK(rig.npc.schedule_stats().builds == 2);
  check_lists();
  CHECK(rig.npc.bytes_scheduled() >= u64{n - 1} * sizeof(ScheduledResident));
}

TEST_CASE(
    "npc: a resident whose routine brings it into a live tile comes in, wherever its record is") {
  // The boundary npc.md used to state: a day worker who walked to work in a tile the ring does not
  // simulate stayed there, a record, even when its routine had it home again in a live tile. With
  // the schedule index it is watched while it is away and comes home with its routine.
  const u32 n = 150;
  const GeneratorParams params = small_world(n, k_morning);

  // A day worker whose job is in another tile than its home, read from a scratch document.
  Id128 who;
  doc::TileCoord home;
  doc::TileCoord job;
  {
    doc::Document d = make_document(params);
    Rig probe(k_morning);
    probe.npc.refresh_places(d);
    for (u32 i = 0; i < n && who.is_null(); ++i) {
      const Id128 id = resident_id(k_seed, i);
      const Reading r = read_resident(d, probe.npc.places(), id);
      if (r.routine != Routine::DayWorker || !r.tiled[0] || !r.tiled[1]) continue;
      if (r.tiles[0] == r.tiles[1]) continue;
      // Nobody else's home in the job's tile matters; the job's tile is the one left out.
      who = id;
      home = r.tiles[0];
      job = r.tiles[1];
    }
  }
  REQUIRE_FALSE(who.is_null());

  // Two worlds on every occupied tile but the job's, one with the schedule index and one without.
  auto make = [&](bool with_index, doc::Document& d, DocumentSink& sink) {
    auto rig = std::make_unique<Rig>(k_morning);
    if (with_index) rig->driver.add_tile_source(rig->npc.tile_source());
    rig->npc.refresh_places(d);
    rig->driver.set_writeback_sink(sim::WriteBackSink{&sink, &DocumentSink::commit});
    rig->driver.set_writeback_every(60);
    rig->driver.install_writeback();
    for (const doc::TileCoord& t : occupied(d)) {
      if (!(t == job)) rig->driver.materialize(d, sim::MaterializeScope::of_tile(t));
    }
    return rig;
  };
  doc::Document with_doc = make_document(params);
  doc::Document without_doc = make_document(params);
  DocumentSink with_sink{&with_doc};
  DocumentSink without_sink{&without_doc};
  std::unique_ptr<Rig> with = make(true, with_doc, with_sink);
  std::unique_ptr<Rig> without = make(false, without_doc, without_sink);
  REQUIRE(with->driver.holds(who));  // 06:00: asleep at home, in a live tile
  REQUIRE(without->driver.holds(who));

  // To 11:00: at work, in the tile nobody simulates, and let go by both.
  run_settled(*with, with_doc, 5 * 3600);
  run_settled(*without, without_doc, 5 * 3600);
  CHECK_FALSE(with->driver.holds(who));
  CHECK_FALSE(without->driver.holds(who));
  CHECK(with->npc.watching() > 0);
  CHECK(with->npc.schedule_stats().watches > 0);

  // To 21:00: its routine has it home. Only the world with the index has it.
  run_settled(*with, with_doc, 10 * 3600);
  run_settled(*without, without_doc, 10 * 3600);
  CHECK(with->npc.schedule_stats().arrivals > 0);
  const i64 now = with->scheduler.game_time().us;
  const Reading r = read_resident(with_doc, with->npc.places(), who);
  doc::TileCoord at;
  REQUIRE(anchor_at(r, who, now, at));
  REQUIRE(at == home);
  CHECK(with->driver.holds(who));
  CHECK_FALSE(without->driver.holds(who));
  check_closed_form(*with, who, Routine::DayWorker, now);
  // And its record follows it home at the write-back, filed where the driver holds it.
  with->driver.flush_writeback(with->scheduler.tick(), with->scheduler.game_time());
  settle(*with, with_doc);
  doc::TileCoord filed;
  REQUIRE(with_doc.object_tile(who, filed));
  CHECK(filed == home);
  Vector<Id128> in_home;
  with->driver.held(sim::MaterializeScope::of_tile(home), in_home);
  CHECK(std::find(in_home.begin(), in_home.end(), who) != in_home.end());

  // Every resident the world with the index holds is one its routine has in a live tile, and every
  // resident its routine has in a live tile is held: the rule, over the whole population.
  for (u32 i = 0; i < n; ++i) {
    const Id128 id = resident_id(k_seed, i);
    const Reading ri = read_resident(with_doc, with->npc.places(), id);
    doc::TileCoord a;
    const bool in_live = anchor_at(ri, id, now, a) && with->driver.tile_live(a);
    CAPTURE(i);
    CHECK(with->driver.holds(id) == in_live);
  }
}

TEST_CASE("npc: what the tiles bring in does not depend on the order they came in") {
  // The document says 06:00 and the world is at noon, so most residents' routines have them away
  // from the tile their record is in. A set of tiles activated in five orders, then one of them let
  // go, then the write-back and a settle: every order must hold the same residents, filed under the
  // same tiles, in the same state.
  //
  // The rule (npc.md): after the passes, a resident is held when its record's tile or the tile its
  // routine has it in is live, and filed under the second when that is live, the first otherwise;
  // after the write-back, exactly the residents whose routines have them in a live tile are held.
  const u32 n = 150;
  const GeneratorParams params = small_world(n, k_morning);
  constexpr i64 k_noon = 12 * k_hour;
  doc::Document probe_doc = make_document(params);
  const Vector<doc::TileCoord> all = occupied(probe_doc);
  // Every other tile of the checkerboard, and one more, left out of it so that it goes later.
  Vector<doc::TileCoord> live;
  for (const doc::TileCoord& t : all) {
    if (((t.x + t.y) & 1) == 0) live.push_back(t);
  }
  REQUIRE(live.size() > 6);
  const doc::TileCoord leaving = live[live.size() / 2];

  struct Outcome {
    Vector<Id128> held;
    Vector<Vector<Id128>> filed;  // per live tile, in `live` order
    Vector<Snapshot> states;
    Vector<Id128> after_leave;
    Vector<Id128> after_settle;
    u32 watching = 0;
  };
  u64 rng = 0x0bde'4001'0000'0001ull;
  auto shuffled = [&](Vector<doc::TileCoord> tiles) {
    for (u32 i = tiles.size(); i > 1; --i) {
      rng = rng * 6364136223846793005ull + 1442695040888963407ull;
      const u32 j = static_cast<u32>((rng >> 33) % i);
      std::swap(tiles[i - 1], tiles[j]);
    }
    return tiles;
  };

  Vector<Outcome> outcomes;
  for (u32 order = 0; order < 5; ++order) {
    doc::Document d = make_document(params);
    DocumentSink sink{&d};
    Rig rig(k_noon);
    rig.driver.add_tile_source(rig.npc.tile_source());
    rig.npc.refresh_places(d);
    rig.driver.set_writeback_sink(sim::WriteBackSink{&sink, &DocumentSink::commit});
    const Vector<doc::TileCoord> sequence = order == 0 ? live : shuffled(live);
    for (const doc::TileCoord& t : sequence)
      rig.driver.materialize(d, sim::MaterializeScope::of_tile(t));

    Outcome o;
    o.held = held_residents(rig, n);
    for (const doc::TileCoord& t : live) {
      Vector<Id128> filed;
      rig.driver.held(sim::MaterializeScope::of_tile(t), filed);
      o.filed.push_back(std::move(filed));
    }
    for (const Id128& id : o.held)
      o.states.push_back(snapshot(rig, id));
    o.watching = rig.npc.watching();

    // The rule itself, against the test's own reading of the document and the closed form.
    if (order == 0) {
      auto is_live = [&](doc::TileCoord t) {
        return std::find(live.begin(), live.end(), t) != live.end();
      };
      for (u32 i = 0; i < n; ++i) {
        const Id128 id = resident_id(k_seed, i);
        const Reading r = read_resident(d, rig.npc.places(), id);
        doc::TileCoord a;
        doc::TileCoord rec;
        const bool a_live = anchor_at(r, id, k_noon, a) && is_live(a);
        const bool r_live = d.object_tile(id, rec) && is_live(rec);
        CAPTURE(i);
        CHECK(rig.driver.holds(id) == (a_live || r_live));
        if (!rig.driver.holds(id)) continue;
        const doc::TileCoord want = a_live ? a : rec;
        Vector<Id128> filed;
        rig.driver.held(sim::MaterializeScope::of_tile(want), filed);
        CHECK(std::find(filed.begin(), filed.end(), id) != filed.end());
      }
    }

    rig.driver.dematerialize(sim::MaterializeScope::of_tile(leaving));
    o.after_leave = held_residents(rig, n);
    rig.driver.flush_writeback(rig.scheduler.tick(), rig.scheduler.game_time());
    settle(rig, d);
    o.after_settle = held_residents(rig, n);
    if (order == 0) {
      for (u32 i = 0; i < n; ++i) {
        const Id128 id = resident_id(k_seed, i);
        const Reading r = read_resident(d, rig.npc.places(), id);
        doc::TileCoord a;
        const bool a_live = anchor_at(r, id, k_noon, a) && rig.driver.tile_live(a);
        CAPTURE(i);
        CHECK(rig.driver.holds(id) == a_live);
      }
    }
    outcomes.push_back(std::move(o));
  }

  const Outcome& first = outcomes[0];
  CHECK(first.held.size() > 20);
  CHECK(first.after_settle.size() < first.held.size());
  for (u32 k = 1; k < outcomes.size(); ++k) {
    const Outcome& o = outcomes[k];
    CAPTURE(k);
    CHECK(o.held == first.held);
    CHECK(o.watching == first.watching);
    REQUIRE(o.filed.size() == first.filed.size());
    for (u32 t = 0; t < o.filed.size(); ++t)
      CHECK(o.filed[t] == first.filed[t]);
    REQUIRE(o.states.size() == first.states.size());
    for (u32 s = 0; s < o.states.size(); ++s)
      CHECK(same(o.states[s], first.states[s]));
    CHECK(o.after_leave == first.after_leave);
    CHECK(o.after_settle == first.after_settle);
  }
}

TEST_CASE(
    "npc: a world brought in from its written-back document holds what the running one does") {
  // What a load does (world.md, "Save and load"): the same tiles activated from the document the
  // run left, at the run's time. The running world got there through twelve game hours of
  // transitions, watches, arrivals and let-goes; the loaded one in one pass per tile, in another
  // order.
  const u32 n = 150;
  const GeneratorParams params = small_world(n, k_morning);
  doc::Document d = make_document(params);
  const Vector<doc::TileCoord> all = occupied(d);
  Vector<doc::TileCoord> live;
  for (const doc::TileCoord& t : all) {
    if (t.x < 2) live.push_back(t);  // the west of the square; the east is where many work
  }
  REQUIRE(live.size() < all.size());

  DocumentSink sink{&d};
  Rig running(k_morning);
  running.driver.add_tile_source(running.npc.tile_source());
  running.npc.refresh_places(d);
  running.driver.set_writeback_sink(sim::WriteBackSink{&sink, &DocumentSink::commit});
  running.driver.set_writeback_every(60);
  running.driver.install_writeback();
  for (const doc::TileCoord& t : live)
    running.driver.materialize(d, sim::MaterializeScope::of_tile(t));
  run_settled(running, d, 12 * 3600);
  running.driver.flush_writeback(running.scheduler.tick(), running.scheduler.game_time());
  settle(running, d);
  CHECK(running.npc.schedule_stats().arrivals > 0);
  CHECK(running.npc.stats().dematerialized > 0);

  Rig loaded(running.scheduler.game_time().us);
  loaded.driver.add_tile_source(loaded.npc.tile_source());
  loaded.npc.refresh_places(d);
  for (u32 i = live.size(); i-- > 0;)
    loaded.driver.materialize(d, sim::MaterializeScope::of_tile(live[i]));
  REQUIRE(loaded.scheduler.game_time() == running.scheduler.game_time());
  const Vector<Id128> held = held_residents(running, n);
  CHECK(held.size() > 10);
  CHECK(held_residents(loaded, n) == held);
  CHECK(loaded.npc.watching() == running.npc.watching());
  for (const Id128& id : held) {
    CAPTURE(id.lo);
    CHECK(same(snapshot(running, id), snapshot(loaded, id)));
  }
  for (const doc::TileCoord& t : live) {
    Vector<Id128> a;
    Vector<Id128> b;
    running.driver.held(sim::MaterializeScope::of_tile(t), a);
    loaded.driver.held(sim::MaterializeScope::of_tile(t), b);
    CHECK(a == b);
  }
}

TEST_CASE("npc: a summary looks at every watch once and fires none of them") {
  // A watch is a one-shot on the wheel, which a summary delivers rather than coarsens; the
  // capability's summarizer takes its watches with the residents it holds, so a fast-forward over a
  // day summarized delivers none of them and leaves the same residents watched as the executed day.
  const u32 n = 150;
  const GeneratorParams params = small_world(n, k_morning);
  const Vector<doc::TileCoord> all = occupied(make_document(params));
  u32 watching[2] = {};
  for (u32 path = 0; path < 2; ++path) {
    doc::Document d = make_document(params);
    Rig rig(k_morning);
    rig.driver.add_tile_source(rig.npc.tile_source());
    rig.npc.refresh_places(d);
    for (const doc::TileCoord& t : all) {
      if (t.x < 2) rig.driver.materialize(d, sim::MaterializeScope::of_tile(t));
    }
    // Everyone away from the live tiles at 06:00 is watched; the residents at home are held.
    const u64 wakes = rig.npc.schedule_stats().wakes;
    const sim::FastForwardResult r =
        rig.npc.fast_forward(GameTime{k_morning + 24 * k_hour}, path == 0 ? (u64{1} << 40) : 16);
    if (path == 1) {
      CHECK(r.summarized > 0);
      CHECK(rig.npc.schedule_stats().wakes == wakes);  // no watch fired inside the gap
    } else {
      CHECK(rig.npc.schedule_stats().wakes > wakes);
    }
    // Either way every watch was looked at by the end of the day and armed again past it.
    watching[path] = rig.npc.watching();
    CHECK(watching[path] > 0);
  }
  CHECK(watching[0] == watching[1]);
}

// ---- overrides (npc.md, "An override") ---------------------------------------------------------

namespace {

RoutineOverride errand(i64 from, i64 until, ResidentState state, PlaceRole place) {
  RoutineOverride o;
  o.from_us = from;
  o.until_us = until;
  o.state = state;
  o.place = place;
  return o;
}

// A spread of errands: starting now, hours or days on, for minutes or days, some past the week's
// end, at home or at the place of leisure, which every generated resident has.
RoutineOverride errand_of(u32 i, i64 now) {
  const i64 from = now + i64{(i * 37u) % 2880u} * k_us_per_minute * (i % 4 == 0 ? 0 : 3);
  const i64 length = i64{30u + (i * 211u) % 4000u} * k_us_per_minute;
  return i % 2 == 0 ? errand(from, from + length, ResidentState::AtHome, PlaceRole::Home)
                    : errand(from, from + length, ResidentState::Leisure, PlaceRole::Leisure);
}

const NpcOverride* override_component(Rig& rig, const Id128& id) {
  const flecs::entity e = ecs::entity_for(rig.sim.world(), id);
  return e.is_valid() ? e.try_get<NpcOverride>() : nullptr;
}

// The resident is where the closed form with `o` has it at `t`.
void check_override(Rig& rig, const Id128& id, const RoutineOverride& o, i64 t) {
  const RoutinePoint expected =
      routine_at_override(draw_variation(routine_of(rig, id), k_seed, id), t, 0, o);
  ResidentView view;
  REQUIRE(rig.npc.find(id, view));
  CHECK(std::memcmp(&view.point, &expected, sizeof(RoutinePoint)) == 0);
  CHECK(view.timer_live);
}

// A document that refuses every write-back for as long as it is told to.
struct RefusingSink {
  DocumentSink inner;
  bool refuse = false;
  static bool commit(void* context, const sim::WriteBackBatch& batch) {
    auto* self = static_cast<RefusingSink*>(context);
    return !self->refuse && DocumentSink::commit(&self->inner, batch);
  }
};

i64 integer(const doc::Document& d, const Id128& id, const char* name) {
  const JsonValue* v = d.property(id, name);
  i64 out = 0;
  return v != nullptr && v->get_i64(out) ? out : 0;
}

}  // namespace

TEST_CASE("npc: a week with overrides executed, summarized and summarized in two halves agree") {
  const u32 n = 120;
  doc::Document d = make_document(small_world(n, k_morning));
  const GameTime a{k_morning};
  const GameTime b{k_morning + 2 * k_day_us + 17 * k_us_per_minute};
  const GameTime week{k_morning + 7 * k_day_us};
  Rig executed(k_morning);
  Rig summarized(k_morning);
  Rig split(k_morning);
  Rig* const rigs[] = {&executed, &summarized, &split};
  u32 straddling = 0;
  for (Rig* rig : rigs) {
    rig->npc.places().refresh(d);
    rig->driver.materialize(d);
    straddling = 0;
    for (u32 i = 0; i < n; ++i) {
      if (i % 5 == 0) continue;  // some have none
      const RoutineOverride o = errand_of(i, k_morning);
      REQUIRE(rig->npc.set_override(resident_id(k_seed, i), o) == OverrideResult::Set);
      straddling += o.from_us < b.us && o.until_us > b.us ? 1u : 0u;
    }
  }
  CHECK(straddling > 0);  // the split falls inside some of them, or it splits nothing

  const sim::FastForwardResult run = executed.npc.fast_forward(week, 10'000'000);
  CHECK_FALSE(run.over_budget);
  const sim::FastForwardResult skip = summarized.npc.fast_forward(week, 16);
  CHECK(skip.over_budget);
  CHECK(skip.delivered == 0);
  split.npc.summarize(a, b);
  split.npc.summarize(b, week);

  u32 in_force = 0;
  for (u32 i = 0; i < n; ++i) {
    const Id128 id = resident_id(k_seed, i);
    CAPTURE(i);
    const RoutineOverride o = i % 5 == 0 ? RoutineOverride{} : errand_of(i, k_morning);
    CHECK(same(snapshot(executed, id), snapshot(summarized, id)));
    CHECK(same(snapshot(executed, id), snapshot(split, id)));
    check_override(executed, id, o, week.us);
    // One that is over is gone from the entity, on every path; one still to end is there on all.
    const bool over = !o.any() || o.until_us <= week.us;
    in_force += over ? 0u : 1u;
    for (Rig* rig : rigs) {
      const NpcOverride* c = override_component(*rig, id);
      REQUIRE(c != nullptr);
      CHECK(c->until == (over ? 0 : o.until_us));
      CHECK(rig->npc.override_of(id) == (over ? RoutineOverride{} : o));
    }
  }
  CHECK(executed.npc.overrides() == in_force);
  CHECK(summarized.npc.stats().overrides_ended == executed.npc.stats().overrides_ended);
}

TEST_CASE("npc: an override is set, replaced and cleared at the tick of the call") {
  doc::Document d = make_document(small_world(60, k_morning));
  Rig rig(k_morning);
  rig.npc.places().refresh(d);
  DocumentSink sink{&d};
  rig.driver.set_writeback_sink(sim::WriteBackSink{&sink, &DocumentSink::commit});
  rig.driver.add_writeback_source(rig.npc.writeback_source());
  rig.driver.materialize(d);
  rig.run(1800);
  rig.driver.flush_writeback(rig.scheduler.tick(), rig.scheduler.game_time());
  const i64 now = rig.scheduler.game_time().us;
  const Id128 who = resident_id(k_seed, 1);

  // What is refused, and that it changes nothing.
  CHECK(rig.npc.clear_override(who) == OverrideResult::NothingSet);
  const Id128 nobody = Id128::from_parts(0x5EED, 1);
  CHECK(rig.npc.set_override(nobody, errand(now, now + k_hour, ResidentState::AtHome,
                                            PlaceRole::Home)) == OverrideResult::Unknown);
  CHECK(rig.npc.clear_override(nobody) == OverrideResult::Unknown);
  CHECK(rig.npc.set_override(who, errand(now - k_hour, now, ResidentState::AtHome,
                                         PlaceRole::Home)) == OverrideResult::Ended);
  CHECK(rig.npc.set_override(who, RoutineOverride{}) == OverrideResult::Ended);
  Id128 jobless;
  for (u32 i = 0; i < 60 && jobless.is_null(); ++i) {
    const Routine r = routine_of(rig, resident_id(k_seed, i));
    if (r == Routine::Retiree || r == Routine::Idle) jobless = resident_id(k_seed, i);
  }
  REQUIRE_FALSE(jobless.is_null());
  CHECK(rig.npc.set_override(jobless, errand(now, now + k_hour, ResidentState::Working,
                                             PlaceRole::Work)) == OverrideResult::NoPlace);
  CHECK(rig.npc.overrides() == 0);
  CHECK(rig.driver.flush_writeback(rig.scheduler.tick(), rig.scheduler.game_time()) == 0);

  // Set with a start in the past: it starts now, and the resident is there at once, its place the
  // anchor and its end the next event.
  const RoutineOverride first =
      errand(now - k_hour, now + k_hour, ResidentState::Leisure, PlaceRole::Leisure);
  REQUIRE(rig.npc.set_override(who, first) == OverrideResult::Set);
  const RoutineOverride started =
      errand(now, now + k_hour, ResidentState::Leisure, PlaceRole::Leisure);
  CHECK(rig.npc.override_of(who) == started);
  check_override(rig, who, started, now);
  REQUIRE(rig.state(who) != nullptr);
  CHECK(rig.state(who)->state == ResidentState::Leisure);
  CHECK(rig.state(who)->next_event == now + k_hour);

  // Another in the same tick replaces it: the later call stands, and one timer is armed, not two.
  const RoutineOverride second =
      errand(now + 600 * i64{1'000'000}, now + 1200 * i64{1'000'000}, ResidentState::AtHome,
             PlaceRole::Home);
  REQUIRE(rig.npc.set_override(who, second) == OverrideResult::Set);
  CHECK(rig.npc.overrides() == 1);
  check_override(rig, who, second, now);
  const u64 transitions = rig.npc.stats().transitions;
  rig.run(599);
  check_override(rig, who, second, rig.scheduler.game_time().us);
  REQUIRE(rig.state(who) != nullptr);
  rig.run(1);  // the tick its start falls on
  CHECK(rig.npc.stats().transitions > transitions);
  CHECK(rig.state(who)->next_event == second.until_us);
  ResidentView view;
  REQUIRE(rig.npc.find(who, view));
  CHECK(view.point.row == k_override_row);

  // The document hears of it, in the record's own properties.
  rig.driver.flush_writeback(rig.scheduler.tick(), rig.scheduler.game_time());
  CHECK(integer(d, who, "override_from") == second.from_us);
  CHECK(integer(d, who, "override_until") == second.until_us);
  CHECK(integer(d, who, "next_event") == second.until_us);

  // Cleared halfway: the routine has it back at that instant, and the document hears of that too.
  rig.run(300);
  CHECK(rig.npc.clear_override(who) == OverrideResult::Cleared);
  CHECK(rig.npc.clear_override(who) == OverrideResult::NothingSet);
  check_closed_form(rig, who, routine_of(rig, who), rig.scheduler.game_time().us);
  rig.driver.flush_writeback(rig.scheduler.tick(), rig.scheduler.game_time());
  CHECK(integer(d, who, "override_until") == 0);
  CHECK(rig.npc.overrides() == 0);

  // One left to run out is cleared by its own timer.
  const i64 later = rig.scheduler.game_time().us;
  REQUIRE(rig.npc.set_override(who, errand(later, later + 120 * i64{1'000'000},
                                           ResidentState::AtHome,
                                           PlaceRole::Home)) == OverrideResult::Set);
  rig.driver.flush_writeback(rig.scheduler.tick(), rig.scheduler.game_time());
  CHECK(integer(d, who, "override_until") == later + 120 * i64{1'000'000});
  rig.run(120);
  check_closed_form(rig, who, routine_of(rig, who), rig.scheduler.game_time().us);
  CHECK(rig.npc.stats().overrides_ended == 1);
  rig.driver.flush_writeback(rig.scheduler.tick(), rig.scheduler.game_time());
  CHECK(integer(d, who, "override_until") == 0);
}

TEST_CASE("npc: an override written in the document is read, on a held resident and on a record") {
  doc::Document d = make_document(small_world(60, k_morning));
  const Id128 who = resident_id(k_seed, 2);
  const i64 until = k_morning + 5 * k_hour;
  // An author's: two of the four properties, the others their defaults.
  REQUIRE(d.apply(doc::cmd_set(who, "override_until", JsonValue(until)), nullptr, nullptr));
  Rig rig(k_morning);
  rig.npc.refresh_places(d);
  const RoutineOverride home = errand(0, until, ResidentState::AtHome, PlaceRole::Home);
  CHECK(rig.npc.override_of(who) == home);  // a record nothing holds yet
  rig.driver.materialize(d);
  check_override(rig, who, home, k_morning);
  // Edited while held: the record is materialized again, and the resident follows.
  REQUIRE(d.apply(doc::cmd_set(who, "override_state", JsonValue("Leisure")), nullptr, nullptr));
  REQUIRE(d.apply(doc::cmd_set(who, "override_place", JsonValue("Leisure")), nullptr, nullptr));
  rig.npc.refresh_places(d);
  rig.driver.materialize(d);
  check_override(rig, who, errand(0, until, ResidentState::Leisure, PlaceRole::Leisure), k_morning);
  // A resident with none is what it was: no entry kept, and nothing to write.
  CHECK(rig.npc.overrides() == 1);
  check_closed_form(rig, resident_id(k_seed, 5), routine_of(rig, resident_id(k_seed, 5)),
                    k_morning);
}

TEST_CASE("npc: an override written in the document with any times at all is bounded or is none") {
  // A record holds whatever i64 its author wrote. Each row is read by both readers: the schedule
  // index's, for a record nothing holds, and the hook's, for a held one.
  constexpr i64 k_least = std::numeric_limits<i64>::min();
  constexpr i64 k_most = std::numeric_limits<i64>::max();
  const i64 later = k_morning + 5 * k_hour;
  struct Row {
    i64 from;
    i64 until;
    i64 read_from;
    i64 read_until;  // both 0: none
  };
  const Row rows[] = {
      {0, later, 0, later},
      {-1, later, 0, later},
      {k_least, later, 0, later},
      {later, k_until_cleared, later, k_until_cleared},
      {later, k_until_cleared + 1, later, k_until_cleared},
      {k_least, k_most, 0, k_until_cleared},
      {k_until_cleared, k_until_cleared + 1, 0, 0},
      {k_until_cleared + 1, k_most, 0, 0},
      {k_least, 0, 0, 0},
  };
  for (const Row& row : rows) {
    CAPTURE(row.from);
    CAPTURE(row.until);
    doc::Document d = make_document(small_world(60, k_morning));
    const Id128 who = resident_id(k_seed, 2);
    REQUIRE(d.apply(doc::cmd_set(who, "override_from", JsonValue(row.from)), nullptr, nullptr));
    REQUIRE(d.apply(doc::cmd_set(who, "override_until", JsonValue(row.until)), nullptr, nullptr));
    const RoutineOverride expected =
        errand(row.read_from, row.read_until, ResidentState::AtHome, PlaceRole::Home);
    Rig rig(k_morning);
    rig.npc.refresh_places(d);
    CHECK(rig.npc.override_of(who) == expected);
    rig.driver.materialize(d);
    CHECK(rig.npc.override_of(who) == expected);
    check_override(rig, who, expected, k_morning);
  }
}

TEST_CASE("npc: a resident written before overrides reads as having none, and may be given one") {
  // A document as version 2 of `Resident` left it: this build's generator writes none of the four
  // properties, and the files are then made to say version 2, as that build's did.
  const test::TempDir tmp("npc_resident_v2");
  REQUIRE(tmp.ok());
  io::Vfs vfs;
  REQUIRE(vfs.mount("docs", tmp.path(), /*writable=*/true) == io::Status::Ok);
  std::string error;
  GeneratorStats stats;
  const u32 n = 60;
  REQUIRE_MESSAGE(
      generate_document(vfs, "docs://world", small_world(n, k_morning), nullptr, error, &stats),
      error);
  const std::string tiles = "docs://world/layers/residents/tiles";
  Vector<io::DirEntry> entries;
  REQUIRE(vfs.list(tiles, entries) == io::Status::Ok);
  u32 residents = 0;
  for (const io::DirEntry& entry : entries) {
    const std::string path = tiles + "/" + std::string(entry.name);
    std::string text;
    REQUIRE(vfs.read(path, text) == io::Status::Ok);
    JsonValue json;
    REQUIRE(parse_json(text, json).ok);
    schema::ReadContext ctx;
    doc::LayerFile file;
    REQUIRE(schema::from_json(file, json, ctx));
    for (doc::RecordTypeVersion& type : file.types) {
      if (type.name == k_resident_type) type.version = 2;
    }
    for (const doc::ObjectRecord& record : file.objects) {
      if (record.type != k_resident_type) continue;
      ++residents;
      for (const char* key : {"override_from", "override_until", "override_state",
                              "override_place"}) {
        CHECK(record.properties.find_value(key) == nullptr);
      }
    }
    REQUIRE(vfs.write(path, write_json(schema::to_json(file))) == io::Status::Ok);
  }
  REQUIRE(residents == n);

  doc::Document d;
  doc::DocumentManifest manifest;
  REQUIRE_MESSAGE(doc::DocumentStore::load(vfs, "docs://world", d, manifest, &error), error);
  Rig rig(k_morning);
  DocumentSink sink{&d};
  rig.driver.set_writeback_sink(sim::WriteBackSink{&sink, &DocumentSink::commit});
  rig.driver.add_writeback_source(rig.npc.writeback_source());
  rig.npc.refresh_places(d);
  CHECK(rig.npc.scheduled() == n);
  CHECK(rig.npc.overrides() == 0);  // on the records
  rig.driver.materialize(d);
  CHECK(rig.npc.residents() == n);
  CHECK(rig.npc.overrides() == 0);  // and on the held residents
  for (u32 i = 0; i < n; ++i) {
    const Id128 id = resident_id(k_seed, i);
    CAPTURE(i);
    CHECK(rig.npc.override_of(id) == RoutineOverride{});
    check_closed_form(rig, id, routine_of(rig, id), k_morning);
  }
  // Nothing to write, as before the version; and one set now goes into the record.
  CHECK(rig.driver.flush_writeback(rig.scheduler.tick(), rig.scheduler.game_time()) == 0);
  const Id128 who = resident_id(k_seed, 2);
  const i64 until = k_morning + k_hour;
  REQUIRE(rig.npc.set_override(who, errand(k_morning, until, ResidentState::Leisure,
                                           PlaceRole::Leisure)) == OverrideResult::Set);
  rig.driver.flush_writeback(rig.scheduler.tick(), rig.scheduler.game_time());
  CHECK(integer(d, who, "override_until") == until);
}

TEST_CASE("npc: an override the document refuses is kept, and said again until it is taken") {
  // One on a held resident and one on a record nothing holds, through a write-back that is refused.
  const u32 n = 150;
  GeneratorParams params = small_world(n, k_morning);
  params.leisure = 8;  // in live tiles and outside them; 150 residents alone make one
  doc::Document d = make_document(params);
  Rig rig(k_morning);
  RefusingSink sink;
  sink.inner.document = &d;
  rig.driver.set_writeback_sink(sim::WriteBackSink{&sink, &RefusingSink::commit});
  rig.driver.add_tile_source(rig.npc.tile_source());
  rig.driver.add_writeback_source(rig.npc.writeback_source());
  rig.npc.refresh_places(d);
  for (const doc::TileCoord& t : occupied(d)) {
    if (t.x < 1) rig.driver.materialize(d, sim::MaterializeScope::of_tile(t));
  }
  // Both where neither override brings the record into a live tile, or lets the held one go.
  Id128 held;
  Id128 record;
  for (u32 i = 0; i < n; ++i) {
    const Id128 id = resident_id(k_seed, i);
    const Reading r = read_resident(d, rig.npc.places(), id);
    if (!r.tiled[3]) continue;
    const bool live = rig.driver.tile_live(r.tiles[3]);
    if (rig.driver.holds(id) && live && held.is_null()) held = id;
    if (!rig.driver.holds(id) && !live && record.is_null()) record = id;
  }
  REQUIRE_FALSE(held.is_null());
  REQUIRE_FALSE(record.is_null());
  auto flush = [&]() {
    return rig.driver.flush_writeback(rig.scheduler.tick(), rig.scheduler.game_time());
  };
  const i64 now = rig.scheduler.game_time().us;
  const RoutineOverride first =
      errand(now, now + 5 * k_hour, ResidentState::Leisure, PlaceRole::Leisure);
  REQUIRE(rig.npc.set_override(held, first) == OverrideResult::Set);
  REQUIRE(rig.npc.set_override(record, first) == OverrideResult::Set);
  sink.refuse = true;
  CHECK(flush() == 0);
  CHECK(rig.driver.stats().writeback_refused == 1);
  CHECK(integer(d, held, "override_until") == 0);
  CHECK(integer(d, record, "override_until") == 0);

  // The whole schedule read again from a document that has heard of neither: a place has moved.
  const Id128 place = read_resident(d, rig.npc.places(), record).places[3];
  const JsonValue* at = d.property(place, "position");
  REQUIRE(at != nullptr);
  f64 x = 0.0;
  f64 z = 0.0;
  REQUIRE(doc::read_position(*at, x, z));
  JsonValue nudged = JsonValue::array();
  nudged.push_back(JsonValue(x));
  nudged.push_back(JsonValue(0.5));
  nudged.push_back(JsonValue(z));
  const u64 builds = rig.npc.schedule_stats().builds;
  REQUIRE(d.apply(doc::cmd_set(place, "position", std::move(nudged)), nullptr, nullptr));
  rig.npc.refresh_places(d);
  CHECK(rig.npc.schedule_stats().builds > builds);
  CHECK(rig.npc.override_of(held) == first);
  CHECK(rig.npc.override_of(record) == first);

  // The held one's replaced by another that differs in its end alone: the document has heard of
  // neither, so the whole of it is still to be said.
  const RoutineOverride second =
      errand(now, now + 6 * k_hour, ResidentState::Leisure, PlaceRole::Leisure);
  REQUIRE(rig.npc.set_override(held, second) == OverrideResult::Set);
  sink.refuse = false;
  CHECK(flush() > 0);
  for (const Id128& id : {held, record}) {
    CHECK(integer(d, id, "override_from") == now);
    REQUIRE(d.property(id, "override_state") != nullptr);
    CHECK(*d.property(id, "override_state") == JsonValue("Leisure"));
    REQUIRE(d.property(id, "override_place") != nullptr);
    CHECK(*d.property(id, "override_place") == JsonValue("Leisure"));
  }
  CHECK(integer(d, held, "override_until") == second.until_us);
  CHECK(integer(d, record, "override_until") == first.until_us);
  CHECK(rig.npc.overrides() == 2);
  CHECK(flush() == 0);  // said once, now that it is taken

  // Cleared through a refusal as well: the document is told there is none.
  REQUIRE(rig.npc.clear_override(held) == OverrideResult::Cleared);
  REQUIRE(rig.npc.clear_override(record) == OverrideResult::Cleared);
  sink.refuse = true;
  CHECK(flush() == 0);
  sink.refuse = false;
  CHECK(flush() > 0);
  CHECK(integer(d, held, "override_until") == 0);
  CHECK(integer(d, record, "override_until") == 0);
  CHECK(rig.npc.overrides() == 0);
}

TEST_CASE("npc: an override written after one that ended outranks the end not yet written back") {
  // The end is on its way to the document, held back by the cadence alone or by a refusal, when an
  // author gives the resident another: one that is held, and one that is a record.
  for (const bool refused : {false, true}) {
    CAPTURE(refused);
    const u32 n = 150;
    GeneratorParams params = small_world(n, k_morning);
    params.leisure = 8;  // in live tiles and outside them; 150 residents alone make one
    doc::Document d = make_document(params);
    Rig rig(k_morning);
    RefusingSink sink;
    sink.inner.document = &d;
    rig.driver.set_writeback_sink(sim::WriteBackSink{&sink, &RefusingSink::commit});
    rig.driver.set_writeback_every(2);
    rig.driver.install_writeback();
    rig.driver.add_tile_source(rig.npc.tile_source());
    rig.driver.add_writeback_source(rig.npc.writeback_source());
    auto bring_in = [&]() {
      rig.npc.refresh_places(d);
      for (const doc::TileCoord& t : occupied(d)) {
        if (t.x < 1) rig.driver.materialize(d, sim::MaterializeScope::of_tile(t));
      }
    };
    bring_in();
    rig.run(2);  // tick 2: a flush is due, and the next at tick 4
    // Both where neither override brings the record into a live tile, or lets the held one go.
    Id128 held;
    Id128 record;
    for (u32 i = 0; i < n; ++i) {
      const Id128 id = resident_id(k_seed, i);
      const Reading r = read_resident(d, rig.npc.places(), id);
      if (!r.tiled[3]) continue;
      const bool live = rig.driver.tile_live(r.tiles[3]);
      if (rig.driver.holds(id) && live && held.is_null()) held = id;
      if (!rig.driver.holds(id) && !live && record.is_null()) record = id;
    }
    REQUIRE_FALSE(held.is_null());
    REQUIRE_FALSE(record.is_null());

    const i64 start = rig.scheduler.game_time().us;
    const RoutineOverride brief =
        errand(start, start + i64{1'000'000}, ResidentState::AtHome, PlaceRole::Leisure);
    REQUIRE(rig.npc.set_override(held, brief) == OverrideResult::Set);
    REQUIRE(rig.npc.set_override(record, brief) == OverrideResult::Set);
    if (refused) {
      sink.refuse = true;
      rig.driver.flush_writeback(rig.scheduler.tick(), rig.scheduler.game_time());
      CHECK(rig.driver.stats().writeback_refused == 1);
    }
    rig.run(1);  // tick 3: both are over, and the document has heard of neither
    CHECK(rig.npc.stats().overrides_ended == 1);
    REQUIRE(integer(d, held, "override_until") == 0);
    REQUIRE(integer(d, record, "override_until") == 0);

    const i64 now = rig.scheduler.game_time().us;
    const RoutineOverride authored =
        errand(now, now + 5 * k_hour, ResidentState::Leisure, PlaceRole::Leisure);
    for (const Id128& id : {held, record}) {
      REQUIRE(d.apply(doc::cmd_set(id, "override_from", JsonValue(authored.from_us)), nullptr,
                      nullptr));
      REQUIRE(d.apply(doc::cmd_set(id, "override_until", JsonValue(authored.until_us)), nullptr,
                      nullptr));
      REQUIRE(d.apply(doc::cmd_set(id, "override_state", JsonValue("Leisure")), nullptr, nullptr));
      REQUIRE(d.apply(doc::cmd_set(id, "override_place", JsonValue("Leisure")), nullptr, nullptr));
    }
    bring_in();
    REQUIRE(rig.driver.holds(held));
    REQUIRE_FALSE(rig.driver.holds(record));
    CHECK(rig.npc.override_of(held) == authored);
    CHECK(rig.npc.override_of(record) == authored);

    sink.refuse = false;
    const u32 commits = sink.inner.commits;
    rig.run(1);  // tick 4: the flush, which is taken
    REQUIRE(sink.inner.commits == commits + 1);
    for (const Id128& id : {held, record}) {
      CHECK(rig.npc.override_of(id) == authored);
      CHECK(integer(d, id, "override_from") == authored.from_us);
      CHECK(integer(d, id, "override_until") == authored.until_us);
    }
    check_override(rig, held, authored, rig.scheduler.game_time().us);
  }
}

namespace {

// A world that follows its document as engine-host does — a pass over the live tiles between
// flushes, a settle after each — with two residents an override can be given: one it holds, whose
// place of leisure is in a live tile, and one it does not, whose place of leisure is in none. The
// cases below make every pass and every flush themselves, to put an author's edit between two.
struct EditedWorld {
  doc::Document d;
  RefusingSink sink;
  Rig rig;
  Id128 held;
  Id128 record;

  static constexpr u32 k_count = 150;
  static GeneratorParams params() {
    GeneratorParams p = small_world(k_count, k_morning);
    p.leisure = 8;  // in live tiles and outside them; 150 residents alone make one
    return p;
  }

  EditedWorld() : d(make_document(params())), rig(k_morning) {
    sink.inner.document = &d;
    rig.driver.set_writeback_sink(sim::WriteBackSink{&sink, &RefusingSink::commit});
    rig.driver.add_tile_source(rig.npc.tile_source());
    rig.driver.add_writeback_source(rig.npc.writeback_source());
    rig.npc.refresh_places(d);
    for (const doc::TileCoord& t : occupied(d)) {
      if (t.x < 1) rig.driver.materialize(d, sim::MaterializeScope::of_tile(t));
    }
    for (u32 i = 0; i < k_count; ++i) {
      const Id128 id = resident_id(k_seed, i);
      const Reading r = read_resident(d, rig.npc.places(), id);
      // One whose routine leaves it where it is for the seconds a case runs.
      const RoutinePoint p = routine_at(draw_variation(r.routine, k_seed, id), k_morning);
      if (!r.tiled[3] || p.end_us < k_morning + k_us_per_minute) continue;
      const bool live = rig.driver.tile_live(r.tiles[3]);
      if (rig.driver.holds(id) && live && held.is_null()) held = id;
      if (!rig.driver.holds(id) && !live && record.is_null()) record = id;
    }
    REQUIRE_FALSE(held.is_null());
    REQUIRE_FALSE(record.is_null());
  }

  i64 now() const { return rig.scheduler.game_time().us; }
  void pass() {
    rig.npc.refresh_places(d);
    rig.driver.materialize(d, sim::MaterializeScope::live());
    settle(rig, d);
  }
  u32 flush() {
    const u32 fields = rig.driver.flush_writeback(rig.scheduler.tick(), rig.scheduler.game_time());
    settle(rig, d);
    return fields;
  }
  // An author's override of both, at their places of leisure, as `doc.apply` would set it.
  void author(const RoutineOverride& o) {
    for (const Id128& id : {held, record}) {
      REQUIRE(d.apply(doc::cmd_set(id, "override_from", JsonValue(o.from_us)), nullptr, nullptr));
      REQUIRE(d.apply(doc::cmd_set(id, "override_until", JsonValue(o.until_us)), nullptr, nullptr));
      REQUIRE(d.apply(doc::cmd_set(id, "override_state", JsonValue("Leisure")), nullptr, nullptr));
      REQUIRE(d.apply(doc::cmd_set(id, "override_place", JsonValue("Leisure")), nullptr, nullptr));
    }
  }
  // The override the record of `id` holds, all four properties.
  RoutineOverride written(const Id128& id) const {
    RoutineOverride o;
    o.from_us = integer(d, id, "override_from");
    o.until_us = integer(d, id, "override_until");
    schema::ReadContext ctx;
    if (const JsonValue* v = d.property(id, "override_state"))
      CHECK(schema::from_json(o.state, *v, ctx));
    if (const JsonValue* v = d.property(id, "override_place"))
      CHECK(schema::from_json(o.place, *v, ctx));
    return o;
  }
};

}  // namespace

TEST_CASE("npc: an author's override stands whichever side of a pass and its flush it arrives on") {
  // Roadmap S141. The world's own override has ended, or was cleared, and the document has yet to
  // hear of it. An author gives the resident another before the pass that reads the document, after
  // it and before the flush, or after the flush; or nobody does, or one whose time is over by the
  // flush, and the end is written.
  enum class When : u8 { BeforeThePass, BeforeTheFlush, AfterTheFlush, Never, OverByTheFlush };
  for (const bool cleared : {false, true}) {
    // Whether the document heard of the world's override while it was in force.
    for (const bool told : {false, true}) {
      for (const When when : {When::BeforeThePass, When::BeforeTheFlush, When::AfterTheFlush,
                              When::Never, When::OverByTheFlush}) {
        CAPTURE(cleared);
        CAPTURE(told);
        const u32 window = static_cast<u32>(when);
        CAPTURE(window);
        EditedWorld w;
        const i64 start = w.now();
        const RoutineOverride ours = errand(start, start + (cleared ? 5 * k_hour : i64{1'000'000}),
                                            ResidentState::AtHome, PlaceRole::Leisure);
        REQUIRE(w.rig.npc.set_override(w.held, ours) == OverrideResult::Set);
        REQUIRE(w.rig.npc.set_override(w.record, ours) == OverrideResult::Set);
        if (told) {
          CHECK(w.flush() > 0);
          REQUIRE(w.written(w.held) == ours);
          REQUIRE(w.written(w.record) == ours);
        }
        w.rig.run(1);  // the brief one is over
        if (cleared) {
          REQUIRE(w.rig.npc.clear_override(w.held) == OverrideResult::Cleared);
          REQUIRE(w.rig.npc.clear_override(w.record) == OverrideResult::Cleared);
        }
        REQUIRE(w.rig.npc.overrides() == (cleared ? 0u : 1u));  // the record's, over and unvisited
        const i64 now = w.now();
        const RoutineOverride authored =
            errand(now, now + 5 * k_hour, ResidentState::Leisure, PlaceRole::Leisure);
        const RoutineOverride over =
            errand(start, now, ResidentState::Leisure, PlaceRole::Leisure);

        if (when == When::BeforeThePass) w.author(authored);
        w.pass();
        if (when == When::BeforeTheFlush) w.author(authored);
        if (when == When::OverByTheFlush) w.author(over);
        w.flush();
        // The flush leaves the author's in the record and reads nothing into the world.
        if (when == When::BeforeTheFlush) CHECK(w.rig.npc.override_of(w.held) == RoutineOverride{});
        if (when == When::AfterTheFlush) w.author(authored);

        if (when == When::Never || when == When::OverByTheFlush) {
          CHECK(w.written(w.held) == RoutineOverride{});
          // The end of a record's is nobody's to notice: one the document was told of has nothing
          // left to say, and what the record holds stays in it, over, and counts for nothing.
          const RoutineOverride& left = when == When::Never ? ours : over;
          CHECK(w.written(w.record) == (told && !cleared ? left : RoutineOverride{}));
          CHECK(w.rig.npc.overrides() == 0);
          continue;
        }
        CHECK(w.written(w.held) == authored);
        CHECK(w.written(w.record) == authored);

        // The world follows it from its next pass on, and has nothing to say against it.
        w.pass();
        REQUIRE(w.rig.driver.holds(w.held));
        REQUIRE_FALSE(w.rig.driver.holds(w.record));
        CHECK(w.rig.npc.override_of(w.held) == authored);
        CHECK(w.rig.npc.override_of(w.record) == authored);
        check_override(w.rig, w.held, authored, now);
        w.flush();
        CHECK(w.written(w.held) == authored);
        CHECK(w.written(w.record) == authored);
        CHECK(w.rig.npc.overrides() == 2);
      }
    }
  }
}

TEST_CASE("npc: an end the document refused is not said over an author's override either") {
  // Said again whole after a refusal, held or not, unless the record has been given another since.
  EditedWorld w;
  const i64 start = w.now();
  const RoutineOverride ours =
      errand(start, start + 5 * k_hour, ResidentState::AtHome, PlaceRole::Leisure);
  REQUIRE(w.rig.npc.set_override(w.held, ours) == OverrideResult::Set);
  REQUIRE(w.rig.npc.set_override(w.record, ours) == OverrideResult::Set);
  CHECK(w.flush() > 0);
  w.rig.run(1);
  REQUIRE(w.rig.npc.clear_override(w.held) == OverrideResult::Cleared);
  REQUIRE(w.rig.npc.clear_override(w.record) == OverrideResult::Cleared);
  w.sink.refuse = true;
  CHECK(w.flush() == 0);
  REQUIRE(w.rig.driver.stats().writeback_refused == 1);
  REQUIRE(w.written(w.held) == ours);
  REQUIRE(w.written(w.record) == ours);

  const i64 now = w.now();
  const RoutineOverride authored =
      errand(now, now + 3 * k_hour, ResidentState::Leisure, PlaceRole::Leisure);
  w.author(authored);
  w.sink.refuse = false;
  w.flush();
  CHECK(w.rig.driver.stats().writeback_refused == 1);
  CHECK(w.written(w.held) == authored);
  CHECK(w.written(w.record) == authored);
  w.pass();
  CHECK(w.rig.npc.override_of(w.held) == authored);
  CHECK(w.rig.npc.override_of(w.record) == authored);
}

TEST_CASE("npc: an author's override in a flush the document refused outranks the end after it") {
  // The author writes first and the refusal comes after: the flush that looked at the author's
  // override wrote nothing, so the end is still to be said when the world reads the record. The
  // look is no read: the pass has to find the author's new, or the next flush writes the end.
  EditedWorld w;
  const i64 start = w.now();
  const RoutineOverride ours =
      errand(start, start + 5 * k_hour, ResidentState::AtHome, PlaceRole::Leisure);
  REQUIRE(w.rig.npc.set_override(w.held, ours) == OverrideResult::Set);
  REQUIRE(w.rig.npc.set_override(w.record, ours) == OverrideResult::Set);
  CHECK(w.flush() > 0);
  REQUIRE(w.written(w.held) == ours);
  REQUIRE(w.written(w.record) == ours);
  w.rig.run(1);
  REQUIRE(w.rig.npc.clear_override(w.held) == OverrideResult::Cleared);
  REQUIRE(w.rig.npc.clear_override(w.record) == OverrideResult::Cleared);

  const i64 now = w.now();
  const RoutineOverride authored =
      errand(now, now + 3 * k_hour, ResidentState::Leisure, PlaceRole::Leisure);
  w.author(authored);
  // The overrides' rows are left, but the held resident is back on its routine: its state's rows
  // make a transaction, which the sink refuses.
  w.sink.refuse = true;
  CHECK(w.flush() == 0);
  REQUIRE(w.rig.driver.stats().writeback_refused == 1);
  REQUIRE(w.written(w.held) == authored);
  REQUIRE(w.written(w.record) == authored);

  w.pass();
  w.sink.refuse = false;
  CHECK(w.flush() > 0);  // the held resident's state under the author's override
  CHECK(w.rig.driver.stats().writeback_refused == 1);
  for (const Id128& id : {w.held, w.record}) {
    CHECK(w.written(id) == authored);
    CHECK(w.rig.npc.override_of(id) == authored);
  }
}

TEST_CASE("npc: an override set over an author's the world has not read is written whole") {
  // The world's outranks the document's until it is written. The entity store compares a held
  // resident's with the record as last read, which had none, so of an override at home it would
  // report the two times alone, and leave them beside the author's state and place.
  EditedWorld w;
  w.rig.run(1);
  const i64 now = w.now();
  w.author(errand(now, now + 5 * k_hour, ResidentState::Leisure, PlaceRole::Leisure));
  const RoutineOverride ours =
      errand(now, now + 2 * k_hour, ResidentState::AtHome, PlaceRole::Home);
  REQUIRE(w.rig.npc.set_override(w.held, ours) == OverrideResult::Set);
  REQUIRE(w.rig.npc.set_override(w.record, ours) == OverrideResult::Set);
  CHECK(w.flush() > 0);
  CHECK(w.written(w.held) == ours);
  CHECK(w.written(w.record) == ours);
}

TEST_CASE("npc: an override sends a resident nothing holds into a live tile, and away again") {
  // A day worker at work in a tile nobody simulates, called home for an hour: the schedule index
  // has it in the live tile at the next settle, and gone from it when the hour is over.
  const u32 n = 150;
  doc::Document d = make_document(small_world(n, k_morning));
  Rig rig(k_morning);
  rig.driver.add_tile_source(rig.npc.tile_source());
  rig.driver.add_writeback_source(rig.npc.writeback_source());
  rig.npc.refresh_places(d);
  Id128 who;
  Reading places;
  for (u32 i = 0; i < n && who.is_null(); ++i) {
    const Id128 id = resident_id(k_seed, i);
    const Reading r = read_resident(d, rig.npc.places(), id);
    if (r.routine != Routine::DayWorker || !r.tiled[0] || !r.tiled[1]) continue;
    if (r.tiles[0] == r.tiles[1]) continue;
    // At work from 11:00 to 12:30 of the first day.
    const Variation v = draw_variation(r.routine, k_seed, id);
    const RoutinePoint p = routine_at(v, 11 * k_hour);
    if (p.state != ResidentState::Working || p.end_us < 11 * k_hour + 90 * k_us_per_minute) {
      continue;
    }
    who = id;
    places = r;
  }
  REQUIRE_FALSE(who.is_null());
  DocumentSink sink{&d};
  rig.driver.set_writeback_sink(sim::WriteBackSink{&sink, &DocumentSink::commit});
  rig.driver.set_writeback_every(60);
  rig.driver.install_writeback();
  for (const doc::TileCoord& t : occupied(d)) {
    if (!(t == places.tiles[1])) rig.driver.materialize(d, sim::MaterializeScope::of_tile(t));
  }
  run_settled(rig, d, 5 * 3600);
  REQUIRE_FALSE(rig.driver.holds(who));

  const i64 now = rig.scheduler.game_time().us;
  const RoutineOverride home = errand(now, now + k_hour, ResidentState::AtHome, PlaceRole::Home);
  REQUIRE(rig.npc.set_override(who, home) == OverrideResult::Set);
  settle(rig, d);
  REQUIRE(rig.driver.holds(who));
  check_override(rig, who, home, now);
  Vector<Id128> filed;
  rig.driver.held(sim::MaterializeScope::of_tile(places.tiles[0]), filed);
  CHECK(std::find(filed.begin(), filed.end(), who) != filed.end());

  // Its entity was made from a record that had not heard of the override; the flush tells it.
  run_settled(rig, d, 60);
  CHECK(rig.driver.holds(who));
  CHECK(integer(d, who, "override_until") == home.until_us);
  // The hour over: back at work, and let go with the write-back that moves its record there.
  run_settled(rig, d, 3600 + 60);
  CHECK_FALSE(rig.driver.holds(who));
  CHECK(integer(d, who, "override_until") == 0);
  CHECK(rig.npc.overrides() == 0);
}

TEST_CASE("npc: overrides are in the document at a flush, and a world loaded amid them goes on") {
  // Residents held and not, sent somewhere at one tick; the document the run leaves an hour later
  // brings the same residents in, in the same state, and both worlds are the same six hours on.
  const u32 n = 150;
  doc::Document d = make_document(small_world(n, k_morning));
  Vector<doc::TileCoord> live;
  for (const doc::TileCoord& t : occupied(d)) {
    if (t.x < 2) live.push_back(t);
  }
  DocumentSink sink{&d};
  Rig running(k_morning);
  running.driver.add_tile_source(running.npc.tile_source());
  running.driver.add_writeback_source(running.npc.writeback_source());
  running.npc.refresh_places(d);
  running.driver.set_writeback_sink(sim::WriteBackSink{&sink, &DocumentSink::commit});
  running.driver.set_writeback_every(60);
  running.driver.install_writeback();
  for (const doc::TileCoord& t : live)
    running.driver.materialize(d, sim::MaterializeScope::of_tile(t));
  run_settled(running, d, 4 * 3600);

  const i64 now = running.scheduler.game_time().us;
  u32 away = 0;
  Id128 record;  // one nothing holds, before and after
  for (u32 i = 0; i < n; i += 3) {
    const Id128 id = resident_id(k_seed, i);
    const bool held = running.driver.holds(id);
    const RoutineOverride o =
        errand(now + i64{i} * k_us_per_minute, now + i64{i + 200u} * k_us_per_minute,
               i % 2 == 0 ? ResidentState::AtHome : ResidentState::Leisure,
               i % 2 == 0 ? PlaceRole::Home : PlaceRole::Leisure);
    REQUIRE(running.npc.set_override(id, o) == OverrideResult::Set);
    away += held ? 0u : 1u;
  }
  CHECK(away > 5);
  run_settled(running, d, 3600);
  running.driver.flush_writeback(running.scheduler.tick(), running.scheduler.game_time());
  settle(running, d);
  for (u32 i = 0; i < n; i += 3) {
    const Id128 id = resident_id(k_seed, i);
    CAPTURE(i);
    CHECK(integer(d, id, "override_from") == now + i64{i} * k_us_per_minute);
    CHECK(integer(d, id, "override_until") == now + i64{i + 200u} * k_us_per_minute);
    if (record.is_null() && !running.driver.holds(id)) record = id;
  }
  CHECK_FALSE(record.is_null());

  // The loaded world has a document of its own from here, as a load opens a copy.
  // Read through the const accessor: the mutable one would mark the running world's index stale.
  const doc::Document& left = d;
  doc::Document copy;
  for (u32 l = 0; l < left.layer_count(); ++l) {
    doc::Layer layer = left.layer(l);
    copy.add_layer(std::move(layer));
  }
  copy.set_edit_layer(static_cast<u32>(copy.find_layer("residents")));
  copy.rebuild_index();
  DocumentSink copy_sink{&copy};
  Rig loaded(running.scheduler.game_time().us);
  loaded.driver.add_tile_source(loaded.npc.tile_source());
  loaded.driver.add_writeback_source(loaded.npc.writeback_source());
  loaded.npc.refresh_places(copy);
  loaded.driver.set_writeback_sink(sim::WriteBackSink{&copy_sink, &DocumentSink::commit});
  for (u32 i = live.size(); i-- > 0;)
    loaded.driver.materialize(copy, sim::MaterializeScope::of_tile(live[i]));

  auto agree = [&]() {
    const Vector<Id128> held = held_residents(running, n);
    CHECK(held.size() > 10);
    CHECK(held_residents(loaded, n) == held);
    CHECK(loaded.npc.watching() == running.npc.watching());
    for (const Id128& id : held) {
      CAPTURE(id.lo);
      CHECK(same(snapshot(running, id), snapshot(loaded, id)));
    }
    for (u32 i = 0; i < n; ++i) {
      CAPTURE(i);
      CHECK(running.npc.override_of(resident_id(k_seed, i)) ==
            loaded.npc.override_of(resident_id(k_seed, i)));
    }
  };
  agree();
  // On together, each writing its own document at the same instants: the running world's cadence
  // counts ticks, which the loaded one numbers from its own start, so both are flushed here.
  running.driver.set_writeback_every(0);
  for (u32 hour = 0; hour < 6; ++hour) {
    run_settled(running, d, 3600);
    run_settled(loaded, copy, 3600);
    running.driver.flush_writeback(running.scheduler.tick(), running.scheduler.game_time());
    loaded.driver.flush_writeback(loaded.scheduler.tick(), loaded.scheduler.game_time());
    settle(running, d);
    settle(loaded, copy);
    CAPTURE(hour);
    agree();
  }
}

TEST_CASE("npc: an author's edit of what the routine writes stands until the world reads it") {
  // Roadmap S142, for the properties the routine owns: the edit is the document's until the next
  // read, at which the routine decides again.
  EditedWorld w;
  const i64 now = w.now();
  ResidentView view;
  REQUIRE(w.rig.npc.find(w.held, view));
  // Kept where it is, so that its record stays in a live tile.
  const RoutineOverride ours =
      errand(now, now + 5 * k_hour, ResidentState::AtHome, view.point.place);
  REQUIRE(w.rig.npc.set_override(w.held, ours) == OverrideResult::Set);
  REQUIRE(w.rig.npc.find(w.held, view));
  const i64 authored = now + 7 * k_hour + 1;
  REQUIRE(view.point.end_us != integer(w.d, w.held, "next_event"));  // the world has one to write
  REQUIRE(view.point.end_us != authored);
  REQUIRE(w.d.apply(doc::cmd_set(w.held, "next_event", JsonValue(authored)), nullptr, nullptr));
  CHECK(w.flush() > 0);
  CHECK(integer(w.d, w.held, "next_event") == authored);
  CHECK(w.written(w.held) == ours);  // the rest of what the world had to say

  w.pass();
  w.flush();
  REQUIRE(w.rig.driver.holds(w.held));
  REQUIRE(w.rig.npc.find(w.held, view));
  CHECK(view.point.end_us != authored);
  CHECK(integer(w.d, w.held, "next_event") == view.point.end_us);
}

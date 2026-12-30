// The tier pass over materialized records (domain/ecs/record_tiers.h, roadmap S9), two rows.
//
// `steady` is one tick over a world whose members and observer have not moved: the pass reads every
// transform, scores every member and changes nothing. That is what a host pays every `every` ticks
// for making one. What is timed is a scheduler's whole step with this one system in it.
//
// `arrival` is one record come into the middle of the rows and merged: half the rows move up by
// one. The departure that makes room for the next is not timed.
//
// The entities are made directly, not from a document: what is measured is the pass, and the row
// is handed to the hook as the driver would hand it, with the kind of a type nobody left out. All
// of them are in one flecs table.
#include <core/base/assert.h>
#include <core/ids/id128.h>
#include <core/schema/materialize.h>
#include <domain/ecs/identity.h>
#include <domain/ecs/record_tiers.h>
#include <domain/ecs/sim_world.h>
#include <domain/sim/scheduler.h>
#include <foundation/bench/bench.h>

#include <schemas/world.h>
#include <span>

using namespace engine;

namespace {

// A thousand in a smoke run, as this module's other rows.
u32 size_of(const bench::State& state) {
  return bench::smoke_mode() ? 1000u : static_cast<u32>(state.arg());
}

ecs::RecordTiersConfig bench_config(u32 records) {
  ecs::RecordTiersConfig config;
  config.every = 1;
  config.params.max_demotions = records;  // the first pass settles every member
  return config;
}

struct TierWorld {
  ecs::SimWorld store;
  sim::SimScheduler scheduler;
  ecs::RecordTiers tiers;

  explicit TierWorld(u32 records) : tiers(store.world(), bench_config(records)) {
    tiers.install(scheduler);
    // Even ids, so an odd one falls between two rows.
    for (u32 n = 0; n < records; ++n)
      make(2u * (n + 1u), n);
  }
  // Eight metres apart, 400 a row: 100,000 are 3.2 km by 2 km, every tier of the default bands.
  sim::EntityRecord make(u64 id, u32 place) {
    sim::EntityRecord record;
    record.kind = schema::stable_type_id("engine.world.Node");
    record.entity = Id128::from_parts(0x7135, id);
    const flecs::entity entity = ecs::create_entity(store.world(), record.entity);
    world::Transform transform;
    transform.position = WorldPos{8.0 * (place % 400u), 0.0, 8.0 * (place / 400u)};
    entity.set<world::Transform>(transform);
    (void)scheduler.materialize(record, 0);
    return record;
  }
};

}  // namespace

ENGINE_BENCH_ARGS(record_tiers_steady, "ecs.record_tiers.steady", 100000) {
  const u32 records = size_of(state);
  TierWorld world(records);
  ENGINE_VERIFY(world.tiers.members() == records,
                "record_tiers bench: a record was not taken as a member");
  sim::ObserverSet observers;
  observers.add(WorldPos{1600.0, 0.0, 1000.0}, 1.0f);
  world.tiers.set_observers(&observers);
  world.scheduler.step();
  while (state.keep_running())
    world.scheduler.step();
  bench::keep(world.tiers.stats().evaluated);
  state.set_items(records);
}

ENGINE_BENCH_ARGS(record_tiers_arrival, "ecs.record_tiers.arrival", 100000) {
  const u32 records = size_of(state);
  TierWorld world(records);
  ENGINE_VERIFY(world.tiers.members() == records,
                "record_tiers bench: a record was not taken as a member");
  // Half the rows are under this id, which is odd whatever the argument, so no row holds it. Once
  // in and out before the clock, so no list grows on it.
  const sim::EntityRecord visitor = world.make(2u * (records / 2u) + 1u, 0);
  const sim::EntityHandle entity = ecs::handle_for(world.store.world(), visitor.entity);
  bench::keep(world.tiers.members());
  world.scheduler.dematerialize(std::span<const sim::EntityHandle>(&entity, 1),
                                sim::LeaveReason::Unloaded);
  bench::keep(world.tiers.members());
  while (state.keep_running()) {
    (void)world.scheduler.materialize(visitor, 0);
    bench::keep(world.tiers.members());
    state.pause_timing();
    world.scheduler.dematerialize(std::span<const sim::EntityHandle>(&entity, 1),
                                  sim::LeaveReason::Unloaded);
    bench::keep(world.tiers.members());
    state.resume_timing();
  }
  state.set_items(1);
}

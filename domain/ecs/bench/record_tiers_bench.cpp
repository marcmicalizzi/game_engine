// The tier pass over materialized records (domain/ecs/record_tiers.h, roadmap S9): one pass over a
// world whose members and observer have not moved, so it reads every transform, scores every member
// and changes nothing. That is what a host pays every `every` ticks for making one.
//
// The entities are made directly, not from a document: what is measured is the pass, and the row
// is handed to the hook as the driver would hand it, with the kind of a type nobody left out.
#include <core/ids/id128.h>
#include <core/schema/materialize.h>
#include <domain/ecs/identity.h>
#include <domain/ecs/record_tiers.h>
#include <domain/ecs/sim_world.h>
#include <domain/sim/scheduler.h>
#include <foundation/bench/bench.h>

#include <schemas/world.h>

using namespace engine;

ENGINE_BENCH_ARGS(record_tiers_steady, "ecs.record_tiers.steady", 100000) {
  // A thousand in a smoke run, as this module's other rows.
  const u32 records = bench::smoke_mode() ? 1000u : static_cast<u32>(state.arg());
  ecs::SimWorld sim_world;
  sim::SimScheduler scheduler;
  ecs::RecordTiersConfig config;
  config.every = 1;
  config.params.max_demotions = records;  // the first pass settles every member
  ecs::RecordTiers tiers(sim_world.world(), config);
  tiers.install(scheduler);
  sim::EntityRecord record;
  record.kind = schema::stable_type_id("engine.world.Node");
  for (u32 n = 0; n < records; ++n) {
    record.entity = Id128::from_parts(0x7135, n + 1u);
    const flecs::entity entity = ecs::create_entity(sim_world.world(), record.entity);
    world::Transform transform;
    // Eight metres apart, 3.2 km by 2 km: every tier of the default bands is in it.
    transform.position = WorldPos{8.0 * (n % 400u), 0.0, 8.0 * (n / 400u)};
    entity.set<world::Transform>(transform);
    (void)scheduler.materialize(record, 0);
  }
  sim::ObserverSet observers;
  observers.add(WorldPos{1600.0, 0.0, 1000.0}, 1.0f);
  tiers.set_observers(&observers);
  scheduler.step();
  while (state.keep_running())
    scheduler.step();
  bench::keep(tiers.stats().evaluated);
  state.set_items(records);
}

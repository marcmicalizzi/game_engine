#pragma once

// The residents' bench fixture (docs/experiments/e38-scheduled-npcs.md, "Setup"): the generated
// world of `n` residents and their places, and the runtime world over it. One definition for every
// file of this bench, so a row with the store (npc_store_bench.cpp) and the row without it
// (npc_bench.cpp) are held to the same workload by the compiler rather than by a copy.
#include <domain/doc/document.h>
#include <domain/ecs/materialize.h>
#include <domain/ecs/scheduled_tick.h>
#include <domain/ecs/sim_world.h>
#include <domain/sim/materialize.h>
#include <foundation/bench/bench.h>
#include <systems/npc/generator.h>
#include <systems/npc/npc.h>
#include <systems/npc/routine.h>

#include <memory>

namespace engine::npc::bench_fixture {

inline constexpr i64 k_morning = 7 * 60 * k_us_per_minute;

// 10^5 residents over a kilometre square: about one a 10 m², clustered at their places.
inline GeneratorParams bench_world(u32 residents) {
  GeneratorParams p;
  p.seed = 1;
  p.residents = residents;
  const f64 half = residents >= 100'000 ? 512.0 : residents >= 10'000 ? 160.0 : 52.0;
  p.min_x = -half;
  p.min_z = -half;
  p.max_x = half;
  p.max_z = half;
  p.time_us = k_morning;
  return p;
}

// The row's population, or a thousand in the CTest smoke run, which proves a row runs and is not a
// measurement: a debug build takes a minute and a half over the full populations.
inline u32 population(const bench::State& state) {
  const u32 n = static_cast<u32>(state.arg());
  return bench::smoke_mode() && n > 1000 ? 1000u : n;
}

struct World {
  ecs::SimWorld sim;
  sim::SimScheduler scheduler;
  ecs::RecordMaterializer records;
  NpcSystem npc;
  sim::Materializer driver;
  std::unique_ptr<ecs::ScheduledTick> tick;
  doc::Document document;

  static sim::SimSchedulerConfig scheduler_config() {
    sim::SimSchedulerConfig c;
    c.epoch = GameTime{k_morning};
    return c;
  }
  static NpcConfig npc_config() {
    NpcConfig c = config_from_tunables();
    c.world_seed = 1;
    return c;
  }
  explicit World(u32 residents)
      : scheduler(scheduler_config()), records(sim.world()), npc(npc_config()), driver(scheduler) {
    npc.install(sim, scheduler);
    scheduler.add_hooks(records.hooks());
    scheduler.add_hooks(npc.hooks());
    driver.set_target(records.target());
    tick = std::make_unique<ecs::ScheduledTick>(sim, scheduler);
    document.add_layer("base", doc::LayerRole::Base);
    document.set_edit_layer(document.add_layer(generate_layer(bench_world(residents))));
    document.rebuild_index();
    npc.places().refresh(document);
  }
  ~World() {
    driver.dematerialize_all();
    tick.reset();
  }
};

}  // namespace engine::npc::bench_fixture

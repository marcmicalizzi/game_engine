// Micro-benchmarks for the bodies capability (docs/plan/11-performance-principles.md §11.8): one
// tick of the engine's scheduler over a population of boxes, each on a patch of one wide static
// slab, all of them asleep, and all of them falling. The first is what a settled world costs, and
// it is meant to be the backend's empty step and one comparison; the second pays a transform read
// back and written for every body.
#include <core/base/assert.h>
#include <core/ids/id128.h>
#include <domain/ecs/identity.h>
#include <domain/ecs/scheduled_tick.h>
#include <domain/ecs/sim_world.h>
#include <domain/physics/physics.h>
#include <domain/sim/scheduler.h>
#include <foundation/bench/bench.h>
#include <systems/bodies/bodies.h>

using namespace engine;

namespace {

// The slab at id 1 and `count` half-metre boxes in a square grid, 2 m apart, `height` over it.
void populate(ecs::SimWorld& world, bodies::BodySystem& system, u32 count, f64 height) {
  const sim::MaterializationHooks hooks = system.hooks();
  const auto add = [&](u64 n, const world::Transform& transform, const bodies::Body& body) {
    const Id128 id = Id128::from_parts(0xB, n);
    const flecs::entity e = ecs::create_entity(world.world(), id);
    e.set<world::Transform>(transform);
    e.set<bodies::Body>(body);
    sim::EntityRecord record;
    record.entity = id;
    hooks.materialize(hooks.context, record, 0);
  };
  bodies::Body slab;
  slab.half_extent = Vec3{200.0f, 0.5f, 200.0f};
  slab.motion = bodies::BodyMotion::Static;
  world::Transform at;
  at.position = WorldPos{0.0, -0.5, 0.0};
  add(1, at, slab);

  bodies::Body box;
  box.half_extent = Vec3{0.25f, 0.25f, 0.25f};
  u32 side = 1;
  while (side * side < count)
    ++side;
  for (u32 i = 0; i < count; ++i) {
    const f64 x = (static_cast<f64>(i % side) - static_cast<f64>(side) * 0.5) * 2.0;
    const f64 z = (static_cast<f64>(i / side) - static_cast<f64>(side) * 0.5) * 2.0;
    at.position = WorldPos{x, height, z};
    add(static_cast<u64>(i) + 2u, at, box);
  }
}

}  // namespace

ENGINE_BENCH_ARGS(bodies_tick_resting, "bodies.tick_resting", 100, 1000, 10000) {
  const u32 count = static_cast<u32>(state.arg());
  physics::World phys;
  physics::WorldOptions options;
  options.max_bodies = 16384;
  const physics::Status status = phys.init(options);
  ENGINE_VERIFY(status == physics::Status::Ok, "bodies bench: no physics world");
  ecs::SimWorld world;
  sim::SimScheduler scheduler;
  bodies::BodySystem system;
  system.install(world, scheduler, phys);
  populate(world, system, count, 0.25);
  ecs::ScheduledTick tick(world, scheduler);
  // Long enough for every box to settle and fall asleep; a smoke run measures nothing, so it does
  // not wait for them.
  const u32 settle_ticks = bench::smoke_mode() ? 1 : 180;
  for (u32 i = 0; i < settle_ticks; ++i)
    tick.step();
  while (state.keep_running()) {
    tick.step();
    bench::keep(system.stats().read);
  }
  state.set_items(count);
}

ENGINE_BENCH_ARGS(bodies_tick_falling, "bodies.tick_falling", 100, 1000, 10000) {
  const u32 count = static_cast<u32>(state.arg());
  physics::World phys;
  physics::WorldOptions options;
  options.max_bodies = 16384;
  // Strong enough that none of them is taken for asleep, and weak enough that none lands: the
  // default damping of 0.05 a second holds them to 20 m/s, 300,000 ticks for the 100 km below.
  options.gravity = Vec3{0.0f, -1.0f, 0.0f};
  const physics::Status status = phys.init(options);
  ENGINE_VERIFY(status == physics::Status::Ok, "bodies bench: no physics world");
  ecs::SimWorld world;
  sim::SimScheduler scheduler;
  bodies::BodySystem system;
  system.install(world, scheduler, phys);
  populate(world, system, count, 100000.0);
  ecs::ScheduledTick tick(world, scheduler);
  while (state.keep_running()) {
    tick.step();
    bench::keep(system.stats().read);
  }
  state.set_items(count);
}

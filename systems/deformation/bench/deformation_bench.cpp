// Micro-benchmarks for the deformation capability (docs/plan/11-performance-principles.md §11.8):
// a tick with eight default cages made from entities, beside a step of a bare physics world with
// the same eight made by hand; and a tick with one, at one worker and at eight. The first pair is
// what the engine's tick adds to the backend's step: the scheduler, `bodies` with nothing of its
// own to do, and one report. The second is the case where the wider pool has been the slower one
// (docs/experiments/e19-lattice-cage.md).
//
// The cages rest on a slab and are never allowed to sleep, so every tick solves all of them. A step
// is one sub-step in both arms: that is what a scheduled world takes (`bodies.step`).
#include <core/base/assert.h>
#include <core/ids/id128.h>
#include <core/jobs/job_system.h>
#include <core/math/world.h>
#include <domain/ecs/identity.h>
#include <domain/ecs/scheduled_tick.h>
#include <domain/ecs/sim_world.h>
#include <domain/physics/physics.h>
#include <domain/sim/scheduler.h>
#include <foundation/bench/bench.h>
#include <systems/bodies/bodies.h>
#include <systems/deformation/deformation.h>

#include <span>

using namespace engine;

namespace {

// ADR-0029's default cage: 216 particles, six a side, eight iterations.
constexpr u32 k_side = 6;
constexpr f32 k_spacing_m = 0.06f;
constexpr u32 k_cages = 8;

physics::LatticeVolume lattice() {
  return physics::build_lattice_volume(k_side, k_spacing_m, 1.0e-4f,
                                       physics::volume_compliance_for(0.9f, k_spacing_m));
}

// Views `volume`, which must outlive the description.
physics::SoftBodyDesc describe(const physics::LatticeVolume& volume) {
  physics::SoftBodyDesc desc;
  desc.vertices = std::span<const Vec3>(volume.vertices);
  desc.inverse_masses = std::span<const f32>(volume.inverse_masses);
  desc.edges = std::span<const physics::SoftEdge>(volume.edges);
  desc.volumes = std::span<const physics::SoftVolumeConstraint>(volume.volumes);
  desc.faces = std::span<const u32>(volume.faces);
  desc.iterations = physics::k_cage_iterations_default;
  desc.allow_sleeping = false;
  return desc;
}

// In a row, a metre apart, just over the slab.
WorldPos place_of(u32 index) { return WorldPos{static_cast<f64>(index), 0.2, 0.0}; }

void init_world(physics::World& phys, jobs::JobSystem& job_system, u32 workers) {
  physics::WorldOptions options;
  options.max_bodies = 256;
  options.max_body_pairs = 4096;
  options.max_contact_constraints = 4096;
  options.job_system = &job_system;
  options.worker_count = workers;
  ENGINE_VERIFY(phys.init(options) == physics::Status::Ok, "deformation bench: no physics world");
  physics::ShapeId shape;
  ENGINE_VERIFY(phys.create_box(Vec3{40.0f, 0.5f, 40.0f}, shape) == physics::Status::Ok,
                "deformation bench: no slab shape");
  physics::BodyDesc slab;
  slab.shape = shape;
  slab.transform.position = WorldPos{0.0, -0.5, 0.0};
  slab.motion = physics::MotionType::Static;
  slab.layer = physics::Layer::Static;
  physics::BodyId body;
  ENGINE_VERIFY(phys.create_body(slab, body) == physics::Status::Ok, "deformation bench: no slab");
}

// Ticks before the loop, so what is measured is cages at rest and not a fall. A smoke run measures
// nothing and does not wait.
u32 settle_ticks() { return bench::smoke_mode() ? 1u : 180u; }

void tick_through_component(bench::State& state, u32 cages, u32 workers) {
  jobs::JobSystemConfig config;
  config.performance_workers = workers;
  jobs::JobSystem job_system(config);
  physics::World phys;
  init_world(phys, job_system, workers);
  ecs::SimWorld world;
  sim::SimScheduler scheduler;
  bodies::BodySystem stepper;
  deformation::DeformationSystem system;
  stepper.install(world, scheduler, phys);
  system.install(world, scheduler, phys);

  const Id128 volume_id = Id128::from_parts(0xCA6E, 1);
  const physics::LatticeVolume volume = lattice();
  const deformation::Refusal refusal = system.add_volume(volume_id, describe(volume));
  ENGINE_VERIFY(refusal == deformation::Refusal::None, "deformation bench: the volume is refused");
  const sim::MaterializationHooks hooks = system.hooks();
  for (u32 i = 0; i < cages; ++i) {
    const Id128 id = Id128::from_parts(0xDEF0, static_cast<u64>(i) + 1u);
    const flecs::entity e = ecs::create_entity(world.world(), id);
    world::Transform transform;
    transform.position = place_of(i);
    e.set<world::Transform>(transform);
    deformation::DeformableVolume params;
    params.volume = volume_id;
    e.set<deformation::DeformableVolume>(params);
    sim::EntityRecord record;
    record.entity = id;
    hooks.materialize(hooks.context, record, 0);
  }
  ENGINE_VERIFY(phys.soft_body_count() == cages, "deformation bench: a cage is missing");

  ecs::ScheduledTick tick(world, scheduler);
  for (u32 i = 0; i < settle_ticks(); ++i)
    tick.step();
  while (state.keep_running()) {
    tick.step();
    bench::keep(system.report().ticks);
  }
  state.set_items(cages);
}

}  // namespace

// Eight cages through the component; the argument is the worker count.
ENGINE_BENCH_ARGS(deformation_tick_eight, "deformation.tick_eight", 1, 8) {
  tick_through_component(state, k_cages, static_cast<u32>(state.arg()));
}

// The same eight in a physics world with nothing over it.
ENGINE_BENCH_ARGS(deformation_bare_eight, "deformation.bare_eight", 1, 8) {
  const u32 workers = static_cast<u32>(state.arg());
  jobs::JobSystemConfig config;
  config.performance_workers = workers;
  jobs::JobSystem job_system(config);
  physics::World phys;
  init_world(phys, job_system, workers);
  const physics::LatticeVolume volume = lattice();
  physics::SoftBodyDesc desc = describe(volume);
  for (u32 i = 0; i < k_cages; ++i) {
    desc.transform.position = place_of(i);
    physics::SoftBodyId cage;
    const physics::Status status = phys.create_soft_body(desc, cage);
    ENGINE_VERIFY(status == physics::Status::Ok, "deformation bench: a cage is refused");
  }
  for (u32 i = 0; i < settle_ticks(); ++i)
    phys.step();
  while (state.keep_running()) {
    const physics::Status status = phys.step();
    bench::keep(status);
  }
  state.set_items(k_cages);
}

// One cage through the component; the argument is the worker count.
ENGINE_BENCH_ARGS(deformation_tick_one, "deformation.tick_one", 1, 8) {
  tick_through_component(state, 1, static_cast<u32>(state.arg()));
}

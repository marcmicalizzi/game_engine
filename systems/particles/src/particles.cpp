#include <core/log/log.h>
#include <domain/ecs/components.h>
#include <domain/ecs/identity.h>
#include <domain/ecs/systems.h>
#include <systems/particles/particles.h>

#include <schemas/particles_ecs.h>
#include <schemas/world_ecs.h>

namespace engine::particles {

ENGINE_LOG_CATEGORY_DEFINE(log_particles, "particles");

tunables::Bool particles_enabled{
    "particles.enabled", false,
    "Simulate the world's particle emitters. Off, an emitter costs its component and no pool is "
    "made (docs/subsystems/particles.md)."};
tunables::Int particles_capacity{
    "particles.capacity", 4096, 1, 1 << 20,
    "The most particles that fly at once, 220 bytes each on the host once an emitter throws. A "
    "change empties the pool. When births want more, the particle that has lived the largest share "
    "of its life goes first."};
tunables::Int particles_substeps{
    "particles.substeps", 1, 1, 16,
    "How many steps a particle's flight takes in one tick. A change empties the pool. One stops a "
    "30 um spark 15 % short of its range, four 6 %."};

void ParticleSystem::install(ecs::SimWorld& sim) {
  sim_ = &sim;
  flecs::world& world = sim.world();
  world::register_world_components(world);
  register_particles_components(world);

  desc_ = sim::SystemDesc{};
  desc_.name = "particles.tick";
  desc_.phase = k_phase;
  desc_.reads = ecs::mask_of<Emitter, world::Transform>(world);
  desc_.writes_resources = sim::resource_mask(k_resource_pool);
  desc_.tiers = 0x0Fu;  // every tier: see the header
  desc_.determinism = sim::Determinism::Derived;
  desc_.context = this;
  ecs::register_system(sim, desc_, [this](flecs::world& w, flecs::entity phase) {
    // One thread: the pool is one, and the births are put in order by id whatever order the tables
    // give the emitters in.
    return w.system<const Emitter, const world::Transform>("particles.tick")
        .kind(phase)
        .run([this](flecs::iter& it) {
          const flecs::world world_ref = it.world();
          const u64 now = world_ref.get<SimTick>().value;
          // A flight is stepped by the pipeline's tick. An emitter's `start` is a time of the game
          // clock, whose tick is whole microseconds (and more of them in time-lapse): read by the
          // pipeline's, it would be a tick out in seven minutes at 60 Hz.
          const f64 seconds = static_cast<f64>(it.delta_time());
          const f64 clock = static_cast<f64>(sim_->game_clock().us_per_tick()) * 1e-6;
          const bool enabled = particles_enabled.get();
          emitters_.clear();
          while (it.next()) {
            if (!enabled) continue;
            auto emitters = it.field<const Emitter>(0);
            auto transforms = it.field<const world::Transform>(1);
            for (const auto row : it) {
              const world::Transform& at = transforms[row];
              emitters_.push_back(emitter_desc(ecs::id_of(it.entity(row)), at.position,
                                               at.orientation, emitters[row], seconds, clock));
            }
          }
          if (enabled) {
            tick(now, seconds);
          } else if (ledger_.configured()) {
            ledger_.release();
            field_.release();
            emitters_ = Vector<EmitterDesc>{};
          }
        });
  });
  ENGINE_LOG_INFO(log_particles, "capability installed");
}

void ParticleSystem::tick(u64 now, f64 tick_seconds) {
  // With no emitter and nothing in the air there is nothing to walk the pool for. One tick runs
  // after the last particle's, so the account left standing is of nothing. The pool itself is kept:
  // a footfall's puff is an emitter that comes and goes, and its pool should not. The tick that
  // next has an emitter does not follow the ledger's last, so it starts the empty pool again.
  const LedgerStats& last = ledger_.stats();
  if (emitters_.empty() && last.alive == 0 && last.retired == 0 && last.emitters_refused == 0)
    return;
  const u32 capacity = static_cast<u32>(particles_capacity.get());
  const u32 substeps = static_cast<u32>(particles_substeps.get());
  const LedgerConfig& held = ledger_.config();
  if (held.capacity != capacity || held.substeps != substeps || held.tick_seconds != tick_seconds) {
    LedgerConfig config;
    config.capacity = capacity;
    config.substeps = substeps;
    config.tick_seconds = tick_seconds;
    std::string error;
    if (!ledger_.configure(config, &error)) {
      ENGINE_LOG_ERROR(log_particles, "no pool", log::field("why", error));
      return;
    }
    field_.configure(capacity);
  }
  const u32 refused_before = ledger_.stats().emitters_refused;
  ledger_.advance(now, {emitters_.data(), emitters_.size()});
  field_.tick(ledger_, wind_);
  // Said when the count changes and not on every tick an unfinished emitter stands there.
  if (ledger_.stats().emitters_refused != refused_before && ledger_.stats().emitters_refused != 0) {
    ENGINE_LOG_WARN(log_particles, "emitters refused",
                    log::field("count", ledger_.stats().emitters_refused),
                    log::field("why", ledger_.refusal()));
  }
}

}  // namespace engine::particles

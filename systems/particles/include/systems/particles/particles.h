#pragma once

// particles capability (ADR-0027; docs/plan/04-renderer.md §4.2; docs/subsystems/particles.md,
// roadmap R474): sparks and dust, simulated. An entity with a `world::Transform` and an `Emitter`
// throws particles that fly by a sphere's drag, gravity and the wind until their lives end; a fixed
// pool holds them and a stated rule says who goes when it is full.
//
// **It draws nothing yet.** The forward pass its sprites need is R46's and is not built, so this
// stage ends at the simulated state, and it is off (`particles.enabled`): on or off, a world with
// no emitter, and with it off a world with a thousand, holds no pool.
//
// ---- ADR-0027 decision 2, registration point by registration point ----------------------------
//
//   [x] capability graph  engine_capability_requires(particles ecs)
//   [x] schema types      systems/particles/schemas/particles.schema (Emitter, ParticleEmitter and
//                         its mapping); Transform is schemas/world.schema's
//   [x] scheduler entry   one sim::SystemDesc, registered with ecs::register_system
//   [ ] render passes     none yet: DeviceParticles (device_particles.h) records the card's half,
//                         and no host registers it
//   [ ] derived data      none
//   [ ] protocol methods  none; its records reach the world through materialization
//   [x] tunables          particles.enabled, particles.capacity, particles.substeps
//   [x] LOD policy        every tier's emitters throw; the budget is the policy (below)
//   [x] determinism       k_determinism = "derived"
//   [x] zero cost unused  no linked code (ENGINE_WITH_PARTICLES=OFF), no pool without an emitter
//   [x] docs, tests, size table, bench
//
// **LOD policy: the pool.** Every emitter that is an entity throws, and `particles.capacity` bounds
// what flies whatever they ask for. Choosing by distance needs an eye, and an eye may not decide
// what the simulation holds; a stage that draws thins by the picture instead.
//
// **Determinism: derived.** Nothing a game decides reads a particle, so none is hashed or saved;
// the bytes are a function of the emitters and the tick all the same, which is what lets a card
// keep them without ever being asked for them back.

#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/ecs/sim_world.h>
#include <domain/sim/scheduler.h>
#include <foundation/tunables/tunables.h>
#include <systems/particles/kernel.h>
#include <systems/particles/ledger.h>

#include <schemas/particles.h>
#include <schemas/world.h>

namespace engine::particles {

inline constexpr const char* k_determinism = "derived";
/// After whatever moves an emitter: a system in `Systems`, and physics.
inline constexpr sim::TickPhase k_phase = sim::TickPhase::PostPhysics;
inline constexpr const char* k_resource_pool = "particles.pool";

extern tunables::Bool particles_enabled;
extern tunables::Int particles_capacity;
extern tunables::Int particles_substeps;

class ParticleSystem {
 public:
  ParticleSystem() = default;
  ENGINE_NON_COPYABLE(ParticleSystem);

  /// Registers `world::Transform` and `Emitter` with the world, and the tick system with the
  /// engine's descriptor. Once per world, outside a tick. Allocates no pool.
  void install(ecs::SimWorld& sim);

  /// The wind every particle flies in, m/s: one vector, the host's to set between ticks. Still air
  /// until it does.
  void set_wind(Vec3 wind) noexcept { wind_ = wind; }

  /// Both hold nothing until an emitter ticks with the setting on, and nothing once it is off.
  const ParticleLedger& ledger() const noexcept { return ledger_; }
  const ParticleField& field() const noexcept { return field_; }
  const sim::SystemDesc& descriptor() const noexcept { return desc_; }

 private:
  void tick(u64 now, f64 tick_seconds);

  sim::SystemDesc desc_;
  ecs::SimWorld* sim_ = nullptr;  // for its game clock; whoever installs keeps it alive
  Vec3 wind_;
  Vector<EmitterDesc> emitters_;
  ParticleLedger ledger_;
  ParticleField field_;
};

}  // namespace engine::particles

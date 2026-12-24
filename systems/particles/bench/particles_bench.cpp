// Micro-benchmarks for the particles capability (docs/plan/11-performance-principles.md §11.8): the
// step over a pool that flies whole, and a ledger's tick at its budget. The emitter's numbers are
// chosen to fill a pool and claim nothing about a spark.
#include <core/ids/id128.h>
#include <foundation/bench/bench.h>
#include <systems/particles/ledger.h>

#include <span>

using namespace engine;

namespace {

particles::EmitterDesc emitter(u64 n, f64 rate_per_s, u32 burst) {
  particles::EmitterDesc e;
  e.id = Id128::from_parts(0xB4, n);
  e.rate_per_s = rate_per_s;
  e.burst = burst;
  e.speed_m_s = particles::Range{1.0, 4.0, 12.0};
  e.spread_rad = 0.5;
  e.diameter_m = particles::Range{1e-4, 3e-4, 1e-3};
  e.density_kg_m3 = 1000.0;
  e.life_s = particles::Range{0.5, 1.0, 2.0};
  e.thermal = particles::Thermal::Cooling;
  e.temperature_k = 1200.0;
  e.cooling_s = 0.5;
  return e;
}

particles::LedgerConfig pool_of(u32 capacity) {
  particles::LedgerConfig c;
  c.capacity = capacity;
  return c;
}

}  // namespace

ENGINE_BENCH_ARGS(particles_step, "particles.step", 4096, 32768, 262144) {
  const u32 count = static_cast<u32>(state.arg());
  particles::EmitterDesc burst = emitter(1, 0.0, count);
  burst.life_s = particles::Range{1e6, 1e6, 1e6};
  particles::ParticleLedger ledger;
  if (!ledger.configure(pool_of(count))) return;
  ledger.advance(0, std::span<const particles::EmitterDesc>(&burst, 1));
  particles::ParticleField field;
  field.configure(count);
  field.tick(ledger, Vec3{});
  Vector<particles::ParticleState> states;
  states.append(field.states());
  const particles::StepConstants constants =
      particles::ledger_constants(ledger, Vec3{2.0f, 0.0f, 0.0f});
  while (state.keep_running()) {
    particles::step_particles({states.data(), states.size()}, field.births(), constants);
    bench::keep(states[0].position.x);
  }
  state.set_items(count);
}

ENGINE_BENCH_ARGS(particles_ledger, "particles.ledger_full", 4096, 32768) {
  const u32 count = static_cast<u32>(state.arg());
  // Four emitters that between them ask for twice the pool.
  particles::EmitterDesc emitters[4];
  for (u64 i = 0; i < 4; ++i)
    emitters[i] = emitter(i + 1, 0.5 * static_cast<f64>(count), 0);
  particles::ParticleLedger ledger;
  if (!ledger.configure(pool_of(count))) return;
  u64 tick = 0;
  for (; tick < 180; ++tick)
    ledger.advance(tick, emitters);
  while (state.keep_running()) {
    ledger.advance(tick++, emitters);
    bench::keep(ledger.stats().evicted);
  }
  state.set_items(count);
}

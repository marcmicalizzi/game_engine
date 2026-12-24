#include <core/base/assert.h>
#include <systems/particles/kernel.h>

namespace engine::particles {

// Every line of the step has its twin in shaders/particle_step.slang, in the same order and with
// the same temporaries. Change one and change the other.

StepConstants step_constants(Vec3 wind, f32 air_k, f32 tick_seconds, u32 substeps,
                             u32 count) noexcept {
  StepConstants c;
  c.wind = Vec3{still(wind.x), still(wind.y), still(wind.z)};
  c.air_k = air_k;
  c.substeps = substeps == 0 ? 1u : substeps;
  c.seconds = tick_seconds / static_cast<f32>(c.substeps);
  c.count = count;
  return c;
}

void step_particle(ParticleState& state, const ParticleBirth& birth,
                   const StepConstants& constants) noexcept {
  if (state.age_ticks >= birth.life_ticks) return;
  const f32 dt = constants.seconds;
  const f32 air_y = still(constants.wind.y + birth.updraft_m_s);
  const f32 fall = dt * birth.fall_m_s2;
  f32 cooled = 1.0f;
  if (birth.cooling_per_s > 0.0f) {
    const f32 lost = dt * birth.cooling_per_s;
    const f32 whole = 1.0f + lost;
    cooled = rcp_fixed(whole);
  }
  for (u32 n = 0; n < constants.substeps; ++n) {
    // The velocity through the air, and the rate the air takes it up at.
    const f32 wx = still(state.velocity.x - constants.wind.x);
    const f32 wy = still(state.velocity.y - air_y);
    const f32 wz = still(state.velocity.z - constants.wind.z);
    const f32 xx = wx * wx;
    const f32 yy = wy * wy;
    const f32 zz = wz * wz;
    const f32 xy = xx + yy;
    const f32 squared = xy + zz;
    const f32 speed = sqrt_fixed(squared);
    const f32 root = sqrt_fixed(speed);
    const f32 scaled = birth.drag_root * root;
    const f32 drag = 1.0f + scaled;
    const f32 drag2 = drag * drag;
    const f32 rate = birth.follow_per_s * drag2;
    const f32 taken = dt * rate;
    const f32 whole = 1.0f + taken;
    // Never over 1 whatever the reciprocal rounded to: a step in still air may not gain speed.
    const f32 inverse = rcp_fixed(whole);
    const f32 kept = inverse > 1.0f ? 1.0f : inverse;
    const f32 pulled = wy - fall;
    const f32 nx = still(wx * kept);
    const f32 ny = still(pulled * kept);
    const f32 nz = still(wz * kept);
    state.velocity.x = constants.wind.x + nx;
    state.velocity.y = air_y + ny;
    state.velocity.z = constants.wind.z + nz;
    const f32 mx = dt * state.velocity.x;
    const f32 my = dt * state.velocity.y;
    const f32 mz = dt * state.velocity.z;
    state.position.x = state.position.x + mx;
    state.position.y = state.position.y + my;
    state.position.z = state.position.z + mz;
    if (birth.wander_m > 0.0f) {
      const u32 step = state.age_ticks * constants.substeps + n;
      const u32 h = hash32(birth.seed + step * 0x9e3779b9u);
      const f32 rx = birth.wander_m * signed_unit(hash32(h ^ 1u));
      const f32 ry = birth.wander_m * signed_unit(hash32(h ^ 2u));
      const f32 rz = birth.wander_m * signed_unit(hash32(h ^ 3u));
      state.position.x = state.position.x + rx;
      state.position.y = state.position.y + ry;
      state.position.z = state.position.z + rz;
    }
    if (birth.cooling_per_s > 0.0f) {
      const f32 over = state.temperature_k - constants.air_k;
      const f32 left = over * cooled;
      state.temperature_k = constants.air_k + left;
    }
  }
  state.age_ticks = state.age_ticks + 1u;
}

void step_particles(std::span<ParticleState> states, std::span<const ParticleBirth> births,
                    const StepConstants& constants) noexcept {
  ENGINE_ASSERT(states.size() == births.size(), "a state and a birth a slot");
  for (usize slot = 0; slot < states.size(); ++slot)
    step_particle(states[slot], births[slot], constants);
}

}  // namespace engine::particles

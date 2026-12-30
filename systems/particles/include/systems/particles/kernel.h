#pragma once

// **A particle's flight** (roadmap R474; docs/subsystems/particles.md, "The flight"): the state a
// particle keeps, what it was born with, and the one function that moves it by a tick. The
// function is written here and mirrored once, in shaders/particle_step.slang, operation for
// operation; both are held to the same bytes (tests/device_particles_tests.cpp).
//
// The drag is a sphere's, from docs/experiments/particles-grounding.md, "How a small sphere slows":
// a particle takes up the air's velocity at (1 / tau)(1 + sqrt(Re) / 9.06)^2 a second, one
// expression from a settling grain to a spark leaving a wheel. The step is implicit in that rate,
// so it is stable whatever the rate and never makes energy.
//
// No ECS, no gfx and no allocation: the ledger (ledger.h) decides who is born, this moves them.

#include <core/base/types.h>
#include <core/math/math.h>
#include <core/math/world.h>

#include <bit>
#include <span>

namespace engine::particles {

/// What changes every tick. Mirrored by `ParticleState` in shaders/particle_step.slang.
struct ParticleState {
  Vec3 position;  // metres from the corner of the birth's cell; it may leave the cell
  f32 temperature_k = 0.0f;
  Vec3 velocity;
  u32 age_ticks = 0;
};

/// What a particle was born with, written once. Mirrored by `ParticleBirth` in the shader. A slot
/// that never held a particle is all zeros, which is a life of no ticks: dead.
struct ParticleBirth {
  Vec3i cell;  // the 64 m cell `position` is in, at birth (core/math/world.h)
  u32 seed = 0;
  f32 diameter_m = 0.0f;
  f32 follow_per_s = 0.0f;   // 1 / tau, 18 mu / (rho_p D^2)
  f32 drag_root = 0.0f;      // sqrt(rho_a D / mu) / 9.06, times sqrt(speed) is sqrt(Re) / 9.06
  f32 fall_m_s2 = 0.0f;      // gravity less the air's buoyancy, downward
  f32 updraft_m_s = 0.0f;    // the air's own rise, over the wind
  f32 cooling_per_s = 0.0f;  // 0: the temperature holds
  f32 wander_m = 0.0f;       // the most a substep displaces it along one axis; 0: not at all
  u32 life_ticks = 0;
};

/// What a step reads besides the particle. Mirrored in the shader's push constants.
struct StepConstants {
  Vec3 wind;  // m/s; each component `still`ed by step_constants
  f32 air_k = 0.0f;
  f32 seconds = 0.0f;  // a substep's
  u32 count = 0;       // slots
  u32 substeps = 1;
  u32 pad = 0;
};

/// A particle is in the world while this holds, on the host and on the card.
constexpr bool alive(const ParticleState& state, const ParticleBirth& birth) noexcept {
  return state.age_ticks < birth.life_ticks;
}

// ---- the arithmetic ----------------------------------------------------------------------------
//
// Add, subtract and multiply are the operations a device must round correctly; a division and a
// root are not, so both are built here from the three and an estimate made in integers. That fixes
// what is computed and in which order. The rounding's direction stays the device's own, so equal
// bits are a fact about a card, which its case holds.

/// Zero for a speed under 2^-40 m/s, where a square would near the smallest normal float: a card
/// may flush what lies past it and the CPU does not.
constexpr f32 still(f32 x) noexcept {
  return (std::bit_cast<u32>(x) & 0x7fffffffu) < 0x2b800000u ? 0.0f : x;
}

/// 1 / x for x > 0 by the bits' estimate and four Newton steps, water_step.slang's own.
constexpr f32 rcp_fixed(f32 x) noexcept {
  const u32 bits = std::bit_cast<u32>(x);
  if (bits >= 0x7e800000u) return 0.0f;
  if (bits < 0x00800000u) return std::bit_cast<f32>(0x7f7fffffu);
  f32 r = std::bit_cast<f32>(0x7ef311c3u - bits);
  for (i32 i = 0; i < 4; ++i) {
    const f32 t = x * r;
    const f32 e = 2.0f - t;
    r = r * e;
  }
  return r;
}

/// sqrt(x) for x >= 0 by the reciprocal root's estimate and three Newton steps, water_step.slang's
/// own; a zero or a denormal is zero.
constexpr f32 sqrt_fixed(f32 x) noexcept {
  if (std::bit_cast<u32>(x) < 0x00800000u) return 0.0f;
  f32 y = std::bit_cast<f32>(0x5f375a86u - (std::bit_cast<u32>(x) >> 1));
  const f32 half_x = 0.5f * x;
  for (i32 i = 0; i < 3; ++i) {
    const f32 yy = y * y;
    const f32 t = half_x * yy;
    const f32 e = 1.5f - t;
    y = y * e;
  }
  return x * y;
}

// MurmurHash3's 32-bit finalizer (Austin Appleby, smhasher, public domain), as `finish32` in
// domain/gfx/shaders/opacity_micromap_bake.slang has it.
// engine-credit: smhasher
constexpr u32 hash32(u32 h) noexcept {
  h ^= h >> 16;
  h *= 0x85ebca6bu;
  h ^= h >> 13;
  h *= 0xc2b2ae35u;
  h ^= h >> 16;
  return h;
}

/// Twenty-four bits of `h` as a float in [-1, 1), exactly.
constexpr f32 signed_unit(u32 h) noexcept {
  const f32 scaled = static_cast<f32>(h >> 8) * 0x1p-23f;
  return scaled - 1.0f;
}

// ---- the step ----------------------------------------------------------------------------------

/// `tick_seconds` cut into `substeps` (at least 1).
StepConstants step_constants(Vec3 wind, f32 air_k, f32 tick_seconds, u32 substeps,
                             u32 count) noexcept;

/// Moves one particle by one tick; a dead one is left as it is. A function of its two arguments and
/// the constants alone, so slots may be stepped in any order and on any thread.
void step_particle(ParticleState& state, const ParticleBirth& birth,
                   const StepConstants& constants) noexcept;

/// step_particle over a run of slots; the two spans are of one length.
void step_particles(std::span<ParticleState> states, std::span<const ParticleBirth> births,
                    const StepConstants& constants) noexcept;

}  // namespace engine::particles

// Size table for systems/particles (ADR-0019). The first four are laid out once more in
// shaders/particle_step.slang: change one and change the other.
#include <core/base/size_table.h>
#include <systems/particles/device_particles.h>
#include <systems/particles/kernel.h>
#include <systems/particles/ledger.h>

#include <cstddef>

using namespace engine;

// What a tick rewrites for every particle that flies: two to a cache line.
ENGINE_EXPECT_SIZE(32, 4, particles::ParticleState);
// What a particle was born with: read by every step, written once.
ENGINE_EXPECT_SIZE(48, 4, particles::ParticleBirth);
// A state, a birth and a slot, padded to sixteen: what a birth uploads.
ENGINE_EXPECT_SIZE(96, 4, particles::Spawn);
// Three addresses, two words and the step's constants, half of the push constants' guaranteed 128.
ENGINE_EXPECT_SIZE(64, 8, particles::DeviceParams);
ENGINE_EXPECT_SIZE(32, 4, particles::StepConstants);
// One a slot on the host, read when the pool is full.
ENGINE_EXPECT_SIZE(32, 8, particles::ParticleLedger::Occupant);
// What an entity that throws carries, read every tick: a start in f64 seconds, nineteen words
// beside it, the byte that says what the temperature does, and eleven of padding round the f64.
ENGINE_EXPECT_SIZE(96, 8, particles::Emitter);

static_assert(offsetof(particles::ParticleState, velocity) == 16);
static_assert(offsetof(particles::ParticleState, age_ticks) == 28);
static_assert(offsetof(particles::ParticleBirth, seed) == 12);
static_assert(offsetof(particles::ParticleBirth, follow_per_s) == 20);
static_assert(offsetof(particles::ParticleBirth, life_ticks) == 44);
static_assert(offsetof(particles::Spawn, birth) == 32);
static_assert(offsetof(particles::Spawn, slot) == 80);
static_assert(offsetof(particles::DeviceParams, step) == 32);

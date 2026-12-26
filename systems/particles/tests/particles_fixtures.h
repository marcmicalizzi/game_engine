#pragma once

// The emitters this module's cases throw from. Each number that is a measurement is
// docs/experiments/particles-grounding.md's and says so; each that no source gives is marked a
// fixture's: a value to compute with, and no claim about a spark or a puff.

#include <core/ids/id128.h>
#include <systems/particles/ledger.h>

#include <cmath>

namespace engine::particles_test {

inline constexpr f64 k_steel_kg_m3 = 7874.0;     // the page: iron's
inline constexpr f64 k_wood_kg_m3 = 513.0;       // the page: a firebrand's
inline constexpr f64 k_steel_melts_k = 1673.15;  // the page: about 1,400 C
inline constexpr f64 k_ember_k = 1180.0;         // the page: a glowing twig's surface
inline constexpr f64 k_tick = 1.0 / 60.0;

inline particles::Range one(f64 value) { return {value, value, value}; }

/// `a` within this fraction of `b`. doctest's Approx adds one to the scale, which for a range of
/// centimetres is no bound at all.
inline bool within(f64 a, f64 b, f64 fraction) {
  return std::fabs(a - b) <= fraction * std::fabs(b);
}

/// A ground metal's sparks: size, density and temperature the page's.
inline particles::EmitterDesc grinder(u64 n) {
  particles::EmitterDesc e;
  e.id = Id128::from_parts(0x5A, n);
  e.position = WorldPos{10.0, 1.0, -3.0};
  e.rate_per_s = 600.0;                             // fixture
  e.speed_m_s = particles::Range{5.0, 12.0, 25.0};  // fixture: no source gives a leaving speed
  e.spread_rad = 0.2;                               // fixture
  e.diameter_m = particles::Range{10e-6, 30e-6, 70e-6};
  e.density_kg_m3 = k_steel_kg_m3;
  e.life_s = particles::Range{0.1, 0.3, 0.8};  // fixture
  e.thermal = particles::Thermal::Cooling;
  e.temperature_k = k_steel_melts_k;
  e.cooling_s = 0.0138;  // derived on the page from the rate of cooling
  return e;
}

/// A wood fire's sparks: density and temperature the page's.
inline particles::EmitterDesc fire(u64 n) {
  particles::EmitterDesc e;
  e.id = Id128::from_parts(0x5B, n);
  e.position = WorldPos{-70.0, 0.2, 130.0};
  e.rate_per_s = 25.0;                            // fixture
  e.speed_m_s = particles::Range{0.5, 1.5, 4.0};  // fixture
  e.spread_rad = 0.6;                             // fixture
  e.diameter_m = one(1e-3);                       // fixture
  e.density_kg_m3 = k_wood_kg_m3;
  e.life_s = particles::Range{0.5, 1.5, 3.0};  // fixture
  e.updraft_m_s = 3.0;  // fixture, inside what the page reads over burning trees
  e.thermal = particles::Thermal::Burning;
  e.temperature_k = k_ember_k;
  return e;
}

/// A puff thrown once. **Every number is a fixture's**: the page read none for dust.
inline particles::EmitterDesc puff(u64 n, u32 burst, u64 tick) {
  particles::EmitterDesc e;
  e.id = Id128::from_parts(0x5C, n);
  e.position = WorldPos{0.5, 0.0, 0.5};
  e.burst = burst;
  e.start_tick = tick;
  e.speed_m_s = particles::Range{0.1, 0.4, 1.0};
  e.spread_rad = 1.4;
  e.diameter_m = one(1e-5);
  e.density_kg_m3 = 2000.0;
  e.life_s = one(1.0);
  e.diffusivity_m2_s = 0.01;
  return e;
}

inline particles::LedgerConfig config(u32 capacity, u32 substeps = 1) {
  particles::LedgerConfig c;
  c.capacity = capacity;
  c.tick_seconds = k_tick;
  c.substeps = substeps;
  return c;
}

}  // namespace engine::particles_test

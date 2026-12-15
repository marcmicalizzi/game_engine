#pragma once

// sky capability (ADR-0027, ADR-0048; docs/subsystems/sky.md): the **model** of an Earth sky —
// where the sun and the moon stand on a calendar at a latitude (a low-precision ephemeris), what
// the air is made of (Rayleigh, a turbidity's aerosol, ozone), and which stars there are (a
// procedural table with the sky's magnitude counts). It draws nothing: the renderer draws a sky
// from what a sky provider says, and this capability registers the provider "earth"
// (`scene_gen::SkyProviderDesc`) that says it. Removed from the build, the renderer still draws
// every scene that names no sky, and refuses one that does with the registry's sentence.
//
// ADR-0027 checklist:
//   [x] one module in the layer it belongs to: domain, beside the terrain's generator; pure f64
//       arithmetic on the CPU, no GPU, no ECS
//   [x] OPTIONAL: ENGINE_WITH_SKY, off in the minimal build
//   [x] registration point: the sky provider "earth" in scene_gen's registry (sky_provider.cpp)
//   [ ] schema types      none of its own: the scene's `engine.scene.Sky` is the entry it reads
//   [ ] tick scheduler    none: the sky is a closed function of game time, evaluated per frame
//   [ ] render-graph pass none: drawing is the renderer's
//   [ ] protocol methods  none yet
//   [x] tunables          none: every number is the scene's (engine.scene.Sky) or a constant with a
//                         source (below)
//   [x] LOD policy        `star_magnitude_limit`: the table stops where a pixel stops showing stars
//   [x] determinism       `k_determinism` = derived
//   [x] zero cost unused  no linked code, and a scene with no sky never makes a provider
//   [x] tests, size table tests/sky_tests.cpp, tests/size_table.cpp
//   [ ] bench             no hot path: one ephemeris a frame, one table a scene

#include <core/base/types.h>

namespace engine::sky {

// Determinism stance (ADR-0010): **derived**. Every output is a closed function of the scene's sky
// entry and a game time, in f64, with nothing carried from one call to the next; nothing it says is
// read back into gameplay today. A game that wants the sun's height for heat reads the same
// function at the tick's time and gets the same answer on every machine the tree builds for
// (floating-point contraction is off, ADR-0035).
enum class Determinism : u8 { hashed, derived };
inline constexpr Determinism k_determinism = Determinism::derived;

// The LOD policy: stars down to this visual magnitude, about 8,500 of them — the naked eye's limit
// on the darkest night. A fainter star is under a display's step even on a moonless night at the
// exposure rule's darkest, so the table ends there; the sky has one observer and no tiers.
inline constexpr f64 k_star_magnitude_limit = 6.5;

// ---- a lit region's glow (W350; sky.md, "A city's glow") ----------------------------------------
//
// **When the lamps burn.** A street lamp's photocontrol turns it on at about 1.5 foot-candles, 16
// lux, on the ground (utilities' specifications citing ANSI C136.10, read by search summary; the
// standard itself not read; docs/experiments/city-sky-glow-grounding.md). The declared glow is off
// with the sun at or above the elevation at which **the engine's own clear sky** gives the level
// ground that much light (the sun's and the sky's horizontal illuminance), comes on as the sun
// sinks below it, and is fully on `k_glow_switch_ramp_deg` lower, so a time-lapse does not snap.
// Stateless: the photocontrol's turning off at 1.5 times its on level
// (its hysteresis) needs a memory a closed function of the time does not have, and is not drawn.
// The night's decline after midnight and a lamp's own switching are R399's.
//
// **The elevation is the engine's, not the literature's**: it is where the mirror's clear sky
// (`sky_reference.h`: the sun's light through the air and the moonless sky's, both on a level
// surface, at turbidity 2, the scene schema's default) gives 16 lux of horizontal illuminance,
// found by bisection in the renderer's `sky_glow_scene_tests.cpp` ("sky glow scene: the lamps
// switch at the clear sky's 16 lux on the level"), which reads this constant and
// holds it to what it finds within 0.05 degrees. That case is the source of the number.
//
// **NOT YET PINNED: -4.0 is a stand-in** (2026-12-14), written before any run, and that case is red
// until the build writes the elevation it prints here. Nothing else may treat it as a fact: the
// provider's cases are relative to it.
inline constexpr f64 k_glow_switch_lux = 16.0;
inline constexpr f64 k_glow_switch_elevation_deg = -4.0;  // STAND-IN, not measured (above)
inline constexpr f64 k_glow_switch_ramp_deg = 1.0;
// A glow that names no colour: a white LED city's correlated colour temperature.
inline constexpr f64 k_glow_default_kelvin = 4000.0;
// Lux in one sun unit: `gfx::k_sky_sun_lux`, which this module cannot include. A luminance in
// cd/m^2 is this times a radiance in sun units per steradian.
inline constexpr f64 k_sun_lux = 128000.0;

// The share of a declared glow that is on with the sun at `sun_elevation_deg`: 0 at or above the
// switch's elevation, 1 a ramp's width below it, linear between.
inline f64 glow_on_share(f64 sun_elevation_deg) noexcept {
  const f64 s = (k_glow_switch_elevation_deg - sun_elevation_deg) / k_glow_switch_ramp_deg;
  return s <= 0.0 ? 0.0 : (s >= 1.0 ? 1.0 : s);
}

}  // namespace engine::sky

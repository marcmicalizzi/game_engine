#pragma once

// **The rain as numbers** (docs/subsystems/precipitation.md, "The rain"; every relation and where
// it was read, docs/experiments/rain-grounding.md): how many drops of what size a rain of a rate
// holds, how fast each falls, how strong a streak it leaves in an exposure, and the table the
// shader draws from. No device and no state: the same rain is the same table.

#include <core/base/types.h>
#include <core/math/math.h>
#include <core/math/world.h>

namespace engine::precipitation {

// ---- the drops ----------------------------------------------------------------------------------

inline constexpr f64 k_drop_n0 = 8000.0;          // per cubic metre per millimetre of diameter
inline constexpr f64 k_smallest_drop_mm = 0.5;    // below it a drop is drizzle's
inline constexpr f64 k_largest_drop_mm = 6.0;     // above it a drop breaks up

// The slope of the exponential distribution, per millimetre, at a rate in millimetres an hour.
f64 drop_slope(f64 rate_mm_h) noexcept;
// Drops wider than `d_mm` in a cubic metre.
f64 drops_over(f64 rate_mm_h, f64 d_mm) noexcept;
// The fall speed in still air, metres a second; for drops of a fifth of a millimetre and over.
f64 fall_speed_m_s(f64 d_mm) noexcept;
// The share of the background a streak replaces where it covers it: the drop's own area spread over
// the streak it leaves, `length_m` long. At most 1.
f64 streak_opacity(f64 d_mm, f64 length_m) noexcept;
// The shadows of the drops **wider** than `d_mm`, square metres a cubic metre: what a line of sight
// loses to them a metre (once the shadow: what a drop diffracts stays within a pixel).
f64 drop_shadow_per_m(f64 rate_mm_h, f64 d_mm) noexcept;

// ---- the lattice --------------------------------------------------------------------------------
//
// The rain round the eye is cells, each holding a drop or none by a hash of its place, on four
// levels: a level's columns are twice the last one's width and its shell reaches twice as far. A
// cell holds one drop at the most, so a level can hold only so many: it draws the **widest** drops
// of the rain, as many as fill three quarters of its cells, and the rest are its veil.

inline constexpr u32 k_rain_levels = 4;
inline constexpr u32 k_rain_classes = 8;          // sizes a level draws, an equal share each
inline constexpr f32 k_rain_column_m = 0.125f;    // the first level's columns
inline constexpr f64 k_rain_fill = 0.75;
inline constexpr f64 k_rain_period_m = 64.0;      // the lattice repeats, on the world's own cells
// **The fixed budget near the eye**: columns a pixel's ray visits in the first shell, and in each
// after it. A ray visits them all whatever the rate, so the overlap has a ceiling and the rain at
// 200 mm/h costs what it costs at 2.
inline constexpr u32 k_rain_steps_first = 32;
inline constexpr u32 k_rain_steps_rest = 17;
inline constexpr u32 k_rain_steps_max =
    k_rain_steps_first + (k_rain_levels - 1) * k_rain_steps_rest;

struct RainDesc {
  f32 rate_mm_h = 0.0f;
  u32 seed = 1;
  f32 exposure_s = 1.0f / 60.0f;
  f32 sun = 0.0f;
};

struct RainLevel {
  f32 column_m = 0.0f;
  f32 fill = 0.0f;         // the share of its cells that hold a drop
  f32 veil_per_m = 0.0f;   // the shadow of the drops it does not draw
  f32 smallest_mm = 0.0f;  // the narrowest it does
};

struct RainDrop {
  f32 diameter_m = 0.0f;
  f32 streak_m = 0.0f;  // the streak's height: how far the drop comes down in the exposure
  f32 phase_m = 0.0f;   // how far the class has fallen, modulo the period, plus the eye's height
  f32 opacity = 0.0f;
};

// A rain at one eye and one time: everything the shader is told of it, all of it in the eye's
// frame. Two eyes a whole number of 64 m cells apart have the same one.
struct RainFrame {
  Vec2 slope;           // metres over the ground a drop goes for each metre it falls
  Vec2 origin;          // the eye on the sheared ground plane, in the lattice's period
  f32 cell_m = 0.0f;    // a cell's height
  f32 shell_m = 0.0f;   // the first shell's reach; each next one twice as far
  f32 veil_per_m = 0.0f;  // past the last shell: every drop's shadow
  RainLevel levels[k_rain_levels];
  RainDrop drops[k_rain_levels * k_rain_classes];
};

// `wind` blows over x and z, metres a second. `time_s` is the world clock's.
RainFrame rain_frame(const RainDesc& rain, WorldPos eye, Vec2 wind, f64 time_s) noexcept;

// The one speed the slope is taken by: every drop leans alike, as the median drop does.
f64 rain_lean_speed_m_s(f64 rate_mm_h) noexcept;

}  // namespace engine::precipitation

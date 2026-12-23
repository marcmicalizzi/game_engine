#pragma once

// **Cat's paws on small water** (W338 stage 2; docs/subsystems/water.md, "Ripples under a light
// wind"; docs/experiments/small-water-under-wind.md, "Gusts and cat's paws" and "Stage 2 as
// written"). Under a light wind the mean is at or under the ripples' onset and the gusts pass it,
// so real water is glass crossed by dark patches of ripples that run with the wind. The resolve
// draws them from one number a pixel: the wind there is the body's wind times 1 + I g, with g a
// **frozen gust field** (Taylor) of value noise on two lattices, half a cell apart, with cells
// `k_water_gust_along_m` along the wind and `k_water_gust_across_m` across it, mean 0 and variance
// 1 at every point, carried down the wind. That local wind sets the share of the table's bands
// shorter than `k_water_gust_short_m` and the slope variance no band shows (Cox and Munk's clean
// fit), each as it is now or as it was `k_water_gust_memory_s` ago less its decay, whichever is
// more.
//
// This header holds what the CPU gives the shader: the constants, and the packed word a body's
// material carries. The field itself is water_waves.slang's `water_gust_at`, mirrored in double by
// domain/gfx/tests/water_reference.h; change one and the other in the same commit.

#include <core/base/types.h>
#include <domain/gfx/visibility_resolve.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>

namespace engine::gfx {

// The field's cells, metres (the sources and how each was read: the page's "The numbers chosen").
// Along the wind: the field's integral scale is about two thirds of a cell (derived here), and 8 m
// makes it Kaimal's length at the 1 m a ripple's wind is felt at. Across: the wide end, half; what
// was read, at second hand, says 0.3 to 0.4 of the length. No measured paw was found.
inline constexpr f64 k_water_gust_along_m = 8.0;
inline constexpr f64 k_water_gust_across_m = 4.0;
// The ripples' memory, one for every short band: a choice inside the viscous rate 2 nu k^2 and a
// film's faster one (Deike, Berhanu and Falcon 2012, eqs. 1 and 2), by which a 1 cm ripple's
// amplitude falls by e in about 1.3 s on clean water and 0.36 s under a film (derived here). The
// amplitude of a second ago is worth e^-1 of itself now, and its variance e^-2.
inline constexpr f64 k_water_gust_memory_s = 1.0;
// The bands a gust drives at once, by wavelength (metres) and by wavenumber: a longer one's growth
// is taken to outlast a patch's passing, so it keeps the mean wind's share. A choice: no growth
// rate by wavelength was found.
inline constexpr f64 k_water_gust_short_m = 0.05;
inline constexpr f64 k_water_gust_short_k = 6.283185307179586 / k_water_gust_short_m;
// Cox and Munk's (1954) clean mean square slope, 0.003 + 0.00512 U +- 0.004
// (docs/experiments/live-water-surface-grounding.md): the slope a wind gives where no wave is
// resolved. It is a clean open sea's under 1 to 14 m/s at 12.5 m; the wind here is the 10 m one
// (2 % on the coefficient), and under 1 m/s it is an extrapolation.
inline constexpr f64 k_water_gust_slope_calm = 0.003;
inline constexpr f64 k_water_gust_slope_wind = 0.00512;
// The turbulence intensity I = 1 / ln(z / z0) (`wind_turbulence`) is held to this range: open
// water's to a town's, and past a half a pattern carried frozen is not what was measured (Chowdhuri
// et al. 2025).
inline constexpr f64 k_water_gust_intensity_low = 0.1;
inline constexpr f64 k_water_gust_intensity_high = 0.5;

// **The gust word**: what one body's paws need, in 32 bits. The wind now in steps of 1/128 m/s
// (bits 0 to 12), the intensity over its range in 63 steps (13 to 18) and the cells the pattern
// travels in one period of the water's clock (19 to 31), a whole number so the clock wraps with no
// jump. A body whose wind moves keeps the cells of its load, so the pattern never jumps either;
// that its speed and direction should follow a live wind is roadmap W382.
inline constexpr f64 k_water_gust_wind_steps = 128.0;
inline constexpr u32 k_water_gust_wind_mask = 0x1fffu;
inline constexpr u32 k_water_gust_intensity_shift = 13;
inline constexpr u32 k_water_gust_intensity_mask = 0x3fu;
inline constexpr u32 k_water_gust_cells_shift = 19;

// The whole cells a clock period the pattern of a body whose wind is `wind_m_s` travels: its speed
// is the wind's within half a cell a period, 0.0039 m/s.
inline u32 water_gust_cells(f64 wind_m_s) noexcept {
  const f64 cells = std::floor(wind_m_s * k_water_period_s / k_water_gust_along_m + 0.5);
  return static_cast<u32>(std::clamp(cells, 1.0, static_cast<f64>(k_water_gust_wind_mask)));
}
inline u32 water_gust_word(f64 wind_m_s, f64 intensity, u32 cells) noexcept {
  const f64 wind = std::clamp(std::floor(wind_m_s * k_water_gust_wind_steps + 0.5), 0.0,
                              static_cast<f64>(k_water_gust_wind_mask));
  const f64 span = k_water_gust_intensity_high - k_water_gust_intensity_low;
  const f64 level = std::clamp((intensity - k_water_gust_intensity_low) / span, 0.0, 1.0);
  const u32 steps = static_cast<u32>(
      std::floor(level * static_cast<f64>(k_water_gust_intensity_mask) + 0.5));
  return static_cast<u32>(wind) | (steps << k_water_gust_intensity_shift) |
         (std::min(cells, k_water_gust_wind_mask) << k_water_gust_cells_shift);
}
struct WaterGustNumbers {
  f64 wind_m_s = 0.0;
  f64 intensity = 0.0;
  u32 cells = 1;
};
inline WaterGustNumbers water_gust_numbers(u32 word) noexcept {
  WaterGustNumbers n;
  n.wind_m_s = static_cast<f64>(word & k_water_gust_wind_mask) / k_water_gust_wind_steps;
  const f64 level =
      static_cast<f64>((word >> k_water_gust_intensity_shift) & k_water_gust_intensity_mask) /
      static_cast<f64>(k_water_gust_intensity_mask);
  n.intensity = k_water_gust_intensity_low +
                (k_water_gust_intensity_high - k_water_gust_intensity_low) * level;
  n.cells = word >> k_water_gust_cells_shift;
  return n;
}

// Gives a water material its gusts: `k_material_water_gusts`, and the word in `uv_offset.z`'s bits.
// That slot is the four sines' chop, which a body that draws a wave table has no use for, so a
// material without a table drawn with the ripples is refused (false, nothing changed), as is a
// channel's or a live body's, which this field does not drive, and a word with no cells, which the
// field would divide by. Read behind the bit alone, and by a bit cast alone: a small body's word is
// a denormal's pattern and a gale's a NaN's.
inline constexpr u32 k_water_gust_word_offset =
    static_cast<u32>(offsetof(ResolveMaterial, uv_offset) + 2 * sizeof(f32));
inline bool set_water_gusts(ResolveMaterial& water, u32 word) noexcept {
  constexpr u32 needs =
      k_material_water | k_material_water_spectrum_bit | k_material_water_capillary;
  if ((water.flags & needs) != needs) return false;
  if ((water.flags & (k_material_water_channel | k_material_water_live)) != 0) return false;
  if ((word >> k_water_gust_cells_shift) == 0) return false;
  water.flags |= k_material_water_gusts;
  water.uv_offset.z = std::bit_cast<f32>(word);
  return true;
}

}  // namespace engine::gfx

#include <systems/precipitation/rain_model.h>

#include <algorithm>
#include <cmath>

namespace engine::precipitation {

namespace {

constexpr f64 k_pi = 3.14159265358979323846;

f64 wrapped(f64 v, f64 period) noexcept {
  const f64 r = v - std::floor(v / period) * period;
  return r < period ? r : 0.0;
}
// Narrowed to a float below the period: rounding a value just under it up to it would name a cell
// past the last.
f32 wrapped_f32(f64 v) noexcept {
  return std::min(static_cast<f32>(wrapped(v, k_rain_period_m)), 63.999996f);
}

}  // namespace

f64 drop_slope(f64 rate_mm_h) noexcept {
  return 4.1 * std::pow(std::max(rate_mm_h, 1.0e-3), -0.21);
}

f64 drops_over(f64 rate_mm_h, f64 d_mm) noexcept {
  const f64 slope = drop_slope(rate_mm_h);
  return k_drop_n0 / slope * std::exp(-slope * d_mm);
}

f64 fall_speed_m_s(f64 d_mm) noexcept {
  return std::max(9.65 - 10.3 * std::exp(-0.6 * d_mm), 0.1);
}

f64 streak_opacity(f64 d_mm, f64 length_m) noexcept {
  const f64 d_m = d_mm * 1.0e-3;
  // A drop that hardly moved covers what a disc covers of its own width.
  return std::min(k_pi / 4.0 * d_m / std::max(length_m, d_m), 1.0);
}

f64 drop_shadow_per_m(f64 rate_mm_h, f64 d_mm) noexcept {
  const f64 s = drop_slope(rate_mm_h);
  // (pi / 4) N0 times the integral of D^2 exp(-s D) from d up, in square millimetres a cubic metre.
  const f64 integral =
      std::exp(-s * d_mm) * (d_mm * d_mm / s + 2.0 * d_mm / (s * s) + 2.0 / (s * s * s));
  return k_pi / 4.0 * k_drop_n0 * integral * 1.0e-6;
}

f64 rain_lean_speed_m_s(f64 rate_mm_h) noexcept {
  // The drop half the water falls in drops wider than: 3.672 / slope, for this distribution.
  return fall_speed_m_s(3.672 / drop_slope(rate_mm_h));
}

RainFrame rain_frame(const RainDesc& rain, WorldPos eye, Vec2 wind, f64 time_s) noexcept {
  RainFrame out;
  const f64 rate = static_cast<f64>(rain.rate_mm_h);
  const f64 slope = drop_slope(rate);
  const f64 exposure = static_cast<f64>(rain.exposure_s);
  const f64 lean = rain_lean_speed_m_s(rate);
  const f64 sx = static_cast<f64>(wind.x) / lean;
  const f64 sz = static_cast<f64>(wind.y) / lean;
  out.slope = Vec2{static_cast<f32>(sx), static_cast<f32>(sz)};
  // The shear is taken about a plane near the eye, at a multiple of 8 m: about the world's zero, a
  // wind that turns a little would sweep the lattice sideways past an eye on a hill.
  const f64 plane = std::floor(eye.y / 8.0) * 8.0;
  const f64 over = eye.y - plane;
  // The eye's own cell first, then the shear's part: two eyes whole cells apart add the same.
  out.origin = Vec2{wrapped_f32(wrapped(eye.x, k_rain_period_m) + sx * over),
                    wrapped_f32(wrapped(eye.z, k_rain_period_m) + sz * over)};
  // A cell holds the longest streak with a half to spare, and is a power of two so that the period
  // is whole cells.
  const f64 longest = fall_speed_m_s(k_largest_drop_mm) * exposure;
  f64 cell = 0.25;
  while (cell < 1.5 * longest)
    cell *= 2.0;
  out.cell_m = static_cast<f32>(cell);
  // How far the first shell's steps are certain to reach, whatever way the ray looks: a ray crosses
  // at the most sqrt(2) sides for each column's width it covers on the sheared plane, where a metre
  // of ray is at the most sqrt(1 + slope^2) metres; three steps are for where it starts and for the
  // two axes' last sides.
  const f64 stretch = std::sqrt(1.0 + sx * sx + sz * sz);
  out.shell_m = static_cast<f32>(static_cast<f64>(k_rain_steps_first - 3) *
                                 static_cast<f64>(k_rain_column_m) / (std::sqrt(2.0) * stretch));
  const f64 all = drop_shadow_per_m(rate, 0.0);
  out.veil_per_m = static_cast<f32>(all);
  const f64 raise = wrapped(plane, k_rain_period_m) + over;  // the eye's height, in the period
  for (u32 l = 0; l < k_rain_levels; ++l) {
    const f64 column = static_cast<f64>(k_rain_column_m) * static_cast<f64>(1u << l);
    const f64 room = 1.0 / (column * column * cell);  // cells in a cubic metre
    const f64 fits = std::log(k_drop_n0 / (slope * k_rain_fill * room)) / slope;
    const f64 from = std::clamp(fits, k_smallest_drop_mm, k_largest_drop_mm);
    RainLevel& level = out.levels[l];
    level.column_m = static_cast<f32>(column);
    level.smallest_mm = static_cast<f32>(from);
    level.fill = static_cast<f32>(std::min(drops_over(rate, from) / room, k_rain_fill));
    level.veil_per_m = static_cast<f32>(std::max(all - drop_shadow_per_m(rate, from), 0.0));
    for (u32 c = 0; c < k_rain_classes; ++c) {
      // Equal shares of the drops wider than `from`: the middle of each share.
      const f64 share = (static_cast<f64>(c) + 0.5) / static_cast<f64>(k_rain_classes);
      const f64 d = std::min(from - std::log(1.0 - share) / slope, k_largest_drop_mm);
      const f64 speed = fall_speed_m_s(d);
      RainDrop& drop = out.drops[l * k_rain_classes + c];
      drop.diameter_m = static_cast<f32>(d * 1.0e-3);
      drop.streak_m = static_cast<f32>(speed * exposure);
      drop.phase_m = wrapped_f32(raise + wrapped(speed * time_s, k_rain_period_m));
      drop.opacity = static_cast<f32>(streak_opacity(d, speed * exposure * stretch));
    }
  }
  return out;
}

}  // namespace engine::precipitation

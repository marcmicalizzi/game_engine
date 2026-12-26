#pragma once

// The economy's arithmetic: relaxation toward a target over a time gap, and a price's ratio from
// how well a need is covered (docs/subsystems/economy.md; docs/experiments/economy-grounding.md).
//
// Everything here is integers. A float would decide a stored value, and the C library's `exp2`
// is not the same function on every toolchain; a table of 31 integers is.

#include <core/base/types.h>

#include <span>

namespace engine::economy {

// Amounts are thousandths of a unit.
inline constexpr i64 k_unit = 1000;
// The largest amount, value, bound or total stock of one good: 10^12 units. Every product below
// stays inside 64 bits because of it, and the difference of two amounts is at most twice it.
inline constexpr i64 k_max_amount = 1'000'000'000'000'000;
// The largest ratio and coverage, in thousandths: a thousandfold. `k_max_amount * k_unit` is
// 10^18, inside an i64.
inline constexpr i64 k_max_ratio = 1'000'000;
// A half-life is doubled in the arithmetic, so it stays well inside 63 bits (73,000 years).
inline constexpr i64 k_max_half_life_us = i64{1} << 61;

// One in the factors' fixed point.
inline constexpr u32 k_factor_bits = 31;
inline constexpr u64 k_factor_one = u64{1} << k_factor_bits;

// `k_half_powers[k]` is 2^(-2^-(k+1)) in that fixed point, to the nearest: the factor over a half,
// a quarter, an eighth... of a half-life. Each entry squared is the one before it, which is how
// the test holds the table without a C library.
inline constexpr u32 k_half_power_count = 31;
extern const u32 k_half_powers[k_half_power_count];

// 2^(-remainder / half_life) for 0 <= remainder < half_life, as `k_factor_one`ths. Within 47 of
// the true value (docs/subsystems/economy.md, "The decay").
u64 half_life_factor(u64 remainder, u64 half_life) noexcept;

// What is left of a deviation after `elapsed_us`: |deviation| * 2^(-elapsed / half_life) with its
// fraction dropped, so toward zero, and zero itself once less than a thousandth is left. At or
// before zero elapsed time it is the deviation. |deviation| < 2^62, 0 < half_life_us <=
// k_max_half_life_us.
i64 decay(i64 deviation, i64 elapsed_us, i64 half_life_us) noexcept;

// One point of a price's curve: how much of the need the stock covers, and the price that goes
// with it as a ratio to the baseline price. Both in thousandths.
struct PricePoint {
  i64 coverage = 0;
  i64 ratio = 0;
};
inline constexpr u32 k_max_curve_points = 8;

// One to `k_max_curve_points` points, coverage rising from zero or more, ratio falling or level and
// at least one thousandth, neither past `k_max_ratio`.
bool valid_curve(std::span<const PricePoint> curve) noexcept;

// The ratio at a coverage: straight lines between the points, level outside them. Falling or level
// in the coverage. The curve must be valid.
i64 price_ratio(std::span<const PricePoint> curve, i64 coverage) noexcept;

// The stock over the need in thousandths, at most `k_max_ratio`. `stock` in [0, k_max_amount],
// `need` above zero.
i64 coverage_of(i64 stock, i64 need) noexcept;

// Davenant's schedule of 1699 for England's corn, as Jevons prints it: a harvest of 0.9, 0.8, 0.7,
// 0.6 and 0.5 of the common one, and prices of 1.3, 1.8, 2.6, 3.8 and 5.5 times the common one
// (docs/experiments/economy-grounding.md). A curve a game may use, not a default: reading a
// harvest's share as a stock's cover of a need is this engine's choice, and so is holding the
// price level below half and above whole, where the schedule says nothing.
std::span<const PricePoint> davenant_curve() noexcept;

}  // namespace engine::economy

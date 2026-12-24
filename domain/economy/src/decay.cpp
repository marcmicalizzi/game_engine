#include <core/base/assert.h>
#include <domain/economy/decay.h>

namespace engine::economy {

const u32 k_half_powers[k_half_power_count] = {
    1518500250u, 1805811301u, 1969251188u, 2056437387u, 2101467502u, 2124350982u, 2135885998u,
    2141676973u, 2144578345u, 2146030505u, 2146756953u, 2147120270u, 2147301951u, 2147392798u,
    2147438222u, 2147460935u, 2147472292u, 2147477970u, 2147480809u, 2147482228u, 2147482938u,
    2147483293u, 2147483471u, 2147483559u, 2147483604u, 2147483626u, 2147483637u, 2147483642u,
    2147483645u, 2147483647u, 2147483647u,
};

namespace {

constexpr PricePoint k_davenant[] = {
    {500, 5500}, {600, 3800}, {700, 2600}, {800, 1800}, {900, 1300}, {1000, 1000},
};

// floor(value * factor / 2^31), exactly, for value < 2^62 and factor <= 2^31. The 93-bit product is
// never formed: the high half's product is whole once divided, and each half fits a u64.
constexpr u64 scale(u64 value, u64 factor) noexcept {
  const u64 high = value >> k_factor_bits;
  const u64 low = value & (k_factor_one - 1u);
  return high * factor + ((low * factor) >> k_factor_bits);
}

}  // namespace

u64 half_life_factor(u64 remainder, u64 half_life) noexcept {
  ENGINE_ASSERT(remainder < half_life, "economy: a remainder is less than one half-life");
  // The binary digits of remainder / half_life, by long division: each is one entry of the table.
  u64 factor = k_factor_one;
  for (u32 k = 0; k < k_half_power_count && remainder != 0; ++k) {
    remainder <<= 1;
    if (remainder < half_life) continue;
    remainder -= half_life;
    factor = (factor * k_half_powers[k]) >> k_factor_bits;
  }
  // The products drop their fractions, so just before a whole half-life they land a hair under a
  // half: held there, or a value would step up by one as the halving came round.
  constexpr u64 half = k_factor_one / 2u;
  return factor < half ? half : factor;
}

i64 decay(i64 deviation, i64 elapsed_us, i64 half_life_us) noexcept {
  ENGINE_ASSERT(half_life_us > 0 && half_life_us <= k_max_half_life_us,
                "economy: a half-life is above zero and within its limit");
  if (deviation == 0 || elapsed_us <= 0) return deviation;
  const u64 elapsed = static_cast<u64>(elapsed_us);
  const u64 half_life = static_cast<u64>(half_life_us);
  const u64 halvings = elapsed / half_life;
  if (halvings >= 62u) return 0;
  const bool below = deviation < 0;
  const u64 size = below ? u64{0} - static_cast<u64>(deviation) : static_cast<u64>(deviation);
  ENGINE_ASSERT(size < (u64{1} << 62), "economy: a deviation is under 2^62");
  // Dropping the fraction twice is dropping it once: floor(floor(x) / 2^q) = floor(x / 2^q).
  const u64 left = scale(size, half_life_factor(elapsed % half_life, half_life)) >> halvings;
  return below ? -static_cast<i64>(left) : static_cast<i64>(left);
}

bool valid_curve(std::span<const PricePoint> curve) noexcept {
  if (curve.empty() || curve.size() > k_max_curve_points) return false;
  for (usize i = 0; i < curve.size(); ++i) {
    const PricePoint& point = curve[i];
    if (point.coverage < 0 || point.coverage > k_max_ratio) return false;
    if (point.ratio < 1 || point.ratio > k_max_ratio) return false;
    if (i == 0) continue;
    if (point.coverage <= curve[i - 1].coverage || point.ratio > curve[i - 1].ratio) return false;
  }
  return true;
}

i64 price_ratio(std::span<const PricePoint> curve, i64 coverage) noexcept {
  ENGINE_ASSERT(!curve.empty(), "economy: a curve has a point");
  if (coverage <= curve.front().coverage) return curve.front().ratio;
  for (usize i = 1; i < curve.size(); ++i) {
    const PricePoint& a = curve[i - 1];
    const PricePoint& b = curve[i];
    if (coverage >= b.coverage) continue;
    // At most 10^6 * 10^6. The drop is what is divided, so it is rounded down and the ratio never
    // rises with the coverage.
    return a.ratio - (a.ratio - b.ratio) * (coverage - a.coverage) / (b.coverage - a.coverage);
  }
  return curve.back().ratio;
}

i64 coverage_of(i64 stock, i64 need) noexcept {
  ENGINE_ASSERT(stock >= 0 && stock <= k_max_amount && need > 0,
                "economy: a stock within its limits over a need above zero");
  const i64 coverage = stock * k_unit / need;
  return coverage < k_max_ratio ? coverage : k_max_ratio;
}

std::span<const PricePoint> davenant_curve() noexcept { return k_davenant; }

}  // namespace engine::economy

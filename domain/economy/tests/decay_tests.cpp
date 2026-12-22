// The economy's arithmetic (docs/subsystems/economy.md, "The decay" and "A price"). Every expected
// value below was worked by hand or in whole-number arithmetic from the page's rules.

#include <core/base/types.h>
#include <domain/economy/decay.h>

#include <doctest/doctest.h>

#include <vector>

using namespace engine;
using namespace engine::economy;

namespace {

constexpr i64 k_hour = 3'600'000'000;

}  // namespace

TEST_CASE("decay: each entry of the table squared is the one before it") {
  // 2^(-2^-k) squared is 2^(-2^-(k-1)); the first squared is a half. Two roundings to the nearest
  // and one dropped fraction leave at most two.
  u64 before = k_factor_one / 2u;
  for (u32 k = 0; k < k_half_power_count; ++k) {
    const u64 entry = k_half_powers[k];
    const u64 squared = (entry * entry) >> k_factor_bits;
    const u64 off = squared > before ? squared - before : before - squared;
    CHECK(off <= 2u);
    CHECK(entry < k_factor_one);
    before = entry;
  }
}

TEST_CASE("decay: half is left after one half-life, to the thousandth") {
  CHECK(decay(10'000, 24 * k_hour, 24 * k_hour) == 5'000);
  CHECK(decay(10'001, 24 * k_hour, 24 * k_hour) == 5'000);  // 5000.5: the fraction is dropped
  CHECK(decay(-10'001, 24 * k_hour, 24 * k_hour) == -5'000);  // toward zero, not down
  CHECK(decay(10'000, 48 * k_hour, 24 * k_hour) == 2'500);
  CHECK(decay(10'000, 0, 24 * k_hour) == 10'000);
  CHECK(decay(10'000, -k_hour, 24 * k_hour) == 10'000);
  // Parts of a half-life: 10^6 times 2^(-1/2), 2^(-1/4) and 2^(-1/8).
  CHECK(decay(1'000'000, 12 * k_hour, 24 * k_hour) == 707'106);
  CHECK(decay(1'000'000, 6 * k_hour, 24 * k_hour) == 840'896);
  CHECK(decay(1'000'000, 3 * k_hour, 24 * k_hour) == 917'004);
}

TEST_CASE("decay: falls all the way to zero and never rises from hour to hour") {
  i64 last = 1'000'000;
  for (i64 hour = 1; hour <= 600; ++hour) {
    const i64 left = decay(1'000'000, hour * k_hour, 24 * k_hour);
    CHECK(left <= last);
    CHECK(left >= 0);
    last = left;
  }
  CHECK(last == 0);  // 10^6 is under 2^20: gone after twenty half-lives, 480 hours
  CHECK(decay(1'000, 239 * k_hour, 24 * k_hour) == 1);
  CHECK(decay(1'000, 240 * k_hour, 24 * k_hour) == 0);
  // The microsecond before a half-life is not under the half-life itself.
  CHECK(decay(1'000, 24 * k_hour - 1, 24 * k_hour) == 500);
}

TEST_CASE("decay: 720 steps of an hour against one of 720 hours, inside the stated bound") {
  // One step: 10^6 * 2^(-720/168) = 51270.9.
  const i64 once = decay(1'000'000, 720 * k_hour, 168 * k_hour);
  CHECK(once == 51'270);
  // Applied to its own result each hour, which is not how the economy uses it: each step drops
  // under one thousandth, and a drop k steps back has itself decayed by rho^k, so the sum is under
  // 1 / (1 - rho) = 242.9 for rho = 2^(-1/168). The factor's own error, 47 / 2^31 of the value over
  // 720 steps, is under one more, and `once` drops under one of its own: 245 in all.
  i64 again = 1'000'000;
  for (u32 i = 0; i < 720u; ++i)
    again = decay(again, k_hour, 168 * k_hour);
  CHECK(again <= once);
  CHECK(once - again <= 245);
}

TEST_CASE("decay: the largest deviation and the longest half-life stay exact") {
  const i64 largest = 2 * k_max_amount;
  CHECK(decay(largest, 24 * k_hour, 24 * k_hour) == k_max_amount);
  CHECK(decay(-largest, 24 * k_hour, 24 * k_hour) == -k_max_amount);
  CHECK(decay(largest, k_max_half_life_us, k_max_half_life_us) == k_max_amount);
  // 2 * 10^15 * 2^(-1/2) = 1414213562373095; the table's first entry is within 1 part in 10^8.
  CHECK(decay(largest, k_max_half_life_us / 2, k_max_half_life_us) == 1'414'213'562'384'247);
  CHECK(decay(largest, 62 * k_hour, k_hour) == 0);
}

TEST_CASE("curve: Davenant's points, and straight lines between them") {
  const std::span<const PricePoint> curve = davenant_curve();
  REQUIRE(valid_curve(curve));
  CHECK(price_ratio(curve, 1'000) == 1'000);
  CHECK(price_ratio(curve, 900) == 1'300);
  CHECK(price_ratio(curve, 800) == 1'800);
  CHECK(price_ratio(curve, 700) == 2'600);
  CHECK(price_ratio(curve, 600) == 3'800);
  CHECK(price_ratio(curve, 500) == 5'500);
  CHECK(price_ratio(curve, 650) == 3'200);     // half way from 3,800 to 2,600
  CHECK(price_ratio(curve, 0) == 5'500);       // level below half
  CHECK(price_ratio(curve, 1'500) == 1'000);   // and above whole
  i64 last = k_max_ratio;
  for (i64 coverage = 0; coverage <= 1'100; ++coverage) {
    const i64 ratio = price_ratio(curve, coverage);
    CHECK(ratio <= last);
    last = ratio;
  }
}

TEST_CASE("curve: what is no curve is refused, and a cover is held within its limits") {
  CHECK_FALSE(valid_curve({}));
  const PricePoint rising[] = {{500, 1'000}, {1'000, 2'000}};
  CHECK_FALSE(valid_curve(rising));
  const PricePoint backwards[] = {{1'000, 2'000}, {500, 1'000}};
  CHECK_FALSE(valid_curve(backwards));
  const PricePoint free_goods[] = {{500, 1'000}, {1'000, 0}};
  CHECK_FALSE(valid_curve(free_goods));
  const std::vector<PricePoint> nine(9);
  CHECK_FALSE(valid_curve(nine));

  CHECK(coverage_of(0, 1) == 0);
  CHECK(coverage_of(500'000, 1'000'000) == 500);
  CHECK(coverage_of(k_max_amount, 1) == k_max_ratio);
  CHECK(coverage_of(k_max_amount, k_max_amount) == 1'000);
}

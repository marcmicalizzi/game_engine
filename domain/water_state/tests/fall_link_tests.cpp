// A fall as a link's cases (roadmap W255; docs/subsystems/water_state.md, "A fall as a link"): the
// ring and its split by length on their own, then the two falls of the live-falls grounding ("The
// two cases") between two stepped places, a reach ending at a critical edge and a pool below it.
// Each bound has its derivation beside it.
#include <domain/water_state/fall_link.h>
#include <domain/water_state/water_state.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

using namespace engine;
using water_state::Config;
using water_state::Edge;
using water_state::FallLink;
using water_state::Foot;
using water_state::Inputs;
using water_state::Solver;

namespace {

constexpr f64 k_g = 9.81;
constexpr f64 k_eps = 0x1p-53;  // half an ulp of 1: the unit round-off of a double

// The two cases (live-falls-grounding.md, "The two cases"): the forest stream's 0.10 m^3/s over 3.5
// m falling 2 m into a pool 1 m deep, and a fall of 1 m^3/s over 3 m falling 10 m into 1.5 m.
struct FallCase {
  const char* name;
  f64 discharge;  // m^3/s
  f64 width_m;
  u32 across;  // cells of 0.25 m over the width
  f64 drop_m;
  f64 pool_m;
};
constexpr FallCase k_forest{"the forest stream over 2 m", 0.10, 3.5, 14, 2.0, 1.0};
constexpr FallCase k_tall{"a 10 m fall at 1 m^3/s", 1.0, 3.0, 12, 10.0, 1.5};

// A tick in units of 1/120 s: a world rate of 0.5, 1 and 4 is 1, 2 and 8 units, 0 is 0, so the
// cases' clock counts exactly and only its conversion to seconds rounds.
f64 seconds(u64 units) { return static_cast<f64>(units) / 120.0; }

// Knuth's two-sum: whether a + b is s with nothing lost, in real arithmetic.
// What a + b - s is, to the double nearest: the two-sum's rounded sum less s (exact when the two
// are near) plus what the sum's rounding lost.
f64 two_sum_residual(f64 a, f64 b, f64 s) {
  const f64 t = a + b;
  const f64 b_part = t - a;
  const f64 a_part = t - b_part;
  return (t - s) + ((a - a_part) + (b - b_part));
}

bool sums_exactly(f64 a, f64 b, f64 s) {
  const f64 t = a + b;
  const f64 b_part = t - a;
  const f64 a_part = t - b_part;
  const f64 lost = (a - a_part) + (b - b_part);
  return t == s && lost == 0.0;
}

u64 fnv(u64 hash, f64 value) {
  u64 bits = 0;
  std::memcpy(&bits, &value, sizeof bits);
  for (u32 b = 0; b < 8; ++b) {
    hash ^= (bits >> (8u * b)) & 0xffu;
    hash *= 0x100000001b3ull;
  }
  return hash;
}

// The cases' own account of what should land in a tick, from absolute state time and not from the
// link's windows: each sum lands evenly over its tick moved by the delay. The two agree to the
// rounding of their clocks (the link's windows are chains of at most delay / tick subtractions;
// the case's times one division each), which `bound` below derives.
struct Expected {
  struct Sum {
    f64 volume;
    f64 from_s;
    f64 to_s;
  };
  f64 delay_s = 0.0;
  u64 now_units = 0;
  usize first = 0;
  std::vector<Sum> sums;

  void fill(f64 volume) {
    const f64 now = seconds(now_units);
    sums.push_back({volume, now, now + delay_s});
  }
  f64 lands(u64 tick_units) {
    const f64 t0 = seconds(now_units);
    const f64 t1 = seconds(now_units + tick_units);
    while (first < sums.size() && sums[first].to_s <= t0)
      ++first;
    f64 total = 0.0;
    for (usize n = first; n < sums.size() && sums[n].from_s < t1; ++n) {
      const Sum& s = sums[n];
      const f64 lo = std::max(s.from_s, t0);
      const f64 hi = std::min(s.to_s, t1);
      if (hi > lo) total += s.volume * ((hi - lo) / (s.to_s - s.from_s));
    }
    return total;
  }
  void push(f64 volume, u64 tick_units) {
    if (volume > 0.0 && tick_units > 0)
      sums.push_back({volume, seconds(now_units) + delay_s,
                      seconds(now_units + tick_units) + delay_s});
    now_units += tick_units;
  }
};

}  // namespace

TEST_CASE("water_state: fall link: the two falls land after their delay in state time") {
  // The grounding's figures: 0.64 s and 1.43 s in the air, 38 and 86 ticks at a world rate of 1, 10
  // and 21 at four times. An empty link fed Q t a tick: the first water leaves over the first tick
  // [0, t), lands over [D, D + t), so the first tick to carry any is floor(D / t) (38, 9, 85 and 21
  // counted from 0), carrying ((k + 1) t - D) / t of it; from the next on every tick carries Q t,
  // and Q D is in the air. A link that counted 38 ticks instead of the state time lands the forest
  // stream's fall at four times in tick 38 instead of 9.
  struct Run {
    const FallCase* fall;
    u64 units;
    u32 first;  // the grounding's count, from 0
  };
  const std::array<Run, 4> runs{
      {{&k_forest, 2, 38}, {&k_forest, 8, 9}, {&k_tall, 2, 85}, {&k_tall, 8, 21}}};
  for (const Run& run : runs) {
    const f64 delay = water_state::free_fall_delay_s(run.fall->drop_m, k_g);
    const f64 t = seconds(run.units);
    const f64 v = run.fall->discharge * t;
    FallLink link(delay, water_state::fall_ring_ticks(delay, 1.0));
    REQUIRE(link.valid());
    const u32 want = static_cast<u32>(delay / t);
    const f64 share = (static_cast<f64>(want + 1) * t - delay) / t;
    u32 first = 0;
    bool landed = false;
    f64 first_piece = 0.0;
    f64 worst_steady = 0.0;
    for (u32 k = 0; k < 400; ++k) {
      const f64 r = link.release(t);
      if (!landed && r > 0.0) {
        landed = true;
        first = k;
        first_piece = r;
      }
      if (landed && k > first + 1) worst_steady = std::max(worst_steady, std::fabs(r - v));
      link.push(v, t);
    }
    const f64 in_air = run.fall->discharge * delay;
    INFO(std::string(run.fall->name) << " at " << seconds(run.units) * 60.0 << " times");
    MESSAGE(std::string(run.fall->name) << ": delay " << delay << " s; first water in tick "
                                        << first << " (want " << want << "), " << first_piece / v
                                        << " of a tick's sum (want " << share << "); in the air "
                                        << link.store_m3() << " m^3 against Q D " << in_air);
    CHECK(first == want);
    CHECK(first == run.first);
    // The share: the window's two ends are chains of up to 86 subtractions of numbers under 2 s,
    // within about 5e-15 s, so the share is within 3e-13 of a tick of 1/60 s: 1e-12 holds it.
    CHECK(std::fabs(first_piece - v * share) <= 1e-12 * v);
    // Steady: each tick's water is two pieces of two windows that are chains of at most 87
    // subtractions (2e-14 s), so within 2e-12 of a tick's sum; the store is 87 such sums at most.
    CHECK(worst_steady <= 1e-11 * v);
    CHECK(std::fabs(link.store_m3() - in_air) <= 1e-11 * in_air);
    CHECK(link.ledger().late_m3 == 0.0);
    CHECK(link.ledger().merges == 0u);
  }
}

TEST_CASE("water_state: fall link: the world rate changed in flight, and a rate of 0") {
  // The forest stream's fall, D 0.6386 s. (a) 20 ticks at a rate of 1 (1/3 s), then four times:
  // the first water lands in the tick whose end passes D, 20 + floor((D - 1/3) * 15) = 24, where a
  // count of ticks would land it in 38. (b) 20 ticks at 1, 100 at 0, then 1 again: nothing lands
  // and nothing in the ring moves while the state stands still, and the first water lands in
  // 120 + floor((D - 1/3) * 60) = 138. Every tick of both is held to the case's own account.
  const f64 delay = water_state::free_fall_delay_s(k_forest.drop_m, k_g);
  const auto run = [&](const std::vector<u64>& units, u32& first, f64& worst, bool& still) {
    FallLink link(delay, water_state::fall_ring_ticks(delay, 1.0));
    Expected expected;
    expected.delay_s = delay;
    bool landed = false;
    still = true;
    for (u32 k = 0; k < units.size(); ++k) {
      const f64 t = seconds(units[k]);
      const f64 before = link.store_m3();
      const u32 entries = link.in_flight();
      const f64 want = expected.lands(units[k]);
      const f64 r = link.release(t);
      worst = std::max(worst, std::fabs(r - want));
      if (!landed && r > 0.0) {
        landed = true;
        first = k;
      }
      const f64 v = k_forest.discharge * t;
      link.push(v, t);
      expected.push(v, units[k]);
      if (units[k] == 0) {
        const bool unchanged =
            r == 0.0 && link.store_m3() == before && link.in_flight() == entries;
        still = still && unchanged;
      }
    }
  };
  std::vector<u64> a(20, 2);
  a.resize(80, 8);
  std::vector<u64> b(20, 2);
  b.resize(120, 0);
  b.resize(200, 2);
  u32 first_a = 0;
  u32 first_b = 0;
  f64 worst_a = 0.0;
  f64 worst_b = 0.0;
  bool still_a = true;
  bool still_b = true;
  run(a, first_a, worst_a, still_a);
  run(b, first_b, worst_b, still_b);
  MESSAGE("four times from tick 20: first water in tick " << first_a << " (want 24); held to "
                                                          << worst_a << " m^3");
  MESSAGE("a pause of 100 ticks from tick 20: first water in tick " << first_b
                                                                    << " (want 138); held to "
                                                                    << worst_b << " m^3");
  CHECK(first_a == 24u);
  CHECK(first_b == 138u);
  CHECK(still_b);
  // A tick's sum at four times is Q / 15 = 6.7e-3 m^3; the windows' rounding (the first case's
  // derivation) is within 1e-13 of a sum, 6.7e-16 m^3, so 1e-14 m^3 holds both runs fifteen times
  // over, and a sum landed a tick early or late (1.7e-3 m^3 at the least) is far outside it.
  CHECK(worst_a <= 1e-14);
  CHECK(worst_b <= 1e-14);
}

TEST_CASE("water_state: fall link: an entry's pieces add up to its sum to the bit") {
  // A woken ring (one entry, its window the whole delay) released over ticks of every length the
  // cases use and two they do not (a rate of 3 and of 0.25): at every release the piece and what
  // stays in the air add up to what was in the air before, exactly in real arithmetic (two-sum),
  // until nothing is left. A split that kept left - share * left as what stays, without forming the
  // piece from it, would be exact only where that subtraction does not round.
  const f64 delay = water_state::free_fall_delay_s(k_tall.drop_m, k_g);
  FallLink link(delay, 8);
  REQUIRE(link.fill(0.0864197530864));
  const f64 volume = link.store_m3();
  const std::array<f64, 7> rates{1.0, 0.5, 3.0, 0.0, 4.0, 0.25, 1.0};
  u32 releases = 0;
  u32 inexact = 0;
  f64 worst_residual = 0.0;
  f64 landed = 0.0;
  for (u32 k = 0; k < 2000 && link.in_flight() > 0; ++k) {
    const f64 before = link.store_m3();
    const f64 piece = link.release(rates[k % rates.size()] / 60.0);
    const f64 after = link.store_m3();
    if (piece > 0.0) ++releases;
    if (!sums_exactly(piece, after, before)) {
      ++inexact;
      worst_residual = std::max(worst_residual, std::fabs(two_sum_residual(piece, after, before)));
    }
    landed += piece;
  }
  MESSAGE(releases << " pieces, " << inexact << " of them not adding to what was held; the "
                   << "largest residual " << worst_residual << " m^3; landed " << landed << " of "
                   << volume);
  CHECK(inexact == 0u);
  CHECK(link.in_flight() == 0u);
  CHECK(link.store_m3() == 0.0);
  CHECK(releases >= 2u);
  // The pieces' sum, rounded once a piece: within releases ulps of the volume.
  CHECK(std::fabs(landed - volume) <= static_cast<f64>(releases) * 2.0 * k_eps * volume);
}

TEST_CASE(
    "water_state: fall link: water never lands in the tick it left; a tick longer than the delay "
    "lands it in the next, counted late") {
  // A delay of 0.01 s under ticks of 1/60 s (a fall of 0.5 mm, or a world rate of 60 over 0.64 s):
  // the sum pushed after the first tick lands over [0.01 - 1/60, 0.01) from the next tick's start,
  // so all of it lands in the next tick, and the 0.0066667 s of it that was due before that tick
  // began, 0.4 of the sum, is counted late.
  FallLink link(0.01, 4);
  const f64 t = 1.0 / 60.0;
  CHECK(link.release(t) == 0.0);
  REQUIRE(link.push(0.5, t));
  CHECK(link.release(0.0) == 0.0);  // a rate of 0 lands nothing, even overdue water
  CHECK(link.release(t) == 0.5);
  CHECK(std::fabs(link.ledger().late_m3 - 0.2) <= 1e-15);
  CHECK(link.in_flight() == 0u);
}

TEST_CASE("water_state: fall link: a full ring merges its newest entries and keeps the water") {
  // A delay of 0.0537 s under ticks of 1/120 s (6.44 ticks) wants floor(6.44) + 2 = 8 entries; a
  // ring of 4 merges. 30 sums are pushed, then the ring is released empty. Held: the account in ==
  // out + store + roundoff to the bound below, where every rounding of the link's is counted;
  // nothing lands
  // before the first sum's window, [D, D + t), which falls in tick 6; everything has landed by the
  // tick in which the last sum's window ends, 30 + 7 = 37 (a merged window never ends later than
  // its newest sum's); merges counted.
  FallLink link(0.0537, 4);
  REQUIRE(water_state::fall_ring_ticks(0.0537, 0.5) == 8u);
  const f64 t = 1.0 / 120.0;
  u32 first = 1000;
  u32 last = 0;
  f64 in = 0.0;
  // Every sum pushed less every sum landed, carried with Neumaier's compensation so that the
  // account's own rounding is of the second order.
  f64 exact_sum = 0.0;
  f64 exact_carry = 0.0;
  const auto keep = [&](f64 x) {
    const f64 s = exact_sum + x;
    exact_carry += std::fabs(exact_sum) >= std::fabs(x) ? (exact_sum - s) + x : (x - s) + exact_sum;
    exact_sum = s;
  };
  for (u32 k = 0; k < 50; ++k) {
    const f64 r = link.release(t);
    keep(-r);
    if (r > 0.0) {
      first = std::min(first, k);
      last = k;
    }
    if (k < 30) {
      const f64 v = 0.001 * static_cast<f64>(k + 1) / 7.0;
      REQUIRE(link.push(v, t));
      keep(v);
      in += v;
    }
  }
  const auto& l = link.ledger();
  keep(-l.roundoff_m3);
  const f64 account = exact_sum + exact_carry;
  MESSAGE(l.merges << " merges; first water in tick " << first << ", last in " << last
                   << "; account " << account << " of " << in << "; roundoff " << l.roundoff_m3);
  CHECK(l.merges > 0u);
  CHECK(first >= 6u);
  CHECK(last <= 37u);
  CHECK(link.in_flight() == 0u);
  CHECK(link.store_m3() == 0.0);
  // The bound the merges allow, by hand. A merge's sum and a release's pieces are two-summed and
  // their losses counted, and a split is exact, so in real arithmetic sum pushed = sum landed +
  // the losses. What remains is second order: the losses' own sum (at most 30 merges and three
  // additions in each of 50 releases, 180 terms, each under 2^-53 of the 0.066 m^3, so partial
  // sums under 180 * 2^-53 of it, rounding within 180^2 * 2^-106 of it) and the compensated
  // account's (80 terms of at most 0.066 m^3, within 4 * 80 * 2^-106 of their 0.13 m^3). Both
  // under 1e5 * 2^-106 * in, about 8e-29 m^3: one rounding left uncounted, an ulp of a sum of
  // 1e-3 m^3 or more (2e-19 m^3), is ten orders over it.
  CHECK(std::fabs(account) <= 1e5 * k_eps * k_eps * in);
  // The merges' rounding counted to the bit: a ring of 2 holding 0.5 and 1.0 takes two sums of
  // 2^-53 into its newest entry; 1 + 2^-53 rounds to 1 (the tie goes to the even), so each merge
  // loses 2^-53 and roundoff_m3 is 2^-52 exactly. A merge that counted no rounding leaves it 0.
  FallLink full(1.0, 2);
  REQUIRE(full.push(0.5, t));
  REQUIRE(full.push(1.0, t));
  REQUIRE(full.push(k_eps, t));
  REQUIRE(full.push(k_eps, t));
  CHECK(full.ledger().merges == 2u);
  CHECK(full.ledger().roundoff_m3 == 2.0 * k_eps);
  CHECK(full.store_m3() == 1.5);
}

TEST_CASE(
    "water_state: fall link: a woken link delivers the solved discharge from its first tick") {
  // A wake fills the empty ring with Q D landing over the next delay, the baked answer's water in
  // the air, so with the lip passing Q every tick carries Q t from the first; a save drops what is
  // in the air and counts it; a fill on a ring that holds water is refused. Each tick's water is
  // within 1e-11 of Q t: the fill's window is a chain of up to 39 subtractions of numbers under 1 s
  // (39 ulps of 1 s), a share of its 38 ticks' worth, so 39 * 38 * 2.2e-16 = 3.3e-13 of a tick.
  const f64 delay = water_state::free_fall_delay_s(k_forest.drop_m, k_g);
  FallLink link(delay, water_state::fall_ring_ticks(delay, 1.0));
  const f64 q = k_forest.discharge;
  const f64 t = 1.0 / 60.0;
  REQUIRE(link.fill(q));
  CHECK(link.store_m3() == q * delay);
  CHECK(link.ledger().filled_m3 == q * delay);
  f64 worst = 0.0;
  for (u32 k = 0; k < 200; ++k) {
    worst = std::max(worst, std::fabs(link.release(t) - q * t));
    link.push(q * t, t);
  }
  MESSAGE("every tick within " << worst << " m^3 of Q t = " << q * t);
  CHECK(worst <= 1e-11 * q * t);
  CHECK_FALSE(link.fill(q));
  const f64 held = link.store_m3();
  CHECK(link.drop() == held);
  CHECK(link.ledger().dropped_m3 == held);
  CHECK(link.in_flight() == 0u);
  CHECK(link.release(t) == 0.0);
  CHECK(link.fill(q));
}

TEST_CASE("water_state: fall link: what is no fall, and what a link refuses, are counted") {
  // A far end as high as the near one, or higher, has no delay, and a link made with none is not
  // valid: it refuses every sum and counts it. A negative sum (water the critical edge passed into
  // the place above) is not taken and is counted apart. The forest stream's 2 m is a free fall at
  // critical depth 0.044 m (H >= 3 d_c), a 0.1 m step is not. The critical relation inverts the
  // critical depth: sqrt(g) (2E/3)^(3/2) at E = 1.5 d_c is q.
  CHECK(water_state::free_fall_delay_s(0.0, k_g) == 0.0);
  CHECK(water_state::free_fall_delay_s(-1.0, k_g) == 0.0);
  FallLink none(water_state::free_fall_delay_s(-1.0, k_g), 8);
  CHECK_FALSE(none.valid());
  CHECK_FALSE(none.push(0.25, 1.0 / 60.0));
  CHECK(none.ledger().refused_m3 == 0.25);
  // A face of 8 m run by a film at 2.4 m/s: 8 / 2.4 s; a film with no speed has no delay.
  CHECK(water_state::film_delay_s(8.0, 2.4) == 8.0 / 2.4);
  CHECK(water_state::film_delay_s(8.0, 0.0) == 0.0);
  CHECK(none.release(1.0 / 60.0) == 0.0);
  CHECK_FALSE(none.fill(0.1));
  FallLink link(0.5, 8);
  CHECK_FALSE(link.push(-0.125, 1.0 / 60.0));
  CHECK(link.ledger().backflow_m3 == 0.125);
  CHECK_FALSE(link.push(0.125, 0.0));
  CHECK(link.ledger().refused_m3 == 0.125);
  CHECK(link.ledger().in_m3 == 0.0);
  const f64 q = k_forest.discharge / k_forest.width_m;
  const f64 hc = std::cbrt(q * q / k_g);
  CHECK(water_state::is_free_fall(k_forest.drop_m, hc));
  CHECK_FALSE(water_state::is_free_fall(0.1, hc));
  CHECK(std::fabs(water_state::critical_discharge_m2_per_s(1.5 * hc, k_g) - q) <= 1e-14);
  // The ring for the forest stream's fall at a lowest rate of 1/4: floor(0.6386 * 240) + 2.
  CHECK(water_state::fall_ring_ticks(water_state::free_fall_delay_s(2.0, k_g), 0.25) == 155u);
}

TEST_CASE("water_state: fall link: a pool's feet are added by their ids, never the list's order") {
  // Three falls landing in one cell, rates 1 and two of 2^-53: added in list order the cell's sum
  // is 1 or 1 + 2^-52 (the two small ones together survive, one at a time they round away), so the
  // list's order would show; by id (3, 7, 11) it is 1 whatever the order. Every order of the three
  // gives the same bytes in every cell; a shared id and a cell past the array are refused.
  const std::array<u32, 1> nine{9};
  const std::array<u32, 2> more{9, 2};
  const Foot a{7, nine, 1.0};
  const Foot b{3, more, 2.0 * 0x1p-53};
  const Foot c{11, nine, 0x1p-53};
  const f64 list_abc = (1.0 + 0x1p-53) + 0x1p-53;
  const f64 list_bca = (0x1p-53 + 0x1p-53) + 1.0;
  const bool order_shows = list_abc != list_bca;
  CHECK(order_shows);
  const std::array<std::array<Foot, 3>, 6> orders{{{a, b, c},
                                                   {a, c, b},
                                                   {b, a, c},
                                                   {b, c, a},
                                                   {c, a, b},
                                                   {c, b, a}}};
  std::vector<f64> first(16, 0.0);
  REQUIRE(water_state::add_foot_sources(orders[0], 1.0, 1.0, first));
  CHECK(first[9] == 1.0);
  CHECK(first[2] == 0x1p-53);
  bool same = true;
  for (const auto& order : orders) {
    std::vector<f64> source(16, 0.0);
    REQUIRE(water_state::add_foot_sources(order, 1.0, 1.0, source));
    same = same && std::memcmp(source.data(), first.data(), 16 * sizeof(f64)) == 0;
  }
  CHECK(same);
  std::vector<f64> source(16, 0.0);
  const std::array<Foot, 2> twins{a, Foot{7, nine, 0.5}};
  CHECK_FALSE(water_state::add_foot_sources(twins, 1.0, 1.0, source));
  const std::array<u32, 1> outside{16};
  const std::array<Foot, 1> stray{Foot{1, outside, 0.5}};
  CHECK_FALSE(water_state::add_foot_sources(stray, 1.0, 1.0, source));
  const std::array<Foot, 1> nowhen{Foot{1, nine, 0.5}};
  CHECK_FALSE(water_state::add_foot_sources(nowhen, 0.0, 1.0, source));
  bool untouched = true;
  for (const f64 s : source)
    untouched = untouched && s == 0.0;
  CHECK(untouched);
}

TEST_CASE("water_state: fall link: the same bytes twice and on every toolchain") {
  // 400 ticks of rates 1, 1, 4, 0, 0.5 and 1 in turn, sums made from integers, a ring sized for a
  // rate of 0.5: the landed water's bytes and the ledger's, hashed, the same twice, and the number
  // MSVC gives pinned so the Linux compilers are held to it (only + - * / and sqrt, contraction
  // off: water_state.md, "Determinism").
  const auto run = [] {
    const f64 delay = water_state::free_fall_delay_s(k_forest.drop_m, k_g);
    FallLink link(delay, water_state::fall_ring_ticks(delay, 0.5));
    const std::array<u64, 6> units{2, 2, 8, 0, 1, 2};
    u64 hash = 14695981039346656037ull;
    for (u32 k = 0; k < 400; ++k) {
      const f64 t = seconds(units[k % units.size()]);
      hash = fnv(hash, link.release(t));
      link.push(static_cast<f64>(1u + (k * 37u) % 101u) * 1.0e-5, t);
    }
    const auto& l = link.ledger();
    for (const f64 v : {l.in_m3, l.out_m3, l.late_m3, link.store_m3()})
      hash = fnv(hash, v);
    return hash;
  };
  const u64 one = run();
  CHECK(one == run());
  constexpr u64 k_pinned = 16436265255046750564ull;  // MSVC 14.51, 2026-12-16
  if (one != k_pinned) MESSAGE("replacement: constexpr u64 k_pinned = " << one << "ull;");
  CHECK(one == k_pinned);
}

// ---- the two falls between two stepped places --------------------------------------------------

namespace {

constexpr f64 k_cell_m = 0.25;
constexpr f64 k_slope = 2e-4;
constexpr f64 k_manning = 0.04;
constexpr u32 k_reach = 64;  // 16 m above the lip
constexpr u32 k_pool = 24;   // 6 m below the foot

// The hydrostatic drawdown to a brink on a wide channel, as edge_tests.cpp's (the gradually varied
// flow's M2 profile, Chow 1959, ch. 9), for any discharge a metre: the distance upstream of the
// brink against the depth, from critical depth towards the normal depth, by Simpson's rule in h.
struct Drawdown {
  std::vector<f64> depth;
  std::vector<f64> distance;
  f64 at(f64 d) const {
    if (d <= distance.front()) return depth.front();
    const auto it = std::lower_bound(distance.begin(), distance.end(), d);
    if (it == distance.end()) return depth.back();
    const usize i = static_cast<usize>(it - distance.begin());
    const f64 s = (d - distance[i - 1]) / (distance[i] - distance[i - 1]);
    return depth[i - 1] + s * (depth[i] - depth[i - 1]);
  }
};

Drawdown drawdown(f64 q) {
  const f64 hc = std::cbrt(q * q / k_g);
  const f64 hn = std::pow(q * k_manning / std::sqrt(k_slope), 0.6);
  const auto integrand = [&](f64 h) {
    const f64 fr2 = q * q / (k_g * h * h * h);
    const f64 sf = k_manning * k_manning * q * q / std::pow(h, 10.0 / 3.0);
    return (1.0 - fr2) / (sf - k_slope);
  };
  Drawdown d;
  const u32 steps = 20000;
  const f64 top = hn * (1.0 - 1e-6);
  const f64 dh = (top - hc) / steps;
  d.depth.push_back(hc);
  d.distance.push_back(0.0);
  f64 x = 0.0;
  for (u32 i = 0; i < steps; ++i) {
    const f64 h0 = hc + i * dh;
    x += dh / 6.0 * (integrand(h0) + 4.0 * integrand(h0 + 0.5 * dh) + integrand(h0 + dh));
    d.depth.push_back(h0 + dh);
    d.distance.push_back(x);
  }
  return d;
}

struct Place {
  Config config;
  std::vector<f64> bed;
  std::vector<f64> manning;
  std::vector<f64> source;
  Inputs in;
  std::unique_ptr<Solver> solver;
};

// The reach above the lip: 16 m falling east at 2e-4, n 0.04, walls at its banks, a flux edge of
// the fall's discharge west and a critical edge east (the lip), started on the drawdown with the
// discharge in every cell, as a woken tile starts from the baked answer.
void build_reach(Place& p, const FallCase& fall) {
  const f64 q = fall.discharge / fall.width_m;
  const Drawdown profile = drawdown(q);
  p.config.nx = k_reach;
  p.config.ny = fall.across;
  p.config.cell_m = k_cell_m;
  p.config.gravity = k_g;
  p.config.edges.west = Edge::flux;
  p.config.edges.east = Edge::critical;
  p.solver = std::make_unique<Solver>(p.config);
  const u32 cells = k_reach * fall.across;
  p.bed.assign(cells, 0.0);
  p.manning.assign(cells, k_manning);
  auto h = p.solver->depth();
  auto hu = p.solver->momentum_x();
  const f64 length = k_reach * k_cell_m;
  for (u32 y = 0; y < fall.across; ++y)
    for (u32 x = 0; x < k_reach; ++x) {
      const u32 i = y * k_reach + x;
      const f64 d = length - (x + 0.5) * k_cell_m;
      p.bed[i] = k_slope * d;
      h[i] = profile.at(d);
      hu[i] = q;
    }
  p.in.bed_m = p.bed;
  p.in.manning = p.manning;
  p.in.edge_discharge_m3_per_s[0] = fall.discharge;
}

// The pool below: 6 m of flat bed under the fall's depth of water, walls but east, where a stage
// edge holds the pool's level and passes on what the fall brings; the source is the feet's.
void build_pool(Place& p, const FallCase& fall) {
  p.config.nx = k_pool;
  p.config.ny = fall.across;
  p.config.cell_m = k_cell_m;
  p.config.gravity = k_g;
  p.config.edges.east = Edge::stage;
  p.solver = std::make_unique<Solver>(p.config);
  const u32 cells = k_pool * fall.across;
  p.bed.assign(cells, 0.0);
  p.manning.assign(cells, k_manning);
  p.source.assign(cells, 0.0);
  auto h = p.solver->depth();
  for (u32 i = 0; i < cells; ++i)
    h[i] = fall.pool_m;
  p.in.bed_m = p.bed;
  p.in.manning = p.manning;
  p.in.source_m_per_s = p.source;
  p.in.edge_level_m[1] = fall.pool_m;
}

struct Coupled {
  const FallCase* fall = nullptr;
  f64 delay_s = 0.0;
  Place reach;
  Place pool;
  std::unique_ptr<FallLink> link;
  std::vector<u32> landing;
  Expected expected;
  f64 reach_initial = 0.0;
  f64 pool_initial = 0.0;
  f64 worst_off = 0.0;  // the largest |landed - the case's account| over every tick, m^3
  f64 scale = 0.0;      // the largest sum the link held as one entry, m^3
  u64 tick_count = 0;
  // A window's sums, for the lip's relation.
  f64 window_lip = 0.0;
  f64 window_energy = 0.0;
  u64 window_ticks = 0;
};

// The foot: the column of pool cells at the projectile's landing distance, v_b sqrt(2H/g) with the
// brink's speed v_b = q / (0.715 d_c) (the grounding's "The foot"): 0.59 m (column 2) on the forest
// stream, 2.96 m (column 11) on the tall fall.
void build(Coupled& c, const FallCase& fall) {
  c.fall = &fall;
  c.delay_s = water_state::free_fall_delay_s(fall.drop_m, k_g);
  build_reach(c.reach, fall);
  build_pool(c.pool, fall);
  c.link = std::make_unique<FallLink>(c.delay_s, water_state::fall_ring_ticks(c.delay_s, 0.5));
  const f64 q = fall.discharge / fall.width_m;
  const f64 hc = std::cbrt(q * q / k_g);
  const f64 landing_m = q / (0.715 * hc) * c.delay_s;
  const u32 column = static_cast<u32>(landing_m / k_cell_m);
  for (u32 y = 0; y < fall.across; ++y)
    c.landing.push_back(y * k_pool + column);
  c.expected.delay_s = c.delay_s;
  c.reach_initial = c.reach.solver->surface_volume_m3();
  c.pool_initial = c.pool.solver->surface_volume_m3();
}

// One tick: what lands, from the ring; the two places stepped; the lip's sum into the ring. Read
// before the step and written after it, so the two places' steps do not depend on each other's.
void tick(Coupled& c, u64 units, bool window) {
  const f64 t = seconds(units);
  const f64 want = c.expected.lands(units);
  const f64 landed = c.link->release(t);
  c.worst_off = std::max(c.worst_off, std::fabs(landed - want));
  std::fill(c.pool.source.begin(), c.pool.source.end(), 0.0);
  const Foot foot{1, c.landing, landed};
  REQUIRE(water_state::add_foot_sources(std::span<const Foot>(&foot, 1), t,
                                        k_cell_m * k_cell_m, c.pool.source));
  const f64 before = c.reach.solver->ledger().edge_out_m3[1];
  if (units > 0) {
    c.pool.solver->advance(c.pool.in, t);
    c.reach.solver->advance(c.reach.in, t);
  }
  const f64 lip = c.reach.solver->ledger().edge_out_m3[1] - before;
  c.link->push(lip, t);
  c.expected.push(lip > 0.0 ? lip : 0.0, units);
  c.scale = std::max(c.scale, lip);
  ++c.tick_count;
  if (window) {
    c.window_lip += lip;
    const auto h = c.reach.solver->depth();
    const auto hu = c.reach.solver->momentum_x();
    f64 energy = 0.0;
    for (u32 y = 0; y < c.fall->across; ++y) {
      const u32 i = y * k_reach + k_reach - 1;
      const f64 u = h[i] > 0.0 ? hu[i] / h[i] : 0.0;
      energy += h[i] + u * u / (2.0 * k_g);
    }
    c.window_energy += energy / c.fall->across;
    ++c.window_ticks;
  }
}

void ticks(Coupled& c, u64 units, u32 count, bool window = false) {
  for (u32 k = 0; k < count; ++k)
    tick(c, units, window);
}

// The whole chain's water (derived on water_state.md, "A fall as a link"): the reach, the air, the
// pool and what left by their open edges, against what they started with and what a wake put in
// the air, with every count of the link's and the clamps' round-off.
f64 chain_account(const Coupled& c, f64& involved) {
  const auto& r = c.reach.solver->ledger();
  const auto& p = c.pool.solver->ledger();
  const auto& l = c.link->ledger();
  const f64 held = c.reach.solver->surface_volume_m3() + c.link->store_m3() +
                   c.pool.solver->surface_volume_m3() + r.edge_out_m3[0] + p.edge_out_m3[1] +
                   l.refused_m3 + l.dropped_m3 + l.roundoff_m3;
  const f64 given = c.reach_initial + c.pool_initial + l.filled_m3 + l.backflow_m3 +
                    r.roundoff_m3 + p.roundoff_m3;
  involved = c.reach_initial + c.pool_initial + std::fabs(r.edge_out_m3[0]) +
             std::fabs(p.edge_out_m3[1]) + l.in_m3 + l.filled_m3;
  return held - given;
}

void run_fall(const FallCase& fall) {
  // Each fall, in the order of the row: woken (the ring filled with Q D) and stepped until the
  // reach has settled (below); 10 s in which the lip is held to what came in and what landed to
  // what left, and the lip's sums are read against the critical relation at its specific energy;
  // the inflow cut to nothing for 20 s and raised to ten times for 20 s; 3 s at four times the
  // world rate, 60 ticks at a rate of 0, 5 s at half; a save that drops the air and a load that
  // fills it again; 2 s more. Held at every tick: what lands is what the case's own account of the
  // pushed sums says, within 1e-10 of the largest (the link's windows and the case's clock round
  // within 3e-12 of a sum, Expected above, ten ticks of entries at most: 1e-10 is three times
  // that). Held at the end: no water made or lost over the whole chain within 18 n ulps of the
  // water involved, n the ticks (n ticks and about 2 n steps of sums, each within 2^-53, three sums
  // chained: 9 n ulps, doubled); the ring never merged.
  Coupled c;
  build(c, fall);
  REQUIRE(c.link->valid());
  REQUIRE(c.link->fill(fall.discharge));
  c.expected.fill(fall.discharge * c.delay_s);
  // A woken link's first tick carries Q t: the estimate is two roundings from it and the split
  // moves it by at most half an ulp of what the ring holds, Q D.
  {
    const f64 t = seconds(2);
    const f64 want = c.expected.lands(2);
    const f64 first = c.link->release(t);
    const f64 slack = (4.0 * fall.discharge * t + fall.discharge * c.delay_s) * k_eps;
    CHECK(std::fabs(first - fall.discharge * t) <= slack);
    c.worst_off = std::max(c.worst_off, std::fabs(first - want));
    // The rest of the first tick as tick() would do it, the release already taken.
    std::fill(c.pool.source.begin(), c.pool.source.end(), 0.0);
    const Foot foot{1, c.landing, first};
    REQUIRE(water_state::add_foot_sources(std::span<const Foot>(&foot, 1), t,
                                          k_cell_m * k_cell_m, c.pool.source));
    const f64 before = c.reach.solver->ledger().edge_out_m3[1];
    c.pool.solver->advance(c.pool.in, t);
    c.reach.solver->advance(c.reach.in, t);
    const f64 lip = c.reach.solver->ledger().edge_out_m3[1] - before;
    c.link->push(lip, t);
    c.expected.push(lip > 0.0 ? lip : 0.0, 2);
    c.scale = std::max(c.scale, std::max(lip, fall.discharge * c.delay_s));
    ++c.tick_count;
  }
  // The settle, derived rather than timed. The reach is a store S behind a critical outlet whose
  // discharge goes as the head's 3/2 power while S goes about as the head, so it relaxes as
  // exp(-t / tau) with tau = S / (1.5 Q) (about 33 s on the forest stream's 5 m^3, 12 s on the tall
  // fall's 18 m^3). Settled: the reach's volume changes by under a thousandth of Q over a second,
  // so it passes on all but that of what it takes. From an offset as large as S itself the rate
  // S / tau falls to that after tau ln(S / (1e-3 Q tau)) = tau ln(1500) = 7.3 tau, the ceiling;
  // started on its drawdown, the reach settles well inside it, and a reach that does not fails
  // here, out loud.
  const f64 tau_s = c.reach_initial / (1.5 * fall.discharge);
  const u32 ceiling_s = static_cast<u32>(std::ceil(tau_s * std::log(1500.0))) + 2;
  const f64 settled = 1e-3 * fall.discharge;  // m^3 over a second
  u32 settle_s = 0;
  f64 change = 0.0;
  while (settle_s < ceiling_s) {
    const f64 before = c.reach.solver->surface_volume_m3();
    ticks(c, 2, 60);
    ++settle_s;
    change = std::fabs(c.reach.solver->surface_volume_m3() - before);
    if (change < settled) break;
  }
  MESSAGE(std::string(fall.name) << ": settled after " << settle_s << " s (tau " << tau_s
                                 << " s, ceiling " << ceiling_s << " s); the reach's volume moved "
                                 << change << " m^3 in the last second against " << settled);
  REQUIRE(change < settled);
  const f64 in_before = -c.reach.solver->ledger().edge_out_m3[0];
  const f64 taken_before = c.link->ledger().in_m3;
  const f64 landed_before = c.link->ledger().out_m3;
  ticks(c, 2, 600, true);
  // Settled, the volume's rate stays under the settle's bound (it decays and does not rise), so
  // over the window the lip passes what the flux edge put in within a thousandth of Q a second,
  // and what lands, the lip's water a delay earlier, differs from what the lip passed only by the
  // two delay-long ends: within 2e-3 Q D, with 1e-10 of a sum for the link's own rounding.
  const f64 window_s = seconds(2) * static_cast<f64>(c.window_ticks);
  const f64 put_in = -c.reach.solver->ledger().edge_out_m3[0] - in_before;
  const f64 taken = c.link->ledger().in_m3 - taken_before;
  const f64 landed = c.link->ledger().out_m3 - landed_before;
  MESSAGE(std::string(fall.name) << ": over " << window_s << " s the flux edge put in " << put_in
                                 << " m^3 (Q t " << fall.discharge * window_s
                                 << "), the lip passed " << c.window_lip << ", the link took "
                                 << taken << " and landed "
                                 << landed);
  CHECK(std::fabs(c.window_lip - put_in) <= settled * window_s);
  CHECK(std::fabs(taken - c.window_lip) <= 1e-10 * c.scale);  // no lip sum refused or backflow
  CHECK(std::fabs(landed - taken) <= 2.0 * settled * c.delay_s + 1e-10 * c.scale);
  // The lip's discharge against the critical relation at the window's mean specific energy over
  // the lip's cells: the critical edge's own local law, which would hold with the link taken away;
  // the settle and the sums above are what hold the chain. The bound is the edge's own (W251's
  // case holds the brink's depth within 5 % of critical depth) carried through q's 3/2 power:
  // (1.05)^(3/2) - 1 = 7.6 %. W251's channel measured 0.46 % on the depth, 0.7 % on q.
  const f64 q_lip = c.window_lip / (window_s * fall.width_m);
  const f64 energy = c.window_energy / static_cast<f64>(c.window_ticks);
  const f64 q_critical = water_state::critical_discharge_m2_per_s(energy, k_g);
  MESSAGE(std::string(fall.name) << ": the lip passes " << q_lip << " m^2/s, the critical relation "
                                 << q_critical << " at E " << energy << " m, off "
                                 << (q_lip / q_critical - 1.0) * 100.0 << " %; Q "
                                 << q_lip * fall.width_m << " against " << fall.discharge);
  CHECK(std::fabs(q_lip - q_critical) <= 0.076 * q_critical);
  c.reach.in.edge_discharge_m3_per_s[0] = 0.0;
  ticks(c, 2, 1200);
  MESSAGE("dry for 20 s: " << c.link->store_m3() << " m^3 in the air");
  c.reach.in.edge_discharge_m3_per_s[0] = 10.0 * fall.discharge;
  ticks(c, 2, 1200);
  MESSAGE("ten times for 20 s: " << c.link->store_m3() << " m^3 in the air against 10 Q D "
                                 << 10.0 * fall.discharge * c.delay_s);
  ticks(c, 8, 45);
  {
    const u64 reach_hash = c.reach.solver->state_hash();
    const u64 pool_hash = c.pool.solver->state_hash();
    const f64 held = c.link->store_m3();
    const f64 out = c.link->ledger().out_m3;
    ticks(c, 0, 60);
    // The two hashes hold this case's own skip of a tick of no length (tick() steps no place at a
    // rate of 0); the store and the out hold the link.
    CHECK(c.reach.solver->state_hash() == reach_hash);
    CHECK(c.pool.solver->state_hash() == pool_hash);
    CHECK(c.link->store_m3() == held);
    CHECK(c.link->ledger().out_m3 == out);
  }
  ticks(c, 1, 600);
  {
    const f64 held = c.link->store_m3();
    CHECK(c.link->drop() == held);
    REQUIRE(c.link->fill(fall.discharge));
    // The case's account drops the same water: everything not yet landed leaves it.
    Expected fresh;
    fresh.delay_s = c.delay_s;
    fresh.now_units = c.expected.now_units;
    c.expected = fresh;
    c.expected.fill(fall.discharge * c.delay_s);
  }
  ticks(c, 2, 120);
  f64 involved = 0.0;
  const f64 account = chain_account(c, involved);
  const auto& l = c.link->ledger();
  MESSAGE(std::string(fall.name) << ": " << c.tick_count << " ticks; landed held to " << c.worst_off
                                 << " m^3 of sums up to " << c.scale << "; the chain's account "
                                 << account << " of " << involved << " m^3; in " << l.in_m3
                                 << ", out " << l.out_m3 << ", filled " << l.filled_m3
                                 << ", dropped " << l.dropped_m3 << ", backflow " << l.backflow_m3
                                 << ", late " << l.late_m3);
  CHECK(c.worst_off <= 1e-10 * c.scale);
  CHECK(std::fabs(account) <= 18.0 * static_cast<f64>(c.tick_count) * k_eps * involved);
  CHECK(l.refused_m3 == 0.0);
  CHECK(l.merges == 0u);
  CHECK(l.late_m3 == 0.0);
  // The pool took what landed: its sources' sum against the link's out, each tick's rate times its
  // sub-steps' lengths (at most 8 a tick at four times, so (8 + 4) n ulps, doubled).
  CHECK(std::fabs(c.pool.solver->ledger().source_m3 - l.out_m3) <=
        24.0 * static_cast<f64>(c.tick_count) * k_eps * l.out_m3);
}

}  // namespace

TEST_CASE("water_state: fall link: the forest stream over a 2 m drop, between two live places") {
  run_fall(k_forest);
}

TEST_CASE("water_state: fall link: a 10 m fall at 1 m^3/s, between two live places") {
  run_fall(k_tall);
}

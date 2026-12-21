// LOD tier assignment (docs/plan/05-simulation.md §5.4): the observer function, hysteresis, the
// per-tick rate limits, deterministic change order, and independence from the worker count.

#include "../src/tier_scoring.h"

#include <core/containers/vector.h>
#include <core/jobs/job_system.h>
#include <domain/sim/tiers.h>

#include <doctest/doctest.h>

#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <vector>

using namespace engine;
using namespace engine::sim;

namespace {

TierParams four_tiers() {
  TierParams params;
  params.tier_count = 4;
  params.boundaries[0] = 32.0f;
  params.boundaries[1] = 128.0f;
  params.boundaries[2] = 1024.0f;
  params.hysteresis = 0.25f;
  params.max_promotions = 1'000'000;
  params.max_demotions = 1'000'000;
  return params;
}

struct Population {
  Vector<WorldPos> positions;
  Vector<f32> importance;
  Vector<u8> tiers;

  void add(WorldPos position, f32 weight, u8 tier) {
    positions.push_back(position);
    importance.push_back(weight);
    tiers.push_back(tier);
  }

  TierInput input() {
    TierInput in;
    in.positions = std::span<const WorldPos>(positions.data(), positions.size());
    in.importance = std::span<const f32>(importance.data(), importance.size());
    in.tiers = std::span<u8>(tiers.data(), tiers.size());
    return in;
  }
};

// A deterministic spread, so every run of these tests sees the same world.
Population spread(u32 count) {
  Population population;
  u64 state = 0x243F6A8885A308D3ull;
  for (u32 i = 0; i < count; ++i) {
    state = state * 6364136223846793005ull + 1442695040888963407ull;
    const f64 x = static_cast<f64>((state >> 33) % 4096u);
    state = state * 6364136223846793005ull + 1442695040888963407ull;
    const f64 z = static_cast<f64>((state >> 33) % 4096u);
    const f32 weight = 1.0f + static_cast<f32>(i % 4u);
    population.add(WorldPos{x, 0.0, z}, weight, 3);
  }
  return population;
}

}  // namespace

TEST_CASE("tiers: the score is the minimum over observers of distance over weight and importance") {
  ObserverSet observers;
  observers.add(WorldPos{0.0, 0.0, 0.0}, 1.0f);
  observers.add(WorldPos{1000.0, 0.0, 0.0}, 1.0f);
  const TierParams params = four_tiers();

  // Equidistant from both observers: the minimum is either, and it is 500.
  CHECK(TierAssignment::score(WorldPos{500.0, 0.0, 0.0}, 1.0f, observers, params) ==
        doctest::Approx(500.0f));
  // Near the second observer: the first one does not get a say.
  CHECK(TierAssignment::score(WorldPos{990.0, 0.0, 0.0}, 1.0f, observers, params) ==
        doctest::Approx(10.0f));
  // Importance divides the distance, so an important entity is "nearer" to every observer.
  CHECK(TierAssignment::score(WorldPos{200.0, 0.0, 0.0}, 4.0f, observers, params) ==
        doctest::Approx(50.0f));
  // So does a heavier observer.
  ObserverSet heavy;
  heavy.add(WorldPos{0.0, 0.0, 0.0}, 2.0f);
  CHECK(TierAssignment::score(WorldPos{200.0, 0.0, 0.0}, 1.0f, heavy, params) ==
        doctest::Approx(100.0f));
  // With nobody watching, everything falls to the last tier.
  ObserverSet nobody;
  CHECK(TierAssignment::tier_of(TierAssignment::score(WorldPos{}, 1.0f, nobody, params), params) ==
        3);
}

TEST_CASE("tiers: hysteresis stops a crowd on a boundary from thrashing") {
  ObserverSet observers;
  observers.add(WorldPos{0.0, 0.0, 0.0}, 1.0f);
  TierParams params = four_tiers();  // boundary 0 at 32, widened to 40 by 25% hysteresis

  Population population;
  population.add(WorldPos{31.0, 0.0, 0.0}, 1.0f, 3);
  TierAssignment assignment;
  Vector<TierChange> changes;

  assignment.assign_tiers(population.input(), observers, params, changes);
  REQUIRE(changes.size() == 1);
  CHECK(changes[0].from == 3);
  CHECK(changes[0].to == 0);

  // Drifting out to 35 is past the boundary but inside the band: no change at all.
  changes.clear();
  population.positions[0] = WorldPos{35.0, 0.0, 0.0};
  assignment.assign_tiers(population.input(), observers, params, changes);
  CHECK(changes.empty());
  CHECK(population.tiers[0] == 0);

  // The same position with no band demotes at once, and a step back inside would promote at
  // once: that is the oscillation the band exists to stop, shown rather than asserted about.
  {
    TierParams sharp = params;
    sharp.hysteresis = 0.0f;
    Population copy;
    copy.add(WorldPos{35.0, 0.0, 0.0}, 1.0f, 0);
    TierAssignment sharp_assignment;
    Vector<TierChange> sharp_changes;
    sharp_assignment.assign_tiers(copy.input(), observers, sharp, sharp_changes);
    REQUIRE(sharp_changes.size() == 1);
    CHECK(sharp_changes[0].to == 1);
    sharp_changes.clear();
    copy.positions[0] = WorldPos{31.0, 0.0, 0.0};
    sharp_assignment.assign_tiers(copy.input(), observers, sharp, sharp_changes);
    REQUIRE(sharp_changes.size() == 1);
    CHECK(sharp_changes[0].to == 0);
  }

  // 45 is outside the widened band, so it demotes.
  changes.clear();
  population.positions[0] = WorldPos{45.0, 0.0, 0.0};
  assignment.assign_tiers(population.input(), observers, params, changes);
  REQUIRE(changes.size() == 1);
  CHECK(changes[0].from == 0);
  CHECK(changes[0].to == 1);

  // And coming back to 35 does not promote either: the band is symmetric about the boundary.
  changes.clear();
  population.positions[0] = WorldPos{35.0, 0.0, 0.0};
  assignment.assign_tiers(population.input(), observers, params, changes);
  CHECK(changes.empty());
  CHECK(population.tiers[0] == 1);
}

TEST_CASE("tiers: the rate limits spread a crowd's promotion over ticks, nearest first") {
  ObserverSet observers;
  observers.add(WorldPos{0.0, 0.0, 0.0}, 1.0f);
  TierParams params = four_tiers();
  params.max_promotions = 4;

  Population population;
  for (u32 i = 0; i < 20; ++i) {
    population.add(WorldPos{static_cast<f64>(20 - i), 0.0, 0.0}, 1.0f, 3);
  }

  TierAssignment assignment;
  Vector<TierChange> changes;
  const TierStats stats = assignment.assign_tiers(population.input(), observers, params, changes);
  CHECK(stats.evaluated == 20);
  CHECK(stats.promoted == 4);
  CHECK(stats.deferred_promotions == 16);
  REQUIRE(changes.size() == 4);
  // Nearest first: entities 19, 18, 17, 16 are at x = 1, 2, 3, 4. Emitted in index order.
  CHECK(changes[0].index == 16);
  CHECK(changes[3].index == 19);
  for (u32 i = 0; i < changes.size(); ++i)
    CHECK(changes[i].to == 0);

  // The rest arrive on later ticks rather than being forgotten.
  changes.clear();
  const TierStats second = assignment.assign_tiers(population.input(), observers, params, changes);
  CHECK(second.promoted == 4);
  CHECK(second.deferred_promotions == 12);
}

TEST_CASE("tiers: changes come out in entity order, whatever order they were selected in") {
  ObserverSet observers;
  observers.add(WorldPos{0.0, 0.0, 0.0}, 1.0f);
  TierParams params = four_tiers();

  Population population;
  // Deliberately in decreasing distance, so selection order is the reverse of index order.
  for (u32 i = 0; i < 16; ++i) {
    population.add(WorldPos{static_cast<f64>(30 - i), 0.0, 0.0}, 1.0f, 3);
  }
  TierAssignment assignment;
  Vector<TierChange> changes;
  assignment.assign_tiers(population.input(), observers, params, changes);
  REQUIRE(changes.size() == 16);
  for (u32 i = 0; i < changes.size(); ++i)
    CHECK(changes[i].index == i);
}

TEST_CASE("tiers: eight workers produce the same bytes as one, and as none") {
  ObserverSet observers;
  observers.add(WorldPos{512.0, 0.0, 512.0}, 1.0f);
  observers.add(WorldPos{3000.0, 0.0, 900.0}, 2.0f);
  observers.add(WorldPos{100.0, 0.0, 3500.0}, 0.5f);
  TierParams params = four_tiers();
  params.max_promotions = 512;
  params.max_demotions = 512;

  auto run = [&](jobs::JobSystem* system, u32 grain, Vector<u8>& tiers_out,
                 Vector<TierChange>& changes_out) {
    Population population = spread(20'000);
    TierAssignment assignment(system);
    assignment.set_grain(grain);
    Vector<TierChange> changes;
    for (u32 tick = 0; tick < 6; ++tick) {
      changes.clear();
      assignment.assign_tiers(population.input(), observers, params, changes);
    }
    tiers_out = population.tiers;
    changes_out = changes;
  };

  Vector<u8> serial_tiers;
  Vector<TierChange> serial_changes;
  run(nullptr, 2048, serial_tiers, serial_changes);

  jobs::JobSystemConfig config;
  config.performance_workers = 1;
  config.efficiency_workers = 1;
  jobs::JobSystem one(config);
  Vector<u8> one_tiers;
  Vector<TierChange> one_changes;
  run(&one, 512, one_tiers, one_changes);

  config.performance_workers = 8;
  jobs::JobSystem eight(config);
  Vector<u8> eight_tiers;
  Vector<TierChange> eight_changes;
  run(&eight, 512, eight_tiers, eight_changes);

  REQUIRE(serial_tiers.size() == 20'000);
  CHECK(std::memcmp(serial_tiers.data(), one_tiers.data(), serial_tiers.size()) == 0);
  CHECK(std::memcmp(serial_tiers.data(), eight_tiers.data(), serial_tiers.size()) == 0);
  REQUIRE(serial_changes.size() == one_changes.size());
  REQUIRE(serial_changes.size() == eight_changes.size());
  if (!serial_changes.empty()) {
    const usize bytes = static_cast<usize>(serial_changes.size()) * sizeof(TierChange);
    CHECK(std::memcmp(serial_changes.data(), one_changes.data(), bytes) == 0);
    CHECK(std::memcmp(serial_changes.data(), eight_changes.data(), bytes) == 0);
  }
}

// ADR-0053's far sites: the owner's 419 km (cell 6,548), 10,000 km and 1e8 m. Whole metres, so the
// sites themselves are exact in f64 and any offset in 1024ths of a metre added to them is too.
constexpr WorldPos k_far_sites[] = {
    WorldPos{419072.0, 0.0, -419072.0},
    WorldPos{10000000.0, 0.0, 10000000.0},
    WorldPos{100000000.0, 0.0, -100000000.0},
    // An observer 9 m short of a 64 m cell's edge, so every entity below straddles it.
    WorldPos{419063.0, 7.0, 419063.0},
};

TEST_CASE(
    "tiers: an entity 30 m from its observer is the same tier, at the same distance, far out") {
  // Displacements from the observer, metres. The first is 30 m exactly (18, 24); the second is
  // 30 m in a direction no axis holds, in 1024ths, so the displacement is exact at every site and
  // only its length rounds; the third is not in 1024ths, so the sites' own f64 rounding is in it;
  // the fourth is 31.5 m, half a metre inside the 32 m boundary, which a float32 world position
  // rounds onto the boundary at 10,000 km (a float steps by a metre there) and so put in tier 1.
  const DVec3 offsets[] = {
      DVec3{18.0, 0.0, 24.0},
      DVec3{-17.3203125, 9.0009765625, 22.80078125},
      DVec3{12.345678, -3.1415926, 27.182818},
      DVec3{31.5, 0.0, 0.0},
  };
  const TierParams params = four_tiers();
  for (const DVec3& offset : offsets) {
    const f64 truth = length(offset);
    ObserverSet origin;
    origin.add(WorldPos::origin(), 1.0f);
    const f32 by_origin_score =
        TierAssignment::score(WorldPos::origin() + offset, 1.0f, origin, params);
    CHECK(std::abs(static_cast<f64>(by_origin_score) - truth) <= 1.0e-6);
    for (u32 s = 0; s < 4; ++s) {
      CAPTURE(s);
      CAPTURE(truth);
      ObserverSet at_site;
      at_site.add(k_far_sites[s], 1.0f);
      const f32 there = TierAssignment::score(k_far_sites[s] + offset, 1.0f, at_site, params);
      // Within a micrometre of the true distance, as by the origin: the displacement is f64 and
      // only its length is narrowed, which rounds by half a float step at 30 m (0.95 um).
      CHECK(std::abs(static_cast<f64>(there) - truth) <= 1.0e-6);
      CHECK(TierAssignment::tier_of(there, params) ==
            TierAssignment::tier_of(by_origin_score, params));
    }
  }

  // The whole pass, with hysteresis and the rate limits, gives the same tiers and the same change
  // list far out as by the origin: a population round one observer, moved with it.
  // In 1024ths of a metre, so each is the same displacement from the observer at every site and the
  // scores are the same bits: what is compared below is the pass, not f64's rounding of the sites.
  const auto in_1024ths = [](f64 v) { return std::round(v * 1024.0) / 1024.0; };
  Population by_origin;
  for (u32 i = 0; i < 64; ++i) {
    const f64 r = 4.0 + 20.0 * static_cast<f64>(i);  // 4 m to 1,264 m: every tier
    const f64 a = 0.1 * static_cast<f64>(i);
    by_origin.add(WorldPos{in_1024ths(r * std::cos(a)), 0.5, in_1024ths(r * std::sin(a))},
                  1.0f + static_cast<f32>(i % 3), 3);
  }
  ObserverSet origin;
  origin.add(WorldPos::origin(), 1.0f);
  TierParams limited = params;
  limited.max_promotions = 16;
  TierAssignment reference;
  Vector<TierChange> reference_changes;
  for (u32 tick = 0; tick < 3; ++tick)
    reference.assign_tiers(by_origin.input(), origin, limited, reference_changes);
  for (u32 s = 0; s < 4; ++s) {
    CAPTURE(s);
    Population moved;
    for (u32 i = 0; i < 64; ++i)
      moved.add(k_far_sites[s] + (by_origin.positions[i] - WorldPos::origin()),
                by_origin.importance[i], 3);
    ObserverSet at_site;
    at_site.add(k_far_sites[s], 1.0f);
    TierAssignment assignment;
    Vector<TierChange> changes;
    for (u32 tick = 0; tick < 3; ++tick)
      assignment.assign_tiers(moved.input(), at_site, limited, changes);
    CHECK(moved.tiers == by_origin.tiers);
    REQUIRE(changes.size() == reference_changes.size());
    CHECK(std::memcmp(changes.data(), reference_changes.data(),
                      static_cast<usize>(changes.size()) * sizeof(TierChange)) == 0);
  }
}

// --- the batch kernel against the scalar function (docs/subsystems/sim.md, "The batch kernel on
// trial"): bits, never a tolerance, because a tier that changed would change a replay. ------------

TEST_CASE("tiers: a batch of scores is the scalar function's bits on awkward inputs") {
  using d = std::numeric_limits<f64>;
  using f = std::numeric_limits<f32>;
  // Signed zeros, denormals, squares that underflow and overflow, a distance that is a denormal
  // float, one past the largest float, a cell's edge and the value before it, a band's boundary,
  // the largest finite value on both sides (their difference overflows), the infinities and NaN.
  const f64 coordinates[] = {0.0,
                             -0.0,
                             d::denorm_min(),
                             d::min(),
                             1.0e-160,
                             1.0e-40,
                             0.1,
                             32.0,
                             64.0,
                             std::nextafter(64.0, 0.0),
                             -419072.0,
                             1.0e8,
                             1.0e39,
                             1.0e200,
                             d::max(),
                             -d::max(),
                             d::infinity(),
                             -d::infinity(),
                             d::quiet_NaN()};
  const f32 importances[] = {1.0f,
                             0.0625f,
                             std::nextafter(0.0625f, 0.0f),
                             0.0f,
                             -0.0f,
                             -3.0f,
                             f::denorm_min(),
                             f::max(),
                             f::infinity(),
                             f::quiet_NaN()};
  constexpr u32 k_coordinates = static_cast<u32>(std::size(coordinates));

  Vector<WorldPos> positions;
  Vector<f32> importance;
  for (u32 a = 0; a < k_coordinates; ++a) {
    for (u32 b = 0; b < k_coordinates; ++b) {
      for (const f32 weight : importances) {
        positions.push_back(WorldPos{coordinates[a], coordinates[b], 0.0});
        importance.push_back(weight);
        positions.push_back(
            WorldPos{coordinates[b], 0.5, coordinates[(3u * a + b + 1u) % k_coordinates]});
        importance.push_back(weight);
      }
    }
  }

  // Taken none, one, two, up to all eight at a time. The fourth's product with a small importance
  // underflows to zero, so a distance over it is infinite and a zero distance over it NaN; the
  // fifth's with a large one overflows, so a finite distance over it is zero and an infinite one
  // NaN. `add` takes the last one's weight as 1.
  struct Watcher {
    WorldPos position;
    f32 weight;
  };
  const Watcher watchers[] = {{WorldPos{0.0, 0.0, 0.0}, 1.0f},
                              {WorldPos{1.0e8, 0.0, -419072.0}, 0.5f},
                              {WorldPos{64.0, 32.0, 0.0}, 2.0f},
                              {WorldPos{32.0, 0.0, 0.0}, f::denorm_min()},
                              {WorldPos{-1.0e39, 0.0, 0.0}, f::max()},
                              {WorldPos{d::max(), 0.0, 0.0}, 1.0f},
                              {WorldPos{d::infinity(), 0.0, 0.0}, f::infinity()},
                              {WorldPos{d::quiet_NaN(), 0.0, 0.0}, f::quiet_NaN()}};
  const f32 least_importances[] = {0.0625f, 0.0f, -1.0f, f::quiet_NaN()};

  const u32 count = positions.size();
  Vector<f32> batch(count, -1.0f);
  u32 zeros = 0;
  u32 denormals = 0;
  u32 beyond = 0;
  for (const f32 least : least_importances) {
    TierParams params = four_tiers();
    params.min_importance = least;
    ObserverSet observers;
    for (u32 watching = 0; watching <= static_cast<u32>(std::size(watchers)); ++watching) {
      // With nobody watching the scalar function returns early and the batch has no such branch.
      if (watching != 0) {
        const Watcher& watcher = watchers[watching - 1u];
        observers.add(watcher.position, watcher.weight);
      }
      sim::detail::score_run(positions.data(), importance.data(), count, observers, params,
                             batch.data());
      u32 differ = 0;
      u32 first = count;
      for (u32 i = 0; i < count; ++i) {
        const f32 one = TierAssignment::score(positions[i], importance[i], observers, params);
        if (std::bit_cast<u32>(one) != std::bit_cast<u32>(batch[i])) {
          if (first == count) first = i;
          ++differ;
        }
        if (one == 0.0f) ++zeros;
        if (one > 0.0f && one < f::min()) ++denormals;
        if (one == f::max()) ++beyond;
      }
      CAPTURE(observers.size());
      CAPTURE(least);
      CAPTURE(first);
      CHECK(differ == 0);
    }
  }
  // The inputs reach what they are there for.
  CHECK(zeros > 0);
  CHECK(denormals > 0);
  CHECK(beyond > 0);
}

TEST_CASE("tiers: a batch rounds after every product and adds the axes in the scalar order") {
  // A sum of squares that is one f64 step out moves a float32 score only where the root lies at a
  // float's rounding point, which no walked population reaches; so the positions are made for it.
  //
  // M is an odd integer between 2^24 and 2^25, where floats are the even integers: a distance of
  // exactly M is a tie and rounds to the even mantissa, M - 1, and a distance one f64 step over M
  // rounds to M + 1. M^2 lies in [2^49, 2^50), where the f64 step is 1/8, and the root of
  // M^2 + 1/8 is that one step over M. So a sum that comes out 1/8 high is a score 2 m high.
  constexpr f64 k_m = 23738773.0;
  constexpr f32 k_below = 23738772.0f;
  constexpr f32 k_above = 23738774.0f;
  // Fused or not: x^2 + z^2 = M^2 - 2^22 exactly, and y = 2048 + 2^-16, so y^2 is
  // 2^22 + 2^-4 + 2^-32 and rounds to 2^22 + 2^-4. That plus x^2 is halfway between two f64s and
  // rounds to the even one, the lower, and the whole sum is M^2. A fused multiply-add keeps the
  // 2^-32, which puts it past halfway: the sum is M^2 + 1/8.
  constexpr f64 k_x = 23738772.0;
  constexpr f64 k_y = 2048.0 + 1.0 / 65536.0;
  constexpr f64 k_z = 6579.0;
  // In the scalar order or not: 1/16 added to M^2 rounds away, twice; the two added to each other
  // first are 1/8 and stay.
  constexpr f64 k_quarter = 0.25;
  struct Made {
    WorldPos position;
    f32 score;
  };
  const Made made[] = {
      // Shows y's product fused into x's, then x's into y's, then z's into the sum of the others.
      {WorldPos{k_x, k_y, k_z}, k_below},
      {WorldPos{k_y, k_x, k_z}, k_below},
      {WorldPos{k_z, k_x, k_y}, k_below},
      {WorldPos{k_m, k_quarter, k_quarter}, k_below},
      {WorldPos{k_quarter, k_m, k_quarter}, k_below},
      {WorldPos{k_quarter, k_quarter, k_m}, k_above}};

  // The input does what it is made for, by the operation the build must not use.
  const volatile f64 y = k_y;  // read at run time, so the compiler folds none of it
  const f64 x_squared = k_x * k_x;
  const f64 fused = std::fma(y, y, x_squared) + k_z * k_z;
  CHECK(static_cast<f32>(std::sqrt(fused)) == k_above);

  const TierParams params = four_tiers();
  ObserverSet observers;
  observers.add(WorldPos::origin(), 1.0f);
  constexpr u32 k_width = sim::detail::k_score_width;
  for (u32 m = 0; m < static_cast<u32>(std::size(made)); ++m) {
    CAPTURE(m);
    const Vector<WorldPos> positions(k_width, made[m].position);
    const Vector<f32> importance(k_width, 1.0f);
    Vector<f32> scores(k_width, 0.0f);
    sim::detail::score_run(positions.data(), importance.data(), k_width, observers, params,
                           scores.data());
    // The number, and not the scalar function alone: a build that fused would fuse both.
    CHECK(TierAssignment::score(made[m].position, 1.0f, observers, params) == made[m].score);
    for (u32 lane = 0; lane < k_width; ++lane) {
      CAPTURE(lane);
      CHECK(scores[lane] == made[m].score);
    }
  }
}

TEST_CASE("tiers: a batch takes any length from any start and touches nothing past its end") {
  const Population world = spread(64);
  ObserverSet observers;
  observers.add(WorldPos{512.0, 0.0, 512.0}, 1.0f);
  observers.add(WorldPos{3000.0, 0.0, 900.0}, 2.0f);
  const TierParams params = four_tiers();
  constexpr f32 k_untouched = -7.0f;  // no score is negative
  constexpr u32 k_width = sim::detail::k_score_width;
  const u32 lengths[] = {0u, 1u, 2u, k_width - 1u, k_width, k_width + 1u, 2u * k_width - 1u,
                         2u * k_width, 2u * k_width + 1u, 33u};
  for (u32 start = 0; start <= k_width; ++start) {
    for (const u32 length_of_run : lengths) {
      CAPTURE(start);
      CAPTURE(length_of_run);
      // Allocated to the element, so a read past the end is AddressSanitizer's to report.
      const u32 end = start + length_of_run;
      const std::vector<WorldPos> positions(world.positions.data(), world.positions.data() + end);
      const std::vector<f32> importance(world.importance.data(), world.importance.data() + end);
      std::vector<f32> scores(end + 1u, k_untouched);
      sim::detail::score_run(positions.data() + start, importance.data() + start, length_of_run,
                             observers, params, scores.data() + start);
      u32 differ = 0;
      for (u32 i = start; i < end; ++i) {
        const f32 one = TierAssignment::score(positions[i], importance[i], observers, params);
        if (std::bit_cast<u32>(one) != std::bit_cast<u32>(scores[i])) ++differ;
      }
      CHECK(differ == 0);
      u32 written_outside = scores[end] == k_untouched ? 0u : 1u;
      for (u32 i = 0; i < start; ++i) {
        if (scores[i] != k_untouched) ++written_outside;
      }
      CHECK(written_outside == 0);
    }
  }
}

namespace {

// `assign_tiers` with no rate limit, an entity at a time through the public scalar functions.
void assign_one_at_a_time(Population& population, const ObserverSet& observers,
                          const TierParams& params, Vector<TierChange>& changes) {
  TierParams widened = params;
  for (f32& boundary : widened.boundaries)
    boundary *= 1.0f + params.hysteresis;
  for (u32 i = 0; i < population.positions.size(); ++i) {
    const f32 value =
        TierAssignment::score(population.positions[i], population.importance[i], observers, params);
    const u8 current = population.tiers[i];
    const u8 tight = TierAssignment::tier_of(value, params);
    const u8 wide = TierAssignment::tier_of(value, widened);
    const u8 to = tight < current ? tight : (wide > current ? wide : current);
    if (to == current) continue;
    population.tiers[i] = to;
    changes.push_back(TierChange{i, current, to});
  }
}

}  // namespace

TEST_CASE("tiers: the pass over batches is the pass an entity at a time with its changes") {
  const TierParams params = four_tiers();
  // Whole metres in a far cell, so an entity put at a band's boundary is there exactly.
  constexpr WorldPos k_first{419072.0, 0.0, -419072.0};
  constexpr f64 k_edges[] = {0.0, 32.0, 40.0, 128.0, 160.0, 1024.0, 1280.0};
  constexpr u32 k_count = 10'007;  // no multiple of the batch, the block or the grain

  jobs::JobSystemConfig config;
  config.performance_workers = 4;
  config.efficiency_workers = 1;
  jobs::JobSystem jobs_system(config);

  Population seeded = spread(k_count);
  for (u32 i = 0; i < k_count; ++i) {
    WorldPos& p = seeded.positions[i];
    p = k_first + DVec3{p.x - 2048.0, 0.0, p.z - 2048.0};
    seeded.tiers[i] = static_cast<u8>(i % 4u);
    if (i % 16u != 0u) continue;
    p = k_first + DVec3{k_edges[(i / 16u) % std::size(k_edges)], 0.0, 0.0};
    seeded.importance[i] = 1.0f;
  }

  ObserverSet observers;
  u32 changed = 0;
  for (u32 o = 0; o < 8; ++o) {
    // The first is where the exact entities are measured from; the rest stand round it, and the
    // last of them by the origin, 600 km off.
    const f64 step = static_cast<f64>(o);
    const WorldPos beside = k_first + DVec3{-257.0 * step, 0.0, 191.0 * step};
    const f32 weight = o % 2u == 0u ? 1.0f : 0.5f + 0.5f * static_cast<f32>(o);
    observers.add(o == 7 ? WorldPos::origin() : beside, weight);
    CAPTURE(o);

    Population one_at_a_time = seeded;
    Population batched = seeded;
    Population threaded = seeded;
    TierAssignment batches;
    TierAssignment threads(&jobs_system);
    threads.set_grain(511);  // every range ends in the middle of a batch
    for (u32 tick = 0; tick < 4; ++tick) {
      CAPTURE(tick);
      Vector<TierChange> expected;
      Vector<TierChange> from_batches;
      Vector<TierChange> from_threads;
      assign_one_at_a_time(one_at_a_time, observers, params, expected);
      batches.assign_tiers(batched.input(), observers, params, from_batches);
      threads.assign_tiers(threaded.input(), observers, params, from_threads);
      changed += expected.size();

      if (o == 0 && tick == 0) {
        // The exact entities are where they were put: 0, 32 and 40 m from the only observer.
        CHECK(batches.last_scores()[0] == 0.0f);
        CHECK(batches.last_scores()[16] == 32.0f);
        CHECK(batches.last_scores()[32] == 40.0f);
      }
      CHECK(batched.tiers == one_at_a_time.tiers);
      CHECK(threaded.tiers == one_at_a_time.tiers);
      REQUIRE(from_batches.size() == expected.size());
      REQUIRE(from_threads.size() == expected.size());
      if (!expected.empty()) {
        const usize bytes = static_cast<usize>(expected.size()) * sizeof(TierChange);
        CHECK(std::memcmp(from_batches.data(), expected.data(), bytes) == 0);
        CHECK(std::memcmp(from_threads.data(), expected.data(), bytes) == 0);
      }

      // Everyone but the exact entities walks, so bands are crossed both ways.
      for (u32 i = 0; i < k_count; ++i) {
        if (i % 16u == 0u) continue;
        const f64 stride = 3.0 * static_cast<f64>(i % 13u) - 18.0;
        one_at_a_time.positions[i].x += stride;
        batched.positions[i].x += stride;
        threaded.positions[i].x += stride;
      }
    }
  }
  CHECK(changed > 0);
}

TEST_CASE("tiers: the tier count is configurable and out-of-range tiers are clamped") {
  ObserverSet observers;
  observers.add(WorldPos{0.0, 0.0, 0.0}, 1.0f);
  TierParams params;
  params.tier_count = 8;
  for (u32 i = 0; i < 7; ++i) {
    params.boundaries[i] = static_cast<f32>(10 * (i + 1));
  }
  params.hysteresis = 0.0f;
  CHECK(TierAssignment::tier_of(5.0f, params) == 0);
  CHECK(TierAssignment::tier_of(15.0f, params) == 1);
  CHECK(TierAssignment::tier_of(65.0f, params) == 6);
  CHECK(TierAssignment::tier_of(1000.0f, params) == 7);

  params.tier_count = 2;
  params.boundaries[0] = 10.0f;
  CHECK(TierAssignment::tier_of(5.0f, params) == 0);
  CHECK(TierAssignment::tier_of(15.0f, params) == 1);

  // An entity carrying a tier the params no longer have is clamped rather than trusted.
  Population population;
  population.add(WorldPos{100.0, 0.0, 0.0}, 1.0f, 7);
  TierAssignment assignment;
  Vector<TierChange> changes;
  assignment.assign_tiers(population.input(), observers, params, changes);
  CHECK(population.tiers[0] == 1);
  CHECK(changes.empty());
}

// A particle's flight against the closed forms of docs/experiments/particles-grounding.md (roadmap
// R474; docs/subsystems/particles.md, "The flight").
#include "particles_fixtures.h"

#include <core/math/deterministic.h>
#include <systems/particles/kernel.h>
#include <systems/particles/ledger.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <shaders/particle_step.spv.h>
#include <string>
#include <string_view>
#include <vector>

using namespace engine;
using namespace engine::particles;
using namespace engine::particles_test;

namespace {

// One particle of this size and density leaving along +x, through make_particle, so the motion's
// constants are the ones an emitter's particles have.
struct Flight {
  ParticleState state;
  ParticleBirth birth;
  StepConstants step;

  Flight(f64 diameter, f64 density, f64 speed, u32 substeps, Vec3 wind = {}) {
    EmitterDesc e = grinder(1);
    e.position = WorldPos{};
    e.orientation = quat_from_axis_angle(Vec3{0.0f, 0.0f, 1.0f}, -0.5f * k_pi);  // +y to +x
    e.spread_rad = 0.0;
    e.speed_m_s = one(speed);
    e.diameter_m = one(diameter);
    e.density_kg_m3 = density;
    e.life_s = one(1e6);
    e.thermal = Thermal::Cold;
    std::string error;
    REQUIRE_MESSAGE(check_emitter(e, Air{}, &error), error);
    make_particle(e, Air{}, 0, 0, k_tick, substeps, state, birth);
    step = step_constants(wind, static_cast<f32>(Air{}.temperature_k), static_cast<f32>(k_tick),
                          substeps, 1);
  }
  void run(u32 ticks) {
    for (u32 i = 0; i < ticks; ++i)
      step_particle(state, birth, step);
  }
};

f64 follow_s(f64 diameter, f64 density) {
  return density * diameter * diameter / (18.0 * Air{}.viscosity_pa_s);
}

f64 drag_root(f64 diameter) {
  return std::sqrt(Air{}.density_kg_m3 * diameter / Air{}.viscosity_pa_s) / k_drag_delta;
}

// How far a particle leaving at `speed` goes in still air with no gravity.
f64 stops_after(f64 diameter, f64 density, f64 speed) {
  const f64 c = drag_root(diameter);
  const f64 q = 1.0 + c * std::sqrt(speed);
  return 2.0 * follow_s(diameter, density) / (c * c) * (det::log(q) + 1.0 / q - 1.0);
}

}  // namespace

TEST_CASE("particles: a spark's range under drag is the closed form's as the step shrinks") {
  // The page's 10, 30 and 70 um steel spheres, which are its smallest, mean and largest, leaving at
  // the round 30 m/s its table is worked at.
  CHECK(within(stops_after(30e-6, k_steel_kg_m3, 30.0), 0.289, 0.005));
  CHECK(within(stops_after(70e-6, k_steel_kg_m3, 30.0), 1.151, 0.005));
  for (const f64 diameter : {10e-6, 30e-6, 70e-6}) {
    CAPTURE(diameter);
    const f64 range = stops_after(diameter, k_steel_kg_m3, 30.0);
    f64 short_by[3] = {};
    const u32 substeps[3] = {1, 8, 16};
    for (u32 i = 0; i < 3; ++i) {
      Flight f(diameter, k_steel_kg_m3, 30.0, substeps[i]);
      f.birth.fall_m_s2 = 0.0f;
      f.run(300);
      CHECK(length(f.state.velocity) < 1e-3f);
      short_by[i] = 1.0 - static_cast<f64>(f.state.position.x) / range;
      CHECK(short_by[i] > 0.0);  // the implicit step stops early, never late
    }
    CHECK(short_by[0] < 0.20);
    CHECK(short_by[2] < 0.07);
    CHECK(short_by[1] < short_by[0]);
    CHECK(short_by[2] < short_by[1]);
  }
  // First order: half the step, half the error (0.0343 and 0.0182 by the same arithmetic in f64).
  Flight eight(30e-6, k_steel_kg_m3, 30.0, 8);
  Flight sixteen(30e-6, k_steel_kg_m3, 30.0, 16);
  eight.birth.fall_m_s2 = 0.0f;
  sixteen.birth.fall_m_s2 = 0.0f;
  eight.run(300);
  sixteen.run(300);
  const f64 range = stops_after(30e-6, k_steel_kg_m3, 30.0);
  const f64 ratio = (range - static_cast<f64>(eight.state.position.x)) /
                    (range - static_cast<f64>(sixteen.state.position.x));
  CHECK(ratio > 1.7);
  CHECK(ratio < 2.1);
}

TEST_CASE("particles: with drag in proportion to speed the range is exact at any step") {
  // The implicit step's distances are a geometric series whose sum is the speed times tau.
  for (const u32 substeps : {1u, 5u}) {
    CAPTURE(substeps);
    Flight f(30e-6, k_steel_kg_m3, 30.0, substeps);
    f.birth.fall_m_s2 = 0.0f;
    f.birth.drag_root = 0.0f;
    f.run(300);
    const f64 range = 30.0 * follow_s(30e-6, k_steel_kg_m3);
    CHECK(within(static_cast<f64>(f.state.position.x), range, 1e-4));
  }
}

TEST_CASE("particles: a falling particle settles at its terminal speed, whatever the step") {
  struct Row {
    f64 diameter;
    f64 density;
    f64 speed;  // the page's
    u32 ticks;
  };
  const Row rows[] = {{30e-6, k_steel_kg_m3, 0.194, 120},
                      {70e-6, k_steel_kg_m3, 0.815, 300},
                      {1e-3, k_wood_kg_m3, 2.60, 900}};
  for (const Row& row : rows) {
    CAPTURE(row.diameter);
    const Air air;
    const f64 pull = air.gravity_m_s2 * (1.0 - air.density_kg_m3 / row.density) *
                     follow_s(row.diameter, row.density);
    const f64 c = drag_root(row.diameter);
    f64 w = pull;
    for (i32 i = 0; i < 500; ++i) {
      const f64 q = 1.0 + c * std::sqrt(w);
      w = 0.5 * (w + pull / (q * q));
    }
    CHECK(within(w, row.speed, 0.005));
    Flight f(row.diameter, row.density, 1.0, 1);
    f.run(row.ticks);
    CHECK(within(static_cast<f64>(-f.state.velocity.y), w, 1e-3));
  }
}

TEST_CASE("particles: a flight in still air never makes energy") {
  // Speed squared over two and the height times the pull, a unit mass's. The step loses at least
  // (dt g)^2 k / (1 + k) a tick, k what drag leaves of the speed, so the bound needs no slack.
  for (const f64 diameter : {30e-6, 70e-6, 1e-3}) {
    CAPTURE(diameter);
    Flight f(diameter, k_steel_kg_m3, 20.0, 1);
    f.state.velocity.y = 15.0f;
    const f64 pull = static_cast<f64>(f.birth.fall_m_s2);
    const auto energy = [&f, pull] {
      const DVec3 v{f.state.velocity};
      return 0.5 * dot(v, v) + pull * static_cast<f64>(f.state.position.y);
    };
    f64 before = energy();
    bool lost = true;
    for (u32 i = 0; i < 90; ++i) {
      f.run(1);
      const f64 now = energy();
      lost = lost && now < before;
      before = now;
    }
    CHECK(lost);
  }
  // With no weight, the speed alone never rises, at any rate the air takes it up at.
  for (const f64 diameter : {1e-6, 1e-5, 1e-4, 1e-2}) {
    CAPTURE(diameter);
    Flight f(diameter, k_wood_kg_m3, 40.0, 1);
    f.birth.fall_m_s2 = 0.0f;
    bool fell = true;
    f32 before = f.state.velocity.x;
    for (u32 i = 0; i < 200; ++i) {
      f.run(1);
      fell = fell && f.state.velocity.x <= before && f.state.velocity.x >= 0.0f;
      before = f.state.velocity.x;
    }
    CHECK(fell);
  }
}

TEST_CASE("particles: a light particle takes the wind and the updraft, and keeps them") {
  const Vec3 wind{4.0f, 0.0f, -2.0f};
  Flight f(1e-5, 2000.0, 1.0, 1, wind);
  f.birth.fall_m_s2 = 0.0f;
  f.birth.updraft_m_s = 1.5f;
  f.run(120);
  CHECK(f.state.velocity.x == doctest::Approx(4.0f).epsilon(1e-5));
  CHECK(f.state.velocity.y == doctest::Approx(1.5f).epsilon(1e-5));
  CHECK(f.state.velocity.z == doctest::Approx(-2.0f).epsilon(1e-5));
}

TEST_CASE("particles: a spark that has gone out cools by its e-fold and a burning one does not") {
  Flight f(30e-6, k_steel_kg_m3, 10.0, 16);
  const f64 air = static_cast<f64>(f.step.air_k);
  f.state.temperature_k = static_cast<f32>(k_steel_melts_k);
  f.birth.cooling_per_s = 5.0f;  // a fifth of a second
  f.run(12);                     // one e-fold
  const f64 expected = air + (k_steel_melts_k - air) * det::exp(-1.0);
  CHECK(static_cast<f64>(f.state.temperature_k) == doctest::Approx(expected).epsilon(0.005));
  f.run(600);
  CHECK(static_cast<f64>(f.state.temperature_k) == doctest::Approx(air).epsilon(1e-4));

  Flight burning(30e-6, k_steel_kg_m3, 10.0, 16);
  burning.state.temperature_k = static_cast<f32>(k_ember_k);
  burning.run(600);
  CHECK(burning.state.temperature_k == static_cast<f32>(k_ember_k));
}

TEST_CASE("particles: a puff spreads as diffusion does") {
  // Two K t an axis. 4,096 walks of 60 steps: the mean square of a sum near normal has a relative
  // deviation of sqrt(2 / 4096), 0.022, and its mean one of sqrt(2 K t / 4096); five of each.
  constexpr u32 k_walks = 4096;
  constexpr f64 k_spread = 0.05;  // fixture
  EmitterDesc e = puff(1, k_walks, 0);
  e.position = WorldPos{32.0, 32.0, 32.0};
  e.diffusivity_m2_s = k_spread;
  const StepConstants step = step_constants(Vec3{}, 288.15f, static_cast<f32>(k_tick), 1, 1);
  f64 sum[3] = {};
  f64 square[3] = {};
  for (u32 i = 0; i < k_walks; ++i) {
    ParticleState s;
    ParticleBirth b;
    make_particle(e, Air{}, 0, i, k_tick, 1, s, b);
    b.fall_m_s2 = 0.0f;
    b.life_ticks = 1000;
    s.velocity = Vec3{};
    for (u32 t = 0; t < 60; ++t)
      step_particle(s, b, step);
    const f64 moved[3] = {static_cast<f64>(s.position.x) - 32.0,
                          static_cast<f64>(s.position.y) - 32.0,
                          static_cast<f64>(s.position.z) - 32.0};
    for (u32 axis = 0; axis < 3; ++axis) {
      sum[axis] += moved[axis];
      square[axis] += moved[axis] * moved[axis];
    }
  }
  const f64 variance = 2.0 * k_spread * 1.0;  // sixty ticks
  for (u32 axis = 0; axis < 3; ++axis) {
    CAPTURE(axis);
    CHECK(within(square[axis] / k_walks, variance, 0.11));
    CHECK(std::fabs(sum[axis] / k_walks) < 5.0 * std::sqrt(variance / k_walks));
  }
}

TEST_CASE("particles: a dead slot is left alone, and a life is its ticks") {
  ParticleState empty;
  const ParticleBirth none{};
  const StepConstants step = step_constants(Vec3{3.0f, 0.0f, 0.0f}, 288.15f, 0.02f, 1, 1);
  CHECK_FALSE(alive(empty, none));
  step_particle(empty, none, step);
  const ParticleState still_empty{};
  CHECK(std::memcmp(&empty, &still_empty, sizeof empty) == 0);

  Flight f(30e-6, k_steel_kg_m3, 10.0, 1);
  f.birth.life_ticks = 3;
  f.run(2);
  CHECK(alive(f.state, f.birth));
  f.run(1);
  CHECK_FALSE(alive(f.state, f.birth));
  const ParticleState last = f.state;
  f.run(5);
  CHECK(std::memcmp(&last, &f.state, sizeof last) == 0);
}

TEST_CASE("particles: the fixed reciprocal and root are the numbers they stand for") {
  // Four of the float's roundings at most (the same arithmetic by hand: 1.5 and 2.4), over the
  // magnitudes a flight reaches.
  for (f32 x = 1.0e-9f; x < 1.0e9f; x *= 1.37f) {
    CAPTURE(x);
    const f64 r = 1.0 / static_cast<f64>(x);
    const f64 s = std::sqrt(static_cast<f64>(x));
    CHECK(std::fabs(static_cast<f64>(rcp_fixed(x)) - r) <= r * 0x1p-22);
    CHECK(std::fabs(static_cast<f64>(sqrt_fixed(x)) - s) <= s * 0x1p-22);
  }
  CHECK(rcp_fixed(1.0f) <= 1.0f);
  CHECK(sqrt_fixed(0.0f) == 0.0f);
  CHECK(still(1.0e-13f) == 0.0f);
  CHECK(still(-1.0e-6f) == -1.0e-6f);
  CHECK(signed_unit(0u) == -1.0f);
  CHECK(signed_unit(0xffffffffu) < 1.0f);
}

TEST_CASE("particles: the shader's operations may not be fused, and none is a division or a root") {
  // What the byte case on a card stands on, read from the embedded SPIR-V: every float operation
  // carries NoContraction, and nothing in the module is one a device may round loosely.
  const usize words = shaders::k_particle_step_spirv_size / 4;
  const auto word = [](usize i) {
    u32 w = 0;
    std::memcpy(&w, shaders::k_particle_step_spirv + 4 * i, 4);
    return w;
  };
  REQUIRE(words > 5);
  REQUIRE(word(0) == 0x07230203u);
  std::vector<u32> decorated;
  std::vector<u32> results;
  u32 loose = 0;
  usize at = 5;
  while (at < words) {
    const u32 op = word(at) & 0xffffu;
    const u32 count = word(at) >> 16;
    if (count == 0 || at + count > words) break;
    // OpDecorate <id> NoContraction
    if (op == 71 && count >= 3 && word(at + 2) == 42) decorated.push_back(word(at + 1));
    // OpFAdd, OpFSub, OpFMul, and OpVectorTimesScalar, OpDot, which are products and sums too.
    if ((op == 129 || op == 131 || op == 133 || op == 142 || op == 148) && count >= 3)
      results.push_back(word(at + 2));
    // OpFDiv, OpFRem, OpFMod, and OpExtInst: the kernel calls no function of the extended set,
    // whose Fma fuses on purpose and whose roots are the device's.
    if (op == 136 || op == 140 || op == 141 || op == 12) ++loose;
    at += count;
  }
  CHECK(at == words);
  CHECK(loose == 0);
  CHECK(results.size() > 0);
  std::sort(decorated.begin(), decorated.end());
  u32 undecorated = 0;
  for (const u32 id : results)
    undecorated += std::binary_search(decorated.begin(), decorated.end(), id) ? 0u : 1u;
  CHECK(undecorated == 0);
}

// The swash (docs/subsystems/water.md, "The shore"; docs/experiments/shore.md, "The swash"; roadmap
// S94), on the CPU: the signed depth map's round trip and the version-1 read; the block's new
// fields read and refused; the wave a wind raises over a fetch; Stockdon et al.'s run-up against
// worked examples; the front's profile periodic on the water's clock and bounded by its reach; and
// the closed form of the front's last crossing against a brute-force scan of the profile. And
// (W174) the height a water pixel asks its front about, over a sea wide enough that its field reads
// the beach centimetres high: on the CPU, and the shader's functions read back from a probe.
#include <core/hash/hash.h>
#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/gfx/device.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/resources.h>
#include <domain/gfx/visibility_resolve.h>
#include <domain/gfx/water_swash.h>
#include <domain/scene_gen/scene_gen.h>
#include <systems/renderer/scene.h>
#include <systems/water/water.h>

#include <doctest/doctest.h>
#include <water_reference.h>  // domain/gfx/tests
#if __has_include(<shaders/swash_probe.spv.h>)
#include <shaders/swash_probe.spv.h>
#endif

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <span>
#include <string>

using namespace engine;

namespace {

// A plane rising 1:10 along +x from 1 m under the level at x = -10 to 1 m over it at x = +10.
f64 ramp(const void*, i64 x_mm, i64) noexcept { return 0.1 * static_cast<f64>(x_mm) / 1000.0; }

scene_gen::Ground ramp_ground() {
  scene_gen::Ground g;
  g.surface_fn = &ramp;
  return g;
}

water::Body square_body() {
  scene::WaterBody b;
  b.name = "beach";
  b.level_m = 0.0;
  b.shape.polygon = {WorldPos{-10, 0, -10}, WorldPos{10, 0, -10}, WorldPos{10, 0, 10},
                     WorldPos{-10, 0, 10}};
  water::Body body;
  std::string error;
  REQUIRE_MESSAGE(water::read_body(b, body, &error), error);
  return body;
}

}  // namespace

TEST_CASE(
    "swash: the depth map is signed, its bank read back, and a version-1 file read as before") {
  const scene_gen::Ground ground = ramp_ground();
  const water::Body body = square_body();
  water::Mesh mesh;
  water::build_mesh(body, ground, mesh);
  water::DepthMap map;
  water::build_depth_map(body, mesh, ground, map);
  REQUIRE(map.size >= 2u);
  // The ramp is 1 m deep at one side and stands 1 m over the level at the other.
  CHECK(map.depth_max == doctest::Approx(1.0f).epsilon(0.02));
  CHECK(map.bank_max == doctest::Approx(1.0f).epsilon(0.02));
  // Every texel the ground's own signed depth, to the quantization's half step.
  const f64 step = (static_cast<f64>(map.depth_max) + static_cast<f64>(map.bank_max)) / 65535.0;
  f64 worst = 0.0;
  for (u32 j = 0; j < map.size; j += 7) {
    for (u32 i = 0; i < map.size; ++i) {
      const f64 x = static_cast<f64>(map.origin.x) + i * static_cast<f64>(map.texel_m);
      const f64 z = static_cast<f64>(map.origin.y) + j * static_cast<f64>(map.texel_m);
      const f64 want = -ground.surface(WorldPos{body.center.x + x, 0.0, body.center.z + z});
      worst = std::max(worst, std::abs(static_cast<f64>(water::depth_map_depth(map, i, j)) - want));
    }
  }
  CHECK(worst <= 0.5 * step + 1e-6);
  // Round trip.
  const Vector<u8> bytes = water::depth_map_bytes(map);
  // Version 3 (S100 stage B): a 44-byte header, the mesh's three spacings after the deepest.
  CHECK(bytes.size() == 44u + map.size * map.size * 2u);
  CHECK(bytes[4] == 3u);  // the version
  water::DepthMap back;
  std::string error;
  REQUIRE_MESSAGE(
      water::read_depth_map(std::span<const u8>(bytes.data(), bytes.size()), back, &error), error);
  CHECK(back.bank_max == map.bank_max);
  CHECK(back.depth_max == map.depth_max);
  CHECK(back.mesh_far_m == map.mesh_far_m);
  CHECK(back.mesh_near_m == map.mesh_near_m);
  CHECK(back.mesh_grade == map.mesh_grade);
  CHECK(map.mesh_far_m > 0.0f);
  CHECK(std::equal(back.texels.begin(), back.texels.end(), map.texels.begin()));
  // A version-1 file: a 32-byte header with 0 in word 3 and texels over [0, depth_max]; read with
  // no bank, as before, and the mesh's spacing taken as four texels.
  Vector<u8> v1;
  for (u32 i = 0; i < bytes.size(); ++i)
    if (i < 32u || i >= 44u) v1.push_back(bytes[i]);
  v1[4] = 1u;
  v1[12] = v1[13] = v1[14] = v1[15] = 0u;
  REQUIRE(water::read_depth_map(std::span<const u8>(v1.data(), v1.size()), back, &error));
  CHECK(back.bank_max == 0.0f);
  CHECK(back.mesh_far_m == 4.0f * back.texel_m);
  CHECK(water::depth_map_depth(back, 0, 0) >= 0.0f);
  // A version this reader does not know is refused.
  v1[4] = 4u;
  CHECK_FALSE(water::read_depth_map(std::span<const u8>(v1.data(), v1.size()), back, &error));
}

TEST_CASE("swash: a body's tide and drain are read, and refused with a sentence") {
  scene::WaterBody b;
  b.name = "sea";
  scene::WaterCircle c;
  c.radius_m = 5.0f;
  b.shape.circle = c;
  b.tide_m = 1.5f;
  b.drain_s = 30.0f;
  water::Body body;
  std::string error;
  REQUIRE(water::read_body(b, body, &error));
  CHECK(body.tide_m == 0.0f);  // a closed body has no tide
  CHECK(body.drain_s == 30.0f);
  b.open = true;
  REQUIRE(water::read_body(b, body, &error));
  CHECK(body.tide_m == 1.5f);
  b.tide_m = -1.0f;
  CHECK_FALSE(water::read_body(b, body, &error));
  CHECK(error.find("tide_m") != std::string::npos);
  b.tide_m = 0.0f;
  b.drain_s = 0.0f;
  CHECK_FALSE(water::read_body(b, body, &error));
  CHECK(error.find("drain_s") != std::string::npos);
  // The bank a body with a tide stores covers twice the tide and a metre.
  b.drain_s = 20.0f;
  b.tide_m = 3.0f;
  REQUIRE(water::read_body(b, body, &error));
  water::Mesh mesh;
  const scene_gen::Ground none;
  water::build_mesh(body, none, mesh);
  water::DepthMap map;
  water::build_depth_map(body, mesh, none, map);
  CHECK(map.bank_max == 0.0f);  // a flat ground at the level has no bank
}

TEST_CASE("swash: the wind's wave over a fetch, and Stockdon's run-up") {
  // JONSWAP's peak period against the fetch law's own, 2 pi / (22 (g^2 / U F)^(1/3)), and the
  // significant height against the fetch-limited growth law (Hasselmann et al. 1973; CEM
  // II-2: g Hm0 / U^2 = 1.6e-3 (g F / U^2)^(1/2)), which the spectrum's own variance meets to a
  // fifth.
  const auto law = [](f64 u, f64 f) {
    return 1.6e-3 * u * u / 9.81 * std::sqrt(9.81 * f / (u * u));
  };
  const gfx::SwashWave lake = gfx::swash_wave(5.0, 2000.0);
  const gfx::SwashWave big = gfx::swash_wave(10.0, 20000.0);
  MESSAGE("5 m/s over 2 km: H " << lake.height_m << " m, T " << lake.period_s << " s; 10 m/s over "
                                << "20 km: H " << big.height_m << " m, T " << big.period_s << " s");
  CHECK(lake.period_s == doctest::Approx(1.343).epsilon(0.01));
  CHECK(lake.height_m == doctest::Approx(law(5.0, 2000.0)).epsilon(0.2));
  CHECK(big.height_m == doctest::Approx(law(10.0, 20000.0)).epsilon(0.2));
  CHECK(lake.height_m < 0.2);  // centimetres
  CHECK(big.height_m > 0.3);   // decimetres
  CHECK(gfx::swash_wave(0.0, 2000.0).height_m == 0.0);
  // Stockdon et al. (2006) eq. 19, worked by hand: a lake's 0.1 m, 1.5 s wave on 1:10 runs up
  // 5.48 cm (shore.md); an ocean's 1 m, 10 s wave on a 0.08 foreshore 0.984 m.
  CHECK(gfx::stockdon_r2(0.1, 1.5, 0.1) == doctest::Approx(0.0548).epsilon(0.005));
  CHECK(gfx::stockdon_r2(1.0, 10.0, 0.08) == doctest::Approx(0.984).epsilon(0.005));
  CHECK(gfx::stockdon_r2(0.0, 10.0, 0.08) == 0.0);
  // The period rounded onto the water's clock: whole groups in 1,024 s.
  const f64 t = gfx::swash_period(lake.period_s);
  const f64 groups = gfx::k_swash_clock_s / (t * gfx::k_swash_group);
  CHECK(std::abs(groups - std::round(groups)) < 1e-9);
  CHECK(t == doctest::Approx(lake.period_s).epsilon(0.02));
}

TEST_CASE("swash: the front is periodic on the water's clock and bounded by its reach") {
  gfx::SwashPlace p;
  p.run_up_m = 0.08;
  p.period_s = gfx::swash_period(1.6);
  p.phase = 0.37;
  p.jitter = 1.2;
  f64 lo = 1e9, hi = -1e9;
  for (u32 i = 0; i < 20000; ++i) {
    const f64 t = 1024.0 * static_cast<f64>(i) / 20000.0;
    const f64 z = gfx::swash_front(p, t);
    lo = std::min(lo, z);
    hi = std::max(hi, z);
    CHECK(std::abs(gfx::swash_front(p, t + gfx::k_swash_clock_s) - z) < 1e-9);
  }
  MESSAGE("front over 1,024 s: " << lo << " to " << hi << " m");
  CHECK(lo >= -gfx::k_swash_rundown * p.run_up_m - 1e-12);
  CHECK(hi <= p.run_up_m * p.jitter + 1e-12);
  CHECK(hi > 0.99 * p.run_up_m * p.jitter);  // the group's largest reaches it
  // Continuous across a wave's start: every wave starts and ends at the rundown.
  const f64 start = (10.0 - p.phase) * p.period_s;  // wave 10 begins
  CHECK(std::abs(gfx::swash_front(p, start - 1e-9) - gfx::swash_front(p, start + 1e-9)) < 1e-6);
}

TEST_CASE("swash: the last time the front reached a height, closed form against a scan") {
  gfx::SwashPlace p;
  p.run_up_m = 0.1;
  p.period_s = gfx::swash_period(2.0);
  p.phase = 0.61;
  p.jitter = 0.9;
  const f64 dt = p.period_s / 4000.0;
  u64 state = 0x9e3779b97f4a7c15ull;
  const auto next = [&]() {
    state = state * 6364136223846793005ull + 1442695040888963407ull;
    return static_cast<f64>(state >> 11) / 9007199254740992.0;
  };
  u32 under = 0, never = 0, aged = 0;
  f64 worst = 0.0;
  for (u32 n = 0; n < 1000; ++n) {
    const f64 t = 50.0 + 900.0 * next();
    const f64 h = -0.03 + 0.13 * next();
    const f64 closed = gfx::swash_age(p, t, h);
    // The scan: back from t in steps of a 4,000th of a period over two groups.
    f64 scan = gfx::k_swash_never;
    const u32 steps = 2 * gfx::k_swash_group * 4000;
    for (u32 s = 0; s <= steps; ++s) {
      if (gfx::swash_front(p, t - s * dt) >= h) {
        scan = s * dt;
        break;
      }
    }
    if (closed == 0.0) ++under;
    if (closed >= gfx::k_swash_never) ++never;
    if (closed > 0.0 && closed < gfx::k_swash_never) ++aged;
    if (scan >= gfx::k_swash_never || closed >= gfx::k_swash_never) {
      CHECK(scan == closed);
    } else {
      worst = std::max(worst, std::abs(scan - closed));
    }
  }
  MESSAGE("t_last: " << under << " under the sheet, " << aged << " drying, " << never
                     << " never reached; worst " << worst << " s against a scan step of " << dt);
  CHECK(worst <= dt + 1e-9);
  CHECK(under > 50u);
  CHECK(aged > 300u);
  CHECK(never > 20u);
}

// ---- S102: the swash is the slope's (docs/experiments/shore-mechanics.md) -----------------------

TEST_CASE(
    "swash: a place's run-up is Stockdon's on its own slope, under the steep shore's ceiling") {
  // The formula with the slope taken out is the formula: to rounding, on a lake's shore and an
  // ocean's, gentle and steep.
  for (const f64 beta : {0.01, 0.033, 0.08, 0.125, 0.3}) {
    for (const auto& w :
         {gfx::SwashWave{0.1, 1.5}, gfx::SwashWave{1.1, 4.7}, gfx::SwashWave{1.0, 10.0}}) {
      const f64 whole = gfx::stockdon_r2(w.height_m, w.period_s, beta);
      const f64 local =
          gfx::swash_local_run_up(gfx::swash_reach_scale(w.height_m, w.period_s), 1e9, beta);
      CHECK(std::abs(local - whole) <= 1e-12 * whole);
      // Under the ceiling the place's run-up is Stockdon's; over it, 1.97 wave heights.
      const f64 capped = gfx::swash_run_up(w.height_m, w.period_s, beta);
      CHECK(capped == doctest::Approx(std::min(whole, 1.97 * w.height_m)).epsilon(1e-12));
    }
  }
  // A 1 m, 12 s swell on a 1:2.5 rock: Stockdon's fit would send it 4.8 m up; the ceiling holds it
  // at Van der Meer's 1.97 wave heights.
  CHECK(gfx::stockdon_r2(1.0, 12.0, 0.4) == doctest::Approx(4.84).epsilon(0.005));
  CHECK(gfx::swash_run_up(1.0, 12.0, 0.4) == doctest::Approx(1.97).epsilon(1e-12));
  // The beach scene's sea (1.1 m at 4.7 s) on its long beach and in its pocket: one body, two
  // run-ups.
  const f64 gentle = gfx::swash_run_up(1.1, 4.7, 1.0 / 30.0);
  const f64 pocket = gfx::swash_run_up(1.1, 4.7, 1.0 / 8.0);
  MESSAGE("1.1 m at 4.7 s: " << gentle << " m up 1:30, " << pocket << " m up 1:8");
  // Worked by hand from eq. 19: L0 = 34.49 m, sqrt(H0 L0) = 6.160.
  CHECK(gentle == doctest::Approx(0.3095).epsilon(0.005));
  CHECK(pocket == doctest::Approx(0.6797).epsilon(0.005));
}

TEST_CASE("swash: a sheet climbs as a projectile and lasts as long as its slope keeps it") {
  // A steep shore under a long swell, so one sheet is on the beach at a time: 1 m at 10 s on 1:5.
  gfx::SwashPlace p;
  p.slope = 0.2;
  p.period_s = gfx::swash_period(10.0);
  p.run_up_m = gfx::swash_run_up(1.0, 10.0, p.slope);
  p.phase = 0.0;
  const f64 g = gfx::k_swash_g;
  const f64 z_lo = -gfx::k_swash_rundown * p.run_up_m;
  f64 worst = 0.0;
  u32 free_waves = 0;
  for (i64 wave = 3; wave < 3 + static_cast<i64>(gfx::k_swash_group); ++wave) {
    const f64 reach = gfx::swash_reach(p, wave);
    const f64 excursion = reach - z_lo;
    const f64 span = gfx::swash_span(p, reach);
    // The ballistic form (Shen and Meyer 1963): launched at u0 = sqrt(2 g E) along the slope and
    // slowed by g beta, the front tops out after u0 / (g beta) = sqrt(2 E / g) / beta seconds;
    // the uprush is `k_swash_uprush` of the sheet's life.
    const f64 uprush_s = std::sqrt(2.0 * excursion / g) / p.slope;
    CHECK(span * gfx::k_swash_uprush * p.period_s == doctest::Approx(uprush_s).epsilon(1e-12));
    if (span > 1.0) continue;  // the next wave arrives over this one: its own case below
    ++free_waves;
    const f64 u0 = std::sqrt(2.0 * g * excursion);
    for (u32 s = 1; s < 50; ++s) {
      const f64 tau = uprush_s * static_cast<f64>(s) / 50.0;
      // Height of a projectile on the slope: beta (u0 tau - g beta tau^2 / 2) over the rundown.
      const f64 projectile = z_lo + p.slope * (u0 * tau - 0.5 * g * p.slope * tau * tau);
      const f64 front = gfx::swash_front(p, static_cast<f64>(wave) * p.period_s + tau);
      worst = std::max(worst, std::abs(front - projectile));
    }
    // And the beach is bare from the sheet's end to the next wave: the front back at the rundown.
    const f64 after = (static_cast<f64>(wave) + 0.5 * (span + 1.0)) * p.period_s;
    CHECK(gfx::swash_front(p, after) == doctest::Approx(z_lo).epsilon(1e-12));
  }
  MESSAGE("uprush against the projectile: worst " << worst << " m over " << free_waves
                                                  << " waves that return before the next");
  CHECK(worst < 1e-9);
  CHECK(free_waves >= 3u);
  // The same wave on two slopes: the gentler holds its sheet longer, by the slopes' ratio (the
  // launch speed for a given reach is the same, the deceleration is the slope's).
  gfx::SwashPlace gentle = p;
  gentle.slope = 0.1;
  const f64 reach = gfx::swash_reach(p, 5);
  CHECK(gfx::swash_span(gentle, reach) ==
        doctest::Approx(2.0 * gfx::swash_span(p, reach)).epsilon(1e-12));
  // No slope: S94's sheet, one period long whatever the beach.
  gfx::SwashPlace clocked = p;
  clocked.slope = 0.0;
  CHECK(gfx::swash_span(clocked, reach) == 1.0);
}

TEST_CASE("swash: on a gentle beach the next bore arrives over the backwash") {
  // The beach scene's sea on its 1:30 beach and on a 1:5 shingle bank under a 10 s swell.
  gfx::SwashPlace gentle;
  gentle.slope = 1.0 / 30.0;
  gentle.period_s = gfx::swash_period(4.7);
  gentle.run_up_m = gfx::swash_run_up(1.1, 4.7, gentle.slope);
  gentle.phase = 0.23;
  gfx::SwashPlace steep;
  steep.slope = 0.2;
  steep.period_s = gfx::swash_period(10.0);
  steep.run_up_m = gfx::swash_run_up(1.0, 10.0, steep.slope);
  steep.phase = 0.23;
  const f64 gentle_span = gfx::swash_span(gentle, gentle.run_up_m);
  const f64 steep_span = gfx::swash_span(steep, 0.6 * steep.run_up_m);
  MESSAGE("a sheet's life: " << gentle_span << " periods on 1:30 under 4.7 s, " << steep_span
                             << " on 1:5 under 10 s (a group's smaller wave)");
  CHECK(gentle_span > 3.0);  // three bores and more on the beach at once
  CHECK(steep_span < 1.0);   // up and back before the next
  // The gentle beach's waterline never gets back to the rundown: when a bore arrives the sheets
  // before it still stand on the sand. The steep bank's does, every wave it can.
  f64 gentle_low = 1e9, steep_low = 1e9;
  const f64 gentle_rundown = -gfx::k_swash_rundown * gentle.run_up_m;
  const f64 steep_rundown = -gfx::k_swash_rundown * steep.run_up_m;
  for (u32 i = 0; i < 40000; ++i) {
    const f64 t = 1024.0 * static_cast<f64>(i) / 40000.0;
    gentle_low = std::min(gentle_low, gfx::swash_front(gentle, t));
    steep_low = std::min(steep_low, gfx::swash_front(steep, t));
    // Periodic on the water's clock, as S94's was.
    if (i % 16 == 0)
      CHECK(std::abs(gfx::swash_front(gentle, t + gfx::k_swash_clock_s) -
                     gfx::swash_front(gentle, t)) < 1e-9);
  }
  MESSAGE("lowest waterline: " << gentle_low << " m on the gentle beach (rundown " << gentle_rundown
                               << "), " << steep_low << " m on the steep (rundown " << steep_rundown
                               << ")");
  CHECK(gentle_low > 0.0);  // above the still level throughout: the sheets overlap
  CHECK(steep_low == doctest::Approx(steep_rundown).epsilon(1e-9));
  // The closed form of the last crossing holds with sheets that overlap: against a scan back over
  // a group and the longest span.
  const f64 dt = gentle.period_s / 1000.0;
  u64 state = 0x2545f4914f6cdd1dull;
  const auto next = [&]() {
    state = state * 6364136223846793005ull + 1442695040888963407ull;
    return static_cast<f64>(state >> 11) / 9007199254740992.0;
  };
  u32 under = 0, never = 0, aged = 0;
  f64 worst = 0.0;
  for (u32 n = 0; n < 400; ++n) {
    const f64 t = 100.0 + 800.0 * next();
    const f64 h = gentle_rundown + (1.25 * gentle.run_up_m - gentle_rundown) * next();
    const f64 closed = gfx::swash_age(gentle, t, h);
    f64 scan = gfx::k_swash_never;
    const u32 steps = (gfx::k_swash_group + gfx::k_swash_overlap) * 1000;
    for (u32 s = 0; s <= steps; ++s) {
      if (gfx::swash_front(gentle, t - s * dt) >= h) {
        scan = s * dt;
        break;
      }
    }
    if (closed == 0.0) ++under;
    if (closed >= gfx::k_swash_never) ++never;
    if (closed > 0.0 && closed < gfx::k_swash_never) ++aged;
    if (scan >= gfx::k_swash_never || closed >= gfx::k_swash_never) {
      CHECK(scan == closed);
    } else {
      worst = std::max(worst, std::abs(scan - closed));
    }
  }
  MESSAGE("t_last with overlap: " << under << " under the sheet, " << aged << " drying, " << never
                                  << " never reached; worst " << worst << " s against a step of "
                                  << dt);
  CHECK(worst <= dt + 1e-9);
  CHECK(under > 40u);
  CHECK(aged > 40u);
  CHECK(never > 20u);
}

// ---- W174: the height a water pixel asks its front about (docs/subsystems/water.md, "One sheet";
// docs/experiments/shore-mechanics.md, "The dry lens") --------------------------------------------

namespace {

// **A sea 5 km wide over a concave beach**, the outline 20 m up the sand as a coast's is drawn: the
// mesh's vertex budget spaces it 44 m, so the depth map's texels are 11 m, while its rings at the
// outline are a few metres apart. The sand falls seaward at 1:20 from the still waterline and
// flattens with a curvature of 0.0016 per metre for 25 m, then goes on at 1:100. A quadratic
// B-spline over samples h apart reads ground of curvature c by h^2 c / 8 too high: 25 mm here.
constexpr f64 k_sea_half_m = 2560.0;
constexpr f64 k_sea_shore_x = -2540.0;
constexpr f64 k_sea_face = 0.05;
constexpr f64 k_sea_curvature = 0.0016;
constexpr f64 k_sea_concave_m = 25.0;
constexpr f64 k_sea_swell_m = 1.0;
constexpr f64 k_sea_swell_s = 10.0;

// The sand's height over the still level, a function of the distance out from the still waterline.
f64 sea_sand(f64 x) noexcept {
  const f64 out = x - k_sea_shore_x;
  const f64 bent = std::min(out, k_sea_concave_m);
  const f64 past = k_sea_curvature * k_sea_concave_m - k_sea_face;  // the slope from there on
  const f64 y = (0.5 * k_sea_curvature * bent - k_sea_face) * bent + past * (out - bent);
  return std::clamp(y, -20.0, 20.0);
}

f64 sea_ground(const void*, i64 x_mm, i64) noexcept {
  return sea_sand(static_cast<f64>(x_mm) / 1000.0);
}

// A point of the lifted mesh that is seen: its surface is at or over the sand under it.
struct SheetPoint {
  f64 x = 0.0;
  f64 z = 0.0;
  f64 surface = 0.0;  // the drawn surface's height over the still level
  f64 t = 0.0;
  bool edge = false;  // where the mesh cuts the sand; else a little way inside the water from there
};

struct WideSea {
  gfx::WaterSurface surface;
  Vector<f32> field;
  Vector<SheetPoint> points;
};

// The engine's own mesh, depth map and field, the mesh's vertices lifted by the reference's
// `vertex_lift` at 96 times over a group of waves, and each of its edges near the shore that cuts
// the sand cut to where it does.
WideSea build_wide_sea() {
  WideSea sea;
  scene::WaterBody block;
  block.name = "sea";
  block.open = true;
  block.wind_follow = false;
  // The mesh's spacing starts at a third of this, a metre at the most, and grows by quarters to
  // the budget: 1.25^17 m, 44.4, and a texel a quarter of it. The default's 2 m would end at 46.3.
  block.shore_m = 3.0f;
  block.swell_height_m = static_cast<f32>(k_sea_swell_m);
  block.swell_period_s = static_cast<f32>(k_sea_swell_s);
  block.swell_direction_deg = 180.0f;
  block.shape.polygon = {
      WorldPos{-k_sea_half_m, 0, -k_sea_half_m}, WorldPos{k_sea_half_m, 0, -k_sea_half_m},
      WorldPos{k_sea_half_m, 0, k_sea_half_m}, WorldPos{-k_sea_half_m, 0, k_sea_half_m}};
  scene_gen::Ground ground;
  ground.surface_fn = &sea_ground;
  water::Body body;
  std::string error;
  REQUIRE_MESSAGE(water::read_body(block, body, &error), error);
  REQUIRE(std::abs(body.center.x) < 1e-6);  // so body-local x is the world's
  water::Mesh mesh;
  REQUIRE_MESSAGE(water::build_mesh(body, ground, mesh, &error), error);
  water::DepthMap map;
  water::build_depth_map(body, mesh, ground, map);

  renderer::SceneWater water;
  water.body = block;
  water.shading.wave_amplitude_m = 0.0f;
  water.swell_train_m = block.swell_height_m;
  water.swell_train_period_s = block.swell_period_s;
  water.swell_train_to = Vec2{-1.0f, 0.0f};
  water.depth.size = map.size;
  water.depth.origin = map.origin;
  water.depth.texel_m = map.texel_m;
  water.depth.depth_max = map.depth_max;
  water.depth.bank_max = map.bank_max;
  water.depth.mesh_far_m = map.mesh_far_m;
  water.depth.mesh_near_m = map.mesh_near_m;
  water.depth.mesh_grade = map.mesh_grade;
  water.depth.texels = map.texels;
  renderer::water_surface_of(water, renderer::water_swash_numbers(water), sea.surface, sea.field);
  MESSAGE("a sea of " << map.size << " texels of " << map.texel_m << " m, " << mesh.positions.size()
                      << " vertices; run-up " << sea.surface.run_up_m << " m, period "
                      << sea.surface.period_s << " s");
  REQUIRE(sea.surface.run_up_m > 0.1f);

  // The shore's vertices on 640 m of beach, and the edges between them, each once: two triangles
  // that share an edge run it opposite ways.
  const auto near_shore = [&](u32 v) {
    return static_cast<f64>(mesh.positions[v].x) < k_sea_shore_x + 35.0 &&
           std::abs(static_cast<f64>(mesh.positions[v].z)) < 320.0;
  };
  Vector<u32> shore;
  for (u32 v = 0; v < mesh.positions.size(); ++v)
    if (near_shore(v)) shore.push_back(v);
  Vector<u32> edges;
  for (u32 i = 0; i + 2 < mesh.indices.size(); i += 3) {
    for (u32 k = 0; k < 3; ++k) {
      const u32 a = mesh.indices[i + k];
      const u32 b = mesh.indices[i + (k + 1) % 3];
      if (a >= b || !near_shore(a) || !near_shore(b)) continue;
      edges.push_back(a);
      edges.push_back(b);
    }
  }
  Vector<f64> lifted(mesh.positions.size());
  const f64 group_s =
      static_cast<f64>(gfx::k_swash_group) * static_cast<f64>(sea.surface.period_s);
  constexpr u32 k_instants = 96;
  for (u32 n = 0; n < k_instants; ++n) {
    const f64 t = group_s * static_cast<f64>(n) / static_cast<f64>(k_instants);
    for (const u32 v : shore) {
      const Vec3 p = mesh.positions[v];
      lifted[v] = static_cast<f64>(p.y) +
                  water_ref::vertex_lift(sea.surface, sea.field.data(), static_cast<f64>(p.x),
                                         static_cast<f64>(p.z), static_cast<f64>(mesh.uvs[v].x), t,
                                         0.0);
    }
    for (u32 e = 0; e < edges.size(); e += 2) {
      const Vec3 a = mesh.positions[edges[e]];
      const Vec3 b = mesh.positions[edges[e + 1]];
      const f64 dx = static_cast<f64>(b.x) - static_cast<f64>(a.x);
      const f64 dz = static_cast<f64>(b.z) - static_cast<f64>(a.z);
      const f64 rise = lifted[edges[e + 1]] - lifted[edges[e]];
      const auto point = [&](f64 u) {
        SheetPoint p;
        p.x = static_cast<f64>(a.x) + dx * u;
        p.z = static_cast<f64>(a.z) + dz * u;
        p.surface = lifted[edges[e]] + rise * u;
        p.t = t;
        return p;
      };
      const auto seen = [&](const SheetPoint& p) { return p.surface >= sea_sand(p.x); };
      const bool wet_a = seen(point(0.0));
      if (wet_a == seen(point(1.0))) continue;
      const f64 water_end = wet_a ? 0.0 : 1.0;
      f64 in = water_end;
      f64 out = 1.0 - water_end;
      for (u32 i = 0; i < 60; ++i) {
        const f64 mid = 0.5 * (in + out);
        (seen(point(mid)) ? in : out) = mid;
      }
      SheetPoint cut = point(in);
      cut.edge = true;
      sea.points.push_back(cut);
      const f64 left = std::abs(water_end - in) * std::sqrt(dx * dx + dz * dz);
      for (const f64 step : {0.1, 0.3, 0.9}) {
        if (step >= left) break;
        const SheetPoint inside = point(in + (water_end - in) * step / left);
        if (seen(inside)) sea.points.push_back(inside);
      }
    }
  }
  return sea;
}

// One solve of the field for the cases that read it.
const WideSea& wide_sea() {
  static const WideSea sea = build_wide_sea();
  return sea;
}

// The two sides' question at a point, heights over the still level as `water_pixel` and
// `water_swash_saturation` take them: the ground's pixel asks of the drawn sand, the sea's of
// `sheet_ground`, and until W174 the sea's asked of the field alone.
struct SheetAnswer {
  f64 sand = 0.0;
  f64 field = 0.0;
  f64 asked = 0.0;  // by the sea's pixel
  f64 front = 0.0;  // over the still level, the shore's own level in it
  f64 run_up = 0.0;
};

SheetAnswer ask_sheet(const WideSea& sea, const SheetPoint& p) {
  const water_ref::Field f = water_ref::field_at(sea.surface, sea.field.data(), p.x, p.z);
  const gfx::SwashPlace place = water_ref::swash_place(sea.surface, f, p.x, p.z);
  SheetAnswer a;
  a.sand = sea_sand(p.x);
  a.field = -f.depth;
  a.asked = water_ref::sheet_ground(a.field, p.surface);
  a.front = water_ref::place_level(sea.surface, f) + gfx::swash_front(place, p.t);
  a.run_up = place.run_up_m;
  return a;
}

}  // namespace

// **Fails if the sea's pixel asks of any height but the sand's where the mesh cuts it**: with
// `sheet_ground` returning the field's ground, as `water_pixel` asked until W174, `apart` is
// `lens`, the points at which the front stands between the sand and the field's reading of it.
// `lens` and the misreading are asserted too, so a finer depth map or a fixture whose front never
// stands there fails the case rather than leave it with nothing to find.
TEST_CASE("swash: where the mesh cuts the sand the sea and the ground answer alike") {
  const WideSea& sea = wide_sea();
  u32 cuts = 0, apart = 0, lens = 0, ties = 0;
  f64 least_misread = 1e9;
  f64 most_misread = -1e9;
  for (const SheetPoint& p : sea.points) {
    if (!p.edge) continue;
    ++cuts;
    const SheetAnswer a = ask_sheet(sea, p);
    least_misread = std::min(least_misread, a.field - a.sand);
    most_misread = std::max(most_misread, a.field - a.sand);
    // The cut is found to rounding, and a front that stands within a micrometre of it is no answer.
    if (std::abs(a.sand - a.front) < 1e-6) {
      ++ties;
      continue;
    }
    const bool ground_wet = a.sand < a.front;
    if (ground_wet != (a.asked <= a.front)) ++apart;
    if (ground_wet && a.field > a.front) ++lens;
  }
  MESSAGE(cuts << " cuts: the field over the sand by " << 1000.0 * least_misread << " to "
               << 1000.0 * most_misread << " mm; " << lens
               << " where the field alone bares sand under the front; " << ties << " ties");
  REQUIRE(cuts > 200u);
  CHECK(ties * 100u < cuts);
  CHECK(least_misread >= 0.01);
  CHECK(lens > 0u);
  CHECK(apart == 0u);
}

// **Fails if the rule wets sand that stands over the front**: a height asked about lower than the
// drawn surface, by a margin or by the front raised to meet the field, is under a front the sand is
// over. Also holds what the page says the bound does to a pixel both rules cover: its sheet
// is no thinner, and thicker by no more than half of what the field stands over the surface.
TEST_CASE("swash: the surface's bound wets no sand that stands over the front") {
  const WideSea& sea = wide_sea();
  u32 dry = 0, wetted = 0, wetted_before = 0, covered = 0, wrong_depth = 0;
  f64 most_thicker = 0.0;
  for (const SheetPoint& p : sea.points) {
    const SheetAnswer a = ask_sheet(sea, p);
    if (a.sand > a.front + 1e-6) {
      ++dry;
      if (a.asked <= a.front) ++wetted;
      if (a.field <= a.front) ++wetted_before;
      continue;
    }
    if (a.field > a.front) continue;
    ++covered;
    const f64 most = 0.25 * a.run_up + 0.02;
    const f64 thicker =
        std::min(0.5 * (a.front - a.asked), most) - std::min(0.5 * (a.front - a.field), most);
    most_thicker = std::max(most_thicker, thicker);
    if (thicker < 0.0 || thicker > 0.5 * std::max(a.field - p.surface, 0.0) + 1e-12) ++wrong_depth;
  }
  MESSAGE(dry << " points of sand over the front, " << covered
              << " covered by both rules, their sheet thicker by at most " << 1000.0 * most_thicker
              << " mm");
  CHECK(dry > 0u);
  CHECK(covered > 0u);
  CHECK(wetted_before == 0u);  // the field is over this sand, so both rules bare it
  CHECK(wetted == 0u);
  CHECK(wrong_depth == 0u);
}

// **Fails if the rule is anything but the lower of the two**: a margin, a blend or a rounding on
// the way moves a pixel whose surface is at or over the field's ground, which W174 leaves as it
// was.
TEST_CASE("swash: a surface at or over the field's ground leaves the height asked to the bit") {
  u64 state = 0x9e3779b97f4a7c15ull;
  const auto next = [&]() {
    state = state * 6364136223846793005ull + 1442695040888963407ull;
    return static_cast<f64>(state >> 11) / 9007199254740992.0;
  };
  u32 over = 0, under = 0, moved = 0;
  for (u32 n = 0; n < 20000; ++n) {
    const f64 field = -2.0 + 4.0 * next();
    const f64 surface = n % 16 == 0 ? field : field + 0.2 * (next() - 0.5);
    const f64 asked = water_ref::sheet_ground(field, surface);
    const f64 want = surface >= field ? field : surface;
    ++(surface >= field ? over : under);
    if (std::bit_cast<u64>(asked) != std::bit_cast<u64>(want)) ++moved;
  }
  CHECK(over > 5000u);
  CHECK(under > 5000u);
  CHECK(moved == 0u);
}

// **Fails if water.slang's place, front or `water_sheet_ground` is not the reference's**, which the
// two cases over the sea above rest on: the same points through the shader's functions over the
// same field, on this GPU. It does not see which height `water_pixel` hands them.
TEST_CASE("swash: the shader asks the front about the reference's height") {
#if __has_include(<shaders/swash_probe.spv.h>)
  // Before the device: an open device holds the machine's GPU lock, and the solve is the CPU's.
  const WideSea& sea = wide_sea();
  gfx::Device device;
  std::string error;
  if (!device.create(gfx::DeviceOptions{}, &error)) {
    MESSAGE("no GPU here, so the shader's functions were not read: " << error);
    return;
  }
  constexpr u32 k_most = 4096;
  const u32 stride = (sea.points.size() + k_most) / k_most;  // over the whole group, 1 or more
  Vector<Vec4> points;
  for (u32 i = 0; i < sea.points.size(); i += stride) {
    const SheetPoint& p = sea.points[i];
    points.push_back(Vec4{static_cast<f32>(p.x), static_cast<f32>(p.z), static_cast<f32>(p.surface),
                          static_cast<f32>(p.t)});
  }
  const u32 count = points.size();
  REQUIRE(count > 200u);
  struct ProbeParams {
    u64 shore = 0;
    u64 points = 0;
    u64 out = 0;
    u32 count = 0;
    u32 pad = 0;
  };
  static_assert(sizeof(ProbeParams) == 32);
  constexpr gfx::BufferUsage k_usage =
      gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress;
  const u64 field_bytes = u64{sea.field.size()} * sizeof(f32);
  const u64 point_bytes = u64{count} * sizeof(Vec4);
  gfx::BufferResource b_field, b_surface, b_shore, b_points, b_out;
  REQUIRE_MESSAGE(gfx::create_buffer(device, field_bytes, k_usage, true, b_field, &error), error);
  REQUIRE_MESSAGE(
      gfx::create_buffer(device, sizeof(gfx::WaterSurface), k_usage, true, b_surface, &error),
      error);
  REQUIRE_MESSAGE(
      gfx::create_buffer(device, sizeof(gfx::WaterShore), k_usage, true, b_shore, &error), error);
  REQUIRE_MESSAGE(gfx::create_buffer(device, point_bytes, k_usage, true, b_points, &error), error);
  REQUIRE_MESSAGE(gfx::create_buffer(device, point_bytes, k_usage, true, b_out, &error), error);
  gfx::WaterSurface surface = sea.surface;
  surface.field = b_field.address;
  // The record as the GPU scene writes it for a lifted body, in what the place reads of it.
  gfx::WaterShore shore;
  shore.run_up_m = surface.run_up_m;
  shore.period_s = surface.period_s;
  shore.slope = surface.slope;
  shore.surface = b_surface.address;
  std::memcpy(b_field.mapped, sea.field.data(), field_bytes);
  std::memcpy(b_surface.mapped, &surface, sizeof(surface));
  std::memcpy(b_shore.mapped, &shore, sizeof(shore));
  std::memcpy(b_points.mapped, points.data(), point_bytes);
  gfx::ShaderModuleHandle module = gfx::create_shader_module(
      device, shaders::k_swash_probe_spirv, shaders::k_swash_probe_spirv_size, &error);
  REQUIRE_MESSAGE(module.valid(), error);
  gfx::ComputePipeline pipeline;
  REQUIRE_MESSAGE(gfx::create_compute_pipeline(device, module, "swash_probe_main", {},
                                               sizeof(ProbeParams), pipeline, &error),
                  error);
  ProbeParams params;
  params.shore = b_shore.address;
  params.points = b_points.address;
  params.out = b_out.address;
  params.count = count;
  REQUIRE_MESSAGE(gfx::submit_immediate(
                      device,
                      [&](gfx::CommandList cb) {
                        cb.bind_pipeline(gfx::BindPoint::Compute, pipeline.pipeline);
                        cb.push_constants(pipeline.layout, gfx::ShaderStage::Compute, 0,
                                          sizeof(params), &params);
                        cb.dispatch((count + 63) / 64, 1, 1);
                      },
                      &error),
                  error);
  // Float against double from the same float inputs: the field's texel coordinate is good to 3e-5
  // of a texel here, 2e-5 m of ground on this beach, and the arrival's seconds to 1e-4, 1e-4 m of
  // front at its fastest. A tenth of a millimetre and a millimetre leave each five times or more.
  const auto* out = static_cast<const Vec4*>(b_out.mapped);
  f64 worst_height = 0.0, worst_front = 0.0;
  u32 bounded = 0, apart = 0;
  for (u32 i = 0; i < count; ++i) {
    SheetPoint p;
    p.x = static_cast<f64>(points[i].x);
    p.z = static_cast<f64>(points[i].y);
    p.surface = static_cast<f64>(points[i].z);
    p.t = static_cast<f64>(points[i].w);
    const SheetAnswer a = ask_sheet(sea, p);
    const f64 asked = static_cast<f64>(out[i].x);
    const f64 front = static_cast<f64>(out[i].y) + static_cast<f64>(out[i].z);
    worst_height = std::max({worst_height, std::abs(asked - a.asked),
                             std::abs(static_cast<f64>(out[i].w) - a.field)});
    worst_front = std::max(worst_front, std::abs(front - a.front));
    if (a.asked < a.field) ++bounded;
    if (std::abs(a.asked - a.front) > 2e-3 && (asked <= front) != (a.asked <= a.front)) ++apart;
  }
  MESSAGE(count << " points, " << bounded << " asked about their surface: the heights apart by "
                << 1000.0 * worst_height << " mm at most, the fronts by " << 1000.0 * worst_front
                << " mm");
  CHECK(bounded > 0u);
  CHECK(worst_height <= 1e-4);
  CHECK(worst_front <= 1e-3);
  CHECK(apart == 0u);
  gfx::destroy_compute_pipeline(device, pipeline);
  gfx::destroy_shader_module(device, module);
  for (gfx::BufferResource* b : {&b_field, &b_surface, &b_shore, &b_points, &b_out})
    gfx::destroy_buffer(device, *b);
  device.destroy();
#else
  MESSAGE("no swash probe in this build, so the shader's functions were not read");
#endif
}

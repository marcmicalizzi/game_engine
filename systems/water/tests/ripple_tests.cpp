// Ripples under a light wind (W338 stage 1; docs/subsystems/water.md, "Ripples under a light
// wind"; the grounding, docs/experiments/small-water-under-wind.md), no device. With the ripples
// on, a wave table's wind sea is glass at and under 0.6 m/s and whole from 1.5, every band's
// wavenumber is the capillary-gravity relation's at its frequency, and every band's envelope
// travels at that relation's group speed; the frequencies, the phases, the directions and the
// clock's wrap are what they were. With them off, the table is the one before W338. The scene's
// reader and the wind's redraw carry the switch (`renderer.water.ripples`) to every table a body
// draws.
#include <core/math/math.h>
#include <domain/gfx/water_spectrum.h>
#include <domain/gfx/wind.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_wind.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>
#include <water_reference.h>  // domain/gfx/tests

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <string>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr f64 k_full_turn = 6.283185307179586;

// A tunable set for the case's length and given back after it.
struct ScopedTunable {
  tunables::Tunable* tunable = nullptr;
  std::string previous;
  ScopedTunable(const char* name, const char* value) {
    tunable = tunables::find(name);
    REQUIRE_MESSAGE(tunable != nullptr, std::string(name));
    tunable->append_value(previous);
    REQUIRE(tunable->set_from_text(value));
  }
  void set(const char* value) { REQUIRE(tunable->set_from_text(value)); }
  ~ScopedTunable() {
    if (tunable != nullptr) (void)tunable->set_from_text(previous);
  }
  ScopedTunable(const ScopedTunable&) = delete;
  ScopedTunable& operator=(const ScopedTunable&) = delete;
};

// The amplitudes of `on` are `share` times those of `off`, each within the two roundings to a
// float (a part in 2^23 each, so 1e-6 of the larger), and `off` has a wave to compare.
void check_share(const gfx::WaterWave (&on)[gfx::k_water_waves],
                 const gfx::WaterWave (&off)[gfx::k_water_waves], f64 share) {
  f64 largest = 0.0;
  for (u32 i = 0; i < gfx::k_water_waves; ++i) {
    const f64 want = share * static_cast<f64>(off[i].amplitude);
    const f64 got = static_cast<f64>(on[i].amplitude);
    CHECK(std::fabs(got - want) <= 1e-6 * static_cast<f64>(off[i].amplitude));
    largest = std::max(largest, static_cast<f64>(off[i].amplitude));
  }
  CHECK(largest > 0.0);
}

// A pool with its own light wind and nothing else (the reader refuses a scene with no meshes,
// terrain, ruins or placements: the terrain is the dunes channel_scene_tests.cpp stands on).
bool write_pool_scene(const std::string& path, f64 wind_m_s) {
  std::ofstream out(path, std::ios::binary);
  out << R"({
  "format": "engine.scene.v1",
  "name": "ripple-test",
  "terrain": {"size": 65, "extent": 32, "seed": 4, "dune_height": 0.6, "dune_wavelength": 12},
  "water": [{"name": "pool", "level_m": 0.2,
    "shape": {"circle": {"center": [3, 0, -6], "radius_m": 4}}, "wind_follow": false,
    "wind_m_s": )"
      << wind_m_s << R"(}]
}
)";
  return static_cast<bool>(out);
}

// The table the reader drew for the scene's one water body.
Vector<gfx::WaterWave> pool_table(const std::string& path) {
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
  u32 body = ~0u;
  for (u32 i = 0; i < desc.mesh_info.size(); ++i)
    if (desc.mesh_info[i].water.has_value()) body = i;
  REQUIRE(body != ~0u);
  return desc.mesh_info[body].water->waves;
}

// The table a frame wrote for the body, or false when it wrote none.
bool written(const Vector<WaterWindUpload>& uploads, gfx::WaterWave (&waves)[gfx::k_water_waves]) {
  for (const WaterWindUpload& up : uploads) {
    if (up.surface) continue;
    std::memcpy(waves, up.data, sizeof(waves));
    return true;
  }
  return false;
}

}  // namespace

// **The onset** (water_spectrum.h, "ripples under a light wind"): a pond's 50 m under 0.3 and
// 0.6 m/s is glass, under 1.0 m/s the share of its sea the smoothstep says, and from 1.5 m/s its
// sea whole — the amplitudes the table without the ripples drew, to the bit (the share is 1 and
// the density's product with 1 exact). Without the ripples nothing is gated: 0.3 m/s draws a sea.
TEST_CASE("water ripples: the onset is glass at and under 0.6 m/s and whole from 1.5") {
  const Vec2 wind{1.0f, 0.0f};
  for (const f64 u : {0.3, 0.6}) {
    gfx::WaterWave on[gfx::k_water_waves];
    gfx::water_spectrum(u, 50.0, wind, 3u, on, true);
    for (const gfx::WaterWave& w : on) {
      CHECK(w.amplitude == 0.0f);
      CHECK(w.steepness == 0.0f);
    }
    gfx::WaterWave off[gfx::k_water_waves];
    gfx::water_spectrum(u, 50.0, wind, 3u, off);
    f64 largest = 0.0;
    for (const gfx::WaterWave& w : off)
      largest = std::max(largest, static_cast<f64>(w.amplitude));
    CHECK(largest > 0.0);
  }
  for (const f64 u : {1.5, 2.0, 6.0}) {
    gfx::WaterWave on[gfx::k_water_waves];
    gfx::WaterWave off[gfx::k_water_waves];
    gfx::water_spectrum(u, 50.0, wind, 3u, on, true);
    gfx::water_spectrum(u, 50.0, wind, 3u, off);
    for (u32 i = 0; i < gfx::k_water_waves; ++i)
      CHECK(on[i].amplitude == off[i].amplitude);
  }
  // Under 1.0 m/s: (0.4 / 0.9)^2 (3 - 2 (0.4 / 0.9)) = 0.4170 of the sea's height.
  const f64 share = gfx::water_ripple_share(1.0);
  CHECK(share == doctest::Approx(0.41701).epsilon(1e-4));
  gfx::WaterWave on[gfx::k_water_waves];
  gfx::WaterWave off[gfx::k_water_waves];
  gfx::water_spectrum(1.0, 50.0, wind, 3u, on, true);
  gfx::water_spectrum(1.0, 50.0, wind, 3u, off);
  check_share(on, off, share);
  CHECK(gfx::water_ripple_share(0.6) == 0.0);
  CHECK(gfx::water_ripple_share(1.5) == 1.0);
}

// **The slowest wave** (the capillary-gravity relation, ω² = g k + (σ/ρ) k³): at its minimum
// phase speed k = (g ρ / σ)^(1/2), 366.8 /m (1.713 cm), the speed (4 g σ/ρ)^(1/4), 0.2313 m/s,
// and the group's speed the crests'. A band there, hand-made on the clock's whole cycles, moves
// with its crests: its height a quarter second later a quarter second of crest travel on is its
// height now, within what the envelope's whole number of cells a period leaves it (derivation at
// the bound). The same band with its envelope at gravity's one half is not: the envelope slides
// 0.42 of a cell under the crests in that quarter second.
TEST_CASE("water ripples: the band at 1.7 cm moves at 0.23 m/s, its envelope with its crests") {
  const f64 g = gfx::k_water_spectrum_g;
  const f64 tension = gfx::k_water_tension;
  const f64 k_min = std::sqrt(g / tension);
  const f64 omega_min = std::sqrt(2.0 * g * k_min);  // g k + (σ/ρ) k³ = 2 g k at the minimum
  const f64 k = gfx::water_capillary_k(omega_min);
  CHECK(k == doctest::Approx(k_min).epsilon(1e-12));
  CHECK(k_full_turn / k == doctest::Approx(0.01713).epsilon(1e-3));
  const f64 c_min = std::pow(4.0 * g * tension, 0.25);
  CHECK(omega_min / k == doctest::Approx(c_min).epsilon(1e-12));
  CHECK(c_min == doctest::Approx(0.2313).epsilon(1e-3));
  CHECK(gfx::water_group_ratio(k) == doctest::Approx(1.0).epsilon(1e-12));

  gfx::WaterWave band;
  band.direction = Vec2{1.0f, 0.0f};
  band.k = static_cast<f32>(k);
  band.amplitude = 1e-3f;
  band.cycles = static_cast<f32>(std::floor(omega_min * gfx::k_water_period_s / k_full_turn + 0.5));
  band.phase = 0.375f;
  band.group_ratio = static_cast<f32>(gfx::water_group_ratio(k));
  const f64 lambda = k_full_turn / static_cast<f64>(band.k);
  // The crests' speed the clock's whole cycles give the band: within 0.5 / 13826 of c_min's.
  const f64 c = lambda * static_cast<f64>(band.cycles) / gfx::k_water_period_s;
  CHECK(c == doctest::Approx(c_min).epsilon(1e-4));

  const f64 dt = 0.25;
  const f64 t0 = 10.0;
  const auto apart = [&](const gfx::WaterWave& w) {
    f64 worst = 0.0;
    for (u32 i = 0; i < 400; ++i) {
      const f64 x = 0.0017 * static_cast<f64>(i);  // ten cells of four wavelengths
      water_ref::Sum now;
      water_ref::Sum later;
      water_ref::wave_add(w, x, 0.25, t0, 0.0, 1.0, 0.0, now);
      water_ref::wave_add(w, x + c * dt, 0.25, t0 + dt, 0.0, 1.0, 0.0, later);
      worst = std::max(worst, std::fabs(later.height - now.height));
    }
    return worst;
  };
  // The bound: the envelope's u slides dt / T (cycles × ratio / 4 − cells) cells under the crests,
  // at most 0.5 dt / T = 1.2e-4 of a cell, and each of its two value-noise parts changes by at
  // most 3 a cell (smoothstep's slope 1.5 times a step of 2) times the gain, so the height by at
  // most a × gain × 3√2 × 1.2e-4 = 5.2e-4 a × gain; 1e-3 a × gain holds it with room for the
  // floats.
  const f64 bound = 1e-3 * static_cast<f64>(band.amplitude) * gfx::k_water_envelope_gain;
  const f64 rigid = apart(band);
  gfx::WaterWave gravity = band;
  gravity.group_ratio = 0.5f;
  const f64 slid = apart(gravity);
  MESSAGE("the 1.7 cm band a quarter second on: " << rigid << " m apart with its own group speed, "
                                                  << slid << " m at gravity's half (bound "
                                                  << bound << " m)");
  CHECK(rigid <= bound);
  // 0.42 of a cell over ten cells: the envelope moves by a good part of its own size somewhere.
  CHECK(slid > 100.0 * bound);
}

// **Every band of a pond's table** under 1.2 m/s over 50 m: its wavenumber the relation's root at
// its frequency, its envelope's ratio the relation's dω/dk over ω/k (a central difference, a part
// in 10^6), its envelope a whole number of cells a period within half a cell of cycles × ratio /
// 4, and its crests' speed on the clock's whole cycles within 0.5 % of the relation's (the page's
// tolerance; the rounding to whole cycles is under a part in 10^3 here).
TEST_CASE("water ripples: every band of a pond's table keeps the relation") {
  gfx::WaterWave table[gfx::k_water_waves];
  gfx::water_spectrum(1.2, 50.0, Vec2{1.0f, 0.0f}, 9u, table, true);
  const f64 g = gfx::k_water_spectrum_g;
  const f64 tension = gfx::k_water_tension;
  const auto omega_of = [&](f64 kk) { return std::sqrt(g * kk + tension * kk * kk * kk); };
  u32 capillary = 0;
  for (const gfx::WaterWave& w : table) {
    REQUIRE(w.amplitude > 0.0f);
    const f64 k = static_cast<f64>(w.k);
    const f64 omega = omega_of(k);
    const f64 h = 1e-4 * k;
    const f64 ratio = (omega_of(k + h) - omega_of(k - h)) / (2.0 * h) / (omega / k);
    CHECK(static_cast<f64>(w.group_ratio) == doctest::Approx(ratio).epsilon(1e-6));
    const f64 cells = gfx::water_envelope_cells(static_cast<f64>(w.cycles),
                                                static_cast<f64>(w.group_ratio));
    const f64 drift =
        std::fabs(cells - static_cast<f64>(w.cycles) * static_cast<f64>(w.group_ratio) / 4.0);
    CHECK(drift <= 0.5);
    const f64 crests = k_full_turn / k * static_cast<f64>(w.cycles) / gfx::k_water_period_s;
    CHECK(crests == doctest::Approx(omega / k).epsilon(5e-3));
    if (w.group_ratio > 0.6f) ++capillary;
  }
  // A 50 m pond at 1.2 m/s peaks near 25 rad/s by the fetch law: its upper bands, to four times
  // that, reach under the slowest wave's 1.7 cm, where the group outruns the crests.
  CHECK(capillary > 0u);
}

// **The clock still wraps**: a table with the ripples on, every band's height at t and at t plus
// the clock's 1024 s period the same (the carrier's whole cycles and the envelope's whole cells).
TEST_CASE("water ripples: the clock still wraps") {
  gfx::WaterWave table[gfx::k_water_waves];
  gfx::water_spectrum(1.2, 50.0, Vec2{0.6f, 0.8f}, 4u, table, true);
  for (const gfx::WaterWave& w : table) {
    for (u32 i = 0; i < 32; ++i) {
      const f64 x = 0.013 * static_cast<f64>(i);
      const f64 z = -0.007 * static_cast<f64>(i);
      water_ref::Sum a;
      water_ref::Sum b;
      water_ref::wave_add(w, x, z, 3.0, 0.0, 1.0, 0.0, a);
      water_ref::wave_add(w, x, z, 3.0 + gfx::k_water_period_s, 0.0, 1.0, 0.0, b);
      CHECK(std::fabs(a.height - b.height) <= 1e-9 + 1e-6 * static_cast<f64>(w.amplitude));
    }
  }
}

// **A sea is the sea it was** (the page: bands over 20 cm keep their bytes within the relation's
// 0.5 %): 10 m/s over 100 km peaks near 1 rad/s and its shortest band is near 4 m, where the
// relation's B = (σ/ρ) k² / g is under 10^-4. Amplitudes, cycles, phases, directions and growth
// the bytes the table without the ripples drew; wavenumbers and steepness within 0.5 % and the
// wavenumbers never longer (capillarity adds to the restoring force, so a frequency is reached at
// a smaller k); the envelopes' ratio within 0.5 % of one half.
TEST_CASE("water ripples: a sea's table is the bytes it was, its wavenumbers within 0.5 %") {
  gfx::WaterWave on[gfx::k_water_waves];
  gfx::WaterWave off[gfx::k_water_waves];
  gfx::water_spectrum(10.0, 100000.0, gfx::wind_unit(30.0), 17u, on, true);
  gfx::water_spectrum(10.0, 100000.0, gfx::wind_unit(30.0), 17u, off);
  for (u32 i = 0; i < gfx::k_water_waves; ++i) {
    CHECK(on[i].amplitude == off[i].amplitude);
    CHECK(on[i].cycles == off[i].cycles);
    CHECK(on[i].phase == off[i].phase);
    CHECK(on[i].direction.x == off[i].direction.x);
    CHECK(on[i].direction.y == off[i].direction.y);
    CHECK(on[i].grow == off[i].grow);
    CHECK(on[i].k <= off[i].k);
    CHECK(on[i].k == doctest::Approx(off[i].k).epsilon(5e-3));
    CHECK(on[i].steepness == doctest::Approx(off[i].steepness).epsilon(5e-3));
    CHECK(on[i].group_ratio == doctest::Approx(0.5).epsilon(5e-3));
  }
}

// **Off is the table before W338**: every wave's envelope ratio one half, which takes the cells
// the old formula took to the bit (cycles × 0.5 and the division by 4 exact), and no onset.
TEST_CASE("water ripples: off, every table and envelope is the one before W338") {
  for (const f64 cycles : {1.0, 7.0, 12.0, 333.0, 1024.0, 13873.0, 99999.0}) {
    const f64 before = std::max(1.0, std::floor(cycles / (2.0 * gfx::k_water_group_along) + 0.5));
    CHECK(gfx::water_envelope_cells(cycles, 0.5) == before);
    CHECK(gfx::water_envelope_cells(cycles) == before);
  }
  gfx::WaterWave off[gfx::k_water_waves];
  gfx::water_spectrum(0.3, 50.0, Vec2{1.0f, 0.0f}, 3u, off);
  for (const gfx::WaterWave& w : off) {
    CHECK(w.group_ratio == 0.5f);
    CHECK(w.amplitude > 0.0f);
  }
  gfx::WaterWave hand;
  CHECK(hand.group_ratio == 0.5f);
}

// **The wind's grid draws what the body's own wind draws** with the ripples on as off (wind.h,
// `water_spectrum_on_grid`): a fixed wind's sea on its own grid is `water_spectrum`'s table to the
// bit, at 1.2 m/s over a 400 m lake (inside the onset's ramp) and at 8 m/s over 60 km.
TEST_CASE("water ripples: a fixed wind's grid draws the body's own table, to the bit") {
  const f64 cases[][3] = {{1.2, 400.0, 30.0}, {8.0, 60000.0, 205.0}};
  for (const auto& c : cases) {
    gfx::WindDesc w;
    w.kind = gfx::WindKind::fixed;
    w.speed_m_s = c[0];
    w.to_deg = c[2];
    const gfx::SeaState s = gfx::sea_state(w, 0.0, c[1]);
    const gfx::WaterWindRange range = gfx::water_wind_range(w, c[1]);
    REQUIRE(range.grid.valid());
    gfx::WaterWave grid[gfx::k_water_waves];
    gfx::water_spectrum_on_grid(s, range.grid, 11u, grid, true);
    gfx::WaterWave own[gfx::k_water_waves];
    gfx::water_spectrum(c[0], c[1], gfx::wind_unit(c[2]), 11u, own, true);
    CHECK(std::memcmp(grid, own, sizeof(grid)) == 0);
  }
}

// **The redraw carries the switch** (scene_wind.cpp, `water_wind_frame`): the beach's body loaded
// at 8 m/s under a hand wind of 1.2 m/s redraws its table with the onset's share and the relation's
// bands when the body was loaded with the ripples, and without them when it was not.
TEST_CASE("water ripples: a hand wind's redraw takes the body's switch") {
  ScopedTunable hand("renderer.wind.speed_m_s", "1.2");
  const auto body_with = [](bool ripples) {
    WaterWindBody b;
    b.fetch_m = 60000.0;
    b.seed = 7;
    b.load_wind_m_s = 8.0;
    b.ripples = ripples;
    gfx::WindDesc own;
    own.kind = gfx::WindKind::fixed;
    own.speed_m_s = 8.0;
    const gfx::WaterWaveGrid grid = gfx::water_wind_range(own, b.fetch_m).grid;
    b.grid = grid;
    gfx::water_spectrum_on_grid(gfx::sea_state(own, 0.0, b.fetch_m), grid, b.seed, b.load_waves,
                                ripples);
    b.entry_offset = 0;
    return b;
  };
  WaterWindBody on[1] = {body_with(true)};
  WaterWindBody off[1] = {body_with(false)};
  Vector<WaterWindUpload> uploads;
  gfx::WaterWave on_waves[gfx::k_water_waves];
  gfx::WaterWave off_waves[gfx::k_water_waves];
  water_wind_frame(on, 0.0, uploads);
  REQUIRE(written(uploads, on_waves));
  water_wind_frame(off, 0.0, uploads);
  REQUIRE(written(uploads, off_waves));
  check_share(on_waves, off_waves, gfx::water_ripple_share(1.2));
  for (u32 i = 0; i < gfx::k_water_waves; ++i) {
    CHECK(on_waves[i].k <= off_waves[i].k);
    CHECK(off_waves[i].group_ratio == 0.5f);
  }
}

// **The reader carries the switch** (scene_water.cpp; `renderer.water.ripples`, read when a scene
// is read): a pool under its own 0.5 m/s draws a sea with the switch off — the table before W338 —
// and glass with it on; under 1.2 m/s, the onset's share of the same sea.
TEST_CASE("water ripples: the scene's reader draws a light wind's pool by the switch") {
  test::TempDir tmp("water-ripples");
  const std::string still = tmp.file("still.json");
  const std::string breath = tmp.file("breath.json");
  REQUIRE(write_pool_scene(still, 0.5));
  REQUIRE(write_pool_scene(breath, 1.2));
  ScopedTunable ripples("renderer.water.ripples", "false");
  const Vector<gfx::WaterWave> still_off = pool_table(still);
  const Vector<gfx::WaterWave> breath_off = pool_table(breath);
  ripples.set("true");
  const Vector<gfx::WaterWave> still_on = pool_table(still);
  const Vector<gfx::WaterWave> breath_on = pool_table(breath);
  REQUIRE(still_off.size() == gfx::k_water_waves);
  REQUIRE(still_on.size() == gfx::k_water_waves);
  REQUIRE(breath_off.size() == gfx::k_water_waves);
  REQUIRE(breath_on.size() == gfx::k_water_waves);
  f64 largest = 0.0;
  for (u32 i = 0; i < gfx::k_water_waves; ++i) {
    largest = std::max(largest, static_cast<f64>(still_off[i].amplitude));
    CHECK(still_on[i].amplitude == 0.0f);
    CHECK(still_off[i].group_ratio == 0.5f);
  }
  CHECK(largest > 0.0);
  gfx::WaterWave on[gfx::k_water_waves];
  gfx::WaterWave off[gfx::k_water_waves];
  for (u32 i = 0; i < gfx::k_water_waves; ++i) {
    on[i] = breath_on[i];
    off[i] = breath_off[i];
  }
  check_share(on, off, gfx::water_ripple_share(1.2));
}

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

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <string>
#include <water_reference.h>  // domain/gfx/tests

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

// The table the reader drew for the scene's one water body, and when asked the fetch it drew it
// over (`SceneWater::fetch_m`).
Vector<gfx::WaterWave> pool_table(const std::string& path, f64* fetch_m = nullptr) {
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
  u32 body = ~0u;
  for (u32 i = 0; i < desc.mesh_info.size(); ++i)
    if (desc.mesh_info[i].water.has_value()) body = i;
  REQUIRE(body != ~0u);
  if (fetch_m != nullptr) *fetch_m = static_cast<f64>(desc.mesh_info[body].water->fetch_m);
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
  CHECK(gfx::water_capillary_group_ratio(k) == doctest::Approx(1.0).epsilon(1e-12));

  gfx::WaterWave band;
  band.direction = Vec2{1.0f, 0.0f};
  band.k = static_cast<f32>(k);
  band.amplitude = 1e-3f;
  band.cycles = static_cast<f32>(std::floor(omega_min * gfx::k_water_period_s / k_full_turn + 0.5));
  band.phase = 0.375f;
  const f64 lambda = k_full_turn / static_cast<f64>(band.k);
  // The crests' speed the clock's whole cycles give the band: within 0.5 / 13826 of c_min's.
  const f64 c = lambda * static_cast<f64>(band.cycles) / gfx::k_water_period_s;
  CHECK(c == doctest::Approx(c_min).epsilon(1e-4));

  const f64 dt = 0.25;
  const f64 t0 = 10.0;
  const auto apart = [&](bool capillary) {
    f64 worst = 0.0;
    for (u32 i = 0; i < 400; ++i) {
      const f64 x = 0.0017 * static_cast<f64>(i);  // ten cells of four wavelengths
      water_ref::Sum now;
      water_ref::Sum later;
      water_ref::wave_add(band, x, 0.25, t0, 0.0, 1.0, 0.0, now, capillary);
      water_ref::wave_add(band, x + c * dt, 0.25, t0 + dt, 0.0, 1.0, 0.0, later, capillary);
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
  const f64 rigid = apart(true);
  const f64 slid = apart(false);
  MESSAGE("the 1.7 cm band a quarter second on: " << rigid << " m apart with its own group speed, "
                                                  << slid << " m at gravity's half (bound " << bound
                                                  << " m)");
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
    const f64 group = gfx::water_capillary_group_ratio(k);
    CHECK(group == doctest::Approx(ratio).epsilon(1e-6));
    const f64 cells = gfx::water_envelope_cells(static_cast<f64>(w.cycles), group);
    const f64 drift = std::fabs(cells - static_cast<f64>(w.cycles) * group / 4.0);
    CHECK(drift <= 0.5);
    const f64 crests = k_full_turn / k * static_cast<f64>(w.cycles) / gfx::k_water_period_s;
    CHECK(crests == doctest::Approx(omega / k).epsilon(5e-3));
    if (group > 0.6) ++capillary;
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
      water_ref::wave_add(w, x, z, 3.0, 0.0, 1.0, 0.0, a, true);
      water_ref::wave_add(w, x, z, 3.0 + gfx::k_water_period_s, 0.0, 1.0, 0.0, b, true);
      CHECK(std::fabs(a.height - b.height) <= 1e-9 + 1e-6 * static_cast<f64>(w.amplitude));
    }
  }
}

// **A sea is the sea it was** (the page: bands over 20 cm keep their bytes within the relation's
// 0.5 %): 10 m/s over 100 km peaks near 1 rad/s and its shortest band is near 4 m, where the
// relation's B = (σ/ρ) k² / g is under 10^-4. Amplitudes, cycles, phases, directions and growth
// the bytes the table without the ripples drew; wavenumbers and steepness within 0.5 % and the
// wavenumbers never longer (capillarity adds to the restoring force, so a frequency is reached at
// a smaller k).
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
  for (const gfx::WaterWave& w : off)
    CHECK(w.amplitude > 0.0f);
  // Off, a sea state draws its whole sea: the share is 1 and the state the one before W338.
  gfx::WindDesc fixed;
  fixed.kind = gfx::WindKind::fixed;
  fixed.speed_m_s = 0.9;
  const gfx::SeaState calm = gfx::sea_state(fixed, 0.0, 400.0);
  CHECK(calm.sea_share == 1.0);
  CHECK(calm.sea_height_m == 0.0);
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
    const gfx::SeaState s = gfx::sea_state(w, 0.0, c[1], true);
    const gfx::WaterWindRange range = gfx::water_wind_range(w, c[1], true);
    REQUIRE(range.grid.valid());
    gfx::WaterWave grid[gfx::k_water_waves];
    gfx::water_spectrum_on_grid(s, range.grid, 11u, grid);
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
    const gfx::WaterWaveGrid grid = gfx::water_wind_range(own, b.fetch_m, ripples).grid;
    b.grid = grid;
    gfx::water_spectrum_on_grid(gfx::sea_state(own, 0.0, b.fetch_m, ripples), grid, b.seed,
                                b.load_waves);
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
  for (u32 i = 0; i < gfx::k_water_waves; ++i)
    CHECK(on_waves[i].k <= off_waves[i].k);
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

namespace {

// The wind of the walk at `hour`: 0 to 3 m/s over twelve hours and back over twelve.
f64 walk_wind(f64 hour) {
  const f64 h = std::fmod(hour, 24.0);
  return h < 12.0 ? 0.25 * h : 0.25 * (24.0 - h);
}

// What a walk saw: the largest change of the drawn height between two looks judged, whether a
// swell judged ever stood higher than the largest sea drawn before it, the largest swell judged,
// and the largest drawn sea over the looks judged and over a track's first period (`primed_sea_m`).
struct Walk {
  f64 largest_step_m = 0.0;
  f64 largest_sea_m = 0.0;
  f64 primed_sea_m = 0.0;
  f64 judged_sea_m = 0.0;
  f64 largest_swell_m = 0.0;
  bool swell_over_sea = false;
};

// A look at `s`. Judged, its step from the last look and its swell against the largest sea drawn
// before it count; not judged (a track's first period), it only sets the last height and adds its
// drawn sea to the largest.
void look(Walk& walk, const gfx::SeaState& s, f64& last, bool judge = true) {
  const f64 h = s.height_m();
  if (judge) {
    walk.largest_step_m = std::max(walk.largest_step_m, std::fabs(h - last));
    walk.largest_swell_m = std::max(walk.largest_swell_m, s.swell_height_m);
    walk.judged_sea_m = std::max(walk.judged_sea_m, s.drawn_sea_m());
    if (s.swell_height_m > walk.largest_sea_m + 1e-9) walk.swell_over_sea = true;
  }
  last = h;
  walk.largest_sea_m = std::max(walk.largest_sea_m, s.drawn_sea_m());
}

// The three paths a light wind reaches the sea state by (wind.h): a varying wind's history
// (`sea_state` over a track: the load's grid and a varying redraw), a wind set by hand (a fixed
// wind's state at each speed: scene_wind.cpp's held wind), and a live wind (`sea_step` a minute at
// a time: scene_wind.cpp's live sea). Each looks every ten minutes, a wind step of 0.042 m/s.
//
// The track walks two periods and judges the second. Its state at a time is a function of the
// time alone (`sea_state` steps a fresh state over the 72 h before the half-hour grid's point at or
// under it), and on this track it is periodic with the track's 24 h: the history is three whole
// periods, the half-hour grid divides the day, so a look a day later steps the same winds over the
// same steps. The first look of a walk's first day therefore already carries the swell of the day
// before, made by a sea no look of that day has drawn yet. Walked a period first, every look judged
// holds its swell against the largest sea the walk draws in a whole period, which is every sea of
// the history that made it.
Walk walk_track(bool ripples, f64 fetch_m) {
  gfx::WindDesc w;
  w.kind = gfx::WindKind::track;
  w.period_h = 24.0;
  for (u32 i = 0; i <= 24; ++i)
    w.track.push_back(gfx::WindKey{static_cast<f64>(i), walk_wind(static_cast<f64>(i)), 30.0});
  Walk walk;
  f64 last = gfx::sea_state(w, 0.0, fetch_m, ripples).height_m();
  for (u32 i = 1; i <= 288; ++i) {
    if (i == 145) walk.primed_sea_m = walk.largest_sea_m;
    look(walk, gfx::sea_state(w, 600.0 * static_cast<f64>(i), fetch_m, ripples), last, i > 144);
  }
  return walk;
}

Walk walk_hand(bool ripples, f64 fetch_m) {
  gfx::WindDesc w;
  w.kind = gfx::WindKind::fixed;
  w.to_deg = 30.0;
  Walk walk;
  f64 last = 0.0;
  for (u32 i = 1; i <= 144; ++i) {
    w.speed_m_s = walk_wind(static_cast<f64>(i) / 6.0);
    look(walk, gfx::sea_state(w, 0.0, fetch_m, ripples), last);
  }
  return walk;
}

Walk walk_live(bool ripples, f64 fetch_m) {
  gfx::WindDesc still;
  still.kind = gfx::WindKind::fixed;
  gfx::SeaState s = gfx::sea_state(still, 0.0, fetch_m, ripples);
  Walk walk;
  f64 last = s.height_m();
  for (u32 minute = 1; minute <= 1440; ++minute) {
    const f64 hour = static_cast<f64>(minute) / 60.0;
    gfx::sea_step(s, gfx::WindSample{walk_wind(hour), gfx::wind_unit(30.0)}, 60.0, fetch_m);
    if (minute % 10 == 0) look(walk, s, last);
  }
  return walk;
}

}  // namespace

// **The onset is the sea state's** (wind.h, `SeaState::ripples`; W338 stage 1): a wind walked
// from 0 to 3 m/s and back over a 2 km pond, on each path, raises a sea whose drawn height moves
// by at most 1 cm a look — the onset's steepest slope, about 0.054 m a m/s at 1.05 m/s for a
// fetch-limited sea of 1.6e-3 U (F / g)^(1/2) (the law's form, `water_grown_fetch`), is 7 mm over
// the history's half-hour step of 0.125 m/s — and leaves no swell higher than the sea that made
// it. Off, the sea starts at 1 m/s whole, a step of about 2.3 cm, which the walk shows larger. The
// varying wind's track is periodic, so it is walked a period before it is judged (`walk_track`):
// the period judged draws the seas the first drew, to the rounding of the hour each step's wind is
// read at. Then one step of `sea_step` each way a sea passes to swell, which the walks cannot see.
TEST_CASE("water ripples: a light wind walked up and down never jumps on any path") {
  const f64 fetch = 2000.0;
  const f64 bound = 0.01;
  const Walk track_on = walk_track(true, fetch);
  const Walk hand_on = walk_hand(true, fetch);
  const Walk live_on = walk_live(true, fetch);
  const Walk track_off = walk_track(false, fetch);
  const Walk hand_off = walk_hand(false, fetch);
  const Walk live_off = walk_live(false, fetch);
  MESSAGE("largest step, on / off (m): track "
          << track_on.largest_step_m << " / " << track_off.largest_step_m << ", hand "
          << hand_on.largest_step_m << " / " << hand_off.largest_step_m << ", live "
          << live_on.largest_step_m << " / " << live_off.largest_step_m);
  MESSAGE("track on: largest drawn sea over the first day " << track_on.primed_sea_m
                                                           << " m, over the day judged "
                                                           << track_on.judged_sea_m
                                                           << " m; largest swell judged "
                                                           << track_on.largest_swell_m << " m");
  CHECK(track_on.largest_step_m <= bound);
  CHECK(hand_on.largest_step_m <= bound);
  CHECK(live_on.largest_step_m <= bound);
  CHECK_FALSE(track_on.swell_over_sea);
  CHECK_FALSE(hand_on.swell_over_sea);
  CHECK_FALSE(live_on.swell_over_sea);
  CHECK(track_on.largest_sea_m > 0.0);
  CHECK(live_on.largest_sea_m > 0.0);
  CHECK(hand_off.largest_step_m > hand_on.largest_step_m);
  CHECK(live_off.largest_step_m > live_on.largest_step_m);
  // The premise: the day judged is the day primed. Winds are read at `fmod(fmod(t / 3600, p) + p,
  // p)` h; whole steps' middles are odd quarter hours, exact both days, and only the last partial
  // step's wind and the look's own round apart a day on, by half an ulp of the hour (3.6e-15 h),
  // through a sea law continuous there: far under the part in 10^9 the swell's comparison allows.
  CHECK(track_on.judged_sea_m == doctest::Approx(track_on.primed_sea_m).epsilon(1e-9));

  // **A sea passes to swell at the share it was drawn with** (wind.h, `sea_step`'s `drawn`), seen
  // one step at a time: a whole share's swell leaves the sea a little at a time and stays under
  // every sea a walk draws, so no walk sees it. A 2 cm sea of 1 s drawn at 0.9 m/s's share (7/27):
  const f64 share = gfx::water_ripple_share(0.9);
  // (a) The wind falls to 0.5 m/s, under the onset: the sea passes whole to swell at its share, and
  // the swell drains for the step's second, its energy e-folding over fetch / c_g, c_g = g T / 4π.
  gfx::SeaState fall;
  fall.ripples = true;
  fall.sea_height_m = 0.02;
  fall.sea_period_s = 1.0;
  fall.sea_fetch_m = 100.0;
  fall.sea_share = share;
  gfx::sea_step(fall, gfx::WindSample{0.5, gfx::wind_unit(30.0)}, 1.0, 2000.0);
  const f64 group = gfx::k_water_spectrum_g * 1.0 / (4.0 * gfx::k_wind_pi);
  const f64 fallen = 0.02 * share * std::exp(-0.5 * 1.0 / (2000.0 / group));
  // (b) The wind holds at 0.9 m/s along the sea over 100 m, where the sea stands over the height
  // the fetch holds: the excess passes to swell at its share (the step drains the swell before,
  // so the new swell is the excess's share whole).
  gfx::SeaState held_sea;
  held_sea.ripples = true;
  held_sea.sea_height_m = 0.02;
  held_sea.sea_period_s = 1.0;
  held_sea.sea_fetch_m = 100.0;
  held_sea.sea_to = gfx::wind_unit(30.0);
  held_sea.sea_share = share;
  gfx::sea_step(held_sea, gfx::WindSample{0.9, gfx::wind_unit(30.0)}, 1.0, 100.0);
  const f64 held = gfx::sea_height(0.9, gfx::water_grown_fetch(0.9, 100.0));
  MESSAGE("one step: the sea fallen under the onset leaves a swell of "
          << fall.swell_height_m << " m (formula " << fallen << " m), the sea held at 100 m "
          << held << " m leaves " << held_sea.swell_height_m << " m of its 0.02 m");
  // Every term is a double the step computes by the same operations or a square and its root, a
  // few roundings of a part in 2^53 each, so a part in 10^12 holds them; a whole share's swell is
  // 27/7 of the drawn one in (a) and in (b).
  CHECK(fall.sea_height_m == 0.0);
  CHECK(fall.sea_share == gfx::water_ripple_share(0.5));
  CHECK(fall.swell_height_m == doctest::Approx(fallen).epsilon(1e-12));
  REQUIRE(held < 0.02);
  const f64 excess = std::sqrt(0.02 * 0.02 - held * held) * share;
  CHECK(held_sea.swell_height_m == doctest::Approx(excess).epsilon(1e-12));
}

// This case and the file's last read a scene with a sky, whose provider ("earth") the water tests
// link only where the oasis pool's three capabilities are all built (this module's CMakeLists.txt),
// so they stand where wind_scene_tests.cpp's sky scenes do. The other two scene cases read no sky.
#if ENGINE_WATER_TESTS_DUNES

// **A varying wind that stays under the onset is glass** (wind.h, `water_wind_range`;
// scene_water.cpp): a track between 0.3 and 0.55 m/s raises no sea and gives no grid, over any
// fetch (the direct check takes 400 m; the pool is closed, so its own fetch is its reach along the
// wind, a few metres, and the block's `fetch_km` only caps it); the reader then draws the table
// with no waves, where off it draws the block's four sines (no table).
TEST_CASE("water ripples: a varying wind under the onset draws glass, not the four sines") {
  gfx::WindDesc w;
  w.kind = gfx::WindKind::track;
  w.period_h = 24.0;
  w.track.push_back(gfx::WindKey{0.0, 0.3, 30.0});
  w.track.push_back(gfx::WindKey{12.0, 0.55, 30.0});
  w.track.push_back(gfx::WindKey{24.0, 0.3, 30.0});
  const gfx::WaterWindRange range = gfx::water_wind_range(w, 400.0, true);
  CHECK_FALSE(range.grid.valid());
  CHECK(range.max_height_m == 0.0);
  test::TempDir tmp("water-ripples-track");
  const std::string path = tmp.file("track.json");
  {
    // The scene form wind_scene_tests.cpp reads: a scene's track, and a body that follows it.
    std::ofstream out(path, std::ios::binary);
    out << R"({
  "format": "engine.scene.v1",
  "name": "ripple-track",
  "terrain": {"size": 65, "extent": 32, "seed": 4, "dune_height": 0.6, "dune_wavelength": 12},
  "sky": {"wind": {"track": [{"hour": 0, "speed_m_s": 0.3, "to_deg": 30},
                              {"hour": 12, "speed_m_s": 0.55, "to_deg": 30}]}},
  "water": [{"name": "pool", "level_m": 0.2, "fetch_km": 0.4,
    "shape": {"circle": {"center": [3, 0, -6], "radius_m": 4}}, "wind_m_s": 0.5}]
}
)";
    REQUIRE(static_cast<bool>(out));
  }
  ScopedTunable ripples("renderer.water.ripples", "false");
  const Vector<gfx::WaterWave> off = pool_table(path);
  ripples.set("true");
  const Vector<gfx::WaterWave> on = pool_table(path);
  CHECK(off.size() == 0u);
  REQUIRE(on.size() == gfx::k_water_waves);
  for (const gfx::WaterWave& wave : on)
    CHECK(wave.amplitude == 0.0f);
}

#endif  // ENGINE_WATER_TESTS_DUNES

// **The three wiring points** (scene_wind.cpp: the body's switch, the load grid's table and the
// live redraw): a live body loaded with the ripples under a live wind of 1.2 m/s redraws the
// onset's share of the sea and the relation's wavenumbers, the same body without them the sea
// whole at gravity's.
TEST_CASE("water ripples: a live redraw takes the body's switch") {
  gfx::WindLive live;
  live.set = true;
  live.mean_m_s = 1.2;
  live.to_deg = 30.0;
  const auto body_with = [](bool ripples) {
    WaterWindBody b;
    b.fetch_m = 2000.0;
    b.seed = 5;
    b.load_wind_m_s = 1.2;
    b.ripples = ripples;
    gfx::WindDesc own;
    own.kind = gfx::WindKind::fixed;
    own.speed_m_s = 1.2;
    b.grid = gfx::water_wind_range(own, b.fetch_m, ripples).grid;
    gfx::water_spectrum_on_grid(gfx::sea_state(own, 0.0, b.fetch_m, ripples), b.grid, b.seed,
                                b.load_waves);
    b.entry_offset = 0;
    return b;
  };
  WaterWindBody on[1] = {body_with(true)};
  WaterWindBody off[1] = {body_with(false)};
  REQUIRE(on[0].grid.valid());
  Vector<WaterWindUpload> uploads;
  gfx::WaterWave on_waves[gfx::k_water_waves];
  gfx::WaterWave off_waves[gfx::k_water_waves];
  water_wind_frame(on, 0.0, uploads, live);
  const bool on_written = written(uploads, on_waves);
  water_wind_frame(off, 0.0, uploads, live);
  const bool off_written = written(uploads, off_waves);
  REQUIRE(on_written);
  REQUIRE(off_written);
  CHECK(on[0].live_sea.ripples);
  CHECK_FALSE(off[0].live_sea.ripples);
  for (u32 i = 0; i < gfx::k_water_waves; ++i) {
    CHECK(on_waves[i].k <= off_waves[i].k);
    CHECK(on_waves[i].amplitude <= off_waves[i].amplitude);
  }
}

// **The shore reads the drawn sea** (wind.h, `sea_density`; scene_wind.cpp, the trains' split and
// the swell train's height): at 0.8 m/s over a 2 km pond beside a 0.3 m swell of 8 s, the wind
// sea's density is the onset's share squared of the whole sea's, the trains' two heights add to
// the drawn height and the whitecaps are no more than the whole sea's; off, at 3 m/s, the density
// is the sum it was before W338, to the bit.
TEST_CASE("water ripples: the shore's trains and whitecaps take the drawn sea") {
  const f64 fetch = 2000.0;
  const auto state_at = [&](f64 u, bool ripples) {
    gfx::WindDesc w;
    w.kind = gfx::WindKind::fixed;
    w.speed_m_s = u;
    gfx::SeaState s = gfx::sea_state(w, 0.0, fetch, ripples);
    s.swell_height_m = 0.3;
    s.swell_period_s = 8.0;
    return s;
  };
  const auto wind_term = [](const gfx::SeaState& s, f64 omega) {
    return gfx::jonswap(omega, gfx::jonswap_shape(s.wind_m_s, s.sea_fetch_m),
                        gfx::jonswap_peak(s.wind_m_s, s.sea_fetch_m));
  };
  const auto swell_term = [](const gfx::SeaState& s, f64 omega) {
    const f64 p = 2.0 * gfx::k_wind_pi / s.swell_period_s;
    return gfx::jonswap(
        omega,
        s.swell_height_m * s.swell_height_m / 16.0 * (p * p * p * p) / gfx::sea_jonswap_unit(), p);
  };
  const gfx::SeaState light = state_at(0.8, true);
  REQUIRE(light.sea_height_m > 0.0);
  const f64 share = gfx::water_ripple_share(0.8);
  CHECK(light.sea_share == doctest::Approx(share).epsilon(1e-12));
  gfx::SeaState whole = light;
  whole.sea_share = 1.0;
  const f64 peak = gfx::jonswap_peak(light.wind_m_s, light.sea_fetch_m);
  for (u32 i = 0; i <= 8; ++i) {
    const f64 omega = peak * (0.5 + 0.25 * static_cast<f64>(i));
    const f64 sea = gfx::sea_density(light, omega) - swell_term(light, omega);
    CHECK(sea == doctest::Approx(share * share * wind_term(light, omega)).epsilon(1e-9));
  }
  CHECK(gfx::sea_breaking_probability(light) <= gfx::sea_breaking_probability(whole));
  f64 h1 = 0.0;
  f64 h2 = 0.0;
  f64 period = 0.0;
  REQUIRE(water_train_heights(light, 8.0, 1.0, h1, h2, period));
  CHECK(std::sqrt(h1 * h1 + h2 * h2) == doctest::Approx(light.height_m()).epsilon(1e-9));
  CHECK(light.height_m() < whole.height_m());

  const gfx::SeaState off = state_at(3.0, false);
  REQUIRE(off.sea_height_m > 0.0);
  CHECK(off.sea_share == 1.0);
  for (u32 i = 0; i <= 8; ++i) {
    const f64 omega = 0.5 + 0.5 * static_cast<f64>(i);
    CHECK(gfx::sea_density(off, omega) == wind_term(off, omega) + swell_term(off, omega));
  }
}

// **The reader's switch reaches the body and its surface** (scene_water.cpp: `SceneWater::ripples`;
// water_surf.cpp: `k_water_surface_capillary`): the pool at 1.2 m/s read with the switch carries
// it on its water and its surface's flags, and without the switch carries neither. (The
// material's bit, gpu_scene.cpp's `set_water_spectrum` call, needs a device: not seen here.)
TEST_CASE("water ripples: the switch reaches the body's water and its surface flags") {
  test::TempDir tmp("water-ripples-flags");
  const std::string path = tmp.file("breath.json");
  REQUIRE(write_pool_scene(path, 1.2));
  ScopedTunable ripples("renderer.water.ripples", "false");
  for (u32 pass = 0; pass < 2; ++pass) {
    const bool on = pass == 1;
    if (on) ripples.set("true");
    SceneDesc desc;
    std::string error;
    REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
    u32 body = ~0u;
    for (u32 i = 0; i < desc.mesh_info.size(); ++i)
      if (desc.mesh_info[i].water.has_value()) body = i;
    REQUIRE(body != ~0u);
    const SceneWater& water = *desc.mesh_info[body].water;
    CHECK(water.ripples == on);
    REQUIRE(water.waves.size() == gfx::k_water_waves);
    gfx::WaterSurface surface;
    Vector<f32> field;
    water_surface_of(water, water_swash_numbers(water), surface, field);
    const bool capillary = (surface.flags & gfx::k_water_surface_capillary) != 0;
    CHECK(capillary == on);
  }
}

// **The resolve's half of the switch** (scene.h, `water_material_spectrum`, the GPU scene's one
// writer of a body's table into its material): the pool at 1.2 m/s read with the switch carries the
// capillary bit on its material beside the spectrum bit, read without it the spectrum bit alone, and
// both times the entries are the body's table byte for byte, the rest of the five entries cleared.
// A pool with no wind has no table: nothing is written and the material keeps its flags. The block's
// bytes are the whole of what the switch gives the resolve (no pipeline or specialization reads it:
// the bit is tested at run time in `water_normal_of`), so this needs no device; whether the shader
// honours the bit is the water page's device case at a near camera, not this one.
TEST_CASE("water ripples: the switch reaches the resolve's material bit and its table's bytes") {
  test::TempDir tmp("water-ripples-material");
  const std::string breath = tmp.file("breath.json");
  const std::string still = tmp.file("still.json");
  REQUIRE(write_pool_scene(breath, 1.2));
  REQUIRE(write_pool_scene(still, 0.0));
  ScopedTunable ripples("renderer.water.ripples", "false");
  const auto body_of = [](const std::string& path) {
    SceneDesc desc;
    std::string error;
    REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
    u32 body = ~0u;
    for (u32 i = 0; i < desc.mesh_info.size(); ++i)
      if (desc.mesh_info[i].water.has_value()) body = i;
    REQUIRE(body != ~0u);
    return *desc.mesh_info[body].water;
  };
  for (u32 pass = 0; pass < 2; ++pass) {
    const bool on = pass == 1;
    if (on) ripples.set("true");
    const SceneWater water = body_of(breath);
    REQUIRE(water.waves.size() == gfx::k_water_waves);
    gfx::ResolveMaterial material{};
    gfx::ResolveMaterial entries[gfx::k_water_wave_entries];
    const u32 before = material.flags;
    const bool wrote = water_material_spectrum(water, material, entries);
    CHECK(wrote);
    const bool spectrum = (material.flags & gfx::k_material_water_spectrum) != 0;
    const bool capillary = (material.flags & gfx::k_material_water_capillary) != 0;
    const u32 added = material.flags & ~before;
    const u32 want = gfx::k_material_water_spectrum | (on ? gfx::k_material_water_capillary : 0u);
    INFO(std::string(on ? "switch on" : "switch off"));
    CHECK(spectrum);
    CHECK(capillary == on);
    CHECK(added == want);
    gfx::WaterWave table[gfx::k_water_waves];
    for (u32 w = 0; w < gfx::k_water_waves; ++w)
      table[w] = water.waves[w];
    CHECK(std::memcmp(static_cast<const void*>(entries), table, sizeof(table)) == 0);
    // The rest of the five entries is what `set_water_spectrum` clears them to: default entries.
    gfx::ResolveMaterial fresh[gfx::k_water_wave_entries];
    for (gfx::ResolveMaterial& entry : fresh)
      entry = gfx::ResolveMaterial{};
    const auto* got = reinterpret_cast<const unsigned char*>(entries);
    const auto* cleared = reinterpret_cast<const unsigned char*>(fresh);
    u32 tail_differs = 0;
    for (usize b = sizeof(table); b < sizeof(entries); ++b)
      if (got[b] != cleared[b]) ++tail_differs;
    CHECK(tail_differs == 0u);

    const SceneWater calm = body_of(still);
    gfx::ResolveMaterial untouched{};
    untouched.flags = 0x5u;
    gfx::ResolveMaterial calm_entries[gfx::k_water_wave_entries];
    const bool calm_wrote = water_material_spectrum(calm, untouched, calm_entries);
    CHECK(calm.waves.empty());
    CHECK_FALSE(calm_wrote);
    CHECK(untouched.flags == 0x5u);
  }
}

#if ENGINE_WATER_TESTS_DUNES  // a sky in the scene, as the glass case above

// **A varying wind over the onset draws the relation's bands at the load** (scene_water.cpp, the
// varying branch): a scene track between 0.8 and 1.4 m/s over the pool. The pool is closed, so its
// fetch is its own reach along the wind over its depth map (`closed_fetch_m`), a few metres across
// a 4 m circle, which the block's `fetch_km` only caps; there the track's top raises a sea of
// millimetres. With the switch the grid takes a wind sea of any height (`water_wind_range`), and
// some band's wavenumber is under gravity's at its frequency (the capillary-gravity root). Without
// it the grid takes a sea only over 1 cm, so the pool has none and draws its block's four sines
// (no table), as the glass case's does without the switch.
TEST_CASE("water ripples: a varying wind over the onset loads the relation's bands") {
  test::TempDir tmp("water-ripples-varying");
  const std::string path = tmp.file("track.json");
  {
    std::ofstream out(path, std::ios::binary);
    out << R"({
  "format": "engine.scene.v1",
  "name": "ripple-varying",
  "terrain": {"size": 65, "extent": 32, "seed": 4, "dune_height": 0.6, "dune_wavelength": 12},
  "sky": {"wind": {"track": [{"hour": 0, "speed_m_s": 0.8, "to_deg": 30},
                              {"hour": 12, "speed_m_s": 1.4, "to_deg": 30}]}},
  "water": [{"name": "pool", "level_m": 0.2, "fetch_km": 0.4,
    "shape": {"circle": {"center": [3, 0, -6], "radius_m": 4}}, "wind_m_s": 1.2}]
}
)";
    REQUIRE(static_cast<bool>(out));
  }
  const auto under_gravity = [](const Vector<gfx::WaterWave>& waves) {
    u32 n = 0;
    for (const gfx::WaterWave& w : waves) {
      if (!(w.amplitude > 0.0f)) continue;
      const f64 omega = static_cast<f64>(w.cycles) * k_full_turn / gfx::k_water_period_s;
      const f64 gravity_k = omega * omega / gfx::k_water_spectrum_g;
      if (static_cast<f64>(w.k) < gravity_k * (1.0 - 1e-3)) ++n;
    }
    return n;
  };
  ScopedTunable ripples("renderer.water.ripples", "false");
  f64 fetch_m = 0.0;
  const Vector<gfx::WaterWave> off = pool_table(path, &fetch_m);
  ripples.set("true");
  const Vector<gfx::WaterWave> on = pool_table(path);
  // Why off has no table: the largest sea the track raises, its top's over the pool's own fetch (a
  // history's sea is never over the fetch-limited sea of the strongest wind, and a swell never over
  // its sea), is under the 1 cm `water_wind_range` takes a sea from without the ripples (wind.h,
  // `least_sea_m`). The fetch is the pool's reach, not the block's 400 m.
  const f64 top_sea_m = gfx::sea_height(1.4, gfx::water_grown_fetch(1.4, fetch_m));
  const u32 bands = under_gravity(on);
  MESSAGE("the pool's fetch " << fetch_m << " m, its sea at 1.4 m/s " << top_sea_m
                              << " m; tables off " << off.size() << ", on " << on.size()
                              << ", bands on under gravity's wavenumber " << bands);
  CHECK(fetch_m > 0.0);
  CHECK(fetch_m < 400.0);
  CHECK(top_sea_m < 0.01);
  CHECK(off.size() == 0u);
  REQUIRE(on.size() == gfx::k_water_waves);
  CHECK(bands > 0u);
}

#endif  // ENGINE_WATER_TESTS_DUNES

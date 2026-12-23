// Whitecaps and wind streaks on open water (roadmap W133; docs/subsystems/water.md, "Whitecaps and
// wind streaks"; the grounding, docs/experiments/white-water.md), no device. The cover's law and its
// onset; the threshold's closed form against the table's own fold; the near form's white averaged
// over square kilometres and the clock's whole period against the record's mean, and against the far
// tone; a patch's age through the clock's wrap; the switch, off and on, to the bytes and the
// pipelines; and a body drawn from a live state, which takes none of it.
//
// The areas are counted over the double mirror (water_reference.h, `whitecaps`), whose waves are the
// table the shader sums. Its one difference is that a patch's lace is taken at its own mean, so what
// is held is how much of the sea the foam covers and how white, and the lace's mean is the shore's
// to hold. One table's long waves have few groups in a square kilometre, so its own fold stands a
// few parts in a hundred off what any sea of that wind has: the counts are taken over `k_seas` seas.
#include <core/math/math.h>
#include <domain/gfx/resolve_classes.h>
#include <domain/gfx/water_spectrum.h>
#include <domain/gfx/water_whitecaps.h>
#include <domain/gfx/wind.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_pipeline_list.h>
#include <systems/renderer/scene_wind.h>
#include <systems/renderer/water_caps.h>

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

constexpr f64 k_fetch_m = 60000.0;  // the beach's
constexpr f64 k_side_m = 1000.0;    // the square kilometre
constexpr f64 k_period_s = 1024.0;  // the water's clock, which an hour is three and a half of
constexpr f64 k_deep_m = 100.0;     // offshore at every wind here
constexpr u32 k_seas = 8;           // tables of one wind a count is shared out over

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

// SplitMix64's step as a uniform in [0, 1): the places and times the areas are counted at.
struct Uniform {
  u64 state = 0;
  f64 next() noexcept {
    state += 0x9E3779B97F4A7C15ull;
    u64 z = state;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    z ^= z >> 31;
    return static_cast<f64>(z >> 11) * (1.0 / 9007199254740992.0);
  }
};

struct Sea {
  gfx::WaterWave waves[gfx::k_water_waves];
  gfx::WaterWhitecaps caps;
};
Sea sea_at(f64 u10, u32 seed = 11u, bool fresh = false) {
  const Vec2 wind{0.6f, 0.8f};
  Sea s;
  gfx::water_spectrum(u10, k_fetch_m, wind, seed, s.waves);
  s.caps = gfx::water_whitecaps_of(s.waves, u10, wind, k_fetch_m, fresh);
  return s;
}

// A mean and its own standard error, from the samples it is the mean of.
struct Mean {
  f64 sum = 0.0;
  f64 squares = 0.0;
  u32 n = 0;
  void add(f64 v) noexcept {
    sum += v;
    squares += v * v;
    ++n;
  }
  f64 value() const noexcept { return sum / static_cast<f64>(n); }
  f64 error() const noexcept {
    const f64 m = value();
    return std::sqrt(std::max(squares / static_cast<f64>(n) - m * m, 0.0) / static_cast<f64>(n));
  }
};

u32 spec_value(const gfx::Specialization& spec, u32 id) {
  for (u32 i = 0; i < spec.count; ++i)
    if (spec.ids[i] == id) return spec.values[i];
  return ~0u;
}

// The table a frame wrote for the body, or null when it wrote none.
const WaterWindUpload* table_of(const Vector<WaterWindUpload>& uploads) {
  for (const WaterWindUpload& up : uploads)
    if (!up.surface) return &up;
  return nullptr;
}

// A body as the GPU scene keeps one: the beach's fetch under its own fixed wind, its load's table
// drawn on that wind's grid, the table at offset 0 and no surface record.
WaterWindBody body_at(f64 u10, bool whitecaps) {
  WaterWindBody b;
  b.fetch_m = k_fetch_m;
  b.seed = 7;
  b.load_wind_m_s = u10;
  b.open = true;
  b.whitecaps = whitecaps;
  gfx::WindDesc own;
  own.kind = gfx::WindKind::fixed;
  own.speed_m_s = u10;
  b.grid = gfx::water_wind_range(own, b.fetch_m).grid;
  gfx::water_spectrum_on_grid(gfx::sea_state(own, 0.0, b.fetch_m), b.grid, b.seed, b.load_waves);
  b.entry_offset = 0;
  return b;
}

// An open sea and a closed pool over the renderer's own ground, each under its own 12 m/s.
bool write_scene(const std::string& path) {
  std::ofstream out(path, std::ios::binary);
  out << R"({
  "format": "engine.scene.v1",
  "name": "whitecap-test",
  "terrain": {"size": 129, "extent": 128, "seed": 2, "dune_height": 0,
              "basins": [{"center": [0, 0], "radius": 60, "depth": 40}]},
  "water": [{"name": "sea", "level_m": -1, "open": true, "shore_m": 0,
             "shape": {"polygon": [[-12, 0, -4], [12, 0, -4], [12, 0, 4], [-12, 0, 4]]},
             "wind_follow": false, "direction_deg": 90, "wind_m_s": 12, "fetch_km": 60},
            {"name": "pool", "level_m": -2,
             "shape": {"circle": {"center": [30, 0, 0], "radius_m": 4}},
             "wind_follow": false, "wind_m_s": 12}]
}
)";
  return static_cast<bool>(out);
}

void read_bodies(const std::string& path, SceneDesc& desc, const SceneWater*& sea,
                 const SceneWater*& pool) {
  std::string error;
  REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
  for (const SceneMeshInfo& info : desc.mesh_info) {
    if (!info.water.has_value()) continue;
    (info.water->body.open ? sea : pool) = &*info.water;
  }
  REQUIRE(sea != nullptr);
  REQUIRE(pool != nullptr);
  REQUIRE(sea->waves.size() == gfx::k_water_waves);
  REQUIRE(pool->waves.size() == gfx::k_water_waves);
}

}  // namespace

// The law itself, from its published constants in percent written again here (Callaghan et al. 2008:
// the first branch for 3.70 to 11.25 m/s, the second for 9.25 to 23.09), and what the engine adds to
// it: which branch where both hold, and the cover held past the last wind of its data.
TEST_CASE("whitecaps: the cover is the published law, nothing under its threshold") {
  const auto low = [](f64 u) { return 0.01 * 3.18e-3 * std::pow(u - 3.70, 3.0); };
  const auto high = [](f64 u) { return 0.01 * 4.82e-4 * std::pow(u + 1.98, 3.0); };
  for (const f64 u : {0.0, 1.0, 3.0, 3.70})
    CHECK(gfx::water_whitecap_cover(u) == 0.0);
  for (const f64 u : {4.0, 5.0, 7.0, 9.0, 10.0})
    CHECK(gfx::water_whitecap_cover(u) == doctest::Approx(low(u)).epsilon(1e-9));
  for (const f64 u : {10.5, 12.0, 15.0, 20.0, 23.09})
    CHECK(gfx::water_whitecap_cover(u) == doctest::Approx(high(u)).epsilon(1e-9));
  CHECK(gfx::water_whitecap_cover(40.0) == doctest::Approx(high(23.09)).epsilon(1e-9));
  f64 last = 0.0;
  for (u32 i = 0; i <= 100; ++i) {
    const f64 now = gfx::water_whitecap_cover(0.25 * static_cast<f64>(i));
    CHECK(now >= last);
    last = now;
  }
  const Sea calm = sea_at(3.0);
  CHECK(calm.caps.cover == 0.0f);
  Uniform u{3u};
  for (u32 i = 0; i < 1024; ++i) {
    const f64 x = u.next() * k_side_m, z = u.next() * k_side_m, t = u.next() * k_period_s;
    CHECK(water_ref::whitecaps(calm.caps, calm.waves, x, z, t, 0.0, k_deep_m) == 0.0);
  }
}

// The quantile's rational fit against the C library's `erfc`, at the areas a wind asks for: the
// fit's stated error is 4.5e-4 in z.
TEST_CASE("whitecaps: the normal quantile is within its fit's error") {
  for (const f64 p : {1e-5, 1e-4, 1e-3, 0.01, 0.05, 0.2, 0.5, 0.7, 0.98}) {
    CAPTURE(p);
    const f64 z = gfx::whitecap_quantile(p);
    // P(Z > z) falls through p within 5e-4 of z.
    const auto over = [](f64 at) { return 0.5 * std::erfc(at / std::sqrt(2.0)); };
    CHECK(over(z - 5e-4) >= p);
    CHECK(over(z + 5e-4) <= p);
  }
}

// **The threshold leaves the area it is asked for**, on the table's own fold over the square
// kilometre and the clock's period: the closed form (a normal sum short in its tails) against a
// count, each sea's samples against its own threshold. 2^17 samples hold 393 at the least area here,
// a standard error of 5 %; the bound is the roadmap row's tenth, plus three of the count's own
// standard errors.
TEST_CASE("whitecaps: the fold over the threshold covers the area it was asked for") {
  constexpr u32 k_samples = 1u << 17;
  for (const f64 u10 : {7.0, 12.0, 20.0}) {
    CAPTURE(u10);
    const f64 areas[3] = {0.003, 0.02, 0.2};
    u32 hits[3] = {0, 0, 0};
    Uniform u{static_cast<u64>(u10)};
    for (u32 sea = 0; sea < k_seas; ++sea) {
      const Sea s = sea_at(u10, 11u + sea);
      f64 at[3];
      for (u32 a = 0; a < 3; ++a)
        at[a] = gfx::whitecap_threshold(static_cast<f64>(s.caps.sigma),
                                        static_cast<f64>(s.caps.excess), areas[a]);
      for (u32 i = 0; i < k_samples / k_seas; ++i) {
        const f64 x = u.next() * k_side_m, z = u.next() * k_side_m, t = u.next() * k_period_s;
        const f64 fold =
            water_ref::whitecap_fold(s.waves, x, z, t, static_cast<f64>(s.caps.grain_m));
        for (u32 a = 0; a < 3; ++a)
          if (fold > at[a]) ++hits[a];
      }
    }
    for (u32 a = 0; a < 3; ++a) {
      const f64 n = static_cast<f64>(k_samples);
      const f64 share = static_cast<f64>(hits[a]) / n;
      const f64 error = std::sqrt(areas[a] * (1.0 - areas[a]) / n);
      MESSAGE("area " << areas[a] << " asked, " << share << " counted");
      CHECK(std::fabs(share - areas[a]) <= 0.1 * areas[a] + 3.0 * error);
    }
  }
}

// **The near form's white is the record's mean, and the far tone's.** The mean over the square
// kilometre and the clock's period, which an hour runs through three and a half times, at 7, 12 and
// 20 m/s: within a tenth of what the cover comes to with its left foam thinned by age
// (`gfx::whitecap_mean_of`), close by (footprint 0: patches and streaks) and from far enough that no
// cap is held (the tone in its streaks). So a sea does not brighten or darken as it is walked away
// from. The near mean is a count of rare patches, 1 in 1,000 at 7 m/s, so it is allowed three of its
// own standard errors besides; both are printed.
TEST_CASE("whitecaps: near and far are as white as the wind asks for, within a tenth") {
  for (const f64 u10 : {7.0, 12.0, 20.0}) {
    CAPTURE(u10);
    const f64 cover = gfx::water_whitecap_cover(u10);
    const u32 samples = u10 < 10.0 ? 1u << 18 : 1u << 16;
    f64 want = 0.0;
    Mean near_white, far_white;
    Uniform u{static_cast<u64>(u10) + 100u};
    for (u32 sea = 0; sea < k_seas; ++sea) {
      const Sea s = sea_at(u10, 11u + sea);
      REQUIRE(static_cast<f64>(s.caps.cover) == doctest::Approx(cover).epsilon(1e-6));
      want = gfx::whitecap_mean_of(s.caps);  // the cover's and the ages', so every table's alike
      const f64 far_px = static_cast<f64>(s.caps.cap_m);  // half a chord already takes the mean
      for (u32 i = 0; i < samples / k_seas; ++i) {
        const f64 x = u.next() * k_side_m, z = u.next() * k_side_m, t = u.next() * k_period_s;
        near_white.add(water_ref::whitecaps(s.caps, s.waves, x, z, t, 0.0, k_deep_m));
        far_white.add(water_ref::whitecaps(s.caps, s.waves, x, z, t, far_px, k_deep_m));
      }
    }
    MESSAGE("cover " << cover << ", white asked " << want << ", near " << near_white.value()
                     << " (error " << near_white.error() << "), far " << far_white.value());
    CHECK(std::fabs(near_white.value() - want) <= 0.1 * want + 3.0 * near_white.error());
    CHECK(std::fabs(far_white.value() - want) <= 0.1 * want);
  }
}

// **How white the cover is** (gfx::water_whitecaps_of): with foam that thins as it ages, a
// reflectance over the cover inside what is measured over a whitecap's life, 22 % give or take 11
// (Koepke 1984), fresh foam's being 55 %; with the other reading, `fresh`, fresh foam's over all of
// it. The one record differs from the other in the left foam's area and its tone alone.
TEST_CASE("whitecaps: the cover is as white as a whitecap over its life, or as fresh foam") {
  for (const f64 u10 : {7.0, 12.0, 20.0}) {
    CAPTURE(u10);
    const Sea aged = sea_at(u10);
    const Sea fresh = sea_at(u10, 11u, true);
    const f64 cover = static_cast<f64>(aged.caps.cover);
    const f64 reflectance = 0.55 * gfx::whitecap_mean_of(aged.caps) / cover;
    CHECK(reflectance >= 0.11);
    CHECK(reflectance <= 0.33);
    CHECK(gfx::whitecap_mean_of(fresh.caps) == doctest::Approx(cover).epsilon(1e-6));
    CHECK(aged.caps.left < fresh.caps.left);
    gfx::WaterWhitecaps same = fresh.caps;
    same.left = aged.caps.left;
    same.tone = aged.caps.tone;
    CHECK(std::memcmp(&same, &aged.caps, sizeof(same)) == 0);
  }
}

// **The streaks' spacing follows the sea in steps** (gfx::whitecap_streak_spacing): two thirds of
// the peak's length to within the fourth root of two either way, and one number for every sea
// between two steps, so a growing sea does not sweep its streaks over the water.
TEST_CASE("whitecaps: the streaks lie two thirds of a wavelength apart, in steps") {
  f64 last = 0.0;
  u32 steps = 0;
  for (u32 i = 0; i <= 400; ++i) {
    const f64 length = 10.0 + 0.5 * static_cast<f64>(i);
    const f64 spacing = gfx::whitecap_streak_spacing(2.0 * 3.141592653589793 / length);
    const f64 want = 2.0 / 3.0 * length;
    CHECK(spacing <= want * 1.1893);
    CHECK(spacing >= want / 1.1893);
    CHECK(spacing >= last);
    if (spacing > last) ++steps;
    last = spacing;
  }
  CHECK(steps <= 10u);  // a factor of 21 in length is 8.8 steps of the square root of two
}

// **A patch's age never runs backwards while it shows**, through the clock's wrap at 1,024 s: at
// each step it goes on by the step, or its life has ended, where it is nothing before and after. And
// the picture at the period's end is the picture at its start.
TEST_CASE("whitecaps: ages run on across the clock's wrap") {
  const Sea s = sea_at(15.0);
  constexpr f64 k_step_s = 1.0 / 64.0;
  Uniform u{17u};
  for (u32 place = 0; place < 16; ++place) {
    const f64 x = u.next() * k_side_m, z = u.next() * k_side_m;
    for (u32 echo = 0; echo < gfx::k_whitecap_echoes; ++echo) {
      f64 last = water_ref::whitecap_echo(s.caps, s.waves, x, z, k_period_s - 10.0, 0.0, echo).age;
      u32 ends = 0;
      for (u32 i = 1; i <= 20u * 64u; ++i) {
        const f64 run = k_period_s - 10.0 + static_cast<f64>(i) * k_step_s;
        const f64 t = run >= k_period_s ? run - k_period_s : run;  // the clock as the frame gives it
        const f64 age = water_ref::whitecap_echo(s.caps, s.waves, x, z, t, 0.0, echo).age;
        const bool goes_on = std::fabs(age - last - k_step_s) <= 1e-6;
        if (!goes_on) {
          ++ends;
          CHECK(age < last);
          CHECK(gfx::whitecap_presence(last) <= 1e-3);
          CHECK(gfx::whitecap_presence(age) <= 1e-3);
        }
        last = age;
      }
      CHECK(ends >= 2u);  // 20 s are two and a half lives
      CHECK(ends <= 3u);
    }
  }
  for (u32 i = 0; i < 4096; ++i) {
    const f64 x = u.next() * k_side_m, z = u.next() * k_side_m;
    const f64 end = water_ref::whitecaps(s.caps, s.waves, x, z, k_period_s, 0.0, k_deep_m);
    const f64 start = water_ref::whitecaps(s.caps, s.waves, x, z, 0.0, 0.0, k_deep_m);
    CHECK(std::fabs(end - start) <= 1e-6);
  }
}

// The shore's train has its own white: none of this inshore, all of it in the train's deep water.
TEST_CASE("whitecaps: nothing inshore, where the train takes the waves over") {
  const Sea s = sea_at(20.0);
  const f64 k0 = static_cast<f64>(s.caps.k0);
  const f64 far_px = static_cast<f64>(s.caps.cap_m);
  const f64 deep = water_ref::whitecaps(s.caps, s.waves, 3.0, 5.0, 1.0, far_px, 10.0 / k0);
  CHECK(deep > 0.0);
  CHECK(water_ref::whitecaps(s.caps, s.waves, 3.0, 5.0, 1.0, far_px,
                             0.9 * gfx::k_water_train_shallow_kd / k0) == 0.0);
}

// **Off, everything is what it was** (scene_water.cpp, water_surf.cpp, scene_pipeline_list.cpp): the
// switch's default is off; a scene read so carries no record, its table's fifth entry past the waves
// the material default, its frames' copy the sixteen waves' 512 bytes, and no pipeline's word is
// touched. On, the open body alone carries one, behind its waves; a pool under the same wind is
// closed water and carries none.
TEST_CASE("whitecaps: the switch is off, and off no byte and no pipeline moves") {
  CHECK_FALSE(water_whitecaps_tunable());
  CHECK_FALSE(water_whitecaps_fresh_tunable());
  test::TempDir tmp("water-whitecaps");
  const std::string path = tmp.file("sea.json");
  REQUIRE(write_scene(path));
  ScopedTunable whitecaps("renderer.water.whitecaps", "false");
  for (u32 pass = 0; pass < 2; ++pass) {
    const bool on = pass == 1;
    CAPTURE(on);
    if (on) whitecaps.set("true");
    SceneDesc desc;
    const SceneWater* sea = nullptr;
    const SceneWater* pool = nullptr;
    read_bodies(path, desc, sea, pool);
    CHECK(water_whitecaps_on(*sea) == on);
    CHECK_FALSE(water_whitecaps_on(*pool));
    for (const SceneWater* water : {sea, pool}) {
      gfx::ResolveMaterial material{};
      gfx::ResolveMaterial entries[gfx::k_water_wave_entries];
      REQUIRE(water_material_spectrum(*water, material, entries));
      gfx::ResolveMaterial want[gfx::k_water_wave_entries];
      gfx::ResolveMaterial plain{};
      gfx::WaterWave waves[gfx::k_water_waves];
      for (u32 w = 0; w < gfx::k_water_waves; ++w)
        waves[w] = water->waves[w];
      gfx::set_water_spectrum(plain, want, waves, water->ripples);
      CHECK(material.flags == plain.flags);  // no bit says it: the constant and the cover do
      if (on && water == sea) {
        const gfx::WaterWhitecaps caps = gfx::water_whitecaps_of(
            waves, 12.0, water->shading.direction, static_cast<f64>(water->fetch_m));
        CHECK(caps.cover > 0.0f);
        gfx::set_water_whitecaps(want, caps);
      }
      CHECK(std::memcmp(static_cast<const void*>(entries), static_cast<const void*>(want),
                        sizeof(want)) == 0);
    }
  }

  // The pipelines follow the bodies: the constant is set where the scene holds a record, whatever
  // the switch says by then, and on the water's modules alone.
  for (const bool shadows : {true, false}) {
    CAPTURE(shadows);
    ScenePipelineFacts facts;
    facts.water = true;
    CHECK_FALSE(facts.whitecaps);
    const ResolvePipelineChoice off = resolve_pipeline_choice(facts, shadows, 0);
    CHECK(spec_value(off.specialization, gfx::k_spec_water_whitecaps) == ~0u);
    facts.whitecaps = true;
    const ResolvePipelineChoice on = resolve_pipeline_choice(facts, shadows, 0);
    CHECK(spec_value(on.specialization, gfx::k_spec_water_whitecaps) == 1u);
    CHECK(on.specialization.count == off.specialization.count + 1u);
    CHECK(std::string(on.module) == std::string(off.module));
    facts.water = false;
    const ResolvePipelineChoice dry = resolve_pipeline_choice(facts, shadows, 0);
    CHECK(spec_value(dry.specialization, gfx::k_spec_water_whitecaps) == ~0u);
  }
  // What the class fold calls for every class of a scene with water, the sky's with the open sea's
  // plane in it included. That it calls it for every class is read, not run: it needs a device.
  gfx::Specialization spec;
  water_whitecaps_specialize(spec, false);
  CHECK(spec.count == 0u);
  water_whitecaps_specialize(spec, true);
  CHECK(spec.count == 1u);
  CHECK(spec_value(spec, gfx::k_spec_water_whitecaps) == 1u);
}

// **A live body never takes the wind's cover** (ADR-0080, decision 6: inside an awake tile foam is
// what the state loses). The scene's own open sea, which carries a record with the switch on, given
// a grid, as the scene reader gives a body the live state draws: the switch no longer reaches it,
// its table is the sixteen waves with nothing behind them, and a scene of it alone sets no pipeline's
// constant, so neither its mesh nor its plane past the outline can draw this white. The shader's own
// refusal of the live bit (`water_whitecaps`) stands behind this and is not held here: it needs a
// device, and a record this function never writes.
TEST_CASE("whitecaps: a body drawn from a live state takes none") {
  test::TempDir tmp("water-whitecaps-live");
  const std::string path = tmp.file("sea.json");
  REQUIRE(write_scene(path));
  ScopedTunable whitecaps("renderer.water.whitecaps", "true");
  SceneDesc desc;
  const SceneWater* sea = nullptr;
  const SceneWater* pool = nullptr;
  read_bodies(path, desc, sea, pool);
  REQUIRE(water_whitecaps_on(*sea));

  SceneWater live = *sea;
  scene::WaterGrid grid;
  grid.nx = 16;
  grid.nz = 16;
  grid.cell_m = 0.5f;
  live.body.shape.grid = grid;
  CHECK(live.whitecaps);  // the switch was on
  CHECK(live.body.open);
  CHECK_FALSE(water_whitecaps_on(live));
  gfx::ResolveMaterial material{};
  gfx::ResolveMaterial entries[gfx::k_water_wave_entries];
  REQUIRE(water_material_spectrum(live, material, entries));
  gfx::ResolveMaterial want[gfx::k_water_wave_entries];
  gfx::ResolveMaterial plain{};
  gfx::WaterWave waves[gfx::k_water_waves];
  for (u32 w = 0; w < gfx::k_water_waves; ++w)
    waves[w] = live.waves[w];
  gfx::set_water_spectrum(plain, want, waves, live.ripples);
  CHECK(std::memcmp(static_cast<const void*>(entries), static_cast<const void*>(want),
                    sizeof(want)) == 0);

  SceneData held;
  held.mesh_info.push_back(SceneMeshInfo{});
  held.mesh_info[0].water = *sea;
  CHECK(water_whitecaps_held(held));
  held.mesh_info[0].water = live;
  CHECK_FALSE(water_whitecaps_held(held));
}

// **The record follows the wind** (scene_wind.cpp, `water_wind_write`): every table a frame writes
// for a body with whitecaps carries the record of the wind it was drawn for and of the fetch its sea
// has grown over, 576 bytes in one copy, and a body without them the 512 it always did, the same
// waves in both.
TEST_CASE("whitecaps: a redrawn table brings its own wind's record") {
  WaterWindBody on[1] = {body_at(8.0, true)};
  WaterWindBody off[1] = {body_at(8.0, false)};
  Vector<WaterWindUpload> on_up, off_up;
  water_wind_frame(on, 0.0, on_up);  // the first frame writes the load's table once
  water_wind_frame(off, 0.0, off_up);
  const auto check = [&](f64 u10, Vec2 to, f64 sea_fetch_m) {
    const WaterWindUpload* a = table_of(on_up);
    const WaterWindUpload* b = table_of(off_up);
    REQUIRE(a != nullptr);
    REQUIRE(b != nullptr);
    CHECK(b->bytes == 512u);
    REQUIRE(a->bytes == 576u);
    CHECK(std::memcmp(a->data, b->data, 512) == 0);
    gfx::WaterWave waves[gfx::k_water_waves];
    std::memcpy(waves, a->data, sizeof(waves));
    const gfx::WaterWhitecaps want = gfx::water_whitecaps_of(waves, u10, to, sea_fetch_m);
    CHECK(want.cover == static_cast<f32>(gfx::water_whitecap_cover(u10)));
    CHECK(std::memcmp(a->data + gfx::k_water_whitecaps_offset, &want, sizeof(want)) == 0);
  };
  check(8.0, on[0].direction, k_fetch_m);

  gfx::WindLive live;
  live.set = true;
  live.mean_m_s = gfx::beaufort_speed(8);
  live.to_deg = 90.0;
  // The gale blows across the old sea, which passes to swell in the frame that turns it, with no wind
  // sea raised yet; ten minutes on there is one.
  for (const f64 world_s : {100.0, 700.0}) {
    water_wind_frame(on, 0.0, on_up, live, world_s, 0.0002);
    water_wind_frame(off, 0.0, off_up, live, world_s, 0.0002);
  }
  check(on[0].drawn_sea.wind_m_s, on[0].drawn_sea.wind_to, on[0].drawn_sea.sea_fetch_m);
  CHECK(on[0].drawn_sea.wind_m_s > 8.0);
  // Ten minutes of gale have only begun its sea: its fetch so far is a small part of the water's.
  CHECK(on[0].drawn_sea.sea_fetch_m > 0.0);
  CHECK(on[0].drawn_sea.sea_fetch_m < 0.5 * k_fetch_m);
}

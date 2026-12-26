// The rain as numbers (systems/precipitation/rain_model.h) against the published relations summed
// here a second way (docs/experiments/rain-grounding.md), a loaded roof's shelter, and the scene's
// block. No device.
#include <core/json/json.h>
#include <core/json/json_value.h>
#include <domain/gfx/overhead.h>
#include <systems/precipitation/precipitation.h>
#include <systems/renderer/overhead_map.h>
#include <systems/renderer/scene.h>

#include "rain_reference.h"
#include "sheet_scene.h"

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>

using namespace engine;
using namespace engine::precipitation;

namespace {

constexpr f64 k_pi_d = 3.14159265358979323846;  // not `k_pi`: core/math's f32 is in scope too

template <class F>
f64 sum(f64 from, f64 to, F&& f) {
  const u32 n = 40000;
  const f64 step = (to - from) / static_cast<f64>(n);
  f64 total = 0.0;
  for (u32 i = 0; i < n; ++i)
    total += f(from + (static_cast<f64>(i) + 0.5) * step) * step;
  return total;
}

RainDesc rain_of(f32 rate) {
  RainDesc r;
  r.rate_mm_h = rate;
  return r;
}

}  // namespace

TEST_CASE("rain: the counts, the shadows and the rate are the distribution's") {
  for (const f64 rate : {1.0, 2.5, 10.0, 50.0}) {
    CAPTURE(rate);
    const f64 slope = 4.1 * std::pow(rate, -0.21);
    const auto n = [&](f64 d) { return 8000.0 * std::exp(-slope * d); };
    CHECK(drop_slope(rate) == doctest::Approx(slope));
    CHECK(drops_over(rate, 1.0) == doctest::Approx(sum(1.0, 20.0, n)).epsilon(1.0e-4));
    for (const f64 from : {0.0, 1.0, 2.0}) {
      const f64 shadow =
          sum(from, 30.0, [&](f64 d) { return k_pi_d / 4.0 * d * d * n(d); }) * 1.0e-6;
      CHECK(drop_shadow_per_m(rate, from) == doctest::Approx(shadow).epsilon(1.0e-4));
    }
    // The rate the drops carry down is the one asked, within what the two published fits agree to
    // (rain-grounding.md: 5 to 19 % over).
    const f64 carried = sum(0.0, 12.0, [&](f64 d) {
                          return k_pi_d / 6.0 * d * d * d * 1.0e-9 * fall_speed_m_s(d) * n(d);
                        }) *
                        3.6e6;
    CHECK(carried > rate);
    CHECK(carried < rate * 1.2);
    // Twice the shadow is the published extinction of rain, 0.312 R^0.67 a kilometre, within a
    // fifth (17 % over at 1 mm/h, level at 50).
    const f64 published = 0.312 * std::pow(rate, 0.67);
    CHECK(std::fabs(2.0e3 * drop_shadow_per_m(rate, 0.0) / published - 1.0) < 0.2);
  }
}

TEST_CASE("rain: drops fall as measured in natural rain") {
  struct Row {
    f64 d, v, spread;
  };
  // Bringi et al. 2018, Huntsville: the mean and its spread.
  for (const Row& r : {Row{0.5, 2.0, 0.62}, Row{0.7, 2.6, 0.6}, Row{1.0, 3.88, 0.44},
                       Row{1.5, 5.4, 0.4}}) {
    CAPTURE(r.d);
    CHECK(std::fabs(fall_speed_m_s(r.d) - r.v) < r.spread);
  }
  CHECK(fall_speed_m_s(5.0) == doctest::Approx(9.14).epsilon(0.001));
  // A streak keeps the drop's own area: opacity times width times length.
  for (const f64 d : {0.5, 1.0, 3.0}) {
    const f64 length = fall_speed_m_s(d) / 60.0;
    CHECK(streak_opacity(d, length) * length * d * 1.0e-3 ==
          doctest::Approx(k_pi_d / 4.0 * d * d * 1.0e-6));
  }
  CHECK(streak_opacity(1.0, 0.0) <= 1.0);
}

TEST_CASE("rain: a drop sends on the light it takes, no more and no less") {
  // The lobe turns about the light's way, so over the sphere it is 2 pi times its sum over the
  // cosine. The middle of 40,000 cells of 5e-5 is exact but in the one cell the cone's edge
  // crosses, which is wrong by half its width at the most: 2 pi x 0.1721 x 2.5e-5 = 2.7e-5. The
  // constants' eighth decimal adds under 1e-7. With the 6 % counted twice inside the cone the sum
  // is 1.026.
  const f64 whole = 2.0 * k_pi_d * sum(-1.0, 1.0, [](f64 c) { return rain_ref::rain_phase(c); });
  CHECK(std::fabs(whole - 1.0) < 3.0e-5);
  // What goes everywhere is the 6 %.
  CHECK(4.0 * k_pi_d * rain_ref::rain_phase(-1.0) == doctest::Approx(0.06).epsilon(1.0e-6));
}

TEST_CASE("rain: a level draws the widest drops its cells hold and the veil has the rest") {
  for (const f32 rate : {0.5f, 2.5f, 10.0f, 50.0f, 200.0f}) {
    for (const f32 exposure : {0.0005f, 1.0f / 60.0f, 0.1f}) {
      CAPTURE(rate);
      CAPTURE(exposure);
      RainDesc desc = rain_of(rate);
      desc.exposure_s = exposure;
      const RainFrame f = rain_frame(desc, WorldPos{1.0, 2.0, 3.0}, Vec2{3.0f, -4.0f}, 12.0);
      const f64 r = static_cast<f64>(rate);
      f32 last = 0.0f;
      for (u32 l = 0; l < k_rain_levels; ++l) {
        const RainLevel& level = f.levels[l];
        const f64 width = static_cast<f64>(level.column_m);
        const f64 room = 1.0 / (width * width * static_cast<f64>(f.cell_m));
        CHECK(level.fill >= 0.0f);
        CHECK(level.fill <= 0.7501f);
        CHECK(level.smallest_mm >= last);
        last = level.smallest_mm;
        if (static_cast<f64>(level.smallest_mm) < k_largest_drop_mm - 1.0e-6)
          CHECK(
              static_cast<f64>(level.fill) * room ==
              doctest::Approx(drops_over(r, static_cast<f64>(level.smallest_mm))).epsilon(1.0e-3));
        CHECK(static_cast<f64>(level.veil_per_m) +
                  drop_shadow_per_m(r, static_cast<f64>(level.smallest_mm)) ==
              doctest::Approx(drop_shadow_per_m(r, 0.0)).epsilon(1.0e-3));
        // The lattice's period is whole columns, and whole cells.
        CHECK(std::fmod(64.0, width) == 0.0);
        for (u32 c = 0; c < k_rain_classes; ++c) {
          const RainDrop& drop = f.drops[l * k_rain_classes + c];
          CHECK(drop.streak_m < f.cell_m);  // a streak stays in its cell
          CHECK(drop.opacity > 0.0f);
          CHECK(drop.opacity <= 1.0f);
          CHECK(drop.phase_m >= 0.0f);
          CHECK(drop.phase_m < 64.0f);
        }
      }
      CHECK(std::fmod(64.0, static_cast<f64>(f.cell_m)) == 0.0);
    }
  }
}

TEST_CASE("rain: the steps of a shell reach its end whatever way the ray looks") {
  for (const Vec2 wind : {Vec2{0.0f, 0.0f}, Vec2{8.0f, 0.0f}, Vec2{-14.0f, 14.0f}}) {
    const RainFrame f = rain_frame(rain_of(10.0f), WorldPos{}, wind, 0.0);
    for (u32 i = 0; i < 400; ++i) {
      const f64 yaw = 2.0 * k_pi_d * static_cast<f64>(i % 40) / 40.0;
      const f64 pitch = k_pi_d * (static_cast<f64>(i / 40) / 9.0 - 0.5);
      const f64 up = std::sin(pitch);
      const f64 flat = std::cos(pitch);
      const f64 dx = std::cos(yaw) * flat + static_cast<f64>(f.slope.x) * up;
      const f64 dz = std::sin(yaw) * flat + static_cast<f64>(f.slope.y) * up;
      f64 from = 0.0;
      for (u32 l = 0; l < k_rain_levels; ++l) {
        const f64 to = static_cast<f64>(f.shell_m) * static_cast<f64>(1u << l);
        const f64 width = static_cast<f64>(f.levels[l].column_m);
        // Columns a line meets at the most: the one it starts in and one for each side it crosses.
        const f64 run = (to - from) / width;
        const f64 columns = 1.0 + std::ceil(std::fabs(dx) * run - 1.0e-4) +
                            std::ceil(std::fabs(dz) * run - 1.0e-4);
        CHECK(columns <= static_cast<f64>(l == 0 ? k_rain_steps_first : k_rain_steps_rest));
        from = to;
      }
    }
  }
}

TEST_CASE("rain: the same clock is the same rain, and whole cells away it is too") {
  const RainDesc desc = rain_of(25.0f);
  const WorldPos eye{12.25, 9.5, -3.75};
  const Vec2 wind{4.0f, 1.0f};
  const RainFrame a = rain_frame(desc, eye, wind, 86400.5);
  const RainFrame b = rain_frame(desc, eye, wind, 86400.5);
  CHECK(std::memcmp(&a, &b, sizeof(a)) == 0);
  const WorldPos away{eye.x + 64.0 * 6562.0, eye.y + 640.0, eye.z - 64.0 * 77.0};
  const RainFrame c = rain_frame(desc, away, wind, 86400.5);
  CHECK(std::memcmp(&a, &c, sizeof(a)) == 0);
  // A drop comes down by its speed: a sixtieth later a class's phase has gone by its streak.
  const RainFrame later = rain_frame(desc, eye, wind, 86400.5 + 1.0 / 60.0);
  for (u32 d = 0; d < k_rain_levels * k_rain_classes; ++d) {
    f32 gone = later.drops[d].phase_m - a.drops[d].phase_m;
    if (gone < 0.0f) gone += 64.0f;
    CHECK(gone == doctest::Approx(a.drops[d].streak_m).epsilon(0.001));
  }
}

TEST_CASE("rain: a drop leans downwind as it falls") {
  const RainFrame f = rain_frame(rain_of(10.0f), WorldPos{}, Vec2{5.0f, 0.0f}, 0.0);
  CHECK(f.slope.x > 0.0f);
  CHECK(f.slope.y == 0.0f);
  CHECK(static_cast<f64>(f.slope.x) == doctest::Approx(5.0 / rain_lean_speed_m_s(10.0)));
}

TEST_CASE("precipitation: a loaded roof shelters what is under it") {
  test::TempDir tmp("precipitation");
  renderer::SceneData data;
  std::string error;
  REQUIRE_MESSAGE(sheet_scene::load(tmp, true, data, error), error);
  renderer::OverheadSource source;
  REQUIRE_MESSAGE(renderer::build_overhead_source(data, {}, source, &error), error);
  renderer::OverheadMap map;
  map.create(std::move(source));
  const WorldPos eye{0.0, 1.5, 0.0};
  map.update(eye);
  const gfx::OverheadParams p = map.params(eye, 1);
  const auto dry = [&](Vec3 at) {
    return gfx::overhead_sheltered(p, map.words().data(), at, Vec2{0.0f, 0.0f}, 0.25f);
  };
  // The roof is 1.5 m over the eye, 20 m to either side, 7 m ahead (-z) and 5 m behind; the wall is
  // 6 m ahead. An edge is good to an eighth of a metre, so 0.1 m inside is dry and outside wet.
  CHECK(dry(Vec3{0.0f, 0.0f, -1.0f}));
  CHECK(dry(Vec3{0.4f, 0.2f, -5.9f}));
  CHECK(dry(Vec3{-19.9f, -1.0f, 4.9f}));
  CHECK_FALSE(dry(Vec3{0.0f, 0.0f, 5.1f}));
  CHECK_FALSE(dry(Vec3{20.1f, 0.0f, 0.0f}));
  CHECK_FALSE(dry(Vec3{0.0f, 1.6f, -1.0f}));  // on top of it
}

TEST_CASE("precipitation: the street's and the wood's rain is read from their files") {
  struct Scene {
    const char* name;
    f32 rate;
    u32 seed;
  };
  for (const Scene& s : {Scene{"rain-street", 10.0f, 407}, Scene{"rain-wood", 50.0f, 12}}) {
    CAPTURE(s.name);
    const std::string dir =
        test::data_path(ENGINE_SOURCE_DIR "/content/test-scenes", "content/test-scenes");
    std::ifstream file(dir + "/" + s.name + "/scene.json", std::ios::binary);
    REQUIRE(file.is_open());
    const std::string text((std::istreambuf_iterator<char>(file)),
                           std::istreambuf_iterator<char>());
    JsonValue root;
    REQUIRE(parse_json(text, root).ok);
    const JsonValue* sky = root.find("sky");
    REQUIRE(sky != nullptr);
    const JsonValue* block = sky->find("precipitation");
    REQUIRE(block != nullptr);
    RainDesc rain;
    bool falls = false;
    std::string error;
    REQUIRE_MESSAGE(read_precipitation(*block, rain, falls, &error), error);
    CHECK(falls);
    CHECK(rain.rate_mm_h == s.rate);
    CHECK(rain.seed == s.seed);
  }
}

TEST_CASE("precipitation: the scene's block") {
  const auto read = [](const char* text, RainDesc& out, bool& falls, std::string& error) {
    JsonValue block;
    REQUIRE(parse_json(text, block).ok);
    return read_precipitation(block, out, falls, &error);
  };
  RainDesc rain;
  bool falls = true;
  std::string error;
  CHECK(read_precipitation(JsonValue{}, rain, falls, &error));
  CHECK_FALSE(falls);
  CHECK(read("{}", rain, falls, error));
  CHECK_FALSE(falls);
  CHECK(read(R"({"rain": {}})", rain, falls, error));
  CHECK_FALSE(falls);
  CHECK(read(R"({"rain": {"rate_mm_h": 10, "seed": 7, "sun": 0.5}})", rain, falls, error));
  CHECK(falls);
  CHECK(rain.rate_mm_h == 10.0f);
  CHECK(rain.seed == 7u);
  CHECK(rain.sun == 0.5f);
  CHECK(rain.exposure_s == doctest::Approx(1.0 / 60.0));
  CHECK_FALSE(read(R"({"rain": {"rate_mm_h": -1}})", rain, falls, error));
  CHECK(error.find("rate_mm_h") != std::string::npos);
  CHECK_FALSE(read(R"({"rain": {"rate_mm_h": 5, "exposure_s": 1}})", rain, falls, error));
  CHECK_FALSE(read(R"({"rain": {"rate_mm_h": 5, "sun": 2}})", rain, falls, error));
  CHECK_FALSE(read(R"({"hail": {}})", rain, falls, error));
  CHECK(error.find("hail") != std::string::npos);
}

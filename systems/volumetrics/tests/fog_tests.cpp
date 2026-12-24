// The water fog and the ground under each place on the CPU, with no device (R466;
// docs/subsystems/volumetrics.md, "Water fog"): the scene's block, the visibility the grounding
// page states at its densities, the layer's closed form against a sum along the ray, a valley
// filled and its ridge clear, the noise and the wind that carries it, and what a scene that names
// none reads as.

#include <core/json/json.h>
#include <domain/gfx/wind.h>
#include <domain/scene_gen/exclusion.h>
#include <domain/scene_gen/scene_gen.h>
#include <systems/renderer/scene.h>
#include <systems/volumetrics/volumetrics.h>

#include <doctest/doctest.h>
#include <test_paths.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <fstream>
#include <span>
#include <string>

using namespace engine;
using namespace engine::volumetrics;

namespace {

JsonValue block(const char* text) {
  JsonValue out;
  REQUIRE(parse_json(text, out).ok);
  return out;
}

// A valley along z: a level floor 200 m wide at 0, sides rising 0.6 m a metre to 120 m at 300 m
// from its middle, and level ground beyond.
f32 valley(f64 x) noexcept {
  return static_cast<f32>(std::min(0.6 * std::max(std::fabs(x) - 100.0, 0.0), 120.0));
}
f32 valley_height(const void*, f32 x, f32) noexcept { return valley(static_cast<f64>(x)); }
constexpr scene_gen::GroundOps k_valley_ops{.destroy = nullptr,
                                            .height = &valley_height,
                                            .floor = nullptr,
                                            .grid = nullptr,
                                            .evaluate = nullptr,
                                            .travel_m = nullptr,
                                            .wind = nullptr,
                                            .transport = nullptr,
                                            .make_rings = nullptr,
                                            .open_tiles = nullptr,
                                            .record = nullptr,
                                            .height_mm = nullptr,
                                            .surface_mm = nullptr,
                                            .floor_mm = nullptr,
                                            .tile_source = nullptr,
                                            .masks = nullptr};

// The valley, counting how often its height is asked.
struct Asked {
  u32* times;
};
f32 counted_height(const void* state, f32 x, f32 z) noexcept {
  ++*static_cast<const Asked*>(state)->times;
  return valley_height(nullptr, x, z);
}

GroundMap valley_map(f32 reach_m) {
  const scene_gen::GroundProvider ground(&k_valley_ops, nullptr);
  GroundMap map;
  std::string error;
  REQUIRE_MESSAGE(build_ground_map(ground, 512.0f, reach_m, map, &error), error);
  return map;
}

// The layer's optical depth as a sum of its density along the ray.
f64 summed(f64 sigma0, f64 height, f64 top, f64 dy, f64 a, f64 b) {
  constexpr u32 k_steps = 20000;
  const f64 step = (b - a) / k_steps;
  f64 sum = 0.0;
  for (u32 i = 0; i < k_steps; ++i) {
    const f64 over = (a + (i + 0.5) * step) * dy - top;
    sum += sigma0 * std::exp(-std::max(over, 0.0) / height) * step;
  }
  return sum;
}

}  // namespace

TEST_CASE("volumetrics: a scene's fog block reads with its defaults and refuses what is wrong") {
  MediumDesc desc;
  bool present = false;
  std::string error;
  // A block that names neither: the dust at one height a frame, and no fog.
  REQUIRE(read_medium(block("{}"), desc, present, &error));
  CHECK_FALSE(desc.fog);
  CHECK_FALSE(desc.dust_follows);

  REQUIRE(read_medium(block(R"({"fog":{}})"), desc, present, &error));
  CHECK(desc.fog);
  CHECK(desc.fog_water_g_m3 == 0.05f);
  CHECK(desc.fog_droplet_um == 14.0f);
  CHECK(desc.fog_albedo == 1.0f);
  CHECK(desc.fog_phase_g == 0.86f);
  CHECK(desc.fog_depth_m == 0.0f);
  CHECK(desc.fog_height_m == 15.0f);
  CHECK(desc.fog_pool == 0.0f);
  CHECK(desc.fog_noise == 0.0f);
  CHECK(desc.fog_noise_m == 300.0f);
  CHECK(desc.fog_seed == 1u);
  CHECK(desc.pool_reach_m == 400.0f);
  CHECK_FALSE(desc.dust_follows);

  REQUIRE(read_medium(block(R"({"dust":{"pool":0.5},"pool_reach_m":900,
                               "fog":{"water_g_m3":0.2,"depth_m":40,"pool":1,"seed":9}})"),
                      desc, present, &error));
  CHECK(desc.dust_follows);
  CHECK(desc.dust_pool == 0.5f);
  CHECK(desc.pool_reach_m == 900.0f);
  CHECK(desc.fog_depth_m == 40.0f);
  CHECK(desc.fog_pool == 1.0f);
  CHECK(desc.fog_seed == 9u);

  // No water is no fog: the scene draws what one that names none does.
  REQUIRE(read_medium(block(R"({"fog":{"water_g_m3":0}})"), desc, present, &error));
  CHECK_FALSE(desc.fog);

  const struct {
    const char* text;
    const char* names;
  } refused[] = {
      {R"({"fog":{"water_g_m3":-0.1}})", "water_g_m3"},
      {R"({"fog":{"water_g_m3":9}})", "water_g_m3"},
      {R"({"fog":{"droplet_um":0}})", "droplet_um"},
      {R"({"fog":{"depth_m":-1}})", "depth_m"},
      {R"({"fog":{"height_m":0}})", "height_m"},
      {R"({"fog":{"noise_m":1}})", "noise_m"},
      {R"({"pool_reach_m":0})", "pool_reach_m"},
      {R"({"fog":{"density":1}})", "density"},
  };
  for (const auto& r : refused) {
    error.clear();
    CHECK_FALSE(read_medium(block(r.text), desc, present, &error));
    CHECK_MESSAGE(error.find(r.names) != std::string::npos, error);
  }
}

// docs/experiments/fog-grounding.md, "Extinction from the water": its table's rows at the default
// droplet, and the fit to observations it is held against.
TEST_CASE("volumetrics: a fog's visibility is the grounding page's at its densities") {
  const struct {
    f32 water_g_m3;
    f64 visibility_m;
  } rows[] = {{0.01f, 1826.0}, {0.0187f, 976.0}, {0.05f, 365.0},
              {0.1f, 183.0},   {0.2f, 91.0},     {0.5f, 37.0}};
  for (const auto& r : rows) {
    const f64 seen = static_cast<f64>(visibility_m(fog_extinction_per_m(r.water_g_m3, 14.0f)));
    // The table is in whole metres: half of one, and a rounding of the arithmetic's.
    CHECK(std::fabs(seen - r.visibility_m) <= 0.5 + 1.0e-3 * r.visibility_m);
    const f64 fit = 1000.0 * std::pow(static_cast<f64>(r.water_g_m3) / 0.0187, -1.0 / 1.041);
    CHECK_MESSAGE(std::fabs(seen / fit - 1.0) < 0.15, "the fit gives " << fit << " m");
  }
  // The same water in smaller droplets hides more; none hides nothing.
  CHECK(fog_extinction_per_m(0.1f, 7.0f) ==
        doctest::Approx(2.0 * static_cast<f64>(fog_extinction_per_m(0.1f, 14.0f))));
  CHECK(fog_extinction_per_m(0.0f, 14.0f) == 0.0f);
}

TEST_CASE("volumetrics: a layer's closed form is the sum along the ray, the eye in it or over it") {
  // Tops over the eye (in the fog) and under it (above the fog); rays up, level, near level, down.
  for (const f32 top : {60.0f, 5.0f, 0.0f, -8.0f, -40.0f}) {
    for (const f32 dy : {0.7f, 0.05f, 1.0e-4f, 0.0f, -1.0e-4f, -0.05f, -0.7f}) {
      for (const f32 height : {2.0f, 15.0f, 200.0f}) {
        const f64 want = summed(0.02, static_cast<f64>(height), static_cast<f64>(top),
                                static_cast<f64>(dy), 3.0, 250.0);
        const f64 got =
            static_cast<f64>(layer_optical_depth(0.02f, height, top, dy, 3.0f, 250.0f));
        CHECK_MESSAGE(std::fabs(got - want) <= 1.0e-4 + 5.0e-3 * want,
                      "top " << top << " dy " << dy << " height " << height << ": " << got
                             << " against " << want);
      }
    }
  }
  CHECK(layer_optical_depth(0.02f, 15.0f, 0.0f, 0.1f, 10.0f, 10.0f) == 0.0f);
  CHECK(layer_optical_depth(0.0f, 15.0f, 0.0f, 0.1f, 0.0f, 10.0f) == 0.0f);
}

TEST_CASE("volumetrics: a pooled fog fills a valley level and leaves its ridge clear") {
  const GroundMap map = valley_map(400.0f);
  REQUIRE(map.side == 513u);
  CHECK(map.cell_m == 2.0);
  CHECK(map.points.size() == usize{513} * 513);
  u32 over = 0;
  for (const Vec2& p : map.points)
    over += p.y > p.x ? 1u : 0u;
  CHECK(over == 0u);  // the low ground is never over the ground
  // Along the ground at pool 0, level with the floor at 1, from one side to the other.
  for (const f64 x : {-300.0, -210.0, -50.0, 0.0, 99.0, 180.0, 300.0}) {
    CHECK(ground_reference(map, x, 17.0, 0.0f) ==
          doctest::Approx(static_cast<f64>(valley(x))).epsilon(0.001));
    CHECK(ground_reference(map, x, 17.0, 1.0f) == 0.0);
  }
  // A 40 m fog: whole on the floor and 30 m up the side, all but gone at the ridge 120 m over the
  // floor, which stands 80 m over its top. Laid along the ground, the same fog covers the ridge.
  const f32 sigma = fog_extinction_per_m(0.2f, 14.0f);
  const auto at_ground = [&](f64 x, f32 pool) {
    const f64 ground = static_cast<f64>(valley(x));
    return layer_extinction(
        sigma, 5.0f, static_cast<f32>(ground - ground_reference(map, x, 0.0, pool)) - 40.0f);
  };
  CHECK(at_ground(0.0, 1.0f) == sigma);
  CHECK(at_ground(150.0, 1.0f) == sigma);
  CHECK(at_ground(300.0, 1.0f) < 1.0e-6f * sigma);
  CHECK(at_ground(300.0, 0.0f) == sigma);

  // A reach that does not find the floor leaves the high ground its own: a plateau is no pool.
  const GroundMap narrow = valley_map(50.0f);
  CHECK(ground_reference(narrow, 460.0, 0.0, 1.0f) == doctest::Approx(120.0).epsilon(0.001));

  // Past the map its edge holds, and with no terrain the reference is the world's y = 0.
  CHECK(ground_reference(map, 9000.0, 0.0, 0.0f) == ground_reference(map, 512.0, 0.0, 0.0f));
  CHECK(ground_reference(GroundMap{}, 5.0, 5.0, 1.0f) == 0.0);

  GroundMap none;
  std::string error;
  const scene_gen::GroundProvider ground(&k_valley_ops, nullptr);
  CHECK_FALSE(build_ground_map(ground, 0.0f, 400.0f, none, &error));
  CHECK_FALSE(error.empty());
}

TEST_CASE("volumetrics: a fog over a body of water lies on its surface, not on its bed") {
  const scene_gen::GroundProvider ground(&k_valley_ops, nullptr);
  const auto map_with = [&](f32 radius_m) {
    // A round lake 30 m deep over the valley's floor.
    scene::WaterBody lake;
    lake.level_m = 30.0;
    scene::WaterCircle circle;
    circle.radius_m = radius_m;
    lake.shape.circle = circle;
    scene_gen::Exclusion water;
    REQUIRE(water.build({}, std::span<const scene::WaterBody>(&lake, 1), {}));
    GroundMap map;
    std::string error;
    REQUIRE_MESSAGE(build_ground_map(ground, 512.0f, 400.0f, map, &error, &water), error);
    return map;
  };
  // Wide enough to fill the valley from end to end: the reference is the lake's level over the
  // floor and over the drowned foot of the side, and the ground's own above the shore, pooled down
  // to the lake and no further.
  const GroundMap filled = map_with(2000.0f);
  for (const f64 x : {-120.0, 0.0, 120.0}) {
    CHECK(ground_reference(filled, x, 16.0, 0.0f) == 30.0);
    CHECK(ground_reference(filled, x, 16.0, 1.0f) == 30.0);
  }
  CHECK(ground_reference(filled, 200.0, 16.0, 0.0f) == doctest::Approx(60.0).epsilon(0.001));
  CHECK(ground_reference(filled, 200.0, 16.0, 1.0f) == 30.0);
  // Outside a body's outline the ground is its own.
  const GroundMap pond = map_with(50.0f);
  CHECK(ground_reference(pond, 0.0, 0.0, 0.0f) == 30.0);
  CHECK(ground_reference(pond, 0.0, 200.0, 0.0f) == 0.0);
  // A scene with no body of water: the ground's own.
  scene_gen::Exclusion none;
  REQUIRE(none.build({}, {}, {}));
  GroundMap dry;
  REQUIRE(build_ground_map(ground, 512.0f, 400.0f, dry, nullptr, &none));
  CHECK(ground_reference(dry, 0.0, 0.0, 0.0f) == 0.0);

  // Two bodies over the whole map, the higher one the reference whichever is named first, and the
  // terrain asked once a point: the grid, and nothing more for a body.
  scene::WaterBody both[2];
  for (scene::WaterBody& body : both) {
    scene::WaterCircle circle;
    circle.radius_m = 2000.0f;
    body.shape.circle = circle;
  }
  both[0].level_m = 40.0;
  both[1].level_m = 30.0;
  scene_gen::Exclusion seas;
  REQUIRE(seas.build({}, std::span<const scene::WaterBody>(both, 2), {}));
  REQUIRE(seas.body_count() == 2u);
  u32 times = 0;
  Asked asked{&times};
  scene_gen::GroundOps counted = k_valley_ops;
  counted.height = &counted_height;
  const scene_gen::GroundProvider counting(&counted, &asked);
  GroundMap drowned;
  REQUIRE(build_ground_map(counting, 512.0f, 400.0f, drowned, nullptr, &seas));
  CHECK(times == 513u * 513u);
  CHECK(ground_reference(drowned, 0.0, 0.0, 0.0f) == 40.0);
}

// What a pass's `create` makes its map with, and no device: the water it reads is the scene's.
TEST_CASE("volumetrics: a scene's fog finds the scene's own water, and leaves a channel's") {
  const auto disc = [](f64 z, f64 level_m) {
    scene::WaterBody body;
    body.level_m = level_m;
    scene::WaterCircle circle;
    circle.center.z = z;
    circle.radius_m = 60.0f;
    body.shape.circle = circle;
    return body;
  };
  renderer::SceneData scene;
  scene.terrain.extent = 512.0f;
  scene.mesh_info.resize(3);  // the first a mesh with no water
  scene.mesh_info[1].water.emplace();
  scene.mesh_info[1].water->body = disc(-300.0, 30.0);
  // Given an outline, which a channel's has not, so that reading it would show.
  scene.mesh_info[2].water.emplace();
  scene.mesh_info[2].water->body = disc(300.0, 20.0);
  scene.mesh_info[2].water->channel = true;
  const scene_gen::GroundProvider ground(&k_valley_ops, nullptr);
  GroundMap map;
  std::string error;
  REQUIRE_MESSAGE(scene_ground_map(scene, ground, 400.0f, map, &error), error);
  CHECK(map.side == 513u);
  CHECK(ground_reference(map, 0.0, -300.0, 0.0f) == 30.0);
  CHECK(ground_reference(map, 0.0, 300.0, 0.0f) == 0.0);
  CHECK(ground_reference(map, 0.0, 0.0, 0.0f) == 0.0);
  // With no terrain to lay it on there is no map, and a sentence.
  scene.terrain.extent = 0.0f;
  CHECK_FALSE(scene_ground_map(scene, ground, 400.0f, map, &error));
  CHECK(map.side == 0u);
}

// At an albedo of 1 a froxel sends out what its extinction took from the beam, and no more
// (volumetrics.md, "Water fog", "The light"). The shader's own is held to this function by
// fog_gpu_tests.cpp.
TEST_CASE("volumetrics: a droplet sends out the light it met and no more, however it is shared") {
  constexpr f64 k_turn = 6.283185307179586;  // 2 pi, in double
  constexpr u32 k_steps = 40000;
  for (const f32 g : {-0.5f, 0.0f, 0.75f, 0.86f, 0.95f}) {
    for (const f32 spread : {0.0f, k_dust_multiple, 1.0f}) {
      f64 sum = 0.0;
      for (u32 i = 0; i < k_steps; ++i) {
        const f64 mu = -1.0 + 2.0 * (i + 0.5) / k_steps;
        sum += static_cast<f64>(fog_phase(static_cast<f32>(mu), g, spread));
      }
      sum *= k_turn * 2.0 / k_steps;
      CHECK_MESSAGE(std::fabs(sum - 1.0) < 1.0e-3, "g " << g << " spread " << spread << ": "
                                                        << sum);
    }
  }
  // Forward is still where most of it goes, and nowhere is it dark.
  CHECK(fog_phase(1.0f, 0.86f, k_dust_multiple) > 100.0f * fog_phase(0.0f, 0.86f, k_dust_multiple));
  CHECK(fog_phase(-1.0f, 0.86f, k_dust_multiple) >= k_dust_multiple / 12.6f);
}

// What a scene with no fog compiles and draws (volumetrics.md, "Water fog"): with every block of
// `#ifdef MEDIUM_FOG` taken out, medium.slang's text says nothing of a fog, so medium_fog.slang's
// macro is the only way to any of it. It reads the text for the word: a changed line without it, an
// `#else` or an included file that moved is not seen here, and only the default module's own bytes,
// compiled at two commits and compared, would show one.
TEST_CASE("volumetrics: the medium's shader holds no fog outside the fog's own blocks") {
  const std::string path =
      test::data_path(ENGINE_SOURCE_DIR "/systems/volumetrics/shaders/medium.slang",
                      "systems/volumetrics/shaders/medium.slang");
  if (!test::path_exists(path)) {
    MESSAGE("not in this bundle: " << path);
    return;
  }
  std::ifstream file(path);
  REQUIRE(file.good());
  u32 blocks = 0;
  u32 depth = 0;  // inside a fog block, 1 and one more for each condition nested in it
  bool other = false;  // past the block's own #else
  bool pad = false;
  u32 number = 0;
  std::string line;
  while (std::getline(file, line)) {
    ++number;
    const usize first = line.find_first_not_of(" \t");
    const std::string text = first == std::string::npos ? std::string() : line.substr(first);
    if (depth == 0 && text.rfind("#ifdef MEDIUM_FOG", 0) == 0) {
      ++blocks;
      depth = 1;
      other = false;
      continue;
    }
    if (depth != 0) {
      if (text.rfind("#if", 0) == 0) ++depth;
      if (text.rfind("#endif", 0) == 0 && --depth == 0) continue;
      if (depth == 1 && text.rfind("#else", 0) == 0) {
        other = true;
        continue;
      }
      if (!other) continue;
    }
    pad = pad || text.rfind("uint pad[10];", 0) == 0;
    for (const char* word : {"fog", "Fog", "FOG"})
      CHECK_MESSAGE(line.find(word) == std::string::npos, "line " << number << ": " << line);
  }
  CHECK(depth == 0u);
  CHECK(blocks >= 5u);  // the frame's block, the functions, the dust, the fog, the tail
  CHECK(pad);           // the frame's block, as it was
}

TEST_CASE("volumetrics: the fog's noise keeps its mean and repeats, and the wind carries it") {
  const u32 cells = fog_noise_cells(300.0f);
  CHECK(cells == 218u);
  f64 sum = 0.0;
  f32 least = 9.0f;
  f32 most = -9.0f;
  constexpr u32 k_side = 160;
  for (u32 j = 0; j < k_side; ++j) {
    for (u32 i = 0; i < k_side; ++i) {
      const f32 n = fog_factor(0.37f * static_cast<f32>(i), 0.4f, 0.41f * static_cast<f32>(j), 0.8f,
                               cells, 3u);
      sum += static_cast<f64>(n);
      least = std::min(least, n);
      most = std::max(most, n);
    }
  }
  CHECK(sum / (k_side * k_side) == doctest::Approx(1.0).epsilon(0.03));
  CHECK(least >= 0.2f - 1.0e-5f);
  CHECK(most <= 1.8f + 1.0e-5f);
  CHECK(most - least > 0.5f);
  CHECK(fog_factor(3.25f, 1.5f, 7.75f, 0.8f, cells, 3u) ==
        fog_factor(3.25f + 218.0f, 1.5f, 7.75f + 218.0f, 0.8f, cells, 3u));
  CHECK(fog_factor(3.25f, 1.5f, 7.75f, 0.0f, cells, 3u) == 1.0f);

  // No wind and no record: still.
  FogDrift drift;
  drift.build(gfx::WindDesc{}, nullptr);
  CHECK(drift.offset_m(5.0e5) == Vec2{});

  // A steady wind towards +x: its speed times the time, reduced to the period.
  gfx::WindDesc steady;
  steady.kind = gfx::WindKind::fixed;
  steady.speed_m_s = 2.0;
  drift.build(steady, nullptr);
  CHECK(drift.offset_m(1000.0).x == doctest::Approx(2000.0).epsilon(1.0e-4));
  CHECK(drift.offset_m(1000.0).y == 0.0f);
  CHECK(drift.offset_m(40000.0).x == doctest::Approx(80000.0 - 65536.0).epsilon(1.0e-4));

  // A day that rises from 1 to 3 m/s at noon and falls again: 2 m/s in the mean, and at noon three
  // metres a second.
  gfx::WindDesc day;
  day.kind = gfx::WindKind::track;
  day.period_h = 24.0;
  day.track.push_back(gfx::WindKey{0.0, 1.0, 0.0});
  day.track.push_back(gfx::WindKey{12.0, 3.0, 0.0});
  drift.build(day, nullptr);
  const f64 whole_day = 2.0 * 86400.0 - 2.0 * 65536.0;
  CHECK(drift.offset_m(86400.0).x == doctest::Approx(whole_day).epsilon(1.0e-3));
  const f64 noon = 12.0 * 3600.0;
  const f64 minute = static_cast<f64>(drift.offset_m(noon + 30.0).x) -
                     static_cast<f64>(drift.offset_m(noon - 30.0).x);
  CHECK(minute == doctest::Approx(180.0).epsilon(0.02));
}

TEST_CASE("volumetrics: the fog's block is placed in the eye's frame, and absent it is zeros") {
  const GroundMap map = valley_map(400.0f);
  MediumDesc desc;
  desc.fog = true;
  desc.fog_pool = 1.0f;
  desc.fog_noise = 0.5f;
  const WorldPos eye{50.0, 130.0, -20.0};
  const MediumFog f = medium_fog(desc, map, 4096u, eye, Vec2{10.0f, 0.0f});
  CHECK(f.fog.x == fog_extinction_per_m(desc.fog_water_g_m3, desc.fog_droplet_um));
  CHECK(f.fog.w == 1.0f);
  CHECK(f.map.x == -562.0f);
  CHECK(f.map.y == -492.0f);
  CHECK(f.map.z == 0.5f);
  CHECK(f.map.w == -130.0f);
  CHECK(f.ids[0] == 513u);
  CHECK(f.ground == 4096u);
  CHECK(f.dust.x == 0.0f);  // the dust did not ask
  CHECK(f.noise.x == doctest::Approx(40.0 * 218.0 / 65536.0));
  desc.dust_follows = true;
  CHECK(medium_fog(desc, map, 4096u, eye, Vec2{}).dust.x == 1.0f);
  // With no terrain there is no ground to follow, and the reference is the world's y = 0.
  const MediumFog flat = medium_fog(desc, GroundMap{}, 0u, eye, Vec2{});
  CHECK(flat.dust.x == 0.0f);
  CHECK(flat.ids[0] == 0u);
  CHECK(flat.map.w == -130.0f);

  // Without a fog the frame's block holds what it held: two words of padding, zero, where the
  // address now is, and the size it had (tests/size_table.cpp).
  const MediumParams p{};
  CHECK(offsetof(MediumParams, fog) == 472u);
  CHECK(p.fog == 0u);
}

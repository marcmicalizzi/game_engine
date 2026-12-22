// Cat's paws on small water (W338 stage 2; docs/subsystems/water.md, "Ripples under a light wind";
// the grounding, docs/experiments/small-water-under-wind.md, "Stage 2 as written"). The gust field
// has mean 0 and variance 1 at every point, its cells are 8 m down the wind and 4 m across it, and
// it is carried down the wind at the body's speed and wraps with the water's clock. The wind at a
// pixel is the body's times 1 + I g; under the onset nothing is drawn there. The scene's reader
// and the wind's redraw carry the switch (`renderer.water.gusts`, beside `renderer.water.ripples`)
// into the table, the material's bit and its gust word. With `renderer.water.gusts_follow` (W382) a
// wind that turns leads the pattern and moves no paw by more than its own travel. On a GPU, the
// resolve's reading of the ripples' bit and of the word, held to the double mirror by a compute
// probe. Every case that needs the switches sets them itself, so none depends on a default.
#include <core/math/math.h>
#include <domain/gfx/commands.h>
#include <domain/gfx/device.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/resources.h>
#include <domain/gfx/visibility_resolve.h>
#include <domain/gfx/water_gust.h>
#include <domain/gfx/water_spectrum.h>
#include <domain/gfx/water_swash.h>
#include <domain/gfx/wind.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_wind.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>
#if __has_include(<shaders/gust_probe.spv.h>)
#include <shaders/gust_probe.spv.h>
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>
#include <water_reference.h>  // domain/gfx/tests

using namespace engine;
using namespace engine::renderer;

namespace {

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

// A body's word at a wind and an intensity, its cells the wind's own.
u32 word_of(f64 wind_m_s, f64 intensity) {
  return gfx::water_gust_word(wind_m_s, intensity, gfx::water_gust_cells(wind_m_s));
}

// The paws with the wind along +x and seed 5, every wave resolved.
water_ref::Gust paws(u32 word, f64 x, f64 z, f64 t, f64 footprint = 0.0) {
  return water_ref::gust_at(word, 1.0, 0.0, 5u, x, z, t, footprint);
}

// Points two cells apart both ways share no corner, so a statistic over them is one over
// independent draws: 64 along by 400 across.
constexpr u32 k_along = 64;
constexpr u32 k_across = 400;
constexpr f64 k_draws = static_cast<f64>(k_along) * static_cast<f64>(k_across);

// The mean over those draws of the field at (x, z) times itself at (x + dx, z + dz), in metres,
// for a body whose pattern has 128 cells (1 m/s), so the 64 draws along go round it once.
f64 field_product(f64 x, f64 z, f64 dx, f64 dz) {
  const u32 word = word_of(1.0, 0.3);
  f64 sum = 0.0;
  for (u32 i = 0; i < k_along; ++i)
    for (u32 j = 0; j < k_across; ++j) {
      const f64 px = x + 16.0 * static_cast<f64>(i);
      const f64 pz = z + 8.0 * static_cast<f64>(j);
      sum += paws(word, px, pz, 0.0).field * paws(word, px + dx, pz + dz, 0.0).field;
    }
  return sum / k_draws;
}

// A pool under its own light wind and nothing else (ripple_tests.cpp's).
bool write_pool_scene(const std::string& path, f64 wind_m_s) {
  std::ofstream out(path, std::ios::binary);
  out << R"({
  "format": "engine.scene.v1",
  "name": "gust-test",
  "terrain": {"size": 65, "extent": 32, "seed": 4, "dune_height": 0.6, "dune_wavelength": 12},
  "water": [{"name": "pool", "level_m": 0.2,
    "shape": {"circle": {"center": [3, 0, -6], "radius_m": 4}}, "wind_follow": false,
    "wind_m_s": )"
      << wind_m_s << R"(}]
}
)";
  return static_cast<bool>(out);
}

}  // namespace

// **The word** (water_gust.h): 1 m/s is 128 steps and 128 cells of 8 m a clock period, and the top
// of the intensity's range 63 steps. Every wind comes back within half a step, 1/256 m/s, every
// intensity in range within half of 0.4 / 63, and the pattern's speed is the wind's within half a
// cell a period, 4 m in 1024 s. Out of range each is held.
TEST_CASE("water gusts: the gust word holds the wind the intensity and the cells") {
  CHECK(gfx::water_gust_cells(1.0) == 128u);
  CHECK(gfx::water_gust_word(1.0, 0.5, 128u) == 67625088u);  // 128 + 63 * 2^13 + 128 * 2^19
  CHECK(gfx::water_gust_word(0.0, 0.1, 1u) == (1u << 19));
  for (const f64 wind : {0.3, 0.5, 0.7, 1.0, 2.3, 4.0, 17.0}) {
    for (const f64 intensity : {0.1, 0.145, 0.21, 0.434, 0.5}) {
      const u32 cells = gfx::water_gust_cells(wind);
      const gfx::WaterGustNumbers n =
          gfx::water_gust_numbers(gfx::water_gust_word(wind, intensity, cells));
      CHECK(std::fabs(n.wind_m_s - wind) <= 1.0 / 256.0 + 1e-12);
      CHECK(std::fabs(n.intensity - intensity) <= 0.2 / 63.0 + 1e-12);
      CHECK(n.cells == cells);
      const f64 speed = static_cast<f64>(cells) * gfx::k_water_gust_along_m / gfx::k_water_period_s;
      CHECK(std::fabs(speed - wind) <= 4.0 / 1024.0 + 1e-12);
    }
  }
  const gfx::WaterGustNumbers held =
      gfx::water_gust_numbers(gfx::water_gust_word(500.0, 3.0, gfx::water_gust_cells(500.0)));
  CHECK(held.wind_m_s == 8191.0 / 128.0);
  CHECK(held.intensity == doctest::Approx(0.5));
  CHECK(held.cells == 8191u);
  CHECK(gfx::water_gust_cells(0.0) == 1u);
}

// **Who may have the paws** (`set_water_gusts`): a water material with a table drawn with the
// ripples, not a channel's and not a live body's. A refusal changes no byte; an accepted one the
// bit and the four bytes of `uv_offset.z`, at the place the wind's redraw writes them.
TEST_CASE("water gusts: only a table with the ripples takes the gust word") {
  gfx::WaterShading shading;
  shading.seed = 3;
  const u32 word = word_of(1.0, 0.3);
  const auto with = [&](u32 flags) {
    gfx::ResolveMaterial m;
    gfx::set_water_material(m, shading);
    m.flags |= flags;
    return m;
  };
  constexpr u32 table = gfx::k_material_water_spectrum;
  constexpr u32 ripples = gfx::k_material_water_spectrum | gfx::k_material_water_capillary;
  const u32 refused[] = {0u, table, gfx::k_material_water_capillary,
                         ripples | gfx::k_material_water_channel,
                         ripples | gfx::k_material_water_live};
  for (const u32 flags : refused) {
    gfx::ResolveMaterial m = with(flags);
    const gfx::ResolveMaterial before = m;
    CHECK_FALSE(gfx::set_water_gusts(m, word));
    CHECK(std::memcmp(&m, &before, sizeof(m)) == 0);
  }
  gfx::ResolveMaterial m = with(ripples);
  gfx::ResolveMaterial want = m;
  CHECK(gfx::set_water_gusts(m, word));
  want.flags |= gfx::k_material_water_gusts;
  std::memcpy(reinterpret_cast<unsigned char*>(&want) + gfx::k_water_gust_word_offset, &word,
              sizeof(word));
  CHECK(std::memcmp(&m, &want, sizeof(m)) == 0);
  // And the mirror reads it back from there; without the bit there are no paws.
  const water_ref::Gust read = water_ref::gust_of(m, 3.0, 2.0, 7.0, 0.0);
  const water_ref::Gust made = water_ref::gust_at(word, 1.0, 0.0, 3u, 3.0, 2.0, 7.0, 0.0);
  CHECK(read.on);
  CHECK(read.field == made.field);
  CHECK(read.share == made.share);
  CHECK_FALSE(water_ref::gust_of(with(ripples), 3.0, 2.0, 7.0, 0.0).on);
  // A word with no cells is refused, since the field divides by them; one cell is enough.
  gfx::ResolveMaterial empty = with(ripples);
  const gfx::ResolveMaterial empty_before = empty;
  CHECK_FALSE(gfx::set_water_gusts(empty, 0u));
  CHECK_FALSE(gfx::set_water_gusts(empty, (1u << gfx::k_water_gust_cells_shift) - 1u));
  CHECK(std::memcmp(&empty, &empty_before, sizeof(empty)) == 0);
  CHECK(gfx::set_water_gusts(empty, 1u << gfx::k_water_gust_cells_shift));
}

// **The other classes' setters leave a water material alone** (visibility_resolve.h, `uv_offset`'s
// comment): each writes words that are the water's own, among them the slot of the chop or the gust
// word, so on a water material, with the paws or without, each changes no byte. On a plain
// material each still writes.
TEST_CASE("water gusts: no other class's setter writes a water material's words") {
  gfx::WaterShading shading;
  shading.seed = 3;
  gfx::ResolveMaterial calm;
  gfx::set_water_material(calm, shading);
  gfx::ResolveMaterial gusty = calm;
  gusty.flags |= gfx::k_material_water_spectrum | gfx::k_material_water_capillary;
  REQUIRE(gfx::set_water_gusts(gusty, word_of(1.0, 0.3)));
  gfx::TerrainLayerFields fields;
  fields.relief_m = 0.02f;
  fields.response = gfx::TerrainResponse::Snow;
  using Setter = void (*)(gfx::ResolveMaterial&, const gfx::TerrainLayerFields&);
  const Setter setters[] = {
      [](gfx::ResolveMaterial& m, const gfx::TerrainLayerFields&) {
        gfx::set_alpha_mask(m, 0.25f, 0.75f);
      },
      [](gfx::ResolveMaterial& m, const gfx::TerrainLayerFields&) {  // the identity, which zeroes
        gfx::set_uv_transform(m, Vec2{0.0f, 0.0f}, 0.0f, Vec2{1.0f, 1.0f});
      },
      [](gfx::ResolveMaterial& m, const gfx::TerrainLayerFields&) {
        gfx::set_uv_transform(m, Vec2{0.5f, 0.25f}, 0.3f, Vec2{2.0f, 2.0f});
      },
      [](gfx::ResolveMaterial& m, const gfx::TerrainLayerFields&) {
        gfx::set_terrain_root(m, 77u);
      },
      [](gfx::ResolveMaterial& m, const gfx::TerrainLayerFields& f) {
        gfx::set_terrain_layer(m, f);
      }};
  for (const Setter set : setters) {
    for (const gfx::ResolveMaterial& before : {calm, gusty}) {
      gfx::ResolveMaterial m = before;
      set(m, fields);
      CHECK(std::memcmp(&m, &before, sizeof(m)) == 0);
    }
    gfx::ResolveMaterial plain;
    plain.uv_offset = Vec4{0.1f, 0.2f, 0.3f, 0.4f};
    const gfx::ResolveMaterial plain_before = plain;
    set(plain, fields);
    CHECK(std::memcmp(&plain, &plain_before, sizeof(plain)) != 0);
  }
}

// **One slot, two meanings, held apart by the bit** (`water_of` and `water_normal_of`, mirrored by
// `params_of` and `normal_of`): the word of a body whose float is large (20 m/s, 2,560 cells), a
// denormal (0.1 m/s, 13 cells) and a signaling NaN (31.9 m/s, 4,083 cells). Each comes back as it
// was packed, gives no chop, and draws, to the bit, what the same word draws with no material in
// sight. Without the gusts' bit the slot is not looked at by a body with a table: the word's bits
// there draw what 0 does. And a leak would show: the four sines at the large float are not those
// at no chop.
TEST_CASE("water gusts: the gust word is never a chop and the chop never a gust word") {
  gfx::WaterShading shading;
  shading.seed = 3;
  shading.chop = 0.0f;
  gfx::WaterWave waves[gfx::k_water_waves];
  gfx::water_spectrum(1.0, 50.0, shading.direction, shading.seed, waves, true, true);
  gfx::ResolveMaterial calm;
  gfx::set_water_material(calm, shading);
  gfx::ResolveMaterial entries[gfx::k_water_wave_entries];
  gfx::ResolveMaterial rippled = calm;
  gfx::set_water_spectrum(rippled, entries, waves, true);
  const auto slot_bits = [](const gfx::ResolveMaterial& m) {
    u32 bits = 0;
    std::memcpy(&bits, reinterpret_cast<const unsigned char*>(&m) + gfx::k_water_gust_word_offset,
                sizeof(bits));
    return bits;
  };
  const u32 words[] = {gfx::water_gust_word(20.0, 0.3, gfx::water_gust_cells(20.0)),
                       gfx::water_gust_word(0.1, 0.3, gfx::water_gust_cells(0.1)),
                       gfx::water_gust_word(31.9, 0.3, gfx::water_gust_cells(31.9))};
  // The three kinds of float, by the exponent's bits and the quiet bit.
  CHECK((words[0] & 0x7f800000u) > (150u << 23));
  CHECK((words[0] & 0x7f800000u) != 0x7f800000u);
  CHECK((words[1] & 0x7f800000u) == 0u);
  CHECK((words[1] & 0x007fffffu) != 0u);
  CHECK((words[2] & 0x7f800000u) == 0x7f800000u);
  CHECK((words[2] & 0x00400000u) == 0u);
  CHECK((words[2] & 0x003fffffu) != 0u);
  const f64 places[][3] = {{0.4, 1.9, 0.0}, {3.0, -7.1, 8.3}, {-11.7, 2.6, 61.3}};
  const auto same = [](const auto& a, const auto& b) {
    return a.x == b.x && a.y == b.y && a.z == b.z;
  };
  for (const u32 word : words) {
    gfx::ResolveMaterial gusty = rippled;
    REQUIRE(gfx::set_water_gusts(gusty, word));
    const gfx::ResolveMaterial copied = gusty;  // a table holds copies
    CHECK(slot_bits(copied) == word);
    CHECK(water_ref::params_of(copied).chop == 0.0);
    gfx::ResolveMaterial unasked = rippled;  // the word's bits in the slot, and no bit to say so
    std::memcpy(reinterpret_cast<unsigned char*>(&unasked) + gfx::k_water_gust_word_offset, &word,
                sizeof(word));
    for (const auto& at : places) {
      f64 dropped = 0.0;
      f64 want_dropped = 0.0;
      const auto got =
          water_ref::normal_of(copied, waves, at[0], at[1], at[2], 0.005, 1.0, dropped);
      const water_ref::Gust gust =
          water_ref::gust_at(word, static_cast<f64>(shading.direction.x),
                             static_cast<f64>(shading.direction.y), 3u, at[0], at[1], at[2], 0.005);
      const auto want = water_ref::normal_spectrum(waves, at[0], at[1], at[2], 0.005, 1.0,
                                                   &want_dropped, true, gust);
      CHECK(same(got, want));
      CHECK(dropped == want_dropped);
      const auto bits =
          water_ref::normal_of(unasked, waves, at[0], at[1], at[2], 0.005, 1.0, dropped);
      const auto zero =
          water_ref::normal_of(rippled, waves, at[0], at[1], at[2], 0.005, 1.0, want_dropped);
      CHECK(same(bits, zero));
      CHECK(dropped == want_dropped);
    }
    // The first meaning's setter starts the entry again: no bit is left behind.
    gfx::set_water_material(gusty, shading);
    CHECK(gusty.flags == gfx::k_material_water);
    CHECK(slot_bits(gusty) == 0u);
  }
  gfx::ResolveMaterial leaked = calm;
  std::memcpy(reinterpret_cast<unsigned char*>(&leaked) + gfx::k_water_gust_word_offset, &words[0],
              sizeof(words[0]));
  u32 differ = 0;
  for (const auto& at : places) {
    f64 dropped = 0.0;
    const auto none = water_ref::normal_of(calm, waves, at[0], at[1], at[2], 0.005, 1.0, dropped);
    const auto leak = water_ref::normal_of(leaked, waves, at[0], at[1], at[2], 0.005, 1.0, dropped);
    if (!same(none, leak)) ++differ;
  }
  CHECK(differ > 0u);
}

// **Mean 0 and variance 1 at every point** (water_waves.slang, `water_gust_field`): over 25,600
// independent draws at a corner, a cell's middle (the second lattice's corner) and two places
// between. The mean's deviation is 1/160 and the variance's at most sqrt(2 / 25600) (a sum of
// uniforms is flatter than a normal, so its fourth moment is under 3); each is held to five of its
// own. One lattice's plain value noise is a quarter of its corner's at a cell's middle: a lattice
// of paws.
TEST_CASE("water gusts: the field's variance is one at every point of its cells") {
  const u32 word = word_of(1.0, 0.3);
  const f64 places[][2] = {{0.0, 0.0}, {4.0, 2.0}, {2.0, 2.0}, {4.0, 0.0}};
  for (const auto& at : places) {
    f64 sum = 0.0;
    for (u32 i = 0; i < k_along; ++i)
      for (u32 j = 0; j < k_across; ++j)
        sum += paws(word, at[0] + 16.0 * static_cast<f64>(i), at[1] + 8.0 * static_cast<f64>(j),
                    0.0)
                   .field;
    const f64 mean = sum / k_draws;
    const f64 variance = field_product(at[0], at[1], 0.0, 0.0);
    INFO("at " << at[0] << ", " << at[1] << " m: mean " << mean << ", variance " << variance);
    CHECK(std::fabs(mean) < 5.0 / std::sqrt(k_draws));
    CHECK(std::fabs(variance - 1.0) < 5.0 * std::sqrt(2.0 / k_draws));
  }
  f64 plain = 0.0;
  for (u32 i = 0; i < k_along; ++i)
    for (u32 j = 0; j < k_across; ++j) {
      f64 power = 0.0;
      const f64 g = water_ref::gust_lattice(2.0 * static_cast<f64>(i) + 0.5,
                                            2.0 * static_cast<f64>(j) + 0.5, 128.0, 9u, power);
      CHECK(power == 0.25);
      plain += 3.0 * g * g;
    }
  plain /= k_draws;
  MESSAGE("one lattice's plain variance at a cell's middle: " << plain);
  CHECK(std::fabs(plain - 0.25) < 0.25 * 5.0 * std::sqrt(2.0 / k_draws));
}

// **A paw may stand anywhere**: how often the field passes 2, which is what lifts a mean of 0.3 m/s
// at I 0.5 to the onset. At a corner of either lattice the field is a uniform draw and a mean of
// four others over sqrt(1.25 / 3), past 2 where they sum to over 1.291: half the mean excess of the
// four's mean over 0.291, 0.01184. Midway along a cell's side it is the mean of two and the mean of
// two, past 2 where the four sum to over 2.309: (4 - 2.309)^4 / 384 = 0.02127. Each count over the
// 25,600 draws is held to five of its deviations. With one lattice a corner's field is never past
// sqrt(3), so its count is 0: glass on a grid of 8 m by 4 m that no gust of such a day touches.
TEST_CASE("water gusts: a paw reaches a lattice's corner as it does the water between") {
  const u32 word = word_of(1.0, 0.3);
  const auto past_two = [&](f64 x, f64 z) {
    u32 count = 0;
    for (u32 i = 0; i < k_along; ++i)
      for (u32 j = 0; j < k_across; ++j)
        if (paws(word, x + 16.0 * static_cast<f64>(i), z + 8.0 * static_cast<f64>(j), 0.0).field >
            2.0)
          ++count;
    return static_cast<f64>(count);
  };
  const f64 at[][3] = {{0.0, 0.0, 0.01184}, {4.0, 2.0, 0.01184}, {4.0, 0.0, 0.02127},
                       {0.0, 2.0, 0.02127}};
  for (const auto& p : at) {
    const f64 want = p[2] * k_draws;
    const f64 got = past_two(p[0], p[1]);
    MESSAGE("at " << p[0] << ", " << p[1] << " m: past 2 in " << got << " of " << k_draws
                  << " draws, " << want << " expected");
    CHECK(std::fabs(got - want) < 5.0 * std::sqrt(want));
  }
}

// **Twice as long as it is wide**: from a corner of the first lattice the correlation is
// 0.75 / sqrt(1.25) = 0.671 half a cell off (half the corner's own value, and half of the second
// lattice's four), 0.1 a whole cell off (two of the second's four) and 0 at two. Down the wind half
// a cell is 4 m, across it 2 m. The mean of a product's deviation is at most sqrt(3 / 25600); five
// of them are 0.054. **Its integral scale** along the wind, by Simpson's rule over quarter cells,
// is 0.637 of a cell from there, 5.1 m, which is Kaimal's length (5.67 z) at 0.9 m: the reason for
// the 8 m. Turning the wind a quarter turns the pattern with it.
TEST_CASE("water gusts: a paw is 8 m down the wind and 4 m across it") {
  const f64 five = 5.0 * std::sqrt(3.0 / k_draws);
  const f64 half = 0.75 / std::sqrt(1.25);
  CHECK(std::fabs(field_product(0.0, 0.0, 4.0, 0.0) - half) < five);
  CHECK(std::fabs(field_product(0.0, 0.0, 0.0, 2.0) - half) < five);
  CHECK(std::fabs(field_product(0.0, 0.0, 8.0, 0.0) - 0.1) < five);
  CHECK(std::fabs(field_product(0.0, 0.0, 0.0, 4.0) - 0.1) < five);
  CHECK(std::fabs(field_product(0.0, 0.0, 16.0, 0.0)) < five);
  CHECK(std::fabs(field_product(0.0, 0.0, 0.0, 8.0)) < five);
  f64 scale_m = 0.0;
  for (u32 i = 0; i <= 6; ++i) {
    const f64 weight = i == 0 || i == 6 ? 1.0 : (i % 2 == 1 ? 4.0 : 2.0);
    scale_m += weight * (2.0 / 3.0) * field_product(0.0, 0.0, 2.0 * static_cast<f64>(i), 0.0);
  }
  MESSAGE("the field's integral scale down the wind: " << scale_m << " m");
  CHECK(std::fabs(scale_m - 0.637 * 8.0) < 12.0 * five);  // the seven weights sum to 12 m
  const u32 word = word_of(1.0, 0.3);
  for (const f64 a : {1.0, 3.5, 21.0})
    for (const f64 b : {0.5, 2.25, 9.0})
      CHECK(water_ref::gust_at(word, 0.0, 1.0, 5u, -b, a, 0.0, 0.0).field ==
            paws(word, a, b, 0.0).field);
}

// **Carried down the wind at its speed.** Over one whole turn of the pattern (1,024 m at 1 m/s,
// sampled every half metre) the correlation of the water now with the water 4 s on is greatest at
// the 4 m the wind went: a shift of one periodic row against itself is at most the row's own power,
// which only the true shift reaches. At a wind that is no whole cell the pattern's speed is the
// word's cells, and following it finds the same field.
TEST_CASE("water gusts: the paws move down the wind by its speed times the time") {
  const u32 word = word_of(1.0, 0.3);
  f64 best = -1e9;
  f64 best_lag = 0.0;
  for (i32 lag = -16; lag <= 16; ++lag) {
    const f64 metres = 0.5 * static_cast<f64>(lag);
    f64 sum = 0.0;
    for (u32 i = 0; i < 2048; ++i) {
      const f64 x = 0.5 * static_cast<f64>(i);
      sum += paws(word, x, 1.0, 10.0).field * paws(word, x + metres, 1.0, 14.0).field;
    }
    if (sum > best) {
      best = sum;
      best_lag = metres;
    }
  }
  CHECK(best_lag == 4.0);
  const u32 slow = word_of(0.7, 0.3);
  const f64 speed = static_cast<f64>(gfx::water_gust_numbers(slow).cells) * 8.0 / 1024.0;
  for (const f64 x : {0.3, 5.0, 40.7})
    for (const f64 dt : {0.5, 3.0, 11.0})
      CHECK(paws(slow, x + speed * dt, 2.7, 20.0 + dt).field ==
            doctest::Approx(paws(slow, x, 2.7, 20.0).field).epsilon(1e-9));
}

// **The clock wraps with no jump**: at the period's end the pattern has gone a whole number of
// cells round. A millisecond before it the field is within its steepest slope of the start's, under
// 11 a cell: the two lattices' own, 2 x 2.25 (the smoothstep's slopes half a cell apart sum to at
// most 2.25), times sqrt(3), 7.8; and the division's, at most 2 sqrt(3) / 2 times the 1.56 a cell
// the variance moves by, 2.7.
TEST_CASE("water gusts: the clock wraps with no jump") {
  for (const f64 wind : {0.3, 0.7, 1.0, 4.0}) {
    const u32 word = word_of(wind, 0.4);
    const f64 cells = static_cast<f64>(gfx::water_gust_numbers(word).cells);
    for (const f64 x : {-6.25, 0.5, 3.0}) {
      const water_ref::Gust start = paws(word, x, 1.25, 0.0);
      const water_ref::Gust end = paws(word, x, 1.25, gfx::k_water_period_s);
      const water_ref::Gust before = paws(word, x, 1.25, gfx::k_water_period_s - 1e-3);
      CHECK(std::fabs(end.field - start.field) < 1e-9);
      CHECK(std::fabs(end.share - start.share) < 1e-9);
      CHECK(std::fabs(before.field - start.field) <
            11.0 * cells * 1e-3 / gfx::k_water_period_s + 1e-9);
    }
  }
}

// **Glass where the gust is under the onset**, point for point: at a mean of 0.3 m/s with the
// strongest intensity the ripples are there exactly where the wind now, or a second ago over the
// place, passes 0.6 m/s, in under a tenth of the water. At the weakest intensity no gust of the
// field (at most 2 sqrt(3)) reaches it, 0.3 (1 + 0.1 x 3.47) = 0.40 m/s: the whole table is there
// and the normal is the mirror's, with nothing for the lobe.
TEST_CASE("water gusts: under the onset the water is a mirror and past it there are paws") {
  const u32 strong = word_of(0.3, 0.5);
  const gfx::WaterGustNumbers n = gfx::water_gust_numbers(strong);
  const f64 behind = static_cast<f64>(n.cells) * 8.0 / 1024.0 * gfx::k_water_gust_memory_s;
  u32 paw = 0;
  u32 wrong = 0;
  u32 points = 0;
  for (u32 i = 0; i < 160; ++i)
    for (u32 j = 0; j < 160; ++j) {
      const f64 x = 1.7 * static_cast<f64>(i);
      const f64 z = 0.9 * static_cast<f64>(j);
      const water_ref::Gust g = paws(strong, x, z, 3.0);
      const f64 now = n.wind_m_s * (1.0 + n.intensity * g.field);
      const f64 was = n.wind_m_s * (1.0 + n.intensity * paws(strong, x + behind, z, 3.0).field);
      const f64 most = std::max(now, was);
      ++points;
      if (g.share > 0.0) ++paw;
      if (std::fabs(most - 0.6) < 1e-6) continue;
      if ((g.share > 0.0) != (most > 0.6)) ++wrong;
      if ((g.slope2 > 0.0) != (g.share > 0.0)) ++wrong;
    }
  MESSAGE("paws on " << paw << " of " << points << " points at 0.3 m/s");
  CHECK(wrong == 0u);
  CHECK(paw > 0u);
  CHECK(paw * 10u < points);

  gfx::WaterWave waves[gfx::k_water_waves];
  gfx::water_spectrum(0.3, 8.0, Vec2{1.0f, 0.0f}, 5u, waves, true, true);
  f64 largest = 0.0;
  u32 longer = 0;
  for (const gfx::WaterWave& w : waves) {
    largest = std::max(largest, static_cast<f64>(w.amplitude));
    if (w.amplitude > 0.0f && !(static_cast<f64>(w.k) > gfx::k_water_gust_short_k)) ++longer;
  }
  CHECK(largest > 0.0);  // the short bands are in the table, whole
  CHECK(longer == 0u);   // a longer one has the mean wind's share, 0 here
  const u32 weak = word_of(0.3, 0.1);
  for (const f64 x : {0.4, 3.0, 11.7, 29.0})
    for (const f64 t : {0.0, 8.3}) {
      const water_ref::Gust g = paws(weak, x, 1.9, t);
      CHECK(g.on);
      CHECK(g.share == 0.0);
      f64 dropped = -1.0;
      const auto normal =
          water_ref::normal_spectrum(waves, x, 1.9, t, 0.005, 1.0, &dropped, true, g);
      CHECK(normal.x == 0.0);
      CHECK(normal.y == 1.0);
      CHECK(normal.z == 0.0);
      CHECK(dropped == 0.0);
    }
}

// **A second's memory**: the short waves at a place are the gust's now or e^-1 of what the gust
// raised there a second ago, whichever is more, so a paw's back fades and does not cut off.
TEST_CASE("water gusts: a paw leaves e^-1 of its ripples a second behind it") {
  const u32 word = word_of(0.7, 0.4);
  const gfx::WaterGustNumbers n = gfx::water_gust_numbers(word);
  u32 trail = 0;
  for (u32 i = 0; i < 400; ++i) {
    const f64 x = 0.61 * static_cast<f64>(i);
    const auto share_at = [&](f64 t) {
      return gfx::water_ripple_share(
          std::max(n.wind_m_s * (1.0 + n.intensity * paws(word, x, 1.1, t).field), 0.0));
    };
    const f64 now = share_at(6.0);
    const f64 left = std::exp(-1.0) * share_at(5.0);
    CHECK(paws(word, x, 1.1, 6.0).share == doctest::Approx(std::max(now, left)).epsilon(1e-9));
    if (left > now) ++trail;
  }
  CHECK(trail > 0u);
}

// **Far water keeps the paws' mean**: at a footprint of 4 m and over no cell is resolved, and the
// ripples are the mean over the wind at one deviation either side: at 1 m/s and I 0.5 that is 1.5
// and 0.5 m/s, a share of 1 and of 0, so a mean squared share of 1/2, and Cox and Munk's slope at
// 1.5 m/s halved, (0.003 + 0.00512 x 1.5) / 2 = 0.00534. At 2 m, half a cell across, the paws are
// whole.
TEST_CASE("water gusts: past a cell's width the paws are their mean") {
  const u32 word = word_of(1.0, 0.5);
  for (const f64 x : {0.0, 2.2, 13.0}) {
    const water_ref::Gust at_cell = paws(word, x, 0.7, 2.0, 4.0);
    CHECK(at_cell.share == doctest::Approx(std::sqrt(0.5)).epsilon(1e-9));
    CHECK(at_cell.slope2 == doctest::Approx(0.00534).epsilon(1e-9));
    const water_ref::Gust at_half = paws(word, x, 0.7, 2.0, 2.0);
    const water_ref::Gust whole = paws(word, x, 0.7, 2.0, 0.0);
    CHECK(at_half.share == whole.share);
    CHECK(at_half.slope2 == whole.slope2);
  }
}

// **The table**: at 0.9 m/s over 50 m the bands shorter than 5 cm are the amplitudes the table has
// without the onset, to the bit, since the onset is each pixel's, and the longer ones the ripples'
// table's. Without the ripples the gusts change no byte. On the wind's own grid the same table
// comes back, to the bit, for a light wind and a fresh one.
TEST_CASE("water gusts: the short bands are whole in the table and the long ones the mean's") {
  const Vec2 to{1.0f, 0.0f};
  gfx::WaterWave off[gfx::k_water_waves];
  gfx::WaterWave off_gusts[gfx::k_water_waves];
  gfx::WaterWave ripples[gfx::k_water_waves];
  gfx::WaterWave gusts[gfx::k_water_waves];
  gfx::water_spectrum(0.9, 50.0, to, 7u, off);
  gfx::water_spectrum(0.9, 50.0, to, 7u, off_gusts, false, true);
  gfx::water_spectrum(0.9, 50.0, to, 7u, ripples, true);
  gfx::water_spectrum(0.9, 50.0, to, 7u, gusts, true, true);
  CHECK(std::memcmp(off, off_gusts, sizeof(off)) == 0);
  u32 short_bands = 0;
  u32 long_bands = 0;
  for (u32 i = 0; i < gfx::k_water_waves; ++i) {
    CHECK(gusts[i].k == ripples[i].k);
    CHECK(gusts[i].cycles == ripples[i].cycles);
    const bool is_short = static_cast<f64>(gusts[i].k) > gfx::k_water_gust_short_k;
    CHECK(gusts[i].amplitude == (is_short ? off[i].amplitude : ripples[i].amplitude));
    if (is_short && gusts[i].amplitude > ripples[i].amplitude) ++short_bands;
    if (!is_short && gusts[i].amplitude > 0.0f) ++long_bands;
  }
  CHECK(short_bands > 0u);
  CHECK(long_bands > 0u);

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
    gfx::water_spectrum_on_grid(s, range.grid, 11u, grid, c[1]);
    gfx::WaterWave own[gfx::k_water_waves];
    const Vec2 wind_to = gfx::wind_unit(c[2]);
    gfx::water_spectrum(c[0], c[1], wind_to, 11u, own, true, true);
    CHECK(std::memcmp(grid, own, sizeof(grid)) == 0);
  }
}

// **What no band shows goes to the lobe**: at 17 m/s over 60 km every gust is past the ramp, so the
// drawn normal is the ripples' own, and the slope variance given to the lobe is more than theirs by
// Cox and Munk's at the gust less what the sixteen bands hold, resolved or not. The field is at
// most 2 sqrt(3), so the least gust is 11.1 m/s and its slope 0.060, over twice what a tail like
// the spectrum's holds to four times its peak's frequency (about three times its level, 0.026).
TEST_CASE("water gusts: a fresh wind draws the ripples' normal and widens its lobe") {
  gfx::WaterWave waves[gfx::k_water_waves];
  gfx::water_spectrum(17.0, 60000.0, Vec2{1.0f, 0.0f}, 5u, waves, true, true);
  f64 held = 0.0;
  for (const gfx::WaterWave& w : waves) {
    const f64 slope = static_cast<f64>(w.amplitude) * static_cast<f64>(w.k);
    held += 0.5 * slope * slope;
  }
  const u32 word = word_of(17.0, 0.1);
  MESSAGE("the sixteen bands hold a slope variance of " << held);
  for (const f64 x : {0.4, 7.0, 19.3}) {
    const water_ref::Gust g = paws(word, x, 2.6, 5.0);
    CHECK(g.share == 1.0);
    f64 plain_dropped = 0.0;
    f64 dropped = 0.0;
    const auto plain =
        water_ref::normal_spectrum(waves, x, 2.6, 5.0, 0.01, 1.0, &plain_dropped, true);
    const auto gusty =
        water_ref::normal_spectrum(waves, x, 2.6, 5.0, 0.01, 1.0, &dropped, true, g);
    CHECK(gusty.x == plain.x);
    CHECK(gusty.y == plain.y);
    CHECK(gusty.z == plain.z);
    CHECK(dropped > plain_dropped);
    CHECK(dropped - plain_dropped ==
          doctest::Approx(std::max(g.slope2 - held, 0.0)).epsilon(1e-6));
  }
}

// ---- the paws led by the wind now (W382; water_gust.h, `WaterGustLead`) -------------------------

namespace {

gfx::WindLive live_wind(f64 mean_m_s, f64 to_deg) {
  gfx::WindLive live;
  live.set = true;
  live.mean_m_s = mean_m_s;
  live.to_deg = to_deg;
  return live;
}

// A water material whose table was drawn with the ripples, which may have the paws.
gfx::ResolveMaterial rippled_material(Vec2 axis, u32 seed) {
  gfx::WaterShading shading;
  shading.direction = axis;
  shading.seed = seed;
  gfx::ResolveMaterial m;
  gfx::set_water_material(m, shading);
  m.flags |= gfx::k_material_water_spectrum | gfx::k_material_water_capillary;
  return m;
}

// A body whose paws follow the wind, as the GPU scene keeps it, over the material table its redraws
// land in: the water material first and its table `k_water_waves_after_material` after it.
struct LedBody {
  std::vector<WaterWindBody> body;
  std::vector<gfx::ResolveMaterial> table;
  Vector<WaterWindUpload> uploads;
  u32 leads = 0;  // the copies of the lead the last frame made

  LedBody(f64 wind_m_s, Vec2 axis)
      : body(1), table(gfx::k_water_waves_after_material + gfx::k_water_wave_entries) {
    WaterWindBody& b = body[0];
    b.fetch_m = 50.0;
    b.seed = 5;
    b.direction = axis;
    b.load_wind_m_s = wind_m_s;
    b.ripples = true;
    b.gusts = true;
    b.gust_intensity = 0.3;
    gfx::WindDesc own;
    own.kind = gfx::WindKind::fixed;
    own.speed_m_s = wind_m_s;
    b.grid = gfx::water_wind_range(own, b.fetch_m, true).grid;
    gfx::water_spectrum(wind_m_s, b.fetch_m, axis, b.seed, b.load_waves, true, true);
    b.entry_offset = u64{gfx::k_water_waves_after_material} * sizeof(gfx::ResolveMaterial);
    water_gusts_begin(b);
    table[0] = rippled_material(axis, b.seed);
    gfx::set_water_spectrum(table[0], &table[gfx::k_water_waves_after_material], b.load_waves,
                            true);
    REQUIRE(gfx::set_water_gusts_led(table[0], b.gust_word, b.gust_lead_words));
  }

  // One frame at the world's time, its copies applied where they say.
  void frame(const gfx::WindLive& live, f64 world_s) {
    water_wind_frame(body, 0.0, uploads, live, world_s);
    leads = 0;
    for (const WaterWindUpload& up : uploads) {
      REQUIRE_FALSE(up.surface);
      REQUIRE(up.offset + up.bytes <= table.size() * sizeof(gfx::ResolveMaterial));
      if (up.bytes == 8u) {
        CHECK(up.offset == gfx::k_water_gust_lead_offset);
        ++leads;
      }
      std::memcpy(reinterpret_cast<unsigned char*>(table.data()) + up.offset, up.data, up.bytes);
    }
  }

  // The field a pixel at (x, z) reads out of the material, at the clock the shader is given.
  f64 field(f64 x, f64 z, f64 world_s) const {
    return water_ref::gust_of(table[0], x, z, static_cast<f64>(gfx::water_clock(world_s)), 0.0)
        .field;
  }
};

}  // namespace

// **The lead** in numbers: 1 m/s is 128 cells of 8 m a clock period down the field's axis and 256
// of 4 m across it, and backwards with the sign turned. A wind past what a rate holds keeps its
// heading. A wind that turns half a period in leaves the drift where it was: 64 cells along, and
// none across, a base of 128 that the new rate's 128 by then makes one whole repeat. The word is
// the drift at the clock's last zero, in 1/1024 of a cell, under the rate plus 8,192.
TEST_CASE("water gusts: a lead holds the wind's cells both ways and its drift") {
  const Vec2 axis{1.0f, 0.0f};
  const auto rates = [&](f64 wind_m_s, Vec2 to) {
    gfx::WaterGustLead lead;
    gfx::water_gust_lead_to(lead, wind_m_s, axis, to, 0.0);
    CHECK(lead.base[0] == 0.0);
    CHECK(lead.base[1] == 0.0);
    return lead;
  };
  CHECK(rates(1.0, Vec2{1.0f, 0.0f}).rate[0] == 128);
  CHECK(rates(1.0, Vec2{1.0f, 0.0f}).rate[1] == 0);
  CHECK(rates(1.0, Vec2{0.0f, 1.0f}).rate[0] == 0);
  CHECK(rates(1.0, Vec2{0.0f, 1.0f}).rate[1] == 256);
  CHECK(rates(1.0, Vec2{-1.0f, 0.0f}).rate[0] == -128);
  CHECK(rates(1.0, Vec2{0.0f, -1.0f}).rate[1] == -256);
  const gfx::WaterGustLead held = rates(100.0, Vec2{0.6f, 0.8f});
  CHECK(held.rate[1] == 8191);
  CHECK(std::fabs(static_cast<f64>(held.rate[0]) - 0.375 * 8191.0) <= 1.0);  // 0.6/8 over 0.8/4

  gfx::WaterGustLead lead = gfx::water_gust_lead_at_load(1.0, axis);
  CHECK(gfx::water_gust_lead_word(lead, 0, 0.0) == ((128u + 8192u) << 18));
  CHECK(gfx::water_gust_lead_word(lead, 1, 0.0) == (8192u << 18));
  CHECK(gfx::water_gust_lead_word(lead, 0, 1023.0) == ((128u + 8192u) << 18));
  CHECK(gfx::water_gust_lead_word(lead, 0, 1024.0) == (((128u + 8192u) << 18) | (128u * 1024u)));
  CHECK(gfx::water_gust_lead_word(lead, 0, 2048.0) == ((128u + 8192u) << 18));  // round once
  gfx::water_gust_lead_to(lead, 1.0, axis, Vec2{0.0f, 1.0f}, 512.0);
  CHECK(lead.rate[0] == 0);
  CHECK(lead.rate[1] == 256);
  CHECK(lead.base[0] == 64.0);
  CHECK(lead.base[1] == 128.0);
  // Just under a whole repeat rounds to its start and not into the rate's bits.
  lead.base[0] = 256.0 - 1e-6;
  CHECK(gfx::water_gust_lead_word(lead, 0, 0.0) == (8192u << 18));
}

// **The led field repeats** every 256 cells both ways, so a drift kept within one repeat is the
// drift: the same value a repeat on and a repeat back, and no step at the seam. Unled, the rows
// across do not repeat.
TEST_CASE("water gusts: the led field repeats every 256 cells both ways") {
  constexpr u32 salt = 77u;
  for (const f64 u : {-3.75, 0.25, 254.5}) {
    for (const f64 v : {-1.5, 0.125, 255.75}) {
      const f64 g = water_ref::gust_field(u, v, 256.0, salt, true);
      CHECK(water_ref::gust_field(u + 256.0, v, 256.0, salt, true) == g);
      CHECK(water_ref::gust_field(u, v + 256.0, 256.0, salt, true) == g);
      CHECK(water_ref::gust_field(u, v - 512.0, 256.0, salt, true) == g);
      CHECK(water_ref::gust_field(u, v + 256.0, 256.0, salt) !=
            water_ref::gust_field(u, v, 256.0, salt));
    }
  }
  constexpr f64 edge = 1e-7;
  CHECK(std::fabs(water_ref::gust_field(2.3, 256.0 - edge, 256.0, salt, true) -
                  water_ref::gust_field(2.3, edge, 256.0, salt, true)) <= 22.0 * 2.0 * edge);
  CHECK(std::fabs(water_ref::gust_field(256.0 - edge, 2.3, 256.0, salt, true) -
                  water_ref::gust_field(edge, 2.3, 256.0, salt, true)) <= 22.0 * 2.0 * edge);
}

// **Who may be led** (`set_water_gusts_led`): what may have the paws, with a word of no cells and
// none of the maps whose samplers the lead's words name. A refusal changes no byte; an accepted one
// the bit, the word and the two words, where the wind's redraw writes them.
TEST_CASE("water gusts: only a material without maps takes the lead") {
  const u32 word = gfx::water_gust_word(1.0, 0.3, 0u);
  const u32 lead[2] = {((57u + 8192u) << 18) | 1234u, ((8192u - 31u) << 18) | 99u};
  const Vec2 axis{1.0f, 0.0f};
  const auto refused = [&](gfx::ResolveMaterial m, u32 with) {
    const gfx::ResolveMaterial before = m;
    CHECK_FALSE(gfx::set_water_gusts_led(m, with, lead));
    CHECK(std::memcmp(&m, &before, sizeof(m)) == 0);
  };
  refused(rippled_material(axis, 3u), word_of(1.0, 0.3));  // a word with cells
  gfx::ResolveMaterial plain = rippled_material(axis, 3u);
  plain.flags &= ~gfx::k_material_water_capillary;
  refused(plain, word);
  gfx::ResolveMaterial channel = rippled_material(axis, 3u);
  channel.flags |= gfx::k_material_water_channel;
  refused(channel, word);
  for (u32 map = 0; map < 4; ++map) {
    gfx::ResolveMaterial m = rippled_material(axis, 3u);
    if (map == 0) m.metallic_roughness_texture = 1u;
    if (map == 1) m.normal_texture = 1u;
    if (map == 2) m.occlusion_texture = 1u;
    if (map == 3) m.emissive_texture = 1u;
    refused(m, word);
  }
  gfx::ResolveMaterial m = rippled_material(axis, 3u);
  gfx::ResolveMaterial want = m;
  CHECK(gfx::set_water_gusts_led(m, word, lead));
  want.flags |= gfx::k_material_water_gusts;
  std::memcpy(reinterpret_cast<unsigned char*>(&want) + gfx::k_water_gust_word_offset, &word,
              sizeof(word));
  std::memcpy(reinterpret_cast<unsigned char*>(&want) + gfx::k_water_gust_lead_offset, lead,
              sizeof(lead));
  CHECK(std::memcmp(&m, &want, sizeof(m)) == 0);
  const water_ref::Gust read = water_ref::gust_of(m, 3.0, 2.0, 7.0, 0.0);
  const water_ref::Gust made = water_ref::gust_led(word, lead, 1.0, 0.0, 3u, 3.0, 2.0, 7.0, 0.0);
  CHECK(read.on);
  CHECK(read.field == made.field);
  CHECK(read.share == made.share);
}

// **A wind that turns moves no paw by more than its own travel.** Four seconds at 60 frames a
// second over the clock's wrap at 1,024 s, under a live wind that goes from 1 to 2 m/s and turns
// 120 degrees: a point carried with the wind of each frame reads the same field in every frame, the
// last one and the first alike, through the material the frames' copies land in. The bound is what
// the words round. A drift is written to within 1/2048 of a cell, so two frames are 1/1024 apart; a
// rate is within half a cell a period, so T seconds add T / 2048; and the clock is a float, within
// 3.1e-5 s, which at the half cell a second that 2 m/s is across adds 1.6e-5 of a cell a frame.
// Times 22, the field's steepest slope a cell both ways (the probe's case below). That is 0.065
// after the four seconds, against a field of variance 1: most points that stood still are past it.
TEST_CASE("water gusts: a wind that turns moves no paw by more than its own travel") {
  constexpr u32 frames = 240;
  constexpr u32 side = 8;
  constexpr f64 step = 1.0 / 60.0;
  const auto world_at = [](u32 f) { return 1022.0 + step * static_cast<f64>(f); };
  const auto speed_at = [](u32 f) {
    return 1.0 + static_cast<f64>(f) / static_cast<f64>(frames);
  };
  const auto to_at = [](u32 f) { return 30.0 + 0.5 * static_cast<f64>(f); };
  const auto bound = [](f64 seconds) {
    return 22.0 * (1.0 / 1024.0 + seconds / 2048.0 + 3.2e-5);
  };
  LedBody water(1.0, Vec2{0.8f, 0.6f});
  std::vector<f64> first(side * side);
  std::vector<f64> before(side * side);
  f64 path_x = 0.0;
  f64 path_z = 0.0;
  u32 jumped = 0;
  u32 strayed = 0;
  u32 left_behind = 0;
  u32 led = 0;
  f64 worst = 0.0;
  for (u32 f = 0; f <= frames; ++f) {
    water.frame(live_wind(speed_at(f), to_at(f)), world_at(f));
    led += water.leads;
    for (u32 i = 0; i < side * side; ++i) {
      const f64 x = 0.3 + 1.7 * static_cast<f64>(i % side);
      const f64 z = -2.1 + 1.3 * static_cast<f64>(i / side);
      const f64 here = water.field(x + path_x, z + path_z, world_at(f));
      if (f == 0) {
        first[i] = here;
        before[i] = here;
      }
      if (!(std::fabs(here - before[i]) <= bound(step))) ++jumped;
      if (!(std::fabs(here - first[i]) <= bound(step * static_cast<f64>(f)))) ++strayed;
      worst = std::max(worst, std::fabs(here - first[i]));
      before[i] = here;
      if (f == frames && std::fabs(water.field(x, z, world_at(f)) - first[i]) >
                             bound(step * static_cast<f64>(frames)))
        ++left_behind;
    }
    const Vec2 to = gfx::wind_unit(to_at(f));
    path_x += static_cast<f64>(to.x) * speed_at(f) * step;
    path_z += static_cast<f64>(to.y) * speed_at(f) * step;
  }
  MESSAGE("carried with the wind the field moved by at most "
          << worst << "; standing still it left " << left_behind << " of " << side * side);
  CHECK(jumped == 0u);
  CHECK(strayed == 0u);
  CHECK(left_behind > side * side / 2);
  CHECK(led > frames / 2);  // the wind moved, and the lead with it
}

// **A wind that holds still writes nothing but at the clock's wrap**, and the drift is then the
// clock's: one copy when a body meets the live wind; one where the clock wraps, in which the rates
// stand and each drift takes in the cells of the period that has passed, so a point carried with
// the wind reads the same field on both sides (within the turning case's bound); and a clock taken
// back finds the words it had. The load's own wind has none at all before a wrap. The same frames
// give the same bytes.
TEST_CASE("water gusts: a steady wind leads the paws by the clock alone") {
  const Vec2 axis{0.8f, 0.6f};
  const gfx::WindLive steady = live_wind(1.5, 100.0);
  LedBody water(1.0, axis);
  water.frame(steady, 10.0);
  CHECK(water.leads == 1u);
  const u32 met[2] = {water.table[0].samplers_mr_normal,
                      water.table[0].samplers_occlusion_emissive};
  for (const f64 world_s : {11.0, 12.5, 500.25, 1023.9}) {
    water.frame(steady, world_s);
    CHECK(water.leads == 0u);
  }
  const f64 last = water.field(2.3, -1.1, 1023.9);
  water.frame(steady, 1024.1);
  CHECK(water.leads == 1u);
  const u32 wrapped[2] = {water.table[0].samplers_mr_normal,
                          water.table[0].samplers_occlusion_emissive};
  for (u32 i = 0; i < 2; ++i) {
    const u32 rate = met[i] >> gfx::k_water_gust_lead_shift;
    CHECK((wrapped[i] >> gfx::k_water_gust_lead_shift) == rate);
    // The period's cells in 1/1024, modulo a repeat; unsigned, so a rate backwards wraps too.
    const u32 cells = rate - static_cast<u32>(gfx::k_water_gust_lead_zero);
    CHECK((wrapped[i] & gfx::k_water_gust_lead_mask) ==
          ((met[i] + cells * 1024u) & gfx::k_water_gust_lead_mask));
    CHECK(wrapped[i] != met[i]);
  }
  const Vec2 to = gfx::wind_unit(100.0);
  const f64 on = water.field(2.3 + static_cast<f64>(to.x) * 1.5 * 0.2,
                             -1.1 + static_cast<f64>(to.y) * 1.5 * 0.2, 1024.1);
  CHECK(std::fabs(on - last) <= 22.0 * (1.0 / 1024.0 + 0.2 / 2048.0 + 3.2e-5));
  water.frame(steady, 1500.0);
  CHECK(water.leads == 0u);
  water.frame(steady, 500.0);
  CHECK(water.leads == 1u);
  CHECK(water.table[0].samplers_mr_normal == met[0]);
  CHECK(water.table[0].samplers_occlusion_emissive == met[1]);

  LedBody still(1.0, axis);
  still.frame(gfx::WindLive{}, 5.0);
  CHECK(still.leads == 0u);
  still.frame(gfx::WindLive{}, 900.0);
  CHECK(still.leads == 0u);

  LedBody once(1.0, axis);
  LedBody again(1.0, axis);
  for (LedBody* body : {&once, &again})
    for (u32 f = 0; f < 50; ++f) {
      const f64 at = static_cast<f64>(f);
      body->frame(live_wind(1.0 + 0.01 * at, 7.0 * at), 1000.0 + at);
    }
  CHECK(std::memcmp(once.table.data(), again.table.data(),
                    once.table.size() * sizeof(gfx::ResolveMaterial)) == 0);
}

// **The memory goes the way the wind goes**: what a led body keeps at a place is e^-1 of the share
// it had there a second ago, where that is more than the share now, under a wind across the field's
// axis and against it as down it.
TEST_CASE("water gusts: a led body remembers what was over the place a second ago") {
  const Vec2 axis{1.0f, 0.0f};
  const u32 word = gfx::water_gust_word(1.0, 0.5, 0u);
  u32 remembered = 0;
  for (const Vec2 to : {Vec2{1.0f, 0.0f}, Vec2{0.0f, 1.0f}, Vec2{-0.6f, 0.8f}}) {
    gfx::WaterGustLead lead;
    gfx::water_gust_lead_to(lead, 4.0, axis, to, 0.0);
    const u32 words[2] = {gfx::water_gust_lead_word(lead, 0, 0.0),
                          gfx::water_gust_lead_word(lead, 1, 0.0)};
    for (u32 i = 0; i < 200; ++i) {
      const f64 x = 1.9 * static_cast<f64>(i);
      const auto at = [&](f64 t) {
        return water_ref::gust_led(word, words, 1.0, 0.0, 5u, x, 0.7, t, 0.0);
      };
      const water_ref::Gust now = at(9.0);
      f64 share2[2] = {0.0, 0.0};
      f64 slope2 = 0.0;
      water_ref::gust_ripples(1.0, 0.5, now.field, 0.0, share2[0], slope2);
      water_ref::gust_ripples(1.0, 0.5, at(8.0).field, 0.0, share2[1], slope2);
      const f64 left = std::exp(-1.0) * std::sqrt(share2[1]);
      CHECK(now.share == doctest::Approx(std::max(std::sqrt(share2[0]), left)).epsilon(1e-6));
      if (left > 1.01 * std::sqrt(share2[0])) ++remembered;
    }
  }
  CHECK(remembered > 0u);
}

// **The reader and the follow switch** (`renderer.water.gusts_follow`): beside the gusts it takes
// the word's cells out and puts the load's lead in, and moves nothing else; off, or without the
// gusts, the material is byte for byte the one without it. The GPU scene's record of the body
// starts from the same three words.
TEST_CASE("water gusts: the follow switch reaches the material and only beside the gusts") {
  test::TempDir tmp("water-gusts-follow");
  const std::string path = tmp.file("pool.json");
  REQUIRE(write_pool_scene(path, 1.0));
  ScopedTunable ripples("renderer.water.ripples", "true");
  ScopedTunable gusts("renderer.water.gusts", "false");
  ScopedTunable follow("renderer.water.gusts_follow", "false");
  struct Read {
    SceneWater water;
    gfx::ResolveMaterial material;
    gfx::ResolveMaterial entries[gfx::k_water_wave_entries];
  };
  const auto read = [&](const char* gusts_on, const char* follow_on, Read& out) {
    gusts.set(gusts_on);
    follow.set(follow_on);
    SceneDesc desc;
    std::string error;
    REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
    u32 body = ~0u;
    for (u32 i = 0; i < desc.mesh_info.size(); ++i)
      if (desc.mesh_info[i].water.has_value()) body = i;
    REQUIRE(body != ~0u);
    out.water = *desc.mesh_info[body].water;
    gfx::set_water_material(out.material, out.water.shading);
    REQUIRE(water_material_spectrum(out.water, out.material, out.entries));
  };
  Read rippled;
  Read alone;  // the follow switch without the gusts
  Read held;
  Read led;
  read("false", "false", rippled);
  read("false", "true", alone);
  read("true", "false", held);
  read("true", "true", led);
  CHECK_FALSE(alone.water.gusts_follow);
  CHECK(std::memcmp(&rippled.material, &alone.material, sizeof(alone.material)) == 0);
  CHECK_FALSE(held.water.gusts_follow);
  u32 word = 0;
  std::memcpy(&word, &held.material.uv_offset.z, sizeof(word));
  CHECK(word == word_of(1.0, static_cast<f64>(held.water.gust_intensity)));
  // With the gusts on and the follow off the two words are what every other material has there.
  CHECK(held.material.samplers_mr_normal == gfx::k_same_samplers);
  CHECK(held.material.samplers_occlusion_emissive == gfx::k_same_samplers);

  CHECK(led.water.gusts_follow);
  gfx::ResolveMaterial want = held.material;
  word &= (1u << gfx::k_water_gust_cells_shift) - 1u;
  std::memcpy(&want.uv_offset.z, &word, sizeof(word));
  want.samplers_mr_normal = (128u + 8192u) << 18;
  want.samplers_occlusion_emissive = 8192u << 18;
  CHECK(std::memcmp(&led.material, &want, sizeof(want)) == 0);
  CHECK(std::memcmp(led.entries, held.entries, sizeof(led.entries)) == 0);

  WaterWindBody b;
  b.load_wind_m_s = static_cast<f64>(led.water.wind_m_s);
  b.direction = led.water.shading.direction;
  b.gust_intensity = static_cast<f64>(led.water.gust_intensity);
  water_gusts_begin(b);
  CHECK_FALSE(b.gusts_follow);  // no paws, nothing to lead
  b.gusts = true;
  water_gusts_begin(b);
  CHECK(b.gusts_follow);
  CHECK(b.gust_word == word);
  CHECK(b.gust_lead_words[0] == led.material.samplers_mr_normal);
  CHECK(b.gust_lead_words[1] == led.material.samplers_occlusion_emissive);
}

// **The scene's reader** carries the switch to the body, its table, its material's bit and word,
// and only beside the ripples: with them off the body, the material and the table are the bytes
// they are with both off.
TEST_CASE("water gusts: the switch reaches the material and only beside the ripples") {
  test::TempDir tmp("water-gusts-reader");
  const std::string path = tmp.file("pool.json");
  REQUIRE(write_pool_scene(path, 1.0));
  ScopedTunable ripples("renderer.water.ripples", "false");
  ScopedTunable gusts("renderer.water.gusts", "false");
  struct Read {
    SceneWater water;
    gfx::ResolveMaterial material;
    gfx::ResolveMaterial entries[gfx::k_water_wave_entries];
    f64 roughness_m = 0.0;
  };
  const auto read = [&](const char* ripples_on, const char* gusts_on, Read& out) {
    ripples.set(ripples_on);
    gusts.set(gusts_on);
    SceneDesc desc;
    std::string error;
    REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
    u32 body = ~0u;
    for (u32 i = 0; i < desc.mesh_info.size(); ++i)
      if (desc.mesh_info[i].water.has_value()) body = i;
    REQUIRE(body != ~0u);
    out.water = *desc.mesh_info[body].water;
    out.roughness_m = desc.wind.roughness_m;
    gfx::set_water_material(out.material, out.water.shading);
    REQUIRE(water_material_spectrum(out.water, out.material, out.entries));
  };
  Read off;
  Read alone;  // the gusts without the ripples
  Read rippled;
  Read both;
  read("false", "false", off);
  read("false", "true", alone);
  read("true", "false", rippled);
  read("true", "true", both);
  CHECK_FALSE(alone.water.gusts);
  CHECK(std::memcmp(&off.material, &alone.material, sizeof(off.material)) == 0);
  CHECK(std::memcmp(off.entries, alone.entries, sizeof(off.entries)) == 0);

  CHECK_FALSE(rippled.water.gusts);
  CHECK((rippled.material.flags & gfx::k_material_water_gusts) == 0u);
  CHECK(both.water.gusts);
  const f64 intensity = gfx::wind_turbulence(both.roughness_m);
  CHECK(static_cast<f64>(both.water.gust_intensity) == doctest::Approx(intensity));
  CHECK(both.material.flags == (rippled.material.flags | gfx::k_material_water_gusts));
  u32 word = 0;
  std::memcpy(&word, &both.material.uv_offset.z, sizeof(word));
  CHECK(word == word_of(1.0, static_cast<f64>(both.water.gust_intensity)));
  gfx::WaterWave want[gfx::k_water_waves];
  gfx::water_spectrum(1.0, static_cast<f64>(both.water.fetch_m), both.water.shading.direction,
                      both.water.shading.seed, want, true, true);
  CHECK(std::memcmp(both.entries, want, sizeof(want)) == 0);
  CHECK(std::memcmp(both.entries, rippled.entries, sizeof(want)) != 0);
}

// **The paws follow a live wind** (scene_wind.cpp, `water_wind_frame`): the body's word goes up
// after its table, into the material the table belongs to, with the wind now and
// the load's cells, so the pattern never jumps. Under the onset the drawn sea stands still as the
// wind moves from 0.3 to 0.4 m/s and a body without the paws is not redrawn; one with them is.
TEST_CASE("water gusts: a live wind rewrites the word and never the pattern's cells") {
  constexpr u32 material_entry = 6;
  constexpr u32 table_entry = material_entry + gfx::k_water_waves_after_material;
  const auto body_with = [](bool gusts, f64 wind) {
    WaterWindBody b;
    b.fetch_m = 50.0;  // short enough that a light wind's table has bands under 5 cm
    b.seed = 5;
    b.load_wind_m_s = wind;
    b.ripples = true;
    b.gusts = gusts;
    b.gust_intensity = 0.3;
    b.gust_cells = gfx::water_gust_cells(wind);
    gfx::WindDesc own;
    own.kind = gfx::WindKind::fixed;
    own.speed_m_s = wind;
    b.grid = gfx::water_wind_range(own, b.fetch_m, true).grid;
    gfx::water_spectrum(wind, b.fetch_m, Vec2{1.0f, 0.0f}, b.seed, b.load_waves, true, gusts);
    b.entry_offset = u64{table_entry} * sizeof(gfx::ResolveMaterial);
    return b;
  };
  const auto live_at = [](f64 wind) {
    gfx::WindLive live;
    live.set = true;
    live.mean_m_s = wind;
    live.to_deg = 30.0;
    return live;
  };
  const auto word_in = [](const WaterWindUpload& up) {
    u32 word = 0;
    std::memcpy(&word, up.data, sizeof(word));
    return word;
  };
  const gfx::WindLive light = live_at(0.3);
  const gfx::WindLive more = live_at(0.4);
  Vector<WaterWindUpload> uploads;
  WaterWindBody with[1] = {body_with(true, 0.3)};
  WaterWindBody without[1] = {body_with(false, 0.3)};
  // First what the claim stands on: without the paws the step from 0.3 to 0.4 m/s redraws nothing.
  water_wind_frame(without, 0.0, uploads, light);
  CHECK(uploads.size() == 1u);
  water_wind_frame(without, 0.0, uploads, more);
  REQUIRE(uploads.empty());
  water_wind_frame(with, 0.0, uploads, light);
  REQUIRE(uploads.size() == 2u);
  CHECK(uploads[0].bytes == sizeof(with[0].load_waves));
  CHECK_FALSE(uploads[1].surface);
  CHECK(uploads[1].bytes == 4u);
  CHECK(uploads[1].offset == u64{material_entry} * sizeof(gfx::ResolveMaterial) +
                                 gfx::k_water_gust_word_offset);
  CHECK(word_in(uploads[1]) == gfx::water_gust_word(0.3, 0.3, gfx::water_gust_cells(0.3)));
  water_wind_frame(with, 0.0, uploads, light);
  CHECK(uploads.empty());  // nothing moved
  water_wind_frame(with, 0.0, uploads, more);
  REQUIRE(uploads.size() == 2u);
  CHECK(word_in(uploads[1]) == gfx::water_gust_word(0.4, 0.3, gfx::water_gust_cells(0.3)));

  // Over the onset the redrawn short bands are whole: more than the ripples' own at 1 m/s.
  WaterWindBody gusty[1] = {body_with(true, 1.0)};
  WaterWindBody plain[1] = {body_with(false, 1.0)};
  REQUIRE(gusty[0].grid.valid());
  const gfx::WindLive one = live_at(1.0);
  gfx::WaterWave gusty_waves[gfx::k_water_waves];
  gfx::WaterWave plain_waves[gfx::k_water_waves];
  water_wind_frame(gusty, 0.0, uploads, one);
  REQUIRE(uploads.size() == 2u);
  std::memcpy(gusty_waves, uploads[0].data, sizeof(gusty_waves));
  water_wind_frame(plain, 0.0, uploads, one);
  REQUIRE(uploads.size() == 1u);
  std::memcpy(plain_waves, uploads[0].data, sizeof(plain_waves));
  u32 raised = 0;
  for (u32 i = 0; i < gfx::k_water_waves; ++i) {
    CHECK(gusty_waves[i].k == plain_waves[i].k);
    CHECK(gusty_waves[i].amplitude >= plain_waves[i].amplitude);
    if (gusty_waves[i].amplitude > plain_waves[i].amplitude) ++raised;
  }
  CHECK(raised > 0u);

  // **A mesh's second water material is reached at its own place**: two gusty materials one after
  // the other, each followed by its next entry and its table, as the GPU scene lays a mesh's out,
  // and a body a table. Each redraw lands in its own table and word and moves nothing else.
  std::vector<gfx::ResolveMaterial> mesh_table(material_entry);  // other meshes' entries
  std::vector<WaterWindBody> of_mesh;
  std::vector<usize> own;
  gfx::WaterShading shading;
  shading.seed = 5;
  for (const f64 wind : {0.3, 1.0}) {  // two loads, so the two words' cells differ
    WaterWindBody b = body_with(true, wind);
    gfx::ResolveMaterial water;
    gfx::set_water_material(water, shading);
    gfx::ResolveMaterial entries[gfx::k_water_wave_entries];
    gfx::set_water_spectrum(water, entries, b.load_waves, true);
    REQUIRE(gfx::set_water_gusts(water, word_of(wind, 0.3)));
    own.push_back(mesh_table.size());
    mesh_table.push_back(water);
    mesh_table.push_back(gfx::ResolveMaterial{});
    b.entry_offset = u64{mesh_table.size()} * sizeof(gfx::ResolveMaterial);
    mesh_table.insert(mesh_table.end(), std::begin(entries), std::end(entries));
    of_mesh.push_back(b);
  }
  std::vector<gfx::ResolveMaterial> want_table = mesh_table;
  water_wind_frame(of_mesh, 0.0, uploads, more);
  REQUIRE(uploads.size() == 4u);
  for (u32 i = 0; i < 2; ++i) {
    const u32 word = gfx::water_gust_word(0.4, 0.3, of_mesh[i].gust_cells);
    std::memcpy(static_cast<void*>(&want_table[own[i] + gfx::k_water_waves_after_material]),
                uploads[2 * i].data, uploads[2 * i].bytes);
    std::memcpy(reinterpret_cast<unsigned char*>(&want_table[own[i]]) +
                    gfx::k_water_gust_word_offset,
                &word, sizeof(word));
  }
  const usize table_bytes = mesh_table.size() * sizeof(gfx::ResolveMaterial);
  for (const WaterWindUpload& up : uploads) {
    REQUIRE(up.offset + up.bytes <= table_bytes);
    std::memcpy(reinterpret_cast<unsigned char*>(mesh_table.data()) + up.offset, up.data, up.bytes);
  }
  CHECK(std::memcmp(mesh_table.data(), want_table.data(), table_bytes) == 0);

  // **What following it costs the frame's thread**, printed and judged by nobody here: a hundred
  // bodies under a wind that moves a step of the word a frame, so each is redrawn every frame with
  // the paws, and without them under the onset not at all.
  for (const bool gusts : {false, true}) {
    std::vector<WaterWindBody> many(100, body_with(gusts, 0.3));
    constexpr u32 frames = 40;
    u64 redrawn = 0;
    const auto start = std::chrono::steady_clock::now();
    for (u32 f = 0; f < frames; ++f) {
      water_wind_frame(many, 0.0, uploads, live_at(0.2 + static_cast<f64>(f) / 128.0));
      redrawn += uploads.size();
    }
    const std::chrono::duration<f64, std::milli> spent = std::chrono::steady_clock::now() - start;
    MESSAGE("a hundred bodies under a moving live wind, paws " << gusts << ": "
                                                               << spent.count() / frames
                                                               << " ms a frame, " << redrawn
                                                               << " uploads in " << frames);
  }
}

// **The resolve's own reading** (water.slang), on a GPU at 5 and 20 mm a pixel: three materials
// over one table, without the ripples' bit, with it, and with the paws, and a fourth with the paws
// over the table at a tenth, whose bands hold too little of the slope, so the lobe has the rest;
// a fifth and a sixth with the paws of a word whose float is a denormal (13 cells) and a signaling
// NaN (4,083 cells), which a load that carried the slot as a number could lose; by the branch's
// function for a body with no surface record and by the one for a lifted body. The bounds are
// float's. The field's place, P cells from its origin, carries eight roundings of P + 1, times its
// steepest slope both ways, 22: that is the bound on g, 1.3e-4 at the 128 cells' farthest and
// 2.6e-3 at the 4,083's. The share moves by at most 0.5 of it (the smoothstep's 1.67 a m/s times
// I U) and the slope variance by 0.0122, neither held closer than 2e-4 and 4e-6. A band's phase is
// six roundings of its cycles at the place and at the clock, and its slope moves by at most four
// times that of a k (the envelope is under 1.65 sqrt(2) and its own slope an eighth of the
// carrier's). The bits must show: somewhere two materials' normals differ, in the reference, by
// more than twice the bound, so no one reading could pass for the other: the second from the first,
// the third from the second, the fifth and the sixth each from the third, whose wind and intensity
// they have and whose cells they do not. The fourth's lobe shows what its bands cannot hold. The
// seventh and the eighth are led bodies' (W382): a wind across the axis with a drift both ways, and
// one straight back whose drift crosses both seams, their place the drift's cells in P's stead.
TEST_CASE("water gusts: the resolve reads the ripples' bit and the gust word as the mirror does") {
#if __has_include(<shaders/gust_probe.spv.h>)
  gfx::Device device;
  std::string error;
  if (!device.create(gfx::DeviceOptions{}, &error)) {
    MESSAGE("renderer unavailable here: " << error);
    return;
  }
  gfx::WaterShading shading;
  shading.direction = Vec2{0.8f, 0.6f};
  shading.seed = 3;
  constexpr u32 materials = 8;
  constexpr u32 stride = gfx::k_water_waves_after_material + gfx::k_water_wave_entries;
  gfx::WaterWave waves[materials][gfx::k_water_waves];
  std::vector<gfx::ResolveMaterial> table(materials * stride);
  std::vector<gfx::WaterSurface> surfaces(materials);
  const u32 words[materials] = {0u,
                                0u,
                                word_of(1.0, 0.3),
                                word_of(1.0, 0.3),
                                gfx::water_gust_word(1.0, 0.3, 13),
                                gfx::water_gust_word(1.0, 0.3, 4083),
                                gfx::water_gust_word(1.0, 0.3, 0),
                                gfx::water_gust_word(1.0, 0.3, 0)};
  constexpr u32 first_led = 6;
  const gfx::WaterGustLead leads[materials - first_led] = {{{-57, 243}, {17.3, 200.6}},
                                                           {{-128, 0}, {255.9, 0.05}}};
  CHECK((words[4] & 0x7f800000u) == 0u);
  CHECK((words[5] & 0x7fc00000u) == 0x7f800000u);
  for (u32 m = 0; m < materials; ++m) {
    gfx::water_spectrum(1.0, 50.0, shading.direction, shading.seed, waves[m], true, true);
    if (m == 3)
      for (gfx::WaterWave& wave : waves[m])
        wave.amplitude *= 0.1f;
    gfx::set_water_material(table[m * stride], shading);
    gfx::set_water_spectrum(table[m * stride],
                            &table[m * stride + gfx::k_water_waves_after_material], waves[m],
                            m > 0);
    if (m >= first_led) {
      const gfx::WaterGustLead& lead = leads[m - first_led];
      const u32 lead_words[2] = {gfx::water_gust_lead_word(lead, 0, 0.0),
                                 gfx::water_gust_lead_word(lead, 1, 0.0)};
      REQUIRE(gfx::set_water_gusts_led(table[m * stride], words[m], lead_words));
    } else if (m > 1) {
      REQUIRE(gfx::set_water_gusts(table[m * stride], words[m]));
    }
    surfaces[m] = gfx::WaterSurface{};
    std::memcpy(surfaces[m].waves, waves[m], sizeof(waves[m]));
    surfaces[m].flags =
        gfx::k_water_surface_spectrum | (m > 0 ? gfx::k_water_surface_capillary : 0u);
  }
  std::vector<Vec4> points;
  for (const f32 footprint : {0.005f, 0.02f})
    for (const f32 t : {0.0f, 3.7f, 61.3f})
      for (u32 i = 0; i < 64; ++i)
        points.push_back(Vec4{-7.3f + 2.1f * static_cast<f32>(i % 8),
                              -6.9f + 1.9f * static_cast<f32>(i / 8), t, footprint});
  const u32 count = static_cast<u32>(points.size());

  struct ProbeParams {
    u64 points = 0;
    u64 materials = 0;
    u64 surface = 0;
    u64 out = 0;
    u32 count = 0;
    u32 index = 0;
  };
  static_assert(sizeof(ProbeParams) == 40);
  constexpr gfx::BufferUsage k_usage =
      gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress;
  const u64 out_bytes = u64{3} * count * sizeof(Vec4);
  gfx::BufferResource b_points, b_table, b_surfaces, b_out;
  REQUIRE_MESSAGE(gfx::create_buffer(device, points.size() * sizeof(Vec4), k_usage, true, b_points,
                                     &error),
                  error);
  REQUIRE_MESSAGE(gfx::create_buffer(device, table.size() * sizeof(gfx::ResolveMaterial), k_usage,
                                     true, b_table, &error),
                  error);
  REQUIRE_MESSAGE(gfx::create_buffer(device, surfaces.size() * sizeof(gfx::WaterSurface), k_usage,
                                     true, b_surfaces, &error),
                  error);
  REQUIRE_MESSAGE(gfx::create_buffer(device, out_bytes, k_usage, true, b_out, &error), error);
  std::memcpy(b_points.mapped, points.data(), points.size() * sizeof(Vec4));
  std::memcpy(b_table.mapped, static_cast<const void*>(table.data()),
              table.size() * sizeof(gfx::ResolveMaterial));
  std::memcpy(b_surfaces.mapped, static_cast<const void*>(surfaces.data()),
              surfaces.size() * sizeof(gfx::WaterSurface));
  gfx::ShaderModuleHandle module = gfx::create_shader_module(
      device, shaders::k_gust_probe_spirv, shaders::k_gust_probe_spirv_size, &error);
  REQUIRE_MESSAGE(module.valid(), error);
  gfx::ComputePipeline pipeline;
  REQUIRE_MESSAGE(gfx::create_compute_pipeline(device, module, "gust_probe_main", {},
                                               sizeof(ProbeParams), pipeline, &error),
                  error);

  // What the reference says of material m at point i, and the float's bound on the normal there.
  struct Want {
    water_ref::Gust gust;
    f64 n[3] = {0.0, 0.0, 0.0};
    f64 dropped = 0.0;
    f64 bound = 0.0;
    f64 share_bound = 2e-4;
    f64 slope2_bound = 4e-6;
    f64 lobe_bound = 1e-5;
  };
  const auto want_at = [&](u32 m, u32 i) {
    Want w;
    const f64 x = static_cast<f64>(points[i].x);
    const f64 z = static_cast<f64>(points[i].y);
    const f64 t = static_cast<f64>(points[i].z);
    const f64 footprint = static_cast<f64>(points[i].w);
    w.gust = water_ref::gust_of(table[m * stride], x, z, t, footprint);
    const auto n =
        water_ref::normal_spectrum(waves[m], x, z, t, footprint, 1.0, &w.dropped, m > 0, w.gust);
    w.n[0] = n.x;
    w.n[1] = n.y;
    w.n[2] = n.z;
    w.bound = 1e-6;
    const f64 r = std::sqrt(x * x + z * z);
    f64 cells = static_cast<f64>(words[m] >> gfx::k_water_gust_cells_shift);
    f64 start = 0.0;  // a led body's drift at the clock's zero, the larger of its two
    if (m >= first_led) {
      const gfx::WaterGustLead& lead = leads[m - first_led];
      cells = static_cast<f64>(std::max(std::abs(lead.rate[0]), std::abs(lead.rate[1])));
      start = std::max(lead.base[0], lead.base[1]);
    }
    const f64 place = r / gfx::k_water_gust_across_m + start + cells * t / gfx::k_water_period_s;
    const f64 g_bound = 22.0 * 8.0 * (place + 1.0) / 16777216.0;
    w.share_bound = std::max(w.share_bound, 0.5 * g_bound);
    w.slope2_bound = std::max(w.slope2_bound, 0.0122 * g_bound);
    // The lobe's variance: the gust's own, and what a share twice squared leaves out of the bands.
    f64 bands = 0.0;
    for (const gfx::WaterWave& wave : waves[m]) {
      const f64 slope = static_cast<f64>(wave.amplitude) * static_cast<f64>(wave.k);
      bands += 0.5 * slope * slope;
    }
    if (w.gust.on) w.lobe_bound += (0.0122 + bands) * g_bound;
    for (const gfx::WaterWave& wave : waves[m]) {
      const f64 k = static_cast<f64>(wave.k);
      const f64 slope =
          static_cast<f64>(wave.amplitude) * k + std::fabs(static_cast<f64>(wave.steepness));
      const f64 cycles = r * k / 6.283185307179586 + static_cast<f64>(wave.cycles) * t / 1024.0;
      const f64 phase = 6.283185307179586 * 6.0 * (cycles + 1.0) / 16777216.0;
      w.bound += 4.0 * slope * (phase + (w.gust.on ? w.share_bound : 0.0));
    }
    return w;
  };
  f64 capillary_shows = 0.0;  // the largest difference over the bound, material 1 from 0
  f64 paws_show = 0.0;        // and material 2 from 1
  f64 lobe_shows = 0.0;       // material 3's slope variance past its bands'
  // And materials 4 to 7 from 2, over the larger of the two bounds.
  f64 cells_show[4] = {0.0, 0.0, 0.0, 0.0};
  const auto apart = [](const Want& a, const Want& b) {
    f64 most = 0.0;
    for (u32 c = 0; c < 3; ++c)
      most = std::max(most, std::fabs(a.n[c] - b.n[c]));
    return most / std::max(a.bound, b.bound);
  };
  for (u32 i = 0; i < count; ++i) {
    const Want plain = want_at(0, i);
    const Want capillary = want_at(1, i);
    const Want gusty = want_at(2, i);
    capillary_shows = std::max(capillary_shows, apart(plain, capillary));
    paws_show = std::max(paws_show, apart(capillary, gusty));
    for (u32 c = 0; c < 4; ++c)
      cells_show[c] = std::max(cells_show[c], apart(gusty, want_at(4 + c, i)));
    // The fourth's lobe over what its bands alone could give it: all of them, dropped whole.
    const Want thin = want_at(3, i);
    f64 bands = 0.0;
    for (const gfx::WaterWave& wave : waves[3]) {
      const f64 slope = static_cast<f64>(wave.amplitude) * static_cast<f64>(wave.k);
      bands += 0.5 * slope * slope;
    }
    lobe_shows = std::max(lobe_shows, thin.dropped - bands);
  }
  for (u32 m = 0; m < materials; ++m) {
    ProbeParams params;
    params.points = b_points.address;
    params.materials = b_table.address;
    params.surface = b_surfaces.address + u64{m} * sizeof(gfx::WaterSurface);
    params.out = b_out.address;
    params.count = count;
    params.index = m * stride;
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
    const auto* out = static_cast<const Vec4*>(b_out.mapped);
    u32 far_off[2] = {0, 0};
    u32 lobe_off[2] = {0, 0};
    u32 gust_off = 0;
    f64 worst = 0.0;
    for (u32 i = 0; i < count; ++i) {
      const Want w = want_at(m, i);
      const Vec4 g = out[3 * i];
      if ((g.x != 0.0f) != w.gust.on ||
          !(std::fabs(static_cast<f64>(g.y) - w.gust.share) <= w.share_bound) ||
          !(std::fabs(static_cast<f64>(g.z) - w.gust.slope2) <= w.slope2_bound))
        ++gust_off;
      for (u32 path = 0; path < 2; ++path) {
        const Vec4 n = out[3 * i + 1 + path];
        const f64 got[3] = {static_cast<f64>(n.x), static_cast<f64>(n.y), static_cast<f64>(n.z)};
        f64 most = 0.0;
        for (u32 c = 0; c < 3; ++c)
          most = std::max(most, std::fabs(got[c] - w.n[c]));
        worst = std::max(worst, most / w.bound);
        if (!(most <= w.bound)) ++far_off[path];
        if (!(std::fabs(static_cast<f64>(n.w) - w.dropped) <= w.lobe_bound))
          ++lobe_off[path];
      }
    }
    MESSAGE("material " << m << ": the worst normal " << worst << " of its bound");
    CHECK(gust_off == 0u);
    CHECK(far_off[0] == 0u);  // `water_normal_of`
    CHECK(far_off[1] == 0u);  // `water_surface_normal`
    CHECK(lobe_off[0] == 0u);
    CHECK(lobe_off[1] == 0u);
  }
  MESSAGE("over the bound: the ripples' bit " << capillary_shows << ", the paws " << paws_show
                                              << ", the denormal's cells " << cells_show[0]
                                              << ", the NaN's " << cells_show[1]
                                              << ", the leads " << cells_show[2] << " and "
                                              << cells_show[3] << "; the thin table's lobe "
                                              << lobe_shows);
  CHECK(capillary_shows > 2.0);
  CHECK(paws_show > 2.0);
  CHECK(cells_show[0] > 2.0);
  CHECK(cells_show[1] > 2.0);
  CHECK(cells_show[2] > 2.0);
  CHECK(cells_show[3] > 2.0);
  CHECK(lobe_shows > 2e-5);  // twice the lobe's own bound above
  gfx::destroy_compute_pipeline(device, pipeline);
  gfx::destroy_shader_module(device, module);
  gfx::destroy_buffer(device, b_points);
  gfx::destroy_buffer(device, b_table);
  gfx::destroy_buffer(device, b_surfaces);
  gfx::destroy_buffer(device, b_out);
  device.destroy();
#else
  MESSAGE("no gust probe in this build");
#endif
}

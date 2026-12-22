// Cat's paws on small water (W338 stage 2; docs/subsystems/water.md, "Ripples under a light wind";
// the grounding, docs/experiments/small-water-under-wind.md, "Stage 2 as written"). The gust field
// has mean 0 and variance 1 at every point, its cells are 8 m down the wind and 4 m across it, and
// it is carried down the wind at the body's speed and wraps with the water's clock. The wind at a
// pixel is the body's times 1 + I g; under the onset nothing is drawn there. The scene's reader
// and the wind's redraw carry the switch (`renderer.water.gusts`, beside `renderer.water.ripples`)
// into the table, the material's bit and its gust word. On a GPU, the resolve's reading of the
// ripples' bit and of the word, held to the double mirror by a compute probe. Every case that needs
// the switches sets them itself, so none depends on either's default.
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
}

// **Mean 0 and variance 1 at every point** (water_waves.slang, `water_gust_field`): over 25,600
// independent draws at a corner, a cell's middle and two places between. The mean's deviation is
// 1/160 and the variance's at most sqrt(2 / 25600) (a sum of uniforms is flatter than a normal, so
// its fourth moment is under 3); each is held to five of its own. The plain value noise, without
// the division by its own deviation, is a quarter of that at a cell's middle: a lattice of paws.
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
      const f64 g = water_ref::gust_field(2.0 * static_cast<f64>(i) + 0.5,
                                          2.0 * static_cast<f64>(j) + 0.5, 128.0, 9u, false);
      plain += g * g;
    }
  plain /= k_draws;
  MESSAGE("the plain value noise's variance at a cell's middle: " << plain);
  CHECK(std::fabs(plain - 0.25) < 0.25 * 5.0 * std::sqrt(2.0 / k_draws));
}

// **Twice as long as it is wide**: half a cell from a corner the correlation is 1 / sqrt(2) (the
// middle is half the corner's value over a deviation of sqrt(1/2)) and a whole cell off it is 0.
// Down the wind half a cell is 4 m, across it 2 m. The mean of a product's deviation is at most
// sqrt(3 / 25600); five of them are 0.054. Turning the wind a quarter turns the pattern with it.
TEST_CASE("water gusts: a paw is 8 m down the wind and 4 m across it") {
  const f64 five = 5.0 * std::sqrt(3.0 / k_draws);
  const f64 half = std::sqrt(0.5);
  CHECK(std::fabs(field_product(0.0, 0.0, 4.0, 0.0) - half) < five);
  CHECK(std::fabs(field_product(0.0, 0.0, 0.0, 2.0) - half) < five);
  CHECK(std::fabs(field_product(0.0, 0.0, 8.0, 0.0)) < five);
  CHECK(std::fabs(field_product(0.0, 0.0, 0.0, 4.0)) < five);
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
// cells round. A millisecond before it the field is within its steepest slope, 21 a cell (3 over
// the least deviation 0.289, twice: the noise's own and the division's), of the start's.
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
            21.0 * cells * 1e-3 / gfx::k_water_period_s + 1e-9);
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
// after its table, into the material two entries before the table's first, with the wind now and
// the load's cells, so the pattern never jumps. Under the onset the drawn sea stands still as the
// wind moves from 0.3 to 0.4 m/s and a body without the paws is not redrawn; one with them is.
TEST_CASE("water gusts: a live wind rewrites the word and never the pattern's cells") {
  constexpr u32 table_entry = 8;  // the table's first entry; the water material is entry 6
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
  water_wind_frame(with, 0.0, uploads, light);
  REQUIRE(uploads.size() == 2u);
  CHECK(uploads[0].bytes == sizeof(with[0].load_waves));
  CHECK_FALSE(uploads[1].surface);
  CHECK(uploads[1].bytes == 4u);
  CHECK(uploads[1].offset == u64{table_entry - 2} * sizeof(gfx::ResolveMaterial) +
                                 gfx::k_water_gust_word_offset);
  CHECK(word_in(uploads[1]) == gfx::water_gust_word(0.3, 0.3, gfx::water_gust_cells(0.3)));
  water_wind_frame(with, 0.0, uploads, light);
  CHECK(uploads.empty());  // nothing moved
  water_wind_frame(with, 0.0, uploads, more);
  REQUIRE(uploads.size() == 2u);
  CHECK(word_in(uploads[1]) == gfx::water_gust_word(0.4, 0.3, gfx::water_gust_cells(0.3)));
  water_wind_frame(without, 0.0, uploads, light);
  CHECK(uploads.size() == 1u);
  water_wind_frame(without, 0.0, uploads, more);
  CHECK(uploads.empty());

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
}

// **The resolve's own reading** (water.slang), on a GPU at 5 and 20 mm a pixel: three materials
// over one table, without the ripples' bit, with it, and with the paws, and a fourth with the paws
// over the table at a tenth, whose bands hold too little of the slope, so the lobe has the rest;
// by the branch's function for a body with no surface record and by the one for a lifted body. The
// bounds are float's. The field's place, under 10 cells, carries four roundings, 2.4e-6 of a cell,
// times its steepest slope both ways, 42: 1e-4 of g, so under 2e-4 of the share and 4e-6 of the
// slope variance at 1 m/s. A band's phase is six roundings of its cycles at the place and
// at the clock, and its slope moves by at most four times that of a k (the envelope is under 1.65
// sqrt(2) and its own slope an eighth of the carrier's). The bits must show: somewhere two
// materials' normals differ, in the reference, by more than twice the bound, so no one reading
// could pass for the other.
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
  constexpr u32 materials = 4;
  constexpr u32 stride = 2 + gfx::k_water_wave_entries;
  gfx::WaterWave waves[materials][gfx::k_water_waves];
  std::vector<gfx::ResolveMaterial> table(materials * stride);
  std::vector<gfx::WaterSurface> surfaces(materials);
  const u32 word = word_of(1.0, 0.3);
  for (u32 m = 0; m < materials; ++m) {
    gfx::water_spectrum(1.0, 50.0, shading.direction, shading.seed, waves[m], true, true);
    if (m == 3)
      for (gfx::WaterWave& wave : waves[m])
        wave.amplitude *= 0.1f;
    gfx::set_water_material(table[m * stride], shading);
    gfx::set_water_spectrum(table[m * stride], &table[m * stride + 2], waves[m], m > 0);
    if (m > 1) REQUIRE(gfx::set_water_gusts(table[m * stride], word));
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
    for (const gfx::WaterWave& wave : waves[m]) {
      const f64 k = static_cast<f64>(wave.k);
      const f64 slope =
          static_cast<f64>(wave.amplitude) * k + std::fabs(static_cast<f64>(wave.steepness));
      const f64 cycles = r * k / 6.283185307179586 + static_cast<f64>(wave.cycles) * t / 1024.0;
      const f64 phase = 6.283185307179586 * 6.0 * (cycles + 1.0) / 16777216.0;
      w.bound += 4.0 * slope * (phase + (w.gust.on ? 2e-4 : 0.0));
    }
    return w;
  };
  f64 capillary_shows = 0.0;  // the largest difference over the bound, material 1 from 0
  f64 paws_show = 0.0;        // and material 2 from 1
  f64 lobe_shows = 0.0;       // material 3's slope variance past its bands'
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
          std::fabs(static_cast<f64>(g.y) - w.gust.share) > 2e-4 ||
          std::fabs(static_cast<f64>(g.z) - w.gust.slope2) > 4e-6)
        ++gust_off;
      for (u32 path = 0; path < 2; ++path) {
        const Vec4 n = out[3 * i + 1 + path];
        const f64 got[3] = {static_cast<f64>(n.x), static_cast<f64>(n.y), static_cast<f64>(n.z)};
        f64 most = 0.0;
        for (u32 c = 0; c < 3; ++c)
          most = std::max(most, std::fabs(got[c] - w.n[c]));
        worst = std::max(worst, most / w.bound);
        if (!(most <= w.bound)) ++far_off[path];
        if (!(std::fabs(static_cast<f64>(n.w) - w.dropped) <= 1e-5)) ++lobe_off[path];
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
                                              << "; the thin table's lobe " << lobe_shows);
  CHECK(capillary_shows > 2.0);
  CHECK(paws_show > 2.0);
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

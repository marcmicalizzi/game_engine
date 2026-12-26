// A detail map's rule with no device (R468; renderer.md, "A detail map"; normal-filtering.md, "A
// second set over the first"): what is drawn and what is handed to the roughness sum to the map's
// mean square at every footprint, the fade has no corner, and a material the record's word is not
// free on refuses it. The shader is held to the same mirror in detail_map_shading_tests.cpp.
#include "detail_map_reference.h"

#include <domain/gfx/visibility_resolve.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <vector>

using namespace engine;

namespace {

// A material's record as its 32 words, so that two are compared to the bit.
using RecordWords = std::array<u32, sizeof(gfx::ResolveMaterial) / sizeof(u32)>;
RecordWords words_of(const gfx::ResolveMaterial& material) {
  RecordWords words;
  std::memcpy(words.data(), &material, sizeof(material));
  return words;
}
bool same_record(const gfx::ResolveMaterial& a, const gfx::ResolveMaterial& b) {
  return words_of(a) == words_of(b);
}
constexpr std::size_t k_flags_word = offsetof(gfx::ResolveMaterial, flags) / sizeof(u32);
constexpr std::size_t k_offset_word = offsetof(gfx::ResolveMaterial, uv_offset) / sizeof(u32);

// A map's slopes level by level: 16 x 16 at the finest, each coarser texel the mean of its four.
struct SlopeChain {
  std::vector<std::vector<detail_ref::Slope>> levels;
  std::vector<double> means;  // of |s|^2, a level

  SlopeChain() {
    constexpr int k_side = 16;
    std::vector<detail_ref::Slope> finest;
    for (int y = 0; y < k_side; ++y)
      for (int x = 0; x < k_side; ++x) {
        // Two waves and a cell of its own a texel: detail at every scale of the chain, and a mean.
        const double u = 2 * brdf_ref::k_pi * (x + 0.5) / k_side;
        const double v = 2 * brdf_ref::k_pi * (y + 0.5) / k_side;
        const double cell = static_cast<double>((x * 7 + y * 13 + x * y * 5) % 11) / 11.0 - 0.45;
        finest.push_back({0.3 * std::cos(u) + 0.15 * std::sin(4 * v) + 0.2 * cell,
                          0.25 * std::sin(v) + 0.1 * std::cos(2 * u) - 0.15 * cell});
      }
    levels.push_back(finest);
    for (int side = k_side / 2; side >= 1; side /= 2) {
      const std::vector<detail_ref::Slope>& fine = levels.back();
      std::vector<detail_ref::Slope> coarse;
      for (int y = 0; y < side; ++y)
        for (int x = 0; x < side; ++x) {
          detail_ref::Slope mean;
          for (int c = 0; c < 4; ++c) {
            const detail_ref::Slope& s =
                fine[static_cast<size_t>((2 * y + c / 2) * 2 * side + 2 * x + c % 2)];
            mean.x += s.x / 4;
            mean.y += s.y / 4;
          }
          coarse.push_back(mean);
        }
      levels.push_back(coarse);
    }
    for (const std::vector<detail_ref::Slope>& held : levels) {
      double sum = 0;
      for (const detail_ref::Slope& s : held)
        sum += s.square();
      means.push_back(sum / static_cast<double>(held.size()));
    }
  }

  // The slope at a finest texel's place, `at` levels down, blended between two as the sampler does.
  detail_ref::Slope read(int x, int y, double at) const {
    const size_t k = std::min(static_cast<size_t>(at), levels.size() - 2);
    const double t = at - static_cast<double>(k);
    const auto texel = [&](size_t level) {
      const int side = 16 >> level;
      return levels[level][static_cast<size_t>((y >> level) * side + (x >> level))];
    };
    const detail_ref::Slope a = texel(k);
    const detail_ref::Slope b = texel(k + 1);
    return {a.x + t * (b.x - a.x), a.y + t * (b.y - a.y)};
  }
};

}  // namespace

TEST_CASE("detail map: what is drawn and what is lost sum to the map's mean at every footprint") {
  const SlopeChain chain;
  REQUIRE(chain.means.size() == 5);
  const double whole = chain.means[0];
  CHECK(whole > 0.05);
  // The chain does take something away at every level, or the case would hold nothing.
  for (size_t k = 1; k < chain.means.size(); ++k)
    CHECK(chain.means[k] < chain.means[k - 1]);
  for (const double at : {0.0, 0.25, 0.5, 1.0, 1.75, 2.0, 2.5, 3.0, 3.9, 4.0}) {
    for (const double f : {0.0, 0.1, 0.5, 0.9, 1.0}) {
      CAPTURE(at);
      CAPTURE(f);
      const double read_square = detail_ref::level_square(chain.means, at);
      double drawn = 0;
      double lost = 0;
      double least = 1e9;
      for (int y = 0; y < 16; ++y)
        for (int x = 0; x < 16; ++x) {
          const detail_ref::Slope s = chain.read(x, y, at);
          const detail_ref::Laid laid = detail_ref::lay(f, s, whole, read_square);
          drawn += laid.drawn.square() / 256;
          lost += laid.lost / 256;
          // Before the clamp, so that the clamp is shown to take nothing off: M - f m +
          // f (1 - f) |s|^2, and no level's mean is above the finest's.
          least = std::min(least, whole + f * (s.square() - read_square) - laid.drawn.square());
        }
      CHECK(std::abs(drawn + lost - whole) < 1e-12);
      CHECK(least >= -1e-12);
    }
  }
  // Nothing faded and nothing smoothed: nothing lost, which is the path tracer's reading.
  for (int x = 0; x < 16; ++x)
    CHECK(detail_ref::lay(1.0, chain.read(x, 3, 0.0), whole, whole).lost < 1e-12);
}

TEST_CASE("detail map: the fade is whole at its start, gone at its end and has no corner") {
  constexpr double k_start = 1.0 / 128.0;
  constexpr double k_end = 1.0 / 32.0;
  CHECK(detail_ref::share(0.0, k_start, k_end) == 1.0);
  CHECK(detail_ref::share(k_start, k_start, k_end) == 1.0);
  CHECK(detail_ref::share(k_end, k_start, k_end) == 0.0);
  CHECK(detail_ref::share(1.0, k_start, k_end) == 0.0);
  constexpr int k_steps = 4096;
  const double step = 2.0 * k_end / k_steps;
  double before = 1.0;
  double slope_before = 0.0;
  for (int i = 1; i <= k_steps; ++i) {
    const double f = detail_ref::share(i * step, k_start, k_end);
    const double slope = (f - before) / step;
    CHECK(f <= before);
    // A smoothstep's slope is at most 1.5 over the ramp and its second derivative 6 over its square.
    CHECK(slope >= -1.5 / (k_end - k_start) - 1e-6);
    CHECK(std::abs(slope - slope_before) <=
          6.0 * step / ((k_end - k_start) * (k_end - k_start)) + 1e-6);
    before = f;
    slope_before = slope;
  }
}

TEST_CASE("detail map: a lost slope widens the lobe and a flat map leaves the roughness alone") {
  CHECK(detail_ref::roughness(0.4, 1.0, 0.0) == 0.4);
  double before = 0.4;
  for (const double lost : {0.001, 0.01, 0.05, 0.2}) {
    const double r = detail_ref::roughness(0.4, 1.0, lost);
    CHECK(r > before);
    // alpha^2 widens by the lost mean square itself: twice a variance along one axis is the sum of
    // the two axes'.
    CHECK(std::abs(r * r * r * r - (0.4 * 0.4 * 0.4 * 0.4 + lost)) < 1e-12);
    before = r;
  }
}

TEST_CASE("detail map: the record's slope is the shader's, its floor included") {
  for (int x = 0; x <= 255; x += 5) {
    for (int y = 0; y <= 255; y += 5) {
      const double tx = x / 255.0;
      const double ty = y / 255.0;
      const double expected = detail_ref::slope(tx, ty, 1.0).square();
      const f64 packed = gfx::detail_map_slope_square(tx * 2.0 - 1.0, ty * 2.0 - 1.0);
      CHECK(std::abs(packed - expected) <= 1e-12 * (1.0 + expected));
      CHECK(std::isfinite(packed));
    }
  }
  CHECK(gfx::detail_map_slope_square(0.0, 0.0) == 0.0);
}

TEST_CASE("detail map: a black channel has no inverse, and its base's channel is left alone") {
  CHECK(gfx::detail_map_inverse_mean(0.25f) == 4.0f);
  CHECK(gfx::detail_map_inverse_mean(1.0f) == 1.0f);
  CHECK(gfx::detail_map_inverse_mean(0.001f) == 0.0f);
  CHECK(gfx::detail_map_inverse_mean(0.0f) == 0.0f);
}

TEST_CASE("detail map: a material takes a record's index, or says why not and is unchanged") {
  gfx::ResolveMaterial plain;
  CHECK_FALSE(gfx::material_detail_map(plain));
  gfx::ResolveMaterial worn = plain;
  CHECK(gfx::set_detail_map(worn, 70001u, 8.0f) == nullptr);
  CHECK(gfx::material_detail_map(worn));
  CHECK(gfx::detail_map_record_index(worn) == 70001u);
  // The bit and the word, and nothing else.
  worn.flags = plain.flags;
  worn.uv_offset.w = plain.uv_offset.w;
  CHECK(same_record(worn, plain));

  const auto refused = [&](const gfx::ResolveMaterial& material, f32 repeats) {
    gfx::ResolveMaterial tried = material;
    const char* reason = gfx::set_detail_map(tried, 3u, repeats);
    CHECK(same_record(tried, material));
    return reason != nullptr;
  };
  gfx::ResolveMaterial other;
  other.flags = gfx::k_material_water;
  CHECK(refused(other, 8.0f));
  // The bit is a water's own there, and is not read as a detail map.
  other.flags = gfx::k_material_water | gfx::k_material_water_depth_map;
  CHECK_FALSE(gfx::material_detail_map(other));
  other.flags = gfx::k_material_terrain_layers;
  CHECK(refused(other, 8.0f));
  other.flags = 1u << gfx::k_material_foliage_shift;
  CHECK(refused(other, 8.0f));
  gfx::ResolveMaterial masked;
  gfx::set_alpha_mask(masked, 0.5f, 1.0f);
  CHECK(refused(masked, 8.0f));
  gfx::ResolveMaterial pane;
  REQUIRE(gfx::set_transmission(pane, 0.5f));
  CHECK(refused(pane, 8.0f));

  CHECK(refused(plain, 0.0f));
  CHECK(refused(plain, -1.0f));
  CHECK(refused(plain, std::numeric_limits<f32>::quiet_NaN()));
  // The world form's mapping is known modulo one tile alone; the mesh's own form is whole.
  gfx::ResolveMaterial world;
  REQUIRE(gfx::set_projection(world, true, 1000u) == nullptr);
  CHECK(refused(world, 2.5f));
  CHECK(gfx::set_detail_map(world, 3u, 6.0f) == nullptr);
  gfx::ResolveMaterial own;
  REQUIRE(gfx::set_projection(own, false, 1000u) == nullptr);
  CHECK(gfx::set_detail_map(own, 3u, 2.5f) == nullptr);
}

TEST_CASE("detail map: a coated material keeps its coat and takes the index in the z word") {
  gfx::ResolveMaterial coated;
  REQUIRE(gfx::set_clear_coat(coated, 1.0f, 0.1f) == nullptr);
  REQUIRE(gfx::material_coated(coated));
  RecordWords expected = words_of(coated);
  expected[k_flags_word] |= gfx::k_material_detail_map;
  expected[k_offset_word + 2] = 70001u;
  CHECK(gfx::set_detail_map(coated, 70001u, 8.0f) == nullptr);
  CHECK(gfx::material_coated(coated));
  CHECK(gfx::material_detail_map(coated));
  CHECK(gfx::detail_map_record_index(coated) == 70001u);
  // The bit and the word, and nothing else: the coat's strength and roughness are as they were.
  CHECK((words_of(coated) == expected));

  // The coat says which word the index is in, so what would change the answer under an index that
  // is there already is refused whole: a coat laid second, a coat laid again, and the means.
  gfx::ResolveMaterial detailed;
  REQUIRE(gfx::set_detail_map(detailed, 3u, 8.0f) == nullptr);
  for (const gfx::ResolveMaterial& before : {detailed, coated}) {
    gfx::ResolveMaterial tried = before;
    CHECK(gfx::set_clear_coat(tried, 0.5f, 0.3f) != nullptr);
    CHECK(gfx::set_clear_coat(tried, 0.0f, 0.3f) != nullptr);
    CHECK(same_record(tried, before));
  }
  gfx::ResolveMaterial tried = coated;
  CHECK_FALSE(gfx::set_stochastic(tried, Vec3{0.25f, 1.0f, 0.0f}, 0.25f));
  CHECK(same_record(tried, coated));
}

TEST_CASE("detail map: a stochastic material keeps its means and takes the index in the w word") {
  gfx::ResolveMaterial stochastic;
  REQUIRE(gfx::set_stochastic(stochastic, Vec3{0.25f, 1.0f, 0.0f}, 0.25f));
  RecordWords expected = words_of(stochastic);
  CHECK(expected[k_offset_word + 2] == gfx::pack_stochastic_means(Vec3{0.25f, 1.0f, 0.0f}, 0.25f));
  expected[k_flags_word] |= gfx::k_material_detail_map;
  expected[k_offset_word + 3] = 70001u;
  CHECK(gfx::set_detail_map(stochastic, 70001u, 8.0f) == nullptr);
  CHECK((stochastic.flags & gfx::k_material_stochastic) != 0u);
  CHECK(gfx::material_detail_map(stochastic));
  CHECK(gfx::detail_map_record_index(stochastic) == 70001u);
  CHECK((words_of(stochastic) == expected));
}

// The reason is what the load logs once a material, "detail map refused; the material draws without
// it" (`GpuScene::upload_detail_maps`), and the row it leaves is the coated, stochastic one.
TEST_CASE("detail map: a coated and stochastic material is refused with the reason the load logs") {
  gfx::ResolveMaterial both;
  REQUIRE(gfx::set_clear_coat(both, 1.0f, 0.1f) == nullptr);
  REQUIRE(gfx::set_stochastic(both, Vec3{0.25f, 1.0f, 0.0f}, 0.25f));
  const gfx::ResolveMaterial before = both;
  const char* reason = gfx::set_detail_map(both, 70001u, 8.0f);
  REQUIRE(reason != nullptr);
  CHECK(std::strstr(reason, "clear coat") != nullptr);
  CHECK(std::strstr(reason, "stochastic") != nullptr);
  CHECK(same_record(both, before));
  CHECK(gfx::material_coated(both));
  CHECK((both.flags & gfx::k_material_stochastic) != 0u);
  CHECK_FALSE(gfx::material_detail_map(both));
}

// The words spelled out, not asked of the setter's own helper: bit 6 of the flags and the index in
// `uv_offset.w`, whatever else the row holds.
TEST_CASE("detail map: a material with no coat has the record it had byte for byte") {
  gfx::ResolveMaterial moved;
  gfx::set_uv_transform(moved, Vec2{0.25f, 0.5f}, 0.3f, Vec2{2.0f, 3.0f});
  gfx::ResolveMaterial projected;
  REQUIRE(gfx::set_projection(projected, true, 1000u) == nullptr);
  gfx::ResolveMaterial stochastic = moved;
  REQUIRE(gfx::set_stochastic(stochastic, Vec3{0.5f, 0.5f, 0.5f}, 0.5f));
  for (const gfx::ResolveMaterial& before :
       {gfx::ResolveMaterial{}, moved, projected, stochastic}) {
    RecordWords expected = words_of(before);
    expected[k_flags_word] |= 64u;
    expected[k_offset_word + 3] = 5u;
    gfx::ResolveMaterial worn = before;
    REQUIRE(gfx::set_detail_map(worn, 5u, 8.0f) == nullptr);
    CHECK((words_of(worn) == expected));
  }
}

TEST_CASE("detail map: a record read as a material asks for nothing") {
  gfx::DetailMapRecord record;
  record.normal_texture = 7u;
  record.repeats = 12.0f;
  record.slope_square = 0.25f;
  const gfx::ResolveMaterial row = gfx::pack_detail_map_record(record);
  CHECK(row.flags == 0u);
  CHECK_FALSE(gfx::material_detail_map(row));
  const auto back = std::bit_cast<gfx::DetailMapRecord>(row);
  CHECK(back.normal_texture == 7u);
  CHECK(back.repeats == 12.0f);
  CHECK(back.slope_square == 0.25f);
}

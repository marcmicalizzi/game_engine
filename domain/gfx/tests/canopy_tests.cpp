// The canopy's gap law (G250; docs/experiments/grass-shadows-g249.md, "12. The canopy's own
// attenuation (G250)"), with no device: the double-precision mirror against the page's table, which
// was derived from the sources before anything was built, and the f32 form the shader runs
// (gfx::canopy_gap, shaders/canopy.slang operation for operation) against the mirror.
#include "canopy_reference.h"

#include <domain/geometry/cluster_file.h>
#include <domain/gfx/canopy.h>
#include <domain/gfx/sward_card.h>
#include <domain/gfx/visibility_resolve.h>

#include <doctest/doctest.h>

#include <cmath>
#include <initializer_list>

using namespace engine;
namespace ref = engine::gfx::canopy_reference;

namespace {
constexpr double k_deg = 3.14159265358979323846 / 180.0;
}  // namespace

TEST_CASE("gfx: the canopy's extinction coefficient is the page's table") {
  // Section 1's table, k at five elevations for erect (chi 0.5) and spherical (chi 1) leaves,
  // printed to two decimals: each within half the last digit, 0.005, of the table.
  const double elevations[5] = {10.0, 20.0, 30.0, 53.0, 60.0};
  const double erect[5] = {3.33, 1.63, 1.05, 0.53, 0.45};
  const double spherical[5] = {2.88, 1.46, 1.00, 0.63, 0.58};
  for (int i = 0; i < 5; ++i) {
    INFO("elevation " << elevations[i]);
    const double a = ref::extinction(elevations[i] * k_deg, 0.5);
    const double b = ref::extinction(elevations[i] * k_deg, 1.0);
    CHECK(std::abs(a - erect[i]) <= 0.005);
    CHECK(std::abs(b - spherical[i]) <= 0.005);
  }
  // Spherical leaves are the 0.5 / sin(beta) the ground bake uses: Campbell's constants give D =
  // 2.0013 at chi 1, so k sin(beta) = 0.49968, within 0.001 of a half at every elevation.
  for (double deg = 5.0; deg <= 90.0; deg += 5.0) {
    const double k_sin = ref::extinction(deg * k_deg, 1.0) * std::sin(deg * k_deg);
    CHECK(std::abs(k_sin - 0.5) <= 0.001);
  }
}

TEST_CASE("gfx: the canopy's sunlit share under a leaf area of one is the page's") {
  // Section 1's "sunlit share at L = 1" column (chi 0.5, Omega 1), to two decimals.
  const double elevations[5] = {10.0, 20.0, 30.0, 53.0, 60.0};
  const double share[5] = {0.04, 0.20, 0.35, 0.59, 0.64};
  for (int i = 0; i < 5; ++i) {
    INFO("elevation " << elevations[i]);
    CHECK(std::abs(ref::gap(1.0, 1.0, 0.5, elevations[i] * k_deg, 1.0) - share[i]) <= 0.005);
  }
}

// G316 (docs/experiments/grass-sward.md, "How a kind's leaves lean (G316)"): the table the two laws
// read a kind's lean from, every row found again from the law in double. A row is ten digits typed,
// in f32, so within 1e-7 of itself relative; the flattest row's `across` has the largest slope in
// `up`, under 1.5.
TEST_CASE("gfx: every lean a kind may declare is one canopy for both laws") {
  const double stand_in = gfx::canopy_denominator(static_cast<double>(gfx::k_canopy_chi));
  for (u32 code = 0; code <= geometry::k_leaf_leans; ++code) {
    CAPTURE(code);
    const gfx::CanopyLean& lean = gfx::k_canopy_lean[code];
    const double chi = code == 0u ? static_cast<double>(gfx::k_canopy_chi)
                                  : 0.25 * std::pow(2.0, (static_cast<double>(code) - 1.0) / 4.0);
    const double d = gfx::canopy_denominator(chi);
    const double up = ref::extinction(90.0 * k_deg, chi);  // the projection straight up
    CHECK(std::abs(static_cast<double>(lean.chi) - chi) <= 1e-7 * chi);
    CHECK(std::abs(static_cast<double>(lean.d_share) - stand_in / d) <= 2e-7);
    CHECK(std::abs(static_cast<double>(lean.up) - up) <= 1e-7);
    CHECK(std::abs(static_cast<double>(lean.across) - std::sqrt(1.0 - up * up)) <= 2e-7);
    // The container's step is the same row: the engine's chi, to the bit.
    if (code != 0u) CHECK(geometry::k_leaf_lean_chi[code] == lean.chi);
    // The leaf area the renderer hands over is over the undeclared canopy's denominator, and the
    // row takes it to the kind's: the gap is the mirror's at the kind's chi. `canopy_gap is the
    // mirror in f32` has the bound; one more rounded product is inside its margin of six.
    const f32 lai_over_d = static_cast<f32>(2.5 / stand_in);
    for (const double deg : {10.0, 30.0, 60.0, 90.0}) {
      CAPTURE(deg);
      const double want = ref::gap(2.5, 1.0, chi, deg * k_deg, 0.75);
      const f32 got = gfx::canopy_gap(lai_over_d * lean.d_share, lean.chi,
                                      static_cast<f32>(std::sin(deg * k_deg)), 0.75f);
      CHECK(std::abs(static_cast<double>(got) - want) <= 3e-5 * want + 1e-7);
    }
  }
  // Nothing declared, and the engine's own chi declared, are the constants both laws had.
  for (const u32 code : {0u, 5u}) {
    CAPTURE(code);
    CHECK(gfx::k_canopy_lean[code].chi == gfx::k_canopy_chi);
    CHECK(gfx::k_canopy_lean[code].d_share == 1.0f);
    CHECK(gfx::k_canopy_lean[code].up == gfx::k_sward_card_up);
    CHECK(gfx::k_canopy_lean[code].across == gfx::k_sward_card_across);
  }
}

TEST_CASE("gfx: a kind's lean keeps its step through the container's word and the material's") {
  CHECK(geometry::leaf_lean_code(0.0f) == 0u);
  CHECK(geometry::leaf_lean_code(-1.0f) == 0u);
  CHECK(geometry::leaf_lean_code(0.01f) == 1u);
  CHECK(geometry::leaf_lean_code(100.0f) == geometry::k_leaf_leans);
  CHECK(geometry::leaf_lean_code(gfx::k_canopy_chi) == 5u);
  CHECK(geometry::leaf_lean_code(0.52f) == 5u);  // the nearest by ratio: the middle is at 0.545
  CHECK(geometry::leaf_lean_code(0.56f) == 6u);
  // What shares each word: a masked, two-sided leaf that transmits; a mapped foliage material.
  const u32 word =
      geometry::alpha_word_with_foliage(geometry::encode_alpha_word(1, true, 0.5f), 0.8f, 0.2f);
  gfx::ResolveMaterial before{};
  before.flags = gfx::k_material_mipped | gfx::k_material_normal_rg | gfx::k_material_alpha_mask;
  gfx::set_foliage_optics(before, 0.8f, 0.2f);
  for (u32 code = 0; code <= geometry::k_leaf_leans; ++code) {
    CAPTURE(code);
    if (code != 0u) CHECK(geometry::leaf_lean_code(geometry::k_leaf_lean_chi[code]) == code);
    const u32 with = geometry::alpha_word_with_lean(word, code);
    CHECK(geometry::alpha_word_lean(with) == code);
    CHECK(geometry::alpha_word_with_lean(with, 0u) == word);  // nothing else of it moved
    // Foliage optics written after it keep it, as the materials' packs write them.
    CHECK(geometry::alpha_word_lean(geometry::alpha_word_with_foliage(with, 0.1f, 0.0f)) == code);
    gfx::ResolveMaterial after = before;
    gfx::set_leaf_lean(after, code);
    CHECK(gfx::leaf_lean(after) == code);
    CHECK((after.flags & ~gfx::k_material_leaf_flags) == before.flags);
  }
  // The bits are a terrain layer's and live water's too: neither class is ever written.
  for (const u32 marker : {gfx::k_material_water, gfx::k_material_terrain_layers}) {
    gfx::ResolveMaterial other{};
    other.flags = marker;
    gfx::set_leaf_lean(other, 9u);
    CHECK(other.flags == marker);
  }
  // The load's order: the lean first, the kind's marker after it (GpuScene's upload). No record
  // ends as a leaf's and a water's, a root's or a layer's at once, whatever lean its source had.
  for (u32 code = 1; code <= geometry::k_leaf_leans; ++code) {
    CAPTURE(code);
    gfx::ResolveMaterial water{};
    gfx::set_leaf_lean(water, code);
    CHECK(gfx::leaf_lean(water) == code);  // a leaf's until the marker
    gfx::set_water_material(water, gfx::WaterShading{});
    CHECK(water.flags == gfx::k_material_water);
    water.flags |= gfx::k_material_water_live;  // the water's own meaning of one of the four
    CHECK(gfx::leaf_lean(water) == 0u);
    gfx::ResolveMaterial root{};
    gfx::set_leaf_lean(root, code);
    gfx::set_terrain_root(root, 7u);
    CHECK(gfx::leaf_lean(root) == 0u);
    gfx::ResolveMaterial layer{};
    gfx::set_leaf_lean(layer, code);
    gfx::set_terrain_layer(layer, gfx::TerrainLayerFields{});
    CHECK((layer.flags & gfx::k_material_terrain_flags) == 0u);
  }
}

TEST_CASE("gfx: canopy_gap is the mirror in f32") {
  // The shader's rearranged form, run in f32 as the GPU runs it, against the cotangent form in
  // double, over the leaf areas a sward's forms carry (canopy LAI 1.5 to 4, flora.md) and past
  // them, every depth share, and the sun from 2 degrees to the zenith. The bound: tau is about
  // eight rounded f32 operations (each within half an ulp, 6e-8 relative), so it is within 5e-7 of
  // itself relative; exp turns that into T * tau * 5e-7, and wherever T is above 1e-7 tau is
  // below 16.2, so under 1e-5 T, with exp's own two ulps 3e-5 T; below 1e-7 (a deep point at a
  // grazing sun, where f32 may underflow to 0) the absolute 1e-7 holds it. The denominator is the
  // renderer's, computed in double and rounded once.
  u32 compared = 0;
  for (const double chi : {0.5, 1.0, 2.0}) {
    const double d = gfx::canopy_denominator(chi);
    for (const double lai : {0.5, 1.5, 2.5, 4.0, 8.0}) {
      const f32 lai_over_d = static_cast<f32>(lai / d);
      for (double deg = 2.0; deg <= 90.0; deg += 4.0) {
        const f32 sin_beta = static_cast<f32>(std::sin(deg * k_deg));
        for (const double above : {0.0, 0.1, 0.25, 0.5, 0.75, 1.0}) {
          const double want = ref::gap(lai, 1.0, chi, deg * k_deg, above);
          const f32 got =
              gfx::canopy_gap(lai_over_d, static_cast<f32>(chi), sin_beta, static_cast<f32>(above));
          INFO("chi " << chi << ", lai " << lai << ", elevation " << deg << ", above " << above);
          CHECK(std::abs(static_cast<double>(got) - want) <= 3e-5 * want + 1e-7);
          compared += 1;
        }
      }
    }
  }
  CHECK(compared == 3u * 5u * 23u * 6u);
}

TEST_CASE("gfx: canopy_gap keeps a tip's sun, and a sun in the plane reaches no depth") {
  // The ends the resolve relies on: a share of 0 above (a blade's tip), or a leaf area of 0 (the
  // switch off), is exactly 1, so the sun it multiplies keeps its bytes; a sun at or below the
  // canopy's plane reaches no point with leaves above it, and still reaches the tips.
  const f64 denominator = gfx::canopy_denominator(static_cast<f64>(gfx::k_canopy_chi));
  const f32 lai_over_d = static_cast<f32>(2.0 / denominator);
  CHECK(gfx::canopy_gap(lai_over_d, gfx::k_canopy_chi, 0.8f, 0.0f) == 1.0f);
  CHECK(gfx::canopy_gap(0.0f, gfx::k_canopy_chi, 0.8f, 1.0f) == 1.0f);
  CHECK(gfx::canopy_gap(lai_over_d, gfx::k_canopy_chi, 0.0f, 0.5f) == 0.0f);
  CHECK(gfx::canopy_gap(lai_over_d, gfx::k_canopy_chi, -0.3f, 0.5f) == 0.0f);
  CHECK(gfx::canopy_gap(lai_over_d, gfx::k_canopy_chi, -0.3f, 0.0f) == 1.0f);
  // Deeper is darker, and a lower sun is darker at the same depth.
  const f32 shallow = gfx::canopy_gap(lai_over_d, gfx::k_canopy_chi, 0.8f, 0.25f);
  const f32 deep = gfx::canopy_gap(lai_over_d, gfx::k_canopy_chi, 0.8f, 0.75f);
  const f32 low_sun = gfx::canopy_gap(lai_over_d, gfx::k_canopy_chi, 0.2f, 0.25f);
  const bool deeper_darker = deep < shallow;
  const bool lower_darker = low_sun < shallow;
  CHECK(deeper_darker);
  CHECK(lower_darker);
}

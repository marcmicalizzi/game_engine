// The canopy's gap law (G250; docs/experiments/grass-shadows-g249.md, "12. The canopy's own
// attenuation (G250)"), with no device: the double-precision mirror against the page's table, which
// was derived from the sources before anything was built, and the f32 form the shader runs
// (gfx::canopy_gap, shaders/canopy.slang operation for operation) against the mirror.
#include "canopy_reference.h"

#include <domain/gfx/canopy.h>
#include <domain/gfx/cluster_cull.h>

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

TEST_CASE("gfx: a mesh's own canopy less its drawn blades is the whole law beside their shadows") {
  // G304 (the page, "What the mend took"). Where the drawn blades cast, their own shadows leave a
  // base exp(-k drawn) of the sun on average and the law takes the rest, so the product is the
  // whole canopy's law: for the measured kinds (grass-kinds.md, section 6: drawn against canopy) at
  // the page's 53 degrees and two others. The bound is the f32 case's above, and one rounding more
  // in `canopy_leaf_area`'s subtraction: at 20 degrees its 3e-7 of the area is 1e-6 of T, inside.
  struct Kind {
    double drawn;
    double canopy;
  };
  const f64 d = gfx::canopy_denominator(static_cast<f64>(gfx::k_canopy_chi));
  const f32 scene = static_cast<f32>(2.5 / d);
  for (const Kind kind : {Kind{3.53, 4.0}, Kind{2.40, 4.0}, Kind{0.19, 4.0}, Kind{0.24, 2.0}}) {
    const gfx::CanopyArea area = gfx::canopy_area(kind.drawn, kind.canopy);
    for (const double deg : {20.0, 53.0, 90.0}) {
      INFO("drawn " << kind.drawn << " of " << kind.canopy << ", elevation " << deg);
      const f32 sin_beta = static_cast<f32>(std::sin(deg * k_deg));
      const auto law = [&](f32 cast) {
        return static_cast<double>(gfx::canopy_gap(gfx::canopy_leaf_area(area, scene, cast),
                                                   gfx::k_canopy_chi, sin_beta, 1.0f));
      };
      const double whole = ref::gap(kind.canopy, 1.0, 0.5, deg * k_deg, 1.0);
      const double undrawn = ref::gap(kind.canopy - kind.drawn, 1.0, 0.5, deg * k_deg, 1.0);
      const double blades = ref::gap(kind.drawn, 1.0, 0.5, deg * k_deg, 1.0);
      CHECK(std::abs(law(0.0f) - whole) <= 3e-5 * whole + 1e-7);
      CHECK(std::abs(law(1.0f) - undrawn) <= 3e-5 * undrawn + 1e-7);
      CHECK(std::abs(blades * law(1.0f) - whole) <= 3e-5 * whole + 1e-7);
    }
  }
  // Drawn past its canopy: the canopy is what is drawn, so the law where nothing casts is what the
  // blades' own shadows leave where they do; and nothing undrawn, so there it takes nothing more.
  const gfx::CanopyArea over = gfx::canopy_area(4.5, 4.0);
  CHECK(over.whole == gfx::canopy_area(0.0, 4.5).whole);
  CHECK(over.undrawn == 0.0f);
  CHECK(gfx::canopy_leaf_area(over, scene, 1.0f) == 0.0f);
  // A mesh that states no canopy takes the scene's number, whatever casts.
  const gfx::CanopyArea none = gfx::canopy_area(1.0, 0.0);
  CHECK(none.whole == 0.0f);
  CHECK(none.undrawn == 0.0f);
  CHECK(gfx::canopy_leaf_area(none, scene, 0.0f) == scene);
  CHECK(gfx::canopy_leaf_area(none, scene, 1.0f) == scene);
}

TEST_CASE("gfx: the near casters' test takes a field kind inside the radius and nothing else") {
  // One function for the top level's mask, the coarser caster cut and the canopy's law (G304;
  // scene.slang, `near_field_caster`, whose mirror this is). Strictly inside, by the origin.
  constexpr u32 field = gfx::k_instance_untraced | gfx::k_instance_shadow_rest;
  const Vec3 at{3.0f, 0.0f, 4.0f};  // 5 m, exactly in f32
  CHECK(gfx::near_field_caster(field, 5.5f, at));
  CHECK_FALSE(gfx::near_field_caster(field, 5.0f, at));
  CHECK_FALSE(gfx::near_field_caster(field, 4.5f, at));
  CHECK_FALSE(gfx::near_field_caster(field, 0.0f, Vec3{}));  // off: not even at the eye
  CHECK_FALSE(gfx::near_field_caster(gfx::k_instance_untraced, 5.5f, at));  // a water surface
  CHECK_FALSE(gfx::near_field_caster(gfx::k_instance_shadow_rest, 5.5f, at));
  CHECK_FALSE(gfx::near_field_caster(0u, 5.5f, at));
}

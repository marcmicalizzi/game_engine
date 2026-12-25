// The sky mirror's luminance straight overhead against the standard clear sky of low turbidity
// (R529), with no device. The sky's light on level ground is held to published models by
// sky_balance_tests.cpp; no direction of the sky was, and a zenith four times too dim stood on a
// page for it (docs/experiments/clear-sky-zenith-grounding.md, "Where the figures stand"). Here the
// mirror (sky_reference.h, which is sky.slang in double) gives its zenith with the sun 30, 50, 66
// and 70 degrees up at turbidities of 1.6 and 2, in the two forms it has: marched from the eye with
// no sky-view table, which is the model, and from the sky-view table, which is what a frame draws.
// Each is held to
//
// - a floor that needs no source: what the air scatters once, dimmed by all of the air twice;
// - Darula and Kittler 2002, "CIE General Sky Standard Defining Luminance Distributions" (eSim):
//   the zenith of the standard's clear sky of low turbidity, its type 12, by the sun's height and
//   the luminous turbidity;
//
// and the table's zenith is held to the march's. Beside these bounds the marched zenith is held to
// its own figure of 2026-12-25 at each of the eight points (`k_pinned_zeniths`).
//
// The relation and its constants are the page's (clear-sky-zenith-grounding.md, "What published
// skies give"), which says how the paper was read. The bounds are reasoned from how far the
// publication is from itself and from the marches' own steps, take nothing from what the mirror
// gives, and are not rounded; each is argued where it stands below. **None is fitted to the mirror,
// so one that fails is a finding about the model and not a bound to widen**: where the tree's
// formulas, summed by hand, fall against each is on the page (clear-sky-zenith-grounding.md, "What a
// test holds"). The zenith over the sky's light on level ground is not held here: the page has what
// was found of it ("What is not known").
#include "sky_reference.h"

#include <domain/gfx/sky.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <string>

using namespace engine;
namespace sref = engine::sky_ref;

namespace {

constexpr f64 k_pi64 = 3.14159265358979323846;
constexpr f64 k_rad = k_pi64 / 180.0;
constexpr f64 k_sun_lux = static_cast<f64>(gfx::k_sky_sun_lux);  // lux in one sun unit

// domain/sky's `earth_atmosphere` at a turbidity (sky.md, "The air"), written out as
// sky_balance_tests.cpp writes it: `gfx` is below the sky capability and its tests cannot link it.
// The region's albedo is the scene schema's default, 0.3; no moon, the eye at the tables' lowest
// height, the sun towards +x.
gfx::SkyParams clear_air(f64 turbidity, f64 sun_elevation_deg) {
  const f64 depth = std::max((turbidity - 1.0) * 13.558e-3 * 8.0, 4.40e-3 * 1.2);
  const f32 ext_r = static_cast<f32>(depth * std::pow(680.0 / 550.0, -0.8) / 1.2);
  const f32 ext_g = static_cast<f32>(depth / 1.2);
  const f32 ext_b = static_cast<f32>(depth * std::pow(440.0 / 550.0, -0.8) / 1.2);
  gfx::SkyParams p;
  p.rayleigh = Vec4{5.802e-3f, 13.558e-3f, 33.1e-3f, 8.0f};
  p.mie_extinction = Vec4{ext_r, ext_g, ext_b, 0.76f};
  p.mie_scattering = Vec4{ext_r * 0.9f, ext_g * 0.9f, ext_b * 0.9f, 1.2f};
  p.ozone = Vec4{0.650e-3f, 1.881e-3f, 0.085e-3f, 25.0f};
  p.radii = Vec4{6360.0f, 6460.0f, 15.0f, 0.0f};
  p.ground_albedo = Vec4{0.3f, 0.3f, 0.3f, 0.0f};
  p.local_albedo = Vec4{0.3f, 0.3f, 0.3f, 0.0f};
  const f64 el = sun_elevation_deg * k_rad;
  p.sun = Vec4{static_cast<f32>(std::cos(el)), static_cast<f32>(std::sin(el)), 0.0f, 4.65e-3f};
  p.sun_illuminance = Vec4{1.0f, 1.0f, 1.0f, 0.0f};
  p.moon = Vec4{0.0f, -1.0f, 0.0f, 4.52e-3f};
  p.camera = Vec4{0.0f, 1.7f, 0.0f, gfx::k_sky_min_altitude_km};
  p.celestial_x = Vec4{1.0f, 0.0f, 0.0f, 0.0f};
  p.celestial_y = Vec4{0.0f, 1.0f, 0.0f, 0.0f};
  p.celestial_z = Vec4{0.0f, 0.0f, 1.0f, 0.0f};
  p.flags = gfx::k_sky_sun_disc;
  p.view_count = 1;
  return p;
}

// ---- the mirror's two forms --------------------------------------------------------------------

// The mirror's own march from the eye to the top of the air, no sky-view table between; 48 steps,
// as sky_balance_tests.cpp takes.
sref::Dvec3 marched_radiance(const sref::Sky& s, const sref::Tables& tables, sref::Dvec3 dir) {
  const f64 h = s.altitude;
  const f64 r = s.bottom + h;
  const f64 t_max = sref::distance_to_top(s.bottom, s.top, r, h, dir.y);
  sref::Dvec3 radiance{};
  sref::Dvec3 throughput = sref::splat(1.0);
  sref::march(s, tables, r, h, dir, t_max, 48, radiance, throughput);
  return radiance;
}

// The zenith by the sky-view table: the mean of its top row. No texel is overhead. The row is a
// ring 1.7 degrees round the zenith, brightest towards the sun, and the lookup for the exact zenith
// returns the ring at azimuth 0; the ring's mean is the zenith's to second order in its radius.
f64 table_zenith(const sref::Tables& tables) {
  const sref::Table& view = tables.sky_view;
  f64 sum = 0.0;
  for (u32 x = 0; x < view.width; ++x) {
    sum += brdf_ref::luminance(sref::rgb(view.at(static_cast<i32>(x), 0)));
  }
  return k_sun_lux * sum / view.width;
}

// ---- the floor ---------------------------------------------------------------------------------

// The least the zenith can be, cd/m^2: what the molecules and the aerosol scatter once, each point
// of the air lit through all of the air along the sun's slant and seen through all of it overhead.
// A point is lit and seen through no more than that, a flat slant (the depth over the sine) is
// longer than the curved planet's, and the higher orders only add, so it is an inequality with no
// slack owed. It rests on the depths and on the phase functions alone, and the case holds those two
// to an integral of 1 over the sphere before it is used.
f64 floor_luminance(const sref::Sky& s) {
  const f64 thick = s.top - s.bottom;
  const f64 molecules = s.rayleigh_height * (std::exp(-s.altitude / s.rayleigh_height) -
                                             std::exp(-thick / s.rayleigh_height));
  const f64 aerosol =
      s.mie_height * (std::exp(-s.altitude / s.mie_height) - std::exp(-thick / s.mie_height));
  const sref::Dvec3 scattered = s.rayleigh * (molecules * sref::phase_rayleigh(s.sun.y)) +
                                s.mie_scattering * (aerosol * sref::phase_mie(s.sun.y, s.mie_g));
  // The ozone's tent has the area of its half width.
  const sref::Dvec3 depth =
      s.rayleigh * molecules + s.mie_extinction * aerosol + s.ozone * s.ozone_half_width;
  const sref::Dvec3 left = sref::exp3(depth * -(1.0 + 1.0 / s.sun.y));
  return k_sun_lux * brdf_ref::luminance(s.sun_illuminance * scattered * left);
}

// ---- the standard clear sky of low turbidity ---------------------------------------------------
//
// Darula and Kittler 2002, type 12, in the page's notation: h the sun's height, L the zenith in
// kcd/m^2, q = sin(h)^c / cos(h)^d.

f64 standard_q(f64 elevation_deg) {
  const f64 h = elevation_deg * k_rad;
  return std::pow(std::sin(h), 4.43) / std::pow(std::cos(h), 0.74);
}

// L at a luminous turbidity, cd/m^2.
f64 standard_zenith(f64 elevation_deg, f64 luminous_turbidity) {
  const f64 sn = std::sin(elevation_deg * k_rad);
  const f64 kcd = (1.036 * luminous_turbidity + 0.710) * sn +
                  0.7 * (luminous_turbidity + 1.0) * standard_q(elevation_deg) +
                  0.04 * luminous_turbidity;
  return 1.0e3 * kcd;
}

// The luminous turbidity of an air that leaves `beam` of the sun's light: its extinction in light
// over the clean air's, by the paper's formula, over the engine's own light outside the air. The
// air mass is Kasten and Young 1989's, as in sky_balance_tests.cpp.
f64 luminous_turbidity(f64 beam, f64 elevation_deg) {
  const f64 mass = 1.0 / (std::sin(elevation_deg * k_rad) +
                          0.50572 * std::pow(6.07995 + elevation_deg, -1.6364));
  return -std::log(beam) * (9.9 + 0.043 * mass) / mass;
}

// ---- the bounds --------------------------------------------------------------------------------

// **The zenith against the standard's, a factor either way.** The paper states its typical clear
// sky twice, by turbidity and by its light on level ground, and with the sun 66 degrees up the two
// zeniths are 6,310 and 4,690 cd/m^2 (clear-sky-zenith-grounding.md, "What is not known"): 1.345.
// The page's other pair for one air, this relation and Tokyo's measurements, is 1.32 apart. A model
// cannot be asked to agree with the relation better than the relation agrees with itself. **The
// source gives that spread at 66 degrees; holding the zenith to it at 30, 50 and 70 is this test's
// choice and not the source's.** By the page's relations the same two statements are 1.80, 1.53 and
// 1.31 apart there. Nothing is added for the turbidity's mapping: by the beam is what a luminous
// turbidity is.
constexpr f64 k_zenith_factor = 6310.0 / 4690.0;

// **The table against the march, a fiftieth.** Numbers, not a source. The ring is off the zenith by
// a quarter of its radius squared times the brightness's Laplacian, 0.4 % for the aerosol's lobe 20
// degrees from the sun; and the table's 32 steps through an aerosol 1.2 km deep are 1.4 % short by
// the midpoint rule where the march's 48 are 0.6 %.
constexpr f64 k_table_factor = 1.02;

// ---- the mirror's own figures ------------------------------------------------------------------

// **The marched zenith at each point the case checks, cd/m^2: the mirror's own, and no source's.**
// Its formulas summed by hand twice on 2026-12-25, by two scripts written apart, and held so that a
// change of the model shows even inside the published bound. They were never compiled or run here.
// **The builder's first run confirms them, and a difference outside the tolerance is a finding to
// report, not a pin to move quietly.**
struct PinnedZenith {
  f64 turbidity;
  f64 elevation_deg;
  f64 marched;
};
constexpr PinnedZenith k_pinned_zeniths[] = {
    {1.6, 30.0, 1536.0}, {1.6, 50.0, 2547.0}, {1.6, 66.0, 4768.0}, {1.6, 70.0, 6032.0},
    {2.0, 30.0, 1738.0}, {2.0, 50.0, 3091.0}, {2.0, 66.0, 6471.0}, {2.0, 70.0, 8460.0},
};

// Two parts in a thousand, either way: five times the most the two sums stood apart as first run,
// 0.04 %, which was a rounding slip in one of them; mended, they agree to a ten-thousandth of a
// cd/m^2, and the figures above are rounded by under 0.03 %. The table's zenith is up to 0.22 %
// under the march's, past this, so the march alone is pinned.
constexpr f64 k_pin_factor = 1.002;

// The pinned zenith of a point; 0 where it has none, which no zenith is within a factor of.
f64 pinned_zenith(f64 turbidity, f64 elevation_deg) {
  for (const PinnedZenith& pin : k_pinned_zeniths) {
    if (pin.turbidity == turbidity && pin.elevation_deg == elevation_deg) return pin.marched;
  }
  return 0.0;
}

// `got` within a factor of `published`, either way.
void hold(const std::string& what, f64 turbidity, f64 elevation_deg, f64 got, f64 published,
          f64 factor) {
  const f64 ratio = got / published;
  INFO("the sun " << elevation_deg << " degrees up, turbidity " << turbidity << ": " << what << " "
                  << got << " against " << published << ", " << ratio << " of it, held within "
                  << 1.0 / factor << " and " << factor);
  CHECK(ratio > 1.0 / factor);
  CHECK(ratio < factor);
}

}  // namespace

TEST_CASE("sky: the zenith's luminance against the standard clear sky of low turbidity") {
  for (const f64 turbidity : {1.6, 2.0}) {
    // The two tables that are the air's alone, whatever the sun.
    const sref::Sky air = sref::from_params(clear_air(turbidity, 45.0));
    sref::Tables tables;
    tables.transmittance = sref::build_transmittance(air);
    tables.multiscatter = sref::build_multiscatter(air, tables);

    // Both phase functions share out all of the light they scatter: 1 over the sphere, by 4,000
    // midpoints in the cosine. The aerosol's peak is (1 - g)^2 / 2g = 0.038 wide in it, 76 of them,
    // so the rule's own error is far under the thousandth allowed.
    constexpr u32 k_cosines = 4000;
    f64 molecules = 0.0;
    f64 aerosol = 0.0;
    for (u32 i = 0; i < k_cosines; ++i) {
      const f64 nu = 2.0 * (i + 0.5) / k_cosines - 1.0;
      molecules += sref::phase_rayleigh(nu) * 4.0 * k_pi64 / k_cosines;
      aerosol += sref::phase_mie(nu, air.mie_g) * 4.0 * k_pi64 / k_cosines;
    }
    CHECK(std::fabs(molecules - 1.0) < 1.0e-3);
    CHECK(std::fabs(aerosol - 1.0) < 1.0e-3);

    for (const f64 elevation : {30.0, 50.0, 66.0, 70.0}) {
      const sref::Sky s = sref::from_params(clear_air(turbidity, elevation));
      tables.sky_view = sref::build_sky_view(s, tables);

      const sref::Dvec3 up{0.0, 1.0, 0.0};
      const f64 marched = k_sun_lux * brdf_ref::luminance(marched_radiance(s, tables, up));
      const f64 drawn = table_zenith(tables);
      hold("the zenith marched, cd/m^2, and the mirror's own pinned on 2026-12-25", turbidity,
           elevation, marched, pinned_zenith(turbidity, elevation), k_pin_factor);
      hold("the table's zenith against the march's, cd/m^2", turbidity, elevation, drawn, marched,
           k_table_factor);

      const f64 least = floor_luminance(s);
      INFO("the sun " << elevation << " degrees up, turbidity " << turbidity << ": the zenith "
                      << marched << " cd/m^2 marched and " << drawn
                      << " by the table, never under the single scattering's " << least);
      CHECK(marched > least);
      CHECK(drawn > least);

      const f64 beam = brdf_ref::luminance(sref::transmittance_to_light(
          s, tables, s.bottom + s.altitude, s.altitude, s.sun.y));
      const f64 published = standard_zenith(elevation, luminous_turbidity(beam, elevation));
      hold("the zenith marched, cd/m^2, and the standard's", turbidity, elevation, marched,
           published, k_zenith_factor);
      hold("the zenith by the table, cd/m^2, and the standard's", turbidity, elevation, drawn,
           published, k_zenith_factor);
    }
  }
}

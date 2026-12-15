// A lit region's glow in the sky mirror (W350; docs/experiments/city-sky-glow-grounding.md), with
// no device: the mirror's glow (sky_reference.h, which is sky_luts.slang's glow passes in double)
// against a closed form in thin air, linear in its emission and its colour, the shape of a city's
// dome, and the elevation of the sun at which the engine's clear sky gives 16 lux on the level,
// which is where the provider switches a declared glow on (domain/sky sky.h,
// `k_glow_switch_elevation_deg`). The GPU against the mirror is sky_tests.cpp's.

#include "sky_reference.h"

#include <domain/gfx/sky.h>
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>

using namespace engine;
namespace sref = engine::sky_ref;

namespace {

constexpr f64 k_pi64 = 3.14159265358979323846;

// domain/sky's `k_glow_switch_elevation_deg`, which this module cannot include: the case below
// finds the elevation from the mirror and holds the two together.
constexpr f64 k_switch_elevation_deg = -4.0;

// The engine's clear sky, as sky_tests.cpp's `earth` builds it (turbidity 2.5, sky.md), with the
// sun at `sun_el` degrees, no moon, no stars, the eye at the tables' lowest height.
gfx::SkyParams clear_air(f64 sun_el) {
  gfx::SkyParams p;
  p.rayleigh = Vec4{5.802e-3f, 13.558e-3f, 33.1e-3f, 8.0f};
  const f32 ext = static_cast<f32>(1.5 * 13.558e-3 * 8.0 / 1.2);
  const Vec3 mie_ext{ext * 0.8440f, ext, ext * 1.1954f};
  p.mie_extinction = Vec4{mie_ext.x, mie_ext.y, mie_ext.z, 0.76f};
  p.mie_scattering = Vec4{mie_ext.x * 0.9f, mie_ext.y * 0.9f, mie_ext.z * 0.9f, 1.2f};
  p.ozone = Vec4{0.650e-3f, 1.881e-3f, 0.085e-3f, 25.0f};
  p.radii = Vec4{6360.0f, 6460.0f, 15.0f, 0.0f};
  p.ground_albedo = Vec4{0.3f, 0.3f, 0.3f, 0.0f};
  p.local_albedo = Vec4{0.3f, 0.3f, 0.3f, 0.0f};
  const f64 el = sun_el * k_pi64 / 180.0;
  p.sun = Vec4{static_cast<f32>(std::cos(el)), static_cast<f32>(std::sin(el)), 0.0f, 4.65e-3f};
  p.sun_illuminance = Vec4{1.0f, 1.0f, 1.0f, 0.0f};
  p.moon = Vec4{0.0f, -1.0f, 0.0f, 4.52e-3f};
  p.camera = Vec4{0.0f, 1.7f, 0.0f, gfx::k_sky_min_altitude_km};
  p.celestial_x = Vec4{1.0f, 0.0f, 0.0f, 0.0f};
  p.celestial_y = Vec4{0.0f, 1.0f, 0.0f, 0.0f};
  p.celestial_z = Vec4{0.0f, 0.0f, 1.0f, 0.0f};
  p.exposure = Vec4{gfx::k_sky_exposure_auto, 0.0f, 10.0f, 0.5f};
  p.flags = gfx::k_sky_sun_disc;
  p.view_count = 1;
  return p;
}

// A glow of the given colour (its luminance is the caller's) and disc, scaled to nothing: the
// cases read its rows, which are for a unit emission whatever the target.
sref::Glow unit_glow(sref::Dvec3 color, f64 radius_km, f64 uplight, f64 reflectance) {
  sref::Glow g;
  g.color = color;
  g.target = 0.0;
  g.radius = radius_km;
  g.uplight = uplight;
  g.reflectance = reflectance;
  return g;
}

sref::Dvec3 zenith_row(const sref::Tables& t) {
  return sref::glow_row(t, gfx::k_sky_glow_reference_row);
}

}  // namespace

TEST_CASE("sky glow: in thin air the zenith is the ground's radiance times half the depth") {
  // Air a thousandth as thick, no aerosol and no ozone, over a lit plane that fills the view
  // (10^6 km) and only reflects (F = 0, G = 1): every point of the air sees the lower hemisphere at
  // the ground's radiance 1 / pi, and scatters into the zenith the share of Rayleigh's phase
  // function over the hemisphere facing away from the view, which is exactly a half. The zenith
  // from the reference height h0 is then L = tau / (2 pi), tau = beta H (exp(-h0/H) - exp(-100/H))
  // with the air's top 100 km up, to first order in tau.
  //
  // The bound, 1%: the inner quadrature's 4 midpoints in the cosine take the phase function's
  // 1 + cos^2 over [0, 1] as 1.328 for 4/3 (0.39% low); the march's 32 square-law steps put a
  // midpoint error of dt^2 / 24 H^2 on the exponential, about 0.2% where most of tau is (dt near
  // 1.8 km at 8 km up); attenuation and the higher orders are of order tau itself, 1e-4; and the
  // transmittance table's interpolation enters only as a ratio of two lookups, below 1e-4. A glow
  // that lost its 1 / pi, its phase function's normalization or the hemisphere's 2 pi moves the
  // zenith by a factor of 2 or more, far past it.
  gfx::SkyParams p = clear_air(-30.0);
  p.rayleigh = Vec4{5.802e-6f, 13.558e-6f, 33.1e-6f, 8.0f};
  p.mie_scattering = Vec4{0.0f, 0.0f, 0.0f, 1.2f};
  p.mie_extinction = Vec4{0.0f, 0.0f, 0.0f, 0.76f};
  p.ozone = Vec4{};
  const sref::Sky s = sref::from_params(p);
  const sref::Glow g = unit_glow(sref::Dvec3{1.0, 1.0, 1.0}, 1.0e6, 0.0, 1.0);
  const sref::Tables t = sref::build_tables(s, &g);
  const sref::Dvec3 zenith = zenith_row(t);
  const f64 h0 = g.reference_height;
  const f64 big_h = s.rayleigh_height;
  const f64 shape = big_h * (std::exp(-h0 / big_h) - std::exp(-(s.top - s.bottom) / big_h));
  const f64 beta[3] = {s.rayleigh.x, s.rayleigh.y, s.rayleigh.z};
  const f64 got[3] = {zenith.x, zenith.y, zenith.z};
  for (u32 c = 0; c < 3; ++c) {
    const f64 expect = beta[c] * shape / (2.0 * k_pi64);
    const f64 off = std::fabs(got[c] / expect - 1.0);
    MESSAGE("channel " << c << ": " << got[c] << " against " << expect << ", " << off * 100.0
                       << "% off");
    CHECK(off < 0.01);
  }
}

TEST_CASE("sky glow: the rows are linear in the emission and carry its colour channel by channel") {
  const sref::Sky s = sref::from_params(clear_air(-30.0));
  const sref::Glow white = unit_glow(sref::Dvec3{1.0, 1.0, 1.0}, 15.0, 0.15, 0.15);
  const sref::Glow twice = unit_glow(sref::Dvec3{2.0, 2.0, 2.0}, 15.0, 0.15, 0.15);
  const sref::Glow red = unit_glow(sref::Dvec3{1.0 / 0.2126, 0.0, 0.0}, 15.0, 0.15, 0.15);
  const sref::Tables tw = sref::build_tables(s, &white);
  const sref::Tables t2 = sref::build_tables(s, &twice);
  const sref::Tables tr = sref::build_tables(s, &red);
  REQUIRE(tw.glow_rows.texels.size() == t2.glow_rows.texels.size());
  f64 worst_twice = 0.0;
  f64 worst_red = 0.0;
  f64 most_green_blue = 0.0;
  for (usize i = 0; i < tw.glow_rows.texels.size(); ++i) {
    const sref::Dvec4 a = tw.glow_rows.texels[i];
    const sref::Dvec4 b = t2.glow_rows.texels[i];
    const sref::Dvec4 r = tr.glow_rows.texels[i];
    const f64 floor = 1e-300;
    worst_twice = std::max(worst_twice, std::fabs(b.x / std::max(2.0 * a.x, floor) - 1.0));
    worst_twice = std::max(worst_twice, std::fabs(b.z / std::max(2.0 * a.z, floor) - 1.0));
    worst_red = std::max(worst_red, std::fabs(r.x / std::max(a.x / 0.2126, floor) - 1.0));
    most_green_blue = std::max({most_green_blue, std::fabs(r.y), std::fabs(r.z)});
  }
  MESSAGE("twice the emission: " << worst_twice << "; red alone: " << worst_red);
  CHECK(worst_twice < 1e-12);
  CHECK(worst_red < 1e-12);
  CHECK(most_green_blue == 0.0);
  // The zenith is lit at all, and bluer than the white the ground sends up: Rayleigh's lambda^-4.
  const sref::Dvec3 z = zenith_row(tw);
  CHECK(z.y > 0.0);
  CHECK(z.z > z.x);
}

TEST_CASE("sky glow: a city's dome brightens towards its horizon, and the meter sees it") {
  // A 15 km city of turbidity 2.5 (the engine's clear sky), Garstang's F and G of 0.15, from its
  // centre: the ratio of the sky just over the horizon to the zenith, which Posch's index reads
  // (the grounding page sets Berlin's measured dome, about 2 pi, beside it). Printed for the page;
  // the case holds only that the dome rises towards the horizon and stays inside a factor of 4 pi,
  // until a measured city's ratio pins it.
  const sref::Sky s = sref::from_params(clear_air(-30.0));
  sref::Glow g = unit_glow(sref::Dvec3{1.0, 1.0, 1.0}, 15.0, 0.15, 0.15);
  // Berlin's 11.3 mcd/m^2 at the zenith, in sun units per steradian (gfx::k_sky_sun_lux).
  g.target = 11.3e-3 / 128000.0;
  const sref::Tables t = sref::build_tables(s, &g);
  const f64 zenith = brdf_ref::luminance(zenith_row(t));
  // The sky-view rows above the horizon: the highest one stands for the zenith, the lowest for
  // the sky just over the horizon.
  f64 high_y = -1.0;
  f64 low_y = 2.0;
  f64 lowest = 0.0;
  f64 highest = 0.0;
  for (u32 y = 0; y < gfx::k_sky_view_height; ++y) {
    const f64 v = (y + 0.5) / gfx::k_sky_view_height;
    const sref::Dvec3 dir = sref::view_direction(s, s.altitude, 0.0, v);
    if (dir.y <= 0.0) continue;
    const f64 l = brdf_ref::luminance(sref::glow_row(t, gfx::k_sky_glow_view_row + y));
    if (dir.y > high_y) {
      high_y = dir.y;
      highest = l;
    }
    if (dir.y < low_y) {
      low_y = dir.y;
      lowest = l;
    }
  }
  REQUIRE(highest > 0.0);
  const f64 ratio = lowest / highest;
  MESSAGE("a 15 km city: horizon over zenith " << ratio << " (Berlin's about "
                                                << 2.0 * k_pi64 << "); the zenith's unit-emission"
                                                << " luminance " << zenith);
  CHECK(ratio > 1.0);
  CHECK(ratio < 4.0 * k_pi64);
  // The meter: the frame's sums read the sky-view table, so the glow lifts the sky's light on the
  // level by the dome it adds.
  const sref::Tables dark = sref::build_tables(s);
  const sref::Frame lit_frame = sref::frame(s, t);
  const sref::Frame dark_frame = sref::frame(s, dark);
  MESSAGE("sky on the level: " << dark_frame.sky_lux << " lux dark, " << lit_frame.sky_lux
                               << " lux under the glow");
  CHECK(lit_frame.sky_lux > dark_frame.sky_lux);
}

TEST_CASE("sky glow: the lamps switch where the engine's clear sky gives 16 lux") {
  // The provider switches a declared glow on a degree below the sun elevation at which the frame's
  // sums give 16 lux on the level (grounding page, "The switch"): found here by bisection on the
  // mirror's frame, held to domain/sky's constant within 0.05 degrees.
  auto lux_at = [](f64 el) {
    const sref::Sky s = sref::from_params(clear_air(el));
    const sref::Tables t = sref::build_tables(s);
    return sref::frame(s, t).lux;
  };
  f64 above = 0.0;  // the elevation where the level has more than 16 lux
  f64 below = -10.0;
  REQUIRE(lux_at(above) > 16.0);
  REQUIRE(lux_at(below) < 16.0);
  for (u32 i = 0; i < 10; ++i) {
    const f64 mid = 0.5 * (above + below);
    const bool bright = lux_at(mid) > 16.0;
    if (bright) {
      above = mid;
    } else {
      below = mid;
    }
  }
  const f64 found = 0.5 * (above + below);
  MESSAGE("16 lux on the level at a sun elevation of " << found << " degrees (domain/sky holds "
                                                       << k_switch_elevation_deg << ")");
  CHECK(std::fabs(found - k_switch_elevation_deg) < 0.05);
}

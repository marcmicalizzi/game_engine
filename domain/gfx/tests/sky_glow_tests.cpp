// A lit region's glow in the sky mirror (W350; docs/experiments/city-sky-glow-grounding.md), with
// no device: the mirror's glow (sky_reference.h, which is sky_luts.slang's glow passes in double)
// against a closed form in thin air, linear in its emission and its colour, scaled to the zenith it
// declares, and the shape of a city's dome as Posch's ratio. The GPU against the mirror is
// sky_tests.cpp's; the switch's elevation, which needs domain/sky's constant, is the renderer's
// sky_glow_scene_tests.cpp.

#include "sky_reference.h"

#include <domain/gfx/sky.h>
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <vector>

using namespace engine;
namespace sref = engine::sky_ref;

namespace {

constexpr f64 k_pi64 = 3.14159265358979323846;

// The engine's clear sky at a turbidity of 2, the scene schema's default (sky.md, "The air": the
// aerosol's optical depth at 550 nm is (T - 1) times the clean air's 0.108, over a 1.2 km scale
// height, Angstrom 0.8, nine tenths scattered, asymmetry 0.76), with the sun at `sun_el` degrees,
// no moon, no stars, the eye at the tables' lowest height.
gfx::SkyParams clear_air(f64 sun_el) {
  gfx::SkyParams p;
  p.rayleigh = Vec4{5.802e-3f, 13.558e-3f, 33.1e-3f, 8.0f};
  const f32 ext = static_cast<f32>(1.0 * 13.558e-3 * 8.0 / 1.2);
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

// A glow of the given colour (its luminance is the caller's) and disc. The rows are for a unit
// emission whatever the target; the target scales the view and aerial tables.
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

// The level light of a frame's sky alone: the mirror's frame keeps the ground's radiance, the local
// albedo over pi times the light on the level, so the level light is pi times it over the albedo
// (grey here). With the sun 30 degrees down and no moon there is no direct light in it.
f64 level_luminance(const sref::Frame& f, f64 albedo) {
  return brdf_ref::luminance(f.ground) * k_pi64 / albedo;
}

// One above-horizon row of the sky-view table: its direction's sine of elevation and the glow's
// luminance there, for a unit emission.
struct DomeRow {
  f64 mu = 0.0;
  f64 luminance = 0.0;
};

std::vector<DomeRow> dome_rows(const sref::Sky& s, const sref::Tables& t) {
  std::vector<DomeRow> rows;
  for (u32 y = 0; y < gfx::k_sky_view_height; ++y) {
    const f64 v = (y + 0.5) / gfx::k_sky_view_height;
    const sref::Dvec3 dir = sref::view_direction(s, s.altitude, 0.0, v);
    if (dir.y <= 0.0) continue;
    DomeRow r;
    r.mu = dir.y;
    r.luminance = brdf_ref::luminance(sref::glow_row(t, gfx::k_sky_glow_view_row + y));
    rows.push_back(r);
  }
  std::sort(rows.begin(), rows.end(),
            [](const DomeRow& a, const DomeRow& b) { return a.mu < b.mu; });
  return rows;
}

// The horizontal illuminance of a dome the same at every azimuth, E = 2 pi integral of L(mu) mu
// over mu in [0, 1], by the trapezoid over the rows, held flat from the lowest row to the horizon
// and from the highest to the zenith.
f64 level_from_rows(const std::vector<DomeRow>& rows) {
  f64 sum = 0.0;
  f64 mu_prev = 0.0;
  f64 f_prev = 0.0;  // L mu at the horizon
  f64 l_prev = rows.front().luminance;
  for (const DomeRow& r : rows) {
    const f64 f = r.luminance * r.mu;
    sum += 0.5 * (f_prev + f) * (r.mu - mu_prev);
    mu_prev = r.mu;
    f_prev = f;
    l_prev = r.luminance;
  }
  sum += 0.5 * (f_prev + l_prev) * (1.0 - mu_prev);
  return 2.0 * k_pi64 * sum;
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
    const f64 tiny = 1e-300;
    worst_twice = std::max(worst_twice, std::fabs(b.x / std::max(2.0 * a.x, tiny) - 1.0));
    worst_twice = std::max(worst_twice, std::fabs(b.z / std::max(2.0 * a.z, tiny) - 1.0));
    worst_red = std::max(worst_red, std::fabs(r.x / std::max(a.x / 0.2126, tiny) - 1.0));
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

TEST_CASE("sky glow: the tables carry the declared zenith, and the meter the dome's level light") {
  // Berlin's 11.3 mcd/m^2 at the zenith, in sun units per steradian (gfx::k_sky_sun_lux), over a
  // 15 km city, sun 30 degrees down, no moon: the night sky's own glow is zero in this block, so
  // what the tables hold above the horizon is the city's.
  const sref::Sky s = sref::from_params(clear_air(-30.0));
  sref::Glow g = unit_glow(sref::Dvec3{1.0, 1.0, 1.0}, 15.0, 0.15, 0.15);
  g.target = 11.3e-3 / 128000.0;
  const sref::Tables lit = sref::build_tables(s, &g);
  const sref::Tables dark = sref::build_tables(s);
  // 1. The scale makes the reference row the target, to rounding.
  const f64 scale = sref::glow_scale(g, lit);
  const f64 scaled = brdf_ref::luminance(zenith_row(lit)) * scale;
  CHECK(std::fabs(scaled / g.target - 1.0) < 1e-12);
  // 2. The sky-view table's highest row, minus the dark sky's, is the target: that row's elevation
  // is within a degree of the zenith, where a dome that rises a few times towards its horizon
  // changes by well under 1%, and the reference row is marched from the same 10 m. 3% bounds it;
  // a scale read from the wrong row (the horizon's) misses by the dome's whole rise.
  u32 top = 0;
  f64 top_mu = -1.0;
  for (u32 y = 0; y < gfx::k_sky_view_height; ++y) {
    const f64 v = (y + 0.5) / gfx::k_sky_view_height;
    const f64 mu = sref::view_direction(s, s.altitude, 0.0, v).y;
    if (mu > top_mu) {
      top_mu = mu;
      top = y;
    }
  }
  const i32 top_y = static_cast<i32>(top);
  const f64 top_lit = brdf_ref::luminance(sref::rgb(lit.sky_view.at(0, top_y)));
  const f64 top_dark = brdf_ref::luminance(sref::rgb(dark.sky_view.at(0, top_y)));
  const f64 top_off = std::fabs((top_lit - top_dark) / g.target - 1.0);
  MESSAGE("the view table's highest row (mu " << top_mu << "): " << (top_lit - top_dark)
                                              << " for a target of " << g.target << ", "
                                              << top_off * 100.0 << "% off");
  CHECK(top_off < 0.03);
  // 3. The frame's level light rises by the dome's horizontal illuminance: the same integral, the
  // frame's 32 x 64 midpoints over the table against the trapezoid over the table's own rows here.
  // The two quadratures of one smooth dome agree to a few parts in a thousand; 5% bounds it, and a
  // meter that missed the glow rises by nothing.
  const std::vector<DomeRow> rows = dome_rows(s, lit);
  REQUIRE(rows.size() > 2);
  const f64 dome_level = level_from_rows(rows) * scale;
  const f64 rise =
      level_luminance(sref::frame(s, lit), 0.3) - level_luminance(sref::frame(s, dark), 0.3);
  const f64 rise_off = std::fabs(rise / dome_level - 1.0);
  MESSAGE("the level light rises by " << rise << " against the dome's " << dome_level << ", "
                                      << rise_off * 100.0 << "% off");
  CHECK(rise_off < 0.05);
}

TEST_CASE("sky glow: a city's dome brightens towards its horizon, Posch's ratio printed") {
  // Posch's ratio, as the grounding page and its source (Jechow, Kyba and Hoelker) give it: the
  // horizontal illuminance from the dome over the zenith luminance, pi sr for a dome of one
  // luminance everywhere, near 2 pi sr measured clear over Berlin. For a 15 km city at a turbidity
  // of 2, Garstang's F and G of 0.15, from the city's centre. Printed for the page; the case holds
  // what follows from the dome rising towards its horizon: no row darker than the zenith, so the
  // ratio is at least pi. "No darker" allows a part in a thousand, since the highest rows are
  // marched along directions a degree off the reference row's and stop at a different top; the
  // ratio's floor allows twice that. A measured city's ratio would pin it.
  const sref::Sky s = sref::from_params(clear_air(-30.0));
  const sref::Glow g = unit_glow(sref::Dvec3{1.0, 1.0, 1.0}, 15.0, 0.15, 0.15);
  const sref::Tables t = sref::build_tables(s, &g);
  const f64 zenith = brdf_ref::luminance(zenith_row(t));
  REQUIRE(zenith > 0.0);
  const std::vector<DomeRow> rows = dome_rows(s, t);
  REQUIRE(rows.size() > 2);
  f64 darkest = rows.front().luminance;
  for (const DomeRow& r : rows)
    darkest = std::min(darkest, r.luminance);
  const f64 ratio = level_from_rows(rows) / zenith;
  MESSAGE("a 15 km city: Posch's ratio " << ratio << " sr (pi is " << k_pi64
                                         << ", Berlin's measured about " << 2.0 * k_pi64
                                         << "); horizon over zenith "
                                         << rows.front().luminance / zenith);
  CHECK(darkest >= zenith * (1.0 - 1e-3));
  CHECK(ratio >= k_pi64 * (1.0 - 2e-3));
}

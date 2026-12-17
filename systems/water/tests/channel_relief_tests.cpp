// The surface over a channel's clasts (docs/subsystems/water.md, "The surface over the clasts";
// roadmap W172): the response a current over a bed of clasts gives its surface, against the limits
// of linear potential flow it must keep; its two bounds; the description's two fields read and
// refused; and the material's packing, which leaves a channel that names no clasts its bytes. No
// device.
#include "channel_fixture.h"

#include <core/math/math.h>
#include <domain/gfx/visibility_resolve.h>
#include <systems/water/channel.h>

#include <doctest/doctest.h>

#include <cmath>
#include <cstring>
#include <string>

using namespace engine;

namespace {

constexpr f64 k_two_pi = 6.283185307179586;

}  // namespace

TEST_CASE("water channel: the clasts' response keeps potential flow's limits") {
  // **The long-wave limit** (kh -> 0): the shallow-water response over a bump, F^2 / (F^2 - 1),
  // with F^2 = U^2 / (g h). At k 0.01 and h 0.1, kh is 1e-3, so cosh and sinh / kh differ from 1
  // by under 1e-6 and the tension's share of G by 7.3e-5 * 1e-4 / 9.81 < 1e-9: 1e-4 is loose.
  {
    const f64 h = 0.1, u = 0.5, k = 0.01;
    const f64 f2 = u * u / (water::k_gravity * h);
    const f64 expected = f2 / (1.0 - f2);  // |F^2 / (F^2 - 1)|, subcritical
    CHECK(water::channel_clast_response(k, h, u) == doctest::Approx(expected).epsilon(1e-4));
  }
  // **Still water stands no wave**: with no current the denominator is G sinh kh / 1e-6.
  CHECK(water::channel_clast_response(k_two_pi / 0.2, 0.1, 0.0) < 1e-6);
  // **A pool's metre hides its stones**: kh is 31 (held at 20), the response e^-20 of a riffle's.
  CHECK(water::channel_clast_response(k_two_pi / 0.2, 1.0, 0.5) < 1e-6);
  // **A riffle carries them**: 10 cm of water at 1 m/s over clasts 10 cm across (the field's
  // wavelength twice that): cosh pi - (G / k U^2) sinh pi = 11.59 - 0.3146 * 11.55 = 7.96, so the
  // surface keeps 0.126 of the bed's relief.
  {
    const f64 k = k_two_pi / 0.2;
    const f64 g_eff = water::k_gravity + water::k_water_surface_tension / water::k_water_density *
                                             k * k;
    const f64 kh = k * 0.1;
    const f64 expected = 1.0 / (std::cosh(kh) - g_eff / k * std::sinh(kh));
    CHECK(water::channel_clast_response(k, 0.1, 1.0) == doctest::Approx(expected).epsilon(1e-12));
    CHECK(expected == doctest::Approx(0.126).epsilon(0.01));
  }
  // **The pole is the current's stationary wave**: at U^2 = G tanh(kh) / k the denominator is 0,
  // and the amplitude is the steepness bound's, never the 1e6 the response is held at.
  {
    const f64 k = k_two_pi / 0.2, h = 0.1;
    const f64 g_eff = water::k_gravity + water::k_water_surface_tension / water::k_water_density *
                                             k * k;
    const f64 u = std::sqrt(g_eff * std::tanh(k * h) / k);
    CHECK(water::channel_clast_response(k, h, u) > 1e3);
    CHECK(water::channel_clast_amplitude_m(0.03, k, h, u) ==
          doctest::Approx(water::k_channel_wave_steepness / k).epsilon(1e-12));
  }
  // **The minimum phase speed** the stationary wave needs, (4 g sigma / rho)^(1/4): the
  // constants' 0.2311 m/s against the published 0.23 for an air-water interface.
  const f64 c_min = std::pow(4.0 * water::k_gravity * water::k_water_surface_tension /
                                 water::k_water_density,
                             0.25);
  CHECK(c_min == doctest::Approx(0.23).epsilon(0.01));
  // **Never more than a quarter of the depth**: 2 cm of water over the same clasts at 1 m/s, where
  // the response is near 1 (the water mantles the stones), keeps 5 mm.
  CHECK(water::channel_clast_amplitude_m(0.03, k_two_pi / 0.2, 0.02, 1.0) <=
        water::k_channel_relief_depth_share * 0.02 + 1e-15);
}

TEST_CASE("water channel: the bed's clasts are both named or neither, and never negative") {
  water::Channel out;
  std::string why;
  scene::WaterChannel named = channel_fixture::step();
  named.bed_sigma_m = 0.03f;
  named.bed_grain_m = 0.1f;
  CHECK_MESSAGE(water::read_channel(named, out, &why), why);
  scene::WaterChannel plain = channel_fixture::step();
  CHECK(plain.bed_sigma_m == 0.0f);
  CHECK(plain.bed_grain_m == 0.0f);
  CHECK_MESSAGE(water::read_channel(plain, out, &why), why);
  const auto refused = [&](scene::WaterChannel c, const char* says) {
    std::string sentence;
    CHECK_FALSE(water::read_channel(c, out, &sentence));
    CHECK_MESSAGE(sentence.find(says) != std::string::npos, sentence);
  };
  scene::WaterChannel half = channel_fixture::step();
  half.bed_sigma_m = 0.03f;
  refused(half, "a bed's clasts need both");
  scene::WaterChannel negative = channel_fixture::step();
  negative.bed_sigma_m = -0.01f;
  negative.bed_grain_m = 0.1f;
  refused(negative, "must not be negative");
}

TEST_CASE("water channel: a bed's clasts mark only a channel's water, and none keeps its bytes") {
  gfx::WaterShading shading;
  gfx::ResolveMaterial channel{};
  gfx::set_water_material(channel, shading);
  channel.flags |= gfx::k_material_water_channel;
  const gfx::ResolveMaterial before = channel;
  // No clasts, or half of them: refused, and the bytes are today's.
  CHECK_FALSE(gfx::set_water_channel_relief(channel, 0.0f, 0.0f));
  CHECK_FALSE(gfx::set_water_channel_relief(channel, 0.03f, 0.0f));
  CHECK_FALSE(gfx::set_water_channel_relief(channel, 0.0f, 0.1f));
  CHECK(std::memcmp(&channel, &before, sizeof(channel)) == 0);
  // A body's water is not a channel's: its amplitude and wavelength are its waves'.
  gfx::ResolveMaterial body{};
  gfx::set_water_material(body, shading);
  const gfx::ResolveMaterial body_before = body;
  CHECK_FALSE(gfx::set_water_channel_relief(body, 0.03f, 0.1f));
  CHECK(std::memcmp(&body, &body_before, sizeof(body)) == 0);
  // Both: the bit, and the two numbers where the branch reads them.
  CHECK(gfx::set_water_channel_relief(channel, 0.03f, 0.1f));
  CHECK((channel.flags & gfx::k_material_water_relief) != 0);
  CHECK(channel.uv_offset.x == 0.03f);
  CHECK(channel.uv_offset.y == 0.1f);
  CHECK((gfx::k_material_water_relief & gfx::k_material_common_flags) == 0);
}

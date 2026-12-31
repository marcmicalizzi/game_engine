// A shadow ray's point on the sun's or the moon's disc (roadmap R455; shaders/sun_disc.slang,
// domain/gfx/sun_disc.h, tests/sun_disc_reference.h; docs/experiments/sun-disc-shadows.md, "The
// sample"). No device: the points are drawn as the light the sky's mirror draws is spread, they lie
// on the disc, a cycle's mean and second moments are the disc's to the bounds the page states, a
// pixel and a frame give the same point always, and the moon's are on its lit part.
#include "sky_reference.h"
#include "sun_disc_reference.h"

#include <domain/gfx/sun_disc.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <limits>

using namespace engine;
namespace dref = engine::sun_disc_ref;
namespace sref = engine::sky_ref;

namespace {

constexpr double k_radius = 4.65e-3;  // radians: the sun's at one astronomical unit
constexpr u32 k_phases = 16;
constexpr u32 k_tile = 24;  // pixels a side

double radical_inverse(u32 i, u32 base) {
  double out = 0.0;
  double scale = 1.0 / static_cast<double>(base);
  for (; i > 0; i /= base, scale /= static_cast<double>(base))
    out += static_cast<double>(i % base) * scale;
  return out;
}

// Frame `phase` of the accumulation's cycle: its own sub-pixel offset plus a half, which is
// Halton(2, 3) at phase + 1 (renderer/view_set.h, `sample_offset`).
u32 word_of(u32 phase, u32 share) {
  return gfx::pack_sun_disc(static_cast<f32>(radical_inverse(phase + 1, 2)),
                            static_cast<f32>(radical_inverse(phase + 1, 3)), share);
}

sref::Dvec3 some_direction() { return brdf_ref::normalize(sref::Dvec3{0.4, 0.8, 0.45}); }

sref::Sky sky_with(sref::Dvec3 sun, sref::Dvec3 moon) {
  sref::Sky sky;
  sky.sun = sun;
  sky.sun_radius = k_radius;
  sky.sun_illuminance = brdf_ref::splat(1.0);
  sky.moon = moon;
  sky.moon_radius = 4.52e-3;
  sky.moon_albedo = 0.12;
  return sky;
}

}  // namespace

// The darkening and the size are the sky's own: the share of the disc's luminance from each ring,
// summed off `sky_ref::sun_disc`, is the cubic the points are drawn by.
TEST_CASE("sun disc: the density is the light the sky draws") {
  const sref::Dvec3 centre = some_direction();
  const sref::Sky sky = sky_with(centre, -centre);
  sref::Dvec3 right, up;
  dref::axes(centre, right, up);
  constexpr u32 k_rings = 20000;
  double total = 0.0;
  for (u32 pass = 0; pass < 2; ++pass) {
    double below = 0.0;  // from the limb inwards: the share whose cosine is below this ring's
    double worst = 0.0;
    for (u32 i = 0; i < k_rings; ++i) {
      const double s = 1.0 - (static_cast<double>(i) + 0.5) / k_rings;
      const sref::Dvec3 dir = dref::direction(centre, right, up, k_radius, {s, 0.0});
      const double light = brdf_ref::luminance(sref::sun_disc(sky, dir));
      REQUIRE(light > 0.0);
      below += light * s;
      if (pass == 0) continue;
      const double inner = 1.0 - (static_cast<double>(i) + 1.0) / k_rings;
      const double mu = std::sqrt(1.0 - inner * inner);
      const double law = mu * mu * (dref::coefficient_a() + dref::coefficient_c() * mu);
      worst = std::max(worst, std::fabs(below / total - law));
    }
    if (pass == 0) total = below;
    if (pass == 1) CHECK(worst < 1.0e-4);
  }
  CHECK(dref::coefficient_a() == doctest::Approx(0.5158095).epsilon(1e-6));
}

TEST_CASE("sun disc: two of Newton's steps are the root") {
  double worst = 0.0;
  for (u32 i = 0; i < 4000; ++i) {
    const double v = (static_cast<double>(i) + 0.5) / 4000.0;
    const double mu = dref::limb_cosine(v);
    CHECK(mu > 0.0);
    CHECK(mu <= 1.0);
    worst = std::max(worst, std::fabs(mu * mu * (dref::coefficient_a() +
                                                 dref::coefficient_c() * mu) -
                                      v));
  }
  CHECK(worst < 1.0e-6);
}

// Over a 24 x 24 tile and a whole cycle: every point on the disc the sky draws; the mean at the
// middle and the second moments the darkened disc's (0.22579 a radius squared on each axis, where an
// even disc has 0.25); and the points past any line across the disc the share of the light there.
// Each pixel's own sixteen are fewer, and are held to the wider bounds the page gives.
TEST_CASE("sun disc: a cycle's points lie on the disc and have its moments") {
  const sref::Dvec3 centre = some_direction();
  const double moment = 0.5 * (1.0 - (0.5 * dref::coefficient_a() + 0.6 * dref::coefficient_c()));
  CHECK(moment == doctest::Approx(0.22579).epsilon(1e-4));
  double x = 0.0, y = 0.0, xx = 0.0, yy = 0.0, xy = 0.0;
  double pixel_mean = 0.0, pixel_moment = 0.0;
  constexpr u32 k_lines = 19;
  u32 past[k_lines] = {};
  u32 outside = 0;
  for (u32 row = 0; row < k_tile; ++row) {
    for (u32 column = 0; column < k_tile; ++column) {
      double px = 0.0, py = 0.0, ps = 0.0;
      for (u32 phase = 0; phase < k_phases; ++phase) {
        const dref::Dvec2 at =
            dref::xi(word_of(phase, gfx::k_sun_disc_whole_share), column, row);
        const dref::Dvec2 p = dref::sun_point(at);
        const sref::Dvec3 dir = dref::sun_direction(centre, k_radius, at, 1.0);
        double s = 0.0;
        sref::Dvec3 across;
        // A hair wider than the disc: a point on the limb itself is on it.
        if (!sref::disc(dir, centre, k_radius * (1.0 + 1e-6), s, across)) ++outside;
        px += p.x;
        py += p.y;
        ps += p.x * p.x + p.y * p.y;
        xx += p.x * p.x;
        yy += p.y * p.y;
        xy += p.x * p.y;
        for (u32 k = 0; k < k_lines; ++k)
          past[k] += p.x < -0.9 + 0.1 * static_cast<double>(k) ? 1u : 0u;
      }
      x += px;
      y += py;
      pixel_mean = std::max(pixel_mean, std::sqrt(px * px + py * py) / k_phases);
      pixel_moment = std::max(pixel_moment, std::fabs(ps / k_phases - 2.0 * moment));
    }
  }
  const double n = k_tile * k_tile * k_phases;
  CHECK(outside == 0u);
  CHECK(std::fabs(x / n) < 2.0e-3);
  CHECK(std::fabs(y / n) < 2.0e-3);
  CHECK(std::fabs(xx / n - moment) < 1.0e-3);
  CHECK(std::fabs(yy / n - moment) < 1.0e-3);
  CHECK(std::fabs(xy / n) < 1.0e-3);
  CHECK(pixel_mean < 0.14);
  CHECK(pixel_moment < 0.07);
  double worst = 0.0;
  for (u32 k = 0; k < k_lines; ++k) {
    worst = std::max(worst, std::fabs(past[k] / n -
                                      dref::lit_past_edge(-0.9 + 0.1 * static_cast<double>(k))));
  }
  CHECK(worst < 6.0e-3);
}

TEST_CASE("sun disc: a straight edge's penumbra has the disc's profile") {
  CHECK(dref::lit_past_edge(-1.0) == doctest::Approx(0.0));
  CHECK(dref::lit_past_edge(0.0) == doctest::Approx(0.5));
  CHECK(dref::lit_past_edge(1.0) == doctest::Approx(1.0));
  // From a tenth of the light to nine tenths is 0.65 of the whole width; an even disc's is 0.69.
  CHECK(dref::lit_past_edge(0.6475) == doctest::Approx(0.9).epsilon(2e-3));
}

// A replay's bytes start here: the turn is integers, pinned, and the word is the frame's alone.
TEST_CASE("sun disc: a pixel and a frame give one point, on every machine") {
  static_assert(gfx::sun_disc_turn(0, 0) == 0u);
  static_assert(gfx::sun_disc_turn(1, 0) == 2386770675u);
  static_assert(gfx::sun_disc_turn(0, 1) == 1328301274u);
  static_assert(gfx::sun_disc_turn(3839, 2159) == 3039757267u);
  // 0 is the middle, and a share of none is it whatever the point.
  CHECK(gfx::pack_sun_disc(0.5f, 0.25f, 0u) == 0u);
  CHECK(gfx::pack_sun_disc(-1.0f, std::numeric_limits<f32>::quiet_NaN(), 1u) ==
        (1u | (1u << 12) | (1u << 24)));
  CHECK(gfx::pack_sun_disc(2.0f, 1.0f, 999u) == (4095u | (4095u << 12) | (255u << 24)));
  CHECK(gfx::pack_sun_disc(0.5f, 0.25f, 16u) == (2048u | (1024u << 12) | (16u << 24)));
  CHECK(dref::share_of(word_of(3, gfx::k_sun_disc_whole_share)) == 1.0);
  // Neighbours have points of their own, and the share moves no pixel's coordinates.
  const u32 narrow = word_of(3, 1u);
  const u32 whole = word_of(3, gfx::k_sun_disc_whole_share);
  const dref::Dvec2 first = dref::xi(narrow, 0, 0);
  u32 same = 0;
  for (u32 p = 1; p < 64; ++p) {
    const dref::Dvec2 at = dref::xi(narrow, p, p * 7);
    CHECK(at.x == dref::xi(whole, p, p * 7).x);
    CHECK(at.y == dref::xi(whole, p, p * 7).y);
    same += at.x == first.x ? 1u : 0u;
  }
  CHECK(same == 0u);
  // The coordinates stay below 1 at the largest word and turn.
  CHECK(gfx::sun_disc_coordinate(4095u, 0xffffffffu) < 1.0f);
}

// **A shadow's edge stays where it is while the disc opens and closes.** At every share a word may
// carry, one frame's points over a tile stand round the disc's middle, within the share of the
// radius: an edge gets wider and does not move. Were the share one of the pixels' turn, a small one
// would give every pixel nearly the frame's one point, and the tile's mean would be 0.97 of a
// radius away. The worst of the sixteen frames is 0.0062 of the opened radius (computed).
TEST_CASE("sun disc: one frame's points stand round the middle at every share of the radius") {
  const sref::Dvec3 centre = some_direction();
  sref::Dvec3 right, up;
  dref::axes(centre, right, up);
  const double radius = std::sin(k_radius);
  for (const u32 share : {1u, 16u, 128u, 255u}) {
    CAPTURE(share);
    double worst = 0.0;
    double furthest = 0.0;
    for (u32 phase = 0; phase < k_phases; ++phase) {
      const u32 word = word_of(phase, share);
      double x = 0.0, y = 0.0;
      for (u32 row = 0; row < k_tile; ++row) {
        for (u32 column = 0; column < k_tile; ++column) {
          const sref::Dvec3 dir = dref::sun_direction(centre, k_radius, dref::xi(word, column, row),
                                                      dref::share_of(word));
          const double px = brdf_ref::dot(dir, right) / radius;
          const double py = brdf_ref::dot(dir, up) / radius;
          x += px;
          y += py;
          furthest = std::max(furthest, std::sqrt(px * px + py * py));
        }
      }
      worst = std::max(worst, std::sqrt(x * x + y * y) / (k_tile * k_tile));
    }
    const double opened = static_cast<double>(share) / 255.0;
    CHECK(worst < 0.02 * opened);
    CHECK(furthest <= opened * (1.0 + 1e-6));
    CHECK(furthest > 0.9 * opened);
  }
}

// The moon's points: evenly over the part the sky draws lit, whose middle stands 4 (1 + c) / (3 pi)
// of a radius towards the sun, c the cosine between the two directions; every one lit in the sky's
// mirror and inside its disc.
TEST_CASE("sun disc: the moon's points are its lit part's") {
  const sref::Dvec3 moon = some_direction();
  sref::Dvec3 right, up;
  dref::axes(moon, right, up);
  constexpr u32 k_side = 64;
  for (const double c : {-1.0, -0.5, 0.0, 0.6}) {
    CAPTURE(c);
    const sref::Dvec3 sun = moon * c + right * std::sqrt(1.0 - c * c);
    const sref::Sky sky = sky_with(sun, moon);
    double x = 0.0, y = 0.0;
    u32 dark = 0;
    for (u32 i = 0; i < k_side; ++i) {
      for (u32 j = 0; j < k_side; ++j) {
        const dref::Dvec2 at{(i + 0.5) / k_side, (j + 0.5) / k_side};
        const dref::Dvec2 p = dref::moon_point(at, c);
        x += p.x;
        y += p.y;
        const sref::Dvec3 dir = dref::moon_direction(moon, sun, sky.moon_radius, at, 1.0);
        dark += sref::moon_disc(sky, dir).x > 0.0 ? 0u : 1u;
      }
    }
    CHECK(dark == 0u);
    // Closed, the disc is its middle, as the word 0 is. By distance and not by cosine, which a
    // point on the limb moves by 1e-5 alone: this point stands at least 0.52 of the radius out,
    // 2.4e-3, and one step of the word's share of it is 9e-6. The bound is under that by
    // thousands, and over what rounding could leave of a unit vector (1e-15) by a million; the
    // arithmetic leaves none.
    const sref::Dvec3 closed = dref::moon_direction(moon, sun, sky.moon_radius, {0.3, 0.7}, 0.0);
    const sref::Dvec3 off = closed - moon;
    CHECK(std::sqrt(brdf_ref::dot(off, off)) < 1.0e-9);
    const double middle = 4.0 * (1.0 + c) / (3.0 * dref::k_pi);
    CHECK(std::fabs(x / (k_side * k_side) - middle) < 1.0e-3);
    CHECK(std::fabs(y / (k_side * k_side)) < 1.0e-3);
  }
}

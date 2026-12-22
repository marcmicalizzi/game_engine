// A sward's card shaded as the blades it stands for (G305, G247; docs/experiments/grass-sward.md,
// "The card's law (G305)"), with no device: the f32 geometry the shader runs (gfx::sward_card_of
// and sward_card_cosines, shaders/sward_card.slang operation for operation) against the leaves
// summed one by one in double, the turn it takes out, the law against the near form's own mean at
// the three suns the sward's steps are measured at (and printed at the ones it is weak at), and
// that it sends the eye no more light than the leaves.
#include "canopy_reference.h"
#include "sward_card_reference.h"

#include <core/math/world.h>
#include <domain/gfx/canopy.h>
#include <domain/gfx/cluster_cull.h>
#include <domain/gfx/sward_card.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <initializer_list>

using namespace engine;
namespace ref = engine::brdf_ref;
namespace leaves = engine::gfx::sward_card_reference;

namespace {

constexpr double k_degree = ref::k_pi / 180.0;

// Unit, `elevation` degrees up and `azimuth` degrees round +y from +x.
ref::Dvec3 direction(double elevation, double azimuth) {
  const double e = elevation * k_degree, a = azimuth * k_degree;
  return {std::cos(e) * std::cos(a), std::sin(e), std::cos(e) * std::sin(a)};
}
Vec3 to_f32(ref::Dvec3 v) {
  return Vec3{static_cast<f32>(v.x), static_cast<f32>(v.y), static_cast<f32>(v.z)};
}
double largest(ref::Dvec3 v) {
  return std::max(std::fabs(v.x), std::max(std::fabs(v.y), std::fabs(v.z)));
}

// The sward's blade: `flora::k_sward_leaf_albedo` at the sward material's roughness.
ref::Surface blade(ref::Dvec3 view, double transmit) {
  ref::Surface s;
  s.view = view;
  s.albedo = ref::Dvec3{0.055, 0.12, 0.035};
  s.roughness = 0.7;
  s.transmit = transmit;
  return s;
}

constexpr double k_leaf_transmit = 0.8;  // a grass leaf's share (G237)
const ref::Dvec3 k_up{0.0, 1.0, 0.0};
// The suns of the sward's steps (G236): noon, and a low sun behind the eye and ahead of it.
constexpr double k_suns[3][2] = {{60.0, 0.0}, {10.0, 0.0}, {10.0, 180.0}};

}  // namespace

TEST_CASE("gfx: a sward card's leaves are the canopy law's, seen from straight above") {
  const double k = gfx::canopy_reference::extinction(0.5 * ref::k_pi,
                                                     static_cast<double>(gfx::k_canopy_chi));
  const double up = static_cast<double>(gfx::k_sward_card_up);
  const double across = static_cast<double>(gfx::k_sward_card_across);
  CHECK(std::fabs(up - k) < 1e-7);  // 0.292093904: an inclination of 73.0 degrees
  CHECK(std::fabs(up * up + across * across - 1.0) < 2e-7);
}

TEST_CASE("gfx: leaves summed one by one are the closed forms known for them") {
  // The mirror itself, before anything is held to it. Upright leaves (G247): (pi/4) cos e phi(d),
  // and phi(pi - d) through them; level ones: the light's own sine, whatever the azimuth.
  for (const double elevation : {60.0, 10.0}) {
    for (const double azimuth : {0.0, 40.0, 90.0, 140.0, 180.0}) {
      CAPTURE(elevation);
      CAPTURE(azimuth);
      const ref::Dvec3 view = direction(3.9, 0.0), light = direction(elevation, azimuth);
      const leaves::Means upright = leaves::means(k_up, view, light, 0.0);
      const double lit = 0.25 * ref::k_pi * std::cos(elevation * k_degree);
      const double c = std::cos(azimuth * k_degree);
      // The midpoint rule's error at its kinks: under (2 pi / 1440)^2 = 1.9e-5.
      CHECK(std::fabs(upright.reflected - lit * ref::lambert_phase(c)) < 2e-5);
      CHECK(std::fabs(upright.through - lit * ref::lambert_phase(-c)) < 2e-5);
      const leaves::Means level = leaves::means(k_up, view, light, 1.0);
      CHECK(std::fabs(level.reflected - std::sin(elevation * k_degree)) < 1e-12);
      CHECK(level.through == 0.0);
    }
  }
}

TEST_CASE("gfx: the sward card's means in f32 are its leaves' summed in double") {
  // The rule's error above, and a few dozen f32 operations on numbers up to 2 pi over an area of at
  // least 2 pi k_sward_card_up = 1.8: some 1e-6.
  constexpr double k_bound = 4e-5;
  const double up = static_cast<double>(gfx::k_sward_card_up);
  u32 compared = 0;
  // From straight above to from below a patch's plane, as an eye under a slope sees it; 73 degrees
  // is where the first leaves turn their other face to a direction.
  for (const double eye : {90.0, 89.9, 73.0, 60.0, 22.0, 3.9, 0.0, -20.0, -90.0}) {
    for (const double elevation : {90.0, 73.0, 60.0, 30.0, 10.0, 0.0, -5.0}) {
      for (const double azimuth : {0.0, 0.01, 33.0, 90.0, 150.0, 180.0}) {
        CAPTURE(eye);
        CAPTURE(elevation);
        CAPTURE(azimuth);
        const ref::Dvec3 view = direction(eye, 20.0), light = direction(elevation, 20.0 + azimuth);
        const gfx::SwardCard card = gfx::sward_card_of(Vec3{0.0f, 1.0f, 0.0f}, to_f32(view));
        const gfx::SwardCardCosines got = gfx::sward_card_cosines(card, to_f32(light));
        const leaves::Means want = leaves::means(k_up, view, light, up);
        CHECK(std::fabs(static_cast<double>(got.reflected) - want.reflected) < k_bound);
        CHECK(std::fabs(static_cast<double>(got.through) - want.through) < k_bound);
        CHECK(std::fabs(static_cast<double>(card.area) - want.area) < k_bound);
        const ref::Dvec3 mean = ref::dvec3(card.normal) * static_cast<double>(card.facing);
        CHECK(largest(mean - want.normal) < k_bound);
        CHECK(std::fabs(static_cast<double>(card.n_dot_v) - dot(want.normal, view)) < k_bound);
        // A mean of cosines: never more light than falls on the leaves.
        CHECK(got.reflected + got.through <= 1.0f + 1e-6f);
        ++compared;
      }
    }
  }
  CHECK(compared == 9u * 7u * 6u);
}

// G316 (docs/experiments/grass-sward.md, "How a kind's leaves lean (G316)"): the same two forms at
// every lean a kind may declare, from leaves that stand to leaves that lie, where no leaf turns its
// other face to a high eye and the closed form takes its other branch. Then the law against the
// near form's own spread at that lean, a line a lean and printed only: the 6 % the case below holds
// at the undeclared canopy was found for it, and no other lean's has been read.
TEST_CASE("gfx: the sward card's means are its leaves' at every lean a kind may declare") {
  u32 compared = 0, no_turn = 0;
  for (u32 code = 0; code < 16; ++code) {
    CAPTURE(code);
    const gfx::CanopyLean& lean = gfx::k_canopy_lean[code];
    const double up = static_cast<double>(lean.up);
    // The bound of the case above, whose error goes over the area: at least 2 pi `up` of it.
    const double bound =
        4e-5 * std::max(1.0, static_cast<double>(gfx::k_sward_card_up) / up);
    for (const double eye : {90.0, 60.0, 22.0, 3.9, -20.0}) {
      for (const double elevation : {90.0, 60.0, 10.0, -5.0}) {
        for (const double azimuth : {0.0, 33.0, 90.0, 180.0}) {
          CAPTURE(eye);
          CAPTURE(elevation);
          CAPTURE(azimuth);
          const ref::Dvec3 view = direction(eye, 20.0);
          const ref::Dvec3 light = direction(elevation, 20.0 + azimuth);
          const gfx::SwardCard card =
              gfx::sward_card_of(Vec3{0.0f, 1.0f, 0.0f}, to_f32(view), lean.up, lean.across);
          const gfx::SwardCardCosines got = gfx::sward_card_cosines(card, to_f32(light));
          const leaves::Means want = leaves::means(k_up, view, light, up);
          CHECK(std::fabs(static_cast<double>(got.reflected) - want.reflected) < bound);
          CHECK(std::fabs(static_cast<double>(got.through) - want.through) < bound);
          CHECK(std::fabs(static_cast<double>(card.area) - want.area) < 4e-5);
          const ref::Dvec3 mean = ref::dvec3(card.normal) * static_cast<double>(card.facing);
          CHECK(largest(mean - want.normal) < bound);
          no_turn += card.turn == gfx::k_sward_card_pi ? 1u : 0u;
          ++compared;
        }
      }
    }
  }
  CHECK(compared == 16u * 5u * 4u * 4u);
  CHECK(no_turn > 16u * 4u * 4u);  // more than the eye straight above alone: the other branch ran
  for (const u32 code : {1u, 5u, 9u, 13u, 15u}) {
    const gfx::CanopyLean& lean = gfx::k_canopy_lean[code];
    for (const auto& sun : k_suns) {
      double ratio[2] = {};
      const ref::Dvec3 light = direction(sun[0], sun[1]);
      for (int leaf = 0; leaf < 2; ++leaf) {
        const ref::Surface s = blade(direction(3.9, 0.0), leaf == 0 ? 0.0 : k_leaf_transmit);
        ratio[leaf] =
            ref::luminance(leaves::card_direct(s, k_up, light, static_cast<double>(lean.up))) /
            ref::luminance(
                leaves::near_form_direct(s, k_up, light, static_cast<double>(lean.chi)));
      }
      MESSAGE("CARD LEAN | chi " << lean.chi << " | sun " << sun[0] << " up, " << sun[1]
                                 << " round | law over blades " << ratio[0] << " opaque, "
                                 << ratio[1] << " transmitting");
    }
  }
}

TEST_CASE("gfx: a sward card's tone does not move as its patch turns about its up axis") {
  // The law reads the patch by its up axis alone, which a turn about it leaves where it was but for
  // the rounding of the instance's matrix. The axis is taken as visibility_resolve.slang takes it,
  // the second column of the placed instance's rows, scale and all: any other column, or a row,
  // turns with the patch. On level ground and on a slope of 15 degrees, a turn of any angle; the
  // sun beside the eye, where the tone moves fastest with anything.
  const Vec3 axis{0.0f, 1.0f, 0.0f};
  const Quat slope = quat_from_axis_angle(Vec3{1.0f, 0.0f, 0.0f}, radians(15.0f));
  const Vec3 view = to_f32(direction(3.9, 0.0));
  for (const Quat& ground : {Quat{}, slope}) {
    for (const auto& sun : k_suns) {
      const Vec3 light = to_f32(direction(sun[0], sun[1] + 25.0));
      f32 low = 2.0f, high = 0.0f;
      for (u32 i = 0; i < 24; ++i) {
        const Quat turn = quat_from_axis_angle(axis, radians(15.0f * static_cast<f32>(i)));
        Transform3 placed;
        placed.rotation = ground * turn;
        placed.scale = Vec3{1.3f, 1.3f, 1.3f};
        gfx::InstanceDesc instance;
        gfx::set_instance_placement(instance, mat4_from_transform(placed), WorldPos::origin());
        const Vec3 up =
            normalize(Vec3{instance.rows[0].y, instance.rows[1].y, instance.rows[2].y});
        CHECK(length(up - rotate(ground, axis)) < 1e-6f);
        const gfx::SwardCard card = gfx::sward_card_of(up, view);
        const gfx::SwardCardCosines got = gfx::sward_card_cosines(card, light);
        const f32 tone = got.reflected + 0.8f * got.through;
        low = std::min(low, tone);
        high = std::max(high, tone);
      }
      CAPTURE(sun[0]);
      CAPTURE(sun[1]);
      CHECK(low > 0.05f);
      // An axis within 1e-6 of itself moves a mean cosine, whose slope is under 2, by 2e-6.
      CHECK(high - low < 1e-5f);
    }
  }
  // What it replaces: two upright planes at a right angle, each a sheet lit along its own normal
  // and weighted by its area toward the eye, cos e / (|cos t| + |sin t|) with the sun behind it: a
  // patch square to the eye over the same patch at 45 degrees is the square root of two (G247).
  const auto sheets = [](double turn) {
    const double c = std::fabs(std::cos(turn)), s = std::fabs(std::sin(turn));
    return (c * c + s * s) / (c + s);
  };
  CHECK(std::fabs(sheets(0.0) / sheets(0.25 * ref::k_pi) - std::sqrt(2.0)) < 1e-12);
}

TEST_CASE("gfx: a sward card sends the eye what its canopy's blades do") {
  // The near form is the whole spread of inclinations the canopy law stands for, a mean of 72
  // degrees (`near_form_direct`); the card is one inclination of it and six azimuths of the lobe.
  // At the sward's eye (1.7 m up, 25 m off: 3.9 degrees) and from 10 m up (12.5 degrees at 45 m),
  // with the sun behind the eye or ahead of it, the ratio of the two luminances by hand is 0.993,
  // 0.964 (noon), 1.041, 1.051 (low, behind), and with a leaf's transmission 0.969, 0.949, 1.041,
  // 1.051, 1.006 and 1.000 (low, ahead). That is the law at its best and not its bound: with a
  // high sun to the side an opaque card is 11 and 14 % dark, and from above it is darker still,
  // which the last loop prints and pins nowhere (the page's table has the figures by hand).
  const double up = static_cast<double>(gfx::k_sward_card_up);
  const double chi = static_cast<double>(gfx::k_canopy_chi);
  const double noon =
      ref::luminance(leaves::near_form_direct(blade(direction(3.9, 0.0), 0.0), k_up,
                                              direction(k_suns[0][0], k_suns[0][1]), chi));
  CHECK(noon == doctest::Approx(0.01505).epsilon(0.01));
  for (const double eye : {3.9, 12.5}) {
    for (const auto& sun : k_suns) {
      for (const double transmit : {0.0, k_leaf_transmit}) {
        CAPTURE(eye);
        CAPTURE(sun[0]);
        CAPTURE(sun[1]);
        CAPTURE(transmit);
        const ref::Surface s = blade(direction(eye, 0.0), transmit);
        const ref::Dvec3 light = direction(sun[0], sun[1]);
        const double card = ref::luminance(leaves::card_direct(s, k_up, light, up));
        const double near_form = ref::luminance(leaves::near_form_direct(s, k_up, light, chi));
        if (sun[1] > 90.0 && transmit == 0.0) {
          // Opaque blades against the light: nearly nothing either way (0.0005 at most, a thirtieth
          // of noon's), the glint of the few leaves that lean past the sun's own elevation.
          CHECK(card < 0.04 * noon);
          CHECK(near_form < 0.04 * noon);
        } else {
          CHECK(std::fabs(card / near_form - 1.0) < 0.06);
        }
      }
    }
  }
  // Where one inclination is not the spread: the sun to the side and beyond it, and an eye high
  // over the field. Printed for the page's table, a line an eye and sun, and held to nothing.
  constexpr double k_weak_suns[5][2] = {
      {60.0, 0.0}, {60.0, 45.0}, {60.0, 90.0}, {60.0, 135.0}, {10.0, 90.0}};
  for (const double eye : {3.9, 12.5, 22.0, 45.0, 90.0}) {
    for (const auto& sun : k_weak_suns) {
      double ratio[2] = {};
      const ref::Dvec3 light = direction(sun[0], sun[1]);
      for (int leaf = 0; leaf < 2; ++leaf) {
        const ref::Surface s = blade(direction(eye, 0.0), leaf == 0 ? 0.0 : k_leaf_transmit);
        ratio[leaf] = ref::luminance(leaves::card_direct(s, k_up, light, up)) /
                      ref::luminance(leaves::near_form_direct(s, k_up, light, chi));
      }
      MESSAGE("CARD WEAK | eye " << eye << " down | sun " << sun[0] << " up, " << sun[1]
                                 << " round | law over blades " << ratio[0] << " opaque, "
                                 << ratio[1] << " transmitting");
    }
  }
}

TEST_CASE("gfx: a sward card sends the eye no more light than its leaves do") {
  // Over every light of a sphere, one eye at a time. The diffuse and the transmitted light are the
  // leaves' own means, so they cannot be over; the lobe at six azimuths and not all of them moves
  // the whole by 0.6 % up at most and 3.9 % down, by hand at the eyes below.
  const double up = static_cast<double>(gfx::k_sward_card_up);
  for (const double eye : {2.0, 16.3, 30.7, 45.0, 59.3, 73.7, 88.0}) {
    CAPTURE(eye);
    const ref::Surface s = blade(direction(eye, 0.0), k_leaf_transmit);
    double card = 0.0, all = 0.0;
    constexpr int k_rings = 16, k_turns = 24;
    for (int i = 0; i < k_rings; ++i) {
      const double sine = -1.0 + (i + 0.5) * 2.0 / k_rings;
      for (int j = 0; j < k_turns; ++j) {
        const ref::Dvec3 light =
            direction(std::asin(sine) / k_degree, (j + 0.5) * 360.0 / k_turns);
        const double each = 4.0 * ref::k_pi / (k_rings * k_turns);
        const leaves::Sums diffuse = leaves::leaves(s, k_up, light, up, 180, 0.5, true, false);
        const leaves::Sums lobe = leaves::leaves(s, k_up, light, up, 180, 0.5, false, true);
        const leaves::Sums six =
            leaves::leaves(s, k_up, light, up, leaves::k_lobe_azimuths, 0.0, false, true);
        const double shared = ref::luminance(diffuse.light) / diffuse.area;
        card += each * (shared + ref::luminance(six.light) / six.area);
        all += each * (shared + ref::luminance(lobe.light) / lobe.area);
      }
    }
    CHECK(card < 1.01 * all);
    CHECK(card > 0.95 * all);
    CHECK(card < 1.0);
  }
}

TEST_CASE("gfx: a sward card's ambient is the leaves' mean of one that is linear in the normal") {
  // The stand-in's hemisphere, `a + b n.y`, over the faces the eye sees and over the ones it does
  // not: the mean of the normals decides both.
  const double up = static_cast<double>(gfx::k_sward_card_up);
  for (const double eye : {90.0, 40.0, 3.9, -20.0}) {
    CAPTURE(eye);
    const ref::Dvec3 view = direction(eye, 0.0);
    const gfx::SwardCard card = gfx::sward_card_of(Vec3{0.0f, 1.0f, 0.0f}, to_f32(view));
    const leaves::Means want = leaves::means(k_up, view, k_up, up);
    const auto at = [](f32 y) { return Vec3{0.3f + 0.2f * y}; };
    const Vec3 along = at(card.normal.y), against = at(-card.normal.y);
    const Vec3 front = gfx::sward_card_ambient(card.facing, along, against);
    const Vec3 back = gfx::sward_card_ambient(-card.facing, along, against);
    CHECK(std::fabs(static_cast<double>(front.x) - (0.3 + 0.2 * want.normal.y)) < 4e-5);
    CHECK(std::fabs(static_cast<double>(back.x) - (0.3 - 0.2 * want.normal.y)) < 4e-5);
  }
}

// The horizon's share of a highlight in single precision (roadmap R539, stage 1b;
// docs/experiments/highlight-horizon.md, "The form in single precision"), with no device: the f32
// form the shader runs (domain/gfx/highlight_horizon.h, shaders/highlight_horizon.slang operation
// for operation) against the form chosen in double, `horizon_two_ramps` of
// highlight_horizon_reference.h. The two are arranged differently on purpose, so this holds the
// arrangement and its rounding alike.
//
// Nothing here is held to the double nearer level than 0.003 degrees but level itself: nearer, at a
// view beside the normal, the double is out by more than the bar (the page).
#include "highlight_horizon_reference.h"

#include <domain/gfx/highlight_horizon.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <initializer_list>
#include <iterator>

using namespace engine;
namespace ref = engine::brdf_ref;
namespace horizon = engine::horizon_reference;

namespace {

// The bars, by roughness: the largest found by arithmetic was 4.8e-7 at 0.2 and over and 4.5e-6 at
// 0.045 (the page).
constexpr double k_bar = 2e-6;
constexpr double k_bar_smooth = 1e-5;  // under roughness 0.2, and from vectors
double bar_at(double roughness) { return roughness < 0.2 ? k_bar_smooth : k_bar; }

constexpr double k_f0s[] = {0.04, 0.08, 0.12, 0.2, 0.5, 1.0};

f32 narrow(double x) { return static_cast<f32>(x); }
Vec3 narrow(ref::Dvec3 v) { return {narrow(v.x), narrow(v.y), narrow(v.z)}; }
Vec3 grey(double f0) { return Vec3{narrow(f0)}; }

struct Point {
  double alpha = 1.0;
  double n_dot_v = 1.0;
  double tilt = 0.0;     // degrees
  double azimuth = 0.0;  // degrees, from the view's side
};

// What the twin is asked, from doubles rounded once each. In the reference's frame the tangent
// is +x.
gfx::HighlightHorizonFrame frame_of(const Point& at) {
  const ref::Dvec3 up = horizon::up_at(at.tilt, at.azimuth);
  gfx::HighlightHorizonFrame frame;
  frame.n_dot_v = narrow(at.n_dot_v);
  frame.across = narrow(std::sqrt(std::max(1.0 - at.n_dot_v * at.n_dot_v, 0.0)));
  frame.up_normal = narrow(up.z);
  frame.up_along = narrow(up.x);
  frame.up_aside = narrow(std::fabs(up.y));
  return frame;
}
double twin(const Point& at, double f0) {
  return static_cast<double>(
      gfx::highlight_horizon_share(frame_of(at), grey(f0), narrow(at.alpha)));
}
double chosen(const Point& at, double f0) {
  const ref::Dvec3 up = horizon::up_at(at.tilt, at.azimuth);
  const double across = std::sqrt(std::max(1.0 - at.n_dot_v * at.n_dot_v, 0.0));
  return horizon::horizon_two_ramps(at.alpha, at.n_dot_v, up.z, at.n_dot_v * up.z - across * up.x,
                                    f0);
}

// Where the form was worked out by arithmetic apart from this tree, with the double it gave: the
// two F0 bands the page names, the horizon's edge, the places a transcription of the double's own
// lines fails, a ramp's kink at a grazing view, a mirror on the horizon, and level both ways.
struct Named {
  double f0;
  double roughness;
  double n_dot_v;
  double tilt;
  double azimuth;
  double share;
};
constexpr Named k_named[] = {
    {0.08, 1.0, 0.1, 105.0, 0.0, 0.02188470},
    {0.08, 0.8, 0.5, 60.0, 120.0, 0.92027286},
    {0.12, 1.0, 0.05, 60.0, 180.0, 0.95715400},
    {0.12, 0.8, 0.35, 45.0, 60.0, 0.72592627},
    {1.0, 0.3, 0.5, 30.0, 0.0, 0.59190584},
    {1.0, 0.5, 0.5, 30.0, 0.0, 0.79342627},
    {0.2, 0.5, 0.5, 30.0, 0.0, 0.79342627},
    {0.2, 0.05, 0.5, 30.0, 0.0, 0.50217454},
    {0.2, 0.5, 0.999, 179.9, 120.0, 0.00000295},
    {0.2, 0.5, 0.999, 0.1, 60.0, 0.99999705},
    {0.2, 0.8, 0.999, 0.3, 0.0, 0.99997014},
    {0.2, 0.8, 0.999, 179.7, 180.0, 0.00002986},
    {0.2, 0.8, 0.999, 0.2865, 0.0, 0.99997167},
    {0.2, 1.0, 0.5, 60.0, 180.0, 0.75000000},
    {0.04, 1.0, 0.5, 60.0, 180.0, 1.00000000},
    {0.2, 1.0, 0.9, 0.003, 0.0, 1.00000000},
    {0.04, 0.2, 0.05, 0.003, 0.0, 0.99973873},
    {0.04, 0.2, 0.3, 179.997, 90.0, 0.00000016},
    {0.04, 0.5, 0.1, 179.943, 120.0, 0.00079128},
    {0.2, 0.2, 0.7, 135.0, 180.0, 0.53327203},
    {0.2, 0.045, 0.9, 64.2, 5.73, 0.64606458},
    {0.12, 1.0, 0.05, 88.854, 92.865, 0.52337271},
    {0.04, 1.0, 0.005, 89.885, 90.287, 0.80911200},
    {0.04, 0.2, 1.0, 30.0, 90.0, 0.99946752},
    {0.2, 1.0, 1.0, 75.0, 60.0, 0.62940952},
    {0.04, 0.8, 0.05, 0.0, 0.0, 1.00000000},
    {0.2, 0.8, 0.05, 180.0, 0.0, 0.00000000},
    {0.12, 0.3, 0.05, 15.0, 60.0, 0.47868205},
};
static_assert(std::size(k_named) == 28);

struct Worst {
  double error = 0.0;
  u32 count = 0;
  void add(double off) {
    // Not std::max: a NaN is the worst there is, and stays.
    if (!std::isnan(error) && !(off <= error)) error = off;
    ++count;
  }
};

}  // namespace

TEST_CASE("gfx: the horizon's share in f32 is the chosen form at the named points") {
  Worst worst;
  for (const Named& named : k_named) {
    CAPTURE(named.f0);
    CAPTURE(named.roughness);
    CAPTURE(named.n_dot_v);
    CAPTURE(named.tilt);
    CAPTURE(named.azimuth);
    const Point at{ref::alpha_of(named.roughness), named.n_dot_v, named.tilt, named.azimuth};
    const double truth = chosen(at, named.f0);
    // The reference is the one the figures were taken from: eight digits of them, and a little for
    // another C library's last ones.
    CHECK(std::fabs(truth - named.share) < 1e-7);
    const double off = std::fabs(twin(at, named.f0) - truth);
    CHECK(off <= bar_at(named.roughness));
    worst.add(off);
  }
  MESSAGE("the horizon's share, f32 against double at " << worst.count << " named points: at most "
                                                        << worst.error);
}

TEST_CASE("gfx: the horizon's share in f32 is the chosen form over the page's grid and by level") {
  Worst grid;
  Worst by_level;
  Worst by_mirror;
  const double roughnesses[] = {0.2, 0.25, 0.3, 0.4, 0.5, 0.6, 0.8, 1.0};
  const double views[] = {0.05, 0.1, 0.2, 0.35, 0.5, 0.7, 0.95, 0.999, 1.0};
  const double azimuths[] = {0.0, 60.0, 120.0, 180.0};
  for (const double roughness : roughnesses) {
    const double alpha = ref::alpha_of(roughness);
    for (const double n_dot_v : views) {
      for (const double f0 : k_f0s) {
        const auto off = [&](double tilt, double azimuth) {
          const Point at{alpha, n_dot_v, tilt, azimuth};
          return std::fabs(twin(at, f0) - chosen(at, f0));
        };
        for (u32 i = 0; i <= 12; ++i)
          for (const double azimuth : azimuths)
            grid.add(off(15.0 * static_cast<double>(i), azimuth));
        for (const double tilt : {0.003, 0.03, 0.3, 3.0, 177.0, 179.7, 179.97})
          for (const double azimuth : azimuths) by_level.add(off(tilt, azimuth));
        // Up along the mirror, whose tilt is the view's own away from the eye, and close by it.
        const double mirror = std::acos(n_dot_v) * (180.0 / ref::k_pi);
        for (const double by : {0.0, 0.01, 0.1, 1.0})
          for (const double azimuth : {170.0, 179.0, 180.0})
            by_mirror.add(off(std::max(mirror + by, 0.003), azimuth));
      }
    }
  }
  MESSAGE("the horizon's share, f32 against double: at most "
          << grid.error << " over " << grid.count << " points of the page's grid, "
          << by_level.error << " over " << by_level.count << " by level, " << by_mirror.error
          << " over " << by_mirror.count << " by the mirror");
  CHECK(grid.error <= k_bar);
  CHECK(by_level.error <= k_bar);
  CHECK(by_mirror.error <= k_bar);
}

TEST_CASE("gfx: the horizon's ramps in f32 have the chosen form's ends, whichever channel leads") {
  // Each end by the channel that leads, in every order of the three. The other two are under the F0
  // ramp, so a mean or a smallest would widen by less at every value but the first.
  for (const double lead : {0.04, 0.08, 0.12, 0.2, 1.0}) {
    CAPTURE(lead);
    const f32 f = narrow(lead);
    const Vec3 orders[] = {{f, 0.03f, 0.02f}, {f, 0.02f, 0.03f}, {0.03f, f, 0.02f},
                           {0.02f, f, 0.03f}, {0.03f, 0.02f, f}, {0.02f, 0.03f, f}};
    for (const double alpha : {1e-14, 0.04, 0.125, 0.25, 0.5, 1.0}) {
      CAPTURE(alpha);
      const f32 first = gfx::highlight_horizon_widening(orders[0], narrow(alpha));
      const double truth = alpha * (horizon::ramp_by_f0(lead) * horizon::ramp_by_alpha(alpha));
      // Three roundings and the F0 ramp's difference, whose own is 1e-8 over a rise of 6.25.
      CHECK(std::fabs(static_cast<double>(first) - truth) <= 5e-7 * alpha);
      for (const Vec3& order : orders)
        CHECK(gfx::highlight_horizon_widening(order, narrow(alpha)) == first);
    }
  }
  // Under the ramp there is none of it, to the bit, and black is under it.
  CHECK(gfx::highlight_horizon_widening(grey(0.04), 1.0f) == 0.0f);
  CHECK(gfx::highlight_horizon_widening(grey(0.0), 1.0f) == 0.0f);

  // The smoothest lobe and the roughest, at a view along the surface and one along the normal. No
  // tilt here puts the mirror on the horizon, where a lobe of no width has no share.
  Worst ends;
  for (const double alpha : {1e-14, 1.0})
    for (const double n_dot_v : {0.005, 1.0})
      for (const double f0 : k_f0s)
        for (const double tilt : {15.0, 60.0, 105.0, 165.0})
          for (const double azimuth : {0.0, 120.0, 180.0}) {
            const Point at{alpha, n_dot_v, tilt, azimuth};
            const double share = twin(at, f0);
            REQUIRE(std::isfinite(share));
            ends.add(std::fabs(share - chosen(at, f0)));
          }
  MESSAGE("the horizon's share at alpha 1e-14 and 1, n.v 0.005 and 1, f32 against double: at most "
          << ends.error << " over " << ends.count << " points");
  CHECK(ends.error <= k_bar);
}

// The second guard is weighed by the lengths of both planes' normals. A lobe of next to no width
// seen edge-on has a short normal for the surface's plane, and with that length left out these two
// planes, at a right angle to each other, are taken for one and answered by the wrong side: 1 for
// the first and 0 for the second.
TEST_CASE("gfx: the horizon's guards tell two planes from one on the narrowest lobe") {
  const Point under{4e-8, 0.0, 10.0, 0.0};
  const Point over{4e-8, 0.0, 170.0, 180.0};
  REQUIRE(chosen(under, 0.04) == 0.0);
  REQUIRE(chosen(over, 0.04) == 1.0);
  CHECK(std::fabs(twin(under, 0.04)) <= k_bar);
  CHECK(std::fabs(twin(over, 0.04) - 1.0) <= k_bar);
}

TEST_CASE("gfx: a level floor's highlight in f32 is all sky and a ceiling's all ground") {
  // What a hair off level may take of the share: it falls in proportion to the tilt, fastest on the
  // smoothest lobe seen lowest, where it is 2.7e-4 at 0.003 degrees by the double.
  constexpr double k_hair = 0.003;
  constexpr double k_hair_bound = 1e-3;
  double worst_level = 0.0;
  double worst_hair = 0.0;
  for (const double roughness : {0.045, 0.2, 0.3, 0.5, 0.8, 1.0}) {
    for (const double n_dot_v : {0.005, 0.05, 0.35, 0.7, 0.999, 1.0}) {
      for (const double f0 : k_f0s) {
        CAPTURE(roughness);
        CAPTURE(n_dot_v);
        CAPTURE(f0);
        const double alpha = ref::alpha_of(roughness);
        const double facing_up = twin({alpha, n_dot_v, 0.0, 0.0}, f0);
        const double facing_down = twin({alpha, n_dot_v, 180.0, 0.0}, f0);
        REQUIRE(std::isfinite(facing_up));
        REQUIRE(std::isfinite(facing_down));
        REQUIRE(std::fabs(facing_up - 1.0) <= 1e-6);
        REQUIRE(std::fabs(facing_down) <= 1e-6);
        worst_level =
            std::max({worst_level, std::fabs(facing_up - 1.0), std::fabs(facing_down)});
        // To either side of level: up leaning towards the eye, and away from it.
        if (roughness < 0.2 || n_dot_v < 0.05) continue;
        for (const double azimuth : {0.0, 180.0}) {
          const double up_by = std::fabs(twin({alpha, n_dot_v, k_hair, azimuth}, f0) - facing_up);
          const double down_by =
              std::fabs(twin({alpha, n_dot_v, 180.0 - k_hair, azimuth}, f0) - facing_down);
          REQUIRE(up_by <= k_hair_bound);
          REQUIRE(down_by <= k_hair_bound);
          worst_hair = std::max({worst_hair, up_by, down_by});
        }
      }
    }
  }
  MESSAGE("exactly level, f32: at most " << worst_level << " from 1 and 0; " << k_hair
                                         << " degrees to either side, at most " << worst_hair
                                         << " from that");
}

TEST_CASE("gfx: the horizon's share in f32 is the chosen form from a normal, a view and up") {
  // The frame as the resolve makes it, from unit vectors of 32 bits. The truth is the double of
  // those same rounded vectors, made unit again, since their own rounding is not the form's.
  struct Looked {
    ref::Dvec3 normal;
    double n_dot_v;
    double turn;  // of the view about the normal, degrees
  };
  const Looked looked[] = {
      {{0.0, 1.0, 0.0}, 0.3, 0.0},      {{0.2, 0.9, 0.1}, 0.05, 40.0},
      {{0.5, 0.5, -0.4}, 0.35, 75.0},   {{1.0, 0.0, 0.0}, 0.7, 110.0},
      {{0.6, 0.02, 0.7}, 0.5, 200.0},   {{-0.3, -0.4, 0.8}, 0.2, 250.0},
      {{0.1, -0.9, 0.2}, 0.6, 300.0},   {{0.0, 0.0, 1.0}, 0.9, 20.0},
      {{-0.7, 0.3, 0.3}, 0.02, 330.0},  {{0.4, 0.8, 0.4}, 0.99, 130.0},
      {{0.3, 0.2, -0.9}, 0.9999, 60.0}, {{0.48, 0.6, 0.64}, 1.0, 0.0},
  };
  const ref::Dvec3 up{0.0, 1.0, 0.0};
  Worst worst;
  const auto hold = [&](Vec3 normal, Vec3 view, double roughness, double f0) {
    const ref::Dvec3 n = ref::normalize(ref::dvec3(normal));
    const ref::Dvec3 v = ref::normalize(ref::dvec3(view));
    const double n_dot_v = std::clamp(ref::dot(n, v), 0.0, 1.0);
    const double alpha = ref::alpha_of(roughness);
    const double truth =
        horizon::horizon_two_ramps(alpha, n_dot_v, n.y, 2.0 * n_dot_v * n.y - v.y, f0);
    const gfx::HighlightHorizonFrame frame =
        gfx::highlight_horizon_frame(normal, view, Vec3{0.0f, 1.0f, 0.0f});
    const double off = std::fabs(
        static_cast<double>(gfx::highlight_horizon_share(frame, grey(f0), narrow(alpha))) - truth);
    CHECK(off <= k_bar_smooth);
    worst.add(off);
  };
  for (const Looked& look : looked) {
    CAPTURE(look.n_dot_v);
    CAPTURE(look.turn);
    const ref::Dvec3 normal = ref::normalize(look.normal);
    // Any two directions along the surface at a right angle, turned.
    const ref::Dvec3 aside = ref::normalize(
        ref::cross(normal, std::fabs(normal.y) < 0.9 ? up : ref::Dvec3{1.0, 0.0, 0.0}));
    const ref::Dvec3 onward = ref::cross(normal, aside);
    const double turn = look.turn * (ref::k_pi / 180.0);
    const ref::Dvec3 tangent = aside * std::cos(turn) + onward * std::sin(turn);
    const double across = std::sqrt(1.0 - look.n_dot_v * look.n_dot_v);
    const ref::Dvec3 view = normal * look.n_dot_v + tangent * across;
    for (const double roughness : {0.2, 0.5, 1.0})
      for (const double f0 : {0.04, 0.12, 1.0}) hold(narrow(normal), narrow(view), roughness, f0);
  }
  // The eye on the normal, to the bit, and a millionth of a radian off it: what a tangent made once
  // is out by there is what the second pass is for.
  const ref::Dvec3 leaning = ref::normalize(ref::Dvec3{0.48, 0.6, 0.64});
  const ref::Dvec3 beside = ref::normalize(ref::cross(leaning, up));
  const Vec3 normal = narrow(leaning);
  const Vec3 near_it = narrow(ref::normalize(leaning + beside * 1e-6));
  REQUIRE(gfx::highlight_horizon_frame(normal, near_it, Vec3::up()).across > 0.0f);
  for (const double roughness : {0.2, 0.5, 1.0}) {
    for (const double f0 : {0.04, 0.12, 1.0}) {
      hold(normal, normal, roughness, f0);
      hold(normal, near_it, roughness, f0);
    }
  }
  MESSAGE("the horizon's share from f32 vectors against double: at most "
          << worst.error << " over " << worst.count << " points");
}

TEST_CASE("gfx: a lobe that looks into the ground reads the sky at the horizon under it") {
  const Vec3 above{0.6f, 0.8f, 0.0f};
  const Vec3 kept = gfx::highlight_horizon_sky_direction(above);
  CHECK(kept.x == above.x);
  CHECK(kept.y == above.y);
  CHECK(kept.z == above.z);
  const Vec3 lifted = gfx::highlight_horizon_sky_direction(Vec3{0.36f, -0.8f, -0.48f});
  CHECK(std::fabs(lifted.x - 0.6f) < 1e-6f);
  CHECK(lifted.y == 0.0f);
  CHECK(std::fabs(lifted.z + 0.8f) < 1e-6f);
  const Vec3 down = gfx::highlight_horizon_sky_direction(Vec3{0.0f, -1.0f, 0.0f});
  CHECK(length(down) == 1.0f);
  CHECK(down.y == 0.0f);
}

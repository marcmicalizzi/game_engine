// Snow on things (snow_cover.h, snow_cover.slang; docs/subsystems/renderer.md, "Snow on things";
// roadmap W410), with no device: what the cover does to a boulder, a roof and a log, by the
// reference the shader's probe is held to (snow_cover_probe_tests.cpp) and against the figures of
// docs/experiments/snow-on-things.md.
#include "snow_cover_reference.h"

#include <domain/gfx/snow_cover.h>

#include <doctest/doctest.h>

#include <cmath>
#include <cstddef>
#include <cstring>
#include <type_traits>

using namespace engine;
namespace ref = snow_ref;

namespace {

constexpr double k_rad = 3.14159265358979323846 / 180.0;

// Snow everywhere the slope lets it lie: a snowline far below.
ref::Rule full() {
  ref::Rule r;
  r.snowline = -1000.0;
  return r;
}

// The fresh snow a picture lays and three things under it, linear albedos.
const ref::Vec k_snow{0.93, 0.95, 0.97};
const ref::Surface k_things[] = {
    {{0.18, 0.17, 0.16}, 0.0},  // a dark boulder
    {{0.35, 0.12, 0.08}, 0.0},  // a clay roof
    {{0.56, 0.57, 0.58}, 1.0},  // a metal roof
};

}  // namespace

// Turns red with a field moved in `gfx::SnowCover` and not in the shader's mirror.
TEST_CASE("gfx: the scene's snow is one material entry whose flags are none (W410)") {
  static_assert(sizeof(gfx::SnowCover) == sizeof(gfx::ResolveMaterial));
  static_assert(std::is_trivially_copyable_v<gfx::SnowCover>);
  static_assert(offsetof(gfx::SnowCover, layer) == 0);
  static_assert(offsetof(gfx::SnowCover, pole_x) == 24);
  static_assert(offsetof(gfx::SnowCover, hold_count) == 40);
  static_assert(offsetof(gfx::SnowCover, holds) == 48);
  static_assert(offsetof(gfx::SnowCover, pad) == 56);
  static_assert(sizeof(gfx::SnowHold) == 16);
  // The word a material keeps its flags in is the record's own zero, so nothing that scans the
  // table for a flag can find one here.
  static_assert(offsetof(gfx::ResolveMaterial, flags) == offsetof(gfx::SnowCover, pad0));
  gfx::SnowCover cover;
  cover.layer = 7;
  cover.record = 9;
  cover.line_cell = -3;
  cover.holds = 0x1122334455667788ull;
  const gfx::ResolveMaterial packed = gfx::pack_snow_cover(cover);
  CHECK(packed.flags == 0u);
  gfx::SnowCover back;
  std::memcpy(static_cast<void*>(&back), &packed, sizeof(back));
  CHECK(back.layer == 7u);
  CHECK(back.record == 9u);
  CHECK(back.line_cell == -3);
  CHECK(back.holds == cover.holds);
}

// Turns red with the slope's step left out of `rule`.
TEST_CASE("gfx: a boulder is white above and bare at its flanks, over a band of 6 degrees (W410)") {
  const ref::Rule rule = full();
  double before = 1.0;
  double from = -1.0;
  double to = -1.0;
  for (u32 tenth = 0; tenth <= 1800; ++tenth) {
    const double angle = static_cast<double>(tenth) * 0.1;
    const double w = ref::rule(rule, 0.0, ref::tilted(angle, 40.0));
    CHECK(w >= 0.0);
    CHECK(w <= before);  // never more on a steeper face
    CHECK(before - w < 0.03);  // and no step a tenth of a degree wide could show
    if (from < 0.0 && w < 1.0) from = angle;
    if (to < 0.0 && w == 0.0) to = angle;
    before = w;
  }
  CHECK(from == doctest::Approx(52.1).epsilon(0.004));
  CHECK(to == doctest::Approx(58.0).epsilon(0.004));
  // The page's figure: on a boulder a metre in radius the edge is ten centimetres of its surface.
  CHECK((58.0 - 52.0) * k_rad * 1.0 == doctest::Approx(0.105).epsilon(0.01));
}

// Turns red with the material's own angle left out: every pitch then keeps to the ground's 55.
TEST_CASE("gfx: a roof keeps its snow to the angle its covering is stated to slide at (W410)") {
  const ref::Rule rule = full();
  for (const double azimuth : {0.0, 90.0, 215.0}) {
    // Unstated: the ground's own angle, whatever the pitch looks like.
    for (const double pitch : {5.0, 22.5, 30.0, 45.0, 52.0})
      CHECK(ref::rule(rule, 3.0, ref::tilted(pitch, azimuth)) == doctest::Approx(1.0));
    for (const double pitch : {58.0, 60.0, 75.0, 90.0, 120.0})
      CHECK(ref::rule(rule, 3.0, ref::tilted(pitch, azimuth)) == doctest::Approx(0.0));
    // A smooth covering stated at 30: whole to 27, half where the step's gradient is halfway, gone
    // from 33.
    CHECK(ref::rule(rule, 3.0, ref::tilted(26.9, azimuth), 30.0) == doctest::Approx(1.0));
    CHECK(ref::rule(rule, 3.0, ref::tilted(33.1, azimuth), 30.0) == doctest::Approx(0.0));
    const double middle = 0.5 * (ref::slope_of(27.0) + ref::slope_of(33.0));
    CHECK(ref::rule(rule, 3.0, ref::tilted(std::atan(middle) / k_rad, azimuth), 30.0) ==
          doctest::Approx(0.5).epsilon(1e-6));
    CHECK(ref::rule(rule, 3.0, ref::tilted(45.0, azimuth), 30.0) == doctest::Approx(0.0));
  }
}

// Turns red with the up-turn taken from the absolute value of n.y: the log's underside whitens.
TEST_CASE("gfx: a log is white over the arc of its top and bare beneath (W410)") {
  const ref::Rule rule = full();
  constexpr u32 k_steps = 7200;
  double covered = 0.0;
  for (u32 i = 0; i < k_steps; ++i) {
    const double around = (static_cast<double>(i) + 0.5) * 360.0 / k_steps;
    const ref::Vec n{std::sin(around * k_rad), std::cos(around * k_rad), 0.0};
    const double w = ref::rule(rule, 0.5, n);
    if (n.y < 0.0) CHECK(w == 0.0);
    covered += w;
  }
  // Two sides of 52 degrees whole and an edge between 52 and 58: a share of the way round between
  // 104 / 360 and 116 / 360.
  const double share = covered / k_steps;
  CHECK(share > 104.0 / 360.0);
  CHECK(share < 116.0 / 360.0);
}

// Turns red with the aspect left out, or its sign turned.
TEST_CASE("gfx: a face to the pole takes snow lower down than one to the sun (W410)") {
  ref::Rule rule;
  rule.snowline = 100.0;
  rule.blend = 8.0;
  rule.aspect = 6.0;
  const ref::Vec north = ref::tilted(30.0, -90.0);  // towards -z, the pole
  const ref::Vec south = ref::tilted(30.0, 90.0);
  CHECK(ref::rule(rule, 94.0, north) == doctest::Approx(0.5));
  CHECK(ref::rule(rule, 106.0, south) == doctest::Approx(0.5));
  CHECK(ref::rule(rule, 100.0, ref::Vec{0.0, 1.0, 0.0}) == doctest::Approx(0.5));
  CHECK(ref::rule(rule, 100.0, north) == doctest::Approx(1.0));
  CHECK(ref::rule(rule, 100.0, south) == doctest::Approx(0.0));
}

// **No step in colour where a thing meets the ground.** At full cover the pixel is the layer's own
// colour and lobe whatever lay under it, which is what the ground beside it draws; at a share s it
// is within (1 - s) of the two colours' difference, so the edge is as wide as the band and no
// sharper. Turns red with the colour's blend left out, or the metal under full snow kept.
TEST_CASE("gfx: a covered thing is the ground's snow to the last digit (W410)") {
  for (const double lobe : {1.0, 1.6}) {
    const ref::Surface ground = ref::lay({k_snow, 0.0}, 1.0, k_snow, lobe);
    const double m = ref::lobe_metallic((k_snow.x + k_snow.y + k_snow.z) / 3.0, lobe);
    CHECK(ground.metallic == doctest::Approx(m).epsilon(1e-12));
    CHECK(ground.albedo.x == doctest::Approx(k_snow.x / (1.0 - m)).epsilon(1e-12));
    for (const ref::Surface& thing : k_things) {
      const ref::Surface whole = ref::lay(thing, 1.0, k_snow, lobe);
      CHECK(whole.albedo.x == doctest::Approx(ground.albedo.x).epsilon(1e-12));
      CHECK(whole.albedo.y == doctest::Approx(ground.albedo.y).epsilon(1e-12));
      CHECK(whole.albedo.z == doctest::Approx(ground.albedo.z).epsilon(1e-12));
      CHECK(whole.metallic == doctest::Approx(ground.metallic).epsilon(1e-12));
      const ref::Surface none = ref::lay(thing, 0.0, k_snow, lobe);
      CHECK(none.albedo.x == doctest::Approx(thing.albedo.x).epsilon(1e-12));
      CHECK(none.metallic == doctest::Approx(thing.metallic).epsilon(1e-12));
      if (lobe != 1.0) continue;
      for (const double s : {0.1, 0.5, 0.9, 0.99}) {
        const ref::Surface part = ref::lay(thing, s, k_snow, lobe);
        CHECK(std::abs(part.albedo.x - k_snow.x) <=
              (1.0 - s) * std::abs(thing.albedo.x - k_snow.x) + 1e-12);
        CHECK(part.metallic == doctest::Approx(thing.metallic * (1.0 - s)).epsilon(1e-12));
      }
    }
  }
}

// Turns red with the bare surface's height left at 0 in `share`: the middle moves off a half.
TEST_CASE("gfx: the height blend keeps its ends, its order and its middle (W410)") {
  for (const double blend : {0.0, 0.2, 0.6}) {
    for (const double height : {0.3, 0.5, 0.8}) {
      double before = 0.0;
      for (u32 i = 0; i <= 1000; ++i) {
        const double w = static_cast<double>(i) / 1000.0;
        const double s = ref::share(w, height, blend, true);
        CHECK(s >= before - 1e-12);
        CHECK(s <= 1.0);
        before = s;
      }
      CHECK(ref::share(0.0, height, blend, true) == 0.0);
      CHECK(ref::share(1.0, height, blend, true) == 1.0);
      CHECK(ref::share(0.37, height, blend, false) == 0.37);
    }
    CHECK(ref::share(0.5, 0.5, blend, true) == doctest::Approx(0.5));
  }
}

// The look's curve on the CPU (look.h; look.slang is its GPU side; R472), with no device: the terms
// a scene's numbers make, what the curve promises at black, at mid grey, at the shoulder and at the
// ceiling, a grey that stays a grey to the bit, the float form against the double reference, the
// hue ramps that are the row's subject beside the same ramps through the per-channel shoulder, and
// the codes a dark ramp is drawn with. The bounds and where each comes from:
// docs/experiments/display-transform-grounding.md, "What the cases hold".
#include "look_reference.h"

#include <domain/gfx/display.h>
#include <domain/gfx/look.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

using namespace engine;
namespace ref = engine::gfx::reference;

namespace {

// The two ceilings every property is held at: the SDR white, and the HDR default (1000 nits over a
// paper white of 200, `k_default_peak_nits` over `k_default_paper_white_nits`).
constexpr f32 k_ceilings[] = {1.0f, 5.0f};
// The knee of the shoulder the look replaces, under a sky (`k_sky_shoulder`, sky.h).
constexpr f32 k_today_knee = 0.6f;

struct Named {
  const char* name;
  f64 rgb[3];
};

// The display's corners: a primary or a secondary with nothing of the other channels.
constexpr Named k_corners[] = {{"red", {1.0, 0.0, 0.0}},  {"green", {0.0, 1.0, 0.0}},
                               {"blue", {0.0, 0.0, 1.0}}, {"yellow", {1.0, 1.0, 0.0}},
                               {"cyan", {0.0, 1.0, 1.0}}, {"magenta", {1.0, 0.0, 1.0}}};
// The same six as a light or a paint has them, with a little of the other channels in unequal
// parts, and a skin-like and a sky-like colour. Chosen here, not measured from anything.
constexpr Named k_colours[] = {{"red", {1.0, 0.10, 0.02}},   {"green", {0.10, 1.0, 0.25}},
                               {"blue", {0.02, 0.10, 1.0}},  {"yellow", {1.0, 0.75, 0.05}},
                               {"cyan", {0.05, 0.75, 1.0}},  {"magenta", {1.0, 0.05, 0.60}},
                               {"skin", {1.0, 0.55, 0.40}},  {"sky", {0.275, 0.525, 1.0}}};

// The hue is asked of a colour an eye would call coloured: Oklab chroma above CSS Color 4's just
// noticeable difference in that space, 0.02.
constexpr f64 k_coloured = 0.02;

ref::Oklab oklab_of(const f32 rgb[3]) {
  const f64 wide[3] = {static_cast<f64>(rgb[0]), static_cast<f64>(rgb[1]),
                       static_cast<f64>(rgb[2])};
  return ref::rec709_to_oklab(wide);
}

// A half's value from its bits, positive and finite.
f32 half_value(u32 bits) {
  const u32 exponent = bits >> 10;
  const u32 fraction = bits & 0x3FFu;
  if (exponent == 0) return std::ldexp(static_cast<f32>(fraction), -24);
  return std::ldexp(static_cast<f32>(1024u + fraction), static_cast<int>(exponent) - 25);
}

// What a ramp of one colour from mid grey to `k_stops` stops above it did to its hue and its chroma.
struct Ramp {
  f64 look_turn = 0.0;   // the largest turn of the hue through the look, degrees
  f64 today_turn = 0.0;  // through the per-channel shoulder
  f64 look_last = 0.0;   // the chroma left at the ramp's end
  f64 today_last = 0.0;
  f64 fall = 0.0;  // the most any channel of the look fell as the light rose, of the ceiling
};

Ramp ramp_of(const f64 colour[3], f32 ceiling, const gfx::LookTerms& terms) {
  constexpr i32 k_stops = 9;
  constexpr i32 k_steps = 16;  // a stop
  const ref::Oklab hue = ref::rec709_to_oklab(colour);
  Ramp out;
  f32 before[3] = {0.0f, 0.0f, 0.0f};
  for (i32 i = 0; i <= k_stops * k_steps; ++i) {
    const f64 light = 0.18 * std::exp2(static_cast<f64>(i) / k_steps);
    f32 exposed[3];
    f32 today[3];
    for (u32 c = 0; c < 3; ++c) {
      exposed[c] = static_cast<f32>(colour[c] * light);
      today[c] = gfx::display_tone(exposed[c], k_today_knee, ceiling);
    }
    f32 look[3];
    gfx::look_tone(exposed, ceiling, terms, look);
    for (u32 c = 0; c < 3; ++c) {
      out.fall = std::max(out.fall, static_cast<f64>((before[c] - look[c]) / ceiling));
      before[c] = look[c];
    }
    const ref::Oklab by_look = oklab_of(look);
    const ref::Oklab by_today = oklab_of(today);
    out.look_last = ref::chroma(by_look);
    out.today_last = ref::chroma(by_today);
    if (out.look_last > k_coloured)
      out.look_turn = std::max(out.look_turn, std::fabs(ref::hue_turn(hue, by_look)));
    if (out.today_last > k_coloured)
      out.today_turn = std::max(out.today_turn, std::fabs(ref::hue_turn(hue, by_today)));
  }
  return out;
}

}  // namespace

TEST_CASE("look: the numbers a scene may name, and the sentence for the ones it may not") {
  CHECK(gfx::look_refusal(gfx::LookNumbers{}) == nullptr);
  const auto refused = [](f32 toe, f32 contrast, f32 shoulder, f32 fade, const char* word) {
    const char* why = gfx::look_refusal(gfx::LookNumbers{toe, contrast, shoulder, fade});
    CAPTURE(word);
    REQUIRE(why != nullptr);
    CHECK(std::strstr(why, word) == why);  // the sentence begins with the field
  };
  const f32 nan = std::numeric_limits<f32>::quiet_NaN();
  refused(-0.1f, 1.2f, 0.6f, 1.0f, "toe");
  refused(1.0f, 1.0f, 0.6f, 1.0f, "toe");
  refused(nan, 1.2f, 0.6f, 1.0f, "toe");
  refused(0.5f, 0.9f, 0.6f, 1.0f, "contrast");
  refused(0.5f, 1.5f, 0.6f, 1.0f, "contrast");  // past 1 + 0.9 * 0.5
  refused(0.5f, nan, 0.6f, 1.0f, "contrast");
  refused(0.5f, 1.2f, 0.1f, 1.0f, "shoulder");
  refused(0.5f, 1.2f, 1.0f, 1.0f, "shoulder");
  refused(0.5f, 1.2f, 0.6f, 1.5f, "fade");
  refused(0.5f, 1.2f, 0.6f, nan, "fade");
  CHECK(gfx::look_refusal(gfx::LookNumbers{0.5f, 1.4f, 0.18f, 0.0f}) == nullptr);
}

TEST_CASE("look: the toe and the contrast pass through mid grey with the slopes they name") {
  for (const f64 toe : {0.0, 0.25, 0.5, 0.75}) {
    for (const f64 contrast : {1.0, 1.1, 1.2}) {
      CAPTURE(toe);
      CAPTURE(contrast);
      const ref::Look n{toe, contrast, 0.6, 1.0};
      CHECK(ref::look_asked(0.18, n) == doctest::Approx(0.18).epsilon(1e-12));
      const f64 step = 1e-5;
      const f64 slope = (std::log(ref::look_asked(0.18 * (1.0 + step), n)) -
                         std::log(ref::look_asked(0.18 * (1.0 - step), n))) /
                        (std::log(1.0 + step) - std::log(1.0 - step));
      CHECK(slope == doctest::Approx(contrast).epsilon(1e-6));
      // At black the slope is the toe's, but for a contrast of 1, which is the identity whatever
      // the toe.
      const f64 at_black = ref::look_asked(1e-9, n) / 1e-9;
      CHECK(at_black == doctest::Approx(contrast == 1.0 ? 1.0 : toe).epsilon(1e-6));
      // The float terms are the double's.
      const gfx::LookTerms t = gfx::look_terms(
          gfx::LookNumbers{static_cast<f32>(toe), static_cast<f32>(contrast), 0.6f, 1.0f});
      for (const f64 p : {0.001, 0.02, 0.18, 0.5, 3.0}) {
        f32 asked = 0.0f;
        f32 shown = 0.0f;
        gfx::look_curve(static_cast<f32>(p), 1.0f, t, asked, shown);
        // The two numbers were rounded to f32 before the terms were made, which moves the curve by
        // under 5e-7 of itself here (by arithmetic); the rest is the float curve's own rounding.
        CHECK(static_cast<f64>(asked) == doctest::Approx(ref::look_asked(p, n)).epsilon(5e-6));
      }
    }
  }
}

TEST_CASE("look: the shoulder joins in value and in slope and never passes the ceiling") {
  const ref::Look n;
  for (const f32 ceiling : k_ceilings) {
    CAPTURE(ceiling);
    const f64 top = static_cast<f64>(ceiling);
    const f64 step = 1e-6;
    const f64 below = ref::look_shown(n.shoulder - step, top, n);
    const f64 at = ref::look_shown(n.shoulder, top, n);
    const f64 above = ref::look_shown(n.shoulder + step, top, n);
    CHECK(at == doctest::Approx(n.shoulder).epsilon(1e-12));
    CHECK((at - below) / step == doctest::Approx(1.0).epsilon(1e-5));
    CHECK((above - at) / step == doctest::Approx(1.0).epsilon(1e-5));
    // The float curve over sixty stops of light: rising, and under the ceiling at every one.
    const gfx::LookTerms t = gfx::look_terms(gfx::LookNumbers{});
    f32 last = 0.0f;
    f32 fall = 0.0f;
    f32 most = 0.0f;
    for (i32 i = -640; i <= 320; ++i) {
      f32 asked = 0.0f;
      f32 shown = 0.0f;
      gfx::look_curve(std::exp2(static_cast<f32>(i) / 16.0f), ceiling, t, asked, shown);
      fall = std::max(fall, last - shown);
      most = std::max(most, shown);
      last = shown;
    }
    CHECK(most <= ceiling);
    CHECK(most > 0.999f * ceiling);
    CHECK(fall <= 1e-6f * ceiling);  // a last bit where the curve is flat
  }
}

TEST_CASE("look: a grey stays a grey to the bit, black stays black, and nothing passes the ceiling") {
  const gfx::LookTerms t = gfx::look_terms(gfx::LookNumbers{});
  for (const f32 ceiling : k_ceilings) {
    CAPTURE(ceiling);
    u32 coloured = 0;
    u32 not_the_curve = 0;
    // Every positive half there is, which is every grey the linear image can hold.
    for (u32 bits = 0; bits < 0x7C00u; ++bits) {
      const f32 v = half_value(bits);
      const f32 grey[3] = {v, v, v};
      f32 out[3];
      gfx::look_tone(grey, ceiling, t, out);
      if (std::memcmp(&out[0], &out[1], sizeof(f32)) != 0 ||
          std::memcmp(&out[1], &out[2], sizeof(f32)) != 0)
        ++coloured;
      f32 asked = 0.0f;
      f32 shown = 0.0f;
      gfx::look_curve(std::min(v, gfx::k_look_most), ceiling, t, asked, shown);
      if (out[0] != shown) ++not_the_curve;
    }
    CHECK(coloured == 0);
    CHECK(not_the_curve == 0);
    f32 out[3] = {1.0f, 1.0f, 1.0f};
    const f32 black[3] = {0.0f, 0.0f, 0.0f};
    gfx::look_tone(black, ceiling, t, out);
    CHECK((out[0] == 0.0f && out[1] == 0.0f && out[2] == 0.0f));
    // A light below zero is none, and an infinite one is the ceiling's and not a NaN.
    const f32 inf = std::numeric_limits<f32>::infinity();
    const f32 odd[3] = {-1.0f, inf, 0.0f};
    gfx::look_tone(odd, ceiling, t, out);
    for (const f32 v : out)
      CHECK((v >= 0.0f && v <= ceiling));
    CHECK(out[1] > 0.99f * ceiling);
  }
}

TEST_CASE("look: the float form is the reference's") {
  // The reference takes the true cube root and scales Oklab's a and b; the float form steps the
  // roots, which it has from a quotient. On the paper's arithmetic the two differ by at most 1.3e-4
  // of the ceiling (pure blue near white), and the bound leaves a float's rounding as much again.
  for (const f32 ceiling : k_ceilings) {
    f64 worst = 0.0;
    for (const gfx::LookNumbers& n :
         {gfx::LookNumbers{}, gfx::LookNumbers{0.0f, 1.5f, 0.4f, 0.5f},
          gfx::LookNumbers{0.75f, 1.1f, 0.8f, 0.0f}}) {
      const gfx::LookTerms t = gfx::look_terms(n);
      const ref::Look wide{static_cast<f64>(n.toe), static_cast<f64>(n.contrast),
                           static_cast<f64>(n.shoulder), static_cast<f64>(n.fade)};
      const auto held = [&](const Named& colour) {
        for (i32 i = -32; i <= 80; ++i) {
          const f64 light = std::exp2(static_cast<f64>(i) / 8.0);
          f32 in[3];
          f64 exact_in[3];
          for (u32 c = 0; c < 3; ++c) {
            in[c] = static_cast<f32>(colour.rgb[c] * light);
            exact_in[c] = static_cast<f64>(in[c]);
          }
          f32 got[3];
          f64 want[3];
          gfx::look_tone(in, ceiling, t, got);
          ref::look_tone(exact_in, static_cast<f64>(ceiling), wide, want);
          for (u32 c = 0; c < 3; ++c)
            worst = std::max(worst, std::fabs(static_cast<f64>(got[c]) - want[c]) /
                                        static_cast<f64>(ceiling));
        }
      };
      for (const Named& colour : k_corners)
        held(colour);
      for (const Named& colour : k_colours)
        held(colour);
    }
    MESSAGE("ceiling " << ceiling << ": the float form within " << worst << " of the ceiling");
    CHECK(worst <= 3e-4);
  }
}

TEST_CASE("look: the cube root is within 1e-5 of the true one where the cone responses lie") {
  f64 worst = 0.0;
  for (u32 i = 0; i <= 4096; ++i) {
    const f64 x = 0.05 * std::pow(20.0, static_cast<f64>(i) / 4096.0);
    const f64 got = static_cast<f64>(gfx::look_root(static_cast<f32>(x)));
    worst = std::max(worst, std::fabs(got / std::cbrt(x) - 1.0));
  }
  MESSAGE("the root within " << worst << ", relative");
  CHECK(worst <= 1e-5);  // 6e-6 by arithmetic, and a float's rounding
}

TEST_CASE("look: a bright colour goes to white along its hue, where the per-channel shoulder skews") {
  const gfx::LookTerms t = gfx::look_terms(gfx::LookNumbers{});
  for (const f32 ceiling : k_ceilings) {
    CAPTURE(ceiling);
    for (const Named& colour : k_colours) {
      CAPTURE(colour.name);
      const Ramp r = ramp_of(colour.rgb, ceiling, t);
      MESSAGE(colour.name << " under " << ceiling << ": the hue turns " << r.look_turn
                          << " degrees through the look and " << r.today_turn
                          << " through the per-channel shoulder");
      CHECK(r.look_turn <= 0.25);
      CHECK(r.today_turn >= 9.0);  // 10.4 (yellow, an HDR ceiling) to 71 (red) by arithmetic
      CHECK(r.fall <= 5e-6);       // more light is never less of any channel, but for a last bit
    }
  }
}

TEST_CASE("look: a pure primary fades to white, where the per-channel shoulder never does") {
  // A channel at zero stays at zero under a curve a channel, so a display's own corner keeps its
  // hue there, and its chroma with it however bright it is: the fault is the other half of the row,
  // a light that never whitens. The look holds the hue and lets the chroma go.
  const gfx::LookTerms t = gfx::look_terms(gfx::LookNumbers{});
  for (const f32 ceiling : k_ceilings) {
    CAPTURE(ceiling);
    for (const Named& colour : k_corners) {
      CAPTURE(colour.name);
      const Ramp r = ramp_of(colour.rgb, ceiling, t);
      CHECK(r.look_turn <= 0.25);
      CHECK(r.today_turn <= 1e-3);
      CHECK(r.today_last > 0.1);
      CHECK(r.look_last < 0.15 * r.today_last);  // at most 0.082 of it (blue, HDR) by arithmetic
    }
  }
}

TEST_CASE("look: one definition: below the shoulder the HDR picture is the SDR picture's bytes") {
  // The ceiling moves the shoulder and nothing under it: display.h's rule for paper white, kept.
  const gfx::LookTerms t = gfx::look_terms(gfx::LookNumbers{});
  u32 below = 0;
  u32 moved = 0;
  for (const Named& colour : k_colours) {
    for (i32 i = -96; i <= 0; ++i) {
      const f64 light = std::exp2(static_cast<f64>(i) / 16.0);
      const f32 in[3] = {static_cast<f32>(colour.rgb[0] * light),
                         static_cast<f32>(colour.rgb[1] * light),
                         static_cast<f32>(colour.rgb[2] * light)};
      f32 asked = 0.0f;
      f32 shown = 0.0f;
      gfx::look_curve(std::max(in[0], std::max(in[1], in[2])), 1.0f, t, asked, shown);
      if (asked > t.shoulder) continue;
      ++below;
      f32 sdr[3];
      f32 hdr[3];
      gfx::look_tone(in, 1.0f, t, sdr);
      gfx::look_tone(in, 5.0f, t, hdr);
      if (std::memcmp(sdr, hdr, sizeof(sdr)) != 0) ++moved;
    }
  }
  CHECK(below > 400);
  CHECK(moved == 0);
}

TEST_CASE("look: a dark ramp is drawn with as many codes as today's, and skips none") {
  // No new banding (ADR-0052): the look is computed in float ahead of the transfer curve, the
  // dither and the one quantization, so the only thing that could band is its input, the linear
  // image's half. Every half from black to mid grey, undithered, at both depths a picture has.
  const gfx::LookTerms t = gfx::look_terms(gfx::LookNumbers{});
  struct Codes {
    u32 distinct = 0;
    u32 widest = 0;  // the largest step between two neighbouring halves, codes
    u32 last = 0;
    bool any = false;
    void take(u32 code) {
      if (!any || code != last) ++distinct;
      if (any && code > last) widest = std::max(widest, code - last);
      last = code;
      any = true;
    }
  };
  for (const u32 steps : {255u, 1023u}) {
    CAPTURE(steps);
    Codes look;
    Codes today;
    f32 last_half = 0.0f;
    for (u32 bits = 0; bits < 0x7C00u; ++bits) {
      const f32 v = half_value(bits);
      if (v > gfx::k_look_grey) break;
      last_half = v;
      const f32 grey[3] = {v, v, v};
      f32 out[3];
      gfx::look_tone(grey, 1.0f, t, out);
      look.take(gfx::display_code(std::pow(out[0], 1.0f / 2.2f), steps));
      today.take(gfx::display_code(
          std::pow(gfx::display_tone(v, k_today_knee, 1.0f), 1.0f / 2.2f), steps));
    }
    CHECK(last_half > 0.1799f);
    MESSAGE(steps << " steps: " << look.distinct << " codes with the look, " << today.distinct
                  << " with today's shoulder");
    CHECK(look.distinct == today.distinct);  // 118 and 470 by arithmetic: every code there is
    CHECK(look.distinct == look.last + 1);
    CHECK(look.widest == 1);
    CHECK(today.widest == 1);
  }
}

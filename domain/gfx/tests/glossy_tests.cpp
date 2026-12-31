// Glossy reflections between a mirror and a matte (roadmap R456;
// docs/experiments/glossy-reflections.md), with no device: the band's weights, the sequence, the
// sample of the lobe with what it is worth, and which form a frame draws, by the reference in
// double (glossy_reference.h). No case here needs a card and none returns early. The shader itself
// is not run here: systems/renderer/tests/glossy_reflect_tests.cpp holds it to the reference path
// tracer, on a card.
#include "glossy_reference.h"

#include <domain/gfx/glossy_reflect.h>
#include <domain/gfx/visibility_resolve.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>

using namespace engine;
namespace ref = engine::brdf_ref;
namespace glossy = engine::glossy_ref;

namespace {

constexpr double k_degree = ref::k_pi / 180.0;

// The grounding page's table ("How wide the lobe is"): the angle from the mirror direction that
// holds half of the reflected energy, in degrees, with no Fresnel term.
struct Lobe {
  double roughness;
  double view_degrees;
  double half_degrees;
};
constexpr Lobe k_lobes[] = {
    {0.10, 0.0, 1.13},  {0.20, 0.0, 4.51},  {0.30, 0.0, 10.13},  {0.40, 0.0, 17.36},
    {0.10, 60.0, 0.86}, {0.20, 60.0, 3.44}, {0.30, 60.0, 7.62},  {0.40, 60.0, 13.07},
    {0.10, 80.0, 0.70}, {0.20, 80.0, 2.78}, {0.30, 80.0, 6.45},  {0.40, 80.0, 15.04},
};

ref::Dvec3 view_at(double degrees) {
  return ref::Dvec3{std::sin(degrees * k_degree), 0.0, std::cos(degrees * k_degree)};
}

// What a set of samples says of the lobe: the mean of what they are worth, and the share of that
// inside the half-energy angle.
struct Moments {
  double worth = 0.0;
  double inside = 0.0;
  u32 count = 0;
  void add(const glossy::Sample& s, ref::Dvec3 mirror, double cos_half) {
    worth += s.masking;
    if (ref::dot(s.l, mirror) >= cos_half) inside += s.masking;
    ++count;
  }
  double mean() const { return worth / static_cast<double>(count); }
  double share() const { return inside / worth; }
};

// The lobe itself, by a midpoint rule over the sampler's square.
Moments quadrature(const Lobe& lobe) {
  constexpr u32 k_cells = 128;
  const ref::Dvec3 v = view_at(lobe.view_degrees);
  const ref::Dvec3 mirror{-v.x, -v.y, v.z};
  const double alpha = ref::alpha_of(lobe.roughness);
  Moments out;
  for (u32 i = 0; i < k_cells; ++i)
    for (u32 j = 0; j < k_cells; ++j)
      out.add(glossy::sample(v, alpha,
                             glossy::Pair{(static_cast<double>(i) + 0.5) / k_cells,
                                          (static_cast<double>(j) + 0.5) / k_cells}),
              mirror, std::cos(lobe.half_degrees * k_degree));
  return out;
}

}  // namespace

TEST_CASE("glossy reflect: the band meets the mirror below and the ambient above with no step") {
  // Below, the pixel is the mirror's own ray, whose weight is still whole where the band begins.
  CHECK(gfx::k_glossy_mirror_end == gfx::k_reflect_roughness_full);
  CHECK(glossy::spread(0.10) == doctest::Approx(0.0).epsilon(1e-6));
  CHECK(glossy::traced_weight(0.10) == 1.0);
  CHECK(glossy::middle_weight(0.10, 1e9, 0.0) == doctest::Approx(1.0).epsilon(1e-6));
  // The mirror's own end is inside the band's whole part.
  constexpr double k_mirror_gone = static_cast<double>(gfx::k_reflect_roughness_end);
  CHECK(glossy::traced_weight(k_mirror_gone) == 1.0);
  CHECK(glossy::spread(k_mirror_gone) == doctest::Approx(1.0));
  // Above, the ambient alone.
  CHECK(glossy::traced_weight(0.4001) == 0.0);
  CHECK(glossy::traced_weight(1.0) == 0.0);
  // No jump anywhere: each weight moves by no more than its slope over a step, which is 1 over its
  // own length of roughness, and never the wrong way.
  constexpr u32 k_steps = 5000;
  constexpr double k_step = 0.5 / k_steps;
  for (u32 k = 0; k < k_steps; ++k) {
    const double r = static_cast<double>(k) * k_step;
    const double s0 = glossy::spread(r);
    const double s1 = glossy::spread(r + k_step);
    const double t0 = glossy::traced_weight(r);
    const double t1 = glossy::traced_weight(r + k_step);
    const double m0 = glossy::middle_weight(r, 1e9, 0.0) * t0;
    const double m1 = glossy::middle_weight(r + k_step, 1e9, 0.0) * t1;
    CHECK(s1 >= s0);
    CHECK(t1 <= t0);
    CHECK(m1 <= m0);
    CHECK(s1 - s0 <= 10.001 * k_step + 1e-9);
    CHECK(t0 - t1 <= 10.001 * k_step + 1e-9);
    CHECK(m0 - m1 <= 13.34 * k_step + 1e-9);  // the two slopes' sum at most, 1 / 0.1 + 1 / 0.3
  }
}

TEST_CASE("glossy reflect: a sample of no width is the mirror's ray, worth one") {
  // What the spread narrows the lobe to at its lower end, so the sampled form begins where the
  // mirror's ends: the direction and its worth go to the mirror's together.
  for (const double degrees : {0.0, 30.0, 60.0, 80.0}) {
    CAPTURE(degrees);
    const ref::Dvec3 v = view_at(degrees);
    const ref::Dvec3 mirror{-v.x, -v.y, v.z};
    double last = 1.0;
    for (const double spread : {1e-1, 1e-2, 1e-3, 0.0}) {
      const double alpha = ref::alpha_of(0.10) * spread;
      double apart = 0.0;
      for (u32 k = 0; k < 16; ++k) {
        const glossy::Sample s =
            glossy::sample(v, alpha, glossy::pixel_sequence(5, 9, k, glossy::k_pair_lobe));
        const ref::Dvec3 d = s.l - mirror;
        apart = std::max(apart, std::sqrt(ref::dot(d, d)));
        CHECK(s.masking <= 1.0);
        if (spread == 0.0) CHECK(s.masking == doctest::Approx(1.0).epsilon(1e-9));
      }
      CHECK(apart <= last);
      last = apart;
    }
    CHECK(last < 1e-9);
  }
}

TEST_CASE("glossy reflect: every sample is worth between nothing and one, and leaves the surface") {
  u32 below = 0;
  u32 drawn = 0;
  for (const Lobe& lobe : k_lobes) {
    CAPTURE(lobe.roughness);
    CAPTURE(lobe.view_degrees);
    const ref::Dvec3 v = view_at(lobe.view_degrees);
    const double alpha = ref::alpha_of(lobe.roughness);
    // A geometric normal the shading one is tilted off by up to 40 degrees either way, as a normal
    // map tilts it, where the view is still over the plane.
    for (const double tilt : {-40.0, -15.0, 0.0, 15.0, 40.0}) {
      const ref::Dvec3 geometric{std::sin(tilt * k_degree), 0.0, std::cos(tilt * k_degree)};
      if (ref::dot(geometric, v) <= 0.0) continue;  // the plane faces away: no such pixel
      for (u32 p = 0; p < 64; ++p) {
        for (u32 k = 0; k < 16; ++k) {
          const glossy::Sample s = glossy::sample(
              v, alpha, glossy::pixel_sequence(p % 8, p / 8, k, glossy::k_pair_lobe));
          ++drawn;
          CHECK(s.masking >= 0.0);
          CHECK(s.masking <= 1.0);
          CHECK(std::fabs(ref::dot(s.l, s.l) - 1.0) < 1e-9);
          // Under the shading surface a sample is worth nothing, and the resolve sends no ray.
          if (s.l.z <= 0.0) {
            ++below;
            CHECK(s.masking == 0.0);
          }
          // Whatever it is worth, the direction a ray would take clears the geometric plane.
          const ref::Dvec3 lifted = glossy::over_plane(s.l, geometric, glossy::k_graze);
          CHECK(ref::dot(lifted, geometric) > 0.999 * glossy::k_graze);
          CHECK(std::fabs(ref::dot(lifted, lifted) - 1.0) < 1e-9);
        }
      }
    }
  }
  CHECK(drawn == 48u * 1024u);  // five tilts at the normal, four at 60 degrees, three at 80
  CHECK(below > 0);             // the rougher lobes do send some under
  CHECK(below < drawn / 10);    // and few
}

TEST_CASE("glossy reflect: a cycle's samples have the lobe's own width and worth") {
  for (const Lobe& lobe : k_lobes) {
    CAPTURE(lobe.roughness);
    CAPTURE(lobe.view_degrees);
    const Moments whole = quadrature(lobe);
    // The grounding page's angle is the one that holds half.
    CHECK(std::fabs(whole.share() - 0.5) < 0.01);
    const ref::Dvec3 v = view_at(lobe.view_degrees);
    const ref::Dvec3 mirror{-v.x, -v.y, v.z};
    const double alpha = ref::alpha_of(lobe.roughness);
    const double cos_half = std::cos(lobe.half_degrees * k_degree);
    Moments tile;
    double worst_share = 0.0;
    double worst_worth = 0.0;
    for (u32 y = 0; y < 16; ++y) {
      for (u32 x = 0; x < 16; ++x) {
        Moments pixel;
        for (u32 k = 0; k < 16; ++k) {
          const glossy::Sample s =
              glossy::sample(v, alpha, glossy::pixel_sequence(x, y, k, glossy::k_pair_lobe));
          pixel.add(s, mirror, cos_half);
          tile.add(s, mirror, cos_half);
        }
        worst_share = std::max(worst_share, std::fabs(pixel.share() - whole.share()));
        worst_worth = std::max(worst_worth, std::fabs(pixel.mean() - whole.mean()));
      }
    }
    // The bounds are the page's ("What sixteen directions hold"), with room: over a tile of pixels
    // the cycles are the lobe, and one pixel's own sixteen directions are near it.
    CHECK(std::fabs(tile.share() - whole.share()) < 0.02);
    CHECK(std::fabs(tile.mean() - whole.mean()) < 0.01);
    CHECK(worst_share < 0.30);
    CHECK(worst_worth < 0.15);
  }
}

TEST_CASE("glossy reflect: the settled mean is the BSDF's specular lobe over what is seen") {
  // A metal, so that the lobe is all there is, under a light that varies over the sphere.
  ref::Surface metal;
  metal.albedo = ref::splat(0.6);
  metal.metallic = 1.0;
  metal.normal = ref::Dvec3{0.0, 0.0, 1.0};
  const auto light = [](ref::Dvec3 l) { return 1.0 + 0.5 * l.x + 0.3 * l.y + 0.4 * l.z * l.z; };
  for (const Lobe& lobe : k_lobes) {
    CAPTURE(lobe.roughness);
    CAPTURE(lobe.view_degrees);
    metal.roughness = lobe.roughness;
    metal.view = view_at(lobe.view_degrees);
    const ref::Dvec3 v = metal.view;
    const double alpha = ref::alpha_of(lobe.roughness);
    // The integral of f_s L cos over the hemisphere, by the half vector's own density: another
    // parametrisation than the sampler's, with its long tail stretched out.
    constexpr u32 k_cells = 128;
    double integral = 0.0;
    for (u32 i = 0; i < k_cells; ++i) {
      const double x = 1.0 - (static_cast<double>(i) + 0.5) / k_cells;
      const double rest = x * x * x;  // 1 - xi
      const double tangent = alpha * std::sqrt((1.0 - rest) / rest);
      const double z = 1.0 / std::sqrt(1.0 + tangent * tangent);
      for (u32 j = 0; j < k_cells; ++j) {
        const double phi = 2.0 * ref::k_pi * (static_cast<double>(j) + 0.5) / k_cells;
        const ref::Dvec3 h{tangent * z * std::cos(phi), tangent * z * std::sin(phi), z};
        const double v_dot_h = ref::dot(v, h);
        if (v_dot_h <= 0.0) continue;
        const ref::Dvec3 l = h * (2.0 * v_dot_h) - v;
        if (l.z <= 0.0) continue;
        const double shadowing = ref::v_smith(v.z, l.z, alpha) * 4.0 * v.z * l.z;
        integral += ref::fresnel_of(metal, v_dot_h).x * shadowing * v_dot_h / (v.z * h.z) *
                    light(l) * 3.0 * x * x;
      }
    }
    integral /= static_cast<double>(k_cells) * k_cells;
    // And the estimator's mean over a tile's cycles, as the accumulation takes it.
    double mean = 0.0;
    for (u32 y = 0; y < 16; ++y)
      for (u32 x = 0; x < 16; ++x)
        for (u32 k = 0; k < 16; ++k) {
          const glossy::Sample s =
              glossy::sample(v, alpha, glossy::pixel_sequence(x, y, k, glossy::k_pair_lobe));
          mean += ref::fresnel_of(metal, s.v_dot_h).x * s.masking * light(s.l);
        }
    mean /= 16.0 * 16.0 * 16.0;
    CHECK(integral > 0.0);
    CHECK(std::fabs(mean / integral - 1.0) < 0.02);
  }
}

TEST_CASE("glossy reflect: one pixel and phase draw one pair, and two terms draw different ones") {
  // The steps are the powers of 1/g, g^5 = g + 1.
  const double g = 1.0 / glossy::k_steps[0];
  CHECK(std::fabs(g * g * g * g * g - (g + 1.0)) < 1e-12);
  for (u32 d = 1; d < 4; ++d)
    CHECK(std::fabs(glossy::k_steps[d] - glossy::k_steps[d - 1] / g) < 1e-12);
  u32 alike = 0;
  for (u32 p = 0; p < 256; ++p) {
    for (u32 k = 0; k < 16; ++k) {
      const glossy::Pair a = glossy::pixel_sequence(p % 16, p / 16, k, glossy::k_pair_lobe);
      const glossy::Pair again = glossy::pixel_sequence(p % 16, p / 16, k, glossy::k_pair_lobe);
      const glossy::Pair other = glossy::pixel_sequence(p % 16, p / 16, k, glossy::k_pair_free);
      CHECK(a.u1 == again.u1);
      CHECK(a.u2 == again.u2);
      CHECK(a.u1 >= 0.0);
      CHECK(a.u1 < 1.0);
      CHECK(a.u2 >= 0.0);
      CHECK(a.u2 < 1.0);
      if (std::fabs(a.u1 - other.u1) < 1e-3 && std::fabs(a.u2 - other.u2) < 1e-3) ++alike;
      if (k > 0) {
        const glossy::Pair before =
            glossy::pixel_sequence(p % 16, p / 16, k - 1, glossy::k_pair_lobe);
        CHECK(std::fabs(a.u1 - before.u1) + std::fabs(a.u2 - before.u2) > 0.1);
      }
    }
  }
  CHECK(alike == 0);
}

TEST_CASE("glossy reflect: the lobe's width where a ray lands, and what one ray stands for") {
  // Twice the tangent of the half-energy half angle at normal incidence, 2 atan(alpha).
  for (const double r : {0.10, 0.20, 0.30, 0.40}) {
    CAPTURE(r);
    const double alpha = ref::alpha_of(r);
    CHECK(glossy::lobe_width(alpha) ==
          doctest::Approx(2.0 * std::tan(2.0 * std::atan(alpha))).epsilon(1e-9));
  }
  CHECK(glossy::lobe_width(ref::alpha_of(0.20)) == doctest::Approx(0.1603).epsilon(1e-3));
  CHECK(glossy::lobe_width(ref::alpha_of(0.40)) == doctest::Approx(0.6568).epsilon(1e-3));
  // A contact: the lobe lands inside one cell, which is what its hit is lit by, so one ray is it.
  CHECK(glossy::middle_weight(0.35, 0.02, 0.025) == 1.0);
  // Far off, or with no cells, roughness says.
  CHECK(glossy::middle_weight(0.25, 50.0, 0.0) == doctest::Approx(0.5).epsilon(1e-6));
  CHECK(glossy::middle_weight(0.40, 50.0, 0.0) == doctest::Approx(0.0).epsilon(1e-6));
  // Never more than whole, and never rising with the width.
  double last = 1.0;
  for (double width = 0.0; width < 4.0; width += 0.01) {
    const double w = glossy::middle_weight(0.30, width, 0.2);
    CHECK(w <= last);
    CHECK(w >= glossy::middle_weight(0.30, width, 0.0));
    last = w;
  }
}

TEST_CASE("glossy reflect: known fault: samples come in brighter than the middle they replace") {
  // glossy-reflections.md, "A known fault of this stage". Whoever mends the step finds this red:
  // take the case out, and the page's paragraph with it.
  struct Step {
    double roughness;
    double rise;  // of the samples' mean over the middle, less one
  };
  constexpr Step k_rises[] = {{0.15, 0.20}, {0.35, 1.65}};
  constexpr double k_light = 5.0;  // the reflected light, in the ambient's
  constexpr u32 k_cells = 64;
  ref::Surface metal;
  metal.albedo = ref::splat(0.6);
  metal.metallic = 1.0;
  const ref::Dvec3 v{0.0, 0.0, 1.0};
  for (const Step& at : k_rises) {
    CAPTURE(at.roughness);
    const double spread = glossy::spread(at.roughness);
    const double alpha = ref::alpha_of(at.roughness) * spread;
    double own = 0.0;
    for (u32 i = 0; i < k_cells; ++i)
      for (u32 j = 0; j < k_cells; ++j) {
        const glossy::Sample s =
            glossy::sample(v, alpha,
                           glossy::Pair{(static_cast<double>(i) + 0.5) / k_cells,
                                        (static_cast<double>(j) + 0.5) / k_cells});
        own += ref::fresnel_of(metal, s.v_dot_h).x * s.masking;
      }
    own /= static_cast<double>(k_cells) * k_cells;
    const double share = ref::env_specular(ref::splat(0.6), at.roughness, 1.0).x;
    const double worth = 1.0 + spread * (own / share - 1.0);  // glossy_reflect.slang's `worth`
    const double w = glossy::traced_weight(at.roughness);
    const double part = w * glossy::middle_weight(at.roughness, 1e9, 0.0);
    const double middle = 1.0 - part + part * k_light;
    const double sampled = 1.0 - w + w * worth * k_light;
    CHECK(std::fabs(sampled / middle - 1.0 - at.rise) < 0.02);
  }
}

TEST_CASE("glossy reflect: a sample is drawn only where a history will settle it") {
  constexpr u32 k_settled = gfx::k_glossy_sampled | gfx::k_glossy_tracked | gfx::k_glossy_names;
  gfx::GlossyHistory held;
  held.accumulates = true;
  held.vectors = true;
  held.names = true;
  held.frames = 100;
  held.weight = 0.1f;
  held.phases = 16;
  CHECK(gfx::glossy_frame_flags(gfx::k_glossy_on, held) == k_settled);
  // The switch off, and the two forced forms, whatever the history.
  CHECK(gfx::glossy_frame_flags(gfx::k_glossy_off, held) == 0u);
  CHECK(gfx::glossy_frame_flags(gfx::k_glossy_force_middle, held) == 0u);
  CHECK(gfx::glossy_frame_flags(gfx::k_glossy_force_sample, held) == gfx::k_glossy_sampled);
  CHECK(gfx::glossy_frame_flags(gfx::k_glossy_force_sample, gfx::GlossyHistory{}) ==
        gfx::k_glossy_sampled);
  // Nothing accumulating: the middle.
  CHECK(gfx::glossy_frame_flags(gfx::k_glossy_on, gfx::GlossyHistory{}) == 0u);
  // The frames after a reset, each of which weighs more than the settled share.
  gfx::GlossyHistory h = held;
  for (u64 frames = 0; frames < 10; ++frames) {
    h.frames = frames;
    CHECK(gfx::glossy_frame_flags(gfx::k_glossy_on, h) == 0u);
  }
  h.frames = 10;  // whose share is the settled one: 10 times 0.1f is 1.0f
  CHECK(gfx::glossy_frame_flags(gfx::k_glossy_on, h) == k_settled);
  // A picture resampled from wider views, motion written after the resolve, a blend that keeps no
  // history to speak of.
  h = held;
  h.resampled = true;
  CHECK(gfx::glossy_frame_flags(gfx::k_glossy_on, h) == 0u);
  h = held;
  h.vectors = false;
  CHECK(gfx::glossy_frame_flags(gfx::k_glossy_on, h) == 0u);
  h = held;
  h.weight = 1.0f;
  CHECK(gfx::glossy_frame_flags(gfx::k_glossy_on, h) == 0u);
  // A cycle of one phase, and a light witness, which would take every sample for a changed light.
  h = held;
  h.phases = 1;
  CHECK(gfx::glossy_frame_flags(gfx::k_glossy_on, h) == 0u);
  h.mean = true;
  CHECK(gfx::glossy_frame_flags(gfx::k_glossy_on, h) == 0u);
  h = held;
  h.witnessed = true;
  CHECK(gfx::glossy_frame_flags(gfx::k_glossy_on, h) == 0u);
  // Tables written again: last frame's names are not this frame's, the place alone is asked.
  h = held;
  h.names = false;
  CHECK(gfx::glossy_frame_flags(gfx::k_glossy_on, h) ==
        (gfx::k_glossy_sampled | gfx::k_glossy_tracked));
  // The plain mean of a cycle shows nobody its first frames.
  h = held;
  h.mean = true;
  h.frames = 1;
  CHECK(gfx::glossy_frame_flags(gfx::k_glossy_on, h) == gfx::k_glossy_sampled);
}

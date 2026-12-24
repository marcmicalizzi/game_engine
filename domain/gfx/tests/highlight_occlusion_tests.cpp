// The indirect highlight's own direction and occlusion (R458; docs/experiments/
// highlight-occlusion.md), with no device: the f32 forms the shader runs (gfx::highlight_direction
// and highlight_open_share, shaders/highlight_occlusion.slang operation for operation) against their
// doubles in brdf_reference.h, their exact limits, and the forms against brdf_reference.h's own lobe
// summed over its half vectors (highlight_occlusion_reference.h). The bounds are the page's table's.
#include "highlight_occlusion_reference.h"

#include <domain/gfx/highlight_occlusion.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <initializer_list>

using namespace engine;
namespace ref = engine::brdf_ref;
namespace lobe = engine::highlight_reference;

namespace {

constexpr double k_roughnesses[] = {0.3, 0.4, 0.5, 0.6, 0.7, 0.85, 1.0};
constexpr double k_views[] = {0.1, 0.2, 0.35, 0.5, 0.65, 0.8, 0.95};
constexpr double k_openings[] = {0.1, 0.25, 0.5, 0.75, 0.9};

ref::Dvec3 view_at(double n_dot_v) { return {std::sqrt(1.0 - n_dot_v * n_dot_v), 0.0, n_dot_v}; }
const ref::Dvec3 k_normal{0.0, 0.0, 1.0};

// Root mean square and largest, of what is added.
struct Spread {
  double square = 0.0;
  double worst = 0.0;
  u32 count = 0;
  void add(double error) {
    square += error * error;
    worst = std::max(worst, std::fabs(error));
    ++count;
  }
  double rms() const { return std::sqrt(square / static_cast<double>(count)); }
};

}  // namespace

TEST_CASE("gfx: the highlight's forms in f32 are their doubles") {
  double direction = 0.0;
  double share = 0.0;
  for (u32 r = 0; r <= 20; ++r) {
    const f32 alpha = static_cast<f32>(ref::alpha_of(static_cast<double>(r) / 20.0));
    for (u32 v = 0; v <= 20; ++v) {
      const f32 n_dot_v = static_cast<f32>(v) / 20.0f;
      const ref::Dvec3 view = view_at(static_cast<double>(n_dot_v));
      const Vec3 got = gfx::highlight_direction(
          Vec3{0.0f, 0.0f, 1.0f},
          Vec3{static_cast<f32>(view.x), static_cast<f32>(view.y), static_cast<f32>(view.z)},
          n_dot_v, alpha);
      const ref::Dvec3 off =
          ref::dvec3(got) - ref::highlight_direction(k_normal, view, static_cast<double>(n_dot_v),
                                                     static_cast<double>(alpha));
      direction = std::max(direction, std::sqrt(ref::dot(off, off)));
      for (u32 o = 0; o <= 20; ++o) {
        const f32 open = static_cast<f32>(o) / 20.0f;
        const double here = static_cast<double>(gfx::highlight_open_share(n_dot_v, alpha, open)) -
                            ref::highlight_open_share(static_cast<double>(n_dot_v),
                                                      static_cast<double>(alpha),
                                                      static_cast<double>(open));
        share = std::max(share, std::fabs(here));
      }
    }
  }
  MESSAGE("f32 against double: direction " << direction << ", share " << share);
  CHECK(direction < 1e-6);
  // The smoothest lobe's edge is the steepest: 1 / (4 alpha) of the share a unit of the edge's
  // cosine, some 120 at alpha 0.002, over an ulp or two of it.
  CHECK(share < 2e-5);
}

TEST_CASE("gfx: the highlight's forms are exact at both ends of the roughness and of the opening") {
  for (const double n_dot_v : k_views) {
    CAPTURE(n_dot_v);
    const ref::Dvec3 view = view_at(n_dot_v);
    // A mirror looks along the reflected view, and a lobe at full roughness along the normal.
    const ref::Dvec3 mirror = ref::highlight_direction(k_normal, view, n_dot_v, 0.0);
    CHECK(std::fabs(mirror.x + view.x) < 1e-12);
    CHECK(std::fabs(mirror.z - view.z) < 1e-12);
    CHECK(ref::highlight_direction(k_normal, view, n_dot_v, 1.0).z == doctest::Approx(1.0));
    for (const double roughness : k_roughnesses) {
      CAPTURE(roughness);
      const double alpha = ref::alpha_of(roughness);
      // Open is 1 to the bit, so a material with no map loses nothing; shut is 0.
      CHECK(ref::highlight_open_share(n_dot_v, alpha, 1.0) == 1.0);
      CHECK(gfx::highlight_open_share(static_cast<f32>(n_dot_v), static_cast<f32>(alpha), 1.0f) ==
            1.0f);
      CHECK(std::fabs(ref::highlight_open_share(n_dot_v, alpha, 0.0)) < 1e-9);
      // More opening never takes light away.
      double before = 0.0;
      for (u32 o = 1; o <= 64; ++o) {
        const double now = ref::highlight_open_share(n_dot_v, alpha, static_cast<double>(o) / 64.0);
        CHECK(now >= before - 1e-12);
        CHECK(now <= 1.0);
        before = now;
      }
    }
  }
}

TEST_CASE("gfx: the highlight's share of an opening is the lobe's, summed") {
  struct Row {
    double f0;
    double rms;
    double worst;
  };
  // docs/experiments/highlight-occlusion.md, "What the forms are worth": 0.071 and 0.237 for a
  // metal, 0.055 and 0.151 for a dielectric, on this grid.
  constexpr Row k_rows[] = {{1.0, 0.075, 0.25}, {0.04, 0.060, 0.17}};
  constexpr u32 k_strata = 40;
  for (const Row& row : k_rows) {
    CAPTURE(row.f0);
    Spread form;
    Spread flat;  // the map's own value, what the resolve multiplies by with the switch off
    Spread full;  // at roughness 1
    for (const double roughness : k_roughnesses) {
      for (const double n_dot_v : k_views) {
        for (const double open : k_openings) {
          const double sum = lobe::open_share(roughness, n_dot_v, row.f0, open, k_strata);
          const double error =
              ref::highlight_open_share(n_dot_v, ref::alpha_of(roughness), open) - sum;
          form.add(error);
          flat.add(open - sum);
          if (roughness == 1.0) full.add(error);
        }
      }
    }
    MESSAGE("F0 " << row.f0 << ": the form rms " << form.rms() << " worst " << form.worst
                  << ", the map's value rms " << flat.rms() << " worst " << flat.worst
                  << ", the form at roughness 1 worst " << full.worst);
    CHECK(form.rms() < row.rms);
    CHECK(form.worst < row.worst);
    CHECK(form.rms() < 0.5 * flat.rms());
    // Without a Fresnel the form is the integral at full roughness, up to the grid's own step.
    if (row.f0 == 1.0) CHECK(full.worst < 0.02);
  }
}

TEST_CASE("gfx: the highlight's direction is the lobe's mean, summed") {
  constexpr u32 k_strata = 40;
  Spread form;
  Spread normal;
  Spread mirror;
  for (const double roughness : k_roughnesses) {
    for (const double n_dot_v : k_views) {
      const ref::Dvec3 mean = lobe::mean_direction(roughness, n_dot_v, 1.0, k_strata);
      const auto degrees = [&](ref::Dvec3 d) {
        return std::acos(std::min(ref::dot(mean, d), 1.0)) * (180.0 / ref::k_pi);
      };
      const ref::Dvec3 view = view_at(n_dot_v);
      form.add(
          degrees(ref::highlight_direction(k_normal, view, n_dot_v, ref::alpha_of(roughness))));
      normal.add(degrees(k_normal));
      mirror.add(degrees(ref::highlight_direction(k_normal, view, n_dot_v, 0.0)));
    }
  }
  MESSAGE("degrees from the lobe's mean, rms and worst: the form " << form.rms() << ", "
          << form.worst << "; the normal " << normal.rms() << ", " << normal.worst
          << "; the mirror " << mirror.rms() << ", " << mirror.worst);
  CHECK(form.rms() < 7.0);     // the page: 6.5, against 36 for either end alone
  CHECK(form.worst < 20.0);    // 18.7, at roughness 0.6 and n.v 0.1
  CHECK(normal.rms() > 30.0);  // what the resolve reads with the switch off
}

// The whole highlight, as the resolve's stand-in environment gives it: the hemisphere of a sky of 1
// and a ground of 0.2, blended by the direction's height, times the share, against the lobe summed
// over the two halves themselves. What is left is mostly the hemisphere's own blend, which is a
// cosine lobe's and so wider than a smooth highlight's (the page, "What is left out").
TEST_CASE("gfx: the highlight along its lobe is nearer the lobe's own light than along the normal") {
  constexpr double k_ground = 0.2;
  constexpr u32 k_strata = 16;
  constexpr double k_half_root3 = 0.86602540378443864676;
  const ref::Dvec3 ups[] = {{0.0, 0.0, 1.0},
                            {-k_half_root3, 0.0, 0.5},
                            {k_half_root3, 0.0, 0.5},
                            {-1.0, 0.0, 0.0},
                            {1.0, 0.0, 0.0}};
  const auto hemisphere = [&](double height) {
    return k_ground + (1.0 - k_ground) * (0.5 + 0.5 * height);
  };
  for (const double open : {1.0, 0.5}) {
    CAPTURE(open);
    Spread form;
    Spread today;
    for (const double roughness : {0.3, 0.5, 0.7, 1.0}) {
      const double alpha = ref::alpha_of(roughness);
      for (const double n_dot_v : {0.2, 0.5, 0.8}) {
        const ref::Dvec3 along =
            ref::highlight_direction(k_normal, view_at(n_dot_v), n_dot_v, alpha);
        const double share = ref::highlight_open_share(n_dot_v, alpha, open);
        for (const ref::Dvec3& up : ups) {
          const double sum = lobe::radiance(roughness, n_dot_v, up, k_ground, open, k_strata);
          form.add(hemisphere(ref::dot(along, up)) * share - sum);
          today.add(hemisphere(up.z) * open - sum);
        }
      }
    }
    MESSAGE("open " << open << ": the form rms " << form.rms() << " worst " << form.worst
                    << ", today's rms " << today.rms() << " worst " << today.worst);
    // The page: 0.083 against 0.237 open, 0.079 against 0.186 half shut.
    CHECK(form.rms() < 0.09);
    CHECK(form.rms() < 0.5 * today.rms());
    CHECK(form.worst < today.worst);
  }
}

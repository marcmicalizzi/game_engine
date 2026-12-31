// shaders/sun_disc.slang in double precision on the CPU (R455;
// docs/experiments/sun-disc-shadows.md): a point of the sun's disc drawn as its light is spread, a
// point of the moon's lit part, and the directions towards them. The pixel's turn and the frame's
// word are integers and are the engine's own (domain/gfx/sun_disc.h).
#pragma once

#include "brdf_reference.h"

#include <domain/gfx/sun_disc.h>

#include <algorithm>
#include <cmath>

namespace engine::sun_disc_ref {

using brdf_ref::cross;
using brdf_ref::dot;
using brdf_ref::Dvec3;

inline constexpr double k_pi = 3.14159265358979323846;

struct Dvec2 {
  double x = 0.0;
  double y = 0.0;
};

// sky.slang's `k_sky_limb`, which sky_reference.h's `sun_disc` carries too; the case "the density is
// the light the sky draws" holds the two to each other.
inline constexpr Dvec3 k_limb{0.48, 0.60, 0.72};

// `k_sun_disc_a` and `k_sun_disc_c`.
inline double coefficient_a() {
  const auto part = [](double weight, double u) { return weight * (1.0 - u) / (1.0 - u / 3.0); };
  return part(0.2126, k_limb.x) + part(0.7152, k_limb.y) + part(0.0722, k_limb.z);
}
inline double coefficient_c() { return 1.0 - coefficient_a(); }

inline Dvec2 xi(u32 word, u32 x, u32 y) {
  return {static_cast<double>(gfx::sun_disc_coordinate(word & 4095u, gfx::sun_disc_turn(x, y))),
          static_cast<double>(
              gfx::sun_disc_coordinate((word >> 12) & 4095u, gfx::sun_disc_turn(y, x)))};
}
inline double share_of(u32 word) { return static_cast<double>(word >> 24) / 255.0; }

// The cosine at the sun's surface below which a share `v` of the disc's light comes from.
inline double limb_cosine(double v) {
  const double a = coefficient_a();
  const double c = coefficient_c();
  double mu = std::sqrt(v / (a + c * std::sqrt(v)));
  for (u32 i = 0; i < 2; ++i)
    mu -= (mu * mu * (a + c * mu) - v) / (mu * (2.0 * a + 3.0 * c * mu));
  return mu;
}

inline Dvec2 sun_point(Dvec2 at) {
  const double mu = limb_cosine(std::max(1.0 - at.x, 1.0 / 16777216.0));
  const double s = std::sqrt(std::max(1.0 - mu * mu, 0.0));
  const double turn = 2.0 * k_pi * at.y;
  return {s * std::cos(turn), s * std::sin(turn)};
}

inline Dvec2 moon_point(Dvec2 at, double towards_sun) {
  const double r = std::sqrt(at.x);
  const double turn = 2.0 * k_pi * at.y;
  const double x = r * std::cos(turn);
  const double y = r * std::sin(turn);
  const double half_chord = std::sqrt(std::max(1.0 - y * y, 0.0));
  const double along = half_chord > 0.0 ? std::clamp(x / half_chord, -1.0, 1.0) : 0.0;
  return {half_chord * (towards_sun + (1.0 - towards_sun) * 0.5 * (along + 1.0)), y};
}

inline void axes(Dvec3 centre, Dvec3& right, Dvec3& up) {
  const double s = centre.z >= 0.0 ? 1.0 : -1.0;
  const double a = -1.0 / (s + centre.z);
  const double b = centre.x * centre.y * a;
  right = {1.0 + s * centre.x * centre.x * a, s * b, -s * centre.x};
  up = {b, s + centre.y * centre.y * a, -centre.y};
}

inline Dvec3 direction(Dvec3 centre, Dvec3 right, Dvec3 up, double radius, Dvec2 p) {
  const double k = std::sin(radius);
  const double x = p.x * k;
  const double y = p.y * k;
  return centre * std::sqrt(std::max(1.0 - x * x - y * y, 0.0)) + right * x + up * y;
}

inline Dvec2 scaled(double share, Dvec2 p) { return {share * p.x, share * p.y}; }

inline Dvec3 sun_direction(Dvec3 centre, double radius, Dvec2 at, double share) {
  Dvec3 right, up;
  axes(centre, right, up);
  return direction(centre, right, up, radius, scaled(share, sun_point(at)));
}

inline Dvec3 moon_direction(Dvec3 centre, Dvec3 sun, double radius, Dvec2 at, double share) {
  Dvec3 right, up;
  const double c = std::clamp(dot(centre, sun), -1.0, 1.0);
  const Dvec3 across = sun - centre * c;
  const double reach = std::sqrt(dot(across, across));
  if (reach > 1e-4) {
    right = across * (1.0 / reach);
    up = cross(centre, right);
  } else {
    axes(centre, right, up);
  }
  return direction(centre, right, up, radius, scaled(share, moon_point(at, c)));
}

// The share of the sun's light from the part of its disc on one side of a line `at` radii from the
// middle (-1 none, 1 all): what a straight edge between a point and the sun leaves of it, and so the
// penumbra's profile. The chord's integral of A + B sqrt(1 - x^2 - y^2), in closed form:
// 2 A h + B pi h^2 / 2 with h^2 = 1 - x^2, integrated over x.
inline double lit_past_edge(double at) {
  const double t = std::clamp(at, -1.0, 1.0);
  const double a = coefficient_a();
  const double b = 1.5 * coefficient_c();
  const double h = std::sqrt(std::max(1.0 - t * t, 0.0));
  const double flat = a * (t * h + std::asin(t) + 0.5 * k_pi);
  const double domed = b * 0.5 * k_pi * (t - t * t * t / 3.0 + 2.0 / 3.0);
  return (flat + domed) / k_pi;
}

}  // namespace engine::sun_disc_ref

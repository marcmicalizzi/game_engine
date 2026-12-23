#pragma once

// **The lamps at a traced hit, on the CPU in double** (roadmap R347; docs/subsystems/renderer.md,
// "What a traced hit is lit by"; docs/experiments/line-light-grounding.md, stage 3). The lamp's
// light at a point as the resolve's `light_sample` gives it (material.slang: the windowed inverse
// square, `brdf_distance_attenuation`, and a spot's cone, `brdf_spot_attenuation`), a lit surface's
// radiance towards a point by `brdf_reference.h`'s `direct` — the BSDF the resolve and a hit call —
// and the **first bounce**: the irradiance at a receiver from every lit face of a closed convex
// room, integrated over the faces by the midpoint rule,
//
//   E(x) = sum over faces of the integral of L(y -> x) cos(theta_x) cos(theta_y) / r^2 dA(y),
//
// with L(y -> x) the face's lamp-lit radiance towards x (view-dependent: the BSDF's, not a
// Lambertian's) and no occlusion, which a convex room has none of between its faces or from the
// lamp inside it. What a world-space cache holds at x after it settles is that over pi: the mean
// radiance of the cosine-weighted hemisphere (renderer.md, "Indirect light: the world-space
// cache"), where no bounce past the first reaches it.

#include <brdf_reference.h>
#include <algorithm>
#include <cmath>
#include <cstddef>

namespace hit_lamps_ref {

using engine::brdf_ref::Dvec3;

struct Lamp {
  Dvec3 position;
  Dvec3 color{1.0, 1.0, 1.0};  // linear, of luminance 1 as `read_lamp` gives it
  double intensity = 1.0;
  double reach = 1.0;  // metres; the window's end
  bool spot = false;
  Dvec3 axis;  // unit, the way the light goes
  double cos_inner = 1.0;
  double cos_outer = 0.0;
  // R459: the picture a spot throws, null for none, and the two steps over the surface it is
  // averaged over (`brdf_reference.h`'s `picture_attenuation`): the ray's width at the hit.
  const engine::brdf_ref::Picture* picture = nullptr;
  Dvec3 picture_dp_dx;
  Dvec3 picture_dp_dy;
};

// `light_sample`'s point and spot light: the radiance arriving at `p`, the unit direction towards
// the lamp, and the distance.
inline Dvec3 lamp_radiance(const Lamp& lamp, Dvec3 p, Dvec3& towards, double& distance) {
  const Dvec3 to_light = lamp.position - p;
  const double d2 = engine::brdf_ref::dot(to_light, to_light);
  distance = std::sqrt(d2);
  towards = to_light * (1.0 / (distance > 0.0 ? distance : 1.0));
  double attenuation = engine::brdf_ref::distance_attenuation(d2, lamp.reach);
  if (lamp.spot) {
    attenuation *=
        engine::brdf_ref::spot_attenuation(towards * -1.0, lamp.axis, lamp.cos_inner, lamp.cos_outer);
  }
  const Dvec3 radiance = lamp.color * (lamp.intensity * attenuation);
  if (!lamp.spot || lamp.picture == nullptr) return radiance;
  return radiance * engine::brdf_ref::picture_attenuation(to_light * -1.0, lamp.axis, *lamp.picture,
                                                          lamp.picture_dp_dx, lamp.picture_dp_dy);
}

// A surface of this albedo and roughness at `p`, facing `normal`, lit by the lamp and seen from
// `eye`: its radiance towards the eye (`brdf_reference.h`'s `direct`, as the resolve and a traced
// hit take a light). Zero where the lamp is behind it.
inline Dvec3 lit_radiance(Dvec3 albedo, double roughness, double metallic, Dvec3 p, Dvec3 normal,
                          Dvec3 eye, const Lamp& lamp) {
  Dvec3 towards;
  double distance = 0.0;
  const Dvec3 radiance = lamp_radiance(lamp, p, towards, distance);
  if (engine::brdf_ref::dot(normal, towards) <= 0.0) return Dvec3{};
  engine::brdf_ref::Surface s;
  s.position = p;
  s.normal = normal;
  s.view = engine::brdf_ref::normalize(eye - p);
  s.albedo = albedo;
  s.roughness = roughness;
  s.metallic = metallic;
  return engine::brdf_ref::direct(s, towards, radiance);
}

// **The shadowed value's estimate** (`hit_lamps`' one ray, hit_shade.slang): the lamps' terms at a
// hit `lit[i]` (the hit's radiance from lamp i, unshadowed) and whether each lamp is seen. The hit
// chooses lamp j with probability w_j / W (w a term's luminance, W their sum) and returns the
// unshadowed sum S where j is seen, and S − L_j W / w_j, clamped at zero per channel, where it is
// not: two outcomes a hit where one lamp of two is hidden. Their mean over the choice is the
// shadowed sum Σ v_i L_i where no clamp binds; the variance, per channel, is what a mean over N
// frames divides by N. w is `brdf_reference.h`'s `luminance`, the weights `hit_lamps` takes.
inline Dvec3 shadowed_outcome(const Dvec3* lit, const bool* seen, std::size_t count,
                              std::size_t j) {
  Dvec3 sum;
  double total = 0.0;
  for (std::size_t i = 0; i < count; ++i) {
    sum = sum + lit[i];
    total += std::max(engine::brdf_ref::luminance(lit[i]), 0.0);
  }
  if (seen[j]) return sum;
  const Dvec3 r = sum - lit[j] * (total / engine::brdf_ref::luminance(lit[j]));
  return Dvec3{std::max(r.x, 0.0), std::max(r.y, 0.0), std::max(r.z, 0.0)};
}
struct ShadowedEstimate {
  Dvec3 sum;       // S, the unshadowed value
  Dvec3 shadowed;  // Σ v_i L_i
  Dvec3 mean;      // the estimate's mean over the choice
  Dvec3 variance;  // its variance over the choice, per channel
};
inline ShadowedEstimate shadowed_estimate(const Dvec3* lit, const bool* seen, std::size_t count) {
  ShadowedEstimate e;
  double total = 0.0;
  for (std::size_t i = 0; i < count; ++i) {
    e.sum = e.sum + lit[i];
    if (seen[i]) e.shadowed = e.shadowed + lit[i];
    total += std::max(engine::brdf_ref::luminance(lit[i]), 0.0);
  }
  if (!(total > 0.0)) return e;
  for (std::size_t j = 0; j < count; ++j) {
    const double w = engine::brdf_ref::luminance(lit[j]);
    if (w > 0.0) e.mean = e.mean + shadowed_outcome(lit, seen, count, j) * (w / total);
  }
  for (std::size_t j = 0; j < count; ++j) {
    const double w = engine::brdf_ref::luminance(lit[j]);
    if (!(w > 0.0)) continue;
    const Dvec3 d = shadowed_outcome(lit, seen, count, j) - e.mean;
    e.variance = e.variance + Dvec3{d.x * d.x, d.y * d.y, d.z * d.z} * (w / total);
  }
  return e;
}

// A rectangle `origin + a u + b v`, a and b in [0, 1], facing `normal` (into the room).
struct Face {
  Dvec3 origin, u, v, normal;
};

// The first bounce's irradiance at `x` (facing `nx`) from the lamp-lit faces, every face a grid of
// `steps` x `steps` midpoint cells. A face in the receiver's own plane adds nothing (its cosine is
// zero), so the receiver's face may be in the list.
inline Dvec3 first_bounce_irradiance(Dvec3 x, Dvec3 nx, const Face* faces, std::size_t count,
                                     Dvec3 albedo, double roughness, const Lamp& lamp,
                                     unsigned steps) {
  Dvec3 sum;
  for (std::size_t f = 0; f < count; ++f) {
    const Face& face = faces[f];
    const double area = std::sqrt(engine::brdf_ref::dot(face.u, face.u) * engine::brdf_ref::dot(face.v, face.v));
    const double cell = area / (static_cast<double>(steps) * static_cast<double>(steps));
    for (unsigned i = 0; i < steps; ++i) {
      for (unsigned j = 0; j < steps; ++j) {
        const double a = (static_cast<double>(i) + 0.5) / static_cast<double>(steps);
        const double b = (static_cast<double>(j) + 0.5) / static_cast<double>(steps);
        const Dvec3 y = face.origin + face.u * a + face.v * b;
        const Dvec3 d = y - x;
        const double r2 = engine::brdf_ref::dot(d, d);
        if (r2 < 1e-12) continue;
        const Dvec3 w = d * (1.0 / std::sqrt(r2));
        const double cos_x = engine::brdf_ref::dot(nx, w);
        const double cos_y = -engine::brdf_ref::dot(face.normal, w);
        if (cos_x <= 0.0 || cos_y <= 0.0) continue;
        const Dvec3 l = lit_radiance(albedo, roughness, 0.0, y, face.normal, x, lamp);
        sum = sum + l * (cos_x * cos_y / r2 * cell);
      }
    }
  }
  return sum;
}

}  // namespace hit_lamps_ref

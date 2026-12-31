#pragma once

// Snow on things (roadmap W410; docs/subsystems/renderer.md, "Snow on things"): snow_cover.slang's
// arithmetic in double, over the standard library alone, so that the mask level's own test can hold
// the ground's rule to it as the shader's probe is held. Change one and the other in the same commit.

#include <algorithm>
#include <cmath>

namespace snow_ref {

struct Vec {
  double x = 0;
  double y = 0;
  double z = 0;
};

inline double slope_of(double degrees) {
  return std::tan(std::clamp(degrees, 0.0, 89.5) * 3.14159265358979323846 / 180.0);
}

// The unit normal of a plane `pitch_deg` from level that faces `azimuth_deg`, from +x towards +z.
inline Vec tilted(double pitch_deg, double azimuth_deg) {
  const double p = pitch_deg * 3.14159265358979323846 / 180.0;
  const double a = azimuth_deg * 3.14159265358979323846 / 180.0;
  return {std::sin(p) * std::cos(a), std::cos(p), std::sin(p) * std::sin(a)};
}

// The ground's numbers (`engine.scene.TerrainMaskPriors`, its defaults), metres and degrees.
struct Rule {
  double snowline = 0;
  double blend = 0;
  double aspect = 0;
  double pole_x = 0;
  double pole_z = -1;
  double max_deg = 55;
  double slope_blend_deg = 3;
};

inline double step(double lo, double hi, double v) {
  if (hi <= lo) return v >= hi ? 1.0 : 0.0;
  const double t = std::clamp((v - lo) / (hi - lo), 0.0, 1.0);
  return t * t * (3.0 - 2.0 * t);
}

// `snow_rule`: the share at a face looking along `n`, `height` metres up, whose snow slides at
// `slide_deg`.
inline double rule(const Rule& r, double height, const Vec& n, double slide_deg) {
  if (n.y <= 1e-4) return 0.0;
  const double x = n.x / n.y;
  const double z = n.z / n.y;
  const double g = std::sqrt(x * x + z * z);
  const double facing = std::clamp((x * r.pole_x + z * r.pole_z) / std::max(g, 0.1), -1.0, 1.0);
  const double line = r.snowline - r.aspect * facing;
  return step(line - 0.5 * r.blend, line + 0.5 * r.blend, height) *
         (1.0 - step(slope_of(slide_deg - r.slope_blend_deg), slope_of(slide_deg + r.slope_blend_deg),
                     g));
}
inline double rule(const Rule& r, double height, const Vec& n) {
  return rule(r, height, n, r.max_deg);
}

// `snow_share`.
inline double share(double w, double height, double height_blend, bool raised) {
  if (w <= 0.0) return 0.0;
  if (w >= 1.0) return 1.0;
  if (!raised || height_blend <= 0.0) return w;
  const double over = height + w;
  const double under = 0.5 + (1.0 - w);
  const double top = std::max(over, under) - height_blend;
  const double snow = std::max(over - top, 0.0);
  return snow / (snow + std::max(under - top, 0.0));
}

// `terrain_lobe_metallic` (terrain_material.slang).
inline double lobe_metallic(double a, double w) {
  const double k = 0.04;
  const double c = k * (w - 1.0);
  if (c <= 0.0) return 0.0;
  const double b = a + k * (w - 2.0);
  return 2.0 * c / (b + std::sqrt(b * b + 4.0 * k * c));
}

struct Surface {
  Vec albedo;
  double metallic = 0;
};

// `snow_lay`'s colour and metal.
inline Surface lay(const Surface& under, double s, const Vec& colour, double lobe) {
  const auto mix = [s](double a, double b) { return a + (b - a) * s; };
  const Vec c{mix(under.albedo.x, colour.x), mix(under.albedo.y, colour.y),
              mix(under.albedo.z, colour.z)};
  const double metal = under.metallic * (1.0 - s);
  const double m = lobe_metallic((c.x + c.y + c.z) / 3.0, mix(1.0, lobe));
  return {{c.x / (1.0 - m), c.y / (1.0 - m), c.z / (1.0 - m)}, 1.0 - (1.0 - m) * (1.0 - metal)};
}

}  // namespace snow_ref

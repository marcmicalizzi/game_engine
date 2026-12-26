#pragma once

// The solid as the kernel works on it: its surface as integer half-spaces in the law's frame.

#include "cell.h"

#include <domain/fracture/fracture.h>

#include <cmath>
#include <span>

namespace engine::fracture {

// A vertex this many steps from a facet's plane still lies on it: a flat face off the axes is no
// longer flat once its corners are rounded to the grid, each by up to sqrt(3)/2, and an importer's
// flat face was not quite flat before.
inline constexpr f64 k_facet_tolerance = 2.0;

// The most the chunks' volume may differ from the source's, in steps times the source's area: a
// facet's plane passes within `k_facet_tolerance` of its vertices, and a corner rounded to an
// eighth moves sqrt(3)/16; 2.11 together to first order, and the rest is room for the second
// (docs/subsystems/fracture.md, "Volume").
inline constexpr f64 k_volume_steps = 3.0;

struct Solid {
  Vector<Plane> planes;       // one a facet
  Vector<f64> plane_lengths;  // |(a, b, c)|
  Vector<Facet> facets;
  ConvexCell body;  // the half-spaces' intersection: what is broken
  Vec3i lo{}, hi{};
  Vec3i middle{};  // the mean of the vertices, inside a convex solid

  f64 frame[3][3] = {};
  f64 origin[3] = {};
  f64 step = 0.0;
  f64 volume_m3 = 0.0;
  f64 area_m2 = 0.0;
  u64 key = 0;
};

Refusal build_solid(const SolidSource& source, const FractureLaw& law,
                    const FractureOptions& options, Solid& out, FractureReport& report);

// A lattice point or a grid point as 63 bits, for welding. |coordinate| < 2^20.
constexpr u64 pack_point(const Vec3i& p) noexcept {
  constexpr i64 k_bias = i64{1} << 20;
  return (static_cast<u64>(p.x + k_bias) << 42) | (static_cast<u64>(p.y + k_bias) << 21) |
         static_cast<u64>(p.z + k_bias);
}

// Six times the signed volume under one triangle, from the frame's origin. At most 6 * 2^60 for
// coordinates of 2^20, so it fits.
constexpr i64 six_volume(const Vec3i& a, const Vec3i& b, const Vec3i& c) noexcept {
  const i64 bx = b.x, by = b.y, bz = b.z;
  const i64 cx = c.x, cy = c.y, cz = c.z;
  return a.x * (by * cz - bz * cy) + a.y * (bz * cx - bx * cz) + a.z * (bx * cy - by * cx);
}

// The source's corners of one triangle and where a point lies among them. Affine, so it holds
// beyond the triangle, over the whole flat face the triangle is part of.
struct SurfaceMap {
  u32 corner[3] = {0, 0, 0};
  f64 a[3] = {}, e1[3] = {}, e2[3] = {};
  f64 d11 = 0.0, d12 = 0.0, d22 = 0.0, scale = 0.0;

  SurfaceMap(const SolidSource& source, u32 triangle) noexcept {
    for (u32 k = 0; k < 3; ++k)
      corner[k] = source.indices[usize{triangle} * 3 + k];
    for (usize k = 0; k < 3; ++k) {
      a[k] = static_cast<f64>(source.positions[corner[0]][k]);
      e1[k] = static_cast<f64>(source.positions[corner[1]][k]) - a[k];
      e2[k] = static_cast<f64>(source.positions[corner[2]][k]) - a[k];
    }
    d11 = e1[0] * e1[0] + e1[1] * e1[1] + e1[2] * e1[2];
    d12 = e1[0] * e2[0] + e1[1] * e2[1] + e1[2] * e2[2];
    d22 = e2[0] * e2[0] + e2[1] * e2[1] + e2[2] * e2[2];
    const f64 area = d11 * d22 - d12 * d12;
    scale = area > 0.0 ? 1.0 / area : 0.0;
  }

  void weights(const Vec3& p, f64 (&w)[3]) const noexcept {
    f64 p1 = 0.0;
    f64 p2 = 0.0;
    for (usize k = 0; k < 3; ++k) {
      const f64 d = static_cast<f64>(p[k]) - a[k];
      p1 += d * e1[k];
      p2 += d * e2[k];
    }
    w[1] = (d22 * p1 - d12 * p2) * scale;
    w[2] = (d11 * p2 - d12 * p1) * scale;
    w[0] = 1.0 - w[1] - w[2];
  }

  // Unit length unless the three corners' normals cancel.
  Vec3 normal(const SolidSource& source, const f64 (&w)[3]) const noexcept {
    f64 n[3] = {};
    for (u32 c = 0; c < 3; ++c)
      for (usize k = 0; k < 3; ++k)
        n[k] += w[c] * static_cast<f64>(source.normals[corner[c]][k]);
    const f64 size = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    if (!(size > 0.0)) return Vec3{};
    return Vec3{static_cast<f32>(n[0] / size), static_cast<f32>(n[1] / size),
                static_cast<f32>(n[2] / size)};
  }

  Vec2 uv(const SolidSource& source, const f64 (&w)[3]) const noexcept {
    f64 t[2] = {};
    for (u32 c = 0; c < 3; ++c)
      for (usize k = 0; k < 2; ++k)
        t[k] += w[c] * static_cast<f64>(source.uvs[corner[c]][k]);
    return Vec2{static_cast<f32>(t[0]), static_cast<f32>(t[1])};
  }
};

}  // namespace engine::fracture

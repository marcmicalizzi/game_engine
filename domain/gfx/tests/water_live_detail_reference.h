#pragma once

// **A live body's flow drawn on its surface, in double** (roadmap R274; docs/water-shading.md,
// "The flow's own surface"): water_live_detail.slang and the part of water.slang it stands on
// (`water_live_flow`, `water_live_total`, `water_channel_noise`), name for name and step for step.
// Which of its numbers are derived, a source's or the engine's own is said beside the shader's.

#include "water_reference.h"

#include <domain/gfx/water_live_grid.h>

#include <algorithm>
#include <array>
#include <cmath>

namespace engine::water_ref {

struct Slope2 {
  double x = 0.0;
  double z = 0.0;
};
// By reference: MSVC at /O2 miscompiles a struct this size passed by value to two calls of one
// expression in a function it inlines (compiler_canary_tests.cpp).
inline Slope2 operator+(const Slope2& a, const Slope2& b) { return {a.x + b.x, a.z + b.z}; }
inline Slope2 operator-(const Slope2& a, const Slope2& b) { return {a.x - b.x, a.z - b.z}; }
inline Slope2 operator*(const Slope2& a, double k) { return {a.x * k, a.z * k}; }
inline double dot2(const Slope2& a, const Slope2& b) { return a.x * b.x + a.z * b.z; }
inline double length2(const Slope2& a) { return std::sqrt(dot2(a, a)); }

// `water_channel_noise`: the value and its gradient a cell.
struct ChannelNoise {
  double value = 0.0;
  Slope2 slope;
};
// As in water.slang, it follows the code of Inigo Quilez's article "Gradient noise derivatives"
// (MIT License, by the site's index of articles; read at iquilezles.org on 2026-12-24):
// third_party/LICENSES.md, "Routines that follow a source".
// engine-credit: Gradient noise derivatives
inline ChannelNoise channel_noise(double x, double z, u32 seed) {
  constexpr double r = 0.70710678;
  constexpr Slope2 gradients[8] = {{1.0, 0.0},  {r, r},   {0.0, 1.0},  {-r, r},
                                   {-1.0, 0.0}, {-r, -r}, {0.0, -1.0}, {r, -r}};
  const double ix = std::floor(x);
  const double iz = std::floor(z);
  const double fx = x - ix;
  const double fz = z - iz;
  const auto fade = [](double f) { return f * f * f * (f * (f * 6.0 - 15.0) + 10.0); };
  const auto fade_slope = [](double f) { return 30.0 * f * f * (f * (f - 2.0) + 1.0); };
  const double ux = fade(fx);
  const double uz = fade(fz);
  const i32 cx = static_cast<i32>(ix) + static_cast<i32>(seed % 4093u);
  const i32 cz = static_cast<i32>(iz) + static_cast<i32>((seed / 4093u) % 4093u);
  const Slope2 a = gradients[(hash2(cx, cz) >> 13) & 7u];
  const Slope2 b = gradients[(hash2(cx + 1, cz) >> 13) & 7u];
  const Slope2 c = gradients[(hash2(cx, cz + 1) >> 13) & 7u];
  const Slope2 d = gradients[(hash2(cx + 1, cz + 1) >> 13) & 7u];
  const double va = dot2(a, {fx, fz});
  const double vb = dot2(b, {fx - 1.0, fz});
  const double vc = dot2(c, {fx, fz - 1.0});
  const double vd = dot2(d, {fx - 1.0, fz - 1.0});
  const double k4 = va - vb - vc + vd;
  ChannelNoise o;
  o.value = va + ux * (vb - va) + uz * (vc - va) + ux * uz * k4;
  o.slope = a + (b - a) * ux + (c - a) * uz + (a - b - c + d) * (ux * uz) +
            Slope2{fade_slope(fx) * (vb - va + uz * k4), fade_slope(fz) * (vc - va + ux * k4)};
  return o;
}

// `water_live_flow`: `state` the three planes h, hu, hv one behind the other.
struct LiveFlow {
  Slope2 velocity;  // m/s along the body's x and z
  double depth = 0.0;
};
inline LiveFlow live_flow(const gfx::WaterLiveGrid& g, const float* state, double x, double z) {
  LiveFlow o;
  if (!(g.manning_n > 0.0f)) return o;
  const double cell = static_cast<double>(g.cell_m);
  const double fx = (x - static_cast<double>(g.origin_x)) / cell;
  const double fz = (z - static_cast<double>(g.origin_z)) / cell;
  if (!(fx >= 0.0 && fz >= 0.0 && fx <= g.nx && fz <= g.ny)) return o;
  const double cx = std::clamp(fx - 0.5, 0.0, static_cast<double>(g.nx - 1));
  const double cz = std::clamp(fz - 0.5, 0.0, static_cast<double>(g.ny - 1));
  const u32 ix = std::min(static_cast<u32>(cx), g.nx - 2);
  const u32 iz = std::min(static_cast<u32>(cz), g.ny - 2);
  const double tx = cx - ix;
  const double tz = cz - iz;
  const u32 k = iz * g.nx + ix;
  const u32 plane = g.nx * g.ny;
  const u32 at[4] = {k, k + 1, k + g.nx, k + g.nx + 1};
  const double bw[4] = {(1.0 - tx) * (1.0 - tz), tx * (1.0 - tz), (1.0 - tx) * tz, tx * tz};
  double share = 0.0;
  double water = 0.0;
  Slope2 momentum;
  for (u32 i = 0; i < 4; ++i) {
    if (!(state[at[i]] > g.dry_depth_m)) continue;
    share += bw[i];
    water += bw[i] * static_cast<double>(state[at[i]]);
    momentum = momentum + Slope2{static_cast<double>(state[at[i] + plane]),
                                 static_cast<double>(state[at[i] + 2 * plane])} *
                              bw[i];
  }
  if (!(water > 0.0)) return o;
  o.velocity = momentum * (1.0 / water);
  o.depth = water / share;
  return o;
}

// `water_live_total`: `flume` is the shader's `k_water_live_flume`.
inline double live_total(const LiveFlow& f, bool flume) {
  if (!(f.depth > 0.0)) return 0.0;
  const double speed = length2(f.velocity);
  const double rms =
      flume ? live_flume_rms(speed, f.depth) : live_slope_rms(speed / std::sqrt(9.81 * f.depth));
  return rms * rms;
}

inline constexpr double k_live_noise_grad2 = 0.780230;
inline constexpr double k_live_noise_wavenumber = 4.0949;
inline constexpr double k_live_noise_blur = 2.1277;
inline constexpr double k_live_detail_steepest = 0.12;
inline constexpr double k_live_standing_share = 0.47;
inline constexpr double k_live_standing_speed = 0.95;
inline constexpr double k_live_standing_tension = 7.2931276e-5;

inline double live_detail_kept(double cell, double footprint) {
  if (!(footprint > 0.0)) return 1.0;
  const double r = cell / footprint;
  const double band = brdf_ref::clamp01(0.5 * r - 1.0);
  return band * band * (1.0 - k_live_noise_blur / std::max(r * r, 4.0));
}

inline double live_standing_k(double surface, double depth) {
  const double u = k_live_standing_speed * surface;
  const double square = u * u;
  const double u2 =
      0.5 *
      (square + std::sqrt(std::max(square * square - 4.0 * 9.81 * k_live_standing_tension, 0.0)));
  const double y = std::max(9.81 * depth / u2, 1.0 / 0.9);
  return std::sqrt(y * y - std::exp(1.0 - y)) / depth;
}

inline double live_stands(double surface, double surface_froude) {
  return brdf_ref::clamp01((surface - 0.23) / (0.30 - 0.23)) *
         brdf_ref::clamp01((surface_froude - 0.30) / (0.41 - 0.30));
}

inline Slope2 live_crests(double x, double z, double cell, const Slope2& n, u32 seed) {
  const Slope2 s = channel_noise(x / cell, z / cell, seed).slope;
  const Slope2 along = n * dot2(s, n);
  return (along * std::sqrt(1.6) + (s - along) * std::sqrt(0.4)) *
         (1.0 / std::sqrt(k_live_noise_grad2));
}

// The two rungs of the ladder a wanted cell lies between, and the upper one's share.
struct LiveRungs {
  int rung = 0;
  double cell = 0.0;
  double upper = 0.0;
};
inline LiveRungs live_rungs(double wanted) {
  LiveRungs o;
  const double rung = std::floor(std::log2(wanted));
  o.rung = static_cast<int>(rung);
  o.cell = std::exp2(rung);
  const double ratio = wanted / o.cell;
  o.upper = brdf_ref::clamp01((ratio * ratio - 1.0) / 3.0);
  return o;
}

// The two normals of the standing crests and the second set's share, for a flow along the unit `d`.
struct LiveFronts {
  Slope2 left;
  Slope2 right;
  double second = 0.0;
};
inline LiveFronts live_fronts(const Slope2& d, double froude) {
  const double c = std::min(1.0 / froude, 1.0);
  const double s = std::sqrt(std::max(1.0 - c * c, 0.0));
  LiveFronts o;
  o.left = {d.x * c - d.z * s, d.x * s + d.z * c};
  o.right = {d.x * c + d.z * s, d.z * c - d.x * s};
  o.second = 0.5 * brdf_ref::clamp01((froude - 1.0) / 0.2);
  return o;
}

inline Slope2 live_standing(const LiveFlow& f, double x, double z, double footprint,
                            double variance, double* drawn) {
  const double speed = length2(f.velocity);
  const LiveRungs r =
      live_rungs(k_live_noise_wavenumber / live_standing_k(k_live_surface_factor * speed, f.depth));
  const LiveFronts fronts =
      live_fronts(f.velocity * (1.0 / speed), speed / std::sqrt(9.81 * f.depth));
  Slope2 slope;
  for (int i = 0; i < 2; ++i) {
    const double l = i == 0 ? r.cell : 2.0 * r.cell;
    const double v = variance * (i == 0 ? 1.0 - r.upper : r.upper) * live_detail_kept(l, footprint);
    if (!(v > 0.0)) continue;
    *drawn += v;
    const u32 seed = 1628u + 7u * static_cast<u32>(r.rung + i + 32);
    slope = slope + live_crests(x, z, l, fronts.left, seed) * std::sqrt(v * (1.0 - fronts.second));
    if (fronts.second > 0.0)
      slope =
          slope + live_crests(x, z, l, fronts.right, seed + 1000u) * std::sqrt(v * fronts.second);
  }
  return slope;
}

struct LivePhases {
  Slope2 offset[2];
  double weight[2] = {0.0, 0.0};
  double norm = 0.0;
};
inline LivePhases live_phases(const Slope2& surface, double x, double z, double time) {
  const double phase = channel_noise(x / 12.0, z / 12.0, 274u).value;
  LivePhases ph;
  for (int k = 0; k < 2; ++k) {
    const double s = time + 0.5 * k + phase;
    const double cycle = std::floor(s);
    const double t = s - cycle;
    const u32 h = hash2(static_cast<i32>(cycle) & 1023, 548 + k);
    const Slope2 jump{static_cast<double>(h & 0xffffu) * (37.0 / 65536.0),
                      static_cast<double>(h >> 16) * (37.0 / 65536.0)};
    ph.offset[k] = surface * t + jump;
    ph.weight[k] = 1.0 - std::abs(2.0 * t - 1.0);
  }
  ph.norm = 1.0 / std::sqrt(ph.weight[0] * ph.weight[0] + ph.weight[1] * ph.weight[1]);
  return ph;
}

inline std::array<double, 3> live_octaves(double cell_m, double depth) {
  std::array<double, 3> w{};
  double sum = 0.0;
  for (u32 o = 0; o < 3; ++o) {
    const double r = cell_m / static_cast<double>(1u << o) / depth;
    const double v = r / (1.0 + r * r);
    w[o] = v * v;
    sum += w[o];
  }
  for (double& v : w)
    v /= sum;
  return w;
}

inline Slope2 live_carried_slope(const LiveFlow& f, double cell_m, double x, double z, double time,
                                 double footprint, double variance, double* drawn) {
  const LivePhases ph = live_phases(f.velocity * k_live_surface_factor, x, z, time);
  const std::array<double, 3> w = live_octaves(cell_m, f.depth);
  Slope2 slope;
  double l = cell_m;
  for (u32 o = 0; o < 3; ++o) {
    const double v = variance * w[o] * live_detail_kept(l, footprint);
    if (v > 0.0) {
      *drawn += v;
      Slope2 s;
      for (u32 k = 0; k < 2; ++k) {
        s = s + channel_noise((x - ph.offset[k].x) / l + 17.31 * o,
                              (z - ph.offset[k].z) / l + 41.73 * o, 628u + 101u * o)
                        .slope *
                    ph.weight[k];
      }
      slope = slope + s * (ph.norm * std::sqrt(v / k_live_noise_grad2));
    }
    l *= 0.5;
  }
  return slope;
}

// `water_live_detail`: `carried` and `standing` the two parts of the slope it adds, `drawn` their
// variance and `dropped` what is left the lobe.
struct LiveDetail {
  Slope2 carried;
  Slope2 standing;
  double drawn = 0.0;
  double drawn_standing = 0.0;
  double dropped = 0.0;
  Slope2 slope() const { return carried + standing; }
};
inline LiveDetail live_detail(const LiveFlow& f, double cell_m, double x, double z, double time,
                              double footprint, bool flume) {
  LiveDetail o;
  const double total = live_total(f, flume);
  o.dropped = total;
  const double shown = brdf_ref::clamp01(total / 1.0e-7 - 1.0) *
                       brdf_ref::clamp01((f.depth - 0.005) / (0.020 - 0.005));
  if (!(shown > 0.0)) return o;
  const double variance = shown * std::min(total, k_live_detail_steepest * k_live_detail_steepest);
  const double surface = k_live_surface_factor * length2(f.velocity);
  const double standing =
      k_live_standing_share * live_stands(surface, surface / std::sqrt(9.81 * f.depth));
  o.carried =
      live_carried_slope(f, cell_m, x, z, time, footprint, variance * (1.0 - standing), &o.drawn);
  if (standing > 0.0)
    o.standing = live_standing(f, x, z, footprint, variance * standing, &o.drawn_standing);
  o.drawn += o.drawn_standing;
  o.dropped = std::max(total - o.drawn, 0.0);
  return o;
}

}  // namespace engine::water_ref

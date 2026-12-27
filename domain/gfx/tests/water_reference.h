#pragma once

// The resolve's water branch (domain/gfx/shaders/water.slang) in double precision on the CPU: the
// same waves, the same Fresnel, the same bottom and the same glitter, written out again so the
// shading test (water_tests.cpp) holds the GPU to a second implementation rather than to numbers
// someone wrote down. Change one and the other in the same commit (docs/subsystems/water.md).
//
// Two things are mirrored exactly rather than in double: the phase hash, which is integer
// arithmetic, and the frequencies' rounding to whole cycles per period, which is an integer once
// rounded. Everything else is double, the GPU's float within Vulkan's precision of it.

#include "brdf_reference.h"

#include <core/base/types.h>
#include <domain/gfx/visibility_resolve.h>
#include <domain/gfx/water_live_grid.h>
#include <domain/gfx/water_spectrum.h>
#include <domain/gfx/water_swash.h>
#include <domain/gfx/water_whitecaps.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace engine::water_ref {

using brdf_ref::Dvec3;

inline constexpr double k_ior = 1.33;
inline constexpr double k_f0 = ((1.33 - 1.0) / (1.33 + 1.0)) * ((1.33 - 1.0) / (1.33 + 1.0));
inline constexpr double k_g = 9.81;
inline constexpr double k_period_s = 1024.0;
inline constexpr double k_two_pi = 6.283185307179586476925286766559;
inline constexpr double k_calm_depth = 0.25;
inline constexpr double k_length[4] = {1.0, 0.62, 0.38, 0.24};
inline constexpr double k_amplitude[4] = {1.0, 0.55, 0.32, 0.18};
inline constexpr double k_turn[4] = {0.0, 0.55, -0.8, 0.35};

struct Params {
  Dvec3 shallow;
  Dvec3 deep;
  double roughness = 0.08;
  double depth_fade = 3.0;
  double amplitude = 0.0;
  double wavelength = 1.0;
  double chop = 0.0;
  double shore = 0.0;
  double dir_x = 1.0;
  double dir_z = 0.0;
  u32 seed = 1;
};

inline Params params_of(const gfx::ResolveMaterial& m) {
  Params p;
  p.shallow = brdf_ref::dvec3(m.albedo);
  p.roughness = static_cast<double>(m.albedo.w);
  p.deep = brdf_ref::dvec3(m.uv_transform);
  p.depth_fade = static_cast<double>(m.uv_transform.w);
  p.amplitude = static_cast<double>(m.uv_offset.x);
  p.wavelength = static_cast<double>(m.uv_offset.y);
  // With the gusts' bit the slot is their word (`gust_of` below), and there is no chop.
  if ((m.flags & gfx::k_material_water_gusts) == 0) p.chop = static_cast<double>(m.uv_offset.z);
  p.shore = static_cast<double>(m.uv_offset.w);
  p.dir_x = static_cast<double>(m.normal_scale);
  p.dir_z = static_cast<double>(m.occlusion_strength);
  p.seed = m.sampler;
  return p;
}

// The mix is lowbias32's (Chris Wellons, hash-prospector, The Unlicense): the credit is at
// `hex_hash` in domain/gfx/shaders/hex_lattice.slang.
// engine-credit: hash-prospector
inline double phase(u32 seed, u32 wave) {
  u32 h = seed * 0x9E3779B9u + (wave + 1u) * 0x85EBCA6Bu;
  h ^= h >> 16;
  h *= 0x7FEB352Du;
  h ^= h >> 15;
  h *= 0x846CA68Bu;
  h ^= h >> 16;
  return static_cast<double>(h >> 8) * (1.0 / 16777216.0);
}

inline double frac(double v) { return v - std::floor(v); }

// The waves' normal at body-local (x, z) at clock `time`, with `footprint` metres a pixel.
inline Dvec3 normal(const Params& w, double x, double z, double time, double footprint,
                    double depth) {
  double sx = 0.0;
  double sz = 0.0;
  const double calm = brdf_ref::clamp01(depth / k_calm_depth);
  for (u32 i = 0; i < 4; ++i) {
    const double lambda = w.wavelength * k_length[i];
    const double a = w.amplitude * k_amplitude[i] * calm;
    const double turn = w.chop * k_turn[i] * (0.5 * 3.14159265358979);
    const double c = std::cos(turn);
    const double s = std::sin(turn);
    const double dx = w.dir_x * c - w.dir_z * s;
    const double dz = w.dir_x * s + w.dir_z * c;
    const double k = k_two_pi / lambda;
    const double cycles = std::floor(std::sqrt(k_g * k) * (k_period_s / k_two_pi) + 0.5);
    const double along = (dx * x + dz * z) / lambda;
    const double travel = frac(cycles * (time / k_period_s));
    const double cyc = frac(frac(along) - travel + phase(w.seed, i));
    const double keep = footprint > 0.0 ? brdf_ref::clamp01(lambda / (2.0 * footprint) - 1.0) : 1.0;
    const double g = a * k * keep * std::cos(k_two_pi * cyc);
    sx += dx * g;
    sz += dz * g;
  }
  return brdf_ref::normalize(Dvec3{-sx, 1.0, -sz});
}

// water.slang's `water_normal_spectrum` (gfx::k_material_water_spectrum, water_spectrum.h): the
// table's Gerstner waves summed in double, each wave's numbers the float the GPU reads.
// water_waves.slang's `water_envelope`: a wave's complex envelope at (u, v) cells, u periodic in
// `cells`, and its derivatives in u and v (S100 stage B; water_spectrum.h, "Every wave is a narrow
// band").
struct Envelope {
  double e[2] = {0.0, 0.0};
  double du[2] = {0.0, 0.0};
  double dv[2] = {0.0, 0.0};
};
inline Envelope envelope(double u, double v, double cells, u32 salt) {
  const double cu = std::floor(u);
  const double cv = std::floor(v);
  const double fu = u - cu;
  const double fv = v - cv;
  const double u0 = cu - cells * std::floor(cu / cells);
  const double u1 = u0 + 1.0 >= cells ? 0.0 : u0 + 1.0;
  const u32 iu0 = static_cast<u32>(u0);
  const u32 iu1 = static_cast<u32>(u1);
  const u32 iv0 = static_cast<u32>(static_cast<i32>(cv));
  const u32 iv1 = iv0 + 1u;
  const auto value = [&](u32 a, u32 b, u32 c) {
    const u32 h = gfx::water_envelope_hash(a, b, salt);
    return static_cast<double>(c == 0 ? (h & 0xffffu) : (h >> 16)) * (1.0 / 32767.5) - 1.0;
  };
  const double su = fu * fu * (3.0 - 2.0 * fu);
  const double sv = fv * fv * (3.0 - 2.0 * fv);
  const double dsu = 6.0 * fu * (1.0 - fu);
  const double dsv = 6.0 * fv * (1.0 - fv);
  Envelope r;
  for (u32 c = 0; c < 2; ++c) {
    const double a = value(iu0, iv0, c), b = value(iu1, iv0, c);
    const double g = value(iu0, iv1, c), d = value(iu1, iv1, c);
    const double ab = a + (b - a) * su;
    const double gd = g + (d - g) * su;
    r.e[c] = (ab + (gd - ab) * sv) * gfx::k_water_envelope_gain;
    r.du[c] = ((b - a) + ((d - g) - (b - a)) * sv) * dsu * gfx::k_water_envelope_gain;
    r.dv[c] = (gd - ab) * dsv * gfx::k_water_envelope_gain;
  }
  return r;
}

// water_waves.slang's `WaterSum` and `water_wave_add`, each wave's numbers the float the GPU reads.
struct Sum {
  double height = 0.0;
  double gx = 0.0;
  double gz = 0.0;
  double lift = 0.0;
  double dropped = 0.0;
};
// `capillary` (W338 stage 1): the table was drawn with the ripples, so the envelope moves at the
// capillary-gravity relation's group speed from the wave's k (the shader's float k, in double).
inline void wave_add(const gfx::WaterWave& wave, double x, double z, double t, double footprint,
                     double share, double young, Sum& r, bool capillary = false) {
  if (!(wave.amplitude > 0.0f)) return;
  const double k = static_cast<double>(wave.k);
  // The direction's length is the band's crest length over `k_water_group_across` (W136-3).
  const double crest_x = static_cast<double>(wave.direction.x);
  const double crest_y = static_cast<double>(wave.direction.y);
  const double crest = std::sqrt(crest_x * crest_x + crest_y * crest_y);
  const double dx = static_cast<double>(wave.direction.x) / crest;
  const double dz = static_cast<double>(wave.direction.y) / crest;
  const double lambda = k_two_pi / k;
  const double keep = footprint > 0.0 ? brdf_ref::clamp01(lambda / (2.0 * footprint) - 1.0) : 1.0;
  const double grown =
      share * (young > 0.0 ? std::exp(-static_cast<double>(wave.grow) * young) : 1.0);
  const double slope = static_cast<double>(wave.amplitude) * k * grown;
  r.dropped += 0.5 * slope * slope * (1.0 - keep * keep);
  const double weight = grown * keep;
  if (!(weight > 0.0)) return;
  const double clock = t / k_period_s;
  const double along = (dx * x + dz * z) / lambda;
  const double cyc = frac(frac(along) - frac(static_cast<double>(wave.cycles) * clock) +
                          static_cast<double>(wave.phase));
  const double angle = k_two_pi * cyc;
  const double sn = std::sin(angle);
  const double cs = std::cos(angle);
  const double group =
      capillary ? gfx::water_capillary_group_ratio(static_cast<double>(wave.k)) : 0.5;
  const double cells = gfx::water_envelope_cells(static_cast<double>(wave.cycles), group);
  const double inv_u = 1.0 / (lambda * gfx::k_water_group_along);
  const double inv_v = 1.0 / (lambda * gfx::k_water_group_across * crest);
  u32 salt = 0;
  std::memcpy(&salt, &wave.phase, sizeof(salt));
  const Envelope env = envelope(along / gfx::k_water_group_along - cells * clock,
                                (-dz * x + dx * z) * inv_v, cells, salt);
  const double carrier = env.e[0] * sn + env.e[1] * cs;
  const double a = static_cast<double>(wave.amplitude) * weight;
  const double along_term =
      a * k * (env.e[0] * cs - env.e[1] * sn) + a * (env.du[0] * sn + env.du[1] * cs) * inv_u;
  const double across_term = a * (env.dv[0] * sn + env.dv[1] * cs) * inv_v;
  r.height += a * carrier;
  r.gx += dx * along_term - dz * across_term;
  r.gz += dz * along_term + dx * across_term;
  r.lift += static_cast<double>(wave.steepness) * weight * carrier;
}

// ---- cat's paws (W338 stage 2; water_waves.slang's `water_gust_lattice`, `water_gust_field`,
// `water_gust_ripples` and `water_gust_at`; water_gust.h) -----------------------------------------
// `cells` is a double of whole value.
inline double gust_lattice(double u, double v, double cells, u32 salt, double& power) {
  const double cu = std::floor(u);
  const double cv = std::floor(v);
  const double fu = u - cu;
  const double fv = v - cv;
  const double u0 = cu - cells * std::floor(cu / cells);
  const double u1 = u0 + 1.0 >= cells ? 0.0 : u0 + 1.0;
  const u32 iu0 = static_cast<u32>(u0);
  const u32 iu1 = static_cast<u32>(u1);
  const u32 iv0 = static_cast<u32>(static_cast<i32>(cv));
  const u32 iv1 = iv0 + 1u;
  const auto value = [&](u32 a, u32 b) {
    return static_cast<double>(gfx::water_envelope_hash(a, b, salt) & 0xffffu) * (1.0 / 32767.5) -
           1.0;
  };
  const double su = fu * fu * (3.0 - 2.0 * fu);
  const double sv = fv * fv * (3.0 - 2.0 * fv);
  const double ab = value(iu0, iv0) * (1.0 - su) + value(iu1, iv0) * su;
  const double cd = value(iu0, iv1) * (1.0 - su) + value(iu1, iv1) * su;
  power = ((1.0 - su) * (1.0 - su) + su * su) * ((1.0 - sv) * (1.0 - sv) + sv * sv);
  return ab * (1.0 - sv) + cd * sv;
}

inline double gust_field(double u, double v, double cells, u32 salt) {
  double power = 0.0;
  double power2 = 0.0;
  const double g = gust_lattice(u, v, cells, salt, power);
  const double g2 = gust_lattice(u + 0.5, v + 0.5, cells, salt + 0x6A09E667u, power2);
  return (g + g2) * std::sqrt(3.0 / (power + power2));
}

struct Gust {
  bool on = false;
  double share = 0.0;   // the short bands' amplitude share
  double slope2 = 0.0;  // the ripples' mean square slope
  double field = 0.0;   // g now, footprint or none: the cases' (the shader does not return it)
};

inline void gust_ripples(double wind, double intensity, double g, double rest, double& share2,
                         double& slope2) {
  share2 = 0.0;
  slope2 = 0.0;
  for (const double side : {rest, -rest}) {
    const double u = std::max(wind * (1.0 + intensity * (g + side)), 0.0);
    const double s = gfx::water_ripple_share(u);
    share2 += 0.5 * s * s;
    slope2 += 0.5 * s * s * (gfx::k_water_gust_slope_calm + gfx::k_water_gust_slope_wind * u);
  }
}

inline Gust gust_at(u32 word, double wind_x, double wind_z, u32 seed, double x, double z, double t,
                    double footprint) {
  const gfx::WaterGustNumbers n = gfx::water_gust_numbers(word);
  const double cells = static_cast<double>(n.cells);
  const double u =
      (wind_x * x + wind_z * z) / gfx::k_water_gust_along_m - cells * (t / k_period_s);
  const double v = (-wind_z * x + wind_x * z) / gfx::k_water_gust_across_m;
  const u32 salt = seed * 0x9E3779B9u + 0x57338B02u;
  const double keep =
      footprint > 0.0 ? brdf_ref::clamp01(gfx::k_water_gust_across_m / footprint - 1.0) : 1.0;
  const double rest = std::sqrt(1.0 - keep * keep);
  const double earlier = cells * (gfx::k_water_gust_memory_s / k_period_s);
  const double kept = std::exp(-2.0);
  Gust g;
  g.on = true;
  g.field = gust_field(u, v, cells, salt);
  double now_share2 = 0.0, now_slope2 = 0.0, was_share2 = 0.0, was_slope2 = 0.0;
  gust_ripples(n.wind_m_s, n.intensity, keep * g.field, rest, now_share2, now_slope2);
  gust_ripples(n.wind_m_s, n.intensity, keep * gust_field(u + earlier, v, cells, salt), rest,
               was_share2, was_slope2);
  g.share = std::sqrt(std::max(now_share2, kept * was_share2));
  g.slope2 = std::max(now_slope2, kept * was_slope2);
  return g;
}

// `water_gust_of`: the paws of a water material at a pixel, or none where it has not the bit.
inline Gust gust_of(const gfx::ResolveMaterial& m, double x, double z, double t,
                    double footprint) {
  if ((m.flags & gfx::k_material_water_gusts) == 0) return Gust{};
  u32 word = 0;
  std::memcpy(&word, &m.uv_offset.z, sizeof(word));
  return gust_at(word, static_cast<double>(m.normal_scale),
                 static_cast<double>(m.occlusion_strength), m.sampler, x, z, t, footprint);
}

// `dropped`, when given, takes the mean square slope the footprint left out (water.slang's
// `water_roughness` gives it to the lobe), and under a `gust` what no band shows as well.
inline Dvec3 normal_spectrum(const gfx::WaterWave* waves, double x, double z, double time,
                             double footprint, double depth, double* dropped = nullptr,
                             bool capillary = false, const Gust& gust = Gust{}) {
  Sum sum;
  const double calm = brdf_ref::clamp01(depth / k_calm_depth);
  double drawn = 0.0;
  for (u32 i = 0; i < gfx::k_water_waves; ++i) {
    // The shader's own test: the wave's float k against the float the constant rounds to.
    const bool gusted = gust.on && waves[i].k > static_cast<f32>(gfx::k_water_gust_short_k);
    const double share = gusted ? calm * gust.share : calm;
    const double slope =
        static_cast<double>(waves[i].amplitude) * static_cast<double>(waves[i].k) * share;
    drawn += 0.5 * slope * slope;
    wave_add(waves[i], x, z, time, footprint, share, 0.0, sum, capillary);
  }
  if (gust.on) sum.dropped += std::max(calm * calm * gust.slope2 - drawn, 0.0);
  if (dropped != nullptr) *dropped = sum.dropped;
  return brdf_ref::normalize(
      Dvec3{-sum.gx, 1.0 - std::min(sum.lift, gfx::k_water_max_lift), -sum.gz});
}

// water.slang's `water_normal_of`: which of the two a material draws, and with what, by its bits
// alone. `waves` is its table, read only behind the spectrum's bit.
inline Dvec3 normal_of(const gfx::ResolveMaterial& m, const gfx::WaterWave* waves, double x,
                       double z, double time, double footprint, double depth, double& dropped) {
  dropped = 0.0;
  if ((m.flags & gfx::k_material_water_spectrum) != 0)
    return normal_spectrum(waves, x, z, time, footprint, depth, &dropped,
                           (m.flags & gfx::k_material_water_capillary) != 0,
                           gust_of(m, x, z, time, footprint));
  return normal(params_of(m), x, z, time, footprint, depth);
}

// water.slang's `water_roughness`: the lobe's roughness with the slope variance the pixel dropped.
// Not mirrored here: `water_micro_normal`, which gives most of that variance back to the normal at
// the pixel's own scale — the shading test's blocks keep every wave whole (the footprint drops
// none), so both it and this widening are the identity there; the scene tests count it.
inline double roughness_with(double roughness, double dropped) {
  const double r = std::clamp(roughness, brdf_ref::k_min_roughness, 1.0);
  const double alpha = r * r;
  return std::min(std::sqrt(std::sqrt(alpha * alpha + std::max(dropped, 0.0))), 1.0);
}

// water.slang's `water_edge`: what the shore fades by — the distance from the outline for a closed
// body, and for an open one (gfx::k_material_water_open) the shore times the share of the calm
// depth the water has.
inline double edge(const Params& w, u32 flags, double from_edge, double depth) {
  if ((flags & gfx::k_material_water_open) == 0) return from_edge;
  return w.shore * brdf_ref::clamp01(depth / k_calm_depth);
}

inline double schlick(double cos_theta) {
  const double m = brdf_ref::clamp01(1.0 - cos_theta);
  return k_f0 + (1.0 - k_f0) * (m * m * m * m * m);
}

// water.slang's `water_radiance`.
inline Dvec3 radiance(const Params& w, Dvec3 n, Dvec3 v, double from_edge, double depth,
                      Dvec3 sun_dir, Dvec3 sun, Dvec3 ambient, Dvec3 sky) {
  const double shore = w.shore > 0.0 ? brdf_ref::clamp01(from_edge / w.shore) : 1.0;
  const double n_dot_v = std::max(brdf_ref::dot(n, v), brdf_ref::k_min_n_dot_v);
  const double fresnel = schlick(n_dot_v);
  const Dvec3 body = brdf_ref::lerp(w.shallow, w.deep, brdf_ref::clamp01(depth / w.depth_fade));
  const Dvec3 lit = sun * (std::max(sun_dir.y, 0.0) / brdf_ref::k_pi) + ambient;
  const double sin2_t = (1.0 - n_dot_v * n_dot_v) / (k_ior * k_ior);
  const double cos_t = std::sqrt(std::max(1.0 - sin2_t, 1e-4));
  const double slant = depth * (1.0 / cos_t - 1.0);
  const double absorb = std::exp(-slant * (3.0 / w.depth_fade));
  const Dvec3 under = body * lit * absorb;
  Dvec3 glitter{};
  const double n_dot_l = brdf_ref::dot(n, sun_dir);
  if (n_dot_l > 0.0) {
    const Dvec3 half_sum = sun_dir + v;
    const Dvec3 h = brdf_ref::dot(half_sum, half_sum) > 1e-12 ? brdf_ref::normalize(half_sum) : n;
    const double alpha = brdf_ref::alpha_of(w.roughness);
    const double n_dot_h = brdf_ref::clamp01(brdf_ref::dot(n, h));
    const double v_dot_h = brdf_ref::clamp01(brdf_ref::dot(v, h));
    glitter = sun * (schlick(v_dot_h) * brdf_ref::d_ggx(n_dot_h, alpha) *
                     brdf_ref::v_smith(n_dot_v, n_dot_l, alpha) * n_dot_l);
  }
  return under * (1.0 - fresnel * shore) + (sky * fresnel + glitter) * shore;
}

// ---- the volume tier (water.slang, "the volume tier") -------------------------------------------

inline constexpr double k_diffuse_path = 1.25;

struct Optics {
  Dvec3 extinction;
  Dvec3 scattering;
  double transmission = 1.0;
};

// water.slang's `water_optics_of`, of the entry after the water material.
inline Optics optics_of(const gfx::ResolveMaterial& m) {
  Optics o;
  o.extinction = brdf_ref::dvec3(m.albedo);
  o.transmission = static_cast<double>(m.albedo.w);
  o.scattering = brdf_ref::dvec3(m.emissive);
  return o;
}

struct Path {
  Dvec3 t;
  double length = 0.0;
  double depth = 0.0;
};

// water.slang's `water_path`: the view refracted at `n`, run down to the bottom's plane, whose
// depth here is `depth` and whose slope over body-local (x, z) is (`slope_x`, `slope_z`).
inline Path path(Dvec3 n, Dvec3 v, double depth, double slope_x, double slope_z) {
  const double cos_i = std::max(brdf_ref::dot(n, v), brdf_ref::k_min_n_dot_v);
  const double eta = 1.0 / k_ior;
  const double cos_t = std::sqrt(std::max(1.0 - eta * eta * (1.0 - cos_i * cos_i), 0.0));
  Path p;
  p.t = brdf_ref::normalize((-v) * eta + n * (eta * cos_i - cos_t));
  const double down = std::max(-p.t.y, 1e-3);
  const double den = std::max(down - (slope_x * p.t.x + slope_z * p.t.z), 0.25 * down);
  p.length = std::max(depth, 0.0) / den;
  p.depth = p.length * down;
  return p;
}

// water.slang's depth map (`water_depth_map_of`, `water_depth_sample`): the entry's UV frame and
// the 16-bit texels the image's red and green hold, sampled bilinearly in double as the sampler
// does — texel coordinates u N - 1/2, the four neighbours, clamp-to-edge — after the UV is clamped
// half a texel inside the map.
struct DepthMap {
  const u16* texels = nullptr;
  u32 size = 0;
  double u0 = 0.0;
  double v0 = 0.0;
  double uv_per_m = 0.0;
  double half_texel = 0.0;
  double depth_max = 0.0;
};

inline DepthMap depth_map_of(const gfx::ResolveMaterial& entry, const u16* texels, u32 size) {
  DepthMap d;
  d.texels = texels;
  d.size = size;
  d.u0 = static_cast<double>(entry.uv_offset.x);
  d.v0 = static_cast<double>(entry.uv_offset.y);
  d.uv_per_m = static_cast<double>(entry.uv_offset.z);
  d.depth_max = static_cast<double>(entry.uv_offset.w);
  d.half_texel = static_cast<double>(entry.uv_transform.w);
  return d;
}

inline double depth_sample(const DepthMap& d, double x, double z) {
  const double n = static_cast<double>(d.size);
  const double u = std::clamp(d.u0 + x * d.uv_per_m, d.half_texel, 1.0 - d.half_texel);
  const double v = std::clamp(d.v0 + z * d.uv_per_m, d.half_texel, 1.0 - d.half_texel);
  const double tx = u * n - 0.5;
  const double tz = v * n - 0.5;
  const double fx0 = std::floor(tx);
  const double fz0 = std::floor(tz);
  const double ax = tx - fx0;
  const double az = tz - fz0;
  const auto at = [&](double i, double j) {
    const u32 ii = static_cast<u32>(std::clamp(i, 0.0, n - 1.0));
    const u32 jj = static_cast<u32>(std::clamp(j, 0.0, n - 1.0));
    return static_cast<double>(d.texels[jj * d.size + ii]) / 65535.0 * d.depth_max;
  };
  const double top = at(fx0, fz0) * (1.0 - ax) + at(fx0 + 1.0, fz0) * ax;
  const double bottom = at(fx0, fz0 + 1.0) * (1.0 - ax) + at(fx0 + 1.0, fz0 + 1.0) * ax;
  return top * (1.0 - az) + bottom * az;
}

// water.slang's `water_path_map`: the refracted view marched against the map in
// `k_march_steps` fixed steps out to `k_march_reach` times the flat answer, one secant in the
// step that passes under the ground, and the bottom's normal from one texel's forward differences.
inline constexpr u32 k_march_steps = 6;
inline constexpr double k_march_reach = 3.0;

inline Path path_map(const DepthMap& d, double x, double z, Dvec3 n, Dvec3 v, double depth,
                     Dvec3& n_b) {
  const double cos_i = std::max(brdf_ref::dot(n, v), brdf_ref::k_min_n_dot_v);
  const double eta = 1.0 / k_ior;
  const double cos_t = std::sqrt(std::max(1.0 - eta * eta * (1.0 - cos_i * cos_i), 0.0));
  Path p;
  p.t = brdf_ref::normalize((-v) * eta + n * (eta * cos_i - cos_t));
  const double down = std::max(-p.t.y, 1e-3);
  const double step = k_march_reach * std::max(depth, 0.0) / down / k_march_steps;
  double s_a = 0.0;
  double f_a = std::max(depth, 0.0);
  double s = step * k_march_steps;
  for (u32 i = 1; i <= k_march_steps; ++i) {
    const double s_b = step * i;
    const double f_b = depth_sample(d, x + p.t.x * s_b, z + p.t.z * s_b) - s_b * down;
    if (f_b <= 0.0) {
      s = f_a - f_b > 1e-9 ? s_a + (s_b - s_a) * (f_a / (f_a - f_b)) : s_b;
      break;
    }
    s_a = s_b;
    f_a = f_b;
  }
  p.length = s;
  p.depth = s * down;
  const double hx = x + p.t.x * s;
  const double hz = z + p.t.z * s;
  const double texel_m = 2.0 * d.half_texel / d.uv_per_m;
  const double d0 = depth_sample(d, hx, hz);
  const double dx = depth_sample(d, hx + texel_m, hz) - d0;
  const double dz = depth_sample(d, hx, hz + texel_m) - d0;
  n_b = brdf_ref::normalize(Dvec3{dx / texel_m, 1.0, dz / texel_m});
  return p;
}

inline double gather(double a, double s) { return a > 1e-5 ? (1.0 - std::exp(-a * s)) / a : s; }
inline Dvec3 gather3(Dvec3 a, double s) { return {gather(a.x, s), gather(a.y, s), gather(a.z, s)}; }
inline Dvec3 exp3(Dvec3 a) { return {std::exp(a.x), std::exp(a.y), std::exp(a.z)}; }

// water.slang's `water_sun_under`.
inline Dvec3 sun_under(Dvec3 sun_dir, double& cos_l) {
  const double up = std::max(sun_dir.y, 0.0);
  const double eta = 1.0 / k_ior;
  cos_l = std::sqrt(std::max(1.0 - eta * eta * (1.0 - up * up), 1e-4));
  return {sun_dir.x * eta, cos_l, sun_dir.z * eta};
}

// water.slang's `water_sun_in` (R277): the sun's beam as it enters the water, normal to it —
// `sun` (normal to the beam above the surface) times sin e, the level surface's foreshortening,
// times the (1 - F) let through, over cos l, the refracted beam's on the same square metre.
inline Dvec3 sun_in(Dvec3 sun_dir, Dvec3 sun, double cos_l) {
  const double up = std::max(sun_dir.y, 0.0);
  return sun * ((1.0 - schlick(up)) * (up / cos_l));
}

// water_refract.slang's `water_submerged_sun` (S86, R277): the sun's beam at `depth` under a level
// surface — `sun_in`, dimmed by Beer–Lambert over the refracted path up to the surface,
// depth / cos l — and `cos_l`, that path's cosine with the vertical.
inline Dvec3 submerged_sun(Dvec3 extinction, Dvec3 sun_dir, Dvec3 sun, double depth,
                           double& cos_l) {
  (void)sun_under(sun_dir, cos_l);
  return sun_in(sun_dir, sun, cos_l) * exp3(extinction * -(std::max(depth, 0.0) / cos_l));
}

// The share of a diffuse sky a level water top lets in, 1 - r_e (Lekner and Dorf's r_e = 0.066):
// wet_ground.slang's `k_wet_diffuse_in`, which water.slang's tier lets its sky in at (W164).
inline constexpr double k_diffuse_in = 0.934;

// water.slang's `water_volume`; `top` the share of the pixel whose top the tier draws (W164): the
// bottom's light comes in through the top there; in the rest the bed's albedo holds the diffuse
// way in, so the sky comes in whole and the beam at its own way in over the diffuse one.
inline Dvec3 volume(const Optics& o, const Path& p, Dvec3 n_b, Dvec3 albedo, Dvec3 sun_dir,
                    Dvec3 sun, double sun_surface, double sun_bottom, Dvec3 ambient,
                    double top = 1.0) {
  double cos_l = 1.0;
  const Dvec3 l = sun_under(sun_dir, cos_l);
  const Dvec3 beam = sun_in(sun_dir, sun, cos_l);
  const Dvec3 sky_in = ambient * k_diffuse_in;
  const double t = brdf_ref::clamp01(top);
  const Dvec3 beam_bed = beam * ((1.0 / k_diffuse_in) * (1.0 - t) + t);
  const Dvec3 sky_bed = ambient * ((1.0 - t) + k_diffuse_in * t);
  const Dvec3 down_sun = exp3(o.extinction * (-p.depth / cos_l));
  const Dvec3 down_sky = exp3(o.extinction * (-p.depth * k_diffuse_path));
  const Dvec3 lit =
      beam_bed * (sun_bottom * std::max(brdf_ref::dot(n_b, l), 0.0) / brdf_ref::k_pi) * down_sun +
      sky_bed * down_sky;
  const Dvec3 bottom = albedo * lit * exp3(o.extinction * (-p.length)) * o.transmission;
  const double mu = p.length > 0.0 ? p.depth / p.length : 1.0;
  const Dvec3 a_sun = o.extinction * (1.0 + mu / cos_l);
  const Dvec3 a_sky = o.extinction * (1.0 + mu * k_diffuse_path);
  const Dvec3 scattered =
      o.scattering * (beam * (sun_surface / (4.0 * brdf_ref::k_pi)) * gather3(a_sun, p.length) +
                      sky_in * 0.25 * gather3(a_sky, p.length));
  return bottom + scattered;
}

// water.slang's `water_radiance_volume`: `radiance` with `under` in place of the painted bottom.
inline Dvec3 radiance_volume(const Params& w, Dvec3 n, Dvec3 v, double from_edge, Dvec3 sun_dir,
                             Dvec3 sun, Dvec3 sky, Dvec3 under) {
  const double shore = w.shore > 0.0 ? brdf_ref::clamp01(from_edge / w.shore) : 1.0;
  const double n_dot_v = std::max(brdf_ref::dot(n, v), brdf_ref::k_min_n_dot_v);
  const double fresnel = schlick(n_dot_v);
  Dvec3 glitter{};
  const double n_dot_l = brdf_ref::dot(n, sun_dir);
  if (n_dot_l > 0.0) {
    const Dvec3 half_sum = sun_dir + v;
    const Dvec3 h = brdf_ref::dot(half_sum, half_sum) > 1e-12 ? brdf_ref::normalize(half_sum) : n;
    const double alpha = brdf_ref::alpha_of(w.roughness);
    const double n_dot_h = brdf_ref::clamp01(brdf_ref::dot(n, h));
    const double v_dot_h = brdf_ref::clamp01(brdf_ref::dot(v, h));
    glitter = sun * (schlick(v_dot_h) * brdf_ref::d_ggx(n_dot_h, alpha) *
                     brdf_ref::v_smith(n_dot_v, n_dot_l, alpha) * n_dot_l);
  }
  return under * (1.0 - fresnel * shore) + (sky * fresnel + glitter) * shore;
}

// water.slang's `water_sheet_over_ground`: the body's water at no depth over a ground of wet albedo
// `albedo` and shading normal `n_b`, its surface `n` and its lobe `w.roughness`.
inline Dvec3 sheet_over_ground(const Params& w, const Optics& o, Dvec3 v, Dvec3 n, Dvec3 n_b,
                               Dvec3 albedo, Dvec3 sun_dir, Dvec3 sun, double sun_visibility,
                               Dvec3 ambient, Dvec3 reflected) {
  Path none;
  none.t = Dvec3{0.0, -1.0, 0.0};
  const Dvec3 under =
      volume(o, none, n_b, albedo, sun_dir, sun, sun_visibility, sun_visibility, ambient);
  return radiance_volume(w, n, v, std::max(w.shore, 1.0), sun_dir, sun * sun_visibility, reflected,
                         under);
}

// ---- thin live water on the ground (R273; water.slang, "thin live water on the ground") ---------
inline constexpr double k_live_wet_m = 1.0e-4;
inline constexpr double k_live_film_m = 2.0e-3;
// `water_live_film` and the saturation `water_live_wetness` hands the ground.
inline double live_film(double depth) {
  return brdf_ref::clamp01((depth - k_live_wet_m) / (k_live_film_m - k_live_wet_m));
}
// The share of a still body's pixel whose top the tier draws, by `renderer.water.shore_fade`'s
// value `fade` (gfx::k_water_shore_fade_*; visibility_resolve.slang's still arm of `water_pixel`
// and `water_pixel_volume`'s `top`): the fade over the shore from `from_edge` metres in at `baked`
// and `both`, the last 3 cm of depth at `neither` (W373), the film's 2 mm at `mirror` (W375). In the
// volume tier the rest, 1 less it, is the film's mirror on the bed (W164), so the two never pass
// one; the low tier draws none there. An open body keeps its own fade at every value. Not for a
// lifted body, whose top is whole wherever it has water.
inline constexpr double k_channel_shore_depth = 0.03;
inline double still_top(u32 fade, const Params& w, u32 flags, double from_edge, double depth) {
  if (!(depth > 0.0)) return 0.0;
  if ((flags & gfx::k_material_water_open) == 0) {
    if (fade == gfx::k_water_shore_fade_mirror) return live_film(depth);
    if (fade == gfx::k_water_shore_fade_neither)
      return w.shore > 0.0 ? brdf_ref::clamp01(depth / k_channel_shore_depth) : 1.0;
  }
  return w.shore > 0.0 ? brdf_ref::clamp01(edge(w, flags, from_edge, depth) / w.shore) : 1.0;
}
inline double live_saturation(double depth) {
  return depth > 0.0 ? brdf_ref::clamp01(depth / k_live_wet_m) : 0.0;
}
// `water_live_film_to`: the film with its knee at the ground's relief (R273, 2026-12-16).
inline double live_film_to(double depth, double knee) {
  return knee > k_live_film_m ? brdf_ref::clamp01((depth - k_live_wet_m) / (knee - k_live_wet_m))
                              : live_film(depth);
}
// `water_live_slope_rms` and `water_live_dropped` (R273, 2026-12-16): the flow's slope variance
// from Manning's speed and its Froude number, the policy a judgement call (W365's is below).
inline double live_slope_rms(double froude) {
  constexpr double calm = 0.015;
  constexpr double broken = 0.25;
  if (!(froude > 0.0)) return 0.0;
  if (froude <= 1.0) return calm * froude;
  return calm + (broken - calm) * brdf_ref::clamp01(froude - 1.0);
}
// `water_live_flume_rms` (W365, 2026-12-22; `renderer.water.live_flume_slope`): the rms slope by
// the depth's mean speed and the depth, from a flume's runs where they reach. Which of its numbers
// are the source's and which the engine's own is said beside water.slang's constants.
inline constexpr double k_live_surface_factor = 7.0 / 6.0;
inline double live_flume_rms(double speed, double depth) {
  if (!(speed > 0.0) || !(depth > 0.0)) return 0.0;
  const double froude = speed / std::sqrt(9.81 * depth);
  const double surface = k_live_surface_factor * speed;
  const double slow = std::min(surface, 0.23) / 0.19;
  const double carried = 0.007 * slow * slow;
  const double stands = brdf_ref::clamp01((surface - 0.23) / (0.30 - 0.23)) *
                        brdf_ref::clamp01((k_live_surface_factor * froude - 0.30) / (0.41 - 0.30));
  const double tranquil = carried + (0.048 - carried) * stands;
  const double flume = tranquil + (0.25 - tranquil) * brdf_ref::clamp01(froude - 1.0);
  const double judged = live_slope_rms(froude);
  return judged + (flume - judged) * brdf_ref::clamp01((depth - 0.02) / (0.04 - 0.02));
}
// `flume` is the shader's `k_water_live_flume`.
inline double live_dropped(const gfx::WaterLiveGrid& g, double depth, double slope_x,
                           double slope_z, bool flume = false) {
  const double n = static_cast<double>(g.manning_n);
  if (!(n > 0.0) || !(depth > 0.0)) return 0.0;
  const double speed =
      std::sqrt(std::sqrt(slope_x * slope_x + slope_z * slope_z)) * std::cbrt(depth * depth) / n;
  if (flume) {
    const double rms = live_flume_rms(speed, depth);
    return rms * rms;
  }
  const double sigma = live_slope_rms(speed / std::sqrt(9.81 * depth));
  return sigma * sigma;
}
// `water_live_sample`: the water's surface from wet cells only (R273, 2026-12-10). The four cells'
// centres round (x, z) of the body's frame carry their levels, bed plus depth; a cell at or under
// the dry depth carries the level its wet neighbours among the four give it (`live_carried`); the
// surface is that patch, bilinear, its slope the centres' own slopes interpolated (2026-12-11),
// the depth the surface over the bed's bilinear, never below nothing; `wet` false where none of
// the four holds water.
struct LiveSample {
  double depth = 0.0;
  double slope_x = 0.0;
  double slope_z = 0.0;
  double surface = 0.0;  // the water's surface, in the body's frame (the level's offset added)
  double bed = 0.0;      // the state's bed, bilinear, in the body's frame (W374)
  double share = 0.0;    // the bilinear weight of the four cells that hold water (W374)
  bool wet = false;
  bool inside = false;
};
// `water_live_carried`: a dry corner's level from its edge neighbours `a`, `b` and its diagonal `d`
// (each with whether it is wet): the plane through the three, the mean of the wet edge neighbours,
// or the diagonal's; over the corner's bed (a front over a dry floor) mirrored under it, the park
// at most.
inline double live_carried(double bed, double park, double a, bool wa, double b, bool wb, double d,
                           bool wd) {
  const double level = wa && wb ? (wd ? a + b - d : 0.5 * (a + b)) : (wa ? a : (wb ? b : d));
  return level > bed ? bed - std::min(level - bed, park) : level;
}
inline LiveSample live_sample(const gfx::WaterLiveGrid& g, const float* h, const float* b, double x,
                              double z) {
  LiveSample o;
  const double cell = static_cast<double>(g.cell_m);
  const double fx = (x - static_cast<double>(g.origin_x)) / cell;
  const double fz = (z - static_cast<double>(g.origin_z)) / cell;
  if (!(fx >= 0.0 && fz >= 0.0 && fx <= g.nx && fz <= g.ny)) return o;
  o.inside = true;
  const double cx = std::clamp(fx - 0.5, 0.0, static_cast<double>(g.nx - 1));
  const double cz = std::clamp(fz - 0.5, 0.0, static_cast<double>(g.ny - 1));
  const u32 ix = std::min(static_cast<u32>(cx), g.nx - 2);
  const u32 iz = std::min(static_cast<u32>(cz), g.ny - 2);
  const double tx = cx - ix;
  const double tz = cz - iz;
  const u32 k = iz * g.nx + ix;
  const u32 at[4] = {k, k + 1, k + g.nx, k + g.nx + 1};  // 00, 10, 01, 11
  bool w[4];
  double bed[4];
  double e[4];
  for (u32 i = 0; i < 4; ++i) {
    w[i] = h[at[i]] > g.dry_depth_m;
    bed[i] = static_cast<double>(b[at[i]]);
    e[i] = bed[i] + static_cast<double>(h[at[i]]);
  }
  if (!(w[0] || w[1] || w[2] || w[3])) return o;
  o.wet = true;
  const double park = static_cast<double>(g.park_m);
  // Each corner's edge neighbours and diagonal, in the shader's order.
  constexpr u32 edge_a[4] = {1, 0, 0, 1};
  constexpr u32 edge_b[4] = {2, 3, 3, 2};
  constexpr u32 diagonal[4] = {3, 2, 1, 0};
  double level[4];
  for (u32 i = 0; i < 4; ++i) {
    level[i] = w[i] ? e[i]
                    : live_carried(bed[i], park, e[edge_a[i]], w[edge_a[i]], e[edge_b[i]],
                                   w[edge_b[i]], e[diagonal[i]], w[diagonal[i]]);
  }
  const auto bilinear = [&](const double* v) {
    return (v[0] + (v[1] - v[0]) * tx) +
           ((v[2] + (v[3] - v[2]) * tx) - (v[0] + (v[1] - v[0]) * tx)) * tz;
  };
  // The patch's own derivative: constant from one centre to the next along an axis, stepping on
  // the lines through the centres, where the stencil moves on.
  const double facet_x =
      ((level[1] - level[0]) + ((level[3] - level[2]) - (level[1] - level[0])) * tz) / cell;
  const double facet_z =
      ((level[2] - level[0]) + ((level[3] - level[1]) - (level[2] - level[0])) * tx) / cell;
  // **The slope, continuous across cells** (R273, 2026-12-11; `water_live_level_at`,
  // `water_live_centre_slope`, `water_live_mean_slope`): each of the four centres' slope on an axis
  // from its own neighbours on it — central where both are wet, one-sided from a wet centre with
  // one, level for a wet centre alone, none for a dry centre without two wet neighbours — and the
  // bilinear mean over the centres that have one; the patch's derivative where none has.
  const auto level_of = [&](int col, int row, bool& wet) {
    wet = false;
    if (col < 0 || row < 0 || col >= static_cast<int>(g.nx) || row >= static_cast<int>(g.ny))
      return 0.0;
    const u32 cell_k = static_cast<u32>(row) * g.nx + static_cast<u32>(col);
    wet = h[cell_k] > g.dry_depth_m;
    return static_cast<double>(b[cell_k]) + static_cast<double>(h[cell_k]);
  };
  struct CentreSlope {
    double value = 0.0;
    double has = 0.0;
  };
  const auto centre_slope = [cell](double l, bool wl, double c, bool wc, double r, bool wr) {
    CentreSlope s;
    if (wl && wr) {
      s.value = (r - l) / (2.0 * cell);
      s.has = 1.0;
    } else if (wc && wr) {
      s.value = (r - c) / cell;
      s.has = 1.0;
    } else if (wc && wl) {
      s.value = (c - l) / cell;
      s.has = 1.0;
    } else {
      s.has = wc ? 1.0 : 0.0;
    }
    return s;
  };
  const int jx = static_cast<int>(ix);
  const int jz = static_cast<int>(iz);
  bool wo[8];
  const double eo[8] = {level_of(jx - 1, jz, wo[0]), level_of(jx - 1, jz + 1, wo[1]),
                        level_of(jx + 2, jz, wo[2]), level_of(jx + 2, jz + 1, wo[3]),
                        level_of(jx, jz - 1, wo[4]), level_of(jx + 1, jz - 1, wo[5]),
                        level_of(jx, jz + 2, wo[6]), level_of(jx + 1, jz + 2, wo[7])};
  const CentreSlope along_x[4] = {centre_slope(eo[0], wo[0], e[0], w[0], e[1], w[1]),
                                  centre_slope(e[0], w[0], e[1], w[1], eo[2], wo[2]),
                                  centre_slope(eo[1], wo[1], e[2], w[2], e[3], w[3]),
                                  centre_slope(e[2], w[2], e[3], w[3], eo[3], wo[3])};
  const CentreSlope along_z[4] = {centre_slope(eo[4], wo[4], e[0], w[0], e[2], w[2]),
                                  centre_slope(eo[5], wo[5], e[1], w[1], e[3], w[3]),
                                  centre_slope(e[0], w[0], e[2], w[2], eo[6], wo[6]),
                                  centre_slope(e[1], w[1], e[3], w[3], eo[7], wo[7])};
  const double weight[4] = {(1.0 - tx) * (1.0 - tz), tx * (1.0 - tz), (1.0 - tx) * tz, tx * tz};
  const auto mean = [&weight](const CentreSlope* s, double facet) {
    double sum = 0.0;
    double acc = 0.0;
    for (u32 n = 0; n < 4; ++n) {
      sum += weight[n] * s[n].has;
      acc += weight[n] * s[n].has * s[n].value;
    }
    return sum > 0.0 ? acc / sum : facet;
  };
  o.slope_x = mean(along_x, facet_x);
  o.slope_z = mean(along_z, facet_z);
  o.surface = static_cast<double>(g.level_offset) + bilinear(level);
  o.depth = std::max(bilinear(level) - bilinear(bed), 0.0);
  o.bed = static_cast<double>(g.level_offset) + bilinear(bed);
  for (u32 i = 0; i < 4; ++i)
    o.share += w[i] ? weight[i] : 0.0;
  return o;
}

// `k_live_drawn_m`: how far the drawn ground may stand from the state's bed and be taken for it
// (W374, 2026-12-20).
inline constexpr double k_live_drawn_m = 0.05;
// `water_live_wetness`'s depth at a ground point of height `y` in the body's frame, operation for
// operation (W374): the water's surface over the point's height lowered toward the bed by the
// share times sign(d) max(min(|d|, 2k - |d|), 0), d its height over the bed and k
// `k_live_drawn_m`, written as a clamp of d to that reach. Where all four cells hold water, ground
// within k of the bed reads the state's own depth (relief the bed does not have draws under the
// sheet there, the cost of the mend); from k to 2k the lowering fades; ground past 2k is read at
// its own height, relief the water stops at. At a dry centre the share is 0: the surface over the
// point's own height, so a bank above the water beside it reads none and the waterline is where
// the level meets the ground.
inline double live_depth(const LiveSample& a, double y) {
  if (!a.wet) return 0.0;
  const double rise = y - a.bed;
  const double reach =
      std::max(std::min(std::abs(rise), 2.0 * k_live_drawn_m - std::abs(rise)), 0.0);
  const double drawn = a.share * std::clamp(rise, -reach, reach);
  return std::max(a.surface - (y - drawn), 0.0);
}
// Whether the ground draws the body's sheet: only when the grid names a water material.
inline bool live_sheets(const gfx::WaterLiveGrid& g) { return g.material != 0xffffffffu; }

// ---- the wave as height (S100; water_waves.slang, step for step in double)
// ----------------------- `field` is the WaterSurface's field as the CPU holds it: (depth, arrival)
// per texel.

// The mix is lowbias32's (Chris Wellons, hash-prospector, The Unlicense): the credit is at
// `hex_hash` in domain/gfx/shaders/hex_lattice.slang.
// engine-credit: hash-prospector
inline u32 hash2(i32 x, i32 y) {
  u32 h = static_cast<u32>(x) * 0x8DA6B343u ^ static_cast<u32>(y) * 0xD8163841u;
  h ^= h >> 16;
  h *= 0x7FEB352Du;
  h ^= h >> 15;
  h *= 0x846CA68Bu;
  h ^= h >> 16;
  return h;
}

inline double value_noise(double x, double y) {
  const double cx = std::floor(x);
  const double cy = std::floor(y);
  double fx = x - cx;
  double fy = y - cy;
  fx = fx * fx * (3.0 - 2.0 * fx);
  fy = fy * fy * (3.0 - 2.0 * fy);
  const i32 ix = static_cast<i32>(cx);
  const i32 iy = static_cast<i32>(cy);
  const auto v = [](u32 h) { return static_cast<double>(h >> 8) * (1.0 / 16777216.0); };
  const double a = v(hash2(ix, iy));
  const double b = v(hash2(ix + 1, iy));
  const double e = v(hash2(ix, iy + 1));
  const double g = v(hash2(ix + 1, iy + 1));
  const double ab = a + (b - a) * fx;
  const double eg = e + (g - e) * fx;
  return ab + (eg - ab) * fy;
}

struct Field {
  double depth = 0.0;
  double arrival = 0.0;
  double grown = 1.0;
  double slope = 0.0;  // the foreshore slope of the place's stretch of shore (S102); 0: none
  double depth_grad[2] = {0.0, 0.0};
  double arrival_grad[2] = {0.0, 0.0};
  // S102's second pass (water_flux.h): the second train's arrival and its gradient, the share of
  // the unrefracted height that reaches the place, the share of that breaking left, the setup.
  double arrival2 = 0.0;
  double arrival2_grad[2] = {0.0, 0.0};
  double incident = 1.0;
  double kept = 1.0;
  double setup = 0.0;
};

inline Field field_at(const gfx::WaterSurface& s, const float* field, double x, double z) {
  Field f;
  const u32 n = s.size;
  if (field == nullptr || n < 2) return f;
  const double last = static_cast<double>(n - 1);
  const double t = static_cast<double>(s.texel_m);
  const double gx = (x - static_cast<double>(s.origin.x)) / t;
  const double gz = (z - static_cast<double>(s.origin.y)) / t;
  // The quadratic B-spline over the nine texels round the point (water_waves.slang,
  // `water_field_at`): C1, so a level line of the arrival has no corner at a texel's border.
  const double cx = std::clamp(gx, 0.0, last);
  const double cz = std::clamp(gz, 0.0, last);
  const double mx = std::floor(cx + 0.5);
  const double mz = std::floor(cz + 0.5);
  const double fx = cx - mx;
  const double fz = cz - mz;
  const i64 ix = static_cast<i64>(mx);
  const i64 iz = static_cast<i64>(mz);
  const i64 hi = static_cast<i64>(n) - 1;
  const double wx[3] = {0.5 * (0.5 - fx) * (0.5 - fx), 0.75 - fx * fx,
                        0.5 * (0.5 + fx) * (0.5 + fx)};
  const double wz[3] = {0.5 * (0.5 - fz) * (0.5 - fz), 0.75 - fz * fz,
                        0.5 * (0.5 + fz) * (0.5 + fz)};
  const double dwx[3] = {fx - 0.5, -2.0 * fx, fx + 0.5};
  const double dwz[3] = {fz - 0.5, -2.0 * fz, fz + 0.5};
  double v[8] = {0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0};
  double dx[3] = {0.0, 0.0, 0.0};  // of the depth, the arrival and the second train's arrival
  double dz[3] = {0.0, 0.0, 0.0};
  for (i64 j = 0; j < 3; ++j) {
    const u32 row = static_cast<u32>(std::clamp(iz + j - 1, i64{0}, hi)) * n;
    for (i64 i = 0; i < 3; ++i) {
      const u32 at = row + static_cast<u32>(std::clamp(ix + i - 1, i64{0}, hi));
      for (u32 c = 0; c < gfx::k_water_field_channels; ++c) {
        const double texel = static_cast<double>(field[gfx::k_water_field_channels * at + c]);
        v[c] += texel * wx[i] * wz[j];
        if (c < 2 || c == 4) {
          const u32 g = c < 2 ? c : 2u;
          dx[g] += texel * dwx[i] * wz[j];
          dz[g] += texel * wx[i] * dwz[j];
        }
      }
    }
  }
  const double inside_x = gx >= 0.0 && gx <= last ? 1.0 / t : 0.0;
  const double inside_z = gz >= 0.0 && gz <= last ? 1.0 / t : 0.0;
  f.depth = v[0];
  f.arrival = v[1];
  f.grown = std::clamp(v[2], 0.0, 1.0);
  f.slope = v[3];
  f.depth_grad[0] = dx[0] * inside_x;
  f.depth_grad[1] = dz[0] * inside_z;
  f.arrival_grad[0] = dx[1] * inside_x;
  f.arrival_grad[1] = dz[1] * inside_z;
  f.arrival2 = v[4];
  f.arrival2_grad[0] = dx[2] * inside_x;
  f.arrival2_grad[1] = dz[2] * inside_z;
  f.incident = v[5] > 0.0 ? v[5] : 1.0;
  f.kept = v[6] > 0.0 ? v[6] : 1.0;
  f.setup = v[7];
  return f;
}

// `share` (S102's second pass): the train's share of the breaking height beside a second train.
inline double train_shape(double h0, double k0, double d, double theta, double share = 1.0) {
  if (!(d > 0.0) || !(h0 > 0.0)) return 0.0;
  const double k = gfx::water_wavenumber(k0, d);
  const double shoaled = h0 * gfx::water_shoaling(k, d);
  const double limit = gfx::k_water_breaking_gamma * d * share;
  const double height = std::min(shoaled, limit);
  const double b = std::clamp(shoaled / limit, 0.0, 1.0);
  const double m = 1.0 + 2.0 * b;
  // W152-2: the crest's forward lean (water_waves.slang, `water_train_lean`).
  const double lean = gfx::water_train_lean(height, k, d);
  const double base = std::max(0.5 + 0.5 * std::cos(theta + lean * std::cos(theta)), 0.0);
  const double mean =
      (1.0 - 0.14 * (m - 1.0) * lean * lean) / std::sqrt(3.14159265358979323846 * (m + 0.25));
  return height * (std::pow(base, m) - mean);
}

inline double train_cycles(const gfx::WaterSurface& s, double t, double arrival) {
  const double ct = t / static_cast<double>(s.period_s);
  const double ca = arrival / static_cast<double>(s.period_s);
  return (ct - 7.0 * std::floor(ct / 7.0)) - (ca - 7.0 * std::floor(ca / 7.0));
}

// water_waves.slang's `water_shelter`: the lee.
inline double shelter(const Field& f) { return std::sqrt(std::clamp(f.grown, 0.0, 1.0)); }

// water_waves.slang's `water_place_slope` and `water_place_run_up` (S102): a place's own stretch
// of shore.
inline double place_slope(const gfx::WaterSurface& s, const Field& f) {
  return f.slope > 0.0 ? f.slope : static_cast<double>(s.slope);
}
// Since the second pass: the reach is taken with the height that reaches the stretch (`incident`),
// and the swash stands on its shore's setup (`water_place_level`), the run-up what it climbs over
// that.
inline double place_reach(const gfx::WaterSurface& s, const Field& f) {
  if (!(s.reach_scale > 0.0f) || !(f.slope > 0.0)) return static_cast<double>(s.run_up_m);
  return std::min(static_cast<double>(s.reach_scale) * std::sqrt(f.incident) *
                      (0.35 * f.slope + 0.5 * std::sqrt(0.563 * f.slope * f.slope + 0.004)),
                  static_cast<double>(s.reach_cap));
}
inline double place_level(const gfx::WaterSurface& s, const Field& f) {
  return std::clamp(f.setup, 0.0, 0.5 * place_reach(s, f));
}
inline double place_run_up(const gfx::WaterSurface& s, const Field& f) {
  return place_reach(s, f) - place_level(s, f);
}

inline double offshore_weight(const gfx::WaterSurface& s, double d) {
  // `water_table_k0`: with a swell (S102) the wind sea's own peak, which `swell` carries.
  const double k0 = std::max(static_cast<double>(s.swell > 0.0f ? s.swell : s.k0), 1e-6);
  const double lo = gfx::k_water_train_shallow_kd / k0;
  const double hi = gfx::k_water_train_deep_kd / k0;
  const double x = std::clamp((d - lo) / (hi - lo), 0.0, 1.0);
  return x * x * (3.0 - 2.0 * x);
}

// The height over the still level (no tide), water_waves.slang's `water_height` for the pool's
// lift: no pixel footprint, and the mesh's spacing (`mesh_far` along a ring, `mesh_ring` between
// rings; 0 and 0: every wave whole) as what the waves and the train are held against.
inline double height(const gfx::WaterSurface& s, const Field& f, double x, double z, double t,
                     double mesh_far = 0.0, double mesh_ring = 0.0) {
  const double d = f.depth;
  const double w_off = s.k0 > 0.0f && s.height_m > 0.0f ? offshore_weight(s, d) : 1.0;
  // What the energy flux left of the height here, and the first train's share of the breaking
  // height beside a second (S102's second pass).
  const double flux = f.incident * f.kept;
  const double first_m = static_cast<double>(s.train_m > 0.0f ? s.train_m : s.height_m);
  const double share =
      s.cross_m > 0.0f ? first_m / (first_m + static_cast<double>(s.cross_m)) : 1.0;
  double off = 0.0;
  if ((s.flags & gfx::k_water_surface_spectrum) != 0) {
    const double young = std::pow(std::max(f.grown, 1e-4), -4.0 / 3.0) - 1.0;
    Sum sum;
    for (u32 i = 0; i < gfx::k_water_waves; ++i)
      wave_add(s.waves[i], x, z, t, mesh_far, 1.0, young, sum,
               (s.flags & gfx::k_water_surface_capillary) != 0);
    off = sum.height;
  } else {
    for (u32 i = 0; i < 4; ++i) {
      const double lambda = static_cast<double>(s.wavelength) * k_length[i];
      const double a = static_cast<double>(s.amplitude) * k_amplitude[i];
      if (!(a > 0.0) || !(lambda > 0.0)) continue;  // water_waves.slang's guard: no 0 * NaN
      const double turn = static_cast<double>(s.chop) * k_turn[i] * (0.5 * 3.14159265358979);
      const double c = std::cos(turn), sn = std::sin(turn);
      const double dx =
          static_cast<double>(s.direction.x) * c - static_cast<double>(s.direction.y) * sn;
      const double dz =
          static_cast<double>(s.direction.x) * sn + static_cast<double>(s.direction.y) * c;
      const double k = k_two_pi / lambda;
      const double cycles = std::floor(std::sqrt(k_g * k) * (k_period_s / k_two_pi) + 0.5);
      const double along = (dx * x + dz * z) / lambda;
      const double travel = frac(cycles * (t / k_period_s));
      const double cyc = frac(frac(along) - travel + phase(s.seed, i));
      const double keep = mesh_far > 0.0 ? brdf_ref::clamp01(lambda / (2.0 * mesh_far) - 1.0) : 1.0;
      off += a * keep * std::sin(k_two_pi * cyc);
    }
  }
  double train = 0.0;
  // A swell's train (S102) is whole wherever there is water, beside the wind's table.
  const double w_train = s.swell > 0.0f ? 1.0 : 1.0 - w_off;
  if (w_train > 0.0 && d > 0.0 && s.height_m > 0.0f && s.period_s > 0.0f) {
    const double c = train_cycles(s, t, f.arrival);
    const double env = 0.55 + 0.45 * (0.5 - 0.5 * std::cos(k_two_pi * (c + 0.5) / 7.0));
    // What the mesh carries of the train: its spacing as the train crosses it.
    double keep = 1.0;
    if (mesh_far > 0.0) {
      const double lp = std::hypot(x, z);
      const double lc = std::hypot(f.arrival_grad[0], f.arrival_grad[1]);
      double along_ray = 1.0;
      if (lp > 1e-3 && lc > 1e-9 * static_cast<double>(s.period_s))
        along_ray = std::fabs(x * f.arrival_grad[0] + z * f.arrival_grad[1]) / (lp * lc);
      const double held = std::max(
          mesh_ring * along_ray, mesh_far * std::sqrt(std::max(1.0 - along_ray * along_ray, 0.0)));
      const double local_k = gfx::water_wavenumber(static_cast<double>(s.k0), d);
      // W152: held against the shorter of the local wavelength and the arrival's crest spacing.
      const double period = static_cast<double>(s.period_s);
      const double spacing = std::min(k_two_pi / local_k, period / std::max(lc, 1e-6 * period));
      if (held > 0.0) keep = brdf_ref::clamp01(spacing / (2.0 * held) - 1.0);
    }
    train = keep * env * shelter(f) *
            train_shape(first_m * flux, static_cast<double>(s.k0), d, k_two_pi * frac(c), share);
  }
  // The second train (S102's second pass): its own arrival's phase, its share of the limit, where
  // the table gives way to the shallows.
  double cross = 0.0;
  const double w_cross = 1.0 - w_off;
  if (w_cross > 0.0 && d > 0.0 && s.cross_m > 0.0f && s.cross_period_s > 0.0f) {
    const double period = static_cast<double>(s.cross_period_s);
    const double c2 = frac(frac(t / period) - frac(f.arrival2 / period));
    double keep = 1.0;
    if (mesh_far > 0.0) {
      const double lp = std::hypot(x, z);
      const double lc = std::hypot(f.arrival2_grad[0], f.arrival2_grad[1]);
      double along_ray = 1.0;
      if (lp > 1e-3 && lc > 1e-9 * period)
        along_ray = std::fabs(x * f.arrival2_grad[0] + z * f.arrival2_grad[1]) / (lp * lc);
      const double held = std::max(
          mesh_ring * along_ray, mesh_far * std::sqrt(std::max(1.0 - along_ray * along_ray, 0.0)));
      const double local_k = gfx::water_wavenumber(static_cast<double>(s.cross_k0), d);
      // Kept from twice as long a wave as the first train's: whole at eight spacings.
      if (held > 0.0) keep = brdf_ref::clamp01(k_two_pi / local_k / (4.0 * held) - 1.0);
    }
    cross = keep * shelter(f) *
            train_shape(static_cast<double>(s.cross_m) * flux, static_cast<double>(s.cross_k0), d,
                        k_two_pi * c2, 1.0 - share);
  }
  return w_off * off + w_train * train + w_cross * cross;
}

inline double swash_shape(double u) {
  const double q = 0.4;
  const double sv = u < q ? u / (2.0 * q) : 0.5 + (u - q) / (2.0 * (1.0 - q));
  return 4.0 * sv * (1.0 - sv);
}

// water_waves.slang's `water_surface_front` (`water_swash_front_at`, S102): the highest of the
// sheets on the place's own stretch of beach, each lasting as long as its slope keeps it.
inline double front(const gfx::WaterSurface& s, const Field& f, double x, double z, double t) {
  if (!(s.run_up_m > 0.0f) || !(s.period_s > 0.0f)) return 0.0;
  const double c = train_cycles(s, t, f.arrival);
  const double k = std::floor(c);
  const double u = c - k;
  const double along = std::max(static_cast<double>(s.along_m), 1e-3);
  const double variation = 0.85 + 0.3 * value_noise(x / along + 17.3, z / along + 5.1);
  const double r = place_run_up(s, f);
  const double slope = std::max(place_slope(s, f), 1e-3);
  const double period = static_cast<double>(s.period_s);
  const double z_lo = -0.2 * r;
  double front_z = z_lo;
  for (u32 i = 0; i < gfx::k_swash_overlap; ++i) {
    const u32 j = static_cast<u32>(static_cast<i32>(k) - static_cast<i32>(i) + 7 * 64) % 7u;
    const double group =
        0.55 + 0.45 * (0.5 - 0.5 * std::cos(k_two_pi * (static_cast<double>(j) + 0.5) / 7.0));
    const double reach = r * group * (variation * shelter(f) * gfx::k_water_mesh_inside);
    const double span =
        std::clamp(std::sqrt(2.0 * std::max(reach + 0.2 * r, 0.0) / k_g) / (slope * 0.4 * period),
                   gfx::k_swash_span_min, gfx::k_swash_span_max);
    const double v = (u + static_cast<double>(i)) / span;
    if (v < 1.0) front_z = std::max(front_z, z_lo + (reach - z_lo) * swash_shape(v));
  }
  return front_z;
}

// water_waves.slang's `water_sheet_surface`: the sheet over ground `g` above the instant's still
// level under a front at `fr`, going on under the ground past the front at the same slope; `r` the
// place's run-up.
inline double sheet_surface(double r, double g, double fr) {
  const double y = fr - g;
  const double sheet =
      y > 0.0 ? std::min(0.5 * y, 0.25 * r + 0.02) : std::max(0.5 * y, -gfx::k_water_bank_park_m);
  return std::min(g, 1.15 * r + 0.1) + sheet;
}

inline double smoothstep(double a, double b, double v) {
  const double x = std::clamp((v - a) / (b - a), 0.0, 1.0);
  return x * x * (3.0 - 2.0 * x);
}

// `water_outline_fade` (S102): an open body's displacement fades in from its outline only where
// the outline stands in deep water; 1 for every other body. Since W190 it is also the weight the
// resolve joins a lifted open body's shading to its plane's by (`open_join`).
inline double outline_fade(const gfx::WaterSurface& s, const float* field, const Field& f,
                           double edge) {
  if ((s.flags & gfx::k_water_surface_open) == 0 || !(s.fade_m > 0.0f)) return 1.0;
  const double deep =
      field != nullptr && s.k0 > 0.0f && s.height_m > 0.0f ? offshore_weight(s, f.depth) : 1.0;
  return 1.0 - deep * (1.0 - smoothstep(0.0, static_cast<double>(s.fade_m), edge));
}

// `water_vertex_lift`: how far above the still level the pool puts a vertex at (x, z), `edge`
// metres in from the outline, at the clock t and the tide's phase. The sheet's surface is
// continuous through the front since S100 stage B, so float and double agree everywhere and no
// vertex is left out of the comparison.
inline double vertex_lift(const gfx::WaterSurface& s, const float* field, double x, double z,
                          double edge, double t, double tide_phase) {
  const Field f = field_at(s, field, x, z);
  const double tide =
      s.tide_m > 0.0f ? static_cast<double>(s.tide_m) * std::sin(k_two_pi * tide_phase) : 0.0;
  const double fade = outline_fade(s, field, f, edge);
  const double mesh_far = static_cast<double>(s.mesh_far_m);
  const double mesh_ring = std::min(
      static_cast<double>(s.mesh_near_m) + static_cast<double>(s.mesh_grade) * std::max(edge, 0.0),
      mesh_far);
  // The mean level the waves stand on (S102's second pass): the field's setup; over the bank, the
  // place's shore's, under half its reach.
  const double water = (tide + f.setup + height(s, f, x, z, t, mesh_far, mesh_ring)) * fade;
  if (field == nullptr) return water;
  const double level = tide + place_level(s, f);
  const double d = f.depth + level;
  const double r = place_run_up(s, f);
  const double band = 0.2 * r + 0.05;
  if (d >= band) return water;
  const double bank = level + sheet_surface(r, -d, front(s, f, x, z, t));
  const double share = 1.0 - smoothstep(0.0, band, d);
  return water + (bank - water) * share;
}

// ---- the open plane and the mesh beside it (W190, 2026-12-13; water.md, "To the horizon") ------

// water.slang's `k_water_open_deep`: the depth the plane takes where nothing is under it.
inline constexpr double k_open_deep = 1000.0;

// water.slang's `water_open_join`: a lifted open body's mesh shaded as the plane past its outline
// where its displacement has faded to the plane's (`outline` 0) and as its own surface where it is
// whole (1), the normals and the dropped slope variance lerped by that weight.
inline Dvec3 open_join(Dvec3 plane, double plane_dropped, Dvec3 surface, double surface_dropped,
                       double outline, double* dropped) {
  const double k = brdf_ref::clamp01(outline);
  if (dropped != nullptr) *dropped = plane_dropped + (surface_dropped - plane_dropped) * k;
  return brdf_ref::normalize(brdf_ref::lerp(plane, surface, k));
}

// water.slang's `water_open_depth`: the plane's depth at body-local (x, z), `ground_depth` the
// ray's ground (the level less the surface the pixel would show, or `k_open_deep` with none).
// Past the square (the map's UV outside [0, 1]) it is `ground_depth` and the map is not read;
// within it the map out to its outermost texel centres, and between those and the square's edge
// (`half_texel` in UV) the map handed to `ground_depth` by a smoothstep in the distance past the
// centres, in the log of the depth plus `k_calm_depth`.
inline double open_depth(const DepthMap& d, double x, double z, double ground_depth,
                         bool* in_map = nullptr) {
  const double u = d.u0 + x * d.uv_per_m;
  const double v = d.v0 + z * d.uv_per_m;
  const bool inside = u >= 0.0 && u <= 1.0 && v >= 0.0 && v <= 1.0;
  if (in_map != nullptr) *in_map = inside;
  if (!inside) return ground_depth;
  const double map_depth = depth_sample(d, x, z);
  const double h = d.half_texel;
  const double pu = std::max(u - (1.0 - h), 0.0) + std::max(h - u, 0.0);
  const double pv = std::max(v - (1.0 - h), 0.0) + std::max(h - v, 0.0);
  const double share = smoothstep(0.0, h, std::max(pu, pv));
  if (!(share > 0.0)) return map_depth;
  if (!(share < 1.0)) return ground_depth;
  const double c = k_calm_depth;
  const double a = std::log(std::max(map_depth, 0.0) + c);
  const double b = std::log(std::max(ground_depth, 0.0) + c);
  return std::exp(a + (b - a) * share) - c;
}

// ---- an eye under a body's surface (W370; water_eye.slang) --------------------------------------

inline constexpr double k_eye_thin = 0.01;

// water_eye.slang's `water_eye_gather`: the integral over u from 0 to `s` of
// exp(-sigma (k (d0 + u mu) + u)).
inline double eye_gather(double sigma, double k, double d0, double mu, double s) {
  const double e0 = sigma * k * d0;
  const double a = sigma * (1.0 + k * mu);
  const double e1 = e0 + a * s;
  if (std::fabs(a * s) < k_eye_thin) return s * std::exp(-0.5 * (e0 + e1));
  return (std::exp(-e0) - std::exp(-e1)) / a;
}
inline Dvec3 eye_gather3(Dvec3 sigma, double k, double d0, double mu, double s) {
  return {eye_gather(sigma.x, k, d0, mu, s), eye_gather(sigma.y, k, d0, mu, s),
          eye_gather(sigma.z, k, d0, mu, s)};
}

// water_eye.slang's `water_eye_scatter` in the volume tier: `sun` normal to the beam above the
// surface, `ambient` a level surface's, `d0` the eye's depth, `mu` the depth gained a metre.
inline Dvec3 eye_scatter(const Optics& o, Dvec3 sun_dir, Dvec3 sun, Dvec3 ambient, double d0,
                         double mu, double s) {
  double cos_l = 1.0;
  (void)sun_under(sun_dir, cos_l);
  const Dvec3 beam = sun_in(sun_dir, sun, cos_l);
  const Dvec3 sky_in = ambient * k_diffuse_in;
  const Dvec3 sun_path = eye_gather3(o.extinction, 1.0 / cos_l, d0, mu, s);
  const Dvec3 sky_path = eye_gather3(o.extinction, k_diffuse_path, d0, mu, s);
  return o.scattering *
         (beam * (1.0 / (4.0 * brdf_ref::k_pi)) * sun_path + sky_in * 0.25 * sky_path);
}

// The share of the sky an eye under the surface sees along a ray at `cos_i` to the surface's
// normal: 1 - R inside the critical angle, 0 past it (`water_eye_ceiling`). `cos_t` the air side's.
inline double eye_window(double cos_i, double* cos_t = nullptr) {
  const double sin2_t = k_ior * k_ior * (1.0 - cos_i * cos_i);
  if (cos_t != nullptr) *cos_t = std::sqrt(std::max(1.0 - sin2_t, 0.0));
  return sin2_t < 1.0 ? 1.0 - schlick(std::sqrt(1.0 - sin2_t)) : 0.0;
}

// water_eye.slang's `water_eye_ceiling` on a level surface, `depth` over the eye, along a ray that
// rises `up` a metre (its cosine to the vertical): `sky`, one colour, by the window's share, the
// water's own light along the mirrored ray by the rest, R, which past the critical angle is 1; and
// the eye's path to the surface over both.
inline Dvec3 eye_ceiling(const Optics& o, Dvec3 sun_dir, Dvec3 sun, Dvec3 ambient, Dvec3 sky,
                         double up, double depth) {
  const double length = depth / up;
  const Dvec3 glow = eye_scatter(o, sun_dir, sun, ambient, 0.0, up, k_open_deep);
  const Dvec3 top = brdf_ref::lerp(glow, sky, eye_window(up));
  return top * exp3(o.extinction * -length) +
         eye_scatter(o, sun_dir, sun, ambient, depth, -up, length);
}

// The same in the low tier (`water_eye_medium`), which has no scattering: a fog of 3 over
// `depth_fade` a metre, alike in every channel, to `deep` in the light at the surface.
inline Dvec3 eye_ceiling_low(Dvec3 deep, double depth_fade, Dvec3 sun_dir, Dvec3 sun, Dvec3 ambient,
                             Dvec3 sky, double up, double depth) {
  const double fog = 3.0 / std::max(depth_fade, 1e-3);
  const Dvec3 lit = deep * (sun * (std::max(sun_dir.y, 0.0) / brdf_ref::k_pi) + ambient);
  const Dvec3 top =
      brdf_ref::lerp(lit * (1.0 - std::exp(-fog * k_open_deep)), sky, eye_window(up));
  return brdf_ref::lerp(lit, top, std::exp(-fog * (depth / up)));
}

// ---- whitecaps and wind streaks (W133; water_whitecaps.slang, step for step in double) ----------
// One thing is not mirrored: the lace a patch is drawn in. `whitecap_left` takes the lace's own mean
// at the patch's density (`gfx::whitecap_lace_mean`, which is what `water_lace` returns past its
// resolution), so what is counted here is the mean white, and the pattern inside a patch is the
// shore's.

// water_whitecaps.slang's `water_whitecap_over`.
inline double whitecap_over(const gfx::WaterWhitecaps& c, double fold, double area) {
  const double z = gfx::whitecap_quantile(area);
  const double sigma = static_cast<double>(c.sigma);
  const double at = gfx::whitecap_threshold(sigma, static_cast<double>(c.excess), area);
  const double edge = gfx::k_whitecap_edge * sigma / std::max(std::abs(z), 1.0);
  return brdf_ref::clamp01((fold - at) / (2.0 * edge) + 0.5);
}

inline double whitecap_fold(const gfx::WaterWave* waves, double x, double z, double t, double grain,
                            bool capillary = false) {
  Sum sum;
  for (u32 i = 0; i < gfx::k_water_waves; ++i)
    wave_add(waves[i], x, z, t, grain, 1.0, 0.0, sum, capillary);
  return sum.lift;
}

inline double wind_streaks(const gfx::WaterWhitecaps& c, double x, double z, double footprint) {
  const double streak = static_cast<double>(c.streak);
  if (!(streak > 0.0)) return 1.0;
  const double wx = static_cast<double>(c.wind.x), wz = static_cast<double>(c.wind.y);
  const double spacing = static_cast<double>(c.spacing_m);
  const double across = (-wz * x + wx * z) / spacing;
  const double along = (wx * x + wz * z) / spacing;
  const double wander = 1.2 * value_noise(across * 0.35 + 4.7, along * 0.12 + 8.3);
  const double keep =
      footprint > 0.0 ? brdf_ref::clamp01(spacing / (2.0 * footprint) - 1.0) : 1.0;
  return 1.0 + gfx::k_whitecap_streak_depth * streak * keep *
                   std::sin(k_two_pi * (across + wander));
}

inline double whitecap_age(double t, double phase) {
  return gfx::k_whitecap_life_s * frac(t / gfx::k_whitecap_life_s - phase);
}

// One echo at (x, z): the cell the place is in, how old its patches are, what they take of the sea
// there and how white the place is.
struct WhitecapEcho {
  double cell_x = 0.0;
  double cell_z = 0.0;
  double age = 0.0;
  double area = 0.0;
  double white = 0.0;
};
inline WhitecapEcho whitecap_echo(const gfx::WaterWhitecaps& c, const gfx::WaterWave* waves,
                                  double x, double z, double t, double footprint, u32 echo,
                                  bool capillary = false) {
  const double cell = gfx::k_whitecap_cell_m;
  const double wide = 1.7 * cell;
  const double shift = 0.5 * static_cast<double>(echo);
  const double u = x / cell + shift +
                   gfx::k_whitecap_cell_wander * (value_noise(x / wide + 2.3, z / wide + 6.1) - 0.5);
  const double v = z / cell + shift +
                   gfx::k_whitecap_cell_wander * (value_noise(x / wide + 9.4, z / wide + 1.7) - 0.5);
  WhitecapEcho r;
  r.cell_x = std::floor(u);
  r.cell_z = std::floor(v);
  const double fu = u - r.cell_x, fv = v - r.cell_z;
  const double eu = gfx::whitecap_smoothstep(0.0, gfx::k_whitecap_cell_edge, std::min(fu, 1.0 - fu));
  const double ev = gfx::whitecap_smoothstep(0.0, gfx::k_whitecap_cell_edge, std::min(fv, 1.0 - fv));
  r.area =
      std::min(static_cast<double>(c.left) * wind_streaks(c, x, z, footprint) * eu * ev, 0.98);
  const u32 h =
      gfx::water_envelope_hash(static_cast<u32>(static_cast<i32>(r.cell_x)),
                               static_cast<u32>(static_cast<i32>(r.cell_z)), 0x57c1u + echo);
  r.age = whitecap_age(t, static_cast<double>(h >> 8) * (1.0 / 16777216.0));
  const double presence = gfx::whitecap_presence(r.age);
  if (!(r.area > 1e-6) || !(presence > 0.0)) return r;
  const double wx = static_cast<double>(c.wind.x), wz = static_cast<double>(c.wind.y);
  const double mx = (r.cell_x + 0.5 - shift) * cell, mz = (r.cell_z + 0.5 - shift) * cell;
  const double drift = static_cast<double>(c.drift_m_s) * r.age;
  double qx = x - mx - wx * drift, qz = z - mz - wz * drift;
  const double drawn = 1.0 + (gfx::k_whitecap_draw_out - 1.0) * static_cast<double>(c.streak) *
                                 (r.age / gfx::k_whitecap_life_s);
  const double pull = (wx * qx + wz * qz) * (1.0 - 1.0 / drawn);
  qx += mx - wx * pull;
  qz += mz - wz * pull;
  const double fold =
      whitecap_fold(waves, qx, qz, t - r.age, static_cast<double>(c.grain_m), capillary);
  r.white = presence * whitecap_over(c, fold, r.area) *
            gfx::whitecap_lace_mean(gfx::whitecap_density(r.age));
  return r;
}
inline double whitecap_left(const gfx::WaterWhitecaps& c, const gfx::WaterWave* waves, double x,
                            double z, double t, double footprint, bool capillary = false) {
  double white = 0.0;
  for (u32 j = 0; j < gfx::k_whitecap_echoes; ++j)
    white += whitecap_echo(c, waves, x, z, t, footprint, j, capillary).white;
  return std::min(white, 1.0);
}

// water_whitecaps.slang's `water_whitecaps`, the record in hand and its flags tested.
inline double whitecaps(const gfx::WaterWhitecaps& c, const gfx::WaterWave* waves, double x,
                        double z, double t, double footprint, double depth,
                        bool capillary = false) {
  if (!(c.cover > 0.0f)) return 0.0;
  const double k0 = std::max(static_cast<double>(c.k0), 1e-6);
  const double offshore = gfx::whitecap_smoothstep(gfx::k_water_train_shallow_kd / k0,
                                                   gfx::k_water_train_deep_kd / k0, depth);
  if (!(offshore > 0.0)) return 0.0;
  const double cover = static_cast<double>(c.cover), active = static_cast<double>(c.active);
  const double keep =
      footprint > 0.0
          ? brdf_ref::clamp01(static_cast<double>(c.cap_m) / (2.0 * footprint) - 1.0)
          : 1.0;
  double white = 0.0;
  if (keep < 1.0)
    white = (1.0 - keep) *
            brdf_ref::clamp01(active + (cover - active) * static_cast<double>(c.tone) *
                                           wind_streaks(c, x, z, footprint));
  if (keep > 0.0) {
    const double fold =
        whitecap_fold(waves, x, z, t, static_cast<double>(c.grain_m), capillary);
    const double now = whitecap_over(c, fold, active);
    const double left = whitecap_left(c, waves, x, z, t, footprint, capillary);
    white += keep * (1.0 - (1.0 - now) * (1.0 - left));
  }
  return offshore * white;
}

}  // namespace engine::water_ref

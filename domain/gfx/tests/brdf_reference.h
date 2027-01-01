#pragma once

// The CPU mirror of domain/gfx/shaders/brdf.slang and of the shading block of
// visibility_resolve.slang, in double precision: the same Cook-Torrance BSDF (GGX, Smith
// height-correlated visibility, Schlick Fresnel), the same windowed inverse-square falloff, the
// same hemisphere of sky above and lit ground below and the ambient occlusion that weighs it, the
// same emissive term (the factor times the sRGB-decoded emissive texel), the same tangent frame
// and normal-map perturbation, and
// the same display gamma. The shading and attributes tests render a known surface on the GPU and
// compare the pixels against this, so the lighting model is pinned by a second implementation
// rather than by numbers nobody can rederive. Changing brdf.slang means changing this file in the
// same commit; the tests then say by how much the two disagree.

#include <core/base/types.h>
#include <core/math/math.h>

#include <cmath>

namespace engine::brdf_ref {

struct Dvec3 {
  double x = 0.0, y = 0.0, z = 0.0;
};

inline Dvec3 operator+(Dvec3 a, Dvec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Dvec3 operator-(Dvec3 a, Dvec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Dvec3 operator*(Dvec3 a, Dvec3 b) { return {a.x * b.x, a.y * b.y, a.z * b.z}; }
inline Dvec3 operator*(Dvec3 v, double s) { return {v.x * s, v.y * s, v.z * s}; }
inline Dvec3 operator-(Dvec3 v) { return {-v.x, -v.y, -v.z}; }
inline double dot(Dvec3 a, Dvec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Dvec3 cross(Dvec3 a, Dvec3 b) {
  return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline Dvec3 normalize(Dvec3 v) { return v * (1.0 / std::sqrt(dot(v, v))); }
inline Dvec3 splat(double s) { return {s, s, s}; }
inline Dvec3 dvec3(Vec3 v) {
  return {static_cast<double>(v.x), static_cast<double>(v.y), static_cast<double>(v.z)};
}
inline Dvec3 dvec3(Vec4 v) {
  return {static_cast<double>(v.x), static_cast<double>(v.y), static_cast<double>(v.z)};
}
inline double clamp01(double v) { return v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v); }
inline Dvec3 lerp(Dvec3 a, Dvec3 b, double t) { return a + (b - a) * t; }

inline constexpr double k_pi = 3.14159265358979323846;
inline constexpr double k_min_roughness = 0.045;

struct Surface {
  Dvec3 position;
  Dvec3 normal;  // unit, out of the surface
  Dvec3 view;    // unit, towards the eye
  Dvec3 albedo;  // linear, after the albedo texture
  double roughness = 1.0;
  double metallic = 0.0;
  // Foliage optics (gfx::set_foliage_optics, R164): the diffuse transmittance over the
  // reflectance, and the share of normals that are a sphere's. Both zero: the sheet it always was.
  double transmit = 0.0;
  double spread = 0.0;
  // A dielectric's own reflectance (R234; `gfx::ResolveMaterial::specular`): the dielectric's F0
  // less 0.04 per channel, and one less its F90. Zero: the 4 % and the 1 of the stand-in.
  Dvec3 specular{};
  double specular_w = 0.0;
  // The share of the diffuse lobe kept (R235, brdf.slang's `diffuse_keep`): 1 but on a pane seen
  // through, which gives the rest to what lies behind it; the albedo stays whole for the F0.
  double diffuse_keep = 1.0;
  // A clear coat (R469; brdf.slang, `BrdfCoat`): its strength, 0 for none, its roughness, and its
  // unit normal, the surface's with no normal map. `coat_share` below is what it returns to the eye.
  double coat = 0.0;
  double coat_roughness = 0.0;
  Dvec3 coat_normal{0.0, 0.0, 1.0};
};

// The picture a lamp throws (R459; gfx::LampPicture, whose fields these are in double): the slide's
// two axes, its scale off the axis, its repeat and its drift, and what is on it.
struct Picture {
  Dvec3 u{};  // unit, across the picture
  Dvec3 v{};  // unit, down it
  double widths_a_slope = 0.5;
  double scale_x = 1.0;
  double scale_y = 1.0;
  double offset_x = 0.0;
  double offset_y = 0.0;
  double open = 0.5;
  bool grid = false;  // squares, not stripes; read without an image
  // An image instead: `width` x `height` RGBA8 texels in sRGB, a row after a row from the top.
  // Read at its own level 0, so a case asks it where the pixel is no wider than a texel.
  const u8* texels = nullptr;
  u32 width = 0;
  u32 height = 0;
  bool repeat = false;
};

// Mirrors gfx::ResolveLight, plus what the resolve's shadow ray decides about it: `shadowed`
// removes the light's whole contribution, which is what a hit between the surface and the light
// does in fs_resolve (the ambient and emissive terms never see a shadow ray).
struct Light {
  Dvec3 position;
  double radius = 0.0;
  Dvec3 color;
  double intensity = 0.0;
  Dvec3 direction;  // spot only, towards the lit surface
  bool spot = false;
  double cos_inner = 1.0;
  double cos_outer = 0.0;
  bool shadowed = false;
  // R389: a spot's photometric web, in place of its cone — the image's halves decoded to floats
  // (`k_ref_web_rows` x `k_ref_web_columns`, a row a γ), and the word's C0 angle in turns of 2^-16
  // (gfx::web_light_word). Null: the cone.
  const f32* web = nullptr;
  u32 web_turns16 = 0;
  // R459: the picture a spot throws (`picture_attenuation`), null for none, and how far the surface
  // moves under one step of the asker's grid along each of its two axes, metres: a pixel's step, or
  // zero for the point itself.
  const Picture* picture = nullptr;
  Dvec3 picture_dp_dx{};
  Dvec3 picture_dp_dy{};
};

inline double alpha_of(double roughness) {
  const double r =
      roughness < k_min_roughness ? k_min_roughness : (roughness > 1.0 ? 1.0 : roughness);
  return r * r;
}

inline Dvec3 f0_of(Dvec3 albedo, double metallic) { return lerp(splat(0.04), albedo, metallic); }

// ---- a dielectric's own reflectance (brdf.slang; R234) -----------------------------------------
//
// The double-precision twins of brdf.slang's functions of that heading. `dielectric_f0` adds the
// record's float to 0.04 in double, where the shader adds it in float: the two differ by less than
// a float's rounding of F0, far under a display code. `set_dielectric_specular` (visibility_
// resolve.h) is what the record holds; `specular_of` here is the extensions' formula in double,
// which the tests hold it to.

inline bool declares_specular(const Surface& s) {
  return s.specular.x != 0.0 || s.specular.y != 0.0 || s.specular.z != 0.0 || s.specular_w != 0.0;
}
inline Dvec3 dielectric_f0(const Surface& s) { return splat(0.04) + s.specular; }
inline double dielectric_f0_max(const Surface& s) {
  const Dvec3 f0 = dielectric_f0(s);
  return f0.x > f0.y ? (f0.x > f0.z ? f0.x : f0.z) : (f0.y > f0.z ? f0.y : f0.z);
}
inline Dvec3 surface_f0(const Surface& s) {
  return declares_specular(s) ? lerp(dielectric_f0(s), s.albedo, s.metallic)
                              : f0_of(s.albedo, s.metallic);
}
inline double surface_f90(const Surface& s) { return 1.0 - s.specular_w * (1.0 - s.metallic); }

// KHR_materials_ior and KHR_materials_specular as their specifications write them: the
// dielectric's F0 (min(((ior - 1) / (ior + 1))^2 * specularColor, 1) * specular, an ior of 0 the
// specular-glossiness mode's Fresnel of 1) and F90 (specular), as the record's two deltas.
inline void specular_of(double ior, double specular, Dvec3 colour, Dvec3& delta, double& w) {
  const double reflectance = ior == 0.0 ? 1.0 : ((ior - 1.0) / (ior + 1.0)) * ((ior - 1.0) / (ior + 1.0));
  const auto f0 = [&](double c) { return (reflectance * c < 1.0 ? reflectance * c : 1.0) * specular; };
  delta = Dvec3{f0(colour.x), f0(colour.y), f0(colour.z)} - splat(0.04);
  w = 1.0 - specular;
}

inline double normal_variance(double shortening, double normal_scale) {
  const double loss = clamp01(shortening);
  const double length = 1.0 - loss;
  return normal_scale * normal_scale * loss / (length > 1e-4 ? length : 1e-4);
}

inline double filter_roughness(double roughness, double variance, double geometric_alpha2 = 0) {
  const double widening =
      2.0 * (variance > 0 ? variance : 0) + (geometric_alpha2 > 0 ? geometric_alpha2 : 0);
  if (widening == 0) return roughness;
  const double alpha = alpha_of(roughness);
  return std::sqrt(std::sqrt(clamp01(alpha * alpha + widening)));
}

inline double geometric_alpha2(Dvec3 dn_dx, Dvec3 dn_dy) {
  const double kernel = (dot(dn_dx, dn_dx) + dot(dn_dy, dn_dy)) / k_pi;
  return kernel < 0.18 ? kernel : 0.18;
}

inline double terrain_filter_combination(double alpha2, double slope_second, Dvec3 mean_slope) {
  const double unresolved = slope_second - dot(mean_slope, mean_slope);
  return std::sqrt(std::sqrt(clamp01(alpha2 + (unresolved > 0 ? unresolved : 0))));
}

inline double d_ggx(double n_dot_h, double alpha) {
  const double a2 = alpha * alpha;
  const double d = n_dot_h * n_dot_h * (a2 - 1.0) + 1.0;
  const double denom = k_pi * d * d;
  return a2 / (denom < 1e-9 ? 1e-9 : denom);
}

inline double v_smith(double n_dot_v, double n_dot_l, double alpha) {
  const double a2 = alpha * alpha;
  const double v = n_dot_l * std::sqrt(n_dot_v * n_dot_v * (1.0 - a2) + a2);
  const double l = n_dot_v * std::sqrt(n_dot_l * n_dot_l * (1.0 - a2) + a2);
  const double denom = v + l;
  return 0.5 / (denom < 1e-9 ? 1e-9 : denom);
}

inline Dvec3 f_schlick(Dvec3 f0, double cos_theta) {
  const double m = clamp01(1.0 - cos_theta);
  const double m2 = m * m;
  return f0 + (splat(1.0) - f0) * (m2 * m2 * m);
}

// brdf.slang's `brdf_env_specular`: the specular lobe's reflectance of a uniform environment in
// Karis' analytic fit, F0 * a + b.
inline Dvec3 env_specular(Dvec3 f0, double roughness, double n_dot_v) {
  const double r =
      roughness < k_min_roughness ? k_min_roughness : (roughness > 1.0 ? 1.0 : roughness);
  const double k[4] = {-1.0 * r + 1.0, -0.0275 * r + 0.0425, -0.572 * r + 1.04, 0.022 * r - 0.04};
  const double falloff = std::exp2(-9.28 * (n_dot_v > 0.0 ? n_dot_v : 0.0));
  const double a004 = (k[0] * k[0] < falloff ? k[0] * k[0] : falloff) * k[0] + k[1];
  const double a = -1.04 * a004 + k[2];
  const double b = 1.04 * a004 + k[3];
  const Dvec3 out = f0 * a + splat(b);
  return {out.x > 0.0 ? out.x : 0.0, out.y > 0.0 ? out.y : 0.0, out.z > 0.0 ? out.z : 0.0};
}

// The fit's scale and bias alone (brdf.slang, `brdf_env_fit`).
inline void env_fit(double roughness, double n_dot_v, double& a, double& b) {
  const double r =
      roughness < k_min_roughness ? k_min_roughness : (roughness > 1.0 ? 1.0 : roughness);
  const double k[4] = {-1.0 * r + 1.0, -0.0275 * r + 0.0425, -0.572 * r + 1.04, 0.022 * r - 0.04};
  const double falloff = std::exp2(-9.28 * (n_dot_v > 0.0 ? n_dot_v : 0.0));
  const double a004 = (k[0] * k[0] < falloff ? k[0] * k[0] : falloff) * k[0] + k[1];
  a = -1.04 * a004 + k[2];
  b = 1.04 * a004 + k[3];
}

// R234 (brdf.slang, "a dielectric's own reflectance"): Schlick towards `f90`, the surface's
// Fresnel, what the diffuse lobe gives up, and the hemisphere's two weights.
inline Dvec3 f_schlick_f90(Dvec3 f0, double f90, double cos_theta) {
  const double m = clamp01(1.0 - cos_theta);
  const double m2 = m * m;
  return f0 + (splat(f90) - f0) * (m2 * m2 * m);
}
inline Dvec3 fresnel_of(const Surface& s, double cos_theta) {
  if (!declares_specular(s)) return f_schlick(f0_of(s.albedo, s.metallic), cos_theta);
  return f_schlick_f90(surface_f0(s), surface_f90(s), cos_theta);
}
inline Dvec3 diffuse_fresnel(const Surface& s, Dvec3 f, double cos_theta) {
  if (!declares_specular(s)) return f;
  return f_schlick_f90(lerp(splat(dielectric_f0_max(s)), s.albedo, s.metallic), surface_f90(s),
                       cos_theta);
}
inline Dvec3 diffuse_f0(const Surface& s) {
  if (!declares_specular(s)) return f0_of(s.albedo, s.metallic);
  return lerp(splat(dielectric_f0_max(s)), s.albedo, s.metallic);
}
inline Dvec3 env_specular_of(const Surface& s, double n_dot_v) {
  if (!declares_specular(s)) return env_specular(f0_of(s.albedo, s.metallic), s.roughness, n_dot_v);
  double a = 0.0, b = 0.0;
  env_fit(s.roughness, n_dot_v, a, b);
  const Dvec3 out = surface_f0(s) * a + splat(surface_f90(s) * b);
  return {out.x > 0.0 ? out.x : 0.0, out.y > 0.0 ? out.y : 0.0, out.z > 0.0 ? out.z : 0.0};
}
inline Dvec3 env_albedo(const Surface& s, double n_dot_v) {
  if (!declares_specular(s)) return s.albedo * s.diffuse_keep;
  double a = 0.0, b = 0.0;
  env_fit(s.roughness, n_dot_v, a, b);
  const double own = dielectric_f0_max(s) * a + (1.0 - s.specular_w) * b;
  const double stand_in = 0.04 * a + b;
  return s.albedo * s.diffuse_keep *
         clamp01(1.0 - ((own > 0.0 ? own : 0.0) - (stand_in > 0.0 ? stand_in : 0.0)));
}

// R235 (brdf.slang, "a pane seen through"): what of the light behind a thin-walled pane reaches the
// eye through it, per channel, and the share of its diffuse lobe the pane keeps (`diffuse_keep`).
// `share` is `env_specular_of` at the view: the two never sum past one in a channel, the diffuse
// that is left included.
inline Dvec3 transmitted_share(Dvec3 base_color, double metallic, double transmission,
                               Dvec3 share) {
  const Dvec3 base{clamp01(base_color.x), clamp01(base_color.y), clamp01(base_color.z)};
  const Dvec3 rest{clamp01(1.0 - share.x), clamp01(1.0 - share.y), clamp01(1.0 - share.z)};
  return base * rest * (clamp01(transmission) * (1.0 - metallic));
}
inline double transmitting_keep(double transmission) { return 1.0 - clamp01(transmission); }

// brdf.slang's `brdf_eval`, with n.v clamped to `k_min_n_dot_v` rather than rejected: a shading
// normal that leans away from the eye still takes a light it faces.
inline constexpr double k_min_n_dot_v = 1e-4;

inline Dvec3 eval(const Surface& s, Dvec3 light_dir) {
  const double n_dot_l = dot(s.normal, light_dir);
  if (n_dot_l <= 0.0) return {};
  const double raw_n_dot_v = dot(s.normal, s.view);
  const double n_dot_v = raw_n_dot_v > k_min_n_dot_v ? raw_n_dot_v : k_min_n_dot_v;
  const Dvec3 half_sum = light_dir + s.view;
  const Dvec3 h = dot(half_sum, half_sum) > 1e-12 ? normalize(half_sum) : s.normal;
  const double n_dot_h = clamp01(dot(s.normal, h));
  const double v_dot_h = clamp01(dot(s.view, h));
  const double alpha = alpha_of(s.roughness);
  const Dvec3 f = fresnel_of(s, v_dot_h);
  const Dvec3 specular = f * (d_ggx(n_dot_h, alpha) * v_smith(n_dot_v, n_dot_l, alpha));
  const Dvec3 diffuse = (splat(1.0) - diffuse_fresnel(s, f, v_dot_h)) *
                        (s.albedo * s.diffuse_keep) * ((1.0 - s.metallic) / k_pi);
  return diffuse + specular;
}

inline Dvec3 sheet_direct(const Surface& s, Dvec3 light_dir, Dvec3 radiance) {
  const double n_dot_l = dot(s.normal, light_dir);
  return eval(s, light_dir) * radiance * (n_dot_l > 0.0 ? n_dot_l : 0.0);
}

// ---- foliage (brdf.slang, "foliage"; R164) -----------------------------------------------------

// Lambert's phase law normalized to one at zero phase (brdf.slang, `brdf_lambert_phase`).
inline double lambert_phase(double cos_phase) {
  const double c = cos_phase < -1.0 ? -1.0 : (cos_phase > 1.0 ? 1.0 : cos_phase);
  const double a = std::acos(c);
  const double v = (std::sqrt(1.0 - c * c > 0.0 ? 1.0 - c * c : 0.0) + (k_pi - a) * c) / k_pi;
  return v > 0.0 ? v : 0.0;
}

inline bool is_foliage(const Surface& s) { return s.transmit != 0.0 || s.spread != 0.0; }

// `brdf_foliage_share`: the transmittance's share of the albedo, `transmit` or less where
// transmit * albedo would pass 1 - albedo (R164-3: reflected plus transmitted never passes one).
inline double foliage_share(double albedo, double transmit) {
  const double room = (albedo < 1.0 ? 1.0 - albedo : 0.0) / (albedo > 1e-6 ? albedo : 1e-6);
  return transmit < room ? transmit : room;
}
inline Dvec3 foliage_share(Dvec3 albedo, double transmit) {
  return {foliage_share(albedo.x, transmit), foliage_share(albedo.y, transmit),
          foliage_share(albedo.z, transmit)};
}

// `brdf_foliage_eval_cos`: the sheet's share as `sheet_direct` with a radiance of one, its back's
// Lambertian transmission, and the sphere's share by the Lambert sphere's law.
inline Dvec3 foliage_eval_cos(const Surface& s, Dvec3 light_dir) {
  const double n_dot_l = dot(s.normal, light_dir);
  const Dvec3 sheet = sheet_direct(s, light_dir, splat(1.0));
  const Dvec3 diffuse = (splat(1.0) - diffuse_f0(s)) * s.albedo * ((1.0 - s.metallic) / k_pi);
  const Dvec3 share = foliage_share(s.albedo, s.transmit);
  const Dvec3 back = share * (n_dot_l < 0.0 ? -n_dot_l : 0.0);
  const double c = dot(light_dir, s.view);
  const Dvec3 sphere = (splat(lambert_phase(c)) + share * lambert_phase(-c)) * (2.0 / 3.0);
  return sheet * (1.0 - s.spread) + diffuse * (back * (1.0 - s.spread) + sphere * s.spread);
}

// ---- a clear coat (brdf.slang, "a clear coat"; R469) -------------------------------------------

// `brdf_lobe_albedo`: E1 and B, what a GGX lobe returns towards one direction for a reflectance of
// one and by Schlick's fifth power alone. R386's fit as the shader spells it out;
// clear_coat_tests.cpp holds it to energy_fit.h's `evaluate`, which the fitter's cases hold to the
// integral.
struct LobeAlbedo {
  double e1 = 0.0;
  double b = 0.0;
};
inline LobeAlbedo lobe_albedo(double roughness, double n_dot_x) {
  const double r =
      roughness < k_min_roughness ? k_min_roughness : (roughness > 1.0 ? 1.0 : roughness);
  const double x = n_dot_x < k_min_n_dot_v ? k_min_n_dot_v : (n_dot_x > 1.0 ? 1.0 : n_dot_x);
  const double y = r * r;
  const double y2 = y * y;
  const double root = std::sqrt(x);
  const double p = 0.610515727 + 0.978133235 * y - 6.73635083 * root * y + 11.7455668 * y2 -
                   9.1794042 * root * y2 + 8.18550096 * x * y;
  const double q = 2.97612213 * y + 2.36782216 * root * r * y + 1.73801213 * x;
  const double white = 1.0 - x * y2 * p / (x * x * x + y2 * q);
  const double v = y + 1.09331281 * x - 0.377439946 * root * r;
  const double n = 15.2421712 + 25.8469763 * y + 7.46308342 * r - 38.6963527 * root * r;
  const double d = 19.3196725 + 16.527085 * x + 70.1868359 * y - 58.2202225 * root * r;
  const double w = ((1.0 - x) * v + y2 * n) / (v + y2 * d);
  const double w2 = w * w;
  LobeAlbedo out;
  out.e1 = white < 1.0 ? white : 1.0;
  const double b = out.e1 * (w2 * w2 * w);
  out.b = b > 0.0 ? (b < out.e1 ? b : out.e1) : 0.0;
  return out;
}

inline constexpr double k_coat_f0 = 0.04;

// `brdf_coat_albedo`: the coat's directional albedo at strength one.
inline double coat_albedo(double roughness, double n_dot_x) {
  const LobeAlbedo lobe = lobe_albedo(roughness, n_dot_x);
  return k_coat_f0 * lobe.e1 + (1.0 - k_coat_f0) * lobe.b;
}

// `BrdfCoat::share`: what the coat returns towards the eye, its strength in it.
inline double coat_share(const Surface& s) {
  return s.coat > 0.0 ? s.coat * coat_albedo(s.coat_roughness, dot(s.coat_normal, s.view)) : 0.0;
}

// `brdf_coat_lobe`: the coat's lobe with its strength and without the cosine.
inline double coat_lobe(const Surface& s, Dvec3 light_dir, double n_dot_l) {
  const double raw_n_dot_v = dot(s.coat_normal, s.view);
  const double n_dot_v = raw_n_dot_v > k_min_n_dot_v ? raw_n_dot_v : k_min_n_dot_v;
  const Dvec3 half_sum = light_dir + s.view;
  const Dvec3 h = dot(half_sum, half_sum) > 1e-12 ? normalize(half_sum) : s.coat_normal;
  const double alpha = alpha_of(s.coat_roughness);
  const double f = f_schlick(splat(k_coat_f0), clamp01(dot(s.view, h))).x;
  return s.coat * f *
         (d_ggx(clamp01(dot(s.coat_normal, h)), alpha) * v_smith(n_dot_v, n_dot_l, alpha));
}

// `brdf_coat_over`: one light's answer with the coat over it, `under` the surface's own.
inline Dvec3 coat_over(const Surface& s, Dvec3 light_dir, Dvec3 radiance, Dvec3 under) {
  if (s.coat <= 0.0 || dot(s.normal, light_dir) <= 0.0) return under;
  const double n_dot_l = dot(s.coat_normal, light_dir);
  const double towards_eye = coat_share(s);
  const double towards_light = s.coat * coat_albedo(s.coat_roughness, n_dot_l);
  const Dvec3 kept = under * (1.0 - (towards_eye > towards_light ? towards_eye : towards_light));
  if (n_dot_l <= 0.0) return kept;
  return kept + radiance * (coat_lobe(s, light_dir, n_dot_l) * n_dot_l);
}

// What the resolve calls for a light: `brdf_direct`, `brdf_foliage_direct` for foliage, or
// `brdf_coat_over` the first for a coated surface, which is never foliage (`set_clear_coat`).
inline Dvec3 direct(const Surface& s, Dvec3 light_dir, Dvec3 radiance) {
  if (is_foliage(s)) return foliage_eval_cos(s, light_dir) * radiance;
  return coat_over(s, light_dir, radiance, sheet_direct(s, light_dir, radiance));
}

// `brdf_foliage_ambient`: the diffuse weights of the hemisphere for foliage; `transmit` is the
// share per channel (`foliage_share` of the albedo the weights multiply).
inline Dvec3 foliage_ambient(Dvec3 front, Dvec3 back, Dvec3 towards_eye, Dvec3 away_from_eye,
                             Dvec3 transmit, double spread) {
  const Dvec3 sheet = front + back * transmit;
  const Dvec3 sphere = towards_eye * (splat(5.0 / 6.0) + transmit * (1.0 / 6.0)) +
                       away_from_eye * (splat(1.0 / 6.0) + transmit * (5.0 / 6.0));
  return sheet * (1.0 - spread) + sphere * spread;
}

inline double distance_attenuation(double distance_sq, double radius) {
  const double r2 = radius * radius;
  const double ratio = clamp01(distance_sq / (r2 < 1e-8 ? 1e-8 : r2));
  const double window = 1.0 - ratio * ratio;
  return window * window / (distance_sq < 1e-8 ? 1e-8 : distance_sq);
}

inline double spot_attenuation(Dvec3 to_surface, Dvec3 direction, double cos_inner,
                               double cos_outer) {
  const double span = cos_inner - cos_outer;
  const double t = clamp01((dot(to_surface, direction) - cos_outer) / (span < 1e-4 ? 1e-4 : span));
  return t * t;
}

// **A lamp's photometric web** (R389): material.slang's `web_axis_basis` and `light_web` in double,
// from the same decoded texels. The shader's f32 angle and weights move a value by about 1e-6 of
// the peak against this between nodes, and nothing at a node; the texels are the same halves.
inline constexpr u32 k_ref_web_columns = 128;
inline constexpr u32 k_ref_web_rows = 129;
inline void web_axis_basis(Dvec3 nadir, Dvec3& e1, Dvec3& e2) {
  const Dvec3 ref = std::fabs(nadir.x) < 0.9 ? Dvec3{1.0, 0.0, 0.0} : Dvec3{0.0, 0.0, 1.0};
  e1 = normalize(ref - nadir * dot(ref, nadir));
  e2 = cross(nadir, e1);
}
inline double web_attenuation(Dvec3 to_surface, Dvec3 nadir_in, u32 turns16, const f32* web) {
  const Dvec3 nadir = normalize(nadir_in);
  Dvec3 e1;
  Dvec3 e2;
  web_axis_basis(nadir, e1, e2);
  const double phi = static_cast<double>(turns16) * (2.0 * k_pi / 65536.0);
  const Dvec3 c0 = e1 * std::cos(phi) + e2 * std::sin(phi);
  const Dvec3 c90 = cross(c0, nadir);
  const double along = dot(to_surface, nadir);
  const double gamma = std::acos(along < -1.0 ? -1.0 : (along > 1.0 ? 1.0 : along));
  double c = std::atan2(dot(to_surface, c90), dot(to_surface, c0));
  if (c < 0.0) c += 2.0 * k_pi;
  const double u = gamma * (128.0 / k_pi);
  const double v = c * (128.0 / (2.0 * k_pi));
  constexpr u32 k_last_row = k_ref_web_rows - 2;
  constexpr u32 k_last_column = k_ref_web_columns - 1;
  const u32 r0 = u >= static_cast<double>(k_last_row) ? k_last_row : static_cast<u32>(u);
  const u32 j0 = v >= static_cast<double>(k_last_column) ? k_last_column : static_cast<u32>(v);
  const u32 j1 = (j0 + 1) % k_ref_web_columns;
  const double tr = clamp01(u - static_cast<double>(r0));
  const double tc = clamp01(v - static_cast<double>(j0));
  const auto at = [&](u32 r, u32 j) { return static_cast<double>(web[r * k_ref_web_columns + j]); };
  const double top = at(r0, j0) + (at(r0, j1) - at(r0, j0)) * tc;
  const double bottom = at(r0 + 1, j0) + (at(r0 + 1, j1) - at(r0 + 1, j0)) * tc;
  const double value = top + (bottom - top) * tr;
  return value > 0.0 ? value : 0.0;
}

// The tangent frame of one triangle, from its own positions and UVs: the CPU mirror of
// `tangent_frame` in visibility_resolve.slang. Solves dp1 = T du1 + B dv1, dp2 = T du2 + B dv2,
// then Gram-Schmidt orthonormalizes against the shading normal, and turns the bitangent over:
// +Y of a normal map is up the image, towards falling v, as glTF 2.0 and every map the engine
// draws state it (G2; docs/experiments/tangent-space-convention.md). False when the UV area is
// degenerate, which is when the resolve leaves the normal alone.
inline bool tangent_frame(const Dvec3* p, const Vec2* uv, Dvec3 normal, Dvec3& tangent,
                          Dvec3& bitangent) {
  const Dvec3 edge1 = p[1] - p[0];
  const Dvec3 edge2 = p[2] - p[0];
  const double du1 = static_cast<double>(uv[1].x) - static_cast<double>(uv[0].x);
  const double dv1 = static_cast<double>(uv[1].y) - static_cast<double>(uv[0].y);
  const double du2 = static_cast<double>(uv[2].x) - static_cast<double>(uv[0].x);
  const double dv2 = static_cast<double>(uv[2].y) - static_cast<double>(uv[0].y);
  const double area = du1 * dv2 - du2 * dv1;
  if (std::fabs(area) < 1e-12) return false;
  const double r = 1.0 / area;
  Dvec3 t = (edge1 * dv2 - edge2 * dv1) * r;
  Dvec3 b = (edge2 * du1 - edge1 * du2) * r;
  t = t - normal * dot(normal, t);
  const double t_length = std::sqrt(dot(t, t));
  if (t_length < 1e-12) return false;
  tangent = t * (1.0 / t_length);
  b = b - (normal * dot(normal, b) + tangent * dot(tangent, b));
  const double b_length = std::sqrt(dot(b, b));
  if (b_length < 1e-12) return false;
  bitangent = b * (-1.0 / b_length);
  return true;
}

// **The author's frame** (roadmap G2): the CPU mirror of `tangent_frame`'s first branch in
// material.slang, which the resolve takes where all three corners of a triangle carry an imported
// tangent. The corner tangents (`xyz` a direction, `w` glTF's handedness) interpolated at the
// barycentrics `b`, made orthogonal to the shading normal, and the bitangent
// `cross(normal, tangent) * sign(w)` exactly as glTF 2.0 defines it (3.7.2.1, "TANGENT"), times
// `handedness`, the sign of the instance's determinant: the tangents and the normal are the placed
// ones, the normal the outward one, and under a mirroring placement their cross product is the
// placed bitangent turned over (R202; docs/subsystems/gfx.md, "A mirroring instance"). False when
// the interpolated tangent lies along the normal, where the resolve derives the frame instead.
inline bool authored_frame(const Vec4* corner_tangents, Dvec3 b, Dvec3 normal, Dvec3& tangent,
                           Dvec3& bitangent, double handedness = 1.0) {
  Dvec3 t{};
  double w = 0.0;
  const double weight[3] = {b.x, b.y, b.z};
  for (u32 i = 0; i < 3; ++i) {
    t = t + dvec3(corner_tangents[i]) * weight[i];
    w += static_cast<double>(corner_tangents[i].w) * weight[i];
  }
  t = t - normal * dot(normal, t);
  const double t_length = std::sqrt(dot(t, t));
  if (t_length < 1e-12) return false;
  tangent = t * (1.0 / t_length);
  bitangent = cross(normal, tangent) * ((w < 0.0 ? -1.0 : 1.0) * handedness);
  return true;
}

// The shading normal a tangent-space normal map gives, from the three UNORM bytes a sampler
// returns: remap to -1..1, scale the tangential part, renormalize, rotate into the frame. The
// mirror of the normal-map block of fs_resolve; `normal_scale` of 0 gives `normal` back.
inline Dvec3 map_normal(Dvec3 normal, Dvec3 tangent, Dvec3 bitangent, const u8* texel,
                        double normal_scale) {
  Dvec3 n{static_cast<double>(texel[0]) / 255.0 * 2.0 - 1.0,
          static_cast<double>(texel[1]) / 255.0 * 2.0 - 1.0,
          static_cast<double>(texel[2]) / 255.0 * 2.0 - 1.0};
  n.x *= normal_scale;
  n.y *= normal_scale;
  const double length_sq = dot(n, n);
  if (length_sq < 1e-12) return normal;
  n = n * (1.0 / std::sqrt(length_sq));
  return normalize(tangent * n.x + bitangent * n.y + normal * n.z);
}

// An sRGB-encoded byte to linear light, as a GPU's sRGB view of a UNORM8 texel returns it: the
// IEC 61966-2-1 curve in double precision.
inline double srgb_to_linear(u8 code) {
  const double c = static_cast<double>(code) / 255.0;
  return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
}

// **A lamp's picture** (R459): material.slang's `lamp_pulse` and `lamp_picture` in double.
// The lit share of a window `w` periods wide about `x` under the pulse that is lit where the
// fraction of its place is under `open`: the integral at the ends over the width. No floor on the
// width but a zero one, which is the pulse itself; the shader's is a thousandth of a period.
inline double picture_pulse(double x, double w, double open) {
  if (!(w > 0.0)) return x - std::floor(x) < open ? 1.0 : 0.0;
  const auto lit_to = [&](double t) {
    const double whole = std::floor(t);
    const double part = t - whole;
    return whole * open + (part < open ? part : open);
  };
  return clamp01((lit_to(x + 0.5 * w) - lit_to(x - 0.5 * w)) / w);
}
// The slide's texel at a place in texels from its first one's centre, between four, each decoded to
// linear before it is weighed, as an sRGB view is filtered.
inline Dvec3 picture_texel(const Picture& p, double x, double y) {
  const double fx = std::floor(x);
  const double fy = std::floor(y);
  const auto wrap = [&](double at, u32 side) {
    const double n = static_cast<double>(side);
    if (p.repeat) return static_cast<u32>(at - std::floor(at / n) * n);
    return static_cast<u32>(at < 0.0 ? 0.0 : (at > n - 1.0 ? n - 1.0 : at));
  };
  const auto texel = [&](double cx, double cy) {
    const u8* t = p.texels + (usize{wrap(cy, p.height)} * p.width + wrap(cx, p.width)) * 4u;
    return Dvec3{srgb_to_linear(t[0]), srgb_to_linear(t[1]), srgb_to_linear(t[2])};
  };
  const Dvec3 top = lerp(texel(fx, fy), texel(fx + 1.0, fy), x - fx);
  const Dvec3 bottom = lerp(texel(fx, fy + 1.0), texel(fx + 1.0, fy + 1.0), x - fx);
  return lerp(top, bottom, y - fy);
}
// The share of the light let through towards `surface_from_light`, per channel.
inline Dvec3 picture_attenuation(Dvec3 surface_from_light, Dvec3 axis_in, const Picture& picture,
                                 Dvec3 dp_dx, Dvec3 dp_dy) {
  const Dvec3 axis = normalize(axis_in);
  const double ahead = dot(surface_from_light, axis);
  if (!(ahead > 1e-4 * std::sqrt(dot(surface_from_light, surface_from_light)))) return Dvec3{};
  const double k = picture.widths_a_slope;
  const double at_x = k * dot(surface_from_light, picture.u) / ahead;
  const double at_y = k * dot(surface_from_light, picture.v) / ahead;
  const auto moved = [&](Dvec3 dp, Dvec3 along, double at) {
    return std::fabs((k * dot(dp, along) - at * dot(dp, axis)) / ahead);
  };
  const double width_x =
      (moved(dp_dx, picture.u, at_x) + moved(dp_dy, picture.u, at_x)) * std::fabs(picture.scale_x);
  const double width_y =
      (moved(dp_dx, picture.v, at_y) + moved(dp_dy, picture.v, at_y)) * std::fabs(picture.scale_y);
  const double x = at_x * picture.scale_x - picture.offset_x;
  const double y = at_y * picture.scale_y - picture.offset_y;
  if (picture.texels == nullptr) {
    double lit = picture_pulse(x + 0.5 * picture.open, width_x, picture.open);
    if (picture.grid) lit *= picture_pulse(y + 0.5 * picture.open, width_y, picture.open);
    return splat(lit);
  }
  double edge = 1.0;
  if (!picture.repeat) {
    const auto inside = [](double from_centre, double width) {
      return clamp01((0.5 - std::fabs(from_centre)) / (width > 1e-6 ? width : 1e-6) + 0.5);
    };
    edge = inside(x, width_x) * inside(y, width_y);
    if (edge <= 0.0) return Dvec3{};
  }
  return picture_texel(picture, (x + 0.5) * static_cast<double>(picture.width) - 0.5,
                       (y + 0.5) * static_cast<double>(picture.height) - 0.5) *
         edge;
}

// The emissive term of a material: its factor times the emissive texture's texel, which is sRGB
// colour and so is decoded to linear first. The mirror of `sample_material`'s emissive branch in
// material.slang; a material with no emissive texture is its factor alone.
inline Dvec3 emissive_of(Dvec3 factor, const u8* srgb_texel) {
  return factor * Dvec3{srgb_to_linear(srgb_texel[0]), srgb_to_linear(srgb_texel[1]),
                        srgb_to_linear(srgb_texel[2])};
}

// glTF's ambient occlusion from the map's red byte and the strength: 1 + strength * (r - 1).
inline double occlusion_of(u8 red, double strength) {
  return 1.0 + strength * (static_cast<double>(red) / 255.0 - 1.0);
}

// material.slang's `sky_radiance`: the sky's radiance, uniform above the horizon, 0.35 of its
// colour.
inline Dvec3 sky_radiance(Dvec3 sky) { return sky * 0.35; }

// brdf.slang's `brdf_ground_radiance` through material.slang's `ground_radiance`: a Lambertian
// ground of `ground_albedo` under the sun's irradiance on a horizontal surface and the sky's
// radiance. It takes the sun's intensity whether or not the shaded point is in the sun's shadow —
// it is the ground *around* the point — which is why `shade` below computes it before it asks.
inline Dvec3 ground_radiance(Dvec3 ground_albedo, Dvec3 sun_dir, double sun_intensity, Dvec3 sky) {
  const double horizontal = sun_intensity * (sun_dir.y > 0.0 ? sun_dir.y : 0.0);
  return ground_albedo * (splat(horizontal / k_pi) + sky_radiance(sky));
}

// brdf.slang's `brdf_hemisphere_ambient`: the sky above and the ground below, blended by the share
// of the normal's cosine lobe above the horizon, (1 + n.y) / 2.
inline Dvec3 hemisphere_ambient(Dvec3 sky, Dvec3 ground, double normal_y) {
  return lerp(ground, sky, clamp01(normal_y * 0.5 + 0.5));
}

// ---- the indirect highlight's own direction and occlusion (highlight_occlusion.slang; R458) ----
//
// The double-precision twins of that file's functions; what the closed forms are worth against the
// lobe itself is highlight_occlusion_reference.h's to say. docs/experiments/highlight-occlusion.md.
inline Dvec3 highlight_direction(Dvec3 normal, Dvec3 view, double n_dot_v, double alpha) {
  return normalize(lerp(normal * (2.0 * n_dot_v) - view, normal, alpha));
}
inline double highlight_slope_mass(double edge, double n_dot_v, double alpha2) {
  const double reach = edge + n_dot_v;
  const double m = alpha2 + (edge - n_dot_v) / reach;
  const double q = 4.0 * alpha2 * (1.0 - edge * edge) / (reach * reach);
  return 0.5 * (1.0 - m / std::sqrt(m * m + q));
}
inline double highlight_rough_mass(double edge, double n_dot_v) {
  const double mass = (1.0 - edge) - n_dot_v * std::log((1.0 + n_dot_v) / (edge + n_dot_v));
  return mass > 0.0 ? mass : 0.0;
}
inline double highlight_open_share(double n_dot_v, double alpha, double open) {
  if (open >= 1.0) return 1.0;
  const double c = n_dot_v > k_min_n_dot_v ? n_dot_v : k_min_n_dot_v;
  const double edge = std::sqrt(1.0 - (open > 0.0 ? open : 0.0));
  const double alpha2 = alpha * alpha;
  const double slopes =
      highlight_slope_mass(edge, c, alpha2) / highlight_slope_mass(0.0, c, alpha2);
  const double rough = highlight_rough_mass(edge, c) / highlight_rough_mass(0.0, c);
  return clamp01(slopes + (rough - slopes) * alpha);
}

// The whole shaded branch of fs_resolve: sun, analytic lights, the hemisphere (the sky above the
// horizon and the lit ground below it, `ground_radiance`, blended by the normal: diffuse, plus the
// specular lobe's share of it, `env_specular`, so metals are not black and rough dielectrics stay
// matte at grazing), emissive. Linear, before the gamma. `ground` is `ResolveParams::ground`, the
// ground's albedo. `sun_shadowed` and `Light::shadowed` are what the resolve's shadow rays found:
// a shadowed light contributes nothing, and nothing else about the surface changes — the ground's
// bounce of the sun included. `occlusion` is the material's ambient occlusion (`occlusion_of`),
// and it multiplies the hemisphere term alone — never a light, never the emission — which is the
// one place the resolve applies it. `highlight` is `gfx::k_spec_highlight_occlusion` (R458): the
// highlight's share of that term reads the hemisphere along the lobe's own direction and takes the
// lobe's own share of the occlusion; the diffuse share is what it was. There is no cache here, so
// the resolve's gain over it is 1.
inline Dvec3 shade(const Surface& s, Dvec3 sun_dir, double sun_intensity, Dvec3 sky, Dvec3 ground,
                   const Light* lights, u32 light_count, Dvec3 emissive, bool sun_shadowed = false,
                   double occlusion = 1.0, bool highlight = false) {
  Dvec3 color = sun_shadowed ? Dvec3{} : direct(s, sun_dir, splat(sun_intensity));
  for (u32 i = 0; i < light_count; ++i) {
    const Light& light = lights[i];
    if (light.shadowed) continue;
    const Dvec3 to_light = light.position - s.position;
    const double distance_sq = dot(to_light, to_light);
    double attenuation = distance_attenuation(distance_sq, light.radius);
    if (attenuation <= 0.0) continue;
    const Dvec3 light_dir = normalize(to_light);
    if (light.spot && light.web != nullptr) {
      attenuation *= web_attenuation(-light_dir, light.direction, light.web_turns16, light.web);
    } else if (light.spot) {
      attenuation *= spot_attenuation(-light_dir, normalize(light.direction), light.cos_inner,
                                      light.cos_outer);
    }
    Dvec3 radiance = light.color * (light.intensity * attenuation);
    if (light.spot && light.picture != nullptr) {
      radiance = radiance * picture_attenuation(-to_light, light.direction, *light.picture,
                                                light.picture_dp_dx, light.picture_dp_dy);
    }
    color = color + direct(s, light_dir, radiance);
  }
  const Dvec3 lit_ground = ground_radiance(ground, sun_dir, sun_intensity, sky);
  const Dvec3 ambient = hemisphere_ambient(sky_radiance(sky), lit_ground, s.normal.y);
  const double n_dot_v = dot(s.normal, s.view);
  const Dvec3 specular = env_specular_of(s, n_dot_v > 0.0 ? n_dot_v : 0.0);
  const Dvec3 albedo = env_albedo(s, n_dot_v > 0.0 ? n_dot_v : 0.0);  // R234: s.albedo, or less
  if (highlight) {
    const double alpha = alpha_of(s.roughness);
    const double c = n_dot_v > 0.0 ? n_dot_v : 0.0;
    const Dvec3 lobe = highlight_direction(s.normal, s.view, c, alpha);
    // The resolve's `along_lobe`, the share taken first: what R71's mirror ray fades to as well, so
    // a pixel at the fade's end is this one whether or not its ray left (highlight_fade_tests.cpp).
    const Dvec3 along = hemisphere_ambient(sky_radiance(sky), lit_ground, lobe.y) *
                        highlight_open_share(c, alpha, occlusion);
    // Under a coat (R469) this keeps what the coat leaves it, as the rest of the ambient does below.
    color = color + specular * (along - ambient * occlusion) * (1.0 - coat_share(s));
  }
  if (is_foliage(s)) {
    const auto at = [&](Dvec3 n) { return hemisphere_ambient(sky_radiance(sky), lit_ground, n.y); };
    const Dvec3 diffuse = foliage_ambient(ambient, at(-s.normal), at(s.view), at(-s.view),
                                          foliage_share(s.albedo, s.transmit), s.spread);
    return color + (diffuse * albedo * (1.0 - s.metallic) + ambient * specular) * occlusion +
           emissive;
  }
  // R469: the coat's share of the ambient before the occlusion, and the emission through the coat.
  const double share = coat_share(s);
  const Dvec3 under = ambient * (albedo * (1.0 - s.metallic) + specular);
  const Dvec3 indirect = under * (1.0 - share) + ambient * share;
  color = color + indirect * occlusion + emissive * (1.0 - share);
  return color;
}

// **Which shadow a hybrid pixel is checked as** (`gfx::k_shadow_hybrid`; renderer.md, "Rays near,
// maps far"): a surface nearer the eye than the ray distance is a ray-shadowed pixel and is held
// to the ray's rule, one past the distance plus the band a map-shadowed one held to the maps'
// (their own band round a shadow's edge left out), and one in the blend band between is neither:
// it is left out, as an edge is, and the tests hold it between the two answers instead. `margin`
// is the CPU's own uncertainty in the distance (the resolve's reconstruction against the
// reference's plane), so a pixel within it of either boundary is in the band too.
enum class HybridSide : u8 { Ray, Map, Band };
inline HybridSide hybrid_side(Dvec3 position, Dvec3 eye, double ray_distance, double band,
                              double margin) {
  const Dvec3 d = position - eye;
  const double distance = std::sqrt(dot(d, d));
  if (distance < ray_distance - margin) return HybridSide::Ray;
  if (distance > ray_distance + band + margin) return HybridSide::Map;
  return HybridSide::Band;
}

// Linear to the byte a UNORM target holds: the 1/2.2 display gamma, then round to 8 bits.
inline u8 display(double linear) {
  const double v = std::pow(linear < 0.0 ? 0.0 : linear, 1.0 / 2.2);
  return static_cast<u8>(std::lround((v > 1.0 ? 1.0 : v) * 255.0));
}

// ---- the sampler's twins (domain/gfx/shaders/sampling.slang) ------------------------------
//
// The reference path tracer importance-samples the BSDF above, and a sampler is the half of a
// Monte Carlo integrator that is easiest to get subtly wrong: a density that does not integrate
// to one, or one that does not match the direction it claims to have produced, biases every
// picture by an amount no eye can name. These are the shader's routines in double precision, and
// `domain/gfx/tests/sampling_tests.cpp` holds them to the three properties that catch that — the
// density integrates to 1 over the hemisphere, sampling and evaluating and the pdf agree under
// Monte Carlo, and a white furnace comes back white.
//
// The generator is mirrored bit for bit rather than replaced by `<random>`, because it is the
// one part of the sampler whose *exact* values a capture's determinism depends on.

// As in sampling.slang, `pcg_hash` and `rng_next` follow the code of Melissa O'Neill's pcg-c
// (include/pcg_variants.h): Apache-2.0 OR MIT, taken under MIT, Copyright 2014-2019 Melissa O'Neill
// and the PCG Project contributors; the licence was read at raw.githubusercontent.com on
// 2026-12-24. Its notice is kept in third_party/LICENSES.md, "Routines that follow a source".
// engine-credit: pcg-c
inline u32 pcg_hash(u32 v) {
  const u32 state = v * 747796405u + 2891336453u;
  const u32 word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
  return (word >> 22u) ^ word;
}

inline u32 rng_seed(u32 pixel_x, u32 pixel_y, u32 sample_index, u32 seed) {
  const u32 mixed = pcg_hash(pixel_x * 73856093u ^ pixel_y * 19349663u ^ seed * 83492791u);
  return pcg_hash(mixed + sample_index * 2654435761u);
}

// The same permutation over a carried state (pcg-c, as `pcg_hash` above).
// engine-credit: pcg-c
inline double rng_next(u32& state) {
  state = state * 747796405u + 2891336453u;
  u32 word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
  word = (word >> 22u) ^ word;
  return static_cast<double>(word) * (1.0 / 4294967296.0);
}

// Duff et al. 2017, branchless.
inline void onb_from_normal(Dvec3 n, Dvec3& tangent, Dvec3& bitangent) {
  const double s = n.z >= 0.0 ? 1.0 : -1.0;
  const double a = -1.0 / (s + n.z);
  const double b = n.x * n.y * a;
  tangent = Dvec3{1.0 + s * n.x * n.x * a, s * b, -s * n.x};
  bitangent = Dvec3{b, s + n.y * n.y * a, -n.y};
}

inline Dvec3 to_local(Dvec3 v, Dvec3 tangent, Dvec3 bitangent, Dvec3 normal) {
  return Dvec3{dot(v, tangent), dot(v, bitangent), dot(v, normal)};
}

inline Dvec3 to_world(Dvec3 v, Dvec3 tangent, Dvec3 bitangent, Dvec3 normal) {
  return tangent * v.x + bitangent * v.y + normal * v.z;
}

inline double luminance(Dvec3 c) { return 0.2126 * c.x + 0.7152 * c.y + 0.0722 * c.z; }

inline Dvec3 sample_cosine_hemisphere(double u1, double u2) {
  const double r = std::sqrt(u1);
  const double phi = 2.0 * k_pi * u2;
  return Dvec3{r * std::cos(phi), r * std::sin(phi), std::sqrt(u1 < 1.0 ? 1.0 - u1 : 0.0)};
}

inline double cosine_hemisphere_pdf(double n_dot_l) {
  return (n_dot_l > 0.0 ? n_dot_l : 0.0) / k_pi;
}

// Smith's one-directional masking term; the visible-normal density is written in it.
inline double ggx_g1(double n_dot_v, double alpha) {
  const double a2 = alpha * alpha;
  const double denom = n_dot_v + std::sqrt(a2 + (1.0 - a2) * n_dot_v * n_dot_v);
  return 2.0 * n_dot_v / (denom < 1e-9 ? 1e-9 : denom);
}

// Draws one micronormal of a GGX surface as the view meets it: with density
// ggx_g1(v.z) * max(0, dot(v, m)) * d_ggx(m.z) / v.z per steradian. `v` is the unit view in the
// surface's local frame, pointing away from the surface and above it, `alpha` the GGX width, `u1`
// and `u2` two uniform numbers. The result is of unit length and never below the surface. The same
// construction as the shader's function of this name, in double precision.
//
// Method: Eric Heitz, "Sampling the GGX Distribution of Visible Normals", Journal of Computer
// Graphics Techniques 7(4), 1-13, 2018. A surface of any width is a unit dome stretched sideways,
// and the normals the view meets are the points spread evenly over that dome's outline as the view
// sees it.
//
// Construction: one width means nothing depends on the compass direction of the view, so the dome
// is worked in the upright plane that holds the view and the normal, where the view is a sine and a
// cosine, and the result is turned to the view's heading at the end.
inline Dvec3 sample_ggx_vndf(Dvec3 v, double alpha, double u1, double u2) {
  // The view's horizontal run and its heading. A run under 1e-15 counts as none, as in the shader,
  // and then any heading serves.
  const double run_squared = v.x * v.x + v.y * v.y;
  double run = 0.0;
  double heading_x = 1.0;
  double heading_y = 0.0;
  if (run_squared > 1.0e-30) {
    run = std::sqrt(run_squared);
    heading_x = v.x / run;
    heading_y = v.y / run;
  }

  // The view that sees the unit dome as `v` sees the stretched one: its tilt from the normal.
  const double reach = alpha * run;
  const double view_length = std::sqrt(reach * reach + v.z * v.z);
  const double tilt_sin = reach / view_length;
  const double tilt_cos = v.z / view_length;

  // An even point of the unit disk, x level and y climbing towards the normal. Each upright chord
  // is then shrunk towards its upper end by the one factor that lays its lower end on the dome's
  // rim; `drop` is the depth below the upper end after that.
  const double radius = std::sqrt(u1);
  const double angle = 2.0 * k_pi * u2;
  const double x = radius * std::cos(angle);
  const double half_chord = std::sqrt(clamp01(1.0 - x * x));
  const double drop = (0.5 + 0.5 * tilt_cos) * (half_chord - radius * std::sin(angle));
  const double y = half_chord - drop;

  // The dome's height towards the view over that point: half_chord^2 - y^2, written as a product.
  const double toward_view = std::sqrt(clamp01(drop * (2.0 * half_chord - drop)));

  // The dome point along the heading and along the normal. On the rim `up` is zero, and rounding
  // may take it to either side.
  const double ahead = toward_view * tilt_sin - y * tilt_cos;
  const double up = clamp01(toward_view * tilt_cos + y * tilt_sin);

  // Back to the surface's own width, and to the view's heading.
  return normalize(Dvec3{alpha * (ahead * heading_x - x * heading_y),
                         alpha * (ahead * heading_y + x * heading_x), up});
}

inline double ggx_vndf_pdf(Dvec3 v, Dvec3 l, double alpha) {
  if (v.z <= 0.0 || l.z <= 0.0) return 0.0;
  const Dvec3 h = normalize(v + l);
  if (dot(v, h) <= 0.0) return 0.0;
  const double denom = 4.0 * v.z;
  return ggx_g1(v.z, alpha) * d_ggx(h.z, alpha) / (denom < 1e-9 ? 1e-9 : denom);
}

inline double specular_probability(Dvec3 albedo, double metallic, double n_dot_v, Dvec3 fresnel) {
  (void)n_dot_v;
  const double specular = luminance(fresnel);
  const double diffuse = (1.0 - metallic) * luminance(albedo) * (1.0 - specular);
  const double total = specular + diffuse;
  if (total <= 1e-6) return 0.5;
  const double p = specular / total;
  return p < 0.05 ? 0.05 : (p > 0.95 ? 0.95 : p);
}

inline double bsdf_pdf(Dvec3 v, Dvec3 l, double alpha, double p_specular) {
  return p_specular * ggx_vndf_pdf(v, l, alpha) + (1.0 - p_specular) * cosine_hemisphere_pdf(l.z);
}

// sampling.slang's `ggx_vndf_pdf_below`: the VNDF reflection's density for a direction under the
// surface, which foliage keeps (R164-3) and a coat's draw keeps too (R469).
inline double ggx_vndf_pdf_below(Dvec3 v, Dvec3 l, double alpha) {
  if (v.z <= 0.0 || l.z >= 0.0) return 0.0;
  const Dvec3 h = normalize(v + l);
  if (dot(v, h) <= 0.0 || h.z <= 0.0) return 0.0;
  const double denom = 4.0 * v.z;
  return ggx_g1(v.z, alpha) * d_ggx(h.z, alpha) / (denom < 1e-9 ? 1e-9 : denom);
}

inline double mis_power_heuristic(double pdf_a, double pdf_b) {
  const double a = pdf_a * pdf_a;
  const double b = pdf_b * pdf_b;
  const double total = a + b;
  return total > 0.0 ? a / total : 0.0;
}

// One sample of the two-lobe mixture the path tracer draws from: the direction in the local
// frame, the BSDF times the cosine, and the mixture density. Returns false where the sample is
// below the surface, which is what the shader treats as the end of the path.
struct BsdfSample {
  Dvec3 direction;  // local frame, z up
  Dvec3 weight;     // f * cos / pdf: what the path's throughput is multiplied by
  double pdf = 0.0;
};

inline bool sample_bsdf(const Surface& s, Dvec3 v_local, double u_lobe, double u1, double u2,
                        BsdfSample& out) {
  const double n_dot_v = v_local.z;
  if (n_dot_v <= 0.0) return false;
  const double alpha = alpha_of(s.roughness);
  const Dvec3 fresnel = fresnel_of(s, n_dot_v);
  const double p_specular = specular_probability(s.albedo, s.metallic, n_dot_v, fresnel);
  Dvec3 l_local;
  if (u_lobe < p_specular) {
    const Dvec3 h = sample_ggx_vndf(v_local, alpha, u1, u2);
    l_local = h * (2.0 * dot(v_local, h)) - v_local;  // reflect(-v, h)
  } else {
    l_local = sample_cosine_hemisphere(u1, u2);
  }
  if (l_local.z <= 0.0) return false;
  out.pdf = bsdf_pdf(v_local, l_local, alpha, p_specular);
  if (!(out.pdf > 0.0)) return false;
  out.direction = l_local;
  // The BSDF is evaluated in world terms, but the surface here is its own local frame: the
  // normal is z and the view is `v_local`, so eval() can be called with the local vectors.
  Surface local = s;
  local.normal = Dvec3{0.0, 0.0, 1.0};
  local.view = v_local;
  out.weight = eval(local, l_local) * (l_local.z / out.pdf);
  return true;
}

// sampling.slang's `coat_probability`: how often the coat's lobe is drawn, its share of the view
// against what the surface under it has left to return.
inline double coat_probability(double share, Dvec3 albedo, double metallic, Dvec3 fresnel) {
  const double specular = luminance(fresnel);
  const double under = specular + (1.0 - metallic) * luminance(albedo) * (1.0 - specular);
  const double total = share + (1.0 - share) * under;
  if (total <= 1e-6) return 0.5;
  const double p = share / total;
  return p < 0.05 ? 0.05 : (p > 0.95 ? 0.95 : p);
}

// path_trace.slang's draw on a coated surface (R469): the coat's visible normals about the coat's
// own normal with `coat_probability`, the two-lobe mixture above otherwise, and every direction
// weighed by the whole mixture's density. The local frame is the surface's shading normal's, z up,
// and `coat_local` the coat's normal in it. `u` is four uniforms: the coat's choice, the lobe's and
// the direction's two. Returns false where the shader ends the path.
inline bool sample_coated_bsdf(const Surface& s, Dvec3 v_local, Dvec3 coat_local, const double u[4],
                               BsdfSample& out) {
  if (v_local.z <= 0.0) return false;
  const double alpha = alpha_of(s.roughness);
  const double coat_alpha = alpha_of(s.coat_roughness);
  const Dvec3 fresnel = fresnel_of(s, v_local.z);
  const double p_specular = specular_probability(s.albedo * s.diffuse_keep, s.metallic, v_local.z,
                                                 fresnel);
  Dvec3 tangent;
  Dvec3 bitangent;
  onb_from_normal(coat_local, tangent, bitangent);
  const Dvec3 v_coat = to_local(v_local, tangent, bitangent, coat_local);
  Surface local = s;
  local.normal = Dvec3{0.0, 0.0, 1.0};
  local.view = v_local;
  local.coat_normal = coat_local;
  const double p_coat = v_coat.z > 0.0 ? coat_probability(coat_share(local),
                                                          s.albedo * s.diffuse_keep, s.metallic,
                                                          fresnel)
                                       : 0.0;
  Dvec3 l_local;
  if (u[0] < p_coat) {
    const Dvec3 h = sample_ggx_vndf(v_coat, coat_alpha, u[2], u[3]);
    l_local = to_world(h * (2.0 * dot(v_coat, h)) - v_coat, tangent, bitangent, coat_local);
  } else if (u[1] < p_specular) {
    const Dvec3 h = sample_ggx_vndf(v_local, alpha, u[2], u[3]);
    l_local = h * (2.0 * dot(v_local, h)) - v_local;
  } else {
    l_local = sample_cosine_hemisphere(u[2], u[3]);
  }
  if (l_local.z <= 0.0) return false;
  // The coat's draw may go under the coat's own plane and still be over the surface's, where the two
  // normals lean apart: kept, so its density is counted there too.
  const Dvec3 l_coat = to_local(l_local, tangent, bitangent, coat_local);
  out.pdf = p_coat * (ggx_vndf_pdf(v_coat, l_coat, coat_alpha) +
                      ggx_vndf_pdf_below(v_coat, l_coat, coat_alpha)) +
            (1.0 - p_coat) * bsdf_pdf(v_local, l_local, alpha, p_specular);
  if (!(out.pdf > 0.0)) return false;
  out.direction = l_local;
  out.weight = direct(local, l_local, splat(1.0)) * (1.0 / out.pdf);
  return true;
}

// path_trace.slang's foliage draw: half the time the cosine lobe about the sheet's back, half the
// time the front's two-lobe mixture, and every direction weighed by the whole mixture's density —
// below the sheet the back lobe's cosine **and** the GGX reflection of a grazing view (R164-3,
// review B5). `u` is four uniforms. Returns false where the shader ends the path.
inline bool sample_foliage_bsdf(const Surface& s, Dvec3 v_local, const double u[4],
                                BsdfSample& out) {
  const double n_dot_v = v_local.z;
  if (n_dot_v <= 0.0) return false;
  const double alpha = alpha_of(s.roughness);
  const Dvec3 fresnel = fresnel_of(s, n_dot_v);
  const double p_specular = specular_probability(s.albedo, s.metallic, n_dot_v, fresnel);
  Dvec3 l_local;
  if (u[0] < 0.5) {
    l_local = sample_cosine_hemisphere(u[2], u[3]);
    l_local.z = -l_local.z;
  } else if (u[1] < p_specular) {
    const Dvec3 h = sample_ggx_vndf(v_local, alpha, u[2], u[3]);
    l_local = h * (2.0 * dot(v_local, h)) - v_local;
  } else {
    l_local = sample_cosine_hemisphere(u[2], u[3]);
  }
  if (l_local.z == 0.0) return false;
  out.pdf = l_local.z > 0.0 ? 0.5 * bsdf_pdf(v_local, l_local, alpha, p_specular)
                            : 0.5 * (-l_local.z / k_pi) +
                                  0.5 * p_specular * ggx_vndf_pdf_below(v_local, l_local, alpha);
  if (!(out.pdf > 0.0)) return false;
  out.direction = l_local;
  Surface local = s;
  local.normal = Dvec3{0.0, 0.0, 1.0};
  local.view = v_local;
  out.weight = foliage_eval_cos(local, l_local) * (1.0 / out.pdf);
  return true;
}

// The direction from `eye` through the point (sx, sy) of a `width` x `height` picture — in
// pixels, a pixel's centre at +0.5 — under `look_at(eye, target, up)` and a vertical field of
// view `fov_y`; not normalized. Where every reference below starts asking what a pixel sees.
inline Dvec3 pixel_direction(Dvec3 eye, Dvec3 target, Dvec3 up, double fov_y, double aspect,
                             u32 width, u32 height, double sx, double sy) {
  const double t = 1.0 / std::tan(fov_y * 0.5);
  const Dvec3 f = normalize(target - eye);
  const Dvec3 right = normalize(cross(f, up));
  const Dvec3 camera_up = cross(right, f);
  const double ndc_x = 2.0 * sx / static_cast<double>(width) - 1.0;
  const double ndc_y = 1.0 - 2.0 * sy / static_cast<double>(height);
  return f + right * (ndc_x * aspect / t) + camera_up * (ndc_y / t);
}

// The world point the resolve reconstructs at the center of pixel (px, py) on a horizontal plane:
// the camera ray through that pixel, intersected with the plane. That is what the resolve itself
// computes for a pixel of any triangle (`screen_barycentrics` in material.slang: the pixel's ray
// against the triangle's plane), so the reference shades the point the GPU shaded.
inline Dvec3 pixel_on_plane(Dvec3 eye, Dvec3 target, Dvec3 up, double fov_y, double aspect,
                            u32 width, u32 height, u32 px, u32 py, double plane_y) {
  const Dvec3 dir = pixel_direction(eye, target, up, fov_y, aspect, width, height,
                                    static_cast<double>(px) + 0.5, static_cast<double>(py) + 0.5);
  return eye + dir * ((plane_y - eye.y) / dir.y);
}

// Where the resolve shades a pixel of a triangle (gfx.md, "Where a pixel meets its triangle"):
// the ray from `eye` along `direction` against the triangle's plane, as barycentrics of
// `corner[0..2]`. `ray` is the hit's own, which is outside the triangle for a centre the
// rasterizer's sub-pixel snap drew from across an edge; `b` is the resolve's rule for that — a
// negative barycentric is zeroed and the rest renormalized, which puts the point on the crossed
// edge — and `position` is the point at `b`. The ray must meet the plane.
struct TriangleHit {
  Dvec3 ray;
  Dvec3 b;
  Dvec3 position;
  bool clamped = false;
};

inline TriangleHit pixel_on_triangle(Dvec3 eye, Dvec3 direction, const Dvec3 corner[3]) {
  const Dvec3 normal = cross(corner[1] - corner[0], corner[2] - corner[0]);
  const Dvec3 p = eye + direction * (dot(corner[0] - eye, normal) / dot(direction, normal));
  const double area = dot(normal, normal);
  TriangleHit hit;
  hit.ray.x = dot(cross(corner[1] - p, corner[2] - p), normal) / area;
  hit.ray.y = dot(cross(corner[2] - p, corner[0] - p), normal) / area;
  hit.ray.z = 1.0 - hit.ray.x - hit.ray.y;
  hit.clamped = hit.ray.x < 0.0 || hit.ray.y < 0.0 || hit.ray.z < 0.0;
  hit.b = Dvec3{hit.ray.x < 0.0 ? 0.0 : hit.ray.x, hit.ray.y < 0.0 ? 0.0 : hit.ray.y,
                hit.ray.z < 0.0 ? 0.0 : hit.ray.z};
  hit.b = hit.b * (1.0 / (hit.b.x + hit.b.y + hit.b.z));
  hit.position = corner[0] * hit.b.x + corner[1] * hit.b.y + corner[2] * hit.b.z;
  return hit;
}

// The ray's barycentrics' change per pixel at the point (sx, sy) of the picture, by central
// differences a hundredth of a pixel wide: what the resolve's derivatives are, and through the
// corners or the UVs the footprint and the UV's derivatives.
inline void pixel_barycentric_gradients(Dvec3 eye, Dvec3 target, Dvec3 up, double fov_y,
                                        double aspect, u32 width, u32 height, double sx, double sy,
                                        const Dvec3 corner[3], Dvec3& db_dx, Dvec3& db_dy) {
  constexpr double h = 0.005;
  const auto at = [&](double x, double y) {
    return pixel_on_triangle(
               eye, pixel_direction(eye, target, up, fov_y, aspect, width, height, x, y), corner)
        .ray;
  };
  db_dx = (at(sx + h, sy) - at(sx - h, sy)) * (1.0 / (2.0 * h));
  db_dy = (at(sx, sy + h) - at(sx, sy - h)) * (1.0 / (2.0 * h));
}

}  // namespace engine::brdf_ref

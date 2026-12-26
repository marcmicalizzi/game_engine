// The sward card's law in double precision (G305; docs/experiments/grass-sward.md, "The card's law
// (G305)"): the mean of brdf_reference.h's BSDF over the leaves a card stands for, summed leaf by
// leaf over their azimuths rather than taken from the closed form shaders/sward_card.slang and
// gfx::sward_card_cosines carry, so the two are a check on each other and not one formula twice.
#pragma once

#include "brdf_reference.h"

#include <cmath>

namespace engine::gfx::sward_card_reference {

using brdf_ref::Dvec3;

// The leaves' azimuths in a mean: a midpoint rule over a period, whose only breaks are where a leaf
// turns a face to the eye or the light, so its error falls as the square of the count.
inline constexpr int k_azimuths = 1440;
// The six the shader takes its specular lobe at.
inline constexpr int k_lobe_azimuths = 6;

// Two unit directions across `up`: the eye's side, or any where the eye is on the axis.
inline void across(Dvec3 up, Dvec3 view, Dvec3& toward, Dvec3& aside) {
  using namespace brdf_ref;
  const Dvec3 level = view - up * dot(up, view);
  if (dot(level, level) > 1e-8) {
    toward = normalize(level);
  } else {
    const Dvec3 other = std::fabs(up.x) < 0.9 ? Dvec3{1.0, 0.0, 0.0} : Dvec3{0.0, 0.0, 1.0};
    toward = normalize(cross(up, other));
  }
  aside = cross(up, toward);
}

// The means over the leaves of one inclination, `normal_up` their normals' part along `up`: what of
// the light's cosine falls on the face the eye sees, what on the other, the normal the eye sees,
// and the leaves' own area toward the eye (over a whole turn).
struct Means {
  double reflected = 0.0, through = 0.0, area = 0.0;
  Dvec3 normal;
};
inline Means means(Dvec3 up, Dvec3 view, Dvec3 light, double normal_up, int azimuths = k_azimuths) {
  using namespace brdf_ref;
  Dvec3 toward, aside;
  across(up, view, toward, aside);
  const double normal_across = std::sqrt(1.0 - normal_up * normal_up);
  const double step = 2.0 * brdf_ref::k_pi / azimuths;  // not engine::k_pi, an f32
  Means out;
  for (int i = 0; i < azimuths; ++i) {
    const double a = (i + 0.5) * step;
    Dvec3 n = up * normal_up + (toward * std::cos(a) + aside * std::sin(a)) * normal_across;
    double n_dot_v = dot(n, view);
    if (n_dot_v < 0.0) {
      n = -n;
      n_dot_v = -n_dot_v;
    }
    const double n_dot_l = dot(n, light);
    out.area += n_dot_v * step;
    out.normal = out.normal + n * (n_dot_v * step);
    (n_dot_l > 0.0 ? out.reflected : out.through) += n_dot_v * std::fabs(n_dot_l) * step;
  }
  out.reflected /= out.area;
  out.through /= out.area;
  out.normal = out.normal * (1.0 / out.area);
  return out;
}

// The light a canopy's leaves of one inclination send the eye, its two sums apart (the light, and
// the area it is over) so that a distribution of inclinations adds them: `eval` times the cosine on
// the face the eye sees and the Lambertian transmission on the other, each leaf its own shading
// normal. `first` is the first leaf's azimuth in steps: 0 puts the six where the shader's are.
struct Sums {
  Dvec3 light;
  double area = 0.0;
};
inline Sums leaves(brdf_ref::Surface s, Dvec3 up, Dvec3 light, double normal_up, int azimuths,
                   double first, bool diffuse, bool specular) {
  using namespace brdf_ref;
  Dvec3 toward, aside;
  across(up, s.view, toward, aside);
  const double normal_across = std::sqrt(1.0 - normal_up * normal_up);
  const Dvec3 share = foliage_share(s.albedo, s.transmit);
  const Dvec3 back =
      (splat(1.0) - diffuse_f0(s)) * s.albedo * share * ((1.0 - s.metallic) / brdf_ref::k_pi);
  Surface dark = s;  // the lobe alone: a dielectric's F0 does not read the albedo
  dark.albedo = Dvec3{};
  Sums out;
  for (int i = 0; i < azimuths; ++i) {
    const double a = (i + first) * 2.0 * brdf_ref::k_pi / azimuths;
    Dvec3 n = up * normal_up + (toward * std::cos(a) + aside * std::sin(a)) * normal_across;
    double n_dot_v = dot(n, s.view);
    if (n_dot_v < 0.0) {
      n = -n;
      n_dot_v = -n_dot_v;
    }
    out.area += n_dot_v;
    s.normal = n;
    dark.normal = n;
    const double n_dot_l = dot(n, light);
    if (n_dot_l > 0.0) {
      const Dvec3 lobe = eval(dark, light);
      Dvec3 sent = specular ? lobe : Dvec3{};
      if (diffuse) sent = sent + eval(s, light) - lobe;
      out.light = out.light + sent * (n_dot_v * n_dot_l);
    } else if (diffuse) {
      out.light = out.light + back * (n_dot_v * -n_dot_l);
    }
  }
  const double each = 1.0 / azimuths;  // so a count is not a weight
  out.light = out.light * each;
  out.area *= each;
  return out;
}

// What `sward_card_direct` returns for a radiance of one, of a **dielectric**: the diffuse means
// summed out, the lobe at the shader's six.
inline Dvec3 card_direct(const brdf_ref::Surface& s, Dvec3 up, Dvec3 light, double normal_up) {
  const Sums diffuse = leaves(s, up, light, normal_up, k_azimuths, 0.5, true, false);
  const Sums lobe = leaves(s, up, light, normal_up, k_lobe_azimuths, 0.0, false, true);
  return diffuse.light * (1.0 / diffuse.area) + lobe.light * (1.0 / lobe.area);
}

// The near form's: blades of the whole spread of inclinations the canopy law stands for, whose
// normals are spread as an ellipsoid of revolution's surface is (axes in the ratio `chi`). The
// density over the inclination t is sin t / (cos^2 t + chi^2 sin^2 t)^2, worked here from that
// ellipsoid's area by the direction of its normal and unnormalized, the areas dividing it out; its
// projection straight up is 0.2925 at chi 0.5 where the canopy law's fit gives 0.2921. That fit's
// constants are Campbell's (1986, 1990, not opened) as Liu and others 2021 print them.
inline Dvec3 near_form_direct(const brdf_ref::Surface& s, Dvec3 up, Dvec3 light, double chi) {
  constexpr int k_inclinations = 60;
  Sums sum;
  for (int i = 0; i < k_inclinations; ++i) {
    const double t = (i + 0.5) / k_inclinations * 0.5 * brdf_ref::k_pi;
    const double c = std::cos(t), a = std::sin(t);
    const double form = c * c + chi * chi * a * a;
    const Sums one = leaves(s, up, light, c, 180, 0.5, true, true);
    sum.light = sum.light + one.light * (a / (form * form));
    sum.area += one.area * a / (form * form);
  }
  return sum.light * (1.0 / sum.area);
}

}  // namespace engine::gfx::sward_card_reference

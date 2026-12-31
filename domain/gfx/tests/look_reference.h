#pragma once

// The look's curve in double (gfx/look.h, look.slang; R472), the way display_reference.h pins the
// encode: written from docs/experiments/display-transform-grounding.md's formulas and not from the
// shader's lines, with the true cube root, and with the way to white taken in Oklab itself (its
// `a` and `b` scaled by what is kept, its `L` held) where the shader steps the cone roots. The two
// are the same map; look_tests.cpp says by how much they agree.

#include <cmath>

namespace engine::gfx::reference {

struct Oklab {
  double lightness = 0.0;
  double a = 0.0;
  double b = 0.0;
};

// Linear Rec. 709 to Oklab and back: Ottosson 2020, "A perceptual color space for image
// processing", the coefficients of 2021-01-25, which its page puts in the public domain.
inline Oklab rec709_to_oklab(const double rgb[3]) {
  const double l =
      std::cbrt(0.4122214708 * rgb[0] + 0.5363325363 * rgb[1] + 0.0514459929 * rgb[2]);
  const double m =
      std::cbrt(0.2119034982 * rgb[0] + 0.6806995451 * rgb[1] + 0.1073969566 * rgb[2]);
  const double s =
      std::cbrt(0.0883024619 * rgb[0] + 0.2817188376 * rgb[1] + 0.6299787005 * rgb[2]);
  return Oklab{0.2104542553 * l + 0.7936177850 * m - 0.0040720468 * s,
               1.9779984951 * l - 2.4285922050 * m + 0.4505937099 * s,
               0.0259040371 * l + 0.7827717662 * m - 0.8086757660 * s};
}

inline void oklab_to_rec709(const Oklab& lab, double rgb[3]) {
  const double l = lab.lightness + 0.3963377774 * lab.a + 0.2158037573 * lab.b;
  const double m = lab.lightness - 0.1055613458 * lab.a - 0.0638541728 * lab.b;
  const double s = lab.lightness - 0.0894841775 * lab.a - 1.2914855480 * lab.b;
  const double l3 = l * l * l;
  const double m3 = m * m * m;
  const double s3 = s * s * s;
  rgb[0] = 4.0767416621 * l3 - 3.3077115913 * m3 + 0.2309699292 * s3;
  rgb[1] = -1.2684380046 * l3 + 2.6097574011 * m3 - 0.3413193965 * s3;
  rgb[2] = -0.0041960863 * l3 - 0.7034186147 * m3 + 1.7076147010 * s3;
}

inline double chroma(const Oklab& c) { return std::sqrt(c.a * c.a + c.b * c.b); }

// The angle from `from`'s hue to `to`'s, degrees in (-180, 180]; both must have chroma.
inline double hue_turn(const Oklab& from, const Oklab& to) {
  const double k_degrees = 180.0 / 3.14159265358979323846;
  double turn = (std::atan2(to.b, to.a) - std::atan2(from.b, from.a)) * k_degrees;
  if (turn > 180.0) turn -= 360.0;
  if (turn <= -180.0) turn += 360.0;
  return turn;
}

struct Look {
  double toe = 0.5;
  double contrast = 1.2;
  double shoulder = 0.6;
  double fade = 1.0;
};

// The light asked for a colour whose largest channel is `p`: y = m p (p + a) / (p + b).
inline double look_asked(double p, const Look& n) {
  if (p <= 0.0) return 0.0;
  const double d = n.contrast - 1.0;
  const double below = 1.0 - d / (1.0 - n.toe);
  const double over = below + d;
  const double a = 0.18 * (1.0 / over - 1.0);
  const double b = 0.18 * (1.0 / below - 1.0);
  return (over / below) * p * (p + a) / (p + b);
}

// The light shown: itself to the shoulder, and above it k + q d / (q + d), q = ceiling - k.
//
// **Three things in this and `look_tone` are the Khronos PBR Neutral Tone Mapper's**: the curve on
// the largest channel, the shoulder and the share of white, the last two its own forms,
// re-parameterised. From the formulas of its read-me
// (https://github.com/KhronosGroup/ToneMapping/blob/main/PBR_Neutral/README.md), Copyright 2024 The
// Khronos Group Inc., licensed CC BY 4.0 (https://creativecommons.org/licenses/by/4.0/). Changed as
// look.slang says. No code of it is copied.
inline double look_shown(double asked, double ceiling, const Look& n) {
  if (asked <= n.shoulder) return asked;
  const double room = ceiling - n.shoulder;
  const double above = asked - n.shoulder;
  return n.shoulder + room * above / (room + above);
}

inline void look_tone(const double exposed[3], double ceiling, const Look& n, double out[3]) {
  // The neutral tone mapper's largest channel (`look_shown`'s comment has the credit).
  const double p = std::fmax(exposed[0], std::fmax(exposed[1], exposed[2]));
  if (p <= 0.0) {
    out[0] = out[1] = out[2] = 0.0;
    return;
  }
  const double asked = look_asked(p, n);
  const double shown = look_shown(asked, ceiling, n);
  const double kept = shown / (shown + n.fade * (asked - shown));
  const double c[3] = {exposed[0] / p, exposed[1] / p, exposed[2] / p};
  Oklab lab = rec709_to_oklab(c);
  lab.a *= kept;
  lab.b *= kept;
  double rgb[3];
  oklab_to_rec709(lab, rgb);
  for (double& v : rgb)
    v = std::fmax(v, 0.0);
  const double largest = std::fmax(rgb[0], std::fmax(rgb[1], rgb[2]));
  for (int i = 0; i < 3; ++i)
    out[i] = rgb[i] * shown / largest;
}

}  // namespace engine::gfx::reference

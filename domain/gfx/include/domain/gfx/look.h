#pragma once

// **The look's curve on the CPU** (roadmap R472; shaders/look.slang; docs/subsystems/renderer.md,
// "The look"; docs/experiments/display-transform-grounding.md): the numbers a scene names, the terms
// the encode reads, and `look_tone`, the shader's function operation for operation in float. The
// double reference with the true cube root is `domain/gfx/tests/look_reference.h`.
//
// A look replaces `display_tone`, the per-channel shoulder, and nothing else of the encode: the
// exposure and the white balance come before it, the interface, the transfer curve, the dither and
// the one quantization (ADR-0052) after.

#include <core/base/types.h>

#include <algorithm>

namespace engine::gfx {

// Mid grey, the point the toe and the contrast turn about: what the exposure maps the scene's
// average to (display.h), and what both leave where it was.
inline constexpr f32 k_look_grey = 0.18f;

// **What a scene names** (`engine.scene.Look`). The defaults are the grounding page's: the contrast
// from Report ITU-R BT.2390-8, the shoulder the sky's own (`k_sky_shoulder`), the toe and the fade
// chosen there.
struct LookNumbers {
  // The slope at black: the share of a deep shadow's light that is shown, [0, 1). 1 would be no toe.
  f32 toe = 0.5f;
  // The slope at mid grey in log light against log light, at least 1. 1 is no contrast and no toe.
  f32 contrast = 1.2f;
  // Where the shoulder starts, in units of the display's white, [0.18, 0.95].
  f32 shoulder = 0.6f;
  // How much of the light the shoulder holds back becomes white, [0, 1]: 0 holds the chromaticity.
  f32 fade = 1.0f;
  bool operator==(const LookNumbers&) const = default;
};

// What the encode reads, five floats: look.slang's `LookTerms`, member for member.
struct LookTerms {
  f32 gain = 1.0f;
  f32 toe_in = 0.0f;
  f32 toe_out = 0.0f;
  f32 shoulder = 0.6f;
  f32 fade = 1.0f;
};

inline constexpr f32 k_look_shoulder_min = k_look_grey;
inline constexpr f32 k_look_shoulder_max = 0.95f;  // below the SDR ceiling, so the shoulder has room
// The most a contrast may take of the room its toe leaves: the two are one rational, and at 1 its
// denominator's offset is infinite.
inline constexpr f32 k_look_contrast_room = 0.9f;

// Null where the four can be drawn, and otherwise the sentence that says which cannot (what follows
// a file's name and `sky.look`). Written so that a NaN is refused.
inline const char* look_refusal(const LookNumbers& n) noexcept {
  if (!(n.toe >= 0.0f && n.toe < 1.0f)) return "toe must be within [0, 1)";
  if (!(n.contrast >= 1.0f)) return "contrast must be at least 1";
  if (!(n.contrast - 1.0f <= k_look_contrast_room * (1.0f - n.toe)))
    return "contrast must be at most 1 + 0.9 * (1 - toe): the toe and the contrast are one curve";
  if (!(n.shoulder >= k_look_shoulder_min && n.shoulder <= k_look_shoulder_max))
    return "shoulder must be within [0.18, 0.95]";
  if (!(n.fade >= 0.0f && n.fade <= 1.0f)) return "fade must be within [0, 1]";
  return nullptr;
}

// The rational `m p (p + a) / (p + b)` that passes through mid grey, has the slope `contrast` there
// in log-log and the slope `toe` at black. With d = contrast - 1, B = 1 - d / (1 - toe) and
// A = B + d: a = g (1/A - 1), b = g (1/B - 1), m = A / B. Contrast 1 gives a = b = 0 and m = 1, the
// identity, whatever the toe. Numbers `look_refusal` refuses are the caller's to have refused.
inline LookTerms look_terms(const LookNumbers& n) noexcept {
  const f64 d = static_cast<f64>(n.contrast) - 1.0;
  const f64 below = 1.0 - d / (1.0 - static_cast<f64>(n.toe));
  const f64 over = below + d;
  const f64 grey = static_cast<f64>(k_look_grey);
  LookTerms t;
  t.gain = static_cast<f32>(over / below);
  // A toe of 0 makes the first offset 0, which rounding could leave a hair below: a light darker
  // than that hair would then be drawn below black.
  t.toe_in = static_cast<f32>(std::max(grey * (1.0 / over - 1.0), 0.0));
  t.toe_out = static_cast<f32>(std::max(grey * (1.0 / below - 1.0), 0.0));
  t.shoulder = n.shoulder;
  t.fade = n.fade;
  return t;
}

inline constexpr f32 k_look_tiny = 1e-20f;
inline constexpr f32 k_look_most = 1e6f;

// look.slang's `look_root`: the cube root on [0.05, 1], within 6e-6 of it, relative.
inline f32 look_root(f32 x) noexcept {
  const f32 n = 0.1277f + 1.3145f * x;
  const f32 d = 0.47f + x;
  const f32 n3 = n * n * n;
  const f32 xd3 = x * d * d * d;
  return n * (n3 + 2.0f * xd3) / (d * (2.0f * n3 + xd3));
}

// look.slang's toe, contrast and shoulder: the light asked of the display for a colour whose largest
// channel is `peak`, and the light shown.
//
// **Three things in this and `look_tone` are the Khronos PBR Neutral Tone Mapper's**: the curve on
// the largest channel, the shoulder and the share of white, the last two its own forms,
// re-parameterised. From the formulas of its read-me
// (https://github.com/KhronosGroup/ToneMapping/blob/main/PBR_Neutral/README.md), Copyright 2024 The
// Khronos Group Inc., licensed CC BY 4.0 (https://creativecommons.org/licenses/by/4.0/). Changed as
// look.slang says. No code of it is copied.
inline void look_curve(f32 peak, f32 ceiling, const LookTerms& t, f32& asked, f32& shown) noexcept {
  asked = t.gain * peak * ((peak + t.toe_in) / std::max(peak + t.toe_out, k_look_tiny));
  const f32 room = ceiling - t.shoulder;
  const f32 above = std::max(asked - t.shoulder, 0.0f);
  shown = std::min(std::min(asked, t.shoulder) + room * above / (room + above), ceiling);
}

// look.slang's `look_tone`: exposed linear Rec. 709 as the display shows it, in units of its white.
inline void look_tone(const f32 exposed[3], f32 ceiling, const LookTerms& t, f32 out[3]) noexcept {
  const f32 r = std::min(std::max(exposed[0], 0.0f), k_look_most);
  const f32 g = std::min(std::max(exposed[1], 0.0f), k_look_most);
  const f32 b = std::min(std::max(exposed[2], 0.0f), k_look_most);
  // The neutral tone mapper's largest channel (`look_curve`'s comment has the credit).
  const f32 peak = std::max(r, std::max(g, b));
  const f32 scale = std::max(peak, k_look_tiny);
  const f32 c[3] = {r / scale, g / scale, b / scale};

  f32 asked = 0.0f;
  f32 shown = 0.0f;
  look_curve(peak, ceiling, t, asked, shown);
  // The neutral tone mapper's share of white (`look_curve`'s comment has the credit).
  const f32 held = t.fade * (asked - shown);
  const f32 white = std::max(held / std::max(shown + held, k_look_tiny), 0.0f);

  // Oklab's matrices (Ottosson 2020, in the public domain as the author states), as look.slang
  // writes them.
  const f32 rg = c[0] - c[1];
  const f32 bg = c[2] - c[1];
  const f32 root[3] = {look_root(c[1] + 0.4122214708f * rg + 0.0514459929f * bg),
                       look_root(c[1] + 0.2119034982f * rg + 0.1073969566f * bg),
                       look_root(c[1] + 0.0883024619f * rg + 0.6299787005f * bg)};
  const f32 lightness =
      root[0] + 0.7936177850f * (root[1] - root[0]) - 0.0040720468f * (root[2] - root[0]);
  f32 moved[3];
  for (u32 i = 0; i < 3; ++i) {
    const f32 h = white * (lightness - root[i]);
    moved[i] = h * (3.0f * root[i] * root[i] + h * (3.0f * root[i] + h));
  }
  const f32 rgb[3] = {
      std::max(c[0] + (4.0767416621f * moved[0] - 3.3077115913f * moved[1] +
                       0.2309699292f * moved[2]),
               0.0f),
      std::max(c[1] + (-1.2684380046f * moved[0] + 2.6097574011f * moved[1] -
                       0.3413193965f * moved[2]),
               0.0f),
      std::max(c[2] + (-0.0041960863f * moved[0] - 0.7034186147f * moved[1] +
                       1.7076147010f * moved[2]),
               0.0f)};
  const f32 largest = std::max(rgb[0], std::max(rgb[1], rgb[2]));
  const f32 into = shown / std::max(largest, k_look_tiny);
  for (u32 i = 0; i < 3; ++i)
    out[i] = std::min(rgb[i] * into, ceiling);
}

}  // namespace engine::gfx

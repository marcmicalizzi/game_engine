#pragma once

// **The picture's output encode** (shaders/display.slang; docs/subsystems/gfx.md, "The output
// encode"; ADR-0052): where linear radiance, exposed and through the display's shoulder, becomes
// the colour target's code values. It happens once, in one function every writer of the picture
// calls — the resolve's shaded pixels and its sky, the reference path tracer's tonemap — and it is
// the display transfer curve (a 1/2.2 power) followed by a **dither**: triangular noise of one code
// step's amplitude added in the encoded domain before the store, so that a gradient slower than a
// code a pixel is drawn as a fine grain of the two codes around it instead of a band of one.
//
// The noise is a function of the pixel's place in its view and of nothing else — no frame index,
// no binding, not the view's offset in the target — so the same picture twice is the same bytes,
// and every equality the engine holds between rasterizers, between hosts, between layouts (a
// surround's centre view and a single view of that monitor) and between occlusion on and off holds
// unchanged: two pictures that agree before the encode agree after it. This header is the encode's
// CPU side: the code steps a target has, and the noise exactly as the shader computes it (integer
// arithmetic to a uniform, then one `sqrt` a device may round in its last bit), which the banding
// test and a 10-bit capture's reduction to 8 bits use.
//
// **The target's steps.** A UNORM target of b bits a channel holds 2^b - 1 steps, and one step is
// what the noise's amplitude is: 1/255 at 8 bits, 1/1023 at 10. A float target holds no steps and
// is never dithered; nor is an `_Srgb` target, whose store applies a curve of its own after the
// shader — the engine draws its picture into none (the swapchain chooser takes a UNORM format
// wherever a surface offers one), and dithering it rightly would mean scaling the noise through
// that curve's slope, so it gets no noise rather than a wrongly scaled one.

#include <core/base/types.h>
#include <domain/gfx/rhi.h>

#include <cmath>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>

namespace engine::gfx {

// Code steps a channel of a picture target has: 255 for 8-bit UNORM, 1023 for 10-bit, 0 for a
// float target, an `_Srgb` one, or anything that is not a colour target.
inline u32 display_steps(Format format) noexcept {
  switch (format) {
    case Format::R8G8B8A8Unorm:
    case Format::B8G8R8A8Unorm: return 255;
    case Format::A2R10G10B10Unorm:
    case Format::A2B10G10R10Unorm: return 1023;
    default: return 0;
  }
}

// Bits a colour channel of `format` holds: 8, 10, 16 or 32; 0 for a format that is no colour
// target. What a summary reports beside the format's name.
inline u32 display_bits(Format format) noexcept {
  switch (format) {
    case Format::R8G8B8A8Unorm:
    case Format::R8G8B8A8Srgb:
    case Format::B8G8R8A8Unorm:
    case Format::B8G8R8A8Srgb: return 8;
    case Format::A2R10G10B10Unorm:
    case Format::A2B10G10R10Unorm: return 10;
    case Format::R16G16B16A16Sfloat: return 16;
    case Format::R32G32B32A32Sfloat: return 32;
    default: return 0;
  }
}

// The format's name as a summary spells it ("A2B10G10R10Unorm"); "other" for one with no name here.
const char* format_name(Format format) noexcept;

// A surface's offers in one line, "B8G8R8A8Unorm srgb_nonlinear, A2B10G10R10Unorm hdr10_st2084,
// ...", a format or colour space with no name as its number: what a refusal names (E39).
std::string describe_surface_formats(std::span<const SurfaceFormat> formats);

// Interleaved gradient noise (Jimenez, "Next Generation Post Processing in Call of Duty: Advanced
// Warfare", SIGGRAPH 2014), `frac(52.9829189 * frac(0.06711056 x + 0.00583715 y))`: a uniform value
// in [0, 1) whose neighbours in any 3 x 3 window are spread over the whole range, so the noise has
// little energy at the low frequencies a viewer's eye averages over — measured, it leaves half the
// 8 x 8 residual white noise of the same strength does
// (docs/experiments/sky-banding-2026-10-04.md).
//
// **In fixed point, not float.** Each `frac` is a cliff: a value a last bit either side of an
// integer comes out near 0 or near 1, so the float form agrees with itself only where every step is
// rounded alike — and a GPU fuses and rounds as it likes (the first measurement found six pixels in
// 230,400 where the device's noise was the other end of the range from the CPU's). The same
// function as 32-bit fractions — the two gradients' constants times 2^32, the outer one times 2^16
// — is integer arithmetic, exact on every device, and the uniform is the top 24 bits of the result.
inline constexpr u32 k_display_ign_x = 288237660u;    // round(0.06711056 * 2^32)
inline constexpr u32 k_display_ign_y = 25070368u;     // round(0.00583715 * 2^32)
inline constexpr u64 k_display_ign_scale = 3472289u;  // round(52.9829189 * 2^16)
inline f32 display_ign(u32 x, u32 y) noexcept {
  const u32 inner = x * k_display_ign_x + y * k_display_ign_y;  // frac(...) * 2^32, mod 2^32
  const u32 outer = static_cast<u32>((static_cast<u64>(inner) * k_display_ign_scale) >> 16);
  return static_cast<f32>(outer >> 8) * (1.0f / 16777216.0f);
}

// The noise at pixel (x, y), in codes: the interleaved gradient noise through the inverse of the
// triangular distribution's cumulative function, which makes it triangular on [-1, 1) — the
// distribution whose rounding error has the same variance whatever the signal, so the grain does
// not come and go with the gradient — while keeping its spatial spread. display.slang's
// `display_dither`; its `sqrt` is the one step a device may round differently in the last bit.
inline f32 display_dither(u32 x, u32 y) noexcept {
  const f32 u = display_ign(x, y);
  return u < 0.5f ? std::sqrt(2.0f * u) - 1.0f : 1.0f - std::sqrt(2.0f * (1.0f - u));
}

// An encoded value in [0, 1] with the noise of pixel (x, y) at a target of `steps` code steps:
// what the shader hands the store, and the store rounds. The amplitude is one step, narrowed within
// one step of either end so that nothing is clipped — black stays black and white white, and the
// mean of every pixel stays its value. `steps` 0 is no dither. display.slang's
// `display_dithered`.
inline f32 display_dithered(f32 encoded, u32 x, u32 y, u32 steps) noexcept {
  if (steps == 0) return encoded;
  const f32 v = encoded < 0.0f ? 0.0f : (encoded > 1.0f ? 1.0f : encoded);
  const f32 s = static_cast<f32>(steps);
  f32 room = v * s;
  if ((1.0f - v) * s < room) room = (1.0f - v) * s;
  if (room > 1.0f) room = 1.0f;
  return v + display_dither(x, y) * room / s;
}

// **The engine's own quantizer** (display.slang's `display_stored`; renderer.md, "The output
// encode", "The code is the engine's, not the store's"). The code of a UNORM target of `steps`
// steps an encoded value rounds to — nearest, a half up — and the value the encode writes for it,
// the code's centre.
//
// **Why the shader rounds and not the store** (2026-11-18). Vulkan's conversion of a float to
// unsigned normalized fixed point returns "one of the two" integers nearest the scaled value, and
// rounding to nearest is only a "should" (the specification's "Conversion From Floating-Point to
// Normalized Fixed-Point"); only a whole number is pinned. The RTX 5090 cuts the value to b + 4
// fraction bits before it rounds, so a value up to a sixteenth of a code above an edge stores as
// the lower code — 3% of pixel-channels — and which pixels those are turns on the last bit of the
// driver's own `pow`: a driver update moved one pixel of a dawn across the cut and left a step of
// two codes where the float moved less than one (banding_tests.cpp). A value at a code's centre is
// half a code from either edge: a store that cuts it, or errs by anything under 7/16 of a code
// either way, returns this code, so the bytes are the engine's on every driver. (No float but 0 and
// 1 scales to a whole number exactly — the scale is odd — so the centre is as safe as a float
// gets.) `steps` 0 is the value as it came.
inline u32 display_code(f32 encoded, u32 steps) noexcept {
  const f32 v = encoded < 0.0f ? 0.0f : (encoded > 1.0f ? 1.0f : encoded);
  const f32 scaled = v * static_cast<f32>(steps);
  return static_cast<u32>(std::floor(scaled + 0.5f));
}
inline f32 display_stored(f32 encoded, u32 steps) noexcept {
  if (steps == 0) return encoded;
  return static_cast<f32>(display_code(encoded, steps)) / static_cast<f32>(steps);
}

// The two counts a picture's encode carries, in the one word it has for them
// (`ResolveParams::dither_steps`, the encode pass's `steps`; display.slang's `display_word_steps`
// and `display_word_codes`): the dither's steps in the low half, 0 for no noise, and the
// quantizer's codes in the high half, 0 for a store left to round. One word because the resolve's
// block had no pad left and the two were one number until the shader took the rounding; a caller
// that writes a bare `display_steps` there — `domain/gfx`'s own tests — gets the dither and the
// store's rounding, exactly as before.
inline constexpr u32 display_word(u32 dither_steps, u32 codes) noexcept {
  return (dither_steps & 0xFFFFu) | (codes << 16);
}
// That word for a picture drawn into `format`: its codes always, its dither when `dither`.
inline u32 display_target_word(bool dither, Format format) noexcept {
  const u32 steps = display_steps(format);
  return display_word(dither ? steps : 0u, steps);
}

// ---- HDR output (E39; docs/experiments/hdr-output-proposal.md, renderer.md "HDR output") ------
//
// **Built so the owner can measure, not decided.** Two HDR routes beside the SDR encode, chosen by
// the colour target the picture is drawn into: **HDR10** — linear Rec. 709 radiance to BT.2020
// primaries, in nits, through SMPTE ST 2084 (PQ), dithered by one 10-bit PQ code, into
// `A2B10G10R10Unorm` in the HDR10_ST2084 colour space — and **scRGB** — the same nits as linear
// Rec. 709 with 1.0 at 80 nits, into `R16G16B16A16Sfloat` in EXTENDED_SRGB_LINEAR, undithered.
// Which of them the engine keeps is the measurement's to say (no ADR until it has run). Both start
// from the same **display tone curve** (`display_tone`): the SDR picture's shoulder with its
// ceiling moved from the SDR white to the display's **peak**, in units of **paper white** — the
// luminance a diffuse white is shown at, where the SDR picture's white and (one day) the UI sit. So
// everything the SDR picture shows unrolled — below the sky's shoulder (0.6 of white), and for a
// scene with no sky everything below paper white — is shown at exactly the luminance the SDR
// picture shows it at paper white, and what the SDR picture rolls off into its last 40% is spread
// up to the peak instead. At a peak equal to paper white the curve is the SDR shoulder exactly.
// display.slang is the GPU side, `domain/gfx/tests/display_reference.h` the same in double.

// What the output encode writes: the SDR transfer (the 1/2.2 power) into a UNORM target, PQ,
// scRGB's linear light, or **`Linear`: the exposed radiance itself**, before any curve — no
// shoulder, no roll-off, no transfer, no dither — into a half-float target, which is how "the
// resolve's linear radiance" is captured (an EXR, roadmap R79): what every curve starts from, so a
// tone curve can be judged against the light it was given. Not a display's: no swapchain takes it.
// `ResolveParams::display_encoding`; the numbers are display.slang's.
enum class DisplayEncoding : u32 { Sdr = 0, Pq = 1, ScRgb = 2, Linear = 3 };

// "sdr", "hdr10", "scrgb", "linear": what a summary says.
inline const char* display_encoding_name(DisplayEncoding encoding) noexcept {
  switch (encoding) {
    case DisplayEncoding::Pq: return "hdr10";
    case DisplayEncoding::ScRgb: return "scrgb";
    case DisplayEncoding::Linear: return "linear";
    default: return "sdr";
  }
}

// The largest finite half: the linear encoding clamps there, because a half-float store of
// anything larger is infinity and the sun's disc, exposed for the ground, is larger.
inline constexpr f32 k_half_max = 65504.0f;

// What a presenting host asks its swapchain for (engine-view's `--present-format`): `Auto` takes
// 10 bits in the sRGB non-linear colour space where the surface offers them and 8 where it does
// not (`--present-bits auto`, ADR-0052), `Sdr8` 8 bits, `Sdr10` 10 bits where offered (8 where not,
// as `--present-bits 10` always did); `Hdr10` and `ScRgb` exactly the HDR format and colour space
// above, refused where the surface does not offer them. `Linear` is the offscreen picture of the
// exposed radiance (`DisplayEncoding::Linear`), which a host refuses for a window.
enum class PresentFormat : u8 { Auto, Sdr8, Sdr10, Hdr10, ScRgb, Linear };

inline const char* present_format_name(PresentFormat format) noexcept {
  switch (format) {
    case PresentFormat::Sdr8: return "sdr8";
    case PresentFormat::Sdr10: return "sdr10";
    case PresentFormat::Hdr10: return "hdr10";
    case PresentFormat::ScRgb: return "scrgb";
    case PresentFormat::Linear: return "linear";
    default: return "auto";
  }
}

// The encoding a present format draws with: PQ for HDR10, scRGB for scRGB, the radiance for
// linear, the SDR curve else.
inline DisplayEncoding present_format_encoding(PresentFormat format) noexcept {
  return format == PresentFormat::Hdr10    ? DisplayEncoding::Pq
         : format == PresentFormat::ScRgb  ? DisplayEncoding::ScRgb
         : format == PresentFormat::Linear ? DisplayEncoding::Linear
                                           : DisplayEncoding::Sdr;
}

// The colour target an encoding past SDR draws into offscreen and asks a swapchain for: 10-bit
// packed for PQ, half float for scRGB and the linear radiance; Undefined for SDR, whose target is
// the host's choice.
inline Format display_encoding_format(DisplayEncoding encoding) noexcept {
  return encoding == DisplayEncoding::Pq ? Format::A2B10G10R10Unorm
         : encoding == DisplayEncoding::ScRgb || encoding == DisplayEncoding::Linear
             ? Format::R16G16B16A16Sfloat
             : Format::Undefined;
}

// The defaults a display that reports nothing is drawn for, and the two fixed points of the
// encodings: scRGB's 1.0 and PQ's 1.0 (its code 1023).
inline constexpr f32 k_default_peak_nits = 1000.0f;
inline constexpr f32 k_default_paper_white_nits = 200.0f;
inline constexpr f32 k_scrgb_unit_nits = 80.0f;
inline constexpr f32 k_pq_max_nits = 10000.0f;

// SMPTE ST 2084 (PQ): the constants are the standard's rationals.
inline constexpr f32 k_pq_m1 = 2610.0f / 16384.0f;
inline constexpr f32 k_pq_m2 = 2523.0f / 4096.0f * 128.0f;
inline constexpr f32 k_pq_c1 = 3424.0f / 4096.0f;
inline constexpr f32 k_pq_c2 = 2413.0f / 4096.0f * 32.0f;
inline constexpr f32 k_pq_c3 = 2392.0f / 4096.0f * 32.0f;

// Nits (0..10,000) to PQ's encoded value in [0, 1]: display.slang's `pq_encode`.
inline f32 pq_encode(f32 nits) noexcept {
  const f32 y = nits <= 0.0f ? 0.0f : (nits >= k_pq_max_nits ? 1.0f : nits / k_pq_max_nits);
  const f32 p = std::pow(y, k_pq_m1);
  return std::pow((k_pq_c1 + k_pq_c2 * p) / (1.0f + k_pq_c3 * p), k_pq_m2);
}

// PQ's encoded value back to nits: what a test decodes a captured code with.
inline f32 pq_decode(f32 encoded) noexcept {
  const f32 e = encoded <= 0.0f ? 0.0f : (encoded >= 1.0f ? 1.0f : encoded);
  const f32 p = std::pow(e, 1.0f / k_pq_m2);
  const f32 num = p - k_pq_c1 > 0.0f ? p - k_pq_c1 : 0.0f;
  return k_pq_max_nits * std::pow(num / (k_pq_c2 - k_pq_c3 * p), 1.0f / k_pq_m1);
}

// Linear Rec. 709 to linear BT.2020, both with the D65 white (ITU-R BT.2087): rows of the matrix,
// each summing to 1 so white stays white, every entry positive so nothing goes negative and no
// channel exceeds the largest it was made from. display_reference.h derives it from the primaries
// in double and the CPU test holds these to that.
inline constexpr f32 k_bt709_to_bt2020[3][3] = {{0.6274038959f, 0.3292830384f, 0.0433130657f},
                                                {0.0690972894f, 0.9195403951f, 0.0113623156f},
                                                {0.0163914389f, 0.0880133079f, 0.8955952532f}};

// ---- White balance: chromatic adaptation to the display's white (R391) -------------------------
//
// docs/experiments/chromatic-adaptation-grounding.md designs it; renderer.md, "White balance",
// says where it runs. A 3x3 in linear Rec. 709 that takes the scene's white — the sky's light on an
// up-facing white card, or a declared illuminant — to the display's white, D65 on every output the
// engine has, at the white's own luminance: von Kries scaling in **linear Bradford**'s space (ICC.1
// v4 Annex E; the page's recommendation, built ahead of the owner's answer), each gain
// `D * (rho_d / rho_s) + 1 - D` with D the degree of adaptation (1, complete, a camera's white
// balance). Computed here in double, once a run for a declared white; the sky's white is the GPU's
// (shaders/white_balance.slang in systems/renderer), which takes `white_balance_cone` and its
// inverse from here and does the same arithmetic in float. `tests/display_reference.h` mirrors it
// by another route (through XYZ), in double.

// What the scene's white is (a run's `renderer.display.white`, a scene's `Sky.white`, whose
// numbers are these): none (the switch off), the sky's light on an up-facing white card at the
// eye, or a declared CIE illuminant.
enum class DisplayWhite : u8 { Off = 0, Sky, D50, D55, D65, A };

inline const char* display_white_name(DisplayWhite white) noexcept {
  switch (white) {
    case DisplayWhite::Off: return "off";
    case DisplayWhite::Sky: return "sky";
    case DisplayWhite::D50: return "d50";
    case DisplayWhite::D55: return "d55";
    case DisplayWhite::D65: return "d65";
    case DisplayWhite::A: return "a";
  }
  return "off";
}

// The white a name says (`display_white_name`'s words, exactly), into `out`; false, and `out`
// untouched, for any other text. What a host judges a game's request with (R400).
inline bool parse_display_white(std::string_view text, DisplayWhite& out) noexcept {
  for (const DisplayWhite white : {DisplayWhite::Off, DisplayWhite::Sky, DisplayWhite::D50,
                                   DisplayWhite::D55, DisplayWhite::D65, DisplayWhite::A}) {
    if (text != display_white_name(white)) continue;
    out = white;
    return true;
  }
  return false;
}

// A 3x3 in double, rows.
struct DisplayMat3 {
  f64 m[3][3] = {{1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.0, 0.0, 1.0}};
};

inline DisplayMat3 display_mat3_mul(const DisplayMat3& a, const DisplayMat3& b) noexcept {
  DisplayMat3 out;
  for (u32 r = 0; r < 3; ++r)
    for (u32 c = 0; c < 3; ++c)
      out.m[r][c] = a.m[r][0] * b.m[0][c] + a.m[r][1] * b.m[1][c] + a.m[r][2] * b.m[2][c];
  return out;
}

inline DisplayMat3 display_mat3_inverse(const DisplayMat3& a) noexcept {
  const f64(&x)[3][3] = a.m;
  const f64 det = x[0][0] * (x[1][1] * x[2][2] - x[1][2] * x[2][1]) -
                  x[0][1] * (x[1][0] * x[2][2] - x[1][2] * x[2][0]) +
                  x[0][2] * (x[1][0] * x[2][1] - x[1][1] * x[2][0]);
  DisplayMat3 inv;
  for (u32 r = 0; r < 3; ++r) {
    for (u32 c = 0; c < 3; ++c) {
      // The cofactor of x[c][r] (the transpose), over the determinant.
      const u32 r0 = (c + 1) % 3, r1 = (c + 2) % 3, c0 = (r + 1) % 3, c1 = (r + 2) % 3;
      inv.m[r][c] = (x[r0][c0] * x[r1][c1] - x[r0][c1] * x[r1][c0]) / det;
    }
  }
  return inv;
}

inline void display_mat3_apply(const DisplayMat3& a, const f64 in[3], f64 out[3]) noexcept {
  for (u32 r = 0; r < 3; ++r)
    out[r] = a.m[r][0] * in[0] + a.m[r][1] * in[1] + a.m[r][2] * in[2];
}

// Linear Bradford, XYZ to its sharpened cone space: ICC.1 v4 Annex E §E1.2, as ICC Technical Note
// 02-2003 prints it (the grounding page's table).
inline constexpr DisplayMat3 k_bradford = {
    {{0.8951, 0.2664, -0.1614}, {-0.7502, 1.7135, 0.0367}, {0.0389, -0.0685, 1.0296}}};

// CIE chromaticities (x, y) of the whites a scene may declare: D65 (0.3127, 0.3290) is the working
// space's own and gives the identity; D50 and D55 the daylights; A the incandescent lamp.
inline void display_white_xy(DisplayWhite white, f64& x, f64& y) noexcept {
  x = 0.3127;
  y = 0.3290;
  switch (white) {
    case DisplayWhite::D50:
      x = 0.3457;
      y = 0.3585;
      return;
    case DisplayWhite::D55:
      x = 0.3324;
      y = 0.3474;
      return;
    case DisplayWhite::A:
      x = 0.44757;
      y = 0.40745;
      return;
    case DisplayWhite::Off:
    case DisplayWhite::Sky:
    case DisplayWhite::D65: return;
  }
}

// Linear Rec. 709 (BT.709's primaries, D65) to XYZ, from the primaries and the white's chromaticity
// in double, so the white (1, 1, 1) is D65 at Y = 1.
inline DisplayMat3 display_rec709_to_xyz() noexcept {
  const f64 xs[3] = {0.64, 0.30, 0.15};
  const f64 ys[3] = {0.33, 0.60, 0.06};
  DisplayMat3 p;  // columns: each primary's XYZ at Y = 1
  for (u32 c = 0; c < 3; ++c) {
    p.m[0][c] = xs[c] / ys[c];
    p.m[1][c] = 1.0;
    p.m[2][c] = (1.0 - xs[c] - ys[c]) / ys[c];
  }
  const f64 w[3] = {0.3127 / 0.3290, 1.0, (1.0 - 0.3127 - 0.3290) / 0.3290};
  f64 s[3];
  display_mat3_apply(display_mat3_inverse(p), w, s);
  for (u32 r = 0; r < 3; ++r)
    for (u32 c = 0; c < 3; ++c)
      p.m[r][c] *= s[c];
  return p;
}

// **The von Kries transform in `cat`'s space**, XYZ under the white `src` to XYZ under the white
// `dst` (both XYZ), at the degree of adaptation `degree`: `cat^-1 diag(g) cat`, each gain
// `degree * (dst's response / src's) + 1 - degree`.
inline DisplayMat3 display_adaptation_xyz(const f64 src[3], const f64 dst[3], f64 degree,
                                          const DisplayMat3& cat) noexcept {
  f64 rs[3];
  f64 rd[3];
  display_mat3_apply(cat, src, rs);
  display_mat3_apply(cat, dst, rd);
  DisplayMat3 g;
  for (u32 i = 0; i < 3; ++i)
    g.m[i][i] = degree * (rd[i] / rs[i]) + 1.0 - degree;
  return display_mat3_mul(display_mat3_inverse(cat), display_mat3_mul(g, cat));
}

// What the GPU's sky white is computed with: Bradford's space reached from linear Rec. 709
// (`k_bradford` times `display_rec709_to_xyz`), its inverse, and the luminance row.
inline DisplayMat3 white_balance_cone() noexcept {
  return display_mat3_mul(k_bradford, display_rec709_to_xyz());
}

// **The white balance in linear Rec. 709**: the matrix that takes the white `src_rgb` (linear Rec.
// 709, any positive scale) to the display's white at the same luminance, by linear Bradford at
// `degree`. A white with no luminance, or one with a response not above zero, gives the identity:
// a moonless night's sky has no colour to balance. Shared, step for step, by the sky's dispatch.
inline DisplayMat3 white_balance_rec709(const f64 src_rgb[3], f64 degree) noexcept {
  const DisplayMat3 n = display_rec709_to_xyz();
  const f64 lum = n.m[1][0] * src_rgb[0] + n.m[1][1] * src_rgb[1] + n.m[1][2] * src_rgb[2];
  if (!(lum > 1e-20)) return DisplayMat3{};
  const DisplayMat3 a = white_balance_cone();
  const f64 w[3] = {src_rgb[0] / lum, src_rgb[1] / lum, src_rgb[2] / lum};
  const f64 d65[3] = {1.0, 1.0, 1.0};
  f64 rs[3];
  f64 rd[3];
  display_mat3_apply(a, w, rs);
  display_mat3_apply(a, d65, rd);
  if (!(rs[0] > 0.0) || !(rs[1] > 0.0) || !(rs[2] > 0.0)) return DisplayMat3{};
  DisplayMat3 g;
  for (u32 i = 0; i < 3; ++i)
    g.m[i][i] = degree * (rd[i] / rs[i]) + 1.0 - degree;
  return display_mat3_mul(display_mat3_inverse(a), display_mat3_mul(g, a));
}

// The matrix as the encode reads it (frame_encode.slang): three float4 rows, each entry the double
// rounded to float, the fourth of each row 0.
inline void display_mat3_rows(const DisplayMat3& a, f32 out[12]) noexcept {
  for (u32 r = 0; r < 3; ++r) {
    for (u32 c = 0; c < 3; ++c)
      out[r * 4 + c] = static_cast<f32>(a.m[r][c]);
    out[r * 4 + 3] = 0.0f;
  }
}

// A declared white's chromaticity as linear Rec. 709 at Y = 1.
inline void display_white_rec709(DisplayWhite white, f64 out[3]) noexcept {
  f64 x = 0.0;
  f64 y = 0.0;
  display_white_xy(white, x, y);
  const f64 xyz[3] = {x / y, 1.0, (1.0 - x - y) / y};
  display_mat3_apply(display_mat3_inverse(display_rec709_to_xyz()), xyz, out);
}

// **The sky's white**: the light on a white Lambertian card facing up at the eye, from the frame's
// sky sums (`gfx::SkyFrame`'s sun and moon at the eye with their elevations' sines, and the ambient
// harmonics at the up normal): `sun * max(sin, 0) + moon * max(sin, 0) + pi * max(E_sky(up), 0)`,
// in linear Rec. 709. `sh` is `SkyFrame::sh`'s first, second and seventh rgb (the only terms the up
// normal does not zero), `sun` and `moon` rgb with w the sine. white_balance.slang's
// `sky_card_white` operation for operation.
inline void display_sky_card_white(const f64 sun[4], const f64 moon[4], const f64 sh0[3],
                                   const f64 sh1[3], const f64 sh6[3], f64 out[3]) noexcept {
  const f64 pi = 3.14159265358979323846;
  const f64 s = sun[3] > 0.0 ? sun[3] : 0.0;
  const f64 m = moon[3] > 0.0 ? moon[3] : 0.0;
  for (u32 c = 0; c < 3; ++c) {
    // The basis at +y: 0.282095, 0.488603 y, 0.315392 (3 y^2 - 1); the rest are zero there.
    f64 ambient = sh0[c] * 0.282095 + sh1[c] * 0.488603 + sh6[c] * (0.315392 * 2.0);
    if (ambient < 0.0) ambient = 0.0;
    out[c] = sun[c] * s + moon[c] * m + pi * ambient;
  }
}

// **The display tone curve**, one channel, in units of paper white: `x` exposed radiance (1.0 is
// a white Lambertian surface under the metered light), `knee` where the roll-off starts (the sky's
// shoulder, 0.6; 1 for a scene without a sky, whose SDR picture clips), `ceiling` what it rolls off
// towards — 1 for the SDR picture, the display's peak over paper white for HDR. At or below the
// knee the value is itself; above, it approaches the ceiling with the line's slope where they meet.
// With `ceiling` 1 this is `sky_tone1` (sky.slang) operation for operation, and with a knee at or
// above the ceiling it is the identity (the SDR picture's clip is the store's).
inline f32 display_tone(f32 x, f32 knee, f32 ceiling) noexcept {
  if (x <= knee || knee >= ceiling) return x;
  return knee + (ceiling - knee) * (1.0f - std::exp(-(x - knee) / (ceiling - knee)));
}

// Peak over paper white, never below 1: a display whose peak is under paper white is drawn with no
// headroom (its HDR picture is the SDR one at paper white), not with a ceiling below its white.
inline f32 display_headroom(f32 peak_nits, f32 paper_white_nits) noexcept {
  if (!(paper_white_nits > 0.0f)) return 1.0f;
  const f32 h = peak_nits / paper_white_nits;
  return h > 1.0f ? h : 1.0f;
}

// One pixel of the HDR encodes, as display.slang's `display_output` computes it with the dither
// off: `exposed` linear Rec. 709 radiance, `knee` as above. HDR10 gives the three PQ values in
// [0, 1] (BT.2020); scRGB the linear Rec. 709 values with 1.0 at 80 nits. What the renderer's clear
// colour and a test's expectation are computed with.
inline void display_encode_hdr(const f32 exposed[3], f32 knee, DisplayEncoding encoding,
                               f32 paper_white_nits, f32 peak_nits, f32 out[3]) noexcept {
  if (encoding == DisplayEncoding::Linear) {  // the radiance itself, as a half can hold it
    for (u32 c = 0; c < 3; ++c)
      out[c] = exposed[c] > 0.0f ? (exposed[c] < k_half_max ? exposed[c] : k_half_max) : 0.0f;
    return;
  }
  const f32 ceiling = display_headroom(peak_nits, paper_white_nits);
  f32 nits[3];
  for (u32 c = 0; c < 3; ++c)
    nits[c] = display_tone(exposed[c] > 0.0f ? exposed[c] : 0.0f, knee, ceiling) * paper_white_nits;
  if (encoding == DisplayEncoding::ScRgb) {
    for (u32 c = 0; c < 3; ++c)
      out[c] = nits[c] / k_scrgb_unit_nits;
    return;
  }
  for (u32 r = 0; r < 3; ++r) {
    const f32 n = k_bt709_to_bt2020[r][0] * nits[0] + k_bt709_to_bt2020[r][1] * nits[1] +
                  k_bt709_to_bt2020[r][2] * nits[2];
    out[r] = pq_encode(n);
  }
}

// **One pixel of an HDR10 picture as the encode stores it** (ADR-0075): display.slang's
// `display_output` PQ branch on the CPU — `display_encode_hdr`'s three PQ values, the dither of
// pixel (x, y) at `dither_steps` (0 for none, 1023 for the target's own), and the encode's own
// rounding to the 10-bit code (`display_code`), so the code is the shader's on every driver and
// not the store's. The shader computes the same in float32 with the device's `pow`, so the two
// agree to a code except where a value lies within a last bit's reach of the edge between two
// (hdr_output_tests.cpp measures how far; renderer.md, "The code is the engine's, not the
// store's").
inline constexpr u32 k_pq_codes = 1023;  // a 10-bit PQ target's steps: HDR10's codes
inline void display_pq_codes(const f32 exposed[3], f32 knee, f32 paper_white_nits, f32 peak_nits,
                             u32 x, u32 y, u32 dither_steps, u32 out[3]) noexcept {
  f32 pq[3];
  display_encode_hdr(exposed, knee, DisplayEncoding::Pq, paper_white_nits, peak_nits, pq);
  for (u32 c = 0; c < 3; ++c)
    out[c] = display_code(display_dithered(pq[c], x, y, dither_steps), k_pq_codes);
}

// **The HDR10 static metadata for a picture the curve has fitted to the display** (E39): the
// mastering primaries BT.2020's (what the PQ encode writes), its luminance range the display's own
// peak and black, MaxCLL the peak — the curve approaches it and never passes it — and MaxFALL paper
// white, where a frame's diffuse average sits. A display handed these has nothing left to tone-map.
inline HdrMetadata hdr10_metadata(f32 peak_nits, f32 min_nits, f32 paper_white_nits) noexcept {
  HdrMetadata m;
  m.max_luminance = peak_nits;
  m.min_luminance = min_nits;
  m.max_content_light_level = peak_nits;
  m.max_frame_average_light_level = paper_white_nits < peak_nits ? paper_white_nits : peak_nits;
  return m;
}

// The SDR picture's encoded value (the 1/2.2 power, display.slang's `display_encode`) back to the
// radiance it shows relative to its white: what an HDR picture is compared with.
inline f32 sdr_decode(f32 encoded) noexcept {
  return std::pow(encoded <= 0.0f ? 0.0f : encoded, 2.2f);
}

// Linear BT.2020 back to linear Rec. 709: the inverse of `k_bt709_to_bt2020`, computed from it in
// double once, so decoding undoes the encode's own matrix and not a rounded copy of the textbook
// one. What a capture of an HDR10 picture is decoded with (renderer/capture.h); a colour outside
// Rec. 709 comes back with a negative channel, as scRGB would hold it.
inline void bt2020_to_bt709(const f32 in[3], f32 out[3]) noexcept {
  struct Inverse {
    f64 m[3][3];
  };
  static const Inverse inverse = [] {
    f64 a[3][3];
    for (u32 r = 0; r < 3; ++r)
      for (u32 c = 0; c < 3; ++c)
        a[r][c] = static_cast<f64>(k_bt709_to_bt2020[r][c]);
    const f64 det = a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) -
                    a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
                    a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
    Inverse inv{};
    for (u32 r = 0; r < 3; ++r) {
      for (u32 c = 0; c < 3; ++c) {
        // The cofactor of a[c][r] (the transpose), over the determinant.
        const u32 r0 = (c + 1) % 3, r1 = (c + 2) % 3, c0 = (r + 1) % 3, c1 = (r + 2) % 3;
        inv.m[r][c] = (a[r0][c0] * a[r1][c1] - a[r0][c1] * a[r1][c0]) / det;
      }
    }
    return inv;
  }();
  for (u32 r = 0; r < 3; ++r) {
    const f64 v = inverse.m[r][0] * static_cast<f64>(in[0]) +
                  inverse.m[r][1] * static_cast<f64>(in[1]) +
                  inverse.m[r][2] * static_cast<f64>(in[2]);
    out[r] = static_cast<f32>(v);
  }
}

// **The ramp** (`ResolveMode::Ramp`, engine-view's `--view ramp`; E39's "10-bit ramp"): a test
// pattern of exposed radiance drawn through the frame's own output encode in place of the scene,
// so the encode, its dither and the display behind it are seen with nothing upstream of them. Grey,
// in three bands, top to bottom:
//   - the top half: black to white evenly in the SDR signal — exposed v^2.2 for v from 0 at the
//     left edge to 1 at the right — so an SDR target's codes climb one step every width / 2^bits
//     pixels (11 px at 10 bits across 11,520) and an HDR picture shows the same light at paper
//     white;
//   - the third quarter: the darkest eighth of that (v from 0 to 1/8) across the whole width, where
//     a step is the largest share of the light it is a step of;
//   - the last quarter: past white, exposed from 1 to 16 (four stops) evenly in stops, which an SDR
//     picture clips to white and an HDR one rolls off towards the display's peak.
// The knee is 1, as for a scene with no sky: nothing below white is rolled off. display.slang's
// `display_ramp` computes the same with the GPU's `pow` and `exp2`, so the two agree to a last bit,
// not to the bit.
inline f32 display_ramp(u32 x, u32 y, u32 width, u32 height) noexcept {
  const f32 u = width > 1 ? static_cast<f32>(x) / static_cast<f32>(width - 1) : 0.0f;
  if (2u * y < height) return std::pow(u, 2.2f);
  if (4u * y < 3u * height) return std::pow(u * 0.125f, 2.2f);
  return std::exp2(4.0f * u);
}

}  // namespace engine::gfx

#ifndef ENGINE_LOOK_SLANG
#define ENGINE_LOOK_SLANG

// **The look's curve** (roadmap R472; docs/subsystems/renderer.md, "The look";
// docs/experiments/display-transform-grounding.md has the sources, the formulas and the figures).
// What takes the place of display.slang's per-channel shoulder where a scene or a run names a look:
// a toe, a contrast and a shoulder on the colour's largest channel, and a bright colour's way to
// white along a line of constant hue in Oklab (Ottosson 2020; its matrices are in the public
// domain). No bindings and no entry points; `gfx/look.h` is this file in float on the CPU and
// `domain/gfx/tests/look_reference.h` the same in double with the true cube root. Change one and
// change all three.
//
// One definition for every display: the ceiling is an argument, 1 for the SDR picture and the peak
// over paper white for an HDR one. No transcendental and no branch: one rational for the toe and
// the contrast, one for the shoulder, and a cube root by one Halley step.

// `gfx::LookTerms`: what `gfx::look_terms` makes of the four numbers a scene names.
struct LookTerms {
  float gain;      // m: the rational's slope far above mid grey
  float toe_in;    // a: its numerator's offset
  float toe_out;   // b: its denominator's
  float shoulder;  // the knee, in units of the display's white
  float fade;      // how much of the light the shoulder holds back becomes white, [0, 1]
};

// Never reached by a colour the picture holds; what keeps black a quotient and not a 0 / 0.
static const float k_look_tiny = 1e-20;
// The light above which nothing more is asked: an infinity in the linear image is this.
static const float k_look_most = 1e6;

// The cube root on [0.05, 1], where the cone responses of a colour whose largest channel is 1 lie
// (0.0514, blue's in the first, to 1): a quotient within 2.1% of the root, and one step of Halley's
// iteration written over a single division. Within 6e-6 of the root, relative.
float3 look_root(float3 x) {
  const float3 n = 0.1277 + 1.3145 * x;
  const float3 d = 0.47 + x;
  const float3 n3 = n * n * n;
  const float3 xd3 = x * d * d * d;
  return n * (n3 + 2.0 * xd3) / (d * (2.0 * n3 + xd3));
}

// `exposed` (linear Rec. 709, 1 a white card under the metered light) as the display shows it, in
// units of its white, no channel above `ceiling`. A grey stays a grey to the bit: every difference
// of two channels below is exactly zero, and so is everything made from it.
float3 look_tone(float3 exposed, float ceiling, LookTerms t) {
  // **Three things below are the Khronos PBR Neutral Tone Mapper's**: the curve on the largest
  // channel, the shoulder and the share of white, the last two its own forms, re-parameterised.
  // From the formulas of its read-me
  // (https://github.com/KhronosGroup/ToneMapping/blob/main/PBR_Neutral/README.md), Copyright 2024
  // The Khronos Group Inc., licensed CC BY 4.0 (https://creativecommons.org/licenses/by/4.0/).
  // Changed: the light that enters is the toe and contrast's, the start and the ceiling are
  // arguments, the weight of the held light is fade / shown where the read-me has a constant, and
  // the mix is in Oklab. No code of it is copied.
  const float3 e = clamp(exposed, 0.0, k_look_most);
  const float peak = max(e.x, max(e.y, e.z));
  const float3 c = e / max(peak, k_look_tiny);  // the colour, its largest channel 1

  // The toe and the contrast: the light asked of the display. Then the shoulder: the light shown.
  const float asked = t.gain * peak * ((peak + t.toe_in) / max(peak + t.toe_out, k_look_tiny));
  const float room = ceiling - t.shoulder;
  const float above = max(asked - t.shoulder, 0.0);
  const float shown = min(min(asked, t.shoulder) + room * above / (room + above), ceiling);
  // How far towards white: the share of the asked light the shoulder held back.
  const float held = t.fade * (asked - shown);
  const float white = max(held / max(shown + held, k_look_tiny), 0.0);

  // Oklab's cone responses, each written from the green channel and two differences.
  const float rg = c.x - c.y;
  const float bg = c.z - c.y;
  const float3 lms =
      float3(c.y + 0.4122214708 * rg + 0.0514459929 * bg, c.y + 0.2119034982 * rg + 0.1073969566 * bg,
             c.y + 0.0883024619 * rg + 0.6299787005 * bg);
  const float3 root = look_root(lms);
  // Lightness, the same way. White of that lightness has all three roots equal to it, so a step
  // towards it is a step of each root towards it, and hue is what the step does not touch.
  const float lightness =
      root.x + 0.7936177850 * (root.y - root.x) - 0.0040720468 * (root.z - root.x);
  const float3 h = white * (lightness - root);
  const float3 moved = h * (3.0 * root * root + h * (3.0 * root + h));  // (root + h)^3 - root^3
  const float3 rgb = max(
      c + float3(4.0767416621 * moved.x - 3.3077115913 * moved.y + 0.2309699292 * moved.z,
                 -1.2684380046 * moved.x + 2.6097574011 * moved.y - 0.3413193965 * moved.z,
                 -0.0041960863 * moved.x - 0.7034186147 * moved.y + 1.7076147010 * moved.z),
      0.0);
  // Into the display's gamut by one factor for all three channels, which moves no hue: the largest
  // channel is the light the shoulder shows.
  const float largest = max(rgb.x, max(rgb.y, rgb.z));
  return min(rgb * (shown / max(largest, k_look_tiny)), ceiling);
}

#endif  // ENGINE_LOOK_SLANG

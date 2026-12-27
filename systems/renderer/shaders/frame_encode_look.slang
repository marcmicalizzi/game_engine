// The output encode with a look (R472; docs/subsystems/renderer.md, "The look"): frame_encode.slang's
// fragment stage with the look's curve (domain/gfx's look.slang) where that one has the per-channel
// shoulder, and everything else of it as it is there — the linear image, the eye's adaptation and
// the white balance before the curve; the UI layer composited after it, at paper white and never
// toned; then the one transfer, dither and quantization (ADR-0052).
//
// **A module of its own**, so that a frame without a look runs the encode it always ran, to the
// instruction: `SceneRenderer::create_frame_pass_pipelines` makes the one pipeline of the two that
// the load's settings name, with frame_encode.slang's vertex stage under either.
//
// **Compiled twice** (R478): frame_encode_look_edges.slang defines ENCODE_EDGE_FILTER and includes
// this file, for a load with a look and `renderer.edge_filter` both. Everything the filter adds is
// under that name, as in frame_encode.slang, so the module without it is this text less those lines.
//
// Where the later stages of the row go, so that they need no other pass and no second quantization:
// the lens's distortion and aberration are where the linear image is read (`pixel` below), its
// vignette on `value` before the curve; the graded table is read by `toned` over the ceiling, in the
// transfer curve's encoding, right after the curve; the grain is added in the encoded domain with
// the dither.

#include "../../../domain/gfx/shaders/display.slang"
#include "../../../domain/gfx/shaders/look.slang"
#ifdef ENCODE_EDGE_FILTER
#include "edge_filter.slang"
#endif

// `gfx::LookTerms` as float bits, set at the load (`look_specialization`, renderer/look.h):
// constants of the pipeline, since nothing moves them in play yet. The defaults are the identity
// with the sky's shoulder, and no pipeline is made with them.
[[vk::constant_id(0)]] const uint k_look_gain_bits = 0x3F800000u;
[[vk::constant_id(1)]] const uint k_look_toe_in_bits = 0u;
[[vk::constant_id(2)]] const uint k_look_toe_out_bits = 0u;
[[vk::constant_id(3)]] const uint k_look_shoulder_bits = 0x3F19999Au;
[[vk::constant_id(4)]] const uint k_look_fade_bits = 0u;

[[vk::binding(0, 0)]] Texture2D<float4> g_textures[];

// frame_encode.slang's block, member for member (scene_renderer.cpp's FrameEncodePush, whose last
// eight bytes are the edge filter's: 64, and 56 here without it).
struct FrameEncodePush {
  uint view_x;
  uint view_y;
  uint texture;
  uint encoding;
  uint steps;
  float knee;  // the per-channel shoulder's: read here for the stand-in sky's clear alone
  float paper_white_nits;
  float peak_nits;
  uint ui_texture;
  uint pad;
  uint64_t exposure;
  uint64_t white;
#ifdef ENCODE_EDGE_FILTER
  uint64_t edges;  // this view's EdgeView (edge_filter.slang), or 0 for none
#endif
};

static const uint k_no_ui = 0xFFFFFFFFu;

[[vk::push_constant]] ConstantBuffer<FrameEncodePush> g_push;

struct EncodeOut {
  float4 position : SV_Position;
};

#ifdef ENCODE_EDGE_FILTER
// **The order**: the exposure, the white balance, **the look**, **the edge filter**, the interface,
// the transfer, the dither, the one quantization. The look first, on each pixel by itself, because
// the mean of what two pixels show is wanted: mixed before it, a dark branch would take a share of
// a radiance the display never shows (display-transform-grounding.md, "The order, and where the
// later stages go"; one-frame-edge-filter.md, "Where it stands in the frame").
//
// One pixel of the picture as light the display shows, in units of its white, before the interface:
// frame_encode.slang's `edge_tap` with the look where that one has the shoulder. A tap is toned
// here and never untoned, so the way to white needs no inverse.
float3 look_tap(int2 pixel) {
  const float4 held = g_textures[g_push.texture].Load(int3(pixel, 0));
  // Alpha 0 is the stand-in sky's clear, shown as it is: neither exposed, balanced nor toned.
  if (held.a == 0.0) return held.rgb;
  float3 light = held.rgb;
  if (g_push.exposure != 0) light *= ((float*)g_push.exposure)[0];
  if (g_push.white != 0) {
    float4* m = (float4*)g_push.white;
    light = float3(dot(m[0].xyz, light), dot(m[1].xyz, light), dot(m[2].xyz, light));
  }
  light = max(light, 0.0);
  if (g_push.encoding == k_display_linear) return min(light, 65504.0);  // no curve, so no look
  const float ceiling = g_push.encoding == k_display_sdr
                            ? 1.0
                            : max(g_push.peak_nits / max(g_push.paper_white_nits, 1e-6), 1.0);
  LookTerms terms;
  terms.gain = asfloat(k_look_gain_bits);
  terms.toe_in = asfloat(k_look_toe_in_bits);
  terms.toe_out = asfloat(k_look_toe_out_bits);
  terms.shoulder = asfloat(k_look_shoulder_bits);
  terms.fade = asfloat(k_look_fade_bits);
  return look_tone(light, ceiling, terms);  // never over the ceiling, so a tap has nothing to clip
}

// The pixel's light with each neighbour's share of `w` (above, below, left, right) in it. A share
// is over 0 only across an edge inside the view, so no tap leaves the view's rectangle.
float3 look_blend(int2 pixel, float4 w) {
  float3 light = look_tap(pixel) * (1.0 - (w.x + w.y + w.z + w.w));
  if (w.x > 0.0) light += w.x * look_tap(pixel - int2(0, 1));
  if (w.y > 0.0) light += w.y * look_tap(pixel + int2(0, 1));
  if (w.z > 0.0) light += w.z * look_tap(pixel - int2(1, 0));
  if (w.w > 0.0) light += w.w * look_tap(pixel + int2(1, 0));
  return light;
}

// `shown`, in units of the display's white with the interface over it, as the target's values: what
// `fs_encode_look` ends with.
float4 look_stored(float3 shown, uint2 noise_pixel) {
  if (g_push.encoding == k_display_linear) return float4(min(max(shown, 0.0), 65504.0), 1.0);
  const uint steps = display_word_steps(g_push.steps);
  const uint codes = display_word_codes(g_push.steps);
  if (g_push.encoding == k_display_sdr)
    return float4(display_stored(display_output(shown, noise_pixel, steps), codes), 1.0);
  const float3 nits = shown * g_push.paper_white_nits;
  if (g_push.encoding == k_display_scrgb) return float4(nits / 80.0, 1.0);
  return float4(display_stored(display_dithered(pq_encode(bt709_to_bt2020(nits)), noise_pixel, steps),
                               codes),
                1.0);
}
#endif

[shader("fragment")]
float4 fs_encode_look(EncodeOut in) : SV_Target {
  const uint2 pixel = uint2(in.position.xy);
  float4 value = g_textures[g_push.texture].Load(int3(int2(pixel), 0));
  if (g_push.exposure != 0) value.rgb *= ((float*)g_push.exposure)[0];
  if (g_push.white != 0) {
    float4* m = (float4*)g_push.white;
    value.rgb = float3(dot(m[0].xyz, value.rgb), dot(m[1].xyz, value.rgb), dot(m[2].xyz, value.rgb));
  }
  // The UI layer's pixel, premultiplied and in units of the display's white; nothing without one.
  float4 ui = float4(0.0, 0.0, 0.0, 0.0);
  if (g_push.ui_texture != k_no_ui) ui = g_textures[g_push.ui_texture].Load(int3(int2(pixel), 0));
#ifdef ENCODE_EDGE_FILTER
  // Before the clear is discarded, so that a horizon against the stand-in sky is mixed from both
  // sides. A pixel with nothing to take from a neighbour goes on below, and so does every pixel
  // where the push names no view: the same statements on the same value.
  if (g_push.edges != 0) {
    const EdgeView view = ((EdgeView*)g_push.edges)[0];
    const uint2 in_view = pixel - uint2(g_push.view_x, g_push.view_y);
    float4 w = float4(0.0);
    if (view.visibility != 0) w = edge_weights(view, int2(in_view));
    if (any(w > 0.0))
      return look_stored(look_blend(int2(pixel), w) * (1.0 - ui.a) + ui.rgb, in_view);
  }
#endif
  const bool drawn = value.a != 0.0;
  // The stand-in sky's clear with no UI over it stays the clear, as frame_encode.slang keeps it.
  if (!drawn && !(ui.a > 0.0 || any(ui.rgb > 0.0))) discard;

  const uint steps = display_word_steps(g_push.steps);
  const uint codes = display_word_codes(g_push.steps);
  const uint2 noise_pixel = pixel - uint2(g_push.view_x, g_push.view_y);
  // The linear picture has no curve, so it has no look: what an EXR of the scene's light is.
  if (g_push.encoding == k_display_linear) {
    const float3 light = max(value.rgb, 0.0) * (1.0 - ui.a) + ui.rgb;
    return float4(min(max(light, 0.0), 65504.0), 1.0);
  }
  const float ceiling = g_push.encoding == k_display_sdr
                            ? 1.0
                            : max(g_push.peak_nits / max(g_push.paper_white_nits, 1e-6), 1.0);
  LookTerms terms;
  terms.gain = asfloat(k_look_gain_bits);
  terms.toe_in = asfloat(k_look_toe_in_bits);
  terms.toe_out = asfloat(k_look_toe_out_bits);
  terms.shoulder = asfloat(k_look_shoulder_bits);
  terms.fade = asfloat(k_look_fade_bits);
  float3 toned = look_tone(value.rgb, ceiling, terms);
  if (!drawn) {
    // Under the UI, the clear's light as the clear beside it was encoded: by the shoulder the CPU
    // gave it (`stand_in_sky`), so a translucent panel does not change the sky behind it.
    const float3 e = max(value.rgb, 0.0);
    toned = float3(display_tone1(e.x, g_push.knee, ceiling), display_tone1(e.y, g_push.knee, ceiling),
                   display_tone1(e.z, g_push.knee, ceiling));
  }
  const float3 shown = toned * (1.0 - ui.a) + ui.rgb;
  if (g_push.encoding == k_display_sdr)
    return float4(display_stored(display_output(shown, noise_pixel, steps), codes), 1.0);
  const float3 nits = shown * g_push.paper_white_nits;
  if (g_push.encoding == k_display_scrgb) return float4(nits / 80.0, 1.0);
  return float4(display_stored(display_dithered(pq_encode(bt709_to_bt2020(nits)), noise_pixel, steps),
                               codes),
                1.0);
}

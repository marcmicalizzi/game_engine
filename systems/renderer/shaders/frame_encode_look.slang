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
// Where the later stages of the row go, so that they need no other pass and no second quantization:
// the lens's distortion and aberration are where the linear image is read (`pixel` below), its
// vignette on `value` before the curve; the graded table is read by `toned` over the ceiling, in the
// transfer curve's encoding, right after the curve; the grain is added in the encoded domain with
// the dither.

#include "../../../domain/gfx/shaders/display.slang"
#include "../../../domain/gfx/shaders/look.slang"

// `gfx::LookTerms` as float bits, set at the load (`look_specialization`, renderer/look.h):
// constants of the pipeline, since nothing moves them in play yet. The defaults are the identity
// with the sky's shoulder, and no pipeline is made with them.
[[vk::constant_id(0)]] const uint k_look_gain_bits = 0x3F800000u;
[[vk::constant_id(1)]] const uint k_look_toe_in_bits = 0u;
[[vk::constant_id(2)]] const uint k_look_toe_out_bits = 0u;
[[vk::constant_id(3)]] const uint k_look_shoulder_bits = 0x3F19999Au;
[[vk::constant_id(4)]] const uint k_look_fade_bits = 0u;

[[vk::binding(0, 0)]] Texture2D<float4> g_textures[];

// frame_encode.slang's block, member for member (scene_renderer.cpp's FrameEncodePush, 56 bytes).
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
};

static const uint k_no_ui = 0xFFFFFFFFu;

[[vk::push_constant]] ConstantBuffer<FrameEncodePush> g_push;

struct EncodeOut {
  float4 position : SV_Position;
};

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

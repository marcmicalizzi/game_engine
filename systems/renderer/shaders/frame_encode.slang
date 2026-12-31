// The output encode after the frame passes (systems/renderer/frame_pass.h; docs/subsystems/
// renderer.md, "Frame passes"). A frame with a pass registered is resolved into a linear image —
// the exposed radiance, `gfx::DisplayEncoding::Linear` — the passes composite onto it, and this
// pass draws it into the frame's target through `display_output` (display.slang), the one encode
// the resolve itself would have called: the display's curve from the sky's shoulder, the transfer
// and the dither at the pixel's place in its view. So the picture is still quantized once
// (ADR-0052), and a pass that changes nothing draws what the resolve would have, to the precision
// of the half the linear image holds.
//
// A pixel whose alpha is 0 is the stand-in sky's clear, which the resolve discarded and no pass
// touched: it is discarded here too, so the target keeps the clear this pass began with, byte for
// byte, as the resolve keeps it.
//
// **The UI's seam** (ADR-0054 decision 3, resolved 2026-10-19; renderer.md, "The overlay"). An HDR
// frame with an overlay comes here with the overlay drawn into a UI layer of its own — premultiplied
// linear colour, 1.0 the UI's white, and coverage — and this pass composites it **between the tone
// curve and the transfer**: the scene toned to the display in units of paper white, under the layer,
// then the one transfer. So UI white is paper white exactly, the UI is never toned or clipped,
// transparency blends in linear light, and nothing is encoded twice. A pixel the layer does not touch
// is encoded exactly as it was without one.
//
// **Compiled twice** (R478): frame_encode_edges.slang defines ENCODE_EDGE_FILTER and includes this
// file, for a renderer with `renderer.edge_filter` on. Everything the filter adds is under that
// name, so the module without it is this text less those lines.

#include "../../../domain/gfx/shaders/display.slang"
#ifdef ENCODE_EDGE_FILTER
#include "edge_filter.slang"
#endif

[[vk::binding(0, 0)]] Texture2D<float4> g_textures[];

// Mirrors scene_renderer.cpp's FrameEncodePush, whose last eight bytes are the edge filter's (64;
// 56 here without it).
struct FrameEncodePush {
  uint view_x;  // the view's rectangle's corner in the target: the dither is the view's own
  uint view_y;
  uint texture;   // bindless sampled slot of the linear image
  uint encoding;  // gfx::DisplayEncoding
  uint steps;     // gfx::display_word: the dither's steps (0 for none), the quantizer's codes
  float knee;     // the display curve's knee: the sky's shoulder, 1 with no sky
  float paper_white_nits;
  float peak_nits;
  uint ui_texture;  // bindless sampled slot of the overlay's UI layer; k_no_ui for none
  uint pad;
  // **The eye's adaptation** (FramePassReport::exposure; renderer.md, "Exposure: the eye's
  // adaptation"): one float the picture is multiplied by before the display's curve, or 0 for none.
  uint64_t exposure;
  // **The white balance** (R391; white_balance.h; renderer.md, "White balance"): three float4 rows,
  // the 3x3 in linear Rec. 709 from the scene's white to the display's, applied after the exposure
  // and before the curve (so the UI, composited after the curve, is never balanced), or 0 for none.
  uint64_t white;
#ifdef ENCODE_EDGE_FILTER
  // **The edge filter** (R478; edge_filter.slang; renderer.md, "The edge filter"): this view's
  // EdgeView, or 0 for none. Bytes 56 to 63 of the push, which only this module declares.
  uint64_t edges;
#endif
};

static const uint k_no_ui = 0xFFFFFFFFu;

[[vk::push_constant]] ConstantBuffer<FrameEncodePush> g_push;

struct EncodeOut {
  float4 position : SV_Position;
};

[shader("vertex")]
EncodeOut vs_encode(uint vertex_id : SV_VertexID) {
  // One triangle covering the viewport, as the resolve's.
  EncodeOut out;
  const float x = vertex_id == 1 ? 3.0 : -1.0;
  const float y = vertex_id == 2 ? 3.0 : -1.0;
  out.position = float4(x, y, 0.0, 1.0);
  return out;
}

// `display_output` with the UI layer `ui` (premultiplied linear colour, coverage in alpha) composited
// between its curve and its transfer: the same tone, in units of the display's white, the same
// transfer and dither after. In Rec. 709 linear light, which is the composite in BT.2020's too, since
// one is a linear map of the other.
float3 encode_under_ui(float3 exposed, float4 ui, float knee, uint2 pixel, DisplayTarget target) {
  const float3 e = max(exposed, 0.0);
  if (target.encoding == k_display_linear) {
    return min(max(e * (1.0 - ui.a) + ui.rgb, 0.0), 65504.0);
  }
  if (target.encoding == k_display_sdr) {
    const float3 toned = float3(display_tone1(e.x, knee, 1.0), display_tone1(e.y, knee, 1.0),
                                display_tone1(e.z, knee, 1.0));
    return display_stored(display_output(toned * (1.0 - ui.a) + ui.rgb, pixel, target.steps),
                          target.codes);
  }
  const float ceiling = max(target.peak_nits / max(target.paper_white_nits, 1e-6), 1.0);
  const float3 toned = float3(display_tone1(e.x, knee, ceiling), display_tone1(e.y, knee, ceiling),
                              display_tone1(e.z, knee, ceiling));
  const float3 nits = (toned * (1.0 - ui.a) + ui.rgb) * target.paper_white_nits;
  if (target.encoding == k_display_scrgb) return nits / 80.0;
  // Rounded to its code's centre by the encode, as `display_output`'s PQ branch (ADR-0075).
  return display_stored(display_dithered(pq_encode(bt709_to_bt2020(nits)), pixel, target.steps),
                        target.codes);
}

#ifdef ENCODE_EDGE_FILTER
// **The order**: the exposure, the white balance, the display's curve and its clip, **the edge
// filter**, the interface (an HDR target's), the transfer, the dither, the one quantization. After
// the curve because the mean of what two pixels show is wanted: a lamp of 16 beside a sky of 0.01,
// half of each, is code 187 mixed here and 255 mixed before the curve, where the step stays.
//
// One pixel of the picture as light the display shows, in units of its white, before the transfer:
// exposed, balanced and through the display's curve, as `fs_encode` and `display_output` do it in
// two places. **The one function a change of the curve has to reach for the filter**: a tap is
// toned here and never untoned, so the curve needs no inverse.
float3 edge_tap(int2 pixel, float knee, DisplayTarget target) {
  const float4 held = g_textures[g_push.texture].Load(int3(pixel, 0));
  // Alpha 0 is the stand-in sky's clear, which the target keeps where `fs_encode` discards: neither
  // exposed nor balanced, and with no curve. A tap of it is the light shown beside it.
  if (held.a == 0.0) return held.rgb;
  float3 light = held.rgb;
  if (g_push.exposure != 0) light *= ((float*)g_push.exposure)[0];
  if (g_push.white != 0) {
    float4* m = (float4*)g_push.white;
    light = float3(dot(m[0].xyz, light), dot(m[1].xyz, light), dot(m[2].xyz, light));
  }
  light = max(light, 0.0);
  if (target.encoding == k_display_linear) return min(light, 65504.0);
  if (target.encoding == k_display_sdr) {
    // Clipped at the display's white, which `display_output` leaves to its quantizer: with no sky
    // the curve is the identity, and light over white mixed whole would keep the step it smooths.
    return min(float3(display_tone1(light.x, knee, 1.0), display_tone1(light.y, knee, 1.0),
                      display_tone1(light.z, knee, 1.0)),
               1.0);
  }
  const float ceiling = max(target.peak_nits / max(target.paper_white_nits, 1e-6), 1.0);
  return float3(display_tone1(light.x, knee, ceiling), display_tone1(light.y, knee, ceiling),
                display_tone1(light.z, knee, ceiling));
}

// The pixel's light with each neighbour's share of `w` (above, below, left, right) in it. A share
// is over 0 only across an edge inside the view, so no tap leaves the view's rectangle.
float3 edge_blend(int2 pixel, float4 w, float knee, DisplayTarget target) {
  float3 light = edge_tap(pixel, knee, target) * (1.0 - (w.x + w.y + w.z + w.w));
  if (w.x > 0.0) light += w.x * edge_tap(pixel - int2(0, 1), knee, target);
  if (w.y > 0.0) light += w.y * edge_tap(pixel + int2(0, 1), knee, target);
  if (w.z > 0.0) light += w.z * edge_tap(pixel - int2(1, 0), knee, target);
  if (w.w > 0.0) light += w.w * edge_tap(pixel + int2(1, 0), knee, target);
  return light;
}
#endif

[shader("fragment")]
float4 fs_encode(EncodeOut in) : SV_Target {
  const uint2 pixel = uint2(in.position.xy);
  float4 value = g_textures[g_push.texture].Load(int3(int2(pixel), 0));
  if (g_push.exposure != 0) value.rgb *= ((float*)g_push.exposure)[0];
  if (g_push.white != 0) {
    float4* m = (float4*)g_push.white;
    value.rgb = float3(dot(m[0].xyz, value.rgb), dot(m[1].xyz, value.rgb), dot(m[2].xyz, value.rgb));
  }
  DisplayTarget target;
  target.encoding = g_push.encoding;
  target.steps = display_word_steps(g_push.steps);
  target.paper_white_nits = g_push.paper_white_nits;
  target.peak_nits = g_push.peak_nits;
  target.codes = display_word_codes(g_push.steps);
  const uint2 noise_pixel = pixel - uint2(g_push.view_x, g_push.view_y);
#ifdef ENCODE_EDGE_FILTER
  // A pixel with nothing to take from a neighbour goes on below, and so does every pixel where the
  // push names no view: the same statements on the same value. One with something is mixed as light
  // and then given the UI over it, if the layer touched it, the transfer and the dither:
  // `encode_under_ui` with the mix as a layer that covers all, whose curve sees 0. An alpha-0
  // pixel's colour is the clear's light, so a horizon against the stand-in sky is mixed from both
  // sides, the sky's as it is shown (`edge_tap`).
  if (g_push.edges != 0) {
    const EdgeView view = ((EdgeView*)g_push.edges)[0];
    float4 w = float4(0.0);
    if (view.visibility != 0) w = edge_weights(view, int2(noise_pixel));
    if (any(w > 0.0)) {
      float3 light = edge_blend(int2(pixel), w, g_push.knee, target);
      if (g_push.ui_texture != k_no_ui) {
        const float4 layer = g_textures[g_push.ui_texture].Load(int3(int2(pixel), 0));
        light = light * (1.0 - layer.a) + layer.rgb;
      }
      const float4 mixed = float4(light, 1.0);
      return float4(encode_under_ui(float3(0.0), mixed, g_push.knee, noise_pixel, target), 1.0);
    }
  }
#endif
  if (g_push.ui_texture != k_no_ui) {
    // The layer's pixel, if the UI touched it: composited over the scene, or over the stand-in
    // sky's light where no surface was drawn (an alpha-0 pixel's colour is that light, the clear).
    const float4 ui = g_textures[g_push.ui_texture].Load(int3(int2(pixel), 0));
    if (ui.a > 0.0 || any(ui.rgb > 0.0)) {
      return float4(encode_under_ui(value.rgb, ui, g_push.knee, noise_pixel, target), 1.0);
    }
  }
  if (value.a == 0.0) discard;
  return float4(display_output(value.rgb, g_push.knee, noise_pixel, target), 1.0);
}

// **The white balance's sky white** (R391; white_balance_pass.h; docs/subsystems/renderer.md,
// "White balance"; docs/experiments/chromatic-adaptation-grounding.md). One thread a frame: the
// light on an up-facing white card at the eye from the frame's sky sums (`SkyFrame`, written by the
// sky's frame pass this frame), and from it the 3x3 in linear Rec. 709 that takes that white to the
// display's D65 at its own luminance by linear Bradford at the degree D — display.h's
// `display_sky_card_white` and `white_balance_rec709`, operation for operation, in float. It writes
// the matrix (three float4 rows the encode reads), the white, and a copy of the sums it read, into
// the frame slot's host-visible block, so the CPU can check the one against the other (the white
// balance's case) and report what the frame was balanced to.

#include "../../../domain/gfx/shaders/sky.slang"

// Mirrors renderer::WhiteBalanceBlock (white_balance_pass.h; 272 bytes).
struct WhiteBalanceBlock {
  float4 rows[3];  // the matrix, rows; w 0
  float4 white;    // the source white, linear Rec. 709; w its luminance
  SkyFrame frame;  // the sums the white was computed from
};

// Mirrors renderer::WhiteBalanceParams (white_balance_pass.h; 144 bytes).
struct WhiteBalanceParams {
  uint64_t sky;    // SkyParams*
  uint64_t block;  // WhiteBalanceBlock*: this slot's
  float4 cone[3];      // Bradford's space from linear Rec. 709 (display.h `white_balance_cone`)
  float4 cone_inv[3];  // its inverse
  float4 dest;         // D65's responses (the cone of (1, 1, 1)); w the degree D
  float4 luminance;    // Rec. 709's luminance row
};

struct WhiteBalancePush {
  uint64_t params;  // WhiteBalanceParams*
};

[[vk::push_constant]] ConstantBuffer<WhiteBalancePush> g_push;

[numthreads(1, 1, 1)]
void white_balance_main() {
  WhiteBalanceParams* p = (WhiteBalanceParams*)g_push.params;
  WhiteBalanceBlock* out = (WhiteBalanceBlock*)p->block;
  SkyParams* sky = (SkyParams*)p->sky;
  SkyFrame* frame = (SkyFrame*)sky->frame;
  out->frame = *frame;
  // The card's white: the sun and the moon by their elevations' sines, none below the horizon, and
  // pi times the ambient at +y, whose basis keeps only the first, second and seventh terms.
  const float s = max(frame->sun_ground.w, 0.0);
  const float m = max(frame->moon_ground.w, 0.0);
  const float3 ambient = max(frame->sh[0].rgb * 0.282095 + frame->sh[1].rgb * 0.488603 +
                                 frame->sh[6].rgb * (0.315392 * 2.0),
                             float3(0.0));
  const float3 white =
      frame->sun_ground.rgb * s + frame->moon_ground.rgb * m + k_sky_pi * ambient;
  const float lum = dot(p->luminance.xyz, white);
  out->white = float4(white, lum);
  // The identity where there is nothing to balance (a moonless night's card), as on the CPU.
  out->rows[0] = float4(1.0, 0.0, 0.0, 0.0);
  out->rows[1] = float4(0.0, 1.0, 0.0, 0.0);
  out->rows[2] = float4(0.0, 0.0, 1.0, 0.0);
  if (!(lum > 1e-20)) return;
  const float3 w = white / lum;
  const float3 rs = float3(dot(p->cone[0].xyz, w), dot(p->cone[1].xyz, w), dot(p->cone[2].xyz, w));
  if (!(rs.x > 0.0) || !(rs.y > 0.0) || !(rs.z > 0.0)) return;
  const float degree = p->dest.w;
  const float3 g = degree * (p->dest.xyz / rs) + (1.0 - degree);
  for (uint r = 0; r < 3; ++r) {
    float3 row = float3(0.0);
    for (uint k = 0; k < 3; ++k) row += p->cone_inv[r][k] * g[k] * p->cone[k].xyz;
    out->rows[r] = float4(row, 0.0);
  }
}

// The waves over the clasts' probe (tests/channel_relief_tests.cpp; docs/subsystems/water.md, "The
// surface over the clasts"): water.slang's wave that stands, the bed's band about it, the
// response at the band's lower edge and the amplitude, for one case a thread, written out so the
// test holds them to their double mirror in systems/water/channel.h.

#include "../../../../domain/gfx/shaders/water.slang"

struct ClastProbeParams {
  uint64_t cases;  // float4[count]: depth (m), mean speed (m/s), bed rms (m), bed grain (m)
  uint64_t out;    // float4[count]: k (rad/m), band (m), response at k / sqrt 2, amplitude (m)
  uint count;
  uint pad;
};

[[vk::push_constant]] ConstantBuffer<ClastProbeParams> g_params;

[shader("compute")]
[numthreads(64, 1, 1)]
void clast_probe_main(uint3 thread_id : SV_DispatchThreadID) {
  const uint i = thread_id.x;
  if (i >= g_params.count) return;
  const float4 c = ((float4*)g_params.cases)[i];
  const float k = water_channel_stationary_k(c.y, c.x);
  float4 r = float4(k, 0.0, 0.0, 0.0);
  if (k > 0.0) {
    r.y = water_channel_clast_band(k, c.z, c.w);
    r.z = water_channel_clast_response(0.70710678 * k, c.x, c.y);
    r.w = water_channel_clast_height(k, c.z, c.w, c.x, c.y);
  }
  ((float4*)g_params.out)[i] = r;
}

// The relief itself, one point a thread, through the same push constants: `cases` holds three
// float4 a point — (p.x, p.z, gradient.x, gradient.z), (tau, depth, mean speed, section speed),
// (bed rms, grain, footprint, 0) — and `out` one, (slope.x, slope.z, lost, 0). Weight 1, seed 3.
[shader("compute")]
[numthreads(64, 1, 1)]
void relief_probe_main(uint3 thread_id : SV_DispatchThreadID) {
  const uint i = thread_id.x;
  if (i >= g_params.count) return;
  const float4* c = (const float4*)g_params.cases;
  const float4 a = c[3 * i];
  const float4 b = c[3 * i + 1];
  const float4 d = c[3 * i + 2];
  float lost = 0.0;
  const float2 s = water_channel_clast_relief(a.xy, float3(a.z, 0.0, a.w), b.x, d.x, d.y, b.y,
                                              b.z, b.w, 1.0, d.z, 3u, lost);
  ((float4*)g_params.out)[i] = float4(s, lost, 0.0);
}

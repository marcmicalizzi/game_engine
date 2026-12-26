// The depth march's probe (tests/depth_march_probe_tests.cpp; roadmap R462): depth_march.slang over
// a made-up visibility buffer, one ray a thread, written out so the test holds it to its mirror in
// domain/gfx/depth_march.h. A test's shader; no engine binary embeds it.

#include "depth_march.slang"

struct DepthMarchProbeParams {
  column_major float4x4 view_proj;
  uint64_t visibility;  // uint64_t[width * height]: the depth's bits in the high half
  uint64_t rays;        // float4[2 * count]: (origin, reach), (direction, thickness)
  uint64_t out;         // float4[2 * count]: (met, x, y, t), (walk, reach_m, belief, 0)
  uint width;
  uint height;
  uint count;
  uint steps;
};

[[vk::push_constant]] ConstantBuffer<DepthMarchProbeParams> g_params;

[shader("compute")]
[numthreads(64, 1, 1)]
void depth_march_probe_main(uint3 thread_id : SV_DispatchThreadID) {
  const uint i = thread_id.x;
  if (i >= g_params.count) return;
  float4* rays = (float4*)g_params.rays;
  const float4 from = rays[2 * i];
  const float4 along = rays[2 * i + 1];
  DepthMarchHit hit;
  const bool met =
      depth_march(g_params.visibility, g_params.width, g_params.height, g_params.view_proj,
                  float3(0.0, 0.0, 0.0), from.xyz, along.xyz, from.w, g_params.steps, along.w, hit);
  float4* results = (float4*)g_params.out;
  results[2 * i] = float4(met ? 1.0 : 0.0, float(hit.pixel.x), float(hit.pixel.y), hit.t);
  results[2 * i + 1] = float4(hit.walk_m, hit.reach_m, hit.belief, 0.0);
}

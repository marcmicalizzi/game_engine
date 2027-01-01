// detail_map.slang's own functions over a grid, for detail_map_shading_tests.cpp (R468): the share a
// footprint draws, the slope of a texel, a level's mean square, and what one mapping draws and hands
// to the roughness, with no texture read. The grid is the test's, written twice: change both.
#include "detail_map.slang"

struct ProbeParams {
  uint64_t output;
  uint count;
  uint pad;
};
[[vk::push_constant]] ConstantBuffer<ProbeParams> g_probe;

[shader("compute")]
[numthreads(64, 1, 1)]
void detail_main(uint3 id : SV_DispatchThreadID) {
  if (id.x >= g_probe.count) return;
  const uint i = id.x;
  DetailMapRecord r = (DetailMapRecord)0;
  r.normal_texels = 256.0;
  r.fade_start = 0.0078125;
  r.fade_end = 0.03125;
  r.slope_square = 0.5;
  r.colour_strength = 0.5;
  r.roughness_strength = 0.5;
  r.level_square[0] = float4(0.375, 0.25, 0.125, 0.0625);
  r.level_square[1] = float4(0.0625, 0.0625, 0.0625, 0.0625);
  r.level_square[2] = r.level_square[1];
  const float2 texel =
      float2(0.25 + float(i % 8u) / 16.0, 0.25 + float((i / 8u) % 8u) / 16.0);
  const float scale = 0.5 * float(1u + i % 3u);
  const float footprint = float(1u + i / 64u) / 256.0;
  const float share = detail_map_share(footprint, r.fade_start, r.fade_end);
  const float level_square =
      detail_map_level_square(r, detail_map_level(footprint, r.normal_texels));
  const float3 tangent = float3(1.0, 0.0, 0.0);
  const float3 bitangent = float3(0.0, 0.0, 1.0);
  // 1.5, 1, 0.5 and 1.25: the second channel is a black one, which the record gives no inverse.
  const float4 over =
      detail_map_over_mean(float4(0.75, 0.0, 0.25, 0.625), float4(2.0, 0.0, 2.0, 2.0));
  DetailMap d = detail_map_none();
  detail_map_lay(r, 1.0, share, over.rgb, over.w, true, detail_map_slope(texel, scale),
                 level_square, tangent, bitangent, d);
  detail_map_close(d);
  float4* output = (float4*)g_probe.output;
  output[2u * i] = float4(share, d.lost, detail_map_roughness(d, 0.25, true),
                          detail_map_roughness(d, 0.25, false));
  output[2u * i + 1u] = float4(d.tilt.x, d.tilt.z, d.colour.x * d.colour.y, level_square);
}

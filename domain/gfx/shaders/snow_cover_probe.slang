// Snow on things (W410), its arithmetic alone: snow_cover_probe_tests.cpp holds each value to
// snow_cover_reference.h in double.
#define MATERIAL_TERRAIN 1
#include "material.slang"

struct ProbeParams {
  uint64_t output;
  uint64_t input;  // SnowProbe[]
  uint count;
  uint pad;
};
[[vk::push_constant]] ConstantBuffer<ProbeParams> g_probe;

struct SnowProbe {
  float4 normal_height;  // the face's normal, and its height over the snowline's cell, metres
  float4 weight;         // a weight, a layer height, the height blend, the lobe
};

[shader("compute")]
[numthreads(64, 1, 1)]
void probe_main(uint3 id : SV_DispatchThreadID) {
  if (id.x >= g_probe.count) return;
  const SnowProbe p = ((SnowProbe*)g_probe.input)[id.x];
  SnowCover cover = (SnowCover)0;
  cover.line_cell = 30;  // 1,920 m up, where a world height would hold no tenth of a millimetre
  cover.line_local = 12.5;
  cover.blend_m = 8.0;
  cover.aspect_m = 6.0;
  cover.pole = float2(0.0, -1.0);
  // The tangents of 52 and 58 degrees, and below of 27 and 33: written out, since the renderer finds
  // them on the CPU and a device's own tan() is no part of what is asked here.
  cover.sluff_lo = 1.279941632;
  cover.sluff_hi = 1.600334529;
  FrameEye eye = (FrameEye)0;
  eye.cell = int3(-6548, 31, 1562500);
  eye.local = float3(1.0, 40.0, 2.0);
  const float3 point = float3(3.0, p.normal_height.w - (64.0 + 40.0), -7.0);
  SnowHold own;
  own.hold = 1.0;
  own.sluff_lo = cover.sluff_lo;
  own.sluff_hi = cover.sluff_hi;
  own.pad = 0.0;
  SnowHold slides = own;
  slides.hold = 0.5;
  slides.sluff_lo = 0.509525449;
  slides.sluff_hi = 0.649407593;
  float4* output = (float4*)g_probe.output;
  output[3 * id.x] = float4(
      snow_weight(cover, own, eye, point, p.normal_height.xyz),
      snow_weight(cover, slides, eye, point, p.normal_height.xyz),
      snow_share(p.weight.x, p.weight.y, p.weight.z, true),
      snow_share(p.weight.x, p.weight.y, p.weight.z, false));
  SnowSurface surface;
  surface.albedo = float3(0.30, 0.22, 0.12);
  surface.roughness = 0.5;
  surface.metallic = 0.25;
  surface.emissive = float3(4.0, 2.0, 1.0);
  surface.normal = float3(0.0, 1.0, 0.0);
  snow_lay(surface, p.weight.x, float3(0.93, 0.95, 0.97), 0.8, p.weight.w);
  output[3 * id.x + 1] = float4(surface.albedo, surface.metallic);
  output[3 * id.x + 2] = float4(surface.emissive, surface.roughness);
}

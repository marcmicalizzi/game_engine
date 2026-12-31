// A probe for domain/gfx/tests/wet_surface_tests.cpp (W408): wet_surface.slang's term over a grid
// the test makes the same, and what a point reads of a material table the test laid.
#include "wet_surface.slang"

struct WetProbeParams {
  uint64_t output;
  uint64_t table;  // `reach_main`'s
  uint count;
  uint pad;
};
[[vk::push_constant]] ConstantBuffer<WetProbeParams> g_probe;

[shader("compute")]
[numthreads(64, 1, 1)]
void term_main(uint3 id : SV_DispatchThreadID) {
  if (id.x >= g_probe.count) return;
  const uint i = id.x;
  const float a = float(i % 17u) / 16.0;
  const float s = float((i / 17u) % 11u) / 10.0;
  const float porosity = float((i / 187u) % 6u) / 10.0;
  const float metallic = float((i / 1122u) % 3u) / 2.0;
  const float3 dry = float3(a, 0.5 * a, 0.1 + 0.8 * a * a);
  const float roughness = 0.04 + float(i % 13u) * 0.075;
  const WetSurface wet = wet_surface_term(dry, roughness, metallic, s, porosity);
  float4* output = (float4*)g_probe.output;
  output[2u * i] = float4(wet.albedo, wet.roughness);
  const bool untouched = all(wet.albedo == dry) && wet.roughness == roughness && wet.topped == 0.0;
  output[2u * i + 1u] = float4(wet.topped, untouched ? 1.0 : 0.0, 0.0, 0.0);
}

// Points up a wall that crosses a cell's edge, in an instance of the cell at (-1, 0, 2), a tenth of
// a metre a step; and the words of the table's first rows.
[shader("compute")]
[numthreads(64, 1, 1)]
void reach_main(uint3 id : SV_DispatchThreadID) {
  if (id.x >= g_probe.count) return;
  const uint i = id.x;
  InstanceDesc instance = (InstanceDesc)0;
  instance.rows[0] = float4(1.0, 0.0, 0.0, 60.0);
  instance.rows[1] = float4(0.0, 1.0, 0.0, 0.0);
  instance.rows[2] = float4(0.0, 0.0, 1.0, 1.0);
  instance.cell = int3(-1, 0, 2);
  const float3 in_mesh = float3(float(i % 16u), float(i / 16u) * 0.1, 0.0);
  float4* output = (float4*)g_probe.output;
  output[i] = float4(wet_surface_saturation(g_probe.table, instance, in_mesh, float3(0.0)),
                     wet_surface_porosity(g_probe.table, i), 0.0, 0.0);
}

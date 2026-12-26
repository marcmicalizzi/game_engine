// The cat's paws' probe (tests/gust_tests.cpp; docs/subsystems/water.md, "Ripples under a light
// wind"; W338 stage 2): the resolve's own reading of a water material's flags, its table and its
// gust word at a few millimetres a pixel, one point a thread, written out so the test holds it to
// domain/gfx/tests/water_reference.h. `water_normal_of` is what the resolve calls for a body with
// no surface record and `water_surface_normal` for one with it, so a branch that did not pass the
// ripples' bit or the paws on fails here.

#include "../../../../domain/gfx/shaders/water.slang"

struct GustProbeParams {
  uint64_t points;     // float4[count]: x, z (m), the clock (s), the footprint (m)
  uint64_t materials;  // ResolveMaterial[]: a water material, its next entry, its table
  uint64_t surface;    // WaterSurface: the same table as a lifted body's record
  uint64_t out;        // float4[3 * count]: (on, share, slope2, 0), (normal, dropped) twice
  uint count;
  uint index;  // the water material's place in `materials`
};

[[vk::push_constant]] ConstantBuffer<GustProbeParams> g_params;

[shader("compute")]
[numthreads(64, 1, 1)]
void gust_probe_main(uint3 thread_id : SV_DispatchThreadID) {
  const uint i = thread_id.x;
  if (i >= g_params.count) return;
  const float4 at = ((float4*)g_params.points)[i];
  const ResolveMaterial material = ((ResolveMaterial*)g_params.materials)[g_params.index];
  const WaterParams w = water_of(material);
  const WaterGust gust = water_gust_of(w, material.flags, at.xy, at.z, at.w);
  float dropped = 0.0;
  // A metre deep: past the calm of the shore.
  const float3 n = water_normal_of(w, material.flags, g_params.materials, g_params.index, at.xy,
                                   at.z, at.w, 1.0, dropped);
  float lifted_dropped = 0.0;
  float height = 0.0;
  float bank = 0.0;
  float outline = 0.0;
  const float3 lifted =
      water_surface_normal((WaterSurface*)g_params.surface, at.xy, 1.0, at.z, 0.0, at.w, gust,
                           lifted_dropped, height, bank, outline);
  float4* o = (float4*)g_params.out;
  o[3 * i] = float4(float(gust.on), gust.share, gust.slope2, 0.0);
  o[3 * i + 1] = float4(n, dropped);
  o[3 * i + 2] = float4(lifted, lifted_dropped);
}

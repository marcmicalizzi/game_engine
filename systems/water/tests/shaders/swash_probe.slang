// The swash's probe (tests/swash_tests.cpp; docs/subsystems/water.md, "One sheet"; roadmap W174):
// what `water_pixel` asks its front about on a lifted body, one point a thread, by water.slang's own
// functions over the body's own field, written out so the test holds the pixel's place, its front
// and the height it is asked about to their double mirror in domain/gfx/tests/water_reference.h.

#include "../../../../domain/gfx/shaders/water.slang"

struct SwashProbeParams {
  uint64_t shore;   // one WaterShore, its `surface` the body's
  uint64_t points;  // float4[count]: x, z, the drawn surface's height over the level (m), t (s)
  uint64_t out;     // float4[count]: the height asked about, the front, the shore's level, the field's
  uint count;
  uint pad;
};

[[vk::push_constant]] ConstantBuffer<SwashProbeParams> g_params;

[shader("compute")]
[numthreads(64, 1, 1)]
void swash_probe_main(uint3 thread_id : SV_DispatchThreadID) {
  const uint i = thread_id.x;
  if (i >= g_params.count) return;
  const float4 p = ((float4*)g_params.points)[i];
  const WaterShore shore = ((WaterShore*)g_params.shore)[0];
  const WaterSwashPlace place = water_swash_place(shore, p.xy);
  bool uprush = false;
  const float front = water_swash_front(place, p.w, uprush);
  ((float4*)g_params.out)[i] =
      float4(water_sheet_ground(place.ground, p.z), front, place.level, place.ground);
}

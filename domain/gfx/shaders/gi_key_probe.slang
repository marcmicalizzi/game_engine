// The bounce cache's key, written out (tests/gi_key_probe_tests.cpp; R463): for one point a thread,
// what gi_cache.slang's own functions make of it, so that the test can hold them to gi_cache.h's by
// value.

#include "gi_cache.slang"

struct GiKeyCase {
  int3 cell;        // the eye's world cell
  float distance;   // what the level is chosen by
  float3 local;     // the eye in its cell
  float scale;      // `renderer.gi.cell_scale`
  float3 from_eye;  // the point
  uint pad0;
  float3 normal;
  uint pad1;
};

struct GiKeyProbeParams {
  uint64_t cases;  // GiKeyCase[count]
  uint64_t words;  // int64_t[10 * count]
  uint count;
  uint slots;  // the cache's cells, a power of two
};

[[vk::push_constant]] ConstantBuffer<GiKeyProbeParams> g_params;

[shader("compute")]
[numthreads(64, 1, 1)]
void gi_key_main(uint3 thread_id : SV_DispatchThreadID) {
  const uint i = thread_id.x;
  if (i >= g_params.count) return;
  const GiKeyCase c = ((GiKeyCase*)g_params.cases)[i];
  FrameEye eye = (FrameEye)0;
  eye.cell = c.cell;
  eye.local = c.local;
  const int64_t3 mm = gi_point_mm(eye, c.from_eye);
  const uint level = gi_level(c.distance, c.scale);
  const int64_t size = gi_cell_mm(level);
  const uint face = gi_face(c.normal);
  const int64_t3 at = int64_t3(terrain_floor_div(mm.x, size), terrain_floor_div(mm.y, size),
                               terrain_floor_div(mm.z, size));
  const uint64_t h = gi_hash(at, level, face);
  int64_t* words = (int64_t*)g_params.words;
  const uint first = 10u * i;
  words[first] = mm.x;
  words[first + 1u] = mm.y;
  words[first + 2u] = mm.z;
  words[first + 3u] = int64_t(level);
  words[first + 4u] = size;
  words[first + 5u] = int64_t(face);
  words[first + 6u] = int64_t(h);
  words[first + 7u] = int64_t(gi_key_of(h));
  words[first + 8u] = int64_t(gi_bucket_of(h, g_params.slots));
  words[first + 9u] = int64_t(gi_hash(at, level, k_gi_face_crown));
}

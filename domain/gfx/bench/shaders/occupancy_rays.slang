// The ray-query reference load (roadmap R286; occupancy_common.slang says what its two forms are).
// A module of its own: a device without ray queries cannot make a pipeline from a module that
// declares them, and the arithmetic and the reads run there too.

#include "occupancy_common.slang"

[[vk::binding(3, 0)]] RaytracingAccelerationStructure g_scenes[];

// Incoherent rays — an origin anywhere in the structure's box, a direction anywhere on the
// sphere — each traversed to its closest opaque hit with the thread's state held across the query.
uint step_rays(uint seed) {
  const uint n = g_push.steps;
  const float e = g_push.extent;
  uint h = seed;
  uint acc = seed;
  for (uint i = 0; i < n; ++i) {
    h = mix(h + 0x68e31da4u);
    const float ox = unit_float(h) * e;
    h = mix(h);
    const float oy = unit_float(h) * 5.0 - 1.0;
    h = mix(h);
    const float oz = unit_float(h) * e;
    h = mix(h);
    const float z = unit_float(h) * 2.0 - 1.0;
    h = mix(h);
    const float phi = unit_float(h) * 6.2831853;
    const float r = sqrt(max(0.0, 1.0 - z * z));
    RayDesc ray;
    ray.Origin = float3(ox, oy, oz);
    ray.Direction = float3(r * cos(phi), z, r * sin(phi));
    ray.TMin = 0.0;
    ray.TMax = 1.0e4;
    RayQuery<RAY_FLAG_FORCE_OPAQUE> query;
    query.TraceRayInline(g_scenes[g_push.scene], RAY_FLAG_FORCE_OPAQUE, 0xff, ray);
    while (query.Proceed()) {
    }
    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
      acc = fold(acc, asuint(query.CommittedRayT()) ^ query.CommittedPrimitiveIndex());
    } else {
      acc = fold(acc, 0x51ed270bu);
    }
  }
  return acc;
}

OCCUPANCY_LOAD(step_rays, 60, rays_few, rays_many, rays_few_most, rays_most)

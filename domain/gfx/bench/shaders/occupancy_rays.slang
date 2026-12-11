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

// ---- R290's divergent and coherent kinds, each under the control (occupancy_common.slang) ----

// `n` rounds of the arithmetic's four recurrences: a material's shading arithmetic.
uint arith_run(uint seed, uint n) {
  float a = unit_float(seed);
  float b = unit_float(seed * 0x9e3779b1u);
  float c = unit_float(seed ^ 0x5bd1e995u);
  float d = unit_float(seed + 0x68e31da4u);
  for (uint i = 0; i < n; ++i) {
    a = fma(a, 0.9993f, 0.0007f);
    b = fma(b, 0.9991f, 0.0011f);
    c = fma(c, 0.9989f, 0.0013f);
    d = fma(d, 0.9987f, 0.0017f);
  }
  return asuint(a) ^ asuint(b) ^ asuint(c) ^ asuint(d);
}

// `n` dependent reads inside the cached working set: a material's table and texture reads.
uint near_run(uint seed, uint n) {
  uint* data = (uint*)g_push.data;
  const uint mask = g_push.near_mask;
  uint index = seed & mask;
  for (uint i = 0; i < n; ++i) {
    index = (data[index] + i) & mask;
  }
  return index;
}

// One incoherent ray against the small structure, as step_rays casts.
uint incoherent_ray(uint h) {
  const float e = g_push.extent;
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
  return query.CommittedStatus() == COMMITTED_TRIANGLE_HIT
             ? asuint(query.CommittedRayT()) ^ query.CommittedPrimitiveIndex()
             : 0x51ed270bu;
}

// The divergent load: each thread is a pixel of one of four materials, chosen per thread so a
// warp's lanes split, each material a different mix of arithmetic and cached reads, and each pixel
// casts 0 to 3 rays, also per thread: the resolve's pixels in a bottle (Laine et al.'s megakernel
// penalty, which R286's uniform loads left out).
uint diverge_body(uint seed, uint tid) {
  uint h = seed;
  uint acc = seed;
  const uint n = g_push.steps;
  for (uint i = 0; i < n; ++i) {
    h = mix(h + i);
    const uint m = h & 3u;
    if (m == 0u) {
      acc = fold(acc, arith_run(h, 48u));
    } else if (m == 1u) {
      acc = fold(acc, near_run(h, 12u));
    } else if (m == 2u) {
      acc = fold(acc, arith_run(h, 16u) ^ near_run(h >> 3, 4u));
    } else {
      acc = fold(acc, arith_run(h, 8u));
    }
    const uint rays = (h >> 8) & 3u;
    for (uint r = 0; r < rays; ++r) {
      acc = fold(acc, incoherent_ray(h + r * 0x2545f491u));
    }
  }
  return acc;
}

// The coherent load against a structure larger than the L2: each warp is a screen tile of 8 by 4
// pixels, neighbouring lanes neighbouring points, and the warps' tiles are scattered over the whole
// structure (a permutation of the warp's index), so the warps an SM holds touch all of it at once,
// as a frame's tiles touch a forest's structures. A thread casts a primary ray straight down to find
// its surface point and a shadow ray from it toward a fixed sun, the nearest analogue of R283's sun
// pass; every step moves every tile by the same small offset, so the rays stay coherent.
uint coherent_body(uint seed, uint tid) {
  const float e = g_push.extent_large;
  const uint warp = tid >> 5;
  const uint lane = tid & 31u;
  // 256 by 256 tiles of 8 by 4 points: a raster of 2048 by 1024 over the structure.
  const float3 sun = normalize(float3(0.45, 0.62, 0.30));
  uint acc = seed;
  const uint n = g_push.steps;
  for (uint i = 0; i < n; ++i) {
    const uint tile = (warp * 0x9e3779b1u + i * 0x632be5abu) & 65535u;
    const float jx = unit_float(mix(i ^ 0x1b873593u));
    const float jz = unit_float(mix(i ^ 0xcc9e2d51u));
    const float x = (float((tile & 255u) * 8u + (lane & 7u)) + jx) * (e / 2048.0);
    const float z = (float((tile >> 8) * 4u + (lane >> 3)) + jz) * (e / 1024.0);
    RayDesc down;
    down.Origin = float3(x, 50.0, z);
    down.Direction = float3(0.0, -1.0, 0.0);
    down.TMin = 0.0;
    down.TMax = 1.0e3;
    RayQuery<RAY_FLAG_FORCE_OPAQUE> primary;
    primary.TraceRayInline(g_scenes[g_push.scene_large], RAY_FLAG_FORCE_OPAQUE, 0xff, down);
    while (primary.Proceed()) {
    }
    if (primary.CommittedStatus() != COMMITTED_TRIANGLE_HIT) {
      acc = fold(acc, 0x51ed270bu);
      continue;
    }
    const float t = primary.CommittedRayT();
    RayDesc shadow;
    shadow.Origin = float3(x, 50.0 - t + 0.02, z);
    shadow.Direction = sun;
    shadow.TMin = 0.0;
    shadow.TMax = 1.0e3;
    RayQuery<RAY_FLAG_FORCE_OPAQUE> occluded;
    occluded.TraceRayInline(g_scenes[g_push.scene_large],
                            RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH, 0xff,
                            shadow);
    while (occluded.Proceed()) {
    }
    acc = fold(acc, asuint(t) ^ (occluded.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? 1u : 2u));
  }
  return acc;
}

OCCUPANCY_CAPPED(diverge_w48, diverge_body, 48)
OCCUPANCY_CAPPED(diverge_w12, diverge_body, 12)
OCCUPANCY_CAPPED(coherent_w48, coherent_body, 48)
OCCUPANCY_CAPPED(coherent_w12, coherent_body, 12)

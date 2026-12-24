// The reflections' far field's probe (reflect_far_tests.cpp; roadmap R276): one ray a thread,
// traced twice. Once as a reflection traces it, against the scene's kept top level with its origin
// taken to the corner of the eye's cell (scene.slang, `far_field_origin`: the resolve's own
// function), and once against a top level the test built from the eye itself, with the ray as it
// is. Written out so that the test can hold the two to the same instance, cluster and triangle.

#include "../../../../domain/gfx/shaders/scene.slang"

[[vk::binding(3, 0)]] RaytracingAccelerationStructure g_scenes[];

// Mirrors FarProbeParams in reflect_far_tests.cpp (80 bytes).
struct FarProbeParams {
  uint64_t out;  // uint4[3 * count]: the kept hit, the eye's own hit, the two least barycentrics
  uint kept;     // bindless slots
  uint from_eye;
  uint count;
  float reach_m;
  uint pad0;
  uint pad1;
  FrameEye eye;
};

[[vk::push_constant]] ConstantBuffer<FarProbeParams> g_params;

// {instance, geometry, primitive, the bits of t}, all ones for a miss, and how far inside its
// triangle the hit is: the least of its three barycentrics, 1 for a miss.
uint4 nearest(uint scene, RayDesc ray, out float inside) {
  inside = 1.0;
  RayQuery<RAY_FLAG_FORCE_OPAQUE> query;
  query.TraceRayInline(g_scenes[scene], RAY_FLAG_FORCE_OPAQUE, 0xffu, ray);
  while (query.Proceed()) {
  }
  if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT) {
    return uint4(0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu);
  }
  const float2 b = query.CommittedTriangleBarycentrics();
  inside = min(min(b.x, b.y), 1.0 - b.x - b.y);
  return uint4(query.CommittedInstanceID(), query.CommittedGeometryIndex(),
               query.CommittedPrimitiveIndex(), asuint(query.CommittedRayT()));
}

[shader("compute")]
[numthreads(64, 1, 1)]
void far_field_probe_main(uint3 thread_id : SV_DispatchThreadID) {
  const uint i = thread_id.x;
  if (i >= g_params.count) return;
  // An origin within 4 m of the eye in x, 8 m in z and 0.5 below to 7.5 m above it, and a direction
  // of an even spiral over the sphere. Not 8 m in x: "tower beside" reaches to x = -5.42 where the
  // path stands beside it, and a ray that starts inside it and goes down meets its base and the
  // plaza's top in the same plane, a tie that either structure may give to either.
  const float k = float(i) + 0.5;
  RayDesc ray;
  ray.Origin = float3(frac(k * 0.7548777) * 8.0 - 4.0, frac(k * 0.5698403) * 8.0 - 0.5,
                      frac(k * 0.3819660) * 16.0 - 8.0);
  const float y = 1.0 - 2.0 * k / float(g_params.count);
  const float r = sqrt(max(0.0, 1.0 - y * y));
  const float phi = 6.2831853 * frac(k * 0.6180340);
  ray.Direction = float3(r * cos(phi), y, r * sin(phi));
  ray.TMin = 0.0;
  ray.TMax = g_params.reach_m;
  RayDesc from_corner = ray;
  from_corner.Origin = far_field_origin(ray.Origin, g_params.eye);
  float kept_inside = 1.0;
  float eye_inside = 1.0;
  uint4* out = (uint4*)g_params.out;
  out[3 * i] = nearest(g_params.kept, from_corner, kept_inside);
  out[3 * i + 1] = nearest(g_params.from_eye, ray, eye_inside);
  out[3 * i + 2] = uint4(asuint(kept_inside), asuint(eye_inside), 0u, 0u);
}

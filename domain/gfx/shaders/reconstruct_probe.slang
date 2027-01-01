// A test-only window on material.slang's reconstruction (domain/gfx/tests/reconstruct_tests.cpp):
// for every covered pixel of a visibility buffer, what the resolve takes for it — the barycentrics
// `screen_barycentrics` gives, the point and the UV `reconstruct_screen` interpolates at them, and
// the UV's and the point's change per pixel (`screen_uv_gradients`, `screen_position_gradients`),
// called the way fs_resolve calls them, and written out as floats, so each can be held to a CPU ray
// against the triangle one pixel at a time. The resolve's picture is eight bits a channel, which is
// a millimetre's worth of nothing; these are the numbers the picture is made of.

#include "material.slang"
#include "scene.slang"

// Read through a device address; mirrors the test's `ProbeParams` (144 bytes).
struct ProbeParams {
  float4 camera;  // xyz the eye, as ResolveParams::camera
  column_major float4x4 view_proj;
  uint64_t visibility;  // uint64_t[width * height], as the rasterizer or the ray path wrote it
  uint64_t clusters;    // ClusterDesc[]
  uint64_t mesh;        // MeshDesc[]
  uint64_t triangles;   // uint[]: packed local indices
  uint64_t instances;   // InstanceDesc[]: one, the scene's
  uint64_t attributes;  // VertexAttributes[]
  uint64_t out;         // float4[10 * width * height]
  uint width;
  uint height;
};

struct ProbePush {
  uint64_t params;
};

[[vk::push_constant]] ConstantBuffer<ProbePush> g_push;

[shader("compute")]
[numthreads(8, 8, 1)]
void probe_main(uint3 id : SV_DispatchThreadID) {
  ProbeParams* params = (ProbeParams*)g_push.params;
  if (id.x >= params->width || id.y >= params->height) return;
  const uint pixel = id.y * params->width + id.x;
  float4* out = (float4*)params->out + 10u * pixel;
  const uint64_t word = ((uint64_t*)params->visibility)[pixel];
  if (word == 0) {
    for (uint k = 0; k < 10; ++k)
      out[k] = float4(0.0, 0.0, 0.0, 0.0);
    return;
  }
  // One instance of one mesh: the id's pair is the cluster, as fs_resolve reads it through a null
  // pair table and a null visible list.
  const uint id_bits = uint(word & 0xffffffffu);
  const uint cluster = id_bits >> 8;
  const uint triangle = id_bits & 0xffu;
  SceneGeometry geo;
  geo.clusters = params->clusters;
  geo.mesh = params->mesh;
  geo.triangles = params->triangles;
  geo.instances = params->instances;
  geo.attributes = params->attributes;
  geo.materials = 0;
  geo.cluster_materials = 0;
  geo.visible = 0;
  geo.normal_pool = 0;
  geo.extra = 0;
  geo.extra_vertices = 0;
  geo.eye = load_eye(0);  // the probe works in the world's own frame: its cases are by the origin
  const InstanceDesc instance = ((InstanceDesc*)params->instances)[0];
  const float2 center = float2(id.xy) + 0.5;
  const TriangleFetch tri = fetch_triangle(geo, instance, 0u, cluster, triangle);
  const ScreenBarycentrics sb =
      screen_barycentrics(tri, center, params->view_proj, params->camera.xyz, params->width,
                          params->height);
  // As fs_resolve calls them since R148: the reconstruction keeps its triangle and barycentrics,
  // and the derivatives are taken from the kept pair.
  float3 from_eye;
  TriangleFetch kept;
  ScreenBarycentrics at;
  const Surface s = reconstruct_screen_kept(geo, instance, 0u, cluster, triangle, center,
                                            params->view_proj, params->camera.xyz, params->width,
                                            params->height, from_eye, kept, at);
  float2 duv_dx;
  float2 duv_dy;
  screen_uv_gradients_at(geo, kept, at, duv_dx, duv_dy);
  float3 dp_dx;
  float3 dp_dy;
  screen_position_gradients_at(kept, at, dp_dx, dp_dy);
  // And the forms a caller with one use takes, which fetch and project for themselves: the same
  // bits, or the kept pair is not the pixel's (out[3].z says so: 1 where every number agrees).
  float3 own_from_eye;
  const Surface own = reconstruct_screen(geo, instance, 0u, cluster, triangle, center,
                                         params->view_proj, params->camera.xyz, params->width,
                                         params->height, own_from_eye);
  float2 own_duv_dx;
  float2 own_duv_dy;
  screen_uv_gradients(geo, tri, center, params->view_proj, params->camera.xyz, params->width,
                      params->height, own_duv_dx, own_duv_dy);
  float3 own_dp_dx;
  float3 own_dp_dy;
  screen_position_gradients(tri, center, params->view_proj, params->camera.xyz, params->width,
                            params->height, own_dp_dx, own_dp_dy);
  const bool same = all(asuint(own.position) == asuint(s.position)) &&
                    all(asuint(own.uv) == asuint(s.uv)) &&
                    all(asuint(own.normal) == asuint(s.normal)) &&
                    all(asuint(own_from_eye) == asuint(from_eye)) &&
                    all(asuint(own_duv_dx) == asuint(duv_dx)) &&
                    all(asuint(own_duv_dy) == asuint(duv_dy)) &&
                    all(asuint(own_dp_dx) == asuint(dp_dx)) &&
                    all(asuint(own_dp_dy) == asuint(dp_dy)) &&
                    all(asuint(at.b) == asuint(sb.b));
  out[0] = float4(sb.b, 1.0);
  out[1] = float4(s.position, float(triangle));
  out[2] = float4(s.uv, duv_dx);
  out[3] = float4(duv_dy, same ? 1.0 : 0.0, 0.0);
  out[4] = float4(dp_dx, 0.0);
  out[5] = float4(dp_dy, 0.0);
  // The view vector fs_resolve shades with, from the point less the eye.
  out[6] = float4(normalize(-from_eye), 0.0);
  // The corners as the shader fetched them, which the test's reference is made from, so that a
  // corner a float's step from where the CPU would have put it is not counted against the rest.
  for (uint k = 0; k < 3; ++k)
    out[7 + k] = float4(tri.p[k], 0.0);
}

// Where `fetch_triangle` takes a triangle's positions for an entry of the caller's choosing
// (tests/cached_hit_tests.cpp; R583): a hit on the resident cache's structures comes back marked and
// has no block in the pool's table. Mirrors the test's `CachedHitParams` (56 bytes).
struct CachedHitParams {
  uint64_t clusters;   // ClusterDesc[1]
  uint64_t mesh;       // MeshDesc[1]
  uint64_t triangles;  // uint[1]
  uint64_t instances;  // InstanceDesc[1], with a deform record
  uint64_t out;        // uint4[4]
  uint entry;
  uint where;  // 1: only how far from the table's start its word `entry` lies, and nothing is read
  uint2 pad;
};

[shader("compute")]
[numthreads(1, 1, 1)]
void cached_hit_main() {
  CachedHitParams* params = (CachedHitParams*)g_push.params;
  uint4* out = (uint4*)params->out;
  if (params->where != 0) {
    // The address the device makes of `slots[entry]`, by the same arithmetic `deform_base` indexes
    // with. An index with its top bit set may be taken as signed or not, and nothing in the source
    // says which; the test moves the table by this many bytes, so that the word is in bounds.
    uint* slots = (uint*)((MeshDesc*)params->mesh)[0].deform_slots;
    const uint64_t offset = uint64_t(&slots[params->entry]) - uint64_t(slots);
    out[0] = uint4(uint(offset & 0xffffffffu), uint(offset >> 32), 0u, 0u);
    return;
  }
  SceneGeometry geo = (SceneGeometry)0;
  geo.clusters = params->clusters;
  geo.mesh = params->mesh;
  geo.triangles = params->triangles;
  geo.instances = params->instances;
  geo.eye = load_eye(0);
  const InstanceDesc instance = ((InstanceDesc*)params->instances)[0];
  const TriangleFetch tri = fetch_triangle(geo, instance, params->entry, 0u, 0u);
  for (uint k = 0; k < 3; ++k)
    out[k] = uint4(asuint(tri.in_mesh[k]), 0u);
  out[3] = uint4(tri.pool_base, 0u, 0u, 0u);
}

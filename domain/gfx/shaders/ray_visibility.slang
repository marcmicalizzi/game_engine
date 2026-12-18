// Primary visibility by ray query (docs/plan/04-renderer.md §4.4; experiment E2's image match):
// one ray per pixel center through the same view-projection the rasterizer used, against a
// top-level structure with one instance per scene instance whose bottom level has one geometry
// per visible cluster of that instance, so a hit's GeometryIndex is the **visible index** of the
// pair and PrimitiveIndex the triangle. The output is the visibility buffer's 64-bit word
// (reversed-Z depth bits << 32 | pair << 8 | triangle), so the raster and ray-traced pictures
// compare word for word: the entry leads to the {instance, cluster} and so to the scene's pair,
// which is what every rasterizer writes (scene.slang, `pair_of`). On the cluster path each CLAS
// record carries its base geometry index, which is already the visible index; on the KHR path the
// geometries of a bottom-level structure start at 0, so `instance_base[InstanceID()]` shifts
// them. Empty pixels write 0.
//
// **The tie rule** (docs/subsystems/gfx.md): the rasterizers settle two surfaces at exactly one
// depth with the 64-bit atomic max, so the larger (pair, triangle) wins. A ray query settles them by
// traversal order — the first of the two hits the traversal meets is committed and the second is
// not closer — and that order is the acceleration structure's. So once the closest hit is known the
// pass looks again over exactly that distance with every candidate reported, and keeps the larger
// key, which is the rasterizers' answer. The second look is bounded by the hit itself: only boxes
// that contain the hit point are entered, and on a surface with nothing coincident it finds the
// one triangle it already has.
//
// **Why two traversals and not one** (docs/experiments/visible-order.md). The second look is a
// second descent per hit pixel, which cost the heightfield's trace pass 71-74% on the RTX 5090 and
// the helmet grid's 7-10%. One traversal with every candidate forced non-opaque and the loop
// committing the nearest itself was 16% — and wrong: a commit shrinks the ray to *exclude* its own
// distance on that driver, so a coincident candidate met after the first is never reported and
// the traversal order decides again (the tie case lost all 2,857 pixels). The same loop without
// committing is correct but reports everything behind the surface too: 52-56% on the heightfield
// and 26-51% on the helmet grid, and it grows with the depth complexity a ray passes through,
// where the second look's cost is bounded by one descent to one point.

#include "alpha_mask.slang"
#include "scene.slang"
#include "view_ray.slang"

[[vk::binding(3, 0)]] RaytracingAccelerationStructure g_scenes[];

// Read through a device address; mirrors gfx::RayVisibilityParams (272 bytes).
struct RayVisibilityParams {
  column_major float4x4 view_proj;
  column_major float4x4 clip_to_ray;  // clip to the world direction of the eye's ray (view_ray.slang)
  float4 camera;    // xyz position
  uint64_t output;         // uint64_t[width * height]
  uint64_t instance_base;  // uint[instance_count]: the visible index of each instance's first
                           // geometry; 0 when GeometryIndex is already the visible index
  uint width;
  uint height;
  uint scene;        // bindless slot of the top-level structure
  uint caster_base;  // the first shadow caster's visible entry; ~0 when there are none
  uint64_t visible;    // uint2[]: {instance, cluster} per entry; 0 is {0, entry}
  uint64_t instances;  // InstanceDesc[]
  uint64_t meshes;     // MeshDesc[]
  uint64_t triangles;  // uint[]: packed local indices, for a masked candidate's UV
  uint64_t clusters;   // ClusterDesc[]
  uint64_t hit_entries;
  MaskTables masks;    // 0: no alpha-tested material (renderer.md, "Alpha-tested geometry")
  uint flags;          // k_no_tie_scan, below; 0 is the tie rule
  uint pad;
  uint64_t tie_counts;  // uint[k_tie_count_words] for this view (R298); 0: not counted
};

// gfx::k_ray_visibility_no_tie_scan: trace no second look (R293, a wrong tie for measurement).
static const uint k_no_tie_scan = 1u;
// gfx::k_tie_count_*: the count's words (R298; `trace_count_main`).
static const uint k_tie_count_hits = 0u;
static const uint k_tie_count_changed = 1u;
static const uint k_tie_count_changed_same_cluster = 2u;

struct RayPush {
  uint64_t params;
};

[[vk::push_constant]] ConstantBuffer<RayPush> g_push;

// The visible entry a hit names, or for a hit on a rigid form's static structure the cluster's
// index within its mesh (renderer.md, "Static structures for rigid forms").
uint hit_entry(RayVisibilityParams* params, uint geometry, uint instance_id) {
  if (params->instance_base == 0) return geometry;
  uint* base = (uint*)params->instance_base;
  return geometry + base[instance_id];  // the scene instance
}

// The {instance, cluster} a hit names (scene.slang, `hit_pair`), and whether it is a shadow caster:
// an entry of the casters' run, which a static structure has none of.
uint2 hit_of(RayVisibilityParams* params, uint geometry, uint instance_id, out bool caster) {
  bool is_static = false;
  const uint entry = hit_visible_entry(params->hit_entries, params->instances,
                                       hit_entry(params, geometry, instance_id), instance_id);
  const uint2 pair =
      hit_pair(params->visible, params->instances, params->meshes, entry, instance_id, is_static);
  // A cached structure says by its own index whether it is a caster's (scene.slang,
  // `hit_cached_caster`); a static one is never one.
  caster = is_static ? hit_cached_caster(entry) : entry >= params->caster_base;
  return pair;
}

// The id a hit writes: the scene's pair of its {instance, cluster}, and the triangle.
uint hit_key(RayVisibilityParams* params, uint2 pair, uint primitive) {
  InstanceDesc* instances = (InstanceDesc*)params->instances;
  const InstanceDesc instance = instances[pair.x];
  MeshDesc* meshes = (MeshDesc*)params->meshes;
  return (pair_of(instance, meshes[instance.mesh], pair.y) << 8) | (primitive & 0xff);
}

// The loop's rule for a non-opaque candidate of a drawn entry: its mask, if its pair has one.
bool candidate_passes(RayVisibilityParams* params, uint2 pair, uint primitive, float2 barycentrics,
                      uint2 pixel) {
  InstanceDesc* instances = (InstanceDesc*)params->instances;
  const InstanceDesc instance = instances[pair.x];
  MeshDesc* meshes = (MeshDesc*)params->meshes;
  return candidate_keeps(params->masks, params->clusters, params->triangles, instance, pair.y,
                         primitive, barycentrics, pair_of(instance, meshes[instance.mesh], pair.y),
                         pixel);
}

// One count word, added once per wave: `n` lanes of it said yes.
void add_count(RayVisibilityParams* params, uint word, bool yes) {
  const uint n = WaveActiveCountBits(yes);
  if (WaveIsFirstLane() && n != 0u) {
    Atomic<uint>* counts = (Atomic<uint>*)params->tie_counts;
    counts[word].add(n);
  }
}

// The pass's body, once. `counting` is a constant in each entry point below, so `trace_main`
// compiles to the rule alone, as before R298, and the count's work exists only in
// `trace_count_main`, the pipeline of a renderer made with `renderer.trace.tie_count`.
[ForceInline]
void trace_pixel(uint3 id, bool counting) {
  RayVisibilityParams* params = (RayVisibilityParams*)g_push.params;
  if (id.x >= params->width || id.y >= params->height) return;
  // Pixel center to clip space: row 0 is the top of the image, clip y points up.
  const float2 ndc = float2((float(id.x) + 0.5) / float(params->width) * 2.0 - 1.0,
                            1.0 - (float(id.y) + 0.5) / float(params->height) * 2.0);
  // The direction from the camera's rotation and projection alone, never a world point less the
  // eye, which far from the origin turned every ray by a pixel or more (view_ray.slang).
  const float3 origin = params->camera.xyz;
  const float3 direction = view_ray_direction(params->clip_to_ray, ndc);

  RayDesc ray;
  ray.Origin = origin;
  ray.Direction = direction;
  ray.TMin = 0.0;
  ray.TMax = 1e30;
  // Everything the picture draws is built opaque. The one non-opaque geometry is a **shadow
  // caster**: a cluster the cull pass's cone test kept out of the picture but not out of the
  // shadows (clas_records.slang). Culling non-opaque geometry is what keeps it out of this ray,
  // so the traced picture stays the rasterized one word for word.
  //
  // **An alpha-tested cluster is non-opaque too** (renderer.md, "Alpha-tested geometry"), so a
  // frame with one cannot cull non-opaque geometry: it traces with no flag and decides each
  // non-opaque candidate in the loop — a caster's entry is left out, as the flag left it out, and a
  // masked pair is committed where its mask keeps the hit (`candidate_keeps`). A frame without
  // masks takes the culled query it always took.
  //
  // These are the camera's rays, so they trace with every bit of the top-level mask but the caster
  // bit (`k_ray_mask_camera`; gfx.md, "The ray mask"): an instance the caster policy keeps from
  // every light's ray is still the picture's (R110), and a caster's own record, which carries the
  // caster bit alone, is never entered (R140; renderer.md, "The casters in instances of their
  // own"). With casters in records of their own the `caster` tests below never fire; they stay
  // for a frame whose casters share their instance's structure.
  const bool masked_frame = params->masks.materials != 0;
  bool hit = false;
  float t = 0.0;
  uint key = 0;
  if (!masked_frame) {
    RayQuery<RAY_FLAG_CULL_NON_OPAQUE> query;
    query.TraceRayInline(g_scenes[params->scene], RAY_FLAG_CULL_NON_OPAQUE, k_ray_mask_camera, ray);
    while (query.Proceed()) {
    }
    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
      hit = true;
      t = query.CommittedRayT();
      bool caster = false;
      key = hit_key(params,
                    hit_of(params, query.CommittedGeometryIndex(), query.CommittedInstanceID(),
                           caster),
                    query.CommittedPrimitiveIndex());
    }
  } else {
    RayQuery<RAY_FLAG_NONE> query;
    query.TraceRayInline(g_scenes[params->scene], RAY_FLAG_NONE, k_ray_mask_camera, ray);
    while (query.Proceed()) {
      if (query.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE) continue;
      bool caster = false;
      const uint2 entry =
          hit_of(params, query.CandidateGeometryIndex(), query.CandidateInstanceID(), caster);
      if (caster) continue;
      if (candidate_passes(params, entry, query.CandidatePrimitiveIndex(),
                           query.CandidateTriangleBarycentrics(), id.xy)) {
        query.CommitNonOpaqueTriangleHit();
      }
    }
    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
      hit = true;
      t = query.CommittedRayT();
      bool caster = false;
      key = hit_key(params,
                    hit_of(params, query.CommittedGeometryIndex(), query.CommittedInstanceID(),
                           caster),
                    query.CommittedPrimitiveIndex());
    }
  }

  uint64_t value = 0;
  if (hit) {
    const float3 p = origin + direction * t;
    const float4 clip = mul(params->view_proj, float4(p, 1.0));
    const float depth = clip.z / clip.w;  // what the rasterizer's SV_Position.z holds
    // `renderer.trace.tie_scan=false` (R293): the first query's own answer, a wrong tie by
    // design, to measure what the second look costs and how many pixels it changes.
    if ((params->flags & k_no_tie_scan) != 0) {
      uint64_t* direct = (uint64_t*)params->output;
      direct[id.y * params->width + id.x] = (uint64_t(asuint(depth)) << 32) | uint64_t(key);
      return;
    }
    // The second look, at exactly the committed distance (the interval is widened by an ulp's
    // worth each way so that an implementation whose bounds are exclusive still reports it, and
    // the candidates are then held to the distance exactly). Forcing every candidate non-opaque is
    // what makes the traversal report them rather than commit one; it also reports the shadow
    // casters the first query culled, which the entry range leaves out again.
    const uint first_key = key;  // R298's count: what the second look changed
    RayDesc tie = ray;
    tie.TMin = t * 0.999999;
    tie.TMax = t * 1.000001;
    RayQuery<RAY_FLAG_FORCE_NON_OPAQUE> scan;
    scan.TraceRayInline(g_scenes[params->scene], RAY_FLAG_FORCE_NON_OPAQUE, k_ray_mask_camera, tie);
    while (scan.Proceed()) {
      if (scan.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE) continue;
      if (scan.CandidateTriangleRayT() != t) continue;
      bool caster = false;
      const uint2 entry =
          hit_of(params, scan.CandidateGeometryIndex(), scan.CandidateInstanceID(), caster);
      if (caster) continue;
      // A masked candidate the mask cuts away is not a surface at this distance.
      if (masked_frame && !candidate_passes(params, entry, scan.CandidatePrimitiveIndex(),
                                            scan.CandidateTriangleBarycentrics(), id.xy)) {
        continue;
      }
      key = max(key, hit_key(params, entry, scan.CandidatePrimitiveIndex()));
    }
    if (counting) {
      add_count(params, k_tie_count_hits, true);
      add_count(params, k_tie_count_changed, key != first_key);
      add_count(params, k_tie_count_changed_same_cluster,
                key != first_key && (key >> 8) == (first_key >> 8));
    }
    value = (uint64_t(asuint(depth)) << 32) | uint64_t(key);
  }
  uint64_t* output = (uint64_t*)params->output;
  output[id.y * params->width + id.x] = value;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void trace_main(uint3 id : SV_DispatchThreadID) {
  trace_pixel(id, false);
}

// R298: the same pass with every second look counted (`renderer.trace.tie_count`).
[shader("compute")]
[numthreads(8, 8, 1)]
void trace_count_main(uint3 id : SV_DispatchThreadID) {
  trace_pixel(id, true);
}

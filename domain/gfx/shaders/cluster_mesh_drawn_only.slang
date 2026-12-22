// The mesh-shader rasterizer over the entries of a traced frame that no ray draws (roadmap R226,
// `renderer.trace.raster_drawn_only`; docs/subsystems/renderer.md, "Drawn-only instances by the
// rasterizer in a traced frame").
//
// Under `--raster rt` an instance the caster policy leaves untraced is in the frame's structures
// for the camera's rays alone: its top-level mask has no caster bit, so no light's ray meets it
// (gfx.md, "The ray mask"). With the switch on, the records pass leaves such an instance out, as it
// does in a frame whose picture is rasterized (clas_records.slang, `untraced_drawn`), and this
// module draws it instead: the same run of the visible list the trace's structures were built
// from, one workgroup an entry, after the trace has written every word of the visibility buffer.
// A workgroup whose instance the rays drew emits nothing.
//
// **Which entries.** Exactly those the frame's structures do not hold for a camera ray: the
// instance is flagged `k_instance_untraced` and is not a rigid form with a static structure
// (`k_instance_static_rt`), whose top-level record names that structure whatever the records pass
// did, so the rays still draw it. The rule reads two flags of the instance and nothing of what
// generated it.
//
// **What it writes** is cluster_mesh.slang's word, by its fragment stages (`fs_visibility` and
// `fs_visibility_masked`, compiled into this module by the include): reversed-Z depth, pair and
// triangle folded into 64 bits and kept by atomic max, so over the trace's word the nearer surface
// wins and at equal depth bits the larger (pair, triangle). The two writers' depths come from two
// arithmetics, the ray's from its hit distance and this one's from the rasterizer's interpolation
// (and for a rigid mesh from two sets of positions, the floats under the rays and the 16-bit grid
// here), so a surface of each within that difference of the other is not a tie the buffer sees:
// renderer.md states the bound and the cases count it. **A masked entry keeps the rasterizer's
// mask**, the quad's level of its texture (`mask_keeps`), where the traced frame keeps level 0
// (`mask_keeps_level0`), so its cut-out edge is the rasterized frame's and no such count bounds it.
//
// **A module of its own, and no line of cluster_mesh.slang changed**, so every module the default
// frame draws with is compiled from the sources it was compiled from: the switch off costs the
// default path nothing, by construction. The mesh stages below repeat `mesh_main` and
// `mesh_main_masked` with one more term in `keep`; a change to either there is made here too, and
// the renderer's case that holds the mixed frame to the hardware rasterizer's words says so if it
// is not (raster_drawn_only_tests.cpp).

#include "cluster_mesh.slang"

// The entry is the rasterizer's in a traced frame: untraced, and not a static form's.
bool drawn_only_instance(InstanceDesc instance) {
  return (instance.flags & (k_instance_untraced | k_instance_static_rt)) == k_instance_untraced;
}

[shader("mesh")]
[outputtopology("triangle")]
[numthreads(128, 1, 1)]
void mesh_drawn_only_main(uint3 group_thread : SV_GroupThreadID, uint3 group : SV_GroupID,
                          out vertices MeshVertex verts[k_max_vertices],
                          out indices uint3 tris[k_max_triangles],
                          out primitives MeshPrimitive prims[k_max_triangles]) {
  const uint local = group.x;
  const uint visible_index = g_params.visible_offset + local;
  const uint2 entry = visible_entry(g_params.visible, local);
  InstanceDesc* instances = (InstanceDesc*)g_params.instances;
  const InstanceDesc instance = instances[entry.x];
  const uint cluster_id = entry.y;
  ClusterDesc* clusters = (ClusterDesc*)g_params.clusters;
  const ClusterDesc cluster = clusters[cluster_id];
  const FrameEye eye = load_eye(g_params.eye);
  // An alpha-tested pair is the masked variant's, below, as it is mesh_main_masked's.
  const bool keep = drawn_only_instance(instance) &&
                    !pair_masked(load_mask_tables(g_params.eye, eye), instance, cluster_id);
  const uint vertex_count = keep ? cluster.vertex_count : 0u;
  const uint triangle_count = keep ? cluster.triangle_count : 0u;
  SetMeshOutputCounts(vertex_count, triangle_count);

  const uint t = group_thread.x;
  if (t < vertex_count) {
    MeshDesc* meshes = (MeshDesc*)g_params.mesh;
    const MeshDesc mesh = meshes[instance.mesh];
    // The entry's own block of the frame's pool, by its index in the whole list: the run is the
    // trace's, so the block is the one the pool pass filled for it (scene.slang, `deform_base`).
    const uint base = deform_base(mesh, instance, visible_index);
    const float3 p = load_position(mesh, base, cluster.vertex_offset, t);
    const float3 from_eye = instance_from_eye(instance, eye);
    const float3 q = instance_point(instance, from_eye, p);
    verts[t].position = mul(g_params.view_proj, float4(q, 1.0));
    verts[t].pair = pair_of(instance, mesh, cluster_id);
    verts[t].cluster_id = cluster_id;
  }
  if (t < triangle_count) {
    uint* triangles = (uint*)g_params.triangles;
    const uint packed = triangles[cluster.triangle_offset + t];
    tris[t] = uint3(packed & 0xff, (packed >> 8) & 0xff, (packed >> 16) & 0xff);
    prims[t].primitive_id = t;
  }
}

// The alpha-tested pairs of the same entries, for `fs_visibility_masked`.
[shader("mesh")]
[outputtopology("triangle")]
[numthreads(128, 1, 1)]
void mesh_drawn_only_main_masked(uint3 group_thread : SV_GroupThreadID, uint3 group : SV_GroupID,
                                 out vertices MaskedMeshVertex verts[k_max_vertices],
                                 out indices uint3 tris[k_max_triangles],
                                 out primitives MeshPrimitive prims[k_max_triangles]) {
  const uint local = group.x;
  const uint visible_index = g_params.visible_offset + local;
  const uint2 entry = visible_entry(g_params.visible, local);
  InstanceDesc* instances = (InstanceDesc*)g_params.instances;
  const InstanceDesc instance = instances[entry.x];
  const uint cluster_id = entry.y;
  ClusterDesc* clusters = (ClusterDesc*)g_params.clusters;
  const ClusterDesc cluster = clusters[cluster_id];
  const FrameEye eye = load_eye(g_params.eye);
  const MaskTables masks = load_mask_tables(g_params.eye, eye);
  const bool keep = drawn_only_instance(instance) && pair_masked(masks, instance, cluster_id);
  const uint vertex_count = keep ? cluster.vertex_count : 0u;
  const uint triangle_count = keep ? cluster.triangle_count : 0u;
  SetMeshOutputCounts(vertex_count, triangle_count);

  const uint t = group_thread.x;
  if (t < vertex_count) {
    MeshDesc* meshes = (MeshDesc*)g_params.mesh;
    const MeshDesc mesh = meshes[instance.mesh];
    const uint base = deform_base(mesh, instance, visible_index);
    const float3 p = load_position(mesh, base, cluster.vertex_offset, t);
    const float3 q = instance_point(instance, instance_from_eye(instance, eye), p);
    verts[t].position = mul(g_params.view_proj, float4(q, 1.0));
    verts[t].pair = pair_of(instance, mesh, cluster_id);
    verts[t].material = pair_material(masks, instance, cluster_id);
    verts[t].uv = vertex_uv(masks, cluster.vertex_offset + t);
  }
  if (t < triangle_count) {
    uint* triangles = (uint*)g_params.triangles;
    const uint packed = triangles[cluster.triangle_offset + t];
    tris[t] = uint3(packed & 0xff, (packed >> 8) & 0xff, (packed >> 16) & 0xff);
    prims[t].primitive_id = t;
  }
}

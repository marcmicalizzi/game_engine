#pragma once

// **A reflection's far field** (docs/experiments/reflection-reach.md, "The far field"; roadmap
// R260, R257's stage A).
//
// A smooth surface's reflection ray meets the frame's own structures: its cut, its casters and the
// eye's shell (surface_reflect.h). What stands past the shell outside every view is in none of
// them, so a pane shows the sky where a tower stands behind the eye, and what it shows follows
// where the camera looks — the owner's "reflections show a lot of loading still". The far field is
// a second top-level structure that is not the frame's cut: **every rigid instance of a scene read
// whole, at one coarse cut of its mesh**, built once at load (a cluster structure a cluster of the
// cut, one bottom-level structure a mesh shared by all its instances, as R242 asks), its top level
// rebuilt each frame from the eye only because its transforms are measured from the eye (ADR-0053).
//
// **The hand-off is by distance along the ray** (Lumen's far field; surface_reflect.slang,
// `surface_far`): inside the eye's shell the frame's structures answer, past it the far field, so
// no building is half of each, and a far hit wins only where it is nearer than the frame's and is
// another instance (the frame's finer copy is kept wherever it holds one). A far hit decodes as a
// cached structure's does (geometry index = cluster within its mesh | bit 23; scene.slang,
// `hit_visible_entry`), so its material is the pixel's own table's and its normal the coarse
// cluster's own vertices'.
//
// **Behind switches, off** (the owner, 2026-11-29: the four decisions are judged by walking it):
// `renderer.reflect.far` 0 builds nothing, keeps nothing resident and changes no pipeline, and so
// does a scene with no material that may reflect. Its four decisions, read at load but the sun's
// and the reach, which a frame reads:
//   renderer.reflect.far_reach_m  how far along a reflection's ray the far field answers
//   renderer.reflect.far_error_m  how coarse a thing it may show: the cut's mesh-space error
//   renderer.reflect.far_mib      the memory it may hold; the smallest meshes are left out first
//   renderer.reflect.far_sun      whether a far hit's sun ray traces the far field (else
//   unshadowed)

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/gfx/acceleration.h>
#include <domain/gfx/cluster_acceleration.h>
#include <domain/gfx/cluster_cull.h>
#include <domain/gfx/gpu_timer.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/render_graph.h>
#include <domain/gfx/resources.h>
#include <domain/gfx/visibility_resolve.h>

namespace engine::renderer {

// The tunables, as one read.
struct ReflectFarSettings {
  bool on = false;     // renderer.reflect.far
  f32 reach_m = 0.0f;  // renderer.reflect.far_reach_m
  f32 error_m = 0.0f;  // renderer.reflect.far_error_m
  u32 mib = 0;         // renderer.reflect.far_mib (0: no ceiling)
  bool sun = false;    // renderer.reflect.far_sun
};
ReflectFarSettings reflect_far_settings() noexcept;

// Bytes a far cluster is counted at against `mib` before the build: the packed static forms'
// measured 1.6 KB a cluster with their tables (renderer.md, "Static structures for rigid forms").
// The build reports what the set really holds.
inline constexpr u64 k_reflect_far_cluster_estimate = 1600;

// The least distance from its pane at which a far hit may answer, for a cut of mesh-space error
// `error_m`: four errors and never under half a metre. Along the ray that is too little at a
// grazing angle (four errors climb one error only above asin(1/4) = 14.5 degrees), so the resolve
// divides it by the ray's sine over the pane's plane, floored at 0.1 (surface_reflect.slang,
// `surface_far`): the margin then climbs four errors at any angle over 5.7 degrees and one error
// down to 1.4; below that a far hit may still be the coarse copy of the pane's own facade
// (reflection-reach.md, "The far field", what the owner will see wrong).
inline f32 reflect_far_self_m(f32 error_m) noexcept {
  const f32 four = 4.0f * error_m;
  return four > 0.5f ? four : 0.5f;
}

// **The cut** of one mesh of `lod` (its clusters [first, first + count)) at mesh-space error
// `error_m`: every cluster whose own error is at most the error and whose parent's is over it, one
// on every path of the DAG (errors grow towards the root), as `geometry::lod_selects` would choose
// with the projection taken out. Appends the clusters' global indices to `out`, in index order.
void reflect_far_cut(const geometry::ClusterLodMesh& lod, u32 first, u32 count, f32 error_m,
                     Vector<u32>& out);

// What the load built (GpuScene::reflect_far), all of it zero for a scene without one.
struct ReflectFar {
  gfx::ClusterSet clas;             // the cut's cluster structures, packed
  gfx::ClusterBlasSet blas;         // one bottom-level structure a far mesh
  gfx::AccelerationStructure tlas;  // a record a scene instance, rebuilt each frame from the eye
  gfx::BufferResource records;      // VkAccelerationStructureInstanceKHR[record_count]
  gfx::BufferResource addresses;    // u64[record_count]: the instance's mesh's structure, or 0
  gfx::BufferResource scratch;      // the top-level build's
  u32 tlas_slot = 0xffffffffu;      // bindless; gfx::BindlessSet::k_invalid_slot when none
  u32 record_count = 0;             // the scene's instance slots at load
  u32 instances = 0;                // of them, the ones the far field holds
  u32 meshes = 0;                   // distinct meshes built
  u32 meshes_left_out = 0;          // rigid meshes the ceiling left out (smallest first)
  u32 clusters = 0;                 // the cut's clusters over every built mesh
  u32 source_clusters = 0;          // those meshes' clusters at their finest level
  u64 bytes = 0;                    // everything above but the per-frame scratch
  f32 error_m = 0.0f;
  bool built() const noexcept { return tlas_slot != 0xffffffffu; }
};

// The frame's half: its top-level records' block for `tlas_references.slang` (the frame's
// instances, its eye, the load's per-instance references), and the resolve's row for a frame whose
// shell is `shell_m` (`gfx::k_shadow_surface_far` and `ResolveParams::far_*`).
gfx::TlasReferenceParams reflect_far_references(const ReflectFar& far, u64 instances,
                                                const gfx::FrameEye& eye) noexcept;
// `shell_m` is the radius of the eye's shell this view's structures were given (the larger of the
// cache's and the reflections'), or 0 when the view got none (its five caster volumes went to the
// lights and the water first): the far field then answers from the pane's own margin.
void set_reflect_far(gfx::ResolveParams& resolve, const ReflectFar& far, f32 shell_m) noexcept;

// **The frame's two far passes** (R260), kept out of `record_frame`: the far top level's records
// from this frame's eye (`refs`, the frame's own `tlas_references` pipeline), then its build, timed
// as "far tlas instances" and "far tlas" (the frame's `gpu_rt` counts both). Its buffers are
// imported as the frame's chain imports its own (every frame in flight shares them); `read_scene`
// declares the scene's tables as the records pass reads them (`user` is its context). The handles
// the resolve reads come back.
struct ReflectFarHandles {
  gfx::RgBuffer tlas;
  gfx::RgBuffer blas;
  gfx::RgBuffer clas;
};
using ReflectFarReadScene = void (*)(void* user, gfx::PassBuilder& b);
ReflectFarHandles add_reflect_far_passes(gfx::RenderGraph& graph, gfx::GpuTimer& timer,
                                         const ReflectFar& far, const gfx::ComputePipeline& refs,
                                         const gfx::TlasReferenceParams& params,
                                         ReflectFarReadScene read_scene, void* user);

}  // namespace engine::renderer

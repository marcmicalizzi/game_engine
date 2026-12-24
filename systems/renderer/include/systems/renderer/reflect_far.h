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
// cut, one bottom-level structure a mesh shared by all its instances, as R242 asks).
//
// **Its top level is measured from the corner of the eye's 64 m cell, and with
// `renderer.reflect.far_keep` kept while that cell and its instances stand** (R276). It was
// measured from the eye itself, so every frame had to write a record and build a structure over
// every instance slot of the scene, whether a pane was in view or not. Nothing in it but the
// transforms depends on the eye, and from the cell's corner those are the same for as long as the
// eye is in the cell. **The rays are moved instead**:
// a far ray's origin, which the frame measures from its eye, is taken to the cell's corner by
// adding the eye's own offset (`far_field_origin`, scene.slang; `reflect_far_ray_origin` here).
// So no shader holds an absolute world position (ADR-0053): the numbers are an eye's place within
// its cell and distances from that cell. A frame that keeps it builds the top level again when the
// eye enters another cell, when an instance the far field holds was written (`ReflectFarTop`), and
// when no built one stands; every other such frame records neither pass.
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
// And whether the top level is kept, `renderer.reflect.far_keep`, **0 until a card has shown that
// the kept one draws what a rebuilt one draws** (R276): 0 builds it every frame, from the same
// corner and the same records, so the two arms trace the same structure.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/math.h>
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
  bool keep = false;   // renderer.reflect.far_keep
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

// **Whether the top level that stands is this frame's** (R276). Three marks and not one, because an
// instance is written between frames, reaches the device's table in a later frame's upload, and
// may be written again after that upload was staged:
//   written  a held instance changed on the CPU since a frame last staged its records
//   due      such a change was staged, so the table the next build reads has it: build
//   standing a build was recorded, from `cell`'s corner
// A mark made after the staging therefore waits, with its record, for the next frame's upload.
struct ReflectFarTop {
  Vec3i cell;             // the cell whose corner the standing structure is measured from
  bool standing = false;  // a structure was built and its frame was not refused
  bool written = false;
  bool due = false;
  u32 builds = 0;  // builds recorded since the load (the tests)

  // This frame staged the written records (`prepare_records`, `prepare_tables`).
  void latch() noexcept {
    due = due || written;
    written = false;
  }
  // This frame's build was recorded, from `eye_cell`'s corner.
  void built(Vec3i eye_cell) noexcept {
    cell = eye_cell;
    standing = true;
    due = false;
    ++builds;
  }
  // The frame that may have built it was refused: what the structure holds is not known, and nor is
  // what the instance table holds, because the refused frame took the writes it staged with it. A
  // dynamic scene's next table set may bring them only when a later frame flips to it, so the next
  // frame that stages anything builds once more as well as the next one.
  void forget() noexcept {
    standing = false;
    written = true;
  }
};
// Whether a frame whose eye is in `eye_cell` builds the top level. `keep`:
// `renderer.reflect.far_keep`.
inline bool reflect_far_rebuild(const ReflectFarTop& top, Vec3i eye_cell, bool keep) noexcept {
  return !keep || !top.standing || top.due || !(top.cell == eye_cell);
}

// What the load built (GpuScene::reflect_far), all of it zero for a scene without one.
struct ReflectFar {
  gfx::ClusterSet clas;             // the cut's cluster structures, packed
  gfx::ClusterBlasSet blas;         // one bottom-level structure a far mesh
  gfx::AccelerationStructure tlas;  // a record a scene instance, from the corner of `top.cell`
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
  ReflectFarTop top;       // whether the top level that stands is a frame's
  Vector<u32> held_slots;  // a bit a slot: the instances it holds, filled at the load
  bool built() const noexcept { return tlas_slot != 0xffffffffu; }
  bool holds(u32 instance) const noexcept {
    return instance < record_count && ((held_slots[instance >> 5] >> (instance & 31u)) & 1u) != 0u;
  }
  // **Every write of an instance's record after the load says so here**
  // (`GpuScene::mark_instance_written`): one compare where there is no far field.
  void note_written(u32 instance) noexcept {
    if (holds(instance)) top.written = true;
  }
};

// **The far field's origin in a frame of eye `eye`**: the corner of the eye's cell, as the eye the
// records pass measures from. All of it but the cell is zero, so an instance's translation is its
// cells' difference times the pitch plus its own offset, rounded once, whatever the eye's offset.
constexpr gfx::FrameEye reflect_far_origin(const gfx::FrameEye& eye) noexcept {
  gfx::FrameEye corner;
  corner.cell = eye.cell;
  return corner;
}
// **A ray's origin taken from the frame's eye to that corner**: `far_field_origin` (scene.slang),
// operation for operation. The offset first and the residual last: the residual is what the offset
// lost to rounding, so adding those two first gives the offset back and loses it.
constexpr Vec3 reflect_far_ray_origin(Vec3 from_eye, const gfx::FrameEye& eye) noexcept {
  return (from_eye + eye.local) + eye.residual;
}

// The frame's half: its top-level records' block for `tlas_references.slang` (the frame's
// instances, the far field's origin for its eye, the load's per-instance references), and the
// resolve's row for a frame whose shell is `shell_m` (`gfx::k_shadow_surface_far` and
// `ResolveParams::far_*`).
gfx::TlasReferenceParams reflect_far_references(const ReflectFar& far, u64 instances,
                                                const gfx::FrameEye& eye) noexcept;
// `shell_m` is the radius of the eye's shell this view's structures were given (the larger of the
// cache's and the reflections'), or 0 when the view got none (its five caster volumes went to the
// lights and the water first): the far field then answers from the pane's own margin.
void set_reflect_far(gfx::ResolveParams& resolve, const ReflectFar& far, f32 shell_m) noexcept;

// **The far field's part of a frame** (R260, R276), kept out of `record_frame`. A frame whose
// standing top level is its own (`reflect_far_rebuild`) records no pass and gets the handles the
// resolve reads. Any other records two: the far top level's records from `params`' corner (`refs`,
// the frame's own `tlas_references` pipeline), then its build, timed as "far tlas instances" and
// "far tlas" (the frame's `gpu_rt` counts both, 0 where neither ran), and the build's recording is
// what makes the structure stand. The buffers are imported as the frame's chain imports its own
// (every frame in flight shares them, so a build waits for the frames before it to have traced);
// `read_scene` declares the scene's tables as the records pass reads them (`user` is its context).
// Nothing is allocated by either kind of frame.
struct ReflectFarHandles {
  gfx::RgBuffer tlas;
  gfx::RgBuffer blas;
  gfx::RgBuffer clas;
};
using ReflectFarReadScene = void (*)(void* user, gfx::PassBuilder& b);
ReflectFarHandles add_reflect_far_passes(gfx::RenderGraph& graph, gfx::GpuTimer& timer,
                                         ReflectFar& far, const gfx::ComputePipeline& refs,
                                         const gfx::TlasReferenceParams& params,
                                         ReflectFarReadScene read_scene, void* user);

}  // namespace engine::renderer

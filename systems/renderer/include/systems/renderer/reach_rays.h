#pragma once

// **The rays of the reach census** (W430; reach_census.h): which clusters a frame's rays hit, asked
// by tracing the frame's own structures again once the frame has completed. The module is the
// reference path tracer's paths with a mark at every hit and no picture
// (domain/gfx/shaders/path_trace_reach.slang): a ray a pixel from the camera, a shadow ray to the
// sun and to each light that reaches the hit, one scattered ray, and its shadow rays.
//
// **It is a second set of rays, not the frame's own.** A mark inside the passes that draw would be
// a store in every module that traces, in every frame; these cost only a frame somebody counts.
// They ask the same structures, and they are not the same set. More than the frame's: the scattered
// ray is traced whatever `renderer.gi.mode` says, in directions drawn afresh, and every light that
// reaches a hit has a shadow ray, where a pixel's are capped (`renderer.shadow.light_rays`). Fewer:
// the world-space cache's own rays, a smooth surface's or water's reflection and refraction as
// passes of their own, and a wet film's are not traced. Under `renderer.shadow.sun_disc` a ray to
// the sun goes to a point of its disc, the whole disc's in a frame that narrows it too. **A shadow ray names the one occluder it
// stopped on**, as the frame's does, not every one along it.
//
// **The frame is traced as it was flown**, where the reference tracer asks for one of its own (no
// cross-fade, every structure: reference.cpp), and that bends the count three ways. In the foliage
// cross-fade both members are in the structures, and these rays have no fade table, so either may
// be marked. An instance the caster policy leaves untraced is in no structure under a rasterized
// picture, nor under `renderer.trace.raster_drawn_only`, so it cannot be hit and the camera's ray
// marks what stands behind it. And what the capacity dropped cannot be hit, which raises what "no
// ray hit": read the count of a frame whose `Stats` shows nothing dropped.
//
// The marks and their read-back are as long as the scene's cluster array and are made again
// whenever its count changes, for a smaller one too; the other buffers are made once.

#include <core/base/macros.h>
#include <core/base/types.h>
#include <domain/gfx/device.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/resources.h>
#include <domain/gfx/shader_library.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene_renderer.h>

#include <span>
#include <string>

namespace engine::renderer {

class ReachRays {
 public:
  ReachRays() noexcept = default;
  ~ReachRays();
  ENGINE_NON_COPYABLE(ReachRays);

  // Whether a frame of `renderer`'s leaves structures these rays can be asked of: the cluster
  // chain, ray queries, and one view. False with the sentence.
  static bool available(const ResolvedSettings& resolved, const gfx::Device& device,
                        std::string* why = nullptr);

  bool create(const gfx::Device& device, GpuScene& scene, SceneRenderer& renderer,
              std::string* error = nullptr);
  void destroy() noexcept;
  bool valid() const noexcept { return device_ != nullptr; }

  // Traces the frame `renderer` has just finished (`render_offscreen`, `capture`), which was
  // `frame`, and reads its marks back. Blocking.
  bool trace(GpuScene& scene, SceneRenderer& renderer, const FrameDesc& frame,
             std::string* error = nullptr);
  // A word a cluster of the device's array, `gfx::k_pt_reach_*` bits, of the last frame traced.
  std::span<const u32> marks() const noexcept {
    return std::span<const u32>(static_cast<const u32*>(staging_.mapped), clusters_);
  }

 private:
  bool fit(u32 clusters, std::string* error);

  const gfx::Device* device_ = nullptr;
  gfx::ShaderLibrary shaders_;
  gfx::ComputePipeline trace_;
  gfx::BufferResource params_;   // a gfx::PathTraceParams and the ground's detail, host-visible
  gfx::BufferResource lights_;   // the frame's leading gfx::ResolveLights, host-visible
  gfx::BufferResource marks_;    // u32 a cluster, device local
  gfx::BufferResource staging_;  // the marks as the host reads them
  u32 clusters_ = 0;
};

// The clusters the device's array holds: the scene's, then a mesh room's and the rings'.
u32 device_cluster_count(const GpuScene& scene) noexcept;

}  // namespace engine::renderer

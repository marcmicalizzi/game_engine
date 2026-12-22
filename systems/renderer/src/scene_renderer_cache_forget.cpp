// **The cluster structure cache forgets a mesh that went with its tile** (roadmap R434;
// docs/subsystems/renderer.md, "A tile's mesh in the cache"): the one pass that does on the card
// what `RtCacheTiles` listed on the CPU since the last frame that used the cache.
//
// **Where it stands in the frame.** Where the cache's buffers are imported, which is before the
// terrain upload. The upload copies the next mesh's clusters into the run this one empties; the
// pass reads no cluster, so what has to hold is that no key is read between the two, and the
// first that reads one is the records chain, after both. The keys, the owners and the counters are
// imported behind the frame before's last use of them (the chain's import, renderer.md, "The
// frames in flight share the chain"), as the eviction's writes are, and a slot freed here is built
// again behind the same barrier an evicted one is.
//
// **What it writes**, on the one frame after a commit that changed a mesh the cache serves: of a
// retired run every key that is not empty, at most four words a cluster; for each slot those keys
// held, its owner's word and one step of the occupied count; and one word of the bases for each
// mesh that came or went. It reads each key once, a thread a key. No cluster, no structure, no
// slot's bytes.

#include <core/base/assert.h>
#include <domain/gfx/bindless.h>
#include <domain/gfx/cluster_acceleration.h>
#include <domain/gfx/cluster_cache_forget.h>
#include <domain/gfx/commands.h>
#include <domain/gfx/render_graph.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/rt_cache_tiles.h>
#include <systems/renderer/scene_renderer.h>

#include <algorithm>
#include <shaders/clas_cache_forget.spv.h>

namespace engine::renderer {

namespace {

// clas_cache_forget.slang's `cache_forget_main`, the least `maxComputeWorkGroupCount` a device may
// have, and so the keys of one dispatch.
constexpr u32 k_forget_workgroup = 64;
constexpr u32 k_most_groups = 65535;
constexpr u32 k_most_keys = k_forget_workgroup * k_most_groups;

}  // namespace

void SceneRenderer::add_cache_forget_shader() {
  shaders_.add_embedded("clas_cache_forget", shaders::k_clas_cache_forget_spirv,
                        shaders::k_clas_cache_forget_spirv_size);
}

void SceneRenderer::repeat_cache_forget() noexcept {
  if (RtCacheTiles* const tiles = scene_->rt_cache_tiles()) tiles->repeat();
}

gfx::RgBuffer SceneRenderer::cache_forget(gfx::RgBuffer keys, gfx::RgBuffer owners,
                                          gfx::RgBuffer scratch) {
  const RtCacheTiles::Forgets* forgets = scene_->rt_cache_tiles()->hand();
  if (forgets == nullptr) return {};
  gfx::RenderGraph& graph = *graph_;
  const gfx::RgBuffer bases = graph.import_buffer(
      "cache bases", scene_->rt_cache_buffers.bases,
      gfx::PipelineStage::AccelerationBuild | gfx::PipelineStage::ComputeShader |
          gfx::PipelineStage::FragmentShader,
      gfx::MemoryAccess::MemoryRead | gfx::MemoryAccess::MemoryWrite);
  graph.add_pass(
      "cache forget", gfx::PassKind::Compute,
      [&](gfx::PassBuilder& b) {
        b.write(keys, gfx::Access::ComputeReadWrite);
        b.write(owners, gfx::Access::ComputeReadWrite);
        b.write(scratch, gfx::Access::ComputeReadWrite);
        b.write(bases, gfx::Access::ComputeWrite);
      },
      // The list is the scene's and stands until the next frame or the next commit asks of it.
      [this, forgets](gfx::CommandList cb, gfx::RenderGraph&) {
        const GpuScene::RtCacheBuffers& c = scene_->rt_cache_buffers;
        gfx::ClusterCacheForgetParams params;
        params.bases = c.bases.address;
        params.keys = c.keys.address;
        params.owners = c.owners.address;
        params.scratch = c.scratch.address;
        params.slot_count = scene_->rt_cache_slots();
        params.small_slots = scene_->rt_cache_small_slots();
        // No barrier between the dispatches: the runs are disjoint, a slot has one owner, and the
        // counters are atomic.
        const gfx::ComputePipeline& forget = pipelines_.cache_forget[0];
        if (!forgets->runs.empty()) cb.bind_pipeline(gfx::BindPoint::Compute, forget.pipeline);
        for (const RtCacheTiles::Run& run : forgets->runs) {
          u32 key = run.first * gfx::k_cluster_cache_forms;
          u32 left = run.count * gfx::k_cluster_cache_forms;
          while (left != 0) {
            params.first_key = key;
            params.key_count = std::min(left, k_most_keys);
            cb.push_constants(forget.layout, gfx::ShaderStage::Compute, 0, sizeof(params), &params);
            cb.dispatch((params.key_count + k_forget_workgroup - 1) / k_forget_workgroup, 1, 1);
            key += params.key_count;
            left -= params.key_count;
          }
        }
        const gfx::ComputePipeline& write = pipelines_.cache_forget[1];
        if (!forgets->bases.empty()) cb.bind_pipeline(gfx::BindPoint::Compute, write.pipeline);
        for (u32 first = 0; first < forgets->bases.size();
             first += gfx::k_cluster_cache_base_writes) {
          params.base_count =
              std::min(gfx::k_cluster_cache_base_writes, forgets->bases.size() - first);
          for (u32 i = 0; i < params.base_count; ++i) {
            const RtCacheTiles::Base& base = forgets->bases[first + i];
            params.writes[i] = {base.mesh, base.base};
          }
          cb.push_constants(write.layout, gfx::ShaderStage::Compute, 0, sizeof(params), &params);
          cb.dispatch(1, 1, 1);
        }
      });
  return bases;
}

}  // namespace engine::renderer

// The list between the bounce's two passes (R564, `renderer.gi.split`; renderer.md, "Indirect
// light", "The bounce in two passes"): where a view's block lies in the cache's buffer, the headers
// each step begins with, the second pass, which lights the hits, and the hits lit among the frame's
// counts. The first pass is `record_frame`'s sample pass under another program, and stands there.

#include <domain/gfx/bindless.h>
#include <domain/gfx/commands.h>
#include <domain/gfx/gi_cache.h>
#include <domain/gfx/render_graph.h>
#include <systems/renderer/frame_transfer.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <cstddef>
#include <span>

namespace engine::renderer {

u64 SceneRenderer::gi_hit_block_at(u32 view) const noexcept {
  return gfx::gi_buffer_bytes(gi_count_, resolved_.gi_guide) +
         gfx::gi_hit_block_bytes(resolved_.gi_rays_per_frame) * view;
}

void SceneRenderer::add_gi_list_reset(gfx::RenderGraph& graph, gfx::RgBuffer cache, u32 views) {
  if (!resolved_.gi_split) views = 1;  // R586 without the lists: the one head, for its count
  graph.add_pass(
      "gi hit lists", gfx::PassKind::Transfer,
      [&](gfx::PassBuilder& b) { b.write(cache, gfx::Access::TransferWrite); },
      [this, views](gfx::CommandList cb, gfx::RenderGraph&) {
        gfx::GiHitListHeader header;
        header.capacity = gfx::gi_hit_capacity(resolved_.gi_rays_per_frame);
        header.block_bytes = static_cast<u32>(gfx::gi_hit_block_bytes(resolved_.gi_rays_per_frame));
        for (u32 v = 0; v < views; ++v)
          cb.update_buffer(gi_cache_.buffer, gi_hit_block_at(v), sizeof(header), &header);
        scene_->transfer().add(TransferPath::Params, u64{views} * sizeof(header));  // R227
      });
}

void SceneRenderer::add_gi_hits_pass(gfx::RenderGraph& graph, const GiHitsInputs& in) {
  // What the body keeps: `in` and what it points at are `record_frame`'s, gone when a body runs.
  struct Step {
    u32 views = 0;
    bool last = false;
    gfx::GiStepPush push[k_max_views];
  } kept;
  kept.views = in.views;
  kept.last = in.last;
  for (u32 v = 0; v < in.views; ++v)
    kept.push[v] = {in.params[v], in.step, in.flags | (v << gfx::k_gi_step_view_shift)};
  graph.add_pass(
      in.last ? "gi hits" : "gi preroll hits", gfx::PassKind::Compute,
      [&](gfx::PassBuilder& b) {
        in.reads(in.user, b);
        b.read(in.cache, gfx::Access::IndirectRead);
        b.read(in.cache, gfx::Access::ComputeRead);        // the list, behind the trace's writes
        b.write(in.cache, gfx::Access::ComputeReadWrite);  // last: the fold's barrier
      },
      [this, kept](gfx::CommandList cb, gfx::RenderGraph&) {
        const gfx::ComputePipeline& pass = pipelines_.gi_shade;
        cb.bind_pipeline(gfx::BindPoint::Compute, pass.pipeline);
        scene_->bindless().bind(cb, gfx::BindPoint::Compute);
        if (kept.last) timer_.begin(cb, "gi hits");
        for (u32 v = 0; v < kept.views; ++v) {
          cb.push_constants(pass.layout, gfx::ShaderStage::Compute, 0, sizeof(kept.push[v]),
                            &kept.push[v]);
          cb.dispatch_indirect(gi_cache_.buffer, gi_hit_block_at(v));
        }
        if (kept.last) timer_.end(cb);
      });
}

// The cache's counts as the one copy of a frame with nothing behind the guides takes them, but for
// what the first view's block counted over every view: the hits lit, in the word the fold leaves 0
// (`gfx::k_gi_stat_hits`), and the rays they asked the sky by (R586), in the word behind the
// copy's.
void SceneRenderer::copy_gi_tail_counts(gfx::CommandList cb, gfx::BufferHandle target,
                                        u64 at) const {
  constexpr u64 k_word = sizeof(u32);
  constexpr u64 k_hits = gfx::k_gi_stat_hits * k_word;
  constexpr u64 k_after = k_hits + k_word;
  const u64 head = gi_hit_block_at(0);
  gfx::BufferCopy copies[4];
  u32 count = 0;
  if (resolved_.gi_split) {
    copies[count++] = {0, at, k_hits};
    copies[count++] = {head + offsetof(gfx::GiHitListHeader, lit), at + k_hits, k_word};
    copies[count++] = {k_after, at + k_after, gfx::k_gi_stat_copy_words * k_word - k_after};
  } else {
    copies[count++] = {0, at, gfx::k_gi_stat_copy_words * k_word};
  }
  if (resolved_.gi_hit_sky_ray) {
    copies[count++] = {head + offsetof(gfx::GiHitListHeader, sky_rays),
                       at + gfx::k_gi_stat_sky_rays * k_word, k_word};
  }
  cb.copy_buffer(gi_cache_.buffer, target, std::span<const gfx::BufferCopy>(copies, count));
}

}  // namespace engine::renderer

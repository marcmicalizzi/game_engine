// The list between the bounce's two passes (`renderer.gi.split`; renderer.md, "Indirect light",
// "The bounce in two passes"): where a view's block lies in the cache's buffer, and the headers
// each step begins with. The two passes themselves stand beside the fold, in `record_frame`.

#include <domain/gfx/commands.h>
#include <domain/gfx/gi_cache.h>
#include <domain/gfx/render_graph.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

namespace engine::renderer {

u64 SceneRenderer::gi_hit_block_at(u32 view) const noexcept {
  return gfx::gi_buffer_bytes(gi_count_, resolved_.gi_guide) +
         gfx::gi_hit_block_bytes(resolved_.gi_rays_per_frame) * view;
}

void SceneRenderer::add_gi_list_reset(gfx::RenderGraph& graph, gfx::RgBuffer cache, u32 views) {
  graph.add_pass(
      "gi hit lists", gfx::PassKind::Transfer,
      [&](gfx::PassBuilder& b) { b.write(cache, gfx::Access::TransferWrite); },
      [this, views](gfx::CommandList cb, gfx::RenderGraph&) {
        gfx::GiHitListHeader header;
        header.capacity = gfx::gi_hit_capacity(resolved_.gi_rays_per_frame);
        header.block_bytes =
            static_cast<u32>(gfx::gi_hit_block_bytes(resolved_.gi_rays_per_frame));
        for (u32 v = 0; v < views; ++v)
          cb.update_buffer(gi_cache_.buffer, gi_hit_block_at(v), sizeof(header), &header);
      });
}

}  // namespace engine::renderer

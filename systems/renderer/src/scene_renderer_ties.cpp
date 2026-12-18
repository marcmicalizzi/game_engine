// R298's count, set and read back (primary-rays-second-look.md, "Where a tie can exist"): the ray
// pass adds its counters per wave into words behind each slot's ray parameters, host-visible,
// which the renderer reads when the slot comes around, as the occlusion term's counters are read.
#include <systems/renderer/scene_renderer.h>

#include "renderer_log.h"

#include <domain/gfx/ray_visibility.h>

#include <cstring>

namespace engine::renderer {

u64 SceneRenderer::tie_counts_offset(u32 v) const noexcept {
  return sizeof(gfx::RayVisibilityParams) * u64{view_count()} +
         sizeof(u32) * u64{gfx::k_tie_count_words} * v;
}

void SceneRenderer::set_tie_count(gfx::RayVisibilityParams& ray, u32 slot,
                                  u32 v) const noexcept {
  if (!resolved_.trace_tie_count) return;
  // The count is the rule's picture: it looks again everywhere, whatever `tie_scan` says. The
  // pipeline is `trace_count_main`, chosen when the renderer was made (scene_renderer.cpp).
  ray.flags = 0;
  ray.tie_counts = ray_params_[slot].address + tie_counts_offset(v);
}

void SceneRenderer::fold_tie_counts(u32 slot, u64 frame_index) noexcept {
  if (!resolved_.ray_path || !resolved_.trace_tie_count || ray_params_[slot].mapped == nullptr)
    return;
  for (u32 v = 0; v < view_count(); ++v) {
    auto* words =
        reinterpret_cast<u32*>(static_cast<u8*>(ray_params_[slot].mapped) + tie_counts_offset(v));
    // A frame number in the last word says the words are a frame's: the slot's first use has none.
    if (words[gfx::k_tie_count_frame] != 0) {
      RayTieCounts& t = tie_totals_;
      ++t.frames;
      t.hits += words[gfx::k_tie_count_hits];
      t.changed += words[gfx::k_tie_count_changed];
      t.changed_same_cluster += words[gfx::k_tie_count_changed_same_cluster];
      ENGINE_LOG_INFO(log_renderer, "ray tie counters",
                      log::field("frame", words[gfx::k_tie_count_frame] - 1u),
                      log::field("view", v), log::field("hits", words[gfx::k_tie_count_hits]),
                      log::field("changed", words[gfx::k_tie_count_changed]),
                      log::field("changed_same_cluster",
                                 words[gfx::k_tie_count_changed_same_cluster]));
    }
    std::memset(words, 0, sizeof(u32) * gfx::k_tie_count_words);
    words[gfx::k_tie_count_frame] = static_cast<u32>(frame_index) + 1u;
  }
}

}  // namespace engine::renderer

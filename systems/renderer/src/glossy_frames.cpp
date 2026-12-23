#include <domain/gfx/visibility_resolve.h>
#include <systems/renderer/frame_transfer.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/surface_reflect.h>
#include <systems/renderer/view_set.h>

#include <accumulation_pass.h>
#include <cstddef>
#include <cstring>
#include <glossy_frames.h>
#include <motion_pass.h>

namespace engine::renderer {

namespace {

// A block starts on 16 bytes, as every other block of the buffer does.
constexpr u64 k_block_align = 16;
constexpr u64 aligned(u64 bytes) noexcept {
  return (bytes + k_block_align - 1) & ~(k_block_align - 1);
}

// Whether the frame's resolve can draw the band at all: the pipelines hold its lines only where the
// scene has a material that may reflect, and only the traced modules do.
bool draws_glossy(const ResolvedSettings& resolved, const GpuScene& scene) noexcept {
  return surface_glossy_enabled() && resolved.shadows && !resolved.direct &&
         scene.has_reflective_materials();
}

}  // namespace

u64 glossy_room(u32 views) noexcept {
  if (!surface_glossy_enabled()) return 0;
  return u64{views} * sizeof(gfx::GlossyFrame) + k_block_align;
}

gfx::GlossyHistory glossy_history(const ResolvedSettings& resolved, const ViewSet& views,
                                  const MotionPass* motion, const AccumulationPass* accumulation,
                                  const GpuScene& scene) noexcept {
  gfx::GlossyHistory history;
  if (motion == nullptr || accumulation == nullptr) return history;
  history.accumulates = true;
  history.mean = resolved.accumulation == Accumulation::Mean;
  history.resampled = views.resample();
  history.vectors = resolved.motion_place != MotionPlace::AfterResolve;
  history.witnessed =
      resolved.accumulation_light_follow != 0u || resolved.accumulation_light_moments > 0.0f;
  history.phases = motion->phases();
  history.names = scene.pair_table.address != 0 && !motion->tables_changed();
  history.frames = accumulation->coming();
  history.weight = resolved.accumulation_weight;
  return history;
}

void write_glossy_frames(const gfx::BufferResource& resolves, u64 used, const ViewSet& views,
                         const ResolvedSettings& resolved, const MotionPass* motion,
                         const AccumulationPass* accumulation, const GpuScene& scene,
                         u64 frame_index) noexcept {
  if (!draws_glossy(resolved, scene)) return;
  const u32 count = views.size();
  const u64 offset = aligned(used);
  // The switch turned on after the load, which made no room for the blocks.
  if (resolves.size < offset + u64{count} * sizeof(gfx::GlossyFrame)) return;
  const gfx::GlossyHistory history = glossy_history(resolved, views, motion, accumulation, scene);
  const u32 flags = gfx::glossy_frame_flags(surface_glossy_mode(), history);
  auto* bytes = static_cast<u8*>(resolves.mapped);
  for (u32 v = 0; v < count; ++v) {
    gfx::GlossyFrame block;
    block.flags = flags;
    block.pair_count = scene.pair_count();
    // The accumulation's phase where it runs, so the cycle its mean is over is the sample's; with
    // nothing accumulating, a phase that changes every frame, which only the forced sample reads.
    block.phase = motion != nullptr && resolved.accumulation != Accumulation::Off
                      ? motion->drawn_phase()
                      : static_cast<u32>(frame_index % gfx::k_glossy_forced_phases);
    if ((flags & gfx::k_glossy_tracked) != 0) {
      block.motion = motion->motion_address(v);
      block.prev_visibility = motion->prev_visibility_address(v);
    }
    std::memcpy(bytes + offset + v * sizeof(block), &block, sizeof(block));
    // From the lights, which stand behind the views' blocks, as `light_grid` is.
    const u32 word = static_cast<u32>(offset + v * sizeof(block) -
                                      u64{count} * sizeof(gfx::ResolveParams));
    std::memcpy(bytes + v * sizeof(gfx::ResolveParams) + offsetof(gfx::ResolveParams, glossy_frame),
                &word, sizeof(word));
  }
  scene.transfer().add(TransferPath::Params, u64{count} * sizeof(gfx::GlossyFrame));
}

gfx::RgBuffer read_glossy_frames(gfx::RenderGraph& graph, gfx::PassBuilder& pass,
                                 gfx::RgBuffer motion_words, const ViewSet& views,
                                 const ResolvedSettings& resolved, const MotionPass* motion,
                                 const AccumulationPass* accumulation, const GpuScene& scene) {
  if (!draws_glossy(resolved, scene) || !motion_words.valid()) return {};
  const gfx::GlossyHistory history = glossy_history(resolved, views, motion, accumulation, scene);
  const u32 flags = gfx::glossy_frame_flags(surface_glossy_mode(), history);
  if ((flags & gfx::k_glossy_tracked) == 0) return {};
  pass.read(motion_words, gfx::Access::FragmentRead);
  const gfx::RgBuffer before =
      import_kept(graph, "visibility before", motion->prev_visibility(), true);
  pass.read(before, gfx::Access::FragmentRead);
  return before;
}

}  // namespace engine::renderer

// What the accumulation takes of the device, and whether the card's budget has that much
// (accumulation_need.h, accumulation_off.h; roadmap R495; docs/subsystems/renderer.md, "The budget
// asked first"). Arithmetic: nothing here asks a device or makes anything.
#include <domain/gfx/capture.h>
#include <domain/gfx/device.h>
#include <domain/gfx/motion.h>
#include <systems/renderer/accumulation_off.h>
#include <systems/renderer/frame_pass.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/view_set.h>

#include <accumulation_need.h>
#include <accumulation_pass.h>
#include <algorithm>
#include <motion_pass.h>
#include <sun_alternate.h>

namespace engine::renderer {

AccumulationExtent accumulation_extent(const ViewSet& views) noexcept {
  AccumulationExtent extent;
  extent.source_pixels = views.source_pixels();
  for (u32 v = 0; v < views.size(); ++v)
    extent.sun_words += sun_alternate_words(views[v].source_width, views[v].source_height);
  return extent;
}

AccumulationMemory accumulation_memory(AccumulationPart part,
                                       const AccumulationExtent& extent) noexcept {
  const u64 target = u64{extent.width} * extent.height;
  // A block or a table a frame slot, at a size no extent moves.
  const auto slots = [&extent](const char* name, u64 bytes) {
    return AccumulationMemory{name, bytes, extent.frames_in_flight};
  };
  const auto screen = [](const char* name, u64 bytes, u32 count) {
    return AccumulationMemory{name, bytes, count, true};
  };
  // Of the frame passes' format, four half floats, at the target's size.
  const auto image = [&extent, target](const char* name, u32 count) {
    return AccumulationMemory{name,
                              target * gfx::capture_bytes_per_pixel(k_frame_pass_format),
                              count,
                              true,
                              extent.width,
                              extent.height,
                              k_frame_pass_format};
  };
  switch (part) {
    case AccumulationPart::MotionBlocks:
      return slots("motion blocks", sizeof(gfx::MotionParams) * k_max_views);
    case AccumulationPart::MovedInstances:
      return slots("moved instances", sizeof(gfx::MovedInstance) * k_motion_moved_capacity);
    case AccumulationPart::FreshSlots:
      return slots("fresh slots", u64{GpuScene::TableUpdate::k_fresh_capacity} * 2 * sizeof(u32));
    case AccumulationPart::LastPool:
      return AccumulationMemory{"last frame's pool", extent.pool_bytes,
                                extent.pool_bytes != 0 ? 1u : 0u};
    case AccumulationPart::Motion: return screen("motion", extent.source_pixels * sizeof(u32), 1);
    case AccumulationPart::LastVisibility:
      return screen("last frame's visibility", extent.source_pixels * sizeof(u64), 1);
    case AccumulationPart::LastMotion:
      return screen("last frame's motion", extent.source_pixels * sizeof(u32), 1);
    case AccumulationPart::LastDepth:
      return screen("last frame's depth", extent.source_pixels * sizeof(f32), 1);
    case AccumulationPart::Blocks:
      return slots("accumulation blocks", sizeof(AccumulateParams) * k_max_views);
    case AccumulationPart::Census:
      return slots("accumulation census", k_accumulate_census_words * sizeof(u32));
    case AccumulationPart::Image: return image("accumulated image", 2);
    case AccumulationPart::LightSamples:
      return screen("light samples", target * sizeof(f32), extent.light_samples ? 2u : 0u);
    case AccumulationPart::LightMoments:
      return screen("light moments", target * 2 * sizeof(u32), extent.light_moments ? 1u : 0u);
    case AccumulationPart::SunBlocks: {
      AccumulationMemory blocks = slots("sun blocks", sizeof(SunAlternateParams) * k_max_views);
      if (!extent.sun) blocks.count = 0;
      return blocks;
    }
    case AccumulationPart::SunHistory:
      return screen("sun history", extent.sun_words * sizeof(u32), extent.sun ? 2u : 0u);
    case AccumulationPart::Linear: return image("linear image", extent.linear ? 1u : 0u);
  }
  return AccumulationMemory{};
}

u64 accumulation_need(const AccumulationExtent& extent, bool screen_only) noexcept {
  u64 bytes = 0;
  for (u32 i = 0; i < k_accumulation_parts; ++i) {
    const AccumulationMemory part = accumulation_memory(static_cast<AccumulationPart>(i), extent);
    if (part.screen || !screen_only) bytes += part.bytes * part.count;
  }
  return bytes;
}

const char* accumulation_room_name(AccumulationRoom room) noexcept {
  switch (room) {
    case AccumulationRoom::NotAsked: return "not asked";
    case AccumulationRoom::NotKnown: return "not known";
    case AccumulationRoom::Fits: return "fits";
    case AccumulationRoom::DoesNotFit: return "does not fit";
  }
  return "";
}

AccumulationFit accumulation_room(const gfx::MemoryBudget& budget, u64 needed, u64 given_back,
                                  u64 reserve) noexcept {
  AccumulationFit fit;
  fit.needed = needed;
  // No more is wanted than was held a moment ago: the reserve was there for what else the session
  // makes, and a window made smaller is not the moment to find it.
  fit.reserve = needed > given_back ? reserve : 0;
  // The heap's size is no answer: what other programs hold of it is what is being asked.
  if (!budget.valid || budget.heap_budget_bytes == 0) {
    fit.room = AccumulationRoom::NotKnown;
    return fit;
  }
  const u64 kept = std::min(given_back, budget.heap_free_bytes);
  fit.held = budget.heap_used_bytes - std::min(kept, budget.heap_used_bytes);
  fit.budget = budget.heap_budget_bytes;
  // Taken from the budget and not added up, so no figure is large enough to wrap round to a yes.
  const u64 left = fit.budget - std::min(fit.held, fit.budget);
  const bool fits = needed <= left && fit.reserve <= left - needed && fit.held <= fit.budget;
  fit.room = fits ? AccumulationRoom::Fits : AccumulationRoom::DoesNotFit;
  return fit;
}

}  // namespace engine::renderer

#pragma once

// **What the accumulation takes of the device, said once** (docs/subsystems/renderer.md, "The
// budget asked first"; roadmap R495). Every buffer and image that exists for it alone is a part
// here: its name, its bytes, its format and extent, how many of it there are. The code that makes
// one takes all of that from `accumulation_memory`, and the question the card's budget is asked
// before anything is made (`SceneRenderer::accumulation_fits`) is the sum of the same answers, so
// the sum and what is made cannot part. Numbers alone: no device.
//
// The parts of sampling over time's inputs are among them, because the accumulation makes them
// where nothing else did.

#include <core/base/types.h>
#include <domain/gfx/rhi.h>

namespace engine::renderer {

class ViewSet;

enum class AccumulationPart : u8 {
  // The motion pass's (motion_pass.h).
  MotionBlocks,
  MovedInstances,
  FreshSlots,
  LastPool,
  Motion,
  LastVisibility,
  LastMotion,
  LastDepth,
  // The accumulation's own (accumulation_pass.h).
  Blocks,
  Census,
  Image,
  LightSamples,
  LightMoments,
  // The alternating sun ray's (sun_alternate.h).
  SunBlocks,
  SunHistory,
  // The frame passes' linear image, which the accumulation reads and writes.
  Linear,
};
inline constexpr u32 k_accumulation_parts = static_cast<u32>(AccumulationPart::Linear) + 1;

// What the sizes are a function of. A maker fills what its own parts read.
struct AccumulationExtent {
  u32 width = 0;  // the target's
  u32 height = 0;
  u64 source_pixels = 0;  // the views' visibility buffer's (`ViewSet::source_pixels`)
  u64 sun_words = 0;      // the views' words of one sun history
  u64 pool_bytes = 0;     // the deformed-vertex pool's; 0 in a scene that has none
  u32 frames_in_flight = 0;
  bool light_samples = false;  // `renderer.reconstruction.light_follow`
  bool light_moments = false;  // `renderer.reconstruction.light_moments`
  bool sun = false;            // `renderer.shadow.sun_alternate`, where a sun pass is drawn
  bool linear = false;         // the linear image is not there already
};
// The fields that are the views'.
AccumulationExtent accumulation_extent(const ViewSet& views) noexcept;

// One part: `count` buffers of `bytes` each, or images where `width` is not 0.
struct AccumulationMemory {
  const char* name = nullptr;  // the refusal's (`MemoryRefusal::image`)
  u64 bytes = 0;
  u32 count = 0;        // 0: not made under this extent
  bool screen = false;  // the target's size: given back and made again at a resize
  u32 width = 0;
  u32 height = 0;
  gfx::Format format = gfx::Format::Undefined;
};
AccumulationMemory accumulation_memory(AccumulationPart part,
                                       const AccumulationExtent& extent) noexcept;

// Every part's bytes times its count: all of it, or what a resize makes again.
u64 accumulation_need(const AccumulationExtent& extent, bool screen_only) noexcept;

}  // namespace engine::renderer

#pragma once

// **The sun's ray on alternating pixels, under accumulation** (docs/subsystems/renderer.md, "The
// sun's ray on alternating pixels"; roadmap R162): what `renderer.shadow.sun_alternate` keeps from
// frame to frame, and the block its pass reads (domain/gfx/shaders/sun_alternate.slang). The pass
// takes the sun pass's place, its pipeline's slot and its zone, and writes the same mask, so the
// resolve that reads it is not told.
//
// `SceneRenderer` holds one behind a pointer that is null when the switch is off or refused, so a
// renderer without it makes no buffer and records the sun pass it always did.
//
// A frame's order: `begin` (after `MotionPass::prepare`: whether anything can be carried, each
// view's block, the two histories in the graph), `declare` (the pass's setup) and `block` (its
// body, a view at a time).

#include <domain/gfx/render_graph.h>
#include <systems/renderer/accumulation_off.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/view_set.h>

#include <string>

namespace engine::renderer {

class MotionPass;  // motion_pass.h

// Rows of a workgroup of `sun_alternate_main`, whose 32 columns are a word of the mask: 256 pixels,
// so that the half that trace, packed by the group, should fill whole warps (not measured).
inline constexpr u32 k_sun_alternate_rows = 8;

// **Whose turn it is**: pixel (x, y) traces in the n-th frame since the history began where this
// holds, a checkerboard that swaps its colours every frame. The shader's expression
// (sun_alternate.slang, `sun_alternate_turn`), and a function of these three numbers alone.
constexpr bool sun_alternate_turn(u32 x, u32 y, u64 n) noexcept {
  return ((x + y + static_cast<u32>(n & 1u)) & 1u) == 0u;
}

// Words of one view's history in one frame: two bits a pixel, the plane of pixels whose own ray was
// asked and behind it the plane of those it was blocked for, each in the mask's rows
// (`gfx::sun_pass_words`).
constexpr u64 sun_alternate_words(u32 width, u32 height) noexcept {
  return u64{(width + 31u) / 32u} * height * 2u;
}

// Mirrors sun_alternate.slang's `SunAlternateParams` (tests/size_table.cpp).
struct SunAlternateParams {
  u64 resolve = 0;          // the view's ResolveParams
  u64 was = 0;              // last frame's planes of this view
  u64 now = 0;              // this frame's
  u64 motion = 0;           // the motion pass's vectors
  u64 prev_depth = 0;       // each pixel's point's depth a frame ago
  u64 prev_visibility = 0;  // last frame's visibility words
  u32 turn = 0;             // frames since the history began, the low word
  u32 carry = 0;            // 0: every pixel traces
};

class SunAlternate {
 public:
  bool create(const gfx::Device& device, const GpuScene& scene, const MotionPass& motion,
              const ViewSet& views, u32 frames_in_flight, std::string* error);
  // The device is idle (every caller waits first).
  void destroy() noexcept;
  // The histories at the target's new size, which hold nothing.
  bool resize(const ViewSet& views, std::string* error);
  // The histories given back ahead of a `resize` (R495, as the accumulation's images are).
  void release_screen() noexcept;
  // What the device would not give the last `create` or `resize` that returned false (R495).
  const MemoryRefusal& refusal() const noexcept { return refusal_; }

  // Once in a frame that runs the pass, before it is added to the graph. `vectors_first`: the
  // frame's motion pass is recorded ahead of it (`renderer.motion.place`'s default).
  void begin(gfx::RenderGraph& graph, u32 slot, bool vectors_first);
  void declare(gfx::PassBuilder& builder, gfx::RgBuffer motion, gfx::RgBuffer motion_depth) const;
  // The address of `view`'s block, told where the view's resolve block is: the push constant.
  u64 block(u32 view, u64 resolve_address) const noexcept;

  // Whether the last begun frame could take answers from the one before it.
  bool carries() const noexcept { return carry_; }
  // The planes the last begun frame wrote, for a test that reads them back.
  const gfx::BufferResource& history() const noexcept { return history_[current_]; }
  u64 device_bytes() const noexcept;

 private:
  const gfx::Device* device_ = nullptr;
  const GpuScene* scene_ = nullptr;
  const MotionPass* motion_ = nullptr;
  MemoryRefusal refusal_;               // `refusal`
  gfx::BufferResource history_[2];      // the views' planes back to back, swapped every frame
  Vector<gfx::BufferResource> params_;  // per frame slot: SunAlternateParams a view, host-visible
  u64 view_offset_[k_max_views] = {};   // each view's first word
  u32 view_count_ = 0;
  u32 current_ = 0;
  u32 slot_ = 0;
  u64 written_serial_ = 0;  // the motion pass's frame count when the history was last written
  bool written_ = false;
  bool carry_ = false;
  gfx::RgBuffer rg_now_{};
  gfx::RgBuffer rg_was_{};
};

}  // namespace engine::renderer

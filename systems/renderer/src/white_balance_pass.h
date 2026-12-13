#pragma once

// **White balance as a frame pass of the renderer's own** (R391; docs/subsystems/renderer.md,
// "White balance"; docs/experiments/chromatic-adaptation-grounding.md, which designs it). Under
// `renderer.display.white` other than `off` it is registered at `FramePassStage::Exposure`, beside
// the eye's adaptation, and names to the encode (`FramePassReport::white`) a 3x3 in linear Rec. 709
// that the encode applies to the exposed picture before the display's curve: the scene's white to
// the display's D65 at its own luminance, by linear Bradford at the degree
// `renderer.display.white_degree` (display.h, `white_balance_rec709`).
//
//   - **A declared white** (`d50`, `d55`, `d65`, `a`): the matrix is a constant of the run, made on
//     the CPU in double and rounded to float once, and written into each frame slot's host-visible
//     block. No pipeline, no dispatch.
//   - **`sky`**: one thread a frame (`white_balance_main`) reads the frame's `SkyFrame` on the GPU,
//     since the CPU sees it only frames late, and writes the matrix, the white and a copy of the
//     sums into the slot's block. A scene with no sky has no such white: the stand-in's sun and sky are
//     the working space's white, so the block holds the identity and nothing is dispatched.
//
// **Off is nothing**: no pass registered, no pipeline made, the encode's address 0 and its branch
// not taken, so a frame is the bytes it was on the direct path and with other frame passes alike.
// The page's five questions to the owner are unanswered; what is built is what it recommends —
// linear Bradford, complete adaptation as the default, a run's setting and no scene field, and no
// history — each behind its tunable or one function (display.h), so an answer changes one place.

#include <core/containers/vector.h>
#include <domain/gfx/display.h>
#include <systems/renderer/frame_pass.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/white_balance.h>

#include <string>

namespace engine::renderer {

// The sky dispatch's parameters (shaders/white_balance.slang mirrors it; 144 bytes).
struct WhiteBalanceParams {
  u64 sky = 0;    // gfx::SkyParams
  u64 block = 0;  // WhiteBalanceBlock: this slot's
  f32 cone[12] = {};
  f32 cone_inv[12] = {};
  f32 dest[4] = {};  // D65's responses; w the degree
  f32 luminance[4] = {};
};
static_assert(sizeof(WhiteBalanceParams) == 144, "white_balance.slang's WhiteBalanceParams");

class WhiteBalancePass {
 public:
  // `sky`: whether the scene has a sky the `sky` white can read.
  bool create(const gfx::Device& device, GpuScene& scene, gfx::ShaderLibrary& shaders,
              u32 frames_in_flight, gfx::DisplayWhite white, f32 degree, bool sky,
              std::string* error);
  // The device is idle (every caller waits first).
  void destroy() noexcept;

  // The frame pass: `user` is the pass.
  static bool record_thunk(const FramePassContext& context, void* user, std::string* error);

  // What the last recorded frame's block holds. The device must be idle.
  WhiteBalanceBlock latest() const noexcept;
  gfx::DisplayWhite white() const noexcept { return white_; }
  f32 degree() const noexcept { return degree_; }
  u64 device_bytes() const noexcept;

 private:
  bool record(const FramePassContext& context, std::string* error);

  const gfx::Device* device_ = nullptr;
  gfx::DisplayWhite white_ = gfx::DisplayWhite::Off;
  f32 degree_ = 1.0f;
  bool dispatch_ = false;  // `sky` on a scene with one
  WhiteBalanceBlock fixed_;
  gfx::ComputePipeline pipeline_;
  Vector<gfx::BufferResource> params_;  // per frame slot: WhiteBalanceParams, host-visible
  Vector<gfx::BufferResource> blocks_;  // per frame slot: WhiteBalanceBlock, host-visible
  u32 last_slot_ = 0;
  bool recorded_ = false;
};

}  // namespace engine::renderer

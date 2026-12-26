#pragma once

// **White balance as a frame pass of the renderer's own** (R391; docs/subsystems/renderer.md,
// "White balance"; docs/experiments/chromatic-adaptation-grounding.md, which designs it). Where the
// run (`renderer.display.white`) or the scene (`Sky.white`, R400) names a white, it is registered
// at `FramePassStage::Exposure`, beside the eye's adaptation, and names to the encode
// (`FramePassReport::white`) a 3x3 in linear Rec. 709 that the encode applies to the exposed
// picture before the display's curve: that white to the display's D65 at its own luminance, by
// linear Bradford at the degree named with it (display.h, `white_balance_rec709`).
//
//   - **A declared white** (`d50`, `d55`, `d65`, `a`): the matrix is made on the CPU in double and
//     rounded to float once each time the white is named, and written into each frame slot's
//     host-visible block. No dispatch, and no pipeline where the run named it.
//   - **`sky`**: one thread a frame (`white_balance_main`) reads the frame's `SkyFrame` on the GPU,
//     since the CPU sees it only frames late, and writes the matrix, the white and a copy of the
//     sums into the slot's block. A scene with no sky has no such white: the stand-in's sun and sky
//     are the working space's white, so the block holds the identity and nothing is dispatched.
//
// **Moved in play** (R400): a white the scene named is a game's to change, from the next frame
// recorded (`move`). A frame slot's block is written when that slot is next recorded, never while
// a frame in flight reads it, and only when it does not hold the white already, so a white that
// stands still costs a comparison. The sky's pipeline is made at the load for such a scene, so a
// change makes nothing. `off` in play names no block to the encode, whose branch is then not
// taken; the pass and the linear image stay, because the next change may come on the next frame.
//
// **Off at the load is nothing**: no pass registered, no pipeline made, the encode's address 0 and
// its branch not taken, so a frame is the bytes it was on the direct path and with other frame
// passes alike. No history: a white is drawn whole on its first frame, and a game that wants a
// change to take time moves the degree itself (the owner's answers of 2026-12-14, on the
// grounding page).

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
  // `sky_pipeline`: make what the `sky` white is read with, for a scene that has a sky and a white
  // that is `sky` or may become it (`white_balance_reads_sky`). Without it `sky` is the identity.
  bool create(const gfx::Device& device, GpuScene& scene, gfx::ShaderLibrary& shaders,
              u32 frames_in_flight, gfx::DisplayWhite white, f32 degree, bool sky_pipeline,
              std::string* error);
  // The device is idle (every caller waits first).
  void destroy() noexcept;

  // The frame pass: `user` is the pass.
  static bool record_thunk(const FramePassContext& context, void* user, std::string* error);

  // The white the frames recorded from now on are balanced to (R400), `off` included. Allocates and
  // waits for nothing, and does nothing for the white it holds.
  void move(gfx::DisplayWhite white, f32 degree) noexcept;

  // What the last recorded frame's block holds; the identity under `off`. The device must be idle.
  WhiteBalanceBlock latest() const noexcept;
  gfx::DisplayWhite white() const noexcept { return white_; }
  f32 degree() const noexcept { return degree_; }
  u64 device_bytes() const noexcept;

 private:
  bool record(const FramePassContext& context, std::string* error);
  // `fixed_` for `white_` at `degree_`: the declared white's matrix, the identity for the others.
  void fix() noexcept;

  const gfx::Device* device_ = nullptr;
  gfx::DisplayWhite white_ = gfx::DisplayWhite::Off;
  f32 degree_ = 1.0f;
  bool sky_pipeline_ = false;  // `pipeline_` and `params_` were made
  WhiteBalanceBlock fixed_;    // what a slot's block holds where the sky's dispatch writes none
  gfx::ComputePipeline pipeline_;
  Vector<gfx::BufferResource> params_;  // per frame slot: WhiteBalanceParams, with `sky_pipeline_`
  Vector<gfx::BufferResource> blocks_;  // per frame slot: WhiteBalanceBlock, host-visible
  Vector<u8> stale_;                    // per frame slot: its block does not hold `fixed_`
  u32 last_slot_ = 0;
  bool recorded_ = false;
};

// Whether a load's white balance needs the sky's pipeline: `sky` itself, or a white the scene
// named, which a game may move to `sky` in play (R400). Asked by the load and by the pipeline list,
// so the two agree.
inline bool white_balance_reads_sky(const ResolvedSettings& resolved, bool sky_active) noexcept {
  return sky_active && resolved.white != gfx::DisplayWhite::Off &&
         (resolved.white == gfx::DisplayWhite::Sky || resolved.white_by_scene);
}

}  // namespace engine::renderer

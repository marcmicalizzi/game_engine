#pragma once

// **What the white balance balanced a frame to** (R391; src/white_balance_pass.h has the pass,
// domain/gfx/display.h the arithmetic; docs/subsystems/renderer.md, "White balance"): one frame
// slot's block as the encode and the CPU read it.

#include <core/base/types.h>
#include <domain/gfx/sky.h>

namespace engine::renderer {

// shaders/white_balance.slang mirrors it (272 bytes).
struct WhiteBalanceBlock {
  // The matrix in linear Rec. 709, three rows of four (the fourth 0): what the encode applies.
  f32 rows[12] = {1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f};
  f32 white[4] = {1.0f, 1.0f, 1.0f, 1.0f};  // the source white, linear Rec. 709; w its luminance
  gfx::SkyFrame frame{};                    // `sky`: the sums the white was computed from
};
static_assert(sizeof(WhiteBalanceBlock) == 272, "white_balance.slang's WhiteBalanceBlock");

}  // namespace engine::renderer

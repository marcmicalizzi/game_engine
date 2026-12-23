// The sun's and the moon's shadow rays aimed at a point of the disc (R455;
// docs/experiments/sun-disc-shadows.md): the resolve's constant and the frame's word, on the CPU.
// What a word does is shaders/sun_disc.slang's, whose integer half is here operation for operation;
// the rest is mirrored in double precision by tests/sun_disc_reference.h.
#pragma once

#include <core/base/types.h>

namespace engine::gfx {

// The specialization constant of the resolve and its sun passes (visibility_resolve.slang,
// `k_sun_disc`): 0, the module's default, compiles none of it.
inline constexpr u32 k_spec_sun_disc = 455u;

// The whole of a pixel's own turn (`pack_sun_disc`, `amplitude`).
inline constexpr u32 k_sun_disc_whole_turn = 255u;

// A frame's word (`ResolveParams::sun_disc_word`): the frame's two coordinates in [0, 1) as 12 bits
// each, and in the top 8 how much of each pixel's own turn is added to them. **0 is the disc's
// middle**, the ray every frame asked before R455; a packed word is never 0, since a coordinate is
// kept at one part of 4096 or above.
constexpr u32 pack_sun_disc(f32 u, f32 v, u32 amplitude) noexcept {
  const auto twelve = [](f32 x) noexcept -> u32 {
    const f32 at = x * 4096.0f + 0.5f;
    if (!(at >= 1.0f)) return 1u;
    return at >= 4095.0f ? 4095u : static_cast<u32>(at);
  };
  const u32 turn = amplitude < k_sun_disc_whole_turn ? amplitude : k_sun_disc_whole_turn;
  return twelve(u) | (twelve(v) << 12) | (turn << 24);
}

// shaders/sun_disc.slang, `sun_disc_turn` and `sun_disc_coordinate`.
constexpr u32 sun_disc_turn(u32 x, u32 y) noexcept {
  const u32 inner = x * 288237660u + y * 25070368u;
  return inner * 52u + static_cast<u32>((u64{inner} * u64{4221604530u}) >> 32);
}
constexpr f32 sun_disc_coordinate(u32 at, u32 turn, u32 amplitude) noexcept {
  const u32 t = (at << 20) + (turn >> 8) * (amplitude + (amplitude >> 7));
  return static_cast<f32>(t >> 8) * (1.0f / 16777216.0f);
}

}  // namespace engine::gfx

#pragma once

// **What lights a room that should be dark, one term out at a time** (roadmap R576;
// docs/subsystems/renderer.md, "A sealed room, reported term by term"). A diagnosis's tool and a
// wrong picture by design: one specialization constant, a mask, that takes a term of the indirect
// light or of the air out of the resolve's pipeline and the bounce's sample pipeline. The shaders'
// side is shaders/material.slang, `k_dark_room_terms`; its tests stand there, in
// shaders/visibility_resolve.slang and in shaders/gi_update.slang.

#include <core/base/types.h>

namespace engine::gfx {

// The constant's id. 0, the modules' default, is every term in; a pipeline is given it only where
// the mask is not 0, so at the default every pipeline's words are the ones they were.
inline constexpr u32 k_spec_dark_room_terms = 576u;

// The mask's bits, each one term of the light on a surface the resolve shades itself. The water,
// what a reflection's ray meets and what a pane shows keep theirs.
inline constexpr u32 k_dark_room_air = 1u;       // what the air scatters in between eye and surface
inline constexpr u32 k_dark_room_lean = 2u;      // a pixel's lean on the open sky, few samples held
inline constexpr u32 k_dark_room_fallback = 4u;  // the hit fallback's sky share, its ladder kept
inline constexpr u32 k_dark_room_ambient = 8u;   // the open sky's ambient where no cache is read
inline constexpr u32 k_dark_room_all = 15u;

}  // namespace engine::gfx

#pragma once

// **The dark room's diagnosis** (roadmap R576; docs/subsystems/renderer.md, "A sealed room,
// reported term by term"): the tunable behind `gfx::k_spec_dark_room_terms` and what it does to a
// pipeline. A mask for a diagnosis, reachable by name as any tunable is; not a look and no setting
// of a game's. Its bits are domain/gfx/dark_room.h's.

#include <core/base/types.h>
#include <domain/gfx/pipeline.h>

namespace engine::renderer {

// `renderer.debug.dark_room_terms`, **0 by default**, 0 to `gfx::k_dark_room_all`. Read each time a
// pipeline of the resolve's family, the bounce's sample pipeline or, under `renderer.gi.split`, its
// hits' is chosen, never by a frame, so it is set before the renderer is made and held while it
// draws: changed under a live one it
// reaches only what is made after (a shader reload, a facts set of the pipeline queue, a change of
// settings). A renderer's creation logs one warning where it is not 0; those later ones log none.
u32 dark_room_terms_tunable() noexcept;
// Sets `gfx::k_spec_dark_room_terms` on `spec` where the mask is not 0; at 0 leaves `spec` as it
// was, so the pipeline is the one it was before R576 and is made once.
void dark_room_specialize(gfx::Specialization& spec) noexcept;
// The mask `spec` holds, 0 where it holds none: what a pipeline already made was made with.
u32 dark_room_terms_of(const gfx::Specialization& spec) noexcept;

}  // namespace engine::renderer

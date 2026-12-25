#pragma once

// **Why the engine's own accumulation is off in a renderer** (docs/subsystems/renderer.md, "A card
// with no room for the accumulation"; roadmap R495). The accumulation is asked for by the load's
// settings (`ResolvedSettings::accumulation`). Where the device refuses one of the images or
// buffers it needs, at the load or at a resize, the renderer falls to **the whole of off**: what
// was made for it is given back, its own copy of the settings becomes what a load with the
// accumulation off resolves to (`accumulation_off`), and it stays so for the renderer's life, or
// until a host asks for it again in play (`SceneRenderer::request_accumulation`, R496).
// Everything that asks whether a frame accumulates reads that one copy or the passes it left null,
// never the tunable.
//
// `SceneRenderer::accumulation_off_reason` is the answer for whoever shows the setting (a game's
// graphics menu, roadmap R496), and `SceneRenderer::accumulation_refusal` what was refused.

#include <core/base/types.h>

namespace engine::renderer {

struct ResolvedSettings;

// The first thing the device would not give, by a literal name, and the bytes asked of it.
struct MemoryRefusal {
  const char* image = nullptr;  // null: nothing was refused
  u64 bytes = 0;
  bool any() const noexcept { return image != nullptr; }
};

enum class AccumulationOffReason : u8 {
  NotOff,    // the renderer accumulates (`on`, or the tests' `mean`)
  NotAsked,  // the load's settings leave it off, or a named provider stands in its place
  NoMemory,  // asked for, and the device had no room: `SceneRenderer::accumulation_refusal`
  Failed,    // asked for in play (R496), and a pipeline or an image could not be made
};
// "", "not asked", "no memory" and "failed".
const char* accumulation_off_reason_name(AccumulationOffReason reason) noexcept;

// `resolved` as `resolve_settings` leaves it with the accumulation off and every other setting as
// it is: no accumulation, no offsets of its own count, no turned cross-fade, no alternating sun
// rays, and the inputs only where the load asks for them by themselves
// (`ResolvedSettings::reconstruction_inputs_asked`).
void accumulation_off(ResolvedSettings& resolved) noexcept;

// The other way (R496, settings.cpp): `resolved` as `resolve_settings` leaves it with the
// accumulation on and every other setting as it is. Nothing on the direct path, which keeps no
// history, nor beside a named provider, which stands in its place.
void accumulation_on(ResolvedSettings& resolved) noexcept;

// The fields the two above write, from `from`: what a renderer that switched draws with, put into
// settings a host resolved without knowing of the switch.
void copy_accumulation(ResolvedSettings& to, const ResolvedSettings& from) noexcept;

}  // namespace engine::renderer

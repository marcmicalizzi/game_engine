#pragma once

// **Why the engine's own accumulation is off in a renderer** (docs/subsystems/renderer.md, "A card
// with no room for the accumulation"; roadmap R495). The accumulation is asked for by the load's
// settings (`ResolvedSettings::accumulation`). Where the card's budget has no room for it, or the
// device refuses one of the images or buffers it needs, at the load or at a resize, the renderer
// falls to **the whole of off**: what was made for it is given back, its own copy of the settings
// becomes what a load with the accumulation off resolves to (`accumulation_off`), and it stays so
// for the renderer's life, or until a host asks for it again in play
// (`SceneRenderer::request_accumulation`, R496).
// Everything that asks whether a frame accumulates reads that one copy or the passes it left null,
// never the tunable.
//
// `SceneRenderer::accumulation_off_reason` is the answer for whoever shows the setting (a game's
// graphics menu, roadmap R496), `SceneRenderer::accumulation_refusal` what was refused, and
// `SceneRenderer::accumulation_fit` what the card's budget said before anything was made.

#include <core/base/types.h>

namespace engine::gfx {
class Device;
struct MemoryBudget;
}  // namespace engine::gfx

namespace engine::renderer {

struct ResolvedSettings;

// The first thing the device would not give, by a literal name, and the bytes asked of it. Where
// the card's budget had no room for the whole (`AccumulationRoom::DoesNotFit`), nothing was asked
// for: the name is "the accumulation" and the bytes are all it would have made.
struct MemoryRefusal {
  const char* image = nullptr;  // null: nothing was refused
  u64 bytes = 0;
  bool any() const noexcept { return image != nullptr; }
};

// **Whether the accumulation fits what the card's budget leaves**, asked before anything of it is
// made (renderer.md, "The budget asked first"): at the load, at a resize and at a switch on, once
// each, never by a frame.
enum class AccumulationRoom : u8 {
  NotAsked,    // the accumulation was not on when anything was made, or it was `mean`
  NotKnown,    // the device does not report a budget: it is tried, and a refusal still falls
  Fits,        // held + needed + reserve <= budget
  DoesNotFit,  // nothing of it was made
};
// "not asked", "not known", "fits" and "does not fit".
const char* accumulation_room_name(AccumulationRoom room) noexcept;

// The answer, the three numbers it was decided on, and the reserve kept beside them.
struct AccumulationFit {
  AccumulationRoom room = AccumulationRoom::NotAsked;
  u64 needed = 0;   // what would be made, less the inputs a switch on gives back first
  u64 held = 0;     // what this process holds on the card's largest heap already
  u64 budget = 0;   // what the driver lets it hold there
  u64 reserve = 0;  // left free beside it; 0 at a resize to no more than was given back for it
};

// The rule, of numbers alone. `given_back`: the bytes of the accumulation's own released just
// before the question (a resize's old images). The allocator may still hold them in its blocks, so
// as much of them as its blocks have free is not counted as held; and where they are as many as
// `needed` the reserve is not asked for again.
AccumulationFit accumulation_room(const gfx::MemoryBudget& budget, u64 needed, u64 given_back,
                                  u64 reserve) noexcept;

// **A test's budget** (`SceneRenderer::Desc::accumulation_budget`): the answer the question above
// is given in the device's place; false for a device that reports none. Null, as every host
// leaves it, asks the device.
struct AccumulationBudgetSource {
  bool (*ask)(void* context, const gfx::Device& device, gfx::MemoryBudget& out) = nullptr;
  void* context = nullptr;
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

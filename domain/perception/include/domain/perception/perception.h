#pragma once

// perception capability (ADR-0027; docs/plan/02-architecture.md §2.8,
// docs/plan/05-simulation.md §5.15, docs/plan/11-performance-principles.md §11.10).
//
// What a creature or a guard perceived. This stage is **hearing**: a sound event has a position,
// a loudness and a propagation budget, it spreads over the navigation region graph as a bounded
// best-first flood (so a wall between two regions blocks it and a way through carries it; a wall
// inside one region does not, hearing.h), and the answer is which listeners heard it and how
// loud (`hearing.h`). It is gameplay hearing, not the audible mix: no
// audio module is linked and no listener's mix changes. Scent is a later stage.
//
// The module is additive by construction: nothing under core/ or foundation/, the render graph,
// the scheduler, or another capability is edited to add it, and ENGINE_WITH_PERCEPTION=OFF (or
// ENGINE_MINIMAL=ON) removes it from the build entirely. ADR-0027 decision 2's registration
// points, and what this stage does with each (docs/subsystems/perception.md has the table):
//
//   [x] schema types      schemas/perception.schema: the `Sound` event
//   [ ] scheduler entry   none yet: a host resolves the sounds its `SoundInbox` took at EventsIn
//   [-] render passes     none: nothing is drawn
//   [-] derived data      none: nothing is precomputed from content
//   [-] protocol methods  none
//   [x] tunables          perception.hearing.* (src/hearing.cpp), read by `config_from_tunables`
//   [x] LOD policy        `k_lod_tiers`: listeners at the farthest tiers are not asked
//   [x] determinism       `k_determinism`: the event and its resolved loudness are hashed
//   [x] zero cost unused  no sounds, no work: `Hearing::resolve` runs per event and never per tick
//   [x] docs, tests, size table, bench

#include <core/base/types.h>
#include <domain/perception/hearing.h>
#include <domain/perception/sound_inbox.h>

namespace engine::perception {

/// Tick phase a host resolves sounds in (plan 05 §5.2): after `EventsIn` has delivered them.
inline constexpr const char* k_phase = "systems";

/// Determinism stance (ADR-0010): "hashed". A sound event and the loudness each listener heard
/// are integers computed from the region graph and the event alone, the same on every compiler
/// for the same tiles, and enter the sim hash through `hash_heard`.
inline constexpr const char* k_determinism = "hashed";

}  // namespace engine::perception

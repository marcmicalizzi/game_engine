#pragma once

// **A texture's levels resident by an exact bound** (R172 stage 1; ADR-0065; docs/subsystems/
// texture.md, "Levels resident by what the frame samples"). What `GpuScene::texture_bound_use`
// reports: how many of the load's built textures the bound manages, what they would hold whole and
// what they hold, and what the promotions that brought levels in off the frame cost. The state
// itself is the renderer's own (`src/texture_bound_state.h`, `gpu_scene_texture_bound.cpp`).

#include <core/base/types.h>

namespace engine::renderer {

struct TextureBoundUse {
  u32 managed = 0;         // the load's built textures the bound holds by level
  u64 whole_bytes = 0;     // what those would take uploaded whole (their chains and variance)
  u64 resident_bytes = 0;  // what they take now
  u64 peak_bytes = 0;      // the most they took at once, a leaving image included
  u64 promotions = 0;      // images swapped in for a finer top level
  u64 promoted_bytes = 0;  // the device bytes of those images
  u64 settles = 0;         // frames that brought every wanted level in before drawing (a cut)
  u64 evaluations = 0;     // times the bound was worked out (an observer moved far enough)
  // Frames on which a texture was wanted finer at the observer's own place than it was resident:
  // the lead was outrun, or a tile was placed that nobody asked about (W170), and those pixels read
  // a coarser level than the whole chain gives.
  u64 late = 0;
  f64 worst_admit_ms = 0.0;    // the most one frame's admissions took on the recording thread
  f64 worst_settle_ms = 0.0;   // the most one settle took (reads included)
  f64 last_evaluate_ms = 0.0;  // the last evaluation's cost
  // Stage 2, the residency's trim under a ceiling (texture.md, "Stage 2: the trim under a
  // ceiling"); all zero with no ceiling.
  u64 ceiling = 0;              // `renderer.textures.ceiling_mib` in bytes, 0: none
  u64 demotions = 0;            // images swapped in for a coarser top level (a trim)
  u64 released_bytes = 0;       // the device bytes those demotions gave back
  u64 pressure_frames = 0;      // frames whose texture bytes were over the ceiling
  u64 refused_in_hold = 0;      // demotions dropped on arrival: a level was asked within the hold
  u64 asked_late = 0;           // texture-frames the feedback asked finer than was resident
  u64 feedback_frames = 0;      // frames the residency's feedback was timed in
  f64 feedback_ms_total = 0.0;  // its GPU time, summed
  f64 feedback_ms_max = 0.0;
  f64 worst_demote_ms = 0.0;  // the most one frame's demotions took on the recording thread
  // W167 (W47's stage 1; texture.md, "Stage 3: the bytes go back to the device"): the held
  // textures' images in chunks of their own, and the moves that empty a sparse one.
  u64 budget = 0;            // `renderer.textures.device_budget_mib` in bytes, 0: none named
  u64 moves = 0;             // images re-placed at the same top out of a draining chunk
  u64 moved_bytes = 0;       // their device bytes
  u64 drains = 0;            // chunks marked draining (one at a time)
  u32 chunks = 0;            // live chunks now, the spare included
  u64 chunk_bytes = 0;       // the device bytes those chunks take: what the driver is charged
  u64 chunk_used_bytes = 0;  // of them, what live images take
  u64 chunks_made = 0;       // chunks made since the load
  u64 chunks_freed = 0;      // chunks given back to the device since the load
  u64 most_chunk_bytes = 0;  // the most the chunks took at once
  u64 failed_admits = 0;     // swaps the device made no image for (kept, tried again; logged once)
  // W169 (texture.md, "Stage 3", item 7): what waited a frame rather than allocate in one.
  u64 deferred_swaps = 0;  // swaps held a frame: a list at its reserve, or the staging ring busy
  u64 deferred_reads = 0;  // reads not asked in a frame: as many in flight as the lists hold
  // W170 (texture.md, "Stage 1", item 5): the meshes tiles brought, with the bound on.
  u64 arrivals = 0;       // meshes learned: admitted sampling a texture the bound holds
  u64 arrival_waits = 0;  // asks answered "not yet": a tile kept back for levels being read
  // Instances placed with nobody asking that a frame drew from coarser levels than they could
  // read, until the reader's landed (`late` counts the textures).
  u64 coarse_arrivals = 0;
};

}  // namespace engine::renderer

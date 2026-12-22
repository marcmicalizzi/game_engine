#pragma once

// **What a frame moves to and from the card, by path** (roadmap R227; docs/subsystems/renderer.md,
// "What a frame moves to and from the card"; docs/experiments/frame-waits-on-the-card.md, "19. What
// the walk moves over the link").
//
// The bytes the frame's thread writes into memory the card reads, and the bytes the frame's
// commands copy back into memory the CPU reads, summed a frame and a path, behind
// `renderer.frame.transfer` (off by default). An instrument: nothing here changes where a buffer
// lives or what a frame writes.
//
// **A byte counted is a byte written, not a byte that crossed the link.** Every host-visible buffer
// of the engine lives in the machine's memory (`gfx::create_buffer` asks for random host access,
// which the allocator answers on a card of its own with cached machine memory), so the CPU's write
// crosses nothing. What crosses is the card's read: once for a staging copy, and for a table the
// shaders read in place as often as their reads miss the card's caches, which no CPU counter sees.
// So the two sides are read together: these bytes by path, and the link's own rate beside the run
// (tools/lib/BoardPower.psm1, `Get-BoardLink`).
//
// **What it costs.** Off, `add` is one test of a bool that no frame writes. On, it is that test and
// an addition into a fixed array; either way nothing is allocated, locked or shared: the counter is
// the frame's thread's alone, and the one path written off it (a moving ground's fields) is counted
// when the frame records the copy.

#include <core/base/types.h>

namespace engine::renderer {

// To the card: `Poses` to `Lights` by the frame's thread for the frame it records, `Streamed` and
// `Fields` staged for it since the frame before. From the card: `Statistics` to `Captures`. The
// record's fields (`scene::FrameTransfer`) are these in this order, by name (`Records` is its
// `instances`, since a summary's `records` counts records).
enum class TransferPath : u8 {
  Poses,       // the trees' part poses, the field block, the trail's rows
  Deform,      // the deform table's copies, the bones, the morph weights
  Motion,      // the moved and fresh tables, the motion pass's blocks
  Records,     // instance and mesh records, top-level records, the numbering's runs
  Params,      // the passes' parameter blocks, and what the command buffer carries inline
  Lights,      // the light array and its grid
  Streamed,    // meshes, textures and geometry pages staged for the frame's copies
  Fields,      // a moving ground's fields, evaluated on the workers
  Statistics,  // the frame's counters, the sky's sums, the bounce's counts
  Pages,       // the geometry pages' feedback
  Textures,    // the texture residency's feedback
  Captures,    // a buffer read back whole: a picture, the ids, the motion words
};
inline constexpr u32 k_transfer_paths = 12;
static_assert(static_cast<u32>(TransferPath::Captures) + 1u == k_transfer_paths);

struct FrameTransferCounts {
  bool counted = false;  // the switch was on: zeros are a frame that moved nothing, not no answer
  u64 bytes[k_transfer_paths] = {};

  u64 at(TransferPath path) const noexcept { return bytes[static_cast<u32>(path)]; }
  // By the frame's thread for its own frame, staged for it between frames, and back.
  u64 to_card() const noexcept { return sum(TransferPath::Poses, TransferPath::Lights); }
  u64 staged() const noexcept { return sum(TransferPath::Streamed, TransferPath::Fields); }
  u64 from_card() const noexcept { return sum(TransferPath::Statistics, TransferPath::Captures); }

 private:
  u64 sum(TransferPath first, TransferPath last) const noexcept {
    u64 total = 0;
    for (u32 p = static_cast<u32>(first); p <= static_cast<u32>(last); ++p)
      total += bytes[p];
    return total;
  }
};

// The running count, one a scene (`GpuScene::transfer`), since both the scene's own writes and its
// renderer's go into it. **A frame is what was written since the submission before it**: a record
// put into the table between frames belongs to the first frame drawn after it, and so do the bytes
// of a recording that failed, which were written all the same.
class TransferCounter {
 public:
  // At a renderer's creation, from the tunable; the count starts over.
  void arm(bool on) noexcept {
    now_ = FrameTransferCounts{};
    now_.counted = on;
  }
  bool on() const noexcept { return now_.counted; }
  void add(TransferPath path, u64 bytes) noexcept {
    if (!now_.counted) return;
    now_.bytes[static_cast<u32>(path)] += bytes;
  }
  // The frame's, at its submission: the count since the last take, which starts the next.
  FrameTransferCounts take() noexcept {
    const FrameTransferCounts taken = now_;
    if (now_.counted) arm(true);
    return taken;
  }

 private:
  FrameTransferCounts now_;
};

// `renderer.frame.transfer`, read once when a renderer is made.
bool frame_transfer_tunable() noexcept;

}  // namespace engine::renderer

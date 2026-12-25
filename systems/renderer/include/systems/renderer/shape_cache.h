#pragma once

// **Which morphed instances hold a static shape cache** (renderer.md, "The caches follow the eye";
// roadmap R25). An entry's static shape is a function of its mesh and its static weights, and a
// cache keeps it: with one the frame reads the displaced vertices, without one the static stage
// runs again on every frame over the cut. The buffer is budgeted, so on a crowd some go without.
// This table decides which, under `renderer.deform.shape_cache_policy=near`:
//
//   - **A block is a shape, not an instance.** Entries whose keys agree (the caller's hash of the
//     mesh and the weights) read one block and pay for one rebuild.
//   - **The nearest first.** An entry with no block takes the first gap that holds its mesh, or the
//     place of blocks farther than itself by a margin; the margin is what keeps two instances at
//     one distance from trading a block every frame.
//   - **Nothing is evicted in vain.** The blocks an entry displaces are found first, a run of
//     neighbours that with the gaps round them hold it, and none is dropped when no run does.
//   - **A dropped block rests** until the recording that dropped it is accepted: that recording's
//     second pool write (motion_pass.cpp) reads last frame's table, which still names the block.
//     So a swap takes two frames, and the entry waiting runs its stage meanwhile.
//   - **A block rewritten in place is its first reader's until a recording is accepted.** An entry
//     alone in its block has a changed shape written where it stands, and others of that shape
//     read it there. Should the first leave before a recording is accepted, the table on the card
//     still names it there, with the shape it was last drawn with: the block is not rebuilt but
//     rests, and those that joined wait for a block of their own.
//   - **What did not fit is counted**, never silent: `counts()`.
//
// Distances are the caller's, so the policy is one function there (`GpuScene::shape_cache_frame`).
// No device and no clock, and no allocation after `reset`.

#include <core/base/types.h>
#include <core/containers/vector.h>

#include <span>

namespace engine::renderer {

class ShapeCache {
 public:
  static constexpr u32 k_none = ~0u;

  struct Counts {
    u32 cached = 0;    // entries that read a block
    u32 uncached = 0;  // entries that run their static stage every frame
    u32 blocks = 0;    // shapes held, each read by one entry or more
    u64 handed = 0;    // blocks handed out since the reset, each one rebuild
    u64 dropped = 0;   // blocks dropped for a nearer entry
  };

  // Room for `entries` entries, none of them wanting a block yet. The one call that allocates.
  void reset(u32 entries);
  void clear() noexcept;
  u32 entries() const noexcept { return want_.size(); }
  // Entry `entry`'s mesh, in vertices: what its block takes. 0, the reset's: it wants none.
  void room(u32 entry, u32 vertices) noexcept;
  // The buffer, in vertices, before the first `plan`.
  void open(u32 capacity) noexcept { capacity_ = capacity; }

  // Entry `entry`'s shape. A change is written into its own block when nobody else reads it, and
  // otherwise leaves the block to those who do and asks for another.
  void want(u32 entry, u64 key) noexcept;

  // Whether `plan` would have nothing to do: every entry has a block and no shape changed.
  bool settled() const noexcept { return !changed_ && uncached_ == 0; }
  // A distance an entry, for the caller to fill before `plan`.
  std::span<f32> distances() noexcept { return {distance_.data(), distance_.size()}; }
  // Hands out blocks to at most `moves` entries, the nearest first; an entry displaces only blocks
  // whose nearest reader is past `margin` times its own distance. True when any `offset` may have
  // changed since the last plan.
  bool plan(f32 margin, u32 moves) noexcept;

  // The first vertex of the entry's block, or `k_none`.
  u32 offset(u32 entry) const noexcept {
    return entry < offset_.size() ? offset_[entry] : k_none;
  }

  // One reader of every block that is not written yet: the rebuilds this recording makes. A block
  // stays owed until `committed`, so a recording that fails is made good by the next.
  template <class Mark>
  void owed(Mark mark) noexcept {
    if (built_all_) return;
    for (Block& b : blocks_) {
      if (b.built || b.users == 0) continue;
      for (u32 e = 0; e < offset_.size(); ++e) {
        if (offset_[e] != b.offset) continue;
        mark(e);
        b.taken = true;
        break;
      }
    }
  }
  // The queue accepted the recording: what it rebuilt is written, and what it dropped is free.
  void committed() noexcept;

  Counts counts() const noexcept;

 private:
  struct Block {
    u64 key = 0;
    u32 offset = 0;
    u32 vertices = 0;
    u32 users = 0;         // entries that read it; 0: it rests
    // The entry whose changed shape was written here in place since the last accepted recording,
    // the one reader the table on the card may name here; `k_none`: no such rewrite is pending.
    u32 rewriter = k_none;
    f32 distance = 0.0f;   // its nearest reader's, as of the plan
    bool built = false;    // its vertices are its key's shape
    bool taken = false;    // a rebuild of it is in the recording
    bool left = false;     // a reader left it since the last accepted recording
    bool claimed = false;  // promised to a waiting entry in this plan
  };

  static u32 end(const Block& b) noexcept { return b.offset + b.vertices; }
  // Whether an entry of the block's shape may read it: not one promised away, and not one at rest
  // that was never written, whose vertices are an older shape a table on the card may still name.
  static bool open_to(const Block& b) noexcept { return !b.claimed && (b.users > 0 || b.built); }
  u32 block_at(u32 offset) const noexcept;
  u32 block_of_key(u64 key) const noexcept;
  void leave(u32 entry) noexcept;
  void join(u32 block) noexcept;
  bool place(u32 entry) noexcept;
  void displace(u32 entry, f32 margin) noexcept;

  Vector<u64> key_;
  Vector<u32> want_;    // an entry's vertices; 0: none wanted
  Vector<u32> offset_;  // its block's first vertex
  Vector<f32> distance_;
  Vector<u32> order_;     // the plan's waiting entries
  Vector<Block> blocks_;  // in the order of their offsets
  u32 capacity_ = 0;
  u32 uncached_ = 0;  // entries that want a block and have none
  u64 handed_ = 0;
  u64 dropped_ = 0;
  bool changed_ = false;
  bool built_all_ = true;
};

}  // namespace engine::renderer

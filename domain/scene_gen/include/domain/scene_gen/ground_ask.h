#pragma once

// **Who asked the ground** (W235; docs/subsystems/tileset.md, "Whose reads are on the frame's
// thread"): a tag a thread sets round its asks of a ground, so a source that reads from disk can
// say whose read it was. It lives beside the tile source because the asker (the walker, the
// collision) and the reader (a tile set) know each other only through it: the collision is not
// allowed a dependency on the tile set, a capability. A counter only: nothing a source answers
// reads it.
//
// The walker tags its own thread (a step, the drawn ground, the collision ring, a game's query, a
// drop); the collision refines the ring's tag to an activation's stage, and only where the thread
// already carries one, so a build on a worker stays `none` and a read there is never counted as the
// frame's.

#include <core/base/types.h>

namespace engine::scene_gen {

enum class GroundAsk : u8 {
  none,                   // untagged: a worker, the read-ahead, anyone the walker is not
  step,                   // the walker's own step: the ground-follow's height, the character
  drawn,                  // the drawn ground under the feet (the error statistic)
  ring,                   // the collision ring's update, refresh and follow outside an activation
  activation_ground,      // an activation's ground heights asked on the tick
  activation_placements,  // an activation's placements gathered on the tick
  game,                   // a game's exact `ground_height`
  drop,                   // a drop or a teleport (W239's)
};
inline constexpr u32 k_ground_asks = 8;

// The calling thread's tag.
inline GroundAsk& ground_ask_slot() noexcept {
  thread_local GroundAsk tag = GroundAsk::none;
  return tag;
}
inline GroundAsk ground_ask() noexcept { return ground_ask_slot(); }

// Tags the calling thread for its life and restores the tag before it. `refine`: only where the
// thread already carries a tag (the collision's stages, on the walker's thread and never a
// worker's).
class AskingGround {
 public:
  explicit AskingGround(GroundAsk kind, bool refine = false) noexcept : before_(ground_ask_slot()) {
    if (!refine || before_ != GroundAsk::none) ground_ask_slot() = kind;
  }
  ~AskingGround() { ground_ask_slot() = before_; }
  AskingGround(const AskingGround&) = delete;
  AskingGround& operator=(const AskingGround&) = delete;

 private:
  GroundAsk before_;
};

}  // namespace engine::scene_gen

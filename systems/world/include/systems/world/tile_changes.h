#pragma once

// **The tiles that changed, for readers that keep a table by tile** (roadmap S138;
// docs/subsystems/world.md, "The tiles that changed"): a bounded list of tile keys, appended where
// the owner changes a tile (`add`) and read by any number of readers, each with a cursor of its
// own (`read`), so one reader's read takes nothing from another. A key says "look at this tile
// again", never what happened to it: the reader asks the owner for the tile as it stands, so an
// entry read late, or twice, is still right.
//
// **The bound.** The list holds the last `room()` entries, a power of two and at least the tiles
// the owner said it may hold. A reader further behind than that is told so (`read` is false) and
// walks every tile once, after which it follows the list again: past as many entries as there are
// tiles a walk is the cheaper read anyway. A tile is never missed.
//
// **No lock.** One thread at a time appends and reads: the owner's. Nothing here is atomic.

#include <core/base/types.h>
#include <core/containers/vector.h>

namespace engine::world {

class TileChanges {
 public:
  static constexpr u32 k_least_room = 64;

  // At a load: room for at least `tiles` entries (never less than it had), and every reader's next
  // read a whole walk. The one place this allocates.
  void reserve(u32 tiles) {
    u32 room = k_least_room;
    while (room < tiles && room < (1u << 30))
      room *= 2;
    if (room > keys_.size()) keys_.resize(room, 0);
    restart();
  }
  // Every tile may have changed: every reader's next read is a whole walk.
  void restart() noexcept { floor_ = ++head_; }
  void add(u64 key) noexcept {
    if (keys_.empty()) {  // no room was ever made: readers walk
      restart();
      return;
    }
    keys_[slot(head_)] = key;
    ++head_;
  }
  // The keys added since `cursor`, oldest first and with repeats, into `out`, and the cursor moved
  // to now. False: the reader must walk every tile, because it never read (a cursor of zero), fell
  // more than `room()` entries behind, or everything changed; `out` is empty then, and the walk
  // brings it up to the moved cursor. `out` is given the list's whole room on the first read, so no
  // later one allocates.
  bool read(u64& cursor, Vector<u64>& out) const {
    out.clear();
    out.reserve(keys_.size());
    const u64 from = cursor;
    cursor = head_;
    if (keys_.empty() || from < floor_ || from > head_ || head_ - from > keys_.size()) return false;
    for (u64 at = from; at != head_; ++at)
      out.push_back(keys_[slot(at)]);
    return true;
  }
  u32 room() const noexcept { return keys_.size(); }
  u64 added() const noexcept { return head_; }  // moves with every entry: for a case's counts

 private:
  u32 slot(u64 at) const noexcept { return static_cast<u32>(at & u64{keys_.size() - 1u}); }

  Vector<u64> keys_;  // a ring; its size a power of two
  u64 head_ = 1;      // the next entry's number; none is 0, so a new cursor is behind `floor_`
  u64 floor_ = 1;     // the oldest number a cursor may stand at
};

}  // namespace engine::world

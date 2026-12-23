#pragma once

// **The static morph weights, and when a frame is told of a change** (docs/subsystems/renderer.md,
// "A changed shape is told a place at a time"; roadmap R425).
//
// A deformed instance's static weights stand in every region of the weights' buffer, one a frame
// place (frame_places.h), and the host writes those regions through a mapping. A change that wrote
// all of them at once wrote under the frames still on the card: one that runs an uncached
// instance's static stage, or rebuilds a cached one's shape, could read some channels old and some
// new. So a change is kept here, on the CPU, and a region is written when its place comes round:
// by the recording that will read it, whose place no frame on the card was told to read. It is
// `GpuScene::write_sway_caps`'s way: one table on the CPU, each region written where it is behind.
//
// **What a place is owed is a bit an entry, not a count of recordings.** A change sets the bit of
// every place and writing a place clears that place's alone. A count lowered by each recording
// would run out with a place never told whenever a recording fails, because the recording after a
// failed one writes the failed one's place again.
//
// **And the caches' rebuilds**, for the same reason: a rebuild is a dispatch of the recording that
// takes it, so a recording that failed after taking it rebuilt nothing. What a recording took is
// therefore owed until `committed` says the queue accepted it, as the trail's rows are (R423).
//
// **And the padding a shape is culled by**: it is in the instance's record, and a recording takes
// the records to be written off their list before it can fail, so one that failed left the card's
// record at an old padding for good. After a refusal every entry's record is written again, not
// those changed lately: a streamed world keeps several table sets and an accepted recording writes
// one of them, so a set may still be owed a change that every later recording was accepted after.
//
// No device, no clock, and nothing allocated after `reset`.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <systems/renderer/frame_places.h>

#include <span>

namespace engine::renderer {

class StaticShapes {
 public:
  // Room for `entries` entries of up to `channels` channels, every weight 0, every place owed them
  // and every cache marked. The one call that allocates.
  void reset(u32 entries, u32 channels);
  void clear() noexcept;

  // Entry `entry`'s weights: `weights[c]` for its `count` channels, those past the span 0. Every
  // place is owed them and the entry's cache is marked. An entry past the room is left alone.
  void set(u32 entry, u32 count, std::span<const f32> weights) noexcept;
  // What `set` was last given, `count` floats of it: the shape the next frame draws.
  std::span<const f32> of(u32 entry) const noexcept;

  // The static halves place `place` is owed, into its region: `2 * channels` floats an entry, the
  // static half first. Returns the floats written; a frame after no change reads one count and
  // writes nothing.
  u64 write(FramePlace place, f32* region) noexcept;
  // Whether `place`'s region is behind `entry`'s weights.
  bool owed(u32 entry, FramePlace place) const noexcept {
    return entry < owed_.size() && (owed_[entry] & bit(place)) != 0;
  }

  // An entry's cache to be rebuilt by the next recording.
  void mark(u32 entry) noexcept;
  // Every mark dropped, and what a refused recording took with them: for a caller that keeps what
  // is to be rebuilt itself (shape_cache.h) and marks it afresh for each recording.
  void drop_marks() noexcept;
  // Whether `take` has anything to look at: a mark, or a take whose recording was not accepted.
  bool due() const noexcept { return marked_ || open_; }
  // The rebuilds this recording makes: every marked entry `cached(entry)` answers true for, and
  // those the take before took if its recording was never accepted. Returns how many. A mark on an
  // entry with no cache is dropped: it has nothing to rebuild.
  template <class Cached>
  u32 take(Cached cached) noexcept {
    u32 taken = 0;
    for (u32 e = 0; e < marks_.size(); ++e) {
      const bool wanted = marks_[e] != 0 || (open_ && taken_[e] != 0);
      const bool rebuild = wanted && cached(e);
      taken_[e] = rebuild ? u8{1} : u8{0};
      marks_[e] = 0;
      if (rebuild) ++taken;
    }
    marked_ = false;
    open_ = taken > 0;
    return taken;
  }
  // Whether the last take took `entry`.
  bool taken(u32 entry) const noexcept { return entry < taken_.size() && taken_[entry] != 0; }
  // The queue accepted the recording: what it took is rebuilt.
  void committed() noexcept { open_ = false; }

  // A recording was refused, and the instance records it had taken are on no card.
  void refused() noexcept { resend_ = true; }
  // Whether the recording that asks is to write every entry's record again. Asked once a recording,
  // before its records are taken: recordings refused before that ask nothing and add nothing.
  bool resend() noexcept {
    const bool all = resend_;
    resend_ = false;
    return all;
  }

  u32 entries() const noexcept { return owed_.size(); }

 private:
  static_assert(FramePlaces::k_places <= 8, "a place is a bit of a u8");
  static constexpr u8 k_every_place = static_cast<u8>((1u << FramePlaces::k_places) - 1u);
  static constexpr u8 bit(FramePlace place) noexcept {
    return static_cast<u8>(1u << place.index());
  }

  Vector<f32> weights_;  // `channels_` an entry
  Vector<u32> counts_;   // an entry's own channels
  Vector<u8> owed_;      // an entry's places not yet told
  Vector<u8> marks_;     // an entry's cache to rebuild
  Vector<u8> taken_;     // and the last take's set
  u32 channels_ = 0;
  u32 owing_[FramePlaces::k_places] = {};  // entries a place is owed
  bool marked_ = false;
  bool open_ = false;    // a take whose recording has not been accepted
  bool resend_ = false;  // a refusal no recording has made good
};

}  // namespace engine::renderer

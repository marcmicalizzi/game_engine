// **A changed static shape is told a frame place at a time** (static_shapes.h; renderer.md, the
// section of that name; roadmap R425). No device and no clock: which copy of the weights a frame
// is told to read, and when a copy is written, over every order of accepted and failed recordings.
// `motion_tests.cpp` holds that a renderer's own regions are written by this and nothing else.

#include "../src/shape_import.h"

#include <core/containers/vector.h>
#include <domain/gfx/device.h>
#include <domain/gfx/render_graph.h>
#include <systems/renderer/frame_places.h>
#include <systems/renderer/static_shapes.h>

#include <doctest/doctest.h>

#include <initializer_list>
#include <span>
#include <string>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr u32 k_entries = 3;
constexpr u32 k_channels = 4;
constexpr u32 k_counts[k_entries] = {4u, 2u, 0u};  // two rigs, and an entry with no channel
constexpr u32 k_region = k_entries * 2 * k_channels;
constexpr f32 k_untouched = -7.0f;  // what no write of a static half may move

// The weights' buffer as the host sees it, a region a place.
struct Regions {
  f32 at[FramePlaces::k_places][k_region];
  Regions() {
    for (auto& region : at)
      for (f32& value : region)
        value = k_untouched;
  }
};

// Channel `c` of entry `e` at its `turn`-th shape: no two alike, and never the sentinel.
f32 weight_of(u32 e, u32 c, u32 turn) {
  return 1.0f + static_cast<f32>(turn * 16u + e * k_channels + c);
}

void shape_of(u32 e, u32 turn, f32 (&out)[k_channels]) {
  for (u32 c = 0; c < k_channels; ++c)
    out[c] = weight_of(e, c, turn);
}

struct Faults {
  u32 elsewhere = 0;  // values moved in a region that is not the recording's place
  u32 stale = 0;      // static weights of the recording's own region that are not the settled ones
  u32 outside = 0;    // a pose half, or a channel the entry does not have, moved
};

// What a write is compared by: `now` against `before`, the recording's place `place`, the settled
// shapes at `turns`.
void judge(const Regions& now, const Regions& before, u32 place, const u32 (&turns)[k_entries],
           Faults& out) {
  for (u32 p = 0; p < FramePlaces::k_places; ++p) {
    for (u32 k = 0; k < k_region; ++k) {
      if (p != place && now.at[p][k] != before.at[p][k]) ++out.elsewhere;
      const u32 e = k / (2 * k_channels);
      const u32 c = k % (2 * k_channels);
      if (c >= k_counts[e]) {
        if (now.at[p][k] != k_untouched) ++out.outside;
      } else if (p == place && now.at[p][k] != weight_of(e, c, turns[e])) {
        ++out.stale;
      }
    }
  }
}

// The rule a count of recordings would keep: a change is written by the next `k_places`
// recordings, whichever places they are. Here to show what a failed recording does to it.
struct Countdown {
  f32 weights[k_entries][k_channels] = {};
  u32 left[k_entries] = {};
  void set(u32 e, const f32 (&w)[k_channels]) {
    for (u32 c = 0; c < k_channels; ++c)
      weights[e][c] = w[c];
    left[e] = FramePlaces::k_places;
  }
  void write(f32* region) {
    for (u32 e = 0; e < k_entries; ++e) {
      if (left[e] == 0) continue;
      --left[e];
      for (u32 c = 0; c < k_counts[e]; ++c)
        region[e * 2 * k_channels + c] = weights[e][c];
    }
  }
};

constexpr u32 k_steps = 10;

// `k_steps` recordings after a load that told every place: recording r is preceded by a change of
// entry 0 where bit r of `changes` is set and of entry 1 where it is set and r is odd, and fails
// (written, never submitted) where bit r of `fails` is.
Faults run(u32 changes, u32 fails, bool countdown) {
  StaticShapes shapes;
  Countdown count;
  shapes.reset(k_entries, k_channels);
  u32 turns[k_entries] = {};
  Regions regions;
  const auto change = [&](u32 e) {
    f32 w[k_channels];
    shape_of(e, turns[e], w);
    shapes.set(e, k_counts[e], std::span<const f32>(w, k_counts[e]));
    count.set(e, w);
  };
  for (u32 e = 0; e < k_entries; ++e)
    change(e);
  for (u32 p = 0; p < FramePlaces::k_places; ++p) {
    if (countdown) {
      count.write(regions.at[p]);
    } else {
      (void)shapes.write(place_at(p), regions.at[p]);
    }
  }
  FramePlaces places;
  places.reset(2);
  Faults faults;
  for (u32 r = 0; r < k_steps; ++r) {
    const Regions before = regions;
    if (((changes >> r) & 1u) != 0) {
      ++turns[0];
      change(0);
      if ((r & 1u) != 0) {
        ++turns[1];
        change(1);
      }
    }
    const FramePlace place = places.write();
    if (countdown) {
      count.write(regions.at[place.index()]);
    } else {
      (void)shapes.write(place, regions.at[place.index()]);
    }
    judge(regions, before, place.index(), turns, faults);
    if (((fails >> r) & 1u) == 0) places.commit();
  }
  return faults;
}

}  // namespace

// Whatever fails and whenever the shape changes, a recording moves bytes in its own place alone,
// which no frame on the card was told to read (motion_tests.cpp, "frame places: no recording
// writes a region a frame on the card was told to read"), and reads every weight settled. The
// count has teeth: lowered once a recording it holds while none fails and leaves a place with the
// old shape once one does.
TEST_CASE("static shapes: a recording writes its own place and reads the settled weights") {
  Faults kept;
  Faults counted;
  for (const u32 changes : {0x001u, 0x003u, 0x155u, 0x2aau, 0x3ffu, 0x049u}) {
    for (u32 fails = 0; fails < (1u << k_steps); ++fails) {
      const Faults a = run(changes, fails, false);
      kept.elsewhere += a.elsewhere;
      kept.stale += a.stale;
      kept.outside += a.outside;
      counted.stale += run(changes, fails, true).stale;
    }
    CAPTURE(changes);
    CHECK(run(changes, 0u, true).stale == 0u);
  }
  CHECK(kept.elsewhere == 0u);
  CHECK(kept.stale == 0u);
  CHECK(kept.outside == 0u);
  CHECK(counted.stale > 0u);
}

// The change itself touches no region: what a host that changes a shape between two frames may
// have on the card is left as it is, and every place is owed the shape until its turn.
TEST_CASE("static shapes: a change is owed to every place, and a still scene writes nothing") {
  StaticShapes shapes;
  shapes.reset(k_entries, k_channels);
  CHECK(shapes.entries() == k_entries);
  Regions regions;
  for (u32 p = 0; p < FramePlaces::k_places; ++p)
    (void)shapes.write(place_at(p), regions.at[p]);
  for (u32 p = 0; p < FramePlaces::k_places; ++p) {
    CHECK_FALSE(shapes.owed(0, place_at(p)));
    CHECK(shapes.write(place_at(p), regions.at[p]) == 0u);
  }
  // Two weights for four channels: the rest are zero, as a shorter span always meant.
  const f32 two[2] = {0.5f, -0.25f};
  shapes.set(0, k_counts[0], std::span<const f32>(two, 2));
  shapes.set(0, k_counts[0], std::span<const f32>(two, 2));  // changed twice is owed once
  const std::span<const f32> held = shapes.of(0);
  REQUIRE(held.size() == 4u);
  CHECK(held[0] == 0.5f);
  CHECK(held[1] == -0.25f);
  CHECK(held[2] == 0.0f);
  CHECK(held[3] == 0.0f);
  for (u32 p = 0; p < FramePlaces::k_places; ++p) {
    CHECK(shapes.owed(0, place_at(p)));
    CHECK_FALSE(shapes.owed(1, place_at(p)));
  }
  CHECK(shapes.write(place_at(1), regions.at[1]) == 4u);  // floats, what the frame counts
  CHECK_FALSE(shapes.owed(0, place_at(1)));
  CHECK(shapes.owed(0, place_at(0)));
  CHECK(shapes.write(place_at(1), regions.at[1]) == 0u);  // the place again, after a failure
  CHECK(shapes.write(place_at(2), regions.at[2]) == 4u);
  CHECK(shapes.write(place_at(0), regions.at[0]) == 4u);
  for (u32 p = 0; p < FramePlaces::k_places; ++p) {
    CHECK(regions.at[p][0] == 0.5f);
    CHECK(shapes.write(place_at(p), regions.at[p]) == 0u);
  }
  // An entry the store has no room for is nobody's.
  shapes.set(k_entries, 1u, std::span<const f32>(two, 1));
  CHECK(shapes.of(k_entries).empty());
  shapes.clear();
  CHECK(shapes.entries() == 0u);
  CHECK_FALSE(shapes.due());
}

// A rebuild is a dispatch of the recording that took it. A recording that is never accepted
// rebuilt nothing, so what it took is taken again; an accepted one's is settled.
TEST_CASE("static shapes: a rebuild taken by a recording that failed is taken again") {
  StaticShapes shapes;
  shapes.reset(k_entries, k_channels);
  const auto cached = [](u32 e) { return e != 2u; };  // the last entry has no cache
  REQUIRE(shapes.due());  // every cache is empty at the load
  CHECK(shapes.take(cached) == 2u);
  CHECK(shapes.taken(0));
  CHECK(shapes.taken(1));
  CHECK_FALSE(shapes.taken(2));
  shapes.committed();
  CHECK_FALSE(shapes.due());

  const f32 one[1] = {1.0f};
  shapes.set(0, k_counts[0], std::span<const f32>(one, 1));
  REQUIRE(shapes.due());
  CHECK(shapes.take(cached) == 1u);
  // Never accepted, and another entry changes before the next recording: both are due.
  CHECK(shapes.due());
  shapes.set(1, k_counts[1], std::span<const f32>(one, 1));
  CHECK(shapes.take(cached) == 2u);
  CHECK(shapes.take(cached) == 2u);  // and again, as often as it fails
  shapes.committed();
  CHECK_FALSE(shapes.due());
  // A mark on an entry with no cache asks for nothing and does not stand.
  shapes.set(2, k_counts[2], {});
  CHECK(shapes.due());
  CHECK(shapes.take(cached) == 0u);
  CHECK_FALSE(shapes.due());
  // A caller that keeps its own account (shape_cache.h, R25) starts each recording from nothing,
  // whether the last was accepted or not.
  shapes.set(0, k_counts[0], {});
  CHECK(shapes.take(cached) == 1u);
  shapes.drop_marks();
  CHECK_FALSE(shapes.due());
  shapes.mark(1);
  CHECK(shapes.take(cached) == 1u);
  CHECK(shapes.taken(1));
  CHECK_FALSE(shapes.taken(0));
}

namespace {

constexpr u32 k_most_sets = 3;
constexpr u32 k_set_frames = 5;

// A streamed world's table sets, as `GpuScene::prepare_tables` keeps them: a record written is
// owed to every set; a recording with anything changed flips to the next set and takes what that
// set is owed, whether it is then accepted or not; one with nothing changed draws from the set the
// last recording left. Frame r is preceded by a padding that grows where bit r of `grows` is set
// and by a tile arriving where bit r of `tiles` is, and is refused where bit r of `fails` is.
// Returns the records an accepted frame culled by that were not the newest.
//
// With `lately`, not `StaticShapes`' rule but the one it is not: a refusal puts back the records
// changed since a recording was last accepted.
u32 stale_paddings(StaticShapes& shapes, u32 sets, u32 grows, u32 tiles, u32 fails, bool lately) {
  shapes.reset(k_entries, k_channels);
  u32 newest[k_entries] = {};
  u32 card[k_most_sets][k_entries] = {};
  bool owed[k_most_sets][k_entries] = {};
  bool recent[k_entries] = {};
  u32 current = 0;
  bool changed = false;
  const auto write_record = [&](u32 e) {
    for (u32 s = 0; s < sets; ++s)
      owed[s][e] = true;
    changed = true;
  };
  u32 stale = 0;
  for (u32 r = 0; r < k_set_frames; ++r) {
    if (((grows >> r) & 1u) != 0) {
      const u32 e = r % k_entries;
      ++newest[e];
      recent[e] = true;
      write_record(e);
    }
    if (((tiles >> r) & 1u) != 0) changed = true;
    const bool accepted = ((fails >> r) & 1u) == 0;
    if (!lately && shapes.resend()) {
      for (u32 e = 0; e < k_entries; ++e)
        write_record(e);
    }
    if (changed) {
      changed = false;
      current = (current + 1) % sets;
      for (u32 e = 0; e < k_entries; ++e) {
        if (owed[current][e] && accepted) card[current][e] = newest[e];
        owed[current][e] = false;
      }
    }
    if (!accepted) {
      shapes.refused();
      for (u32 e = 0; e < k_entries; ++e)
        if (lately && recent[e]) write_record(e);
      continue;
    }
    shapes.committed();
    for (u32 e = 0; e < k_entries; ++e) {
      recent[e] = false;
      if (card[current][e] != newest[e]) ++stale;
    }
  }
  return stale;
}

}  // namespace

// **No accepted frame culls a shape by an old padding**, whatever was refused, with two table sets
// and with three. The rule that puts back only what changed since the last accepted frame has the
// hole the first check walks: a padding grows and a frame is accepted on one set, a tile's frame
// flips to the other, which is owed it still, and is refused, and the frame after draws from there.
// Leave `refused` empty and the second check fails too.
TEST_CASE("static shapes: after a refusal no table set is left with an old padding") {
  StaticShapes shapes;  // one, so that its room is made once
  CHECK(stale_paddings(shapes, 2, 0x1u, 0x2u, 0x2u, true) > 0u);
  CHECK(stale_paddings(shapes, 2, 0x1u, 0x2u, 0x2u, false) == 0u);
  constexpr u32 k_masks = 1u << k_set_frames;
  for (u32 sets = 2; sets <= k_most_sets; ++sets) {
    CAPTURE(sets);
    u32 kept = 0;
    u32 lately = 0;
    for (u32 grows = 0; grows < k_masks; ++grows) {
      for (u32 tiles = 0; tiles < k_masks; ++tiles) {
        for (u32 fails = 0; fails < k_masks; ++fails) {
          kept += stale_paddings(shapes, sets, grows, tiles, fails, false);
          lately += stale_paddings(shapes, sets, grows, tiles, fails, true);
        }
      }
    }
    CHECK(kept == 0u);
    CHECK(lately > 0u);
  }
}

// A refusal is made good once, by the next recording that gets as far as asking, however many were
// refused before it, so the list the records wait on does not grow a refusal at a time.
TEST_CASE("static shapes: refusals in a row are made good once") {
  StaticShapes shapes;
  shapes.reset(k_entries, k_channels);
  CHECK_FALSE(shapes.resend());
  shapes.refused();
  shapes.refused();
  shapes.drop_marks();  // the caches' account is another
  (void)shapes.take([](u32) { return true; });
  CHECK(shapes.resend());
  CHECK_FALSE(shapes.resend());
  shapes.refused();
  shapes.clear();
  CHECK_FALSE(shapes.resend());
}

// The cache is one buffer the frames in flight share, so the frame that writes a changed shape
// over an old one waits for the pool passes of the frame before: the import names their read. A
// frame that rebuilds nothing is given no barrier by it. Import the buffer naming nothing and the
// first count falls to 0. (The form is "motion: the first write of a buffer the frame before read
// waits for that read", R421.)
TEST_CASE("static shapes: a rebuild waits for the frame before's read of the cache") {
  using gfx::MemoryAccess;
  using gfx::PipelineStage;
  gfx::Device device;  // never opened: compile() touches no device for imported resources
  gfx::BufferResource fake{};
  fake.size = 256;
  auto has = [](MemoryAccess mask, MemoryAccess bits) { return (mask & bits) == bits; };
  for (const bool rebuilds : {true, false}) {
    CAPTURE(rebuilds);
    gfx::RenderGraph graph(device);
    const gfx::RgBuffer cache = import_shape_cache(graph, fake);
    if (rebuilds) {
      graph.add_pass(
          "deform cache", gfx::PassKind::Compute,
          [&](gfx::PassBuilder& b) { b.write(cache, gfx::Access::ComputeWrite); },
          [](gfx::CommandList, gfx::RenderGraph&) {});
    }
    graph.add_pass(
        "deform", gfx::PassKind::Compute,
        [&](gfx::PassBuilder& b) { b.read(cache, gfx::Access::ComputeRead); },
        [](gfx::CommandList, gfx::RenderGraph&) {});
    std::string error;
    REQUIRE_MESSAGE(graph.compile(&error), error);
    if (!rebuilds) {
      CHECK(graph.pass_barrier_count(0) == 0u);
      graph.reset();
      continue;
    }
    REQUIRE(graph.pass_barrier_count(0) == 1u);
    CHECK(graph.pass_barrier(0, 0).src_stage == PipelineStage::ComputeShader);
    CHECK(has(graph.pass_barrier(0, 0).src_access, MemoryAccess::MemoryRead));
    CHECK(graph.pass_barrier(0, 0).dst_stage == PipelineStage::ComputeShader);
    REQUIRE(graph.pass_barrier_count(1) == 1u);  // and this frame's pool pass for the rebuild
    CHECK(graph.pass_barrier(1, 0).src_stage == PipelineStage::ComputeShader);
    graph.reset();
  }
}

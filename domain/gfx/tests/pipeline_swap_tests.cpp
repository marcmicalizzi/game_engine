// A settings change's list, swapped at a frame's boundary (pipeline_swap.h; roadmap R405, its
// first part; ADR-0087 decision 9; gfx.md, "A settings change swapped at a frame's boundary"), and
// the queue's two kinds of region (pipeline_queue.h): no device. The queue is driven as its own
// cases drive it, through a fake compiler and ticks of the case's own, and each frame's boundary is
// a call the case makes, so every rule is held by a count or by the list a frame was given.

#include <domain/gfx/pipeline_queue.h>
#include <domain/gfx/pipeline_swap.h>

#include <doctest/doctest.h>

#include <set>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::gfx;

namespace {

constexpr u64 k_gib = u64{1} << 30;
constexpr u64 k_mib = u64{1} << 20;

// The forest's cold resolve holds about 5.4 GB while it compiles (ADR-0087, Consequences): two of
// them do not fit a 6 GiB allowance, one does.
constexpr u64 k_heavy = 5400 * k_mib;
constexpr u64 k_allowance = 6 * k_gib;

PipelineQueueEntryDesc desc(PipelineKey key, u64 cold_peak_bytes = 64 * k_mib) {
  PipelineQueueEntryDesc d;
  d.key = key;
  d.spirv_bytes = 100000;
  d.cold_peak_bytes = cold_peak_bytes;
  d.shader = "fake";
  d.entry = "main";
  return d;
}

void want(PipelineQueue& queue, PipelineRegionId region, std::vector<PipelineQueueEntryDesc> list,
          PipelineWantKind kind) {
  queue.want(region, list.data(), static_cast<u32>(list.size()), kind);
}

std::string entry_state(const PipelineQueue& queue, PipelineKey key) {
  return pipeline_entry_state_name(queue.entry_state(key));
}

std::string region_state(const PipelineQueue& queue, PipelineRegionId region) {
  return pipeline_region_state_name(queue.region_state(region));
}

// The driver as the queue sees it (pipeline_queue_tests.cpp's): no cache control here, so every
// creation is a create job; a key set to fail fails, any other is made cold the first time.
struct FakeCompiler {
  std::set<PipelineKey> cached;
  std::set<PipelineKey> failing;

  PipelineJobResult run(const PipelineJob& job) {
    PipelineJobResult result;
    if (failing.count(job.key) != 0) {
      result.outcome = PipelineJobOutcome::failed;
      return result;
    }
    result.outcome = PipelineJobOutcome::made;
    result.from_cache = cached.count(job.key) != 0;
    cached.insert(job.key);
    return result;
  }
};

PipelineQueueConfig one_at_a_time() {
  PipelineQueueConfig c;
  c.max_jobs = 1;
  c.cold_allowance_bytes = k_allowance;
  c.cache_control = false;
  return c;
}

// One frame's boundary, as the renderer's would be: the pending region's state read from the queue
// and handed to the swap, and the regions it hands back released on the queue.
PipelineSwapStep boundary(PipelineSwap& swap, PipelineQueue& queue, u64 frame) {
  const PipelineRegionId region = swap.pending_region();
  const PipelineRegionState state =
      region != 0 ? queue.region_state(region) : PipelineRegionState::unknown;
  const PipelineSwapStep step = swap.boundary(frame, state);
  if (step.release != 0) queue.release(step.release);
  return step;
}

// Starts the next job the rules allow and finishes it through `fake` at `now_us`; false when none
// may start.
bool run_one(PipelineQueue& queue, FakeCompiler& fake, u64 now_us) {
  PipelineJob job;
  if (!queue.next(job)) return false;
  queue.finish(job, fake.run(job), now_us);
  return true;
}

}  // namespace

TEST_CASE("pipeline swap: a frame is given the old list until every entry of the new one is made") {
  PipelineQueue queue(one_at_a_time());
  FakeCompiler fake;
  PipelineSwap swap(100, PipelineSwapConfig{});
  const PipelineSwapAsk asked = swap.ask(200);
  REQUIRE(asked.want != 0);
  CHECK(asked.release == 0);
  CHECK(asked.want >= k_settings_region_base);
  want(queue, asked.want, {desc(1), desc(2), desc(3)}, PipelineWantKind::settings);

  // Each frame: its boundary, then one job of the queue's between it and the next. A frame drawn
  // from the new list before the third entry is made, or from half of each, fails the count.
  std::vector<PipelineListKey> drawn_by_frame;
  u64 swap_frame = 0;
  for (u64 frame = 1; frame <= 8; ++frame) {
    const PipelineSwapStep step = boundary(swap, queue, frame);
    if (step.swapped) swap_frame = frame;
    drawn_by_frame.push_back(swap.drawn_list());
    const PipelineRegionProgress progress = queue.region_progress(asked.want);
    INFO("frame " << frame << ": " << progress.made << " of " << progress.entries << " made");
    (void)run_one(queue, fake, frame * 1000);
  }
  // Frames 1 to 3 draw 100 while entries 1, 2 and 3 are made after them; the region is ready after
  // frame 3's job and the swap is the next boundary, frame 4's.
  CHECK(swap_frame == 4);
  const std::vector<PipelineListKey> expected = {100, 100, 100, 200, 200, 200, 200, 200};
  CHECK(drawn_by_frame == expected);
  CHECK(swap.counts().swapped == 1);
  CHECK(swap.counts().frames_waited == 3);
  CHECK(swap.counts().longest_frames == 3);
  CHECK(swap.state() == PipelineSwapState::idle);
}

TEST_CASE("pipeline swap: the swap is made once, at a boundary, and its region is released") {
  PipelineQueue queue(one_at_a_time());
  FakeCompiler fake;
  PipelineSwap swap(100, PipelineSwapConfig{});
  const PipelineSwapAsk asked = swap.ask(200);
  want(queue, asked.want, {desc(1)}, PipelineWantKind::settings);
  REQUIRE(run_one(queue, fake, 10));
  // Made between two boundaries: the list a frame was given does not change until the next one.
  CHECK(region_state(queue, asked.want) == "ready");
  CHECK(swap.drawn_list() == 100);
  const PipelineSwapStep first = boundary(swap, queue, 1);
  CHECK(first.swapped);
  CHECK(first.release == asked.want);
  CHECK(region_state(queue, asked.want) == "unknown");  // released by the boundary's owner
  u32 swaps = 1;
  for (u64 frame = 2; frame <= 6; ++frame)
    swaps += boundary(swap, queue, frame).swapped ? 1u : 0u;
  CHECK(swaps == 1);
  CHECK(swap.counts().swapped == 1);
  CHECK(swap.drawn_list() == 200);
  CHECK(swap.pending() == 0);
}

TEST_CASE("pipeline swap: a superseded list is released, not started further, and never drawn") {
  PipelineQueue queue(one_at_a_time());
  FakeCompiler fake;
  PipelineSwap swap(100, PipelineSwapConfig{});
  const PipelineSwapAsk b = swap.ask(200);
  want(queue, b.want, {desc(11), desc(12)}, PipelineWantKind::settings);
  CHECK_FALSE(boundary(swap, queue, 1).swapped);
  PipelineJob in_flight;
  REQUIRE(queue.next(in_flight));  // entry 11 in flight when the second change comes
  CHECK(in_flight.key == 11);

  // The second change: the first's region comes back to be released, and nothing queues behind.
  const PipelineSwapAsk c = swap.ask(300);
  CHECK(c.release == b.want);
  REQUIRE(c.want != 0);
  CHECK(c.want != b.want);
  queue.release(c.release);
  want(queue, c.want, {desc(21)}, PipelineWantKind::settings);
  CHECK(entry_state(queue, 12) == "unwanted");  // never started
  PipelineJob none;
  CHECK_FALSE(queue.next(none));  // the one job's place is 11's until it ends
  queue.finish(in_flight, fake.run(in_flight), 20);
  CHECK(entry_state(queue, 11) == "ready");  // finished and made: the owner's to destroy

  std::vector<PipelineListKey> drawn;
  for (u64 frame = 2; frame <= 5; ++frame) {
    (void)boundary(swap, queue, frame);
    drawn.push_back(swap.drawn_list());
    (void)run_one(queue, fake, frame * 1000);
  }
  bool b_drawn = false;
  for (const PipelineListKey list : drawn)
    b_drawn = b_drawn || list == 200;
  CHECK_FALSE(b_drawn);
  CHECK(swap.drawn_list() == 300);
  CHECK(entry_state(queue, 12) == "unwanted");
  CHECK(fake.cached.count(12) == 0);  // no job was ever started for it
  CHECK(c.superseded == b.table);
  // A job is counted under the kind it started as: 11 started as a settings job and finished after
  // its region was released (no region wanting it at its finish), and is still the settings'.
  CHECK(queue.counts(PipelineWantKind::settings).compiled_cold == 2);  // 11 and 21
  CHECK(queue.counts().compiled_cold == 0);
  CHECK(swap.counts().superseded == 1);
  CHECK(swap.counts().swapped == 1);
}

TEST_CASE("pipeline swap: the drawn list asked again drops the pending change; the pending one "
          "asked again changes nothing") {
  PipelineSwap swap(100, PipelineSwapConfig{});
  CHECK(swap.ask(100).want == 0);  // nothing pending: the drawn list is not made again
  CHECK(swap.counts().unchanged == 1);
  const PipelineSwapAsk b = swap.ask(200);
  REQUIRE(b.want != 0);
  const PipelineSwapAsk again = swap.ask(200);
  CHECK(again.want == 0);
  CHECK(again.release == 0);
  CHECK(swap.pending_region() == b.want);
  CHECK(swap.counts().unchanged == 2);
  const PipelineSwapAsk back = swap.ask(100);
  CHECK(back.want == 0);
  CHECK(back.release == b.want);
  CHECK(swap.pending() == 0);
  CHECK(swap.state() == PipelineSwapState::idle);
  CHECK(swap.counts().superseded == 1);
  CHECK(swap.counts().asked == 1);
}

TEST_CASE("pipeline swap: the old list is kept until the frames in flight that drew it are done") {
  PipelineSwapConfig config;
  config.frames_in_flight = 2;
  PipelineSwap swap(100, config);
  const PipelineSwapAsk b = swap.ask(200);
  REQUIRE(b.table != 0);
  CHECK(b.table != k_load_table);
  // The swap at frame 10: frame 9 was the last to draw the load's table, and its slot has been
  // waited on by frame 11's start at the earliest; the rule keeps it one frame longer, to frame
  // 12, as R402b's fact set does.
  const PipelineSwapStep at_10 = swap.boundary(10, PipelineRegionState::ready);
  CHECK(at_10.swapped);
  CHECK(at_10.retire == 0);
  CHECK(swap.retiring() == k_load_table);
  CHECK(swap.drawn() == b.table);
  // A second change made ready at frame 11 waits for the load's table to go: one at a time.
  const PipelineSwapAsk c = swap.ask(300);
  REQUIRE(c.table != 0);
  const PipelineSwapStep at_11 = swap.boundary(11, PipelineRegionState::ready);
  CHECK_FALSE(at_11.swapped);
  CHECK(at_11.retire == 0);
  CHECK(swap.drawn_list() == 200);
  CHECK(swap.counts().held_by_retired == 1);
  // Frame 12: 100 is handed back first, then 300 goes in and 200 retires in its turn.
  const PipelineSwapStep at_12 = swap.boundary(12, PipelineRegionState::ready);
  CHECK(at_12.retire == k_load_table);
  CHECK(at_12.swapped);
  CHECK(swap.drawn_list() == 300);
  CHECK(swap.drawn() == c.table);
  CHECK(swap.retiring() == b.table);
  CHECK(swap.boundary(13, PipelineRegionState::unknown).retire == 0);
  CHECK(swap.boundary(14, PipelineRegionState::unknown).retire == b.table);
  CHECK(swap.counts().retired == 2);
  CHECK(swap.counts().swapped == 2);
}

TEST_CASE("pipeline swap: a list asked again while its old table retires is a new table, and "
          "nothing drawn is retired") {
  // A to B to A within the frames in flight: the key A recurs, the tables do not. Were tables
  // named by their key, the boundary that puts the second A in would also hand back A to be
  // destroyed: the table just put in.
  PipelineSwapConfig config;
  config.frames_in_flight = 2;
  PipelineSwap swap(100, config);
  const PipelineSwapAsk b = swap.ask(200);
  REQUIRE(b.table != 0);
  CHECK(swap.boundary(10, PipelineRegionState::ready).swapped);  // B in, the load's A retiring
  const PipelineSwapAsk a_again = swap.ask(100);  // back to A while the first A retires
  REQUIRE(a_again.table != 0);
  CHECK(a_again.table != k_load_table);
  CHECK(a_again.table != b.table);
  u32 load_retired = 0;
  u32 drawn_retired = 0;
  for (u64 frame = 11; frame <= 20; ++frame) {
    const PipelineSwapStep step = swap.boundary(frame, PipelineRegionState::ready);
    load_retired += step.retire == k_load_table ? 1u : 0u;
    drawn_retired += step.retire != 0 && step.retire == swap.drawn() ? 1u : 0u;
  }
  CHECK(load_retired == 1);   // the first A's table, exactly once
  CHECK(drawn_retired == 0);  // never the table a frame is given
  CHECK(swap.drawn() == a_again.table);
  CHECK(swap.drawn_list() == 100);
  CHECK(swap.counts().retired == 2);  // the load's and B's
  CHECK(swap.counts().swapped == 2);
}

TEST_CASE("pipeline swap: a list that fails is never drawn and the drawn list stays") {
  PipelineQueue queue(one_at_a_time());
  FakeCompiler fake;
  fake.failing.insert(2);
  PipelineSwap swap(100, PipelineSwapConfig{});
  const PipelineSwapAsk asked = swap.ask(200);
  want(queue, asked.want, {desc(1), desc(2)}, PipelineWantKind::settings);
  PipelineTableId failed = 0;
  for (u64 frame = 1; frame <= 5; ++frame) {
    const PipelineSwapStep step = boundary(swap, queue, frame);
    CHECK_FALSE(step.swapped);
    if (step.failed != 0) failed = step.failed;
    CHECK(swap.drawn_list() == 100);
    (void)run_one(queue, fake, frame * 1000);
  }
  CHECK(failed == asked.table);
  CHECK(swap.state() == PipelineSwapState::failed);
  CHECK(swap.counts().failed == 1);
  CHECK(region_state(queue, asked.want) == "unknown");  // released
  CHECK(queue.counts(PipelineWantKind::settings).failed == 1);
  CHECK(queue.counts(PipelineWantKind::settings).regions_failed == 1);
  // The next ask starts over.
  CHECK(swap.ask(300).want != 0);
  CHECK(swap.state() == PipelineSwapState::pending);
}

TEST_CASE("pipeline swap: the queue's allowance holds across a change and a superseded one") {
  // One heavy streaming compile in flight; a settings change's heavy entry does not start beside
  // it (5.4 GB + 5.4 GB > 6 GiB), and the change that supersedes it does not start beside the
  // superseded one's job, which cannot be cut short.
  PipelineQueueConfig config = one_at_a_time();
  config.max_jobs = 4;  // the threads would allow more: only the allowance holds them
  PipelineQueue queue(config);
  FakeCompiler fake;
  want(queue, 1, {desc(501, k_heavy)}, PipelineWantKind::streaming);
  PipelineJob streaming;
  REQUIRE(queue.next(streaming));
  CHECK(streaming.key == 501);

  PipelineSwap swap(100, PipelineSwapConfig{});
  const PipelineSwapAsk b = swap.ask(200);
  want(queue, b.want, {desc(601, k_heavy)}, PipelineWantKind::settings);
  PipelineJob job;
  CHECK_FALSE(queue.next(job));
  CHECK(queue.cold_in_flight() == 1);
  queue.finish(streaming, fake.run(streaming), 10);
  PipelineJob settings_b;
  REQUIRE(queue.next(settings_b));
  CHECK(settings_b.key == 601);

  const PipelineSwapAsk c = swap.ask(300);
  queue.release(c.release);
  want(queue, c.want, {desc(701, k_heavy)}, PipelineWantKind::settings);
  CHECK_FALSE(queue.next(job));  // 601 still holds its 5.4 GB
  CHECK(queue.cold_in_flight() == 1);
  queue.finish(settings_b, fake.run(settings_b), 20);
  PipelineJob settings_c;
  REQUIRE(queue.next(settings_c));
  CHECK(settings_c.key == 701);
  queue.finish(settings_c, fake.run(settings_c), 30);

  CHECK(queue.counts(PipelineWantKind::streaming).cold_in_flight_peak == 1);
  CHECK(queue.counts(PipelineWantKind::settings).cold_in_flight_peak == 1);
  CHECK(boundary(swap, queue, 1).swapped);
  CHECK(swap.drawn_list() == 300);
}

TEST_CASE("pipeline queue: a settings change's counts are its own and streaming's are its own") {
  PipelineQueue queue(one_at_a_time());
  FakeCompiler fake;
  // Streaming wants 1 and 2; a settings change wants 3 and 1 (1 is wanted by streaming too, and
  // is counted there: streaming would have made it anyway).
  want(queue, 7, {desc(1), desc(2)}, PipelineWantKind::streaming);
  const PipelineRegionId settings = k_settings_region_base;
  want(queue, settings, {desc(3), desc(1)}, PipelineWantKind::settings);
  CHECK_FALSE(queue.wait(settings, 5));  // its region late: a settings region's lateness
  while (run_one(queue, fake, 50)) {
  }
  const PipelineQueueCounts& streaming_counts = queue.counts(PipelineWantKind::streaming);
  const PipelineQueueCounts& settings_counts = queue.counts(PipelineWantKind::settings);
  CHECK(streaming_counts.compiled_cold == 2);  // 1 and 2
  CHECK(settings_counts.compiled_cold == 1);   // 3
  CHECK(streaming_counts.regions_wanted == 1);
  CHECK(settings_counts.regions_wanted == 1);
  CHECK(streaming_counts.regions_late == 0);
  CHECK(settings_counts.regions_late == 1);
  CHECK(settings_counts.longest_wait_us == 45);
  CHECK(streaming_counts.longest_wait_us == 0);
  // `counts()` is streaming's, as every caller before R405 read it.
  CHECK(queue.counts().compiled_cold == 2);
  CHECK(queue.counts().regions_late == 0);
  const PipelineRegionProgress progress = queue.region_progress(settings);
  CHECK(progress.entries == 2);
  CHECK(progress.made == 2);
  CHECK(progress.failed == 0);
  CHECK(queue.region_progress(12345).entries == 0);
}

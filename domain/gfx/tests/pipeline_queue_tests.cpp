// The pipeline queue's rules (pipeline_queue.h; roadmap R402, its first part; ADR-0087 decisions
// 4, 5, 6 and 10; gfx.md, "The pipeline queue"): no device. A fake compiler answers each job from
// a set of keys it calls cached, and the cases finish jobs in the order they choose with ticks of
// their own, so every rule is held by a count and nothing depends on a thread or a clock.

#include <domain/gfx/pipeline_queue.h>
#include <domain/gfx/pipeline_runner.h>

#include <doctest/doctest.h>

#include <atomic>
#include <set>
#include <string>
#include <thread>
#include <vector>

using namespace engine;
using namespace engine::gfx;

namespace {

constexpr u64 k_gib = u64{1} << 30;
constexpr u64 k_mib = u64{1} << 20;

PipelineQueueEntryDesc desc(PipelineKey key, u64 cold_peak_bytes = 64 * k_mib) {
  PipelineQueueEntryDesc d;
  d.key = key;
  d.spirv_bytes = 100000;
  d.cold_peak_bytes = cold_peak_bytes;
  d.shader = "fake";
  d.entry = "main";
  return d;
}

void want(PipelineQueue& queue, PipelineRegionId region, std::vector<PipelineQueueEntryDesc> list) {
  queue.want(region, list.data(), static_cast<u32>(list.size()));
}

std::string region_state(const PipelineQueue& queue, PipelineRegionId region) {
  return pipeline_region_state_name(queue.region_state(region));
}

std::string entry_state(const PipelineQueue& queue, PipelineKey key) {
  return pipeline_entry_state_name(queue.entry_state(key));
}

// Every job the rules allow now, in the order the queue gives them.
std::vector<PipelineJob> drain(PipelineQueue& queue) {
  std::vector<PipelineJob> jobs;
  PipelineJob job;
  while (queue.next(job))
    jobs.push_back(job);
  return jobs;
}

// The driver, as the queue sees it: a cache-only ask makes a cached key and refuses any other; a
// creation makes any key not set to fail, says whether it was cached, and caches it.
struct FakeCompiler {
  std::set<PipelineKey> cached;
  std::set<PipelineKey> failing;

  PipelineJobResult run(const PipelineJob& job) {
    PipelineJobResult result;
    if (job.kind == PipelineJobKind::cache_only) {
      result.outcome = cached.count(job.key) != 0 ? PipelineJobOutcome::made
                                                  : PipelineJobOutcome::compile_required;
      return result;
    }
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

// Finishes every job of `jobs` through `fake` at `now_us`.
void finish_all(PipelineQueue& queue, FakeCompiler& fake, const std::vector<PipelineJob>& jobs,
                u64 now_us) {
  for (const PipelineJob& job : jobs)
    queue.finish(job, fake.run(job), now_us);
}

PipelineQueueConfig config(u32 max_jobs, u64 allowance, bool cache_control) {
  PipelineQueueConfig c;
  c.max_jobs = max_jobs;
  c.cold_allowance_bytes = allowance;
  c.cache_control = cache_control;
  return c;
}

}  // namespace

TEST_CASE("pipeline queue: a region whose entries the start made is ready at once and not late") {
  PipelineQueue queue(config(4, 6 * k_gib, true));
  queue.made(desc(1));
  queue.made(desc(2));
  want(queue, 10, {desc(1), desc(2)});
  CHECK(region_state(queue, 10) == "ready");
  CHECK(queue.wait(10, 5));
  PipelineJob job;
  CHECK_FALSE(queue.next(job));
  CHECK(queue.counts().regions_wanted == 1);
  CHECK(queue.counts().regions_late == 0);
  CHECK(queue.counts().cache_asks == 0);
  CHECK(queue.pending() == 0);
}

TEST_CASE("pipeline queue: a warm entry is one cache-only ask and never a cold compile") {
  PipelineQueue queue(config(4, 6 * k_gib, true));
  FakeCompiler fake;
  fake.cached = {1};
  want(queue, 10, {desc(1)});
  const std::vector<PipelineJob> jobs = drain(queue);
  REQUIRE(jobs.size() == 1);
  CHECK(jobs[0].key == 1);
  const bool asked = jobs[0].kind == PipelineJobKind::cache_only;
  CHECK(asked);
  CHECK(entry_state(queue, 1) == "asking");
  finish_all(queue, fake, jobs, 1);
  CHECK(entry_state(queue, 1) == "ready");
  CHECK(region_state(queue, 10) == "ready");
  CHECK(queue.counts().cache_asks == 1);
  CHECK(queue.counts().from_cache == 1);
  CHECK(queue.counts().compile_required == 0);
  CHECK(queue.counts().compiled_cold == 0);
  CHECK(queue.counts().cold_in_flight_peak == 0);
}

// The revert this case is for: `may_start_cold` answering true always. After the asks, three
// creations would start at once (in flight 3, cold 3) where the case holds exactly 1; the counts
// are exact, so the move is 2 against a bound of 0.
TEST_CASE("pipeline queue: one cold compile at a time unless the allowance holds more") {
  SUBCASE("the forest's resolve three times: 5.4 GB each against 6 GB, one at a time") {
    PipelineQueue queue(config(4, 6 * k_gib, true));
    FakeCompiler fake;
    const u64 peak = 54 * k_gib / 10;
    want(queue, 10, {desc(1, peak), desc(2, peak), desc(3, peak)});
    const std::vector<PipelineJob> asks = drain(queue);
    CHECK(asks.size() == 3);  // the asks are not bounded by the allowance
    finish_all(queue, fake, asks, 1);
    CHECK(queue.counts().compile_required == 3);
    for (u32 round = 0; round < 3; ++round) {
      const std::vector<PipelineJob> creates = drain(queue);
      REQUIRE(creates.size() == 1);
      CHECK(queue.in_flight() == 1);
      CHECK(queue.cold_in_flight() == 1);
      finish_all(queue, fake, creates, 2 + round);
    }
    CHECK(queue.counts().compiled_cold == 3);
    CHECK(queue.counts().cold_in_flight_peak == 1);
    CHECK(queue.counts().cold_over_allowance == 0);
    CHECK(region_state(queue, 10) == "ready");
  }
  SUBCASE("three of 1 GB against 2.5 GB: two at once") {
    PipelineQueue queue(config(4, 25 * k_gib / 10, false));
    want(queue, 10, {desc(1, k_gib), desc(2, k_gib), desc(3, k_gib)});
    const std::vector<PipelineJob> creates = drain(queue);
    CHECK(creates.size() == 2);
    CHECK(queue.cold_in_flight() == 2);
    CHECK(queue.counts().cold_in_flight_peak == 2);
  }
  SUBCASE("one over the allowance is made alone, and counted") {
    PipelineQueue queue(config(4, 6 * k_gib, false));
    want(queue, 10, {desc(1, 8 * k_gib), desc(2, k_gib)});
    const std::vector<PipelineJob> creates = drain(queue);
    REQUIRE(creates.size() == 1);
    CHECK(creates[0].key == 1);
    CHECK(queue.counts().cold_over_allowance == 1);
  }
}

// The revert: `before` without its raised clause (the order wanted alone). The first creation is
// then key 1, wanted first, where the case holds key 2, the one a region waits on.
TEST_CASE("pipeline queue: an entry a region waits on goes ahead of entries wanted before it") {
  PipelineQueue queue(config(1, 0, false));
  FakeCompiler fake;
  want(queue, 10, {desc(1)});
  want(queue, 20, {desc(2)});
  CHECK_FALSE(queue.wait(20, 100));
  CHECK(region_state(queue, 20) == "waiting");
  CHECK(queue.counts().regions_late == 1);
  CHECK(queue.counts().raised == 1);
  PipelineJob job;
  REQUIRE(queue.next(job));
  CHECK(job.key == 2);
  queue.finish(job, fake.run(job), 250);
  CHECK(region_state(queue, 20) == "ready");
  CHECK(queue.counts().longest_wait_us == 150);
  REQUIRE(queue.next(job));
  CHECK(job.key == 1);
  queue.finish(job, fake.run(job), 260);
  CHECK(region_state(queue, 10) == "ready");
  CHECK(queue.counts().regions_late == 1);  // region 10 was never waited on
  CHECK(queue.counts().longest_wait_us == 150);

  SUBCASE("among waiting regions, the one that began to wait first") {
    want(queue, 30, {desc(3)});
    want(queue, 40, {desc(4)});
    CHECK_FALSE(queue.wait(40, 300));
    CHECK_FALSE(queue.wait(30, 310));
    REQUIRE(queue.next(job));
    CHECK(job.key == 4);
    queue.finish(job, fake.run(job), 400);
    REQUIRE(queue.next(job));
    CHECK(job.key == 3);
    queue.finish(job, fake.run(job), 500);
    CHECK(queue.counts().longest_wait_us == 190);
    CHECK(queue.counts().regions_late == 3);
  }
}

TEST_CASE("pipeline queue: a cache-only ask is not held behind a cold compile") {
  PipelineQueue queue(config(2, 0, true));
  FakeCompiler fake;
  want(queue, 10, {desc(1)});
  finish_all(queue, fake, drain(queue), 1);  // the ask: a compile is needed
  const std::vector<PipelineJob> cold = drain(queue);
  REQUIRE(cold.size() == 1);
  CHECK(cold[0].kind == PipelineJobKind::create);
  want(queue, 20, {desc(2)});
  const std::vector<PipelineJob> asks = drain(queue);
  REQUIRE(asks.size() == 1);
  const bool asked = asks[0].kind == PipelineJobKind::cache_only;
  CHECK(asked);
  CHECK(queue.in_flight() == 2);
  // Its answer, a compile needed too, waits for the cold compile in flight to end.
  finish_all(queue, fake, asks, 2);
  CHECK(entry_state(queue, 2) == "cold");
  CHECK(drain(queue).empty());
  finish_all(queue, fake, cold, 3);
  const std::vector<PipelineJob> second = drain(queue);
  REQUIRE(second.size() == 1);
  CHECK(second[0].key == 2);
}

TEST_CASE(
    "pipeline queue: without cache control every creation is bounded as cold, and the "
    "feedback tells a cached one apart") {
  PipelineQueue queue(config(4, 0, false));
  FakeCompiler fake;
  fake.cached = {1};
  want(queue, 10, {desc(1), desc(2)});
  std::vector<PipelineJob> jobs = drain(queue);
  REQUIRE(jobs.size() == 1);
  CHECK(jobs[0].key == 1);
  finish_all(queue, fake, jobs, 1);
  CHECK(queue.counts().from_cache == 1);
  jobs = drain(queue);
  REQUIRE(jobs.size() == 1);
  CHECK(jobs[0].key == 2);
  finish_all(queue, fake, jobs, 2);
  CHECK(queue.counts().compiled_cold == 1);
  CHECK(queue.counts().cache_asks == 0);
  CHECK(region_state(queue, 10) == "ready");
}

TEST_CASE(
    "pipeline queue: a released region's entries are not started; one in flight finishes "
    "and stays made") {
  PipelineQueue queue(config(1, 0, false));
  FakeCompiler fake;
  want(queue, 10, {desc(1), desc(2)});
  PipelineJob job;
  REQUIRE(queue.next(job));
  CHECK(job.key == 1);
  queue.release(10);
  CHECK(region_state(queue, 10) == "unknown");
  CHECK(entry_state(queue, 2) == "unwanted");
  queue.finish(job, fake.run(job), 5);
  CHECK(entry_state(queue, 1) == "ready");
  CHECK_FALSE(queue.next(job));
  CHECK(queue.pending() == 0);
  // Wanted again, the entry not started is queued again; the one made costs nothing.
  want(queue, 20, {desc(1), desc(2)});
  REQUIRE(queue.next(job));
  CHECK(job.key == 2);
  queue.finish(job, fake.run(job), 6);
  CHECK(region_state(queue, 20) == "ready");
  CHECK(queue.counts().compiled_cold == 2);
}

TEST_CASE("pipeline queue: an entry two regions want is made once, and both are ready") {
  PipelineQueue queue(config(4, 0, true));
  FakeCompiler fake;
  want(queue, 10, {desc(1)});
  want(queue, 20, {desc(1)});
  std::vector<PipelineJob> jobs = drain(queue);
  REQUIRE(jobs.size() == 1);
  finish_all(queue, fake, jobs, 1);
  jobs = drain(queue);
  REQUIRE(jobs.size() == 1);
  finish_all(queue, fake, jobs, 2);
  CHECK(region_state(queue, 10) == "ready");
  CHECK(region_state(queue, 20) == "ready");
  CHECK(queue.counts().cache_asks == 1);
  CHECK(queue.counts().compiled_cold == 1);
  // One region released, the other keeps the entry it shares.
  queue.release(10);
  CHECK(region_state(queue, 20) == "ready");
  CHECK(entry_state(queue, 1) == "ready");
}

TEST_CASE("pipeline queue: a failed entry holds its regions back for good and is counted") {
  PipelineQueue queue(config(1, 0, false));
  FakeCompiler fake;
  fake.failing = {1};
  want(queue, 10, {desc(1), desc(2)});
  CHECK_FALSE(queue.wait(10, 0));
  PipelineJob job;
  REQUIRE(queue.next(job));
  CHECK(job.key == 1);
  queue.finish(job, fake.run(job), 1);
  CHECK(region_state(queue, 10) == "failed");
  CHECK(queue.counts().failed == 1);
  CHECK(queue.counts().regions_failed == 1);
  // The region still wants its other entry, which is made, and the region stays held back.
  REQUIRE(queue.next(job));
  CHECK(job.key == 2);
  queue.finish(job, fake.run(job), 2);
  CHECK(region_state(queue, 10) == "failed");
  CHECK_FALSE(queue.wait(10, 3));
  // A region wanted later with the failed entry is held back as soon as it is wanted.
  want(queue, 20, {desc(1)});
  CHECK(region_state(queue, 20) == "failed");
  CHECK(queue.counts().regions_failed == 2);
  // A region already ready, wanted again with the failed entry, is told so and not left ready.
  // The revert: `want` skipping a failed entry as it skips a made one, which leaves 30 ready.
  want(queue, 30, {desc(2)});
  CHECK(region_state(queue, 30) == "ready");
  want(queue, 30, {desc(1)});
  CHECK(region_state(queue, 30) == "failed");
  CHECK(queue.counts().regions_failed == 3);
}

// The revert: `next` taking the first cold candidate that fits instead of the first in order. The
// 0.5 GB entry would then start beside the first 3 GB one (in flight 2) where the case holds 1.
TEST_CASE("pipeline queue: a cold entry that does not fit holds the smaller ones behind it") {
  PipelineQueue queue(config(4, 4 * k_gib, false));
  FakeCompiler fake;
  want(queue, 10, {desc(1, 3 * k_gib), desc(2, 3 * k_gib), desc(3, k_gib / 2)});
  std::vector<PipelineJob> jobs = drain(queue);
  REQUIRE(jobs.size() == 1);
  CHECK(jobs[0].key == 1);
  CHECK(queue.in_flight() == 1);
  CHECK(entry_state(queue, 3) == "queued");
  finish_all(queue, fake, jobs, 1);
  jobs = drain(queue);  // 3 GB and then 0.5 GB fit 4 GB together
  REQUIRE(jobs.size() == 2);
  CHECK(jobs[0].key == 2);
  CHECK(jobs[1].key == 3);
}

TEST_CASE("pipeline queue: a waiting region wanted again waits on what it adds") {
  PipelineQueue queue(config(1, 0, false));
  FakeCompiler fake;
  want(queue, 10, {desc(1)});
  want(queue, 20, {desc(2)});
  want(queue, 30, {desc(3)});
  CHECK_FALSE(queue.wait(30, 0));
  want(queue, 30, {desc(4)});
  // Region 30's two entries go first, in the order they were wanted, then the rest.
  std::vector<PipelineKey> order;
  PipelineJob job;
  while (queue.next(job)) {
    order.push_back(job.key);
    queue.finish(job, fake.run(job), 10);
  }
  const std::vector<PipelineKey> expected = {3, 4, 1, 2};
  CHECK(order == expected);
  CHECK(queue.counts().raised == 2);
  CHECK(queue.counts().regions_late == 1);
}

// R402's second part (pipeline_runner.h): the job's outcome from what its scope saw. The revert
// it is for: a refusal read as a failure, which holds the region back for good where a cold
// compile would have made it.
TEST_CASE("pipeline job outcome: a refusal, a failure, and a creation from the cache") {
  PipelineJobTally refused;
  refused.compile_required = 1;
  const bool is_refusal =
      pipeline_job_outcome(refused, true).outcome == PipelineJobOutcome::compile_required;
  CHECK(is_refusal);
  const bool maker_failed =
      pipeline_job_outcome(PipelineJobTally{}, false).outcome == PipelineJobOutcome::failed;
  CHECK(maker_failed);
  PipelineJobTally broken;
  broken.made = 1;
  broken.failed = 1;
  const bool driver_failed =
      pipeline_job_outcome(broken, true).outcome == PipelineJobOutcome::failed;
  CHECK(driver_failed);
  // A refusal beside a failure: the refusal decides, so the cold path takes the entry next (and
  // fails it there if it fails). This is what holds the order of the first two branches.
  PipelineJobTally both;
  both.compile_required = 1;
  both.failed = 1;
  const bool refusal_first =
      pipeline_job_outcome(both, true).outcome == PipelineJobOutcome::compile_required;
  CHECK(refusal_first);
  PipelineJobTally cached;
  cached.made = 2;
  cached.from_cache = 2;
  CHECK(pipeline_job_outcome(cached, true).from_cache);
  cached.from_cache = 1;  // one of two compiled: not from the cache
  CHECK_FALSE(pipeline_job_outcome(cached, true).from_cache);
  const PipelineJobResult none = pipeline_job_outcome(PipelineJobTally{}, true);
  const bool made_nothing = none.outcome == PipelineJobOutcome::made && !none.from_cache;
  CHECK(made_nothing);
}

namespace {

// A maker that makes nothing and counts its calls: the runner's threads and their order alone.
struct CountingMaker {
  std::atomic<u32> calls{0};
  static bool make(void* context, const PipelineJob& job) {
    (void)job;
    static_cast<CountingMaker*>(context)->calls.fetch_add(1);
    return true;
  }
};

}  // namespace

// The runner's threads make every entry a region wants, and a drain ends with the region ready.
// Nothing here depends on which thread took which job: the case reads totals after the drain.
TEST_CASE("pipeline runner: its threads make every entry a region wants, and a drain ends") {
  CountingMaker maker;
  std::vector<PipelineQueueEntryDesc> list;
  for (PipelineKey key = 1; key <= 5; ++key)
    list.push_back(desc(key));
  PipelineQueueCounts counts;
  {
    PipelineRunner runner(config(3, 0, true), PipelineMaker{&maker, &CountingMaker::make});
    runner.want(10, list.data(), static_cast<u32>(list.size()));
    runner.drain();
    CHECK(runner.pending() == 0);
    CHECK(runner.region_state(10) == PipelineRegionState::ready);
    counts = runner.counts();
  }
  // No creation was made, so no ask was refused: every entry is one ask, made.
  CHECK(maker.calls.load() == 5);
  CHECK(counts.cache_asks == 5);
  CHECK(counts.from_cache == 5);
  CHECK(counts.compiled_cold == 0);
}
namespace {

// A maker that holds its first job until the case lets it go: a compile in flight.
struct HeldMaker {
  std::atomic<bool> started{false};
  std::atomic<bool> go{false};
  static bool make(void* context, const PipelineJob& job) {
    (void)job;
    auto* self = static_cast<HeldMaker*>(context);
    self->started.store(true);
    while (!self->go.load())
      std::this_thread::yield();
    return true;
  }
};

}  // namespace

// ADR-0087 decision 4: lowest priority, raised for an entry a region waits on. A region that
// starts to wait on the entry of a job in flight raises that job's thread (an attempt: Linux
// refuses an unprivileged thread a niceness below its own, so the case counts attempts). The
// revert: `PipelineRunner::wait` without its loop over the threads, which leaves 0 raises.
TEST_CASE("pipeline runner: a wait on an entry in flight raises its thread") {
  HeldMaker maker;
  const PipelineQueueEntryDesc entry = desc(1);
  {
    PipelineRunner runner(config(1, 0, false), PipelineMaker{&maker, &HeldMaker::make});
    runner.want(10, &entry, 1);
    while (!maker.started.load())
      std::this_thread::yield();
    CHECK(runner.priority_raises() == 0);
    CHECK_FALSE(runner.wait(10));
    CHECK(runner.priority_raises() == 1);
    CHECK_FALSE(runner.wait(10));  // a second look raises nothing more
    CHECK(runner.priority_raises() == 1);
    maker.go.store(true);
    runner.drain();
    CHECK(runner.region_state(10) == PipelineRegionState::ready);
  }
}

#pragma once

// **The pipeline queue's runner** (roadmap R402, its second part; ADR-0087 decisions 4 and 10;
// gfx.md, "The pipeline queue"): `PipelineQueue`'s rules on threads of their own.
//
// The runner owns a queue and `max_jobs` threads at the operating system's lowest priority
// (`platform::ThreadPriority::Low`), each named `pipeq-<i>`. A thread takes the next job the
// queue's rules allow, opens a `PipelineJobScope` (pipeline_batch.h) — cache-only for a
// `cache_only` job — and calls the owner's maker, which makes the entry the job names through
// gfx's ordinary create calls; the scope's tally becomes the job's outcome. So every creation the
// runner makes is counted as the queue's (`PipelineCreation::queued`) and never as made after the
// first frame, and none is made on the caller's thread: the frame's thread only asks (`want`,
// `wait`, `release`, `region_state`), which takes one lock for a few list walks.
//
// **Why threads of its own, not the engine's job system**: a cold compile holds its thread for as
// long as the driver takes (97.6 s for the water's resolve on wind-street, R377's flights), and
// the efficiency pool's workers carry streaming, decompression and audio, which must not wait a
// minute behind one. **Why the lowest priority**: the compile must not take a processor the
// frame's threads want; a region that waits is served first by the queue's order, not by priority.
//
// **Stopping**: the destructor lets the jobs in flight end (a driver's call cannot be cut short),
// starts no other, and joins the threads; a host that is closing during a cold compile waits for
// it. `drain` blocks until nothing is pending, for the cases and for a host's loading screen
// (decision 7's warm run to its end), never for the frame's thread.

#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/gfx/pipeline_batch.h>
#include <domain/gfx/pipeline_queue.h>

#include <condition_variable>
#include <mutex>
#include <thread>

namespace engine::gfx {

// What the runner calls to make one entry: the owner's, who knows how to describe the pipeline a
// key names (R402's third part: the renderer). Called on a runner thread with a
// `PipelineJobScope` open; makes the entry through the create calls and keeps what it made.
// Returns false for a failure the maker found itself (a key it cannot describe); a failure or a
// refusal of the driver's is read from the scope's tally and needs no answer here.
struct PipelineMaker {
  void* context = nullptr;
  bool (*make)(void* context, const PipelineJob& job) = nullptr;
};

// The job's outcome from what its scope saw: a refusal of a cache-only ask is `compile_required`;
// a failure, or the maker's false, is `failed`; otherwise `made`, from the cache when every
// creation the job made came from it (a job that made none is `made`, not from the cache).
PipelineJobResult pipeline_job_outcome(const PipelineJobTally& tally, bool maker_ok) noexcept;

class PipelineRunner {
 public:
  PipelineRunner(const PipelineQueueConfig& config, const PipelineMaker& maker);
  ~PipelineRunner();
  ENGINE_NON_COPYABLE(PipelineRunner);

  // `PipelineQueue`'s calls under the runner's lock, with the runner's clock (microseconds of
  // `time::monotonic_ns`); each wakes the threads.
  void made(const PipelineQueueEntryDesc& desc);
  void want(PipelineRegionId region, const PipelineQueueEntryDesc* entries, u32 count);
  bool wait(PipelineRegionId region);
  void release(PipelineRegionId region);
  PipelineRegionState region_state(PipelineRegionId region) const;
  PipelineQueueCounts counts() const;
  u32 pending() const;

  // Blocks the calling thread until no entry is pending. Never the frame's thread.
  void drain();

 private:
  static void run(PipelineRunner* self, u32 index);

  mutable std::mutex mutex_;
  std::condition_variable work_;  // a job may start, or the runner stops
  std::condition_variable idle_;  // a job ended
  PipelineQueue queue_;
  PipelineMaker maker_;
  Vector<std::thread> threads_;
  bool stop_ = false;
};

}  // namespace engine::gfx

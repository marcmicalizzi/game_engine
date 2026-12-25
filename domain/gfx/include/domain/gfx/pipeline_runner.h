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
// minute behind one. **Why the lowest priority, raised for a wait** (decision 4): the compile must
// not take a processor the frame's threads want, until a region waits on it. A waited entry goes
// first by the queue's order; its job starts at normal priority, and a job already in flight when
// a region starts to wait on its entry has its thread raised to normal through a hold
// (`platform::hold_current_thread`). Windows raises it; Linux refuses an unprivileged thread a
// niceness below the one it had, so there the raise is attempted, refused, and only the order is
// raised (`priority_raises` counts attempts, not successes). **Why not pinned** (plan 11's pools
// are): a lowest-priority thread already yields every core the frame's pinned workers want, and a
// pin to the efficiency cores would hold a waited compile on the slowest ones.
//
// **Stopping**: the destructor lets the jobs in flight end (a driver's call cannot be cut short),
// starts no other, and joins the threads; a host that is closing during a cold compile waits for
// it. **The runner is destroyed before the device** its maker creates on: `Device::destroy` waits
// for the GPU, not for another thread's `vkCreate*Pipelines`. A device lost mid-run fails every
// later job, and the entries and regions it holds stay failed with no reset but `made()`; part 3
// owns what a host does then. `drain` blocks until nothing is pending, for the cases and for a
// host's loading screen (decision 7's warm run to its end), never for the frame's thread.
// `want`, `made` and `release` allocate (copies of names, list growth): the renderer (R402) calls
// `want` and `release` on the frame's thread between frames, once a set, never every frame.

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
  void want(PipelineRegionId region, const PipelineQueueEntryDesc* entries, u32 count,
            PipelineWantKind kind = PipelineWantKind::streaming);
  bool wait(PipelineRegionId region);
  void release(PipelineRegionId region);
  PipelineRegionState region_state(PipelineRegionId region) const;
  PipelineRegionProgress region_progress(PipelineRegionId region) const;
  // Streaming's counts by default, as before R405; a settings change's are asked for by kind.
  PipelineQueueCounts counts(PipelineWantKind kind = PipelineWantKind::streaming) const;
  // The entries wanted and not made or failed yet. A job in flight counts until its maker has
  // returned and the outcome is recorded, also when its region was released meanwhile; a release
  // uncounts only an entry not started, which then never is. So with 0, on the one thread that
  // asks, no maker is running and none will before that thread's next `want` (R527: what a shader
  // reload goes by).
  u32 pending() const;
  // Jobs run at normal priority because a region waited on their entry: started so, or raised in
  // flight. Attempts: Linux refuses most of them (above).
  u32 priority_raises() const;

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
  // Per thread, under `mutex_`: its hold (0 until it has started), the key of its job, whether it
  // has one, and whether that job runs raised.
  Vector<u64> holds_;
  Vector<PipelineKey> running_;
  Vector<u8> busy_;
  Vector<u8> boosted_;
  u32 priority_raises_ = 0;
  bool stop_ = false;
};

}  // namespace engine::gfx

// The pipeline queue's runner (pipeline_runner.h; roadmap R402; ADR-0087 decisions 4 and 10;
// gfx.md, "The pipeline queue").

#include <core/platform/thread.h>
#include <core/time/time.h>
#include <domain/gfx/pipeline_batch.h>
#include <domain/gfx/pipeline_runner.h>

#include <string>

namespace engine::gfx {

namespace {

u64 now_us() noexcept {
  const i64 ns = time::monotonic_ns();
  return ns > 0 ? static_cast<u64>(ns / 1000) : 0u;
}

}  // namespace

PipelineJobResult pipeline_job_outcome(const PipelineJobTally& tally, bool maker_ok) noexcept {
  PipelineJobResult result;
  if (tally.compile_required > 0) {
    result.outcome = PipelineJobOutcome::compile_required;
  } else if (!maker_ok || tally.failed > 0) {
    result.outcome = PipelineJobOutcome::failed;
  } else {
    result.outcome = PipelineJobOutcome::made;
    result.from_cache = tally.made > 0 && tally.from_cache == tally.made;
  }
  return result;
}

PipelineRunner::PipelineRunner(const PipelineQueueConfig& config, const PipelineMaker& maker)
    : queue_(config), maker_(maker) {
  const u32 count = config.max_jobs == 0 ? 1u : config.max_jobs;
  threads_.reserve(count);
  for (u32 i = 0; i < count; ++i) {
    holds_.push_back(0);
    running_.push_back(0);
    busy_.push_back(0);
    boosted_.push_back(0);
  }
  for (u32 i = 0; i < count; ++i)
    threads_.emplace_back(&PipelineRunner::run, this, i);
}

PipelineRunner::~PipelineRunner() {
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    stop_ = true;
  }
  work_.notify_all();
  for (std::thread& thread : threads_)
    thread.join();
}

void PipelineRunner::run(PipelineRunner* self, u32 index) {
  (void)platform::set_current_thread_priority(platform::ThreadPriority::Low);
  const std::string name = "pipeq-" + std::to_string(index);
  (void)platform::set_current_thread_name(name.c_str());
  const u64 hold = platform::hold_current_thread();
  std::unique_lock<std::mutex> lock(self->mutex_);
  self->holds_[index] = hold;
  for (;;) {
    PipelineJob job;
    bool taken = false;
    while (!self->stop_ && !(taken = self->queue_.next(job)))
      self->work_.wait(lock);
    if (!taken) break;  // stopping: a job in flight on another thread ends on its own
    self->running_[index] = job.key;
    self->busy_[index] = 1;
    self->boosted_[index] = job.raised ? 1 : 0;
    if (job.raised) ++self->priority_raises_;
    // The thread sets its own priority *before* it unlocks. `wait` raises a busy thread under
    // the same lock, so in this order a raise either sees `boosted_` already set (and this set is
    // the raise) or comes after it; set after the unlock, a `wait` landing between the two would
    // raise the thread and this line would lower it again, losing the raise.
    (void)platform::set_current_thread_priority(job.raised ? platform::ThreadPriority::Normal
                                                           : platform::ThreadPriority::Low);
    lock.unlock();
    PipelineJobResult result;
    {
      const PipelineJobScope scope(job.kind == PipelineJobKind::cache_only);
      const bool ok = self->maker_.make != nullptr && self->maker_.make(self->maker_.context, job);
      result = pipeline_job_outcome(scope.tally(), ok);
    }
    const u64 now = now_us();
    lock.lock();
    self->busy_[index] = 0;
    self->queue_.finish(job, result, now);
    // A finish may let a cold compile start on another thread, and may end a drain.
    self->work_.notify_all();
    self->idle_.notify_all();
  }
  self->holds_[index] = 0;
  lock.unlock();
  platform::release_held_thread(hold);
}

void PipelineRunner::made(const PipelineQueueEntryDesc& desc) {
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    queue_.made(desc, now_us());
  }
  idle_.notify_all();
}

void PipelineRunner::want(PipelineRegionId region, const PipelineQueueEntryDesc* entries, u32 count,
                          PipelineWantKind kind) {
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    queue_.want(region, entries, count, kind);
  }
  work_.notify_all();
}

bool PipelineRunner::wait(PipelineRegionId region) {
  bool ready = false;
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    ready = queue_.wait(region, now_us());
    // A job in flight whose entry a region now waits on runs on at normal priority.
    for (u32 i = 0; i < threads_.size(); ++i) {
      const bool raise =
          busy_[i] != 0 && boosted_[i] == 0 && holds_[i] != 0 && queue_.raised(running_[i]);
      if (!raise) continue;
      boosted_[i] = 1;
      ++priority_raises_;
      (void)platform::set_held_thread_priority(holds_[i], platform::ThreadPriority::Normal);
    }
  }
  work_.notify_all();  // the order may have changed: a raised entry goes first
  return ready;
}

void PipelineRunner::release(PipelineRegionId region) {
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    queue_.release(region);
  }
  idle_.notify_all();  // what was pending may be pending no more
}

PipelineRegionState PipelineRunner::region_state(PipelineRegionId region) const {
  const std::lock_guard<std::mutex> lock(mutex_);
  return queue_.region_state(region);
}

PipelineQueueCounts PipelineRunner::counts(PipelineWantKind kind) const {
  const std::lock_guard<std::mutex> lock(mutex_);
  return queue_.counts(kind);
}

PipelineRegionProgress PipelineRunner::region_progress(PipelineRegionId region) const {
  const std::lock_guard<std::mutex> lock(mutex_);
  return queue_.region_progress(region);
}

u32 PipelineRunner::priority_raises() const {
  const std::lock_guard<std::mutex> lock(mutex_);
  return priority_raises_;
}

u32 PipelineRunner::pending() const {
  const std::lock_guard<std::mutex> lock(mutex_);
  return queue_.pending();
}

void PipelineRunner::drain() {
  std::unique_lock<std::mutex> lock(mutex_);
  while (queue_.pending() != 0)
    idle_.wait(lock);
}

}  // namespace engine::gfx

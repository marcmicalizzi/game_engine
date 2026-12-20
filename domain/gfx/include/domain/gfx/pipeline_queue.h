#pragma once

// **The pipeline queue's rules, with no device** (roadmap R402, its first part; ADR-0087 decisions
// 4, 5, 6 and 10; docs/experiments/pipelines-before-the-first-frame.md, section 8; gfx.md, "The
// pipeline queue").
//
// A streamed world's regions need pipelines that the start's list did not make. ADR-0087 decides
// that none is ever made on the frame's thread and no frame waits for one: a queue makes them on
// background threads, a region is shown when its content and its pipelines are both ready, and
// until then its coarser level stays. This header is that queue's bookkeeping and its choice of
// what to start next, and nothing else: it makes no pipeline, opens no device, starts no thread
// and reads no clock. Whoever runs it (R402's second part: `PipelineRunner`, threads of its own
// and the device's creations) asks it for the next job, does the job, and reports the outcome;
// the cases drive it with a fake compiler and their own ticks, so every rule is held by a count.
//
// **The rules.**
//   - **Ahead of need** (decision 5): the streamer asks for a region's entries when it schedules
//     the region (`want`), long before the region is drawn. An entry wanted by several regions is
//     one entry and is made once.
//   - **Raised on wait** (decision 4): when a region's content is ready and it is still waiting
//     for an entry (`wait`), that entry goes ahead of every entry no region waits on, in the order
//     the regions began to wait; among entries no region waits on, the order they were first
//     wanted.
//   - **The driver's word first** (decision 10): where the device can ask for a pipeline only if
//     no compile is needed (`PipelineQueueConfig::cache_control`), every entry's first job is such
//     an ask (`PipelineJobKind::cache_only`). It costs a cache lookup, so it is not bounded by the
//     memory allowance, and it tells a creation from the cache and a cold compile apart by the
//     driver's own answer. Without it, every creation may be a cold compile and is bounded as one.
//   - **One cold compile at a time unless the allowance holds more** (decision 4): a cold compile
//     starts when none is in flight, or when the estimated peaks of those in flight and its own fit
//     `cold_allowance_bytes`. One always may, so an entry whose estimate alone is over the
//     allowance is still made, alone, and counted (`cold_over_allowance`). Cold compiles start in
//     the queue's order: one that does not fit holds those behind it, so a large entry is never
//     starved by small ones.
//   - **A region is ready when every entry it wanted is** (decision 6); a failed entry keeps its
//     regions from ever being ready, which is what keeps them drawn by their coarser level, and is
//     counted.
//   - **Release** (`release`): a region unloaded or cancelled gives its entries up. An entry no
//     region wants any more is not started; one in flight finishes and stays made. Destroying a
//     made pipeline is the release rule's, R404, after its measurement: this queue never does.
//   - **A settings change is a region of its own kind** (R405; decision 9): the list a change of
//     settings, a shader reload or a developer's change asks for is wanted as a region of kind
//     `PipelineWantKind::settings` in the same queue, so it shares the one cold compile and the
//     memory allowance with streaming, and is counted apart from it (`counts(kind)`): a region's
//     counts are its kind's, and a job's are the kind of the regions that wanted its entry when it
//     started, `settings` only when every one of them was a settings region (an entry streaming
//     wants too would have been made for streaming anyway). `counts()` is streaming's.
//
// **Not synchronized.** One owner calls it, or every call is made under one lock (the runner's).
// Times are the caller's, in microseconds, and are only stored and subtracted.

#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/containers/hash_map.h>
#include <core/containers/vector.h>

#include <string>
#include <string_view>

namespace engine::gfx {

// One pipeline, named by a key its owner forms (its modules, entry points and specialization;
// R402's second part forms it from the shader library's hash), and a region by an id its owner
// forms (the streamer's).
using PipelineKey = u64;
using PipelineRegionId = u64;

struct PipelineQueueConfig {
  // Jobs in flight at once, of both kinds: the runner's threads. 0 is taken as 1.
  u32 max_jobs = 1;
  // What the cold compiles in flight may hold together, by their estimates. 0: one at a time,
  // and no estimate to be over (`cold_over_allowance` counts only against a non-zero allowance).
  u64 cold_allowance_bytes = 0;
  // The device can ask for a pipeline only if it needs no compile
  // (`VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED`, core in Vulkan 1.3 behind
  // `pipelineCreationCacheControl`).
  bool cache_control = false;
};

// One entry a region needs, as the caller describes it.
struct PipelineQueueEntryDesc {
  PipelineKey key = 0;
  u64 spirv_bytes = 0;      // of its modules, for the reports
  u64 cold_peak_bytes = 0;  // the caller's estimate of a cold compile's peak memory
  std::string_view shader;  // names for the reports (`PipelineCreation`'s)
  std::string_view entry;
};

enum class PipelineEntryState : u8 {
  unwanted,  // known, and no region wants it now; never started since it last was
  queued,    // wanted, its first job not started
  asking,    // a cache-only ask in flight
  cold,      // the driver said a compile is needed; waiting for the cold rule
  creating,  // a creation in flight (a cold compile, or any creation without cache control)
  ready,
  failed,
};

enum class PipelineJobKind : u8 {
  cache_only,  // make it only if no compile is needed
  create,      // make it, compiling if need be
};

struct PipelineJob {
  u32 entry = 0;  // the queue's index of the entry, handed back to `finish`
  PipelineKey key = 0;
  PipelineJobKind kind = PipelineJobKind::create;
  bool raised = false;  // a waiting region wanted the entry when the job started
};

enum class PipelineJobOutcome : u8 {
  made,
  compile_required,  // a cache-only ask the driver refused: the entry needs a cold compile
  failed,
};

struct PipelineJobResult {
  PipelineJobOutcome outcome = PipelineJobOutcome::made;
  // For a creation made without cache control: the driver's feedback said it came from the
  // application's cache (`PipelineCreation::from_cache`). A cache-only ask that made it came from
  // the cache by definition, and a creation after `compile_required` is a cold compile by the
  // driver's earlier word, so both ignore this.
  bool from_cache = false;
};

enum class PipelineRegionState : u8 {
  unknown,    // never wanted, or released
  scheduled,  // wanted; its content not reported ready, and some entry not made
  waiting,    // its content ready (`wait`) and some entry not made: drawn by its coarser level
  ready,      // every entry it wanted is made
  failed,     // an entry it wanted failed: never ready
};

struct PipelineQueueCounts {
  u64 cache_asks = 0;           // cache-only jobs started
  u64 from_cache = 0;           // entries made without a compile, by the driver's word
  u64 compile_required = 0;     // cache-only asks the driver refused
  u64 compiled_cold = 0;        // entries made by a cold compile
  u64 failed = 0;               // entries failed
  u64 raised = 0;               // times an entry went from no waiting region to one
  u64 cold_over_allowance = 0;  // cold compiles started alone with an estimate over the allowance
  u32 cold_in_flight_peak = 0;  // the most cold compiles in flight at once
  u64 regions_wanted = 0;       // regions first wanted
  u64 regions_late = 0;         // regions whose content was ready before their pipelines
  u64 regions_failed = 0;       // regions held back for good by a failed entry
  u64 longest_wait_us = 0;      // the longest a late region waited, in the caller's time
};

// Why a region's entries are wanted (R405): a streamed region's arrival, or a settings change's
// new list. The two share the queue's order and its cold rule and keep their counts apart.
enum class PipelineWantKind : u8 {
  streaming,
  settings,
};
inline constexpr u32 k_pipeline_want_kinds = 2;

// How far a region's entries are (R405: a settings change's progress, which a host may show).
struct PipelineRegionProgress {
  u32 entries = 0;  // entries the region wants
  u32 made = 0;     // of those, made
  u32 failed = 0;   // of those, failed
};

class PipelineQueue {
 public:
  explicit PipelineQueue(const PipelineQueueConfig& config) noexcept;
  ENGINE_NON_COPYABLE(PipelineQueue);

  // An entry made outside the queue (the start's list, made by the load's batch): ready, with no
  // job, so a region that needs only such entries is ready at once. An entry in flight is left
  // to its job. A region this completes is settled at `now_us`, as by `finish`.
  void made(const PipelineQueueEntryDesc& desc, u64 now_us = 0);

  // The streamer scheduled `region` and it needs `entries` (decision 5); a region wanted again
  // adds what it did not name before. An entry already ready costs nothing. `kind` is read when
  // the region is first wanted and kept: a region wanted again keeps the kind it was first given.
  void want(PipelineRegionId region, const PipelineQueueEntryDesc* entries, u32 count,
            PipelineWantKind kind = PipelineWantKind::streaming);

  // The region's content is ready at `now_us`. True when every entry it wanted is made: it may be
  // shown, and was not late. False otherwise: it is counted late once, waits from `now_us`, and
  // its entries not made are raised (decision 4). A second call while it waits changes nothing.
  // False for a region never wanted.
  bool wait(PipelineRegionId region, u64 now_us);

  // The region left the live set: its entries are given up, and an entry no region wants any more
  // and not started is not started. Unknown regions are ignored.
  void release(PipelineRegionId region);

  // The next job to start, if the rules allow one now; the entry is then in flight until
  // `finish`. False when nothing may start: every entry is in flight or done, `max_jobs` are in
  // flight, or the next cold compile does not fit beside those in flight.
  bool next(PipelineJob& out);

  // A job's outcome at `now_us`. A region all of whose entries are now made becomes ready, and a
  // late one's wait is measured.
  void finish(const PipelineJob& job, const PipelineJobResult& result, u64 now_us);

  PipelineRegionState region_state(PipelineRegionId region) const noexcept;
  // The entry's state; `unwanted` for a key the queue does not know.
  PipelineEntryState entry_state(PipelineKey key) const noexcept;
  // Whether a waiting region wants the entry (its job, in flight or not, goes first; the runner
  // raises the thread of one in flight).
  bool raised(PipelineKey key) const noexcept;
  u32 in_flight() const noexcept { return in_flight_; }
  u32 cold_in_flight() const noexcept { return cold_in_flight_; }
  // Entries wanted and not yet made or failed, in flight included.
  u32 pending() const noexcept;
  // The region's entries, made and failed; all zero for a region the queue does not know.
  PipelineRegionProgress region_progress(PipelineRegionId region) const noexcept;
  // Streaming's counts, which every caller before R405 read; `counts(kind)` either kind's.
  const PipelineQueueCounts& counts() const noexcept { return counts(PipelineWantKind::streaming); }
  const PipelineQueueCounts& counts(PipelineWantKind kind) const noexcept {
    return counts_[static_cast<u32>(kind)];
  }

 private:
  struct Entry {
    PipelineKey key = 0;
    u64 spirv_bytes = 0;
    u64 cold_peak_bytes = 0;
    std::string shader;
    std::string entry;
    PipelineEntryState state = PipelineEntryState::unwanted;
    u32 users = 0;           // regions that want it
    u32 settings_users = 0;  // of those, settings regions (R405)
    u32 waiters = 0;         // of those, regions waiting for it
    u64 order = 0;           // when it was last wanted from `unwanted`
    u64 raised_order = 0;    // the earliest wait among its waiting regions, while `waiters` > 0
    bool cold_job = false;   // its job in flight counts against the cold rule
    // The kind its job in flight is counted under, fixed when the job starts (R405).
    PipelineWantKind counted = PipelineWantKind::streaming;
  };
  struct Region {
    PipelineRegionId id = 0;
    PipelineWantKind kind = PipelineWantKind::streaming;
    Vector<u32> entries;  // indices into `entries_`, each once
    Vector<u8> raised;    // per entry: 1 while this region counts among its `waiters`
    PipelineRegionState state = PipelineRegionState::scheduled;
    u64 wait_start_us = 0;
    u64 wait_order = 0;  // its place among waits, for the raised entries' order
  };

  u32 find_or_add(const PipelineQueueEntryDesc& desc);
  u32 region_index(PipelineRegionId region) const noexcept;  // `k_none` when unknown
  bool may_start_cold(const Entry& entry) const noexcept;
  // Whether `a` goes before `b` (both startable): raised first, by `raised_order`, then `order`.
  bool before(const Entry& a, const Entry& b) const noexcept;
  // Makes `region` wait on its entry at `slot` (one not made): the entry is raised if it was not.
  void raise(Region& region, u32 slot);
  // Takes `region` off every entry it raised.
  void lower(Region& region);
  // A region all of whose entries are made becomes ready (a late one's wait measured at
  // `now_us`); one with a failed entry becomes failed. Ready and failed regions stay as they are.
  void settle(Region& region, u64 now_us);
  void settle_regions(u64 now_us);
  // The kind a job for `entry` is counted under if it starts now (R405).
  static PipelineWantKind job_kind(const Entry& entry) noexcept;
  PipelineQueueCounts& counts_of(PipelineWantKind kind) noexcept {
    return counts_[static_cast<u32>(kind)];
  }

  static constexpr u32 k_none = 0xffffffffu;

  PipelineQueueConfig config_;
  Vector<Entry> entries_;
  HashMap<u64, u32> index_;  // key -> index into `entries_`
  Vector<Region> regions_;
  u64 next_order_ = 1;
  u64 next_wait_order_ = 1;
  u32 in_flight_ = 0;
  u32 cold_in_flight_ = 0;
  u64 cold_bytes_in_flight_ = 0;
  PipelineQueueCounts counts_[k_pipeline_want_kinds];  // by `PipelineWantKind`
};

const char* pipeline_entry_state_name(PipelineEntryState state) noexcept;
const char* pipeline_region_state_name(PipelineRegionState state) noexcept;

}  // namespace engine::gfx

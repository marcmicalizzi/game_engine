// The pipeline queue's rules, with no device (pipeline_queue.h; roadmap R402; ADR-0087 decisions
// 4, 5, 6 and 10; gfx.md, "The pipeline queue").

#include <core/base/assert.h>
#include <domain/gfx/pipeline_queue.h>

namespace engine::gfx {

PipelineQueue::PipelineQueue(const PipelineQueueConfig& config) noexcept : config_(config) {
  if (config_.max_jobs == 0) config_.max_jobs = 1;
}

u32 PipelineQueue::find_or_add(const PipelineQueueEntryDesc& desc) {
  if (const u32* at = index_.find_value(desc.key); at != nullptr) return *at;
  const u32 index = entries_.size();
  Entry& entry = entries_.emplace_back();
  entry.key = desc.key;
  entry.spirv_bytes = desc.spirv_bytes;
  entry.cold_peak_bytes = desc.cold_peak_bytes;
  entry.shader = std::string(desc.shader);
  entry.entry = std::string(desc.entry);
  index_.insert(desc.key, index);
  return index;
}

u32 PipelineQueue::region_index(PipelineRegionId region) const noexcept {
  for (u32 i = 0; i < regions_.size(); ++i)
    if (regions_[i].id == region) return i;
  return k_none;
}

bool PipelineQueue::may_start_cold(const Entry& entry) const noexcept {
  // One cold compile always may; a second only where the estimates of all of them fit.
  if (cold_in_flight_ == 0) return true;
  return cold_bytes_in_flight_ + entry.cold_peak_bytes <= config_.cold_allowance_bytes;
}

bool PipelineQueue::before(const Entry& a, const Entry& b) const noexcept {
  const bool a_raised = a.waiters > 0;
  const bool b_raised = b.waiters > 0;
  if (a_raised != b_raised) return a_raised;
  if (a_raised && a.raised_order != b.raised_order) return a.raised_order < b.raised_order;
  return a.order < b.order;
}

void PipelineQueue::raise(Region& region, u32 slot) {
  if (region.raised[slot] != 0) return;
  Entry& entry = entries_[region.entries[slot]];
  region.raised[slot] = 1;
  if (entry.waiters == 0) {
    entry.raised_order = region.wait_order;
    ++counts_of(region.kind).raised;  // the waiting region's kind
  }
  ++entry.waiters;
}

void PipelineQueue::lower(Region& region) {
  for (u32 slot = 0; slot < region.entries.size(); ++slot) {
    if (region.raised[slot] == 0) continue;
    region.raised[slot] = 0;
    Entry& entry = entries_[region.entries[slot]];
    ENGINE_ASSERT(entry.waiters > 0, "a raised entry counts its waiting region");
    --entry.waiters;
    if (entry.waiters == 0) entry.raised_order = 0;
  }
}

void PipelineQueue::settle(Region& region, u64 now_us) {
  if (region.state == PipelineRegionState::ready || region.state == PipelineRegionState::failed)
    return;
  bool all_made = true;
  bool any_failed = false;
  for (const u32 index : region.entries) {
    const PipelineEntryState state = entries_[index].state;
    if (state == PipelineEntryState::failed)
      any_failed = true;
    else if (state != PipelineEntryState::ready)
      all_made = false;
  }
  PipelineQueueCounts& counts = counts_of(region.kind);
  if (any_failed) {
    lower(region);
    region.state = PipelineRegionState::failed;
    ++counts.regions_failed;
    return;
  }
  if (!all_made) return;
  if (region.state == PipelineRegionState::waiting) {
    const u64 waited = now_us >= region.wait_start_us ? now_us - region.wait_start_us : 0;
    if (waited > counts.longest_wait_us) counts.longest_wait_us = waited;
  }
  lower(region);
  region.state = PipelineRegionState::ready;
}

void PipelineQueue::settle_regions(u64 now_us) {
  for (Region& region : regions_)
    settle(region, now_us);
}

void PipelineQueue::made(const PipelineQueueEntryDesc& desc, u64 now_us) {
  Entry& entry = entries_[find_or_add(desc)];
  switch (entry.state) {
    case PipelineEntryState::unwanted:
    case PipelineEntryState::queued:
    case PipelineEntryState::cold:
    case PipelineEntryState::failed: entry.state = PipelineEntryState::ready; break;
    case PipelineEntryState::asking:
    case PipelineEntryState::creating:
    case PipelineEntryState::ready: return;  // in flight: its job settles it; made: nothing to do
  }
  settle_regions(now_us);
}

void PipelineQueue::want(PipelineRegionId region, const PipelineQueueEntryDesc* entries,
                         u32 count, PipelineWantKind kind) {
  u32 r = region_index(region);
  if (r == k_none) {
    r = regions_.size();
    Region& added = regions_.emplace_back();
    added.id = region;
    added.kind = kind;
    ++counts_of(kind).regions_wanted;
  }
  for (u32 k = 0; k < count; ++k) {
    const u32 index = find_or_add(entries[k]);
    Region& target = regions_[r];
    bool listed = false;
    for (const u32 have : target.entries)
      listed = listed || have == index;
    if (listed) continue;
    target.entries.push_back(index);
    target.raised.push_back(0);
    Entry& entry = entries_[index];
    ++entry.users;
    if (target.kind == PipelineWantKind::settings) ++entry.settings_users;
    if (entry.state == PipelineEntryState::unwanted) {
      entry.state = PipelineEntryState::queued;
      entry.order = next_order_++;
    }
    if (entry.state == PipelineEntryState::ready) continue;
    // A new entry not made, or one that failed: a ready region is no longer ready (whoever shows
    // it decides what that means for a region already shown; `settle` below makes it failed for a
    // failed entry), and a waiting one waits on a new entry too.
    const bool failed = entry.state == PipelineEntryState::failed;
    if (target.state == PipelineRegionState::ready)
      target.state = PipelineRegionState::scheduled;
    else if (target.state == PipelineRegionState::waiting && !failed)
      raise(target, target.entries.size() - 1);
  }
  // Only a scheduled region can become ready here (adding entries never completes a wait), so the
  // time is not read.
  settle(regions_[r], 0);
}

bool PipelineQueue::wait(PipelineRegionId region, u64 now_us) {
  const u32 r = region_index(region);
  if (r == k_none) return false;
  Region& target = regions_[r];
  switch (target.state) {
    case PipelineRegionState::ready: return true;
    case PipelineRegionState::unknown:
    case PipelineRegionState::waiting:
    case PipelineRegionState::failed: return false;
    case PipelineRegionState::scheduled: break;
  }
  // `settle` keeps a scheduled region whose entries are all made ready, so it has one not made.
  target.state = PipelineRegionState::waiting;
  target.wait_start_us = now_us;
  target.wait_order = next_wait_order_++;
  ++counts_of(target.kind).regions_late;
  for (u32 slot = 0; slot < target.entries.size(); ++slot) {
    const PipelineEntryState state = entries_[target.entries[slot]].state;
    if (state != PipelineEntryState::ready && state != PipelineEntryState::failed)
      raise(target, slot);
  }
  return false;
}

void PipelineQueue::release(PipelineRegionId region) {
  const u32 r = region_index(region);
  if (r == k_none) return;
  Region& gone = regions_[r];
  lower(gone);
  for (const u32 index : gone.entries) {
    Entry& entry = entries_[index];
    ENGINE_ASSERT(entry.users > 0, "an entry counts the regions that want it");
    --entry.users;
    if (gone.kind == PipelineWantKind::settings) {
      ENGINE_ASSERT(entry.settings_users > 0, "an entry counts the settings regions that want it");
      --entry.settings_users;
    }
    const bool not_started =
        entry.state == PipelineEntryState::queued || entry.state == PipelineEntryState::cold;
    if (entry.users == 0 && not_started) entry.state = PipelineEntryState::unwanted;
  }
  regions_.erase_unordered_at(r);
}

bool PipelineQueue::next(PipelineJob& out) {
  if (in_flight_ >= config_.max_jobs) return false;
  // The first entry in the queue's order of each kind of job. A cache-only ask is never held by
  // the cold rule; a cold candidate that does not fit holds every cold candidate behind it.
  u32 ask = k_none;
  u32 cold = k_none;
  for (u32 i = 0; i < entries_.size(); ++i) {
    const Entry& entry = entries_[i];
    const bool queued = entry.state == PipelineEntryState::queued;
    if (queued && config_.cache_control) {
      if (ask == k_none || before(entry, entries_[ask])) ask = i;
    } else if (queued || entry.state == PipelineEntryState::cold) {
      if (cold == k_none || before(entry, entries_[cold])) cold = i;
    }
  }
  const bool cold_fits = cold != k_none && may_start_cold(entries_[cold]);
  u32 pick = k_none;
  if (ask != k_none && cold_fits)
    pick = before(entries_[cold], entries_[ask]) ? cold : ask;
  else if (ask != k_none)
    pick = ask;
  else if (cold_fits)
    pick = cold;
  if (pick == k_none) return false;

  Entry& entry = entries_[pick];
  out.entry = pick;
  out.key = entry.key;
  out.raised = entry.waiters > 0;
  entry.counted = job_kind(entry);
  PipelineQueueCounts& counts = counts_of(entry.counted);
  if (pick == ask) {
    out.kind = PipelineJobKind::cache_only;
    entry.state = PipelineEntryState::asking;
    entry.cold_job = false;
    ++counts.cache_asks;
  } else {
    out.kind = PipelineJobKind::create;
    // An allowance of 0 is "one at a time, no estimate": nothing is over it.
    const bool over =
        config_.cold_allowance_bytes > 0 && entry.cold_peak_bytes > config_.cold_allowance_bytes;
    if (cold_in_flight_ == 0 && over) ++counts.cold_over_allowance;
    entry.state = PipelineEntryState::creating;
    entry.cold_job = true;
    ++cold_in_flight_;
    cold_bytes_in_flight_ += entry.cold_peak_bytes;
    // The cold compiles in flight of both kinds, since they share the allowance (R405).
    if (cold_in_flight_ > counts.cold_in_flight_peak) counts.cold_in_flight_peak = cold_in_flight_;
  }
  ++in_flight_;
  return true;
}

void PipelineQueue::finish(const PipelineJob& job, const PipelineJobResult& result, u64 now_us) {
  ENGINE_ASSERT(job.entry < entries_.size() && entries_[job.entry].key == job.key,
                "a job is finished with the entry it was started for");
  Entry& entry = entries_[job.entry];
  ENGINE_ASSERT(in_flight_ > 0, "a finished job was in flight");
  --in_flight_;
  if (entry.cold_job) {
    --cold_in_flight_;
    cold_bytes_in_flight_ -= entry.cold_peak_bytes;
    entry.cold_job = false;
  }
  // The kind fixed when the job started: a region of the other kind wanting the entry since does
  // not move a job's counts from one side to the other.
  PipelineQueueCounts& counts = counts_of(entry.counted);
  switch (result.outcome) {
    case PipelineJobOutcome::made:
      if (job.kind == PipelineJobKind::cache_only)
        ++counts.from_cache;
      else if (config_.cache_control)
        ++counts.compiled_cold;  // asked for only after the driver said a compile was needed
      else if (result.from_cache)
        ++counts.from_cache;
      else
        ++counts.compiled_cold;
      entry.state = PipelineEntryState::ready;
      break;
    case PipelineJobOutcome::compile_required:
      if (job.kind == PipelineJobKind::cache_only) {
        ++counts.compile_required;
        entry.state = entry.users > 0 ? PipelineEntryState::cold : PipelineEntryState::unwanted;
      } else {
        // A creation allowed to compile cannot be refused for needing one: a runner's fault.
        ++counts.failed;
        entry.state = PipelineEntryState::failed;
      }
      break;
    case PipelineJobOutcome::failed:
      ++counts.failed;
      entry.state = PipelineEntryState::failed;
      break;
  }
  settle_regions(now_us);
}

PipelineRegionState PipelineQueue::region_state(PipelineRegionId region) const noexcept {
  const u32 r = region_index(region);
  return r == k_none ? PipelineRegionState::unknown : regions_[r].state;
}

PipelineEntryState PipelineQueue::entry_state(PipelineKey key) const noexcept {
  const u32* at = index_.find_value(key);
  return at == nullptr ? PipelineEntryState::unwanted : entries_[*at].state;
}

bool PipelineQueue::raised(PipelineKey key) const noexcept {
  const u32* at = index_.find_value(key);
  return at != nullptr && entries_[*at].waiters > 0;
}

u32 PipelineQueue::pending() const noexcept {
  u32 count = 0;
  for (const Entry& entry : entries_) {
    switch (entry.state) {
      case PipelineEntryState::queued:
      case PipelineEntryState::asking:
      case PipelineEntryState::cold:
      case PipelineEntryState::creating: ++count; break;
      case PipelineEntryState::unwanted:
      case PipelineEntryState::ready:
      case PipelineEntryState::failed: break;
    }
  }
  return count;
}

PipelineRegionProgress PipelineQueue::region_progress(PipelineRegionId region) const noexcept {
  PipelineRegionProgress out;
  const u32 r = region_index(region);
  if (r == k_none) return out;
  const Region& target = regions_[r];
  out.entries = target.entries.size();
  for (const u32 index : target.entries) {
    const PipelineEntryState state = entries_[index].state;
    if (state == PipelineEntryState::ready) ++out.made;
    if (state == PipelineEntryState::failed) ++out.failed;
  }
  return out;
}

PipelineWantKind PipelineQueue::job_kind(const Entry& entry) noexcept {
  return entry.users > 0 && entry.settings_users == entry.users ? PipelineWantKind::settings
                                                                : PipelineWantKind::streaming;
}

const char* pipeline_entry_state_name(PipelineEntryState state) noexcept {
  switch (state) {
    case PipelineEntryState::unwanted: return "unwanted";
    case PipelineEntryState::queued: return "queued";
    case PipelineEntryState::asking: return "asking";
    case PipelineEntryState::cold: return "cold";
    case PipelineEntryState::creating: return "creating";
    case PipelineEntryState::ready: return "ready";
    case PipelineEntryState::failed: return "failed";
  }
  return "?";
}

const char* pipeline_region_state_name(PipelineRegionState state) noexcept {
  switch (state) {
    case PipelineRegionState::unknown: return "unknown";
    case PipelineRegionState::scheduled: return "scheduled";
    case PipelineRegionState::waiting: return "waiting";
    case PipelineRegionState::ready: return "ready";
    case PipelineRegionState::failed: return "failed";
  }
  return "?";
}

}  // namespace engine::gfx

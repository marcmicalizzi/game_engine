#include <core/base/assert.h>
#include <core/log/log.h>
#include <core/schema/materialize.h>
#include <domain/ecs/components.h>
#include <domain/ecs/identity.h>
#include <domain/ecs/record_tiers.h>

#include <algorithm>
#include <schemas/world.h>
#include <schemas/world_ecs.h>

namespace engine::ecs {

ENGINE_LOG_CATEGORY_DECLARE(log_ecs);

namespace {

// Reports that may wait while there are few members. Past this, and past a quarter of the members,
// a report merges what is waiting: a host that materializes and never ticks holds no list that
// grows without end, and the merge's walk of the rows costs a report at most four of them.
constexpr u32 k_pending_floor = 1024;

}  // namespace

RecordTiers::RecordTiers(flecs::world& world, const RecordTiersConfig& config)
    : world_(&world),
      params_(config.params),
      importance_fn_(config.importance),
      importance_context_(config.importance_context),
      every_(config.every != 0 ? config.every : 1u) {
  static_assert(sizeof(Pending) == 32, "docs/subsystems/ecs.md states a waiting report's bytes");
  // Idempotent, and wanted before `install` builds a mask from it. The identity map too: made here,
  // outside a tick, as `RecordMaterializer` makes it.
  world::register_world_components(world);
  (void)identity_map(world);
  left_out_.reserve(static_cast<u32>(config.leave_out.size()));
  for (const std::string_view name : config.leave_out)
    left_out_.push_back(schema::stable_type_id(name));
}

void RecordTiers::install(sim::SimScheduler& scheduler) {
  ENGINE_ASSERT(scheduler_ == nullptr, "ecs::RecordTiers: installed twice");
  scheduler_ = &scheduler;

  sim::MaterializationHooks hooks;
  hooks.name = "ecs.record_tiers";
  hooks.context = this;
  // Every tier: a member this pass took to a tier a narrower mask left out would never be heard of
  // again.
  hooks.tiers = 0xFFu;
  hooks.materialize = &RecordTiers::materialize_hook;
  hooks.promote = &RecordTiers::tier_hook;
  hooks.demote = &RecordTiers::tier_hook;
  hooks.dematerialize = &RecordTiers::dematerialize_hook;
  scheduler.add_hooks(hooks);

  sim::SystemDesc desc;
  desc.name = "ecs.record_tiers";
  desc.phase = sim::TickPhase::Lod;
  desc.reads = mask_of<world::Transform>(*world_);
  // Every hooks row hears every pass's changes, on that pass's thread: another pass in this one's
  // wave would push into `pending_` while this one reads it. The claim is on the hook table, which
  // the scheduler cannot see, so it is a named resource, for every system that calls
  // `apply_tier_changes`. `npc.lod` does not name it yet; it writes `Transform`, so the read above
  // keeps the two apart.
  desc.writes_resources = sim::resource_mask("sim.tier_changes");
  // A full registry answers with an empty mask and a log line, and the claim would be gone.
  ENGINE_VERIFY(desc.writes_resources.any(),
                "ecs::RecordTiers: the resource registry had no room for sim.tier_changes");
  desc.tiers = 0xFFu;
  // The tiers follow the observers, which may be a camera; nothing here is written back or hashed.
  desc.determinism = sim::Determinism::Derived;
  desc.context = this;
  desc.tick = &RecordTiers::tick;
  scheduler.add_system(desc);
}

// ---- what the hooks report ---------------------------------------------------------------------

sim::EntityHandle RecordTiers::materialize_hook(void* context, const sim::EntityRecord& record,
                                                u8 tier) {
  auto* self = static_cast<RecordTiers*>(context);
  for (const u32 kind : self->left_out_) {
    if (kind == record.kind) return {};
  }
  const sim::EntityHandle entity = handle_for(*self->world_, record.entity);
  if (entity.is_null()) {
    // A document record has its entity by now if the entity store's row came first. A record from
    // the store with no source may rightly have none.
    if (record.source != nullptr && !self->warned_order_) {
      self->warned_order_ = true;
      ENGINE_LOG_WARN(log_ecs,
                      "tier pass handed a record with no entity; add its hooks after the store's");
    }
    return {};
  }
  // No transform, no place to score it from: not a member, and no fault of the record's.
  if (entity_of(*self->world_, entity).try_get<world::Transform>() == nullptr) return {};
  self->report(record.entity, entity, tier, Report::Enter);
  // The entity is the store's; the row that made it has already named it.
  return {};
}

void RecordTiers::tier_hook(void* context, sim::EntityHandle entity, u8 /*from*/, u8 to) {
  auto* self = static_cast<RecordTiers*>(context);
  // `assign_tiers` has written our own changes into `tiers_` already.
  if (self->in_pass_) return;
  const flecs::entity live = entity_of(*self->world_, entity);
  if (live.is_valid()) self->report(id_of(live), entity, to, Report::Tier);
}

// The row goes whichever reason the entity goes for, and its tier with it: a record whose tile
// comes back enters at the tier it is materialized at.
void RecordTiers::dematerialize_hook(void* context, sim::EntityHandle entity, sim::LeaveReason) {
  auto* self = static_cast<RecordTiers*>(context);
  // The entity store's row lets go last, so the entity still carries its name here.
  const flecs::entity live = entity_of(*self->world_, entity);
  if (live.is_valid()) self->report(id_of(live), entity, 0, Report::Leave);
}

void RecordTiers::report(const Id128& id, sim::EntityHandle entity, u8 tier, Report what) {
  if (id.is_null()) return;
  if (pending_.size() >= std::max(k_pending_floor, ids_.size() / 4u)) settle();
  pending_.push_back(Pending{id, entity, pending_.size(), tier, what});
}

// Replays each id's reports over its row, in the order they came. The replay carries the row's own
// state forward, so merging early (`report`) and merging once give the same rows.
void RecordTiers::settle() {
  // Inside our own pass the rows are being read by `apply_tier_changes`; what a hook reports from
  // there waits for the next pass.
  if (pending_.empty() || in_pass_) return;
  // Not `stable_sort`, which allocates: `sequence` makes the order total.
  std::sort(pending_.begin(), pending_.end(), [](const Pending& a, const Pending& b) {
    if (!(a.id == b.id)) return a.id < b.id;
    return a.sequence < b.sequence;
  });

  const u32 rows = ids_.size();
  const u32 count = pending_.size();
  u32 from = 0;      // the ids ascend, so each search starts where the last one ended
  u32 arrivals = 0;  // new members, compacted into the front of `pending_`
  u32 departures = 0;
  for (u32 begin = 0; begin < count;) {
    const Id128 id = pending_[begin].id;
    from = static_cast<u32>(std::lower_bound(ids_.begin() + from, ids_.end(), id) - ids_.begin());
    const bool held = from < rows && ids_[from] == id;
    // Null while the record has no row, or has been let go.
    sim::EntityHandle entity;
    u8 tier = 0;
    if (held) {
      entity = entities_[from];
      tier = tiers_[from];
    }
    u32 end = begin;
    for (; end < count && pending_[end].id == id; ++end) {
      const Pending& next = pending_[end];
      switch (next.report) {
        case Report::Enter:
          // The same entity again is an edit or a relink, and keeps its tier.
          if (!(entity == next.entity)) {
            entity = next.entity;
            tier = next.tier;
          }
          break;
        case Report::Leave:
        case Report::Tier:
          // Said of an entity that is no member: a type left out, a record with no transform, or
          // the entity that held this id before the one that holds it now.
          if (!(entity == next.entity)) {
            ++stats_.foreign;
          } else if (next.report == Report::Leave) {
            entity = sim::EntityHandle{};
          } else {
            tier = next.tier;
          }
          break;
      }
    }
    if (held) {
      entities_[from] = entity;
      tiers_[from] = tier;
      if (entity.is_null()) ++departures;
    } else if (!entity.is_null()) {
      // At or before `begin`: a group is at least one report, and this one is already read.
      pending_[arrivals++] = Pending{id, entity, 0, tier, Report::Enter};
    }
    begin = end;
  }

  if (departures != 0) {
    u32 kept = 0;
    for (u32 row = 0; row < rows; ++row) {
      if (entities_[row].is_null()) continue;
      if (kept != row) {
        ids_[kept] = ids_[row];
        entities_[kept] = entities_[row];
        tiers_[kept] = tiers_[row];
      }
      ++kept;
    }
    ids_.resize(kept);
    entities_.resize(kept);
    tiers_.resize(kept);
    importance_.resize(kept);
    positions_.resize(kept);
  }
  if (arrivals != 0) merge_arrivals(arrivals);
  if (departures != 0 || arrivals != 0) ++stats_.merges;
  pending_.clear();
}

// The first `arrivals` of `pending_`, ascending and in no row yet, into the rows: from the back, so
// it is done in place.
void RecordTiers::merge_arrivals(u32 arrivals) {
  u32 row = ids_.size();
  u32 write = row + arrivals;
  reserve_for(write);
  ids_.resize(write);
  entities_.resize(write);
  tiers_.resize(write);
  // 1 wherever the host names no function; a pass writes every row where it does.
  importance_.resize(write, 1.0f);
  positions_.resize(write);
  while (arrivals != 0) {
    --write;
    const Pending& last = pending_[arrivals - 1u];
    if (row != 0 && last.id < ids_[row - 1u]) {
      --row;
      ids_[write] = ids_[row];
      entities_[write] = entities_[row];
      tiers_[write] = tiers_[row];
    } else {
      ids_[write] = last.id;
      entities_[write] = last.entity;
      tiers_[write] = last.tier;
      --arrivals;
    }
  }
}

// Room for `rows` in every list a pass fills, so a pass over a world that has not grown allocates
// nothing. By half again, because `reserve` takes the size exactly and a world streamed in tile by
// tile would otherwise move every column at every tile.
void RecordTiers::reserve_for(u32 rows) {
  const u32 capacity = ids_.capacity();
  if (rows <= capacity) return;
  const u32 grown = std::max(rows, capacity + capacity / 2u);
  ids_.reserve(grown);
  entities_.reserve(grown);
  tiers_.reserve(grown);
  importance_.reserve(grown);
  positions_.reserve(grown);
  assignment_.reserve(grown);
  const u64 budget = u64{params_.max_promotions} + u64{params_.max_demotions};
  changes_.reserve(budget < grown ? static_cast<u32>(budget) : grown);
}

// ---- the pass ----------------------------------------------------------------------------------

void RecordTiers::tick(sim::SystemContext& context, sim::Batch /*batch*/) {
  auto* self = static_cast<RecordTiers*>(context.context);
  if (context.tick.value % self->every_ == 0) self->pass();
}

// Where every member is now, and the importance the host gives it. A row whose entity died or lost
// its transform with no hook called — a raw flecs delete — is closed up here, the order kept.
void RecordTiers::gather() {
  const u32 rows = ids_.size();
  u32 kept = 0;
  for (u32 row = 0; row < rows; ++row) {
    const flecs::entity entity = entity_of(*world_, entities_[row]);
    const world::Transform* transform =
        entity.is_valid() ? entity.try_get<world::Transform>() : nullptr;
    if (transform == nullptr) continue;
    positions_[kept] = transform->position;
    if (importance_fn_ != nullptr) importance_[kept] = importance_fn_(importance_context_, entity);
    if (kept != row) {
      ids_[kept] = ids_[row];
      entities_[kept] = entities_[row];
      tiers_[kept] = tiers_[row];
    }
    ++kept;
  }
  if (kept == rows) return;
  stats_.dropped += rows - kept;
  ids_.resize(kept);
  entities_.resize(kept);
  tiers_.resize(kept);
  importance_.resize(kept);
  positions_.resize(kept);
}

void RecordTiers::pass() {
  settle();
  // `assign_tiers` scores a member nobody observes as infinitely far and would demote it. No
  // observer is a host that has not said, so the tiers stand.
  if (observers_ == nullptr || observers_->empty() || ids_.empty()) return;
  gather();
  if (ids_.empty()) return;

  // It appends: a list not cleared is every change ever made, applied again each pass.
  changes_.clear();
  sim::TierInput input;
  input.positions = std::span<const WorldPos>(positions_.data(), positions_.size());
  input.importance = std::span<const f32>(importance_.data(), importance_.size());
  input.tiers = std::span<u8>(tiers_.data(), tiers_.size());
  const sim::TierStats made = assignment_.assign_tiers(input, *observers_, params_, changes_);
  ++stats_.runs;
  stats_.evaluated += made.evaluated;
  stats_.promoted += made.promoted;
  stats_.demoted += made.demoted;
  stats_.deferred += u64{made.deferred_promotions} + u64{made.deferred_demotions};
  if (changes_.empty()) return;

  in_pass_ = true;
  scheduler_->apply_tier_changes(
      std::span<const sim::TierChange>(changes_.data(), changes_.size()),
      std::span<const sim::EntityHandle>(entities_.data(), entities_.size()));
  in_pass_ = false;
}

// ---- what a host reads -------------------------------------------------------------------------

u32 RecordTiers::members() {
  settle();
  return ids_.size();
}

bool RecordTiers::tier_of(const Id128& id, u8& out) {
  settle();
  const Id128* found = std::lower_bound(ids_.begin(), ids_.end(), id);
  if (found == ids_.end() || !(*found == id)) return false;
  out = tiers_[static_cast<u32>(found - ids_.begin())];
  return true;
}

std::span<const u8> RecordTiers::tiers() {
  settle();
  return {tiers_.data(), tiers_.size()};
}

usize RecordTiers::bytes_held() const noexcept {
  usize bytes = 0;
  bytes += usize{left_out_.capacity()} * sizeof(u32);
  bytes += usize{ids_.capacity()} * sizeof(Id128);
  bytes += usize{entities_.capacity()} * sizeof(sim::EntityHandle);
  bytes += usize{tiers_.capacity()} * sizeof(u8);
  bytes += usize{importance_.capacity()} * sizeof(f32);
  bytes += usize{positions_.capacity()} * sizeof(WorldPos);
  bytes += usize{pending_.capacity()} * sizeof(Pending);
  bytes += usize{changes_.capacity()} * sizeof(sim::TierChange);
  return bytes;
}

}  // namespace engine::ecs

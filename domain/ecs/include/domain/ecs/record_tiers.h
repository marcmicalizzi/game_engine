#pragma once

// The tier pass over materialized records (roadmap S9, docs/plan/05-simulation.md §5.4, ADR-0010).
//
// The materialization driver brings every record in at one tier and leaves it there. A capability
// that scores what it holds — npc, over its residents — drives `promote` and `demote` itself;
// every other record type stayed at the tier it arrived at whatever came near it. `RecordTiers` is
// that pass for the rest: any materialized record with a `world::Transform` is scored against the
// host's observers by `sim::TierAssignment`, and the changes go through
// `SimScheduler::apply_tier_changes`, which every capability's hooks hear.
//
// A host makes one if it wants one. A host that makes none pays nothing: nothing here registers
// itself, and neither `RecordMaterializer` nor the scheduler knows this type.
//
//     ecs::RecordTiersConfig config;
//     const std::string_view scored_elsewhere[] = {"engine.npc.Resident"};
//     config.leave_out = scored_elsewhere;
//     ecs::RecordTiers tiers(world, config);
//     scheduler.add_hooks(records.hooks());   // the entity store's row first
//     tiers.install(scheduler);               // then this one's row, and its system
//     tiers.set_observers(&observers);
//
// **Membership comes from the hooks.** `materialize` adds a record at the tier it is given,
// `dematerialize` takes it out, and `promote`/`demote` follow a change somebody else applied
// (`SimScheduler::reconcile_tile` promotes with a tier array of its own). A record handed over
// again while its entity lives — an edit, a relink — keeps the tier it has: the driver names its
// one configured tier each time, and nothing was demoted because a sign was repainted.
//
// **The rows stay in id order**, so what the pass does is a function of the world and never of how
// the world came to be: `assign_tiers` breaks a tie by row and emits changes by row, and a row
// order that remembered insertions and swap-removals would put that history in the result. What the
// hooks report is collected between passes and merged at the start of the next, or sooner when much
// is waiting, in one walk of the rows, and only when there is something to merge.

#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/ids/id128.h>
#include <core/math/world.h>
#include <domain/sim/scheduler.h>
#include <domain/sim/tiers.h>

#include <flecs.h>
#include <span>
#include <string_view>

namespace engine::ecs {

struct RecordTiersConfig {
  sim::TierParams params;
  // Ticks between passes, on `tick % every == 0`; npc's default. 0 is read as 1.
  u32 every = 6;
  // Record types this pass leaves alone, by qualified name, because something else assigns their
  // tiers. Read by the constructor and not kept.
  std::span<const std::string_view> leave_out;
  // What a member's distance is divided by. Null is 1 for every member; a function is called for
  // each member in each pass, on the pass's thread, and must neither add nor remove an entity.
  f32 (*importance)(void* context, flecs::entity entity) = nullptr;
  void* importance_context = nullptr;
};

// What the pass has done, cumulatively.
struct RecordTiersStats {
  u64 runs = 0;       // passes that scored the members (one with no observer or no member is none)
  u64 evaluated = 0;  // members scored, summed over the passes
  u64 promoted = 0;
  u64 demoted = 0;
  u64 deferred = 0;  // changes a pass wanted and its budget put off; counted again in each pass
  u64 merges = 0;    // times the rows were rebuilt because members came or went
  u64 dropped = 0;   // members whose entity had died, or lost its transform, with no hook called
  // Tier changes and departures heard of entities that are no members (a resident npc moved, say):
  // each is kept until the next merge, sorted there and thrown away.
  u64 foreign = 0;
};

class RecordTiers {
 public:
  // The world must outlive this object, and this object every tick and hook call of a scheduler it
  // was installed in. Construct it outside a tick: it registers `world::Transform`.
  explicit RecordTiers(flecs::world& world, const RecordTiersConfig& config = {});
  ENGINE_NON_COPYABLE(RecordTiers);

  // Adds the hooks row and the system, `ecs.record_tiers` at `TickPhase::Lod`. Once, after the
  // entity store's row (`RecordMaterializer::hooks`): this row resolves the entity that one makes,
  // and dematerialization walks the table backwards, so this one still finds it alive.
  void install(sim::SimScheduler& scheduler);
  // The observers members are scored against, or null for none: nothing then changes tier. Read by
  // each pass, so the set may be refilled between ticks; it must outlive its use here.
  void set_observers(const sim::ObserverSet* observers) noexcept { observers_ = observers; }

  // The three below answer for now: they first merge what the hooks reported since the last pass.
  // Call them between ticks.
  u32 members();
  // False when no member has this id.
  bool tier_of(const Id128& id, u8& out);
  // Every member's tier, in id order, for `sim::occupied_tiers`. Valid until the next call here, a
  // hook or a tick.
  std::span<const u8> tiers();

  const RecordTiersStats& stats() const noexcept { return stats_; }
  // What this object holds of its own, in bytes: the columns, the reports not yet merged and the
  // change list. `TierAssignment`'s scratch is not in it (docs/subsystems/ecs.md states both).
  usize bytes_held() const noexcept;

 private:
  enum class Report : u8 { Enter, Leave, Tier };
  // One thing a hook reported. Between two merges only, so an id may be here many times and
  // `sequence` says in what order.
  struct Pending {
    Id128 id;
    sim::EntityHandle entity;
    u32 sequence = 0;
    u8 tier = 0;
    Report report = Report::Enter;
  };

  static sim::EntityHandle materialize_hook(void* context, const sim::EntityRecord& record,
                                            u8 tier);
  static void tier_hook(void* context, sim::EntityHandle entity, u8 from, u8 to);
  static void dematerialize_hook(void* context, sim::EntityHandle entity, sim::LeaveReason reason);
  static void tick(sim::SystemContext& context, sim::Batch batch);

  void report(const Id128& id, sim::EntityHandle entity, u8 tier, Report what);
  void settle();
  void merge_arrivals(u32 arrivals);
  void reserve_for(u32 rows);
  void gather();
  void pass();

  flecs::world* world_ = nullptr;
  sim::SimScheduler* scheduler_ = nullptr;
  const sim::ObserverSet* observers_ = nullptr;
  sim::TierParams params_;
  f32 (*importance_fn_)(void* context, flecs::entity entity) = nullptr;
  void* importance_context_ = nullptr;
  u32 every_ = 1;
  bool in_pass_ = false;       // our own changes are being applied: the hooks hear them too
  bool warned_order_ = false;  // the misordered-hooks warning is given once
  Vector<u32> left_out_;       // stable type ids

  // The members, one row each, ascending by id. The handles outlive a tick, which ADR-0028 seam 3
  // allows inside this module only, and each is tested against the world before it is used.
  Vector<Id128> ids_;
  Vector<sim::EntityHandle> entities_;
  Vector<u8> tiers_;
  Vector<f32> importance_;
  Vector<WorldPos> positions_;  // refilled by each pass; stale between two

  Vector<Pending> pending_;
  sim::TierAssignment assignment_;
  Vector<sim::TierChange> changes_;
  RecordTiersStats stats_;
};

}  // namespace engine::ecs

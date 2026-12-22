// The runtime world's rigid bodies, in a build with the bodies capability (world_bodies.h).
#include "world_bodies.h"

#include <core/containers/vector.h>
#include <core/log/log.h>
#include <core/schema/materialize.h>
#include <core/schema/type_info.h>
#include <domain/ecs/sim_world.h>
#include <domain/physics/physics.h>
#include <domain/sim/materialize.h>
#include <domain/sim/scheduler.h>
#include <systems/bodies/bodies.h>

#include <algorithm>
#include <memory>
#include <schemas/bodies_ecs.h>
#include <schemas/protocol.h>
#include <utility>

namespace engine::host {

namespace {

ENGINE_LOG_CATEGORY_DEFINE(log_world_bodies, "host.bodies");

// The refused a report names; `refused` counts them all.
constexpr u32 k_max_listed_refusals = 32;

// Whether the record's type has a body: by its mapping, so any type that maps to one does.
bool maps_to_body(const sim::EntityRecord& record) {
  if (record.source == nullptr || record.source->mapping == nullptr) return false;
  const schema::TypeInfo* const body = &schema::type_of<bodies::Body>();
  for (const schema::TypeInfo* const component : record.source->mapping->components) {
    if (component == body) return true;
  }
  return false;
}

}  // namespace

// What every session has: where to install, and one row of the scheduler's hooks. The rest is
// `made`, null until a record needs it, and then there until the runtime world goes.
struct WorldBodies::Installed {
  struct Made {
    // In this order: the system takes its bodies out of the physics world as it goes, so the world
    // goes after it.
    physics::World physics;
    bodies::BodySystem system;
    // The system's own hooks, which the row forwards to.
    sim::MaterializationHooks hooks;
    // The totals when the call being reported began. Zero when this was made during that call.
    bodies::BodyStats stats_before;
    u64 steps_before = 0;
  };

  ecs::SimWorld* entities = nullptr;
  sim::SimScheduler* scheduler = nullptr;
  std::unique_ptr<Made> made;
  bool failed = false;  // it could not be made, which is not tried again for every record

  bool make();

  static sim::EntityHandle materialize(void* context, const sim::EntityRecord& record, u8 tier);
  static void promote(void* context, sim::EntityHandle entity, u8 from, u8 to);
  static void demote(void* context, sim::EntityHandle entity, u8 from, u8 to);
  static void dematerialize(void* context, sim::EntityHandle entity, sim::LeaveReason reason);
};

// Called from inside a materialization, so between ticks: the systems join the scheduler's table
// there, and it plans its next tick with them. The hooks do not join: the scheduler is walking that
// table now.
bool WorldBodies::Installed::make() {
  auto next = std::make_unique<Made>();
  // The module's own limits, and no job system: the step runs on the thread that ticks the world,
  // as the rest of a host's world does.
  const physics::Status status = next->physics.init(physics::WorldOptions{});
  if (status != physics::Status::Ok) {
    failed = true;
    ENGINE_LOG_ERROR(log_world_bodies, "no physics world: the session's props get no bodies",
                     log::field("status", physics::status_name(status)));
    return false;
  }
  next->system.install(*entities, *scheduler, next->physics);
  next->hooks = next->system.hooks();
  made = std::move(next);
  return true;
}

sim::EntityHandle WorldBodies::Installed::materialize(void* context,
                                                      const sim::EntityRecord& record, u8 tier) {
  auto* self = static_cast<Installed*>(context);
  if (self->made == nullptr) {
    if (self->failed || !maps_to_body(record) || !self->make()) return {};
  }
  return self->made->hooks.materialize(self->made->hooks.context, record, tier);
}

void WorldBodies::Installed::promote(void* context, sim::EntityHandle entity, u8 from, u8 to) {
  const auto* self = static_cast<const Installed*>(context);
  if (self->made != nullptr) self->made->hooks.promote(self->made->hooks.context, entity, from, to);
}

void WorldBodies::Installed::demote(void* context, sim::EntityHandle entity, u8 from, u8 to) {
  const auto* self = static_cast<const Installed*>(context);
  if (self->made != nullptr) self->made->hooks.demote(self->made->hooks.context, entity, from, to);
}

void WorldBodies::Installed::dematerialize(void* context, sim::EntityHandle entity,
                                           sim::LeaveReason reason) {
  const auto* self = static_cast<const Installed*>(context);
  if (self->made != nullptr)
    self->made->hooks.dematerialize(self->made->hooks.context, entity, reason);
}

WorldBodies::WorldBodies() noexcept = default;
WorldBodies::~WorldBodies() = default;

void WorldBodies::install(ecs::SimWorld& sim, sim::SimScheduler& scheduler) {
  // Now and not with the first body: the driver skips a record whose component the entity world
  // does not know, and calls no hook for it.
  bodies::register_bodies_components(sim.world());
  installed_ = std::make_unique<Installed>();
  installed_->entities = &sim;
  installed_->scheduler = &scheduler;
  sim::MaterializationHooks hooks;
  hooks.name = "host.bodies";
  hooks.context = installed_.get();
  hooks.tiers = 0x0Fu;  // every tier, as the system's own
  hooks.materialize = &Installed::materialize;
  hooks.promote = &Installed::promote;
  hooks.demote = &Installed::demote;
  hooks.dematerialize = &Installed::dematerialize;
  scheduler.add_hooks(hooks);
}

void WorldBodies::begin_report() noexcept {
  if (installed_ == nullptr || installed_->made == nullptr) return;
  Installed::Made& made = *installed_->made;
  made.stats_before = made.system.stats();
  made.steps_before = made.physics.stats().steps;
}

void WorldBodies::fill_report(std::optional<protocol::HeadlessBodies>& out) const {
  if (installed_ == nullptr || installed_->made == nullptr) return;
  const Installed::Made& made = *installed_->made;
  const bodies::BodyStats now = made.system.stats();
  const bodies::BodyStats& before = made.stats_before;
  protocol::HeadlessBodies report;
  report.steps = made.physics.stats().steps - made.steps_before;
  report.failed_steps = now.failed_steps - before.failed_steps;
  report.entities = now.entities;
  report.bodies = now.bodies;
  report.active = made.physics.active_body_count();
  report.made = now.made - before.made;
  report.removed = now.removed - before.removed;
  report.woken = now.woken - before.woken;
  report.refused = now.refused;

  Vector<bodies::RefusedEntity> refused;
  made.system.refusals(refused);
  const u32 listed = std::min(refused.size(), k_max_listed_refusals);
  for (u32 i = 0; i < listed; ++i) {
    protocol::HeadlessRefusedBody row;
    row.id = refused[i].entity;
    row.reason = bodies::refusal_name(refused[i].reason);
    report.refusals.push_back(std::move(row));
  }
  out = std::move(report);
}

}  // namespace engine::host

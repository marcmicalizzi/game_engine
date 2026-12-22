// The runtime world's rigid bodies, in a build with the bodies capability (world_bodies.h).
#include "world_bodies.h"

#include <core/containers/vector.h>
#include <core/log/log.h>
#include <domain/ecs/sim_world.h>
#include <domain/physics/physics.h>
#include <domain/sim/scheduler.h>
#include <systems/bodies/bodies.h>

#include <algorithm>
#include <schemas/protocol.h>
#include <utility>

namespace engine::host {

namespace {

ENGINE_LOG_CATEGORY_DEFINE(log_world_bodies, "host.bodies");

// The refused a report names; `refused` counts them all.
constexpr u32 k_max_listed_refusals = 32;

}  // namespace

struct WorldBodies::Installed {
  // In this order: the system takes its bodies out of the physics world as it goes, so the world
  // goes after it.
  physics::World physics;
  bodies::BodySystem system;
  // The totals when the call being reported began.
  bodies::BodyStats stats_before;
  u64 steps_before = 0;
};

WorldBodies::WorldBodies() noexcept = default;
WorldBodies::~WorldBodies() = default;

void WorldBodies::install(ecs::SimWorld& sim, sim::SimScheduler& scheduler) {
  auto made = std::make_unique<Installed>();
  // The module's own limits, and no job system: the step runs on the thread that ticks the world,
  // as the rest of a host's world does.
  const physics::Status status = made->physics.init(physics::WorldOptions{});
  if (status != physics::Status::Ok) {
    ENGINE_LOG_ERROR(log_world_bodies, "no physics world: the session's props get no bodies",
                     log::field("status", physics::status_name(status)));
    return;
  }
  made->system.install(sim, scheduler, made->physics);
  scheduler.add_hooks(made->system.hooks());
  installed_ = std::move(made);
}

void WorldBodies::begin_report() noexcept {
  if (installed_ == nullptr) return;
  installed_->stats_before = installed_->system.stats();
  installed_->steps_before = installed_->physics.stats().steps;
}

void WorldBodies::fill_report(std::optional<protocol::HeadlessBodies>& out) const {
  if (installed_ == nullptr) return;
  const bodies::BodyStats now = installed_->system.stats();
  const bodies::BodyStats& before = installed_->stats_before;
  protocol::HeadlessBodies report;
  report.steps = installed_->physics.stats().steps - installed_->steps_before;
  report.failed_steps = now.failed_steps - before.failed_steps;
  report.entities = now.entities;
  report.bodies = now.bodies;
  report.active = installed_->physics.active_body_count();
  report.made = now.made - before.made;
  report.removed = now.removed - before.removed;
  report.woken = now.woken - before.woken;
  report.refused = now.refused;

  Vector<bodies::RefusedEntity> refused;
  installed_->system.refusals(refused);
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

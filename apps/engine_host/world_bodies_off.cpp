// The runtime world's rigid bodies, in a build without the bodies capability (world_bodies.h):
// there are none. A `PhysicsProp` is then a type the build never heard of, and the materialization
// report says so.
#include "world_bodies.h"

#include <schemas/protocol.h>

namespace engine::host {

struct WorldBodies::Installed {};

WorldBodies::WorldBodies() noexcept = default;
WorldBodies::~WorldBodies() = default;

void WorldBodies::install(ecs::SimWorld& /*sim*/, sim::SimScheduler& /*scheduler*/) {}

void WorldBodies::begin_report() noexcept {}

void WorldBodies::fill_report(std::optional<protocol::HeadlessBodies>& /*out*/) const {}

}  // namespace engine::host

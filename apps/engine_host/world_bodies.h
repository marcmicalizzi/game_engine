#pragma once

// The rigid bodies of a session's runtime world (docs/subsystems/bodies.md, "In engine-host"): the
// `physics::World` the host makes and the `bodies::BodySystem` that steps it, one pair for each
// `RuntimeWorld` (ops_methods.cpp).
//
// Two files implement this class and CMakeLists.txt compiles one: world_bodies.cpp where the build
// has the bodies capability, world_bodies_off.cpp where it has none. So ops_methods.cpp calls it
// without asking, and names neither module.

#include <core/base/macros.h>

#include <memory>
#include <optional>

namespace engine::ecs {
class SimWorld;
}
namespace engine::sim {
class SimScheduler;
}
namespace engine::protocol {
struct HeadlessBodies;
}

namespace engine::host {

class WorldBodies {
 public:
  WorldBodies() noexcept;
  // The two worlds given to `install` must still exist.
  ~WorldBodies();
  ENGINE_NON_COPYABLE(WorldBodies);

  // Makes the physics world and installs the system and its hooks. Once, outside a tick, after the
  // entity store's hooks are in the scheduler's table and before a record is materialized. From
  // then on the scheduler's tick steps the physics world and nothing else may. A physics world that
  // cannot be made is logged, and the entity world then has no `Body` component, which the
  // materialization report says of each `PhysicsProp`.
  void install(ecs::SimWorld& sim, sim::SimScheduler& scheduler);

  // A call's report: what there is when it ends and what happened since `begin_report`. Left null
  // when there is no physics world.
  void begin_report() noexcept;
  void fill_report(std::optional<protocol::HeadlessBodies>& out) const;

 private:
  struct Installed;
  std::unique_ptr<Installed> installed_;
};

}  // namespace engine::host

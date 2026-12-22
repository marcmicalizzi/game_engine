#pragma once

// The rigid bodies of a session's runtime world (docs/subsystems/bodies.md, "In engine-host"): the
// `physics::World` the host makes and the `bodies::BodySystem` that steps it, one pair for each
// `RuntimeWorld` (ops_methods.cpp) that has ever held a record with a body. A session without one
// has neither, and its tick runs nothing of theirs.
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

  // Registers the `Body` component and one row of hooks, and makes nothing else. Once, outside a
  // tick, after the entity store's hooks are in the scheduler's table and before a record is
  // materialized. The first record whose type maps to a `Body` makes the physics world and installs
  // the system, between two ticks, as every materialization is. From then on the scheduler's tick
  // steps the physics world and nothing else may, until this object goes: the last such record's
  // deletion does not end it. A physics world that cannot be made is logged, once, and the props
  // then have no bodies.
  void install(ecs::SimWorld& sim, sim::SimScheduler& scheduler);

  // A call's report: what there is when it ends and what happened since `begin_report`, or since
  // the physics world was made when that was later. Left null when there is no physics world.
  void begin_report() noexcept;
  void fill_report(std::optional<protocol::HeadlessBodies>& out) const;

 private:
  struct Installed;
  std::unique_ptr<Installed> installed_;
};

}  // namespace engine::host

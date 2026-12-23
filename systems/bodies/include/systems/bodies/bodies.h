#pragma once

// bodies capability (ADR-0027; docs/plan/02-architecture.md §2.8, docs/plan/05-simulation.md
// §5.10 and §5.11, docs/plan/11-performance-principles.md §11.10).
//
// A materialized entity with a `world::Transform` and a `bodies::Body` gets a rigid body in a
// physics world its host made, and the body's place is the entity's transform. `PhysicsProp`
// records materialize into the two components, so a document that says "a box of this size, moving"
// has a box that falls, lands and rests, and where it rests goes back to the document. It borrows
// the `physics::World` and steps it; it owns the bodies and shapes it made there and nothing else.
//
// What it does not do: joints, characters, debris, or the scene's own ground (`physics` and
// `scene_collision` have those). An entity has a body only through the materialization hooks.
//
// ---- ADR-0027 decision 2, registration point by registration point ----------------------------
//
//   [x] capability graph  engine_capability_requires(bodies ecs physics)
//   [x] schema types      systems/bodies/schemas/bodies.schema (Body, PhysicsProp, its mapping)
//   [x] scheduler entry   bodies.push and bodies.step in Physics, bodies.read_back in PostPhysics
//   [ ] render passes     none: whoever draws reads the transforms
//   [ ] derived data      none
//   [ ] protocol methods  none of its own; its records reach the world through materialization, and
//                         `session.run_headless` reports `bodies`
//   [ ] tunables          none: what a body is like is its component's
//   [x] LOD policy        a body at LOD0 and LOD1, none past it (below)
//   [x] determinism       k_determinism = "hashed"
//   [x] zero cost unused  no linked code (ENGINE_WITH_BODIES=OFF); a world that installs it with no
//                         `Body` keeps no slot, and pays the backend's step of an empty world
//   [x] docs, tests, size table, bench
//
// **LOD policy: tiers 0 and 1** (plan 05 §5.11). Demotion past tier 1 removes the body; promotion
// makes it again where the entity is, asleep if it was asleep when it left. **A body's first
// promotion makes it and it starts awake, or asleep when its record says it rests
// (`Body::resting`); every later change of tier is not an event in the world**: it wakes nothing
// and writes nothing back. The tier is the caller's to assign: this capability follows the hooks
// and never picks one. A record let go with its tile is no event either
// (`sim::LeaveReason::Unloaded`); one deleted is, and wakes what rested on it.
//
// **The world keeps `Body::resting` true to its body**, off when the body wakes and on when it
// falls asleep, and write-back saves it with the place: a world loaded from the records has what
// had settled asleep and what was in the air awake. `Body::rest_place` names the place it was
// written at, so a prop whose record was moved since starts awake where it was moved to.
//
// **Determinism: hashed.** Bodies are made in the order the hooks are called, which for a document
// is parents first and then by record id (`domain/sim`), never in a hash map's order; the backend
// gives the same bytes at any worker count when it is given the same bodies in the same order.

#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/containers/hash_map.h>
#include <core/containers/vector.h>
#include <core/ids/id128.h>
#include <core/math/world.h>
#include <domain/ecs/sim_world.h>
#include <domain/physics/physics.h>
#include <domain/sim/scheduler.h>

#include <schemas/bodies.h>
#include <schemas/world.h>
#include <utility>

namespace engine::bodies {

inline constexpr const char* k_determinism = "hashed";
// The tiers an entity has a body at, one bit a tier.
inline constexpr u8 k_body_tiers = 0b0011u;

// What a size and a mass may be: a half extent, a radius or a half height from 0.1 mm to 1,000 km;
// a mass of 0 (from the volume) or from a milligram to 10^15 kg. **These are a choice, not a limit
// of the backend**: wider than any prop, and well inside where its float32 inertia overflows. For a
// cube of half extent h at 1,000 kg/m^3 that is 16/3 * 1,000 * h^5, which passes 3.4e38 near
// h = 9,000 km, nine times the largest size here. The mass range is for an authored mass alone.
inline constexpr f32 k_min_extent_m = 1.0e-4f;
inline constexpr f32 k_max_extent_m = 1.0e6f;
inline constexpr f32 k_min_mass_kg = 1.0e-6f;
inline constexpr f32 k_max_mass_kg = 1.0e15f;

// Why an entity that should have a body has none.
enum class Refusal : u8 {
  None,
  Size,     // zero, negative, not finite, or outside the range above, for the shape it names
  Mass,     // negative, not finite, or outside the range above
  Surface,  // a negative friction, or a restitution outside 0 to 1
  Pose,     // a position that is not in the world, or an orientation with no length
  Full,     // the physics world is at its `max_bodies`
  Backend,  // the physics world refused for a reason of its own, which it logged
};
const char* refusal_name(Refusal refusal) noexcept;

// Whether a body can be made from `body` at all: `None`, `Size`, `Mass` or `Surface`.
Refusal check_body(const Body& body) noexcept;

// An entity that should have a body and has none, and why.
struct RefusedEntity {
  Id128 entity;
  Refusal reason = Refusal::None;
};

struct BodyStats {
  // What there is now.
  u32 entities = 0;  // entities the system follows, at any tier
  u32 bodies = 0;
  u32 shapes = 0;   // distinct shapes those bodies share
  u32 refused = 0;  // entities at a body's tier that should have one and do not
  // The last tick.
  u32 pushed = 0;   // kinematic bodies sent to a new transform
  u32 read = 0;     // dynamic bodies read back: the active ones, and those that fell asleep
  u32 written = 0;  // of those, the ones whose entity's transform changed
  // Since `install`.
  u64 made = 0;
  u64 removed = 0;
  u64 woken = 0;         // sleeping bodies woken because something near them went or was moved
  u64 failed_steps = 0;  // steps the physics world answered with an error
};

class BodySystem {
 public:
  BodySystem() = default;
  // Removes every body and shape it made. The physics world and the entity world must still exist.
  ~BodySystem();
  ENGINE_NON_COPYABLE(BodySystem);

  // Registers `world::Transform` and `Body` with the world and the three systems with the
  // scheduler. Once per object, outside a tick, before the first record with a `Body` is
  // materialized: a host may do it from a hook of its own that sees that record first, once the
  // world knows `Body`. All three arguments must outlive this object. `physics` is initialized, and
  // from here on **this system steps it**, once a tick by the entity world's own step and whichever
  // tiers are active: its host must not.
  void install(ecs::SimWorld& sim, sim::SimScheduler& scheduler, physics::World& physics);

  // For `SimScheduler::add_hooks`, **after** the hooks of the store that makes the entities
  // (`ecs::RecordMaterializer::hooks`): this one finds the entity and gives it no handle.
  sim::MaterializationHooks hooks() noexcept;

  BodyStats stats() const noexcept;
  // The entities `stats().refused` counts, by record id. For a report, not for a tick: when there
  // is one it walks every slot.
  void refusals(Vector<RefusedEntity>& out) const;

  // The entity a body belongs to, which is how a contact or a ray's hit names one; null for a body
  // this system did not make, and for one that is gone.
  Id128 entity_of(physics::BodyId body) const;
  // The body of an entity; null when it has none.
  physics::BodyId body_of(const Id128& entity) const noexcept;

  // What one followed entity costs here, beside its components and the backend's body.
  static constexpr usize bytes_per_entity() noexcept { return sizeof(Slot); }

 private:
  // Why a followed entity has no body, beyond having none yet.
  enum class Absence : u8 {
    None,
    Refused,  // it should have one, and could not
    Away,     // it had one, which a demotion took: `seen` is where it was
    Full,     // refused as well, because the physics world was at its `max_bodies`
  };
  static constexpr bool is_refused(Absence absence) noexcept {
    return absence == Absence::Refused || absence == Absence::Full;
  }
  // One followed entity. The index of its slot is its body's user data, which is what lets a
  // contact name the entity without a search.
  struct Slot {
    world::Transform seen;  // the transform the entity and its body last agreed on
    Id128 id;
    physics::BodyId body;  // null when it has none: its tier, or a refusal
    Body params;           // what the body was made from, and the entity's mark and its place
    u8 tier = 0;
    Absence absence = Absence::None;
    // Dynamic: active after the last step, or set moving since. Read back until it has been read
    // once asleep, so the transform kept is where it stopped. With no body: the next one starts
    // awake, though it left asleep or its record says it rests.
    bool awake = false;
    bool moving = false;  // kinematic: the last tick sent it somewhere, so it still has a velocity
  };
  // A shape is its kind and three sizes, by their bits.
  using ShapeKey = std::pair<u64, u64>;
  struct SharedShape {
    physics::ShapeId shape;
    u32 users = 0;
  };
  // Where a thing went from or was moved to, and how far round it a sleeper other than itself is
  // woken.
  struct Disturbance {
    Id128 by;
    WorldPos position;
    f32 reach = 0.0f;
  };

  static sim::EntityHandle materialize_hook(void* context, const sim::EntityRecord& record,
                                            u8 tier);
  static void tier_hook(void* context, sim::EntityHandle entity, u8 from, u8 to);
  static void dematerialize_hook(void* context, sim::EntityHandle entity, sim::LeaveReason reason);
  static void push_tick(sim::SystemContext& context, sim::Batch batch);
  static void step_tick(sim::SystemContext& context, sim::Batch batch);
  static void read_back_tick(sim::SystemContext& context, sim::Batch batch);

  static ShapeKey key_of(const Body& body) noexcept;
  static f32 reach_of(const Body& body) noexcept;

  void follow(const Id128& id, u8 tier);
  void set_tier(const Id128& id, u8 tier);
  // Follows it no longer. `Removed` wakes what rested on it; `Unloaded` wakes nothing.
  void release(const Id128& id, sim::LeaveReason reason);

  void make_body(u32 index);
  void remove_body(Slot& slot);  // and wakes nothing
  void drop_body(Slot& slot);    // removes it as an event: what rested on it is woken
  void place(Slot& slot, const world::Transform& transform);
  void refuse(Slot& slot, Refusal refusal);
  bool write_transform(Slot& slot, const physics::BodyTransform& pose);
  void mark_rest(Slot& slot);  // `resting` and `rest_place` from `awake` and `seen`

  physics::Status acquire_shape(const Body& body, physics::ShapeId& out);
  void release_shape(const Body& body);

  void disturb(const Slot& slot);
  void wake_disturbed();
  void push_kinematics();
  void read_back();

  ecs::SimWorld* sim_ = nullptr;
  physics::World* physics_ = nullptr;
  flecs::entity_t removed_observer_ = 0;

  Vector<Slot> slots_;
  Vector<u32> free_;
  HashMap<Id128, u32> by_id_;              // looked up, never walked
  HashMap<ShapeKey, SharedShape> shapes_;  // looked up, never walked
  Vector<Disturbance> disturbed_;          // since the last push
  BodyStats stats_;
  u32 logged_refusals_ = 0;  // one bit a reason: each is logged once
  bool any_awake_ = false;   // some slot's `awake` is set
};

}  // namespace engine::bodies

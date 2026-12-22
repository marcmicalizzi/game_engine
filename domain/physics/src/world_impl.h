#pragma once

// World::Impl: every piece of backend state the world owns. Shared by the module's own sources
// under src/, and by nothing else.

#include "backend.h"
#include "job_adapter.h"

#include <core/containers/slot_map.h>
#include <core/containers/vector.h>
#include <domain/physics/physics.h>

#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Constraints/TwoBodyConstraint.h>
#include <Jolt/Physics/PhysicsSystem.h>

#include <atomic>
#include <memory>

namespace engine::physics {

// A contact as the listener sees it, before it is turned into a public event. The JPH body
// indices and sub-shape ids are what make the buffer sortable into a deterministic order: the
// order the callbacks arrive in depends on which worker got which island.
struct RawContact {
  u32 jph_a = 0;  // JPH::BodyID index of Jolt's body 1
  u32 jph_b = 0;
  u32 sub_a = 0;
  u32 sub_b = 0;
  WorldPos position{};
  Vec3 normal{};  // from Jolt's body 2 towards its body 1
  f32 penetration = 0.0f;
  ContactPhase phase = ContactPhase::Begin;
};

// Jolt calls this from whichever worker is solving the island. Recording into a per-worker
// bucket keeps the callback lock-free; the buckets are merged and sorted on the stepping
// thread, so no game code ever runs on a physics worker (plan 05 §5.11).
class ContactRecorder final : public JPH::ContactListener {
 public:
  void reset(u32 bucket_count);
  void clear() noexcept;
  // Appends every bucket's contents to `out`, in bucket order.
  void collect(Vector<RawContact>& out) const;

  void OnContactAdded(const JPH::Body& body1, const JPH::Body& body2,
                      const JPH::ContactManifold& manifold,
                      JPH::ContactSettings& settings) override;
  void OnContactPersisted(const JPH::Body& body1, const JPH::Body& body2,
                          const JPH::ContactManifold& manifold,
                          JPH::ContactSettings& settings) override;
  void OnContactRemoved(const JPH::SubShapeIDPair& pair) override;

 private:
  Vector<RawContact>& bucket() noexcept;
  void record(const JPH::Body& body1, const JPH::Body& body2, const JPH::ContactManifold& manifold,
              ContactPhase phase);

  // One bucket per performance worker plus one for every other thread (the stepping thread
  // helps out inside the barrier wait, where current_worker() is null).
  Vector<Vector<RawContact>> buckets_;
};

struct World::Impl {
  WorldOptions options;

  // Jolt keeps references to these three, so they outlive the system by living beside it.
  LayerInterface broad_phase_layers;
  ObjectVsBroadPhaseFilter object_vs_broad_phase;
  LayerPairFilter layer_pairs;
  // Every body in a collision group points at this one, so it too is made before the system and
  // outlives it.
  PartFilter part_filter;

  JPH::PhysicsSystem system;
  std::unique_ptr<JPH::TempAllocator> temp_allocator;
  std::unique_ptr<JoltJobAdapter> job_adapter;
  ContactRecorder contacts;

  struct ShapeEntry {
    JPH::RefConst<JPH::Shape> shape;
    u32 body_refs = 0;
  };
  struct BodyEntry {
    JPH::BodyID id;
    ShapeId shape;
    u64 user_data = 0;
    Layer layer = Layer::Moving;
    bool debris = false;
    bool sensor = false;
  };
  // Two to a cache line: `read_transforms` reads one a body. What only some calls want of a body
  // goes in an array beside the table (`constraints_of_body`). Here and not in the tests' size
  // table, which cannot name a private type.
  static_assert(sizeof(BodyEntry) == 32, "physics: BodyEntry is read a body a call; keep it at 32");
  struct ConstraintEntry {
    JPH::Ref<JPH::TwoBodyConstraint> joint;
    // A constraint to the world is one to a body of its own that stands at the anchor: static,
    // shapeless, without an id and in no broadphase, so nothing can meet it. The backend's own
    // fixed body stands at the origin, where the anchor would be a float from there (3.1 cm steps
    // at 420 km); this one keeps it in double. Null when both ends are bodies.
    JPH::Body* world_anchor = nullptr;
    BodyId a;
    BodyId b;
    ConstraintId next_of_a;
    ConstraintId next_of_b;
  };
  struct SoftEntry {
    JPH::BodyID id;
    Vector<SoftAttachment> attachments;
    // Where the body was placed (`SoftBodyDesc::transform`): the frame a null-body attachment's
    // fixed point is given in (soft_body.h).
    JPH::RMat44 placement = JPH::RMat44::sIdentity();
    u32 vertex_count = 0;
    // What the budget report needs to split the measured phase between the ambient set and the
    // hero, and what the strain clamp needs to run (ADR-0029). `iterations` is kept because a
    // cage's share of the phase is proportional to its elements times its iterations — E19's
    // cost model, linear to within 5% across the whole grid — and the backend does not hand back
    // per-cage timings to split it any other way.
    u32 iterations = 1;
    f32 max_strain = 0.0f;
    f32 max_velocity = 0.0f;  // C50: re-applied after the strain clamp's velocity corrections
    bool hero = false;
  };

  SlotMap<ShapeEntry> shapes;
  // Built shapes alive (`BuiltShape`, physics.md "Shapes built on a worker"): made and released on
  // any thread, so the one count of them is atomic.
  std::atomic<u32> built_shapes{0};
  SlotMap<BodyEntry> bodies;
  SlotMap<SoftEntry> soft_bodies;
  SlotMap<ConstraintEntry> constraints;
  // Each body's constraints, by its slot (`BodyId::handle.index`): the first of a list threaded
  // through the constraints themselves, in the order of their handles, so destroying a body meets
  // its own and reads no other. As long as `bodies` has slots; a free slot's is null, because
  // `destroy_body` empties the list before it frees the slot.
  Vector<ConstraintId> constraints_of_body;
  // Calls refused because `max_constraints` were alive (`WorldStats::constraints_refused`).
  u64 constraints_refused = 0;
  // The one shape every `world_anchor` shares, made with the first of them.
  JPH::RefConst<JPH::Shape> anchor_shape;
  // Bodies that are sensors: a world with none never looks an event's bodies up.
  u32 sensor_count = 0;

  // JPH::BodyID index -> our handle, for the contact listener and the query results. Sized to
  // max_bodies once, so a lookup is one load.
  Vector<BodyId> body_of_jph;
  Vector<u64> user_data_of_jph;

  // The debris pool: a ring of handles in spawn order, oldest first (plan 05 §5.11).
  Vector<BodyId> debris_ring;
  u32 debris_head = 0;
  u32 debris_size = 0;

  Vector<RawContact> raw_contacts;
  Vector<ContactEvent> events;

  SimTick tick;
  u64 steps = 0;
  f32 step_seconds = 1.0f / 60.0f;
  SoftBodyBudget soft_body_budget;

  // Turns the nanoseconds the last step spent on deformables into ADR-0029's report. Called once
  // per step, after the clamp, so that everything the tick spent on cages is inside the number.
  void refresh_soft_body_budget(i64 soft_body_ns) noexcept;

  // ADR-0029 decision 4: enforce `SoftBodyDesc::max_strain`. Runs on the stepping thread once the
  // backend's update has returned, over every cage that asked for a limit. Defined in
  // soft_body.cpp, beside the rest of the cage code; called from `World::step`.
  void clamp_soft_body_strain(f32 dt_seconds);

  const JPH::Shape* shape_ptr(ShapeId id) const noexcept {
    const ShapeEntry* entry = shapes.get(id.handle);
    return entry != nullptr ? entry->shape.GetPtr() : nullptr;
  }
  const BodyEntry* body_entry(BodyId id) const noexcept { return bodies.get(id.handle); }
  BodyEntry* body_entry(BodyId id) noexcept { return bodies.get(id.handle); }
  BodyId handle_of(JPH::BodyID id) const noexcept {
    const u32 index = id.GetIndex();
    return index < body_of_jph.size() ? body_of_jph[index] : BodyId{};
  }
  // Takes ownership of a freshly built shape and returns its handle. The reference is what
  // keeps the shape alive: the ShapeResult it came out of is a temporary.
  Status adopt_shape(JPH::RefConst<JPH::Shape> shape, ShapeId& out);

  // --- constraints (constraints.cpp)
  // A description's two points in the frames the backend holds them in, each from its body's
  // centre of mass.
  struct HeldPoints {
    JPH::Vec3 a = JPH::Vec3::sZero();
    JPH::Vec3 b = JPH::Vec3::sZero();
  };
  // Says whether the ends can be held together at all, and where; counts a refusal past the limit.
  Status check_ends(const ConstraintEnds& ends, HeldPoints& out);
  // Makes the joint `settings` describes between checked ends and enters it. The backend's body 1
  // is the engine's `b` and its body 2 the engine's `a`, because it measures 2 from 1.
  Status add_constraint(const JPH::TwoBodyConstraintSettings& settings, const ConstraintEnds& ends,
                        ConstraintId& out);
  bool remove_constraint(ConstraintId id);
  // Every constraint of a body about to go, in the order of their handles.
  void remove_constraints_of(BodyId body);
  // Every constraint, before the bodies they hold (`World::shutdown`).
  void remove_all_constraints() noexcept;
  JPH::TwoBodyConstraint* joint_of(ConstraintId id) const noexcept {
    const ConstraintEntry* entry = constraints.get(id.handle);
    return entry != nullptr ? entry->joint.GetPtr() : nullptr;
  }
  // The link after `id` in `body`'s list.
  ConstraintId& next_link(ConstraintId id, BodyId body) noexcept;
  void link_constraint(BodyId body, ConstraintId id) noexcept;
  void unlink_constraint(BodyId body, ConstraintId id) noexcept;
  void wake(BodyId body);
  void wake_ends(ConstraintId id);
};

}  // namespace engine::physics

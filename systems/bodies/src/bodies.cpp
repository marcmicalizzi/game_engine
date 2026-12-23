#include <core/base/assert.h>
#include <core/log/log.h>
#include <core/math/math.h>
#include <domain/ecs/components.h>
#include <domain/ecs/identity.h>
#include <systems/bodies/bodies.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <initializer_list>
#include <schemas/bodies_ecs.h>
#include <schemas/world_ecs.h>

namespace engine::bodies {

ENGINE_LOG_CATEGORY_DEFINE(log_bodies, "bodies");

// The schema's motions are the physics module's, value for value, so one is cast to the other.
static_assert(static_cast<u8>(BodyMotion::Static) == static_cast<u8>(physics::MotionType::Static));
static_assert(static_cast<u8>(BodyMotion::Kinematic) ==
              static_cast<u8>(physics::MotionType::Kinematic));
static_assert(static_cast<u8>(BodyMotion::Dynamic) ==
              static_cast<u8>(physics::MotionType::Dynamic));

namespace {

constexpr u32 k_no_slot = 0xFFFF'FFFFu;

// The step and the reads and writes of the world's bodies, as the scheduler's table sees them.
constexpr const char* k_world_resource = "bodies.world";

// All three systems run at every tier, though a body is made at two of them. The physics world is
// the host's, and holds its ground, debris and characters too: they are stepped whichever tiers the
// entities are at. And whatever steps is read back, or a body that moved and fell asleep unread
// would leave its entity where it was.
constexpr u8 k_every_tier = 0xFFu;

// How far past touching a sleeper is still woken, metres: over the backend's 2 cm of allowed
// penetration and its 2 cm of speculative contact, so whatever leaned on a thing is woken with it.
constexpr f64 k_wake_margin_m = 0.05;

// Below this squared length an orientation points nowhere.
constexpr f32 k_min_quat_length_squared = 1.0e-6f;

bool has_body_at(u8 tier) noexcept {
  return tier < 8 && ((static_cast<u32>(k_body_tiers) >> tier) & 1u) != 0;
}

// False for a NaN, as every comparison with one is.
bool extent_ok(f32 metres) noexcept {
  return metres >= k_min_extent_m && metres <= k_max_extent_m;
}

bool size_ok(const Body& body) noexcept {
  switch (body.shape) {
    case BodyShape::Box:
      return extent_ok(body.half_extent.x) && extent_ok(body.half_extent.y) &&
             extent_ok(body.half_extent.z);
    case BodyShape::Sphere:
      return extent_ok(body.radius);
    case BodyShape::Capsule:
      return extent_ok(body.radius) && extent_ok(body.half_height);
  }
  return false;
}

bool pose_ok(const world::Transform& transform) noexcept {
  const Quat q = transform.orientation;
  const f32 length_squared_q = dot(q, q);
  // `world_cell_valid` is false for a NaN and for an infinity.
  return world_cell_valid(transform.position) && std::isfinite(length_squared_q) &&
         length_squared_q >= k_min_quat_length_squared;
}

// The backend wants a rotation of unit length and a document's may be anything.
physics::BodyTransform pose_of(const world::Transform& transform) noexcept {
  physics::BodyTransform out;
  out.position = transform.position;
  out.rotation = normalize(transform.orientation);
  return out;
}

// What `Body::rest_place` holds: the 32-bit FNV-1a of a place and a turn, by their bits, the lowest
// byte first. Records keep it, so it is spelled out here and is not `core/hash`'s, which may be
// replaced: another function would wake every settled prop once. A zero counts as one value
// whatever its sign, which a tool that writes JSON need not keep. Never 0, which names no place.
u32 rest_place_of(const world::Transform& transform) noexcept {
  u32 hash = 0x811C9DC5u;
  const auto take = [&hash](u64 bits, u32 bytes) {
    for (u32 i = 0; i < bytes; ++i)
      hash = (hash ^ static_cast<u32>((bits >> (8u * i)) & 0xFFu)) * 0x01000193u;
  };
  const WorldPos& at = transform.position;
  const Quat& turn = transform.orientation;
  for (const f64 value : {at.x, at.y, at.z})
    take(std::bit_cast<u64>(value == 0.0 ? 0.0 : value), 8);
  for (const f32 value : {turn.x, turn.y, turn.z, turn.w})
    take(std::bit_cast<u32>(value == 0.0f ? 0.0f : value), 4);
  return hash != 0 ? hash : 1u;
}

// The mark was written of another place than this one. Whoever moved the prop, and by whatever
// road, it says nothing of how the prop lies here. An author's names no place and is never this.
bool moved_since_rest(const Body& body, const world::Transform& transform) noexcept {
  return body.motion == BodyMotion::Dynamic && body.resting && body.rest_place != 0 &&
         body.rest_place != rest_place_of(transform);
}

physics::Layer layer_of(BodyMotion motion) noexcept {
  switch (motion) {
    case BodyMotion::Static:
      return physics::Layer::Static;
    case BodyMotion::Kinematic:
      return physics::Layer::Kinematic;
    case BodyMotion::Dynamic:
      return physics::Layer::Moving;
  }
  return physics::Layer::Moving;
}

}  // namespace

const char* refusal_name(Refusal refusal) noexcept {
  switch (refusal) {
    case Refusal::None:
      return "none";
    case Refusal::Size:
      return "size";
    case Refusal::Mass:
      return "mass";
    case Refusal::Surface:
      return "surface";
    case Refusal::Pose:
      return "pose";
    case Refusal::Full:
      return "full";
    case Refusal::Backend:
      return "backend";
  }
  return "unknown";
}

Refusal check_body(const Body& body) noexcept {
  if (!size_ok(body)) return Refusal::Size;
  const bool mass_ok =
      body.mass == 0.0f || (body.mass >= k_min_mass_kg && body.mass <= k_max_mass_kg);
  if (!mass_ok) return Refusal::Mass;
  const bool surface_ok = body.friction >= 0.0f && std::isfinite(body.friction) &&
                          body.restitution >= 0.0f && body.restitution <= 1.0f;
  return surface_ok ? Refusal::None : Refusal::Surface;
}

BodySystem::~BodySystem() {
  if (sim_ == nullptr) return;
  if (removed_observer_ != 0)
    flecs::entity(sim_->world().c_ptr(), removed_observer_).destruct();
  for (Slot& slot : slots_)
    drop_body(slot);
}

void BodySystem::install(ecs::SimWorld& sim, sim::SimScheduler& scheduler,
                         physics::World& physics) {
  ENGINE_VERIFY(sim_ == nullptr, "bodies: a BodySystem is installed once");
  ENGINE_VERIFY(physics.initialized(), "bodies: the physics world is not initialized");
  sim_ = &sim;
  physics_ = &physics;
  flecs::world& world = sim.world();
  world::register_world_components(world);
  register_bodies_components(world);

  // An entity destroyed, or stripped of its `Body`, by something other than the driver takes its
  // body with it. On the driver's own path the hook below has let go first and this finds nothing.
  const flecs::entity observer = world.observer<const Body>("engine::bodies::body_removed")
                                     .event(flecs::OnRemove)
                                     .each([this](flecs::entity entity, const Body& /*body*/) {
                                       release(ecs::id_of(entity), sim::LeaveReason::Removed);
                                     });
  removed_observer_ = observer.id();

  // Kinematic transforms go in, the world steps, dynamic transforms come out. The first two write
  // one resource, so they stay in this order; the third is a phase later.
  sim::SystemDesc push;
  push.name = "bodies.push";
  push.phase = sim::TickPhase::Physics;
  push.reads = ecs::mask_of<Body, world::Transform>(world);
  push.writes = ecs::mask_of<Body>(world);  // the mark alone, as the read-back does
  push.writes_resources = sim::resource_mask(k_world_resource);
  push.tiers = k_every_tier;
  push.determinism = sim::Determinism::Hashed;
  push.context = this;
  push.tick = &BodySystem::push_tick;
  scheduler.add_system(push);

  sim::SystemDesc step;
  step.name = "bodies.step";
  step.phase = sim::TickPhase::Physics;
  step.writes_resources = sim::resource_mask(k_world_resource);
  step.tiers = k_every_tier;
  step.determinism = sim::Determinism::Hashed;
  step.context = this;
  step.tick = &BodySystem::step_tick;
  scheduler.add_system(step);

  sim::SystemDesc back;
  back.name = "bodies.read_back";
  back.phase = sim::TickPhase::PostPhysics;
  back.reads = ecs::mask_of<Body>(world);
  back.writes = ecs::mask_of<Body, world::Transform>(world);
  back.reads_resources = sim::resource_mask(k_world_resource);
  back.tiers = k_every_tier;
  back.determinism = sim::Determinism::Hashed;
  back.context = this;
  back.tick = &BodySystem::read_back_tick;
  scheduler.add_system(back);
}

sim::MaterializationHooks BodySystem::hooks() noexcept {
  sim::MaterializationHooks hooks;
  hooks.name = "bodies";
  hooks.context = this;
  // Every tier, though a body is only made at two: an entity materialized at tier 2 is followed
  // from there, so that promoting it finds it.
  hooks.tiers = 0x0Fu;
  hooks.materialize = &BodySystem::materialize_hook;
  hooks.promote = &BodySystem::tier_hook;
  hooks.demote = &BodySystem::tier_hook;
  hooks.dematerialize = &BodySystem::dematerialize_hook;
  return hooks;
}

BodyStats BodySystem::stats() const noexcept {
  BodyStats out = stats_;
  out.entities = by_id_.size();
  out.shapes = shapes_.size();
  return out;
}

// A slot has no room for its reason, and needs none: what refused it is judged from the same two
// values it was judged from then. Only a full world is a fact of that moment, so that one is kept.
void BodySystem::refusals(Vector<RefusedEntity>& out) const {
  out.clear();
  if (stats_.refused == 0) return;
  for (const Slot& slot : slots_) {
    if (!is_refused(slot.absence)) continue;
    RefusedEntity row;
    row.entity = slot.id;
    row.reason = check_body(slot.params);
    if (row.reason == Refusal::None && !pose_ok(slot.seen)) row.reason = Refusal::Pose;
    if (row.reason == Refusal::None)
      row.reason = slot.absence == Absence::Full ? Refusal::Full : Refusal::Backend;
    out.push_back(row);
  }
  std::sort(out.begin(), out.end(), [](const RefusedEntity& a, const RefusedEntity& b) {
    return a.entity < b.entity;
  });
}

Id128 BodySystem::entity_of(physics::BodyId body) const {
  u64 user_data = 0;
  if (physics_ == nullptr || !physics_->body_user_data(body, user_data)) return Id128{};
  if (user_data >= slots_.size()) return Id128{};
  // Another owner's body may carry any number, so the slot has to name this body back.
  const Slot& slot = slots_[static_cast<u32>(user_data)];
  return slot.body == body ? slot.id : Id128{};
}

physics::BodyId BodySystem::body_of(const Id128& entity) const noexcept {
  const u32* index = by_id_.find_value(entity);
  return index != nullptr ? slots_[*index].body : physics::BodyId{};
}

// ---- the hooks ---------------------------------------------------------------------------------

sim::EntityHandle BodySystem::materialize_hook(void* context, const sim::EntityRecord& record,
                                               u8 tier) {
  static_cast<BodySystem*>(context)->follow(record.entity, tier);
  return sim::EntityHandle{};
}

void BodySystem::tier_hook(void* context, sim::EntityHandle entity, u8 /*from*/, u8 to) {
  auto* self = static_cast<BodySystem*>(context);
  const flecs::entity e = ecs::entity_of(self->sim_->world(), entity);
  if (e.is_valid()) self->set_tier(ecs::id_of(e), to);
}

void BodySystem::dematerialize_hook(void* context, sim::EntityHandle entity,
                                    sim::LeaveReason reason) {
  auto* self = static_cast<BodySystem*>(context);
  const flecs::entity e = ecs::entity_of(self->sim_->world(), entity);
  if (e.is_valid()) self->release(ecs::id_of(e), reason);
}

// The record is new, or was edited, and the store's hook has just written the entity's components
// from it. `tier` is the driver's, the same on every call, so it counts only at first sight: after
// that the entity's tier is what the tier hooks last said.
void BodySystem::follow(const Id128& id, u8 tier) {
  const flecs::entity e = ecs::entity_for(sim_->world(), id);
  const Body* body = e.is_valid() ? e.try_get<Body>() : nullptr;
  const world::Transform* transform = e.is_valid() ? e.try_get<world::Transform>() : nullptr;
  if (body == nullptr || transform == nullptr) {
    release(id, sim::LeaveReason::Removed);
    return;
  }

  // A first body whose record rested somewhere else starts awake, and the mark is put right now,
  // whether the body is made now or when the entity comes near.
  const bool moved_since = moved_since_rest(*body, *transform);
  u32 index = k_no_slot;
  if (const u32* held = by_id_.find_value(id)) {
    index = *held;
    Slot& slot = slots_[index];
    // What its record says of its rest is for a body not made yet: an edit of that alone leaves the
    // one there is, and the mark is put right again.
    slot.params.resting = body->resting;
    slot.params.rest_place = body->rest_place;
    if (slot.body.is_null() && moved_since) slot.awake = true;
    if (slot.params == *body) {
      // An edit of something else (its name): the body keeps its place and its speed. The store has
      // put the record's mark back all the same, and the record may be behind the world.
      const bool moved = slot.seen != *transform;
      if (!moved || !slot.body.is_null()) {
        if (moved) place(slot, *transform);
        mark_rest(slot);
        return;
      }
    }
    // One that had a body is made again awake, whatever its record says of its rest: that was said
    // of what it was before the edit.
    const bool had_body = !slot.body.is_null() || slot.absence == Absence::Away;
    drop_body(slot);
    if (had_body) slot.awake = true;
  } else {
    if (!free_.empty()) {
      index = free_.back();
      free_.pop_back();
    } else {
      index = slots_.size();
      slots_.emplace_back();
    }
    Slot& slot = slots_[index];
    slot = Slot{};
    slot.id = id;
    slot.tier = tier;
    slot.awake = moved_since;
    by_id_.insert(id, index);
  }
  Slot& slot = slots_[index];
  slot.params = *body;
  slot.seen = *transform;
  make_body(index);
  mark_rest(slot);
}

void BodySystem::set_tier(const Id128& id, u8 tier) {
  const u32* held = by_id_.find_value(id);
  if (held == nullptr) return;
  const u32 index = *held;
  Slot& slot = slots_[index];
  slot.tier = tier;
  // A body's first promotion makes it, awake unless its record says it rests. Every later tier
  // change is not an event in the world: it wakes nothing and writes nothing back. What rested on
  // the body stays asleep where it is, and the entity's transform and its mark are already what the
  // last read back left, unless the host woke the body or something moved the entity since.
  if (!has_body_at(tier)) {
    if (slot.body.is_null()) {
      if (is_refused(slot.absence)) remove_body(slot);  // no longer one that should have it
      return;
    }
    const bool dynamic = slot.params.motion == BodyMotion::Dynamic;
    const bool awake = dynamic && physics_->body_active(slot.body);
    remove_body(slot);
    slot.absence = Absence::Away;
    slot.awake = awake;
    mark_rest(slot);
    return;
  }
  if (!slot.body.is_null()) return;
  // Back in reach: a body where the entity is now, asleep if it left asleep. The speed of one that
  // left moving is not kept (docs/subsystems/bodies.md, "What a body loses").
  const flecs::entity e = ecs::entity_for(sim_->world(), id);
  const world::Transform* transform = e.is_valid() ? e.try_get<world::Transform>() : nullptr;
  if (transform == nullptr) return;
  if (is_refused(slot.absence)) remove_body(slot);  // judged again, and counted once
  // Something moved the entity while it had no body, so where it rested says nothing of here.
  if (*transform != slot.seen) slot.awake = true;
  slot.seen = *transform;
  make_body(index);
  mark_rest(slot);
}

// A thing whose tile was let go is still where it was, so its going is no more an event in the
// world than a change of tier is: what rested on it stays asleep, and finds it there again when the
// tile comes back.
void BodySystem::release(const Id128& id, sim::LeaveReason reason) {
  const u32* held = by_id_.find_value(id);
  if (held == nullptr) return;
  const u32 index = *held;
  // No `default`: a reason added later has to say here whether it wakes anything.
  switch (reason) {
    case sim::LeaveReason::Unloaded:
      remove_body(slots_[index]);
      break;
    case sim::LeaveReason::Removed:
      drop_body(slots_[index]);
      break;
  }
  slots_[index] = Slot{};
  free_.push_back(index);
  by_id_.erase(id);
}

// ---- bodies ------------------------------------------------------------------------------------

void BodySystem::make_body(u32 index) {
  Slot& slot = slots_[index];
  if (!has_body_at(slot.tier)) return;
  const Refusal refusal = check_body(slot.params);
  if (refusal != Refusal::None) {
    refuse(slot, refusal);
    return;
  }
  if (!pose_ok(slot.seen)) {
    refuse(slot, Refusal::Pose);
    return;
  }
  physics::ShapeId shape;
  if (acquire_shape(slot.params, shape) != physics::Status::Ok) {
    refuse(slot, Refusal::Backend);
    return;
  }

  physics::BodyDesc desc;
  desc.shape = shape;
  desc.transform = pose_of(slot.seen);
  desc.motion = static_cast<physics::MotionType>(slot.params.motion);
  desc.layer = layer_of(slot.params.motion);
  desc.mass = slot.params.mass;
  desc.friction = slot.params.friction;
  desc.restitution = slot.params.restitution;
  desc.user_data = index;
  // One that is back from a far tier is as it left, and one whose record says it rests is asleep,
  // unless something since says otherwise (`Slot::awake`). Any other dynamic body is new to the
  // world and finds its own rest. A kinematic one is woken by its first move, and awake before it
  // would wake what lies on it.
  const bool rests = slot.absence == Absence::Away || slot.params.resting;
  const bool awake = slot.params.motion == BodyMotion::Dynamic && (slot.awake || !rests);
  desc.start_active = awake;
  const physics::Status status = physics_->create_body(desc, slot.body);
  if (status != physics::Status::Ok) {
    slot.body = physics::BodyId{};
    release_shape(slot.params);
    refuse(slot, status == physics::Status::LimitReached ? Refusal::Full : Refusal::Backend);
    return;
  }
  ++stats_.bodies;
  ++stats_.made;
  slot.absence = Absence::None;
  slot.moving = false;
  slot.awake = awake;
  if (awake) any_awake_ = true;
}

void BodySystem::drop_body(Slot& slot) {
  disturb(slot);
  remove_body(slot);
}

void BodySystem::remove_body(Slot& slot) {
  if (is_refused(slot.absence)) --stats_.refused;
  slot.absence = Absence::None;
  slot.moving = false;
  if (slot.body.is_null()) return;  // and `awake` stays: it is about the next one
  slot.awake = false;
  physics_->destroy_body(slot.body);
  slot.body = physics::BodyId{};
  release_shape(slot.params);
  --stats_.bodies;
  ++stats_.removed;
}

// The author moved the record: the body goes there at once and at rest, whatever its motion.
void BodySystem::place(Slot& slot, const world::Transform& transform) {
  if (!pose_ok(transform)) {
    drop_body(slot);
    slot.awake = true;  // mended, it is made again and not for the first time
    slot.seen = transform;
    refuse(slot, Refusal::Pose);
    return;
  }
  disturb(slot);
  slot.seen = transform;
  disturb(slot);
  const bool dynamic = slot.params.motion == BodyMotion::Dynamic;
  physics_->set_body_transform(slot.body, pose_of(transform), dynamic);
  physics_->set_body_velocities(slot.body, Vec3{}, Vec3{});
  slot.moving = false;
  slot.awake = dynamic;
  if (dynamic) any_awake_ = true;
}

void BodySystem::refuse(Slot& slot, Refusal refusal) {
  slot.absence = refusal == Refusal::Full ? Absence::Full : Absence::Refused;
  ++stats_.refused;
  const u32 bit = 1u << static_cast<u32>(refusal);
  if ((logged_refusals_ & bit) != 0) return;
  logged_refusals_ |= bit;
  ENGINE_LOG_WARN(log_bodies, "an entity gets no body; later ones for this reason are only counted",
                  log::field("reason", refusal_name(refusal)), log::field("entity", slot.id));
}

bool BodySystem::write_transform(Slot& slot, const physics::BodyTransform& pose) {
  world::Transform next;
  next.position = pose.position;
  next.orientation = pose.rotation;
  if (next == slot.seen) return false;
  const flecs::entity e = ecs::entity_for(sim_->world(), slot.id);
  if (!e.is_valid()) return false;
  world::Transform* transform = e.try_get_mut<world::Transform>();
  if (transform == nullptr) return false;
  *transform = next;
  // A write outside any system's query: marked, so that write-back's change tracking sees it.
  e.modified<world::Transform>();
  slot.seen = next;
  return true;
}

// `Body::resting` says whether the body rests, or, with no body, whether the next one starts at
// rest; write-back carries it to the record beside the place, so a world loaded from the record
// starts the body as this one left it. `Body::rest_place` says where, so that a record moved since
// is not taken to rest where it was moved to. Called wherever `awake` was decided, once `seen` is
// the place, and it writes only when the two differ: a body that lies still is not marked twice.
// One never made that nothing has happened to is as its record has it, which is how an author's
// word is kept.
void BodySystem::mark_rest(Slot& slot) {
  if (slot.params.motion != BodyMotion::Dynamic) return;
  if (slot.body.is_null() && !slot.awake && slot.absence != Absence::Away) return;
  const bool resting = !slot.awake;
  const u32 place = resting ? rest_place_of(slot.seen) : 0u;
  // A true mark that names no place is its author's, and true of this body: it stays as written.
  const bool named = slot.params.rest_place == place || slot.params.rest_place == 0;
  if (slot.params.resting == resting && named) return;
  const flecs::entity e = ecs::entity_for(sim_->world(), slot.id);
  Body* body = e.is_valid() ? e.try_get_mut<Body>() : nullptr;
  if (body == nullptr) return;
  body->resting = resting;
  body->rest_place = place;
  e.modified<Body>();
  slot.params.resting = resting;
  slot.params.rest_place = place;
}

// ---- shapes ------------------------------------------------------------------------------------

// Only the sizes the shape reads are in its key, so two spheres are one shape whatever their
// unread half extents say.
BodySystem::ShapeKey BodySystem::key_of(const Body& body) noexcept {
  Vec3 size;
  switch (body.shape) {
    case BodyShape::Box:
      size = body.half_extent;
      break;
    case BodyShape::Sphere:
      size.x = body.radius;
      break;
    case BodyShape::Capsule:
      size.x = body.radius;
      size.y = body.half_height;
      break;
  }
  const auto bits = [](f32 value) { return static_cast<u64>(std::bit_cast<u32>(value)); };
  return ShapeKey{(static_cast<u64>(body.shape) << 32) | bits(size.x),
                  (bits(size.y) << 32) | bits(size.z)};
}

// The radius of a sphere round the entity's origin that holds the shape whichever way it is turned.
f32 BodySystem::reach_of(const Body& body) noexcept {
  switch (body.shape) {
    case BodyShape::Box:
      return length(body.half_extent);
    case BodyShape::Sphere:
      return body.radius;
    case BodyShape::Capsule:
      return body.radius + body.half_height;
  }
  return 0.0f;
}

physics::Status BodySystem::acquire_shape(const Body& body, physics::ShapeId& out) {
  const ShapeKey key = key_of(body);
  if (SharedShape* held = shapes_.find_value(key)) {
    ++held->users;
    out = held->shape;
    return physics::Status::Ok;
  }
  SharedShape made;
  physics::Status status = physics::Status::Unsupported;
  switch (body.shape) {
    case BodyShape::Box:
      status = physics_->create_box(body.half_extent, made.shape);
      break;
    case BodyShape::Sphere:
      status = physics_->create_sphere(body.radius, made.shape);
      break;
    case BodyShape::Capsule:
      status = physics_->create_capsule(body.half_height, body.radius, made.shape);
      break;
  }
  if (status != physics::Status::Ok) return status;
  made.users = 1;
  shapes_.insert(key, made);
  out = made.shape;
  return physics::Status::Ok;
}

void BodySystem::release_shape(const Body& body) {
  const ShapeKey key = key_of(body);
  SharedShape* held = shapes_.find_value(key);
  if (held == nullptr || --held->users != 0) return;
  physics_->destroy_shape(held->shape);
  shapes_.erase(key);
}

// ---- waking what leaned on something -----------------------------------------------------------

// The backend does not wake a sleeping body when the one under it is removed or put elsewhere: a
// crate would hang in the air where its table was. So the place is remembered, and the next push
// wakes this system's own sleepers round it. It is for what happens to a thing, its record deleted
// or edited, and never for a change of tier or a tile let go; a body that is away, or was never
// near enough to be made, is deleted or moved all the same, and its load is still lying where it
// was. A refused one held nothing up. It is for the others: what an edit does to the thing itself
// is `follow`'s to say, so no thing answers its own.
void BodySystem::disturb(const Slot& slot) {
  if (is_refused(slot.absence)) return;
  Disturbance disturbance;
  disturbance.by = slot.id;
  disturbance.position = slot.seen.position;
  disturbance.reach = reach_of(slot.params);
  disturbed_.push_back(disturbance);
}

void BodySystem::wake_disturbed() {
  if (disturbed_.empty()) return;
  for (Slot& slot : slots_) {
    // With no body it matters to one that would come asleep: back from a far tier, or by its
    // record's word.
    const bool bodiless = slot.body.is_null();
    if (bodiless && slot.absence != Absence::Away && !slot.params.resting) continue;
    if (slot.awake || slot.params.motion != BodyMotion::Dynamic) continue;
    const f64 own = static_cast<f64>(reach_of(slot.params)) + k_wake_margin_m;
    for (const Disturbance& disturbance : disturbed_) {
      if (disturbance.by == slot.id) continue;
      const f64 reach = own + static_cast<f64>(disturbance.reach);
      if (length_squared(slot.seen.position - disturbance.position) > reach * reach) continue;
      slot.awake = true;
      if (bodiless) {  // there is nothing to wake yet: it comes awake, also after a load
        mark_rest(slot);
        break;
      }
      physics_->activate_body(slot.body);
      any_awake_ = true;
      ++stats_.woken;
      break;
    }
  }
  disturbed_.clear();
}

// ---- the tick ----------------------------------------------------------------------------------

void BodySystem::push_tick(sim::SystemContext& context, sim::Batch /*batch*/) {
  auto* self = static_cast<BodySystem*>(context.context);
  self->wake_disturbed();
  self->push_kinematics();
}

void BodySystem::step_tick(sim::SystemContext& context, sim::Batch /*batch*/) {
  auto* self = static_cast<BodySystem*>(context.context);
  // The entity world's step, not the physics world's own: one tick is one length of time for
  // everything in it, whatever `step_hz` the host gave the physics world.
  const physics::Status status = self->physics_->step(self->sim_->step_seconds());
  if (status == physics::Status::Ok) return;
  if (self->stats_.failed_steps++ == 0) {
    ENGINE_LOG_ERROR(log_bodies, "the physics world did not step; later ones are only counted",
                     log::field("status", physics::status_name(status)));
  }
}

void BodySystem::read_back_tick(sim::SystemContext& context, sim::Batch /*batch*/) {
  static_cast<BodySystem*>(context.context)->read_back();
}

void BodySystem::push_kinematics() {
  stats_.pushed = 0;
  const f32 seconds = sim_->step_seconds();
  for (Slot& slot : slots_) {
    if (slot.body.is_null() || slot.params.motion != BodyMotion::Kinematic) continue;
    const flecs::entity e = ecs::entity_for(sim_->world(), slot.id);
    const world::Transform* transform = e.is_valid() ? e.try_get<world::Transform>() : nullptr;
    if (transform == nullptr) continue;
    if (*transform != slot.seen) {
      if (!pose_ok(*transform)) {
        const world::Transform bad = *transform;
        drop_body(slot);
        slot.seen = bad;
        refuse(slot, Refusal::Pose);
        continue;
      }
      // Moved, not placed: the body has the velocity that gets it there within the step, which is
      // what lets it push.
      physics_->move_kinematic(slot.body, pose_of(*transform), seconds);
      slot.seen = *transform;
      slot.moving = true;
      ++stats_.pushed;
    } else if (slot.moving) {
      // It stopped. Its velocity would carry it on, and a second move to the same place would leave
      // it the rounding error of the first as a speed; so it is put exactly there, at rest.
      physics_->set_body_transform(slot.body, pose_of(slot.seen), false);
      physics_->set_body_velocities(slot.body, Vec3{}, Vec3{});
      slot.moving = false;
    }
  }
}

void BodySystem::read_back() {
  stats_.read = 0;
  stats_.written = 0;
  // A world at rest is one comparison, however many bodies lie in it.
  if (!any_awake_ && physics_->active_body_count() == 0) return;
  any_awake_ = false;
  for (Slot& slot : slots_) {
    if (slot.body.is_null() || slot.params.motion != BodyMotion::Dynamic) continue;
    const bool active = physics_->body_active(slot.body);
    if (!active && !slot.awake) continue;
    slot.awake = active;
    if (active) any_awake_ = true;
    physics::BodyTransform pose;
    if (physics_->body_transform(slot.body, pose)) {
      ++stats_.read;
      if (write_transform(slot, pose)) ++stats_.written;
    }
    mark_rest(slot);  // after the place, which the mark of one that fell asleep names
  }
}

}  // namespace engine::bodies

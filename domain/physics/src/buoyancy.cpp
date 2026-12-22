// Floating: the water's push on a body for one step (buoyancy.h; physics.md, "Floating").
//
// The backend measures, and the impulses are made here. Its own buoyancy call limits the drag to
// the body's present speed, so a body at rest in a river would never start; takes the whole body's
// frontal area however little of it is under; pushes against gravity and not square to the surface,
// so nothing would slide down a slope of water; and knows one plane.

#include "world_impl.h"

#include <domain/physics/buoyancy.h>

#include <Jolt/Geometry/Plane.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Collision/Shape/CompoundShape.h>
#include <Jolt/Physics/Collision/Shape/DecoratedShape.h>

#include <cmath>

namespace engine::physics {

namespace {

bool finite_vec(Vec3 v) noexcept {
  return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}
bool finite_place(WorldPos p) noexcept {
  return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
}
bool usable(f32 setting) noexcept { return std::isfinite(setting) && setting >= 0.0f; }

// Whether the backend measures this shape itself. Every other convex shape it measures by its
// bounding box, and a surface it cannot measure at all.
bool measured_exactly(const JPH::Shape* shape) {
  switch (shape->GetSubType()) {
    case JPH::EShapeSubType::Sphere:
    case JPH::EShapeSubType::Box:
    case JPH::EShapeSubType::ConvexHull: return true;
    case JPH::EShapeSubType::RotatedTranslated:
      return measured_exactly(static_cast<const JPH::DecoratedShape*>(shape)->GetInnerShape());
    case JPH::EShapeSubType::StaticCompound:
      for (const JPH::CompoundShape::SubShape& child :
           static_cast<const JPH::CompoundShape*>(shape)->GetSubShapes())
        if (!measured_exactly(child.mShape.GetPtr())) return false;
      return true;
    default: return false;
  }
}

// What of a shape is under a plane, in the frame both are given in.
struct Cut {
  JPH::Vec3 center = JPH::Vec3::sZero();  // of the volume under it
  f32 volume = 0.0f;
  f32 waterline = 0.0f;  // the area the plane cuts, 0 for a shape clear of it or wholly under
};

Cut cut_shape(const JPH::Shape& shape, const JPH::Mat44& frame, const JPH::Plane& surface) {
  Cut cut;
  f32 total = 0.0f;
  shape.GetSubmergedVolume(frame, JPH::Vec3::sOne(), surface, total, cut.volume, cut.center);
  if (!(cut.volume > 0.0f) || cut.volume >= total) return cut;
  // The area is how fast the volume grows with the water: measured again a hundredth of the shape's
  // height lower. Only the damping is read from it.
  const JPH::Vec3 up = frame.Multiply3x3Transposed(surface.GetNormal());
  const f32 drop = 0.01f * up.Abs().Dot(shape.GetLocalBounds().GetSize());
  f32 lower = 0.0f;
  JPH::Vec3 lower_center = JPH::Vec3::sZero();
  shape.GetSubmergedVolume(frame, JPH::Vec3::sOne(), surface.Offset(-drop), total, lower,
                           lower_center);
  if (cut.volume > lower) cut.waterline = (cut.volume - lower) / drop;
  return cut;
}

// An impulse at `arm` from the centre of mass. Given the arm and not the point, so that nothing is
// rounded on the way through a world position.
void push(JPH::Body& body, JPH::Vec3Arg arm, JPH::Vec3Arg impulse) {
  const JPH::MotionProperties& motion = *body.GetMotionProperties();
  const JPH::Vec3 turn =
      motion.MultiplyWorldSpaceInverseInertiaByVector(body.GetRotation(), arm.Cross(impulse));
  body.SetLinearVelocityClamped(motion.GetLinearVelocity() + impulse * motion.GetInverseMass());
  body.SetAngularVelocityClamped(motion.GetAngularVelocity() + turn);
}

// How much speed along `direction` a unit impulse along it gives the point at `arm`.
f32 inverse_mass_at(const JPH::Body& body, JPH::Vec3Arg arm, JPH::Vec3Arg direction) {
  const JPH::MotionProperties& motion = *body.GetMotionProperties();
  const JPH::Vec3 turn = arm.Cross(direction);
  return motion.GetInverseMass() +
         turn.Dot(motion.MultiplyWorldSpaceInverseInertiaByVector(body.GetRotation(), turn));
}

}  // namespace

bool World::add_impulse(BodyId body, Vec3 impulse, WorldPos point) {
  if (impl_ == nullptr) return false;
  const Impl::BodyEntry* entry = impl_->body_entry(body);
  if (entry == nullptr) return false;
  impl_->system.GetBodyInterface().AddImpulse(entry->id, to_jph(impulse), to_jph(point));
  return true;
}

Status World::apply_buoyancy(BodyId body, std::span<const WaterPiece> water,
                             const BuoyancySettings& settings, f32 dt_seconds, f32& submerged) {
  submerged = 0.0f;
  if (impl_ == nullptr || water.empty()) return Status::InvalidArgument;
  if (!(dt_seconds > 0.0f) || !std::isfinite(dt_seconds)) return Status::InvalidArgument;
  if (!usable(settings.density) || !usable(settings.drag) || !usable(settings.bob_damping) ||
      !usable(settings.rock_damping) || !usable(settings.rest_speed) ||
      !usable(settings.carry_speed))
    return Status::InvalidArgument;
  const Impl::BodyEntry* entry = impl_->body_entry(body);
  if (entry == nullptr) return Status::NotFound;
  JPH::BodyLockWrite lock(impl_->system.GetBodyLockInterfaceNoLock(), entry->id);
  if (!lock.Succeeded()) return Status::NotFound;
  JPH::Body& held = lock.GetBody();
  if (!held.IsDynamic()) return Status::Unsupported;

  const auto shape_of = [&](const WaterPiece& piece) {
    return piece.shape.is_null() ? held.GetShape() : impl_->shape_ptr(piece.shape);
  };
  // Every piece is checked before the first pushes, so a refused call has moved nothing.
  f32 whole = 0.0f;
  for (const WaterPiece& piece : water) {
    const f32 normal_squared = dot(piece.normal, piece.normal);
    if (!finite_place(piece.surface) || !finite_vec(piece.velocity) ||
        !std::isfinite(normal_squared) || !(normal_squared > 1.0e-12f))
      return Status::InvalidArgument;
    const JPH::Shape* shape = shape_of(piece);
    if (shape == nullptr) return Status::NotFound;
    if (!measured_exactly(shape)) return Status::Unsupported;
    whole += shape->GetVolume();
  }
  if (!(whole > 0.0f)) return Status::InvalidArgument;

  // A sleeping body is measured and left asleep. It came to rest on the water it last met, and only
  // the caller knows that the water has changed since (`activate_body`).
  const bool awake = held.IsActive();
  const JPH::MotionProperties& motion = *held.GetMotionProperties();
  const f32 inverse_mass = motion.GetInverseMass();
  const JPH::Vec3 gravity = impl_->system.GetGravity() * motion.GetGravityFactor();
  const JPH::Quat rotation = held.GetRotation();
  const JPH::RVec3 center_of_mass = held.GetCenterOfMassPosition();
  const JPH::Vec3 own_center = held.GetShape()->GetCenterOfMass();
  const JPH::Vec3 size = held.GetShape()->GetLocalBounds().GetSize();
  // As the last step left it, before this call pushes: the fastest any of the body moves, about.
  const f32 moving = held.GetLinearVelocity().Length() +
                     held.GetAngularVelocity().Length() * 0.5f * size.Length();

  // The resistances first, from the velocity the last step left, and the lift after them all: the
  // step has yet to take gravity's share off, and a drag that saw the lift would resist a body at
  // rest. Each resistance is divided by one plus itself over the mass it moves, so none reverses
  // what it resists, at any step length and however light the body.
  f32 under = 0.0f;
  f32 stiffness = 0.0f;  // newtons a metre of sinking
  f32 passing = 0.0f;    // the fastest any piece's water goes past it
  // The waters' velocities, each times the volume it holds.
  JPH::Vec3 flow = JPH::Vec3::sZero();
  JPH::Vec3 up = JPH::Vec3::sZero();
  JPH::Vec3 lift = JPH::Vec3::sZero();
  JPH::Vec3 lift_turn = JPH::Vec3::sZero();
  for (const WaterPiece& piece : water) {
    const JPH::Shape* shape = shape_of(piece);
    const JPH::Vec3 normal = to_jph(piece.normal).Normalized();
    // Relative to the body's centre of mass, as the backend measures, for precision far out.
    const JPH::Mat44 frame = JPH::Mat44::sRotationTranslation(
        rotation, rotation * (shape->GetCenterOfMass() - own_center));
    const JPH::Plane surface =
        JPH::Plane::sFromPointAndNormal(to_jph(piece.surface) - center_of_mass, normal);
    const Cut cut = cut_shape(*shape, frame, surface);
    under += cut.volume;
    if (!awake || !(cut.volume > 0.0f)) continue;

    const JPH::Vec3 velocity = to_jph(piece.velocity);
    flow += velocity * cut.volume;
    const JPH::Vec3 slip = velocity - held.GetPointVelocityCOM(cut.center);
    const f32 speed = slip.Length();
    if (speed > passing) passing = speed;
    if (speed > 1.0e-6f) {  // slower than that has no direction to speak of
      const JPH::Vec3 along = slip / speed;
      const JPH::Vec3 facing = rotation.InverseRotate(along).Abs();
      const f32 area = facing.GetX() * size.GetY() * size.GetZ() +
                       facing.GetY() * size.GetZ() * size.GetX() +
                       facing.GetZ() * size.GetX() * size.GetY();
      // The body's area by the share of the body this piece has under, so pieces in a row do not
      // each meet the flow end on.
      const f32 grip = 0.5f * settings.density * settings.drag * area * (cut.volume / whole) *
                       speed * dt_seconds;  // kg
      const f32 resisted = 1.0f + grip * inverse_mass_at(held, cut.center, along);
      push(held, cut.center, along * (grip * speed / resisted));
    }

    // The weight of a cubic metre of this water, along its surface's normal.
    const f32 against = -gravity.Dot(normal);
    if (!(against > 0.0f)) continue;
    const f32 weight = settings.density * against;
    const JPH::Vec3 raise = normal * (weight * cut.volume * dt_seconds);
    lift += raise;
    lift_turn += cut.center.Cross(raise);
    if (!(cut.waterline > 0.0f)) continue;

    // The piece bobs on its own waterline with its own share of the mass.
    const f32 piece_stiffness = weight * cut.waterline;
    const f32 piece_mass = shape->GetVolume() / whole / inverse_mass;
    const f32 grip =
        2.0f * settings.bob_damping * std::sqrt(piece_stiffness * piece_mass) * dt_seconds;  // kg
    const f32 rising = (held.GetPointVelocityCOM(cut.center) - velocity).Dot(normal);
    const f32 resisted = 1.0f + grip * inverse_mass_at(held, cut.center, normal);
    push(held, cut.center, normal * (-grip * rising / resisted));
    stiffness += piece_stiffness;
    up += normal * piece_stiffness;
  }

  if (stiffness > 0.0f) {
    // Rocking at the rate the body bobs at, whatever its inertia; the turn about the surface's
    // normal is left to the drag and to the body's own `angular_damping`.
    const JPH::Vec3 axis = up.Normalized();
    const JPH::Vec3 spin = held.GetAngularVelocity();
    const JPH::Vec3 rocking = spin - axis * spin.Dot(axis);
    const f32 share =
        2.0f * settings.rock_damping * std::sqrt(stiffness * inverse_mass) * dt_seconds;
    held.SetAngularVelocityClamped(spin - rocking * (share / (1.0f + share)));
  }
  if (awake && under > 0.0f) {
    // The backend's sleep test is of place alone and would stop a small bob or a slow roll halfway.
    const bool pulled = settings.carry_speed > 0.0f && passing > settings.carry_speed;
    if (moving > settings.rest_speed || pulled) held.ResetSleepTimer();
    JPH::Vec3 gained = lift * inverse_mass;
    // The step will multiply the velocity by one less `taken`, a pull towards rest in the world.
    // For the pull to be towards the water by the share it holds, that share of the water's
    // velocity times `taken` has to be there after the step, so it goes in divided by what the step
    // leaves. Still water adds nothing, and a damping that stops a body within the step leaves
    // nothing to add to.
    const f32 taken = motion.GetLinearDamping() * dt_seconds;
    const bool follows = settings.damping_follows_water && flow.LengthSq() > 0.0f;
    if (follows && taken > 0.0f && taken < 1.0f) {
      // The volume under over the most the body needs under: what floats it, or all of it if it
      // sinks. The volume alone is a half for a raft afloat, and the weight alone is under one for
      // a stone on the bottom, yet each moves through nothing but water.
      const f32 floats_whole = settings.density * whole * inverse_mass;
      const f32 needed = floats_whole > 1.0f ? whole / floats_whole : whole;
      const f32 share = under < needed ? under / needed : 1.0f;
      gained += flow * (share / under * (taken / (1.0f - taken)));
    }
    held.SetLinearVelocityClamped(held.GetLinearVelocity() + gained);
    held.SetAngularVelocityClamped(
        held.GetAngularVelocity() +
        motion.MultiplyWorldSpaceInverseInertiaByVector(rotation, lift_turn));
  }
  submerged = under < whole ? under / whole : 1.0f;
  return Status::Ok;
}

}  // namespace engine::physics

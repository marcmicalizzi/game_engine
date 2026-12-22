// Constraints between two rigid bodies, or between one and the world (constraints.h): checking a
// description, making the backend's joint from it, the lists that let a body's destruction find its
// own, and the motors. The solving is the backend's.

#include "world_impl.h"

#include <Jolt/Math/Trigonometry.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyLockInterface.h>
#include <Jolt/Physics/Collision/Shape/EmptyShape.h>
#include <Jolt/Physics/Constraints/ConeConstraint.h>
#include <Jolt/Physics/Constraints/DistanceConstraint.h>
#include <Jolt/Physics/Constraints/FixedConstraint.h>
#include <Jolt/Physics/Constraints/HingeConstraint.h>
#include <Jolt/Physics/Constraints/PointConstraint.h>
#include <Jolt/Physics/Constraints/SliderConstraint.h>
#include <Jolt/Physics/Constraints/SwingTwistConstraint.h>

#include <cmath>
#include <utility>

namespace engine::physics {

namespace {

// Shorter than this, an axis or a quaternion has no direction worth normalizing.
constexpr f32 k_min_length = 1.0e-6f;
// How much of a unit normal must stand square to its axis for the two to make a frame.
constexpr f32 k_min_square_part = 1.0e-3f;

bool all_finite(Vec3 v) noexcept {
  return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

bool all_finite(WorldPos p) noexcept {
  return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
}

// The unit axis and the unit normal square to it; false when the two make no frame.
bool make_frame(Vec3 axis, Vec3 normal, JPH::Vec3& out_axis, JPH::Vec3& out_normal) noexcept {
  if (!all_finite(axis) || !all_finite(normal)) return false;
  if (!(length(axis) > k_min_length) || !(length(normal) > k_min_length)) return false;
  const Vec3 unit_axis = normalize(axis);
  const Vec3 unit_normal = normalize(normal);
  const Vec3 square = unit_normal - unit_axis * dot(unit_normal, unit_axis);
  if (!(length(square) > k_min_square_part)) return false;
  out_axis = to_jph(unit_axis);
  out_normal = to_jph(normalize(square));
  return true;
}

// The x and y axes of a joint frame; false for a quaternion with no direction.
bool make_axes(Quat frame, JPH::Vec3& out_x, JPH::Vec3& out_y) noexcept {
  const f32 size = length(frame);
  if (!std::isfinite(size) || !(size > k_min_length)) return false;
  const JPH::Quat unit = to_jph(normalize(frame));
  out_x = unit * JPH::Vec3::sAxisX();
  out_y = unit * JPH::Vec3::sAxisY();
  return true;
}

bool motor_valid(const MotorDesc& motor) noexcept {
  switch (motor.mode) {
    case MotorMode::Off: return true;
    case MotorMode::Velocity: break;
    case MotorMode::Position:
      if (!std::isfinite(motor.frequency) || !(motor.frequency > 0.0f)) return false;
      if (!std::isfinite(motor.damping) || !(motor.damping >= 0.0f)) return false;
      break;
    default: return false;
  }
  return std::isfinite(motor.target) && std::isfinite(motor.max_force) && motor.max_force > 0.0f;
}

JPH::EMotorState motor_state(MotorMode mode) noexcept {
  switch (mode) {
    case MotorMode::Velocity: return JPH::EMotorState::Velocity;
    case MotorMode::Position: return JPH::EMotorState::Position;
    case MotorMode::Off: break;
  }
  return JPH::EMotorState::Off;
}

void drive_hinge(JPH::HingeConstraint& hinge, const MotorDesc& motor) {
  if (motor.mode != MotorMode::Off) {
    JPH::MotorSettings& settings = hinge.GetMotorSettings();
    settings.SetTorqueLimit(motor.max_force);
    if (motor.mode == MotorMode::Position) {
      settings.mSpringSettings.mFrequency = motor.frequency;
      settings.mSpringSettings.mDamping = motor.damping;
      hinge.SetTargetAngle(motor.target);
    } else {
      hinge.SetTargetAngularVelocity(motor.target);
    }
  }
  hinge.SetMotorState(motor_state(motor.mode));
}

void drive_slider(JPH::SliderConstraint& slider, const MotorDesc& motor) {
  if (motor.mode != MotorMode::Off) {
    JPH::MotorSettings& settings = slider.GetMotorSettings();
    settings.SetForceLimit(motor.max_force);
    if (motor.mode == MotorMode::Position) {
      settings.mSpringSettings.mFrequency = motor.frequency;
      settings.mSpringSettings.mDamping = motor.damping;
      slider.SetTargetPosition(motor.target);
    } else {
      slider.SetTargetVelocity(motor.target);
    }
  }
  slider.SetMotorState(motor_state(motor.mode));
}

// The motor about the twist axis alone; the backend's swing motor stays off.
void drive_twist(JPH::SwingTwistConstraint& joint, const MotorDesc& motor) {
  if (motor.mode != MotorMode::Off) {
    JPH::MotorSettings& settings = joint.GetTwistMotorSettings();
    settings.SetTorqueLimit(motor.max_force);
    if (motor.mode == MotorMode::Position) {
      settings.mSpringSettings.mFrequency = motor.frequency;
      settings.mSpringSettings.mDamping = motor.damping;
      // Clamped to the limits the joint has now.
      joint.SetTargetOrientationCS(JPH::Quat::sRotation(JPH::Vec3::sAxisX(), motor.target));
    } else {
      joint.SetTargetAngularVelocityCS(JPH::Vec3(motor.target, 0.0f, 0.0f));
    }
  }
  joint.SetTwistMotorState(motor_state(motor.mode));
}

JPH::HingeConstraint* as_hinge(JPH::TwoBodyConstraint* joint) noexcept {
  if (joint == nullptr || joint->GetSubType() != JPH::EConstraintSubType::Hinge) return nullptr;
  return static_cast<JPH::HingeConstraint*>(joint);
}

JPH::SliderConstraint* as_slider(JPH::TwoBodyConstraint* joint) noexcept {
  if (joint == nullptr || joint->GetSubType() != JPH::EConstraintSubType::Slider) return nullptr;
  return static_cast<JPH::SliderConstraint*>(joint);
}

JPH::SwingTwistConstraint* as_swing_twist(JPH::TwoBodyConstraint* joint) noexcept {
  if (joint == nullptr || joint->GetSubType() != JPH::EConstraintSubType::SwingTwist)
    return nullptr;
  return static_cast<JPH::SwingTwistConstraint*>(joint);
}

}  // namespace

// --- the table ------------------------------------------------------------------------------

ConstraintId& World::Impl::next_link(ConstraintId id, BodyId body) noexcept {
  ConstraintEntry* entry = constraints.get(id.handle);
  return entry->a == body ? entry->next_of_a : entry->next_of_b;
}

void World::Impl::link_constraint(BodyId body, ConstraintId id) noexcept {
  // Kept in handle order rather than prepended: a slot is reused, so the order things were made in
  // is not the order of their handles, and a body's destruction promises the second.
  ConstraintId* link = &constraints_of_body[body.handle.index];
  while (!link->is_null() && *link < id)
    link = &next_link(*link, body);
  next_link(id, body) = *link;
  *link = id;
}

void World::Impl::unlink_constraint(BodyId body, ConstraintId id) noexcept {
  ConstraintId* link = &constraints_of_body[body.handle.index];
  while (!link->is_null() && *link != id)
    link = &next_link(*link, body);
  if (!link->is_null()) *link = next_link(id, body);
}

void World::Impl::wake(BodyId body) {
  const BodyEntry* entry = body_entry(body);
  // The backend leaves a static body alone, and restarts an awake one's clock to sleep.
  if (entry != nullptr) system.GetBodyInterface().ActivateBody(entry->id);
}

void World::Impl::wake_ends(ConstraintId id) {
  const ConstraintEntry* entry = constraints.get(id.handle);
  if (entry == nullptr) return;
  wake(entry->a);
  wake(entry->b);
}

Status World::Impl::check_ends(const ConstraintEnds& ends, HeldPoints& out) {
  const BodyEntry* a = body_entry(ends.a);
  if (a == nullptr) return Status::NotFound;
  if (!all_finite(ends.anchor_a)) return Status::InvalidArgument;
  const JPH::BodyInterface& body_interface = system.GetBodyInterfaceNoLock();
  bool dynamic = body_interface.GetMotionType(a->id) == JPH::EMotionType::Dynamic;
  // The backend holds a point from the body's centre of mass; the description gives it in the frame
  // the shape's points are in, which `body_transform` answers for.
  out.a = to_jph(ends.anchor_a) - shape_ptr(a->shape)->GetCenterOfMass();

  if (ends.b.is_null()) {
    // The anchor's own body stands at the anchor.
    if (!all_finite(ends.world_anchor)) return Status::InvalidArgument;
    out.b = JPH::Vec3::sZero();
  } else {
    const BodyEntry* b = body_entry(ends.b);
    if (b == nullptr) return Status::NotFound;
    if (ends.a == ends.b || !all_finite(ends.anchor_b)) return Status::InvalidArgument;
    dynamic = dynamic || body_interface.GetMotionType(b->id) == JPH::EMotionType::Dynamic;
    out.b = to_jph(ends.anchor_b) - shape_ptr(b->shape)->GetCenterOfMass();
  }
  // Two bodies neither of which a constraint can move.
  if (!dynamic) return Status::Unsupported;
  // The one place a constraint is refused for want of room, so the count is every such refusal.
  if (constraints.size() >= options.max_constraints) {
    ++constraints_refused;
    return Status::LimitReached;
  }
  return Status::Ok;
}

Status World::Impl::add_constraint(const JPH::TwoBodyConstraintSettings& settings,
                                   const ConstraintEnds& ends, ConstraintId& out) {
  const JPH::BodyLockInterfaceNoLock& table = system.GetBodyLockInterfaceNoLock();
  JPH::Body* held = table.TryGetBody(body_entry(ends.a)->id);

  ConstraintEntry entry;
  entry.a = ends.a;
  entry.b = ends.b;
  JPH::Body* holder = nullptr;
  if (ends.b.is_null()) {
    if (anchor_shape.GetPtr() == nullptr) {
      JPH::EmptyShapeSettings empty;
      empty.SetEmbedded();
      const JPH::ShapeSettings::ShapeResult shape = empty.Create();
      if (shape.HasError()) return Status::BackendError;
      anchor_shape = shape.Get().GetPtr();
    }
    const JPH::BodyCreationSettings anchor(anchor_shape.GetPtr(), to_jph(ends.world_anchor),
                                           JPH::Quat::sIdentity(), JPH::EMotionType::Static,
                                           to_object_layer(Layer::Static));
    holder = system.GetBodyInterface().CreateBodyWithoutID(anchor);
    entry.world_anchor = holder;
  } else {
    holder = table.TryGetBody(body_entry(ends.b)->id);
  }
  if (held == nullptr || holder == nullptr) {
    if (entry.world_anchor != nullptr)
      system.GetBodyInterface().DestroyBodyWithoutID(entry.world_anchor);
    return Status::BackendError;
  }

  entry.joint = settings.Create(*holder, *held);
  system.AddConstraint(entry.joint.GetPtr());
  out = ConstraintId{constraints.insert(std::move(entry))};
  link_constraint(ends.a, out);
  if (!ends.b.is_null()) link_constraint(ends.b, out);
  return Status::Ok;
}

bool World::Impl::remove_constraint(ConstraintId id) {
  ConstraintEntry* entry = constraints.get(id.handle);
  if (entry == nullptr) return false;
  const BodyId a = entry->a;
  const BodyId b = entry->b;
  unlink_constraint(a, id);
  if (!b.is_null()) unlink_constraint(b, id);
  system.RemoveConstraint(entry->joint.GetPtr());
  // The joint before the body it points at.
  entry->joint = nullptr;
  if (entry->world_anchor != nullptr)
    system.GetBodyInterface().DestroyBodyWithoutID(entry->world_anchor);
  constraints.erase(id.handle);
  wake(a);
  wake(b);
  return true;
}

void World::Impl::remove_constraints_of(BodyId body) {
  if (!bodies.contains(body.handle)) return;
  // Each removal moves the head on to the next; a null head names no constraint and ends it.
  while (remove_constraint(constraints_of_body[body.handle.index])) {
  }
}

void World::Impl::remove_all_constraints() noexcept {
  for (ConstraintEntry& entry : constraints.values()) {
    system.RemoveConstraint(entry.joint.GetPtr());
    entry.joint = nullptr;
    if (entry.world_anchor != nullptr)
      system.GetBodyInterface().DestroyBodyWithoutID(entry.world_anchor);
  }
  constraints.clear();
}

// --- the world's calls ------------------------------------------------------------------------

Status World::create_constraint(const FixedConstraintDesc& desc, ConstraintId& out) {
  if (impl_ == nullptr) return Status::InvalidArgument;
  Impl::HeldPoints points;
  const Status status = impl_->check_ends(desc.ends, points);
  if (status != Status::Ok) return status;

  JPH::FixedConstraintSettings settings;
  settings.mSpace = JPH::EConstraintSpace::LocalToBodyCOM;
  settings.mEnabled = desc.enabled;
  settings.mPoint1 = JPH::RVec3(points.b);
  settings.mPoint2 = JPH::RVec3(points.a);
  if (!make_axes(desc.frame_b, settings.mAxisX1, settings.mAxisY1) ||
      !make_axes(desc.frame_a, settings.mAxisX2, settings.mAxisY2)) {
    return Status::InvalidArgument;
  }
  return impl_->add_constraint(settings, desc.ends, out);
}

Status World::create_constraint(const DistanceConstraintDesc& desc, ConstraintId& out) {
  if (impl_ == nullptr) return Status::InvalidArgument;
  Impl::HeldPoints points;
  const Status status = impl_->check_ends(desc.ends, points);
  if (status != Status::Ok) return status;
  // A negative length asks the backend to measure the bodies as they stand; here it is a mistake.
  if (!std::isfinite(desc.max_distance) || !(desc.min_distance >= 0.0f) ||
      !(desc.min_distance <= desc.max_distance)) {
    return Status::InvalidArgument;
  }

  JPH::DistanceConstraintSettings settings;
  settings.mSpace = JPH::EConstraintSpace::LocalToBodyCOM;
  settings.mEnabled = desc.enabled;
  settings.mPoint1 = JPH::RVec3(points.b);
  settings.mPoint2 = JPH::RVec3(points.a);
  settings.mMinDistance = desc.min_distance;
  settings.mMaxDistance = desc.max_distance;
  return impl_->add_constraint(settings, desc.ends, out);
}

Status World::create_constraint(const HingeConstraintDesc& desc, ConstraintId& out) {
  if (impl_ == nullptr) return Status::InvalidArgument;
  Impl::HeldPoints points;
  const Status status = impl_->check_ends(desc.ends, points);
  if (status != Status::Ok) return status;
  if (!(desc.min_angle >= -k_pi && desc.min_angle <= 0.0f) ||
      !(desc.max_angle >= 0.0f && desc.max_angle <= k_pi) || !(desc.min_angle < desc.max_angle) ||
      !motor_valid(desc.motor)) {
    return Status::InvalidArgument;
  }

  JPH::HingeConstraintSettings settings;
  settings.mSpace = JPH::EConstraintSpace::LocalToBodyCOM;
  settings.mEnabled = desc.enabled;
  settings.mPoint1 = JPH::RVec3(points.b);
  settings.mPoint2 = JPH::RVec3(points.a);
  if (!make_frame(desc.axis_b, desc.normal_b, settings.mHingeAxis1, settings.mNormalAxis1) ||
      !make_frame(desc.axis_a, desc.normal_a, settings.mHingeAxis2, settings.mNormalAxis2)) {
    return Status::InvalidArgument;
  }
  settings.mLimitsMin = desc.min_angle;
  settings.mLimitsMax = desc.max_angle;
  const Status added = impl_->add_constraint(settings, desc.ends, out);
  if (added != Status::Ok) return added;
  if (JPH::HingeConstraint* hinge = as_hinge(impl_->joint_of(out)); hinge != nullptr)
    drive_hinge(*hinge, desc.motor);
  return Status::Ok;
}

Status World::create_constraint(const SliderConstraintDesc& desc, ConstraintId& out) {
  if (impl_ == nullptr) return Status::InvalidArgument;
  Impl::HeldPoints points;
  const Status status = impl_->check_ends(desc.ends, points);
  if (status != Status::Ok) return status;
  // `k_slider_free` is the backend's own "no limit", so an infinite end is not one.
  if (!std::isfinite(desc.min_offset) || !std::isfinite(desc.max_offset) ||
      !(desc.min_offset <= 0.0f) || !(desc.max_offset >= 0.0f) ||
      !(desc.min_offset < desc.max_offset) || !motor_valid(desc.motor)) {
    return Status::InvalidArgument;
  }

  JPH::SliderConstraintSettings settings;
  settings.mSpace = JPH::EConstraintSpace::LocalToBodyCOM;
  settings.mEnabled = desc.enabled;
  settings.mPoint1 = JPH::RVec3(points.b);
  settings.mPoint2 = JPH::RVec3(points.a);
  if (!make_frame(desc.axis_b, desc.normal_b, settings.mSliderAxis1, settings.mNormalAxis1) ||
      !make_frame(desc.axis_a, desc.normal_a, settings.mSliderAxis2, settings.mNormalAxis2)) {
    return Status::InvalidArgument;
  }
  settings.mLimitsMin = desc.min_offset;
  settings.mLimitsMax = desc.max_offset;
  const Status added = impl_->add_constraint(settings, desc.ends, out);
  if (added != Status::Ok) return added;
  if (JPH::SliderConstraint* slider = as_slider(impl_->joint_of(out)); slider != nullptr)
    drive_slider(*slider, desc.motor);
  return Status::Ok;
}

Status World::create_constraint(const PointConstraintDesc& desc, ConstraintId& out) {
  if (impl_ == nullptr) return Status::InvalidArgument;
  Impl::HeldPoints points;
  const Status status = impl_->check_ends(desc.ends, points);
  if (status != Status::Ok) return status;

  JPH::PointConstraintSettings settings;
  settings.mSpace = JPH::EConstraintSpace::LocalToBodyCOM;
  settings.mEnabled = desc.enabled;
  settings.mPoint1 = JPH::RVec3(points.b);
  settings.mPoint2 = JPH::RVec3(points.a);
  return impl_->add_constraint(settings, desc.ends, out);
}

Status World::create_constraint(const ConeConstraintDesc& desc, ConstraintId& out) {
  if (impl_ == nullptr) return Status::InvalidArgument;
  Impl::HeldPoints points;
  const Status status = impl_->check_ends(desc.ends, points);
  if (status != Status::Ok) return status;
  // Zero is refused and not a lock: the backend measures the lean by its cosine, which has no slope
  // there, so it could not hold one.
  if (!(desc.half_angle > 0.0f && desc.half_angle <= k_pi)) return Status::InvalidArgument;
  if (!all_finite(desc.axis_a) || !(length(desc.axis_a) > k_min_length) ||
      !all_finite(desc.axis_b) || !(length(desc.axis_b) > k_min_length)) {
    return Status::InvalidArgument;
  }

  JPH::ConeConstraintSettings settings;
  settings.mSpace = JPH::EConstraintSpace::LocalToBodyCOM;
  settings.mEnabled = desc.enabled;
  settings.mPoint1 = JPH::RVec3(points.b);
  settings.mPoint2 = JPH::RVec3(points.a);
  settings.mTwistAxis1 = to_jph(normalize(desc.axis_b));
  settings.mTwistAxis2 = to_jph(normalize(desc.axis_a));
  settings.mHalfConeAngle = desc.half_angle;
  return impl_->add_constraint(settings, desc.ends, out);
}

Status World::create_constraint(const SwingTwistConstraintDesc& desc, ConstraintId& out) {
  if (impl_ == nullptr) return Status::InvalidArgument;
  Impl::HeldPoints points;
  const Status status = impl_->check_ends(desc.ends, points);
  if (status != Status::Ok) return status;
  if (!(desc.swing_to_normal >= 0.0f && desc.swing_to_normal <= k_pi) ||
      !(desc.swing_to_side >= 0.0f && desc.swing_to_side <= k_pi) ||
      !(desc.min_twist >= -k_pi && desc.min_twist <= 0.0f) ||
      !(desc.max_twist >= 0.0f && desc.max_twist <= k_pi) || !motor_valid(desc.twist_motor)) {
    return Status::InvalidArgument;
  }

  JPH::SwingTwistConstraintSettings settings;
  settings.mSpace = JPH::EConstraintSpace::LocalToBodyCOM;
  settings.mEnabled = desc.enabled;
  settings.mPosition1 = JPH::RVec3(points.b);
  settings.mPosition2 = JPH::RVec3(points.a);
  if (!make_frame(desc.axis_b, desc.normal_b, settings.mTwistAxis1, settings.mPlaneAxis1) ||
      !make_frame(desc.axis_a, desc.normal_a, settings.mTwistAxis2, settings.mPlaneAxis2)) {
    return Status::InvalidArgument;
  }
  settings.mSwingType = JPH::ESwingType::Cone;
  // The backend's plane is the one the axis leans in when it leans towards the normal.
  settings.mPlaneHalfConeAngle = desc.swing_to_normal;
  settings.mNormalHalfConeAngle = desc.swing_to_side;
  settings.mTwistMinAngle = desc.min_twist;
  settings.mTwistMaxAngle = desc.max_twist;
  const Status added = impl_->add_constraint(settings, desc.ends, out);
  if (added != Status::Ok) return added;
  if (JPH::SwingTwistConstraint* joint = as_swing_twist(impl_->joint_of(out)); joint != nullptr)
    drive_twist(*joint, desc.twist_motor);
  return Status::Ok;
}

bool World::destroy_constraint(ConstraintId constraint) {
  return impl_ != nullptr && impl_->remove_constraint(constraint);
}

bool World::contains(ConstraintId constraint) const noexcept {
  return impl_ != nullptr && impl_->constraints.contains(constraint.handle);
}

u32 World::constraint_count() const noexcept {
  return impl_ != nullptr ? impl_->constraints.size() : 0;
}

bool World::set_constraint_enabled(ConstraintId constraint, bool enabled) {
  if (impl_ == nullptr) return false;
  JPH::TwoBodyConstraint* joint = impl_->joint_of(constraint);
  if (joint == nullptr) return false;
  if (joint->GetEnabled() == enabled) return true;
  // The impulses it last held with belong to where the bodies were then.
  if (enabled) joint->ResetWarmStart();
  joint->SetEnabled(enabled);
  impl_->wake_ends(constraint);
  return true;
}

Status World::set_motor(ConstraintId constraint, const MotorDesc& motor) {
  if (impl_ == nullptr) return Status::InvalidArgument;
  JPH::TwoBodyConstraint* joint = impl_->joint_of(constraint);
  if (joint == nullptr) return Status::NotFound;
  JPH::HingeConstraint* hinge = as_hinge(joint);
  JPH::SliderConstraint* slider = as_slider(joint);
  JPH::SwingTwistConstraint* swing_twist = as_swing_twist(joint);
  if (hinge == nullptr && slider == nullptr && swing_twist == nullptr) return Status::Unsupported;
  if (!motor_valid(motor)) return Status::InvalidArgument;
  if (hinge != nullptr) drive_hinge(*hinge, motor);
  if (slider != nullptr) drive_slider(*slider, motor);
  if (swing_twist != nullptr) drive_twist(*swing_twist, motor);
  impl_->wake_ends(constraint);
  return Status::Ok;
}

bool World::hinge_angle(ConstraintId constraint, f32& out) const {
  if (impl_ == nullptr) return false;
  const JPH::HingeConstraint* hinge = as_hinge(impl_->joint_of(constraint));
  if (hinge == nullptr) return false;
  out = hinge->GetCurrentAngle();
  return true;
}

bool World::slider_offset(ConstraintId constraint, f32& out) const {
  if (impl_ == nullptr) return false;
  const JPH::SliderConstraint* slider = as_slider(impl_->joint_of(constraint));
  if (slider == nullptr) return false;
  out = slider->GetCurrentPosition();
  return true;
}

bool World::swing_twist_angles(ConstraintId constraint, f32& swing, f32& twist) const {
  if (impl_ == nullptr) return false;
  const JPH::SwingTwistConstraint* joint = as_swing_twist(impl_->joint_of(constraint));
  if (joint == nullptr) return false;
  JPH::Quat lean;
  JPH::Quat turn;
  joint->GetRotationInConstraintSpace().GetSwingTwist(lean, turn);
  // By the backend's own arctangent, which is the same on every compiler. The lean's w is never
  // negative, so its angle is in [0, pi].
  swing = 2.0f * JPH::ATan2(lean.GetXYZ().Length(), lean.GetW());
  twist = turn.GetRotationAngle(JPH::Vec3::sAxisX());
  return true;
}

}  // namespace engine::physics

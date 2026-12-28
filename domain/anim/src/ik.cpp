// Analytic two-bone IK (roadmap S34's first stage). The header says what it promises;
// docs/subsystems/anim.md, "Two-bone IK", has the derivation. What is worth saying here is why
// each line is written the way it is, because every one of them decides a bit that the pinned
// sweep in `ik_tests.cpp` holds every compiler to.
//
// The arithmetic is +, -, *, / and `std::sqrt` only. No angle is ever formed, so there is no
// `acos`, `sin` or `cos` to disagree between C libraries, and with floating-point contraction off
// for the tree (ADR-0035) an expression here is the same sequence of rounded operations on every
// toolchain.
#include <domain/anim/ik.h>

#include <cmath>
#include <limits>

namespace engine::anim {

namespace {

constexpr f32 k_inf = std::numeric_limits<f32>::infinity();

// Under this fraction of the limb's reach a length is treated as nothing: a target this near the
// root has no direction worth dividing by. It is about eight f32 steps of the reach, a quarter of
// the 32 the solve is held to (anim.md, "The f32 bound"), so the end is as near the target as the
// bound promises whichever direction is used.
constexpr f32 k_tiny_of_reach = 1.0e-6f;

// The square of the shortest pole that is read, 1e-15 long. The perpendicular part's square can be
// `k_two_bone_pole_parallel_sine` squared (1e-6) under the pole's own, and 1e-36 is still a normal
// f32 where the square of anything much shorter is not: a denormal keeps a few bits, the side
// divided by its root would not be a unit vector, and the end would miss a target it said it
// reached.
constexpr f32 k_shortest_pole2 = 1.0e-30f;

// A position, a rotation and one uniform scale: what a joint's ancestors amount to when every
// scale above it is uniform, which is the solver's stated assumption. It composes in closed form
// (a `Mat4` chain does not give its rotation back without a decomposition).
struct Frame {
  Vec3 position{};
  Quat rotation = Quat::identity();
  f32 scale = 1.0f;
};

// The model-space frame of `joint` (which may be `k_no_joint`: the identity), by walking up.
// Each step puts one more ancestor on the left: frame = local(j) * frame. A parent is before its
// child in a valid skeleton; the walk stops at the first parent that is not, so a skeleton nobody
// validated costs a wrong frame and not a loop that never ends.
inline Frame frame_of(const i32* parents, const Vec3* translation, const Quat* rotation,
                      const Vec3* scale, i32 joint) noexcept {
  Frame f;
  i32 j = joint;
  while (j >= 0) {
    f.position = translation[j] + rotate(rotation[j], f.position * scale[j].x);
    f.rotation = rotation[j] * f.rotation;
    f.scale = scale[j].x * f.scale;
    const i32 next = parents[j];
    j = next < j ? next : k_no_joint;
  }
  return f;
}

// A unit vector perpendicular to the unit vector `n`: toward the model axis `n` is least along,
// which is the axis whose perpendicular part is longest and so best conditioned. Ties go to x,
// then y, so it is a function of `n` alone.
inline Vec3 perpendicular(Vec3 n) noexcept {
  const Vec3 m = abs(n);
  Vec3 axis = Vec3{0.0f, 0.0f, 1.0f};
  if (m.x <= m.y && m.x <= m.z) {
    axis = Vec3{1.0f, 0.0f, 0.0f};
  } else if (m.y <= m.z) {
    axis = Vec3{0.0f, 1.0f, 0.0f};
  }
  const f32 axis_along = dot(n, axis);  // one call a statement: see `arc`
  const Vec3 p = axis - n * axis_along;
  const f32 p2 = dot(p, p);
  return p / std::sqrt(p2);
}

// The shortest-arc rotation taking unit `from` to unit `to`, for two directions that are not
// near opposite: (from x to, 1 + from . to), normalized. This is the half-angle quaternion with
// no angle formed: its vector part is sin(a) along the axis and its scalar 1 + cos(a), which is
// 2 cos(a/2) times (sin(a/2) axis, cos(a/2)).
inline Quat arc_near(Vec3 from, Vec3 to) noexcept {
  const Vec3 c = cross(from, to);
  const f32 w = 1.0f + dot(from, to);
  const f32 inv = 1.0f / std::sqrt(dot(c, c) + w * w);
  return Quat{c.x * inv, c.y * inv, c.z * inv, w * inv};
}

// The same for any two unit directions. Near opposite, (cross, 1 + dot) is two small numbers
// each a difference of large ones, and the rotation it normalizes to misses `to` by eps over the
// angle left to pi. So past 0.75 short of opposite the arc is made in two well-conditioned
// halves through `mid`, the unit vector in the plane of the two, perpendicular to `from` on
// `to`'s side: both halves turn about the same axis the whole arc does, so the product is still
// the shortest arc, and an error in `mid` (it is ill-conditioned exactly where the whole arc is)
// changes only the roll the pair agrees on, never where `from` lands. Exactly opposite, the plane
// is not defined and `perpendicular` names one.
inline Quat arc(Vec3 from, Vec3 to) noexcept {
  const f32 d = dot(from, to);
  if (d > -0.75f) return arc_near(from, to);
  const Vec3 side = to - from * d;
  const f32 s2 = dot(side, side);
  const Vec3 mid = s2 > 1.0e-12f ? side / std::sqrt(s2) : perpendicular(from);
  // One call a statement, here and wherever this file hands one vector or quaternion to two calls:
  // MSVC at /O2 can leave the second by-value copy unwritten when both calls are in one expression
  // of an inlined function (docs/experiments/msvc-ob2-avx2-miscompile.md; what searches for it is
  // docs/ci/what-to-run.md, "The miscompile scan").
  const Quat second_half = arc_near(mid, to);
  const Quat first_half = arc_near(from, mid);
  return second_half * first_half;
}

// `q` or `-q`, whichever is on `like`'s side: the same rotation, written so that a caller that
// blends or compares the solved pose against the one it passed in is on the short arc.
inline Quat same_side(Quat q, Quat like) noexcept {
  const f32 side = dot(q, like);  // one call a statement: see `arc`
  return side < 0.0f ? -q : q;
}

inline TwoBoneResult refused(TwoBoneStatus status) noexcept {
  TwoBoneResult r;
  r.status = status;
  return r;
}

bool chain_fits(const Skeleton& skeleton, const TwoBoneChain& chain) noexcept {
  const i32 n = static_cast<i32>(skeleton.joint_count());
  if (chain.root < 0 || chain.root >= n) return false;
  if (chain.mid < 0 || chain.mid >= n) return false;
  if (chain.end < 0 || chain.end >= n) return false;
  if (skeleton.parents[static_cast<u32>(chain.root)] >= chain.root) return false;
  if (skeleton.parents[static_cast<u32>(chain.mid)] != chain.root) return false;
  if (skeleton.parents[static_cast<u32>(chain.end)] != chain.mid) return false;
  return chain.end_rotation == TwoBoneEnd::KeepLocal || chain.end_rotation == TwoBoneEnd::KeepModel;
}

// One solve. `translation`, `rotation` and `scale` are one pose's channels; `above` is the model
// frame of the root's parent. The chain has been checked.
TwoBoneResult solve(const Vec3* translation, Quat* rotation, const Vec3* scale,
                    const TwoBoneChain& chain, Vec3 target, Vec3 pole,
                    const Frame& above) noexcept {
  const i32 root = chain.root;
  const i32 mid = chain.mid;
  const i32 end = chain.end;

  // Where the limb is: the root's place, and the two bones as model-space vectors.
  const Vec3 origin = above.position + rotate(above.rotation, translation[root] * above.scale);
  const Quat root_model = above.rotation * rotation[root];
  const f32 root_scale = above.scale * scale[root].x;
  const Vec3 upper = rotate(root_model, translation[mid] * root_scale);
  const Quat mid_model = root_model * rotation[mid];
  const f32 mid_scale = root_scale * scale[mid].x;
  const Vec3 lower = rotate(mid_model, translation[end] * mid_scale);

  // The lengths are the pose's own: a local translation's length times the uniform scale above
  // it, not the rotated vector's, so two bones the pose makes equal are equal here whatever their
  // rotations rounded to, and a limb of equal bones has a fold of exactly zero. A scale that is
  // zero or negative above a bone gives a length that is not positive, which is refused below.
  const f32 l1 = std::sqrt(dot(translation[mid], translation[mid])) * root_scale;
  const f32 l2 = std::sqrt(dot(translation[end], translation[end])) * mid_scale;
  const f32 reach = l1 + l2;
  const Vec3 to_target = target - origin;
  const f32 dist = std::sqrt(dot(to_target, to_target));
  // Written so a NaN in a length, in a frame above the limb or in the target fails it: a comparison
  // with a NaN is false. The reach is tested by twice its square because the triangle below is
  // made of products no larger than that, and a finite reach past about 1e19 (a scale does it)
  // would turn them into infinities and the answer into a NaN.
  if (!(l1 > 0.0f && l2 > 0.0f && 2.0f * reach * reach < k_inf && dist < k_inf)) {
    return refused(TwoBoneStatus::DegenerateLimb);
  }
  const Vec3 upper_dir = upper / l1;
  const Vec3 lower_dir = lower / l2;

  // The reach clamp: the one place the answer is not the target. `r` is how far from the root the
  // end will be; the bones do not stretch, so it is held between the fold and the reach.
  const f32 fold = l1 > l2 ? l1 - l2 : l2 - l1;
  TwoBoneResult result;
  f32 r = dist;
  if (dist > reach) {
    r = reach;
    result.status = TwoBoneStatus::TooFar;
    result.shortfall = dist - reach;
  } else if (dist < fold) {
    r = fold;
    result.status = TwoBoneStatus::TooClose;
    result.shortfall = fold - dist;
  }

  // The line the triangle stands on. A target on the root itself has no direction; the line is
  // then the upper bone's own, which moves the limb least.
  const f32 tiny = k_tiny_of_reach * reach;
  const Vec3 line = dist > tiny ? to_target / dist : upper_dir;

  // The bend side: the pole's part perpendicular to the line, or the fallback the header states.
  const f32 pole_along = dot(pole, line);  // one call a statement: see `arc`
  Vec3 side = pole - line * pole_along;
  f32 side2 = dot(side, side);
  const f32 pole2 = dot(pole, pole);
  const f32 sine2 = k_two_bone_pole_parallel_sine * k_two_bone_pole_parallel_sine;
  // Both squares are tested against infinity: rounding can put the part's a step above the pole's
  // own, and a finite `pole2` beside an infinite `side2` would divide the side down to zero.
  if (!(side2 > sine2 * pole2 && side2 < k_inf && pole2 > k_shortest_pole2 && pole2 < k_inf)) {
    result.pole_fallback = true;
    const f32 upper_along = dot(upper_dir, line);
    side = upper_dir - line * upper_along;
    side2 = dot(side, side);
    if (!(side2 > sine2)) {
      side = perpendicular(line);
      side2 = 1.0f;
    }
  }
  side = side / std::sqrt(side2);

  // The triangle, by the law of cosines with no cosine taken. The middle joint is `along` down
  // the line from the root and `off` to the side:
  //   along = (l1^2 - l2^2 + r^2) / 2r        (l1 cos of the angle at the root)
  //   off   = sqrt((R^2 - r^2)(r^2 - F^2)) / 2r,  R = l1 + l2, F = |l1 - l2|
  // `off` is twice Heron's area over the base, factored: each bracket is a difference taken once,
  // so it is exactly zero at the two limits (where `r` was *assigned* R or F), and beside them it
  // is off by no more than R's or F's own rounding, where l1^2 - along^2 would lose the digits of
  // two squares as well (anim.md, "The triangle", has the source). Two roots rather than one keep
  // the product in range.
  f32 along = 0.0f;
  f32 off = l1;
  if (r > tiny) {
    along = ((l1 - l2) * reach + r * r) / (2.0f * r);
    off = std::sqrt((reach - r) * (reach + r)) * std::sqrt((r - fold) * (r + fold)) / (2.0f * r);
  }
  const Vec3 upper_want = (line * along + side * off) / l1;
  const Vec3 lower_want = (line * (r - along) - side * off) / l2;

  // Swing each bone from where the pose has it to where the triangle wants it. The lower bone has
  // already been carried by the upper's swing when its own is measured.
  const Quat swing_upper = arc(upper_dir, upper_want);
  const Quat swing_lower = arc(rotate(swing_upper, lower_dir), lower_want);

  // Back to local rotations. A joint's model rotation is its parent's times its local, so the
  // local that gives a wanted model rotation is the parent's conjugate times it.
  const Quat new_root_model = swing_upper * root_model;
  const Quat new_mid_model = swing_lower * (new_root_model * rotation[mid]);
  const Quat new_root = normalize(conjugate(above.rotation) * new_root_model);
  const Quat new_mid = normalize(conjugate(new_root_model) * new_mid_model);
  if (chain.end_rotation == TwoBoneEnd::KeepModel) {
    const Quat end_model = mid_model * rotation[end];
    const Quat new_end = normalize(conjugate(new_mid_model) * end_model);
    rotation[end] = same_side(new_end, rotation[end]);
  }
  rotation[root] = same_side(new_root, rotation[root]);
  rotation[mid] = same_side(new_mid, rotation[mid]);
  return result;
}

struct LimbRoles {
  const char* name;
  StandardJoint root;
  StandardJoint mid;
  StandardJoint end;
};

constexpr LimbRoles k_limbs[static_cast<u32>(Limb::Count)] = {
    {"LeftArm", StandardJoint::LeftUpperArm, StandardJoint::LeftLowerArm, StandardJoint::LeftHand},
    {"RightArm", StandardJoint::RightUpperArm, StandardJoint::RightLowerArm,
     StandardJoint::RightHand},
    {"LeftLeg", StandardJoint::LeftUpperLeg, StandardJoint::LeftLowerLeg, StandardJoint::LeftFoot},
    {"RightLeg", StandardJoint::RightUpperLeg, StandardJoint::RightLowerLeg,
     StandardJoint::RightFoot},
};

void say(std::string* error, const char* limb, const char* what, StandardJoint role,
         const char* tail = "") {
  if (error == nullptr) return;
  *error = std::string(limb) + ": " + what + standard_joint_name(role) + tail;
}

}  // namespace

TwoBoneResult solve_two_bone(const Skeleton& skeleton, PoseView pose, const TwoBoneChain& chain,
                             Vec3 target, Vec3 pole) noexcept {
  if (!pose.consistent() || pose.joint_count() != skeleton.joint_count() ||
      !chain_fits(skeleton, chain)) {
    return refused(TwoBoneStatus::InvalidChain);
  }
  const Frame above =
      frame_of(skeleton.parents.data(), pose.translation.data(), pose.rotation.data(),
               pose.scale.data(), skeleton.parents[static_cast<u32>(chain.root)]);
  return solve(pose.translation.data(), pose.rotation.data(), pose.scale.data(), chain, target,
               pole, above);
}

bool solve_two_bone_batch(const Skeleton& skeleton, std::span<const TwoBoneChain> chains,
                          std::span<const TwoBoneTarget> targets, PoseView poses,
                          std::span<TwoBoneResult> results) noexcept {
  const usize joints = skeleton.joint_count();
  if (joints == 0 || !poses.consistent() || poses.rotation.size() % joints != 0) return false;
  const usize pose_count = poses.rotation.size() / joints;
  const usize chain_count = chains.size();
  if (targets.size() != pose_count * chain_count || results.size() != targets.size()) return false;

  const i32* parents = skeleton.parents.data();
  const TwoBoneTarget* target = targets.data();
  TwoBoneResult* result = results.data();
  for (usize p = 0; p < pose_count; ++p) {
    const Vec3* translation = poses.translation.data() + p * joints;
    Quat* rotation = poses.rotation.data() + p * joints;
    const Vec3* scale = poses.scale.data() + p * joints;
    // Two limbs that hang off one joint (the legs off the hips) share the frame above them. It
    // is kept only from one chain to the next: every chain solved while it is held has that
    // joint as its root's parent, so writes only below it.
    i32 above_joint = k_no_joint - 1;
    Frame above;
    for (usize c = 0; c < chain_count; ++c, ++target, ++result) {
      const TwoBoneChain& chain = chains[c];
      // Per solve rather than once per chain, because remembering the answer would need storage
      // sized by the chain count. It is six compares on the skeleton's data, the same way for
      // every pose.
      if (!chain_fits(skeleton, chain)) {
        *result = refused(TwoBoneStatus::InvalidChain);
        continue;
      }
      const i32 parent = parents[chain.root];
      if (parent != above_joint) {
        above = frame_of(parents, translation, rotation, scale, parent);
        above_joint = parent;
      }
      *result = solve(translation, rotation, scale, chain, target->position, target->pole, above);
    }
  }
  return true;
}

const char* limb_name(Limb limb) noexcept {
  const u32 index = static_cast<u32>(limb);
  return index < static_cast<u32>(Limb::Count) ? k_limbs[index].name : "";
}

bool limb_chain(const Skeleton& skeleton, const JointMapping& mapping, Limb limb,
                TwoBoneEnd end_rotation, TwoBoneChain& out, std::string* error) {
  const u32 index = static_cast<u32>(limb);
  if (index >= static_cast<u32>(Limb::Count)) {
    if (error != nullptr) *error = "not a limb";
    return false;
  }
  const LimbRoles& roles = k_limbs[index];
  const StandardJoint role[3] = {roles.root, roles.mid, roles.end};
  i32 joint[3] = {k_no_joint, k_no_joint, k_no_joint};
  const i32 count = static_cast<i32>(skeleton.joint_count());
  for (u32 i = 0; i < 3; ++i) {
    joint[i] = mapping[role[i]];
    if (joint[i] < 0 || joint[i] >= count) {
      say(error, roles.name, "the mapping has no joint of this skeleton for ", role[i]);
      return false;
    }
  }
  for (u32 i = 1; i < 3; ++i) {
    if (skeleton.parents[static_cast<u32>(joint[i])] != joint[i - 1]) {
      say(error, roles.name, "the joint mapped to ", role[i],
          " is not the child of the role above it (a twist joint between them is not solved)");
      return false;
    }
  }
  TwoBoneChain chain{joint[0], joint[1], joint[2], end_rotation};
  if (!chain_fits(skeleton, chain)) {
    say(error, roles.name, "the chain does not fit the skeleton at ", role[0]);
    return false;
  }
  out = chain;
  return true;
}

TwoBoneResult solve_limb(const Skeleton& skeleton, const JointMapping& mapping, Limb limb,
                         PoseView pose, Vec3 target, Vec3 pole, TwoBoneEnd end_rotation,
                         std::string* error) {
  TwoBoneChain chain;
  if (!limb_chain(skeleton, mapping, limb, end_rotation, chain, error)) {
    return refused(TwoBoneStatus::InvalidChain);
  }
  return solve_two_bone(skeleton, pose, chain, target, pole);
}

}  // namespace engine::anim

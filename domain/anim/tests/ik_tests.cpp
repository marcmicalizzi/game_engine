// Analytic two-bone IK (roadmap S34's first stage). Every case says what would make it fail.
//
// The checks do not use the solver's own arithmetic to judge it: where a joint ended up is read
// from `local_to_model`, the module's `Mat4` composition, which shares no line with the solver's
// quaternion frames. The fixtures are built from a seeded SplitMix64 (`tests/support`) by integer
// arithmetic and a square root, with no call into the C library's trigonometry, so the pinned
// sweep's inputs are the same bits on every toolchain; the cases that want an angle (the pole
// turned about the line) may use one, because they pin no bits.
#include <domain/anim/ik.h>
#include <domain/anim/skeleton.h>
#include <domain/anim/standard_skeleton.h>

#include <doctest/doctest.h>

#include <cmath>
#include <cstring>
#include <fuzz_harness.h>
#include <initializer_list>
#include <limits>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::anim;

namespace {

using engine::test::fuzz::Rng;

constexpr f32 k_eps = 1.1920929e-7f;  // 2^-23, f32's spacing at 1

// The f32 bound every "the joint is on the point" check uses, derived and then measured.
//
// A model-space position here is a sum of up to eight rotated offsets (the deepest chain is the
// arm's: Root, Hips, Spine, Chest, UpperChest, Shoulder, then the two bones), each rounded a few
// times, so one evaluation is good to a few eps of the largest magnitude involved; a check
// compares two such evaluations (the solver's, in quaternion frames, and `local_to_model`'s, in
// `Mat4`) with the solve between them. The magnitude is `reach + |root|`: the limb's length sets
// the size of what is solved and the root's distance from the origin the size of the numbers it
// is solved in. So the bound is a small multiple of eps * (reach + |root|), and the multiple is
// 32: the largest miss over the reach sweep below, which that case prints, was 4.7 and 4.4 on
// the two presets on 2026-12-23 (measured before the sweep's draws were put in one order, so the
// two may have drawn different radii and poles), and 32 leaves the derivation's "a few, a few
// times" room and no more.
f32 position_bound(f32 reach, Vec3 root) { return 32.0f * k_eps * (reach + length(root)); }

// ---- the fixture ------------------------------------------------------------------------------

// One skeleton joint per standard role, in the enum's order, so joint index == role index and the
// canonical names make `map_joints` exact.
constexpr i32 k_parent_of[k_standard_joint_count] = {
    -1, 0,  1,  2,  3, 4, 5,  // Root Hips Spine Chest UpperChest Neck Head
    4,  7,  8,  9,            // LeftShoulder LeftUpperArm LeftLowerArm LeftHand
    4,  11, 12, 13,           // right arm
    1,  15, 16, 17,           // LeftUpperLeg LeftLowerLeg LeftFoot LeftToes
    1,  19, 20, 21};          // right leg

i32 joint_of(StandardJoint role) { return static_cast<i32>(role); }

// A humanoid in a T-pose, y up. `leg` and `arm` scale the limbs, which is what makes two of these
// two different bodies for a retarget. The two leg bones differ in length on purpose (0.45 and
// 0.40): a limb of equal bones has no minimum reach, and the too-close case needs one.
Skeleton humanoid(f32 leg = 1.0f, f32 arm = 1.0f) {
  const Vec3 k_offset[k_standard_joint_count] = {
      {0.0f, 0.0f, 0.0f},         {0.0f, 0.95f, 0.0f},        {0.0f, 0.12f, 0.0f},
      {0.0f, 0.14f, 0.0f},        {0.0f, 0.14f, 0.0f},        {0.0f, 0.12f, 0.0f},
      {0.0f, 0.10f, 0.0f},        {0.06f, 0.08f, 0.0f},       {0.12f, 0.0f, 0.0f},
      {0.30f * arm, 0.0f, 0.0f},  {0.26f * arm, 0.0f, 0.0f},  {-0.06f, 0.08f, 0.0f},
      {-0.12f, 0.0f, 0.0f},       {-0.30f * arm, 0.0f, 0.0f}, {-0.26f * arm, 0.0f, 0.0f},
      {0.10f, -0.06f, 0.0f},      {0.0f, -0.45f * leg, 0.0f}, {0.0f, -0.40f * leg, 0.0f},
      {0.0f, -0.06f, 0.14f},      {-0.10f, -0.06f, 0.0f},     {0.0f, -0.45f * leg, 0.0f},
      {0.0f, -0.40f * leg, 0.0f}, {0.0f, -0.06f, 0.14f}};
  Skeleton skeleton;
  skeleton.resize(k_standard_joint_count);
  for (u32 j = 0; j < k_standard_joint_count; ++j) {
    skeleton.names[j] = standard_joint_name(static_cast<StandardJoint>(j));
    skeleton.parents[j] = k_parent_of[j];
    skeleton.local_bind[j].position = k_offset[j];
  }
  compute_inverse_bind(skeleton);
  return skeleton;
}

TwoBoneChain chain_of(Limb limb, TwoBoneEnd end = TwoBoneEnd::KeepLocal) {
  switch (limb) {
    case Limb::LeftArm:
      return {joint_of(StandardJoint::LeftUpperArm), joint_of(StandardJoint::LeftLowerArm),
              joint_of(StandardJoint::LeftHand), end};
    case Limb::RightArm:
      return {joint_of(StandardJoint::RightUpperArm), joint_of(StandardJoint::RightLowerArm),
              joint_of(StandardJoint::RightHand), end};
    case Limb::LeftLeg:
      return {joint_of(StandardJoint::LeftUpperLeg), joint_of(StandardJoint::LeftLowerLeg),
              joint_of(StandardJoint::LeftFoot), end};
    default:
      return {joint_of(StandardJoint::RightUpperLeg), joint_of(StandardJoint::RightLowerLeg),
              joint_of(StandardJoint::RightFoot), end};
  }
}

// ---- seeded values, by integer arithmetic ------------------------------------------------------

// [0, 1): the top 24 bits over 2^24, exact in f32.
f32 unit(Rng& rng) { return static_cast<f32>(rng.next() >> 40) * (1.0f / 16777216.0f); }
// [-1, 1)
f32 signed_unit(Rng& rng) { return unit(rng) * 2.0f - 1.0f; }

// A direction, uniform enough: a point of the cube, thrown away when it is too near the centre
// to normalize well or outside the ball.
Vec3 direction(Rng& rng) {
  for (;;) {
    const Vec3 v{signed_unit(rng), signed_unit(rng), signed_unit(rng)};
    const f32 l2 = dot(v, v);
    if (l2 > 0.01f && l2 <= 1.0f) return v / std::sqrt(l2);
  }
}

Quat rotation(Rng& rng) {
  for (;;) {
    const Quat q{signed_unit(rng), signed_unit(rng), signed_unit(rng), signed_unit(rng)};
    const f32 l2 = dot(q, q);
    if (l2 > 0.01f && l2 <= 1.0f) return q * (1.0f / std::sqrt(l2));
  }
}

// A pose with something on every channel: every joint turned anywhere, every bone's length its
// own, a uniform scale on every joint (so the solver's frames carry one), the root moved off the
// origin. Nothing like a plausible body, which is the point of a sweep.
void random_pose(const Skeleton& skeleton, Rng& rng, PoseView pose) {
  for (u32 j = 0; j < skeleton.joint_count(); ++j) {
    pose.rotation[j] = rotation(rng);
    pose.translation[j] = skeleton.local_bind[j].position * (0.6f + 0.8f * unit(rng));
    const f32 s = 0.8f + 0.4f * unit(rng);
    pose.scale[j] = Vec3{s, s, s};
  }
  pose.translation[0] = Vec3{signed_unit(rng), signed_unit(rng), signed_unit(rng)} * 3.0f;
}

// ---- reading a pose back ----------------------------------------------------------------------

std::vector<Mat4> model_of(const Skeleton& skeleton, ConstPoseView pose) {
  std::vector<Mat4> model(skeleton.joint_count());
  local_to_model(skeleton, pose, std::span<Mat4>(model.data(), model.size()));
  return model;
}

Vec3 position_of(const std::vector<Mat4>& model, i32 joint) {
  const Vec4 c = model[static_cast<usize>(joint)].c[3];
  return Vec3{c.x, c.y, c.z};
}

struct LimbState {
  Vec3 root, mid, end;
  f32 l1 = 0.0f, l2 = 0.0f;
  f32 reach() const { return l1 + l2; }
  f32 fold() const { return std::fabs(l1 - l2); }
};

LimbState limb_state(const Skeleton& skeleton, ConstPoseView pose, const TwoBoneChain& chain) {
  const std::vector<Mat4> model = model_of(skeleton, pose);
  LimbState s;
  s.root = position_of(model, chain.root);
  s.mid = position_of(model, chain.mid);
  s.end = position_of(model, chain.end);
  s.l1 = length(s.mid - s.root);
  s.l2 = length(s.end - s.mid);
  return s;
}

template <typename T>
bool same_bits(const T& a, const T& b) {
  return std::memcmp(&a, &b, sizeof(T)) == 0;
}

// What a solve may write: the root's and the mid's rotation, and the end's when it keeps its
// model rotation. Everything else of the pose, every translation and every scale included, must
// be the bits it was. The translations and scales are the bones' lengths, so this is also the
// "lengths are the same bits" case, and it runs on every solve of every case in this file.
bool only_the_limb_changed(const Pose& before, const Pose& after, const TwoBoneChain& chain) {
  for (u32 j = 0; j < before.joint_count(); ++j) {
    if (!same_bits(before.translation[j], after.translation[j])) return false;
    if (!same_bits(before.scale[j], after.scale[j])) return false;
    const i32 joint = static_cast<i32>(j);
    const bool may_turn = joint == chain.root || joint == chain.mid ||
                          (joint == chain.end && chain.end_rotation == TwoBoneEnd::KeepModel);
    if (!may_turn && !same_bits(before.rotation[j], after.rotation[j])) return false;
  }
  return true;
}

// Fails if: the solver writes any translation or scale (a bone stretched to reach), or any joint
// outside the limb.
TwoBoneResult solve_checked(const Skeleton& skeleton, Pose& pose, const TwoBoneChain& chain,
                            Vec3 target, Vec3 pole) {
  const Pose before = pose;
  const TwoBoneResult result = solve_two_bone(skeleton, pose, chain, target, pole);
  CHECK(only_the_limb_changed(before, pose, chain));
  return result;
}

bool unit_length(Quat q) { return std::fabs(dot(q, q) - 1.0f) < 8.0f * k_eps; }

const Limb k_all_limbs[4] = {Limb::LeftArm, Limb::RightArm, Limb::LeftLeg, Limb::RightLeg};

}  // namespace

// Fails if: the end joint is anywhere but the target for a target the limb can reach, whatever
// the pose above the limb, the bones' lengths, the pole, or which end rule is asked for; or a
// solved rotation is not a unit quaternion (the pose would drift over ticks).
TEST_CASE("two-bone ik: a reachable target is reached, within the f32 bound") {
  const Skeleton skeleton = humanoid();
  Rng rng(0x5334'0001ull);
  Pose pose;
  pose.resize(skeleton.joint_count());
  f32 worst = 0.0f;
  u32 failures = 0;
  const u32 k_solves = 4000;
  for (u32 i = 0; i < k_solves; ++i) {
    random_pose(skeleton, rng, pose);
    const TwoBoneEnd end = (i & 4u) != 0 ? TwoBoneEnd::KeepModel : TwoBoneEnd::KeepLocal;
    const TwoBoneChain chain = chain_of(k_all_limbs[i & 3u], end);
    const LimbState before = limb_state(skeleton, pose, chain);
    // Inside the reachable shell, a hundredth of its width in from either limit, so that the
    // test's own rounding of the radius cannot put a target outside it.
    const f32 radius =
        before.fold() + (before.reach() - before.fold()) * (0.01f + 0.98f * unit(rng));
    const Vec3 target = before.root + direction(rng) * radius;
    // One draw a statement, here and below: the two sides of a `*` are evaluated in whichever
    // order a compiler likes, and the sweep would be a different one on each.
    const Vec3 pole_dir = direction(rng);
    const Vec3 pole = pole_dir * (0.1f + 4.0f * unit(rng));

    const TwoBoneResult result = solve_checked(skeleton, pose, chain, target, pole);
    const LimbState after = limb_state(skeleton, pose, chain);
    const f32 miss = length(after.end - target);
    const f32 scale = k_eps * (before.reach() + length(before.root));
    worst = miss / scale > worst ? miss / scale : worst;
    const bool ok = result.status == TwoBoneStatus::Reached && result.shortfall == 0.0f &&
                    miss <= position_bound(before.reach(), before.root) &&
                    unit_length(pose.rotation[static_cast<u32>(chain.root)]) &&
                    unit_length(pose.rotation[static_cast<u32>(chain.mid)]) &&
                    unit_length(pose.rotation[static_cast<u32>(chain.end)]);
    if (!ok) {
      ++failures;
      if (failures <= 4) {
        CAPTURE(i);
        CAPTURE(miss);
        CAPTURE(static_cast<u32>(result.status));
        CHECK(ok);
      }
    }
  }
  CHECK(failures == 0);
  MESSAGE("two-bone ik reach sweep: worst miss " << worst << " eps of (reach + |root|) over "
                                                 << k_solves << " solves");
}

// Fails if: a bone's length in model space moves (the solver turned something it should not
// have, or a frame above the limb was composed wrongly). The bits of the translations and scales
// are checked by `solve_checked` on every solve; this is the same statement in metres.
TEST_CASE("two-bone ik: both bones keep their length, in bits and in model space") {
  const Skeleton skeleton = humanoid();
  Rng rng(0x5334'0002ull);
  Pose pose;
  pose.resize(skeleton.joint_count());
  for (u32 i = 0; i < 500; ++i) {
    random_pose(skeleton, rng, pose);
    const TwoBoneChain chain = chain_of(k_all_limbs[i & 3u]);
    const LimbState before = limb_state(skeleton, pose, chain);
    // Anywhere: inside the fold, in the shell, past the reach.
    const Vec3 line = direction(rng);
    const Vec3 target = before.root + line * (before.reach() * 1.5f * unit(rng));
    (void)solve_checked(skeleton, pose, chain, target, direction(rng));
    const LimbState after = limb_state(skeleton, pose, chain);
    const f32 bound = position_bound(before.reach(), before.root);
    CHECK(std::fabs(after.l1 - before.l1) <= bound);
    CHECK(std::fabs(after.l2 - before.l2) <= bound);
    CHECK(length(after.root - before.root) <= bound);  // the root joint does not move
  }
}

// Fails if: the pole does not decide the side (a sign lost in the triangle, or the bend taken
// from the input pose instead), or the part of the pole along the line leaks into the bend.
TEST_CASE("two-bone ik: the pole decides the bend") {
  const Skeleton skeleton = humanoid();
  Rng rng(0x5334'0003ull);
  const TwoBoneChain chain = chain_of(Limb::LeftLeg);
  Pose base;
  base.resize(skeleton.joint_count());
  random_pose(skeleton, rng, base);
  const LimbState start = limb_state(skeleton, base, chain);
  const f32 bound = position_bound(start.reach(), start.root);

  const Vec3 line = direction(rng);
  const Vec3 target = start.root + line * (0.5f * (start.fold() + start.reach()));
  // Two unit vectors that with `line` make a frame.
  Vec3 e1 = direction(rng);
  e1 = normalize(e1 - line * dot(e1, line));
  const Vec3 e2 = cross(line, e1);

  // Mirrored: the same pole with its perpendicular part negated (its part along the line kept).
  // The middle joint is then the mirror image through the line.
  Pose a = base;
  Pose b = base;
  const Vec3 pole = e1 * 0.8f + line * 0.6f;
  const Vec3 mirrored = e1 * -0.8f + line * 0.6f;
  CHECK(solve_checked(skeleton, a, chain, target, pole).status == TwoBoneStatus::Reached);
  CHECK(solve_checked(skeleton, b, chain, target, mirrored).status == TwoBoneStatus::Reached);
  const Vec3 mid_a = limb_state(skeleton, a, chain).mid - start.root;
  const Vec3 mid_b = limb_state(skeleton, b, chain).mid - start.root;
  CHECK(dot(mid_a, e1) > 0.1f * start.l1);  // well to the pole's side, not just across zero
  CHECK(dot(mid_b, e1) < -0.1f * start.l1);
  const Vec3 mirror_of_a = line * (2.0f * dot(mid_a, line)) - mid_a;
  CHECK(length(mid_b - mirror_of_a) <= 2.0f * bound);
  CHECK(std::fabs(dot(mid_a, e2)) <= bound);  // in the plane of the line and the pole

  // Turned about the line, a twelfth of a turn at a time: the middle joint's offset from the line
  // points where the pole's perpendicular part points, and a different part along the line each
  // time changes nothing.
  for (u32 k = 0; k < 12; ++k) {
    const f32 angle = k_two_pi * static_cast<f32>(k) / 12.0f;
    const Vec3 want = e1 * std::cos(angle) + e2 * std::sin(angle);
    Pose p = base;
    const Vec3 turned = want * 2.5f + line * (static_cast<f32>(k) - 6.0f);
    const TwoBoneResult result = solve_checked(skeleton, p, chain, target, turned);
    CHECK(result.status == TwoBoneStatus::Reached);
    CHECK(!result.pole_fallback);
    const LimbState s = limb_state(skeleton, p, chain);
    const Vec3 mid = s.mid - start.root;
    const Vec3 off = mid - line * dot(mid, line);
    CHECK(length(off) > 0.1f * start.l1);
    // The pole's own direction is known to about |along part| / |perpendicular part| eps.
    CHECK(length(normalize(off) - want) <= 1.0e-5f);
    CHECK(length(s.end - target) <= bound);
  }
}

// Fails if: a bone stretches to reach, the limb is left bent short of a far target, the reported
// shortfall is not the distance left, or the folded limb is not flat on the line.
TEST_CASE("two-bone ik: out of reach and too close are said, with the closed-form shortfall") {
  const Skeleton skeleton = humanoid();
  Rng rng(0x5334'0004ull);
  Pose pose;
  pose.resize(skeleton.joint_count());
  u32 upper_longer = 0, lower_longer = 0;
  for (u32 i = 0; i < 400; ++i) {
    random_pose(skeleton, rng, pose);
    const TwoBoneChain chain = chain_of(k_all_limbs[i & 3u]);
    const LimbState before = limb_state(skeleton, pose, chain);
    const f32 bound = position_bound(before.reach() * 2.0f, before.root);
    const Vec3 line = direction(rng);
    (before.l1 > before.l2 ? upper_longer : lower_longer) += 1;

    // Too far: between 1.05 and 2 reaches away.
    {
      Pose p = pose;
      const Vec3 target = before.root + line * (before.reach() * (1.05f + 0.95f * unit(rng)));
      const TwoBoneResult result = solve_checked(skeleton, p, chain, target, direction(rng));
      const LimbState after = limb_state(skeleton, p, chain);
      // The closed form, in double from the positions `local_to_model` gave.
      const f64 expected =
          static_cast<f64>(length(target - before.root)) - static_cast<f64>(before.reach());
      CHECK(result.status == TwoBoneStatus::TooFar);
      CHECK(std::fabs(static_cast<f64>(result.shortfall) - expected) <= static_cast<f64>(bound));
      CHECK(std::fabs(static_cast<f64>(length(after.end - target)) - expected) <=
            static_cast<f64>(bound));
      // Straight along the line: the knee a bone down it, the ankle both.
      CHECK(length(after.mid - (before.root + line * before.l1)) <= bound);
      CHECK(length(after.end - (before.root + line * before.reach())) <= bound);
    }
    // Too close: between 0.2 and 0.95 of the fold.
    {
      Pose p = pose;
      const f32 dist = before.fold() * (0.2f + 0.75f * unit(rng));
      const Vec3 target = before.root + line * dist;
      const TwoBoneResult result = solve_checked(skeleton, p, chain, target, direction(rng));
      const LimbState after = limb_state(skeleton, p, chain);
      const f64 expected =
          static_cast<f64>(before.fold()) - static_cast<f64>(length(target - before.root));
      CHECK(result.status == TwoBoneStatus::TooClose);
      CHECK(std::fabs(static_cast<f64>(result.shortfall) - expected) <= static_cast<f64>(bound));
      CHECK(std::fabs(static_cast<f64>(length(after.end - target)) - expected) <=
            static_cast<f64>(bound));
      // Folded flat on the line. With the upper bone the longer, the knee is a bone down the
      // line and the ankle comes back toward the root; with the lower the longer, the knee is
      // behind the root and the ankle passes it.
      //
      // The line to a target this near the root is only as well known as the root is: an error
      // e in the root's place turns the line by e / dist, and a joint a length L along it moves
      // by e L / dist. That is the geometry's conditioning, not the solver's, so each bound is
      // scaled by it.
      const f32 knee = before.l1 > before.l2 ? before.l1 : -before.l1;
      CHECK(length(after.mid - (before.root + line * knee)) <= bound * (1.0f + before.l1 / dist));
      CHECK(length(after.end - (before.root + line * before.fold())) <=
            bound * (1.0f + before.fold() / dist));
      // And flat without reference to the line: root, knee and ankle are on one line.
      const Vec3 fold_dir = (after.mid - after.root) / knee;
      CHECK(length(after.end - (after.root + fold_dir * before.fold())) <= bound);
    }
  }
  // Both shapes of fold were met: the fixture's random lengths give each.
  CHECK(upper_longer > 20);
  CHECK(lower_longer > 20);
}

// Fails if: the solver rebuilds a limb's rotations from the triangle alone (losing each bone's
// roll, so a pose that already satisfies the target comes back different), or takes the long way
// round a quaternion's double cover.
//
// The bound, stated: each solved rotation is within 1e-5 per component of the one passed in
// (about 170 half-ulps). The pose is a bent one, the target in the middle half of the shell: at
// either limit the bend is a square root of the distance to it, which turns an ulp of the target
// into the root of an ulp of the bend, and no bound of this size holds there.
TEST_CASE("two-bone ik: a target the limb is already on leaves the pose as it was") {
  const Skeleton skeleton = humanoid();
  Rng rng(0x5334'0005ull);
  Pose pose;
  pose.resize(skeleton.joint_count());
  u32 tried = 0;
  for (u32 i = 0; tried < 300 && i < 3000; ++i) {
    random_pose(skeleton, rng, pose);
    const TwoBoneEnd end = (i & 4u) != 0 ? TwoBoneEnd::KeepModel : TwoBoneEnd::KeepLocal;
    const TwoBoneChain chain = chain_of(k_all_limbs[i & 3u], end);
    const LimbState s = limb_state(skeleton, pose, chain);
    const f32 dist = length(s.end - s.root);
    const f32 width = s.reach() - s.fold();
    if (dist < s.fold() + 0.25f * width || dist > s.reach() - 0.25f * width) continue;
    ++tried;
    const Pose before = pose;
    // The pole is where the middle joint already bends: its offset from the root. Only the part
    // perpendicular to the line is read, so the offset itself will do.
    const TwoBoneResult result = solve_checked(skeleton, pose, chain, s.end, s.mid - s.root);
    CHECK(result.status == TwoBoneStatus::Reached);
    CHECK(!result.pole_fallback);
    for (const i32 joint : {chain.root, chain.mid, chain.end}) {
      const Quat was = before.rotation[static_cast<u32>(joint)];
      const Quat is = pose.rotation[static_cast<u32>(joint)];
      const f32 d = std::fabs(was.x - is.x) + std::fabs(was.y - is.y) + std::fabs(was.z - is.z) +
                    std::fabs(was.w - is.w);
      CHECK(d <= 4.0e-5f);  // four components, 1e-5 each
    }
  }
  CHECK(tried == 300);
}

// Fails if: the clamp at either limit is a jump (the bend flipping sides as the target crosses,
// a square root of a negative number turning into a NaN or a zero, a different formula either
// side of the limit).
//
// What a step implies. The target moves out along a line through the root, so the line and the
// side stay put and the middle joint moves only by `along` and `off` (the solver's names). With
// r the clamped distance, along(r) = (l1^2 - l2^2 + r^2) / 2r, so |d along| <= K h for a step h,
// K the larger |along'(r)| = |1 - (l1^2 - l2^2) / r^2| / 2 at the step's two ends (along' is
// monotonic in r). off^2 = l1^2 - along^2, so |d off^2| <= 2 l1 K h and |d off| <= sqrt(2 l1 K h):
// the square root is the geometry's own (a nearly straight limb's knee moves sideways fast), not
// the solver's. The solver's own reading of r differs from this case's by the f32 position bound
// e, so the step it sees is up to h + e, and that is the step the bound is taken for; the two
// readings of the middle joint add the same e again. A bend that changed sides anywhere but at
// a limit (where both sides are the same point) would move the joint by twice `off`, tens of
// times this.
TEST_CASE("two-bone ik: no jump as the target crosses the reach limit or the fold limit") {
  const Skeleton skeleton = humanoid();
  Rng rng(0x5334'0006ull);
  const TwoBoneChain chain = chain_of(Limb::RightLeg);
  Pose pose;
  pose.resize(skeleton.joint_count());
  random_pose(skeleton, rng, pose);
  const LimbState start = limb_state(skeleton, pose, chain);
  const f64 l1 = static_cast<f64>(start.l1), l2 = static_cast<f64>(start.l2);
  const f64 reach = l1 + l2, fold = std::fabs(l1 - l2);
  REQUIRE(fold > 0.01 * reach);  // the fixture's leg bones differ; the fold limit exists
  const Vec3 line = direction(rng);
  Vec3 pole = direction(rng);
  pole = normalize(pole - line * dot(pole, line));
  const f64 e = static_cast<f64>(position_bound(start.reach(), start.root));

  const auto clamped = [&](f64 r) { return r < fold ? fold : (r > reach ? reach : r); };
  const auto slope = [&](f64 r) { return std::fabs(1.0 - (l1 * l1 - l2 * l2) / (r * r)) * 0.5; };

  struct Sweep {
    f64 from, to;
    u32 steps;
  };
  f64 worst = 0.0;
  const Sweep sweeps[2] = {{0.8 * reach, 1.2 * reach, 4000},  // out through the reach limit
                           {0.5 * fold, 1.5 * fold, 4000}};   // out through the fold limit
  for (const Sweep& sweep : sweeps) {
    const f64 h = (sweep.to - sweep.from) / sweep.steps;
    Vec3 last_mid{};
    u32 statuses[3] = {0, 0, 0};
    for (u32 i = 0; i <= sweep.steps; ++i) {
      const f64 r = sweep.from + h * i;
      const Vec3 target = start.root + line * static_cast<f32>(r);
      const TwoBoneResult result = solve_checked(skeleton, pose, chain, target, pole);
      REQUIRE(static_cast<u32>(result.status) < 3);
      statuses[static_cast<u32>(result.status)] += 1;
      const Vec3 mid = limb_state(skeleton, pose, chain).mid;
      REQUIRE(std::isfinite(mid.x + mid.y + mid.z));
      if (i > 0) {
        const f64 r0 = clamped(r - h), r1 = clamped(r);
        const f64 k = slope(r0) > slope(r1) ? slope(r0) : slope(r1);
        const f64 dr = std::fabs(r1 - r0) + e;
        const f64 implied = k * dr + std::sqrt(2.0 * l1 * k * dr) + e;
        const f64 moved = static_cast<f64>(length(mid - last_mid));
        worst = moved / implied > worst ? moved / implied : worst;
        if (moved > implied) {
          CAPTURE(i);
          CAPTURE(moved);
          CAPTURE(implied);
          CHECK(moved <= implied);
        }
      }
      last_mid = mid;
    }
    // The sweep did cross: it was inside the shell for part of it and outside for the rest.
    CHECK(statuses[static_cast<u32>(TwoBoneStatus::Reached)] > 100);
    CHECK(statuses[static_cast<u32>(TwoBoneStatus::TooFar)] +
              statuses[static_cast<u32>(TwoBoneStatus::TooClose)] >
          100);
  }
  MESSAGE("two-bone ik continuity: the largest step was " << worst << " of what it implies");
}

// Fails if: a pole along the line gives a NaN, a bend that depends on anything but the inputs, or
// no word that the pole was not used; or the fallback is not the one the header states.
TEST_CASE("two-bone ik: a pole along the line falls back to the pose's own bend, and says so") {
  const Skeleton skeleton = humanoid();
  Rng rng(0x5334'0007ull);
  const TwoBoneChain chain = chain_of(Limb::LeftArm);
  Pose base;
  base.resize(skeleton.joint_count());
  // A bent pose whose end is well inside the shell, so its own bend is well defined.
  LimbState start;
  for (;;) {
    random_pose(skeleton, rng, base);
    start = limb_state(skeleton, base, chain);
    const f32 dist = length(start.end - start.root);
    const f32 width = start.reach() - start.fold();
    if (dist > start.fold() + 0.3f * width && dist < start.reach() - 0.3f * width) break;
  }
  const f32 bound = position_bound(start.reach(), start.root);
  // A new target, off the limb's own line, so the solve has work to do.
  const Vec3 line = normalize(normalize(start.end - start.root) + direction(rng) * 0.5f);
  const Vec3 target = start.root + line * (0.5f * (start.fold() + start.reach()));
  // The side the pose's middle joint is on, about the new line.
  const Vec3 mid_offset = start.mid - start.root;
  const Vec3 own_side = normalize(mid_offset - line * dot(mid_offset, line));

  const Vec3 poles[4] = {line * 3.0f, line * -0.25f, Vec3{0.0f, 0.0f, 0.0f},
                         Vec3{std::numeric_limits<f32>::quiet_NaN(), 0.0f, 0.0f}};
  Pose first;
  for (u32 k = 0; k < 4; ++k) {
    Pose p = base;
    const TwoBoneResult result = solve_checked(skeleton, p, chain, target, poles[k]);
    CHECK(result.status == TwoBoneStatus::Reached);
    CHECK(result.pole_fallback);
    const LimbState s = limb_state(skeleton, p, chain);
    CHECK(length(s.end - target) <= bound);
    const Vec3 mid = s.mid - start.root;
    const Vec3 off = mid - line * dot(mid, line);
    CHECK(length(normalize(off) - own_side) <= 1.0e-5f);
    // Every degenerate pole gives the same pose, bit for bit: the fallback reads no part of it.
    if (k == 0) {
      first = p;
    } else {
      CHECK(std::memcmp(first.rotation.data(), p.rotation.data(),
                        sizeof(Quat) * p.rotation.size()) == 0);
    }
  }

  // A pole just outside the threshold is used; the flag is the difference.
  {
    Pose p = base;
    const Vec3 nearly = line + own_side * (4.0f * k_two_bone_pole_parallel_sine);
    CHECK(!solve_checked(skeleton, p, chain, target, nearly).pole_fallback);
  }

  // A pole's length is not read, down to where its square stops being a normal f32: a thousandth
  // of a unit bends the limb as a unit does, and one of 1e-21 is no pole. Without that floor the
  // second is used through a denormal square and `pole_fallback` is false.
  {
    const Vec3 across = normalize(cross(line, own_side));
    Pose p = base;
    CHECK(!solve_checked(skeleton, p, chain, target, across * 1.0e-3f).pole_fallback);
    // Well to the pole's side: with the target halfway between the limits the middle joint is off
    // the line by at least 0.7 of the shorter bone, which this fixture keeps over 0.29 of l1.
    CHECK(dot(limb_state(skeleton, p, chain).mid - start.root, across) > 0.1f * start.l1);
    p = base;
    CHECK(solve_checked(skeleton, p, chain, target, across * 1.0e-21f).pole_fallback);
    CHECK(std::memcmp(first.rotation.data(), p.rotation.data(), sizeof(Quat) * p.rotation.size()) ==
          0);
  }

  // A straight limb has no bend of its own either: the second fallback, the perpendicular of the
  // line toward the model axis the line is least along. Made straight by solving for a target out
  // of reach first.
  {
    Pose p = base;
    const Vec3 far_line = normalize(Vec3{0.2f, -0.9f, 0.4f});  // least along x
    CHECK(
        solve_checked(skeleton, p, chain, start.root + far_line * (2.0f * start.reach()), far_line)
            .status == TwoBoneStatus::TooFar);
    const Vec3 near_target = start.root + far_line * (0.5f * (start.fold() + start.reach()));
    const TwoBoneResult result = solve_checked(skeleton, p, chain, near_target, far_line);
    CHECK(result.status == TwoBoneStatus::Reached);
    CHECK(result.pole_fallback);
    const LimbState s = limb_state(skeleton, p, chain);
    CHECK(length(s.end - near_target) <= bound);
    const Vec3 x{1.0f, 0.0f, 0.0f};
    const Vec3 want = normalize(x - far_line * dot(x, far_line));
    const Vec3 mid = s.mid - start.root;
    const Vec3 off = mid - far_line * dot(mid, far_line);
    // The limb was straight only to f32, a few 1e-6 of sine at most and far under the threshold's
    // 1e-3, so it is the second fallback that has to have run.
    const bool second = length(normalize(off) - want) <= 1.0e-4f;
    const bool is_finite = std::isfinite(off.x) && std::isfinite(off.y) && std::isfinite(off.z);
    CHECK(is_finite);
    CHECK(second);
  }
}

// Fails if: only the pole's own square is tested against infinity. This pole's square is FLT_MAX,
// but its part perpendicular to the line rounds to a vector one step longer whose square is
// infinite; divided by that root the side is zero, and the end misses by about 0.39 while the
// result says it was reached and the pole was used.
//
// The figures, in units of 2^40 for the pole: the line is (0.6f, 0.8f, 0), the pole's dot with it
// rounds to 6, and the part is (-13421769 - 3.6, 10066334 - 4.8), which f32 holds as
// (-13421773, 10066329). The squares, each rounded, sum to 16777215 * 2^24 for the pole and to
// 16777216 * 2^24 = 2^48 for the part; times (2^40)^2 those are FLT_MAX and 2^128.
TEST_CASE("two-bone ik: a pole whose perpendicular part overflows falls back") {
  Skeleton limb;
  limb.resize(3);
  limb.parents[1] = 0;
  limb.parents[2] = 1;
  const TwoBoneChain whole{0, 1, 2, TwoBoneEnd::KeepLocal};
  Pose p;
  p.resize(3);
  p.translation[1] = Vec3{0.0f, -0.5f, 0.0f};
  p.translation[2] = Vec3{0.0f, -0.375f, 0.0f};
  const Vec3 target{0.375f, 0.5f, 0.0f};  // a 3-4-5 triangle: 0.625 away, exactly
  const f32 two_to_40 = 1099511627776.0f;
  const Vec3 pole = Vec3{-13421769.0f, 10066334.0f, 0.0f} * two_to_40;
  REQUIRE(std::isfinite(dot(pole, pole)));  // the pole's own square does not refuse it
  const TwoBoneResult result = solve_checked(limb, p, whole, target, pole);
  CHECK(result.status == TwoBoneStatus::Reached);
  CHECK(result.pole_fallback);
  const LimbState after = limb_state(limb, p, whole);
  CHECK(length(after.end - target) <= position_bound(0.875f, after.root));
}

// Fails if: a bone asked to point exactly opposite where the pose has it lands off the target
// (the plain (cross, 1 + dot) quaternion is 0/0 there), or a target on the root joint divides by
// its zero distance.
TEST_CASE("two-bone ik: a reversed bone and a target on the root are solved, not divided by") {
  const Skeleton skeleton = humanoid();
  Rng rng(0x5334'0008ull);
  Pose pose;
  pose.resize(skeleton.joint_count());
  for (u32 i = 0; i < 200; ++i) {
    random_pose(skeleton, rng, pose);
    const TwoBoneChain chain = chain_of(k_all_limbs[i & 3u]);
    const LimbState before = limb_state(skeleton, pose, chain);
    const f32 bound = position_bound(before.reach(), before.root);

    // Straight out the other way: the upper bone has to turn through pi, to within f32, and then
    // by a little more or less than pi (the cases either side of exactly opposite).
    const Vec3 back = normalize(before.root - before.mid);
    const Vec3 nudge = direction(rng) * (i % 3u == 0 ? 0.0f : (i % 3u == 1 ? 1.0e-4f : 1.0e-2f));
    const Vec3 line = normalize(back + nudge);
    {
      Pose p = pose;
      const Vec3 target = before.root + line * (before.reach() * 1.25f);
      CHECK(solve_checked(skeleton, p, chain, target, direction(rng)).status ==
            TwoBoneStatus::TooFar);
      const LimbState after = limb_state(skeleton, p, chain);
      CHECK(length(after.end - (before.root + line * before.reach())) <= bound);
    }
    // On the root, as nearly as a second reading of the root's place can put it: nearer than the
    // fold, so the limb folds, and nothing is divided by the distance.
    {
      Pose p = pose;
      const TwoBoneResult result = solve_checked(skeleton, p, chain, before.root, direction(rng));
      const LimbState after = limb_state(skeleton, p, chain);
      CHECK(result.status == TwoBoneStatus::TooClose);
      CHECK(std::fabs(result.shortfall - before.fold()) <= bound);
      CHECK(std::fabs(length(after.end - before.root) - before.fold()) <= bound);
    }
  }

  // Exactly on the root, which needs a limb whose root has no parent (its place is then its own
  // translation, with no arithmetic between). The line is the upper bone's own, so the upper bone
  // stays where it was and the lower folds back along it.
  Skeleton limb;
  limb.resize(3);
  limb.parents[1] = 0;
  limb.parents[2] = 1;
  const TwoBoneChain whole{0, 1, 2, TwoBoneEnd::KeepLocal};
  {
    Pose p;
    p.resize(3);
    p.translation[0] = Vec3{0.25f, 1.5f, -0.75f};
    p.translation[1] = Vec3{0.0f, -0.5f, 0.0f};
    p.translation[2] = Vec3{0.0f, -0.375f, 0.0f};
    p.rotation[0] = rotation(rng);
    p.rotation[1] = rotation(rng);
    const LimbState before = limb_state(limb, p, whole);
    const TwoBoneResult result =
        solve_checked(limb, p, whole, p.translation[0], Vec3{1.0f, 0.0f, 0.0f});
    const LimbState after = limb_state(limb, p, whole);
    CHECK(result.status == TwoBoneStatus::TooClose);
    CHECK(result.shortfall == doctest::Approx(0.125f).epsilon(1.0e-5));
    CHECK(length(after.mid - before.mid) <= position_bound(0.875f, before.root));
    CHECK(length(after.end - (before.root + normalize(before.mid - before.root) * 0.125f)) <=
          position_bound(0.875f, before.root));
  }
  // Equal bones and a target exactly on the root: the fold is zero, so the target is *reached*,
  // with the end back on the root and the middle joint out along the pole.
  {
    Pose p;
    p.resize(3);
    p.translation[0] = Vec3{0.25f, 1.5f, -0.75f};
    p.translation[1] = Vec3{0.0f, -0.5f, 0.0f};
    p.translation[2] = Vec3{0.0f, -0.5f, 0.0f};
    p.rotation[0] = rotation(rng);
    p.rotation[1] = rotation(rng);
    const LimbState before = limb_state(limb, p, whole);
    const Vec3 pole{1.0f, 0.0f, 0.0f};
    const TwoBoneResult result = solve_checked(limb, p, whole, p.translation[0], pole);
    const LimbState after = limb_state(limb, p, whole);
    CHECK(result.status == TwoBoneStatus::Reached);
    CHECK(result.shortfall == 0.0f);
    CHECK(length(after.end - after.root) <= position_bound(1.0f, after.root));
    // The line is the upper bone's own direction; the middle joint is a bone out along the
    // pole's part perpendicular to it.
    const Vec3 line = normalize(before.mid - before.root);
    const Vec3 side = normalize(pole - line * dot(pole, line));
    CHECK(length(after.mid - (after.root + side * 0.5f)) <= position_bound(1.0f, after.root));
  }
}

// Fails if: bad input is solved anyway, or half-written. External input is validated, never
// asserted on.
TEST_CASE("two-bone ik: a chain or a limb that cannot be solved is refused and nothing written") {
  const Skeleton skeleton = humanoid();
  Rng rng(0x5334'0009ull);
  Pose pose;
  pose.resize(skeleton.joint_count());
  random_pose(skeleton, rng, pose);
  const TwoBoneChain good = chain_of(Limb::LeftLeg);
  const Vec3 target = limb_state(skeleton, pose, good).root + Vec3{0.1f, -0.5f, 0.1f};
  const Vec3 pole{0.0f, 0.0f, 1.0f};
  const auto untouched = [&](const Pose& p) {
    return std::memcmp(p.rotation.data(), pose.rotation.data(),
                       sizeof(Quat) * pose.rotation.size()) == 0;
  };

  TwoBoneChain chains[5] = {good, good, good, good, good};
  chains[0].end = static_cast<i32>(skeleton.joint_count());  // past the end
  chains[1].root = k_no_joint;
  chains[2].mid = joint_of(StandardJoint::RightLowerLeg);  // not the root's child
  chains[3].end = joint_of(StandardJoint::LeftToes);       // a joint skipped: not the mid's child
  chains[4].end_rotation = static_cast<TwoBoneEnd>(7);
  for (const TwoBoneChain& chain : chains) {
    Pose p = pose;
    CHECK(solve_two_bone(skeleton, p, chain, target, pole).status == TwoBoneStatus::InvalidChain);
    CHECK(untouched(p));
  }
  {  // a pose of another skeleton
    Pose p;
    p.resize(skeleton.joint_count() - 1);
    CHECK(solve_two_bone(skeleton, p, good, target, pole).status == TwoBoneStatus::InvalidChain);
  }
  {  // a bone with no length
    Pose p = pose;
    p.translation[static_cast<u32>(good.mid)] = Vec3{0.0f, 0.0f, 0.0f};
    const Pose before = p;
    CHECK(solve_two_bone(skeleton, p, good, target, pole).status == TwoBoneStatus::DegenerateLimb);
    CHECK(std::memcmp(p.rotation.data(), before.rotation.data(),
                      sizeof(Quat) * p.rotation.size()) == 0);
  }
  {  // a target that is not a number, and one too far to square
    Pose p = pose;
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    CHECK(solve_two_bone(skeleton, p, good, Vec3{nan, 0.0f, 0.0f}, pole).status ==
          TwoBoneStatus::DegenerateLimb);
    CHECK(solve_two_bone(skeleton, p, good, Vec3{0.0f, 1.0e30f, 0.0f}, pole).status ==
          TwoBoneStatus::DegenerateLimb);
    CHECK(untouched(p));
  }
  {  // a limb whose length is a finite f32 and whose length's square is not: about 1e25, from a
     // scale. Tested by the length alone it would be solved, through infinities, and written.
    Pose p = pose;
    p.translation[static_cast<u32>(good.mid)] = Vec3{0.0f, -1.0e15f, 0.0f};
    p.scale[static_cast<u32>(good.root)] = Vec3{1.0e10f, 1.0e10f, 1.0e10f};
    CHECK(solve_two_bone(skeleton, p, good, target, pole).status == TwoBoneStatus::DegenerateLimb);
    CHECK(untouched(p));
  }
  {  // a negative scale above a bone (a mirrored rig)
    Pose p = pose;
    p.scale[static_cast<u32>(good.root)] = Vec3{-1.0f, -1.0f, -1.0f};
    CHECK(solve_two_bone(skeleton, p, good, target, pole).status == TwoBoneStatus::DegenerateLimb);
    CHECK(untouched(p));
  }
}

namespace {

// The pinned sweep's inputs: poses laid end to end, four limbs a pose, targets from inside the
// fold to past the reach, and a share of poles that are zero or along the line.
struct SweepData {
  Skeleton skeleton = humanoid();
  std::vector<TwoBoneChain> chains;
  std::vector<Vec3> translation;
  std::vector<Quat> rotation;
  std::vector<Vec3> scale;
  std::vector<TwoBoneTarget> targets;
  u32 pose_count = 0;

  PoseView poses() {
    return PoseView(std::span<Vec3>(translation.data(), translation.size()),
                    std::span<Quat>(rotation.data(), rotation.size()),
                    std::span<Vec3>(scale.data(), scale.size()));
  }
  PoseView pose(u32 p) {
    const usize joints = skeleton.joint_count();
    return PoseView(std::span<Vec3>(translation.data() + p * joints, joints),
                    std::span<Quat>(rotation.data() + p * joints, joints),
                    std::span<Vec3>(scale.data() + p * joints, joints));
  }
};

// A joint's model-space position by one scalar walk up its ancestors: `rotate` and three adds a
// step, no matrix, nothing a compiler may legally reorder.
Vec3 scalar_position(const Skeleton& skeleton, ConstPoseView pose, i32 joint) {
  Vec3 p = pose.translation[static_cast<u32>(joint)];
  for (i32 a = skeleton.parents[static_cast<u32>(joint)]; a != k_no_joint;
       a = skeleton.parents[static_cast<u32>(a)]) {
    const u32 i = static_cast<u32>(a);
    p = pose.translation[i] + rotate(pose.rotation[i], p * pose.scale[i].x);
  }
  return p;
}

SweepData make_sweep(u64 seed, u32 pose_count) {
  SweepData data;
  data.pose_count = pose_count;
  for (u32 l = 0; l < 4; ++l) {
    data.chains.push_back(
        chain_of(k_all_limbs[l], l >= 2 ? TwoBoneEnd::KeepModel : TwoBoneEnd::KeepLocal));
  }
  const usize joints = data.skeleton.joint_count();
  data.translation.resize(joints * pose_count);
  data.rotation.resize(joints * pose_count);
  data.scale.resize(joints * pose_count);
  Rng rng(seed);
  for (u32 p = 0; p < pose_count; ++p) {
    random_pose(data.skeleton, rng, data.pose(p));
    // Each target is placed about its limb's root, from inside the fold to past the reach. The
    // root's place is read by `scalar_position` and not `local_to_model`, whose vectorized kernels
    // are allowed to differ between CPU baselines (anim.md, "Determinism"): the sweep's inputs
    // must be the same bits wherever the same source is compiled.
    for (u32 c = 0; c < 4; ++c) {
      const TwoBoneChain& chain = data.chains[c];
      const ConstPoseView pose = data.pose(p);
      const Vec3 root = scalar_position(data.skeleton, pose, chain.root);
      const f32 bones = length(pose.translation[static_cast<u32>(chain.mid)]) +
                        length(pose.translation[static_cast<u32>(chain.end)]);
      const Vec3 line = direction(rng);
      TwoBoneTarget target;
      target.position = root + line * (bones * 1.4f * unit(rng));
      const u64 kind = rng.below(8);
      target.pole = kind == 0 ? Vec3{0.0f, 0.0f, 0.0f} : (kind == 1 ? line : direction(rng));
      data.targets.push_back(target);
    }
  }
  return data;
}

u64 hash_of(const SweepData& data, const std::vector<TwoBoneResult>& results) {
  using engine::test::fuzz::fnv1a;
  u64 h = fnv1a(std::span<const u8>(reinterpret_cast<const u8*>(data.rotation.data()),
                                    data.rotation.size() * sizeof(Quat)));
  return fnv1a(std::span<const u8>(reinterpret_cast<const u8*>(results.data()),
                                   results.size() * sizeof(TwoBoneResult)),
               h);
}

}  // namespace

// Fails if: the batch form computes anything the single form does not (a frame kept from one
// chain to the next that had gone stale, a target or a result at the wrong index), or accepts
// spans that do not add up.
TEST_CASE("two-bone ik: the batch form is the single form, pose by pose and chain by chain") {
  SweepData batch = make_sweep(0x5334'000Aull, 64);
  SweepData single = make_sweep(0x5334'000Aull, 64);
  std::vector<TwoBoneResult> results(batch.targets.size());
  REQUIRE(solve_two_bone_batch(
      batch.skeleton, std::span<const TwoBoneChain>(batch.chains.data(), batch.chains.size()),
      std::span<const TwoBoneTarget>(batch.targets.data(), batch.targets.size()), batch.poses(),
      std::span<TwoBoneResult>(results.data(), results.size())));
  u32 statuses[5] = {0, 0, 0, 0, 0};
  for (u32 p = 0; p < single.pose_count; ++p) {
    for (u32 c = 0; c < 4; ++c) {
      const TwoBoneTarget& target = single.targets[p * 4 + c];
      const TwoBoneResult one = solve_two_bone(single.skeleton, single.pose(p), single.chains[c],
                                               target.position, target.pole);
      CHECK(same_bits(one, results[p * 4 + c]));
      statuses[static_cast<u32>(one.status)] += 1;
    }
  }
  CHECK(std::memcmp(batch.rotation.data(), single.rotation.data(),
                    batch.rotation.size() * sizeof(Quat)) == 0);
  CHECK(std::memcmp(batch.translation.data(), single.translation.data(),
                    batch.translation.size() * sizeof(Vec3)) == 0);
  // The sweep's targets are a mix: some reached, some past the reach.
  CHECK(statuses[static_cast<u32>(TwoBoneStatus::Reached)] > 20);
  CHECK(statuses[static_cast<u32>(TwoBoneStatus::TooFar)] > 20);

  // One limb a pose. Its root hangs off the same joint in every pose, and that joint is somewhere
  // else in each, so a frame kept from one pose to the next is stale here. The four limbs above
  // cannot show that: a pose ends on a leg and the next begins on an arm.
  {
    SweepData legs = make_sweep(0x5334'000Aull, 8);
    SweepData alone = make_sweep(0x5334'000Aull, 8);
    std::vector<TwoBoneTarget> targets;
    for (u32 p = 0; p < 8; ++p)
      targets.push_back(legs.targets[p * 4 + 2]);
    std::vector<TwoBoneResult> r(targets.size());
    REQUIRE(solve_two_bone_batch(legs.skeleton,
                                 std::span<const TwoBoneChain>(legs.chains.data() + 2, 1),
                                 std::span<const TwoBoneTarget>(targets.data(), targets.size()),
                                 legs.poses(), std::span<TwoBoneResult>(r.data(), r.size())));
    for (u32 p = 0; p < 8; ++p) {
      const TwoBoneResult one = solve_two_bone(alone.skeleton, alone.pose(p), alone.chains[2],
                                               targets[p].position, targets[p].pole);
      CHECK(same_bits(one, r[p]));
    }
    CHECK(std::memcmp(legs.rotation.data(), alone.rotation.data(),
                      legs.rotation.size() * sizeof(Quat)) == 0);
  }

  // A chain that does not fit gives InvalidChain for every pose; the others still solve.
  {
    SweepData bad = make_sweep(0x5334'000Aull, 8);
    bad.chains[1].mid = bad.chains[2].mid;
    std::vector<TwoBoneResult> r(bad.targets.size());
    REQUIRE(solve_two_bone_batch(
        bad.skeleton, std::span<const TwoBoneChain>(bad.chains.data(), bad.chains.size()),
        std::span<const TwoBoneTarget>(bad.targets.data(), bad.targets.size()), bad.poses(),
        std::span<TwoBoneResult>(r.data(), r.size())));
    for (u32 p = 0; p < 8; ++p) {
      CHECK(r[p * 4 + 1].status == TwoBoneStatus::InvalidChain);
      CHECK(same_bits(r[p * 4 + 0], results[p * 4 + 0]));
      CHECK(same_bits(r[p * 4 + 2], results[p * 4 + 2]));
      CHECK(same_bits(r[p * 4 + 3], results[p * 4 + 3]));
    }
  }

  // Spans that do not add up: false, and nothing written.
  {
    SweepData odd = make_sweep(0x5334'000Aull, 4);
    const std::vector<Quat> before = odd.rotation;
    std::vector<TwoBoneResult> r(odd.targets.size());
    const std::span<const TwoBoneChain> chains(odd.chains.data(), odd.chains.size());
    const std::span<const TwoBoneTarget> targets(odd.targets.data(), odd.targets.size());
    CHECK(!solve_two_bone_batch(odd.skeleton, chains, targets.first(targets.size() - 1),
                                odd.poses(), std::span<TwoBoneResult>(r.data(), r.size())));
    CHECK(!solve_two_bone_batch(odd.skeleton, chains, targets, odd.poses(),
                                std::span<TwoBoneResult>(r.data(), r.size() - 1)));
    PoseView ragged = odd.poses();
    ragged.translation = ragged.translation.first(ragged.translation.size() - 1);
    ragged.rotation = ragged.rotation.first(ragged.rotation.size() - 1);
    ragged.scale = ragged.scale.first(ragged.scale.size() - 1);
    CHECK(!solve_two_bone_batch(odd.skeleton, chains, targets, ragged,
                                std::span<TwoBoneResult>(r.data(), r.size())));
    CHECK(std::memcmp(before.data(), odd.rotation.data(), before.size() * sizeof(Quat)) == 0);
  }
}

// The pin. 512 poses, four limbs each, through the batch form; the hash is FNV-1a over every
// solved rotation and then every result. Fails if: any bit of any solved rotation, status or
// shortfall differs from the value below, which `linux-clang-debug` (Clang 18, -O0) and
// `linux-gcc-release` (GCC 13, -O2) both produced on 2026-12-23, at x86-64-v3. A compiler that
// contracts a multiply-add, reorders a sum, or calls a C library function for any of it moves it.
// MSVC had not been run when this was pinned; `msvc-debug` and `msvc-release` both gave the same
// value on 2026-12-28.
//
// A change to the solver's arithmetic moves this on purpose: re-pin it only with the values of
// every preset named above in hand and equal, and say so in the commit.
TEST_CASE("two-bone ik: the solved bits of a pinned sweep") {
  SweepData data = make_sweep(0x5334'0BEEull, 512);
  std::vector<TwoBoneResult> results(data.targets.size());
  REQUIRE(solve_two_bone_batch(
      data.skeleton, std::span<const TwoBoneChain>(data.chains.data(), data.chains.size()),
      std::span<const TwoBoneTarget>(data.targets.data(), data.targets.size()), data.poses(),
      std::span<TwoBoneResult>(results.data(), results.size())));
  u32 statuses[5] = {0, 0, 0, 0, 0};
  u32 fallbacks = 0;
  for (const TwoBoneResult& r : results) {
    REQUIRE(static_cast<u32>(r.status) < 5);
    statuses[static_cast<u32>(r.status)] += 1;
    fallbacks += r.pole_fallback ? 1u : 0u;
  }
  // What the sweep covers, so the pin is known to stand on every branch of the solve.
  CHECK(statuses[static_cast<u32>(TwoBoneStatus::Reached)] > 100);
  CHECK(statuses[static_cast<u32>(TwoBoneStatus::TooFar)] > 100);
  CHECK(statuses[static_cast<u32>(TwoBoneStatus::TooClose)] > 10);
  CHECK(statuses[static_cast<u32>(TwoBoneStatus::InvalidChain)] == 0);
  CHECK(statuses[static_cast<u32>(TwoBoneStatus::DegenerateLimb)] == 0);
  CHECK(fallbacks > 100);

  const u64 hash = hash_of(data, results);
  char hex[17] = {};
  for (u32 i = 0; i < 16; ++i)
    hex[i] = "0123456789abcdef"[(hash >> (60 - 4 * i)) & 0xFu];
  MESSAGE("two-bone ik pinned sweep: hash 0x"
          << hex << ", reached " << statuses[static_cast<u32>(TwoBoneStatus::Reached)]
          << ", too far " << statuses[static_cast<u32>(TwoBoneStatus::TooFar)] << ", too close "
          << statuses[static_cast<u32>(TwoBoneStatus::TooClose)] << ", pole fallbacks "
          << fallbacks);
  CHECK(hash == 0xd1a99c7134e823edull);
}

// Fails if: the by-role helper solves the wrong three joints, touches a joint outside the limb,
// lets the foot turn with the shin when it was asked to stay as it was in model space, or accepts
// a mapping that lacks a role (or hides which).
TEST_CASE("two-bone ik by role: a retargeted pose's foot is put on a point") {
  // Two bodies: the clip's, and one with shorter legs and longer arms.
  const Skeleton source = humanoid(1.0f, 1.0f);
  const Skeleton target_rig = humanoid(0.8f, 1.1f);
  Retarget retarget;
  std::string error;
  REQUIRE_MESSAGE(build_retarget(source, target_rig, retarget, &error), error);

  Pose source_pose;
  rest_pose(source, source_pose);
  // A stride: the left thigh forward, the knee bent, the spine leaning, the hips moved.
  source_pose.translation[static_cast<u32>(joint_of(StandardJoint::Hips))] =
      Vec3{0.05f, 0.9f, 0.2f};
  source_pose.rotation[static_cast<u32>(joint_of(StandardJoint::Spine))] =
      quat_from_axis_angle(Vec3::unit_x(), radians(8.0f));
  source_pose.rotation[static_cast<u32>(joint_of(StandardJoint::LeftUpperLeg))] =
      quat_from_axis_angle(Vec3::unit_x(), radians(-35.0f));
  source_pose.rotation[static_cast<u32>(joint_of(StandardJoint::LeftLowerLeg))] =
      quat_from_axis_angle(Vec3::unit_x(), radians(40.0f));
  source_pose.rotation[static_cast<u32>(joint_of(StandardJoint::RightUpperLeg))] =
      quat_from_axis_angle(Vec3::unit_x(), radians(20.0f));
  Pose retargeted;
  rest_pose(target_rig, retargeted);
  retarget_pose(retarget, source_pose, retargeted);

  const JointMapping mapping = map_joints(target_rig);
  const i32 thigh = joint_of(StandardJoint::LeftUpperLeg);
  const i32 shin = joint_of(StandardJoint::LeftLowerLeg);
  const i32 foot = joint_of(StandardJoint::LeftFoot);
  REQUIRE(mapping[StandardJoint::LeftUpperLeg] == thigh);
  REQUIRE(mapping[StandardJoint::LeftLowerLeg] == shin);
  REQUIRE(mapping[StandardJoint::LeftFoot] == foot);

  const std::vector<Mat4> model_before = model_of(target_rig, retargeted);
  const Vec3 ankle = position_of(model_before, foot);
  const Vec3 hip = position_of(model_before, thigh);
  // Where the clip's body had its foot is not where this body's leg puts it; the target is the
  // ankle moved a few centimetres, as a contact would move it.
  const Vec3 target = ankle + Vec3{0.03f, 0.05f, -0.04f};
  const Vec3 knee_forward{0.0f, 0.0f, 1.0f};
  const f32 reach = 0.85f * 0.8f;
  const f32 bound = position_bound(reach, hip);

  for (const TwoBoneEnd end : {TwoBoneEnd::KeepModel, TwoBoneEnd::KeepLocal}) {
    Pose pose = retargeted;
    const TwoBoneResult result =
        solve_limb(target_rig, mapping, Limb::LeftLeg, pose, target, knee_forward, end, &error);
    CHECK(result.status == TwoBoneStatus::Reached);
    CHECK(!result.pole_fallback);
    const std::vector<Mat4> model_after = model_of(target_rig, pose);
    CHECK(length(position_of(model_after, foot) - target) <= bound);
    // The knee is on the pole's side of the hip-to-ankle line.
    const Vec3 line = normalize(target - hip);
    const Vec3 knee = position_of(model_after, shin) - hip;
    CHECK(dot(knee - line * dot(knee, line), knee_forward) > 0.0f);

    // Every joint outside the limb: every channel, bit for bit.
    TwoBoneChain chain{thigh, shin, foot, end};
    CHECK(only_the_limb_changed(retargeted, pose, chain));
    // And the limb itself did turn.
    CHECK(!same_bits(retargeted.rotation[static_cast<u32>(thigh)],
                     pose.rotation[static_cast<u32>(thigh)]));
    CHECK(!same_bits(retargeted.rotation[static_cast<u32>(shin)],
                     pose.rotation[static_cast<u32>(shin)]));

    const Mat4& foot_before = model_before[static_cast<usize>(foot)];
    const Mat4& foot_after = model_after[static_cast<usize>(foot)];
    f32 basis_moved = 0.0f;
    for (u32 c = 0; c < 3; ++c) {
      const Vec4 d = foot_after.c[c] - foot_before.c[c];
      basis_moved += std::fabs(d.x) + std::fabs(d.y) + std::fabs(d.z);
    }
    if (end == TwoBoneEnd::KeepModel) {
      // The foot's model-space axes are what they were (nine entries, 1e-5 each): it stays flat.
      CHECK(basis_moved <= 9.0e-5f);
    } else {
      // The foot's local rotation is the bits it was, so it turned with the shin.
      CHECK(same_bits(retargeted.rotation[static_cast<u32>(foot)],
                      pose.rotation[static_cast<u32>(foot)]));
      CHECK(basis_moved > 1.0e-3f);
    }
  }

  // A mapping that lacks a role is refused by the role's name, and the pose is left alone.
  {
    JointMapping lacking = mapping;
    lacking.to_skeleton[static_cast<u32>(StandardJoint::RightLowerLeg)] = k_no_joint;
    Pose pose = retargeted;
    error.clear();
    const TwoBoneResult result = solve_limb(target_rig, lacking, Limb::RightLeg, pose, target,
                                            knee_forward, TwoBoneEnd::KeepLocal, &error);
    CHECK(result.status == TwoBoneStatus::InvalidChain);
    CHECK(error.find("RightLowerLeg") != std::string::npos);
    CHECK(error.find("RightLeg") != std::string::npos);
    CHECK(std::memcmp(pose.rotation.data(), retargeted.rotation.data(),
                      sizeof(Quat) * pose.rotation.size()) == 0);
    // The left leg and both arms of the same mapping still resolve.
    TwoBoneChain chain;
    CHECK(limb_chain(target_rig, lacking, Limb::LeftLeg, TwoBoneEnd::KeepLocal, chain));
    CHECK(limb_chain(target_rig, lacking, Limb::LeftArm, TwoBoneEnd::KeepLocal, chain));
    CHECK(chain.root == joint_of(StandardJoint::LeftUpperArm));
    CHECK(chain.mid == joint_of(StandardJoint::LeftLowerArm));
    CHECK(chain.end == joint_of(StandardJoint::LeftHand));
  }
  // A role mapped to a joint that is not the child of the one above (here the toes standing in
  // for the foot, as a rig with a joint between shin and foot would look) is refused by name too.
  {
    JointMapping skipped = mapping;
    skipped.to_skeleton[static_cast<u32>(StandardJoint::LeftFoot)] =
        joint_of(StandardJoint::LeftToes);
    TwoBoneChain chain;
    error.clear();
    CHECK(!limb_chain(target_rig, skipped, Limb::LeftLeg, TwoBoneEnd::KeepLocal, chain, &error));
    CHECK(error.find("LeftFoot") != std::string::npos);
  }
  CHECK(std::string(limb_name(Limb::LeftArm)) == "LeftArm");
  CHECK(std::string(limb_name(Limb::Count)).empty());
}

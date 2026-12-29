#pragma once

// Analytic two-bone inverse kinematics (roadmap S34's first stage; docs/plan/05-simulation.md
// §5.11's "IK for feet and hands"): the solver that puts a limb's end where it is asked to be.
//
// A limb here is three joints of one skeleton, each the parent of the next: a hip, a knee and an
// ankle, or a shoulder, an elbow and a wrist. Two bones of fixed length and a target make a
// triangle whose three sides are known, so the answer is closed-form: the law of cosines places
// the middle joint along the root-to-target line and off it, and a **pole** direction says to
// which side. Nothing iterates, nothing allocates, and every solve costs the same arithmetic.
//
// **What it writes.** The root's and the mid's local rotations, and the end joint's when the
// chain asks for the end to keep its model-space rotation. It never writes a translation or a
// scale, so the bones' lengths are the pose's own, bit for bit, before and after: a target the
// limb cannot reach is **reported**, not reached by stretching.
//
// **It swings and does not twist.** Each bone is turned from where the pose had it to where the
// triangle wants it by the shortest arc, so a bone's roll about its own axis is carried from the
// input pose. That is what makes a solve whose target is where the end already is, with the pole
// where the middle already bends, leave the pose as it was (the identity case in `ik_tests.cpp`),
// and it is why the solver is a correction laid over a sampled pose and not a pose generator.
//
// **No transcendental.** The angle at the middle joint never exists as an angle: its cosine comes
// from the law of cosines and is used as a pair of lengths, and a rotation between two directions
// is the quaternion (cross, 1 + dot) normalized. The arithmetic is +, -, *, / and the square
// root, all of which IEEE 754 rounds one way, and the tree compiles with floating-point
// contraction off, so the solved bits are the same from every toolchain (the pinned sweep in
// `ik_tests.cpp`). docs/subsystems/anim.md, "Two-bone IK", has the derivation and the bounds.
//
// **What it assumes.** Local rotations are unit quaternions, which is not checked: a NaN in the
// limb's own two comes out as the identity (`normalize`'s answer) and no result reports it, and one
// above the limb is refused with the lengths. The scales of the root, the mid and
// every ancestor of the root are **uniform**: a scale is read as its x component. A non-uniform
// scale above a bone makes its length depend on its direction, which this solver does not model
// and does not detect; the end then misses by an amount no result reports. A scale whose product
// down to a bone is zero or negative (a mirrored rig) is refused: `DegenerateLimb`.

#include <core/base/types.h>
#include <core/math/math.h>
#include <domain/anim/skeleton.h>
#include <domain/anim/standard_skeleton.h>

#include <span>
#include <string>

namespace engine::anim {

// What happens to the end joint's own rotation when the two bones above it turn.
enum class TwoBoneEnd : u32 {
  // The end joint's local rotation is left alone, so it turns with the lower bone: a hand that
  // follows its forearm, a foot that follows its shin.
  KeepLocal = 0,
  // The end joint's local rotation is rewritten so its **model-space** rotation is what the pose
  // had: a foot that stays flat on the ground while the leg above it moves.
  KeepModel = 1,
};

// One limb of a skeleton. 16 bytes, kept per limb by whoever solves many (size table).
// `mid`'s parent must be `root` and `end`'s parent must be `mid`: a rig with a twist joint between
// two of them is refused (`TwoBoneStatus::InvalidChain`), because distributing a twist is a later
// stage and solving across one silently would shear the limb.
struct TwoBoneChain {
  i32 root = k_no_joint;
  i32 mid = k_no_joint;
  i32 end = k_no_joint;
  TwoBoneEnd end_rotation = TwoBoneEnd::KeepLocal;
};

// Where one limb's end should be. 24 bytes, one per solve (size table).
struct TwoBoneTarget {
  // The end joint's wanted position, in model space.
  Vec3 position{};
  // Which way the middle joint bends: a model-space **direction** (not a point; any length from
  // 1e-15 to 1e19, outside which its square leaves f32's accurate range and it counts as no pole).
  // Only its part perpendicular to the root-to-target line is used. See `pole_fallback` below for
  // a pole with no such part.
  Vec3 pole{};
};

enum class TwoBoneStatus : u8 {
  // The end joint is on the target (to the bound the subsystem page states). `shortfall` is 0.
  Reached = 0,
  // The target is farther than the two bones together. The limb is straight along the line from
  // the root to the target and `shortfall` is the distance left: |target - root| - (l1 + l2).
  TooFar,
  // The target is nearer the root than the limb can fold, |l1 - l2|. The limb is folded flat
  // along that line and `shortfall` is |l1 - l2| - |target - root|.
  TooClose,
  // The chain is not three joints of this skeleton each the parent of the next, or the pose is
  // not this skeleton's. Nothing was written.
  InvalidChain,
  // A bone of the limb has no length in this pose (or a negative one: a negative scale above it),
  // or the limb's reach or the target's distance is not a number whose square is a finite f32 (a
  // NaN, an infinity, or a length past about 1e19). Nothing was written.
  DegenerateLimb,
};

// What one solve did. 8 bytes, one per solve (size table).
struct TwoBoneResult {
  // How far the end joint is from the target, in model units; 0 when it was reached.
  f32 shortfall = 0.0f;
  TwoBoneStatus status = TwoBoneStatus::Reached;
  // The pole had no usable part perpendicular to the root-to-target line (it was parallel to it,
  // within `k_two_bone_pole_parallel_sine`, or shorter or longer than `TwoBoneTarget::pole` allows,
  // zero and not finite included), so the bend side came from
  // the fallback: **the side the pose's own middle joint is already on**, and where that is on the
  // line too (a straight limb), the perpendicular of the line toward the model axis the line is
  // least along. Both are functions of the inputs alone. The pose's own side comes first because
  // a pole that swings through the line for one tick then leaves the knee where the clip had it
  // rather than snapping it to an axis that means nothing to the character.
  bool pole_fallback = false;
  u8 reserved[2] = {0, 0};
};

// A pole is degenerate when the sine of its angle to the root-to-target line is under this. The
// perpendicular part of a pole is a difference of two nearly equal vectors there, and at 1e-3
// the direction that difference gives is still good to about 1e-4 rad in f32; below it the
// fallback is a better answer than the noise.
inline constexpr f32 k_two_bone_pole_parallel_sine = 1.0e-3f;

// Solves one limb of one pose in place. `pose` holds one local transform per joint of `skeleton`.
// Only `skeleton.parents` is read from the skeleton: the bones' lengths and every frame come from
// the pose.
TwoBoneResult solve_two_bone(const Skeleton& skeleton, PoseView pose, const TwoBoneChain& chain,
                             Vec3 target, Vec3 pole) noexcept;

// The batch form: every chain of one skeleton, across many poses, in memory order.
//
// `poses` is the arena shape (`PoseView`'s reason for existing): `pose_count` poses of
// `skeleton.joint_count()` joints laid end to end. `targets` and `results` hold one entry per
// (pose, chain), pose-major: entry `p * chains.size() + c` is chain `c` of pose `p`. So the loop
// walks the poses once, front to back, and the targets and results beside them.
//
// A chain that does not fit the skeleton gives `InvalidChain` for every pose and the other chains
// still solve. Chains of one pose are solved in the order given, each seeing what the ones before
// it wrote, which only matters when one chain's joints are ancestors of another's root.
//
// Returns false, having written nothing, when the spans do not add up: `poses` is not a whole
// number of this skeleton's poses, or `targets` or `results` is not `pose_count * chains.size()`.
bool solve_two_bone_batch(const Skeleton& skeleton, std::span<const TwoBoneChain> chains,
                          std::span<const TwoBoneTarget> targets, PoseView poses,
                          std::span<TwoBoneResult> results) noexcept;

// ---- By role ---------------------------------------------------------------------------------

// The four limbs the standard skeleton's roles name.
enum class Limb : u8 { LeftArm = 0, RightArm, LeftLeg, RightLeg, Count };

// "LeftArm", ... for diagnostics; "" out of range.
const char* limb_name(Limb limb) noexcept;

// The limb's three roles as a chain of `skeleton`: upper arm, lower arm and hand, or upper leg,
// lower leg and foot. Fails with a sentence that **names the role**: one the mapping lacks, or one
// whose joint is not the child of the role above it (a twist joint between them). Called once per
// rig, at load; the chain is what a caller keeps.
bool limb_chain(const Skeleton& skeleton, const JointMapping& mapping, Limb limb,
                TwoBoneEnd end_rotation, TwoBoneChain& out, std::string* error = nullptr);

// `limb_chain` then `solve_two_bone`, for a caller with one limb to place. A mapping that lacks a
// role gives `InvalidChain` with the sentence in `error` and leaves the pose alone.
TwoBoneResult solve_limb(const Skeleton& skeleton, const JointMapping& mapping, Limb limb,
                         PoseView pose, Vec3 target, Vec3 pole,
                         TwoBoneEnd end_rotation = TwoBoneEnd::KeepLocal,
                         std::string* error = nullptr);

}  // namespace engine::anim

// What a skinned character's matrix work costs, with nothing else in the frame.
//
// [ADR-0031](../../../docs/adr/0031-minimum-cpu-x86-64-v3.md) measured `animation.tick.lod0` 15%
// slower under `/arch:AVX2` and isolated the whole of it, by subtracting the two tiers that differ
// only in skinning, to **`anim::local_to_model` plus `anim::skinning_matrices`**: 0.967 µs an
// instance at x86-64-v2 against 1.372 µs at v3, +42%, for a 23-joint skeleton. That subtraction is
// an inference from two tick rows measured through the ECS, the pose pool and three systems; this
// file is the direct measurement it stands in for, so the next person who changes these kernels
// does not have to run a 10^4-entity world to see what they did.
//
// **The skeleton is the one the regression was found on.** `systems/animation`'s bench builds a
// 23-joint *chain* (`parent = j - 1`), and that is what is reproduced here rather than a prettier
// humanoid, so the rows below and ADR-0031's per-instance column are the same workload. A chain is
// also the honest worst case for `local_to_model`: every joint reads the matrix the previous
// iteration wrote, so the loop is one long dependency through `out[]` with no parallelism for the
// hardware to find. `anim.skeleton.humanoid_tree` is the counterweight — the same 23 joints with a
// branching parent table — because a real character's spine, two arms and two legs give four
// independent chains and a different amount of that dependency to hide.
//
// **Two population sizes, on purpose.** The `*.one` rows keep one skeleton's arrays in L1, which is
// where a dependency-chain or store-forwarding problem shows up undiluted. The `*.crowd` rows walk
// 256 instances end to end — 256 × 23 × 64 B of model matrices, about 376 KB, past this L2 — so a
// change that wins in L1 by spending bandwidth cannot hide here. A fix has to move both.
//
// Numbers and the machine's state they were taken on: docs/subsystems/anim.md.
#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/math.h>
#include <domain/anim/clip.h>
#include <domain/anim/ik.h>
#include <domain/anim/skeleton.h>
#include <foundation/bench/bench.h>

#include <cmath>
#include <memory>
#include <vector>
using namespace engine;

namespace {

constexpr u32 k_joints = 23;      // the humanoid core, as systems/animation's bench uses it
constexpr u32 k_crowd = 256;      // instances in the streaming rows
constexpr u32 k_smoke_crowd = 8;  // CTest runs every bench once, in a debug build

u32 crowd() noexcept { return bench::smoke_mode() ? k_smoke_crowd : k_crowd; }

// A 23-joint parent table. `chain` is `systems/animation`'s bench skeleton; `tree` is a humanoid's
// shape — a spine with a head, two arms and two legs hanging off it — so the two rows differ in
// exactly the thing that decides how much of `local_to_model`'s dependency chain can overlap.
void fill_parents(Vector<i32>& parents, bool tree) {
  parents.assign(k_joints, anim::k_no_joint);
  if (!tree) {
    for (u32 j = 1; j < k_joints; ++j)
      parents[j] = static_cast<i32>(j - 1);
    return;
  }
  // 0 root, 1-4 spine and head, 5-9 and 10-14 arms, 15-18 and 19-22 legs.
  constexpr i32 k_tree[k_joints] = {-1, 0,  1,  2,  3,   // spine + head
                                    2,  5,  6,  7,  8,   // left arm
                                    2,  10, 11, 12, 13,  // right arm
                                    0,  15, 16, 17,      // left leg
                                    0,  19, 20, 21};     // right leg
  for (u32 j = 0; j < k_joints; ++j)
    parents[j] = k_tree[j];
}

// A skeleton and a pose that are not the identity: an identity rotation would let nothing in the
// product be a real multiply, and a bind pose of zeros would make every translation column the
// same. The values are a fixed function of the joint index, so every run of every build starts
// from the same bits and a bit-for-bit comparison between two builds means something.
struct Rig {
  anim::Skeleton skeleton;
  anim::Pose pose;

  explicit Rig(bool tree, u32 seed = 0) {
    skeleton.resize(k_joints);
    fill_parents(skeleton.parents, tree);
    for (u32 j = 0; j < k_joints; ++j) {
      const f32 t = static_cast<f32>(j + seed) * 0.37f;
      skeleton.local_bind[j].position = Vec3{0.05f * t, 0.25f + 0.01f * t, -0.03f * t};
      skeleton.local_bind[j].rotation =
          normalize(Quat{0.1f * t, 0.2f - 0.01f * t, 0.05f * t, 1.0f});
      skeleton.local_bind[j].scale = Vec3{1.0f, 1.0f, 1.0f};
    }
    anim::compute_inverse_bind(skeleton);
    anim::rest_pose(skeleton, pose);
    // Move the pose off the bind pose, the way a sampled clip would.
    for (u32 j = 0; j < k_joints; ++j) {
      const f32 t = static_cast<f32>(j + seed) * 0.11f;
      pose.rotation[j] = normalize(Quat{0.3f * t, 0.1f, 0.2f - 0.02f * t, 0.9f});
      pose.translation[j] = pose.translation[j] + Vec3{0.01f * t, 0.0f, 0.02f * t};
    }
  }
};

// One rig, its model matrices and its skinning matrices, reused for the life of the process: the
// rig costs more to build than the kernel costs to run.
Rig& rig_for(bool tree) {
  static Rig chain{false};
  static Rig humanoid{true};
  return tree ? humanoid : chain;
}

struct Crowd {
  Vector<Rig> rigs;
  Vector<Mat4> model;  // k_crowd runs of k_joints, end to end
  Vector<anim::JointMatrix> matrices;

  Crowd() {
    const u32 count = crowd();
    rigs.reserve(count);
    for (u32 i = 0; i < count; ++i)
      rigs.emplace_back(false, i);
    model.assign(count * k_joints, Mat4::identity());
    matrices.assign(count * k_joints, anim::JointMatrix{});
  }
};

Crowd& the_crowd() {
  static Crowd crowd;
  return crowd;
}

}  // namespace

// --- one instance, hot -------------------------------------------------------------------------

// The pose-to-model composition alone: 23 `Mat4` products, each one reading the matrix the
// previous joint wrote. ADR-0031's regression lives here.
ENGINE_BENCH(anim_local_to_model_one, "anim.skeleton.local_to_model.one") {
  Rig& rig = rig_for(false);
  Vector<Mat4> model(k_joints, Mat4::identity());
  while (state.keep_running()) {
    anim::local_to_model(rig.skeleton, rig.pose, std::span<Mat4>(model.data(), model.size()));
    bench::keep(model[k_joints - 1]);
  }
  state.set_items(k_joints);
}

// The same composition over a branching humanoid: four independent chains instead of one.
ENGINE_BENCH(anim_local_to_model_tree, "anim.skeleton.humanoid_tree.one") {
  Rig& rig = rig_for(true);
  Vector<Mat4> model(k_joints, Mat4::identity());
  while (state.keep_running()) {
    anim::local_to_model(rig.skeleton, rig.pose, std::span<Mat4>(model.data(), model.size()));
    bench::keep(model[k_joints - 1]);
  }
  state.set_items(k_joints);
}

// **The other half of `local_to_model`, on its own.** The loop does two things per joint: build
// the joint's local matrix from its translation, rotation and scale, and compose it onto the
// parent's. This row is the first of those and nothing else — 23 `core/math::mat4_from_transform`
// calls — so the composition's cost can be got by subtraction and the two halves can be blamed
// separately. It is here rather than in `core/math`'s bench because it exists to explain *this*
// module's numbers: after the kernels were vectorized, `skinning_matrices` came out slightly
// faster at x86-64-v3 than at v2 while `local_to_model` stayed 26% slower, and this row is what
// says which half is still carrying that.
ENGINE_BENCH(anim_local_matrices_one, "anim.skeleton.local_matrices.one") {
  Rig& rig = rig_for(false);
  Vector<Mat4> model(k_joints, Mat4::identity());
  while (state.keep_running()) {
    for (u32 j = 0; j < k_joints; ++j) {
      model[j] = mat4_from_transform(
          Transform3{rig.pose.translation[j], rig.pose.rotation[j], rig.pose.scale[j]});
    }
    bench::keep(model[k_joints - 1]);
  }
  state.set_items(k_joints);
}

// `model[j] * inverse_bind[j]` to 3x4, 23 times: independent products, no chain.
ENGINE_BENCH(anim_skinning_matrices_one, "anim.skeleton.skinning_matrices.one") {
  Rig& rig = rig_for(false);
  Vector<Mat4> model(k_joints, Mat4::identity());
  anim::local_to_model(rig.skeleton, rig.pose, std::span<Mat4>(model.data(), model.size()));
  Vector<anim::JointMatrix> out(k_joints, anim::JointMatrix{});
  while (state.keep_running()) {
    anim::skinning_matrices(
        std::span<const Mat4>(model.data(), model.size()),
        std::span<const Mat4>(rig.skeleton.inverse_bind.data(), rig.skeleton.inverse_bind.size()),
        std::span<anim::JointMatrix>(out.data(), out.size()));
    bench::keep(out[k_joints - 1]);
  }
  state.set_items(k_joints);
}

// **The row ADR-0031 subtracted for.** Both kernels back to back is one instance's whole skinning
// cost, which is what `animation.tick.lod1` minus `animation.tick.lod2` estimated at 0.967 µs (v2)
// and 1.372 µs (v3). Compare this row against that pair, not against the two rows above.
ENGINE_BENCH(anim_skinning_one, "anim.skeleton.skinning.one") {
  Rig& rig = rig_for(false);
  Vector<Mat4> model(k_joints, Mat4::identity());
  Vector<anim::JointMatrix> out(k_joints, anim::JointMatrix{});
  while (state.keep_running()) {
    anim::local_to_model(rig.skeleton, rig.pose, std::span<Mat4>(model.data(), model.size()));
    anim::skinning_matrices(
        std::span<const Mat4>(model.data(), model.size()),
        std::span<const Mat4>(rig.skeleton.inverse_bind.data(), rig.skeleton.inverse_bind.size()),
        std::span<anim::JointMatrix>(out.data(), out.size()));
    bench::keep(out[k_joints - 1]);
  }
  state.set_items(k_joints);
}

// --- a crowd, streaming ------------------------------------------------------------------------

// The same work over 256 instances laid end to end, so the model matrices do not fit in L2 and a
// fix that trades bandwidth for arithmetic cannot look good here by accident.
ENGINE_BENCH(anim_skinning_crowd, "anim.skeleton.skinning.crowd") {
  Crowd& c = the_crowd();
  const u32 count = crowd();
  while (state.keep_running()) {
    for (u32 i = 0; i < count; ++i) {
      const Rig& rig = c.rigs[i];
      std::span<Mat4> model(c.model.data() + usize{i} * k_joints, k_joints);
      anim::local_to_model(rig.skeleton, rig.pose, model);
      anim::skinning_matrices(
          std::span<const Mat4>(model.data(), model.size()),
          std::span<const Mat4>(rig.skeleton.inverse_bind.data(), rig.skeleton.inverse_bind.size()),
          std::span<anim::JointMatrix>(c.matrices.data() + usize{i} * k_joints, k_joints));
    }
    bench::keep(c.matrices[usize{count} * k_joints - 1]);
  }
  state.set_items(u64{count} * k_joints);
}

// --- sampling a clip ---------------------------------------------------------------------------

// What one sample of a playing clip costs, by the clip's length (A48). The rig is the size of a
// game animal as an exporter writes it — 37 joints (a bird of the forest's roster) with a
// translation, a rotation and a scale track on every one, 111 tracks, each **baked** at 30 keys a
// second, Blender's default — and the clip is played forward at 60 samples a second and wrapped, so
// every sample lands at a different key and the rows read what a playing actor's tick reads. Before
// A48, `locate` walked each track's keys from the front, so the cost grew with the clip's length:
// four keys (a short hand-keyed loop), and one, two and eight seconds baked.
namespace {

constexpr u32 k_clip_joints = 37;

struct ClipFixture {
  anim::Clip clip;
  anim::Pose pose;
};

ClipFixture& clip_fixture(u32 keys) {
  static std::vector<std::unique_ptr<ClipFixture>> cache;
  static std::vector<u32> ids;
  for (usize i = 0; i < ids.size(); ++i) {
    if (ids[i] == keys) return *cache[i];
  }
  auto out = std::make_unique<ClipFixture>();
  const f32 rate = 30.0f;
  std::vector<f32> times(keys);
  for (u32 k = 0; k < keys; ++k)
    times[k] = static_cast<f32>(k) / rate;
  std::vector<f32> values;
  for (u32 j = 0; j < k_clip_joints; ++j) {
    for (u8 channel = 0; channel < 3; ++channel) {
      const u8 components = channel == anim::k_channel_rotation ? 4 : 3;
      values.assign(usize{keys} * components, 0.0f);
      for (u32 k = 0; k < keys; ++k) {
        const f32 t = static_cast<f32>(k + j) * 0.13f;
        f32* v = values.data() + usize{k} * components;
        if (components == 4) {
          const Quat q = normalize(Quat{0.1f * std::sin(t), 0.2f * std::cos(t), 0.05f, 1.0f});
          v[0] = q.x;
          v[1] = q.y;
          v[2] = q.z;
          v[3] = q.w;
        } else {
          v[0] = 0.01f * std::sin(t);
          v[1] = channel == anim::k_channel_scale ? 1.0f : 0.1f;
          v[2] = 0.01f * std::cos(t);
        }
      }
      out->clip.add_track(j, channel, anim::k_interp_linear, components,
                          std::span<const f32>(times.data(), times.size()),
                          std::span<const f32>(values.data(), values.size()));
    }
  }
  out->pose.resize(k_clip_joints);
  ids.push_back(keys);
  cache.push_back(std::move(out));
  return *cache.back();
}

}  // namespace

ENGINE_BENCH_ARGS(anim_clip_sample_keys, "anim.clip.sample.keys", 4, 31, 61, 241) {
  const u32 keys = bench::smoke_mode() ? 31u : static_cast<u32>(state.arg());
  ClipFixture& f = clip_fixture(keys);
  f32 time = 0.0f;
  while (state.keep_running()) {
    f.clip.sample(time, f.pose);
    bench::keep(f.pose.rotation[k_clip_joints - 1]);
    time += 1.0f / 60.0f;
    if (time > f.clip.duration) time -= f.clip.duration;
  }
  state.set_items(u64{k_clip_joints} * 3);
}

// --- two-bone IK -------------------------------------------------------------------------------

// What placing a limb's end costs (S34's first stage): the analytic two-bone solve, four limbs a
// character, on the humanoid tree above (the arms hang five joints under the root, the legs one,
// so the rows carry both lengths of the walk that finds the frame above a limb). Solves a second
// is the row's rate column: one item is one limb of one character.
//
// **The targets alternate between two sets**, so every solve moves its limb. Solving for the
// same target twice would make the second solve the identity, which costs the same arithmetic
// (nothing in the solver is skipped when there is nothing to do) but would let a later early-out
// look free here. Both sets are inside every limb's reach, where a walking character's are; the
// clamp's two other arms are a compare and an assignment each.
namespace {

constexpr u32 k_limbs = 4;
// The humanoid tree's limbs: upper, lower, end. The arms are 5-9 and 10-14 with a shoulder
// first; the legs are 15-18 and 19-22.
constexpr anim::TwoBoneChain k_limb_chains[k_limbs] = {
    {6, 7, 8, anim::TwoBoneEnd::KeepLocal},
    {11, 12, 13, anim::TwoBoneEnd::KeepLocal},
    {15, 16, 17, anim::TwoBoneEnd::KeepModel},
    {19, 20, 21, anim::TwoBoneEnd::KeepModel},
};

struct IkCrowd {
  anim::Skeleton skeleton;   // the tree's parents; the poses carry everything else
  Vector<Vec3> translation;  // `count` poses of k_joints, end to end: the pose pool's shape
  Vector<Quat> rotation;
  Vector<Vec3> scale;
  Vector<anim::TwoBoneTarget> targets[2];  // count * k_limbs each, pose-major
  Vector<anim::TwoBoneResult> results;
  u32 count = 0;

  explicit IkCrowd(u32 instances) : count(instances) {
    skeleton.resize(k_joints);
    fill_parents(skeleton.parents, true);
    translation.reserve(count * k_joints);
    rotation.reserve(count * k_joints);
    scale.reserve(count * k_joints);
    for (u32 i = 0; i < count; ++i) {
      const Rig rig(true, i);
      for (u32 j = 0; j < k_joints; ++j) {
        translation.push_back(rig.pose.translation[j]);
        rotation.push_back(rig.pose.rotation[j]);
        scale.push_back(rig.pose.scale[j]);
      }
      Vector<Mat4> model(k_joints, Mat4::identity());
      anim::local_to_model(rig.skeleton, rig.pose, std::span<Mat4>(model.data(), model.size()));
      for (u32 c = 0; c < k_limbs; ++c) {
        const anim::TwoBoneChain& chain = k_limb_chains[c];
        const Vec4 root = model[static_cast<u32>(chain.root)].c[3];
        const f32 bones = length(rig.pose.translation[static_cast<u32>(chain.mid)]) +
                          length(rig.pose.translation[static_cast<u32>(chain.end)]);
        const f32 t = static_cast<f32>(i * k_limbs + c) * 0.61f;
        for (u32 set = 0; set < 2; ++set) {
          // A direction that is a fixed function of the index, different for the two sets, and a
          // radius at 0.55 and 0.8 of the bones' summed length: inside the reach, off the fold.
          const Vec3 dir = normalize(
              Vec3{0.3f + 0.1f * t, set == 0 ? -1.0f : -0.6f, set == 0 ? 0.4f : -0.5f - 0.05f * t});
          anim::TwoBoneTarget target;
          target.position =
              Vec3{root.x, root.y, root.z} + dir * (bones * (set == 0 ? 0.55f : 0.8f));
          target.pole = Vec3{0.2f, 0.1f, 1.0f};
          targets[set].push_back(target);
        }
      }
    }
    results.assign(count * k_limbs, anim::TwoBoneResult{});
  }

  anim::PoseView poses() noexcept {
    return anim::PoseView(std::span<Vec3>(translation.data(), translation.size()),
                          std::span<Quat>(rotation.data(), rotation.size()),
                          std::span<Vec3>(scale.data(), scale.size()));
  }

  void solve(u32 set) noexcept {
    anim::solve_two_bone_batch(
        skeleton, std::span<const anim::TwoBoneChain>(k_limb_chains, k_limbs),
        std::span<const anim::TwoBoneTarget>(targets[set].data(), targets[set].size()), poses(),
        std::span<anim::TwoBoneResult>(results.data(), results.size()));
  }
};

}  // namespace

// One character's four limbs, everything in L1: the solve's arithmetic with no bandwidth in it.
ENGINE_BENCH(anim_ik_two_bone_one, "anim.ik.two_bone.one") {
  static IkCrowd one(1);
  u32 set = 0;
  while (state.keep_running()) {
    one.solve(set);
    bench::keep(one.rotation[k_joints - 1]);
    bench::keep(one.results[k_limbs - 1]);
    set ^= 1u;
  }
  state.set_items(k_limbs);
}

// 256 characters' limbs through the batch form, poses end to end as the pose pool keeps them:
// 1024 solves an iteration, the rate a tick's foot and hand placement would be planned from.
ENGINE_BENCH(anim_ik_two_bone_crowd, "anim.ik.two_bone.crowd") {
  static IkCrowd many(crowd());
  u32 set = 0;
  while (state.keep_running()) {
    many.solve(set);
    bench::keep(many.rotation[usize{many.count} * k_joints - 1]);
    bench::keep(many.results[usize{many.count} * k_limbs - 1]);
    set ^= 1u;
  }
  state.set_items(u64{many.count} * k_limbs);
}

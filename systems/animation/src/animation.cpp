#include "animation_log.h"

#include <core/base/assert.h>
#include <domain/ecs/components.h>
#include <domain/ecs/identity.h>
#include <foundation/tunables/tunables.h>
#include <systems/animation/animation.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <mutex>
#include <schemas/animation_ecs.h>
#include <schemas/animation_graph_ecs.h>

namespace engine::animation {

ENGINE_LOG_CATEGORY_DEFINE(log_animation, "animation");

namespace {

// ---- tunables (ADR-0011) ----------------------------------------------------------------------
//
// The LOD band boundaries, in metres of observer score **for the reference actor** (visibility.h):
// one whose limbs travel a metre, seen through a lens of 1,000 pixels a radian. A host's importance
// carries the actor's own travel, the view's lens and the actor's bias (`motion_importance`), so a
// boundary of `D` metres is a threshold of `1000 / D` pixels of limb travel on the screen, and the
// defaults are 4, 1 and 1/3 of a pixel (animation.md, "The LOD policy: what the eye can see", has
// the derivation of each). Until A44 they were 12 / 40 / 120 m of plain distance, which froze a
// deer at 40 m on a 2160-row screen where its legs still swung twenty pixels.
// `tunables::Float` takes f64: a float literal here is a widening conversion and
// -Wdouble-promotion is an error on both Linux compilers.
tunables::Float lod_near{"animation.lod.near", 250.0, 0.0, 1.0e6,
                         "Reference metres (1000/D px of limb travel) under which every tick"};
tunables::Float lod_mid{"animation.lod.mid", 1000.0, 0.0, 1.0e6,
                        "Reference metres (1000/D px of limb travel) under which skinned"};
tunables::Float lod_far{"animation.lod.far", 3000.0, 0.0, 1.0e6,
                        "Reference metres (1000/D px of limb travel) under which sampled"};
tunables::Float lod_hysteresis{"animation.lod.hysteresis", 0.15, 0.0, 4.0,
                               "Demotion tests the band boundary widened by this fraction"};
tunables::Int lod_max_promotions{"animation.lod.max_promotions", 64, 1, 1 << 20,
                                 "Instances that may re-acquire a pose slot in one tick"};
tunables::Int lod_max_demotions{"animation.lod.max_demotions", 256, 1, 1 << 20,
                                "Instances that may release a pose slot in one tick"};

// The pose program's batch (S35 stage 2; animation.md "Graphs: the pose program"): instances a
// kernel runs over per op. The design sizes it so `batch × registers × joints × 40` bytes stays in
// L2 (64 × 3 × 23 × 40 = 177 KB); `animation.graph.batch/<B>` measures the choice.
tunables::Int graph_batch{"animation.graph.batch", 64, 1, 4096,
                          "Graph-driven instances the pose program evaluates op by op at once"};

f32 clamp01(f32 v) noexcept { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }

// The playhead, advanced by `delta` seconds of clip time. Looping wraps into [0, duration) and is
// exact for a delta that is an exact binary fraction of the duration, which is what makes the
// analytic catch-up below equal to having ticked: both go through this one function, one with a
// tick's worth of delta and one with a hundred ticks' worth.
f32 advance_time(f32 time, f32 delta, bool looping, f32 duration) noexcept {
  f32 at = time + delta;
  if (looping && duration > 0.0f) {
    at = std::fmod(at, duration);
    if (at < 0.0f) at += duration;
    return at;
  }
  if (at < 0.0f) return 0.0f;
  return at > duration ? duration : at;
}

// Per-thread scratch. A cross-fade needs somewhere to put the incoming clip's pose before it is
// mixed into the slot, and composing model transforms needs a matrix per joint; both are
// per-instance working sets that must not be shared between flecs' worker stages. One thread_local
// per worker grows to the widest skeleton it has seen and then never allocates again, which is
// what "no allocations in the frame loop in steady state" means for a system whose instances are
// not all the same size.
struct Scratch {
  Vector<Vec3> translation;
  Vector<Quat> rotation;
  Vector<Vec3> scale;
  Vector<Mat4> model;

  anim::PoseView pose(u32 joints) {
    if (rotation.size() < joints) {
      translation.resize(joints);
      rotation.resize(joints);
      scale.resize(joints);
    }
    return anim::PoseView{std::span<Vec3>(translation.data(), joints),
                          std::span<Quat>(rotation.data(), joints),
                          std::span<Vec3>(scale.data(), joints)};
  }
  std::span<Mat4> matrices(u32 joints) {
    if (model.size() < joints) model.resize(joints);
    return {model.data(), joints};
  }
};

Scratch& scratch() {
  thread_local Scratch instance;
  return instance;
}

// Does this instance update on this tick? A divisor of 0 is LOD3 and never does.
bool updates_now(const AnimationLod& lod, u64 tick) noexcept {
  if (lod.divisor == 0) return false;
  if (lod.divisor == 1) return true;
  return (tick + lod.phase) % lod.divisor == 0;
}

}  // namespace

// ---- the LOD policy ----------------------------------------------------------------------------

LodPlan lod_plan(u8 tier) noexcept {
  switch (tier) {
    case 0: return LodPlan{1, true, true, true};
    case 1: return LodPlan{2, false, true, true};
    case 2: return LodPlan{4, false, false, true};
    default: return LodPlan{0, false, false, false};
  }
}

sim::TierParams tier_params() noexcept {
  sim::TierParams params;
  params.tier_count = k_tier_count;
  params.boundaries[0] = static_cast<f32>(lod_near.get());
  params.boundaries[1] = static_cast<f32>(lod_mid.get());
  params.boundaries[2] = static_cast<f32>(lod_far.get());
  params.hysteresis = static_cast<f32>(lod_hysteresis.get());
  params.max_promotions = static_cast<u32>(lod_max_promotions.get());
  params.max_demotions = static_cast<u32>(lod_max_demotions.get());
  // The importance is the rule's (visibility.h): a ten-centimetre wing at a kilometre through a
  // 1080-row lens is 1e-4 of the reference, and the tier code's default floor of 1/16 would score
  // it as if it were a metre limb sixteen times nearer. The floor stays only to keep a zero (a skin
  // with no travel) from dividing by zero.
  params.min_importance = 1.0e-6f;
  return params;
}

u8 lod_tier(f32 observer_score, u8 current, const sim::TierParams& params) noexcept {
  // Exactly `sim::TierAssignment`'s rule for one entity: the tight boundary promotes, the widened
  // one demotes, and a score between the two leaves the entity where it is. Written here rather
  // than called through `assign_tiers` because that one takes SoA arrays of a population; the
  // test pins the two against each other on the same params so they cannot drift.
  const u8 tight = sim::TierAssignment::tier_of(observer_score, params);
  if (tight < current) return tight;
  const f32 widen = 1.0f + (params.hysteresis > 0.0f ? params.hysteresis : 0.0f);
  const u8 wide = sim::TierAssignment::tier_of(observer_score / widen, params);
  return wide > current ? wide : current;
}

// ---- the capability ------------------------------------------------------------------------

AnimationSystem::AnimationSystem(Library& clips, const AnimationConfig& config) : library_(&clips) {
  if (config.reserve_joints != 0) poses_.reserve(config.reserve_joints);
}

void AnimationSystem::install(ecs::SimWorld& sim) {
  flecs::world& world = sim.world();
  world_ = &world;

  // Seam 1: the components come from the schema IDL, through the header schemac generated. This
  // is the only place this capability's types become known to the world, and it is one call.
  register_animation_components(world);
  // And a graph-driven entity's two (animation_graph.schema). Registered whether or not a graph is
  // ever added: a component type is a row of flecs' metadata, and no entity carries one until a
  // host attaches a graph, so a world with no graph matches no query over them.
  register_animation_graph_components(world);

  const sim::ComponentMask lod = ecs::mask_of<AnimationLod>(world);
  const sim::ComponentMask player_and_instance =
      ecs::mask_of<AnimationPlayer, SkeletonInstance>(world);
  const sim::ComponentMask all =
      ecs::mask_of<AnimationPlayer, SkeletonInstance, AnimationLod>(world);
  const sim::ComponentMask instance_and_lod = ecs::mask_of<SkeletonInstance, AnimationLod>(world);
  const sim::ComponentMask graph_components =
      ecs::mask_of<AnimationGraphInput, AnimationGraphState>(world);
  const sim::ComponentMask graph_and_instance =
      ecs::mask_of<AnimationGraphInput, AnimationGraphState, SkeletonInstance, AnimationLod>(world);

  // The capability's own storage, named so the schedule can order two systems by it. Registered
  // here rather than at namespace scope because the registry is the process's and a static
  // initializer ordering question is not worth having for two ids read once per world.
  const sim::ResourceMask pose_pool = sim::resource_mask(k_resource_pose_pool);
  const sim::ResourceMask joint_matrices = sim::resource_mask(k_resource_joint_matrices);

  // Seam 2: each system declares itself to the engine and its body to flecs, in one call.
  //
  // **What orders the three.** `advance_players` writes `AnimationPlayer` and `SkeletonInstance`
  // and `sample_poses` reads both, so that ordering is a component conflict and always was.
  // `build_skinning_matrices` must run after `sample_poses`, and what one writes and the other
  // reads is the *pose pool* — not a component, and for good reasons (see pose_pool.h). That is
  // now declarable: `sample_poses` writes the `animation.pose_pool` resource and
  // `build_skinning_matrices` reads it, so the schedule puts them in successive waves for exactly
  // the reason the code requires it, and all three systems sit in the phase they belong in.

  descs_[0] = sim::SystemDesc{};
  descs_[0].name = "animation.advance_players";
  descs_[0].phase = k_phase_advance;
  descs_[0].reads = lod;
  descs_[0].writes = player_and_instance;
  descs_[0].tiers = 0b0111u;  // LOD0..LOD2; a frozen instance is not advanced at all
  descs_[0].determinism = sim::Determinism::Hashed;
  descs_[0].context = this;
  ecs::register_system(sim, descs_[0], [this](flecs::world& w, flecs::entity phase) {
    return w
        .system<AnimationPlayer, SkeletonInstance, const AnimationLod>("animation.advance_players")
        .kind(phase)
        .multi_threaded()
        .run([this](flecs::iter& it) { advance_players(it); });
  });

  // S35 stage 2: a graph-driven entity's control pass (the scheduler owns the tick: the pass is a
  // system, never a call a host makes on the world's behalf). It matches only entities with no
  // player — the walker, whose host drives its graph into a player (stage 1), is not one — so its
  // query and `advance_players`' are disjoint and the two share a wave.
  descs_[1] = sim::SystemDesc{};
  descs_[1].name = "animation.graph_control";
  descs_[1].phase = k_phase_advance;
  descs_[1].reads = lod;
  descs_[1].writes = graph_components;
  descs_[1].tiers = 0b0111u;
  descs_[1].determinism = sim::Determinism::Hashed;
  descs_[1].context = this;
  ecs::register_system(sim, descs_[1], [this](flecs::world& w, flecs::entity phase) {
    return w
        .system<AnimationGraphInput, AnimationGraphState, const AnimationLod>(
            "animation.graph_control")
        .without<AnimationPlayer>()
        .kind(phase)
        .multi_threaded()
        .run([this](flecs::iter& it) { control_graphs(it); });
  });

  descs_[2] = sim::SystemDesc{};
  descs_[2].name = "animation.sample_poses";
  descs_[2].phase = k_phase_sample;
  descs_[2].reads = all;
  descs_[2].writes_resources = pose_pool;
  descs_[2].tiers = 0b0111u;
  descs_[2].determinism = sim::Determinism::Hashed;
  descs_[2].context = this;
  ecs::register_system(sim, descs_[2], [this](flecs::world& w, flecs::entity phase) {
    return w
        .system<const AnimationPlayer, const SkeletonInstance, const AnimationLod>(
            "animation.sample_poses")
        .kind(phase)
        .multi_threaded()
        .run([this](flecs::iter& it) { sample_poses(it); });
  });

  // The pose program for the same entities: registered before the matrices, which read the pose
  // pool it writes.
  descs_[3] = sim::SystemDesc{};
  descs_[3].name = "animation.graph_sample";
  descs_[3].phase = k_phase_sample;
  descs_[3].reads = graph_and_instance;
  descs_[3].writes_resources = pose_pool;
  descs_[3].tiers = 0b0111u;
  descs_[3].determinism = sim::Determinism::Hashed;
  descs_[3].context = this;
  ecs::register_system(sim, descs_[3], [this](flecs::world& w, flecs::entity phase) {
    return w
        .system<const AnimationGraphInput, const AnimationGraphState, const SkeletonInstance,
                const AnimationLod>("animation.graph_sample")
        .without<AnimationPlayer>()
        .kind(phase)
        .multi_threaded()
        .run([this](flecs::iter& it) { sample_graphs(it); });
  });

  descs_[4] = sim::SystemDesc{};
  descs_[4].name = "animation.build_skinning_matrices";
  descs_[4].phase = k_phase_skin;
  descs_[4].reads = instance_and_lod;
  descs_[4].reads_resources = pose_pool;
  descs_[4].writes_resources = joint_matrices;
  descs_[4].tiers = 0b0011u;  // only the tiers whose plan says `skin`
  // ADR-0010's other stance: the matrices are output nothing reads back into gameplay, and they
  // are rebuilt from the playhead after a load, so they are not in the sim hash.
  descs_[4].determinism = sim::Determinism::Derived;
  descs_[4].context = this;
  ecs::register_system(sim, descs_[4], [this](flecs::world& w, flecs::entity phase) {
    return w.system<const SkeletonInstance, const AnimationLod>("animation.build_skinning_matrices")
        .kind(phase)
        .multi_threaded()
        .run([this](flecs::iter& it) { build_skinning_matrices(it); });
  });

  ENGINE_LOG_INFO(log_animation, "capability installed",
                  log::field("skeletons", library_->skeleton_count()),
                  log::field("clips", library_->clip_count()));
}

// ---- the tick ----------------------------------------------------------------------------------

void AnimationSystem::advance_players(flecs::iter& it) {
  // The tick and the step are read once per invocation, not once per entity. Bound to a named
  // world first: GCC 13+ reads a reference obtained through a temporary `flecs::world` wrapper as
  // dangling, although the component lives in the world and not in the wrapper.
  const flecs::world world_ref = it.world();
  const u64 tick = world_ref.get<SimTick>().value;
  const f32 step = it.delta_time();
  const Library& clips = *library_;
  u32 advanced = 0;

  while (it.next()) {
    auto players = it.field<AnimationPlayer>(0);
    auto instances = it.field<SkeletonInstance>(1);
    auto lods = it.field<const AnimationLod>(2);
    for (auto row : it) {
      const AnimationLod& lod = lods[row];
      if (!updates_now(lod, tick)) continue;
      AnimationPlayer& player = players[row];
      SkeletonInstance& instance = instances[row];

      // The clip handles are `Id128` because that is what a save holds; the *lookup* is a hash and
      // has no business in a per-instance loop, so the resolved index is cached on the instance
      // and checked by a 16-byte compare against the library's own record. A clip set from JSON
      // through `WorldCommands`, or by a game writing the component directly, arrives with no
      // cached index and is resolved here — once, on the tick it changed.
      instance.clip_index = clips.resolve_clip(player.clip, instance.clip_index);
      instance.fade_index = clips.resolve_clip(player.fade_clip, instance.fade_index);

      // A divisor of n means this instance is visited every n ticks, so it owes n ticks of clip
      // time when it is. The average rate is therefore the same at every tier and a promoted
      // instance never has to catch up for having been at LOD1.
      const f32 delta = step * static_cast<f32>(lod.divisor) * player.speed;

      if (instance.clip_index != Library::k_not_found) {
        player.time = advance_time(player.time, delta, player.looping,
                                   clips.clip_data(instance.clip_index).duration);
      }
      if (!player.fade_clip.is_null()) {
        if (instance.fade_index != Library::k_not_found) {
          player.fade_time = advance_time(player.fade_time, delta, player.fade_looping,
                                          clips.clip_data(instance.fade_index).duration);
        }
        player.fade_elapsed += step * static_cast<f32>(lod.divisor);
        if (player.fade_elapsed >= player.fade_seconds) {
          // The fade is over: the incoming clip *is* the clip. Collapsing here rather than in the
          // sampler is what keeps the sampler free of state changes and therefore parallel.
          player.clip = player.fade_clip;
          player.time = player.fade_time;
          player.looping = player.fade_looping;
          player.fade_clip = Id128{};
          player.fade_time = 0.0f;
          player.fade_elapsed = 0.0f;
          player.fade_seconds = 0.0f;
          instance.clip_index = instance.fade_index;
          instance.fade_index = Library::k_not_found;
        }
      }
      ++advanced;
    }
  }
  if (world_ref.get_stage_id() == 0) stats_.players = advanced;
}

void AnimationSystem::sample_poses(flecs::iter& it) {
  const flecs::world world_ref = it.world();
  const u64 tick = world_ref.get<SimTick>().value;
  const Library& clips = *library_;
  u32 sampled = 0;
  u32 skipped = 0;

  while (it.next()) {
    auto players = it.field<const AnimationPlayer>(0);
    auto instances = it.field<const SkeletonInstance>(1);
    auto lods = it.field<const AnimationLod>(2);
    for (auto row : it) {
      const AnimationLod& lod = lods[row];
      const SkeletonInstance& instance = instances[row];
      if (instance.pose_slot == k_no_slot) continue;
      if (!updates_now(lod, tick)) {
        ++skipped;
        continue;
      }
      const AnimationPlayer& player = players[row];
      const anim::Skeleton& skeleton = clips.skeleton_data(instance.skeleton_index);
      const anim::PoseView out = poses_.pose(instance.pose_slot);
      // A clip writes only the joints its tracks name, so the slot starts at the bind pose and a
      // joint nothing animates holds the bind value rather than the previous instance's.
      anim::rest_pose(skeleton, out);
      if (instance.clip_index != Library::k_not_found)
        clips.clip_data(instance.clip_index).sample(player.time, out, player.looping);

      const bool fading = instance.fade_index != Library::k_not_found && player.fade_seconds > 0.0f;
      if (fading) {
        const f32 t = clamp01(player.fade_elapsed / player.fade_seconds);
        if (lod.interpolate) {
          const anim::PoseView incoming = scratch().pose(instance.joints);
          anim::rest_pose(skeleton, incoming);
          clips.clip_data(instance.fade_index)
              .sample(player.fade_time, incoming, player.fade_looping);
          anim::blend(out, incoming, t, out);
        } else if (t >= 0.5f) {
          // Interpolation off: the fade is a cut at its midpoint. At LOD1 the character is a few
          // pixels across and the blend is the first thing that stops being visible, while
          // sampling a second clip is the larger of the two costs.
          clips.clip_data(instance.fade_index).sample(player.fade_time, out, player.fade_looping);
        }
      }

      if (player.weight < 0.999f) {
        // A weight below 1 fades the player toward the skeleton's own bind pose. The guard is a
        // per-instance branch and not a per-joint one, and the common case skips a whole blend.
        const anim::PoseView rest = scratch().pose(instance.joints);
        anim::rest_pose(skeleton, rest);
        anim::blend(rest, out, player.weight < 0.0f ? 0.0f : player.weight, out);
      }
      ++sampled;
    }
  }
  if (world_ref.get_stage_id() == 0) {
    stats_.sampled = sampled;
    stats_.skipped_tier = skipped;
  }
}

void AnimationSystem::build_skinning_matrices(flecs::iter& it) {
  const flecs::world world_ref = it.world();
  const u64 tick = world_ref.get<SimTick>().value;
  const Library& clips = *library_;
  u32 skinned = 0;

  while (it.next()) {
    auto instances = it.field<const SkeletonInstance>(0);
    auto lods = it.field<const AnimationLod>(1);
    for (auto row : it) {
      const AnimationLod& lod = lods[row];
      if (!lod.skin) continue;
      const SkeletonInstance& instance = instances[row];
      if (instance.pose_slot == k_no_slot) continue;
      if (!updates_now(lod, tick)) continue;

      const anim::Skeleton& skeleton = clips.skeleton_data(instance.skeleton_index);
      const std::span<Mat4> model = scratch().matrices(instance.joints);
      anim::local_to_model(skeleton, poses_.pose(instance.pose_slot), model);
      anim::skinning_matrices(
          std::span<const Mat4>(model.data(), model.size()),
          std::span<const Mat4>(skeleton.inverse_bind.data(), skeleton.inverse_bind.size()),
          poses_.matrices(instance.pose_slot));
      ++skinned;
    }
  }
  if (world_ref.get_stage_id() == 0) stats_.skinned = skinned;
}

// ---- graph-driven entities (S35 stage 2) --------------------------------------------------------

namespace {

// Per worker: the pose program's evaluator and the batch it is filling. Both grow to the largest
// batch the worker has seen and never shrink, so a steady tick allocates nothing.
struct GraphScratch {
  PoseEvaluator evaluator;
  Vector<GraphInstance> batch;
  // Stage 4, per batch entry: its pose slot and what its inertialization asks this tick (below).
  Vector<u32> slots;
  Vector<u8> inertial;
  // The entries capturing a transition this flush, and per capture two states and three poses:
  // the source this tick and the target one tick back, evaluated through the same program, and
  // what was shown one tick back (the pool slot before the program overwrites it).
  Vector<u32> captures;
  Vector<AnimationGraphState> virtual_states;
  Vector<GraphInstance> virtual_batch;
  Vector<Vec3> translation;
  Vector<Quat> rotation;
  Vector<Vec3> scale;
};

// What a graph-driven instance's inertialization asks of the sample pass this tick.
constexpr u8 k_inertial_none = 0;
constexpr u8 k_inertial_capture = 1;  // a transition starts: capture its offsets, show the source
constexpr u8 k_inertial_apply = 2;    // one in flight: the target plus the offsets
constexpr u8 k_inertial_release = 3;  // its slot is held and nothing is in flight: give it back

bool graph_inertializes(const CompiledGraph& g) noexcept {
  for (const ControlTransition& t : g.transitions) {
    if (t.blend == static_cast<u8>(GraphBlend::Inertialize)) return true;
  }
  return false;
}

GraphScratch& graph_scratch() {
  thread_local GraphScratch instance;
  return instance;
}

}  // namespace

void AnimationSystem::control_graphs(flecs::iter& it) {
  const flecs::world world_ref = it.world();
  const u64 tick = world_ref.get<SimTick>().value;
  const f32 step = it.delta_time();
  u32 controlled = 0;
  const CompiledGraph* graph = nullptr;
  GraphStep steps[k_graph_max_machines];

  while (it.next()) {
    auto inputs = it.field<AnimationGraphInput>(0);
    auto states = it.field<AnimationGraphState>(1);
    auto lods = it.field<const AnimationLod>(2);
    for (auto row : it) {
      const AnimationLod& lod = lods[row];
      if (!updates_now(lod, tick)) continue;
      AnimationGraphInput& input = inputs[row];
      // The lookup is a scan of the library by id; a run of one graph's instances does it once.
      if (graph == nullptr || graph->id != input.graph) graph = graphs_.find(input.graph);
      if (graph == nullptr) continue;
      // A divisor of n visits the instance every n ticks, so it owes n ticks of clock, as a
      // player's playhead does.
      (void)graph_control(*graph, input, states[row], step * static_cast<f32>(lod.divisor), steps);
      ++controlled;
    }
  }
  if (world_ref.get_stage_id() == 0) stats_.graph_controlled = controlled;
}

void AnimationSystem::sample_graphs(flecs::iter& it) {
  const flecs::world world_ref = it.world();
  const u64 tick = world_ref.get<SimTick>().value;
  const f32 step = it.delta_time();
  const Library& clips = *library_;
  const u32 batch = static_cast<u32>(graph_batch.get());
  GraphScratch& scratch = graph_scratch();
  scratch.batch.clear();
  const CompiledGraph* graph = nullptr;
  u32 skeleton_index = Library::k_not_found;
  u32 sampled = 0;
  scratch.slots.clear();
  scratch.inertial.clear();

  // ---- stage 4: inertialized transitions (animation.md, "Graphs: inertialization") ----
  // What an instance's inertialization asks this tick. Its base machine holds an inertialization
  // as a cross-fade whose duration is negated (graph_control), weighed as the target alone; the
  // tick it starts (elapsed 0) captures the offsets, the ticks after add them, and a slot held
  // with nothing in flight (finished, cut by a cross-fade, or at a tier that does not
  // interpolate: LOD1's cut opens no slot) goes back.
  const auto inertial_mode = [&](const CompiledGraph& g, const AnimationGraphState& st,
                                 const AnimationLod& lod, u32 pose_slot) -> u8 {
    if (pose_slot >= inertial_.size()) return k_inertial_none;
    const u32 m = g.base_machine;
    const bool live = st.graph == g.id && st.revision == g.revision && st.state[m] != 0;
    const bool flight = live && lod.interpolate && st.next[m] != 0 && st.duration[m] < 0.0f;
    const bool held = inertial_[pose_slot].slot != InertialArena::k_none;
    if (flight && st.elapsed[m] == 0.0f) return k_inertial_capture;
    if (flight && held) return k_inertial_apply;
    return held ? k_inertial_release : k_inertial_none;
  };
  // Three poses a capture, laid end to end in the worker's scratch: 0 what was shown one tick
  // back, 1 the source this tick, 2 the target one tick back.
  const auto scratch_pose = [&](u32 capture, u32 which, u32 joints) {
    const usize at = (usize{capture} * 3u + which) * joints;
    return anim::PoseView(std::span<Vec3>(scratch.translation.data() + at, joints),
                          std::span<Quat>(scratch.rotation.data() + at, joints),
                          std::span<Vec3>(scratch.scale.data() + at, joints));
  };
  const auto prepare_captures = [&](const CompiledGraph& g, u32 joints) {
    const u32 n = scratch.captures.size();
    const u32 cells = n * 3u * joints;
    if (scratch.rotation.size() < cells) {
      scratch.translation.resize(cells);
      scratch.rotation.resize(cells);
      scratch.scale.resize(cells);
    }
    scratch.virtual_states.clear();
    scratch.virtual_batch.clear();
    const u32 m = g.base_machine;
    for (u32 c = 0; c < n; ++c) {
      const u32 i = scratch.captures[c];
      const anim::PoseView shown = poses_.pose(scratch.slots[i]);
      const anim::PoseView prev = scratch_pose(c, 0, joints);
      std::copy(shown.translation.begin(), shown.translation.end(), prev.translation.begin());
      std::copy(shown.rotation.begin(), shown.rotation.end(), prev.rotation.begin());
      std::copy(shown.scale.begin(), shown.scale.end(), prev.scale.begin());
      // The source: the machine in the state it leaves, alone. The target one tick back: in the
      // state it enters, at its clock, alone.
      AnimationGraphState source = *scratch.batch[i].state;
      source.next[m] = 0;
      source.duration[m] = 0.0f;
      source.elapsed[m] = 0.0f;
      AnimationGraphState target = *scratch.batch[i].state;
      target.state[m] = target.next[m];
      target.time[m] = target.next_time[m];
      target.next[m] = 0;
      target.duration[m] = 0.0f;
      target.elapsed[m] = 0.0f;
      // A phase-locked target is sampled at its group's phase, so one tick back is the phase the
      // instance was last sampled at (S35-4b: without it the target's velocity read as zero, and a
      // change into the walker's walk or run moved at the target's speed plus the source's).
      const u32 pose_slot = scratch.slots[i];
      if (pose_slot < inertial_.size()) {
        target.phase[0] = inertial_[pose_slot].phase_prev[0];
        target.phase[1] = inertial_[pose_slot].phase_prev[1];
      }
      scratch.virtual_states.push_back(source);
      scratch.virtual_states.push_back(target);
    }
    // Built after every state is in place, so the pointers do not move.
    for (u32 c = 0; c < n; ++c) {
      const GraphInstance& gi = scratch.batch[scratch.captures[c]];
      GraphInstance& source = scratch.virtual_batch.emplace_back(gi);
      source.state = &scratch.virtual_states[2u * c];
      source.out = scratch_pose(c, 1, joints);
      GraphInstance& target = scratch.virtual_batch.emplace_back(gi);
      target.state = &scratch.virtual_states[2u * c + 1u];
      target.lead = 0.0f;  // the tick's start: the pose shown one tick back
      target.out = scratch_pose(c, 2, joints);
    }
  };
  const auto inertialize = [&](const CompiledGraph& g, u32 i) {
    Inertial& in = inertial_[scratch.slots[i]];
    const GraphInstance& gi = scratch.batch[i];
    const u8 mode = scratch.inertial[i];
    if (mode == k_inertial_release) {
      const std::lock_guard<std::mutex> lock(inertial_lock_);
      arenas_[in.skeleton]->release(in.slot);
      in = Inertial{};
      return;
    }
    if (mode == k_inertial_apply) {
      in.t += gi.lead;
      inertial_apply(arenas_[in.skeleton]->slot(in.slot), in.t, in.duration, gi.out);
      return;
    }
    // A capture. The source as it shows this tick: an inertialization it interrupts goes on in it
    // (Holden's `off_x = (src_x + off_x) - dst_x`), and the pose shown one tick back has it too.
    u32 c = 0;
    while (scratch.captures[c] != i)
      ++c;
    const u32 joints = gi.out.joint_count();
    const anim::PoseView source = scratch_pose(c, 1, joints);
    if (in.slot != InertialArena::k_none) {
      inertial_apply(arenas_[in.skeleton]->slot(in.slot), in.t + gi.lead, in.duration, source);
    } else {
      const u32 skeleton = poses_.skeleton_of(scratch.slots[i]);
      if (skeleton >= arenas_.size() || !arenas_[skeleton]) return;
      const std::lock_guard<std::mutex> lock(inertial_lock_);
      in.slot = arenas_[skeleton]->acquire();
      in.skeleton = skeleton;
      if (in.slot == InertialArena::k_none) {  // past the arena's limit: the target at once
        in = Inertial{};
        return;
      }
    }
    const std::span<InertialJoint> offsets = arenas_[in.skeleton]->slot(in.slot);
    inertial_capture(source, scratch_pose(c, 0, joints), gi.out, scratch_pose(c, 2, joints),
                     gi.lead, offsets);
    in.t = 0.0f;
    in.duration = -gi.state->duration[g.base_machine];
    inertial_apply(offsets, 0.0f, in.duration, gi.out);
  };

  // A batch is one graph's instances of one skeleton; a change of either flushes it. The
  // component pointers it holds stay valid for the whole run: nothing moves a table mid-system.
  const auto flush = [&] {
    if (!scratch.batch.empty() && graph != nullptr) {
      const anim::Skeleton& skeleton = clips.skeleton_data(skeleton_index);
      // Stage 4: what the transitions starting this tick need besides the program's output.
      scratch.captures.clear();
      for (u32 i = 0; i < scratch.batch.size(); ++i) {
        if (scratch.inertial[i] == k_inertial_capture) scratch.captures.push_back(i);
      }
      if (!scratch.captures.empty()) prepare_captures(*graph, skeleton.joint_count());
      scratch.evaluator.evaluate(
          *graph, clips, skeleton,
          std::span<const GraphInstance>(scratch.batch.data(), scratch.batch.size()), batch);
      if (!scratch.captures.empty()) {
        scratch.evaluator.evaluate(*graph, clips, skeleton,
                                   std::span<const GraphInstance>(scratch.virtual_batch.data(),
                                                                  scratch.virtual_batch.size()),
                                   batch);
      }
      for (u32 i = 0; i < scratch.batch.size(); ++i) {
        if (scratch.inertial[i] != k_inertial_none) inertialize(*graph, i);
        // The phases this sample was taken at, for a capture on the instance's next one.
        if (scratch.slots[i] < inertial_.size()) {
          inertial_[scratch.slots[i]].phase_prev[0] = scratch.batch[i].state->phase[0];
          inertial_[scratch.slots[i]].phase_prev[1] = scratch.batch[i].state->phase[1];
        }
      }
    }
    scratch.batch.clear();
    scratch.slots.clear();
    scratch.inertial.clear();
  };

  while (it.next()) {
    auto inputs = it.field<const AnimationGraphInput>(0);
    auto states = it.field<const AnimationGraphState>(1);
    auto instances = it.field<const SkeletonInstance>(2);
    auto lods = it.field<const AnimationLod>(3);
    for (auto row : it) {
      const SkeletonInstance& instance = instances[row];
      if (instance.pose_slot == k_no_slot) continue;
      const AnimationLod& lod = lods[row];
      if (!updates_now(lod, tick)) continue;
      const AnimationGraphInput& input = inputs[row];
      const CompiledGraph* g =
          graph != nullptr && graph->id == input.graph ? graph : graphs_.find(input.graph);
      if (g == nullptr || g->program.empty()) continue;
      if (g != graph || instance.skeleton_index != skeleton_index) {
        flush();
        graph = g;
        skeleton_index = instance.skeleton_index;
      }
      GraphInstance& gi = scratch.batch.emplace_back();
      gi.input = &input;
      gi.state = &states[row];
      gi.lead = step * static_cast<f32>(lod.divisor);
      gi.interpolate = lod.interpolate;
      gi.out = poses_.pose(instance.pose_slot);
      scratch.slots.push_back(instance.pose_slot);
      scratch.inertial.push_back(inertial_mode(*g, states[row], lod, instance.pose_slot));
      if (scratch.batch.size() >= batch) flush();
      ++sampled;
    }
  }
  flush();
  if (world_ref.get_stage_id() == 0) stats_.graph_sampled = sampled;
}

// ---- inertialization's slots (S35 stage 4) ------------------------------------------------------

void AnimationSystem::reserve_inertial(u32 pose_slot) {
  if (pose_slot == k_no_slot) return;
  if (inertial_.size() <= pose_slot) inertial_.resize(pose_slot + 1u);
  const u32 skeleton = poses_.skeleton_of(pose_slot);
  if (arenas_.size() <= skeleton) arenas_.resize(skeleton + 1u);
  if (!arenas_[skeleton])
    arenas_[skeleton] = std::make_unique<InertialArena>(poses_.joint_count(pose_slot));
}

void AnimationSystem::release_inertial(u32 pose_slot) noexcept {
  if (pose_slot >= inertial_.size()) return;
  Inertial& in = inertial_[pose_slot];
  if (in.slot != InertialArena::k_none) {
    const std::lock_guard<std::mutex> lock(inertial_lock_);
    arenas_[in.skeleton]->release(in.slot);
  }
  in = Inertial{};
}

u32 AnimationSystem::inertial_slots_held() const noexcept {
  u32 n = 0;
  for (const std::unique_ptr<InertialArena>& arena : arenas_) {
    if (arena) n += arena->held();
  }
  return n;
}

usize AnimationSystem::inertial_bytes() const noexcept {
  usize n = inertial_.capacity() * sizeof(Inertial) +
            arenas_.capacity() * sizeof(std::unique_ptr<InertialArena>);
  for (const std::unique_ptr<InertialArena>& arena : arenas_) {
    if (arena) n += sizeof(InertialArena) + arena->bytes();
  }
  return n;
}

// ---- instances ----------------------------------------------------------------------------------

bool AnimationSystem::attach(flecs::entity entity, const Id128& skeleton, const Id128& clip) {
  const u32 skeleton_index = library_->skeleton_index(skeleton);
  if (skeleton_index == Library::k_not_found) {
    ENGINE_LOG_WARN(log_animation, "attach: the library does not hold this skeleton",
                    log::field("hi", skeleton.hi), log::field("lo", skeleton.lo));
    return false;
  }
  const anim::Skeleton& data = library_->skeleton_data(skeleton_index);

  SkeletonInstance instance;
  instance.skeleton = skeleton;
  instance.skeleton_index = skeleton_index;
  instance.joints = data.joint_count();
  instance.pose_slot = poses_.acquire(skeleton_index, instance.joints);
  instance.clip_index = library_->clip_index(clip);
  instance.fade_index = Library::k_not_found;
  // The rest pose, so a slot is never a frame of whatever the previous occupant left. A skeleton
  // with no joints gets no slot, and is not counted as a promotion.
  if (instance.pose_slot != k_no_slot) {
    anim::rest_pose(data, poses_.pose(instance.pose_slot));
    ++stats_.promotions;
  }

  AnimationPlayer player;
  if (const AnimationPlayer* existing = entity.try_get<AnimationPlayer>()) player = *existing;
  player.clip = clip;

  AnimationLod lod;
  const LodPlan plan = lod_plan(0);
  lod.tier = 0;
  lod.divisor = plan.divisor;
  lod.interpolate = plan.interpolate;
  lod.skin = plan.skin;
  lod.phase = instance.pose_slot == k_no_slot
                  ? u8{0}
                  : static_cast<u8>(instance.pose_slot % (plan.divisor != 0 ? plan.divisor : 1u));

  entity.set<AnimationPlayer>(player);
  entity.set<SkeletonInstance>(instance);
  entity.set<AnimationLod>(lod);
  return true;
}

void AnimationSystem::detach(flecs::entity entity) {
  if (SkeletonInstance* instance = entity.try_get_mut<SkeletonInstance>()) {
    if (instance->pose_slot != k_no_slot) {
      release_inertial(instance->pose_slot);
      poses_.release(instance->pose_slot);
      ++stats_.demotions;
    }
  }
  entity.remove<SkeletonInstance>();
  entity.remove<AnimationLod>();
}

bool AnimationSystem::play(flecs::entity entity, const Id128& clip, f32 seconds, bool looping) {
  AnimationPlayer* player = entity.try_get_mut<AnimationPlayer>();
  if (player == nullptr) return false;
  if (library_->clip_index(clip) == Library::k_not_found) return false;

  if (!player->fade_clip.is_null()) {
    // A fade started while one is in flight collapses the one in flight to its target first, so a
    // state machine that changes its mind twice in three ticks cannot accumulate layers. What is
    // lost is the half-finished first fade, which is what the caller asked for by starting a
    // second one.
    player->clip = player->fade_clip;
    player->time = player->fade_time;
    player->looping = player->fade_looping;
  }
  if (seconds <= 0.0f || player->clip.is_null()) {
    player->clip = clip;
    player->time = 0.0f;
    player->looping = looping;
    player->fade_clip = Id128{};
    player->fade_seconds = 0.0f;
    player->fade_elapsed = 0.0f;
    player->fade_time = 0.0f;
  } else {
    player->fade_clip = clip;
    player->fade_time = 0.0f;
    player->fade_looping = looping;
    player->fade_elapsed = 0.0f;
    player->fade_seconds = seconds;
  }
  if (SkeletonInstance* instance = entity.try_get_mut<SkeletonInstance>()) {
    instance->clip_index = library_->clip_index(player->clip);
    instance->fade_index = library_->clip_index(player->fade_clip);
  }
  return true;
}

// ---- LOD ------------------------------------------------------------------------------------

void AnimationSystem::apply_tier(flecs::entity entity, u8 tier) {
  SkeletonInstance* instance = entity.try_get_mut<SkeletonInstance>();
  AnimationLod* lod = entity.try_get_mut<AnimationLod>();
  if (instance == nullptr || lod == nullptr) return;
  const u8 clamped = tier < k_tier_count ? tier : static_cast<u8>(k_tier_count - 1);
  if (lod->tier == clamped && instance->pose_slot != k_no_slot) return;

  const LodPlan plan = lod_plan(clamped);
  const bool was_animated = instance->pose_slot != k_no_slot;
  const GameTime now = world_ != nullptr ? world_->get<GameTime>() : GameTime{};

  if (was_animated && !plan.animated) {
    // The playhead stops here and the slot goes back. `frozen_at_us` is what makes the promotion
    // below a jump rather than a rewind.
    lod->frozen_at_us = now.us;
    release_inertial(instance->pose_slot);
    poses_.release(instance->pose_slot);
    instance->pose_slot = k_no_slot;
    ++stats_.demotions;
  } else if (!was_animated && plan.animated) {
    bool inertial = false;
    if (!entity.has<AnimationPlayer>()) {
      // A graph-driven entity (S35 stage 2): its machines' clocks over the gap, the same way.
      AnimationGraphInput* input = entity.try_get_mut<AnimationGraphInput>();
      AnimationGraphState* state = entity.try_get_mut<AnimationGraphState>();
      const CompiledGraph* graph = input != nullptr ? graphs_.find(input->graph) : nullptr;
      inertial = graph != nullptr && graph_inertializes(*graph);
      if (graph != nullptr && state != nullptr) {
        graph_catch_up(*graph, *input, *state,
                       static_cast<f32>(GameTime{now.us - lod->frozen_at_us}.seconds()));
      }
    }
    if (AnimationPlayer* player = entity.try_get_mut<AnimationPlayer>()) {
      // **Analytically, not by ticking.** A clip's playhead is affine in elapsed time and its wrap
      // is a modulo, so "where would it be after t seconds" is closed form — the same
      // `advance_time` the tick calls, with the whole gap as its delta. That is `domain/sim`'s
      // summarizer contract (equivalence, determinism from stated inputs, idempotence over a
      // partition) met exactly rather than approximately, which is why LOD3 can be *not animated*
      // instead of animated cheaply: nothing pops in time on the way back.
      const f32 gap = static_cast<f32>(GameTime{now.us - lod->frozen_at_us}.seconds());
      const u32 clip_index = library_->clip_index(player->clip);
      if (clip_index != Library::k_not_found) {
        player->time = advance_time(player->time, gap * player->speed, player->looping,
                                    library_->clip_data(clip_index).duration);
      }
      if (!player->fade_clip.is_null()) {
        const u32 fade_index = library_->clip_index(player->fade_clip);
        if (fade_index != Library::k_not_found) {
          player->fade_time =
              advance_time(player->fade_time, gap * player->speed, player->fade_looping,
                           library_->clip_data(fade_index).duration);
        }
        player->fade_elapsed += gap;
        if (player->fade_elapsed >= player->fade_seconds) {
          player->clip = player->fade_clip;
          player->time = player->fade_time;
          player->looping = player->fade_looping;
          player->fade_clip = Id128{};
          player->fade_time = 0.0f;
          player->fade_elapsed = 0.0f;
          player->fade_seconds = 0.0f;
        }
      }
    }
    instance->pose_slot = poses_.acquire(instance->skeleton_index, instance->joints);
    if (instance->pose_slot != k_no_slot) {
      anim::rest_pose(library_->skeleton_data(instance->skeleton_index),
                      poses_.pose(instance->pose_slot));
      if (inertial) reserve_inertial(instance->pose_slot);
    }
    ++stats_.promotions;
  }

  lod->tier = clamped;
  lod->divisor = plan.divisor;
  lod->interpolate = plan.interpolate;
  lod->skin = plan.skin;
  lod->phase = instance->pose_slot == k_no_slot
                   ? u8{0}
                   : static_cast<u8>(instance->pose_slot % (plan.divisor != 0 ? plan.divisor : 1u));
}

// ---- the Id128-addressed surface (ADR-0028 seam 3) -------------------------------------------
//
// One resolution each, through the world's identity map, and then the flecs form above. They
// exist so that a host which may not see flecs — an app, ADR-0028 seam 5 — can still own an
// animated world; see the header for the argument.

bool AnimationSystem::attach(const Id128& entity, const Id128& skeleton, const Id128& clip) {
  if (world_ == nullptr) return false;
  const flecs::entity found = ecs::entity_for(*world_, entity);
  return found != 0 && attach(found, skeleton, clip);
}

bool AnimationSystem::play(const Id128& entity, const Id128& clip, f32 seconds, bool looping) {
  if (world_ == nullptr) return false;
  const flecs::entity found = ecs::entity_for(*world_, entity);
  return found != 0 && play(found, clip, seconds, looping);
}

bool AnimationSystem::set_playhead(const Id128& entity, f32 time, f32 speed) {
  if (world_ == nullptr) return false;
  const flecs::entity found = ecs::entity_for(*world_, entity);
  if (found == 0) return false;
  AnimationPlayer* player = found.try_get_mut<AnimationPlayer>();
  if (player == nullptr) return false;
  player->time = time;
  player->speed = speed;
  return true;
}

bool AnimationSystem::set_playhead(const Id128& entity, f32 time, f32 fade_time, f32 speed) {
  if (world_ == nullptr) return false;
  const flecs::entity found = ecs::entity_for(*world_, entity);
  if (found == 0) return false;
  AnimationPlayer* player = found.try_get_mut<AnimationPlayer>();
  if (player == nullptr) return false;
  player->time = time;
  if (!player->fade_clip.is_null()) player->fade_time = fade_time;
  player->speed = speed;
  return true;
}

bool AnimationSystem::joint_run(const Id128& entity, u32& first, u32& count) const {
  first = 0;
  count = 0;
  if (world_ == nullptr) return false;
  const flecs::entity found = ecs::entity_for(*world_, entity);
  if (found == 0) return false;
  const SkeletonInstance* instance = found.try_get<SkeletonInstance>();
  if (instance == nullptr || instance->pose_slot == k_no_slot) return false;
  first = poses_.first_joint(instance->pose_slot);
  count = poses_.joint_count(instance->pose_slot);
  return true;
}

bool AnimationSystem::player(const Id128& entity, AnimationPlayer& out) const {
  if (world_ == nullptr) return false;
  const flecs::entity found = ecs::entity_for(*world_, entity);
  if (found == 0) return false;
  const AnimationPlayer* player = found.try_get<AnimationPlayer>();
  if (player == nullptr) return false;
  out = *player;
  return true;
}

bool AnimationSystem::holds(const Id128& entity) const {
  return world_ != nullptr && ecs::entity_for(*world_, entity) != 0;
}

bool AnimationSystem::skeleton(const Id128& entity, Id128& out) const {
  if (world_ == nullptr) return false;
  const flecs::entity found = ecs::entity_for(*world_, entity);
  if (found == 0) return false;
  const SkeletonInstance* instance = found.try_get<SkeletonInstance>();
  if (instance == nullptr) return false;
  out = instance->skeleton;
  return true;
}

// ---- graphs (S35 stage 1) ----------------------------------------------------------------------

bool AnimationSystem::add_graph(const GraphDesc& desc, std::string& why) {
  CompiledGraph compiled;
  if (!compile_graph(desc, library_, compiled, why)) return false;
  (void)graphs_.add(std::move(compiled));
  return true;
}

bool AnimationSystem::add_graph(const GraphDesc& desc, const Id128& skeleton, std::string& why) {
  const u32 index = library_->skeleton_index(skeleton);
  if (index == Library::k_not_found) {
    why = "graph '" + desc.graph.name + "': no such skeleton in the library";
    return false;
  }
  CompiledGraph compiled;
  if (!compile_graph(desc, library_, compiled, why, &library_->skeleton_data(index))) return false;
  if (compiled.skeleton_joints != 0) compiled.skeleton = skeleton;
  (void)graphs_.add(std::move(compiled));
  return true;
}

bool AnimationSystem::attach_graph(const Id128& entity, const Id128& graph) {
  if (world_ == nullptr) return false;
  const CompiledGraph* compiled = graphs_.find(graph);
  if (compiled == nullptr) return false;
  const flecs::entity found = ecs::entity_for(*world_, entity);
  if (found == 0) return false;
  AnimationGraphInput input;
  AnimationGraphState state;
  init_graph_instance(*compiled, input, state);
  found.set<AnimationGraphInput>(input);
  found.set<AnimationGraphState>(state);
  return true;
}

bool AnimationSystem::has_graph(const Id128& entity) const {
  if (world_ == nullptr) return false;
  const flecs::entity found = ecs::entity_for(*world_, entity);
  return found != 0 && found.has<AnimationGraphInput>() && found.has<AnimationGraphState>();
}

u32 AnimationSystem::control_graph(const Id128& entity, std::span<const f32> values, u32 triggers,
                                   f32 dt, GraphEnter* entered) {
  if (world_ == nullptr) return 0;
  const flecs::entity found = ecs::entity_for(*world_, entity);
  if (found == 0) return 0;
  AnimationGraphInput* input = found.try_get_mut<AnimationGraphInput>();
  AnimationGraphState* state = found.try_get_mut<AnimationGraphState>();
  if (input == nullptr || state == nullptr) return 0;
  const CompiledGraph* graph = graphs_.find(input->graph);
  if (graph == nullptr) return 0;
  animation::set_graph_inputs(*graph, *input, values, triggers);
  GraphStep steps[k_graph_max_machines];
  const u32 mask = graph_control(*graph, *input, *state, dt, steps);
  for (u32 m = 0; m < graph->machines.size(); ++m)
    entered[m] = graph_enter(*graph, m, steps[m]);
  return mask;
}

bool AnimationSystem::apply_graph_step(const Id128& entity, const GraphEnter& enter) {
  if (world_ == nullptr || enter.state == nullptr) return false;
  const flecs::entity found = ecs::entity_for(*world_, entity);
  if (found == 0) return false;
  const StateInfo& to = *enter.state;
  if (to.blend) return false;  // a Blend1D is the pose program's (stage 2); a player plays one clip
  if (to.clip.empty()) {
    AnimationPlayer* player = found.try_get_mut<AnimationPlayer>();
    if (player == nullptr) return false;
    const f32 speed = player->speed;
    *player = AnimationPlayer{};
    player->speed = speed;
    if (SkeletonInstance* instance = found.try_get_mut<SkeletonInstance>()) {
      instance->clip_index = Library::k_not_found;
      instance->fade_index = Library::k_not_found;
    }
    return true;
  }
  if (!play(found, to.clip_id, enter.fade_s, to.looping)) return false;
  if (!to.synced) {
    if (AnimationPlayer* player = found.try_get_mut<AnimationPlayer>()) player->speed = to.rate;
  }
  return true;
}

bool AnimationSystem::attach_graph(const Id128& entity, const Id128& graph, const Id128& skeleton) {
  if (world_ == nullptr) return false;
  const CompiledGraph* compiled = graphs_.find(graph);
  if (compiled == nullptr || compiled->program.empty()) return false;
  if (compiled->skeleton_joints != 0 && compiled->skeleton != skeleton) return false;
  const flecs::entity found = ecs::entity_for(*world_, entity);
  if (found == 0 || found.has<AnimationPlayer>()) return false;
  const u32 skeleton_index = library_->skeleton_index(skeleton);
  if (skeleton_index == Library::k_not_found) return false;
  const anim::Skeleton& data = library_->skeleton_data(skeleton_index);

  // The instance and its tier as `attach` gives a player's, with no clip: the program samples.
  SkeletonInstance instance;
  instance.skeleton = skeleton;
  instance.skeleton_index = skeleton_index;
  instance.joints = data.joint_count();
  instance.pose_slot = poses_.acquire(skeleton_index, instance.joints);
  instance.clip_index = Library::k_not_found;
  instance.fade_index = Library::k_not_found;
  if (instance.pose_slot != k_no_slot) {
    anim::rest_pose(data, poses_.pose(instance.pose_slot));
    ++stats_.promotions;
    if (graph_inertializes(*compiled)) reserve_inertial(instance.pose_slot);
  }
  AnimationLod lod;
  const LodPlan plan = lod_plan(0);
  lod.divisor = plan.divisor;
  lod.interpolate = plan.interpolate;
  lod.skin = plan.skin;
  AnimationGraphInput input;
  AnimationGraphState state;
  init_graph_instance(*compiled, input, state);
  found.set<SkeletonInstance>(instance);
  found.set<AnimationLod>(lod);
  found.set<AnimationGraphInput>(input);
  found.set<AnimationGraphState>(state);
  return true;
}

bool AnimationSystem::drive_by_graph(const Id128& entity, const Id128& graph,
                                     const Id128& skeleton) {
  if (world_ == nullptr) return false;
  const flecs::entity found = ecs::entity_for(*world_, entity);
  if (found == 0 || !found.has<AnimationPlayer>()) return false;
  // What `attach_graph` would refuse is refused before anything is removed.
  const CompiledGraph* compiled = graphs_.find(graph);
  if (compiled == nullptr || compiled->program.empty()) return false;
  if (compiled->skeleton_joints != 0 && compiled->skeleton != skeleton) return false;
  if (library_->skeleton_index(skeleton) == Library::k_not_found) return false;
  const AnimationLod* lod = found.try_get<AnimationLod>();
  const u8 tier = lod != nullptr ? lod->tier : u8{0};
  detach(found);
  found.remove<AnimationPlayer>();
  found.remove<AnimationGraphInput>();
  found.remove<AnimationGraphState>();
  if (!attach_graph(entity, graph, skeleton)) return false;
  if (tier != 0) apply_tier(found, tier);
  return true;
}

bool AnimationSystem::set_graph_inputs(const Id128& entity, std::span<const f32> values,
                                       u32 triggers) {
  if (world_ == nullptr) return false;
  const flecs::entity found = ecs::entity_for(*world_, entity);
  if (found == 0) return false;
  AnimationGraphInput* input = found.try_get_mut<AnimationGraphInput>();
  if (input == nullptr) return false;
  const CompiledGraph* graph = graphs_.find(input->graph);
  if (graph == nullptr) return false;
  animation::set_graph_inputs(*graph, *input, values, triggers);
  return true;
}

bool AnimationSystem::graph_state(const Id128& entity, AnimationGraphState& out) const {
  if (world_ == nullptr) return false;
  const flecs::entity found = ecs::entity_for(*world_, entity);
  if (found == 0) return false;
  const AnimationGraphState* state = found.try_get<AnimationGraphState>();
  if (state == nullptr) return false;
  out = *state;
  return true;
}

void AnimationSystem::set_tier(flecs::entity entity, u8 tier) { apply_tier(entity, tier); }

void AnimationSystem::set_tier(const Id128& entity, u8 tier) {
  if (world_ == nullptr) return;
  const flecs::entity found = ecs::entity_for(*world_, entity);
  if (found != 0) apply_tier(found, tier);
}

sim::MaterializationHooks AnimationSystem::hooks() noexcept {
  sim::MaterializationHooks row;
  row.name = "animation";
  row.context = this;
  row.tiers = 0x0Fu;  // every tier: the transition into and out of LOD3 is the interesting one
  // The record came off disk, so it names its entity with the `Id128` that survived the trip, and
  // the identity map is what turns that into something to act on. This capability does not *bring*
  // an entity into the world — it attaches a pose to one that is already there — so what it
  // returns is the handle for the entity it found, and a null handle when there is none.
  row.materialize = [](void* context, const sim::EntityRecord& record, u8 tier) {
    AnimationSystem* self = static_cast<AnimationSystem*>(context);
    if (self->world_ == nullptr) return sim::EntityHandle{};
    const flecs::entity entity = ecs::entity_for(*self->world_, record.entity);
    if (!entity.is_valid()) return sim::EntityHandle{};
    self->apply_tier(entity, tier);
    return ecs::handle_of(entity);
  };
  // The other three act on something already live this tick, so they take the runtime handle and
  // keep nothing (ADR-0028 seam 3); `ecs::entity_of` is the one place that knows what is in one.
  row.promote = [](void* context, sim::EntityHandle entity, u8, u8 to) {
    AnimationSystem* self = static_cast<AnimationSystem*>(context);
    if (self->world_ == nullptr) return;
    const flecs::entity found = ecs::entity_of(*self->world_, entity);
    if (found.is_valid()) self->apply_tier(found, to);
  };
  row.demote = [](void* context, sim::EntityHandle entity, u8, u8 to) {
    AnimationSystem* self = static_cast<AnimationSystem*>(context);
    if (self->world_ == nullptr) return;
    const flecs::entity found = ecs::entity_of(*self->world_, entity);
    if (found.is_valid()) self->apply_tier(found, to);
  };
  // The pose slot is given back whichever reason the entity goes for.
  row.dematerialize = [](void* context, sim::EntityHandle entity, sim::LeaveReason) {
    AnimationSystem* self = static_cast<AnimationSystem*>(context);
    if (self->world_ == nullptr) return;
    const flecs::entity found = ecs::entity_of(*self->world_, entity);
    if (found.is_valid()) self->detach(found);
  };
  return row;
}

Mat4 AnimationSystem::joint_model_transform(const SkeletonInstance& instance, u32 joint) const {
  if (instance.pose_slot == k_no_slot || joint >= instance.joints) return Mat4::identity();
  const anim::Skeleton& skeleton = library_->skeleton_data(instance.skeleton_index);
  const std::span<Mat4> model = scratch().matrices(instance.joints);
  anim::local_to_model(skeleton, poses_.pose(instance.pose_slot), model);
  return model[joint];
}

}  // namespace engine::animation

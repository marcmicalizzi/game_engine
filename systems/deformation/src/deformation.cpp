#include <core/base/assert.h>
#include <core/log/log.h>
#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/ecs/identity.h>
#include <systems/deformation/deformation.h>

#include <algorithm>
#include <cmath>
#include <schemas/deformation_ecs.h>
#include <schemas/world_ecs.h>
#include <span>
#include <utility>

namespace engine::deformation {

ENGINE_LOG_CATEGORY_DEFINE(log_deformation, "deformation");

namespace {

// The physics world's bodies, under the name every system that touches them gives the scheduler:
// `bodies.push` and `bodies.step` write it (docs/subsystems/bodies.md, "The tick"). The same words
// as in systems/bodies/src/bodies.cpp, which this module does not link: change both or neither.
constexpr const char* k_world_resource = "bodies.world";

// The report runs at every tier, though a cage is made at one: the world is stepped at every tier,
// so what its cages cost is there to be read at every tier too.
constexpr u8 k_every_tier = 0xFFu;

// Below this squared length an orientation points nowhere.
constexpr f32 k_min_quat_length_squared = 1.0e-6f;

bool has_cage_at(u8 tier) noexcept {
  return tier < 8 && ((static_cast<u32>(k_cage_tiers) >> tier) & 1u) != 0;
}

bool pose_ok(const world::Transform& transform) noexcept {
  const Quat q = transform.orientation;
  const f32 squared = dot(q, q);
  // `world_cell_valid` is false for a NaN and for an infinity.
  return world_cell_valid(transform.position) && std::isfinite(squared) &&
         squared >= k_min_quat_length_squared;
}

// The same cage, whatever else the component says: `gameplay` is not something one is made from.
bool same_cage(const DeformableVolume& a, const DeformableVolume& b) noexcept {
  return a.volume == b.volume && a.role == b.role;
}

}  // namespace

const char* refusal_name(Refusal refusal) noexcept {
  switch (refusal) {
    case Refusal::None:
      return "none";
    case Refusal::Taken:
      return "taken";
    case Refusal::Size:
      return "size";
    case Refusal::Attached:
      return "attached";
    case Refusal::Unknown:
      return "unknown";
    case Refusal::Pose:
      return "pose";
    case Refusal::Full:
      return "full";
    case Refusal::Backend:
      return "backend";
  }
  return "unnamed";
}

void count_step(BudgetReport& report, const physics::SoftBodyBudget& budget) noexcept {
  report.last = budget;
  ++report.ticks;
  if (budget.ambient_over_ms > 0.0f) ++report.ambient_over;
  if (budget.hero_over_ms > 0.0f) ++report.hero_over;
  if (budget.hero_count > 1) ++report.heroes_over;
  report.worst_ambient_ms = std::max(report.worst_ambient_ms, budget.ambient_ms);
  report.worst_hero_ms = std::max(report.worst_hero_ms, budget.hero_ms);
}

DeformationSystem::~DeformationSystem() {
  if (sim_ == nullptr) return;
  if (removed_observer_ != 0)
    flecs::entity(sim_->world().c_ptr(), removed_observer_).destruct();
  for (Slot& slot : slots_)
    remove_cage(slot);
}

void DeformationSystem::install(ecs::SimWorld& sim, sim::SimScheduler& scheduler,
                                physics::World& physics) {
  ENGINE_VERIFY(sim_ == nullptr, "deformation: a DeformationSystem is installed once");
  ENGINE_VERIFY(physics.initialized(), "deformation: the physics world is not initialized");
  sim_ = &sim;
  physics_ = &physics;
  steps_seen_ = physics.stats().steps;
  flecs::world& world = sim.world();
  world::register_world_components(world);
  register_deformation_components(world);

  // An entity destroyed, or stripped of its `DeformableVolume`, by something other than the driver
  // takes its cage with it. On the driver's own path the hook below has let go first and this finds
  // nothing.
  const flecs::entity observer =
      world.observer<const DeformableVolume>("engine::deformation::volume_removed")
          .event(flecs::OnRemove)
          .each([this](flecs::entity entity, const DeformableVolume& /*volume*/) {
            release(ecs::id_of(entity));
          });
  removed_observer_ = observer.id();

  // A phase after the step, whoever makes it, so what is read is this tick's.
  sim::SystemDesc desc;
  desc.name = "deformation.report";
  desc.phase = sim::TickPhase::PostPhysics;
  desc.reads_resources = sim::resource_mask(k_world_resource);
  desc.tiers = k_every_tier;
  desc.determinism = sim::Determinism::Derived;
  desc.context = this;
  desc.tick = &DeformationSystem::report_tick;
  scheduler.add_system(desc);
}

sim::MaterializationHooks DeformationSystem::hooks() noexcept {
  sim::MaterializationHooks hooks;
  hooks.name = "deformation";
  hooks.context = this;
  // Every tier, though a cage is only made at one: an entity materialized at tier 2 is followed
  // from there, so that promoting it finds it.
  hooks.tiers = 0x0Fu;
  hooks.materialize = &DeformationSystem::materialize_hook;
  hooks.promote = &DeformationSystem::tier_hook;
  hooks.demote = &DeformationSystem::tier_hook;
  hooks.dematerialize = &DeformationSystem::dematerialize_hook;
  return hooks;
}

// ---- volumes -----------------------------------------------------------------------------------

Refusal DeformationSystem::add_volume(const Id128& id, const physics::SoftBodyDesc& desc) {
  Refusal refusal = Refusal::None;
  if (id.is_null() || volume_by_id_.contains(id)) {
    refusal = Refusal::Taken;
  } else if (desc.vertices.size() < 2 || desc.vertices.size() > physics::k_cage_elements_max) {
    refusal = Refusal::Size;
  } else if (!desc.attachments.empty()) {
    // They name bodies of one physics world, or points of one placement; a volume is neither's.
    refusal = Refusal::Attached;
  }
  if (refusal != Refusal::None) {
    log_refusal(refusal, id);
    return refusal;
  }
  Volume volume;
  volume.vertices.append(desc.vertices);
  volume.inverse_masses.append(desc.inverse_masses);
  volume.edges.append(desc.edges);
  volume.volumes.append(desc.volumes);
  volume.faces.append(desc.faces);
  volume.desc = desc;
  // The caller's arrays may be gone by the time a cage is made from this.
  volume.desc.vertices = {};
  volume.desc.inverse_masses = {};
  volume.desc.edges = {};
  volume.desc.volumes = {};
  volume.desc.attachments = {};
  volume.desc.faces = {};
  volume_by_id_.insert(id, volumes_.size());
  volumes_.push_back(std::move(volume));
  return Refusal::None;
}

VolumeStats DeformationSystem::stats() const noexcept {
  VolumeStats out;
  out.volumes = volumes_.size();
  out.entities = by_id_.size();
  out.made = made_;
  out.removed = removed_;
  for (const Slot& slot : slots_) {
    if (slot.refused) ++out.refused;
    if (slot.cage.is_null()) continue;
    ++out.cages;
    if (slot.params.role == VolumeRole::Hero) ++out.heroes;
    if (slot.params.gameplay) ++out.gameplay;
    if (slot.wide) ++out.wide;
  }
  return out;
}

physics::SoftBodyId DeformationSystem::cage_of(const Id128& entity) const noexcept {
  const u32* index = by_id_.find_value(entity);
  return index != nullptr ? slots_[*index].cage : physics::SoftBodyId{};
}

// ---- the hooks ---------------------------------------------------------------------------------

sim::EntityHandle DeformationSystem::materialize_hook(void* context,
                                                      const sim::EntityRecord& record, u8 tier) {
  static_cast<DeformationSystem*>(context)->follow(record.entity, tier);
  return sim::EntityHandle{};
}

void DeformationSystem::tier_hook(void* context, sim::EntityHandle entity, u8 /*from*/, u8 to) {
  auto* self = static_cast<DeformationSystem*>(context);
  const flecs::entity e = ecs::entity_of(self->sim_->world(), entity);
  if (e.is_valid()) self->set_tier(ecs::id_of(e), to);
}

void DeformationSystem::dematerialize_hook(void* context, sim::EntityHandle entity) {
  auto* self = static_cast<DeformationSystem*>(context);
  const flecs::entity e = ecs::entity_of(self->sim_->world(), entity);
  if (e.is_valid()) self->release(ecs::id_of(e));
}

// The entity is new, or its record was edited. `tier` is the caller's, which the driver passes the
// same on every call, so it counts only at first sight: after that the entity's tier is what the
// tier hooks last said.
void DeformationSystem::follow(const Id128& id, u8 tier) {
  const flecs::entity e = ecs::entity_for(sim_->world(), id);
  const DeformableVolume* params = e.is_valid() ? e.try_get<DeformableVolume>() : nullptr;
  const world::Transform* transform = e.is_valid() ? e.try_get<world::Transform>() : nullptr;
  if (params == nullptr || transform == nullptr) {
    release(id);
    return;
  }

  u32 index = 0;
  if (const u32* held = by_id_.find_value(id)) {
    index = *held;
    Slot& slot = slots_[index];
    if (!slot.cage.is_null() && same_cage(slot.params, *params) && slot.seen == *transform) {
      // An edit of something else: the cage keeps its shape and its speed.
      slot.params.gameplay = params->gameplay;
      return;
    }
    remove_cage(slot);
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
    by_id_.insert(id, index);
  }
  Slot& slot = slots_[index];
  slot.params = *params;
  slot.seen = *transform;
  make_cage(slot);
}

void DeformationSystem::set_tier(const Id128& id, u8 tier) {
  const u32* held = by_id_.find_value(id);
  if (held == nullptr) return;
  Slot& slot = slots_[*held];
  slot.tier = tier;
  if (!has_cage_at(tier)) {
    remove_cage(slot);
    return;
  }
  if (!slot.cage.is_null()) return;
  // Back in reach: a cage at rest where the entity is now, of what it is now.
  const flecs::entity e = ecs::entity_for(sim_->world(), id);
  const DeformableVolume* params = e.is_valid() ? e.try_get<DeformableVolume>() : nullptr;
  const world::Transform* transform = e.is_valid() ? e.try_get<world::Transform>() : nullptr;
  if (params == nullptr || transform == nullptr) return;
  remove_cage(slot);  // a refusal is judged again, and counted once
  slot.params = *params;
  slot.seen = *transform;
  make_cage(slot);
}

void DeformationSystem::release(const Id128& id) {
  const u32* held = by_id_.find_value(id);
  if (held == nullptr) return;
  const u32 index = *held;
  remove_cage(slots_[index]);
  slots_[index] = Slot{};
  free_.push_back(index);
  by_id_.erase(id);
}

// ---- cages -------------------------------------------------------------------------------------

void DeformationSystem::make_cage(Slot& slot) {
  if (!has_cage_at(slot.tier)) return;
  const u32* held = volume_by_id_.find_value(slot.params.volume);
  if (held == nullptr) {
    refuse(slot, Refusal::Unknown);
    return;
  }
  if (!pose_ok(slot.seen)) {
    refuse(slot, Refusal::Pose);
    return;
  }
  const Volume& volume = volumes_[*held];
  physics::SoftBodyDesc desc = volume.desc;
  desc.vertices = std::span<const Vec3>(volume.vertices);
  desc.inverse_masses = std::span<const f32>(volume.inverse_masses);
  desc.edges = std::span<const physics::SoftEdge>(volume.edges);
  desc.volumes = std::span<const physics::SoftVolumeConstraint>(volume.volumes);
  desc.faces = std::span<const u32>(volume.faces);
  desc.transform.position = slot.seen.position;
  // The backend wants a rotation of unit length and an entity's may be anything.
  desc.transform.rotation = normalize(slot.seen.orientation);
  desc.hero = slot.params.role == VolumeRole::Hero;
  const physics::Status status = physics_->create_soft_body(desc, slot.cage);
  if (status != physics::Status::Ok) {
    slot.cage = physics::SoftBodyId{};
    refuse(slot, status == physics::Status::LimitReached ? Refusal::Full : Refusal::Backend);
    return;
  }
  slot.wide = physics::cage_size_verdict(volume.vertices.size(), desc.hero) ==
              physics::CageSizeVerdict::Wide;
  // The world's only cage: no step so far had it in, and with none there the report did not look.
  if (physics_->soft_body_count() == 1) steps_seen_ = physics_->stats().steps;
  ++made_;
}

void DeformationSystem::remove_cage(Slot& slot) {
  slot.refused = false;
  slot.wide = false;
  if (slot.cage.is_null()) return;
  physics_->destroy_soft_body(slot.cage);
  slot.cage = physics::SoftBodyId{};
  ++removed_;
}

void DeformationSystem::refuse(Slot& slot, Refusal refusal) {
  slot.refused = true;
  log_refusal(refusal, slot.id);
}

void DeformationSystem::log_refusal(Refusal refusal, const Id128& id) {
  const u32 bit = 1u << static_cast<u32>(refusal);
  if ((logged_refusals_ & bit) != 0) return;
  logged_refusals_ |= bit;
  ENGINE_LOG_WARN(log_deformation, "a deformable volume is refused; this reason is logged once",
                  log::field("reason", refusal_name(refusal)), log::field("id", id));
}

// ---- the tick ----------------------------------------------------------------------------------

void DeformationSystem::report_tick(sim::SystemContext& context, sim::Batch /*batch*/) {
  static_cast<DeformationSystem*>(context.context)->read_budget();
}

void DeformationSystem::read_budget() {
  if (physics_->soft_body_count() == 0) {
    // Said here and not taken from the world, which keeps the last cage's strain clamp figures.
    report_.last = physics::SoftBodyBudget{};
    return;
  }
  const physics::WorldStats measured = physics_->stats();
  if (measured.steps == steps_seen_) {
    // Nothing stepped it, so its figures are of a step counted already, or of none.
    ++report_.unstepped;
    if (logged_unstepped_) return;
    logged_unstepped_ = true;
    ENGINE_LOG_WARN(log_deformation,
                    "nothing steps the physics world and its deformable volumes stand still; later "
                    "ticks are only counted",
                    log::field("cages", physics_->soft_body_count()));
    return;
  }
  steps_seen_ = measured.steps;
  const physics::SoftBodyBudget& budget = measured.soft_body_budget;
  count_step(report_, budget);
  if (!budget.over_budget || logged_over_) return;
  logged_over_ = true;
  ENGINE_LOG_WARN(log_deformation, "deformable volumes over budget; later ticks are only counted",
                  log::field("ambient_ms", budget.ambient_ms),
                  log::field("hero_ms", budget.hero_ms),
                  log::field("ambient_over_ms", budget.ambient_over_ms),
                  log::field("hero_over_ms", budget.hero_over_ms));
}

}  // namespace engine::deformation

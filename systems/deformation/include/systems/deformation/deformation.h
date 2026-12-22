#pragma once

// deformation capability (ADR-0026, ADR-0029, ADR-0027; docs/plan/05-simulation.md §5.14,
// docs/plan/11-performance-principles.md §11.10).
//
// A materialized entity with a `world::Transform` and a `deformation::DeformableVolume` gets a cage
// in a physics world its host made: a coarse soft body, copied from a volume the host gave this
// system under an id. It borrows the `physics::World`; it owns the cages it made there and nothing
// else.
//
// **It never steps that world.** A cage is an object of the physics world and `World::step` is the
// only thing that advances one, so what steps the world (`bodies::BodySystem`) advances the cages
// with the rigid bodies they touch, and all of them together, which is the arrangement ADR-0029's
// budgets are set for. What this system has in the tick is the reading of what they cost.
//
// What it does not do: draw a cage, hold one to a bone or a body, say where one has got to (the
// entity's transform stays where the cage was placed), or change what one is made of.
//
// ---- ADR-0027 decision 2, registration point by registration point ----------------------------
//
//   [x] capability graph  engine_capability_requires(deformation ecs physics bodies)
//   [x] schema types      systems/deformation/schemas/deformation.schema (DeformableVolume)
//   [x] scheduler entry   deformation.report in PostPhysics
//   [ ] render passes     none: nothing is drawn yet
//   [ ] derived data      none: a volume is given by the host, not built by the content build yet
//   [ ] protocol methods  none
//   [ ] tunables          none: the budgets are ADR-0029's constants, a cage's cost its volume's
//   [x] LOD policy        a cage at LOD0, none past it (below)
//   [x] determinism       k_determinism = "hashed"
//   [x] zero cost unused  no linked code (ENGINE_WITH_DEFORMATION=OFF); a world that installs it
//                         with no `DeformableVolume` keeps no slot, and a tick is one call that
//                         asks the physics world how many cages it has
//   [x] docs, tests, size table, bench
//
// **LOD policy: tier 0** (plan 05 §5.14, its T0). Demotion past tier 0 removes the cage; promotion
// makes it again **in its rest shape where the entity is, awake**. The reduced cage of tier 1 costs
// about a quarter of the full one and does not exist yet (roadmap S71), and the full cage in its
// place would spend the ambient budget on what the plan prices at a quarter. A cage has nowhere to
// keep its shape, its speed or its sleep while it is gone. Its going wakes nothing. **The tier is
// the caller's to assign until roadmap S71**, which gives this capability the assignment ADR-0026
// asks of it: today it follows the hooks, and never demotes a cage for its cost.
//
// **Determinism: hashed**, whatever `DeformableVolume::gameplay` says: a cage pushes the rigid
// bodies it touches, and those are in the hash. Cages are made in the order the hooks are called,
// never in a hash map's; the backend gives the same bytes at any worker count when it is given the
// same bodies in the same order. The report is wall clock, so it is `Derived` and no state is made
// from it.

#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/containers/hash_map.h>
#include <core/containers/vector.h>
#include <core/ids/id128.h>
#include <domain/ecs/sim_world.h>
#include <domain/physics/physics.h>
#include <domain/sim/scheduler.h>

#include <schemas/deformation.h>
#include <schemas/world.h>

namespace engine::deformation {

inline constexpr const char* k_determinism = "hashed";
// The tiers an entity has a cage at, one bit a tier.
inline constexpr u8 k_cage_tiers = 0b0001u;

// Why a volume is not taken, or an entity that should have a cage has none.
enum class Refusal : u8 {
  None,
  Taken,     // add_volume: the null id, or one that names a volume already
  Size,      // add_volume: fewer than two particles, or more than ADR-0029's 800
  Attached,  // add_volume: it has attachments, which this stage has no way to keep (roadmap S69)
  Unknown,   // the entity names a volume nobody added
  Pose,      // a position that is not in the world, or an orientation with no length
  Full,      // the physics world has no room for another body
  Backend,   // the physics world refused the volume: an index, a limit or an iteration count
};
const char* refusal_name(Refusal refusal) noexcept;

// What the deformable volumes of a physics world cost, against ADR-0029's two budgets: all of
// them, whoever made them, as `physics::WorldStats::soft_body_budget` measures them.
struct BudgetReport {
  // The last counted step's; all zero when the world holds no cage.
  physics::SoftBodyBudget last;
  // Since `install`. A tick is counted here when the world was stepped with a cage in it, awake or
  // not.
  u64 ticks = 0;
  u64 ambient_over = 0;  // ticks past `physics::k_deformable_ambient_budget_ms`
  u64 hero_over = 0;     // ticks past `physics::k_deformable_hero_budget_ms`
  u64 heroes_over = 0;   // ticks with more than the one hero the allowance is for
  f32 worst_ambient_ms = 0.0f;
  f32 worst_hero_ms = 0.0f;
  // Ticks that found a cage in a world nothing had stepped since the tick before. In none of the
  // counts above: there is no step to read, and the cages stand still.
  u64 unstepped = 0;
};

// Counts one step's figures into `report`. What the system does once a tick, apart so that a case
// can hand it figures no clock measured.
void count_step(BudgetReport& report, const physics::SoftBodyBudget& budget) noexcept;

struct VolumeStats {
  // What there is now.
  u32 volumes = 0;   // volumes added, whether an entity names them or not
  u32 entities = 0;  // entities the system follows, at any tier
  u32 cages = 0;
  u32 heroes = 0;    // of the cages, those drawing on the hero allowance; more than one is counted
  u32 gameplay = 0;  // of the cages, those gameplay reads
  u32 wide = 0;      // of the ambient cages, those over ADR-0029's 256 particles: one solve group
  u32 refused = 0;   // entities at a cage's tier that should have one and do not
  // Since `install`.
  u64 made = 0;
  u64 removed = 0;
};

class DeformationSystem {
 public:
  DeformationSystem() = default;
  // Removes every cage it made. The physics world and the entity world must still exist.
  ~DeformationSystem();
  ENGINE_NON_COPYABLE(DeformationSystem);

  // Registers `world::Transform` and `DeformableVolume` with the world and the report with the
  // scheduler. Once per object, outside a tick, before the first record is materialized. All three
  // arguments must outlive this object. `physics` is initialized; **somebody else steps it**. With
  // nothing that does, its cages never move, which `BudgetReport::unstepped` counts and the log
  // says once.
  void install(ecs::SimWorld& sim, sim::SimScheduler& scheduler, physics::World& physics);

  // For `SimScheduler::add_hooks`, **after** the hooks of the store that makes the entities
  // (`ecs::RecordMaterializer::hooks`): this one finds the entity and gives it no handle.
  sim::MaterializationHooks hooks() noexcept;

  // Gives the system the volume that entities name by `id`, copying the arrays `desc` views. Its
  // `transform` and `hero` are not read: they are each entity's. Before the entities that name it;
  // one that came first is refused as `Unknown`, and tried again when it is next materialized or
  // promoted. A volume stays for the system's life.
  Refusal add_volume(const Id128& id, const physics::SoftBodyDesc& desc);

  // Walks the slots: for a report, not for a tick.
  VolumeStats stats() const noexcept;
  const BudgetReport& report() const noexcept { return report_; }

  // The cage of an entity; null when it has none. Its particles are read through the physics world.
  physics::SoftBodyId cage_of(const Id128& entity) const noexcept;

  // What one followed entity costs here, beside its components and the backend's cage.
  static constexpr usize bytes_per_entity() noexcept { return sizeof(Slot); }

 private:
  // One followed entity.
  struct Slot {
    world::Transform seen;  // where its cage was placed
    Id128 id;
    DeformableVolume params;   // what its cage was made from
    physics::SoftBodyId cage;  // null when it has none: its tier, or a refusal
    u8 tier = 0;
    bool refused = false;  // it should have a cage, and could not
    bool wide = false;     // its cage is ambient and wider than one solve group
  };
  // One volume, as it was given: `desc` with its arrays' views empty, and the arrays.
  struct Volume {
    physics::SoftBodyDesc desc;
    Vector<Vec3> vertices;
    Vector<f32> inverse_masses;
    Vector<physics::SoftEdge> edges;
    Vector<physics::SoftVolumeConstraint> volumes;
    Vector<u32> faces;
  };

  static sim::EntityHandle materialize_hook(void* context, const sim::EntityRecord& record,
                                            u8 tier);
  static void tier_hook(void* context, sim::EntityHandle entity, u8 from, u8 to);
  static void dematerialize_hook(void* context, sim::EntityHandle entity);
  static void report_tick(sim::SystemContext& context, sim::Batch batch);

  void follow(const Id128& id, u8 tier);
  void set_tier(const Id128& id, u8 tier);
  void release(const Id128& id);

  void make_cage(Slot& slot);
  void remove_cage(Slot& slot);
  void refuse(Slot& slot, Refusal refusal);
  void log_refusal(Refusal refusal, const Id128& id);
  void read_budget();

  ecs::SimWorld* sim_ = nullptr;
  physics::World* physics_ = nullptr;
  flecs::entity_t removed_observer_ = 0;

  Vector<Volume> volumes_;
  HashMap<Id128, u32> volume_by_id_;  // looked up, never walked
  Vector<Slot> slots_;
  Vector<u32> free_;
  HashMap<Id128, u32> by_id_;  // looked up, never walked
  BudgetReport report_;
  u64 steps_seen_ = 0;  // the physics world's step count when it was last looked at
  u64 made_ = 0;
  u64 removed_ = 0;
  u32 logged_refusals_ = 0;        // one bit a reason: each is logged once
  bool logged_over_ = false;       // the first tick past a budget is logged, the rest are counted
  bool logged_unstepped_ = false;  // so is the first that found the world not stepped
};

}  // namespace engine::deformation

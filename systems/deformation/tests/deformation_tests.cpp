// The deformation capability (docs/subsystems/deformation.md) under the engine's tick, assembled as
// a host would: a physics world, `bodies` to step it, and this one's cages in it. The entities are
// made by hand: there is no record type to make them from yet.
#include <core/containers/vector.h>
#include <core/ids/id128.h>
#include <core/jobs/job_system.h>
#include <core/log/log.h>
#include <core/math/math.h>
#include <core/math/world.h>
#include <core/memory/memory.h>
#include <domain/ecs/identity.h>
#include <domain/ecs/scheduled_tick.h>
#include <domain/ecs/sim_world.h>
#include <domain/physics/physics.h>
#include <domain/sim/scheduler.h>
#include <systems/bodies/bodies.h>
#include <systems/deformation/deformation.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <schemas/deformation.h>
#include <schemas/world.h>
#include <span>
#include <string_view>

using namespace engine;

namespace {

// Long enough for a cage dropped from a metre to land and settle: ten seconds.
constexpr u32 k_settle_ticks = 600;

constexpr WorldPos k_origin{0.0, 0.0, 0.0};

Id128 entity_id(u64 n) { return Id128::from_parts(0xDEF0, n); }
Id128 volume_id(u64 n) { return Id128::from_parts(0xCA6E, n); }

// The volumes the cases use, by the number of particles along an edge.
constexpr u64 k_small = 4;      // 64 particles
constexpr u64 k_wide = 7;       // 343: more than one solve group, fewer than the refusal
constexpr u64 k_too_wide = 10;  // 1,000

// A soft cube of `n` particles a side, 10 cm apart, and what makes a cage of it. The description
// views the lattice, so the two live together.
struct Cube {
  physics::LatticeVolume lattice;
  physics::SoftBodyDesc desc;

  explicit Cube(u64 n)
      : lattice(physics::build_lattice_volume(static_cast<u32>(n), 0.1f, 1.0e-4f,
                                              physics::volume_compliance_for(0.9f, 0.1f))) {
    desc.vertices = std::span<const Vec3>(lattice.vertices);
    desc.inverse_masses = std::span<const f32>(lattice.inverse_masses);
    desc.edges = std::span<const physics::SoftEdge>(lattice.edges);
    desc.volumes = std::span<const physics::SoftVolumeConstraint>(lattice.volumes);
    desc.faces = std::span<const u32>(lattice.faces);
    desc.iterations = physics::k_cage_iterations_default;
    desc.friction = 0.6f;
    desc.max_strain = 0.5f;
    desc.allow_sleeping = false;
  }
  Cube(const Cube&) = delete;
  Cube& operator=(const Cube&) = delete;
};

physics::WorldOptions world_options(jobs::JobSystem* job_system = nullptr, u32 workers = 0) {
  physics::WorldOptions options;
  options.max_bodies = 256;
  options.max_body_pairs = 1024;
  options.max_contact_constraints = 1024;
  options.job_system = job_system;
  options.worker_count = workers;
  return options;
}

// A slab whose top is at the site's height.
void add_ground(physics::World& phys, WorldPos site) {
  physics::ShapeId shape;
  REQUIRE(phys.create_box(Vec3{20.0f, 0.5f, 20.0f}, shape) == physics::Status::Ok);
  physics::BodyDesc desc;
  desc.shape = shape;
  desc.transform.position = site + DVec3{0.0, -0.5, 0.0};
  desc.motion = physics::MotionType::Static;
  desc.layer = physics::Layer::Static;
  physics::BodyId body;
  REQUIRE(phys.create_body(desc, body) == physics::Status::Ok);
}

// A cage's particles, metres from `site`, and their velocities.
struct Pose {
  Vector<Vec3> points;
  Vector<Vec3> velocities;
};

Pose pose_of(const physics::World& phys, physics::SoftBodyId cage, WorldPos site) {
  REQUIRE(phys.contains(cage));
  Pose pose;
  pose.points.resize(phys.soft_body_vertex_count(cage));
  pose.velocities.resize(pose.points.size());
  REQUIRE(pose.points.size() > 0);
  REQUIRE(phys.read_soft_body_vertices(cage, site, std::span<Vec3>(pose.points)) ==
          pose.points.size());
  REQUIRE(phys.read_soft_body_velocities(cage, std::span<Vec3>(pose.velocities)) ==
          pose.velocities.size());
  return pose;
}

// No padding, so the bytes are the floats.
static_assert(sizeof(Vec3) == 3 * sizeof(f32));
bool same_bytes(const Vector<Vec3>& a, const Vector<Vec3>& b) {
  return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(Vec3)) == 0;
}
bool same_bytes(const Pose& a, const Pose& b) {
  return same_bytes(a.points, b.points) && same_bytes(a.velocities, b.velocities);
}

f32 lowest(const Pose& pose) {
  f32 low = std::numeric_limits<f32>::max();
  for (const Vec3& p : pose.points)
    low = std::min(low, p.y);
  return low;
}

f32 mean_height(const Pose& pose) {
  f32 sum = 0.0f;
  for (const Vec3& p : pose.points)
    sum += p.y;
  return sum / static_cast<f32>(pose.points.size());
}

f32 mean_speed(const Pose& pose) {
  f32 sum = 0.0f;
  for (const Vec3& v : pose.velocities)
    sum += length(v);
  return sum / static_cast<f32>(pose.velocities.size());
}

struct Placed {
  u64 volume = k_small;
  WorldPos at{0.0, 1.0, 0.0};
  Quat turned = Quat::identity();
  deformation::VolumeRole role = deformation::VolumeRole::Ambient;
  bool gameplay = false;
  u8 tier = 0;
};

// Whether something in the tick steps the physics world.
enum class Stepper : u8 { Bodies, None };

// What a host assembles. `bodies` has no entity of its own here: it is what steps the world.
struct Rig {
  physics::World phys;
  ecs::SimWorld entities;
  sim::SimScheduler scheduler;
  bodies::BodySystem stepper;
  deformation::DeformationSystem system;
  std::unique_ptr<ecs::ScheduledTick> tick;

  explicit Rig(const physics::WorldOptions& options = world_options(),
               Stepper steps = Stepper::Bodies) {
    REQUIRE(phys.init(options) == physics::Status::Ok);
    if (steps == Stepper::Bodies) {
      stepper.install(entities, scheduler, phys);
      scheduler.add_hooks(stepper.hooks());
    }
    system.install(entities, scheduler, phys);
    scheduler.add_hooks(system.hooks());
    tick = std::make_unique<ecs::ScheduledTick>(entities, scheduler);
  }

  void step(u32 ticks) {
    for (u32 i = 0; i < ticks; ++i)
      tick->step();
    REQUIRE(stepper.stats().failed_steps == 0);
  }

  void add_volume(u64 n) {
    const Cube cube(n);
    REQUIRE(system.add_volume(volume_id(n), cube.desc) == deformation::Refusal::None);
  }

  void materialize(u64 n, u8 tier = 0) {
    sim::EntityRecord record;
    record.entity = entity_id(n);
    scheduler.materialize(record, tier);
  }

  void place(u64 n, const Placed& placed = {}) {
    const flecs::entity e = ecs::create_entity(entities.world(), entity_id(n));
    world::Transform transform;
    transform.position = placed.at;
    transform.orientation = placed.turned;
    e.set<world::Transform>(transform);
    deformation::DeformableVolume volume;
    volume.volume = volume_id(placed.volume);
    volume.role = placed.role;
    volume.gameplay = placed.gameplay;
    e.set<deformation::DeformableVolume>(volume);
    materialize(n, placed.tier);
  }

  void let_go(u64 n) {
    const sim::EntityHandle handles[] = {ecs::handle_for(entities.world(), entity_id(n))};
    REQUIRE_FALSE(handles[0].is_null());
    scheduler.dematerialize(handles);
  }

  void change_tier(u64 n, u8 from, u8 to) {
    sim::TierChange change;
    change.index = 0;
    change.from = from;
    change.to = to;
    const sim::TierChange changes[] = {change};
    const sim::EntityHandle handles[] = {ecs::handle_for(entities.world(), entity_id(n))};
    REQUIRE_FALSE(handles[0].is_null());
    scheduler.apply_tier_changes(changes, handles);
  }

  flecs::entity entity(u64 n) { return ecs::entity_for(entities.world(), entity_id(n)); }
  physics::SoftBodyId cage(u64 n) const { return system.cage_of(entity_id(n)); }
};

// Hears the log for as long as it lives, a failed REQUIRE's way out included.
struct Listening {
  log::RingSink ring{64};
  Listening() { log::add_sink(&ring); }
  ~Listening() { log::remove_sink(&ring); }
  Listening(const Listening&) = delete;
  Listening& operator=(const Listening&) = delete;

  u32 heard(std::string_view words) const {
    u32 count = 0;
    ring.for_each(0, [&](const log::RingSink::Entry& entry) {
      if (entry.message.find(words) != std::string_view::npos) ++count;
    });
    return count;
  }
};

constexpr std::string_view k_refused_words = "deformable volume is refused";

}  // namespace

TEST_CASE("deformation: a cage made from an entity settles as one made by hand, to the bit") {
  WorldPos site = k_origin;
  SUBCASE("at the world's origin") {}
  SUBCASE("three hundred kilometres from it") { site = WorldPos{100000.0, 250.0, -300000.0}; }

  // Turned, and by a quaternion that is not of unit length, as a hand-written one is not.
  const Quat turned{0.2f, 0.1f, 0.0f, 1.0f};
  const WorldPos at = site + DVec3{0.0, 1.0, 0.0};
  const Cube cube(k_small);

  physics::World by_hand;
  REQUIRE(by_hand.init(world_options()) == physics::Status::Ok);
  add_ground(by_hand, site);
  physics::SoftBodyDesc desc = cube.desc;
  desc.transform.position = at;
  desc.transform.rotation = normalize(turned);
  physics::SoftBodyId hand_cage;
  REQUIRE(by_hand.create_soft_body(desc, hand_cage) == physics::Status::Ok);

  Rig rig;
  add_ground(rig.phys, site);
  REQUIRE(rig.system.add_volume(volume_id(k_small), cube.desc) == deformation::Refusal::None);
  Placed placed;
  placed.at = at;
  placed.turned = turned;
  rig.place(1, placed);
  REQUIRE_FALSE(rig.cage(1).is_null());

  const Pose start = pose_of(rig.phys, rig.cage(1), site);
  bool same = same_bytes(start, pose_of(by_hand, hand_cage, site));
  CHECK(same);

  // Compared on the way down and through the landing too, not only where both have come to rest.
  u32 differing = 0;
  for (u32 i = 0; i < k_settle_ticks; ++i) {
    rig.step(1);
    REQUIRE(by_hand.step(rig.entities.step_seconds()) == physics::Status::Ok);
    if (i % 20 != 0) continue;
    if (!same_bytes(pose_of(rig.phys, rig.cage(1), site), pose_of(by_hand, hand_cage, site)))
      ++differing;
  }
  CHECK(differing == 0);
  const Pose end = pose_of(rig.phys, rig.cage(1), site);
  same = same_bytes(end, pose_of(by_hand, hand_cage, site));
  CHECK(same);

  // And it is a settling that was compared: it fell, it lies on the ground, and it is still.
  CHECK(mean_height(end) < mean_height(start) - 0.5f);
  CHECK(std::abs(lowest(end)) < 0.05f);
  CHECK(mean_speed(end) < 0.1f);
  // Where the entity was placed is not where its cage has got to: nothing writes it back yet.
  CHECK(rig.entity(1).get<world::Transform>().position == at);
}

TEST_CASE("deformation: a tick over either budget is counted, and what it cost is kept") {
  deformation::BudgetReport report;
  physics::SoftBodyBudget budget;

  // Inside both, by whatever is left of them.
  budget.ambient_ms = physics::k_deformable_ambient_budget_ms;
  budget.hero_ms = physics::k_deformable_hero_budget_ms;
  budget.hero_count = 1;
  deformation::count_step(report, budget);
  CHECK(report.ticks == 1);
  CHECK(report.ambient_over == 0);
  CHECK(report.hero_over == 0);
  CHECK(report.heroes_over == 0);

  SUBCASE("the ambient one") {
    budget.ambient_ms = physics::k_deformable_ambient_budget_ms + 0.25f;
    budget.ambient_over_ms = 0.25f;
    budget.over_budget = true;
    deformation::count_step(report, budget);
    CHECK(report.ambient_over == 1);
    CHECK(report.hero_over == 0);
    CHECK(report.last.ambient_over_ms == 0.25f);
    CHECK(report.worst_ambient_ms == physics::k_deformable_ambient_budget_ms + 0.25f);
  }
  SUBCASE("the hero's") {
    budget.hero_ms = physics::k_deformable_hero_budget_ms + 0.5f;
    budget.hero_over_ms = 0.5f;
    budget.over_budget = true;
    deformation::count_step(report, budget);
    CHECK(report.ambient_over == 0);
    CHECK(report.hero_over == 1);
    CHECK(report.last.hero_over_ms == 0.5f);
    CHECK(report.worst_hero_ms == physics::k_deformable_hero_budget_ms + 0.5f);
  }
  SUBCASE("both at once") {
    budget.ambient_over_ms = 0.25f;
    budget.hero_over_ms = 0.5f;
    budget.over_budget = true;
    deformation::count_step(report, budget);
    CHECK(report.ambient_over == 1);
    CHECK(report.hero_over == 1);
  }
  SUBCASE("a second hero, whatever the two cost") {
    budget.hero_count = 2;
    deformation::count_step(report, budget);
    CHECK(report.heroes_over == 1);
    CHECK(report.hero_over == 0);
  }
  CHECK(report.ticks == 2);

  // A cheap tick after a dear one hides nothing: the counts and the worst stay.
  const deformation::BudgetReport before = report;
  deformation::count_step(report, physics::SoftBodyBudget{});
  CHECK(report.ticks == 3);
  CHECK(report.ambient_over == before.ambient_over);
  CHECK(report.hero_over == before.hero_over);
  CHECK(report.heroes_over == before.heroes_over);
  CHECK(report.worst_ambient_ms == before.worst_ambient_ms);
  CHECK(report.worst_hero_ms == before.worst_hero_ms);
  CHECK(report.last.ambient_ms == 0.0f);
}

TEST_CASE("deformation: the report is what the physics world measured, every tick") {
  Listening listening;
  Rig rig;
  add_ground(rig.phys, k_origin);
  rig.add_volume(k_small);
  Placed hero;
  hero.role = deformation::VolumeRole::Hero;
  hero.gameplay = true;
  rig.place(1, hero);
  Placed ambient;
  ambient.at = WorldPos{2.0, 1.0, 0.0};
  rig.place(2, ambient);
  CHECK(rig.system.stats().cages == 2);
  CHECK(rig.system.stats().heroes == 1);
  CHECK(rig.system.stats().gameplay == 1);

  constexpr u32 k_ticks = 60;
  u64 ambient_over = 0;
  u64 hero_over = 0;
  for (u32 i = 0; i < k_ticks; ++i) {
    rig.step(1);
    const physics::SoftBodyBudget measured = rig.phys.stats().soft_body_budget;
    const physics::SoftBodyBudget& reported = rig.system.report().last;
    REQUIRE(measured.hero_ms > 0.0f);
    REQUIRE(measured.ambient_ms > 0.0f);
    CHECK(reported.hero_ms == measured.hero_ms);
    CHECK(reported.ambient_ms == measured.ambient_ms);
    CHECK(reported.hero_count == 1);
    if (measured.ambient_over_ms > 0.0f) ++ambient_over;
    if (measured.hero_over_ms > 0.0f) ++hero_over;
  }
  CHECK(rig.system.report().ticks == k_ticks);
  // Zero on a quiet machine and not on a slow one: held to what was measured, never to a time.
  CHECK(rig.system.report().ambient_over == ambient_over);
  CHECK(rig.system.report().hero_over == hero_over);
  CHECK(rig.system.report().heroes_over == 0);
  const u32 said = ambient_over + hero_over > 0 ? 1u : 0u;
  CHECK(listening.heard("deformable volumes over budget") == said);

  // A second hero is over the allowance's count at once.
  hero.at = WorldPos{-2.0, 1.0, 0.0};
  rig.place(3, hero);
  rig.step(1);
  CHECK(rig.system.stats().heroes == 2);
  CHECK(rig.system.report().heroes_over == 1);
}

TEST_CASE("deformation: a tick in which nothing stepped the world is no tick of its budget") {
  Listening listening;
  Rig rig(world_options(), Stepper::None);
  add_ground(rig.phys, k_origin);
  rig.add_volume(k_small);
  // Stepped before it had a cage, which is not a step of the cage's.
  for (u32 i = 0; i < 3; ++i)
    REQUIRE(rig.phys.step() == physics::Status::Ok);
  rig.place(1);
  const Pose placed = pose_of(rig.phys, rig.cage(1), k_origin);
  rig.step(10);
  CHECK(rig.system.report().ticks == 0);
  CHECK(rig.system.report().unstepped == 10);
  CHECK(rig.system.report().last.ambient_ms == 0.0f);
  const bool still = same_bytes(pose_of(rig.phys, rig.cage(1), k_origin), placed);
  CHECK(still);
  CHECK(listening.heard("nothing steps the physics world") == 1);

  // One step, by the host's own hand, is one tick: its cost, over or not, is counted once however
  // many ticks find it there after.
  REQUIRE(rig.phys.step() == physics::Status::Ok);
  const physics::SoftBodyBudget measured = rig.phys.stats().soft_body_budget;
  REQUIRE(measured.ambient_ms > 0.0f);
  rig.step(6);
  CHECK(rig.system.report().ticks == 1);
  CHECK(rig.system.report().unstepped == 15);
  CHECK(rig.system.report().last.ambient_ms == measured.ambient_ms);
  CHECK(rig.system.report().ambient_over == (measured.ambient_over_ms > 0.0f ? 1u : 0u));
  CHECK(listening.heard("nothing steps the physics world") == 1);
}

TEST_CASE("deformation: a cage that goes leaves nothing behind, whatever took it") {
  Rig rig;
  add_ground(rig.phys, k_origin);
  rig.add_volume(k_small);
  rig.place(1);
  rig.step(5);
  const physics::SoftBodyId cage = rig.cage(1);
  REQUIRE(rig.phys.contains(cage));
  REQUIRE(rig.phys.soft_body_count() == 1);
  // The limit is swept for at least once a step, so there is a figure to be left behind.
  REQUIRE(rig.system.report().last.strain_clamp_sweeps > 0);

  u32 followed = 0;
  SUBCASE("the driver let the entity go") { rig.let_go(1); }
  SUBCASE("the entity was destroyed") { rig.entity(1).destruct(); }
  SUBCASE("the component was taken away") {
    rig.entity(1).remove<deformation::DeformableVolume>();
    CHECK(rig.entity(1).is_valid());
  }
  SUBCASE("it went out of reach") {
    rig.change_tier(1, 0, 1);
    followed = 1;  // so that coming back finds it
  }

  CHECK_FALSE(rig.phys.contains(cage));
  CHECK(rig.phys.soft_body_count() == 0);
  CHECK(rig.cage(1).is_null());
  const deformation::VolumeStats stats = rig.system.stats();
  CHECK(stats.entities == followed);
  CHECK(stats.cages == 0);
  CHECK(stats.heroes == 0);
  CHECK(stats.gameplay == 0);
  CHECK(stats.wide == 0);
  CHECK(stats.refused == 0);
  CHECK(stats.made == 1);
  CHECK(stats.removed == 1);

  // The next tick reports nothing, the last cage's clamp included, and counts no tick.
  const u64 ticks = rig.system.report().ticks;
  rig.step(1);
  CHECK(rig.system.report().ticks == ticks);
  CHECK(rig.system.report().last.ambient_ms == 0.0f);
  CHECK(rig.system.report().last.strain_clamp_sweeps == 0);
}

TEST_CASE("deformation: the system leaves nothing in a physics world that outlives it") {
  physics::World phys;
  REQUIRE(phys.init(world_options()) == physics::Status::Ok);
  ecs::SimWorld entities;
  sim::SimScheduler scheduler;
  {
    deformation::DeformationSystem system;
    system.install(entities, scheduler, phys);
    const Cube cube(k_small);
    REQUIRE(system.add_volume(volume_id(k_small), cube.desc) == deformation::Refusal::None);
    const flecs::entity e = ecs::create_entity(entities.world(), entity_id(1));
    e.set<world::Transform>(world::Transform{});
    deformation::DeformableVolume volume;
    volume.volume = volume_id(k_small);
    e.set<deformation::DeformableVolume>(volume);
    sim::EntityRecord record;
    record.entity = entity_id(1);
    const sim::MaterializationHooks hooks = system.hooks();
    hooks.materialize(hooks.context, record, 0);
    REQUIRE(phys.soft_body_count() == 1);
  }
  CHECK(phys.soft_body_count() == 0);
  // The observer went with it: destroying the entity reaches nothing that is gone.
  ecs::entity_for(entities.world(), entity_id(1)).destruct();
  CHECK(phys.soft_body_count() == 0);
}

TEST_CASE("deformation: a steady tick allocates nothing of the engine's") {
  Rig rig;
  add_ground(rig.phys, k_origin);
  rig.add_volume(k_small);
  Placed hero;
  hero.role = deformation::VolumeRole::Hero;
  rig.place(1, hero);
  Placed ambient;
  ambient.at = WorldPos{2.0, 1.0, 0.0};
  rig.place(2, ambient);
  // Through the fall and the landing, whose contacts size what the world keeps for them.
  rig.step(120);
  REQUIRE(rig.phys.soft_body_active(rig.cage(1)));
  REQUIRE(rig.phys.soft_body_active(rig.cage(2)));

  // The engine's allocators, that is. The physics backend and flecs have heaps of their own that
  // this counter does not see, so what a tick costs in those is not held here.
  const u64 ticks = rig.system.report().ticks;
  const u64 steps = rig.phys.stats().steps;
  const u64 before = mem::allocation_counter();
  for (u32 i = 0; i < 60; ++i)
    rig.tick->step();
  CHECK(mem::allocation_counter() == before);
  // And each of them stepped the world the cages are in.
  CHECK(rig.phys.stats().steps == steps + 60);
  CHECK(rig.stepper.stats().failed_steps == 0);
  CHECK(rig.system.report().ticks == ticks + 60);
  CHECK(rig.system.report().unstepped == 0);
}

TEST_CASE("deformation: a world with no deformable volume keeps nothing and is told nothing") {
  Rig rig;
  add_ground(rig.phys, k_origin);
  rig.step(10);
  const deformation::VolumeStats stats = rig.system.stats();
  CHECK(stats.volumes == 0);
  CHECK(stats.entities == 0);
  CHECK(stats.made == 0);
  CHECK(rig.system.report().ticks == 0);
  CHECK(rig.system.report().last.ambient_ms == 0.0f);
  // An entity without the component goes through the hook and is not followed.
  const flecs::entity e = ecs::create_entity(rig.entities.world(), entity_id(1));
  e.set<world::Transform>(world::Transform{});
  rig.materialize(1);
  CHECK(rig.system.stats().entities == 0);
  CHECK(rig.phys.soft_body_count() == 0);
}

TEST_CASE("deformation: an entity has a cage at tier 0 only, and comes back to it at rest") {
  Rig rig;
  add_ground(rig.phys, k_origin);
  rig.add_volume(k_small);
  rig.place(1);
  const Pose placed = pose_of(rig.phys, rig.cage(1), k_origin);
  rig.step(120);
  const Pose fallen = pose_of(rig.phys, rig.cage(1), k_origin);
  REQUIRE(mean_height(fallen) < mean_height(placed) - 0.5f);

  rig.change_tier(1, 0, 1);
  CHECK(rig.cage(1).is_null());
  rig.step(5);
  CHECK(rig.phys.soft_body_count() == 0);
  rig.change_tier(1, 1, 3);
  CHECK(rig.phys.soft_body_count() == 0);

  // Its shape, its speed and how far it fell are gone with the cage: it is where it was placed.
  rig.change_tier(1, 3, 0);
  REQUIRE_FALSE(rig.cage(1).is_null());
  bool same = same_bytes(pose_of(rig.phys, rig.cage(1), k_origin), placed);
  CHECK(same);
  CHECK(rig.phys.soft_body_active(rig.cage(1)));
  // And falls as it fell.
  rig.step(120);
  same = same_bytes(pose_of(rig.phys, rig.cage(1), k_origin), fallen);
  CHECK(same);

  // One first seen out of reach is followed from there.
  Placed away;
  away.at = WorldPos{3.0, 1.0, 0.0};
  away.tier = 2;
  rig.place(2, away);
  CHECK(rig.cage(2).is_null());
  CHECK(rig.system.stats().entities == 2);
  CHECK(rig.system.stats().refused == 0);
  rig.change_tier(2, 2, 0);
  CHECK_FALSE(rig.cage(2).is_null());
}

TEST_CASE("deformation: an edit makes the cage again only when it changes what one is made from") {
  Rig rig;
  add_ground(rig.phys, k_origin);
  rig.add_volume(k_small);
  rig.add_volume(k_small + 1);
  rig.place(1);
  rig.step(30);
  const physics::SoftBodyId first = rig.cage(1);

  // Nothing changed, and then only what gameplay does with it.
  rig.materialize(1);
  CHECK(rig.cage(1) == first);
  rig.entity(1).get_mut<deformation::DeformableVolume>().gameplay = true;
  rig.materialize(1);
  CHECK(rig.cage(1) == first);
  CHECK(rig.system.stats().gameplay == 1);
  CHECK(rig.system.stats().made == 1);

  SUBCASE("another volume") {
    rig.entity(1).get_mut<deformation::DeformableVolume>().volume = volume_id(k_small + 1);
    rig.materialize(1);
    CHECK(rig.phys.soft_body_vertex_count(rig.cage(1)) == 125);
  }
  SUBCASE("another role") {
    rig.entity(1).get_mut<deformation::DeformableVolume>().role = deformation::VolumeRole::Hero;
    rig.materialize(1);
    CHECK(rig.system.stats().heroes == 1);
    rig.step(1);
    CHECK(rig.system.report().last.hero_count == 1);
  }
  SUBCASE("another place") {
    rig.entity(1).get_mut<world::Transform>().position = WorldPos{4.0, 2.0, 0.0};
    rig.materialize(1);
    const Pose moved = pose_of(rig.phys, rig.cage(1), WorldPos{4.0, 0.0, 0.0});
    CHECK(std::abs(mean_height(moved) - 2.0f) < 1.0e-3f);
  }
  CHECK_FALSE(rig.phys.contains(first));
  CHECK(rig.phys.soft_body_count() == 1);
  CHECK(rig.system.stats().made == 2);
  CHECK(rig.system.stats().removed == 1);
}

TEST_CASE("deformation: a volume that cannot be one is not taken") {
  Rig rig;
  const Cube small(k_small);
  CHECK(rig.system.add_volume(Id128{}, small.desc) == deformation::Refusal::Taken);
  CHECK(rig.system.add_volume(volume_id(1), small.desc) == deformation::Refusal::None);
  CHECK(rig.system.add_volume(volume_id(1), small.desc) == deformation::Refusal::Taken);
  CHECK(rig.system.add_volume(volume_id(2), physics::SoftBodyDesc{}) == deformation::Refusal::Size);
  const Cube too_wide(k_too_wide);
  REQUIRE(too_wide.desc.vertices.size() > physics::k_cage_elements_max);
  CHECK(rig.system.add_volume(volume_id(3), too_wide.desc) == deformation::Refusal::Size);
  physics::SoftBodyDesc held = small.desc;
  const physics::SoftAttachment attachment{};
  held.attachments = std::span<const physics::SoftAttachment>(&attachment, 1);
  CHECK(rig.system.add_volume(volume_id(4), held) == deformation::Refusal::Attached);
  CHECK(rig.system.stats().volumes == 1);
}

TEST_CASE("deformation: an entity that cannot have a cage is counted and a reason logged once") {
  Listening listening;
  physics::WorldOptions options = world_options();
  options.max_bodies = 2;  // the ground and one cage
  Rig rig(options);
  add_ground(rig.phys, k_origin);
  Placed placed;

  SUBCASE("a volume nobody added, until somebody does") {
    rig.place(1, placed);
    rig.place(2, placed);
    CHECK(rig.system.stats().refused == 2);
    CHECK(listening.heard(k_refused_words) == 1);
    rig.add_volume(k_small);
    rig.materialize(1);
    CHECK_FALSE(rig.cage(1).is_null());
    CHECK(rig.system.stats().refused == 1);
  }
  SUBCASE("a pose that is none") {
    rig.add_volume(k_small);
    placed.at.y = std::numeric_limits<f64>::quiet_NaN();
    rig.place(1, placed);
    placed.at = k_origin;
    placed.turned = Quat{0.0f, 0.0f, 0.0f, 0.0f};
    rig.place(2, placed);
    CHECK(rig.system.stats().refused == 2);
    CHECK(listening.heard(k_refused_words) == 1);
  }
  SUBCASE("no room, until there is") {
    rig.add_volume(k_small);
    rig.place(1, placed);
    REQUIRE_FALSE(rig.cage(1).is_null());
    placed.at.x = 3.0;
    rig.place(2, placed);
    CHECK(rig.cage(2).is_null());
    CHECK(rig.system.stats().refused == 1);
    CHECK(listening.heard(k_refused_words) == 1);
    rig.let_go(1);
    rig.materialize(2);
    CHECK_FALSE(rig.cage(2).is_null());
    CHECK(rig.system.stats().refused == 0);
  }
  SUBCASE("a volume the physics world refuses") {
    const Cube cube(k_small);
    physics::SoftBodyDesc idle = cube.desc;
    idle.iterations = 0;
    REQUIRE(rig.system.add_volume(volume_id(k_small), idle) == deformation::Refusal::None);
    rig.place(1, placed);
    CHECK(rig.system.stats().refused == 1);
    CHECK(listening.heard(k_refused_words) == 1);
  }

  // A world with refusals in it steps, and an entity that goes takes its refusal with it.
  rig.step(1);
  for (u64 n = 1; n <= 2; ++n) {
    if (rig.entity(n).is_valid()) rig.entity(n).destruct();
  }
  CHECK(rig.system.stats().entities == 0);
  CHECK(rig.system.stats().refused == 0);
  CHECK(rig.phys.soft_body_count() == 0);
}

TEST_CASE("deformation: an ambient cage wider than one solve group is made, and counted") {
  Rig rig;
  add_ground(rig.phys, k_origin);
  rig.add_volume(k_wide);
  Placed placed;
  placed.volume = k_wide;
  rig.place(1, placed);
  CHECK(rig.system.stats().cages == 1);
  CHECK(rig.system.stats().wide == 1);
  // A hero may be that wide: its budget is priced for it.
  placed.at.x = 3.0;
  placed.role = deformation::VolumeRole::Hero;
  rig.place(2, placed);
  CHECK(rig.system.stats().cages == 2);
  CHECK(rig.system.stats().wide == 1);
}

TEST_CASE("deformation: the same entities end on the same bytes at one worker and at four") {
  jobs::JobSystemConfig config;
  config.performance_workers = 4;
  jobs::JobSystem job_system(config);
  // Two cages of two particle groups each, so there is a solve to split. They are apart: the
  // backend has no contact between one soft body and another.
  struct Pair {
    Pose lower;
    Pose upper;
  };
  const auto run = [&job_system](u32 workers, u64& backend_jobs) {
    Rig rig(world_options(&job_system, workers));
    add_ground(rig.phys, k_origin);
    rig.add_volume(k_wide);
    Placed placed;
    placed.volume = k_wide;
    rig.place(1, placed);
    placed.at = WorldPos{2.0, 2.0, 0.0};
    rig.place(2, placed);
    rig.step(180);
    backend_jobs = rig.phys.stats().backend_jobs;
    Pair pair;
    pair.lower = pose_of(rig.phys, rig.cage(1), k_origin);
    pair.upper = pose_of(rig.phys, rig.cage(2), k_origin);
    return pair;
  };
  u64 jobs_of_one = 0;
  u64 jobs_of_four = 0;
  const Pair one = run(1, jobs_of_one);
  const Pair four = run(4, jobs_of_four);
  bool same = same_bytes(one.lower, four.lower);
  CHECK(same);
  same = same_bytes(one.upper, four.upper);
  CHECK(same);
  // The two did split their steps differently, or the comparison proved nothing.
  CHECK(jobs_of_four > jobs_of_one);
  // And both did fall, from one metre and from two.
  CHECK(mean_height(one.lower) < 0.9f);
  CHECK(mean_height(one.upper) < 1.9f);
}

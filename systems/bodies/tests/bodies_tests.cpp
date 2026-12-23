// The bodies capability (docs/subsystems/bodies.md) under the engine's tick, assembled as a host
// would: `PhysicsProp` records through the driver and the entity store's hook, then this one's.
#include <core/containers/vector.h>
#include <core/ids/id128.h>
#include <core/jobs/job_system.h>
#include <core/json/json.h>
#include <core/log/log.h>
#include <core/math/world.h>
#include <domain/doc/document.h>
#include <domain/doc/merge.h>
#include <domain/ecs/identity.h>
#include <domain/ecs/materialize.h>
#include <domain/ecs/scheduled_tick.h>
#include <domain/ecs/sim_world.h>
#include <domain/physics/physics.h>
#include <domain/sim/materialize.h>
#include <domain/sim/scheduler.h>
#include <systems/bodies/bodies.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <memory>
#include <schemas/bodies.h>
#include <schemas/world.h>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

using namespace engine;

namespace {

const char* const k_prop = "engine.bodies.PhysicsProp";

// How far a resting box may be from where its size says it rests, metres: the backend's allowed
// penetration is 2 cm, and one more for what the solver leaves.
constexpr f64 k_rest_m = 0.03;

// Long enough for anything these cases drop to land and fall asleep: ten seconds.
constexpr u32 k_settle_ticks = 600;

Id128 rid(u64 n) { return Id128::from_parts(0xB0D1, n); }

JsonValue numbers(std::initializer_list<f64> values) {
  JsonValue v = JsonValue::array();
  for (const f64 value : values)
    v.push_back(JsonValue(value));
  return v;
}

// A box's record: where it is, its half size, and "Static", "Kinematic" or "Dynamic".
JsonValue box(WorldPos at, WorldPos half, const char* motion) {
  JsonValue p = JsonValue::object();
  p.set("position", numbers({at.x, at.y, at.z}));
  p.set("half_extent", numbers({half.x, half.y, half.z}));
  p.set("motion", JsonValue(motion));
  return p;
}

// A slab whose top is at y = 0.
JsonValue ground() { return box({0.0, -0.5, 0.0}, {20.0, 0.5, 20.0}, "Static"); }
// A metre cube.
JsonValue crate(WorldPos at) { return box(at, {0.5, 0.5, 0.5}, "Dynamic"); }

doc::Document empty_document() {
  doc::Document d;
  d.add_layer("base", doc::LayerRole::Base);
  return d;
}

void create(doc::Document& d, u64 n, JsonValue initial) {
  REQUIRE(d.apply(doc::cmd_create(rid(n), k_prop, Id128{}, std::move(initial)), nullptr, nullptr));
}

void set(doc::Document& d, u64 n, const char* name, JsonValue value) {
  REQUIRE(d.apply(doc::cmd_set(rid(n), name, std::move(value)), nullptr, nullptr));
}

// Takes the world's write-back into the document, and remembers which records it was for.
struct DocumentSink {
  doc::Document* document = nullptr;
  u32 commits = 0;
  Vector<Id128> records;

  static bool commit(void* context, const sim::WriteBackBatch& batch) {
    auto* self = static_cast<DocumentSink*>(context);
    doc::Transaction t = self->document->begin(batch.attribution);
    for (const doc::Command& c : batch.commands) {
      if (!t.apply(c)) return false;
    }
    for (const sim::WriteBackChange& change : batch.changes)
      self->records.push_back(change.record);
    ++self->commits;
    return t.commit();
  }
  bool wrote(const Id128& id) const {
    return std::find(records.begin(), records.end(), id) != records.end();
  }
};

struct RigOptions {
  jobs::JobSystem* job_system = nullptr;
  u32 workers = 0;
  u8 tier = 0;  // what the driver materializes at
  u32 max_bodies = 1024;
};

// What a host assembles: a physics world, an entity world, the scheduler, the two hooks in their
// order, the driver, and the tick that joins the scheduler to the entity world.
struct Rig {
  physics::World phys;
  ecs::SimWorld entities;
  sim::SimScheduler scheduler;
  ecs::RecordMaterializer records;
  bodies::BodySystem system;
  sim::Materializer driver;
  DocumentSink sink;
  std::unique_ptr<ecs::ScheduledTick> tick;

  explicit Rig(const RigOptions& options = {})
      : records(entities.world()), driver(scheduler, driver_config(options.tier)) {
    physics::WorldOptions world_options;
    world_options.max_bodies = options.max_bodies;
    world_options.max_body_pairs = 4096;
    world_options.max_contact_constraints = 4096;
    world_options.job_system = options.job_system;
    world_options.worker_count = options.workers;
    REQUIRE(phys.init(world_options) == physics::Status::Ok);
    system.install(entities, scheduler, phys);
    scheduler.add_hooks(records.hooks());
    scheduler.add_hooks(system.hooks());
    driver.set_target(records.target());
    tick = std::make_unique<ecs::ScheduledTick>(entities, scheduler);
  }

  static sim::MaterializeConfig driver_config(u8 tier) {
    sim::MaterializeConfig config;
    config.tier = tier;
    return config;
  }

  // Every tick's changes go back to `d`. Before the first step.
  void write_back_to(doc::Document& d) {
    sink.document = &d;
    driver.set_writeback_sink(sim::WriteBackSink{&sink, &DocumentSink::commit});
    driver.install_writeback();
  }

  void step(u32 ticks) {
    for (u32 i = 0; i < ticks; ++i)
      tick->step();
  }

  flecs::entity entity(u64 n) { return ecs::entity_for(entities.world(), rid(n)); }
  world::Transform transform(u64 n) {
    const flecs::entity e = entity(n);
    REQUIRE(e.is_valid());
    return e.get<world::Transform>();
  }
  WorldPos position(u64 n) { return transform(n).position; }
  physics::BodyId body(u64 n) const { return system.body_of(rid(n)); }

  void change_tier(u64 n, u8 from, u8 to) {
    sim::TierChange change;
    change.index = 0;
    change.from = from;
    change.to = to;
    const sim::TierChange changes[] = {change};
    const sim::EntityHandle handles[] = {ecs::handle_for(entities.world(), rid(n))};
    scheduler.apply_tier_changes(changes, handles);
  }
};

bool near_to(f64 value, f64 expected, f64 bound) { return std::abs(value - expected) <= bound; }

}  // namespace

TEST_CASE("bodies: a component's defaults are the physics module's") {
  const bodies::Body body;
  const bodies::PhysicsProp prop;
  const physics::BodyDesc desc;
  CHECK(body.friction == desc.friction);
  CHECK(body.restitution == desc.restitution);
  CHECK(body.mass == desc.mass);
  CHECK(static_cast<u32>(body.motion) == static_cast<u32>(desc.motion));
  // And the record's are the component's, which a mapping does not say by itself.
  CHECK(prop.friction == body.friction);
  CHECK(prop.restitution == body.restitution);
  CHECK(prop.mass == body.mass);
  CHECK(static_cast<u32>(prop.motion) == static_cast<u32>(body.motion));
  CHECK(static_cast<u32>(prop.shape) == static_cast<u32>(body.shape));
  // Neither says it rests: a body starts awake, as the module's does.
  CHECK_FALSE(prop.resting);
  CHECK_FALSE(body.resting);
  CHECK(prop.rest_place == 0);
  CHECK(body.rest_place == 0);
  CHECK(desc.start_active);
}

TEST_CASE("bodies: a box dropped on a static one comes to rest on it, and its record says where") {
  doc::Document d = empty_document();
  create(d, 1, ground());
  create(d, 2, crate({0.0, 3.0, 0.0}));
  const JsonValue authored = *d.property(rid(1), "position");
  Rig rig;
  rig.write_back_to(d);
  rig.driver.materialize(d);
  CHECK(rig.system.stats().bodies == 2);
  CHECK(rig.phys.body_count() == 2);

  // A tenth of a second in, it is falling: half of g t squared is 0.05 m, less the damping.
  rig.step(6);
  CHECK(rig.position(2).y < 2.97);
  CHECK(rig.position(2).y > 2.90);

  rig.step(k_settle_ticks);
  const bool rests = near_to(rig.position(2).y, 0.5, k_rest_m);
  CHECK(rests);
  CHECK_FALSE(rig.phys.body_active(rig.body(2)));

  // The record holds what the entity does, to the bit: both are f64, and nothing rounds between.
  const f64 written = (*d.property(rid(2), "position"))[1].as_float();
  CHECK(written == rig.position(2).y);
  physics::BodyTransform pose;
  REQUIRE(rig.phys.body_transform(rig.body(2), pose));
  CHECK(pose.position == rig.position(2));

  // The static one has not moved and was never written back.
  CHECK(rig.position(1) == WorldPos{0.0, -0.5, 0.0});
  const bool untouched = *d.property(rid(1), "position") == authored;
  CHECK(untouched);
  CHECK(rig.sink.wrote(rid(2)));
  CHECK_FALSE(rig.sink.wrote(rid(1)));
}

TEST_CASE("bodies: a resting body is neither read back nor written back") {
  doc::Document d = empty_document();
  create(d, 1, ground());
  create(d, 2, crate({0.0, 1.0, 0.0}));
  Rig rig;
  rig.write_back_to(d);
  rig.driver.materialize(d);
  rig.step(1);
  CHECK(rig.system.stats().read == 1);
  CHECK(rig.system.stats().written == 1);
  rig.step(k_settle_ticks);

  const u32 commits = rig.sink.commits;
  const u32 journal = d.journal().size();
  CHECK(commits > 0);
  rig.step(120);
  CHECK(rig.system.stats().read == 0);
  CHECK(rig.system.stats().written == 0);
  CHECK(rig.sink.commits == commits);
  CHECK(d.journal().size() == journal);
}

TEST_CASE("bodies: a kinematic entity moved by its transform pushes a box, and stops where it is") {
  doc::Document d = empty_document();
  create(d, 1, ground());
  create(d, 2, box({-3.0, 0.5, 0.0}, {0.5, 0.5, 0.5}, "Kinematic"));
  create(d, 3, crate({0.0, 0.5, 0.0}));
  Rig rig;
  rig.driver.materialize(d);

  // Two metres a second for two seconds: its face starts 2 m from the box's and ends 2 m past it.
  const f64 step = static_cast<f64>(rig.entities.step_seconds());
  const flecs::entity pusher = rig.entity(2);
  for (u32 i = 0; i < 120; ++i) {
    pusher.get_mut<world::Transform>().position.x += 2.0 * step;
    pusher.modified<world::Transform>();
    rig.step(1);
    CHECK(rig.system.stats().pushed == 1);
  }
  const f64 stopped = rig.position(2).x;
  CHECK(near_to(stopped, 1.0, 0.01));
  // In front of it by the two half sizes, less the penetration allowed; not carried off, and not
  // squeezed up or through the ground.
  CHECK(rig.position(3).x > stopped + 1.0 - k_rest_m);
  CHECK(rig.position(3).x < stopped + 2.5);
  CHECK(near_to(rig.position(3).y, 0.5, 0.1));

  // Nothing moves it now. Its body stands exactly where its transform is, and has no speed left to
  // drift with.
  rig.step(60);
  CHECK(rig.system.stats().pushed == 0);
  physics::BodyTransform pose;
  REQUIRE(rig.phys.body_transform(rig.body(2), pose));
  CHECK(pose.position == rig.position(2));
  CHECK(rig.position(2).x == stopped);
  Vec3 velocity{1.0f, 1.0f, 1.0f};
  REQUIRE(rig.phys.body_linear_velocity(rig.body(2), velocity));
  CHECK(velocity == Vec3{});
}

namespace {

constexpr u64 k_pile = 65;  // the ground and four layers of sixteen

// Boxes, balls and capsules in a leaning heap that falls apart, every third of each kind, created
// in the document forwards or backwards.
doc::Document pile(bool backwards) {
  doc::Document d = empty_document();
  for (u64 step = 1; step <= k_pile; ++step) {
    const u64 n = backwards ? k_pile + 1 - step : step;
    if (n == 1) {
      create(d, 1, ground());
      continue;
    }
    const u64 i = n - 2;
    const f64 lean = 0.02 * static_cast<f64>((i * 7) % 11);
    JsonValue p = crate({static_cast<f64>(i % 4) * 0.9 - 1.4 + lean,
                         0.8 + static_cast<f64>(i / 16) * 1.1 + lean,
                         static_cast<f64>((i / 4) % 4) * 0.9 - 1.4 - lean});
    // Not of unit length, as a hand-written one is not.
    p.set("orientation", numbers({0.1 * static_cast<f64>(i % 5), 0.0, 0.05, 1.0}));
    p.set("half_extent", numbers({0.4, 0.4, 0.4}));
    p.set("radius", JsonValue(0.35));
    p.set("half_height", JsonValue(0.2));
    if (i % 3 == 1) p.set("shape", JsonValue("Sphere"));
    if (i % 3 == 2) p.set("shape", JsonValue("Capsule"));
    create(d, n, std::move(p));
  }
  return d;
}

struct PileRun {
  Vector<world::Transform> transforms;  // by record id
  u64 backend_jobs = 0;
  u32 disordered = 0;  // bodies not made in their records' order
};

// `empty_ticks` are run before the first record is materialized.
PileRun run_pile(bool backwards, jobs::JobSystem* job_system, u32 workers, u32 empty_ticks = 0) {
  const doc::Document d = pile(backwards);
  RigOptions options;
  options.job_system = job_system;
  options.workers = workers;
  Rig rig(options);
  rig.step(empty_ticks);
  REQUIRE(rig.phys.stats().steps == empty_ticks);
  REQUIRE(rig.phys.body_count() == 0);
  rig.driver.materialize(d);
  PileRun run;
  // The records have no parents, so the order is their ids', and a body's user data is the order
  // it was made in.
  for (u64 n = 1; n <= k_pile; ++n) {
    u64 made = k_pile;
    REQUIRE(rig.phys.body_user_data(rig.body(n), made));
    if (made != n - 1) ++run.disordered;
  }
  rig.step(300);
  for (u64 n = 1; n <= k_pile; ++n)
    run.transforms.push_back(rig.transform(n));
  run.backend_jobs = rig.phys.stats().backend_jobs;
  return run;
}

// Every byte of every transform; the type has no padding, which the assertion below holds it to.
static_assert(sizeof(world::Transform) == 3 * sizeof(f64) + 4 * sizeof(f32));
static_assert(std::is_trivially_copyable_v<world::Transform>);
bool same_bytes(const PileRun& a, const PileRun& b) {
  return a.transforms.size() == b.transforms.size() &&
         std::memcmp(a.transforms.data(), b.transforms.data(),
                     static_cast<usize>(a.transforms.size()) * sizeof(world::Transform)) == 0;
}

}  // namespace

TEST_CASE("bodies: the same records end on the same bytes at one worker and at four") {
  jobs::JobSystemConfig config;
  config.performance_workers = 4;
  jobs::JobSystem job_system(config);
  const PileRun one = run_pile(false, &job_system, 1);
  const PileRun four = run_pile(false, &job_system, 4);
  REQUIRE(one.transforms.size() == k_pile);
  const bool same = same_bytes(one, four);
  CHECK(same);
  // The two did split their steps differently, or the comparison proved nothing.
  CHECK(four.backend_jobs > one.backend_jobs);
  // And the heap did fall: its top layer was let go above 4 m.
  f64 highest = 0.0;
  for (const world::Transform& t : one.transforms)
    highest = std::max(highest, t.position.y);
  CHECK(highest < 3.9);
}

TEST_CASE("bodies: the order the records were inserted in changes nothing") {
  const PileRun forwards = run_pile(false, nullptr, 0);
  const PileRun backwards = run_pile(true, nullptr, 0);
  CHECK(forwards.disordered == 0);
  CHECK(backwards.disordered == 0);
  const bool same = same_bytes(forwards, backwards);
  CHECK(same);
}

// What lets a host make its physics world with the first body instead of with the session: the
// steps it then never takes would have left nothing behind.
TEST_CASE("bodies: steps of an empty physics world change nothing that falls in it later") {
  const PileRun fresh = run_pile(false, nullptr, 0);
  const PileRun stepped = run_pile(false, nullptr, 0, 300);
  REQUIRE(fresh.transforms.size() == k_pile);
  const bool same = same_bytes(fresh, stepped);
  CHECK(same);
}

TEST_CASE("bodies: a body demoted as it falls comes back where it was, and falls from rest") {
  doc::Document d = empty_document();
  create(d, 1, ground());
  create(d, 2, crate({0.0, 5.0, 0.0}));
  Rig rig;
  rig.driver.materialize(d);
  rig.step(20);
  Vec3 velocity;
  REQUIRE(rig.phys.body_linear_velocity(rig.body(2), velocity));
  CHECK(velocity.y < -2.0f);  // a third of a second of falling

  // Between the two tiers that have a body nothing happens to it.
  const physics::BodyId before = rig.body(2);
  rig.change_tier(2, 0, 1);
  CHECK(rig.body(2) == before);

  rig.change_tier(2, 1, 2);
  CHECK(rig.body(2).is_null());
  CHECK(rig.system.stats().bodies == 1);
  CHECK(rig.phys.body_count() == 1);
  CHECK(rig.system.stats().entities == 2);
  const world::Transform left = rig.transform(2);
  CHECK(left.position.y < 4.6);
  rig.step(30);
  CHECK(rig.position(2) == left.position);  // nothing falls while nobody is near

  rig.change_tier(2, 2, 0);
  REQUIRE_FALSE(rig.body(2).is_null());
  physics::BodyTransform pose;
  REQUIRE(rig.phys.body_transform(rig.body(2), pose));
  CHECK(pose.position == left.position);
  REQUIRE(rig.phys.body_linear_velocity(rig.body(2), velocity));
  CHECK(velocity == Vec3{});

  rig.step(k_settle_ticks);
  const bool rests = near_to(rig.position(2).y, 0.5, k_rest_m);
  CHECK(rests);
}

TEST_CASE("bodies: an entity's tier is the tier hooks', and an edit does not undo it") {
  doc::Document d = empty_document();
  create(d, 1, crate({0.0, 5.0, 0.0}));
  RigOptions options;
  options.tier = 2;
  Rig rig(options);
  rig.driver.materialize(d);
  CHECK(rig.system.stats().entities == 1);
  CHECK(rig.phys.body_count() == 0);
  rig.change_tier(1, 2, 0);
  CHECK(rig.phys.body_count() == 1);

  // The driver hands every edit over at its own tier, 2; the entity is still near.
  set(d, 1, "friction", JsonValue(0.7));
  rig.driver.materialize(d);
  CHECK(rig.phys.body_count() == 1);

  // And the other way: far, an edit of its size makes no body.
  rig.change_tier(1, 0, 2);
  set(d, 1, "half_extent", numbers({1.0, 1.0, 1.0}));
  rig.driver.materialize(d);
  CHECK(rig.phys.body_count() == 0);
}

TEST_CASE("bodies: deleting the records removes their bodies and shapes") {
  doc::Document d = empty_document();
  create(d, 1, ground());
  create(d, 2, crate({0.0, 0.5, 0.0}));
  create(d, 3, crate({3.0, 0.5, 0.0}));
  Rig rig;
  rig.driver.materialize(d);
  CHECK(rig.phys.body_count() == 3);
  CHECK(rig.phys.shape_count() == 2);  // the two crates share one
  CHECK(rig.system.stats().shapes == 2);
  rig.step(5);

  REQUIRE(d.apply(doc::cmd_delete(rid(2)), nullptr, nullptr));
  rig.driver.materialize(d);
  CHECK(rig.phys.body_count() == 2);
  CHECK(rig.phys.shape_count() == 2);  // the other crate still uses it
  CHECK(rig.body(2).is_null());

  REQUIRE(d.apply(doc::cmd_delete(rid(1)), nullptr, nullptr));
  REQUIRE(d.apply(doc::cmd_delete(rid(3)), nullptr, nullptr));
  rig.driver.materialize(d);
  CHECK(rig.phys.body_count() == 0);
  CHECK(rig.phys.shape_count() == 0);
  CHECK(rig.system.stats().entities == 0);
  CHECK(rig.system.stats().bodies == 0);
  CHECK(rig.system.stats().shapes == 0);
}

TEST_CASE("bodies: an entity destroyed outside the driver takes its body with it") {
  doc::Document d = empty_document();
  create(d, 1, ground());
  create(d, 2, crate({0.0, 0.5, 0.0}));
  Rig rig;
  rig.driver.materialize(d);
  CHECK(rig.phys.body_count() == 2);
  rig.entity(2).destruct();
  CHECK(rig.phys.body_count() == 1);
  CHECK(rig.phys.shape_count() == 1);
  // The component taken away does it too, and leaves the entity.
  rig.entity(1).remove<bodies::Body>();
  CHECK(rig.phys.body_count() == 0);
  CHECK(rig.entity(1).is_valid());
}

TEST_CASE("bodies: the system leaves nothing of its own in a physics world that outlives it") {
  physics::World phys;
  physics::WorldOptions options;
  options.max_bodies = 64;
  REQUIRE(phys.init(options) == physics::Status::Ok);
  ecs::SimWorld entities;
  {
    sim::SimScheduler scheduler;
    ecs::RecordMaterializer records(entities.world());
    bodies::BodySystem system;
    system.install(entities, scheduler, phys);
    scheduler.add_hooks(records.hooks());
    scheduler.add_hooks(system.hooks());
    sim::Materializer driver(scheduler, Rig::driver_config(0));
    driver.set_target(records.target());
    doc::Document d = empty_document();
    create(d, 1, ground());
    create(d, 2, crate({0.0, 0.5, 0.0}));
    driver.materialize(d);
    CHECK(phys.body_count() == 2);
  }
  CHECK(phys.body_count() == 0);
  CHECK(phys.shape_count() == 0);
  // The observer went with it: destroying the entity reaches nothing that is gone.
  ecs::entity_for(entities.world(), rid(2)).destruct();
  CHECK(phys.body_count() == 0);
}

TEST_CASE("bodies: a record edited in the document changes its body's shape") {
  doc::Document d = empty_document();
  create(d, 1, ground());
  create(d, 2, crate({0.0, 0.5, 0.0}));
  Rig rig;
  rig.write_back_to(d);
  rig.driver.materialize(d);
  rig.step(k_settle_ticks);
  CHECK_FALSE(rig.phys.body_active(rig.body(2)));

  // Twice the size, and high enough to clear the ground: it lands a metre up, not half of one.
  set(d, 2, "half_extent", numbers({1.0, 1.0, 1.0}));
  set(d, 2, "position", numbers({0.0, 1.5, 0.0}));
  rig.driver.materialize(d);
  CHECK(rig.phys.body_count() == 2);
  CHECK(rig.phys.shape_count() == 2);  // the old shape went with its last user
  rig.step(k_settle_ticks);
  const bool larger = near_to(rig.position(2).y, 1.0, k_rest_m);
  CHECK(larger);

  // And another kind of shape: a ball of 0.3 m rests its radius up.
  set(d, 2, "shape", JsonValue("Sphere"));
  set(d, 2, "radius", JsonValue(0.3));
  rig.driver.materialize(d);
  CHECK(rig.phys.shape_count() == 2);
  rig.step(k_settle_ticks);
  const bool ball = near_to(rig.position(2).y, 0.3, k_rest_m);
  CHECK(ball);
}

TEST_CASE("bodies: an edit that is not of the body leaves it falling; a new place stops it") {
  doc::Document d = empty_document();
  create(d, 1, crate({0.0, 50.0, 0.0}));
  Rig rig;
  rig.write_back_to(d);
  rig.driver.materialize(d);
  rig.step(30);
  const physics::BodyId before = rig.body(1);
  Vec3 falling;
  REQUIRE(rig.phys.body_linear_velocity(before, falling));
  CHECK(falling.y < -4.0f);  // half a second of g, less the damping

  set(d, 1, "name", JsonValue("the falling crate"));
  rig.driver.materialize(d);
  CHECK(rig.body(1) == before);
  Vec3 after;
  REQUIRE(rig.phys.body_linear_velocity(rig.body(1), after));
  CHECK(after == falling);

  set(d, 1, "position", numbers({10.0, 60.0, 0.0}));
  rig.driver.materialize(d);
  CHECK(rig.body(1) == before);  // moved, not remade
  physics::BodyTransform pose;
  REQUIRE(rig.phys.body_transform(rig.body(1), pose));
  CHECK(pose.position == WorldPos{10.0, 60.0, 0.0});
  REQUIRE(rig.phys.body_linear_velocity(rig.body(1), after));
  CHECK(after == Vec3{});
  rig.step(6);
  CHECK(rig.position(1).y < 59.97);  // and it falls from there
}

namespace {

// Hears the log for as long as it lives, a failed REQUIRE's way out included.
struct Listening {
  log::RingSink ring{64};
  Listening() { log::add_sink(&ring); }
  ~Listening() { log::remove_sink(&ring); }
  Listening(const Listening&) = delete;
  Listening& operator=(const Listening&) = delete;
};

}  // namespace

TEST_CASE("bodies: a size that is no size makes no body, is counted, and is logged once") {
  Listening listening;
  doc::Document d = empty_document();
  create(d, 1, ground());
  create(d, 2, box({0.0, 1.0, 0.0}, {0.0, 0.5, 0.5}, "Dynamic"));   // no width
  create(d, 3, box({2.0, 1.0, 0.0}, {0.5, -0.5, 0.5}, "Dynamic"));  // inside out
  JsonValue unsized_ball = crate({4.0, 1.0, 0.0});                  // a size, but not a ball's
  unsized_ball.set("shape", JsonValue("Sphere"));
  create(d, 4, std::move(unsized_ball));
  Rig rig;
  rig.driver.materialize(d);
  CHECK(rig.system.stats().refused == 3);
  CHECK(rig.system.stats().bodies == 1);
  CHECK(rig.phys.body_count() == 1);
  CHECK(rig.phys.shape_count() == 1);
  for (const u64 n : {2u, 3u, 4u}) {
    CHECK(rig.entity(n).is_valid());
    CHECK(rig.body(n).is_null());
  }
  u32 said = 0;
  listening.ring.for_each(0, [&](const log::RingSink::Entry& entry) {
    if (entry.message.find("gets no body") != std::string_view::npos) ++said;
  });
  CHECK(said == 1);
  rig.step(10);
  CHECK(rig.position(2) == WorldPos{0.0, 1.0, 0.0});

  // Mended, it has its body and is no longer counted; leaving makes it nobody's fault either.
  set(d, 2, "half_extent", numbers({0.5, 0.5, 0.5}));
  rig.driver.materialize(d);
  CHECK(rig.system.stats().refused == 2);
  CHECK_FALSE(rig.body(2).is_null());
  rig.change_tier(3, 0, 2);
  CHECK(rig.system.stats().refused == 1);
  REQUIRE(d.apply(doc::cmd_delete(rid(4)), nullptr, nullptr));
  rig.driver.materialize(d);
  CHECK(rig.system.stats().refused == 0);
}

TEST_CASE("bodies: the refused are listed by record, each with its reason") {
  doc::Document d = empty_document();
  create(d, 1, ground());
  JsonValue heavy = crate({2.0, 1.0, 0.0});
  heavy.set("mass", JsonValue(-1.0));
  create(d, 2, std::move(heavy));
  JsonValue slick = crate({4.0, 1.0, 0.0});
  slick.set("friction", JsonValue(-1.0));
  create(d, 3, std::move(slick));
  JsonValue turned = crate({6.0, 1.0, 0.0});
  turned.set("orientation", numbers({0.0, 0.0, 0.0, 0.0}));
  create(d, 4, std::move(turned));
  create(d, 5, box({8.0, 1.0, 0.0}, {0.0, 0.5, 0.5}, "Dynamic"));
  create(d, 6, crate({10.0, 1.0, 0.0}));
  create(d, 7, crate({12.0, 1.0, 0.0}));
  RigOptions options;
  options.max_bodies = 2;  // the ground and the first good crate
  Rig rig(options);
  Vector<bodies::RefusedEntity> refused;
  rig.system.refusals(refused);
  CHECK(refused.empty());

  rig.driver.materialize(d);
  rig.system.refusals(refused);
  REQUIRE(refused.size() == 5);
  CHECK(rig.system.stats().refused == refused.size());
  const bodies::Refusal expected[] = {bodies::Refusal::Mass, bodies::Refusal::Surface,
                                      bodies::Refusal::Pose, bodies::Refusal::Size,
                                      bodies::Refusal::Full};
  const u64 records[] = {2, 3, 4, 5, 7};
  for (u32 i = 0; i < 5; ++i) {
    CHECK(refused[i].entity == rid(records[i]));
    CHECK(refused[i].reason == expected[i]);
  }

  // One mended by an edit is still refused, now because the world is full; one that leaves the
  // tiers a body is made at should have none, and is not listed.
  set(d, 2, "mass", JsonValue(1.0));
  rig.driver.materialize(d);
  rig.change_tier(7, 0, 2);
  rig.system.refusals(refused);
  REQUIRE(refused.size() == 4);
  CHECK(refused[0].reason == bodies::Refusal::Full);
  CHECK(refused[3].entity == rid(5));
}

TEST_CASE("bodies: what a body may be made from is checked by kind") {
  bodies::Body good;
  good.half_extent = Vec3{0.5f, 0.5f, 0.5f};
  CHECK(bodies::check_body(good) == bodies::Refusal::None);
  const f32 infinite = std::numeric_limits<f32>::infinity();
  const f32 not_a_number = std::numeric_limits<f32>::quiet_NaN();

  for (const f32 bad : {0.0f, -1.0f, infinite, not_a_number, 1.0e-9f, 1.0e9f}) {
    bodies::Body body = good;
    body.half_extent.y = bad;
    CHECK(bodies::check_body(body) == bodies::Refusal::Size);
    body = good;
    body.shape = bodies::BodyShape::Sphere;
    body.radius = bad;
    CHECK(bodies::check_body(body) == bodies::Refusal::Size);
    body.shape = bodies::BodyShape::Capsule;
    body.radius = 0.5f;
    body.half_height = bad;
    CHECK(bodies::check_body(body) == bodies::Refusal::Size);
  }
  for (const f32 bad : {-1.0f, infinite, not_a_number, 1.0e-9f}) {
    bodies::Body body = good;
    body.mass = bad;
    CHECK(bodies::check_body(body) == bodies::Refusal::Mass);
  }
  for (const f32 bad : {-0.1f, infinite, not_a_number}) {
    bodies::Body body = good;
    body.friction = bad;
    CHECK(bodies::check_body(body) == bodies::Refusal::Surface);
    body = good;
    body.restitution = bad;
    CHECK(bodies::check_body(body) == bodies::Refusal::Surface);
  }
  bodies::Body bouncy = good;
  bouncy.restitution = 1.5f;  // gains speed at every bounce
  CHECK(bodies::check_body(bouncy) == bodies::Refusal::Surface);
}

TEST_CASE("bodies: a contact names the two entities that touched") {
  doc::Document d = empty_document();
  create(d, 1, ground());
  create(d, 2, crate({0.0, 0.7, 0.0}));
  Rig rig;
  rig.driver.materialize(d);
  // A body the host made itself, whose user data is a slot's number: it is nobody's entity.
  physics::ShapeId shape;
  REQUIRE(rig.phys.create_sphere(0.5f, shape) == physics::Status::Ok);
  physics::BodyDesc desc;
  desc.shape = shape;
  desc.transform.position = WorldPos{100.0, 0.0, 0.0};
  desc.motion = physics::MotionType::Static;
  desc.layer = physics::Layer::Static;
  desc.user_data = 1;
  physics::BodyId hosts;
  REQUIRE(rig.phys.create_body(desc, hosts) == physics::Status::Ok);
  CHECK(rig.system.entity_of(hosts).is_null());
  CHECK(rig.system.entity_of(physics::BodyId{}).is_null());

  bool touched = false;
  for (u32 i = 0; i < 60 && !touched; ++i) {
    rig.step(1);
    for (const physics::ContactEvent& event : rig.phys.contact_events()) {
      if (event.phase != physics::ContactPhase::Begin) continue;
      const Id128 a = rig.system.entity_of(event.a);
      const Id128 b = rig.system.entity_of(event.b);
      const bool named = (a == rid(1) && b == rid(2)) || (a == rid(2) && b == rid(1));
      CHECK(named);
      touched = true;
    }
  }
  CHECK(touched);
}

TEST_CASE("bodies: what rested on a thing falls when the thing is deleted") {
  doc::Document d = empty_document();
  create(d, 1, ground());
  create(d, 2, box({0.0, 0.5, 0.0}, {1.0, 0.5, 1.0}, "Static"));  // a table, its top at 1 m
  create(d, 3, crate({0.0, 1.6, 0.0}));
  create(d, 4, crate({10.0, 0.5, 0.0}));  // far from it, on the ground
  Rig rig;
  rig.write_back_to(d);
  rig.driver.materialize(d);
  rig.step(k_settle_ticks);
  const bool on_table = near_to(rig.position(3).y, 1.5, k_rest_m);
  CHECK(on_table);
  CHECK_FALSE(rig.phys.body_active(rig.body(3)));

  REQUIRE(d.apply(doc::cmd_delete(rid(2)), nullptr, nullptr));
  rig.driver.materialize(d);
  rig.step(1);
  CHECK(rig.system.stats().woken == 1);  // the one on it, and not the one 10 m away
  rig.step(k_settle_ticks);
  const bool on_ground = near_to(rig.position(3).y, 0.5, k_rest_m);
  CHECK(on_ground);
}

namespace {

// The ground at 1, a table at 2 with its top at 1 m, a crate at 3 let go over it.
doc::Document table_and_crate() {
  doc::Document d = empty_document();
  create(d, 1, ground());
  create(d, 2, box({0.0, 0.5, 0.0}, {1.0, 0.5, 1.0}, "Static"));
  create(d, 3, crate({0.0, 1.6, 0.0}));
  return d;
}

}  // namespace

TEST_CASE("bodies: a demoted support leaves its load asleep in its place, and returns under it") {
  doc::Document d = table_and_crate();
  Rig rig;
  rig.write_back_to(d);
  rig.driver.materialize(d);
  rig.step(k_settle_ticks);
  const world::Transform placed = rig.transform(3);
  const bool on_table = near_to(placed.position.y, 1.5, k_rest_m);
  CHECK(on_table);
  CHECK_FALSE(rig.phys.body_active(rig.body(3)));
  const u32 commits = rig.sink.commits;
  REQUIRE(commits > 0);  // the fall was heard, or a silence below says nothing

  rig.change_tier(2, 0, 2);
  CHECK(rig.body(2).is_null());
  rig.step(120);
  CHECK_FALSE(rig.phys.body_active(rig.body(3)));
  const bool stayed = rig.transform(3) == placed;
  CHECK(stayed);

  rig.change_tier(2, 2, 0);
  REQUIRE_FALSE(rig.body(2).is_null());
  rig.step(120);
  CHECK_FALSE(rig.phys.body_active(rig.body(3)));
  const bool still = rig.transform(3) == placed;
  CHECK(still);
  // Neither change was an event: nothing was woken and nothing was written.
  CHECK(rig.system.stats().woken == 0);
  CHECK(rig.sink.commits == commits);

  // It rests on the table and does not hang over it: woken by hand, it stays.
  CHECK(rig.phys.activate_body(rig.body(3)));
  rig.step(k_settle_ticks);
  const bool rests = near_to(rig.position(3).y, 1.5, k_rest_m);
  CHECK(rests);
}

TEST_CASE("bodies: a body that left asleep comes back asleep, its support there or not") {
  doc::Document d = table_and_crate();
  Rig rig;
  rig.write_back_to(d);
  rig.driver.materialize(d);
  rig.step(k_settle_ticks);
  const world::Transform placed = rig.transform(3);
  CHECK_FALSE(rig.phys.body_active(rig.body(3)));
  const u32 commits = rig.sink.commits;
  REQUIRE(commits > 0);

  rig.change_tier(3, 0, 2);
  rig.change_tier(2, 0, 2);
  CHECK(rig.phys.body_count() == 1);
  rig.step(10);
  rig.change_tier(3, 2, 0);  // the crate alone: its table is still away
  REQUIRE_FALSE(rig.body(3).is_null());
  CHECK_FALSE(rig.phys.body_active(rig.body(3)));
  rig.step(120);
  CHECK_FALSE(rig.phys.body_active(rig.body(3)));
  rig.change_tier(2, 2, 0);
  rig.step(120);
  CHECK_FALSE(rig.phys.body_active(rig.body(3)));

  const bool stayed = rig.transform(3) == placed;
  CHECK(stayed);
  CHECK(rig.system.stats().read == 0);
  CHECK(rig.system.stats().woken == 0);
  CHECK(rig.sink.commits == commits);
}

// A deletion is an event wherever the two were when it happened.
TEST_CASE("bodies: what rested on a thing falls when it is deleted while either is away") {
  for (const bool load_away : {false, true}) {
    CAPTURE(load_away);
    doc::Document d = table_and_crate();
    Rig rig;
    rig.write_back_to(d);
    rig.driver.materialize(d);
    rig.step(k_settle_ticks);
    CHECK_FALSE(rig.phys.body_active(rig.body(3)));

    const u64 away = load_away ? 3u : 2u;
    rig.change_tier(away, 0, 2);
    REQUIRE(rig.body(away).is_null());  // it is away, or this is the case of a near deletion
    rig.step(1);
    REQUIRE(d.apply(doc::cmd_delete(rid(2)), nullptr, nullptr));
    rig.driver.materialize(d);
    rig.step(1);
    if (load_away) rig.change_tier(3, 2, 0);
    rig.step(k_settle_ticks);
    const bool on_ground = near_to(rig.position(3).y, 0.5, k_rest_m);
    CHECK(on_ground);
  }
}

TEST_CASE("bodies: the physics world is stepped whichever tiers are active") {
  doc::Document d = empty_document();
  create(d, 1, crate({0.0, 50.0, 0.0}));
  Rig rig;
  rig.driver.materialize(d);
  // Tier 2 alone, which has no bodies: the world may hold others' and is stepped all the same.
  rig.scheduler.set_active_tiers(0x04u);
  rig.step(10);
  CHECK(rig.phys.stats().steps == 10);
  // What was stepped was read back, so the entity is where its body is.
  physics::BodyTransform pose;
  REQUIRE(rig.phys.body_transform(rig.body(1), pose));
  CHECK(pose.position.y < 50.0);
  CHECK(pose.position == rig.position(1));

  // No tier at all is the scheduler's word for running nothing, and this runs nothing then.
  rig.scheduler.set_active_tiers(0);
  rig.step(10);
  CHECK(rig.phys.stats().steps == 10);
}

namespace {

const sim::MaterializeScope k_west = sim::MaterializeScope::of_tile({0, 0});
const sim::MaterializeScope k_east = sim::MaterializeScope::of_tile({1, 0});

// `table_and_crate` across the edge between two tiles of 10 m: the table at 2 is the west tile's,
// and the crate at 3, which rests on it, and the ground are the east tile's.
doc::Document table_in_the_next_tile() {
  doc::Document d = empty_document();
  doc::LayerPartition partition;
  partition.tile_size = 10.0;
  d.set_layer_partition(0, partition);
  create(d, 1, box({15.0, -0.5, 5.0}, {20.0, 0.5, 20.0}, "Static"));
  create(d, 2, box({9.0, 0.5, 5.0}, {2.5, 0.5, 1.0}, "Static"));
  create(d, 3, crate({10.5, 1.6, 5.0}));
  return d;
}

// Both tiles in, the crate asleep on the table.
void settle_on_the_table(Rig& rig, const doc::Document& d) {
  rig.driver.materialize(d, k_west);
  REQUIRE(rig.driver.live() == 1);  // the table alone, or its tile is not let go alone below
  rig.driver.materialize(d, k_east);
  REQUIRE(rig.driver.live() == 3);
  rig.step(k_settle_ticks);
  const bool on_table = near_to(rig.position(3).y, 1.5, k_rest_m);
  REQUIRE(on_table);
  REQUIRE_FALSE(rig.phys.body_active(rig.body(3)));
  REQUIRE(rig.sink.commits > 0);  // the fall was heard, or a silence later says nothing
}

}  // namespace

// Its record stands, so the table is still there: only nobody simulates it.
TEST_CASE("bodies: a crate stays asleep on a table whose tile is let go, and when it returns") {
  // Neither is away, the crate is, or the table is, when the tile goes and when it comes back.
  for (const u64 away : {u64{0}, u64{3}, u64{2}}) {
    CAPTURE(away);
    doc::Document d = table_in_the_next_tile();
    Rig rig;
    rig.write_back_to(d);
    settle_on_the_table(rig, d);
    const world::Transform placed = rig.transform(3);
    const u32 commits = rig.sink.commits;
    const u32 journal = d.journal().size();

    if (away != 0) {
      rig.change_tier(away, 0, 2);
      REQUIRE(rig.body(away).is_null());
    }
    CHECK(rig.driver.dematerialize(k_west) == 1);
    REQUIRE_FALSE(rig.entity(2).is_valid());
    CHECK(rig.body(2).is_null());
    rig.step(120);
    if (away != 3) CHECK_FALSE(rig.phys.body_active(rig.body(3)));
    const bool stayed = rig.transform(3) == placed;
    CHECK(stayed);

    // The tile comes back: near, as the driver brings it, or far and then near.
    CHECK(rig.driver.materialize(d, k_west).created == 1);
    REQUIRE_FALSE(rig.body(2).is_null());
    if (away == 2) {
      rig.change_tier(2, 0, 2);
      rig.step(10);
      rig.change_tier(2, 2, 0);
      REQUIRE_FALSE(rig.body(2).is_null());
    }
    if (away == 3) rig.change_tier(3, 2, 0);
    REQUIRE_FALSE(rig.body(3).is_null());
    CHECK_FALSE(rig.phys.body_active(rig.body(3)));
    rig.step(120);
    CHECK_FALSE(rig.phys.body_active(rig.body(3)));
    const bool still = rig.transform(3) == placed;
    CHECK(still);

    // None of it was an event: nothing was woken and nothing was written.
    CHECK(rig.system.stats().woken == 0);
    CHECK(rig.sink.commits == commits);
    CHECK(d.journal().size() == journal);

    // It rests on the table and does not hang over it: woken by hand, it stays.
    CHECK(rig.phys.activate_body(rig.body(3)));
    rig.step(k_settle_ticks);
    const bool rests = near_to(rig.position(3).y, 1.5, k_rest_m);
    CHECK(rests);
  }
}

// The same table in the same tile, gone rather than let go.
TEST_CASE("bodies: a crate falls when the table in the next tile is deleted or moved away") {
  enum class Gone : u8 { Deleted, DeletedWithItsTile, Moved };
  for (const Gone how : {Gone::Deleted, Gone::DeletedWithItsTile, Gone::Moved}) {
    CAPTURE(static_cast<u32>(how));
    doc::Document d = table_in_the_next_tile();
    Rig rig;
    rig.write_back_to(d);
    settle_on_the_table(rig, d);
    // From here a live pass follows the document's changes, as a streamed host's does.
    REQUIRE(rig.driver.materialize(d, sim::MaterializeScope::live()).dematerialized == 0);

    if (how == Gone::Moved) {
      set(d, 2, "position", numbers({105.0, 0.5, 5.0}));  // to a tile nobody simulates
    } else {
      REQUIRE(d.apply(doc::cmd_delete(rid(2)), nullptr, nullptr));
    }
    if (how == Gone::DeletedWithItsTile) {
      CHECK(rig.driver.dematerialize(k_west) == 1);  // before any pass has seen the deletion
    } else {
      CHECK(rig.driver.materialize(d, sim::MaterializeScope::live()).dematerialized == 1);
    }
    REQUIRE_FALSE(rig.entity(2).is_valid());
    rig.step(1);
    CHECK(rig.system.stats().woken == 1);
    rig.step(k_settle_ticks);
    const bool on_ground = near_to(rig.position(3).y, 0.5, k_rest_m);
    CHECK(on_ground);
  }
}

namespace {

// A metre cube whose record says it lies at rest there.
JsonValue resting_crate(WorldPos at) {
  JsonValue p = crate(at);
  p.set("resting", JsonValue(true));
  return p;
}

}  // namespace

// Both hang 10 cm over the ground, so that the one that is awake moves by more than a solver
// leaves.
TEST_CASE("bodies: a prop that says it rests starts asleep, and nothing of it is written") {
  // Materialized with a body, or far and then promoted for the first time.
  for (const u8 tier : {u8{0}, u8{2}}) {
    CAPTURE(static_cast<u32>(tier));
    doc::Document d = empty_document();
    create(d, 1, ground());
    create(d, 2, resting_crate({0.0, 0.6, 0.0}));
    create(d, 3, crate({5.0, 0.6, 0.0}));
    RigOptions options;
    options.tier = tier;
    Rig rig(options);
    rig.write_back_to(d);
    rig.driver.materialize(d);
    if (tier != 0) {
      CHECK(rig.phys.body_count() == 0);
      rig.step(10);
      for (const u64 n : {u64{1}, u64{2}, u64{3}})
        rig.change_tier(n, tier, 0);
    }
    REQUIRE(rig.phys.body_count() == 3);
    CHECK_FALSE(rig.phys.body_active(rig.body(2)));
    CHECK(rig.phys.body_active(rig.body(3)));

    rig.step(k_settle_ticks);
    CHECK_FALSE(rig.phys.body_active(rig.body(2)));
    CHECK(rig.position(2) == WorldPos{0.0, 0.6, 0.0});
    const bool authored = *d.property(rid(2), "position") == numbers({0.0, 0.6, 0.0});
    CHECK(authored);
    CHECK_FALSE(rig.sink.wrote(rid(2)));
    const bool settled = near_to(rig.position(3).y, 0.5, k_rest_m);
    CHECK(settled);
    CHECK(rig.sink.wrote(rid(3)));  // the other fell, so a write would have been heard

    // It is asleep and not fixed: woken by hand, it falls the rest of the way and is written.
    CHECK(rig.phys.activate_body(rig.body(2)));
    rig.step(k_settle_ticks);
    const bool fell = near_to(rig.position(2).y, 0.5, k_rest_m);
    CHECK(fell);
    CHECK(rig.sink.wrote(rid(2)));
  }
}

TEST_CASE("bodies: a prop that says it rests falls when its support is deleted, near or not") {
  for (const bool load_made : {true, false}) {
    for (const bool table_made : {true, false}) {
      CAPTURE(load_made);
      CAPTURE(table_made);
      doc::Document d = empty_document();
      create(d, 1, ground());
      create(d, 2, box({0.0, 0.5, 0.0}, {1.0, 0.5, 1.0}, "Static"));
      create(d, 3, resting_crate({0.0, 1.5, 0.0}));
      RigOptions options;
      options.tier = 2;
      Rig rig(options);
      rig.write_back_to(d);
      rig.driver.materialize(d);
      rig.change_tier(1, 2, 0);
      if (table_made) rig.change_tier(2, 2, 0);
      if (load_made) rig.change_tier(3, 2, 0);
      rig.step(60);
      CHECK(rig.body(2).is_null() != table_made);
      CHECK(rig.body(3).is_null() != load_made);
      if (load_made) CHECK_FALSE(rig.phys.body_active(rig.body(3)));
      CHECK(rig.position(3) == WorldPos{0.0, 1.5, 0.0});
      CHECK(rig.sink.commits == 0);

      REQUIRE(d.apply(doc::cmd_delete(rid(2)), nullptr, nullptr));
      rig.driver.materialize(d);
      REQUIRE_FALSE(rig.entity(2).is_valid());
      rig.step(1);
      CHECK(rig.system.stats().woken == (load_made ? 1u : 0u));  // a load not made comes awake
      if (!load_made) rig.change_tier(3, 2, 0);
      REQUIRE_FALSE(rig.body(3).is_null());
      rig.step(k_settle_ticks);
      const bool on_ground = near_to(rig.position(3).y, 0.5, k_rest_m);
      CHECK(on_ground);
    }
  }
}

// An edited thing leaves a note of its place for whatever rests on it, and the next tick wakes the
// sleepers round it. This fails where a thing answers its own note: the crate comes awake at its
// first promotion, or is woken in the tick after it, falls and is written. It would pass by
// accident with no tick after the edit, with the crate moved clear of its old place (past twice
// its reach, about 1.8 m), or with nowhere to fall, which is why it hangs 10 cm over the ground.
TEST_CASE("bodies: a resting prop edited before it ever had a body is still asleep at its first") {
  for (const bool moved : {false, true}) {
    for (const bool tick_between : {false, true}) {
      CAPTURE(moved);
      CAPTURE(tick_between);
      doc::Document d = empty_document();
      create(d, 1, ground());
      create(d, 2, resting_crate({0.0, 0.6, 0.0}));
      create(d, 3, crate({5.0, 0.6, 0.0}));
      RigOptions options;
      options.tier = 2;
      Rig rig(options);
      rig.write_back_to(d);
      rig.driver.materialize(d);
      rig.change_tier(1, 2, 0);
      rig.change_tier(3, 2, 0);
      rig.step(10);
      REQUIRE(rig.body(2).is_null());

      if (moved) {
        set(d, 2, "position", numbers({0.1, 0.6, 0.0}));
      } else {
        set(d, 2, "friction", JsonValue(0.7));
      }
      const WorldPos placed{moved ? 0.1 : 0.0, 0.6, 0.0};
      rig.driver.materialize(d);
      if (tick_between) rig.step(1);
      rig.change_tier(2, 2, 0);
      REQUIRE_FALSE(rig.body(2).is_null());
      CHECK_FALSE(rig.phys.body_active(rig.body(2)));
      rig.step(k_settle_ticks);
      CHECK_FALSE(rig.phys.body_active(rig.body(2)));
      CHECK(rig.position(2) == placed);
      CHECK(rig.system.stats().woken == 0);
      CHECK_FALSE(rig.sink.wrote(rid(2)));
      CHECK(rig.sink.wrote(rid(3)));  // the other fell, so a write would have been heard
    }
  }
}

TEST_CASE("bodies: what a record says of rest is for its first body, where the record put it") {
  doc::Document d = empty_document();
  create(d, 1, crate({0.0, 50.0, 0.0}));
  create(d, 2, resting_crate({5.0, 50.0, 0.0}));
  create(d, 3, resting_crate({10.0, 50.0, 0.0}));
  Rig rig;
  rig.write_back_to(d);
  rig.driver.materialize(d);
  rig.step(30);

  // Said of one that is falling, it does not stop it, nor when it comes back from a far tier.
  const physics::BodyId falling = rig.body(1);
  Vec3 before;
  REQUIRE(rig.phys.body_linear_velocity(falling, before));
  CHECK(before.y < -4.0f);
  set(d, 1, "resting", JsonValue(true));
  rig.driver.materialize(d);
  CHECK(rig.body(1) == falling);
  Vec3 after;
  REQUIRE(rig.phys.body_linear_velocity(rig.body(1), after));
  CHECK(after == before);
  rig.change_tier(1, 0, 2);
  rig.change_tier(1, 2, 0);
  REQUIRE_FALSE(rig.body(1).is_null());
  CHECK(rig.phys.body_active(rig.body(1)));

  // An edit of a resting one's name, or of the word itself, leaves it asleep. An edit of what its
  // body is made of makes another, awake, near or far as it was when edited.
  const physics::BodyId asleep = rig.body(2);
  set(d, 2, "name", JsonValue("the resting crate"));
  rig.driver.materialize(d);
  set(d, 2, "resting", JsonValue(false));
  rig.driver.materialize(d);
  set(d, 2, "resting", JsonValue(true));
  rig.driver.materialize(d);
  CHECK(rig.body(2) == asleep);
  CHECK_FALSE(rig.phys.body_active(rig.body(2)));
  CHECK(rig.position(2) == WorldPos{5.0, 50.0, 0.0});
  rig.change_tier(3, 0, 2);
  for (const u64 n : {u64{2}, u64{3}})
    set(d, n, "friction", JsonValue(0.7));
  rig.driver.materialize(d);
  rig.change_tier(3, 2, 0);
  for (const u64 n : {u64{2}, u64{3}}) {
    CAPTURE(n);
    REQUIRE_FALSE(rig.body(n).is_null());
    CHECK(rig.phys.body_active(rig.body(n)));
  }
  rig.step(6);
  CHECK(rig.position(2).y < 49.97);
  CHECK(rig.position(3).y < 49.97);

  // One that something moved before it ever had a body is not where its record had it rest.
  doc::Document moved = empty_document();
  create(moved, 1, resting_crate({0.0, 50.0, 0.0}));
  RigOptions options;
  options.tier = 2;
  Rig other(options);
  other.driver.materialize(moved);
  other.entity(1).get_mut<world::Transform>().position.y = 60.0;
  other.change_tier(1, 2, 0);
  REQUIRE_FALSE(other.body(1).is_null());
  CHECK(other.phys.body_active(other.body(1)));
}

namespace {

// What a record says of its rest: "nothing" where it does not carry the property.
std::string_view rest_of(const doc::Document& d, u64 n) {
  const JsonValue* value = d.property(rid(n), "resting");
  if (value == nullptr) return "nothing";
  return *value == JsonValue(true) ? "rests" : "moves";
}

WorldPos place_of(const doc::Document& d, u64 n) {
  const JsonValue* value = d.property(rid(n), "position");
  REQUIRE(value != nullptr);
  REQUIRE(value->size() == 3);
  return WorldPos{(*value)[0].as_float(), (*value)[1].as_float(), (*value)[2].as_float()};
}

}  // namespace

// A second world over the document the first one wrote is what a load is: every slot and every body
// is new, and the records are all there is.
TEST_CASE("bodies: a prop that settled says so, and lies still in the next world that reads it") {
  doc::Document d = empty_document();
  create(d, 1, ground());
  create(d, 2, crate({0.0, 3.0, 0.0}));
  {
    Rig rig;
    rig.write_back_to(d);
    rig.driver.materialize(d);
    rig.step(6);
    CHECK(rest_of(d, 2) == "nothing");  // awake, which is what its record says by saying nothing
    rig.step(k_settle_ticks);
    REQUIRE_FALSE(rig.phys.body_active(rig.body(2)));
    CHECK(rig.entity(2).get<bodies::Body>().resting);
    CHECK(rest_of(d, 2) == "rests");
    CHECK(rest_of(d, 1) == "nothing");  // a static body is not marked
  }
  const WorldPos settled = place_of(d, 2);
  CHECK(near_to(settled.y, 0.5, k_rest_m));
  const u32 journal = d.journal().size();
  REQUIRE(journal > 2);  // the first world was heard, or the second's silence says nothing

  Rig rig;
  rig.write_back_to(d);
  rig.driver.materialize(d);
  REQUIRE_FALSE(rig.body(2).is_null());
  CHECK_FALSE(rig.phys.body_active(rig.body(2)));
  rig.step(k_settle_ticks);
  CHECK_FALSE(rig.phys.body_active(rig.body(2)));
  CHECK(rig.position(2) == settled);
  CHECK(rig.sink.commits == 0);
  CHECK(d.journal().size() == journal);
}

// The first world wakes one of two marked crates that hang over the ground and stops while it
// falls.
TEST_CASE("bodies: a marked prop caught falling says it moves, and falls in the next world") {
  doc::Document d = empty_document();
  create(d, 1, ground());
  create(d, 2, resting_crate({0.0, 4.0, 0.0}));
  create(d, 3, resting_crate({5.0, 4.0, 0.0}));
  {
    Rig rig;
    rig.write_back_to(d);
    rig.driver.materialize(d);
    rig.step(10);
    CHECK(rig.sink.commits == 0);
    REQUIRE(rig.phys.activate_body(rig.body(2)));
    rig.step(1);
    CHECK(rest_of(d, 2) == "moves");  // at the first flush after it woke
    rig.step(20);
    REQUIRE(rig.phys.body_active(rig.body(2)));
    CHECK_FALSE(rig.sink.wrote(rid(3)));
  }
  const WorldPos caught = place_of(d, 2);
  REQUIRE(caught.y < 3.9);
  REQUIRE(caught.y > 1.0);

  Rig rig;
  rig.write_back_to(d);
  rig.driver.materialize(d);
  REQUIRE_FALSE(rig.body(2).is_null());
  REQUIRE_FALSE(rig.body(3).is_null());
  CHECK(rig.phys.body_active(rig.body(2)));
  CHECK_FALSE(rig.phys.body_active(rig.body(3)));
  CHECK(rig.position(2) == caught);
  rig.step(k_settle_ticks);
  CHECK(near_to(rig.position(2).y, 0.5, k_rest_m));
  CHECK(rest_of(d, 2) == "rests");
  // The one nobody touched hangs where its author put it, and is its author's to the bit.
  CHECK(rest_of(d, 3) == "rests");
  CHECK(place_of(d, 3) == WorldPos{5.0, 4.0, 0.0});
  CHECK_FALSE(rig.sink.wrote(rid(3)));
}

TEST_CASE("bodies: a tile let go keeps what had settled asleep and what was falling awake") {
  doc::Document d = empty_document();
  doc::LayerPartition partition;
  partition.tile_size = 10.0;
  d.set_layer_partition(0, partition);
  create(d, 1, box({15.0, -0.5, 5.0}, {20.0, 0.5, 20.0}, "Static"));
  create(d, 2, crate({2.0, 0.6, 5.0}));
  create(d, 3, resting_crate({7.0, 4.0, 5.0}));
  Rig rig;
  rig.write_back_to(d);
  rig.driver.materialize(d, k_east);
  rig.driver.materialize(d, k_west);
  REQUIRE(rig.driver.live() == 3);
  rig.step(k_settle_ticks);
  REQUIRE_FALSE(rig.phys.body_active(rig.body(2)));
  REQUIRE(rig.phys.activate_body(rig.body(3)));
  rig.step(20);
  REQUIRE(rig.phys.body_active(rig.body(3)));
  const world::Transform settled = rig.transform(2);
  const world::Transform caught = rig.transform(3);
  REQUIRE(caught.position.y > 1.0);

  const u32 commits = rig.sink.commits;
  CHECK(rig.driver.dematerialize(k_west) == 2);
  rig.step(30);
  CHECK(rig.driver.materialize(d, k_west).created == 2);
  CHECK(rig.sink.commits == commits);  // neither its going nor its coming back is written
  REQUIRE_FALSE(rig.body(2).is_null());
  REQUIRE_FALSE(rig.body(3).is_null());
  CHECK_FALSE(rig.phys.body_active(rig.body(2)));
  CHECK(rig.phys.body_active(rig.body(3)));
  const bool where_it_was = rig.transform(3) == caught;
  CHECK(where_it_was);

  rig.sink.records.clear();
  rig.step(k_settle_ticks);
  const bool stayed = rig.transform(2) == settled;
  CHECK(stayed);
  CHECK_FALSE(rig.sink.wrote(rid(2)));
  CHECK(near_to(rig.position(3).y, 0.5, k_rest_m));
  CHECK(rest_of(d, 3) == "rests");
}

TEST_CASE("bodies: a mark that contradicts its body is put right, once") {
  doc::Document d = empty_document();
  create(d, 1, resting_crate({0.0, 50.0, 0.0}));
  create(d, 2, crate({5.0, 50.0, 0.0}));
  Rig rig;
  rig.write_back_to(d);
  rig.driver.materialize(d);
  rig.step(5);
  const physics::BodyId asleep = rig.body(1);
  const physics::BodyId falling = rig.body(2);
  Vec3 before;
  REQUIRE(rig.phys.body_linear_velocity(falling, before));

  set(d, 1, "resting", JsonValue(false));
  set(d, 2, "resting", JsonValue(true));
  rig.driver.materialize(d);
  CHECK(rig.body(1) == asleep);
  CHECK_FALSE(rig.phys.body_active(rig.body(1)));
  CHECK(rig.body(2) == falling);
  Vec3 after;
  REQUIRE(rig.phys.body_linear_velocity(rig.body(2), after));
  CHECK(after == before);
  rig.step(1);
  CHECK(rest_of(d, 1) == "rests");
  CHECK(rest_of(d, 2) == "moves");
  CHECK(rig.position(1) == WorldPos{0.0, 50.0, 0.0});

  // The answer is the world's own write, which is no edit: the two do not go on answering.
  rig.sink.records.clear();
  for (u32 i = 0; i < 10; ++i) {
    rig.driver.materialize(d);
    rig.step(1);
  }
  CHECK_FALSE(rig.sink.wrote(rid(1)));
  CHECK(rig.sink.wrote(rid(2)));  // it is still falling, so a write would have been heard
}

// With a slower write-back the record may still say a prop rests that has been awake for a while,
// and the store puts what the record says into the component at an edit of any kind.
TEST_CASE("bodies: an edit does not bring back a mark the document has not been told is wrong") {
  doc::Document d = empty_document();
  create(d, 1, resting_crate({0.0, 50.0, 0.0}));
  Rig rig;
  rig.write_back_to(d);
  rig.driver.set_writeback_every(1000);
  rig.driver.materialize(d);
  REQUIRE(rig.phys.activate_body(rig.body(1)));
  rig.step(5);
  CHECK_FALSE(rig.entity(1).get<bodies::Body>().resting);
  CHECK(rest_of(d, 1) == "rests");
  CHECK(rig.sink.commits == 0);

  set(d, 1, "name", JsonValue("the crate that fell"));
  rig.driver.materialize(d);
  CHECK(rig.phys.body_active(rig.body(1)));
  CHECK_FALSE(rig.entity(1).get<bodies::Body>().resting);
  CHECK(rig.driver.flush_writeback(rig.scheduler.tick(), rig.scheduler.game_time()) > 0);
  CHECK(rest_of(d, 1) == "moves");
}

// Neither the crate nor its table ever had a body: its record is told all the same, or a world
// loaded from it would have the crate asleep over nothing.
TEST_CASE("bodies: a prop never near enough for a body says it moves once its support is deleted") {
  doc::Document d = empty_document();
  create(d, 1, ground());
  create(d, 2, box({0.0, 0.5, 0.0}, {1.0, 0.5, 1.0}, "Static"));
  create(d, 3, resting_crate({0.0, 1.5, 0.0}));
  create(d, 4, resting_crate({10.0, 0.5, 0.0}));
  {
    RigOptions options;
    options.tier = 2;
    Rig far_off(options);
    far_off.write_back_to(d);
    far_off.driver.materialize(d);
    far_off.step(5);
    CHECK(far_off.sink.commits == 0);
    REQUIRE(d.apply(doc::cmd_delete(rid(2)), nullptr, nullptr));
    far_off.driver.materialize(d);
    far_off.step(1);
    CHECK(far_off.phys.body_count() == 0);
    CHECK(rest_of(d, 3) == "moves");
    CHECK_FALSE(far_off.sink.wrote(rid(4)));
  }

  Rig rig;
  rig.write_back_to(d);
  rig.driver.materialize(d);
  REQUIRE_FALSE(rig.body(3).is_null());
  CHECK(rig.phys.body_active(rig.body(3)));
  rig.step(k_settle_ticks);
  CHECK(near_to(rig.position(3).y, 0.5, k_rest_m));
  CHECK_FALSE(rig.sink.wrote(rid(4)));
}

// Each of these leaves a settled prop to start awake at its next body, or already awake in one, and
// its component says so at once, not at the next read-back: a prop with no body is never read back.
TEST_CASE("bodies: a settled prop says it moves when its next body is to start awake") {
  enum class How : u8 { EditedAway, MovedAway, WokenAsItLeft };
  for (const How how : {How::EditedAway, How::MovedAway, How::WokenAsItLeft}) {
    CAPTURE(static_cast<u32>(how));
    doc::Document d = empty_document();
    create(d, 1, ground());
    create(d, 2, crate({0.0, 0.6, 0.0}));
    Rig rig;
    rig.write_back_to(d);
    rig.driver.materialize(d);
    rig.step(k_settle_ticks);
    REQUIRE(rest_of(d, 2) == "rests");

    if (how == How::WokenAsItLeft) REQUIRE(rig.phys.activate_body(rig.body(2)));
    rig.change_tier(2, 0, 2);
    REQUIRE(rig.body(2).is_null());
    if (how == How::EditedAway) {
      CHECK(rig.entity(2).get<bodies::Body>().resting);  // it left asleep
      set(d, 2, "friction", JsonValue(0.7));
      rig.driver.materialize(d);
    }
    if (how == How::MovedAway) {
      const flecs::entity moved = rig.entity(2);
      moved.get_mut<world::Transform>().position.y = 2.0;
      moved.modified<world::Transform>();
      rig.change_tier(2, 2, 0);
      REQUIRE_FALSE(rig.body(2).is_null());
    }
    CHECK_FALSE(rig.entity(2).get<bodies::Body>().resting);
    rig.step(1);
    CHECK(rest_of(d, 2) == "moves");
  }
}

namespace {

// The fingerprint of the place a record's mark was written at; 0 where it names none.
u64 rest_place_in(const doc::Document& d, u64 n) {
  const JsonValue* value = d.property(rid(n), "rest_place");
  u64 place = 0;
  if (value != nullptr) REQUIRE(value->get_u64(place));
  return place;
}

}  // namespace

// The edit is of the place alone. No world holds the prop when it is made: none runs, or one runs
// and the prop's tile is let go.
TEST_CASE("bodies: a settled prop lifted while no world holds it falls when one does") {
  enum class Next : u8 { World, WorldFarOff, TileReturns };
  for (const Next next : {Next::World, Next::WorldFarOff, Next::TileReturns}) {
    CAPTURE(static_cast<u32>(next));
    doc::Document d = empty_document();
    doc::LayerPartition partition;
    partition.tile_size = 10.0;
    d.set_layer_partition(0, partition);
    create(d, 1, box({15.0, -0.5, 5.0}, {20.0, 0.5, 20.0}, "Static"));
    create(d, 2, crate({5.0, 0.6, 5.0}));
    auto rig = std::make_unique<Rig>();
    rig->write_back_to(d);
    rig->driver.materialize(d, k_east);
    rig->driver.materialize(d, k_west);
    REQUIRE(rig->driver.live() == 2);
    rig->step(k_settle_ticks);
    REQUIRE(rest_of(d, 2) == "rests");
    REQUIRE(rest_place_in(d, 2) != 0);

    const bool far_off = next == Next::WorldFarOff;
    if (next == Next::TileReturns) {
      REQUIRE(rig->driver.dematerialize(k_west) == 1);
    } else {
      rig.reset();
      RigOptions options;
      options.tier = far_off ? 2 : 0;
      rig = std::make_unique<Rig>(options);
      rig->write_back_to(d);
      rig->driver.materialize(d, k_east);
    }
    set(d, 2, "position", numbers({5.0, 2.0, 5.0}));
    CHECK(rest_of(d, 2) == "rests");  // the edit leaves the mark, which no longer counts

    rig->driver.materialize(d, k_west);
    if (far_off) {
      REQUIRE(rig->body(2).is_null());
      rig->step(1);
      CHECK(rest_of(d, 2) == "moves");  // put right though it has no body yet
      rig->change_tier(1, 2, 0);
      rig->change_tier(2, 2, 0);
    }
    REQUIRE_FALSE(rig->body(2).is_null());
    CHECK(rig->phys.body_active(rig->body(2)));
    CHECK(rig->position(2) == WorldPos{5.0, 2.0, 5.0});
    rig->step(1);
    CHECK(rest_of(d, 2) == "moves");
    CHECK(rest_place_in(d, 2) == 0);
    rig->step(k_settle_ticks);
    CHECK(near_to(rig->position(2).y, 0.5, k_rest_m));
    CHECK(rest_of(d, 2) == "rests");
    CHECK(rest_place_in(d, 2) != 0);
  }
}

// Turned where it stands, a crate no longer lies on its face. An author's own mark names no place,
// so it goes with the record wherever the author puts it.
TEST_CASE("bodies: a turn wakes a settled prop, and an author's mark moves with its record") {
  doc::Document d = empty_document();
  create(d, 1, ground());
  create(d, 2, crate({0.0, 0.6, 0.0}));
  create(d, 3, resting_crate({10.0, 4.0, 0.0}));
  {
    Rig rig;
    rig.write_back_to(d);
    rig.driver.materialize(d);
    rig.step(k_settle_ticks);
    REQUIRE(rest_of(d, 2) == "rests");
    CHECK(rest_place_in(d, 3) == 0);
  }
  set(d, 2, "orientation", numbers({0.0, 0.0, 0.38268343, 0.92387953}));
  set(d, 3, "position", numbers({11.0, 5.0, 0.0}));

  Rig rig;
  rig.write_back_to(d);
  rig.driver.materialize(d);
  REQUIRE_FALSE(rig.body(2).is_null());
  REQUIRE_FALSE(rig.body(3).is_null());
  CHECK(rig.phys.body_active(rig.body(2)));
  CHECK_FALSE(rig.phys.body_active(rig.body(3)));
  rig.step(k_settle_ticks);
  CHECK(rig.sink.wrote(rid(2)));
  CHECK_FALSE(rig.sink.wrote(rid(3)));
  CHECK(rig.position(3) == WorldPos{11.0, 5.0, 0.0});
}

// The fingerprint of one place, worked out apart from the code. Records keep it, so a change of the
// function, or of what it is taken over, would wake every settled prop of every save once.
TEST_CASE("bodies: the fingerprint of a place is the one saved records hold") {
  constexpr u64 k_rest_place = 0x4886D918;  // at (0, 4, 0), not turned
  for (const u64 place : {k_rest_place, k_rest_place + 1}) {
    CAPTURE(place);
    doc::Document d = empty_document();
    JsonValue p = resting_crate({0.0, 4.0, 0.0});
    p.set("orientation", numbers({0.0, 0.0, 0.0, 1.0}));
    p.set("rest_place", JsonValue(place));
    create(d, 1, std::move(p));
    Rig rig;
    rig.driver.materialize(d);
    REQUIRE_FALSE(rig.body(1).is_null());
    CHECK(rig.phys.body_active(rig.body(1)) == (place != k_rest_place));
  }

  // And it is what the world writes: here in answer to an edit that says a sleeping crate moves.
  doc::Document d = empty_document();
  create(d, 1, resting_crate({0.0, 4.0, 0.0}));
  Rig rig;
  rig.write_back_to(d);
  rig.driver.materialize(d);
  set(d, 1, "resting", JsonValue(false));
  rig.driver.materialize(d);
  rig.step(1);
  CHECK(rest_of(d, 1) == "rests");
  CHECK(rest_place_in(d, 1) == k_rest_place);
}

TEST_CASE("bodies: a prop's mark and the place it names are written in one transaction") {
  doc::Document d = empty_document();
  create(d, 1, ground());
  create(d, 2, crate({0.0, 1.0, 0.0}));
  Rig rig;
  rig.write_back_to(d);
  rig.driver.materialize(d);
  rig.step(k_settle_ticks);
  REQUIRE(rest_of(d, 2) == "rests");
  const u32 settled = d.journal().size();
  REQUIRE(rig.phys.activate_body(rig.body(2)));
  rig.step(1);
  REQUIRE(rest_of(d, 2) == "moves");

  u32 marks = 0;
  u32 first_mark = 0;
  u32 last_move = 0;
  for (u32 i = 0; i < d.journal().size(); ++i) {
    bool marked = false;
    bool named = false;
    for (const doc::Command& command : d.journal()[i].forward) {
      if (!(command.id == rid(2))) continue;
      if (command.name == "resting") marked = true;
      if (command.name == "rest_place") named = true;
      const bool moved = command.name == "position" || command.name == "orientation";
      if (moved && i < settled) last_move = i;
    }
    CHECK(marked == named);
    if (marked && marks++ == 0) first_mark = i;
  }
  CHECK(marks == 2);  // at rest, and awake again
  CHECK(first_mark < settled);
  CHECK(last_move > 0);
  CHECK(last_move <= first_mark);  // the place it names is the last one written
}

// One side lifted a crate, and the other side's world let it settle. Both changed the place, so the
// merge reports a conflict and keeps one: the mark is taken from the side that wrote it either way.
TEST_CASE("bodies: a crate one side moved and the other settled rests only where it settled") {
  for (const bool keep_move : {true, false}) {
    CAPTURE(keep_move);
    doc::Document d = empty_document();
    create(d, 1, ground());
    create(d, 2, crate({0.0, 0.6, 0.0}));
    const doc::Layer base = std::as_const(d).layer(0);
    doc::Layer moved = base;
    doc::ObjectRecord* record = moved.find(rid(2));
    REQUIRE(record != nullptr);
    record->properties.insert_or_assign("position", numbers({0.0, 3.0, 0.0}));
    {
      Rig rig;
      rig.write_back_to(d);
      rig.driver.materialize(d);
      rig.step(k_settle_ticks);
      REQUIRE(rest_of(d, 2) == "rests");
    }
    const doc::Layer settled = std::as_const(d).layer(0);

    doc::MergeOptions options;
    options.prefer_on_conflict = keep_move ? doc::MergeOptions::Ours : doc::MergeOptions::Theirs;
    doc::MergeResult result;
    REQUIRE(doc::merge_layers(base, moved, settled, options, result, nullptr));
    REQUIRE(result.conflicts.size() == 1);
    doc::Document merged;
    merged.add_layer(std::move(result.merged));
    REQUIRE(rest_of(merged, 2) == "rests");
    CHECK(rest_place_in(merged, 2) == rest_place_in(d, 2));

    Rig rig;
    rig.write_back_to(merged);
    rig.driver.materialize(merged);
    REQUIRE_FALSE(rig.body(2).is_null());
    CHECK(rig.phys.body_active(rig.body(2)) == keep_move);
    rig.step(k_settle_ticks);
    CHECK(near_to(rig.position(2).y, 0.5, k_rest_m));
    CHECK(rig.sink.wrote(rid(2)) == keep_move);
  }
}

namespace {

// The heap run with its write-back on, for as long as most of it needs to settle.
struct WrittenPile {
  doc::Document document;
  Vector<Id128> records;  // what each flush wrote, in order
  u32 commits = 0;
  u32 rest = 0;  // records that say they rest
};

WrittenPile write_pile(jobs::JobSystem* job_system, u32 workers) {
  WrittenPile run;
  run.document = pile(false);
  RigOptions options;
  options.job_system = job_system;
  options.workers = workers;
  Rig rig(options);
  rig.write_back_to(run.document);
  rig.driver.materialize(run.document);
  rig.step(k_settle_ticks);
  run.records = std::move(rig.sink.records);
  run.commits = rig.sink.commits;
  for (u64 n = 1; n <= k_pile; ++n) {
    if (rest_of(run.document, n) == "rests") ++run.rest;
  }
  return run;
}

}  // namespace

TEST_CASE("bodies: two runs mark the same props at the same flushes, whatever the workers") {
  jobs::JobSystemConfig config;
  config.performance_workers = 4;
  jobs::JobSystem job_system(config);
  const WrittenPile one = write_pile(&job_system, 1);
  const WrittenPile again = write_pile(&job_system, 1);
  const WrittenPile four = write_pile(&job_system, 4);
  REQUIRE(one.rest > 0);  // some of the heap had settled, or there were no marks to compare
  REQUIRE(one.commits > 0);
  for (const WrittenPile* other : {&again, &four}) {
    CHECK(other->commits == one.commits);
    CHECK(other->rest == one.rest);
    const bool same_writes = other->records == one.records;
    CHECK(same_writes);
    for (u64 n = 1; n <= k_pile; ++n) {
      CAPTURE(n);
      CHECK(rest_of(other->document, n) == rest_of(one.document, n));
      CHECK(rest_place_in(other->document, n) == rest_place_in(one.document, n));
      const bool same_place = place_of(other->document, n) == place_of(one.document, n);
      CHECK(same_place);
    }
  }
}

// Boxes, balls and capsules lying at every angle, through the text a save writes: a place that lost
// a bit on the way would wake its prop.
TEST_CASE("bodies: a settled heap read back from its text is asleep where it settled") {
  const WrittenPile run = write_pile(nullptr, 0);
  REQUIRE(run.rest > 0);
  const std::string text = run.document.layer(0).to_json_text();
  doc::Layer read("", doc::LayerRole::Base);
  schema::ReadContext context;
  REQUIRE(doc::Layer::from_json_text(text, read, context));
  doc::Document d;
  d.add_layer(std::move(read));

  Rig rig;
  rig.write_back_to(d);
  rig.driver.materialize(d);
  u32 asleep = 0;
  for (u64 n = 1; n <= k_pile; ++n) {
    CAPTURE(n);
    REQUIRE_FALSE(rig.body(n).is_null());
    if (rest_of(d, n) != "rests") continue;
    CHECK_FALSE(rig.phys.body_active(rig.body(n)));
    ++asleep;
  }
  CHECK(asleep == run.rest);
  // And nothing of it is a change. A flush that was refused answers 0 too, so the sink is asked.
  CHECK(rig.driver.flush_writeback(rig.scheduler.tick(), rig.scheduler.game_time()) == 0);
  CHECK(rig.sink.commits == 0);
}

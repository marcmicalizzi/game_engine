// The contact system (docs/subsystems/contacts.md): a physics world, the scheduler and the bus as a
// host joins them, and what is heard.
#include "contacts_test_ground.h"

#include <core/containers/vector.h>
#include <core/math/world.h>
#include <core/memory/memory.h>
#include <domain/contacts/contacts.h>
#include <domain/contacts/footfall.h>
#include <domain/contacts/surfaces.h>

#include <doctest/doctest.h>

#include <cstring>
#include <initializer_list>
#include <string>
#include <utility>

using namespace engine;
using namespace engine::contacts;
using engine::contacts::testing::MaskGround;

namespace {

ContactRow row(ContactSource source, SurfaceKind a, SurfaceKind b, f32 from, const char* sound) {
  ContactRow out;
  out.source = source;
  out.a = a;
  out.b = b;
  out.from_mps = from;
  out.sound = sound;
  return out;
}

// Wood on stone in three bands, a crate on a crate, and steps on three grounds. The bands' edges
// are this test's own: nothing published gives one.
ContactTable test_table() {
  using enum SurfaceKind;
  ContactTable record;
  record.impact_min_mps = 0.5f;
  record.impact_repeat_s = 0.1f;
  record.step_repeat_s = 0.25f;
  record.rows.push_back(row(ContactSource::Impact, Wood, Stone, 0.0f, "tap"));
  record.rows.push_back(row(ContactSource::Impact, Wood, Stone, 2.0f, "knock"));
  record.rows.push_back(row(ContactSource::Impact, Wood, Stone, 4.0f, "crash"));
  record.rows.push_back(row(ContactSource::Impact, Wood, Wood, 0.0f, "clack"));
  record.rows.push_back(row(ContactSource::Step, Unknown, Sand, 0.0f, "step sand"));
  record.rows.push_back(row(ContactSource::Step, Unknown, Stone, 0.0f, "step stone"));
  record.rows.push_back(row(ContactSource::Step, Unknown, Wood, 0.0f, "step boards"));
  record.rows.push_back(row(ContactSource::Step, Unknown, Wood, 2.5f, "run boards"));
  SurfaceName plank;
  plank.name = "plank";
  plank.kind = Wood;
  record.surfaces.push_back(plank);
  SurfaceName slab;
  slab.name = "slab";
  slab.kind = Stone;
  record.surfaces.push_back(slab);
  return record;
}

CompiledTable compiled(const ContactTable& record) {
  CompiledTable table;
  std::string error;
  REQUIRE_MESSAGE(table.compile(record, &error), error);
  return table;
}

constexpr u64 k_ground = 1;

// The ground's user data is 1 and it is stone; every other body is a wooden crate.
SurfaceKind stone_and_crates(const void*, physics::BodyId, u64 user_data) noexcept {
  return user_data == k_ground ? SurfaceKind::Stone : SurfaceKind::Wood;
}

struct Rig {
  physics::World world;
  sim::SimScheduler scheduler;  // 60 Hz
  events::EventBus bus;
  ContactSystem contacts;
  Vector<Contact> heard;
  bool bound = false;

  explicit Rig(const ContactTable& record) {
    physics::WorldOptions options;
    options.max_bodies = 256;
    options.max_body_pairs = 1024;
    options.max_contact_constraints = 1024;
    REQUIRE(world.init(options) == physics::Status::Ok);
    sim::SystemDesc step;
    step.name = "step_world";
    step.phase = sim::TickPhase::Physics;
    step.writes_resources = sim::resource_mask("bodies.world");
    step.context = this;
    step.tick = [](sim::SystemContext& context, sim::Batch) {
      const auto status = static_cast<Rig*>(context.context)->world.step();
      ENGINE_VERIFY(status == physics::Status::Ok, "the test's world steps");
    };
    scheduler.add_system(step);

    BodySurfaces surfaces;
    surfaces.of = &stone_and_crates;
    bound = contacts.install(scheduler, bus, world, compiled(record), surfaces);
    if (bound) {
      const u16 types[] = {contacts.event_type().index};
      events::SubscriberDesc listener;
      listener.name = "listener";
      listener.context = this;
      listener.types = types;
      listener.handle = [](void* context, const events::Event& event, events::Emitter&) {
        auto* self = static_cast<Rig*>(context);
        self->heard.push_back(event.as(self->contacts.event_type()));
      };
      bus.subscribe(listener);
    }
    bus.install(scheduler);
  }

  physics::BodyId box(Vec3 half, WorldPos at, u64 user_data, f32 restitution = 0.0f,
                      bool sensor = false) {
    physics::ShapeId shape;
    REQUIRE(world.create_box(half, shape) == physics::Status::Ok);
    physics::BodyDesc desc;
    desc.shape = shape;
    desc.transform.position = at;
    desc.user_data = user_data;
    desc.restitution = restitution;
    desc.sensor = sensor;
    if (user_data == k_ground || sensor) {
      desc.motion = physics::MotionType::Static;
      desc.layer = physics::Layer::Static;
    }
    physics::BodyId body;
    REQUIRE(world.create_body(desc, body) == physics::Status::Ok);
    return body;
  }
  void ground() { box(Vec3{20.0f, 0.5f, 20.0f}, WorldPos{0.0, -0.5, 0.0}, k_ground); }
  // A metre cube whose underside is `gap` metres over the ground.
  void crate(f64 x, f64 gap, u64 user_data) {
    box(Vec3{0.5f, 0.5f, 0.5f}, WorldPos{x, 0.5 + gap, 0.0}, user_data);
  }
  void step(u32 ticks) {
    for (u32 i = 0; i < ticks; ++i)
      scheduler.step();
  }
  std::string sound(const Contact& contact) const {
    const CompiledRow* found = contacts.table().row(contact.row);
    if (found == nullptr || found->sound == k_no_sound) return std::string();
    return std::string(contacts.table().sound(found->sound));
  }
};

}  // namespace

TEST_CASE("contacts: a dropped crate lands in the band of its speed") {
  struct Drop {
    f64 height;
    f64 speed;  // sqrt(2 g h)
    const char* sound;
  };
  const Drop drops[] = {{0.05, 0.99, "tap"}, {0.5, 3.13, "knock"}, {1.2, 4.85, "crash"}};
  for (const Drop& drop : drops) {
    CAPTURE(drop.height);
    Rig rig(test_table());
    REQUIRE(rig.bound);
    rig.ground();
    rig.crate(0.0, drop.height, 2);
    rig.step(90);
    REQUIRE(rig.heard.size() >= 1u);
    const Contact& first = rig.heard[0];
    CHECK(rig.sound(first) == drop.sound);
    CHECK(first.match == RowMatch::Exact);
    CHECK(first.source == ContactSource::Impact);
    // A step of gravity either way (0.16 m/s) and the backend's damping.
    CHECK(static_cast<f64>(first.strength) == doctest::Approx(drop.speed).epsilon(0.2));
    const bool the_two = (first.subject == k_ground && first.other == 2u) ||
                         (first.subject == 2u && first.other == k_ground);
    CHECK(the_two);
    const SurfaceKind of_crate =
        first.subject == 2u ? first.subject_surface : first.other_surface;
    CHECK(of_crate == SurfaceKind::Wood);
  }
}

TEST_CASE("contacts: a resting stack makes no event") {
  Rig rig(test_table());
  rig.ground();
  for (u64 i = 0; i < 5u; ++i)
    rig.crate(0.0, static_cast<f64>(i), 2u + i);
  rig.step(300);
  CHECK(rig.heard.size() == 0u);
  CHECK(rig.contacts.stats().raised == 0u);
  // It did touch: what kept it silent is the threshold.
  CHECK(rig.contacts.stats().impacts >= 5u);
  CHECK(rig.contacts.stats().soft == rig.contacts.stats().impacts);
}

TEST_CASE("contacts: a pair is heard once inside its repeat time") {
  // Two footsteps of one foot two ticks apart, and one of the other foot between them.
  Rig rig(test_table());
  Footstep step;
  step.walker = 40;
  step.foot = 1;
  step.speed_mps = 1.4f;
  step.ground = SurfaceKind::Sand;
  rig.contacts.add_step(step);
  rig.step(1);
  step.foot = 2;
  rig.contacts.add_step(step);
  rig.step(1);
  step.foot = 1;
  rig.contacts.add_step(step);
  rig.step(1);
  CHECK(rig.heard.size() == 2u);
  CHECK(rig.contacts.stats().repeated == 1u);
  // 0.25 s at 60 Hz is 15 ticks: the first was tick 1, so tick 16 is free.
  rig.step(12);
  rig.contacts.add_step(step);
  rig.step(1);
  CHECK(rig.heard.size() == 3u);
}

TEST_CASE("contacts: a bouncing crate is heard again only past its repeat time") {
  // Dropped from half a metre with most of its speed given back, it meets the ground several times
  // in three seconds, half a second apart at first.
  const auto bounce = [](f32 repeat_s, ContactStats& stats) {
    ContactTable record = test_table();
    record.impact_repeat_s = repeat_s;
    Rig rig(record);
    rig.ground();
    rig.box(Vec3{0.5f, 0.5f, 0.5f}, WorldPos{0.0, 1.0, 0.0}, 2, 0.8f);
    rig.step(180);
    stats = rig.contacts.stats();
    return rig.heard.size();
  };
  ContactStats brief;
  CHECK(bounce(0.1f, brief) >= 2u);
  ContactStats lasting;
  CHECK(bounce(10.0f, lasting) == 1u);
  CHECK(lasting.repeated >= 1u);
}

TEST_CASE("contacts: a sensor a crate falls through is no impact") {
  Rig rig(test_table());
  rig.ground();
  // From half a metre up to one: the crate meets it at 4.4 m/s, far over the threshold.
  rig.box(Vec3{0.5f, 0.25f, 0.5f}, WorldPos{0.0, 0.75, 0.0}, 9, 0.0f, true);
  rig.crate(0.0, 2.0, 2);
  u32 met = 0;
  for (u32 i = 0; i < 90u; ++i) {
    rig.step(1);
    for (const physics::ContactEvent& event : rig.world.contact_events()) {
      if (event.sensor && event.phase == physics::ContactPhase::Begin) ++met;
    }
  }
  CHECK(met >= 1u);  // the world did report it
  REQUIRE(rig.heard.size() >= 1u);
  for (const Contact& contact : rig.heard) {
    CHECK(contact.subject != 9u);
    CHECK(contact.other != 9u);
  }
}

TEST_CASE("contacts: a walk over sand - stone and boards names each step's row") {
  Rig rig(test_table());
  // Sand to 2.5 m, stone after it, and a deck of planks standing on the stone from 6 m on.
  MaskGround ground({0u, 1u, 0xFFu, 0xFFu});
  for (u32 x = 0; x <= MaskGround::k_cells; ++x) {
    const bool sand = x < 3u;
    ground.column(x, {sand ? 255u : 0u, sand ? 0u : 255u, 0u, 0u});
  }
  const SurfaceKind kinds[] = {SurfaceKind::Sand, SurfaceKind::Stone};
  GroundSurfaces surfaces;
  REQUIRE(surfaces.init(ground.masks(), kinds, SurfaceKind::Unknown));

  anim::Clip walk;
  walk.duration = 1.0f;
  REQUIRE(walk.add_mark(11, 0.0f));
  REQUIRE(walk.add_mark(12, 0.5f));

  constexpr f64 k_speed = 1.4;
  for (u32 tick = 0; tick < 360u; ++tick) {
    const f64 from = tick / 60.0;
    const f64 to = (tick + 1u) / 60.0;
    u32 passed[2] = {};
    const u32 count = marks_passed(walk, from, to, true, passed);
    REQUIRE(count <= 2u);
    for (u32 i = 0; i < count; ++i) {
      Footstep step;
      step.position = WorldPos{0.1 + k_speed * from, 0.0, 4.0};
      step.speed_mps = static_cast<f32>(k_speed);
      step.walker = 7;
      step.foot = walk.marks[passed[i]].joint;
      step.ground = step.position.x >= 6.0 ? rig.contacts.table().surface("plank/deck")
                                           : surfaces.at(step.position).kind;
      rig.contacts.add_step(step);
    }
    rig.step(1);
  }
  // Steps at 0.1, 0.8, 1.5, 2.2 m; 2.9 to 5.7 m; 6.4, 7.1, 7.8 m.
  REQUIRE(rig.heard.size() == 12u);
  for (u32 i = 0; i < 12u; ++i) {
    CAPTURE(i);
    const char* expected = i < 4u ? "step sand" : i < 9u ? "step stone" : "step boards";
    CHECK(rig.sound(rig.heard[i]) == expected);
    CHECK(rig.heard[i].source == ContactSource::Step);
    CHECK(rig.heard[i].subject == 7u);
    CHECK(rig.heard[i].other == (i % 2u == 0u ? 11u : 12u));
  }
}

TEST_CASE("contacts: a pair the table has no row for is an event with no row - and counted") {
  Rig rig(test_table());
  Footstep step;
  step.walker = 1;
  step.ground = SurfaceKind::Snow;
  step.speed_mps = 1.0f;
  rig.contacts.add_step(step);
  rig.step(1);
  REQUIRE(rig.heard.size() == 1u);
  CHECK(rig.heard[0].row == k_no_row);
  CHECK(rig.heard[0].match == RowMatch::None);
  CHECK(rig.contacts.stats().unmatched == 1u);
}

namespace {

struct Replay {
  Vector<Contact> heard;
  u64 hash = 0;
};

// Crates of different heights falling together while three walkers step, their calls in either
// order.
Replay run_replay(bool walkers_backwards) {
  Rig rig(test_table());
  rig.ground();
  for (u64 i = 0; i < 8u; ++i)
    rig.crate(-8.0 + 2.0 * static_cast<f64>(i), 0.2 + 0.15 * static_cast<f64>(i), 2u + i);
  for (u32 tick = 0; tick < 120u; ++tick) {
    if (tick % 30u == 0u) {
      for (u64 w = 0; w < 3u; ++w) {
        Footstep step;
        step.walker = 100u + (walkers_backwards ? 2u - w : w);
        step.foot = (tick / 30u) % 2u;
        step.speed_mps = 2.0f + 0.5f * static_cast<f32>(step.walker - 100u);
        step.ground = SurfaceKind::Wood;
        rig.contacts.add_step(step);
      }
    }
    rig.step(1);
  }
  Replay out;
  out.heard = std::move(rig.heard);
  out.hash = rig.bus.delivery_hash();
  return out;
}

}  // namespace

TEST_CASE("contacts: a replay gives the same events - byte for byte") {
  const Replay first = run_replay(false);
  const Replay again = run_replay(false);
  const Replay backwards = run_replay(true);
  // Eight landings and twelve steps at least.
  REQUIRE(first.heard.size() >= 20u);
  REQUIRE(first.heard.size() == again.heard.size());
  REQUIRE(first.heard.size() == backwards.heard.size());
  const usize bytes = first.heard.size() * sizeof(Contact);
  CHECK(std::memcmp(first.heard.data(), again.heard.data(), bytes) == 0);
  CHECK(std::memcmp(first.heard.data(), backwards.heard.data(), bytes) == 0);
  CHECK(first.hash == again.hash);
  CHECK(first.hash == backwards.hash);
}

TEST_CASE("contacts: no table registers nothing - allocates nothing and moves no hash") {
  physics::World world;
  physics::WorldOptions options;
  options.max_bodies = 16;
  REQUIRE(world.init(options) == physics::Status::Ok);
  sim::SimScheduler scheduler;
  events::EventBus bus;
  bus.install(scheduler);
  const u64 schedule = scheduler.schedule_hash();
  const u16 types = bus.type_count();
  const u64 deliveries = bus.delivery_hash();
  ContactSystem contacts;
  CompiledTable none;
  const u64 allocations = mem::allocation_counter();
  CHECK_FALSE(contacts.install(scheduler, bus, world, std::move(none)));
  Footstep step;
  step.speed_mps = 1.0f;
  contacts.add_step(step);
  CHECK(mem::allocation_counter() == allocations);
  CHECK_FALSE(contacts.installed());
  CHECK(scheduler.schedule_hash() == schedule);
  CHECK(bus.type_count() == types);
  for (u32 i = 0; i < 10u; ++i)
    scheduler.step();
  CHECK(bus.delivery_hash() == deliveries);
  CHECK(contacts.stats().steps == 0u);
}

TEST_CASE("contacts: an event starts its row's sound at its place") {
  struct Stage {
    u32 plays = 0;
    u32 clip = 0;
    f32 gain = 0.0f;
    WorldPos at;
  };
  ContactTable record = test_table();
  record.rows[4].level_db = -20.0f;  // "step sand"
  Rig rig(record);
  Stage stage;
  SoundPort port;
  port.context = &stage;
  port.clip = [](void*, std::string_view name, u32& out) {
    if (name == "step stone") return false;  // the scene declares every sound but this
    out = name == "step sand" ? 5u : 6u;
    return true;
  };
  port.play = [](void* context, u32 clip, const WorldPos& at, f32 gain) {
    auto* self = static_cast<Stage*>(context);
    ++self->plays;
    self->clip = clip;
    self->at = at;
    self->gain = gain;
  };
  ContactSounds sounds;
  std::string missing;
  REQUIRE(sounds.bind(rig.bus, rig.contacts, port, &missing));
  CHECK(missing == "step stone\n");

  Footstep step;
  step.walker = 1;
  step.speed_mps = 1.0f;
  step.ground = SurfaceKind::Sand;
  step.position = WorldPos{3.0, 2.0, 1.0};
  rig.contacts.add_step(step);
  rig.step(1);
  CHECK(stage.plays == 1u);
  CHECK(stage.clip == 5u);
  CHECK(static_cast<f64>(stage.gain) == doctest::Approx(0.1).epsilon(1e-4));
  CHECK(stage.at == step.position);

  step.walker = 2;
  step.ground = SurfaceKind::Stone;
  rig.contacts.add_step(step);
  rig.step(1);
  CHECK(stage.plays == 1u);
  CHECK(sounds.played() == 1u);
  CHECK(sounds.undeclared() == 1u);

  // Nothing installed, nothing bound.
  ContactSystem bare;
  ContactSounds silent;
  CHECK_FALSE(silent.bind(rig.bus, bare, port));
}

// The capability in a world (roadmap R474; docs/subsystems/particles.md): what it holds with no
// emitter and with the setting off, its registration, and a ParticleEmitter record thrown.
#include "particles_fixtures.h"

#include <core/hash/hash.h>
#include <core/json/json.h>
#include <core/math/math.h>
#include <core/memory/memory.h>
#include <core/schema/materialize.h>
#include <domain/doc/document.h>
#include <domain/ecs/identity.h>
#include <domain/ecs/materialize.h>
#include <domain/ecs/scheduled_tick.h>
#include <domain/ecs/sim_world.h>
#include <domain/ecs/systems.h>
#include <domain/sim/materialize.h>
#include <systems/particles/particles.h>

#include <doctest/doctest.h>

#include <numbers>
#include <string>
#include <utility>

#include <schemas/particles_ecs.h>
#include <schemas/world_ecs.h>

using namespace engine;
using namespace engine::particles;
using namespace engine::particles_test;

namespace {

// The capability's settings for one case, and back to their defaults after it.
struct Settings {
  explicit Settings(bool enabled, i64 capacity = 256) {
    particles_enabled.set(enabled);
    REQUIRE(particles_capacity.set(capacity));
  }
  ~Settings() {
    particles_enabled.reset();
    particles_capacity.reset();
    particles_substeps.reset();
  }
  ENGINE_NON_COPYABLE(Settings);
};

// A fire's emitter as a component: fixtures' numbers (particles_fixtures.h).
Emitter ember_emitter() {
  Emitter e;
  e.rate_per_s = 120.0f;
  e.speed_min = 0.5f;
  e.speed_mean = 1.5f;
  e.speed_max = 4.0f;
  e.spread = 0.5f;
  e.diameter_min = e.diameter_mean = e.diameter_max = 1e-3f;
  e.density_kg_m3 = static_cast<f32>(k_wood_kg_m3);
  e.life_min = 0.25f;
  e.life_mean = 0.5f;
  e.life_max = 1.0f;
  e.thermal = Thermal::Burning;
  e.temperature = static_cast<f32>(k_ember_k);
  return e;
}

flecs::entity place(ecs::SimWorld& sim, u64 n, WorldPos position, const Emitter& emitter) {
  const flecs::entity e = ecs::create_entity(sim.world(), Id128::from_parts(0x74, n));
  world::Transform transform;
  transform.position = position;
  e.set<world::Transform>(transform);
  e.set<Emitter>(emitter);
  return e;
}

bool holds_nothing(const ParticleSystem& system) {
  return !system.ledger().configured() && system.ledger().spawns().empty() &&
         system.field().states().empty() && system.field().births().empty();
}

u64 bytes_of(const ParticleSystem& system) {
  const ParticleField& field = system.field();
  const u64 states = hash_bytes(field.states().data(), field.states().size_bytes());
  return hash_bytes(field.births().data(), field.births().size_bytes(), states);
}

// What sixty ticks of a world of a hundred things allocate, with the capability's system in it and
// without; `emitters` gives each thing one.
u64 sixty_ticks(bool installed, bool emitters) {
  ecs::SimWorld sim;
  ParticleSystem system;
  world::register_world_components(sim.world());
  register_particles_components(sim.world());
  if (installed) system.install(sim);
  for (u64 i = 0; i < 100; ++i) {
    const flecs::entity e = place(sim, i + 1, WorldPos{static_cast<f64>(i), 0.0, 0.0},
                                  ember_emitter());
    if (!emitters) e.remove<Emitter>();
  }
  for (int i = 0; i < 5; ++i)
    sim.step();
  const u64 before = mem::allocations_on_thread();
  for (int i = 0; i < 60; ++i)
    sim.step();
  const u64 made = mem::allocations_on_thread() - before;
  CHECK(holds_nothing(system));
  return made;
}

}  // namespace

TEST_CASE("particles: the setting is off by default") {
  CHECK_FALSE(particles_enabled.get());
  CHECK(particles_enabled.is_default());
}

TEST_CASE("particles: on, a world with no emitter allocates nothing") {
  const Settings on(true);
  CHECK(sixty_ticks(true, false) == sixty_ticks(false, false));
}

TEST_CASE("particles: off, a world full of emitters allocates nothing") {
  const Settings off(false);
  CHECK(sixty_ticks(true, true) == sixty_ticks(false, true));
}

TEST_CASE("particles: turned on it throws, and turned off it gives the pool back") {
  const Settings on(true);
  ecs::SimWorld sim;
  ParticleSystem system;
  system.install(sim);
  place(sim, 1, WorldPos{1.0, 2.0, 3.0}, ember_emitter());
  for (int i = 0; i < 60; ++i)
    sim.step();
  CHECK(system.ledger().stats().alive > 30);  // 120 a second for half a second each
  CHECK(system.ledger().stats().alive < 90);
  CHECK(system.field().states().size() == 256);
  particles_enabled.set(false);
  sim.step();
  CHECK(holds_nothing(system));
  particles_enabled.set(true);
  sim.step();
  CHECK(system.ledger().configured());
  CHECK(system.ledger().restarted());
}

TEST_CASE("particles: the system registers through the engine's descriptor") {
  ecs::SimWorld sim;
  ParticleSystem system;
  system.install(sim);
  const sim::SystemDesc& desc = system.descriptor();
  CHECK(std::string(desc.name) == "particles.tick");
  CHECK(desc.phase == sim::TickPhase::PostPhysics);
  CHECK(desc.determinism == sim::Determinism::Derived);
  CHECK(desc.reads.test(ecs::component_index<Emitter>(sim.world())));
  CHECK(desc.reads.test(ecs::component_index<world::Transform>(sim.world())));
  CHECK_FALSE(desc.writes.test(ecs::component_index<world::Transform>(sim.world())));
  CHECK(ecs::systems(sim.world()).count_in(sim::TickPhase::PostPhysics) == 1);
}

TEST_CASE("particles: a replay's bytes twice, and under either executor") {
  const Settings on(true);
  // `order` is the order the entities are made in, which is the order the tables give them in.
  const auto run = [](bool scheduled, bool backward) {
    ecs::SimWorld sim;
    ParticleSystem system;
    system.install(sim);
    system.set_wind(Vec3{1.0f, 0.0f, 0.5f});
    for (u64 i = 0; i < 6; ++i) {
      const u64 n = backward ? 6 - i : i + 1;
      place(sim, n, WorldPos{static_cast<f64>(n) * 3.0, 0.0, 0.0}, ember_emitter());
    }
    if (scheduled) {
      sim::SimScheduler scheduler;
      ecs::ScheduledTick tick(sim, scheduler);
      for (int t = 0; t < 90; ++t)
        tick.step();
    } else {
      for (int t = 0; t < 90; ++t)
        sim.step();
    }
    CHECK(system.ledger().stats().alive == 256);  // six ask for 360: the budget's rule ran
    return bytes_of(system);
  };
  const u64 first = run(false, false);
  CHECK(run(false, false) == first);
  CHECK(run(false, true) == first);
  CHECK(run(true, false) == first);
}

TEST_CASE("particles: sparks outlive the emitter that threw them") {
  const Settings on(true);
  ecs::SimWorld sim;
  ParticleSystem system;
  system.install(sim);
  const flecs::entity e = place(sim, 1, WorldPos{}, ember_emitter());
  for (int i = 0; i < 60; ++i)
    sim.step();
  const u32 before = system.ledger().stats().alive;
  e.remove<Emitter>();
  sim.step();
  CHECK_FALSE(system.ledger().restarted());
  CHECK(system.ledger().stats().born == 0);
  CHECK(system.ledger().stats().alive > 0);
  CHECK(system.ledger().stats().alive <= before);
  for (int i = 0; i < 61; ++i)
    sim.step();
  CHECK(system.ledger().stats().alive == 0);
  // Then the pool stands, unstepped: the next emitter's tick does not follow the ledger's last.
  for (int i = 0; i < 5; ++i)
    sim.step();
  CHECK(system.ledger().stats().retired == 0);
  CHECK(system.field().states().size() == 256);
  e.set<Emitter>(ember_emitter());
  sim.step();
  CHECK(system.ledger().restarted());
  CHECK(system.ledger().stats().alive == system.ledger().stats().born);
  sim.step();
  CHECK_FALSE(system.ledger().restarted());
}

TEST_CASE("particles: a ParticleEmitter record throws, its angle and sizes in SI units") {
  const schema::MaterializeInfo* info =
      schema::MaterializeRegistry::global().find("engine.particles.ParticleEmitter");
  REQUIRE(info != nullptr);
  CHECK(info->parent == schema::MaterializeParent::ChildOf);

  const Settings on(true);
  doc::Document d;
  d.add_layer("base", doc::LayerRole::Base);
  JsonValue position = JsonValue::array();
  for (const f64 value : {4.0, 0.5, -2.0})
    position.push_back(JsonValue(value));
  JsonValue props = JsonValue::object();
  props.set("position", position);
  props.set("burst", JsonValue(u32{40}));
  props.set("speed_min", JsonValue(2.0));
  props.set("speed_mean", JsonValue(2.0));
  props.set("speed_max", JsonValue(2.0));
  props.set("spread", JsonValue(90.0));
  props.set("diameter_min", JsonValue(0.01));
  props.set("diameter_mean", JsonValue(0.03));
  props.set("diameter_max", JsonValue(0.07));
  props.set("density_kg_m3", JsonValue(k_steel_kg_m3));
  props.set("life_min", JsonValue(5.0));
  props.set("life_mean", JsonValue(5.0));
  props.set("life_max", JsonValue(5.0));
  props.set("thermal", JsonValue("Burning"));
  props.set("temperature", JsonValue(k_steel_melts_k));
  const Id128 id = Id128::from_parts(0x74, 99);
  const char* type = "engine.particles.ParticleEmitter";
  REQUIRE(d.apply(doc::cmd_create(id, type, Id128{}, std::move(props)), nullptr, nullptr));
  // One that states no size, so that throws nothing and says so.
  JsonValue bare = JsonValue::object();
  bare.set("position", position);
  bare.set("burst", JsonValue(u32{40}));
  const Id128 other = Id128::from_parts(0x74, 100);
  REQUIRE(d.apply(doc::cmd_create(other, type, Id128{}, std::move(bare)), nullptr, nullptr));

  ecs::SimWorld sim;
  ParticleSystem system;
  system.install(sim);
  sim::SimScheduler scheduler;
  ecs::RecordMaterializer records(sim.world());
  scheduler.add_hooks(records.hooks());
  sim::MaterializeConfig config;
  config.tier = 0;
  sim::Materializer driver(scheduler, config);
  driver.set_target(records.target());
  CHECK(driver.materialize(d).created == 2);

  const flecs::entity e = ecs::entity_for(sim.world(), id);
  REQUIRE(e.is_valid());
  const Emitter& emitter = e.get<Emitter>();
  CHECK(within(static_cast<f64>(emitter.spread), 0.5 * std::numbers::pi, 1e-6));
  CHECK(within(static_cast<f64>(emitter.diameter_mean), 30e-6, 1e-6));
  CHECK(emitter.thermal == Thermal::Burning);

  // A start of 0 is the world's first tick, and a burst is thrown once.
  ecs::ScheduledTick tick(sim, scheduler);
  tick.step();
  CHECK(system.ledger().stats().born == 40);
  tick.step();
  CHECK(system.ledger().stats().born == 0);
  CHECK(system.ledger().stats().alive == 40);
  CHECK(system.ledger().stats().emitters_refused == 1);
  CHECK(system.ledger().refusal().find("speed_max") != std::string::npos);
}

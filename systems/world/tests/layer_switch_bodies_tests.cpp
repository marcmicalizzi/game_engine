// Bodies on a layer a game switches (docs/subsystems/world.md, "A layer a game can switch"; roadmap
// W412), over the bodies capability assembled as a host assembles it. A switched-off thing has gone
// for good as far as what leaned on it is concerned: what rested on it wakes and falls, where a
// thing let go with its tile wakes nothing (docs/subsystems/bodies.md, "What it does not do: hold a
// load whose support is away"). The hooks are told which it was, and this case holds a switch on
// the removal's side.
#include <core/ids/id128.h>
#include <core/json/json_value.h>
#include <core/math/world.h>
#include <domain/doc/document.h>
#include <domain/ecs/identity.h>
#include <domain/ecs/materialize.h>
#include <domain/ecs/scheduled_tick.h>
#include <domain/ecs/sim_world.h>
#include <domain/physics/physics.h>
#include <domain/sim/materialize.h>
#include <domain/sim/scheduler.h>
#include <systems/bodies/bodies.h>
#include <systems/world/layer_switches.h>
#include <systems/world/tile_store.h>

#include <doctest/doctest.h>

#include <cmath>
#include <initializer_list>
#include <memory>
#include <schemas/bodies.h>
#include <schemas/world.h>
#include <string>
#include <utility>

using namespace engine;

namespace {

// As in bodies_tests.cpp: the backend's allowed penetration and what the solver leaves, metres; and
// ten seconds, long enough for what is dropped here to land and fall asleep.
constexpr f64 k_rest_m = 0.03;
constexpr u32 k_settle_ticks = 600;

constexpr u64 k_floor = 1;
constexpr u64 k_table = 2;   // before: its top at 1 m
constexpr u64 k_rubble = 3;  // after: its top at 0.4 m
constexpr u64 k_crate = 4;   // the base's, let go over the table
constexpr u64 k_far_crate = 5;
constexpr u64 k_table_switch = 10;
constexpr u64 k_rubble_switch = 11;

Id128 rid(u64 n) { return Id128::from_parts(0xF12E, n); }

JsonValue numbers(std::initializer_list<f64> values) {
  JsonValue v = JsonValue::array();
  for (const f64 value : values)
    v.push_back(JsonValue(value));
  return v;
}

JsonValue box(WorldPos at, WorldPos half, const char* motion) {
  JsonValue p = JsonValue::object();
  p.set("position", numbers({at.x, at.y, at.z}));
  p.set("half_extent", numbers({half.x, half.y, half.z}));
  p.set("motion", JsonValue(motion));
  return p;
}

JsonValue layer_switch(const char* name, const char* layer, bool shown) {
  JsonValue p = JsonValue::object();
  p.set("name", JsonValue(name));
  p.set("layer", JsonValue(layer));
  p.set("shown", JsonValue(shown));
  return p;
}

void create(doc::Document& d, u32 layer, u64 n, const char* type, JsonValue initial) {
  d.set_edit_layer(layer);
  Vector<doc::Diagnostic> diagnostics;
  const bool ok =
      d.apply(doc::cmd_create(rid(n), type, Id128{}, std::move(initial)), nullptr, &diagnostics);
  REQUIRE_MESSAGE(ok, (diagnostics.empty() ? std::string() : diagnostics[0].message));
}

doc::Document place() {
  doc::Document d;
  const u32 base = d.add_layer("base", doc::LayerRole::Base);
  const u32 before = d.add_layer("before", doc::LayerRole::Feature);
  const u32 after = d.add_layer("after", doc::LayerRole::Feature);
  const u32 run = d.add_layer("run", doc::LayerRole::Feature);
  const char* const prop = "engine.bodies.PhysicsProp";
  create(d, base, k_floor, prop, box({0.0, -0.5, 0.0}, {20.0, 0.5, 20.0}, "Static"));
  create(d, before, k_table, prop, box({0.0, 0.5, 0.0}, {1.0, 0.5, 1.0}, "Static"));
  create(d, after, k_rubble, prop, box({0.0, 0.2, 0.0}, {1.0, 0.2, 1.0}, "Static"));
  create(d, base, k_crate, prop, box({0.0, 1.6, 0.0}, {0.5, 0.5, 0.5}, "Dynamic"));
  create(d, base, k_far_crate, prop, box({10.0, 0.5, 0.0}, {0.5, 0.5, 0.5}, "Dynamic"));
  create(d, base, k_table_switch, world::k_layer_switch_type,
         layer_switch("before", "before", true));
  create(d, base, k_rubble_switch, world::k_layer_switch_type,
         layer_switch("after", "after", false));
  d.set_edit_layer(run);  // over every layer whose things move: the write-back's
  return d;
}

struct Sink {
  doc::Document* document = nullptr;
  static bool commit(void* context, const sim::WriteBackBatch& batch) {
    auto* self = static_cast<Sink*>(context);
    doc::Transaction t = self->document->begin(batch.attribution);
    for (const doc::Command& c : batch.commands) {
      if (!t.apply(c)) return false;
    }
    return t.commit();
  }
};

// A host's assembly, as bodies_tests.cpp has it, materialized whole.
struct Rig {
  static sim::MaterializeConfig config() {
    sim::MaterializeConfig c;
    c.tier = 0;
    return c;
  }

  explicit Rig(doc::Document& d)
      : records(entities.world()), driver(scheduler, config()), sink{&d} {
    physics::WorldOptions options;
    options.max_bodies = 1024;
    options.max_body_pairs = 4096;
    options.max_contact_constraints = 4096;
    REQUIRE(phys.init(options) == physics::Status::Ok);
    system.install(entities, scheduler, phys);
    scheduler.add_hooks(records.hooks());
    scheduler.add_hooks(system.hooks());
    driver.set_target(records.target());
    driver.set_writeback_sink(sim::WriteBackSink{&sink, &Sink::commit});
    driver.install_writeback();
    tick = std::make_unique<ecs::ScheduledTick>(entities, scheduler);
    REQUIRE(store.open_memory() == store::Status::Ok);
  }

  void step(u32 ticks) {
    for (u32 i = 0; i < ticks; ++i)
      tick->step();
  }
  f64 height(u64 n) {
    const flecs::entity e = ecs::entity_for(entities.world(), rid(n));
    REQUIRE(e.is_valid());
    return e.get<world::Transform>().position.y;
  }
  bool awake(u64 n) const { return phys.body_active(system.body_of(rid(n))); }

  physics::World phys;
  ecs::SimWorld entities;
  sim::SimScheduler scheduler;
  ecs::RecordMaterializer records;
  bodies::BodySystem system;
  sim::Materializer driver;
  Sink sink;
  std::unique_ptr<ecs::ScheduledTick> tick;
  world::WorldStore store;
  world::LayerSwitches switches;
};

bool near_to(f64 value, f64 expected, f64 bound) { return std::abs(value - expected) <= bound; }

}  // namespace

TEST_CASE("world layers: what rested on a hidden thing falls onto what is shown in its place") {
  doc::Document d = place();
  Rig rig(d);
  world::LayerSwitchesBinding binding;
  binding.document = &d;
  binding.driver = &rig.driver;
  binding.store = &rig.store;
  std::string error;
  REQUIRE_MESSAGE(rig.switches.bind(binding, error), error);
  rig.driver.materialize(d);
  REQUIRE(rig.driver.holds(rid(k_table)));
  REQUIRE_FALSE(rig.driver.holds(rid(k_rubble)));

  // The premise: the crate is asleep on the table, and the other one on the floor.
  rig.step(k_settle_ticks);
  const bool on_table = near_to(rig.height(k_crate), 1.5, k_rest_m);
  REQUIRE(on_table);
  REQUIRE_FALSE(rig.awake(k_crate));
  REQUIRE_FALSE(rig.awake(k_far_crate));

  const world::LayerChange fire[] = {{rid(k_table_switch), false}, {rid(k_rubble_switch), true}};
  world::LayerSwitchReport report;
  REQUIRE_MESSAGE(rig.switches.apply(fire, rig.scheduler.tick(), rig.scheduler.game_time(),
                                     store::EventOrigin::Deterministic, report, error),
                  error);
  CHECK(report.world.dematerialized == 1);
  CHECK(report.world.created == 1);
  rig.step(1);
  CHECK(rig.awake(k_crate));
  CHECK_FALSE(rig.awake(k_far_crate));
  rig.step(k_settle_ticks);
  const bool on_rubble = near_to(rig.height(k_crate), 0.9, k_rest_m);
  CHECK(on_rubble);

  // Back again. The table now overlaps the crate, and where the solver puts the crate is nothing
  // this case says: only that the rubble has gone and the table is there.
  const world::LayerChange undo[] = {{rid(k_table_switch), true}, {rid(k_rubble_switch), false}};
  REQUIRE_MESSAGE(rig.switches.apply(undo, rig.scheduler.tick(), rig.scheduler.game_time(),
                                     store::EventOrigin::Deterministic, report, error),
                  error);
  CHECK(rig.driver.holds(rid(k_table)));
  CHECK_FALSE(rig.driver.holds(rid(k_rubble)));
}

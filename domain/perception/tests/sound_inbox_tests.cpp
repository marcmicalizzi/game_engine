// The bus side: a `Sound` raised on the world event bus reaches hearing through the inbox.

#include "hearing_test_world.h"

#include <domain/events/events.h>
#include <domain/perception/perception.h>

#include <doctest/doctest.h>

using namespace engine;
using namespace engine::perception;
using namespace engine::perception::testing;

TEST_CASE("perception: a tick with no sound delivers nothing to the inbox") {
  events::EventBus bus;
  SoundInbox inbox;
  CHECK_FALSE(inbox.type().valid());
  inbox.attach(bus);
  REQUIRE(inbox.type().valid());
  bus.deliver(sim::TickPhase::EventsIn, 1);
  CHECK(inbox.sounds().empty());
}

TEST_CASE("perception: sounds raised on the bus are resolved in the bus's order") {
  World world;
  REQUIRE(world.build(open_field(1, 1), 1, 1));
  nav::RegionGraph graph;
  world.apply(graph);

  events::EventBus bus;
  SoundInbox inbox;
  inbox.attach(bus);
  // The navigation mesh's origin stands far out in the world, where a float would not hold a
  // centimetre: the event's place is a world position and is brought into the mesh's frame once.
  const WorldPos nav_origin(4'000'000.0, 0.0, -2'000'000.0);

  // Two sources raise in the same tick, the second-registered first: delivery is by source, so
  // the inbox holds them in the world's order and not the raises'.
  const u32 guard = bus.add_source("guard");
  const u32 door = bus.add_source("door");
  Sound slam;
  slam.at = WorldPos(4'000'040.0, 1.0, -1'999'968.0);
  slam.loudness_cdb = 8000;
  slam.budget_cm = 10'000;
  slam.kind = 2;
  Sound step;
  step.at = WorldPos(4'000'010.0, 1.0, -1'999'968.0);
  step.loudness_cdb = 5000;
  step.budget_cm = 3'000;
  step.kind = 1;
  events::Emitter from_door = bus.emitter(door);
  events::Emitter from_guard = bus.emitter(guard);
  REQUIRE(from_door.raise(inbox.type(), slam));
  REQUIRE(from_guard.raise(inbox.type(), step));
  CHECK(inbox.sounds().empty());  // raised is not delivered
  bus.deliver(sim::TickPhase::EventsIn, 1);
  REQUIRE(inbox.sounds().size() == 2u);
  CHECK(inbox.sounds()[0].kind == 1u);
  CHECK(inbox.sounds()[1].kind == 2u);

  Hearing hearing;
  const Listener listeners[1] = {listener_at(graph, 1, Vec3(20.0f, 1.0f, 32.0f), 2995)};
  Vector<Heard> heard;
  u64 hash = 0;
  for (const Sound& sound : inbox.sounds()) {
    const SoundSource source = source_from(sound, nav_origin);
    const u32 first = heard.size();
    const HearingResult result = hearing.resolve(graph, source, listeners, heard);
    hash = hash_heard(hash, source, result,
                      std::span<const Heard>(heard.data() + first, heard.size() - first));
  }
  // The step, 10 m off at 50 dB, arrives at exactly the listener's 29.95 dB threshold (20 dB of
  // spreading, 0.05 of air) and is heard; the slam, 20 m off at 80 dB, arrives at 53.88 dB.
  REQUIRE(heard.size() == 2u);
  CHECK(heard[0].path_cm == 1000);
  CHECK(heard[0].loudness_cdb == 5000 - 2000 - 5);
  CHECK(heard[1].path_cm == 2000);
  CHECK(heard[1].loudness_cdb == 8000 - 2602 - 10);
  CHECK(hash != 0u);

  inbox.clear();
  bus.deliver(sim::TickPhase::EventsIn, 2);
  CHECK(inbox.sounds().empty());
}

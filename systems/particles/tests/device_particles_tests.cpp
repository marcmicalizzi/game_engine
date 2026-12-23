// The pool on a card against the reference, byte for byte (roadmap R474;
// docs/subsystems/particles.md, "On the card").
#include "particles_fixtures.h"

#include <core/containers/vector.h>
#include <domain/gfx/commands.h>
#include <domain/gfx/device.h>
#include <domain/gfx/render_graph.h>
#include <domain/gfx/resources.h>
#include <domain/gfx/test_profile.h>
#include <systems/particles/device_particles.h>
#include <systems/particles/ledger.h>

#include <doctest/doctest.h>

#include <cstring>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::particles;
using namespace engine::particles_test;

namespace {

// As the test's device profile asks (domain/gfx/test_profile.h). A machine with no device skips the
// case; a profile that asks for one and yields none fails it.
bool open_device(gfx::Device& device) {
  gfx::DeviceOptions options;
  options.overrides = gfx::test_device_overrides();
  std::string error;
  if (device.create(options, &error)) return true;
  if (options.overrides.empty()) {
    MESSAGE("no Vulkan device: " << error);
  } else {
    FAIL_CHECK("the test's device profile asked for a device and got none: " << error);
  }
  return false;
}

struct Rig {
  gfx::Device& device;
  ParticleLedger ledger;
  ParticleField field;
  DeviceParticles card;

  Rig(gfx::Device& on, u32 capacity, u32 substeps) : device(on) {
    std::string error;
    REQUIRE_MESSAGE(ledger.configure(config(capacity, substeps), &error), error);
    field.configure(capacity);
    REQUIRE_MESSAGE(card.create(device, capacity, &error), error);
  }
  void tick(u64 now, const std::vector<EmitterDesc>& emitters, Vec3 wind) {
    ledger.advance(now, emitters);
    field.tick(ledger, wind);
    std::string error;
    gfx::RenderGraph graph(device);
    REQUIRE(card.record(graph, ledger, wind));
    REQUIRE_MESSAGE(graph.compile(&error), error);
    REQUIRE_MESSAGE(
        gfx::submit_immediate(
            device, [&](gfx::CommandList commands) { graph.execute(commands); }, &error),
        error);
  }
  void compare() {
    Vector<ParticleState> states;
    Vector<ParticleBirth> births;
    std::string error;
    REQUIRE_MESSAGE(card.read(states, births, &error), error);
    REQUIRE(states.size() == field.states().size());
    u32 differ = 0;
    u32 flying = 0;
    for (u32 slot = 0; slot < states.size(); ++slot) {
      flying += alive(field.states()[slot], field.births()[slot]) ? 1u : 0u;
      const bool same =
          std::memcmp(&states[slot], &field.states()[slot], sizeof(ParticleState)) == 0 &&
          std::memcmp(&births[slot], &field.births()[slot], sizeof(ParticleBirth)) == 0;
      if (same) continue;
      if (differ++ == 0) {
        // The first slot's state, word by word in ParticleState's order; if these agree it is the
        // birth that differs.
        u32 card_words[8] = {};
        u32 host_words[8] = {};
        static_assert(sizeof card_words == sizeof(ParticleState));
        std::memcpy(card_words, &states[slot], sizeof card_words);
        std::memcpy(host_words, &field.states()[slot], sizeof host_words);
        for (u32 w = 0; w < 8; ++w) {
          MESSAGE("slot " << slot << " word " << w << ": card " << card_words[w] << ", host "
                          << host_words[w]);
        }
      }
    }
    CHECK(differ == 0);
    CHECK(flying > 0);
  }
};

}  // namespace

// Red on a card, this case stays red and is reported with what it prints. It is never given a
// tolerance, nor made to depend on the card (the page, "On the card", has how to read it).
TEST_CASE("particles: the pool on the card is the reference's to the byte") {
  gfx::Device device;
  if (!open_device(device)) return;
  // Sparks that cool, embers in a plume and a puff that wanders, so every branch of the step runs,
  // in a pool they overfill; then a crowd of births past one upload's 682; then a rewind.
  const std::vector<EmitterDesc> all = {grinder(1), fire(1), puff(1, 300, 20)};
  const Vec3 wind{1.5f, 0.25f, -0.5f};
  for (const u32 substeps : {1u, 4u}) {
    CAPTURE(substeps);
    Rig rig(device, 200, substeps);
    for (u64 t = 0; t < 120; ++t) {
      rig.tick(t, all, wind);
      if (t == 0 || t == 20 || t == 119) rig.compare();
    }
    rig.tick(5, all, wind);
    rig.compare();
  }
  Rig crowd(device, 2000, 1);
  crowd.tick(0, {puff(1, 5000, 0)}, wind);
  crowd.tick(1, {puff(1, 5000, 0)}, wind);
  crowd.compare();
}

TEST_CASE("particles: a pool on the card is refused for a ledger of another size") {
  gfx::Device device;
  if (!open_device(device)) return;
  Rig rig(device, 64, 1);
  ParticleLedger other;
  REQUIRE(other.configure(config(32)));
  other.advance(0, {});
  gfx::RenderGraph graph(device);
  CHECK_FALSE(rig.card.record(graph, other, Vec3{}));
  CHECK(graph.pass_count() == 0);
  std::string error;
  DeviceParticles none;
  CHECK_FALSE(none.create(device, 0, &error));
  CHECK_FALSE(none.valid());
}

TEST_CASE("particles: a tick on the card makes no buffer") {
  gfx::Device device;
  if (!open_device(device)) return;
  const std::vector<EmitterDesc> all = {grinder(1)};
  Rig rig(device, 128, 1);
  rig.tick(0, all, Vec3{});
  const u64 buffers = gfx::buffers_created_on_thread();
  for (u64 t = 1; t < 30; ++t)
    rig.tick(t, all, Vec3{});
  CHECK(gfx::buffers_created_on_thread() == buffers);
}

#pragma once

// **The pool on a card** (roadmap R474; docs/subsystems/particles.md, "On the card"): the two
// buffers a ledger's particles live in, and the passes that step them and write the tick's births.
// The host's ledger is the only thing that knows who flies and it never asks the card, so nothing
// is read back; `read` is a test's.
//
// Held to ParticleField byte for byte (tests/device_particles_tests.cpp). No host records it yet:
// nothing draws a particle until R46's pass exists, and a pool stepped for no picture is a cost for
// nothing.

#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/gfx/device.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/render_graph.h>
#include <domain/gfx/resources.h>
#include <systems/particles/kernel.h>
#include <systems/particles/ledger.h>

#include <string>

namespace engine::particles {

/// The passes' push constants (`ParticleParams` in shaders/particle_step.slang).
struct DeviceParams {
  u64 states = 0;
  u64 births = 0;
  u64 spawns = 0;
  u32 spawn_count = 0;
  u32 pad = 0;
  StepConstants step;
};

class DeviceParticles {
 public:
  DeviceParticles() noexcept = default;
  ~DeviceParticles();
  ENGINE_NON_COPYABLE(DeviceParticles);

  /// The buffers and pipelines for a ledger of this capacity: 176 bytes a slot, of which 96 are
  /// room for its births' upload. Empty until a ledger's first tick is recorded.
  bool create(const gfx::Device& device, u32 capacity, std::string* error = nullptr);
  void destroy() noexcept;
  bool valid() const noexcept { return device_ != nullptr; }

  /// The passes of the ledger's last tick: `particles.clear` when it restarted, `particles.step`,
  /// and `particles.upload` and `particles.place` when anything was born. Each tick of a ledger is
  /// recorded once and in order, and the ledger is not advanced until the graph has executed: the
  /// births are copied into the command buffer then. False, recording nothing, for a ledger of
  /// another capacity.
  bool record(gfx::RenderGraph& graph, const ParticleLedger& ledger, Vec3 wind);

  /// Both buffers, submitted and waited for: a test's, never a frame's.
  bool read(Vector<ParticleState>& states, Vector<ParticleBirth>& births,
            std::string* error = nullptr);

 private:
  const gfx::Device* device_ = nullptr;
  u32 capacity_ = 0;
  gfx::ShaderModuleHandle module_;
  gfx::ComputePipeline step_;
  gfx::ComputePipeline place_;
  gfx::BufferResource states_;
  gfx::BufferResource births_;
  gfx::BufferResource spawns_;
};

}  // namespace engine::particles

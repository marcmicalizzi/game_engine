#include <domain/gfx/commands.h>
#include <domain/gfx/render_graph.h>
#include <systems/particles/device_particles.h>

#include <algorithm>
#include <cstring>
#include <shaders/particle_step.spv.h>

namespace engine::particles {

namespace {

constexpr u32 k_group = 64;  // numthreads in shaders/particle_step.slang
// What one update_buffer takes, in whole births.
constexpr u32 k_upload = 65536u / static_cast<u32>(sizeof(Spawn));

bool fail(std::string* error, const char* message) {
  if (error != nullptr) *error = message;
  return false;
}

constexpr u32 groups(u32 threads) noexcept { return (threads + k_group - 1u) / k_group; }

gfx::RgBuffer import_slots(gfx::RenderGraph& graph, const char* name,
                           const gfx::BufferResource& buffer) {
  return graph.import_buffer(name, buffer, gfx::PipelineStage::ComputeShader,
                             gfx::MemoryAccess::ShaderWrite);
}

}  // namespace

DeviceParticles::~DeviceParticles() { destroy(); }

void DeviceParticles::destroy() noexcept {
  if (device_ == nullptr) return;
  for (gfx::BufferResource* b : {&states_, &births_, &spawns_}) {
    if (b->buffer.valid()) gfx::destroy_buffer(*device_, *b);
    *b = {};
  }
  for (gfx::ComputePipeline* pipeline : {&step_, &place_}) {
    if (pipeline->pipeline.valid()) gfx::destroy_compute_pipeline(*device_, *pipeline);
    *pipeline = {};
  }
  if (module_.valid()) gfx::destroy_shader_module(*device_, module_);
  module_ = {};
  capacity_ = 0;
  device_ = nullptr;
}

bool DeviceParticles::create(const gfx::Device& device, u32 capacity, std::string* error) {
  destroy();
  if (capacity == 0) return fail(error, "particles: a pool of no particles");
  device_ = &device;
  capacity_ = capacity;
  module_ = gfx::create_shader_module(device, shaders::k_particle_step_spirv,
                                      shaders::k_particle_step_spirv_size, error);
  const gfx::BufferUsage usage = gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress |
                                 gfx::BufferUsage::TransferSrc | gfx::BufferUsage::TransferDst;
  const bool made =
      module_.valid() &&
      gfx::create_compute_pipeline(device, module_, "particle_step", {}, sizeof(DeviceParams),
                                   step_, error) &&
      gfx::create_compute_pipeline(device, module_, "particle_place", {}, sizeof(DeviceParams),
                                   place_, error) &&
      gfx::create_buffer(device, u64{capacity} * sizeof(ParticleState), usage, false, states_,
                         error) &&
      gfx::create_buffer(device, u64{capacity} * sizeof(ParticleBirth), usage, false, births_,
                         error) &&
      gfx::create_buffer(device, u64{capacity} * sizeof(Spawn), usage, false, spawns_, error);
  if (!made) destroy();
  return made;
}

bool DeviceParticles::record(gfx::RenderGraph& graph, const ParticleLedger& ledger, Vec3 wind) {
  if (!valid() || ledger.config().capacity != capacity_) return false;
  const gfx::RgBuffer states = import_slots(graph, "particles.states", states_);
  const gfx::RgBuffer births = import_slots(graph, "particles.births", births_);

  DeviceParams p;
  p.states = states_.address;
  p.births = births_.address;
  p.spawns = spawns_.address;
  p.spawn_count = static_cast<u32>(ledger.spawns().size());
  p.step = ledger_constants(ledger, wind);

  if (ledger.restarted()) {
    // A life of no ticks is a dead slot, so zeros are an empty pool.
    graph.add_pass(
        "particles.clear", gfx::PassKind::Transfer,
        [&](gfx::PassBuilder& b) {
          b.write(states, gfx::Access::TransferWrite);
          b.write(births, gfx::Access::TransferWrite);
        },
        [states, births](gfx::CommandList commands, gfx::RenderGraph& g) {
          commands.fill_buffer(g.buffer(states).buffer, 0, gfx::k_whole_size, 0);
          commands.fill_buffer(g.buffer(births).buffer, 0, gfx::k_whole_size, 0);
        });
  }

  const gfx::ComputePipeline* step = &step_;
  graph.add_pass(
      "particles.step", gfx::PassKind::Compute,
      [&](gfx::PassBuilder& b) {
        b.read(births, gfx::Access::ComputeRead);
        b.write(states, gfx::Access::ComputeReadWrite);
      },
      [step, p](gfx::CommandList commands, gfx::RenderGraph&) {
        commands.bind_pipeline(gfx::BindPoint::Compute, step->pipeline);
        commands.push_constants(step->layout, gfx::ShaderStage::Compute, 0, sizeof p, &p);
        commands.dispatch(groups(p.step.count), 1, 1);
      });
  if (p.spawn_count == 0) return true;

  const gfx::RgBuffer spawns = import_slots(graph, "particles.spawns", spawns_);
  const Spawn* from = ledger.spawns().data();
  graph.add_pass(
      "particles.upload", gfx::PassKind::Transfer,
      [&](gfx::PassBuilder& b) { b.write(spawns, gfx::Access::TransferWrite); },
      [spawns, from, count = p.spawn_count](gfx::CommandList commands, gfx::RenderGraph& g) {
        for (u32 at = 0; at < count; at += k_upload) {
          const u32 some = std::min(k_upload, count - at);
          commands.update_buffer(g.buffer(spawns).buffer, u64{at} * sizeof(Spawn),
                                 u64{some} * sizeof(Spawn), from + at);
        }
      });
  const gfx::ComputePipeline* place = &place_;
  graph.add_pass(
      "particles.place", gfx::PassKind::Compute,
      [&](gfx::PassBuilder& b) {
        b.read(spawns, gfx::Access::ComputeRead);
        b.write(states, gfx::Access::ComputeReadWrite);
        b.write(births, gfx::Access::ComputeReadWrite);
      },
      [place, p](gfx::CommandList commands, gfx::RenderGraph&) {
        commands.bind_pipeline(gfx::BindPoint::Compute, place->pipeline);
        commands.push_constants(place->layout, gfx::ShaderStage::Compute, 0, sizeof p, &p);
        commands.dispatch(groups(p.spawn_count), 1, 1);
      });
  return true;
}

bool DeviceParticles::read(Vector<ParticleState>& states, Vector<ParticleBirth>& births,
                           std::string* error) {
  if (!valid()) return fail(error, "particles: no device");
  const u64 state_bytes = u64{capacity_} * sizeof(ParticleState);
  const u64 birth_bytes = u64{capacity_} * sizeof(ParticleBirth);
  gfx::BufferResource staging;
  if (!gfx::create_buffer(*device_, state_bytes + birth_bytes, gfx::BufferUsage::TransferDst, true,
                          staging, error))
    return false;
  bool ok = false;
  {
    gfx::RenderGraph graph(*device_);
    const gfx::RgBuffer from_states = import_slots(graph, "particles.states", states_);
    const gfx::RgBuffer from_births = import_slots(graph, "particles.births", births_);
    const gfx::RgBuffer to = graph.import_buffer("particles.staging", staging);
    graph.add_pass(
        "particles.read", gfx::PassKind::Transfer,
        [&](gfx::PassBuilder& b) {
          b.read(from_states, gfx::Access::TransferRead);
          b.read(from_births, gfx::Access::TransferRead);
          b.write(to, gfx::Access::TransferWrite);
        },
        [from_states, from_births, to, state_bytes, birth_bytes](gfx::CommandList commands,
                                                                 gfx::RenderGraph& g) {
          commands.copy_buffer(g.buffer(from_states).buffer, g.buffer(to).buffer,
                               gfx::BufferCopy{0, 0, state_bytes});
          commands.copy_buffer(g.buffer(from_births).buffer, g.buffer(to).buffer,
                               gfx::BufferCopy{0, state_bytes, birth_bytes});
        });
    ok = graph.compile(error) &&
         gfx::submit_immediate(
             *device_, [&](gfx::CommandList commands) { graph.execute(commands); }, error);
  }
  if (ok) {
    states.resize(capacity_);
    births.resize(capacity_);
    const char* bytes = static_cast<const char*>(staging.mapped);
    // Through void*: GCC's -Wclass-memaccess reads the default member values as a constructor.
    std::memcpy(static_cast<void*>(states.data()), bytes, state_bytes);
    std::memcpy(static_cast<void*>(births.data()), bytes + state_bytes, birth_bytes);
  }
  gfx::destroy_buffer(*device_, staging);
  return ok;
}

}  // namespace engine::particles

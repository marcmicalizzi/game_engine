#include <core/containers/vector.h>
#include <domain/gfx/commands.h>
#include <domain/gfx/gpu_timer.h>
#include <domain/gfx/render_graph.h>
#include <systems/water_live/water_live.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <shaders/water_step.spv.h>
#include <shaders/water_step_wet.spv.h>

// The host half of the step on the card (docs/subsystems/water_live.md, "Running it"). Every pass
// goes through a render graph, so no barrier is written by hand (gfx.md, "Render graph v0"); the
// graph here is the water's own, built, submitted and waited for by the calls that move data, or
// handed in by a caller through record().

namespace engine::water_live {

namespace {

constexpr u64 k_fnv_offset = 0xcbf29ce484222325ull;
constexpr u64 k_fnv_prime = 0x100000001b3ull;

constexpr gfx::BufferUsage k_state_usage =
    gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress |
    gfx::BufferUsage::TransferSrc | gfx::BufferUsage::TransferDst;

f32 infinity() noexcept { return std::numeric_limits<f32>::infinity(); }

// The buffers as one graph sees them.
using Imports = StepBuffers;

Imports import_all(gfx::RenderGraph& graph, const gfx::BufferResource (&state)[2],
                   const gfx::BufferResource& bed, const gfx::BufferResource& manning,
                   const gfx::BufferResource& source, const gfx::BufferResource& partials,
                   const gfx::BufferResource& ledger, const gfx::BufferResource& staging,
                   const gfx::BufferResource& faces_x, const gfx::BufferResource& faces_y,
                   const gfx::BufferResource& ghosts) {
  // Every buffer was last written by an earlier submission that has been waited for; the graph is
  // told so, and orders its first use behind it.
  constexpr gfx::PipelineStage stage = gfx::PipelineStage::ComputeShader;
  constexpr gfx::MemoryAccess access = gfx::MemoryAccess::ShaderWrite;
  Imports im;
  im.state[0] = graph.import_buffer("water.state.0", state[0], stage, access);
  im.state[1] = graph.import_buffer("water.state.1", state[1], stage, access);
  im.bed = graph.import_buffer("water.bed", bed, stage, access);
  im.manning = graph.import_buffer("water.manning", manning, stage, access);
  im.source = graph.import_buffer("water.source", source, stage, access);
  im.partials = graph.import_buffer("water.partials", partials, stage, access);
  im.ledger = graph.import_buffer("water.ledger", ledger, stage, access);
  im.staging = graph.import_buffer("water.staging", staging, stage, access);
  im.faces_x = graph.import_buffer("water.faces.x", faces_x, stage, access);
  im.faces_y = graph.import_buffer("water.faces.y", faces_y, stage, access);
  im.ghosts = graph.import_buffer("water.ghosts", ghosts, stage, access);
  return im;
}

template <class Build>
bool run_graph(const gfx::Device& device, Build&& build, std::string* error) {
  gfx::RenderGraph graph(device);
  build(graph);
  if (!graph.compile(error)) return false;
  return gfx::submit_immediate(
      device, [&](gfx::CommandList commands) { graph.execute(commands); }, error);
}

void add_copy(gfx::RenderGraph& graph, gfx::RgBuffer from, gfx::RgBuffer to, u64 bytes,
              u64 to_offset = 0) {
  graph.add_pass(
      "water.copy", gfx::PassKind::Transfer,
      [&](gfx::PassBuilder& b) {
        b.read(from, gfx::Access::TransferRead);
        b.write(to, gfx::Access::TransferWrite);
      },
      [from, to, bytes, to_offset](gfx::CommandList commands, gfx::RenderGraph& g) {
        commands.copy_buffer(g.buffer(from).buffer, g.buffer(to).buffer,
                             gfx::BufferCopy{0, to_offset, bytes});
      });
}

bool fail(std::string* error, const char* message) {
  if (error != nullptr) *error = message;
  return false;
}

}  // namespace

u64 hash_floats(std::span<const f32> values) noexcept {
  u64 hash = k_fnv_offset;
  for (const f32 v : values) {
    u32 bits = 0;
    std::memcpy(&bits, &v, sizeof bits);
    for (u32 b = 0; b < 4; ++b) {
      hash ^= (bits >> (8 * b)) & 0xffu;
      hash *= k_fnv_prime;
    }
  }
  return hash;
}

f64 open_edges_m3(const WaterLedger& ledger, f64 (&each)[k_edge_count]) noexcept {
  f64 sum = 0.0;
  for (u32 e = 0; e < k_edge_count; ++e) {
    each[e] = static_cast<f64>(ledger.open_hi[e]) + static_cast<f64>(ledger.open_lo[e]);
    sum += each[e];
  }
  return sum;
}

DeviceStep::~DeviceStep() { destroy(); }

bool DeviceStep::create(const gfx::Device& device, const water_state::Config& config,
                        const StepOptions& options, std::string* error) {
  destroy();
  if (config.nx == 0 || config.ny == 0) return fail(error, "water_live: an empty grid");
  // The card's step caps the push at one cell and takes the friction in the default form (W309,
  // W264): a configuration asking otherwise is refused, not run differently from the reference.
  if (config.push_cap_cells != 1.0 || config.friction_full_implicit)
    return fail(error,
                "water_live: the card runs the reference's default push cap and friction only");
  // The carried quantities (W193), refused as a whole rather than run differently from the
  // reference. A stored face's four floats are full, so that form has no room for what they read.
  if (config.carried > water_state::k_max_carried)
    return fail(error, "water_live: too many carried quantities");
  if (config.carried != 0 && options.stored_faces)
    return fail(error, "water_live: stored faces carry no quantities");
  if (config.carried != 0 && !(config.front_rise > 0.0))
    return fail(error, "water_live: a front's rise is not positive");
  // The wet workgroups' form (W403): what it cannot keep to the bytes of the whole grid's.
  if (options.wet_groups && options.stored_faces)
    return fail(error, "water_live: stored faces are a pass over the whole grid, not its wet part");
  if (options.wet_groups && !(static_cast<f32>(config.dry_depth_m) > 0.0f))
    return fail(error, "water_live: wet workgroups need a dry depth above zero");
  config_ = config;
  options_ = options;
  source_every_ = 1;
  source_phase_ = 0;
  cells_ = config.nx * config.ny;
  groups_x_ = (config.nx + k_group_side - 1) / k_group_side;
  groups_y_ = (config.ny + k_group_side - 1) / k_group_side;
  flags_ = 0;
  if (options.stored_faces) flags_ |= k_flag_stored_faces;
  // The edges' lists, kept here so config_ names no caller's memory (W305).
  // Counted in the Vector's u32: a list that fits has at most its side's cells as runs.
  u32 listed = 0;
  for (const std::span<const water_state::EdgeRun> runs : config.edge_runs)
    listed += static_cast<u32>(runs.size());
  runs_.resize(listed);
  u32 at = 0;
  for (std::span<const water_state::EdgeRun>& runs : config_.edge_runs) {
    const u32 length = static_cast<u32>(runs.size());
    for (u32 k = 0; k < length; ++k)
      runs_[at + k] = runs[k];
    runs = std::span<const water_state::EdgeRun>{runs_.data() + at, length};
    at += length;
  }
  // Each edge's kind, a nibble an edge in k_edge_count's order (the shader's edge_kind): a side of
  // one kind is that kind, as it was before sides were split; a side of several (W280, W305) is
  // k_edge_by_cell, and its cells' kinds are read from the ghosts' buffer.
  const u32 edge_cells = 2 * (config.nx + config.ny);
  Vector<water_state::Edge> kinds;
  kinds.resize(edge_cells, water_state::Edge::closed);
  if (!water_state::edge_kinds(config_, {kinds.data(), kinds.size()}))
    return fail(error, "water_live: an edge's list that does not fit its side");
  edges_ = 0;
  ghost_edges_ = false;
  by_cell_ = false;
  run_block_.clear();  // a later create with no runs' block keeps none of an earlier one's
  flux_sides_ = 0;
  stage_sides_ = 0;
  u32 flux_cells[k_edge_count] = {};
  for (u32 e = 0, base = 0; e < k_edge_count; ++e) {
    const u32 count = e < 2 ? config.ny : config.nx;
    const u32 first = static_cast<u32>(kinds[base]);
    if (first > static_cast<u32>(water_state::Edge::critical))
      return fail(error, "water_live: an edge of no known kind");
    bool one = true;
    for (u32 k = 0; k < count; ++k) {
      const u32 kind = static_cast<u32>(kinds[base + k]);
      one = one && kind == first;
      ghost_edges_ = ghost_edges_ || kind >= static_cast<u32>(water_state::Edge::flux);
      flux_cells[e] += kind == static_cast<u32>(water_state::Edge::flux) ? 1u : 0u;
      if (kind == static_cast<u32>(water_state::Edge::stage)) stage_sides_ |= 1u << e;
    }
    if (flux_cells[e] != 0) flux_sides_ |= 1u << e;
    edges_ |= (one ? first : k_edge_by_cell) << (4 * e);
    // A side whose list holds two flux runs or two stage runs may be given a value a run (W316):
    // the runs' block is made for it, though its nibble stays its kind's until set_edges is.
    u32 flux_runs = 0;
    u32 stage_runs = 0;
    for (const water_state::EdgeRun& run : config_.edge_runs[e]) {
      flux_runs += run.kind == water_state::Edge::flux ? 1u : 0u;
      stage_runs += run.kind == water_state::Edge::stage ? 1u : 0u;
    }
    by_cell_ = by_cell_ || !one || flux_runs >= 2 || stage_runs >= 2;
    base += count;
  }
  edges_made_ = edges_;
  // A split side's cells are read in the edges' pass and at every edge face, so its buffer is the
  // whole one even with no ghost among them.
  ghost_edges_ = ghost_edges_ || by_cell_;
  current_ = 0;
  device_ = &device;
  // Said once nothing above can refuse, so a refused create leaves no step that claims the form:
  // from here on every failure goes through destroy, which takes it back.
  wet_ = options.wet_groups && wet_groups_fit(config.nx, config.ny);
  feet_named_ = false;
  wet_inputs_.clear();
  if (wet_) wet_inputs_.resize(group_count(), 0u);

  module_ = wet_ ? gfx::create_shader_module(device, shaders::k_water_step_wet_spirv,
                                             shaders::k_water_step_wet_spirv_size, error)
                 : gfx::create_shader_module(device, shaders::k_water_step_spirv,
                                             shaders::k_water_step_spirv_size, error);
  if (!module_.valid()) {
    destroy();
    return false;
  }
  gfx::Specialization spec;
  spec.set(0, options.ops == Ops::fixed ? 1u : 0u);
  // Left unset for a grid that carries nothing (W193): its pipelines keep the constant's default of
  // zero, under which every carried line of the module is dead code. They are made from the new
  // module's bytes all the same, so each is a miss of a pipeline cache filled before W193.
  if (config.carried != 0) spec.set(1, config.carried);
  const u32 push = sizeof(StepParams);
  if (!gfx::create_compute_pipeline(device, module_, "prime_main", {}, push, spec, prime_, error) ||
      !gfx::create_compute_pipeline(device, module_, "dt_main", {}, push, spec, dt_, error) ||
      !gfx::create_compute_pipeline(device, module_, "update_main", {}, push, spec, update_,
                                    error) ||
      !gfx::create_compute_pipeline(device, module_, "faces_x_main", {}, push, spec, faces_x_,
                                    error) ||
      !gfx::create_compute_pipeline(device, module_, "faces_y_main", {}, push, spec, faces_y_,
                                    error) ||
      (ghost_edges_ && !gfx::create_compute_pipeline(device, module_, "edges_main", {}, push, spec,
                                                     edges_pipeline_, error)) ||
      (wet_ && !gfx::create_compute_pipeline(device, module_, "mark_main", {}, push, spec, mark_,
                                             error))) {
    destroy();
    return false;
  }
  const u64 plane = u64{cells_} * sizeof(f32);
  const u64 group_bytes = u64{groups_x_} * groups_y_ * sizeof(WaterPartial);
  const gfx::BufferUsage input_usage = gfx::BufferUsage::Storage |
                                       gfx::BufferUsage::ShaderDeviceAddress |
                                       gfx::BufferUsage::TransferDst;
  const u64 planes = u64{state_planes()} * plane;
  // What the carried quantities do stands behind the ledger (the shader's carried_params).
  const u64 ledger_bytes =
      config.carried != 0 ? k_carried_params_at + sizeof(CarriedParams) : sizeof(WaterLedger);
  // A face is four floats; without stored faces the buffers are a token 16 bytes.
  const u64 x_faces = options.stored_faces ? u64{config.nx + 1} * config.ny * 16 : 16;
  const u64 y_faces = options.stored_faces ? u64{config.nx} * (config.ny + 1) * 16 : 16;
  // The edges' values, the ghosts' speeds and a ghost an edge cell, four floats each; a token 16
  // bytes without a flux, stage or critical edge or a side split by cells. With a split side, the
  // kinds after them: each edge's count of flux cells, each split edge's level (set_edges), then a
  // kind an edge cell, four bytes each (the shader's cell_kind); then the runs' block (W316, the
  // shader's runs_word): each side's valued bits, first run and run count, a run an edge cell, and
  // a value and a flux count a run.
  const u64 ghost_floats = (2 + u64{edge_cells}) * 16;
  const u64 runs_words = 3 * u64{k_edge_count} + edge_cells + 2 * u64{listed};
  const u64 kinds_bytes =
      by_cell_ ? (2 * k_edge_count + u64{edge_cells} + runs_words) * sizeof(u32) : 0;
  const u64 ghost_bytes = ghost_edges_ ? ghost_floats + kinds_bytes : 16;
  if (!gfx::create_buffer(device, ghost_bytes, k_state_usage, false, ghosts_, error) ||
      !gfx::create_buffer(device, planes, k_state_usage, false, state_[0], error) ||
      !gfx::create_buffer(device, planes, k_state_usage, false, state_[1], error) ||
      !gfx::create_buffer(device, x_faces, k_state_usage, false, faces_x_buffer_, error) ||
      !gfx::create_buffer(device, y_faces, k_state_usage, false, faces_y_buffer_, error) ||
      !gfx::create_buffer(device, plane, input_usage, false, bed_, error) ||
      !gfx::create_buffer(device, plane, input_usage, false, manning_, error) ||
      !gfx::create_buffer(device, plane, input_usage, false, source_, error) ||
      !gfx::create_buffer(device, group_bytes, k_state_usage, false, partials_, error) ||
      !gfx::create_buffer(device, ledger_bytes, k_state_usage, false, ledger_, error) ||
      !gfx::create_buffer(device, std::max({planes, u64{256}, ghost_bytes}),
                          gfx::BufferUsage::TransferSrc | gfx::BufferUsage::TransferDst, true,
                          staging_, error)) {
    destroy();
    return false;
  }
  // The wet workgroups' words and the indirect dispatch made from them (W403): two buffers, since a
  // pass reads the one as arguments and writes the other. Neither is made without the form.
  if (wet_ &&
      (!gfx::create_buffer(device, u64{group_count()} * k_wet_words_a_group * sizeof(u32),
                           k_state_usage, false, wet_words_, error) ||
       !gfx::create_buffer(device, 16, k_state_usage | gfx::BufferUsage::Indirect, false, wet_args_,
                           error))) {
    destroy();
    return false;
  }
  // A dry grid over a bed of zero, an empty ledger, and the records of that state.
  WaterLedger empty;
  empty.remaining_s = infinity();
  const bool made = run_graph(
      device,
      [&](gfx::RenderGraph& graph) {
        Imports im = import_all(graph, state_, bed_, manning_, source_, partials_, ledger_,
                                staging_, faces_x_buffer_, faces_y_buffer_, ghosts_);
        import_wet(graph, im);
        const bool wet = wet_;
        if (wet) {
          // No workgroup holds water in either copy, none has an input, and none has run.
          graph.add_pass(
              "water.wet.clear", gfx::PassKind::Transfer,
              [&](gfx::PassBuilder& b) {
                b.write(im.wet_words, gfx::Access::TransferWrite);
                b.write(im.wet_args, gfx::Access::TransferWrite);
              },
              [im](gfx::CommandList commands, gfx::RenderGraph& g) {
                commands.fill_buffer(g.buffer(im.wet_words).buffer, 0, gfx::k_whole_size, 0);
                commands.fill_buffer(g.buffer(im.wet_args).buffer, 0, gfx::k_whole_size, 0);
              });
        }
        graph.add_pass(
            "water.clear", gfx::PassKind::Transfer,
            [&](gfx::PassBuilder& b) {
              b.write(im.state[0], gfx::Access::TransferWrite);
              b.write(im.state[1], gfx::Access::TransferWrite);
              b.write(im.bed, gfx::Access::TransferWrite);
              b.write(im.manning, gfx::Access::TransferWrite);
              b.write(im.source, gfx::Access::TransferWrite);
              b.write(im.ledger, gfx::Access::TransferWrite);
              b.write(im.ghosts, gfx::Access::TransferWrite);
            },
            [im, empty](gfx::CommandList commands, gfx::RenderGraph& g) {
              commands.fill_buffer(g.buffer(im.ghosts).buffer, 0, gfx::k_whole_size, 0);
              commands.fill_buffer(g.buffer(im.state[0]).buffer, 0, gfx::k_whole_size, 0);
              commands.fill_buffer(g.buffer(im.state[1]).buffer, 0, gfx::k_whole_size, 0);
              commands.fill_buffer(g.buffer(im.bed).buffer, 0, gfx::k_whole_size, 0);
              commands.fill_buffer(g.buffer(im.manning).buffer, 0, gfx::k_whole_size, 0);
              commands.fill_buffer(g.buffer(im.source).buffer, 0, gfx::k_whole_size, 0);
              commands.update_buffer(g.buffer(im.ledger).buffer, 0, sizeof empty, &empty);
            });
        const StepParams p = params(0);
        graph.add_pass(
            "water.prime", gfx::PassKind::Compute,
            [&](gfx::PassBuilder& b) {
              b.read(im.state[0], gfx::Access::ComputeRead);
              b.write(im.partials, gfx::Access::ComputeWrite);
              if (wet) b.write(im.wet_words, gfx::Access::ComputeReadWrite);
            },
            [this, p](gfx::CommandList commands, gfx::RenderGraph&) {
              commands.bind_pipeline(gfx::BindPoint::Compute, prime_.pipeline);
              commands.push_constants(prime_.layout, gfx::ShaderStage::Compute, 0, sizeof p, &p);
              commands.dispatch(groups_x_, groups_y_, 1);
            });
      },
      error);
  if (made && config.carried != 0) {
    CarriedParams carried;
    carried.water_density = static_cast<f32>(config.water_density);
    carried.front_rise = static_cast<f32>(config.front_rise);
    for (u32 k = 0; k < config.carried; ++k) {
      const water_state::CarriedConfig& from = config.carried_config[k];
      CarriedQuantity& to = carried.quantity[k];
      to.per_joule = static_cast<f32>(from.per_joule);
      to.min_speed_m_per_s = static_cast<f32>(from.min_speed_m_per_s);
      to.decay_s = static_cast<f32>(from.decay_s);
      to.fronts = (from.fronts_only ? k_carried_fronts : 0u) |
                  (from.standing_fronts ? k_carried_standing : 0u);
    }
    if (!upload(ledger_, &carried, sizeof carried, error, k_carried_params_at)) {
      destroy();
      return false;
    }
  }
  if (!made || !by_cell_) return made;
  // A split side's kinds, written once behind the ghosts (zero, as the clear left them); the edges'
  // values at the buffer's head are set_edges' to write.
  Vector<u32> image;
  image.resize(static_cast<u32>(ghost_bytes / sizeof(u32)), 0u);
  u32* block = image.data() + ghost_floats / sizeof(u32);
  for (u32 e = 0; e < k_edge_count; ++e)
    block[e] = flux_cells[e];
  for (u32 k = 0; k < edge_cells; ++k)
    block[2 * k_edge_count + k] = static_cast<u32>(kinds[k]);
  // The runs' block (W316): no side valued until set_edges says so; each side's first run and run
  // count, each edge cell's run in its side's list, and each run's flux cells (its values are
  // set_edges'). Kept here as well, since set_edges writes it whole.
  u32* tail = block + 2 * k_edge_count + edge_cells;
  for (u32 e = 0, base = 0, first_run = 0; e < k_edge_count; ++e) {
    const u32 count = e < 2 ? config.ny : config.nx;
    const std::span<const water_state::EdgeRun> list = config_.edge_runs[e];
    const u32 length = static_cast<u32>(list.size());
    tail[k_edge_count + e] = first_run;
    tail[2 * k_edge_count + e] = length;
    u32 along = 0;  // the list fits (edge_kinds above), so this stays within the side
    for (u32 r = 0; r < length; ++r) {
      for (u32 k = 0; k < list[r].cells; ++k)
        tail[3 * k_edge_count + base + along + k] = r;
      along += list[r].cells;
      tail[3 * k_edge_count + edge_cells + 2 * (first_run + r) + 1] =
          list[r].kind == water_state::Edge::flux ? list[r].cells : 0u;
    }
    first_run += length;
    base += count;
  }
  run_block_.resize(static_cast<u32>(runs_words), 0u);
  for (u32 k = 0; k < static_cast<u32>(runs_words); ++k)
    run_block_[k] = tail[k];
  if (!upload(ghosts_, image.data(), ghost_bytes, error)) {
    destroy();  // no kinds: a step that reads them would read the clear's zeros as walls
    return false;
  }
  return true;
}

void DeviceStep::destroy() noexcept {
  if (device_ == nullptr) return;
  for (gfx::BufferResource* b :
       {&state_[0], &state_[1], &bed_, &manning_, &source_, &partials_, &ledger_, &staging_,
        &faces_x_buffer_, &faces_y_buffer_, &ghosts_, &wet_words_, &wet_args_}) {
    if (b->buffer.valid()) gfx::destroy_buffer(*device_, *b);
    *b = {};
  }
  if (mark_.pipeline.valid()) gfx::destroy_compute_pipeline(*device_, mark_);
  mark_ = {};
  wet_ = false;
  if (edges_pipeline_.pipeline.valid()) gfx::destroy_compute_pipeline(*device_, edges_pipeline_);
  edges_pipeline_ = {};
  if (faces_y_.pipeline.valid()) gfx::destroy_compute_pipeline(*device_, faces_y_);
  if (faces_x_.pipeline.valid()) gfx::destroy_compute_pipeline(*device_, faces_x_);
  if (update_.pipeline.valid()) gfx::destroy_compute_pipeline(*device_, update_);
  if (dt_.pipeline.valid()) gfx::destroy_compute_pipeline(*device_, dt_);
  if (prime_.pipeline.valid()) gfx::destroy_compute_pipeline(*device_, prime_);
  update_ = dt_ = prime_ = faces_x_ = faces_y_ = {};
  if (module_.valid()) gfx::destroy_shader_module(*device_, module_);
  module_ = {};
  device_ = nullptr;
}

StepParams DeviceStep::params(u32 from) const noexcept {
  StepParams p;
  p.state_in = state_[from].address;
  p.state_out = state_[from ^ 1u].address;
  p.bed = bed_.address;
  p.manning = manning_.address;
  p.source = source_.address;
  p.partials = partials_.address;
  p.ledger = ledger_.address;
  p.nx = config_.nx;
  p.ny = config_.ny;
  p.groups_x = groups_x_;
  p.group_count = groups_x_ * groups_y_;
  p.flags = flags_;
  p.cell_m = static_cast<f32>(config_.cell_m);
  p.gravity = static_cast<f32>(config_.gravity);
  p.cfl = static_cast<f32>(config_.cfl);
  p.dry_depth_m = static_cast<f32>(config_.dry_depth_m);
  p.max_dt = 0.0f;
  p.source_scale = 1.0f;
  p.faces_x = faces_x_buffer_.address;
  p.faces_y = faces_y_buffer_.address;
  p.edges = edges_;
  p.ghosts = ghosts_.address;
  if (wet_) {
    // The stored faces' two addresses are this form's, which refuses them (W403).
    p.faces_x = wet_words_.address;
    p.faces_y = wet_args_.address;
    if (from == 1u) p.flags |= k_flag_second_copy;
  }
  return p;
}

void DeviceStep::import_wet(gfx::RenderGraph& graph, StepBuffers& buffers) const {
  if (!wet_) return;
  constexpr gfx::PipelineStage stage = gfx::PipelineStage::ComputeShader;
  buffers.wet_words = graph.import_buffer("water.wet.words", wet_words_, stage,
                                          gfx::MemoryAccess::ShaderWrite);
  // Last read as arguments by an earlier recording's update, which this one's list must follow.
  buffers.wet_args = graph.import_buffer(
      "water.wet.args", wet_args_, stage | gfx::PipelineStage::DrawIndirect,
      gfx::MemoryAccess::ShaderWrite | gfx::MemoryAccess::IndirectCommandRead);
}

bool DeviceStep::upload_wet_inputs(std::string* error) {
  if (!wet_) return true;
  const u64 bytes = u64{group_count()} * sizeof(u32);
  return upload(wet_words_, wet_inputs_.data(), bytes, error, 2 * bytes);
}

bool DeviceStep::add_feet(std::span<const u32> cells, std::string* error) {
  if (!wet_) return true;
  if (!accepts_feet()) return fail(error, "water_live: a grid no fall lands in has no feet");
  for (const u32 cell : cells)
    if (cell >= cells_) return fail(error, "water_live: a foot outside the grid");
  if (!feet_named_)
    for (u32& input : wet_inputs_)
      input &= ~k_flag_feet;
  feet_named_ = true;
  for (const u32 cell : cells) {
    const u32 x = cell % config_.nx;
    const u32 y = cell / config_.nx;
    wet_inputs_[y / k_group_side * groups_x_ + x / k_group_side] |= k_flag_feet;
  }
  return upload_wet_inputs(error);
}

bool DeviceStep::read_wet_groups(std::span<u32> words, u32& ran, std::string* error) {
  if (!valid()) return fail(error, "water_live: no device");
  if (!wet_) return fail(error, "water_live: this step runs every workgroup");
  if (words.size() != usize{group_count()} * k_wet_words_a_group)
    return fail(error, "water_live: workgroups' words of the wrong count");
  const u64 bytes = u64{words.size()} * sizeof(u32);
  const auto copy_back = [&](const gfx::BufferResource& from_buffer, void* to, u64 size) {
    const bool ok = run_graph(
        *device_,
        [&](gfx::RenderGraph& graph) {
          const gfx::RgBuffer from =
              graph.import_buffer("water.wet", from_buffer, gfx::PipelineStage::ComputeShader,
                                  gfx::MemoryAccess::ShaderWrite);
          const gfx::RgBuffer staging = graph.import_buffer("water.staging", staging_);
          add_copy(graph, from, staging, size);
        },
        error);
    if (ok) std::memcpy(to, staging_.mapped, static_cast<usize>(size));
    return ok;
  };
  return copy_back(wet_words_, words.data(), bytes) && copy_back(wet_args_, &ran, sizeof ran);
}

bool DeviceStep::set_edges(const std::array<f64, water_state::k_edge_count>& discharge_m3_per_s,
                           const std::array<f64, water_state::k_edge_count>& level_m, f64 datum_m,
                           const EdgeRunValues& runs, std::string* error) {
  if (!valid()) return fail(error, "water_live: no device");
  // A side of one kind has one value, its discharge or its level, at the buffer's head. A side
  // split by cells (W305) may hold flux and stage cells together, as the reference's may: its
  // discharge stays at the head and its level goes behind the flux cells' counts.
  //
  // A value a run (W316): a side whose list holds one flux run takes that run's discharge as its
  // own (and one stage run its level), which is the reference's sharing over that run and the
  // bytes of the side given it; a side holding two or more is valued (bit 1 its discharges, bit 2
  // its levels), reads each cell's run's value from the runs' block, and takes the split side's
  // nibble. Everything is checked before anything is kept, so a refusal changes nothing.
  f32 values[k_edge_count] = {};
  f32 levels[k_edge_count] = {};
  u32 valued[k_edge_count] = {};
  u32 edges = edges_made_;
  for (u32 e = 0; e < k_edge_count; ++e) {
    const std::span<const water_state::EdgeRun> list = config_.edge_runs[e];
    const std::span<const f64> run_q = runs.discharge_m3_per_s[e];
    const std::span<const f64> run_level = runs.level_m[e];
    if ((!run_q.empty() && run_q.size() != list.size()) ||
        (!run_level.empty() && run_level.size() != list.size()))
      return fail(error, "water_live: an edge's values a run that do not fit its list");
    u32 flux_runs = 0;
    u32 stage_runs = 0;
    usize flux_run = 0;  // the last flux run, the side's one where it has one
    usize stage_run = 0;
    for (usize r = 0; r < list.size(); ++r) {
      if (list[r].kind == water_state::Edge::flux) {
        ++flux_runs;
        flux_run = r;
        if (!run_q.empty() && (!(run_q[r] >= 0.0) || !std::isfinite(run_q[r])))
          return fail(error, "water_live: a flux run's discharge is negative or unbounded");
      } else if (list[r].kind == water_state::Edge::stage) {
        ++stage_runs;
        stage_run = r;
        if (!run_level.empty() && !std::isfinite(run_level[r]))
          return fail(error, "water_live: a stage run's unbounded level");
      }
    }
    // A valued side's one value is not read, so it is not checked, as in the reference.
    if ((flux_sides_ >> e) & 1u) {
      f64 q = discharge_m3_per_s[e];
      if (!run_q.empty() && flux_runs == 1) q = run_q[flux_run];
      if (!run_q.empty() && flux_runs >= 2) {
        valued[e] |= 1u;
        q = 0.0;
      }
      if (!(q >= 0.0) || !std::isfinite(q))
        return fail(error, "water_live: a flux edge's discharge is negative or unbounded");
      values[e] = static_cast<f32>(q);
    }
    f64 level = level_m[e];
    if ((stage_sides_ >> e) & 1u) {
      if (!run_level.empty() && stage_runs == 1) level = run_level[stage_run];
      if (!run_level.empty() && stage_runs >= 2) {
        valued[e] |= 2u;
        level = datum_m;  // not read: zero on the card
      }
      if (!std::isfinite(level)) return fail(error, "water_live: a stage edge's unbounded level");
    }
    if (valued[e] != 0u) {
      // Two flux or two stage runs made the runs' block at create (by_cell_), and the edges' pass
      // keeps a run's conveyance in one of a workgroup's 256 slots.
      if (!by_cell_ || list.size() > 256u)
        return fail(error, "water_live: an edge of more runs than the edges' pass sums");
      edges = (edges & ~(15u << (4 * e))) | (k_edge_by_cell << (4 * e));
    }
    if ((stage_sides_ >> e) & 1u)
      (((edges >> (4 * e)) & 15u) == k_edge_by_cell ? levels : values)[e] =
          static_cast<f32>(level - datum_m);
  }
  // The runs' values, written into the block create made: a valued side's flux runs' discharges
  // and stage runs' levels (less the datum), zero elsewhere.
  if (by_cell_) {
    u32* tail = run_block_.data();
    const u32 edge_cells = 2 * (config_.nx + config_.ny);
    for (u32 e = 0; e < k_edge_count; ++e) {
      tail[e] = valued[e];
      const std::span<const water_state::EdgeRun> list = config_.edge_runs[e];
      const u32 first_run = tail[k_edge_count + e];
      for (u32 r = 0; r < static_cast<u32>(list.size()); ++r) {
        f32 value = 0.0f;
        if ((valued[e] & 1u) != 0u && list[r].kind == water_state::Edge::flux)
          value = static_cast<f32>(runs.discharge_m3_per_s[e][r]);
        if ((valued[e] & 2u) != 0u && list[r].kind == water_state::Edge::stage)
          value = static_cast<f32>(runs.level_m[e][r] - datum_m);
        u32 bits = 0;
        std::memcpy(&bits, &value, sizeof bits);
        tail[3 * k_edge_count + edge_cells + 2 * (first_run + r)] = bits;
      }
    }
  }
  edges_ = edges;
  if (!ghost_edges_) return true;  // no edge reads a value
  if (!upload(ghosts_, values, sizeof values, error)) return false;
  if (!by_cell_) return true;
  const u64 behind = (2 + 2 * u64{config_.nx + config_.ny}) * 16 + k_edge_count * sizeof(u32);
  if (!upload(ghosts_, levels, sizeof levels, error, behind)) return false;
  const u64 runs_at = behind + (k_edge_count + 2 * u64{config_.nx + config_.ny}) * sizeof(u32);
  return upload(ghosts_, run_block_.data(), u64{run_block_.size()} * sizeof(u32), error, runs_at);
}

bool DeviceStep::upload(const gfx::BufferResource& target, const void* data, u64 bytes,
                        std::string* error, u64 offset) {
  std::memcpy(staging_.mapped, data, static_cast<usize>(bytes));
  return run_graph(
      *device_,
      [&](gfx::RenderGraph& graph) {
        const gfx::RgBuffer from = graph.import_buffer("water.staging", staging_);
        const gfx::RgBuffer to =
            graph.import_buffer("water.input", target, gfx::PipelineStage::ComputeShader,
                                gfx::MemoryAccess::ShaderRead);
        add_copy(graph, from, to, bytes, offset);
      },
      error);
}

bool DeviceStep::write_state(std::span<const f64> depth, std::span<const f64> momentum_x,
                             std::span<const f64> momentum_y, std::string* error) {
  if (!valid()) return fail(error, "water_live: no device");
  if (depth.size() != cells_ || momentum_x.size() != cells_ || momentum_y.size() != cells_)
    return fail(error, "water_live: a state that does not fit the grid");
  auto* planes = static_cast<f32*>(staging_.mapped);
  for (u32 i = 0; i < cells_; ++i) {
    planes[i] = static_cast<f32>(depth[i]);
    planes[cells_ + i] = static_cast<f32>(momentum_x[i]);
    planes[2 * cells_ + i] = static_cast<f32>(momentum_y[i]);
    planes[3 * cells_ + i] = 0.0f;
  }
  // The carried quantities and the dissipation behind them, where the grid has any: none yet.
  for (u32 i = k_state_planes * cells_; i < state_planes() * cells_; ++i)
    planes[i] = 0.0f;
  source_phase_ = 0;
  WaterLedger empty;
  empty.remaining_s = infinity();
  const u64 bytes = u64{state_planes()} * cells_ * sizeof(f32);
  return run_graph(
      *device_,
      [&](gfx::RenderGraph& graph) {
        Imports im = import_all(graph, state_, bed_, manning_, source_, partials_, ledger_,
                                staging_, faces_x_buffer_, faces_y_buffer_, ghosts_);
        import_wet(graph, im);
        const bool wet = wet_;
        const u32 cur = current_;
        add_copy(graph, im.staging, im.state[cur], bytes);
        graph.add_pass(
            "water.ledger.clear", gfx::PassKind::Transfer,
            [&](gfx::PassBuilder& b) { b.write(im.ledger, gfx::Access::TransferWrite); },
            [im, empty](gfx::CommandList commands, gfx::RenderGraph& g) {
              commands.update_buffer(g.buffer(im.ledger).buffer, 0, sizeof empty, &empty);
            });
        const StepParams p = params(cur);
        graph.add_pass(
            "water.prime", gfx::PassKind::Compute,
            [&](gfx::PassBuilder& b) {
              b.read(im.state[cur], gfx::Access::ComputeRead);
              b.write(im.partials, gfx::Access::ComputeWrite);
              if (wet) b.write(im.wet_words, gfx::Access::ComputeReadWrite);
            },
            [this, p](gfx::CommandList commands, gfx::RenderGraph&) {
              commands.bind_pipeline(gfx::BindPoint::Compute, prime_.pipeline);
              commands.push_constants(prime_.layout, gfx::ShaderStage::Compute, 0, sizeof p, &p);
              commands.dispatch(groups_x_, groups_y_, 1);
            });
      },
      error);
}

bool DeviceStep::write_carried(u32 k, std::span<const f64> amount, std::string* error) {
  if (!valid()) return fail(error, "water_live: no device");
  if (k >= config_.carried) return fail(error, "water_live: no such carried quantity");
  if (amount.size() != cells_)
    return fail(error, "water_live: a carried quantity that does not fit the grid");
  Vector<f32> values;
  values.resize(cells_, 0.0f);
  for (u32 i = 0; i < cells_; ++i)
    values[i] = static_cast<f32>(amount[i]);
  const u64 plane = u64{cells_} * sizeof(f32);
  if (wet_) {
    // This writes a copy of the state with no shader to say where: every workgroup counts as wet in
    // it until a step has written it over (W403). Said first, so no failure leaves it unsaid.
    Vector<u32> all;
    all.resize(group_count(), k_wet_all);
    const u64 bytes = u64{group_count()} * sizeof(u32);
    if (!upload(wet_words_, all.data(), bytes, error, current_ * bytes)) return false;
  }
  return upload(state_[current_], values.data(), plane, error, (k_state_planes + k) * plane);
}

bool DeviceStep::read_carried(u32 k, std::span<f64> amount, std::string* error) {
  if (k >= config_.carried) return fail(error, "water_live: no such carried quantity");
  return read_plane(k_state_planes + k, amount, error);
}

bool DeviceStep::read_dissipation(std::span<f64> watts_per_m2, std::string* error) {
  if (config_.carried == 0)
    return fail(error, "water_live: a grid that carries nothing keeps no dissipation");
  return read_plane(k_state_planes + config_.carried, watts_per_m2, error);
}

bool DeviceStep::read_plane(u32 plane, std::span<f64> values, std::string* error) {
  if (values.size() != cells_) return fail(error, "water_live: a plane that does not fit the grid");
  Vector<f32> planes;
  planes.resize(state_planes() * cells_, 0.0f);
  if (!read_state_bits({planes.data(), planes.size()}, error)) return false;
  for (u32 i = 0; i < cells_; ++i)
    values[i] = static_cast<f64>(planes[plane * cells_ + i]);
  return true;
}

bool DeviceStep::read_state_bits(std::span<f32> planes, std::string* error) {
  if (!valid()) return fail(error, "water_live: no device");
  if (planes.size() != usize{state_planes()} * cells_)
    return fail(error, "water_live: planes of the wrong size");
  const u64 bytes = u64{state_planes()} * cells_ * sizeof(f32);
  const bool ok = run_graph(
      *device_,
      [&](gfx::RenderGraph& graph) {
        const Imports im = import_all(graph, state_, bed_, manning_, source_, partials_, ledger_,
                                      staging_, faces_x_buffer_, faces_y_buffer_, ghosts_);
        add_copy(graph, im.state[current_], im.staging, bytes);
      },
      error);
  if (!ok) return false;
  std::memcpy(planes.data(), staging_.mapped, static_cast<usize>(bytes));
  return true;
}

bool DeviceStep::read_state(std::span<f64> depth, std::span<f64> momentum_x,
                            std::span<f64> momentum_y, std::string* error) {
  if (depth.size() != cells_ || momentum_x.size() != cells_ || momentum_y.size() != cells_)
    return fail(error, "water_live: a state that does not fit the grid");
  Vector<f32> planes;
  planes.resize(state_planes() * cells_, 0.0f);
  if (!read_state_bits({planes.data(), planes.size()}, error)) return false;
  for (u32 i = 0; i < cells_; ++i) {
    depth[i] = static_cast<f64>(planes[i]);
    momentum_x[i] = static_cast<f64>(planes[cells_ + i]);
    momentum_y[i] = static_cast<f64>(planes[2 * cells_ + i]);
  }
  return true;
}

bool DeviceStep::read_ledger(Ledger& out, std::string* error) {
  if (!valid()) return fail(error, "water_live: no device");
  const bool ok = run_graph(
      *device_,
      [&](gfx::RenderGraph& graph) {
        const Imports im = import_all(graph, state_, bed_, manning_, source_, partials_, ledger_,
                                      staging_, faces_x_buffer_, faces_y_buffer_, ghosts_);
        const StepParams p = params(current_);  // max_dt 0: a flush
        graph.add_pass(
            "water.flush", gfx::PassKind::Compute,
            [&](gfx::PassBuilder& b) {
              b.write(im.partials, gfx::Access::ComputeReadWrite);
              b.write(im.ledger, gfx::Access::ComputeReadWrite);
            },
            [this, p](gfx::CommandList commands, gfx::RenderGraph&) {
              commands.bind_pipeline(gfx::BindPoint::Compute, dt_.pipeline);
              commands.push_constants(dt_.layout, gfx::ShaderStage::Compute, 0, sizeof p, &p);
              commands.dispatch(1, 1, 1);
            });
        add_copy(graph, im.ledger, im.staging, sizeof(WaterLedger));
      },
      error);
  if (!ok) return false;
  WaterLedger l;
  std::memcpy(&l, staging_.mapped, sizeof l);
  out.source_m3 = static_cast<f64>(l.source_hi) + static_cast<f64>(l.source_lo);
  out.open_edge_out_m3 = open_edges_m3(l, out.open_edge_m3);
  out.roundoff_m3 = static_cast<f64>(l.roundoff_hi) + static_cast<f64>(l.roundoff_lo);
  out.time_s = static_cast<f64>(l.time_hi) + static_cast<f64>(l.time_lo);
  out.remaining_s = static_cast<f64>(l.remaining_s);
  out.steps = l.steps;
  return true;
}

bool DeviceStep::read_partials_bits(std::span<WaterPartial> out, std::string* error) {
  if (!valid()) return fail(error, "water_live: no device");
  if (out.size() != group_count()) return fail(error, "water_live: records of the wrong count");
  const u64 bytes = u64{group_count()} * sizeof(WaterPartial);
  const bool ok = run_graph(
      *device_,
      [&](gfx::RenderGraph& graph) {
        const Imports im = import_all(graph, state_, bed_, manning_, source_, partials_, ledger_,
                                      staging_, faces_x_buffer_, faces_y_buffer_, ghosts_);
        add_copy(graph, im.partials, im.staging, bytes);
      },
      error);
  if (!ok) return false;
  std::memcpy(out.data(), staging_.mapped, static_cast<usize>(bytes));
  return true;
}

bool DeviceStep::read_ledger_bits(WaterLedger& out, std::string* error) {
  if (!valid()) return fail(error, "water_live: no device");
  const bool ok = run_graph(
      *device_,
      [&](gfx::RenderGraph& graph) {
        const Imports im = import_all(graph, state_, bed_, manning_, source_, partials_, ledger_,
                                      staging_, faces_x_buffer_, faces_y_buffer_, ghosts_);
        add_copy(graph, im.ledger, im.staging, sizeof(WaterLedger));
      },
      error);
  if (!ok) return false;
  std::memcpy(&out, staging_.mapped, sizeof out);
  return true;
}

bool DeviceStep::run_length_pass(f32 max_dt, std::string* error) {
  if (!valid()) return fail(error, "water_live: no device");
  return run_graph(
      *device_,
      [&](gfx::RenderGraph& graph) {
        const Imports im = import_all(graph, state_, bed_, manning_, source_, partials_, ledger_,
                                      staging_, faces_x_buffer_, faces_y_buffer_, ghosts_);
        StepParams p = params(current_);
        p.max_dt = max_dt;
        graph.add_pass(
            "water.dt", gfx::PassKind::Compute,
            [&](gfx::PassBuilder& b) {
              b.write(im.partials, gfx::Access::ComputeReadWrite);
              b.write(im.ledger, gfx::Access::ComputeReadWrite);
            },
            [this, p](gfx::CommandList commands, gfx::RenderGraph&) {
              commands.bind_pipeline(gfx::BindPoint::Compute, dt_.pipeline);
              commands.push_constants(dt_.layout, gfx::ShaderStage::Compute, 0, sizeof p, &p);
              commands.dispatch(1, 1, 1);
            });
      },
      error);
}

bool DeviceStep::set_bed(std::span<const f64> bed_m, f64 datum_m, std::string* error) {
  if (!valid()) return fail(error, "water_live: no device");
  if (bed_m.size() != cells_) return fail(error, "water_live: a bed that does not fit the grid");
  Vector<f32> local;
  local.resize(cells_, 0.0f);
  for (u32 i = 0; i < cells_; ++i)
    local[i] = static_cast<f32>(bed_m[i] - datum_m);
  return upload(bed_, local.data(), u64{cells_} * sizeof(f32), error);
}

bool DeviceStep::set_manning(std::span<const f64> manning, std::string* error) {
  if (!valid()) return fail(error, "water_live: no device");
  if (manning.empty()) {
    flags_ &= ~k_flag_manning;
    return true;
  }
  if (manning.size() != cells_) return fail(error, "water_live: a Manning's n that does not fit");
  Vector<f32> values;
  values.resize(cells_, 0.0f);
  for (u32 i = 0; i < cells_; ++i)
    values[i] = static_cast<f32>(manning[i]);
  if (!upload(manning_, values.data(), u64{cells_} * sizeof(f32), error)) return false;
  flags_ |= k_flag_manning;
  return true;
}

bool DeviceStep::set_source(std::span<const f64> source_m_per_s, u32 every, bool compensate,
                            std::string* error) {
  if (!valid()) return fail(error, "water_live: no device");
  source_every_ = every == 0 ? 1 : every;
  source_phase_ = 0;
  if (compensate)
    flags_ |= k_flag_compensate;
  else
    flags_ &= ~k_flag_compensate;
  if (source_m_per_s.empty()) {
    flags_ &= ~k_flag_source;
    return true;
  }
  if (source_m_per_s.size() != cells_) return fail(error, "water_live: a source that does not fit");
  Vector<f32> values;
  values.resize(cells_, 0.0f);
  for (u32 i = 0; i < cells_; ++i)
    values[i] = static_cast<f32>(source_m_per_s[i]);
  if (!upload(source_, values.data(), u64{cells_} * sizeof(f32), error)) return false;
  flags_ |= k_flag_source;
  if (wet_) {
    // A source that is zero or takes leaves a dry cell as it is; anything else is an input (W403).
    for (u32& input : wet_inputs_)
      input &= ~k_flag_source;
    for (u32 i = 0; i < cells_; ++i) {
      if (values[i] <= 0.0f) continue;
      const u32 x = i % config_.nx;
      const u32 y = i / config_.nx;
      wet_inputs_[y / k_group_side * groups_x_ + x / k_group_side] |= k_flag_source;
    }
  }
  return upload_wet_inputs(error);
}

struct DeviceStep::GraphImports {
  Imports im;
};

void DeviceStep::record(gfx::RenderGraph& graph, u32 count, f32 max_dt, gfx::GpuTimer* timer) {
  const GraphImports imports{import_buffers(graph)};
  for (u32 s = 0; s < count; ++s)
    add_step(graph, imports, max_dt, timer);
}

bool DeviceStep::accept_feet(std::string* error) {
  if (!valid()) return fail(error, "water_live: no device");
  if (accepts_feet()) return true;
  if ((flags_ & k_flag_source) != 0u)
    return fail(error, "water_live: accept_feet comes before set_source");
  gfx::BufferResource planes;
  if (!gfx::create_buffer(*device_, 4 * u64{cells_} * sizeof(f32),
                          gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress |
                              gfx::BufferUsage::TransferDst,
                          false, planes, error))
    return false;
  const bool cleared = run_graph(
      *device_,
      [&](gfx::RenderGraph& graph) {
        const gfx::RgBuffer to =
            graph.import_buffer("water.source", planes, gfx::PipelineStage::ComputeShader,
                                gfx::MemoryAccess::ShaderWrite);
        graph.add_pass(
            "water.feet.clear", gfx::PassKind::Transfer,
            [&](gfx::PassBuilder& b) { b.write(to, gfx::Access::TransferWrite); },
            [to](gfx::CommandList commands, gfx::RenderGraph& g) {
              commands.fill_buffer(g.buffer(to).buffer, 0, gfx::k_whole_size, 0);
            });
      },
      error);
  if (!cleared) {
    gfx::destroy_buffer(*device_, planes);
    return false;
  }
  // Every submission that read the one plane was waited for (set-up precedes any recording).
  gfx::destroy_buffer(*device_, source_);
  source_ = planes;
  flags_ |= k_flag_feet;
  // Water may land anywhere until add_feet says where (W403).
  for (u32& input : wet_inputs_)
    input |= k_flag_feet;
  return upload_wet_inputs(error);
}

StepBuffers DeviceStep::import_buffers(gfx::RenderGraph& graph) const {
  StepBuffers buffers = import_all(graph, state_, bed_, manning_, source_, partials_, ledger_,
                                   staging_, faces_x_buffer_, faces_y_buffer_, ghosts_);
  import_wet(graph, buffers);
  return buffers;
}

void DeviceStep::record_tick(gfx::RenderGraph& graph, const StepBuffers& buffers, f32 length_s,
                             u32 slots) {
  // record_ticks' boundary: the tick's length is the time the card has left.
  graph.add_pass(
      "water.tick", gfx::PassKind::Transfer,
      [&](gfx::PassBuilder& b) { b.write(buffers.ledger, gfx::Access::TransferWrite); },
      [ledger = buffers.ledger, length_s](gfx::CommandList commands, gfx::RenderGraph& g) {
        commands.update_buffer(g.buffer(ledger).buffer, offsetof(WaterLedger, remaining_s),
                               sizeof length_s, &length_s);
      });
  const GraphImports imports{buffers};
  for (u32 s = 0; s < slots; ++s)
    add_step(graph, imports, infinity(), nullptr);
}

void DeviceStep::record_flush(gfx::RenderGraph& graph, const StepBuffers& buffers) {
  const StepParams p = params(current_);  // max_dt 0: a flush
  graph.add_pass(
      "water.flush", gfx::PassKind::Compute,
      [&](gfx::PassBuilder& b) {
        b.write(buffers.partials, gfx::Access::ComputeReadWrite);
        b.write(buffers.ledger, gfx::Access::ComputeReadWrite);
      },
      [this, p](gfx::CommandList commands, gfx::RenderGraph&) {
        commands.bind_pipeline(gfx::BindPoint::Compute, dt_.pipeline);
        commands.push_constants(dt_.layout, gfx::ShaderStage::Compute, 0, sizeof p, &p);
        commands.dispatch(1, 1, 1);
      });
}

StepImports DeviceStep::import_for_reader(gfx::RenderGraph& graph) const {
  constexpr gfx::PipelineStage stage = gfx::PipelineStage::ComputeShader;
  constexpr gfx::MemoryAccess access = gfx::MemoryAccess::ShaderWrite;
  StepImports out;
  out.state[0] = graph.import_buffer("water.state.0", state_[0], stage, access);
  out.state[1] = graph.import_buffer("water.state.1", state_[1], stage, access);
  out.bed = graph.import_buffer("water.bed", bed_, stage, access);
  return out;
}

StepImports DeviceStep::record_ticks(gfx::RenderGraph& graph, std::span<const f32> lengths,
                                     u32 slots, const gfx::BufferResource& readback,
                                     u64 readback_offset, gfx::GpuTimer* timer, const char* zone) {
  const GraphImports imports{import_buffers(graph)};
  const Imports& im = imports.im;
  const gfx::RgBuffer rb = graph.import_buffer("water.readback", readback);
  u32 last = 0;
  u32 stepped = 0;
  for (u32 k = 0; k < lengths.size(); ++k) {
    if (lengths[k] > 0.0f) {
      last = k;
      ++stepped;
    }
  }
  u32 written = 0;
  for (u32 k = 0; k < lengths.size() && stepped != 0; ++k) {
    const f32 length = lengths[k];
    if (!(length > 0.0f)) continue;
    // The tick's boundary: its length is the time the card has left, so the length pass lands the
    // last sub-step on it (dt_main's min with remaining_s) and chooses none after.
    const bool open_zone = written == 0 && timer != nullptr;
    graph.add_pass(
        "water.tick", gfx::PassKind::Transfer,
        [&](gfx::PassBuilder& b) { b.write(im.ledger, gfx::Access::TransferWrite); },
        [ledger = im.ledger, length, open_zone, timer, zone](gfx::CommandList commands,
                                                             gfx::RenderGraph& g) {
          if (open_zone) timer->begin(commands, zone);
          commands.update_buffer(g.buffer(ledger).buffer, offsetof(WaterLedger, remaining_s),
                                 sizeof length, &length);
        });
    for (u32 s = 0; s < slots; ++s)
      add_step(graph, imports, infinity(), nullptr);
    const u64 at = readback_offset + u64{written} * sizeof(WaterLedger);
    const bool close_zone = k == last && timer != nullptr;
    graph.add_pass(
        "water.readback", gfx::PassKind::Transfer,
        [&](gfx::PassBuilder& b) {
          b.read(im.ledger, gfx::Access::TransferRead);
          b.write(rb, gfx::Access::TransferWrite);
        },
        [ledger = im.ledger, rb, at, close_zone, timer](gfx::CommandList commands,
                                                        gfx::RenderGraph& g) {
          commands.copy_buffer(g.buffer(ledger).buffer, g.buffer(rb).buffer,
                               gfx::BufferCopy{0, at, sizeof(WaterLedger)});
          if (close_zone) timer->end(commands);
        });
    ++written;
  }
  StepImports out;
  out.state[0] = im.state[0];
  out.state[1] = im.state[1];
  out.bed = im.bed;
  return out;
}

void DeviceStep::add_step(gfx::RenderGraph& graph, const GraphImports& imports, f32 max_dt,
                          gfx::GpuTimer* timer) {
  const Imports& im = imports.im;
  {
    const u32 from = current_;
    const u32 to = from ^ 1u;
    StepParams p = params(from);
    p.max_dt = max_dt;
    // The source's clock: on one step in `every`, `every` times the step's amount.
    if ((flags_ & k_flag_source) != 0u && source_every_ > 1) {
      source_phase_ += 1;
      if (source_phase_ == source_every_) {
        source_phase_ = 0;
        p.source_scale = static_cast<f32>(source_every_);
      } else {
        p.flags &= ~k_flag_source;
      }
    }
    const bool ghosts = ghost_edges_;
    if (ghosts) {
      // The baked edges' ghosts from the state the faces will read, before the step's length so
      // that their speeds join it (the reference's ghost_edges).
      graph.add_pass(
          "water.edges", gfx::PassKind::Compute,
          [&](gfx::PassBuilder& b) {
            b.read(im.state[from], gfx::Access::ComputeRead);
            b.read(im.bed, gfx::Access::ComputeRead);
            b.read(im.manning, gfx::Access::ComputeRead);
            b.write(im.ghosts, gfx::Access::ComputeReadWrite);
          },
          [this, p, timer](gfx::CommandList commands, gfx::RenderGraph&) {
            if (timer != nullptr) timer->begin(commands, "water.edges");
            commands.bind_pipeline(gfx::BindPoint::Compute, edges_pipeline_.pipeline);
            commands.push_constants(edges_pipeline_.layout, gfx::ShaderStage::Compute, 0, sizeof p,
                                    &p);
            commands.dispatch(1, 1, 1);
            if (timer != nullptr) timer->end(commands);
          });
    }
    graph.add_pass(
        "water.dt", gfx::PassKind::Compute,
        [&](gfx::PassBuilder& b) {
          if (ghosts) b.read(im.ghosts, gfx::Access::ComputeRead);
          b.write(im.partials, gfx::Access::ComputeReadWrite);
          b.write(im.ledger, gfx::Access::ComputeReadWrite);
        },
        [this, p, timer](gfx::CommandList commands, gfx::RenderGraph&) {
          if (timer != nullptr) timer->begin(commands, "water.dt");
          commands.bind_pipeline(gfx::BindPoint::Compute, dt_.pipeline);
          commands.push_constants(dt_.layout, gfx::ShaderStage::Compute, 0, sizeof p, &p);
          commands.dispatch(1, 1, 1);
          if (timer != nullptr) timer->end(commands);
        });
    const bool stored = (flags_ & k_flag_stored_faces) != 0u;
    if (stored) {
      const u32 gx = (config_.nx + 1 + k_group_side - 1) / k_group_side;
      const u32 gy = (config_.ny + 1 + k_group_side - 1) / k_group_side;
      graph.add_pass(
          "water.faces", gfx::PassKind::Compute,
          [&](gfx::PassBuilder& b) {
            b.read(im.state[from], gfx::Access::ComputeRead);
            b.read(im.bed, gfx::Access::ComputeRead);
            b.read(im.ledger, gfx::Access::ComputeRead);
            if (ghosts) b.read(im.ghosts, gfx::Access::ComputeRead);
            b.write(im.faces_x, gfx::Access::ComputeWrite);
            b.write(im.faces_y, gfx::Access::ComputeWrite);
          },
          [this, p, timer, gx, gy](gfx::CommandList commands, gfx::RenderGraph&) {
            if (timer != nullptr) timer->begin(commands, "water.faces");
            commands.bind_pipeline(gfx::BindPoint::Compute, faces_x_.pipeline);
            commands.push_constants(faces_x_.layout, gfx::ShaderStage::Compute, 0, sizeof p, &p);
            commands.dispatch(gx, groups_y_, 1);
            commands.bind_pipeline(gfx::BindPoint::Compute, faces_y_.pipeline);
            commands.push_constants(faces_y_.layout, gfx::ShaderStage::Compute, 0, sizeof p, &p);
            commands.dispatch(groups_x_, gy, 1);
            if (timer != nullptr) timer->end(commands);
          });
    }
    const bool wet = wet_;
    if (wet) add_mark_pass(graph, im, p, timer);
    graph.add_pass(
        "water.update", gfx::PassKind::Compute,
        [&](gfx::PassBuilder& b) {
          if (wet) b.read(im.wet_args, gfx::Access::IndirectRead);
          if (stored) {
            b.read(im.faces_x, gfx::Access::ComputeRead);
            b.read(im.faces_y, gfx::Access::ComputeRead);
          }
          b.read(im.state[from], gfx::Access::ComputeRead);
          b.read(im.bed, gfx::Access::ComputeRead);
          b.read(im.manning, gfx::Access::ComputeRead);
          b.read(im.source, gfx::Access::ComputeRead);
          b.read(im.ledger, gfx::Access::ComputeRead);
          // The edge faces read the ghosts when the faces are not stored; the ledger reads a split
          // side's kinds behind them in every form.
          if (ghosts && (!stored || by_cell_)) b.read(im.ghosts, gfx::Access::ComputeRead);
          b.write(im.state[to], gfx::Access::ComputeWrite);
          b.write(im.partials, gfx::Access::ComputeWrite);
          // The list is read, the occupancy written: one use that says both.
          if (wet) b.write(im.wet_words, gfx::Access::ComputeReadWrite);
        },
        [this, p, timer, wet](gfx::CommandList commands, gfx::RenderGraph&) {
          if (timer != nullptr) timer->begin(commands, "water.update");
          commands.bind_pipeline(gfx::BindPoint::Compute, update_.pipeline);
          commands.push_constants(update_.layout, gfx::ShaderStage::Compute, 0, sizeof p, &p);
          if (wet)
            commands.dispatch_indirect(wet_args_.buffer, 0);
          else
            commands.dispatch(groups_x_, groups_y_, 1);
          if (timer != nullptr) timer->end(commands);
        });
    current_ = to;
  }
}

void DeviceStep::add_mark_pass(gfx::RenderGraph& graph, const StepBuffers& buffers,
                               const StepParams& p, gfx::GpuTimer* timer) {
  graph.add_pass(
      "water.mark", gfx::PassKind::Compute,
      [&](gfx::PassBuilder& b) {
        if (ghost_edges_) b.read(buffers.ghosts, gfx::Access::ComputeRead);
        b.write(buffers.wet_words, gfx::Access::ComputeReadWrite);
        b.write(buffers.wet_args, gfx::Access::ComputeWrite);
      },
      [this, p, timer](gfx::CommandList commands, gfx::RenderGraph&) {
        if (timer != nullptr) timer->begin(commands, "water.mark");
        commands.bind_pipeline(gfx::BindPoint::Compute, mark_.pipeline);
        commands.push_constants(mark_.layout, gfx::ShaderStage::Compute, 0, sizeof p, &p);
        commands.dispatch(1, 1, 1);
        if (timer != nullptr) timer->end(commands);
      });
}

bool DeviceStep::run_steps(u32 count, f32 max_dt, std::string* error) {
  if (!valid()) return fail(error, "water_live: no device");
  return run_graph(*device_, [&](gfx::RenderGraph& graph) { record(graph, count, max_dt); }, error);
}

bool DeviceStep::set_remaining(f32 remaining_s, std::string* error) {
  return run_graph(
      *device_,
      [&](gfx::RenderGraph& graph) {
        const gfx::RgBuffer ledger =
            graph.import_buffer("water.ledger", ledger_, gfx::PipelineStage::ComputeShader,
                                gfx::MemoryAccess::ShaderWrite);
        graph.add_pass(
            "water.remaining", gfx::PassKind::Transfer,
            [&](gfx::PassBuilder& b) { b.write(ledger, gfx::Access::TransferWrite); },
            [ledger, remaining_s](gfx::CommandList commands, gfx::RenderGraph& g) {
              commands.update_buffer(g.buffer(ledger).buffer, offsetof(WaterLedger, remaining_s),
                                     sizeof remaining_s, &remaining_s);
            });
      },
      error);
}

u64 DeviceStep::advance(f64 duration_s, std::string* error) {
  if (!valid()) {
    fail(error, "water_live: no device");
    return 0;
  }
  if (!(duration_s > 0.0)) return 0;
  // A source on a coarser clock is counted in steps on the host: it would count the zero-length
  // steps that pad an advance's last batch, and `every` times one step's dt is the skipped steps'
  // sum only while dt is constant. It holds with run_steps at a fixed max_dt only.
  if ((flags_ & k_flag_source) != 0u && source_every_ > 1) {
    fail(error, "water_live: advance refuses a source on a coarser clock (set_source every > 1)");
    return 0;
  }
  // The steps a batch records; those after the time runs out choose a length of zero and leave the
  // state as it is (update_main copies it).
  constexpr u32 k_batch = 64;
  constexpr u32 k_most_batches = 1u << 16;
  Ledger start;
  if (!read_ledger(start, error)) return 0;
  if (!set_remaining(static_cast<f32>(duration_s), error)) return 0;
  bool done = false;
  for (u32 batch = 0; batch < k_most_batches && !done; ++batch) {
    const bool ok = run_graph(
        *device_, [&](gfx::RenderGraph& graph) { record(graph, k_batch, infinity()); }, error);
    if (!ok) return 0;
    Ledger now;
    if (!read_ledger(now, error)) return 0;
    done = !(now.remaining_s > 0.0);
  }
  Ledger end;
  if (!read_ledger(end, error) || !set_remaining(infinity(), error)) return 0;
  if (!done) {
    fail(error, "water_live: the advance did not finish");
    return 0;
  }
  return end.steps - start.steps;
}

u64 DeviceStep::state_hash(std::string* error) {
  Vector<f32> planes;
  planes.resize(state_planes() * cells_, 0.0f);
  if (!read_state_bits({planes.data(), planes.size()}, error)) return 0;
  return hash_floats({planes.data(), planes.size()});
}

}  // namespace engine::water_live

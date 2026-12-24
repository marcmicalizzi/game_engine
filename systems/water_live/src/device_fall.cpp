#include <domain/gfx/commands.h>
#include <domain/gfx/gpu_timer.h>
#include <domain/gfx/render_graph.h>
#include <systems/water_live/device_fall.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <shaders/water_fall.spv.h>
#include <shaders/water_fall_toe.spv.h>

// The host half of the ring on the card (docs/subsystems/water_live.md, "The ring on the card").

namespace engine::water_live {

namespace {

// The shader reads the upper grid's ledger as floats, at these words.
static_assert(offsetof(WaterLedger, open_hi) == 6 * sizeof(f32));
static_assert(offsetof(WaterLedger, open_lo) == 10 * sizeof(f32));
// And the toe's shader the record's last landing, and FootToe's values, as numbers.
static_assert(offsetof(FallRecord, landed_m3) == 16 * sizeof(f32));
static_assert(static_cast<u32>(water_state::FootToe::toe) == 1u &&
              static_cast<u32>(water_state::FootToe::pool) == 2u);

// WaterFallParams::flags (shaders/water_fall.slang).
constexpr u32 k_fall_given = 1u;
constexpr u32 k_fall_asleep = 2u;
constexpr u32 k_fall_merge = 4u;
constexpr u32 k_fall_fill = 8u;

constexpr const char* k_entries[] = {"fall_mark", "fall_release", "fall_push", "fall_drop",
                                     "fall_clear"};

bool fail(std::string* error, const char* message) {
  if (error != nullptr) *error = message;
  return false;
}

bool positive_finite(f64 x) noexcept { return x > 0.0 && std::isfinite(x); }

template <class Build>
bool run_graph(const gfx::Device& device, Build&& build, std::string* error) {
  gfx::RenderGraph graph(device);
  build(graph);
  if (!graph.compile(error)) return false;
  return gfx::submit_immediate(
      device, [&](gfx::CommandList commands) { graph.execute(commands); }, error);
}

gfx::RgBuffer import_ring(gfx::RenderGraph& graph, const gfx::BufferResource& ring) {
  return graph.import_buffer("water.fall.ring", ring, gfx::PipelineStage::ComputeShader,
                             gfx::MemoryAccess::ShaderWrite);
}

f64 pair(f32 hi, f32 lo) noexcept { return static_cast<f64>(hi) + static_cast<f64>(lo); }

// Whether the edge's one sum on the card is one lip's: the whole side of a kind that is no wall, or
// a list with one run that is none.
bool one_lip(const water_state::Config& config, u32 side) noexcept {
  const std::span<const water_state::EdgeRun> runs = config.edge_runs[side];
  if (runs.empty()) {
    const water_state::Edges& e = config.edges;
    const water_state::Edge kind =
        side == 0 ? e.west : (side == 1 ? e.east : (side == 2 ? e.south : e.north));
    return kind != water_state::Edge::closed;
  }
  u32 open = 0;
  for (const water_state::EdgeRun& run : runs)
    open += run.kind != water_state::Edge::closed && run.cells != 0 ? 1u : 0u;
  return open == 1;
}

}  // namespace

DeviceFall::~DeviceFall() { destroy(); }

void DeviceFall::destroy() noexcept {
  if (device_ == nullptr) return;
  for (gfx::BufferResource* b : {&ring_, &cells_, &staging_}) {
    if (b->buffer.valid()) gfx::destroy_buffer(*device_, *b);
    *b = {};
  }
  for (gfx::ComputePipeline& pipeline : pipelines_) {
    if (pipeline.pipeline.valid()) gfx::destroy_compute_pipeline(*device_, pipeline);
    pipeline = {};
  }
  if (toe_pipeline_.pipeline.valid()) gfx::destroy_compute_pipeline(*device_, toe_pipeline_);
  toe_pipeline_ = {};
  for (gfx::ShaderModuleHandle* m : {&module_, &toe_module_}) {
    if (m->valid()) gfx::destroy_shader_module(*device_, *m);
    *m = {};
  }
  device_ = nullptr;
}

bool DeviceFall::create(const gfx::Device& device, const DeviceFallDesc& desc, std::string* error) {
  destroy();
  if (desc.upper == nullptr || desc.lower == nullptr || desc.upper == desc.lower ||
      !desc.upper->valid() || !desc.lower->valid())
    return fail(error, "water_live: a fall on the card joins two grids");
  if (!desc.lower->accepts_feet())
    return fail(error, "water_live: the grid under a fall accepts no feet");
  if (desc.side >= k_edge_count || !one_lip(desc.upper->config(), desc.side))
    return fail(error, "water_live: a fall's side of the upper grid is not one lip");
  if (desc.cells.empty()) return fail(error, "water_live: a fall with no cells to land in");
  for (const u32 cell : desc.cells)
    if (cell >= desc.lower->cell_count())
      return fail(error, "water_live: a fall's foot lies outside the lower grid");
  const f64 length = desc.direction_x * desc.direction_x + desc.direction_y * desc.direction_y;
  if (!(std::fabs(length - 1.0) <= 1e-6))
    return fail(error, "water_live: a fall's direction is not a unit vector");
  if (!positive_finite(desc.width_m) || !positive_finite(desc.solved_m3s) ||
      !positive_finite(desc.gravity))
    return fail(error, "water_live: a fall needs a width, a solved discharge and a gravity");
  const bool toe = desc.toe != water_state::FootToe::jet;
  Vector<u32> back;
  if (toe) {
    if (!positive_finite(desc.wall_m))
      return fail(error, "water_live: a fall whose foot takes the toe's branch needs its wall");
    const water_state::Config& below = desc.lower->config();
    if (!water_state::foot_back_cells(desc.cells, below.nx, below.ny, desc.direction_x,
                                      desc.direction_y, back))
      return fail(error, "water_live: a fall's foot has no cells behind it");
  }
  windows_ = water_state::FallWindows(desc.delay_s, desc.entries);
  if (!windows_.valid()) return fail(error, "water_live: a fall with no delay or no ring");

  device_ = &device;
  id_ = desc.id;
  upper_ = desc.upper;
  lower_ = desc.lower;
  side_ = desc.side;
  foot_cells_ = static_cast<u32>(desc.cells.size());
  width_m_ = desc.width_m;
  solved_m3s_ = desc.solved_m3s;
  direction_x_ = desc.direction_x;
  direction_y_ = desc.direction_y;
  gravity_ = desc.gravity;
  toe_ = desc.toe;
  wall_m_ = desc.wall_m;
  running_ = false;
  resting_s_ = 0.0;

  module_ = gfx::create_shader_module(device, shaders::k_water_fall_spirv,
                                      shaders::k_water_fall_spirv_size, error);
  bool made = module_.valid();
  for (u32 e = 0; e < static_cast<u32>(Entry::count) && made; ++e)
    made = gfx::create_compute_pipeline(device, module_, k_entries[e], {}, sizeof(FallParams),
                                        gfx::Specialization{}, pipelines_[e], error);
  if (made && toe) {
    toe_module_ = gfx::create_shader_module(device, shaders::k_water_fall_toe_spirv,
                                            shaders::k_water_fall_toe_spirv_size, error);
    made = toe_module_.valid() &&
           gfx::create_compute_pipeline(device, toe_module_, "fall_toe", {}, sizeof(FallToeParams),
                                        gfx::Specialization{}, toe_pipeline_, error);
  }
  const u64 ring_bytes = sizeof(FallRecord) + u64{windows_.capacity()} * 2 * sizeof(f32);
  made =
      made &&
      gfx::create_buffer(device, ring_bytes,
                         gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress |
                             gfx::BufferUsage::TransferSrc | gfx::BufferUsage::TransferDst,
                         false, ring_, error) &&
      gfx::create_buffer(device, (u64{foot_cells_} + back.size()) * sizeof(u32),
                         gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress, true,
                         cells_, error) &&
      gfx::create_buffer(device, ring_bytes, gfx::BufferUsage::TransferDst, true, staging_, error);
  if (made) {
    std::memcpy(cells_.mapped, desc.cells.data(), desc.cells.size_bytes());
    if (toe)
      std::memcpy(static_cast<char*>(cells_.mapped) + desc.cells.size_bytes(), back.data(),
                  usize{back.size()} * sizeof(u32));
    made = run_graph(
        device,
        [&](gfx::RenderGraph& graph) {
          const gfx::RgBuffer ring = import_ring(graph, ring_);
          graph.add_pass(
              "water.fall.empty", gfx::PassKind::Transfer,
              [&](gfx::PassBuilder& b) { b.write(ring, gfx::Access::TransferWrite); },
              [ring](gfx::CommandList commands, gfx::RenderGraph& g) {
                commands.fill_buffer(g.buffer(ring).buffer, 0, gfx::k_whole_size, 0);
              });
        },
        error);
  }
  // Every cell this fall ever writes in the lower grid's planes is one of the foot's: a grid that
  // steps its wet workgroups alone is told which (W403).
  if (made) made = lower_->add_feet(desc.cells, error);
  if (!made) destroy();
  return made;
}

FallParams DeviceFall::params() const noexcept {
  FallParams p;
  p.ring = ring_.address;
  p.ledger = upper_->ledger_buffer().address;
  p.source = lower_->source_buffer().address;
  p.cells = cells_.address;
  p.side = side_;
  p.foot_cells = foot_cells_;
  p.pool_cells = lower_->cell_count();
  p.capacity = windows_.capacity();
  p.gravity = static_cast<f32>(gravity_);
  p.direction_x = static_cast<f32>(direction_x_);
  p.direction_y = static_cast<f32>(direction_y_);
  return p;
}

// One pass of one thread: the ring always, and the upper ledger or the lower planes where given.
void DeviceFall::add_pass(gfx::RenderGraph& graph, const char* name, Entry entry,
                          const FallParams& p, gfx::RgBuffer ring, const gfx::RgBuffer* ledger,
                          const gfx::RgBuffer* source) {
  const gfx::ComputePipeline& pipeline = pipelines_[static_cast<u32>(entry)];
  graph.add_pass(
      name, gfx::PassKind::Compute,
      [&](gfx::PassBuilder& b) {
        if (ledger != nullptr) b.read(*ledger, gfx::Access::ComputeRead);
        b.write(ring, gfx::Access::ComputeReadWrite);
        if (source != nullptr) b.write(*source, gfx::Access::ComputeReadWrite);
      },
      [&pipeline, p](gfx::CommandList commands, gfx::RenderGraph&) {
        commands.bind_pipeline(gfx::BindPoint::Compute, pipeline.pipeline);
        commands.push_constants(pipeline.layout, gfx::ShaderStage::Compute, 0, sizeof p, &p);
        commands.dispatch(1, 1, 1);
      });
}

// The toe's branch of what the release has just landed (W377), from the lower grid's depths as the
// tick finds them: the copy that holds the state as recorded so far.
void DeviceFall::add_toe_pass(gfx::RenderGraph& graph, f64 tick_s, gfx::RgBuffer ring,
                              const StepBuffers& lower) {
  const u32 copy = lower_->current_copy();
  const f64 cell = lower_->config().cell_m;
  FallToeParams p;
  p.ring = ring_.address;
  p.source = lower_->source_buffer().address;
  p.cells = cells_.address;
  p.state = lower_->state_buffer(copy).address;
  p.bed = lower_->bed_buffer().address;
  p.foot_cells = foot_cells_;
  p.pool_cells = lower_->cell_count();
  p.toe = static_cast<u32>(toe_);
  p.gravity = static_cast<f32>(gravity_);
  p.wall_m = static_cast<f32>(wall_m_);
  p.per_drop = static_cast<f32>(1.0 / (gravity_ * wall_m_ * wall_m_ * wall_m_));
  p.per_lip = static_cast<f32>(1.0 / (tick_s * width_m_));
  p.per_cell = static_cast<f32>(width_m_ / (static_cast<f64>(foot_cells_) * cell * cell));
  p.direction_x = static_cast<f32>(direction_x_);
  p.direction_y = static_cast<f32>(direction_y_);
  graph.add_pass(
      "water.fall.toe", gfx::PassKind::Compute,
      [&](gfx::PassBuilder& b) {
        b.read(ring, gfx::Access::ComputeRead);
        b.read(lower.state[copy], gfx::Access::ComputeRead);
        b.read(lower.bed, gfx::Access::ComputeRead);
        b.write(lower.source, gfx::Access::ComputeReadWrite);
      },
      [this, p](gfx::CommandList commands, gfx::RenderGraph&) {
        commands.bind_pipeline(gfx::BindPoint::Compute, toe_pipeline_.pipeline);
        commands.push_constants(toe_pipeline_.layout, gfx::ShaderStage::Compute, 0, sizeof p, &p);
        commands.dispatch(1, 1, 1);
      });
}

bool DeviceFall::read(FallReading& out, std::string* error) {
  if (!valid()) return fail(error, "water_live: no device");
  const u64 bytes = sizeof(FallRecord) + u64{windows_.capacity()} * 2 * sizeof(f32);
  const bool ok = run_graph(
      *device_,
      [&](gfx::RenderGraph& graph) {
        const gfx::RgBuffer ring = import_ring(graph, ring_);
        const gfx::RgBuffer to = graph.import_buffer("water.fall.staging", staging_);
        graph.add_pass(
            "water.fall.read", gfx::PassKind::Transfer,
            [&](gfx::PassBuilder& b) {
              b.read(ring, gfx::Access::TransferRead);
              b.write(to, gfx::Access::TransferWrite);
            },
            [ring, to, bytes](gfx::CommandList commands, gfx::RenderGraph& g) {
              commands.copy_buffer(g.buffer(ring).buffer, g.buffer(to).buffer,
                                   gfx::BufferCopy{0, 0, bytes});
            });
      },
      error);
  if (!ok) return false;
  FallRecord r;
  std::memcpy(&r, staging_.mapped, sizeof r);
  out = {};
  out.in_m3 = pair(r.in_hi, r.in_lo);
  out.out_m3 = pair(r.out_hi, r.out_lo);
  out.filled_m3 = pair(r.filled_hi, r.filled_lo);
  out.dropped_m3 = pair(r.dropped_hi, r.dropped_lo);
  out.backflow_m3 = pair(r.backflow_hi, r.backflow_lo);
  out.landed_asleep_m3 = pair(r.asleep_hi, r.asleep_lo);
  out.roundoff_m3 = pair(r.roundoff_hi, r.roundoff_lo);
  out.landed_m3 = static_cast<f64>(r.landed_m3);
  out.landed_momentum_m4_per_s = static_cast<f64>(r.landed_m4_per_s);
  out.lip_m3 = static_cast<f64>(r.lip_m3);
  out.pushes = r.pushes;
  const char* entries = static_cast<const char*>(staging_.mapped) + sizeof(FallRecord);
  for (u32 k = 0; k < windows_.capacity(); ++k) {
    f32 entry[2] = {};
    std::memcpy(entry, entries + usize{k} * sizeof entry, sizeof entry);
    out.store_m3 += static_cast<f64>(entry[0]);
    out.store_momentum_m4_per_s += static_cast<f64>(entry[1]);
  }
  return true;
}

bool DeviceFall::save(std::string* error) {
  if (!valid()) return fail(error, "water_live: no device");
  if (!running_) return true;
  const FallParams p = params();
  if (!run_graph(
          *device_,
          [&](gfx::RenderGraph& graph) {
            add_pass(graph, "water.fall.drop", Entry::drop, p, import_ring(graph, ring_), nullptr,
                     nullptr);
          },
          error))
    return false;
  windows_.clear();
  running_ = false;
  resting_s_ = 0.0;
  return true;
}

bool FallRecorder::record(gfx::RenderGraph& graph, std::span<const FallPlace> places,
                          std::span<DeviceFall* const> falls, std::span<const f32> lengths,
                          u32 slots, water_state::SleepingEnd policy, gfx::GpuTimer* timer,
                          const char* zone) {
  using Entry = DeviceFall::Entry;
  joined_.clear();
  lips_.clear();
  lips_.resize(static_cast<u32>(places.size()), u8{0});
  for (DeviceFall* fall : falls) {
    Joined j;
    j.fall = fall;
    bool upper = false;
    bool lower = false;
    for (u32 p = 0; p < static_cast<u32>(places.size()); ++p) {
      if (places[p].step == fall->upper()) {
        j.upper = p;
        upper = true;
      }
      if (places[p].step == fall->lower()) {
        j.lower = p;
        lower = true;
      }
    }
    if (!upper || !lower) return false;
    for (const Joined& other : joined_)
      if (other.fall->id() == fall->id()) return false;
    if (places[j.upper].awake) lips_[j.upper] = 1;
    joined_.push_back(j);
  }
  std::sort(joined_.begin(), joined_.end(),
            [](const Joined& a, const Joined& b) { return a.fall->id() < b.fall->id(); });
  bool ticks = false;
  for (const f32 length : lengths)
    ticks = ticks || length > 0.0f;
  bool work = false;
  for (const FallPlace& place : places)
    work = work || place.awake;
  for (const Joined& j : joined_)
    work = work || j.fall->running_;
  if (!ticks || !work) return true;

  buffers_.clear();
  gfx::RgBuffer first{};  // a buffer of the recording, for the zone's two marks to order on
  bool have_first = false;
  for (const FallPlace& place : places) {
    buffers_.push_back(place.awake ? place.step->import_buffers(graph) : StepBuffers{});
    if (place.awake && !have_first) {
      first = buffers_.back().ledger;
      have_first = true;
    }
  }
  for (Joined& j : joined_) {
    j.ring = import_ring(graph, j.fall->ring_);
    if (!have_first) first = j.ring;
    have_first = true;
  }
  if (timer != nullptr)
    graph.add_pass(
        "water.falls.begin", gfx::PassKind::Compute,
        [&](gfx::PassBuilder& b) { b.write(first, gfx::Access::ComputeReadWrite); },
        [timer, zone](gfx::CommandList commands, gfx::RenderGraph&) {
          timer->begin(commands, zone);
        });

  // The upper grids' ledgers as they stand, their last step's sums folded in, so that a tick's lip
  // is what crossed it in that tick whatever stepped the grid before this recording.
  for (u32 p = 0; p < static_cast<u32>(places.size()); ++p)
    if (lips_[p] != 0) places[p].step->record_flush(graph, buffers_[p]);
  for (Joined& j : joined_)
    if (places[j.upper].awake)
      j.fall->add_pass(graph, "water.fall.mark", Entry::mark, j.fall->params(), j.ring,
                       &buffers_[j.upper].ledger, nullptr);

  for (const f32 length : lengths) {
    if (!(length > 0.0f)) continue;
    const f64 tick_s = static_cast<f64>(length);
    for (Joined& j : joined_) {
      DeviceFall& fall = *j.fall;
      const bool lip = places[j.upper].awake;
      const bool foot = places[j.lower].awake;
      if (!fall.running_) {
        if (!lip && !foot) continue;  // both ends are the baked answer, and the link rests
        // What left the lip over the delay before the wake.
        water_state::FallSlot slot;
        if (fall.windows_.fill(slot)) {
          const f64 delay = fall.windows_.delay_s();
          FallParams p = fall.params();
          p.slot = slot.slot;
          p.given_m3 = static_cast<f32>(fall.solved_m3s_ * delay);
          p.per_lip = static_cast<f32>(1.0 / (delay * fall.width_m_));
          p.flags = k_fall_given | k_fall_fill;
          fall.add_pass(graph, "water.fall.fill", Entry::push, p, j.ring, nullptr, nullptr);
        }
        fall.running_ = true;
        fall.resting_s_ = 0.0;
      }
      const water_state::FallPlan plan = fall.windows_.land(tick_s);
      FallParams p = fall.params();
      p.first = plan.first;
      p.whole = plan.whole;
      p.split = plan.split;
      p.share[0] = static_cast<f32>(plan.share[0]);
      p.share[1] = static_cast<f32>(plan.share[1]);
      const f64 cell = fall.lower_->config().cell_m;
      p.per_cell =
          static_cast<f32>(1.0 / (static_cast<f64>(fall.foot_cells_) * cell * cell * tick_s));
      p.flags = foot ? 0u : k_fall_asleep;
      fall.add_pass(graph, "water.fall.release", Entry::release, p, j.ring, nullptr,
                    foot ? &buffers_[j.lower].source : nullptr);
      if (foot && fall.toe_ != water_state::FootToe::jet)
        fall.add_toe_pass(graph, tick_s, j.ring, buffers_[j.lower]);
      if (lip || foot) {
        fall.resting_s_ = 0.0;
        continue;
      }
      fall.resting_s_ += tick_s;
      if (fall.resting_s_ < fall.windows_.delay_s()) continue;
      // Everything live has landed: what is in the air is the baked answer's again.
      fall.add_pass(graph, "water.fall.drop", Entry::drop, fall.params(), j.ring, nullptr, nullptr);
      fall.windows_.clear();
      fall.running_ = false;
    }
    for (u32 p = 0; p < static_cast<u32>(places.size()); ++p) {
      if (!places[p].awake) continue;
      places[p].step->record_tick(graph, buffers_[p], length, slots);
      if (lips_[p] != 0) places[p].step->record_flush(graph, buffers_[p]);
    }
    for (Joined& j : joined_) {
      DeviceFall& fall = *j.fall;
      if (!fall.running_) continue;
      const bool lip = places[j.upper].awake;
      const bool foot = places[j.lower].awake;
      const bool given = !lip || (policy == water_state::SleepingEnd::both_awake && !foot);
      water_state::FallSlot slot;
      if (fall.windows_.push(tick_s, slot)) {
        FallParams p = fall.params();
        p.slot = slot.slot;
        p.given_m3 = static_cast<f32>(fall.solved_m3s_ * tick_s);
        p.per_lip = static_cast<f32>(1.0 / (tick_s * fall.width_m_));
        p.flags = (given ? k_fall_given : 0u) | (slot.merge ? k_fall_merge : 0u);
        fall.add_pass(graph, "water.fall.push", Entry::push, p, j.ring,
                      given ? nullptr : &buffers_[j.upper].ledger, nullptr);
      }
      // The foot's rates are this tick's alone: the planes are zero between ticks, so a step the
      // lower grid takes outside a recording lands nothing twice.
      if (foot)
        fall.add_pass(graph, "water.fall.clear", Entry::clear, fall.params(), j.ring, nullptr,
                      &buffers_[j.lower].source);
    }
  }
  if (timer != nullptr)
    graph.add_pass(
        "water.falls.end", gfx::PassKind::Compute,
        [&](gfx::PassBuilder& b) { b.write(first, gfx::Access::ComputeReadWrite); },
        [timer](gfx::CommandList commands, gfx::RenderGraph&) { timer->end(commands); });
  return true;
}

}  // namespace engine::water_live

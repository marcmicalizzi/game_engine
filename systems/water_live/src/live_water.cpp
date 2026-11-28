#include <systems/water_live/live_water.h>

#include <domain/gfx/gpu_timer.h>
#include <domain/gfx/render_graph.h>
#include <domain/sim/scheduler.h>
#include <schemas/scene.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

// A scene's live domain (docs/subsystems/water_live.md, "A scene's domain" and "Where a step runs
// in a frame"; ADR-0081). The host's half: the list of owed ticks, the arming, the read-backs.

namespace engine::water_live {

namespace {

constexpr u32 k_most_cells_a_side = 4096;

bool fail(std::string* error, const std::string& message) {
  if (error != nullptr) *error = message;
  return false;
}

// Whether a cell centre at (x, z), metres from the domain's corner, is inside [min, max).
bool inside(f64 x, f64 z, Vec2 min, Vec2 max) {
  return x >= static_cast<f64>(min.x) && x < static_cast<f64>(max.x) &&
         z >= static_cast<f64>(min.y) && z < static_cast<f64>(max.y);
}

// The ticks' system: each tick of the world appends itself to the domain's owed list. Derived: it
// reads no hashed state and nothing hashed reads what it writes (ADR-0081 decision 9).
void ticks_tick(sim::SystemContext& context, sim::Batch) {
  static_cast<LiveWater*>(context.context)->owe_tick(context.tick.value);
}

}  // namespace

bool domain_from_block(const scene::LiveWater& block, DomainDesc& out, std::string* error) {
  out = DomainDesc{};
  out.name = block.name;
  out.live = block.tier == scene::LiveWaterTier::Live;
  const f64 cell = static_cast<f64>(block.cell_m);
  if (!(cell > 0.0)) return fail(error, "live_water.cell_m must be above 0");
  const f64 sx = static_cast<f64>(block.size.x) / cell;
  const f64 sz = static_cast<f64>(block.size.y) / cell;
  const f64 nx = std::round(sx);
  const f64 nz = std::round(sz);
  if (!(nx >= 1.0) || !(nz >= 1.0) || std::fabs(sx - nx) > 1e-6 * nx ||
      std::fabs(sz - nz) > 1e-6 * nz)
    return fail(error, "live_water.size must be a whole number of cells each way, at least one");
  if (nx > k_most_cells_a_side || nz > k_most_cells_a_side)
    return fail(error, "live_water is past 4096 cells a side");
  out.grid.nx = static_cast<u32>(nx);
  out.grid.ny = static_cast<u32>(nz);
  out.grid.cell_m = block.cell_m;
  out.grid.origin = block.origin;
  out.manning = static_cast<f64>(block.manning);
  if (!(out.manning >= 0.0)) return fail(error, "live_water.manning must be 0 or above");
  const u32 cells = out.grid.nx * out.grid.ny;
  out.bed_m.resize(cells, 0.0);
  out.depth_m.resize(cells, 0.0);
  for (u32 y = 0; y < out.grid.ny; ++y) {
    for (u32 x = 0; x < out.grid.nx; ++x) {
      const f64 cx = (x + 0.5) * cell;
      const f64 cz = (y + 0.5) * cell;
      f64 bed = 0.0;
      for (const scene::LiveWaterBox& box : block.boxes) {
        if (inside(cx, cz, box.min, box.max)) bed = std::max(bed, static_cast<f64>(box.height_m));
      }
      for (const scene::LiveWaterRamp& ramp : block.ramps) {
        if (!inside(cx, cz, ramp.min, ramp.max)) continue;
        const f64 lo = static_cast<f64>(ramp.along_z ? ramp.min.y : ramp.min.x);
        const f64 hi = static_cast<f64>(ramp.along_z ? ramp.max.y : ramp.max.x);
        const f64 at = ramp.along_z ? cz : cx;
        const f64 t = hi > lo ? (at - lo) / (hi - lo) : 0.0;
        const f64 h = static_cast<f64>(ramp.from_m) +
                      (static_cast<f64>(ramp.to_m) - static_cast<f64>(ramp.from_m)) * t;
        bed = std::max(bed, h);
      }
      f64 level = -std::numeric_limits<f64>::infinity();
      for (const scene::LiveWaterRegion& region : block.water) {
        if (inside(cx, cz, region.min, region.max))
          level = std::max(level, static_cast<f64>(region.level_m));
      }
      const u32 i = y * out.grid.nx + x;
      out.bed_m[i] = bed;
      out.depth_m[i] = level > bed ? level - bed : 0.0;
    }
  }
  return true;
}

// ---- the owed ticks
// ------------------------------------------------------------------------------

void OwedTicks::owe(const OwedTick& tick) noexcept {
  if (!frozen_ && count_ >= k_freeze_lag_ticks) {
    frozen_ = true;
    ++freezes_;
  }
  if (frozen_ || count_ >= k_owed_capacity) {
    if (dropped_ == 0) first_dropped_ = tick.tick;
    ++dropped_;
    return;
  }
  ring_[(head_ + count_) % k_owed_capacity] = tick;
  ++count_;
}

u32 OwedTicks::take(u32 most, OwedTick* out) noexcept {
  u32 n = 0;
  while (n < most && count_ != 0) {
    out[n++] = ring_[head_];
    head_ = (head_ + 1) % k_owed_capacity;
    --count_;
  }
  if (count_ == 0) frozen_ = false;
  return n;
}

void OwedTicks::clear() noexcept { *this = OwedTicks{}; }

// ---- the domain
// ------------------------------------------------------------------------------------

LiveWater::~LiveWater() { destroy(); }

u32 LiveWater::ticks_per_frame() const noexcept {
  const u32 per = options_.slots_per_tick == 0 ? 1 : options_.slots_per_tick;
  const u32 n = options_.max_slots / per;
  return n == 0 ? 1 : (n > k_owed_capacity ? k_owed_capacity : n);
}

bool LiveWater::create(const gfx::Device& device, const DomainDesc& domain,
                       const LiveOptions& options, std::string* error) {
  destroy();
  options_ = options;
  if (options_.slots_per_tick == 0) options_.slots_per_tick = 1;
  grid_ = domain.grid;
  name_ = domain.name;
  water_state::Config config;
  config.nx = domain.grid.nx;
  config.ny = domain.grid.ny;
  config.cell_m = static_cast<f64>(domain.grid.cell_m);
  config.edges = water_state::Edges{};  // walls
  const u32 cells = config.nx * config.ny;
  if (domain.bed_m.size() != cells || domain.depth_m.size() != cells)
    return fail(error, "water_live: a domain whose bed or water does not fit its grid");
  if (!step_.create(device, config, options_.step, error)) return false;
  device_ = &device;
  Vector<f64> zero;
  zero.resize(cells, 0.0);
  Vector<f64> manning;
  if (domain.manning > 0.0) manning.resize(cells, domain.manning);
  if (!step_.set_bed({domain.bed_m.data(), cells}, 0.0, error) ||
      !step_.set_manning({manning.data(), manning.size()}, error) ||
      !step_.write_state({domain.depth_m.data(), cells}, {zero.data(), cells}, {zero.data(), cells},
                         error)) {
    destroy();
    return false;
  }
  const u64 block = u64{ticks_per_frame()} * sizeof(WaterLedger);
  if (!gfx::create_buffer(device, block * k_max_frame_slots, gfx::BufferUsage::TransferDst, true,
                          readback_, error)) {
    destroy();
    return false;
  }
  const f64 area = static_cast<f64>(grid_.cell_m) * static_cast<f64>(grid_.cell_m);
  initial_volume_m3_ = 0.0;
  for (u32 i = 0; i < cells; ++i)
    initial_volume_m3_ += static_cast<f64>(static_cast<f32>(domain.depth_m[i])) * area;
  committed_copy_ = step_.current_copy();
  start_depth_.resize(cells, 0.0);
  for (u32 i = 0; i < cells; ++i)
    start_depth_[i] = domain.depth_m[i];
  zeros_ = std::move(zero);
  return true;
}

bool LiveWater::restart(std::string* error) {
  if (!stepping()) return fail(error, "water_live: no domain");
  const u32 cells = step_.cell_count();
  step_.set_current_copy(committed_copy_);
  if (!step_.write_state({start_depth_.data(), cells}, {zeros_.data(), cells},
                         {zeros_.data(), cells}, error))
    return false;
  owed_.empty();
  armed_count_ = 0;
  recorded_slot_ = -1;
  last_steps_ = 0;
  // A read-back from before the restart describes the state that went (ADR-0081 decision 7).
  for (SlotRead& r : reads_) {
    if (r.pending) stats_.ticks_unread += r.count;
    r = SlotRead{};
  }
  committed_copy_ = step_.current_copy();
  ++stats_.restarts;
  return true;
}

void LiveWater::destroy() noexcept {
  if (readback_.buffer.valid() && device_ != nullptr) gfx::destroy_buffer(*device_, readback_);
  readback_ = {};
  step_.destroy();
  owed_.clear();
  armed_count_ = 0;
  committed_tick_ = 0;
  committed_copy_ = 0;
  recorded_slot_ = -1;
  recorded_tick_ = 0;
  sequence_ = 0;
  last_steps_ = 0;
  for (SlotRead& r : reads_)
    r = SlotRead{};
  imported_graph_ = nullptr;
  imports_valid_ = false;
  stats_ = LiveStats{};
  start_depth_.clear();
  zeros_.clear();
  device_ = nullptr;
}

u16 LiveWater::install(sim::SimScheduler& scheduler) {
  sim::SystemDesc desc;
  desc.name = "water_live.ticks";
  desc.phase = sim::TickPhase::PostPhysics;
  desc.determinism = sim::Determinism::Derived;
  desc.writes_resources = sim::resource_mask("water_live.owed_ticks");
  desc.context = this;
  desc.tick = &ticks_tick;
  return scheduler.add_system(desc);
}

void LiveWater::owe_tick(u64 tick) noexcept {
  ++stats_.ticks_owed;
  OwedTick owed;
  owed.tick = tick;
  const f64 rate = world_rate_;
  if (rate > 0.0 && rate <= k_fastest_world_rate)
    owed.length_s = static_cast<f32>(rate / static_cast<f64>(k_tick_hz));
  owed_.owe(owed);
}

void LiveWater::prepare() noexcept {
  if (!stepping()) return;
  stats_.most_lag = std::max(stats_.most_lag, owed_.size());
  // A recording that never reached the queue keeps its ticks: they are recorded again.
  if (armed_count_ != 0) return;
  armed_count_ = owed_.take(ticks_per_frame(), armed_);
}

bool LiveWater::record(gfx::RenderGraph& graph, gfx::GpuTimer* timer, const char* zone, u32 slot,
                       std::string* error) {
  imported_graph_ = &graph;
  imports_valid_ = false;
  recorded_slot_ = -1;
  recorded_graph_ = nullptr;
  if (!stepping()) return true;
  if (slot >= k_max_frame_slots)
    return fail(error, "water_live: a frame slot past the four the step keeps read-backs for");
  // The slot's last read-back: begin_frame has waited for the recording that wrote it.
  if (reads_[slot].pending) fold(slot);
  if (armed_count_ == 0) return true;
  u32 stepping_ticks = 0;
  for (u32 k = 0; k < armed_count_; ++k) {
    lengths_[k] = armed_[k].length_s;
    if (armed_[k].length_s > 0.0f) ++stepping_ticks;
  }
  // From the copy the last committed recording left, whatever a failed recording did.
  step_.set_current_copy(committed_copy_);
  if (stepping_ticks != 0) {
    const u64 offset = u64{slot} * ticks_per_frame() * sizeof(WaterLedger);
    imports_ = step_.record_ticks(graph, {lengths_, armed_count_}, options_.slots_per_tick,
                                  readback_, offset, timer, zone);
    imports_valid_ = true;
    recorded_graph_ = &graph;
  }
  recorded_slot_ = static_cast<i32>(slot);
  recorded_tick_ = armed_[armed_count_ - 1].tick;
  ++stats_.recordings;
  return true;
}

void LiveWater::commit(u32 slot) noexcept {
  if (armed_count_ == 0 || recorded_slot_ != static_cast<i32>(slot)) return;
  SlotRead& r = reads_[slot];
  r.pending = false;
  r.count = 0;
  for (u32 k = 0; k < armed_count_; ++k) {
    if (armed_[k].length_s > 0.0f)
      r.ticks[r.count++] = armed_[k].tick;
    else
      ++stats_.ticks_still;
  }
  r.pending = r.count != 0;
  r.sequence = ++sequence_;
  stats_.ticks_committed += armed_count_;
  ++stats_.commits;
  committed_tick_ = recorded_tick_;
  committed_copy_ = step_.current_copy();
  armed_count_ = 0;
  recorded_slot_ = -1;
  recorded_graph_ = nullptr;
}

void LiveWater::fold(u32 slot) noexcept {
  SlotRead& r = reads_[slot];
  if (!r.pending) return;
  const u64 offset = u64{slot} * ticks_per_frame() * sizeof(WaterLedger);
  const auto* bytes = static_cast<const u8*>(readback_.mapped) + offset;
  for (u32 k = 0; k < r.count; ++k) {
    WaterLedger l;
    std::memcpy(&l, bytes + u64{k} * sizeof(WaterLedger), sizeof l);
    const u64 steps = l.steps;
    const u32 taken = static_cast<u32>(steps - last_steps_);
    last_steps_ = steps;
    stats_.substeps += taken;
    stats_.most_substeps = std::max(stats_.most_substeps, taken);
    if (l.remaining_s > 0.0f) ++stats_.overruns;
    stats_.time_s = static_cast<f64>(l.time_hi) + static_cast<f64>(l.time_lo);
    stats_.last_tick_read = r.ticks[k];
    ++stats_.ticks_read;
  }
  r.pending = false;
}

void LiveWater::finish() noexcept {
  for (;;) {
    u32 best = k_max_frame_slots;
    for (u32 s = 0; s < k_max_frame_slots; ++s) {
      if (reads_[s].pending &&
          (best == k_max_frame_slots || reads_[s].sequence < reads_[best].sequence))
        best = s;
    }
    if (best == k_max_frame_slots) return;
    fold(best);
  }
}

StateView LiveWater::reader(gfx::RenderGraph& graph) {
  StateView view;
  if (!stepping()) return view;
  if (!imports_valid_ || imported_graph_ != &graph) {
    imports_ = step_.import_for_reader(graph);
    imported_graph_ = &graph;
    imports_valid_ = true;
  }
  // This recording's step, if it recorded, left the copy it wrote; otherwise the last committed one
  // holds the state (a recording that was never submitted changed nothing on the card).
  // Only in the graph that recording built: a reader of another graph (the recording never
  // reached the queue) reads the committed copy.
  const bool here = recorded_slot_ >= 0 && recorded_graph_ == &graph;
  const u32 copy = here ? step_.current_copy() : committed_copy_;
  view.state = imports_.state[copy];
  view.bed = imports_.bed;
  view.state_address = step_.state_buffer(copy).address;
  view.bed_address = step_.bed_buffer().address;
  view.tick = here ? recorded_tick_ : committed_tick_;
  return view;
}

bool LiveWater::read_volume(f64& volume_m3, std::string* error) {
  if (!stepping()) return fail(error, "water_live: no domain");
  const u32 cells = step_.cell_count();
  Vector<f32> planes;
  planes.resize(k_state_planes * cells, 0.0f);
  step_.set_current_copy(committed_copy_);
  if (!step_.read_state_bits({planes.data(), planes.size()}, error)) return false;
  const f64 area = static_cast<f64>(grid_.cell_m) * static_cast<f64>(grid_.cell_m);
  volume_m3 = 0.0;
  for (u32 i = 0; i < cells; ++i)
    volume_m3 += static_cast<f64>(planes[i]) * area;
  return true;
}

}  // namespace engine::water_live

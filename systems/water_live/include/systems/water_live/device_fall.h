#pragma once

// **A fall's ring on the card** (roadmap W255; docs/subsystems/water_live.md, "The ring on the
// card"): water_state::FallLink beside the step, between two DeviceSteps, in single precision and
// with no read-back. The lip's sum of a tick is on the card and nowhere else, so the ring's water
// and momentum are kept there (shaders/water_fall.slang); the windows they land over depend on the
// ticks' lengths alone, so the host keeps those (FallWindows) and tells each pass what lands.
//
// Held to the reference (tests/device_fall_tests.cpp). No host records it yet: a scene has one live
// domain until the mixed tier's places are more than one (W254), and W257 draws the water in the
// air.

#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/gfx/device.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/render_graph.h>
#include <domain/gfx/resources.h>
#include <domain/water_state/fall_link.h>
#include <systems/water_live/water_live.h>

#include <span>
#include <string>

namespace engine::gfx {
class GpuTimer;
}  // namespace engine::gfx

namespace engine::water_live {

/// The ring's account on the card (`FallRecord` in shaders/water_fall.slang), at the ring buffer's
/// head; behind it a pair of floats an entry, its water (m^3) and momentum over the density
/// (m^4/s). Each sum a pair, hi + lo. Pinned in tests/size_table.cpp.
struct FallRecord {
  f32 in_hi = 0.0f, in_lo = 0.0f;
  f32 out_hi = 0.0f, out_lo = 0.0f;
  f32 filled_hi = 0.0f, filled_lo = 0.0f;
  f32 dropped_hi = 0.0f, dropped_lo = 0.0f;
  f32 backflow_hi = 0.0f, backflow_lo = 0.0f;
  f32 asleep_hi = 0.0f, asleep_lo = 0.0f;  // of `out`, what landed on a sleeping foot
  f32 roundoff_hi = 0.0f, roundoff_lo = 0.0f;
  f32 seen_hi = 0.0f, seen_lo = 0.0f;  // the upper ledger's pair for the lip when last read
  f32 landed_m3 = 0.0f;                // the last tick's landing, and its momentum
  f32 landed_m4_per_s = 0.0f;
  f32 lip_m3 = 0.0f;  // the last tick's push
  u32 pushes = 0;
};

/// The passes' push constants (`WaterFallParams`). Pinned in tests/size_table.cpp.
struct FallParams {
  u64 ring = 0;
  u64 ledger = 0;
  u64 source = 0;
  u64 cells = 0;
  u32 side = 0;
  u32 foot_cells = 0;
  u32 pool_cells = 0;
  u32 capacity = 0;
  u32 first = 0;
  u32 whole = 0;
  u32 split = 0;
  u32 slot = 0;
  f32 share[2] = {};
  f32 per_cell = 0.0f;
  f32 per_lip = 0.0f;
  f32 gravity = 9.81f;
  f32 direction_x = 0.0f;
  f32 direction_y = 0.0f;
  f32 given_m3 = 0.0f;
  u32 flags = 0;
  u32 pad = 0;
};

/// The toe's pass's push constants (`WaterFallToeParams` in shaders/water_fall_toe.slang, W377).
/// Pinned in tests/size_table.cpp.
struct FallToeParams {
  u64 ring = 0;
  u64 source = 0;
  u64 cells = 0;
  u64 state = 0;
  u64 bed = 0;
  u32 foot_cells = 0;
  u32 pool_cells = 0;
  u32 toe = 0;
  u32 pad = 0;
  f32 gravity = 9.81f;
  f32 wall_m = 0.0f;
  f32 per_drop = 0.0f;
  f32 per_lip = 0.0f;
  f32 per_cell = 0.0f;
  f32 direction_x = 0.0f;
  f32 direction_y = 0.0f;
  f32 spare = 0.0f;
};

struct DeviceFallDesc {
  u64 id = 0;                   // the order feet are landed in; two falls never share one
  DeviceStep* upper = nullptr;  // both outlive the fall
  u32 side = 0;                 // the lip's edge of `upper`, k_edge_count's order
  DeviceStep* lower = nullptr;  // accepts feet (DeviceStep::accept_feet)
  std::span<const u32> cells;   // `lower`'s, y * nx + x, each once
  f64 delay_s = 0.0;            // water_state::free_fall_delay_s
  u32 entries = 0;              // water_state::fall_ring_ticks
  f64 width_m = 0.0;
  f64 solved_m3s = 0.0;
  f64 direction_x = 0.0;  // a unit vector along the grids' x and y
  f64 direction_y = 0.0;
  f64 gravity = 9.81;
  /// What the foot is given beside the jet (W377; live_fall.h's fall_foot_toe), and the wall it
  /// drops over, the lip's bed less the foot's: read only for a toe that is not the jet's alone.
  water_state::FootToe toe = water_state::FootToe::jet;
  f64 wall_m = 0.0;
};

/// The card's account in double, water_state::FallLinkLedger's names where they mean the same.
struct FallReading {
  f64 in_m3 = 0.0;
  f64 out_m3 = 0.0;
  f64 filled_m3 = 0.0;
  f64 dropped_m3 = 0.0;
  f64 backflow_m3 = 0.0;
  f64 landed_asleep_m3 = 0.0;
  f64 roundoff_m3 = 0.0;
  f64 store_m3 = 0.0;  // the entries' sum
  f64 store_momentum_m4_per_s = 0.0;
  f64 landed_m3 = 0.0;  // the last tick's
  f64 landed_momentum_m4_per_s = 0.0;
  f64 lip_m3 = 0.0;
  u64 pushes = 0;
};

class DeviceFall {
 public:
  DeviceFall() noexcept = default;
  ~DeviceFall();
  ENGINE_NON_COPYABLE(DeviceFall);

  /// False, with a sentence and nothing made, for grids missing or the same, a lower grid that
  /// accepts no feet, a foot outside it, a direction that is no unit vector, a delay, width or
  /// discharge that is not positive and finite, or a side that is no lip: the card keeps one sum an
  /// edge (WaterLedger), so of the side's runs one alone may be other than a wall (the reference
  /// keeps a sum a run, water_state::Solver::edge_run_out_m3); and for a toe's branch with no wall.
  bool create(const gfx::Device& device, const DeviceFallDesc& desc, std::string* error = nullptr);
  void destroy() noexcept;
  bool valid() const noexcept { return device_ != nullptr; }

  u64 id() const noexcept { return id_; }
  DeviceStep* upper() const noexcept { return upper_; }
  DeviceStep* lower() const noexcept { return lower_; }
  bool running() const noexcept { return running_; }
  /// The account and the entries' sum, submitted and waited for: a test's, never a frame's.
  bool read(FallReading& out, std::string* error = nullptr);
  /// A save: the water in the air dropped and counted, submitted and waited for; the next tick with
  /// an end awake fills the ring again.
  bool save(std::string* error = nullptr);

 private:
  friend class FallRecorder;
  enum class Entry : u32 { mark = 0, release, push, drop, clear, count };
  FallParams params() const noexcept;
  void add_pass(gfx::RenderGraph& graph, const char* name, Entry entry, const FallParams& p,
                gfx::RgBuffer ring, const gfx::RgBuffer* ledger, const gfx::RgBuffer* source);
  void add_toe_pass(gfx::RenderGraph& graph, f64 tick_s, gfx::RgBuffer ring,
                    const StepBuffers& lower);

  const gfx::Device* device_ = nullptr;
  u64 id_ = 0;
  DeviceStep* upper_ = nullptr;
  DeviceStep* lower_ = nullptr;
  u32 side_ = 0;
  u32 foot_cells_ = 0;
  f64 width_m_ = 0.0;
  f64 solved_m3s_ = 0.0;
  f64 direction_x_ = 0.0;
  f64 direction_y_ = 0.0;
  f64 gravity_ = 9.81;
  water_state::FootToe toe_ = water_state::FootToe::jet;
  f64 wall_m_ = 0.0;
  water_state::FallWindows windows_;
  bool running_ = false;
  f64 resting_s_ = 0.0;
  gfx::ShaderModuleHandle module_;
  gfx::ComputePipeline pipelines_[static_cast<u32>(Entry::count)];
  gfx::ShaderModuleHandle toe_module_;  // made, with its pipeline, only for a toe's branch
  gfx::ComputePipeline toe_pipeline_;
  gfx::BufferResource ring_;
  gfx::BufferResource cells_;    // host visible, written once; a toe's back cells behind the foot's
  gfx::BufferResource staging_;  // host visible: read()'s
};

/// One of the grids a recording steps, or one asleep that a fall names.
struct FallPlace {
  DeviceStep* step = nullptr;
  bool awake = false;
};

/// Records whole ticks of grids joined by falls, tick_falls' order: a tick's landings in ascending
/// id, then every awake grid's steps, then each lip's sum. Keeps its lists between frames, so a
/// steady frame allocates nothing here.
class FallRecorder {
 public:
  /// Once a graph (it imports every buffer). Each awake grid is stepped `slots` times a tick as
  /// DeviceStep::record_ticks steps it: `slots` must cover a tick, since the time a tick is short
  /// of is time its landing's rates were not applied over. A length of 0 records nothing, and a
  /// fall whose two grids sleep records its drain, one delay of ticks, and then nothing. `policy`
  /// says only whether a lip over a sleeping foot is read (both_awake: the solved discharge is
  /// pushed instead); waking is the host's. False, recording nothing, when two falls share an id
  /// or a fall names a grid that is not among `places`. With `timer`, `zone` spans every pass.
  ///
  /// The falls' windows move as this is called, so what it records is submitted.
  bool record(gfx::RenderGraph& graph, std::span<const FallPlace> places,
              std::span<DeviceFall* const> falls, std::span<const f32> lengths, u32 slots,
              water_state::SleepingEnd policy = water_state::SleepingEnd::seam_count,
              gfx::GpuTimer* timer = nullptr, const char* zone = "water.falls");

 private:
  struct Joined {
    DeviceFall* fall = nullptr;
    u32 upper = 0;  // in `places`
    u32 lower = 0;
    gfx::RgBuffer ring;
  };
  Vector<StepBuffers> buffers_;
  Vector<Joined> joined_;  // by id
  Vector<u8> lips_;        // whether a place is an awake grid with a lip
};

}  // namespace engine::water_live

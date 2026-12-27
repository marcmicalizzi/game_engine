#pragma once

// **The tiles' table on the card** (roadmap W253; docs/experiments/water-tiles.md, "The card's
// table"): `TileTable`'s changes applied at each tick's own boundary, the pages of the tiles that
// wake, and the check every `k_check_ticks` ticks read back labelled with its tick.
//
// The step over the tiles is not here: `record` calls the caller's function once a tick, between
// that tick's apply and its check, and with none the awake tiles hold what their wake laid. No host
// makes one yet.
//
//     tiles.create(device, domain, {.frame_slots = 2}, &error);
//     tiles.prepare(ticks);          // decides them; makes the pages of the tiles that wake
//     tiles.record(graph, slot, step, &error);
//     tiles.commit(slot);            // once the recording has reached the queue
//
// The frame's order is LiveWater's (live_water.h): `record` folds what the slot's last committed
// recording read, so a check is read when its slot comes round and never waited for. With `s` slots
// and `n` ticks a frame a check's decisions meet `prepare` at most n (s + 1) ticks after the check,
// so none is late while n (s + 1) <= `k_check_ticks`: ten ticks a frame at two slots, six at four.
// Where the frames are uneven it is the ticks of any s + 1 frames in a row that must come to at
// most `k_check_ticks`: one long frame can make a decision late at a low average.

#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/gfx/device.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/render_graph.h>
#include <domain/gfx/resources.h>
#include <systems/water_live/tile_table.h>

#include <span>
#include <string>

namespace engine::water_live {

/// The passes' push constants (`WaterTilesParams` in shaders/water_tiles.slang). Pinned in
/// tests/size_table.cpp.
struct TilesParams {
  u64 table = 0;
  u64 changes = 0;
  u64 list = 0;
  u64 readings = 0;
  u32 margin = 0;
  u32 tick_lo = 0;
  u32 tick_hi = 0;
  u32 pad = 0;
  f32 gravity = 0.0f;
  f32 dry_depth_m = 0.0f;
  f32 settle_fraction = 0.0f;
  f32 settle_floor_m = 0.0f;
};

struct DeviceTilesOptions {
  /// The frames in flight, 1 to `k_max_frame_slots`: a read-back and a block of changes each.
  u32 frame_slots = 2;
  /// The bytes the pages may come to; a wake whose page would pass it is refused (ADR-0081 decision
  /// 12). 0: the device's own refusal alone.
  u64 page_budget_bytes = 0;
};

/// What a recording's graph holds of the tiles: the table, and a page a tile, invalid for one that
/// sleeps through the whole recording.
struct TilesImports {
  gfx::RgBuffer table;
  std::span<const gfx::RgBuffer> pages;
};

/// Records a tick's step over the awake tiles, or nothing.
struct TilesStep {
  void (*record)(void* context, gfx::RenderGraph& graph, const TilesImports& imports,
                 const TileTickPlan& tick) = nullptr;
  void* context = nullptr;
};

class DeviceTiles {
 public:
  DeviceTiles() = default;
  ~DeviceTiles();
  ENGINE_NON_COPYABLE(DeviceTiles);

  /// Every tile asleep, no page made. False, with a sentence, for a domain `TileTable::create` or
  /// `TiledArea::create` refuses, more tiles than a dispatch has groups, or a device that refuses a
  /// buffer or a pipeline.
  bool create(const gfx::Device& device, const DomainDesc& desc, const DeviceTilesOptions& options,
              std::string* error);
  /// The device must be done with every recording.
  void destroy() noexcept;
  bool valid() const noexcept { return device_ != nullptr; }

  /// Decides `ticks`, in order, for the next recording, and makes the pages of the tiles that wake.
  /// Returns how many it took: at most `k_owed_capacity`, and none while the last ones have not
  /// been committed, which are recorded again.
  u32 prepare(std::span<const TileDue> ticks);
  /// Folds the slot's last read-back and adds the decided ticks' passes. Makes no allocation.
  bool record(gfx::RenderGraph& graph, u32 slot, const TilesStep& step, std::string* error);
  /// The recording has reached the queue: its ticks are done, and its checks will be folded.
  void commit(u32 slot) noexcept;
  /// Reads every committed check, oldest first. The device must be done with every recording.
  void finish();

  const TileTable& table() const noexcept { return table_; }
  u32 pages_made() const noexcept { return pages_made_; }
  u64 page_bytes() const noexcept { return u64{pages_made_} * k_tile_page_bytes; }
  const gfx::BufferResource& page_buffer(u32 tile) const noexcept { return pages_[tile]; }
  /// The records the last fold read, for a reader.
  std::span<const TileReading> last_readings() const noexcept {
    return {folded_.data(), folded_.size()};
  }

  // Waits for the device: the cases' road to what the card holds.
  bool read_entry(u32 tile, TileEntry& out, std::string* error) const;
  bool read_page(u32 tile, std::span<f32> out, std::string* error) const;

 private:
  /// A committed recording's checks, waiting for the slot to come round.
  struct SlotRead {
    bool pending = false;
    u64 sequence = 0;
    u32 checks = 0;
    TileCheck check[k_recording_checks];
    Vector<u32> tiles;
  };

  static bool grow_page(void* self, u32 tile);
  void fold(u32 slot);
  void fold_one(u32 slot);
  void lay_pages(gfx::CommandList commands);
  u64 changes_at(u32 slot) const noexcept;
  u64 lists_at(u32 slot) const noexcept;
  u64 readings_at(u32 slot) const noexcept;
  bool read_buffer(const gfx::BufferResource& from, u64 offset, u64 bytes, void* out,
                   std::string* error) const;

  const gfx::Device* device_ = nullptr;
  DomainDesc desc_;
  DeviceTilesOptions options_;
  TileTable table_;
  gfx::ShaderModuleHandle module_;
  gfx::ComputePipeline apply_;
  gfx::ComputePipeline reduce_;
  gfx::BufferResource entries_;
  gfx::BufferResource readings_;
  gfx::BufferResource upload_;    // host-visible, a block a slot: changes, then the checks' lists
  gfx::BufferResource readback_;  // host-visible, a block a slot
  Vector<gfx::BufferResource> pages_;  // a tile each, made at its first wake
  Vector<gfx::RgBuffer> handles_;      // this recording's
  Vector<u32> unlaid_;                 // pages whose inputs no committed recording has laid
  Vector<f32> scratch_;                // one tile's inputs, six planes
  Vector<TileReading> folded_;
  SlotRead reads_[k_max_frame_slots];
  u32 pages_made_ = 0;
  bool said_refused_ = false;
  i32 recorded_slot_ = -1;
  u64 sequence_ = 0;
};

}  // namespace engine::water_live

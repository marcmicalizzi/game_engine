// The tiles' table on the card (roadmap W253; docs/experiments/water-tiles.md, "The card's table").

#include <core/log/log.h>
#include <domain/gfx/commands.h>
#include <systems/water_live/device_tiles.h>

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <shaders/water_tiles.spv.h>
#include <string_view>

namespace engine::water_live {

ENGINE_LOG_CATEGORY_DEFINE(log_water_tiles, "water_live.tiles");

namespace {

// A dispatch's groups along one axis that every Vulkan device takes (maxComputeWorkGroupCount's
// required minimum): a change and a tile are a group each.
constexpr u32 k_most_groups = 65535;
constexpr u32 k_input_planes = 3;  // the bed, n and the source; and the baked depth and momenta
constexpr u64 k_input_bytes = u64{k_input_planes} * k_page_plane * sizeof(f32);
static_assert(k_input_bytes <= 65536);  // CommandList::update_buffer's limit

bool fail(std::string* error, const char* message) {
  if (error != nullptr) *error = message;
  return false;
}

template <class Build>
bool run_graph(const gfx::Device& device, Build&& build, std::string* error) {
  gfx::RenderGraph graph(device);
  build(graph);
  if (!graph.compile(error)) return false;
  return gfx::submit_immediate(
      device, [&](gfx::CommandList commands) { graph.execute(commands); }, error);
}

// Last written by a dispatch or, a page just laid or a step that copies, by a transfer.
gfx::RgBuffer import_written(gfx::RenderGraph& graph, const char* name,
                             const gfx::BufferResource& buffer) {
  return graph.import_buffer(name, buffer,
                             gfx::PipelineStage::ComputeShader | gfx::PipelineStage::AllTransfer,
                             gfx::MemoryAccess::ShaderWrite | gfx::MemoryAccess::TransferWrite);
}

}  // namespace

DeviceTiles::~DeviceTiles() { destroy(); }

void DeviceTiles::destroy() noexcept {
  if (device_ == nullptr) return;
  for (gfx::BufferResource* b : {&entries_, &readings_, &upload_, &readback_}) {
    if (b->buffer.valid()) gfx::destroy_buffer(*device_, *b);
    *b = {};
  }
  for (gfx::BufferResource& page : pages_)
    if (page.buffer.valid()) gfx::destroy_buffer(*device_, page);
  pages_.clear();
  for (gfx::ComputePipeline* p : {&apply_, &reduce_}) {
    if (p->pipeline.valid()) gfx::destroy_compute_pipeline(*device_, *p);
    *p = {};
  }
  if (module_.valid()) gfx::destroy_shader_module(*device_, module_);
  module_ = {};
  for (SlotRead& r : reads_)
    r.pending = false;
  recorded_slot_ = -1;
  device_ = nullptr;
}

// A slot's block is rounded up to 16 bytes: the shader reads a change's address, eight bytes, at
// its own alignment, and an odd number of tiles would put the next slot's changes four bytes off.
u64 DeviceTiles::changes_at(u32 slot) const noexcept {
  const u64 count = table_.tile_count();
  const u64 block = count * (2 * sizeof(TileChange) + k_recording_checks * sizeof(u32));
  return slot * ((block + 15) & ~u64{15});
}

u64 DeviceTiles::lists_at(u32 slot) const noexcept {
  return changes_at(slot) + u64{table_.tile_count()} * 2 * sizeof(TileChange);
}

u64 DeviceTiles::readings_at(u32 slot) const noexcept {
  return u64{slot} * k_recording_checks * table_.tile_count() * sizeof(TileReading);
}

bool DeviceTiles::create(const gfx::Device& device, const DomainDesc& desc,
                         const DeviceTilesOptions& options, std::string* error) {
  destroy();
  if (options.frame_slots == 0 || options.frame_slots > k_max_frame_slots)
    return fail(error, "water_live: the tiles keep read-backs for one to four frame slots");
  if (!table_.create(desc, error)) return false;
  const u32 cells = desc.grid.nx * desc.grid.ny;
  if (desc.bed_m.size() != cells || desc.depth_m.size() != cells)
    return fail(error, "a tiled area's bed and water at tick 0 must cover its grid");
  if ((!desc.hu_m2s.empty() && desc.hu_m2s.size() != cells) ||
      (!desc.hv_m2s.empty() && desc.hv_m2s.size() != cells) ||
      (!desc.source_m_per_s.empty() && desc.source_m_per_s.size() != cells))
    return fail(error, "a tiled area's momenta and sources must cover its grid or be empty");
  const u32 count = table_.tile_count();
  if (count > k_most_groups)
    return fail(error, "water_live: more tiles than one dispatch has groups for");

  device_ = &device;
  desc_ = desc;
  options_ = options;
  pages_made_ = 0;
  said_refused_ = false;
  sequence_ = 0;
  pages_.assign(count, gfx::BufferResource{});
  handles_.assign(count, gfx::RgBuffer{});
  unlaid_.clear();
  unlaid_.reserve(count);
  scratch_.assign(2 * k_input_planes * k_page_plane, 0.0f);
  folded_.clear();
  folded_.reserve(k_recording_checks * count);
  for (SlotRead& r : reads_) {
    r.pending = false;
    r.checks = 0;
    r.tiles.clear();
    r.tiles.reserve(k_recording_checks * count);
  }

  const gfx::BufferUsage held =
      gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress;
  const gfx::BufferUsage card =
      held | gfx::BufferUsage::TransferSrc | gfx::BufferUsage::TransferDst;
  module_ = gfx::create_shader_module(device, shaders::k_water_tiles_spirv,
                                      shaders::k_water_tiles_spirv_size, error);
  const bool made =
      module_.valid() &&
      gfx::create_compute_pipeline(device, module_, "tiles_apply", {}, sizeof(TilesParams), apply_,
                                   error) &&
      gfx::create_compute_pipeline(device, module_, "tiles_reduce", {}, sizeof(TilesParams),
                                   reduce_, error) &&
      gfx::create_buffer(device, u64{count} * sizeof(TileEntry), card, false, entries_, error) &&
      gfx::create_buffer(device, readings_at(1), card, false, readings_, error) &&
      gfx::create_buffer(device, changes_at(options.frame_slots), held, true, upload_, error) &&
      gfx::create_buffer(device, readings_at(options.frame_slots), gfx::BufferUsage::TransferDst,
                         true, readback_, error) &&
      run_graph(
          device,
          [&](gfx::RenderGraph& graph) {
            const gfx::RgBuffer table = import_written(graph, "water.tiles.table", entries_);
            graph.add_pass(
                "water.tiles.empty", gfx::PassKind::Transfer,
                [&](gfx::PassBuilder& b) { b.write(table, gfx::Access::TransferWrite); },
                [table](gfx::CommandList commands, gfx::RenderGraph& g) {
                  commands.fill_buffer(g.buffer(table).buffer, 0, gfx::k_whole_size, 0);
                });
          },
          error);
  if (!made) destroy();
  return made;
}

// A tile's page, at its first wake. Asked once a tile (TileTable::wake), in `prepare`, between
// frames; one refused is said once a domain and counted in the table's `wakes_refused`.
bool DeviceTiles::grow_page(void* self, u32 tile) {
  DeviceTiles& t = *static_cast<DeviceTiles*>(self);
  std::string why;
  const u64 budget = t.options_.page_budget_bytes;
  bool made = budget == 0 || t.page_bytes() + k_tile_page_bytes <= budget;
  if (!made)
    why = "the pages' budget is spent";
  else
    made = gfx::create_buffer(*t.device_, k_tile_page_bytes,
                              gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress |
                                  gfx::BufferUsage::TransferSrc | gfx::BufferUsage::TransferDst,
                              false, t.pages_[tile], &why);
  if (made) {
    ++t.pages_made_;
    t.unlaid_.push_back(tile);
    return true;
  }
  if (!t.said_refused_) {
    t.said_refused_ = true;
    ENGINE_LOG_WARN(log_water_tiles,
                    "a tile's page was refused and it stays baked; later ones are only counted",
                    log::field("domain", std::string_view{t.desc_.name}), log::field("tile", tile),
                    log::field("why", std::string_view{why}));
  }
  return false;
}

u32 DeviceTiles::prepare(std::span<const TileDue> ticks) {
  // Ticks a recording lost are recorded again before any other: the table has decided them.
  if (!valid() || !table_.ticks().empty()) return 0;
  const u32 taken = static_cast<u32>(std::min<usize>(ticks.size(), k_owed_capacity));
  for (u32 k = 0; k < taken; ++k)
    table_.decide(ticks[k], TilePageGrower{&DeviceTiles::grow_page, this});
  return taken;
}

// The new pages' inputs, copied into the recording by the command itself: no staging buffer to keep
// for the frames in flight.
void DeviceTiles::lay_pages(gfx::CommandList commands) {
  const std::span<f32> ground(scratch_.data(), usize{k_input_planes} * k_page_plane);
  const std::span<f32> baked(scratch_.data() + ground.size(), ground.size());
  for (const u32 tile : unlaid_) {
    lay_tile_inputs(desc_, table_.rect(tile), ground, baked);
    commands.update_buffer(pages_[tile].buffer, u64{k_page_bed} * sizeof(f32), k_input_bytes,
                           ground.data());
    commands.update_buffer(pages_[tile].buffer, u64{k_page_baked} * sizeof(f32), k_input_bytes,
                           baked.data());
  }
}

bool DeviceTiles::record(gfx::RenderGraph& graph, u32 slot, const TilesStep& step,
                         std::string* error) {
  recorded_slot_ = -1;
  if (!valid()) return fail(error, "water_live: no tiles on the card");
  if (slot >= options_.frame_slots)
    return fail(error, "water_live: a frame slot the tiles keep no read-back for");
  // The frame has waited for the recording that wrote it.
  fold(slot);
  const std::span<const TileTickPlan> ticks = table_.ticks();
  if (ticks.empty()) return true;

  const std::span<const TileChange> changes = table_.changes();
  const std::span<const u32> lists = table_.check_tiles();
  auto* block = static_cast<u8*>(upload_.mapped);
  for (usize c = 0; c < changes.size(); ++c) {
    TileChange change = changes[c];
    change.page = pages_[change.tile].address;
    std::memcpy(block + changes_at(slot) + c * sizeof change, &change, sizeof change);
  }
  if (!lists.empty()) std::memcpy(block + lists_at(slot), lists.data(), lists.size_bytes());

  // The pages of every tile awake at any of these ticks: those awake after the last, and those that
  // changed.
  handles_.assign(table_.tile_count(), gfx::RgBuffer{});
  const auto import_page = [&](u32 tile) {
    if (!handles_[tile].valid())
      handles_[tile] = import_written(graph, "water.tiles.page", pages_[tile]);
  };
  for (u32 tile = 0; tile < table_.tile_count(); ++tile)
    if (table_.awake(tile)) import_page(tile);
  for (const TileChange& change : changes)
    import_page(change.tile);
  TilesImports imports;
  imports.table = import_written(graph, "water.tiles.table", entries_);
  imports.pages = {handles_.data(), handles_.size()};
  gfx::RgBuffer readings;
  if (!lists.empty()) readings = import_written(graph, "water.tiles.readings", readings_);

  if (!unlaid_.empty())
    graph.add_pass(
        "water.tiles.lay", gfx::PassKind::Transfer,
        [&](gfx::PassBuilder& b) {
          for (const u32 tile : unlaid_)
            b.write(handles_[tile], gfx::Access::TransferWrite);
        },
        [this](gfx::CommandList commands, gfx::RenderGraph&) { lay_pages(commands); });

  const water_state::Config rules{};
  TilesParams params;
  params.table = entries_.address;
  params.gravity = static_cast<f32>(rules.gravity);
  params.dry_depth_m = static_cast<f32>(rules.dry_depth_m);
  params.settle_fraction = static_cast<f32>(k_settle_fraction);
  params.settle_floor_m = static_cast<f32>(k_settle_floor_m);
  const auto dispatch = [&graph](const char* name, const gfx::ComputePipeline& pipeline,
                                 const TilesParams& p, u32 groups, auto&& setup) {
    graph.add_pass(name, gfx::PassKind::Compute, setup,
                   [&pipeline, p, groups](gfx::CommandList commands, gfx::RenderGraph&) {
                     commands.bind_pipeline(gfx::BindPoint::Compute, pipeline.pipeline);
                     commands.push_constants(pipeline.layout, gfx::ShaderStage::Compute, 0,
                                             sizeof p, &p);
                     commands.dispatch(groups, 1, 1);
                   });
  };
  for (const TileTickPlan& tick : ticks) {
    params.tick_lo = static_cast<u32>(tick.tick & 0xffffffffu);
    params.tick_hi = static_cast<u32>(tick.tick >> 32);
    if (tick.change_count != 0) {
      params.changes =
          upload_.address + changes_at(slot) + u64{tick.first_change} * sizeof(TileChange);
      dispatch("water.tiles.apply", apply_, params, tick.change_count, [&](gfx::PassBuilder& b) {
        b.write(imports.table, gfx::Access::ComputeReadWrite);
        for (const TileChange& change : changes.subspan(tick.first_change, tick.change_count))
          b.write(handles_[change.tile], gfx::Access::ComputeReadWrite);
      });
    }
    if (step.record != nullptr) step.record(step.context, graph, imports, tick);
    if (tick.check < 0) continue;
    const TileCheck& check = table_.checks()[static_cast<usize>(tick.check)];
    params.margin = check.margin;
    params.list = upload_.address + lists_at(slot) + u64{check.first} * sizeof(u32);
    params.readings = readings_.address + u64{check.first} * sizeof(TileReading);
    dispatch("water.tiles.reduce", reduce_, params, check.count, [&](gfx::PassBuilder& b) {
      b.read(imports.table, gfx::Access::ComputeRead);
      for (const u32 tile : lists.subspan(check.first, check.count))
        b.read(handles_[tile], gfx::Access::ComputeRead);
      b.write(readings, gfx::Access::ComputeWrite);
    });
  }
  if (!lists.empty()) {
    const gfx::RgBuffer to = graph.import_buffer("water.tiles.readback", readback_);
    const gfx::BufferCopy region{0, readings_at(slot), lists.size() * sizeof(TileReading)};
    graph.add_pass(
        "water.tiles.read", gfx::PassKind::Transfer,
        [&](gfx::PassBuilder& b) {
          b.read(readings, gfx::Access::TransferRead);
          b.write(to, gfx::Access::TransferWrite);
        },
        [readings, to, region](gfx::CommandList commands, gfx::RenderGraph& g) {
          commands.copy_buffer(g.buffer(readings).buffer, g.buffer(to).buffer, region);
        });
  }
  recorded_slot_ = static_cast<i32>(slot);
  return true;
}

void DeviceTiles::commit(u32 slot) noexcept {
  if (recorded_slot_ < 0 || recorded_slot_ != static_cast<i32>(slot)) return;
  SlotRead& r = reads_[slot];
  const std::span<const TileCheck> checks = table_.checks();
  r.checks = static_cast<u32>(checks.size());
  for (u32 c = 0; c < r.checks; ++c)
    r.check[c] = checks[c];
  r.tiles.clear();
  r.tiles.append(table_.check_tiles());
  r.pending = r.checks != 0;
  r.sequence = ++sequence_;
  unlaid_.clear();
  table_.begin_recording();
  recorded_slot_ = -1;
}

// The slot's checks, behind those of every recording committed before it: a decision is never
// applied ahead of an earlier check's. Those are on the card before the slot's own, one queue
// running its submissions in order, so nothing is waited for.
void DeviceTiles::fold(u32 slot) {
  if (!reads_[slot].pending) return;
  const u64 last = reads_[slot].sequence;
  for (;;) {
    u32 best = k_max_frame_slots;
    for (u32 s = 0; s < k_max_frame_slots; ++s) {
      if (!reads_[s].pending || reads_[s].sequence > last) continue;
      if (best == k_max_frame_slots || reads_[s].sequence < reads_[best].sequence) best = s;
    }
    if (best == k_max_frame_slots) return;
    fold_one(best);
  }
}

void DeviceTiles::fold_one(u32 slot) {
  SlotRead& r = reads_[slot];
  r.pending = false;
  folded_.resize(r.tiles.size());
  std::memcpy(folded_.data(), static_cast<const u8*>(readback_.mapped) + readings_at(slot),
              usize{folded_.size()} * sizeof(TileReading));
  const std::span<const u32> tiles(r.tiles.data(), r.tiles.size());
  const std::span<const TileReading> readings(folded_.data(), folded_.size());
  for (u32 c = 0; c < r.checks; ++c)
    table_.fold(r.check[c], tiles.subspan(r.check[c].first, r.check[c].count),
                readings.subspan(r.check[c].first, r.check[c].count));
}

void DeviceTiles::finish() {
  u32 last = k_max_frame_slots;
  for (u32 s = 0; s < k_max_frame_slots; ++s)
    if (reads_[s].pending &&
        (last == k_max_frame_slots || reads_[s].sequence > reads_[last].sequence))
      last = s;
  if (last != k_max_frame_slots) fold(last);
}

bool DeviceTiles::read_buffer(const gfx::BufferResource& from, u64 offset, u64 bytes, void* out,
                              std::string* error) const {
  gfx::BufferResource staging;
  if (!gfx::create_buffer(*device_, bytes, gfx::BufferUsage::TransferDst, true, staging, error))
    return false;
  const gfx::BufferCopy region{offset, 0, bytes};
  const bool ok = run_graph(
      *device_,
      [&](gfx::RenderGraph& graph) {
        const gfx::RgBuffer source = import_written(graph, "water.tiles.source", from);
        const gfx::RgBuffer to = graph.import_buffer("water.tiles.staging", staging);
        graph.add_pass(
            "water.tiles.copy", gfx::PassKind::Transfer,
            [&](gfx::PassBuilder& b) {
              b.read(source, gfx::Access::TransferRead);
              b.write(to, gfx::Access::TransferWrite);
            },
            [source, to, region](gfx::CommandList commands, gfx::RenderGraph& g) {
              commands.copy_buffer(g.buffer(source).buffer, g.buffer(to).buffer, region);
            });
      },
      error);
  if (ok) std::memcpy(out, staging.mapped, static_cast<usize>(bytes));
  gfx::destroy_buffer(*device_, staging);
  return ok;
}

bool DeviceTiles::read_entry(u32 tile, TileEntry& out, std::string* error) const {
  if (!valid() || tile >= table_.tile_count()) return fail(error, "water_live: no such tile");
  return read_buffer(entries_, u64{tile} * sizeof(TileEntry), sizeof(TileEntry), &out, error);
}

bool DeviceTiles::read_page(u32 tile, std::span<f32> out, std::string* error) const {
  if (!valid() || tile >= table_.tile_count() || !pages_[tile].buffer.valid())
    return fail(error, "water_live: a tile with no page");
  if (out.size_bytes() != k_tile_page_bytes)
    return fail(error, "water_live: a page read into another size");
  return read_buffer(pages_[tile], 0, k_tile_page_bytes, out.data(), error);
}

}  // namespace engine::water_live

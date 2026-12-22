#include <domain/gfx/resources.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <algorithm>
#include <cstring>
#include <cull_instances.h>
#include <renderer_log.h>

namespace engine::renderer {

namespace {

constexpr gfx::BufferUsage k_storage =
    gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress;

// A buffer of at least `bytes`, grown by half again so a world that fills its rings reallocates a
// handful of times; the old one goes to `frames`, since a frame in flight may still read it.
bool ensure(const gfx::Device& device, gfx::FrameContext& frames, gfx::BufferResource& buffer,
            u64 bytes, gfx::BufferUsage usage, std::string* error) {
  if (buffer.buffer.valid() && buffer.size >= bytes) return true;
  if (buffer.buffer.valid()) frames.defer_destroy(buffer);
  buffer = gfx::BufferResource{};
  return gfx::create_buffer(device, bytes + bytes / 2u, usage, false, buffer, error);
}

// The census's bytes for a frame of `runs` runs and `views` views: 16 a run, then 4 a view.
u64 census_bytes(u32 runs, u32 views) noexcept { return u64{runs} * 16u + u64{views} * 4u + 16u; }

// The kind of run `run` is in a frame of `views` views (SceneRenderer::CullCensus): 0 a view's
// single or first occlusion pass, 1 its second, 2 a cascade's.
u32 census_kind(u32 run, u32 views) noexcept { return run < views * 2u ? (run & 1u) : 2u; }

}  // namespace

void record_cull_fold(gfx::CommandList cb, const gfx::ComputePipeline& fold, u64 counts, u64 args,
                      u32 count_stride, u32 args_stride, u32 n, u32 group_shift) noexcept {
  gfx::FoldArgsParams params;
  params.counts = counts;
  params.args = args;
  params.count_stride = count_stride;
  params.args_stride = args_stride;
  params.n = n;
  params.group_shift = group_shift;
  cb.bind_pipeline(gfx::BindPoint::Compute, fold.pipeline);
  cb.push_constants(fold.layout, gfx::ShaderStage::Compute, 0, sizeof(params), &params);
  cb.dispatch((n + gfx::k_fold_args_workgroup - 1) / gfx::k_fold_args_workgroup, 1, 1);
}

bool CullInstances::prepare(const gfx::Device& device, gfx::FrameContext& frames, bool want,
                            u32 view_count, u32 cascade_runs, bool retest_wanted, u32 instances_now,
                            u32 pair_count, u64 table_bytes, u64 meshes, bool meshes_written,
                            std::string* error) {
  // Every entry of the table: until R173's fix this was the null mesh's index plus one, which a
  // scene read whole does not have (`null_mesh()` is 0 there), so only mesh 0's sphere was ever
  // measured and every other mesh's instances were tested by whatever the buffer held — a point at
  // the instance's origin — and dropped when that point was off the screen or behind a surface.
  const u32 meshes_now = static_cast<u32>(table_bytes / sizeof(gfx::MeshDesc));
  const u32 run_count = view_count * 2u + cascade_runs;
  // The bounds pass is a workgroup a mesh in one row of a folded dispatch; a scene with more
  // meshes than that culls by pairs (none flown has a hundredth of it).
  active = want && run_count > 0 && instances_now > 0 && meshes_now > 0 &&
           meshes_now <= gfx::k_dispatch_pitch;
  bounds_due = false;
  retest_on = false;
  census_on = false;
  if (!active) return true;
  mesh_count = meshes_now;
  runs = run_count;
  views = view_count;
  instance_count = instances_now;
  retest_on = retest_wanted && views > 0;  // sized in `prepare_nodes`, once the nodes are known
  const u32 needed = gfx::cull_item_capacity(instance_count, pair_count);
  if (needed > capacity || !items.buffer.valid() ||
      items.size < u64{runs} * (u64{capacity} + 1u) * 8u) {
    if (needed > capacity) capacity = needed + needed / 2u;
    if (items.buffer.valid()) frames.defer_destroy(items);
    items = gfx::BufferResource{};
    // TransferSrc: the census copies each run's count words out (R188 stage 0).
    if (!gfx::create_buffer(
            device, u64{runs} * (u64{capacity} + 1u) * 8u,
            k_storage | gfx::BufferUsage::TransferDst | gfx::BufferUsage::TransferSrc, false, items,
            error)) {
      active = false;
      return false;
    }
  }
  if (!ensure(device, frames, args, u64{runs} * 16u, k_storage | gfx::BufferUsage::Indirect,
              error)) {
    active = false;
    return false;
  }
  // The spheres follow the mesh table: measured again when a frame writes it, when it is another
  // table (a relayout made it again), and when there are more meshes than they hold.
  if (!bounds.buffer.valid() || bounds.size < u64{mesh_count} * 16u) {
    if (!ensure(device, frames, bounds, u64{mesh_count} * 16u, k_storage, error)) {
      active = false;
      return false;
    }
    bound_meshes = 0;
  }
  bounds_due = meshes_written || meshes != bounded_table || mesh_count != bound_meshes;
  bounded_table = meshes;
  bound_meshes = mesh_count;
  return true;
}

bool CullInstances::prepare_nodes(const gfx::Device& device, gfx::FrameContext& frames, bool want,
                                  const GpuScene& scene, const GpuScene::TableUpdate& tables,
                                  const GpuScene::RecordUpdate& records, u32 frame_slot, bool guard,
                                  std::string* error) {
  // The slot's last census, before this frame lays its own out: the slot's frame is done.
  if (frame_slot < census_frames.size() && census_frames[frame_slot].recorded &&
      frame_slot < census.size() && census[frame_slot].mapped != nullptr) {
    const CensusFrame& last = census_frames[frame_slot];
    const auto* base = static_cast<const u8*>(census[frame_slot].mapped);
    for (u32 run = 0; run < last.runs && run < 64u; ++run) {
      if ((last.ran & (u64{1} << run)) == 0) continue;
      u32 words[4];
      std::memcpy(words, base + u64{run} * 16u, sizeof(words));
      const u32 kind = census_kind(run, last.views);
      const bool second = kind == 1u;
      u32 listed = 0;
      if (last.retest && run < last.views * 2u) {
        std::memcpy(&listed, base + u64{last.runs} * 16u + u64{run / 2u} * 4u, sizeof(listed));
        if (!second) totals.retest_listed += listed;
      }
      ++totals.runs[kind];
      totals.items[kind] += words[0];
      totals.instances_kept[kind] += words[1];
      if (last.nodes) {
        totals.nodes_tested[kind] += last.retest && second ? listed : last.node_count;
        totals.nodes_kept[kind] += words[2];
        totals.instances_tested[kind] += words[3];
      } else {
        totals.instances_tested[kind] += last.retest && second ? listed : last.instance_count;
      }
    }
    ++totals.frames;
  }
  if (frame_slot < census_frames.size()) census_frames[frame_slot] = CensusFrame{};
  if (!nodes.prepare(device, frames, want && active, scene, tables, records, frame_slot,
                     active ? runs : 0u, bounds_due, guard, error)) {
    return false;
  }
  // R435: the scene's own settings, which resolve the switch to off on every path that rasterizes.
  kept_unlisted = scene.resolved().kept_unlisted == KeptUnlisted::On;
  if (!active) return true;
  // The retest lists, a view each, as long as what the first pass can list: every node, or every
  // instance (R188 stage 2).
  if (retest_on) {
    const u32 ids = nodes.active ? nodes.node_count : instance_count;
    if (ids > retest_capacity || !retest.buffer.valid() ||
        retest.size < u64{views} * retest_stride()) {
      if (ids > retest_capacity) retest_capacity = ids + ids / 2u;
      if (retest.buffer.valid()) frames.defer_destroy(retest);
      retest = gfx::BufferResource{};
      if (!gfx::create_buffer(
              device, u64{views} * retest_stride(),
              k_storage | gfx::BufferUsage::TransferDst | gfx::BufferUsage::TransferSrc, false,
              retest, error)) {
        retest_on = false;
        return false;
      }
    }
    if (!ensure(device, frames, retest_args, u64{views} * 16u,
                k_storage | gfx::BufferUsage::Indirect, error)) {
      retest_on = false;
      return false;
    }
  }
  // The census: off unless asked for, and then a host-visible buffer this frame slot's own.
  census_on = cull_census_tunable() && runs <= 64u;
  if (census_on) {
    if (census.size() <= frame_slot) census.resize(frame_slot + 1);
    if (census_frames.size() <= frame_slot) census_frames.resize(frame_slot + 1);
    gfx::BufferResource& buffer = census[frame_slot];
    const u64 bytes = census_bytes(runs, views);
    if (buffer.size < bytes) {
      gfx::destroy_buffer(device, buffer);  // its last frame is done (summed above)
      buffer = gfx::BufferResource{};
      if (!gfx::create_buffer(device, bytes, gfx::BufferUsage::TransferDst, true, buffer, error)) {
        census_on = false;
        return false;
      }
    }
    std::memset(buffer.mapped, 0, static_cast<size_t>(bytes));
    CensusFrame& frame = census_frames[frame_slot];
    frame.recorded = true;
    frame.nodes = nodes.active;
    frame.retest = retest_on;
    frame.runs = runs;
    frame.views = views;
    frame.instance_count = instance_count;
    frame.node_count = nodes.active ? nodes.node_count : 0u;
    frame.ran = 0;
    census_slot = frame_slot;
  }
  return true;
}

void CullInstances::fill(gfx::CullParams& params, u32 run) const noexcept {
  params.items = active ? run_items(run) : 0u;
  params.item_args = active ? args.address + u64{run} * 16u : 0u;
  params.mesh_bounds = active ? bounds.address : 0u;
  params.cull_flags = active && census_on ? gfx::k_cull_census : 0u;  // R188 stage 0
  // R435: a camera view's two runs alone; a cascade's draw reads what its run lists.
  if (active && kept_unlisted && run < views * 2u) params.cull_flags |= gfx::k_cull_kept_unlisted;
  // R188 stage 2: a view's two occlusion blocks share its list; nothing else has one.
  params.retest = active && retest_on && run < views * 2u
                      ? retest.address + u64{run / 2u} * retest_stride()
                      : 0u;
  nodes.fill(params, run);  // R188 stage 1: zero unless the nodes are on
}

void CullInstances::import_and_reset(gfx::RenderGraph& graph) {
  if (!active) return;
  rg_items = graph.import_buffer("cull items", items);
  rg_args = graph.import_buffer("cull item args", args);
  // Written only on the frames that measure them, while the frames in flight may still read the
  // last: imported as last read everywhere, so that write waits for them (as the record copies do).
  rg_bounds = graph.import_buffer("mesh bounds", bounds, gfx::PipelineStage::AllCommands,
                                  gfx::MemoryAccess::MemoryRead);
  if (retest_on) {
    rg_retest = graph.import_buffer("cull retest", retest);
    rg_retest_args = graph.import_buffer("cull retest args", retest_args);
  }
  if (census_on) rg_census = graph.import_buffer("cull census", census[census_slot]);
  // The count and the word behind it, which the census counts survivors into (R188 stage 0).
  graph.add_pass(
      "cull items reset", gfx::PassKind::Transfer,
      [&](gfx::PassBuilder& b) {
        b.write(rg_items, gfx::Access::TransferWrite);
        if (retest_on) b.write(rg_retest, gfx::Access::TransferWrite);
      },
      [this](gfx::CommandList cb, gfx::RenderGraph&) {
        for (u32 r = 0; r < runs; ++r) {
          cb.fill_buffer(items.buffer, run_items(r) - items.address, 2u * sizeof(u32), 0u);
        }
        if (retest_on) {
          for (u32 v = 0; v < views; ++v)
            cb.fill_buffer(retest.buffer, u64{v} * retest_stride(), 2u * sizeof(u32), 0u);
        }
      });
  nodes.import_and_reset(graph);  // R188 stage 1
}

void CullInstances::record_census_copy(gfx::CommandList cb, u32 first_run, u32 run_stride,
                                       u32 count, bool lists) const noexcept {
  const gfx::BufferHandle to = census[census_slot].buffer;
  for (u32 k = 0; k < count; ++k) {
    const u32 run = first_run + k * run_stride;
    const gfx::BufferCopy counts{run_items(run) - items.address, u64{run} * 16u, 8u};
    cb.copy_buffer(items.buffer, to, counts);
    if (nodes.active) {
      const gfx::BufferCopy node_counts{nodes.run_items(run) - nodes.items.address,
                                        u64{run} * 16u + 8u, 8u};
      cb.copy_buffer(nodes.items.buffer, to, node_counts);
    }
  }
  if (lists) {
    for (u32 v = 0; v < views; ++v) {
      const gfx::BufferCopy listed{u64{v} * retest_stride(), u64{runs} * 16u + u64{v} * 4u, 4u};
      cb.copy_buffer(retest.buffer, to, listed);
    }
  }
}

void CullInstances::destroy(const gfx::Device& device) noexcept {
  // The census's sums, once, when a renderer that counted is destroyed (R188 stage 0): how a flight
  // reads them without a field in the frame record. `--log info` shows the lines.
  for (u32 kind = 0; kind < 3 && totals.frames > 0; ++kind) {
    ENGINE_LOG_INFO(log_renderer, "cull census", log::field("kind", kind),
                    log::field("frames", totals.frames), log::field("runs", totals.runs[kind]),
                    log::field("nodes_tested", totals.nodes_tested[kind]),
                    log::field("nodes_kept", totals.nodes_kept[kind]),
                    log::field("instances_tested", totals.instances_tested[kind]),
                    log::field("instances_kept", totals.instances_kept[kind]),
                    log::field("items", totals.items[kind]),
                    log::field("retest_listed", totals.retest_listed));
  }
  totals = SceneRenderer::CullCensus{};
  nodes.destroy(device);
  gfx::destroy_buffer(device, items);
  gfx::destroy_buffer(device, args);
  gfx::destroy_buffer(device, bounds);
  gfx::destroy_buffer(device, retest);
  gfx::destroy_buffer(device, retest_args);
  for (gfx::BufferResource& buffer : census)
    gfx::destroy_buffer(device, buffer);
  census.clear();
  census_frames.clear();
  capacity = 0;
  retest_capacity = 0;
  runs = 0;
  views = 0;
  bound_meshes = 0;
  bounded_table = 0;
  active = false;
  bounds_due = false;
  retest_on = false;
  census_on = false;
}

bool SceneRenderer::cull_node_guard(u32& failures, u32& checked) const noexcept {
  failures = checked = 0;
  return cull_instances_ != nullptr && cull_instances_->nodes.read_guard(failures, checked);
}

bool SceneRenderer::cull_census(CullCensus& out) const noexcept {
  out = CullCensus{};
  if (cull_instances_ == nullptr || cull_instances_->totals.frames == 0) return false;
  out = cull_instances_->totals;
  return true;
}

}  // namespace engine::renderer

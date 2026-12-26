// **The cluster structure cache's slots by size** (roadmap R268; docs/subsystems/renderer.md, "The
// cache's slots by size"; docs/experiments/cluster-cache-slots.md). What the load counts of the
// served clusters by the triangles each holds, what the driver reserves a slot at each bound, and,
// with `renderer.rt.cache_small_triangles`, the small class planned under the cache's ceiling; and
// the cache made larger while a scene that overflows it is drawn ("The cache grown from use"). Its
// own file so that the hub `gpu_scene.cpp` grows only by the calls.

#include <core/time/time.h>
#include <domain/gfx/acceleration.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/rt_capacity.h>

#include <algorithm>
#include <cstring>
#include <limits>
#include <renderer_log.h>
#include <span>
#include <string>

namespace engine::renderer {

namespace {

constexpr gfx::BufferUsage k_address =
    gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress;

}  // namespace

bool GpuScene::plan_rt_cache_classes(const gfx::ClusterSetLimits& limits, u64 large_bytes,
                                     u64 ceiling_bytes, u64 slot_ceiling, u64& first_slots,
                                     std::string* error) {
  rt_cache_small_slots_ = 0;
  rt_cache_small_stride_ = rt_cache_small_offset_ = 0;
  rt_cache_small_most_ = 0;
  rt_cache_small_limits = gfx::ClusterSetLimits{};
  const SceneData& data = *data_;
  const u32 small_most = rt_cache_small_triangles_tunable();
  // The served clusters by bin, and how many the small class would hold.
  u64 bins[k_rt_cache_class_bins] = {};
  u64 small = 0;
  u64 large = 0;
  const Vector<geometry::ClusterDesc>& lod_clusters = data.lod.mesh.clusters;
  for (u32 m = 0; m < rt_cache_base_.size(); ++m) {
    if (rt_cache_base_[m] == ~0u) continue;
    const geometry::ClusterMeshPart& part = data.parts[m];
    for (u32 c = 0; c < part.cluster_count; ++c) {
      const u32 count = lod_clusters[part.first_cluster + c].triangle_count;
      ++bins[rt_cache_class_bin(count)];
      if (small_most != 0 && count <= small_most) {
        ++small;
      } else {
        ++large;
      }
    }
  }
  // What the driver reserves a slot at each bound: what a class at that bound buys in slots a MiB
  // (a size query each, no allocation; 0 where the device refuses the limits).
  u64 bytes_at[k_rt_cache_class_bins - 1] = {};
  for (u32 b = 0; b + 1 < k_rt_cache_class_bins; ++b) {
    gfx::ClusterSetLimits at = limits;
    at.max_clusters = 1;
    at.max_triangles_per_cluster =
        std::min(k_rt_cache_class_bounds[b], limits.max_triangles_per_cluster);
    gfx::ClusterExplicitSizes sizes;
    if (gfx::cluster_explicit_sizes(*device_, at, sizes)) bytes_at[b] = sizes.structure_bytes;
  }
  ENGINE_LOG_INFO(log_renderer, "cluster structure cache by size", log::field("upto_32", bins[0]),
                  log::field("upto_48", bins[1]), log::field("upto_64", bins[2]),
                  log::field("upto_96", bins[3]), log::field("more", bins[4]),
                  log::field("bytes_32", bytes_at[0]), log::field("bytes_48", bytes_at[1]),
                  log::field("bytes_64", bytes_at[2]), log::field("bytes_96", bytes_at[3]),
                  log::field("bytes_most", large_bytes), log::field("small_triangles", small_most));
  // **One class** unless the tunable names a bound under the set's most and both classes have a
  // cluster: the cache before R268, `first_slots` as the caller sized it.
  if (small_most == 0 || small_most >= limits.max_triangles_per_cluster || small == 0 ||
      large == 0) {
    return true;
  }
  gfx::ClusterSetLimits small_limits = limits;
  small_limits.max_clusters = 1;
  small_limits.max_triangles_per_cluster = small_most;
  gfx::ClusterExplicitSizes one;
  if (!gfx::cluster_explicit_sizes(*device_, small_limits, one) || one.structure_bytes == 0) {
    if (error != nullptr) *error = "the driver gave no size for the cache's small slot class";
    return false;
  }
  const RtCacheClassPlan plan = rt_cache_class_plan(small, large, one.structure_bytes, large_bytes,
                                                    ceiling_bytes, slot_ceiling);
  if (plan.small_slots < 2 || plan.large_slots < 2) return true;  // one class after all
  small_limits.max_clusters = plan.small_slots;
  gfx::ClusterExplicitSizes sizes;
  if (!gfx::cluster_explicit_sizes(*device_, small_limits, sizes)) {
    if (error != nullptr) *error = "the driver gave no sizes for the cache's small slot class";
    return false;
  }
  rt_cache_small_limits = small_limits;
  rt_cache_small_clusters_ = small;  // what a growth shares its ceiling by
  rt_cache_large_clusters_ = large;
  rt_cache_small_slots_ = plan.small_slots;
  rt_cache_small_stride_ = sizes.structure_bytes;
  rt_cache_small_most_ = small_most;
  rt_cache_scratch_bytes_ = std::max(rt_cache_scratch_bytes_, sizes.scratch_bytes);
  first_slots = plan.large_slots;
  ENGINE_LOG_INFO(log_renderer, "cluster structure cache classes",
                  log::field("small_triangles", small_most), log::field("small_clusters", small),
                  log::field("large_clusters", large), log::field("small_slots", plan.small_slots),
                  log::field("small_slot_bytes", rt_cache_small_stride_),
                  log::field("large_slots", plan.large_slots),
                  log::field("large_slot_bytes", large_bytes));
  return true;
}

u64 GpuScene::rt_cache_small_tables_address(u32 slot) const noexcept {
  const RtCacheBuffers& c = rt_cache_buffers;
  if (rt_cache_small_slots_ == 0 || c.tables.address == 0) return 0;
  const u32 copy = slot % k_rt_cache_table_copies;
  return c.tables.address + u64{k_rt_cache_table_copies + copy} * sizeof(gfx::ClusterCacheTables);
}

// ---- the cache grown from use (R268; rt_step.h, `RtCacheStep`; rt_cache_growth.h; renderer.md,
// "The cache grown from use") ----

// **A larger cache's sizes**, by arithmetic from what the load asked the driver: the slots
// `ceiling_mib` holds, never more than both forms of every cached cluster, and with two classes
// shared between them by the load's need as the load shared its own ceiling (`rt_cache_class_plan`
// — so the shares follow the scene's population by size and not which class overflowed, which no
// counter says). False where that gives no slot more, or either class fewer — the frame that takes
// the new cache asks its own set for no more than it would have over the old one only while neither
// class has lost a slot — or where there is no cache.
bool GpuScene::rt_cache_step_inputs(u32 ceiling_mib, RtCacheStepInputs& out) const noexcept {
  out = RtCacheStepInputs{};
  if (!rt_cache() || rt_cache_stride_ == 0) return false;
  constexpr u64 k_most_slots = 0x7fffffffu;  // under a key's `k_cluster_cache_frame` bit
  const u64 ceiling_bytes = u64{ceiling_mib} * 1024 * 1024;
  const bool classed = rt_cache_small_slots_ != 0;
  u64 first_slots = 0;  // the first block's: every slot, or with two classes the large one's
  u64 small_slots = 0;
  if (classed) {
    const RtCacheClassPlan plan =
        rt_cache_class_plan(rt_cache_small_clusters_, rt_cache_large_clusters_,
                            rt_cache_small_stride_, rt_cache_stride_, ceiling_bytes, k_most_slots);
    first_slots = plan.large_slots;
    small_slots = plan.small_slots;
    if (first_slots < 2 || small_slots < 2) return false;
  } else {
    first_slots = std::min<u64>(
        {2 * u64{rt_cache_clusters_} + 1, ceiling_bytes / rt_cache_stride_, k_most_slots});
  }
  const u64 held = u64{rt_cache_slots_} + rt_cache_small_slots_;
  if (first_slots + small_slots <= held) return false;
  if (first_slots < rt_cache_slots_ || small_slots < rt_cache_small_slots_) return false;
  out.ceiling_mib = ceiling_mib;
  out.from_slots = static_cast<u32>(held);
  out.limits = rt_cache_limits;
  out.limits.max_clusters = static_cast<u32>(first_slots);
  out.small_limits = rt_cache_small_limits;
  out.small_limits.max_clusters = static_cast<u32>(small_slots);
  out.stride = rt_cache_stride_;
  out.small_stride = rt_cache_small_stride_;
  out.alignment = rt_cache_alignment;
  out.keys = static_cast<u32>(rt_cache_buffers.keys.size / sizeof(u32));
  out.scratch_bytes = rt_scratch.size;
  return true;
}

// **A larger cache, made**: any thread's, so nothing here is submitted (`upload_buffer` and
// `submit_immediate` share the device's one immediate pool and are the frame thread's) — the
// device-local buffers hold nothing until the frame that takes them records their first contents.
bool make_rt_cache_step(const gfx::Device& device, const RtCacheStepInputs& in, RtCacheStep& out,
                        std::string* error) {
  out = RtCacheStep{};
  out.inputs = in;
  const i64 started = time::monotonic_ns();
  const bool classed = in.small_limits.max_clusters != 0;
  const u32 classes = classed ? 2u : 1u;
  gfx::ClusterExplicitSizes sizes;
  if (!gfx::cluster_explicit_sizes(device, in.limits, sizes)) return false;
  out.build_scratch_bytes = sizes.scratch_bytes;
  // A slot's size and alignment are the set's most for one cluster, whatever the count: the cache
  // that is being replaced was laid out by the same two, and the frames' build uses its alignment.
  if (sizes.structure_bytes != in.stride || sizes.alignment != in.alignment) return false;
  gfx::ClusterSetLimits one = in.limits;
  one.max_clusters = 1;
  if (!gfx::cluster_explicit_sizes(device, one, sizes)) return false;
  u64 once_scratch_bytes = sizes.scratch_bytes;
  if (classed) {
    if (!gfx::cluster_explicit_sizes(device, in.small_limits, sizes)) return false;
    out.build_scratch_bytes = std::max(out.build_scratch_bytes, sizes.scratch_bytes);
    // And the small class's: its slots are laid out below by the size the load was told.
    if (sizes.structure_bytes != in.small_stride) return false;
    one = in.small_limits;
    one.max_clusters = 1;
    if (!gfx::cluster_explicit_sizes(device, one, sizes)) return false;
    once_scratch_bytes = std::max(once_scratch_bytes, sizes.scratch_bytes);
  }
  const u64 align = std::max(in.alignment, 1u);
  out.small_offset = (u64{in.limits.max_clusters} * in.stride + align - 1) / align * align;
  u64 slot_bytes = u64{in.limits.max_clusters} * in.stride;
  if (classed) slot_bytes = out.small_offset + u64{in.small_limits.max_clusters} * in.small_stride;
  const u64 all_slots = in.slots();
  constexpr gfx::BufferUsage k_filled = k_address | gfx::BufferUsage::TransferDst;
  constexpr gfx::BufferUsage k_built_from =
      k_address | gfx::BufferUsage::AccelerationBuildInput;  // a build reads it
  constexpr gfx::BufferUsage k_structures = k_address | gfx::BufferUsage::AccelerationStorage;
  bool ok =
      gfx::create_buffer(device, u64{in.keys} * sizeof(u32), k_filled, false, out.keys, error) &&
      gfx::create_buffer(device, all_slots * sizeof(u32), k_filled, false, out.owners, error) &&
      gfx::create_buffer(device, all_slots * sizeof(u32), k_filled, false, out.stamps, error) &&
      gfx::create_buffer(device, all_slots * sizeof(u32), k_address, false, out.free_list, error) &&
      gfx::create_buffer(device, all_slots * gfx::k_cluster_build_record_bytes, k_built_from, false,
                         out.miss_records, error) &&
      gfx::create_buffer(device, all_slots * sizeof(u64), k_built_from, false,
                         out.miss_destinations, error) &&
      gfx::create_buffer(device, u64{gfx::k_cluster_cache_scratch_words} * sizeof(u32) * classes,
                         k_filled | gfx::BufferUsage::AccelerationBuildInput, false, out.scratch,
                         error) &&
      gfx::create_buffer(device, u64{gfx::k_cluster_cache_args_words} * sizeof(u32) * classes,
                         k_filled | gfx::BufferUsage::Indirect, false, out.args, error) &&
      gfx::create_buffer(device, slot_bytes + align, k_structures, false, out.slots, error);
  if (ok && out.build_scratch_bytes > in.scratch_bytes)
    ok = gfx::create_scratch(device, out.build_scratch_bytes, out.build_scratch, error);
  // Slot 0's one triangle, inactive by its NaNs, as `create_rt_cache` builds it, from memory this
  // thread may write; its destinations are one a class.
  constexpr f32 k_nan = std::numeric_limits<f32>::quiet_NaN();
  const f32 positions[9] = {k_nan, 0.0f, 0.0f, k_nan, 1.0f, 0.0f, k_nan, 0.0f, 1.0f};
  const u8 indices[4] = {0, 1, 2, 0};
  ok = ok &&
       gfx::create_buffer(device, sizeof(positions), gfx::k_build_input_usage, true,
                          out.once_vertices, error) &&
       gfx::create_buffer(device, sizeof(indices), gfx::k_build_input_usage, true, out.once_indices,
                          error) &&
       gfx::create_buffer(device, gfx::k_cluster_build_record_bytes, k_built_from, true,
                          out.once_record, error) &&
       gfx::create_buffer(device, 2 * sizeof(u64), k_built_from, true, out.once_destinations,
                          error) &&
       gfx::create_scratch(device, once_scratch_bytes, out.once_scratch, error);
  if (!ok) {
    drop_rt_cache_step(device, out);
    return false;
  }
  std::memcpy(out.once_vertices.mapped, positions, sizeof(positions));
  std::memcpy(out.once_indices.mapped, indices, sizeof(indices));
  gfx::ClusterBuildInput zero;
  zero.cluster_id = gfx::k_cluster_cache_geometry;
  zero.triangle_count = 1;
  zero.vertex_count = 3;
  zero.vertices = out.once_vertices.address;
  zero.indices = out.once_indices.address;
  zero.opaque = true;
  gfx::write_cluster_build_records(std::span<const gfx::ClusterBuildInput>(&zero, 1),
                                   out.once_record.mapped);
  const u64 slot_base = (out.slots.address + align - 1) / align * align;
  const u64 bases[2] = {slot_base, slot_base + out.small_offset};
  std::memcpy(out.once_destinations.mapped, bases, sizeof(bases));
  out.made_ns = time::monotonic_ns() - started;
  return true;
}

void drop_rt_cache_step(const gfx::Device& device, RtCacheStep& step) noexcept {
  for (gfx::BufferResource* b :
       {&step.keys, &step.owners, &step.stamps, &step.free_list, &step.miss_records,
        &step.miss_destinations, &step.scratch, &step.args, &step.slots, &step.build_scratch,
        &step.once_vertices, &step.once_indices, &step.once_record, &step.once_destinations,
        &step.once_scratch})
    gfx::destroy_buffer(device, *b);
  step = RtCacheStep{};
}

// **And taken**, at the head of the frame `cb` is recording: every buffer a slot count sizes is
// swapped for the step's and the old one retired, for the frames in flight that read it — their
// copies of the cache's table name the old ones, and this frame writes its own
// (`rt_cache_tables_address`) — then the new ones' first contents and slot 0 are recorded. The
// frame's stamp, the bases, the references and the table are the same ones. False, with nothing
// changed, for a step made for another cache or for a build scratch smaller than this one needs
// (the chain's own step has moved it since): the caller drops it, and the frames ask again.
bool GpuScene::take_rt_cache_step(RtCacheStep& step, gfx::CommandList cb, RtRetired& retired) {
  const RtCacheStepInputs& in = step.inputs;
  retired.count = 0;
  if (!rt_cache() || in.from_slots != rt_cache_slots_ + rt_cache_small_slots_) return false;
  const bool new_scratch = rt_scratch.size < step.build_scratch_bytes;
  if (new_scratch && !step.build_scratch.buffer.valid()) return false;
  static_assert(RtRetired::k_buffers >= 16);  // nine of the cache's, the scratches, slot 0's
  const auto retire = [&retired](gfx::BufferResource& old) {
    if (old.buffer.valid()) retired.buffers[retired.count++] = old;
    old = gfx::BufferResource{};
  };
  RtCacheBuffers& c = rt_cache_buffers;
  const u64 cache_before = rt_cache_bytes_;
  const u64 scratch_before = rt_scratch.size;
  const auto swap = [&retire](gfx::BufferResource& held, gfx::BufferResource& made) {
    retire(held);
    held = made;
    made = gfx::BufferResource{};
  };
  swap(c.keys, step.keys);
  swap(c.owners, step.owners);
  swap(c.stamps, step.stamps);
  swap(c.free_list, step.free_list);
  swap(c.miss_records, step.miss_records);
  swap(c.miss_destinations, step.miss_destinations);
  swap(c.scratch, step.scratch);
  swap(c.args, step.args);
  swap(c.slots, step.slots);
  if (new_scratch) swap(rt_scratch, step.build_scratch);
  rt_cache_limits = in.limits;
  rt_cache_small_limits = in.small_limits;
  rt_cache_slots_ = in.limits.max_clusters;
  rt_cache_small_slots_ = in.small_limits.max_clusters;
  rt_cache_small_offset_ = step.small_offset;
  rt_cache_scratch_bytes_ = std::max(rt_cache_scratch_bytes_, step.build_scratch_bytes);
  rt_cache_ceiling_mib_ = in.ceiling_mib;
  const bool classed = rt_cache_small_slots_ != 0;
  if (classed) {  // where the small class's explicit build reads, as `create_rt_cache` says it
    rt_cache_small_records =
        c.miss_records.address + u64{rt_cache_slots_} * gfx::k_cluster_build_record_bytes;
    rt_cache_small_destinations = c.miss_destinations.address + u64{rt_cache_slots_} * sizeof(u64);
    rt_cache_first_count =
        c.scratch.address + u64{gfx::k_cluster_cache_scratch_assigned} * sizeof(u32);
    rt_cache_small_count =
        rt_cache_first_count + u64{gfx::k_cluster_cache_scratch_words} * sizeof(u32);
  }
  rt_cache_bytes_ = c.bases.size + c.keys.size + c.owners.size + c.stamps.size + c.free_list.size +
                    c.miss_records.size + c.miss_destinations.size + c.scratch.size + c.args.size +
                    c.slots.size + c.tables.size;
  rt_scene_bytes_ = rt_scene_bytes_ - cache_before + rt_cache_bytes_;
  rt_bytes_ = rt_bytes_ - cache_before - scratch_before + rt_cache_bytes_ + rt_scratch.size;

  // The first contents, what `create_rt_cache` uploads: every key empty, every slot free but each
  // class's slot 0 (ranges of `owners` that do not overlap, so no clear waits for another), the
  // stamps and the counters nothing, and every dispatch of the args block empty.
  const u64 first_words = u64{rt_cache_slots_} * sizeof(u32);
  cb.fill_buffer(c.keys.buffer, 0, u64{in.keys} * sizeof(u32), gfx::k_cluster_cache_empty);
  cb.fill_buffer(c.owners.buffer, 0, sizeof(u32), gfx::k_cluster_cache_claim);
  cb.fill_buffer(c.owners.buffer, sizeof(u32), first_words - sizeof(u32),
                 gfx::k_cluster_cache_empty);
  if (classed) {
    cb.fill_buffer(c.owners.buffer, first_words, sizeof(u32), gfx::k_cluster_cache_claim);
    cb.fill_buffer(c.owners.buffer, first_words + sizeof(u32),
                   u64{rt_cache_small_slots_ - 1} * sizeof(u32), gfx::k_cluster_cache_empty);
  }
  const u32 classes = classed ? 2u : 1u;
  cb.fill_buffer(c.stamps.buffer, 0, u64{in.slots()} * sizeof(u32), 0);
  cb.fill_buffer(c.scratch.buffer, 0,
                 u64{gfx::k_cluster_cache_scratch_words} * sizeof(u32) * classes, 0);
  u32 empty_args[2 * gfx::k_cluster_cache_args_words] = {};
  for (u32 k = 0; k < classes; ++k) {
    u32* const words = empty_args + k * gfx::k_cluster_cache_args_words;
    for (u32 w = 0; w + 2 < gfx::k_cluster_cache_args_pending; w += 3)
      words[w + 1] = words[w + 2] = 1u;
  }
  cb.update_buffer(c.args.buffer, 0, u64{gfx::k_cluster_cache_args_words} * sizeof(u32) * classes,
                   empty_args);
  gfx::transfer_barrier(cb, gfx::PipelineStage::AllCommands,
                        gfx::MemoryAccess::MemoryRead | gfx::MemoryAccess::MemoryWrite);
  // Slot 0, a class at a time: the two builds share a scratch of their own, which nothing else of
  // the frame touches.
  gfx::ClusterSetLimits single = rt_cache_limits;
  single.max_clusters = 1;
  for (u32 k = 0; k < classes; ++k) {
    if (k == 1) {
      single = rt_cache_small_limits;
      single.max_clusters = 1;
    }
    gfx::build_cluster_set_explicit(cb, single, step.once_record.address, 0,
                                    step.once_destinations.address + u64{k} * sizeof(u64),
                                    step.once_scratch, rt_cache_alignment);
    gfx::acceleration_build_barrier(
        cb, gfx::PipelineStage::AllCommands,
        gfx::MemoryAccess::MemoryRead | gfx::MemoryAccess::MemoryWrite);
  }
  // Read by this frame's commands alone: retired with what the step replaced.
  retire(step.once_vertices);
  retire(step.once_indices);
  retire(step.once_record);
  retire(step.once_destinations);
  retire(step.once_scratch);
  retire(step.build_scratch);  // made, and the scene's had grown past the need since
  step = RtCacheStep{};
  return true;
}

}  // namespace engine::renderer

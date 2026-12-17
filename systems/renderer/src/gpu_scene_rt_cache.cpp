// **The cluster structure cache's slots by size** (roadmap R268; docs/subsystems/renderer.md, "The
// cache's slots by size"; docs/experiments/cluster-cache-slots.md). What the load counts of the
// served clusters by the triangles each holds, what the driver reserves a slot at each bound, and,
// with `renderer.rt.cache_small_triangles`, the small class planned under the cache's ceiling. Its
// own file so that the hub `gpu_scene.cpp` grows only by the calls.

#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/rt_capacity.h>

#include <renderer_log.h>

#include <algorithm>

namespace engine::renderer {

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
    at.max_triangles_per_cluster = std::min(k_rt_cache_class_bounds[b],
                                            limits.max_triangles_per_cluster);
    gfx::ClusterExplicitSizes sizes;
    if (gfx::cluster_explicit_sizes(*device_, at, sizes)) bytes_at[b] = sizes.structure_bytes;
  }
  ENGINE_LOG_INFO(log_renderer, "cluster structure cache by size",
                  log::field("upto_32", bins[0]), log::field("upto_48", bins[1]),
                  log::field("upto_64", bins[2]), log::field("upto_96", bins[3]),
                  log::field("more", bins[4]), log::field("bytes_32", bytes_at[0]),
                  log::field("bytes_48", bytes_at[1]), log::field("bytes_64", bytes_at[2]),
                  log::field("bytes_96", bytes_at[3]), log::field("bytes_most", large_bytes),
                  log::field("small_triangles", small_most));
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
  const RtCacheClassPlan plan =
      rt_cache_class_plan(small, large, one.structure_bytes, large_bytes, ceiling_bytes,
                          slot_ceiling);
  if (plan.small_slots < 2 || plan.large_slots < 2) return true;  // one class after all
  small_limits.max_clusters = plan.small_slots;
  gfx::ClusterExplicitSizes sizes;
  if (!gfx::cluster_explicit_sizes(*device_, small_limits, sizes)) {
    if (error != nullptr) *error = "the driver gave no sizes for the cache's small slot class";
    return false;
  }
  rt_cache_small_limits = small_limits;
  rt_cache_small_slots_ = plan.small_slots;
  rt_cache_small_stride_ = sizes.structure_bytes;
  rt_cache_small_most_ = small_most;
  rt_cache_scratch_bytes_ = std::max(rt_cache_scratch_bytes_, sizes.scratch_bytes);
  first_slots = plan.large_slots;
  ENGINE_LOG_INFO(log_renderer, "cluster structure cache classes",
                  log::field("small_triangles", small_most), log::field("small_clusters", small),
                  log::field("large_clusters", large),
                  log::field("small_slots", plan.small_slots),
                  log::field("small_slot_bytes", rt_cache_small_stride_),
                  log::field("large_slots", plan.large_slots),
                  log::field("large_slot_bytes", large_bytes));
  return true;
}

u64 GpuScene::rt_cache_small_tables_address(u32 slot) const noexcept {
  const RtCacheBuffers& c = rt_cache_buffers;
  if (rt_cache_small_slots_ == 0 || c.tables.address == 0) return 0;
  const u32 copy = slot % k_rt_cache_table_copies;
  return c.tables.address +
         u64{k_rt_cache_table_copies + copy} * sizeof(gfx::ClusterCacheTables);
}

}  // namespace engine::renderer

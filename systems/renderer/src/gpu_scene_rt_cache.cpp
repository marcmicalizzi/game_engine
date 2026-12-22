// **The cluster structure cache's slots by size** (roadmap R268; docs/subsystems/renderer.md, "The
// cache's slots by size"; docs/experiments/cluster-cache-slots.md). What the load counts of the
// served clusters by the triangles each holds, what the driver reserves a slot at each bound, and,
// with `renderer.rt.cache_small_triangles`, the small class planned under the cache's ceiling. Its
// own file so that the hub `gpu_scene.cpp` grows only by the calls.

#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/rt_capacity.h>

#include <algorithm>
#include <memory>
#include <renderer_log.h>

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
  for (u32 m = 0; m < data.parts.size(); ++m) {  // the load's: a tile's have none yet (R434)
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
  // R434: a tile's clusters are not known by size until they come, so the slots asked for them are
  // divided as the load's clusters are (both forms of a cluster to a cluster here); 0 when off.
  const u32 keyed = rt_cache_tiles_ != nullptr ? rt_cache_tiles_->clusters() : 0u;
  const u64 tile_clusters =
      rt_cache_tile_slots(rt_cache_tile_mib_tunable(), keyed, large_bytes) / 2;
  const u64 tile_small = tile_clusters * small / (small + large);
  const RtCacheClassPlan plan =
      rt_cache_class_plan(small + tile_small, large + (tile_clusters - tile_small),
                          one.structure_bytes, large_bytes, ceiling_bytes, slot_ceiling);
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

bool GpuScene::rt_instance_servable(const gfx::InstanceDesc& instance) const noexcept {
  if (rt_cache_slots_ == 0 || instance.deform != gfx::k_invalid_deform) return false;
  if ((instance.flags & gfx::k_instance_static_rt) != 0) return false;
  // An untraced instance is served where its drawn entries are in the chain at all (R152).
  return (instance.flags & gfx::k_instance_untraced) == 0 || rt_untraced_drawn_;
}

bool GpuScene::rt_instance_cached(const gfx::InstanceDesc& instance) const noexcept {
  return rt_instance_servable(instance) && instance.mesh < rt_cache_base_.size() &&
         rt_cache_base_[instance.mesh] != ~0u;
}

// **Whether a frame needs the cache at all** (`rt_cache_instances()`; R106): the instances it would
// serve, over the instance table, whenever the table's deform words or flags change — at the
// cache's creation and with `policy_counts`, which every change of the instances runs — and never
// per frame. A dynamic scene's holes name the null mesh, past `rt_cache_base_`, and count as none.
void GpuScene::count_rt_cache_instances() noexcept {
  rt_cache_instances_ = 0;
  rt_cache_pairs_ = 0;
  RtCacheTiles* const tiles = rt_cache_tiles_.get();
  if (tiles != nullptr) tiles->forget_names();
  if (rt_cache_slots_ == 0) return;
  for (const gfx::InstanceDesc& instance : instance_table_) {
    if (!rt_instance_servable(instance)) continue;
    if (tiles != nullptr) tiles->name(instance.mesh, true);
    if (!rt_instance_cached(instance)) continue;
    ++rt_cache_instances_;
    rt_cache_pairs_ += part_of(instance.mesh).cluster_count;
  }
}

// ---- a tile's meshes (R434; rt_cache_tiles.h; renderer.md, "A tile's mesh in the cache") ----

// The mesh room's arena keyed after the load's clusters, and the table of bases grown to the
// room's meshes, each unserved until a mesh comes; how many clusters were keyed. With the switch
// off nothing here is made — `rt_cache_tiles_` stays null, which is what the frame, an admission, a
// retirement and a changed instance test — and the cache's buffers are the sizes the load's meshes
// alone give them.
u64 GpuScene::plan_rt_cache_tiles(u64 load_clusters) {
  rt_cache_tiles_.reset();
  const u32 asked_mib = rt_cache_tile_mib_tunable();
  if (asked_mib == 0 || mesh_room_.slots == 0 || mesh_room_.clusters == 0) return 0;
  const u32 clusters_keyed = rt_cache_tile_clusters(asked_mib, load_clusters, mesh_room_.clusters);
  if (clusters_keyed == 0) {
    ENGINE_LOG_WARN(log_renderer,
                    "the cluster structure cache has no keys left for tiles: their meshes are "
                    "built every frame",
                    log::field("asked_mib", asked_mib), log::field("load_clusters", load_clusters),
                    log::field("room_clusters", mesh_room_.clusters));
    return 0;
  }
  RtCacheTiles::Room room;
  room.first_mesh = mesh_room_.first_mesh;
  room.slots = mesh_room_.slots;
  room.first_cluster = mesh_cluster_base_;
  room.clusters = clusters_keyed;
  rt_cache_tiles_ = std::make_unique<RtCacheTiles>();
  rt_cache_tiles_->lay_out(room, static_cast<u32>(load_clusters));
  rt_cache_base_.resize(room.first_mesh + room.slots, ~0u);
  ENGINE_LOG_INFO(log_renderer, "cluster structure cache for tiles",
                  log::field("asked_mib", asked_mib), log::field("mesh_slots", room.slots),
                  log::field("clusters", clusters_keyed),
                  log::field("load_clusters", load_clusters));
  return clusters_keyed;
}

// A mesh of the room came, or is going, where the cache serves a tile's meshes (the caller's test).
// An instance may name the slot before its mesh is in and after it has gone, so the counts step by
// the instances that name it when the mesh does, and by the instance when it does
// (`policy_count`): either order gives what a recount finds.
void GpuScene::step_rt_cache_tile(u32 mesh, bool came) noexcept {
  RtCacheTiles& tiles = *rt_cache_tiles_;
  const geometry::ClusterMeshPart& part = part_of(mesh);
  const u32 named = tiles.named(mesh);
  if (came) {
    rt_cache_base_[mesh] = tiles.admit(mesh, part.first_cluster, part.cluster_count);
    if (rt_cache_base_[mesh] == ~0u) return;  // no cluster, or more than a cached mesh may have
    rt_cache_instances_ += named;
    rt_cache_pairs_ += u64{named} * part.cluster_count;
    return;
  }
  if (rt_cache_base_[mesh] == ~0u) return;
  rt_cache_instances_ -= named;
  rt_cache_pairs_ -= u64{named} * part.cluster_count;
  rt_cache_base_[mesh] = ~0u;
  tiles.retire(mesh, part.first_cluster, part.cluster_count);
}

}  // namespace engine::renderer

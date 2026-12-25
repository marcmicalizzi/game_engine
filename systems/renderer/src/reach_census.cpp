// What a frame reaches (reach_census.h; W430): the scene's tables, the counter and the summary's
// block. The frame's own lists and rays are read in reach_rays.cpp.
#include <systems/renderer/reach_census.h>

#include <foundation/tunables/tunables.h>

#include <algorithm>
#include <utility>

namespace engine::renderer {

namespace {

tunables::Bool census_reach{"renderer.rt.census_reach", false,
                            "In engine-view --census's second pass, count the clusters every frame "
                            "drew, kept only as casters and hit with a ray, by mesh and by the "
                            "page each would be in, for the summary's reach block (W430); off, "
                            "the default, builds, traces and reads nothing"};

bool fail(std::string* error, std::string message) {
  if (error != nullptr) *error = std::move(message);
  return false;
}

void tally(ReachSum (&sums)[k_reach_classes], u32 bits, u64 bytes) noexcept {
  for (u32 c = 0; c < k_reach_classes; ++c) {
    if (!reach_in_class(bits, static_cast<ReachClass>(c))) continue;
    ++sums[c].count;
    sums[c].bytes += bytes;
  }
}

// `values`, or null where the class needs rays and no frame traced any.
JsonValue class_value(u32 c, bool rays, JsonValue values) {
  if (!rays && reach_class_needs_rays(static_cast<ReachClass>(c))) return JsonValue{};
  return values;
}

JsonValue sum_json(const ReachSum& sum) {
  JsonValue out = JsonValue::object();
  out.set("count", JsonValue(sum.count));
  out.set("bytes", JsonValue(sum.bytes));
  return out;
}

// One set of classes by name, each its clusters, its pages and its meshes.
JsonValue count_json(const ReachCount& count, bool rays) {
  JsonValue out = JsonValue::object();
  for (u32 c = 0; c < k_reach_classes; ++c) {
    JsonValue one = JsonValue::object();
    one.set("clusters", sum_json(count.clusters[c]));
    one.set("pages", sum_json(count.pages[c]));
    one.set("meshes", sum_json(count.meshes[c]));
    out.set(reach_class_name(static_cast<ReachClass>(c)), class_value(c, rays, std::move(one)));
  }
  return out;
}

}  // namespace

bool census_reach_tunable() noexcept { return census_reach.get(); }

const char* reach_class_name(ReachClass c) noexcept {
  switch (c) {
    case ReachClass::drawn: return "drawn";
    case ReachClass::caster_only: return "caster_only";
    case ReachClass::caster_only_unhit: return "caster_only_unhit";
    case ReachClass::hit: return "hit";
    case ReachClass::hit_unlisted: return "hit_unlisted";
    case ReachClass::hit_camera: return "hit_camera";
    case ReachClass::hit_shadow: return "hit_shadow";
    case ReachClass::hit_bounce: return "hit_bounce";
  }
  return "";
}

bool reach_class_needs_rays(ReachClass c) noexcept {
  return c != ReachClass::drawn && c != ReachClass::caster_only;
}

bool reach_in_class(u32 bits, ReachClass c) noexcept {
  const bool drawn = (bits & k_reach_drawn) != 0;
  const bool listed = (bits & k_reach_listed) != 0;
  const bool hit = (bits & k_reach_hit) != 0;
  switch (c) {
    case ReachClass::drawn: return drawn;
    case ReachClass::caster_only: return listed && !drawn;
    case ReachClass::caster_only_unhit: return listed && !drawn && !hit;
    case ReachClass::hit: return hit;
    case ReachClass::hit_unlisted: return hit && !listed;
    case ReachClass::hit_camera: return (bits & k_reach_ray_camera) != 0;
    case ReachClass::hit_shadow: return (bits & k_reach_ray_shadow) != 0;
    case ReachClass::hit_bounce: return (bits & k_reach_ray_bounce) != 0;
  }
  return false;
}

u32 reach_cluster_bytes(u32 vertices, u32 triangles, bool chain) noexcept {
  const u32 fixed = static_cast<u32>(sizeof(geometry::ClusterDesc) +
                                     sizeof(geometry::ClusterLodDesc) + sizeof(u32));
  const u32 drawn = fixed + vertices * 14u + triangles * 4u;
  return chain ? drawn + vertices * 12u + triangles * 3u : drawn;
}

bool build_reach_tables(const geometry::ClusterLodMesh& lod,
                        std::span<const geometry::ClusterMeshPart> parts,
                        const geometry::ClusterPages& pages, bool chain, ReachTables& out,
                        std::string* error) {
  out = ReachTables{};
  const u32 count = lod.lod.size();
  if (lod.mesh.clusters.size() != count)
    return fail(error, "the reach census: the scene's LOD table does not match its clusters");
  const u32 mesh_count = static_cast<u32>(parts.size());
  out.chain = chain;
  out.streamed = !pages.pages.empty();
  const geometry::ClusterPagesOptions layout;  // the content build's own page size
  out.page_target = out.streamed ? pages.page_bytes_target : layout.page_bytes;
  out.mesh_of_cluster.resize(count, k_reach_none);
  out.page_of_cluster.resize(count, k_reach_none);
  out.bytes_of_cluster.resize(count, 0u);
  out.level_of_cluster.resize(count, u8{0});
  out.bytes_of_mesh.resize(mesh_count, u64{0});
  out.clusters_of_mesh.resize(mesh_count, 0u);
  out.pages_of_mesh.resize(mesh_count, 0u);
  Vector<u32> layout_bytes(count);  // what the layout counts: the streams a page holds
  for (u32 c = 0; c < count; ++c) {
    const geometry::ClusterDesc& desc = lod.mesh.clusters[c];
    out.bytes_of_cluster[c] = reach_cluster_bytes(desc.vertex_count, desc.triangle_count, chain);
    layout_bytes[c] = reach_cluster_bytes(desc.vertex_count, desc.triangle_count, false) -
                      static_cast<u32>(sizeof(u32));  // a page's count leaves the material out
    out.level_of_cluster[c] = static_cast<u8>(std::min(lod.lod[c].level, k_reach_levels - 1));
  }
  if (out.streamed) {
    for (u32 p = 0; p < pages.pages.size(); ++p) {
      const geometry::ClusterPageDesc& page = pages.pages[p];
      if (u64{page.first_cluster} + page.cluster_count > count)
        return fail(error, "the reach census: a page names clusters past the scene's");
      for (u32 k = 0; k < page.cluster_count; ++k)
        out.page_of_cluster[page.first_cluster + k] = p;
    }
  }
  u32 page_total = out.streamed ? pages.pages.size() : 0u;
  Vector<u32> page_of;
  for (u32 m = 0; m < mesh_count; ++m) {
    const geometry::ClusterMeshPart& part = parts[m];
    if (u64{part.first_cluster} + part.cluster_count > count)
      return fail(error, "the reach census: a mesh names clusters past the scene's");
    out.clusters_of_mesh[m] = part.cluster_count;
    for (u32 k = 0; k < part.cluster_count; ++k) {
      out.mesh_of_cluster[part.first_cluster + k] = m;
      out.bytes_of_mesh[m] += out.bytes_of_cluster[part.first_cluster + k];
    }
    if (out.streamed) {
      out.pages_of_mesh[m] = part.page_count;
      continue;
    }
    if (part.cluster_count == 0) continue;
    u32 page_count = 0;
    if (!geometry::partition_cluster_pages(
            std::span<const geometry::ClusterLodDesc>(lod.lod.data() + part.first_cluster,
                                                      part.cluster_count),
            std::span<const u32>(layout_bytes.data() + part.first_cluster, part.cluster_count),
            layout, page_of, page_count)) {
      ++out.meshes_unpaged;
      continue;
    }
    for (u32 k = 0; k < part.cluster_count; ++k)
      out.page_of_cluster[part.first_cluster + k] = page_total + page_of[k];
    out.pages_of_mesh[m] = page_count;
    page_total += page_count;
  }
  out.mesh_of_page.resize(page_total, k_reach_none);
  out.bytes_of_page.resize(page_total, u64{0});
  for (u32 c = 0; c < count; ++c) {
    const u32 page = out.page_of_cluster[c];
    if (page == k_reach_none) continue;
    out.bytes_of_page[page] += out.bytes_of_cluster[c];
    out.mesh_of_page[page] = out.mesh_of_cluster[c];
  }
  return true;
}

void ReachCounter::reset(ReachTables&& tables, u32 device_clusters) {
  tables_ = std::move(tables);
  const u32 clusters = tables_.mesh_of_cluster.size();
  const u32 pages = tables_.bytes_of_page.size();
  const u32 meshes = tables_.bytes_of_mesh.size();
  const u32 slots = std::max(clusters, device_clusters);
  now_.assign(slots, u8{0});
  now_pages_.assign(pages, u8{0});
  now_meshes_.assign(meshes, u8{0});
  walk_.assign(clusters, u8{0});
  walk_pages_.assign(pages, u8{0});
  walk_meshes_.assign(meshes, u8{0});
  // Each list holds a slot once, so its room is the slots'.
  touched_.clear();
  touched_.reserve(slots);
  touched_pages_.clear();
  touched_pages_.reserve(pages);
  touched_meshes_.clear();
  touched_meshes_.reserve(meshes);
  kept_.clear();
  kept_.reserve(k_reach_frames_kept);
  frame_ = ReachFrame{};
  frames_ = 0;
  frames_with_rays_ = 0;
}

void ReachCounter::begin_frame() noexcept {
  for (const u32 c : touched_)
    now_[c] = 0;
  for (const u32 p : touched_pages_)
    now_pages_[p] = 0;
  for (const u32 m : touched_meshes_)
    now_meshes_[m] = 0;
  touched_.clear();
  touched_pages_.clear();
  touched_meshes_.clear();
  frame_ = ReachFrame{};
}

void ReachCounter::mark(u32 cluster, u32 bits) noexcept {
  if (cluster >= now_.size()) return;  // `reset` sized the slots by the device's own array
  if (now_[cluster] == 0) touched_.push_back(cluster);
  now_[cluster] = static_cast<u8>(now_[cluster] | bits);
}

void ReachCounter::add(std::span<const u32> entries, u32 kind) noexcept {
  const u64 count = entries.size() / 2;
  if (kind == k_reach_drawn) frame_.drawn_entries += count;
  if (kind == k_reach_caster) frame_.caster_entries += count;
  if (kind == k_reach_cascade) frame_.cascade_entries += count;
  for (u64 e = 0; e < count; ++e)
    mark(entries[e * 2 + 1], kind);
}

void ReachCounter::add_marks(std::span<const u32> marks) noexcept {
  frame_.rays = true;
  const u32 count = static_cast<u32>(marks.size());
  for (u32 c = 0; c < count; ++c) {
    const u32 bits = (marks[c] << k_reach_ray_shift) & k_reach_hit;
    if (bits != 0) mark(c, bits);
  }
}

const ReachFrame& ReachCounter::end_frame() noexcept {
  const u32 clusters = tables_.mesh_of_cluster.size();
  for (const u32 c : touched_) {
    const u32 bits = now_[c];
    if (c >= clusters) {
      for (u32 k = 0; k < k_reach_classes; ++k)
        frame_.outside[k] += reach_in_class(bits, static_cast<ReachClass>(k)) ? 1u : 0u;
      continue;
    }
    tally(frame_.reach.clusters, bits, tables_.bytes_of_cluster[c]);
    walk_[c] = static_cast<u8>(walk_[c] | bits);
    const u32 page = tables_.page_of_cluster[c];
    if (page != k_reach_none) {
      if (now_pages_[page] == 0) touched_pages_.push_back(page);
      now_pages_[page] = static_cast<u8>(now_pages_[page] | bits);
    }
    const u32 mesh = tables_.mesh_of_cluster[c];
    if (mesh != k_reach_none) {
      if (now_meshes_[mesh] == 0) touched_meshes_.push_back(mesh);
      now_meshes_[mesh] = static_cast<u8>(now_meshes_[mesh] | bits);
    }
  }
  for (const u32 p : touched_pages_) {
    tally(frame_.reach.pages, now_pages_[p], tables_.bytes_of_page[p]);
    walk_pages_[p] = static_cast<u8>(walk_pages_[p] | now_pages_[p]);
  }
  for (const u32 m : touched_meshes_) {
    tally(frame_.reach.meshes, now_meshes_[m], tables_.bytes_of_mesh[m]);
    walk_meshes_[m] = static_cast<u8>(walk_meshes_[m] | now_meshes_[m]);
  }
  ++frames_;
  if (frame_.rays) ++frames_with_rays_;
  if (kept_.size() < k_reach_frames_kept) kept_.push_back(frame_);
  return frame_;
}

ReachCount ReachCounter::walk() const noexcept {
  ReachCount out;
  for (u32 c = 0; c < walk_.size(); ++c)
    tally(out.clusters, walk_[c], tables_.bytes_of_cluster[c]);
  for (u32 p = 0; p < walk_pages_.size(); ++p)
    tally(out.pages, walk_pages_[p], tables_.bytes_of_page[p]);
  for (u32 m = 0; m < walk_meshes_.size(); ++m)
    tally(out.meshes, walk_meshes_[m], tables_.bytes_of_mesh[m]);
  return out;
}

namespace {

// The most of each class any kept frame reached: the working set a place or a walk asks at once.
ReachCount most_of(std::span<const ReachFrame> frames) noexcept {
  ReachCount out;
  const auto raise = [](ReachSum& most, const ReachSum& one) {
    most.count = std::max(most.count, one.count);
    most.bytes = std::max(most.bytes, one.bytes);
  };
  for (const ReachFrame& frame : frames) {
    for (u32 c = 0; c < k_reach_classes; ++c) {
      raise(out.clusters[c], frame.reach.clusters[c]);
      raise(out.pages[c], frame.reach.pages[c]);
      raise(out.meshes[c], frame.reach.meshes[c]);
    }
  }
  return out;
}

JsonValue tables_json(const ReachTables& t) {
  u64 bytes = 0;
  for (const u32 b : t.bytes_of_cluster)
    bytes += b;
  JsonValue out = JsonValue::object();
  out.set("clusters", JsonValue(t.bytes_of_cluster.size()));
  out.set("pages", JsonValue(t.bytes_of_page.size()));
  out.set("meshes", JsonValue(t.bytes_of_mesh.size()));
  out.set("bytes", JsonValue(bytes));
  out.set("page_target", JsonValue(t.page_target));
  out.set("page_table", JsonValue(t.streamed ? "scene" : "computed"));
  out.set("builder_bytes", JsonValue(t.chain));
  out.set("meshes_unpaged", JsonValue(t.meshes_unpaged));
  return out;
}

// The walk's clusters by DAG level, a row a class, level 0 the finest.
JsonValue levels_json(const ReachCounter& counter, bool rays) {
  u64 levels[k_reach_classes][k_reach_levels] = {};
  const std::span<const u8> walk = counter.walk_clusters();
  const ReachTables& t = counter.tables();
  for (u32 c = 0; c < t.level_of_cluster.size(); ++c) {
    for (u32 k = 0; k < k_reach_classes; ++k)
      levels[k][t.level_of_cluster[c]] +=
          reach_in_class(walk[c], static_cast<ReachClass>(k)) ? 1u : 0u;
  }
  JsonValue out = JsonValue::object();
  for (u32 k = 0; k < k_reach_classes; ++k) {
    JsonValue row = JsonValue::array();
    for (u32 l = 0; l < k_reach_levels; ++l)
      row.push_back(JsonValue(levels[k][l]));
    out.set(reach_class_name(static_cast<ReachClass>(k)), class_value(k, rays, std::move(row)));
  }
  return out;
}

// The walk's meshes that were reached, each class `[clusters, cluster_bytes, pages, page_bytes]`.
JsonValue by_mesh_json(const ReachCounter& counter, bool rays) {
  const ReachTables& t = counter.tables();
  struct Row {
    ReachSum clusters[k_reach_classes];
    ReachSum pages[k_reach_classes];
  };
  Vector<Row> rows(t.bytes_of_mesh.size());
  const std::span<const u8> clusters = counter.walk_clusters();
  for (u32 c = 0; c < t.mesh_of_cluster.size(); ++c) {
    if (clusters[c] != 0 && t.mesh_of_cluster[c] != k_reach_none)
      tally(rows[t.mesh_of_cluster[c]].clusters, clusters[c], t.bytes_of_cluster[c]);
  }
  const std::span<const u8> pages = counter.walk_pages();
  for (u32 p = 0; p < t.mesh_of_page.size(); ++p) {
    if (pages[p] != 0 && t.mesh_of_page[p] != k_reach_none)
      tally(rows[t.mesh_of_page[p]].pages, pages[p], t.bytes_of_page[p]);
  }
  const std::span<const u8> meshes = counter.walk_meshes();
  JsonValue out = JsonValue::array();
  for (u32 m = 0; m < rows.size(); ++m) {
    if (meshes[m] == 0) continue;
    JsonValue row = JsonValue::object();
    row.set("mesh", JsonValue(m));
    row.set("clusters", JsonValue(t.clusters_of_mesh[m]));
    row.set("pages", JsonValue(t.pages_of_mesh[m]));
    row.set("bytes", JsonValue(t.bytes_of_mesh[m]));
    for (u32 k = 0; k < k_reach_classes; ++k) {
      JsonValue cells = JsonValue::array();
      cells.push_back(JsonValue(rows[m].clusters[k].count));
      cells.push_back(JsonValue(rows[m].clusters[k].bytes));
      cells.push_back(JsonValue(rows[m].pages[k].count));
      cells.push_back(JsonValue(rows[m].pages[k].bytes));
      row.set(reach_class_name(static_cast<ReachClass>(k)), class_value(k, rays, std::move(cells)));
    }
    out.push_back(std::move(row));
  }
  return out;
}

// One frame, its classes in the same four cells.
JsonValue frame_json(const ReachFrame& frame, u32 index) {
  JsonValue out = JsonValue::object();
  out.set("frame", JsonValue(index));
  out.set("drawn_entries", JsonValue(frame.drawn_entries));
  out.set("caster_entries", JsonValue(frame.caster_entries));
  out.set("cascade_entries", JsonValue(frame.cascade_entries));
  JsonValue outside = JsonValue::object();
  for (u32 k = 0; k < k_reach_classes; ++k) {
    const char* const name = reach_class_name(static_cast<ReachClass>(k));
    JsonValue cells = JsonValue::array();
    cells.push_back(JsonValue(frame.reach.clusters[k].count));
    cells.push_back(JsonValue(frame.reach.clusters[k].bytes));
    cells.push_back(JsonValue(frame.reach.pages[k].count));
    cells.push_back(JsonValue(frame.reach.pages[k].bytes));
    out.set(name, class_value(k, frame.rays, std::move(cells)));
    outside.set(name, class_value(k, frame.rays, JsonValue(frame.outside[k])));
  }
  out.set("outside", std::move(outside));
  return out;
}

}  // namespace

JsonValue reach_summary(const ReachCounter& counter, u32 views) {
  if (counter.frames() == 0) return JsonValue{};
  const bool rays = counter.frames_with_rays() > 0;
  JsonValue out = JsonValue::object();
  out.set("frames", JsonValue(counter.frames()));
  out.set("frames_with_rays", JsonValue(counter.frames_with_rays()));
  out.set("views", JsonValue(views));
  out.set("scene", tables_json(counter.tables()));
  out.set("walk", count_json(counter.walk(), rays));
  out.set("most", count_json(most_of(counter.kept()), rays));
  out.set("levels", levels_json(counter, rays));
  JsonValue columns = JsonValue::array();
  for (const char* const name : {"clusters", "cluster_bytes", "pages", "page_bytes"})
    columns.push_back(JsonValue(name));
  out.set("columns", std::move(columns));  // of `by_mesh`' and `by_frame`'s cells
  out.set("by_mesh", by_mesh_json(counter, rays));
  JsonValue by_frame = JsonValue::array();
  const std::span<const ReachFrame> kept = counter.kept();
  for (u32 f = 0; f < static_cast<u32>(kept.size()); ++f)
    by_frame.push_back(frame_json(kept[f], f));
  out.set("by_frame", std::move(by_frame));
  out.set("frames_not_kept", JsonValue(counter.frames() - kept.size()));
  return out;
}

}  // namespace engine::renderer

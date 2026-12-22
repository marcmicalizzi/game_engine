// What the frame's ray tracing chain builds for what owns no pixel (coverage_census.h; R417).
#include <systems/renderer/coverage_census.h>

#include <systems/renderer/capture.h>
#include <systems/renderer/flythrough.h>
#include <systems/renderer/gpu_scene.h>

#include <foundation/tunables/tunables.h>

#include <algorithm>
#include <renderer_log.h>

namespace engine::renderer {

namespace {

tunables::Bool census_coverage{"renderer.rt.census_coverage", false,
                               "In engine-view --census's second pass, read every frame's ids and "
                               "count its visible and caster entries by whether their pair or "
                               "their instance owns a pixel, by what the ray tracing chain does "
                               "with them and by ring, for the summary's coverage block (R417); "
                               "off, the default, reads and counts nothing"};

u64 pair_key(u32 instance, u32 cluster) noexcept { return u64{instance} << 32 | cluster; }

bool holds(const Vector<u64>& sorted, u64 key) noexcept {
  return std::binary_search(sorted.begin(), sorted.end(), key);
}

void sort_unique(Vector<u64>& v) {
  std::sort(v.begin(), v.end());
  const auto end = std::unique(v.begin(), v.end());
  v.resize(static_cast<u32>(end - v.begin()));
}

}  // namespace

bool census_coverage_tunable() noexcept { return census_coverage.get(); }

void CoverageTally::add(const CoverageTally& other) noexcept {
  for (u32 c = 0; c < k_cells; ++c) {
    cells[c].entries += other.cells[c].entries;
    cells[c].triangles += other.cells[c].triangles;
  }
  frames += other.frames;
  pixels += other.pixels;
  pixels_covered += other.pixels_covered;
  instances_listed += other.instances_listed;
  instances_seen += other.instances_seen;
  unknown_cluster_entries += other.unknown_cluster_entries;
  casters_named += other.casters_named;
  unlisted_pairs += other.unlisted_pairs;
  unlisted_pixels += other.unlisted_pixels;
  if (other.unlisted_named_count > 0) {  // the latest frame's names
    unlisted_named_count = other.unlisted_named_count;
    for (u32 i = 0; i < k_coverage_unlisted_named; ++i)
      unlisted_named[i] = other.unlisted_named[i];
  }
  newly_seen_instances += other.newly_seen_instances;
  newly_seen_entries += other.newly_seen_entries;
  newly_seen_triangles += other.newly_seen_triangles;
  frames_compared += other.frames_compared;
}

CoverageCell CoverageTally::total(u32 caster, u32 visibility) const noexcept {
  CoverageCell sum;
  for (u32 r = 0; r < k_coverage_ranks; ++r) {
    for (u32 k = 0; k < k_coverage_kinds; ++k) {
      const CoverageCell& c = cells[cell(caster, visibility, r, k)];
      sum.entries += c.entries;
      sum.triangles += c.triangles;
    }
  }
  return sum;
}

void CoverageCounter::restart() noexcept {
  // The frame numbers start again from 1, so nothing remembered may equal one to come.
  seen_at_.assign(seen_at_.size(), 0u);
  listed_at_.assign(listed_at_.size(), 0u);
  new_at_.assign(new_at_.size(), 0u);
  counted_ = 0;
}

void CoverageCounter::count(const CoverageFrame& frame, CoverageTally& out) {
  const u32 now = ++counted_;
  const u32 last = now - 1;  // 0: no frame before this one to compare with
  out.frames += 1;
  if (last != 0) out.frames_compared += 1;
  // Every instance an entry or an id names gets a slot; the slots grow and are kept.
  u32 instance_end = 0;
  for (u32 e = 0; e + 1 < frame.drawn.size(); e += 2)
    instance_end = std::max(instance_end, frame.drawn[e] + 1u);
  for (u32 e = 0; e + 1 < frame.casters.size(); e += 2)
    instance_end = std::max(instance_end, frame.casters[e] + 1u);
  const u32 pixels = static_cast<u32>(frame.ids.size() / k_id_words);
  for (u32 p = 0; p < pixels; ++p) {
    const u32 instance = frame.ids[u64{p} * k_id_words];
    if (instance != k_no_id) instance_end = std::max(instance_end, instance + 1u);
  }
  if (seen_at_.size() < instance_end) seen_at_.resize(instance_end, 0u);
  if (listed_at_.size() < instance_end) listed_at_.resize(instance_end, 0u);
  if (new_at_.size() < instance_end) new_at_.resize(instance_end, 0u);

  // The drawn entries' pairs, for an id naming a pair the list does not hold.
  listed_.clear();
  for (u32 e = 0; e + 1 < frame.drawn.size(); e += 2)
    listed_.push_back(pair_key(frame.drawn[e], frame.drawn[e + 1]));
  sort_unique(listed_);

  // The ids, once: a run of equal pairs along a row is one pair (neighbouring pixels mostly name
  // the same one), so the sort below is over runs, not pixels.
  seen_pairs_.clear();
  u64 run_key = 0;
  u64 run_pixels = 0;
  const auto close_run = [&] {
    if (run_pixels == 0) return;
    seen_pairs_.push_back(run_key);
    if (!holds(listed_, run_key)) out.unlisted_pixels += run_pixels;
    run_pixels = 0;
  };
  for (u32 p = 0; p < pixels; ++p) {
    const u32 instance = frame.ids[u64{p} * k_id_words];
    if (instance == k_no_id) {
      close_run();
      continue;
    }
    ++out.pixels_covered;
    if (seen_at_[instance] != now) {
      // First pixel of this instance this frame: newly seen when there was a last frame and the
      // instance owned no pixel of it.
      if (last != 0 && seen_at_[instance] != last) {
        new_at_[instance] = now;
        ++out.newly_seen_instances;
      }
      seen_at_[instance] = now;
      ++out.instances_seen;
    }
    const u64 key = pair_key(instance, frame.ids[u64{p} * k_id_words + 1]);
    if (run_pixels > 0 && key == run_key) {
      ++run_pixels;
      continue;
    }
    close_run();
    run_key = key;
    run_pixels = 1;
  }
  close_run();
  out.pixels += pixels;
  sort_unique(seen_pairs_);
  u32 named = 0;
  for (const u64 key : seen_pairs_) {
    if (holds(listed_, key)) continue;
    ++out.unlisted_pairs;
    if (named < k_coverage_unlisted_named) out.unlisted_named[named++] = key;
  }
  if (named > 0) out.unlisted_named_count = named;

  // Every entry, drawn then casters, into its cell.
  const auto tally = [&](std::span<const u32> entries, u32 caster) {
    for (u32 e = 0; e + 1 < entries.size(); e += 2) {
      const u32 instance = entries[e];
      const u32 cluster = entries[e + 1];
      u32 triangles = 0;
      if (cluster < frame.cluster_triangles.size()) {
        triangles = frame.cluster_triangles[cluster];
      } else {
        ++out.unknown_cluster_entries;
      }
      const u8 kind = instance < frame.instance_kind.size() ? frame.instance_kind[instance]
                                                            : k_coverage_kind_unknown;
      const u8 rank = instance < frame.instance_rank.size() ? frame.instance_rank[instance]
                                                            : u8{0};
      const bool instance_seen = seen_at_[instance] == now;
      const bool pair_named = instance_seen && holds(seen_pairs_, pair_key(instance, cluster));
      u32 visibility = k_coverage_instance_unseen;
      if (instance_seen) {
        // A caster is drawn by nothing, so it is never "pair seen"; named, it is counted apart.
        visibility = pair_named && caster == 0 ? k_coverage_pair_seen : k_coverage_pair_unseen;
        if (pair_named && caster != 0) ++out.casters_named;
      }
      const u32 rank_index = std::min<u32>(rank, k_coverage_ranks - 1);
      const u32 kind_index = std::min<u32>(kind, k_coverage_kind_unknown);
      CoverageCell& cell = out.cells[CoverageTally::cell(caster, visibility, rank_index, kind_index)];
      ++cell.entries;
      cell.triangles += triangles;
      if (listed_at_[instance] != now) {
        listed_at_[instance] = now;
        ++out.instances_listed;
      }
      if (new_at_[instance] == now) {
        ++out.newly_seen_entries;
        out.newly_seen_triangles += triangles;
      }
    }
  };
  tally(frame.drawn, 0);
  tally(frame.casters, 1);
}

// The summary's block (coverage_census.h): sums over the counted frames, the cells that hold
// anything as rows, and the class totals a reader takes first.
JsonValue coverage_summary(const CoverageTally& t, u32 views) {
  if (t.frames == 0) return JsonValue{};
  static constexpr const char* k_class_names[k_coverage_classes] = {"pair_seen", "pair_unseen",
                                                                     "instance_unseen"};
  JsonValue out = JsonValue::object();
  out.set("frames", JsonValue(t.frames));
  out.set("views", JsonValue(static_cast<u64>(views)));
  out.set("pixels", JsonValue(t.pixels));
  out.set("pixels_covered", JsonValue(t.pixels_covered));
  out.set("instances_listed", JsonValue(t.instances_listed));
  out.set("instances_seen", JsonValue(t.instances_seen));
  for (u32 caster = 0; caster < 2; ++caster) {
    JsonValue totals = JsonValue::object();
    for (u32 v = 0; v < k_coverage_classes; ++v) {
      const CoverageCell sum = t.total(caster, v);
      JsonValue cell = JsonValue::object();
      cell.set("entries", JsonValue(sum.entries));
      cell.set("triangles", JsonValue(sum.triangles));
      totals.set(k_class_names[v], std::move(cell));
    }
    out.set(caster == 0 ? "drawn" : "casters", std::move(totals));
  }
  JsonValue rows = JsonValue::array();
  for (u32 caster = 0; caster < 2; ++caster) {
    for (u32 v = 0; v < k_coverage_classes; ++v) {
      for (u32 r = 0; r < k_coverage_ranks; ++r) {
        for (u32 k = 0; k < k_coverage_kinds; ++k) {
          const CoverageCell& c = t.cells[CoverageTally::cell(caster, v, r, k)];
          if (c.entries == 0) continue;
          JsonValue row = JsonValue::object();
          row.set("caster", JsonValue(caster != 0));
          row.set("class", JsonValue(k_class_names[v]));
          row.set("rank", JsonValue(static_cast<u64>(r)));
          row.set("kind", JsonValue(static_cast<u64>(k)));
          row.set("entries", JsonValue(c.entries));
          row.set("triangles", JsonValue(c.triangles));
          rows.push_back(std::move(row));
        }
      }
    }
  }
  out.set("rows", std::move(rows));
  JsonValue newly = JsonValue::object();
  newly.set("frames_compared", JsonValue(t.frames_compared));
  newly.set("frame_gap", JsonValue(u64{1}));  // consecutive counted frames of the census's path
  newly.set("instances", JsonValue(t.newly_seen_instances));
  newly.set("entries", JsonValue(t.newly_seen_entries));
  newly.set("triangles", JsonValue(t.newly_seen_triangles));
  out.set("newly_seen", std::move(newly));
  JsonValue unlisted = JsonValue::object();
  unlisted.set("pairs", JsonValue(t.unlisted_pairs));
  unlisted.set("pixels", JsonValue(t.unlisted_pixels));
  JsonValue names = JsonValue::array();
  for (u32 i = 0; i < t.unlisted_named_count && i < k_coverage_unlisted_named; ++i) {
    JsonValue pair = JsonValue::object();
    pair.set("instance", JsonValue(t.unlisted_named[i] >> 32));
    pair.set("cluster", JsonValue(t.unlisted_named[i] & u64{0xffff'ffff}));
    names.push_back(std::move(pair));
  }
  unlisted.set("named", std::move(names));
  out.set("unlisted", std::move(unlisted));
  out.set("casters_named", JsonValue(t.casters_named));
  out.set("unknown_cluster_entries", JsonValue(t.unknown_cluster_entries));
  return out;
}

// The census's half (flythrough.h, `VisibleCensus::count_coverage`): the frame's two runs out of
// the staging buffer `count` already sized, the instances' chain kinds and ranks off the GPU
// scene's own table, and the clusters' triangles once a scene.
bool VisibleCensus::count_coverage(const SceneData& data, const GpuScene& scene, const Stats& stats,
                                   std::span<const u32> ids, std::string* error) {
  if (device_ == nullptr || !staging_.buffer.valid() || scene.visible.size > staging_.size) {
    if (error != nullptr) *error = "the census was not created for this visible list";
    return false;
  }
  if (ids.size() < k_id_words) {
    if (error != nullptr) *error = "the census's coverage was given no id image";
    return false;
  }
  const auto* words = static_cast<const u32*>(staging_.mapped);
  u64 drawn = 0;
  if (!copy_runs(scene, stats, false, drawn, error)) return false;
  coverage_drawn_.assign(words, words + drawn * 2);
  u64 casters = 0;
  if (!copy_runs(scene, stats, true, casters, error)) return false;
  coverage_casters_.assign(words, words + casters * 2);
  u32 instance_end = 0;
  for (u32 e = 0; e + 1 < coverage_drawn_.size(); e += 2)
    instance_end = std::max(instance_end, coverage_drawn_[e] + 1u);
  for (u32 e = 0; e + 1 < coverage_casters_.size(); e += 2)
    instance_end = std::max(instance_end, coverage_casters_[e] + 1u);
  if (coverage_kind_.size() < instance_end) coverage_kind_.resize(instance_end);
  if (coverage_rank_.size() < instance_end) coverage_rank_.resize(instance_end);
  for (u32 i = 0; i < instance_end; ++i) {
    const u32 kind = scene.rt_instance_kind(i);
    coverage_kind_[i] = kind < k_chain_kinds ? static_cast<u8>(kind) : k_coverage_kind_unknown;
    coverage_rank_[i] = static_cast<u8>(std::min(scene.rt_instance_rank(i), k_chain_ranks - 1));
  }
  const u32 cluster_count = data.lod.mesh.clusters.size();
  if (coverage_triangles_.size() != cluster_count) {
    coverage_triangles_.resize(cluster_count);
    for (u32 c = 0; c < cluster_count; ++c)
      coverage_triangles_[c] = data.lod.mesh.clusters[c].triangle_count;
  }
  CoverageFrame frame;
  frame.drawn = std::span<const u32>(coverage_drawn_.data(), coverage_drawn_.size());
  frame.casters = std::span<const u32>(coverage_casters_.data(), coverage_casters_.size());
  frame.ids = ids;
  frame.instance_kind = std::span<const u8>(coverage_kind_.data(), instance_end);
  frame.instance_rank = std::span<const u8>(coverage_rank_.data(), instance_end);
  frame.cluster_triangles =
      std::span<const u32>(coverage_triangles_.data(), coverage_triangles_.size());
  CoverageTally one;
  coverage_counter_.count(frame, one);
  coverage_.add(one);
  const CoverageCell seen = one.total(0, k_coverage_pair_seen);
  const CoverageCell pair_unseen = one.total(0, k_coverage_pair_unseen);
  const CoverageCell instance_unseen = one.total(0, k_coverage_instance_unseen);
  const CoverageCell c_pair_unseen = one.total(1, k_coverage_pair_unseen);
  const CoverageCell c_instance_unseen = one.total(1, k_coverage_instance_unseen);
  ENGINE_LOG_INFO(log_renderer, "coverage census", log::field("frame", counted_ - 1),
                  log::field("seen", seen.entries), log::field("seen_tri", seen.triangles),
                  log::field("pair_unseen", pair_unseen.entries),
                  log::field("pair_unseen_tri", pair_unseen.triangles),
                  log::field("instance_unseen", instance_unseen.entries),
                  log::field("instance_unseen_tri", instance_unseen.triangles),
                  log::field("c_pair_unseen", c_pair_unseen.entries),
                  log::field("c_instance_unseen", c_instance_unseen.entries),
                  log::field("c_instance_unseen_tri", c_instance_unseen.triangles),
                  log::field("instances_seen", one.instances_seen),
                  log::field("instances_listed", one.instances_listed),
                  log::field("newly_seen", one.newly_seen_instances),
                  log::field("newly_seen_entries", one.newly_seen_entries),
                  log::field("unlisted_pairs", one.unlisted_pairs),
                  log::field("casters_named", one.casters_named));
  return true;
}

}  // namespace engine::renderer

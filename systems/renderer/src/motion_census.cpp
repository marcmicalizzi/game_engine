// What a frame poses and builds, by mover and by ring (motion_census.h; R413; renderer.md, "What a
// ring's sway costs"). Called under `renderer.flora.ring_census` alone, and the built half only by
// `VisibleCensus`, which no timed frame runs.
#include <domain/gfx/flora_motion.h>
#include <systems/renderer/flythrough.h>
#include <systems/renderer/motion_census.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <utility>

namespace engine::renderer {

static_assert(BuiltCensus::k_ranks == VisibleCensus::k_chain_ranks);
static_assert(BuiltCensus::k_ranks == GpuScene::FloraStats::k_ring_ranks);

// ---- the trees by ring

void SwayRingFrame::add(u32 rank, u32 part_count) noexcept {
  const u32 r = std::min(rank, GpuScene::FloraStats::k_ring_ranks - 1);
  ++trees[r];
  parts[r] += part_count;
}

void fold_sway_rings(const SwayRingFrame& frame, GpuScene::FloraStats& stats) noexcept {
  for (u32 r = 0; r < GpuScene::FloraStats::k_ring_ranks; ++r) {
    stats.ring_trees[r] += frame.trees[r];
    stats.ring_parts[r] += frame.parts[r];
    stats.ring_trees_max[r] = std::max(stats.ring_trees_max[r], frame.trees[r]);
    stats.ring_parts_max[r] = std::max(stats.ring_parts_max[r], frame.parts[r]);
  }
  ++stats.ring_frames;
}

JsonValue sway_rings_json(const GpuScene::FloraStats& stats) {
  if (stats.ring_frames == 0 && stats.still_rings == 0) return JsonValue{};
  JsonValue out = JsonValue::object();
  out.set("frames", JsonValue(stats.ring_frames));
  out.set("still_rings", JsonValue(static_cast<u64>(stats.still_rings)));
  out.set("stilled", JsonValue(stats.ring_stilled));
  JsonValue ranks = JsonValue::array();
  const f64 frames = stats.ring_frames > 0 ? static_cast<f64>(stats.ring_frames) : 1.0;
  for (u32 r = 0; r < GpuScene::FloraStats::k_ring_ranks; ++r) {
    JsonValue rank = JsonValue::object();
    rank.set("rank", JsonValue(static_cast<u64>(r)));
    const f64 trees = static_cast<f64>(stats.ring_trees[r]) / frames;
    const f64 parts = static_cast<f64>(stats.ring_parts[r]) / frames;
    rank.set("trees_mean", JsonValue(trees));
    rank.set("trees_max", JsonValue(static_cast<u64>(stats.ring_trees_max[r])));
    rank.set("parts_mean", JsonValue(parts));
    rank.set("parts_max", JsonValue(static_cast<u64>(stats.ring_parts_max[r])));
    // The instances a split adds over the trees themselves, at the mean: one rigid piece a part,
    // and two.
    rank.set("added_one_mean", JsonValue(parts - trees));
    rank.set("added_two_mean", JsonValue(2.0 * parts - trees));
    ranks.push_back(std::move(rank));
  }
  out.set("ranks", std::move(ranks));
  return out;
}

// ---- the chain's entries by mover

u32 deform_kind(const gfx::InstanceDesc* record, std::span<const gfx::DeformDesc> descs) noexcept {
  if (record == nullptr || record->deform == gfx::k_invalid_deform) return 0;
  if (record->deform >= descs.size()) return 7;
  const gfx::DeformDesc& d = descs[record->deform];
  if ((d.stages & gfx::k_deform_stage_terrain) != 0) return 1;
  if ((d.stages & gfx::k_deform_stage_water) != 0) return d.cache != 0 ? 5u : 6u;
  if ((d.stages & gfx::k_deform_stage_flora) != 0) {
    return (d.stages & gfx::k_deform_flora_field) != 0 ? 3u : 2u;
  }
  return (d.stages & gfx::k_deform_stage_skin) != 0 ? 4u : 7u;
}

const char* mover_name(Mover mover) noexcept {
  switch (mover) {
    case Mover::rigid: return "rigid";
    case Mover::terrain: return "terrain";
    case Mover::tree: return "tree";
    case Mover::field: return "field";
    case Mover::skin: return "skin";
    case Mover::live_water: return "live_water";
    case Mover::water: return "water";
    case Mover::other: return "other";
    case Mover::field_rest: return "field_rest";
    case Mover::morph: return "morph";
  }
  return "?";
}

bool GpuScene::chain_entry(u32 index, ChainEntry& out) const noexcept {
  out = ChainEntry{};
  const u32 kind = rt_instance_kind(index);
  if (kind >= VisibleCensus::k_chain_kinds) return false;  // past the table
  const gfx::InstanceDesc& instance = instance_table_[index];
  out.kind = kind;
  out.rank = rt_instance_rank(index);
  out.chain = ray_tracing_;
  out.deformed = instance.deform != gfx::k_invalid_deform;
  // The rest rule as the last frame's block had it, asked without the cache: `field_rested` is this
  // and a mesh the cache serves, and a resting field the cache does not serve is built at rest.
  const Vec3 from_eye = relative(gfx::instance_cell(instance), gfx::world_eye(field_last_.eye));
  out.rested = gfx::field_rests(instance, from_eye, field_last_);
  constexpr u32 field_flags = gfx::k_instance_untraced | gfx::k_instance_shadow_rest;
  out.near_field = (instance.flags & field_flags) == field_flags;
  out.untraced_drawn = rt_untraced_drawn_;
  out.caster_instances = rt_caster_records_;
  out.mover = static_cast<Mover>(deform_kind(&instance, deform_descs()));
  if (out.mover == Mover::field && out.rested) out.mover = Mover::field_rest;
  if (out.mover == Mover::other && instance.deform < deform_descs_.size()) {
    constexpr u32 morphs = gfx::k_deform_stage_static | gfx::k_deform_stage_pose;
    const u32 stages = deform_descs_[instance.deform].stages & gfx::k_deform_stage_mask;
    if ((stages & morphs) != 0 && (stages & ~morphs) == 0) out.mover = Mover::morph;
  }
  return true;
}

// clas_records.slang, `records_main` and `instance_cached`, test for test.
ChainFate chain_fate(const ChainEntry& entry, bool caster, bool block) noexcept {
  if (!entry.chain) return ChainFate::none;
  const u32 serves = entry.kind & 3u;
  if (serves == 3) return ChainFate::once;
  const bool untraced = (entry.kind & 4u) != 0;
  // An untraced instance's drawn entries are in the chain where the rays draw the picture, and its
  // casters only as a near field's in records of their own (G269), whoever draws it (R226).
  if (untraced &&
      (caster ? !(entry.near_field && entry.caster_instances) : !entry.untraced_drawn)) {
    return ChainFate::none;
  }
  // A deformed caster the pool had no room for casts nothing, rather than its rest pose's shadow.
  if (caster && entry.deformed && !block && !entry.rested) return ChainFate::none;
  // The cache serves a rigid untraced instance only where the rays draw it; a field at rest always.
  const bool served = serves == 2 && (!untraced || entry.untraced_drawn || entry.rested);
  return served ? ChainFate::referenced : ChainFate::built;
}

u32 BuiltCensus::cell(Mover mover, u32 rank) noexcept {
  return static_cast<u32>(mover) * k_ranks + std::min(rank, k_ranks - 1);
}

void BuiltCensus::begin_frame() noexcept { std::memset(frame_, 0, sizeof(frame_)); }

void BuiltCensus::add(const ChainEntry& entry, bool caster, bool block,
                      u32 cluster_vertices) noexcept {
  u32* row = frame_[cell(entry.mover, entry.rank)];
  ++row[caster ? casters : drawn];
  if (block) {
    ++row[blocks];
    row[vertices] += cluster_vertices;
  }
  const ChainFate fate = chain_fate(entry, caster, block);
  if (fate == ChainFate::referenced) ++row[referenced];
  if (fate != ChainFate::built) return;
  ++row[caster ? built_casters : built_drawn];
  if (!caster && (entry.kind & 4u) != 0) ++row[drawn_only];
}

void BuiltCensus::end_frame(const Device& device) noexcept {
  u32 total[k_columns] = {};
  for (u32 at = 0; at < k_cells; ++at) {
    for (u32 c = 0; c < k_columns; ++c) {
      const u32 n = frame_[at][c];
      total[c] += n;
      sum_[at][c] += n;
      most_[at][c] = std::max(most_[at][c], n);
    }
  }
  for (u32 c = 0; c < k_columns; ++c)
    total_most_[c] = std::max(total_most_[c], total[c]);
  const u32 own = total[built_drawn] + total[built_casters];
  built_most_ = std::max(built_most_, own);
  const u32 overflow =
      device.cache_misses > device.cache_built ? device.cache_misses - device.cache_built : 0u;
  device_built_ += device.built;
  device_wanted_ += device.wanted;
  device_cache_built_ += device.cache_built;
  device_cache_overflow_ += overflow;
  device_blocks_ += device.blocks;
  device_vertices_ += device.vertices;
  device_most_.built = std::max(device_most_.built, device.built);
  device_most_.wanted = std::max(device_most_.wanted, device.wanted);
  device_most_.cache_built = std::max(device_most_.cache_built, device.cache_built);
  ++frames_;
  agreeing_ += own + overflow == device.wanted ? 1u : 0u;
}

u64 BuiltCensus::sum(Mover mover, u32 rank, Column column) const noexcept {
  return column < k_columns ? sum_[cell(mover, rank)][column] : 0u;
}

u32 BuiltCensus::most(Mover mover, u32 rank, Column column) const noexcept {
  return column < k_columns ? most_[cell(mover, rank)][column] : 0u;
}

JsonValue BuiltCensus::summary() const {
  if (frames_ == 0) return JsonValue{};
  static constexpr const char* k_names[k_columns] = {"drawn",         "casters",    "built_drawn",
                                                     "built_casters", "drawn_only", "referenced",
                                                     "blocks",        "vertices"};
  const f64 frames = static_cast<f64>(frames_);
  const auto mean_of = [frames](u64 n) { return JsonValue(static_cast<f64>(n) / frames); };
  const auto count_of = [](u32 n) { return JsonValue(static_cast<u64>(n)); };
  JsonValue out = JsonValue::object();
  out.set("frames", JsonValue(frames_));
  out.set("frames_agreeing", JsonValue(agreeing_));
  u64 totals[k_columns] = {};
  JsonValue rows = JsonValue::array();
  for (u32 m = 0; m < k_movers; ++m) {
    for (u32 r = 0; r < k_ranks; ++r) {
      const u64* counts = sum_[m * k_ranks + r];
      const u32* mosts = most_[m * k_ranks + r];
      for (u32 c = 0; c < k_columns; ++c)
        totals[c] += counts[c];
      if (counts[drawn] + counts[casters] == 0) continue;
      JsonValue row = JsonValue::object();
      row.set("mover", JsonValue(mover_name(static_cast<Mover>(m))));
      row.set("rank", JsonValue(static_cast<u64>(r)));
      for (u32 c = 0; c < k_columns; ++c) {
        row.set(std::string(k_names[c]) + "_mean", mean_of(counts[c]));
        row.set(std::string(k_names[c]) + "_max", count_of(mosts[c]));
      }
      rows.push_back(std::move(row));
    }
  }
  out.set("rows", std::move(rows));
  // The rows' sums, then what the device said of the same frames.
  out.set("built_mean", mean_of(totals[built_drawn] + totals[built_casters]));
  out.set("built_max", count_of(built_most_));
  constexpr u32 k_totalled[] = {drawn_only, blocks, vertices};
  for (const u32 c : k_totalled) {
    out.set(std::string(k_names[c]) + "_mean", mean_of(totals[c]));
    out.set(std::string(k_names[c]) + "_max", count_of(total_most_[c]));
  }
  JsonValue device = JsonValue::object();
  device.set("built_mean", mean_of(device_built_));
  device.set("built_max", count_of(device_most_.built));
  device.set("wanted_mean", mean_of(device_wanted_));
  device.set("wanted_max", count_of(device_most_.wanted));
  device.set("cache_built_mean", mean_of(device_cache_built_));
  device.set("cache_built_max", count_of(device_most_.cache_built));
  device.set("cache_overflow_mean", mean_of(device_cache_overflow_));
  device.set("blocks_mean", mean_of(device_blocks_));
  device.set("vertices_mean", mean_of(device_vertices_));
  out.set("device", std::move(device));
  return out;
}

}  // namespace engine::renderer

// The cache's keys for the meshes that arrive with a tile (rt_cache_tiles.h; roadmap R434).

#include <core/base/assert.h>
#include <domain/gfx/cluster_acceleration.h>
#include <systems/renderer/rt_cache_tiles.h>

#include <algorithm>

namespace engine::renderer {

void RtCacheTiles::lay_out(const Room& room, u32 load_clusters) {
  clear();
  if (room.slots == 0 || room.clusters == 0) return;
  room_ = room;
  prefix_ = load_clusters;
  base_.assign(room.slots, ~0u);
  named_.assign(room.slots, 0u);
  changed_.assign(room.slots, u8{0});
  changes_.reserve(room.slots);
  // Retired runs a frame has not forgotten yet: past one a slot they are joined (`forget_run`).
  forgets_.runs.reserve(room.slots + 1);
  forgets_.bases.reserve(room.slots);
}

void RtCacheTiles::clear() noexcept {
  room_ = Room{};
  prefix_ = 0;
  base_.clear();
  named_.clear();
  changed_.clear();
  changes_.clear();
  forgets_.runs.clear();
  forgets_.bases.clear();
  handed_ = false;
}

bool RtCacheTiles::slot_of(u32 mesh, u32& slot) const noexcept {
  if (!on() || mesh < room_.first_mesh || mesh - room_.first_mesh >= room_.slots) return false;
  slot = mesh - room_.first_mesh;
  return true;
}

void RtCacheTiles::set_base(u32 slot, u32 base) noexcept {
  base_[slot] = base;
  if (changed_[slot] != 0) return;
  changed_[slot] = 1;
  changes_.push_back(slot);
}

u32 RtCacheTiles::admit(u32 mesh, u32 first_cluster, u32 cluster_count) noexcept {
  u32 slot = 0;
  if (!slot_of(mesh, slot)) return ~0u;
  if (cluster_count == 0 || cluster_count > gfx::k_cluster_cache_max_clusters) return ~0u;
  ENGINE_ASSERT(first_cluster >= room_.first_cluster &&
                    first_cluster - room_.first_cluster + cluster_count <= room_.clusters,
                "a tile's mesh is a run of the arena");
  settle();
  const u32 base = prefix_ + (first_cluster - room_.first_cluster);
  set_base(slot, base);
  return base;
}

void RtCacheTiles::retire(u32 mesh, u32 first_cluster, u32 cluster_count) noexcept {
  u32 slot = 0;
  if (!slot_of(mesh, slot) || base_[slot] == ~0u) return;
  settle();
  set_base(slot, ~0u);
  forget_run(prefix_ + (first_cluster - room_.first_cluster), cluster_count);
}

// Kept disjoint, because the pass forgets every run in one go: two dispatches over one key would
// free its slot twice.
void RtCacheTiles::forget_run(u32 first, u32 count) noexcept {
  if (count == 0) return;
  Vector<Run>& runs = forgets_.runs;
  u32 begin = first;
  u32 end = first + count;
  u32 at = 0;
  while (at < runs.size() && runs[at].first + runs[at].count < begin)
    ++at;
  u32 past = at;
  for (; past < runs.size() && runs[past].first <= end; ++past) {
    begin = std::min(begin, runs[past].first);
    end = std::max(end, runs[past].first + runs[past].count);
  }
  if (past > at) {
    runs[at] = Run{begin, end - begin};
    runs.erase(runs.begin() + at + 1, runs.begin() + past);
    return;
  }
  if (runs.size() >= room_.slots) {
    // More runs than a frame's worth of retirements makes, over frames that recorded no cache: one
    // run over them all. A key forgotten that was still good is built once more, and no more.
    begin = std::min(begin, runs[0].first);
    end = std::max(end, runs.back().first + runs.back().count);
    runs.clear();
    runs.push_back(Run{begin, end - begin});
    return;
  }
  runs.insert(at, Run{begin, end - begin});
}

void RtCacheTiles::name(u32 mesh, bool add) noexcept {
  u32 slot = 0;
  if (!slot_of(mesh, slot)) return;
  if (add) {
    ++named_[slot];
  } else {
    ENGINE_ASSERT(named_[slot] != 0, "an instance that left was counted when it came");
    --named_[slot];
  }
}

void RtCacheTiles::forget_names() noexcept {
  for (u32& count : named_)
    count = 0;
}

u32 RtCacheTiles::named(u32 mesh) const noexcept {
  u32 slot = 0;
  return slot_of(mesh, slot) ? named_[slot] : 0u;
}

const RtCacheTiles::Forgets* RtCacheTiles::hand() noexcept {
  settle();
  if (forgets_.runs.empty() && changes_.empty()) return nullptr;
  forgets_.bases.clear();
  for (const u32 slot : changes_)
    forgets_.bases.push_back(Base{room_.first_mesh + slot, base_[slot]});
  handed_ = true;
  return &forgets_;
}

// Before anything is added to the list or the list is handed again, so what came or went after a
// frame took it is never dropped with it.
void RtCacheTiles::settle() noexcept {
  if (!handed_) return;
  handed_ = false;
  for (const u32 slot : changes_)
    changed_[slot] = 0;
  changes_.clear();
  forgets_.runs.clear();
  forgets_.bases.clear();
}

}  // namespace engine::renderer

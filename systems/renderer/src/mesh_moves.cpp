// The mesh room's compaction, planned (mesh_moves.h; R222).
#include <systems/renderer/mesh_moves.h>

namespace engine::renderer {

namespace {

bool touches_written(std::span<const ClusterRun> written, u64 first, u64 count) noexcept {
  if (count == 0) return false;
  for (const ClusterRun& run : written)
    if (run.first < first + count && first < run.first + run.count) return true;
  return false;
}

}  // namespace

MeshRun plan_mesh_moves(const ClusterRun& arena, std::span<const MeshPlace> residents,
                        std::span<const ClusterRun> written, u64 wanted, u64 bound,
                        Vector<MeshMove>& moves) noexcept {
  moves.clear();
  if (wanted == 0) return MeshRun::made;
  const u32 n = static_cast<u32>(residents.size());
  // Free run g lies in front of resident g, and the last behind every one; it may be empty.
  const auto gap_first = [&](u32 g) {
    return g == 0 ? arena.first : residents[g - 1].first + residents[g - 1].count;
  };
  const auto gap_count = [&](u32 g) {
    return (g == n ? arena.first + arena.count : residents[g].first) - gap_first(g);
  };
  // Two ends over the free runs. For each last run the first ones are dropped while what is left
  // still holds `wanted`: a window's cost only falls as its first run advances, and the furthest
  // that can go never moves back as the last run advances, so the arena is walked once.
  bool found = false;
  u32 best_lo = 0;
  u32 best_hi = 0;
  u64 best_cost = 0;
  u32 lo = 0;
  u64 free = 0;
  u64 cost = 0;
  for (u32 hi = 0; hi <= n; ++hi) {
    const u64 count = gap_count(hi);
    if (touches_written(written, gap_first(hi), count)) {
      lo = hi + 1;  // nothing spans it: the next window starts past it
      free = 0;
      cost = 0;
      continue;
    }
    if (lo < hi) {  // the resident between the last free run and this one joins the window
      const MeshPlace& between = residents[hi - 1];
      if (between.count > bound || touches_written(written, between.first, between.count)) {
        lo = hi;
        free = 0;
        cost = 0;
      } else {
        cost += between.count;
      }
    }
    free += count;
    while (lo < hi && free - gap_count(lo) >= wanted) {
      free -= gap_count(lo);
      cost -= residents[lo].count;
      ++lo;
    }
    if (free < wanted) continue;
    if (!found || cost < best_cost) {
      found = true;
      best_lo = lo;
      best_hi = hi;
      best_cost = cost;
    }
  }
  if (!found) return MeshRun::none;
  u64 to = gap_first(best_lo);
  u64 moved = 0;
  for (u32 r = best_lo; r < best_hi; ++r) {
    const MeshPlace& place = residents[r];
    if (place.first != to) {
      if (moved + place.count > bound || moves.size() == moves.capacity()) return MeshRun::moving;
      moves.push_back(MeshMove{place.slot, place.first, to, place.count});
      moved += place.count;
    }
    to += place.count;
  }
  return MeshRun::made;
}

}  // namespace engine::renderer

#include <core/base/assert.h>
#include <core/containers/vector.h>
#include <domain/gfx/rt_cache_keep.h>

#include <algorithm>

namespace engine::gfx {
namespace {

constexpr u32 k_unreferenced = 0xffffffffu;

// What `n` structures of each class leave for the frame's own set, past their class's slots.
u64 past_slots(const u32 (&n)[2], const RtCacheRoom& room) noexcept {
  u64 past = 0;
  for (u32 c = 0; c < 2; ++c)
    past += n[c] > room.slots[c] ? n[c] - room.slots[c] : 0u;
  return past;
}

}  // namespace

RtCacheKeepResult rt_cache_keep(std::span<const RtCacheReference> references,
                                std::span<const u8> classes, const RtCacheRoom& room,
                                std::span<u8> kept) {
  ENGINE_ASSERT(kept.size() == classes.size(), "rt_cache_keep: one answer a structure");
  RtCacheKeepResult result;
  const u32 structures = static_cast<u32>(classes.size());
  // Each structure's rank, the least of its references', and each class's structures by rank.
  Vector<u32> ranks;
  ranks.resize(structures, k_unreferenced);
  for (const RtCacheReference& r : references) {
    ENGINE_ASSERT(r.structure < structures, "rt_cache_keep: a structure with no class");
    ENGINE_ASSERT(r.rank < k_rt_cache_ranks, "rt_cache_keep: a rank is 16 bits");
    ranks[r.structure] = std::min(ranks[r.structure], r.rank);
  }
  Vector<u32> bins[2];
  for (Vector<u32>& b : bins)
    b.resize(k_rt_cache_ranks, 0u);
  for (u32 s = 0; s < structures; ++s) {
    if (ranks[s] == k_unreferenced) continue;
    ++bins[classes[s]][ranks[s]];
    ++result.wanted[classes[s]];
  }
  result.is_short = past_slots(result.wanted, room) > room.room;
  if (result.is_short) {
    u32 below[2] = {0, 0};
    for (u32 rank = 0; rank < k_rt_cache_ranks; ++rank) {
      const u32 with[2] = {below[0] + bins[0][rank], below[1] + bins[1][rank]};
      if (past_slots(with, room) > room.room) {
        result.cut = rank;
        break;
      }
      below[0] = with[0];
      below[1] = with[1];
    }
    result.kept[0] = below[0];
    result.kept[1] = below[1];
  } else {
    result.kept[0] = result.wanted[0];
    result.kept[1] = result.wanted[1];
  }
  for (u32 s = 0; s < structures; ++s)
    kept[s] = ranks[s] < result.cut ? u8{1} : u8{0};
  for (u32 c = 0; c < 2; ++c) {
    result.overflow += result.wanted[c] - std::min(result.kept[c], room.slots[c]);
    result.unbuilt += result.wanted[c] - result.kept[c];
  }
  result.placed = result.overflow - result.unbuilt;
  return result;
}

}  // namespace engine::gfx

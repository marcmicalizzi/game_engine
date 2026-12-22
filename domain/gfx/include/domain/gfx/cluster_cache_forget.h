#pragma once

// The push constants of `clas_cache_forget.slang` (roadmap R434; docs/subsystems/renderer.md, "A
// tile's mesh in the cache"): the keys of the resident cluster structure cache that a retired mesh
// leaves behind emptied, their slots freed, and the words of the table of bases that changed
// written. Both entries read this one struct. A header of its own because only the pass that
// records them needs it; the cache's own table is `gfx::ClusterCacheTables`
// (cluster_acceleration.h), which this does not change.

#include <core/base/types.h>

namespace engine::gfx {

// The words of `bases` one dispatch writes.
inline constexpr u32 k_cluster_cache_base_writes = 8;

struct ClusterCacheForgetParams {
  u64 bases = 0;    // ClusterCacheTables::bases
  u64 keys = 0;     // ... ::keys
  u64 owners = 0;   // ... ::owners of the first block; the small class's follow its slots (R268)
  u64 scratch = 0;  // ... ::scratch, likewise: the small class's words follow the first's
  // `cache_forget_main`: a thread a key, `key_count` of them from `first_key`.
  u32 first_key = 0;
  u32 key_count = 0;
  u32 slot_count = 0;   // the first block's slots, slot 0 included
  u32 small_slots = 0;  // the small class's, 0 with one class
  // `cache_bases_main`: the words of `bases` to write, `base_count` of them.
  u32 base_count = 0;
  u32 pad[3] = {};
  struct BaseWrite {
    u32 mesh = 0;
    u32 base = 0;
  } writes[k_cluster_cache_base_writes];
};
static_assert(sizeof(ClusterCacheForgetParams) == 128, "a push constant block of the least size");

}  // namespace engine::gfx

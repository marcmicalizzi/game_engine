// The resident cluster structure cache forgets a mesh that went with its tile (docs/subsystems/
// renderer.md, "A tile's mesh in the cache"; roadmap R434). A tile's mesh is keyed by the run of
// the cluster arena it stands in, and the next mesh in that run has the same keys: one that still
// names its slot would trace the old mesh's structure under the new mesh's instance. So a frame
// after a retirement runs `cache_forget_main` over the run's keys before anything looks one up, and
// `cache_bases_main` over the meshes that came or went. Neither reads a cluster: the copy that
// brings the next mesh into the run is the same frame's.

struct ClusterCacheForgetParams {  // gfx::ClusterCacheForgetParams
  uint64_t bases;
  uint64_t keys;
  uint64_t owners;
  uint64_t scratch;
  uint first_key;
  uint key_count;
  uint slot_count;
  uint small_slots;
  uint base_count;
  uint pad0;
  uint pad1;
  uint pad2;
  uint2 writes[8];  // (mesh, base): gfx::k_cluster_cache_base_writes
};

[[vk::push_constant]] ConstantBuffer<ClusterCacheForgetParams> g_params;

static const uint k_cache_empty = 0xffffffffu;  // gfx::k_cluster_cache_empty
// From here up a key's word is a mark or a structure of the frame that built it, and no slot
// (gfx::k_cluster_cache_frame).
static const uint k_cache_frame = 0x80000000u;
static const uint k_scratch_occupied = 4 + 64;               // k_cluster_cache_scratch_occupied
static const uint k_scratch_words = k_scratch_occupied + 4;  // gfx::k_cluster_cache_scratch_words

// Frees slot `slot` of the block whose owners start at `first`, if this key holds it. A slot has
// one owner, so one thread at most writes it; another key's stale word compares with either value
// and matches neither.
bool free_slot(uint key, uint slot, uint first, uint count, uint words) {
  if (slot >= count) return false;
  uint* owners = (uint*)g_params.owners;
  if (owners[first + slot] != key) return false;
  owners[first + slot] = k_cache_empty;  // the scan of the next frame with a miss lists it
  // The occupied count a frame with no miss reports is the last one's: one fewer now.
  Atomic<uint>* scratch = (Atomic<uint>*)g_params.scratch;
  scratch[words + k_scratch_occupied].add(0xffffffffu);
  return true;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void cache_forget_main(uint3 thread_id : SV_DispatchThreadID) {
  if (thread_id.x >= g_params.key_count) return;
  const uint key = g_params.first_key + thread_id.x;
  uint* keys = (uint*)g_params.keys;
  const uint value = keys[key];
  if (value == k_cache_empty) return;  // never drawn, or evicted
  keys[key] = k_cache_empty;
  if (value >= k_cache_frame) return;
  // The word does not say which class the slot is of (R268), and the cluster that would is gone:
  // the owners say.
  if (free_slot(key, value, 0, g_params.slot_count, 0)) return;
  free_slot(key, value, g_params.slot_count, g_params.small_slots, k_scratch_words);
}

[shader("compute")]
[numthreads(8, 1, 1)]
void cache_bases_main(uint3 thread_id : SV_DispatchThreadID) {
  if (thread_id.x >= g_params.base_count) return;
  const uint2 write = g_params.writes[thread_id.x];
  ((uint*)g_params.bases)[write.x] = write.y;
}

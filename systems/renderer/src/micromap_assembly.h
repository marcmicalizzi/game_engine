#pragma once

// The assembly's hash as a seam (R212; systems/renderer/micromap_cache.h, `assemble_micromaps`).
// The hash only proposes a sharing and the level and every word decide, so the path where a hash
// matches and the bytes do not has to be held by a case: a 64-bit hash over real states never
// collides in a test. `assemble_micromaps` is this with `hash_bytes`; micromap_cache_tests.cpp
// passes a constant, so every proposal after the first is a collision the words must refuse.
// Private to the module: nothing outside it chooses the hash.

#include <systems/renderer/micromap_cache.h>

#include <span>

namespace engine::renderer {

// The states' hash: `bytes` an entry's padded words, `seed` the seed with its level folded in.
using MicromapStatesHash = u64 (*)(const void* bytes, usize len, u64 seed) noexcept;

bool assemble_micromaps_hashed(std::span<const MicromapPackView> sources,
                               std::span<const MicromapRun> runs, MicromapAssembly& out,
                               MicromapStatesHash hash);

}  // namespace engine::renderer

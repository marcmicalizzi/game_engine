#pragma once

// **What the texture residency's frames may use, as arithmetic** (roadmap W169; docs/subsystems/
// texture.md, "Stage 3: the bytes go back to the device", item 7). A scene whose textures are held
// by level swaps images inside its frames, and a swap allocates nothing: every list it touches is
// reserved at the load to a bound stated here, and a swap or a read past its bound waits a frame. A
// tile's admission under a ceiling pushes to the same lists and to a few of its own, and theirs are
// bounded by the mesh room and the texture room (W385, item 8). gpu_scene_texture_bound.cpp
// reserves by these and tests against them; texture_bound_reserve_tests.cpp holds them with no
// device.

#include <core/base/types.h>
#include <domain/geometry/material_sampling.h>

#include <algorithm>

namespace engine::renderer {

// Pairs of bindless slots beyond one a texture: what the swaps of `k_joint_slots + 1` frames take
// while their old pairs wait out the frames in flight.
inline constexpr u32 k_spare_pairs = 64;

// The images alive at once, at the most: a texture's or a leaving swap's image and its variance
// chain hold a pair each, a swap takes its new pair before it lets the old one go, and no image is
// held without a pair.
constexpr u32 texture_live_images(u32 pairs) noexcept { return 2 * pairs; }

// The uploads one frame's swaps stage, at the most: two images a swap, and a swap takes a free
// pair, which come back only at a frame's start. After the load every placed texture keeps a pair,
// so the pairs free then are the most any frame starts with.
constexpr u32 texture_swap_uploads(u32 free_pairs) noexcept { return 2 * free_pairs; }

// The record copies one frame's swaps stage, at the most: one a material record that names a held
// texture, however many of its textures are swapped. Those are the load's own, and with a mesh room
// the records admitted meshes write, each in a place of its own of the room's material arena.
constexpr u32 texture_swap_copies(u32 load_records, u32 room_records) noexcept {
  return load_records + room_records;
}

// The reads in flight, at the most: a chosen bound, held by `TextureReads` and not by the scene.
// Three a texture (a promotion, a demotion and a move can be under way at once), 64 at the least.
constexpr u32 texture_read_slots(u32 textures) noexcept { return std::max(3 * textures, 64u); }

// The reads asked and neither admitted nor dropped. Every one is in exactly one of the reader's
// queue, its hand, its done list and the frame's taken list, so a list reserved to `bound` never
// grows on either thread while no read is asked past it. The frame's thread's alone.
struct TextureReads {
  u32 bound = 0;
  u32 in_flight = 0;

  constexpr bool full() const noexcept { return in_flight >= bound; }
  constexpr void ask() noexcept { ++in_flight; }
  constexpr void settle(u32 reads) noexcept { in_flight -= std::min(in_flight, reads); }
};

// Whether a staging ring of `capacity` bytes has room for `bytes` more. `head` and `tail` are
// running counts of the bytes ever taken and released. A staging never wraps: one that would run
// past the end starts again at the front, and what it skipped is taken too.
constexpr bool staging_ring_fits(u64 capacity, u64 head, u64 tail, u64 bytes) noexcept {
  if (bytes == 0 || bytes > capacity) return false;
  const u64 at = head % capacity;
  const u64 skip = at + bytes > capacity ? capacity - at : 0;
  return head + skip + bytes - tail <= capacity;
}

// The ring that always has room for a staging of `largest` bytes once it is empty: twice it. An
// empty ring's head may stand anywhere, so a staging of more than half the ring can find neither
// the rest of it nor its front long enough, and would wait for ever; one of half or less always
// finds one of the two.
constexpr u64 texture_ring_bytes(u64 largest) noexcept { return 2 * largest; }

// ---- a tile's admission under a ceiling (W385) ----

// The buffer copies one admitted mesh pushes, at the most (`GpuScene::admit_mesh`, which asserts
// it): clusters, their LODs, positions, attributes, triangles, the two streams the ray tracing
// chain reads, the clusters' materials and the records. A stream added there is added here.
inline constexpr u32 k_mesh_copies = 9;

// The textures one of a mesh's materials can name, so the references a mesh holds are at most this
// many an entry of the material arena it takes, and have their places by the entry.
inline constexpr u32 k_mesh_textures_a_material = geometry::k_material_slots;

// The copies the meshes admitted between two frames push, at the most: a resident mesh takes a slot
// and a cluster of the room, so no more than either are admitted. (A slot emptied and filled again
// before one frame is counted once: a commit's allowance is two meshes, a room's slots thousands.)
constexpr u32 mesh_arrival_copies(u32 slots, u32 clusters) noexcept {
  return k_mesh_copies * std::min(slots, clusters);
}

// The images the textures admitted between two frames upload, at the most: each takes a free pair
// of the texture room, which comes back only at a frame, and a normal map brings its variance.
constexpr u32 texture_arrival_uploads(u32 room_pairs) noexcept { return 2 * room_pairs; }

// **The ring shared with arrivals.** A swap leaves `arrivals` bytes in one piece behind it
// (`staging_ring_fits` of both together), on a ring twice the largest swap and them. Then whatever
// is admitted finds room, as long as what the frames in flight still read of arrivals and the new
// ones come to no more than `arrivals`: beside a swap still read they are all in the piece left
// behind the last one, and beside none the ring holds arrivals alone, at least twice as many bytes
// as they are, so its longer free piece is long enough. 0: the ring is the swaps' as it was.
constexpr u64 texture_shared_ring_bytes(u64 largest, u64 arrivals) noexcept {
  return largest == 0 ? 0 : texture_ring_bytes(largest + arrivals);
}

}  // namespace engine::renderer

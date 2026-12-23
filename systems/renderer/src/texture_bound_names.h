#pragma once

// **Which material records name each held texture** (roadmap W385; docs/subsystems/texture.md,
// "Stage 3: the bytes go back to the device", item 8). A swap rewrites every record that names its
// texture, and a tile's mesh brings records and takes them away inside the frame loop. A list per
// texture could be reserved to no bound worth having: any texture may come to be named by every
// record of the mesh room's arena, so a bound a texture is the arena times the textures. The bound
// that is small is a record's: it has five texture slots, so it names five textures at the most.
// The lists are therefore threaded through the records: one array of five links a record, reserved
// once, and a head and a count a texture. Naming and forgetting are a few writes each and allocate
// nothing once the records are reserved.

#include <core/base/assert.h>
#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/geometry/material_sampling.h>

namespace engine::renderer {

class TextureNames {
 public:
  static constexpr u32 k_none = ~0u;
  static constexpr u32 k_slots = geometry::k_material_slots;

  // Empty lists for `textures` textures, and no record.
  void create(u32 textures) {
    first_.assign(textures, k_none);
    count_.assign(textures, 0u);
    links_.clear();
  }

  // Room for `records` records: naming with a record under it allocates nothing.
  void reserve(u32 records) { links_.reserve(records * k_slots); }

  // Record `record` names `texture` in its slot `slot`. A texture a record names in two slots is
  // named once, since a swap rewrites the whole record.
  void name(u32 texture, u32 record, u32 slot) {
    ENGINE_ASSERT(texture < first_.size() && slot < k_slots, "a held texture, a material's slot");
    while (links_.size() < (record + 1) * k_slots)
      links_.push_back(Link{});
    const u32 begin = record * k_slots;
    for (u32 n = begin; n < begin + k_slots; ++n)
      if (links_[n].texture == texture) return;
    const u32 node = begin + slot;
    ENGINE_ASSERT(links_[node].texture == k_none, "a slot names one texture");
    const u32 head = first_[texture];
    links_[node] = Link{head, k_none, texture};
    if (head != k_none) links_[head].previous = node;
    first_[texture] = node;
    ++count_[texture];
  }

  // Record `record` names nothing any more: its place may be another record's.
  void forget(u32 record) noexcept {
    const u32 begin = record * k_slots;
    if (begin >= links_.size()) return;  // it never named one
    for (u32 n = begin; n < begin + k_slots; ++n) {
      const Link link = links_[n];
      if (link.texture == k_none) continue;
      if (link.previous != k_none) {
        links_[link.previous].next = link.next;
      } else {
        first_[link.texture] = link.next;
      }
      if (link.next != k_none) links_[link.next].previous = link.previous;
      --count_[link.texture];
      links_[n] = Link{};
    }
  }

  // The walk: `for (u32 n = names.first(t); n != k_none; n = names.next(n)) record_of(n)`.
  u32 first(u32 texture) const noexcept { return first_[texture]; }
  u32 next(u32 node) const noexcept { return links_[node].next; }
  static constexpr u32 record_of(u32 node) noexcept { return node / k_slots; }
  u32 count(u32 texture) const noexcept { return count_[texture]; }

 private:
  struct Link {
    u32 next = k_none;
    u32 previous = k_none;
    u32 texture = k_none;  // whose list it is in; `k_none`: in no list
  };
  Vector<Link> links_;  // `k_slots` a record
  Vector<u32> first_;   // a texture's first link
  Vector<u32> count_;   // and how many records name it
};

}  // namespace engine::renderer

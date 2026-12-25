#include <systems/renderer/shape_cache.h>

#include <algorithm>
#include <limits>
#include <utility>

namespace engine::renderer {

void ShapeCache::reset(u32 entries) {
  clear();
  key_.assign(entries, u64{0});
  want_.assign(entries, 0u);
  offset_.assign(entries, k_none);
  distance_.assign(entries, 0.0f);
  order_.reserve(entries);
  // A block an entry, and as many at rest behind recordings that were not accepted. `place` hands
  // none out past this room, and the entry waits, as it does for room in the buffer.
  blocks_.reserve(entries * 2);
}

void ShapeCache::clear() noexcept {
  key_.clear();
  want_.clear();
  offset_.clear();
  distance_.clear();
  order_.clear();
  blocks_.clear();
  capacity_ = uncached_ = 0;
  handed_ = dropped_ = 0;
  changed_ = false;
  built_all_ = true;
}

void ShapeCache::room(u32 entry, u32 vertices) noexcept {
  if (entry >= want_.size() || want_[entry] == vertices) return;
  if (offset_[entry] != k_none) leave(entry);
  if (want_[entry] != 0) --uncached_;
  want_[entry] = vertices;
  if (vertices != 0) ++uncached_;
  changed_ = true;
}

// The block that starts at `offset`; the blocks are in order.
u32 ShapeCache::block_at(u32 offset) const noexcept {
  u32 low = 0;
  u32 high = blocks_.size();
  while (low < high) {
    const u32 middle = low + (high - low) / 2;
    if (blocks_[middle].offset < offset) {
      low = middle + 1;
    } else {
      high = middle;
    }
  }
  return low;
}

// A block of this shape, one at rest included: its vertices are still the shape's, so an entry
// that comes back before the block is freed takes it up again.
u32 ShapeCache::block_of_key(u64 key) const noexcept {
  for (u32 b = 0; b < blocks_.size(); ++b)
    if (blocks_[b].key == key && open_to(blocks_[b])) return b;
  return k_none;
}

// A block rewritten in place has one reader that the table of the last accepted recording may name
// there: its first, whose last drawn shape is then still what the card holds (a block handed out
// since that recording is named for nobody). When that reader is the one that leaves, no rebuild
// may land there before a recording is accepted, and unbuilt the block is nobody's shape: those
// that joined leave with it and wait for a block of their own. A joiner that leaves takes nothing
// with it: the first is still the one reader that table may name.
void ShapeCache::leave(u32 entry) noexcept {
  Block& block = blocks_[block_at(offset_[entry])];
  --block.users;
  block.left = true;
  offset_[entry] = k_none;
  ++uncached_;
  if (block.rewriter != entry) return;
  block.rewriter = k_none;
  for (u32 e = 0; block.users > 0 && e < offset_.size(); ++e) {
    if (offset_[e] != block.offset) continue;
    offset_[e] = k_none;
    --block.users;
    ++uncached_;
  }
}

// Every waiting entry of the block's shape reads it.
void ShapeCache::join(u32 block) noexcept {
  Block& b = blocks_[block];
  for (u32 e = 0; e < want_.size(); ++e) {
    if (want_[e] != b.vertices || offset_[e] != k_none || key_[e] != b.key) continue;
    offset_[e] = b.offset;
    b.distance = b.users == 0 ? distance_[e] : std::min(b.distance, distance_[e]);
    ++b.users;
    --uncached_;
  }
  if (!b.built) built_all_ = false;
}

void ShapeCache::want(u32 entry, u64 key) noexcept {
  if (entry >= want_.size() || key_[entry] == key) return;
  key_[entry] = key;
  changed_ = true;
  if (offset_[entry] == k_none) return;
  Block& block = blocks_[block_at(offset_[entry])];
  // Its own block, rewritten where it stands. Not where a reader left it since the last accepted
  // recording: the next one's second pool write still reads that entry's shape out of it.
  if (block.users == 1 && !block.left && block_of_key(key) == k_none) {
    block.key = key;
    block.built = block.taken = false;
    block.rewriter = entry;
    built_all_ = false;
    return;
  }
  leave(entry);
}

// The first gap that holds the entry's mesh, its block made there. A gap beside a claimed block is
// part of the room that claim waits for.
bool ShapeCache::place(u32 entry) noexcept {
  if (blocks_.size() >= key_.size() * 2) return false;
  const u32 need = want_[entry];
  for (u32 i = 0; i <= blocks_.size(); ++i) {
    if ((i > 0 && blocks_[i - 1].claimed) || (i < blocks_.size() && blocks_[i].claimed)) continue;
    const u32 from = i == 0 ? 0 : end(blocks_[i - 1]);
    const u32 to = i == blocks_.size() ? capacity_ : blocks_[i].offset;
    if (to - from < need) continue;
    Block block;
    block.key = key_[entry];
    block.offset = from;
    block.vertices = need;
    blocks_.push_back(block);
    for (u32 b = blocks_.size() - 1; b > i; --b)
      std::swap(blocks_[b], blocks_[b - 1]);
    join(i);
    ++handed_;
    return true;
  }
  return false;
}

// The run of neighbouring blocks, every one at rest or past the margin, that with the gaps round it
// holds the entry's mesh, and of those the run whose nearest reader is farthest. Its blocks are
// dropped and claimed; a run already at rest is only claimed.
void ShapeCache::displace(u32 entry, f32 margin) noexcept {
  const f32 limit = distance_[entry] * margin;
  const u32 need = want_[entry];
  u32 first = k_none;
  u32 last = 0;
  f32 best = -1.0f;
  for (u32 i = 0; i < blocks_.size(); ++i) {
    f32 nearest = std::numeric_limits<f32>::infinity();
    const bool gap_before = i == 0 || !blocks_[i - 1].claimed;
    const u32 from = !gap_before ? blocks_[i].offset : (i == 0 ? 0 : end(blocks_[i - 1]));
    for (u32 j = i; j < blocks_.size(); ++j) {
      const Block& b = blocks_[j];
      if (b.claimed || (b.users > 0 && !(b.distance > limit))) break;
      if (b.users > 0) nearest = std::min(nearest, b.distance);
      const bool ends = j + 1 == blocks_.size();
      const u32 to = ends ? capacity_ : (blocks_[j + 1].claimed ? end(b) : blocks_[j + 1].offset);
      if (to - from < need) continue;
      if (nearest > best) {
        best = nearest;
        first = i;
        last = j;
      }
      break;
    }
  }
  if (first == k_none) return;
  for (u32 b = first; b <= last; ++b) {
    blocks_[b].claimed = true;
    if (blocks_[b].users == 0) continue;
    ++dropped_;
    const u32 offset = blocks_[b].offset;
    for (u32 e = 0; e < offset_.size(); ++e)
      if (offset_[e] == offset) leave(e);
  }
}

bool ShapeCache::plan(f32 margin, u32 moves) noexcept {
  if (settled()) return false;
  const u64 handed = handed_;
  const u64 dropped = dropped_;
  const u32 waiting = uncached_;
  const bool changed = changed_;
  changed_ = false;
  for (Block& b : blocks_) {
    b.claimed = false;
    b.distance = std::numeric_limits<f32>::infinity();
  }
  for (u32 e = 0; e < offset_.size(); ++e) {
    if (offset_[e] == k_none) continue;
    Block& b = blocks_[block_at(offset_[e])];
    b.distance = std::min(b.distance, distance_[e]);
  }
  // A changed shape that a block holds already: read there, whatever the distance.
  if (changed && uncached_ > 0) {
    for (u32 b = 0; b < blocks_.size(); ++b)
      if (open_to(blocks_[b])) join(b);
  }
  // A mesh the whole buffer cannot hold waits for nothing: it is counted and never planned for.
  order_.clear();
  for (u32 e = 0; e < want_.size(); ++e)
    if (want_[e] != 0 && offset_[e] == k_none && want_[e] <= capacity_) order_.push_back(e);
  const u32 count = std::min(moves, order_.size());
  std::partial_sort(order_.begin(), order_.begin() + count, order_.end(), [this](u32 a, u32 b) {
    return distance_[a] != distance_[b] ? distance_[a] < distance_[b] : a < b;
  });
  for (u32 k = 0; k < count; ++k) {
    const u32 e = order_[k];
    if (offset_[e] != k_none) continue;  // another's block, handed out in this plan, is its shape's
    if (const u32 held = block_of_key(key_[e]);
        held != k_none && blocks_[held].vertices == want_[e]) {
      join(held);
      continue;
    }
    if (!place(e)) displace(e, margin);
  }
  return changed || handed_ != handed || dropped_ != dropped || uncached_ != waiting;
}

void ShapeCache::committed() noexcept {
  u32 kept = 0;
  bool built_all = true;
  for (u32 b = 0; b < blocks_.size(); ++b) {
    Block block = blocks_[b];
    if (block.users == 0) continue;
    if (block.taken) block.built = true;
    block.taken = block.left = false;
    block.rewriter = k_none;
    built_all = built_all && block.built;
    blocks_[kept++] = block;
  }
  blocks_.resize(kept);
  built_all_ = built_all;
}

ShapeCache::Counts ShapeCache::counts() const noexcept {
  Counts out;
  for (const Block& b : blocks_)
    if (b.users > 0) ++out.blocks;
  for (const u32 vertices : want_)
    if (vertices != 0) ++out.cached;
  out.cached -= uncached_;
  out.uncached = uncached_;
  out.handed = handed_;
  out.dropped = dropped_;
  return out;
}

}  // namespace engine::renderer

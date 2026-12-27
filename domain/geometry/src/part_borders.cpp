#include <domain/geometry/cluster.h>
#include <domain/geometry/part_borders.h>

#include <algorithm>

namespace engine::geometry {

namespace {

constexpr u32 k_no_part = ~0u;

// The edges of one part's triangles as (smaller id, larger id), sorted: an edge's uses are a run.
void collect_edges(std::span<const u32> indices, const PartBorderRange& part,
                   const Vector<u32>& position_of, Vector<u64>& edges) {
  edges.clear();
  const u64 end = std::min<u64>(u64{part.first_index} + part.index_count, indices.size());
  for (u64 i = part.first_index; i + 3 <= end; i += 3) {
    const u32 corners[3] = {indices[static_cast<usize>(i)], indices[static_cast<usize>(i + 1)],
                            indices[static_cast<usize>(i + 2)]};
    if (corners[0] >= position_of.size() || corners[1] >= position_of.size() ||
        corners[2] >= position_of.size()) {
      continue;
    }
    const u32 ids[3] = {position_of[corners[0]], position_of[corners[1]], position_of[corners[2]]};
    if (ids[0] == ids[1] || ids[1] == ids[2] || ids[2] == ids[0]) continue;
    for (u32 e = 0; e < 3; ++e) {
      const u32 a = ids[e];
      const u32 b = ids[(e + 1) % 3];
      edges.push_back((u64{std::min(a, b)} << 32) | u64{std::max(a, b)});
    }
  }
  std::sort(edges.begin(), edges.end());
}

}  // namespace

void lock_part_borders(std::span<const Vec3> positions, std::span<const u32> indices,
                       std::span<const PartBorderRange> parts, Vector<u8>& locked,
                       PartBorderStats& stats) {
  locked.clear();
  stats = PartBorderStats{};
  // One part has nothing to share a border with, and most imported meshes are one part: nothing
  // is welded for them.
  u32 sharing = 0;
  u32 largest = 0;
  for (const PartBorderRange& part : parts) {
    if (part.excluded || part.index_count < 3) continue;
    ++sharing;
    largest = std::max(largest, part.index_count);
  }
  if (sharing < 2) return;

  Vector<u32> position_of;
  const u32 distinct = position_weld_ids(positions, position_of);
  Vector<u32> opened_by(distinct, k_no_part);  // the first part with an open edge at the position
  Vector<u8> shared(distinct, u8{0});
  Vector<u64> edges;
  edges.reserve(largest);  // one edge an index, at most
  for (u32 p = 0; p < static_cast<u32>(parts.size()); ++p) {
    if (parts[p].excluded) continue;
    collect_edges(indices, parts[p], position_of, edges);
    for (u32 first = 0; first < edges.size();) {
      u32 last = first + 1;
      while (last < edges.size() && edges[last] == edges[first])
        ++last;
      if (last - first == 1) {
        const u32 ends[2] = {static_cast<u32>(edges[first] >> 32),
                             static_cast<u32>(edges[first] & 0xffffffffull)};
        for (const u32 id : ends) {
          if (opened_by[id] == k_no_part) {
            opened_by[id] = p;
          } else if (opened_by[id] != p && shared[id] == 0) {
            shared[id] = 1;
            ++stats.positions;
          }
        }
      }
      first = last;
    }
  }
  if (stats.positions == 0) return;

  locked.resize(position_of.size(), u8{0});
  for (u32 v = 0; v < position_of.size(); ++v) {
    if (shared[position_of[v]] == 0) continue;
    locked[v] = 1;
    ++stats.vertices;
  }
}

}  // namespace engine::geometry

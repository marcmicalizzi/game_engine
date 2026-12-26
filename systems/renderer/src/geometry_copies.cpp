#include <foundation/tunables/tunables.h>

#include <algorithm>
#include <geometry_copies.h>

namespace engine::renderer {

namespace {

// **For one pair of flights, and gone once it is flown** (R440): the same bytes land either way, so
// there is nothing here for a scene or a person to choose. It is off, the pass as it was, until the
// flights have shown a saving.
tunables::Bool copy_runs{
    "renderer.flight_only.geometry_copy_runs", false,
    "MEASUREMENT ONLY, to be removed once R440 is flown: record a frame's geometry copies as one "
    "command a pair of buffers; false, the default, is a command a copy. The same bytes land"};

}  // namespace

void ready_geometry_copies(u32 copies, Vector<u32>& order, Vector<gfx::BufferCopy>& regions) {
  if (copy_runs.get()) reserve_geometry_copies(copies, order, regions);
}

void reserve_geometry_copies(u32 copies, Vector<u32>& order, Vector<gfx::BufferCopy>& regions) {
  order.reserve(copies);
  regions.reserve(copies);
}

bool order_geometry_copies(const Vector<GeometryCopy>& copies, Vector<u32>& order) {
  order.clear();
  for (u32 i = 0; i < copies.size(); ++i)
    order.push_back(i);
  // By where they land. The handles' bits say nothing but which buffer it is: any order of the
  // buffers will do.
  std::sort(order.begin(), order.end(), [&copies](u32 a, u32 b) {
    const GeometryCopy& x = copies[a];
    const GeometryCopy& y = copies[b];
    if (x.dst != y.dst) return x.dst.bits() < y.dst.bits();
    if (x.region.dst_offset != y.region.dst_offset)
      return x.region.dst_offset < y.region.dst_offset;
    return a < b;
  });
  // Sorted by where they start, two that share a byte leave some two neighbours that do.
  for (u32 i = 1; i < order.size(); ++i) {
    const GeometryCopy& before = copies[order[i - 1]];
    const GeometryCopy& copy = copies[order[i]];
    if (before.dst == copy.dst &&
        before.region.dst_offset + before.region.size > copy.region.dst_offset) {
      return false;
    }
  }
  // Runs already, unless a destination is written from two buffers (a staging that did not fit the
  // ring): then its copies are put together by source. No two share an offset now, so the order is
  // total.
  const auto by_pair = [&copies](u32 a, u32 b) {
    const GeometryCopy& x = copies[a];
    const GeometryCopy& y = copies[b];
    if (x.dst != y.dst) return x.dst.bits() < y.dst.bits();
    if (x.src != y.src) return x.src.bits() < y.src.bits();
    return x.region.dst_offset < y.region.dst_offset;
  };
  if (!std::is_sorted(order.begin(), order.end(), by_pair))
    std::sort(order.begin(), order.end(), by_pair);
  return true;
}

void record_geometry_copies(gfx::CommandList cb, const Vector<GeometryCopy>& copies,
                            Vector<u32>& order, Vector<gfx::BufferCopy>& regions) {
  if (copies.empty()) return;  // the pass runs for a field's copy or a texture's alone too
  if (!copy_runs.get()) {
    for (const GeometryCopy& copy : copies)
      cb.copy_buffer(copy.src, copy.dst, copy.region);
    return;
  }
  each_geometry_run(copies, order, regions,
                    [&cb](gfx::BufferHandle src, gfx::BufferHandle dst,
                          std::span<const gfx::BufferCopy> run) { cb.copy_buffer(src, dst, run); });
}

}  // namespace engine::renderer

#include <foundation/tunables/tunables.h>

#include <algorithm>
#include <geometry_copies.h>

namespace engine::renderer {

namespace {

// **For one pair of flights, and gone once it is flown** (R440): the same bytes land either way, so
// there is nothing here for a scene or a person to choose. It is on so that every case runs what
// ships.
tunables::Bool copy_runs{
    "renderer.flight_only.geometry_copy_runs", true,
    "MEASUREMENT ONLY, to be removed once R440 is flown: record a frame's geometry copies as one "
    "command a pair of buffers, a frame's tiles staged stream by stream; false is a command a copy "
    "and a tile staged by itself, as before. The same bytes land"};

}  // namespace

bool geometry_copy_runs() noexcept { return copy_runs.get(); }

void reserve_geometry_copies(u32 copies, Vector<u32>& order, Vector<gfx::BufferCopy>& regions) {
  order.reserve(copies);
  regions.reserve(copies);
}

void order_geometry_copies(const Vector<GeometryCopy>& copies, Vector<u32>& order) {
  order.clear();
  for (u32 i = 0; i < copies.size(); ++i)
    order.push_back(i);
  // By the handles' bits, which say nothing but which buffer it is: any order of the pairs will do.
  std::sort(order.begin(), order.end(), [&copies](u32 a, u32 b) {
    const GeometryCopy& x = copies[a];
    const GeometryCopy& y = copies[b];
    if (x.src != y.src) return x.src.bits() < y.src.bits();
    if (x.dst != y.dst) return x.dst.bits() < y.dst.bits();
    return a < b;
  });
}

void record_geometry_copies(gfx::CommandList cb, const Vector<GeometryCopy>& copies,
                            Vector<u32>& order, Vector<gfx::BufferCopy>& regions) {
  if (!geometry_copy_runs()) {
    for (const GeometryCopy& copy : copies)
      cb.copy_buffer(copy.src, copy.dst, copy.region);
    return;
  }
  each_geometry_run(copies, order, regions,
                    [&cb](gfx::BufferHandle src, gfx::BufferHandle dst,
                          std::span<const gfx::BufferCopy> run) { cb.copy_buffer(src, dst, run); });
}

}  // namespace engine::renderer

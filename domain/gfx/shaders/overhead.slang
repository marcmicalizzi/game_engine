// What stands overhead (domain/gfx/overhead.h; docs/subsystems/precipitation.md, "The overhead
// map"): the map's block and its sampler, operation for operation the header's. No bindings and no
// entry points, so any shader that has the block's address includes it; one that does names it in
// its engine_shaders() DEPENDS.

#ifndef ENGINE_OVERHEAD_SLANG
#define ENGINE_OVERHEAD_SLANG

static const float k_overhead_cells_per_m = 2.0;  // 1 / gfx::k_overhead_cell_m
static const uint k_overhead_cells = 256u;
static const float k_overhead_window = 208.0;     // gfx::k_overhead_window_cells
static const float k_overhead_steps = 32.0;

// Mirrors gfx::OverheadParams (48 bytes).
struct OverheadParams {
  float2 frac;     // the eye's place in its own cell, in cells
  int2 eye_cell;   // the eye's cell on the map
  int2 first;      // the window's first cell, in cells from the eye's
  float base;      // height zero, metres above the eye
  uint pad;
  uint64_t cells;  // uint[256 * 256], 0: no map
  uint64_t pad1;
};

// The highest thing over a point of the eye's frame; false where nothing is, past the window, or
// without a map.
bool overhead_top(OverheadParams m, float2 xz, out float top) {
  top = 0.0;
  if (m.cells == 0) return false;
  const float2 u = m.frac + xz * k_overhead_cells_per_m;
  const float2 f = floor(u);
  const float2 w = f - float2(m.first);
  if (!(w.x >= 0.0 && w.x < k_overhead_window && w.y >= 0.0 && w.y < k_overhead_window))
    return false;
  const uint2 t = uint2(m.eye_cell + int2(f)) & (k_overhead_cells - 1u);
  const uint word = ((uint*)m.cells)[t.y * k_overhead_cells + t.x];
  const uint2 s = min(uint2((u - f) * 4.0), uint2(3u, 3u));
  if (((word >> (16u + s.y * 4u + s.x)) & 1u) == 0u) return false;
  top = m.base + float(int(word << 16) >> 16) / k_overhead_steps;
  return true;
}

// Whether a point has something more than `margin` above it.
bool overhead_covered(OverheadParams m, float3 p, float margin) {
  float top;
  return overhead_top(m, p.xz, top) && top > p.y + margin;
}

// Whether no drop reaches `p`, falling `slope` metres over the ground for each metre down.
bool overhead_sheltered(OverheadParams m, float3 p, float2 slope, float margin) {
  float top;
  if (!overhead_top(m, p.xz, top)) return false;
  if (!(top > p.y + margin)) return false;
  const float rise = top - p.y;
  return overhead_covered(m, float3(p.x - slope.x * rise, p.y, p.z - slope.y * rise), margin);
}

#endif  // ENGINE_OVERHEAD_SLANG

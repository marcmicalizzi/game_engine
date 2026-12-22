#pragma once

// **The wet ground's reach table** (roadmap R330; docs/subsystems/water.md, "The wet ground's reach
// table"; `renderer.water.wet_reach`, off). Every ground pixel of a scene with water walks the
// bodies' shore records and the banks' tree (visibility_resolve.slang, `water_ground_wetness_of`)
// before it knows it is dry, and on the forest's walk next to none of it is wet. This is the table
// a pixel reads first: a grid of cells over every record's box, each holding the **heights**
// between which some record can wet the ground there. A pixel outside its cell's heights is one the
// walk returns nothing for, so it takes that nothing without walking: the same bytes.
//
// **Why heights and not a bit.** R324's mask was a bit a cell over the records' boxes and returned
// nothing on the forest, whose lake's box alone holds nearly all the ground the walk sees. A finer
// outline cannot mend that for a body: the walk wets any ground in a body's box that stands in its
// fringe's heights, wherever in the box it is, so every cell of the box has to be set. What parts
// the dry ground from the wet is how high it stands, for a body and for a bank alike.
//
// **Why it is the same bytes**: `build_wet_reach` marks, for every cell, a superset of the heights
// at which the walk asks a record of any point of that cell (the bodies' own height test before
// their formula, a stretch's reach and its height over its line). Both frames' rounding, the grid's
// and the heights' quantization are inside two margins, `k_wet_reach_margin_m` across and
// `k_wet_reach_rise_m` up, hundreds of a float's steps a few kilometres out. Held by
// systems/water/tests/wet_reach_tests.cpp.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/gfx/cluster_cull.h>
#include <domain/gfx/visibility_resolve.h>
#include <domain/gfx/wet_ground.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <initializer_list>

namespace engine::gfx {

// The specialization constant wet_reach.slang's `k_water_wet_reach` is: 1 where
// a scene holds the table (`renderer.water.wet_reach` was on at its load), on the water modules'
// pipelines alone. Unset it is false and the driver folds the read away, so a pipeline made without
// it walks as it did before R330.
inline constexpr u32 k_spec_water_wet_reach = 330u;

// The table's header, mirrored by wet_reach.slang's `WetReach`. It lies in the shore records' own
// buffer right after the last record (a 112-byte stride, so 16-byte aligned), its cells after it,
// one u32 a cell in rows of x: the lowest height in the low 16 bits and the highest in the high 16,
// both in steps of `step_m` over `base_m`. A cell nothing reaches is `k_wet_reach_clear`, whose
// lowest stands over its highest. **A buffer with no table has no header either**: the constant is
// set only on the pipelines of a scene that holds one, so nothing asks for it.
struct WetReach {
  Vec2 origin{};        // the grid's corner (x, z) in the reference instance's frame, metres
  f32 inv_cell = 0.0f;  // cells per metre
  u32 reference = 0;    // the instance whose frame the grid and the heights are in
  u32 width = 0;        // cells along x; 0: no table, every ground pixel walks
  u32 height = 0;       // cells along z
  f32 base_m = 0.0f;    // the height a cell's 0 stands for
  f32 step_m = 0.0f;    // and what one more is
  u32 cells_held = 0;   // the cells some record reaches (the CPU's count: no shader reads it)
  u32 pad0 = 0;
  u32 pad1 = 0;
  u32 pad2 = 0;
};
static_assert(sizeof(WetReach) == 48);

inline constexpr u32 k_wet_reach_clear = 0x0000ffffu;

// The cells: at least two metres (a fine sand bank's reach is 10.7 m past its water, so a finer
// cell parts little more), and at most 1,024 a side, which bounds the table at 4 MiB on any scene.
inline constexpr u32 k_wet_reach_cells_max = 1024;
inline constexpr f32 k_wet_reach_cell_min_m = 2.0f;
// What a record is grown by before it is marked, across and up.
inline constexpr f32 k_wet_reach_margin_m = 0.25f;
inline constexpr f32 k_wet_reach_rise_m = 0.125f;
// No coordinate of a table is past this, where a float's step is 8 mm against margins of 25 and
// 12.5 cm: a scene whose records reach further gets no table and walks.
inline constexpr f64 k_wet_reach_extent_max_m = 65536.0;

// The heights over a body's level at which the walk asks its record (`water_ground_wetness_of`'s
// own tests): the fringe over a still level, or where the front and the tide can reach and the
// fringe above. False where the record wets nothing.
inline bool wet_reach_body_heights(const WaterShore& s, f64& low, f64& high) noexcept {
  const f64 wet = static_cast<f64>(s.wet_m);
  low = 0.0;
  high = wet;
  if ((s.run_up_m > 0.0f && s.period_s > 0.0f) || s.tide_m > 0.0f) {
    const f64 run = 1.5 * static_cast<f64>(s.run_up_m);
    const f64 tide = static_cast<f64>(s.tide_m);
    low = -tide - run;
    high = std::max(wet, run) + tide;
  }
  return high > low;
}

namespace wet_reach_detail {

struct Place {
  f64 x = 0.0, y = 0.0, z = 0.0;
};

// Where instance `here` stands seen from instance `ref`, metres (a water instance stands unrotated:
// the walk subtracts its place alone).
inline Place place_from(const InstanceDesc& here, const InstanceDesc& ref) noexcept {
  const auto axis = [&](u32 r, i32 a, i32 b) {
    return (static_cast<f64>(a) - static_cast<f64>(b)) * k_world_cell_m +
           (static_cast<f64>(here.rows[r].w) - static_cast<f64>(ref.rows[r].w));
  };
  return Place{axis(0, here.cell.x, ref.cell.x), axis(1, here.cell.y, ref.cell.y),
               axis(2, here.cell.z, ref.cell.z)};
}

// A record's square in the table's frame, grown by the margin.
struct Square {
  f64 x0 = 0.0, z0 = 0.0, x1 = 0.0, z1 = 0.0;
};
inline Square square_of(const WaterShore& s, const Place& at) noexcept {
  const f64 m = static_cast<f64>(k_wet_reach_margin_m);
  return Square{static_cast<f64>(s.lo.x) + at.x - m, static_cast<f64>(s.lo.y) + at.z - m,
                static_cast<f64>(s.hi.x) + at.x + m, static_cast<f64>(s.hi.y) + at.z + m};
}

inline bool usable(f64 v) noexcept {
  return std::isfinite(v) && std::abs(v) <= k_wet_reach_extent_max_m;
}

// The heights at which a channel stretch can wet some point of the square of half side `half` round
// (cx, cz), in the tree's frame: `water_channel_saturation`'s reach and height test, over the whole
// square. False where it can wet none. The nearest place on the line moves linearly along it with
// the point, so its extremes over the square bound the surface's height and the half width (both
// linear between the two ends); and the distance to the line changes by no more than the point
// moves, so the centre's less the half diagonal bounds it from below.
inline bool stretch_heights(const WaterShore& s, f64 cx, f64 cz, f64 half, f64& low,
                            f64& high) noexcept {
  const f64 ax = static_cast<f64>(s.stretch_a.x), az = static_cast<f64>(s.stretch_a.y);
  const f64 dx = static_cast<f64>(s.stretch_b.x) - ax;
  const f64 dz = static_cast<f64>(s.stretch_b.y) - az;
  const f64 len2 = dx * dx + dz * dz;
  const f64 px = cx - ax, pz = cz - az;
  f64 mid = 0.0, from = 0.0, to = 0.0;
  if (len2 > 0.0) {
    const f64 u = (px * dx + pz * dz) / len2;
    const f64 spread = half * (std::abs(dx) + std::abs(dz)) / len2;
    mid = std::clamp(u, 0.0, 1.0);
    from = std::clamp(u - spread, 0.0, 1.0);
    to = std::clamp(u + spread, 0.0, 1.0);
  }
  const auto between = [](f32 a, f32 b, f64 u) {
    return static_cast<f64>(a) + (static_cast<f64>(b) - static_cast<f64>(a)) * u;
  };
  const f64 ex = px - dx * mid, ez = pz - dz * mid;
  const f64 nearest = std::sqrt(ex * ex + ez * ez) - half * std::sqrt(2.0);
  const f64 widest = std::max(between(s.stretch_a.w, s.stretch_b.w, from),
                              between(s.stretch_a.w, s.stretch_b.w, to));
  const f64 wet = static_cast<f64>(s.wet_m);
  if (!(nearest < widest + static_cast<f64>(k_bank_run) * wet)) return false;
  const f64 y0 = between(s.stretch_a.z, s.stretch_b.z, from);
  const f64 y1 = between(s.stretch_a.z, s.stretch_b.z, to);
  low = std::min(y0, y1) - static_cast<f64>(k_bank_below_m);
  high = std::max(y0, y1) + wet;
  return true;
}

}  // namespace wet_reach_detail

// The table over the records as the GPU scene writes them (the bodies', then the banks' tree), in
// the tree's instance's frame, else the first body's. `reach.width` 0 and no cells where there is
// nothing to mark or a number it cannot hold (not finite, or too far): then every pixel walks. A
// node of the tree marks nothing: it only steers the walk, and its stretches lie inside it.
inline void build_wet_reach(const Vector<WaterShore>& shores, const Vector<InstanceDesc>& instances,
                            WetReach& reach, Vector<u32>& cells) {
  using namespace wet_reach_detail;
  reach = WetReach{};
  cells.clear();
  if (shores.empty()) return;
  u32 reference = shores[0].instance;
  for (const WaterShore& s : shores) {
    if (s.stretch_a.w == 0.0f) continue;
    reference = s.instance;
    break;
  }
  if (reference >= instances.size()) return;
  // The records' squares together, and whether every number can be held.
  Square all{1e30, 1e30, -1e30, -1e30};
  for (const WaterShore& s : shores) {
    if (s.stretch_a.w < 0.0f) continue;
    if (s.instance >= instances.size()) return;
    const Place at = place_from(instances[s.instance], instances[reference]);
    const Square q = square_of(s, at);
    f64 low = 0.0, high = 0.0;
    (void)wet_reach_body_heights(s, low, high);
    for (const f64 v : {q.x0, q.z0, q.x1, q.z1, at.y + low, at.y + high,
                        static_cast<f64>(s.stretch_a.z), static_cast<f64>(s.stretch_b.z)})
      if (!usable(v)) return;
    all = Square{std::min(all.x0, q.x0), std::min(all.z0, q.z0), std::max(all.x1, q.x1),
                 std::max(all.z1, q.z1)};
  }
  const f64 extent = std::max(all.x1 - all.x0, all.z1 - all.z0);
  if (!(extent > 0.0)) return;
  const f64 side = std::max(static_cast<f64>(k_wet_reach_cell_min_m),
                            extent / static_cast<f64>(k_wet_reach_cells_max - 1u));
  WetReach out;
  out.origin = Vec2{static_cast<f32>(all.x0), static_cast<f32>(all.z0)};
  out.inv_cell = static_cast<f32>(1.0 / side);
  out.reference = reference;
  // From here the grid is the header's own floats, as the shader reads them.
  const f64 ox = static_cast<f64>(out.origin.x), oz = static_cast<f64>(out.origin.y);
  const f64 inv = static_cast<f64>(out.inv_cell);
  const f64 cell = 1.0 / inv;
  const auto count = [&](f64 span) {
    return std::min(static_cast<u32>(std::max(span * inv, 0.0)) + 1u, k_wet_reach_cells_max);
  };
  out.width = count(all.x1 - ox);
  out.height = count(all.z1 - oz);
  const u32 total = out.width * out.height;
  Vector<f32> lows, highs;
  lows.assign(total, 1e30f);
  highs.assign(total, -1e30f);
  const auto index = [&](f64 v, f64 o, u32 n) {
    const f64 c = std::floor((v - o) * inv);
    return c <= 0.0 ? 0u : std::min(static_cast<u32>(c), n - 1u);
  };
  const auto hold = [&](u32 c, f64 low, f64 high) {
    lows[c] = std::min(lows[c], static_cast<f32>(low));
    highs[c] = std::max(highs[c], static_cast<f32>(high));
  };
  const f64 half = 0.5 * cell + static_cast<f64>(k_wet_reach_margin_m);
  for (const WaterShore& s : shores) {
    if (s.stretch_a.w < 0.0f) continue;
    const bool stretch = s.stretch_a.w > 0.0f;
    const Place at = place_from(instances[s.instance], instances[reference]);
    f64 low = 0.0, high = 0.0;
    if (!stretch && !wet_reach_body_heights(s, low, high)) continue;
    const Square q = square_of(s, at);
    const u32 x0 = index(q.x0, ox, out.width), x1 = index(q.x1, ox, out.width);
    const u32 z0 = index(q.z0, oz, out.height), z1 = index(q.z1, oz, out.height);
    for (u32 z = z0; z <= z1; ++z) {
      const f64 cz = oz + (static_cast<f64>(z) + 0.5) * cell;
      for (u32 x = x0; x <= x1; ++x) {
        if (stretch) {
          const f64 cx = ox + (static_cast<f64>(x) + 0.5) * cell;
          if (!stretch_heights(s, cx - at.x, cz - at.z, half, low, high)) continue;
        }
        hold(z * out.width + x, at.y + low, at.y + high);
      }
    }
  }
  // The heights as 16-bit steps over the whole range, rounded away from what they hold.
  const f64 rise = static_cast<f64>(k_wet_reach_rise_m);
  f64 bottom = 1e30, top = -1e30;
  for (u32 c = 0; c < total; ++c) {
    if (lows[c] > highs[c]) continue;
    ++out.cells_held;
    bottom = std::min(bottom, static_cast<f64>(lows[c]) - rise);
    top = std::max(top, static_cast<f64>(highs[c]) + rise);
  }
  if (out.cells_held == 0) return;
  out.base_m = static_cast<f32>(bottom);
  out.step_m = static_cast<f32>(std::max((top - bottom) / 65534.0, 1.0 / 1024.0));
  const f64 base = static_cast<f64>(out.base_m), step = static_cast<f64>(out.step_m);
  cells.resize(total, k_wet_reach_clear);
  for (u32 c = 0; c < total; ++c) {
    if (lows[c] > highs[c]) continue;
    const f64 l = std::floor((static_cast<f64>(lows[c]) - rise - base) / step);
    const f64 h = std::ceil((static_cast<f64>(highs[c]) + rise - base) / step);
    cells[c] = static_cast<u32>(std::clamp(l, 0.0, 65535.0)) |
               (static_cast<u32>(std::clamp(h, 0.0, 65535.0)) << 16u);
  }
  reach = out;
}

// Whether the walk may find something at a point local to the table's reference instance: the
// shader's read (wet_reach.slang, `water_wet_reach_holds`) in its float arithmetic. No table holds
// every point; a point off the grid is in no record's box.
inline bool wet_reach_holds(const WetReach& reach, const Vector<u32>& cells, Vec3 local) noexcept {
  if (reach.width == 0u) return true;
  const f32 cx = std::floor((local.x - reach.origin.x) * reach.inv_cell);
  const f32 cz = std::floor((local.z - reach.origin.y) * reach.inv_cell);
  if (!(cx >= 0.0f && cz >= 0.0f && cx < static_cast<f32>(reach.width) &&
        cz < static_cast<f32>(reach.height)))
    return false;
  const u32 word = cells[static_cast<u32>(cz) * reach.width + static_cast<u32>(cx)];
  const f32 low = reach.base_m + static_cast<f32>(word & 0xffffu) * reach.step_m;
  const f32 high = reach.base_m + static_cast<f32>(word >> 16u) * reach.step_m;
  return local.y >= low && local.y <= high;
}

// The buffer `ResolveParams::water_shores` names: the records, the header right after the last, and
// its cells (none where `reach.width` is 0).
inline void wet_reach_bytes(const Vector<WaterShore>& shores, const WetReach& reach,
                            const Vector<u32>& cells, Vector<u8>& out) {
  const u32 records = static_cast<u32>(shores.size() * sizeof(WaterShore));
  const u32 words = static_cast<u32>(cells.size() * sizeof(u32));
  const u32 header = static_cast<u32>(sizeof(WetReach));
  out.clear();
  out.resize(records + header + words);
  if (records != 0) std::memcpy(out.data(), shores.data(), records);
  std::memcpy(out.data() + records, &reach, header);
  if (words != 0) std::memcpy(out.data() + records + header, cells.data(), words);
}

}  // namespace engine::gfx

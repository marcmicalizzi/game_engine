#pragma once

// **A generated stream shaped like the forest's** (roadmap W252; docs/subsystems/water_live.md, "A
// mixed area"; the stream as water_state.md's "The mixed tier, held to one forest stream (W194)"
// gives it): 3.5 m wide, 0.2 m deep at its normal depth, 0.10 m^3/s, Froude 0.1, its bed carved
// half a metre into a terrain grid whose points stand at the cells' centres; a pool at its head,
// 100 m of run at a slope of 2.8e-4 (Manning's normal depth 0.2 m at n 0.04, the
// pool-riffle class), and 30 m of step-pool at 0.08 below a brink. The stations are the steady
// one-dimensional answer: on the run the M2 drawdown to critical depth at the brink, integrated as
// W251's cases integrate it, every metre and every quarter metre over the last two; on the steep
// reach its own normal depth. A mixed area round it all, x from 0 to 110 m.

#include <core/base/types.h>
#include <core/math/world.h>
#include <systems/water_live/live_water.h>

#include <algorithm>
#include <cmath>
#include <schemas/scene.h>
#include <vector>

namespace engine::water_live_test {

struct MixedStream {
  static constexpr f64 k_cell = 0.25;
  static constexpr f64 k_width = 3.5;
  static constexpr f64 k_discharge = 0.10;
  static constexpr f64 k_q = k_discharge / k_width;  // m^2/s a metre of width
  static constexpr f64 k_manning = 0.04;
  static constexpr f64 k_slope = 2.8e-4;
  static constexpr f64 k_steep = 0.08;
  static constexpr f64 k_run = 100.0;  // the run, x from 0; the brink at its end
  static constexpr f64 k_steep_run = 30.0;
  static constexpr f64 k_centre_z = 4.25;
  static constexpr f64 k_bank = 0.5;  // the banks over the bed
  static constexpr f64 k_g = 9.81;
  static constexpr f64 k_datum = -1.0;
  // The terrain grid: points at the cells' centres, x from -12 m to 132 m, z from -2 m to 10.5 m.
  static constexpr f64 k_grid_x0 = -12.0 + 0.125;
  static constexpr f64 k_grid_z0 = -2.0 + 0.125;
  static constexpr u32 k_grid_nx = 576;
  static constexpr u32 k_grid_nz = 50;

  std::vector<f64> heights;          // the grid, row by row along x
  std::vector<f64> depth, distance;  // the drawdown, from the brink upstream
  scene::WaterChannel channel;
  scene::WaterBody pool;

  static f64 normal_depth(f64 slope) { return std::pow(k_q * k_manning / std::sqrt(slope), 0.6); }
  static f64 critical_depth() { return std::cbrt(k_q * k_q / k_g); }
  /// The channel's floor at x.
  static f64 floor_at(f64 x) { return x <= k_run ? k_slope * (k_run - x) : -k_steep * (x - k_run); }
  /// The run's depth `d` metres above the brink.
  f64 run_depth(f64 d) const {
    if (d <= distance.front()) return depth.front();
    const auto it = std::lower_bound(distance.begin(), distance.end(), d);
    if (it == distance.end()) return depth.back();
    const usize i = static_cast<usize>(it - distance.begin());
    const f64 t = (d - distance[i - 1]) / (distance[i] - distance[i - 1]);
    return depth[i - 1] + t * (depth[i] - depth[i - 1]);
  }
  /// The ground at world (x, z): the grid's bilinear surface.
  bool ground(f64 x, f64 z, f64& out) const {
    const f64 fx = (x - k_grid_x0) / k_cell;
    const f64 fz = (z - k_grid_z0) / k_cell;
    if (!(fx >= 0.0) || !(fz >= 0.0) || fx > k_grid_nx - 1 || fz > k_grid_nz - 1) return false;
    const u32 i = std::min(static_cast<u32>(fx), k_grid_nx - 2);
    const u32 j = std::min(static_cast<u32>(fz), k_grid_nz - 2);
    const f64 u = fx - i;
    const f64 v = fz - j;
    const f64 a = heights[j * k_grid_nx + i] +
                  u * (heights[j * k_grid_nx + i + 1] - heights[j * k_grid_nx + i]);
    const f64 b = heights[(j + 1) * k_grid_nx + i] +
                  u * (heights[(j + 1) * k_grid_nx + i + 1] - heights[(j + 1) * k_grid_nx + i]);
    out = a + v * (b - a);
    return true;
  }
  /// Whether the channel's sheet is drawn at (x, z): inside its wet reach and the half metre under
  /// the bank, along its stations (as `channel_at`'s sheet, for a straight line).
  bool drawn(f64 x, f64 z) const {
    return x >= 0.0 && x <= k_run + k_steep_run && std::fabs(z - k_centre_z) < 0.5 * k_width + 0.5;
  }
  /// The pool at its head: a disc whose level is the first station's.
  bool pool_drawn(f64 x, f64 z) const {
    const f64 dx = x - pool.shape.circle->center.x;
    const f64 dz = z - pool.shape.circle->center.z;
    const f64 r = static_cast<f64>(pool.shape.circle->radius_m);
    return dx * dx + dz * dz <= r * r;
  }
};

inline bool mixed_stream_ground(const void* context, f64 x, f64 z, f64& out) {
  return static_cast<const MixedStream*>(context)->ground(x, z, out);
}

inline bool mixed_stream_drawn(const void* context, bool channel, u32, f64 x, f64 z) {
  const MixedStream& s = *static_cast<const MixedStream*>(context);
  return channel ? s.drawn(x, z) : s.pool_drawn(x, z);
}

inline MixedStream make_mixed_stream() {
  MixedStream s;
  // The M2 drawdown, Simpson's rule in depth (water_live_edge_device_tests.cpp's integration).
  const f64 hc = MixedStream::critical_depth();
  const f64 hn = MixedStream::normal_depth(MixedStream::k_slope);
  const f64 q = MixedStream::k_q;
  const f64 n = MixedStream::k_manning;
  const auto integrand = [&](f64 h) {
    const f64 fr2 = q * q / (MixedStream::k_g * h * h * h);
    const f64 sf = n * n * q * q / std::pow(h, 10.0 / 3.0);
    return (1.0 - fr2) / (sf - MixedStream::k_slope);
  };
  const u32 steps = 200000;
  const f64 top = hn * (1.0 - 1e-6);
  const f64 dh = (top - hc) / steps;
  s.depth.push_back(hc);
  s.distance.push_back(0.0);
  f64 x = 0.0;
  for (u32 i = 0; i < steps; ++i) {
    const f64 a = hc + i * dh;
    x += dh / 6.0 * (integrand(a) + 4.0 * integrand(a + 0.5 * dh) + integrand(a + dh));
    s.depth.push_back(a + dh);
    s.distance.push_back(x);
  }
  // The terrain grid, the channel carved into it.
  s.heights.resize(usize{MixedStream::k_grid_nx} * MixedStream::k_grid_nz);
  for (u32 j = 0; j < MixedStream::k_grid_nz; ++j)
    for (u32 i = 0; i < MixedStream::k_grid_nx; ++i) {
      const f64 gx = MixedStream::k_grid_x0 + i * MixedStream::k_cell;
      const f64 gz = MixedStream::k_grid_z0 + j * MixedStream::k_cell;
      const bool in_bed = std::fabs(gz - MixedStream::k_centre_z) < 0.5 * MixedStream::k_width;
      s.heights[usize{j} * MixedStream::k_grid_nx + i] =
          MixedStream::floor_at(std::max(gx, 0.0)) + (in_bed ? 0.0 : MixedStream::k_bank);
    }
  // The stations.
  std::vector<f64> xs;
  for (u32 i = 0; i < 98; ++i)
    xs.push_back(i);
  for (u32 i = 0; i <= 8; ++i)
    xs.push_back(98.0 + 0.25 * i);
  for (u32 i = 1; i <= 30; ++i)
    xs.push_back(MixedStream::k_run + i);
  const f64 hs = MixedStream::normal_depth(MixedStream::k_steep);
  scene::WaterChannel& c = s.channel;
  c.name = "brook";
  c.manning_n = static_cast<f32>(n);
  for (const f64 px : xs) {
    const bool run = px <= MixedStream::k_run;
    const f64 h = run ? s.run_depth(MixedStream::k_run - px) : hs;
    const f64 v = q / h;
    c.points.push_back(WorldPos{px, MixedStream::floor_at(px) + h, MixedStream::k_centre_z});
    c.width_m.push_back(static_cast<f32>(MixedStream::k_width));
    c.depth_m.push_back(static_cast<f32>(h));
    c.slope.push_back(
        static_cast<f32>(run ? n * n * q * q / std::pow(h, 10.0 / 3.0) : MixedStream::k_steep));
    c.reach.push_back(run ? u8{1} : u8{3});  // pool-riffle, then step-pool
    c.discharge_m3s.push_back(static_cast<f32>(MixedStream::k_discharge));
    c.speed_mps.push_back(static_cast<f32>(v));
    c.froude.push_back(static_cast<f32>(v / std::sqrt(MixedStream::k_g * h)));
    c.wet_left_m.push_back(static_cast<f32>(0.5 * MixedStream::k_width));
    c.wet_right_m.push_back(static_cast<f32>(0.5 * MixedStream::k_width));
    c.flags.push_back(px == MixedStream::k_run ? u16{1} : u16{0});  // the brink: a crest control
  }
  s.pool.name = "head pool";
  s.pool.level_m = c.points.front().y;
  scene::WaterCircle circle;
  circle.center = WorldPos{-6.0, 0.0, MixedStream::k_centre_z};
  circle.radius_m = 5.0f;
  s.pool.shape.circle = circle;
  return s;
}

/// The mixed area round the stream: x from 0 to 110 m, z from 0 to 8.5 m, 0.25 m cells.
inline scene::LiveWater mixed_stream_area() {
  scene::LiveWater area;
  area.name = "brook";
  area.tier = scene::LiveWaterTier::Mixed;
  area.origin = WorldPos{0.0, MixedStream::k_datum, 0.0};
  area.size = Vec2{110.0f, 8.5f};
  area.cell_m = 0.25f;
  area.bed_from_ground = true;
  return area;
}

}  // namespace engine::water_live_test

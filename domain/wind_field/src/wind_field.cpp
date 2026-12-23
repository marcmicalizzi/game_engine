#include "multigrid.h"

#include <core/base/assert.h>
#include <core/math/deterministic.h>
#include <domain/wind_field/wind_field.h>

#include <chrono>
#include <cmath>

// The reference's arithmetic is the grounding page's (docs/experiments/wind-among-obstacles.md);
// the choices that are the engine's are named on docs/subsystems/wind_field.md.

namespace engine::wind_field {

namespace {

// **The tree's own arithmetic** (docs/subsystems/wind_field.md, "Determinism"): the C library's
// pow, log, cos and sin round differently in the last place on MSVC, glibc and LLVM's libc, and a
// last bit here can move a zone's edge or a box's side across a cell centre, so the build calls
// core/math's deterministic ports (fdlibm's: the same bits from every toolchain) and sqrt, which
// IEEE rounds correctly everywhere. A power is exp(b log a): within a few ulp of std::pow, and the
// same bits on every compiler.
f64 power(f64 a, f64 b) noexcept { return a > 0.0 ? det::exp(b * det::log(a)) : 0.0; }
f64 power_1_5(f64 a) noexcept { return a > 0.0 ? a * std::sqrt(a) : 0.0; }

// The extension service's table (wind-among-obstacles.md, "By vegetation"): the share of the open
// wind at 5, 10, 15, 20 and 30 belt heights downwind, by the classes' middle densities.
constexpr f64 k_belt_x[5] = {5.0, 10.0, 15.0, 20.0, 30.0};
constexpr f64 k_belt_density[4] = {0.30, 0.50, 0.70, 1.00};
constexpr f64 k_belt_share[4][5] = {
    {0.50, 0.65, 0.80, 0.85, 1.00},  // deciduous, 25-35 %
    {0.30, 0.50, 0.60, 0.75, 0.95},  // conifer, 40-60 %
    {0.25, 0.35, 0.65, 0.85, 0.95},  // multi-row, 60-80 %
    {0.25, 0.70, 0.90, 0.95, 1.00},  // solid fence (the page's "10 %" at 30 H read as 100 %)
};
// Under 20 % density a belt gives no useful shelter (EC1763); past 30 H the share returns to the
// open wind by 40 H (a choice: the table stops at 30 H, and a step there would show).
constexpr f64 k_belt_least_density = 0.20;
constexpr f64 k_belt_open_x = 40.0;

f64 belt_row(u32 row, f64 x) noexcept {
  const f64* s = k_belt_share[row];
  if (x <= k_belt_x[0]) return s[0];  // held nearer than 5 H: the table has no nearer row
  for (u32 n = 1; n < 5; ++n) {
    if (x <= k_belt_x[n]) {
      const f64 t = (x - k_belt_x[n - 1]) / (k_belt_x[n] - k_belt_x[n - 1]);
      return s[n - 1] + (s[n] - s[n - 1]) * t;
    }
  }
  if (x >= k_belt_open_x) return 1.0;
  const f64 t = (x - k_belt_x[4]) / (k_belt_open_x - k_belt_x[4]);
  return s[4] + (1.0 - s[4]) * t;
}

f64 bilinear(const Heights& g, f64 x, f64 z, bool& inside) noexcept {
  const f64 fx = x / g.cell_m - 0.5;
  const f64 fz = z / g.cell_m - 0.5;
  inside = fx >= 0.0 && fz >= 0.0 && fx <= static_cast<f64>(g.nx - 1) &&
           fz <= static_cast<f64>(g.nz - 1);
  if (!inside) return 0.0;
  u32 i = static_cast<u32>(fx);
  u32 k = static_cast<u32>(fz);
  if (i + 1 >= g.nx) i = g.nx > 1 ? g.nx - 2 : 0;
  if (k + 1 >= g.nz) k = g.nz > 1 ? g.nz - 2 : 0;
  const f64 tx = g.nx > 1 ? fx - static_cast<f64>(i) : 0.0;
  const f64 tz = g.nz > 1 ? fz - static_cast<f64>(k) : 0.0;
  const u32 i1 = g.nx > 1 ? i + 1 : i;
  const u32 k1 = g.nz > 1 ? k + 1 : k;
  const f64 a = g.heights[k * g.nx + i] * (1.0 - tx) + g.heights[k * g.nx + i1] * tx;
  const f64 b = g.heights[k1 * g.nx + i] * (1.0 - tx) + g.heights[k1 * g.nx + i1] * tx;
  return a * (1.0 - tz) + b * tz;
}

// One box seen in the wind's frame: its upwind and leeward extents along x, its centre across,
// URock's effective width and length (the bounding box's times the footprint's share of it), its
// height, and its zones' lengths.
struct WindBox {
  f64 x_up = 0.0;
  f64 x_lee = 0.0;
  f64 z_centre = 0.0;
  f64 width = 0.0;
  f64 height = 0.0;
  f64 cavity = 0.0;
  f64 displacement = 0.0;
};

struct Frame {
  f64 ex_x, ex_z;  // the wind's x axis in the world
  f64 ez_x, ez_z;  // its z axis (across)
  f64 origin_x, origin_z;
};

WindBox wind_box(const Box& b, const Frame& f) noexcept {
  const f64 c = b.axis_x;
  const f64 s = b.axis_z;
  f64 x_min = 1e300, x_max = -1e300, z_min = 1e300, z_max = -1e300;
  for (u32 n = 0; n < 4; ++n) {
    const f64 lx = (n & 1u) ? b.half_x : -b.half_x;
    const f64 lz = (n & 2u) ? b.half_z : -b.half_z;
    const f64 wx = b.x + lx * c - lz * s - f.origin_x;
    const f64 wz = b.z + lx * s + lz * c - f.origin_z;
    const f64 px = wx * f.ex_x + wz * f.ex_z;
    const f64 pz = wx * f.ez_x + wz * f.ez_z;
    x_min = px < x_min ? px : x_min;
    x_max = px > x_max ? px : x_max;
    z_min = pz < z_min ? pz : z_min;
    z_max = pz > z_max ? pz : z_max;
  }
  WindBox out;
  const f64 bbox = (x_max - x_min) * (z_max - z_min);
  const f64 share = bbox > 0.0 ? (4.0 * b.half_x * b.half_z) / bbox : 1.0;
  out.x_up = x_min;
  out.x_lee = x_max;
  out.width = (z_max - z_min) * share;
  const f64 length = (x_max - x_min) * share;
  out.z_centre = 0.5 * (z_min + z_max);
  out.height = b.height;
  out.cavity = cavity_length(out.width, length, b.height);
  out.displacement = displacement_length(out.width, b.height);
  return out;
}

}  // namespace

f64 Reach::reach_down() const noexcept { return lee + k_wake_length * cavity; }

Reach box_reach(const Box& b, u32 sector) noexcept {
  const SectorTo to = sector_to(sector);
  const Frame frame{to.x, to.z, -to.z, to.x, 0.0, 0.0};
  const WindBox w = wind_box(b, frame);
  Reach r;
  r.up = w.x_up;
  r.lee = w.x_lee;
  r.across_min = w.z_centre - 0.5 * w.width;
  r.across_max = w.z_centre + 0.5 * w.width;
  // The footprint's own band: the corners' extent across the wind (the zones' width is the
  // footprint's area over its bounding box's times the box's band, so never wider than this).
  f64 lo = 1e300, hi = -1e300;
  for (u32 n = 0; n < 4; ++n) {
    const f64 lx = (n & 1u) ? b.half_x : -b.half_x;
    const f64 lz = (n & 2u) ? b.half_z : -b.half_z;
    const f64 wx = b.x + lx * b.axis_x - lz * b.axis_z;
    const f64 wz = b.z + lx * b.axis_z + lz * b.axis_x;
    const f64 q = wx * frame.ez_x + wz * frame.ez_z;
    lo = q < lo ? q : lo;
    hi = q > hi ? q : hi;
  }
  r.foot_min = lo;
  r.foot_max = hi;
  r.displacement = w.displacement;
  r.cavity = w.cavity;
  return r;
}

namespace {

bool inside_box(const Box& b, f64 wx, f64 wz) noexcept {
  const f64 dx = wx - b.x;
  const f64 dz = wz - b.z;
  const f64 c = b.axis_x;
  const f64 s = b.axis_z;
  const f64 bx = dx * c + dz * s;
  const f64 bz = -dx * s + dz * c;
  return std::fabs(bx) <= b.half_x && std::fabs(bz) <= b.half_z;
}

// The engine's choice: the profile is held at its value at 2 z0 below that height, so a cell
// nearer the ground than the roughness elements keeps a small positive wind (the log law has none
// there; docs/subsystems/wind_field.md, "Choices that are the engine's").
f64 log_profile(f64 y, f64 z0, f64 ref) noexcept {
  const f64 yy = y < 2.0 * z0 ? 2.0 * z0 : y;
  return det::log(yy / z0) / det::log(ref / z0);
}

// The zones' wind along x at (x, y, z) in the wind's frame, over the reference wind, and its gust
// factor (wind-among-obstacles.md, "The fast models": URock's cavity, wake and displacement; the
// cavity is its equation B3 since W352, the wake's law still the reference's).
// `list` names the boxes to visit, ascending (a bin's, or every box): a box outside its bin's list
// has no zone at the place, and the wake's product keeps the boxes' order, so the bits are those of
// a visit of every box.
void zone_wind(const Vector<WindBox>& boxes, const u32* list, u32 count, f64 x, f64 y, f64 z,
               f64 z0, f64 ref, f64& u, f64& turbulence) noexcept {
  const f64 free = log_profile(y, z0, ref);
  bool cavity = false;
  f64 cavity_u = 0.0;
  f64 wake = 1.0;
  bool displaced = false;
  f64 displaced_u = 0.0;
  turbulence = 1.0;
  for (u32 m = 0; m < count; ++m) {
    const WindBox& b = boxes[list[m]];
    const f64 half = 0.5 * b.width;
    const f64 dz = std::fabs(z - b.z_centre);
    if (!(half > 0.0) || dz >= half) continue;
    const f64 lateral = std::sqrt(1.0 - (dz / half) * (dz / half));
    const f64 u_h = log_profile(b.height, z0, ref);
    const f64 d = x - b.x_lee;
    if (d >= 0.0) {
      const f64 dc = b.cavity * lateral;
      if (dc > 0.0 && d < dc) {
        const f64 hc = b.height * std::sqrt(1.0 - (d / dc) * (d / dc));
        if (y < hc) {
          // URock's B3 (W352; wind-among-obstacles.md, "The cavity's floor, read again"): the
          // roof's wind reversed, times the square of 1 - d / D_z, D_z the cavity's length at this
          // height. Inside the ellipsoid y < hc <= H, so q is positive and D_z is never zero, and
          // y < hc is d < D_z but for the last bit, where the square keeps the value reversed.
          const f64 q = 1.0 - (y / b.height) * (y / b.height);
          const f64 share = 1.0 - d / (dc * std::sqrt(q));
          const f64 value = -u_h * share * share;
          cavity_u = cavity ? (value < cavity_u ? value : cavity_u) : value;
          cavity = true;
          turbulence = turbulence > k_cavity_turbulence ? turbulence : k_cavity_turbulence;
        }
      } else if (dc > 0.0) {
        const f64 dw = k_wake_length * dc;
        if (d < dw) {
          const f64 hw = b.height * std::sqrt(1.0 - (d / dw) * (d / dw));
          if (y < hw) {
            // The recovery law and the wakes' product are the engine's choices, not URock's
            // equation as read (wind-among-obstacles.md, "The fast models", the wake's row).
            wake *= 1.0 - power_1_5(dc / d);
            const f64 t = 1.0 + (k_cavity_turbulence - 1.0) * (1.0 - (d - dc) / (dw - dc));
            turbulence = turbulence > t ? turbulence : t;
          }
        }
      }
    }
    const f64 d_up = b.x_up - x;
    if (d_up > 0.0) {
      const f64 df = b.displacement * lateral;
      if (df > 0.0 && d_up < df) {
        const f64 hd = 0.6 * b.height * std::sqrt(1.0 - (d_up / df) * (d_up / df));
        if (y < hd) {
          const f64 value = u_h * 0.4 * power(y / b.height, 0.16);
          displaced_u = displaced ? (value < displaced_u ? value : displaced_u) : value;
          displaced = true;
        }
      }
    }
  }
  if (cavity) {
    u = cavity_u;
    return;
  }
  u = free * wake;
  if (displaced && displaced_u < u) u = displaced_u;
}

}  // namespace

SectorTo sector_to(u32 sector) noexcept {
  // cos and sin of s * 22.5 degrees, s = 0..4, to 17 digits (the nearest doubles); the other
  // quadrants by exact sign changes and swaps, so the table is the same bits everywhere and the
  // axis sectors are exactly 0 and 1 where cos(pi / 2) in floating point is 6e-17.
  constexpr f64 k_quarter[5] = {1.0, 0.92387953251128674, 0.70710678118654757, 0.38268343236508978,
                                0.0};
  const u32 s = sector % k_sectors;
  const u32 q = s / 4, r = s % 4;
  const f64 c = k_quarter[r], n = k_quarter[4 - r];
  switch (q) {
    case 0: return SectorTo{c, n};
    case 1: return SectorTo{-n, c};
    case 2: return SectorTo{-c, -n};
    default: return SectorTo{n, -c};
  }
}

f64 cavity_length(f64 w, f64 l, f64 h) noexcept {
  if (!(w > 0.0) || !(l > 0.0) || !(h > 0.0)) return 0.0;
  return 1.8 * w / (power(l / h, 0.3) * (1.0 + 0.24 * w / h));
}

f64 displacement_length(f64 w, f64 h) noexcept {
  if (!(w > 0.0) || !(h > 0.0)) return 0.0;
  return 1.5 * w / (1.0 + 0.8 * w / h);
}

CanyonRegime canyon_regime(f64 h, f64 street_w) noexcept {
  const f64 r = street_w > 0.0 ? h / street_w : 1e300;
  if (r < k_wake_interference_hw) return CanyonRegime::isolated_roughness;
  if (r < k_skimming_hw) return CanyonRegime::wake_interference;
  return CanyonRegime::skimming;
}

f64 windbreak_share(f64 x_over_h, f64 density) noexcept {
  if (!(x_over_h > 0.0) || !(density > k_belt_least_density)) return 1.0;
  const f64 d = density > 1.0 ? 1.0 : density;
  if (d <= k_belt_density[0]) {
    const f64 t = (d - k_belt_least_density) / (k_belt_density[0] - k_belt_least_density);
    return 1.0 + (belt_row(0, x_over_h) - 1.0) * t;
  }
  for (u32 r = 1; r < 4; ++r) {
    if (d <= k_belt_density[r]) {
      const f64 t = (d - k_belt_density[r - 1]) / (k_belt_density[r] - k_belt_density[r - 1]);
      return belt_row(r - 1, x_over_h) + (belt_row(r, x_over_h) - belt_row(r - 1, x_over_h)) * t;
    }
  }
  return belt_row(3, x_over_h);
}

f64 canopy_share(f64 z_over_h, f64 attenuation) noexcept {
  if (z_over_h >= 1.0) return 1.0;
  const f64 z = z_over_h < 0.0 ? 0.0 : z_over_h;
  return det::exp(attenuation * (z - 1.0));
}

f64 ridge_speed_up(f64 height, f64 half_length, bool two_dimensional) noexcept {
  if (!(half_length > 0.0)) return 0.0;
  return (two_dimensional ? 2.0 : 1.6) * height / half_length;
}

f64 max_upwind_slope(const Heights& ground, u32 i, u32 k, f64 to_x, f64 to_z,
                     f64 search_m) noexcept {
  if (ground.heights == nullptr || i >= ground.nx || k >= ground.nz) return 0.0;
  const f64 len = std::sqrt(to_x * to_x + to_z * to_z);
  if (!(len > 0.0)) return 0.0;
  const f64 fx = -to_x / len;
  const f64 fz = -to_z / len;
  const f64 cx = (static_cast<f64>(i) + 0.5) * ground.cell_m;
  const f64 cz = (static_cast<f64>(k) + 0.5) * ground.cell_m;
  const f64 h0 = ground.heights[k * ground.nx + i];
  bool any = false;
  f64 best = 0.0;
  const u32 steps = static_cast<u32>(search_m / ground.cell_m);
  for (u32 n = 1; n <= steps; ++n) {
    const f64 d = static_cast<f64>(n) * ground.cell_m;
    bool inside = false;
    const f64 h = bilinear(ground, cx + fx * d, cz + fz * d, inside);
    if (!inside) break;
    const f64 t = (h - h0) / d;
    best = any ? (t > best ? t : best) : t;
    any = true;
  }
  return any ? best : 0.0;
}

f64 free_profile(const BlockField& field, f64 y_m) noexcept {
  return log_profile(y_m, field.z0_m, field.ref_m);
}

namespace {

inline u32 cell_index(const BlockField& f, u32 i, u32 j, u32 k) noexcept {
  return static_cast<u32>((static_cast<u64>(k) * f.ny + j) * f.nx + i);
}
inline u32 u_index(const BlockField& f, u32 i, u32 j, u32 k) noexcept {
  return static_cast<u32>((static_cast<u64>(k) * f.ny + j) * (f.nx + 1) + i);
}
inline u32 v_index(const BlockField& f, u32 i, u32 j, u32 k) noexcept {
  return static_cast<u32>((static_cast<u64>(k) * (f.ny + 1) + j) * f.nx + i);
}
inline u32 w_index(const BlockField& f, u32 i, u32 j, u32 k) noexcept {
  return static_cast<u32>((static_cast<u64>(k) * f.ny + j) * f.nx + i);
}

// The six faces of a cell that the adjustment may move: bit 0 west, 1 east, 2 ground side, 3 top
// side, 4 south (k - 1), 5 north. A face is fixed at zero where it touches a solid cell or the
// ground; the domain's other sides are open (lambda 0 beyond them).
u8 open_faces(const BlockField& f, u32 i, u32 j, u32 k) noexcept {
  u8 m = 0;
  if (i == 0 || !f.solid[cell_index(f, i - 1, j, k)]) m |= 1u;
  if (i + 1 == f.nx || !f.solid[cell_index(f, i + 1, j, k)]) m |= 2u;
  if (j > 0 && !f.solid[cell_index(f, i, j - 1, k)]) m |= 4u;
  if (j + 1 == f.ny || !f.solid[cell_index(f, i, j + 1, k)]) m |= 8u;
  if (k == 0 || !f.solid[cell_index(f, i, j, k - 1)]) m |= 16u;
  if (k + 1 == f.nz || !f.solid[cell_index(f, i, j, k + 1)]) m |= 32u;
  return m;
}

f64 cell_divergence(const BlockField& f, u32 i, u32 j, u32 k) noexcept {
  const f64 du = f.u[u_index(f, i + 1, j, k)] - f.u[u_index(f, i, j, k)];
  const f64 dv = f.v[v_index(f, i, j + 1, k)] - f.v[v_index(f, i, j, k)];
  const f64 dw = f.w[w_index(f, i, j, k + 1)] - f.w[w_index(f, i, j, k)];
  return du / f.cell_m + dv / f.cell_y_m + dw / f.cell_m;
}

// **Young's optimum for the vertical line relaxation** (W293; wind_field.md, "The solve"). On the
// grid with no box, the line-Jacobi iteration's slowest mode is the lowest one each way: λ 0 one
// cell past either side across (sin, θ = π / (n + 1)) and past the top, the ground closed (cos, θ =
// π / (2 ny + 1)); its eigenvalue is μ = 2 cx (cos θx + cos θz) / (4 cx + 2 cy (1 − cos θy)), the
// three-dimensional form of the line case Mahmoodi Darian (2025) writes for two, and the ordering
// (columns by colour within a plane, planes in order) is consistent, so ω = 2 / (1 + √(1 − μ²)).
// The boxes' closed faces are not in it; the measured sweeps say how near it stays
// (wind_field.md). core/math's cosine, so ω is the same bits on every toolchain.
f64 fitted_omega(u32 nx, u32 ny, u32 nz, f64 cx, f64 cy) noexcept {
  constexpr f64 k_pi = 3.14159265358979323846;
  const f64 tx = k_pi / static_cast<f64>(nx + 1);
  const f64 tz = k_pi / static_cast<f64>(nz + 1);
  const f64 ty = k_pi / static_cast<f64>(2 * ny + 1);
  const f64 mu =
      2.0 * cx * (det::cos(tx) + det::cos(tz)) / (4.0 * cx + 2.0 * cy * (1.0 - det::cos(ty)));
  return 2.0 / (1.0 + std::sqrt(1.0 - mu * mu));
}

}  // namespace

f64 max_divergence(const BlockField& f) noexcept {
  f64 worst = 0.0;
  for (u32 k = 0; k < f.nz; ++k)
    for (u32 j = 0; j < f.ny; ++j)
      for (u32 i = 0; i < f.nx; ++i) {
        if (f.solid[cell_index(f, i, j, k)]) continue;
        const f64 d = std::fabs(cell_divergence(f, i, j, k)) * f.cell_m;
        worst = d > worst ? d : worst;
      }
  return worst;
}

u64 build_bytes(u32 nx, u32 ny, u32 nz, bool by_multigrid) noexcept {
  const u64 cells = u64{nx} * ny * nz;
  const u64 faces = (u64{nx} + 1u) * ny * nz + u64{nx} * (u64{ny} + 1u) * nz +
                    u64{nx} * ny * (u64{nz} + 1u);
  const u64 field = (faces + cells) * sizeof(f64) + cells * sizeof(u8);  // and the gusts, solid
  if (by_multigrid) return field + multigrid::solve_bytes(nx, ny, nz);
  // λ, div0 and the open faces a cell, and the column solve's two planes of doubles.
  return field + cells * (2u * sizeof(f64) + sizeof(u8)) + u64{nx} * ny * 2u * sizeof(f64);
}

bool build_block_field(const BlockDesc& desc, BlockField& f, std::string* error) {
  f = BlockField{};
  auto refuse = [error](const char* why) {
    if (error != nullptr) *error = why;
    return false;
  };
  if (desc.nx == 0 || desc.ny == 0 || desc.nz == 0) return refuse("the grid has no cells");
  if (!(desc.cell_m > 0.0) || !(desc.cell_y_m > 0.0)) return refuse("a cell is not over zero");
  if (!(desc.z0_m > 0.0)) return refuse("the roughness z0 is not over zero");
  if (!(desc.ref_m > desc.z0_m)) return refuse("the reference height is not over z0");
  if (!(desc.alpha_h > 0.0) || !(desc.alpha_v > 0.0)) return refuse("a modulus is not over zero");
  if (!(desc.sor_omega >= 0.0) || !(desc.sor_omega < 2.0))
    return refuse("the over-relaxation is neither 0 (fitted) nor inside (0, 2)");
  if (desc.sector >= k_sectors) return refuse("the sector is not one of the sixteen");
  {
    // Every array is indexed in u32: the largest is a face array, one cell longer on an axis.
    // (n + 1) * m * l = cells + cells / n, largest for the shortest axis n.
    const u64 nx = desc.nx, ny = desc.ny, nz = desc.nz;
    const u64 limit = u64{0xffffffffu};
    if (nx > limit / ny || nx * ny > limit / nz)
      return refuse("the grid's arrays pass 2^32 entries");
    const u64 cells = nx * ny * nz;
    const u64 shortest = nx < ny ? (nx < nz ? nx : nz) : (ny < nz ? ny : nz);
    if (cells + cells / shortest > limit) return refuse("the grid's arrays pass 2^32 entries");
    // A multigrid's arrays have an empty cell round the plan and an empty layer over the top.
    if (desc.multigrid && !multigrid::layout_fits(desc.nx, desc.ny, desc.nz))
      return refuse("the grid's arrays pass 2^32 entries");
  }
  const u32 box_count = desc.boxes != nullptr ? desc.box_count : 0;
  const auto zones_start = std::chrono::steady_clock::now();
  f.nx = desc.nx;
  f.ny = desc.ny;
  f.nz = desc.nz;
  f.cell_m = desc.cell_m;
  f.cell_y_m = desc.cell_y_m;
  f.z0_m = desc.z0_m;
  f.ref_m = desc.ref_m;
  const u64 cells = static_cast<u64>(f.nx) * f.ny * f.nz;
  f.solid.resize(static_cast<u32>(cells), u8{0});
  f.turbulence.resize(static_cast<u32>(cells), 1.0);
  f.u.resize(static_cast<u32>(static_cast<u64>(f.nx + 1) * f.ny * f.nz), 0.0);
  f.v.resize(static_cast<u32>(static_cast<u64>(f.nx) * (f.ny + 1) * f.nz), 0.0);
  f.w.resize(static_cast<u32>(static_cast<u64>(f.nx) * f.ny * (f.nz + 1)), 0.0);

  const SectorTo to = sector_to(desc.sector);
  Frame frame{to.x, to.z, -to.z, to.x, desc.origin_x, desc.origin_z};
  Vector<WindBox> boxes;
  boxes.resize(box_count);
  for (u32 n = 0; n < box_count; ++n)
    boxes[n] = wind_box(desc.boxes[n], frame);

  const f64 h = f.cell_m;
  const f64 hy = f.cell_y_m;
  auto world_x = [&](f64 x, f64 z) { return frame.origin_x + x * frame.ex_x + z * frame.ez_x; };
  auto world_z = [&](f64 x, f64 z) { return frame.origin_z + x * frame.ex_z + z * frame.ez_z; };

  // The solid cells: a cell is solid where its centre stands inside a box below its roof.
  for (u32 k = 0; k < f.nz; ++k)
    for (u32 i = 0; i < f.nx; ++i) {
      const f64 x = (static_cast<f64>(i) + 0.5) * h;
      const f64 z = (static_cast<f64>(k) + 0.5) * h;
      const f64 wx = world_x(x, z);
      const f64 wz = world_z(x, z);
      for (u32 n = 0; n < box_count; ++n) {
        const Box& b = desc.boxes[n];
        if (!inside_box(b, wx, wz)) continue;
        for (u32 j = 0; j < f.ny; ++j)
          if ((static_cast<f64>(j) + 0.5) * hy < b.height) f.solid[cell_index(f, i, j, k)] = 1;
      }
    }

  // **The zones binned** (W271): bins of k_zone_bin_cells cells over the grid's plan in the wind's
  // frame, each listing, in the boxes' order, the boxes whose zones' rectangle meets it: the
  // displacement ahead of the upwind face to the wake's end behind the lee face, across the zones'
  // band (zone_wind gives a box nothing outside it). A place's bin is floor(x / side), and floor is
  // monotonic, so a place inside a rectangle is in a bin the rectangle met. Unbinned is one bin.
  const u32 bin_cells = desc.bin ? k_zone_bin_cells : (f.nx > f.nz ? f.nx : f.nz) + 1u;
  const f64 bin_m = static_cast<f64>(bin_cells) * h;
  const u32 bins_x = f.nx / bin_cells + 1u, bins_z = f.nz / bin_cells + 1u;
  auto bin_of = [&](f64 v, u32 bins) {
    const f64 b = std::floor(v / bin_m);
    return !(b >= 0.0) ? 0u : b >= static_cast<f64>(bins) ? bins - 1u : static_cast<u32>(b);
  };
  Vector<u32> bin_first;
  bin_first.resize(bins_x * bins_z + 1u, 0u);
  Vector<u32> bin_boxes;
  for (u32 pass = 0; pass < 2; ++pass) {
    // Pass 0 counts each bin's boxes, pass 1 writes them after the prefix sum.
    Vector<u32> at;
    if (pass == 1) {
      for (u32 b = 0; b < bins_x * bins_z; ++b)
        bin_first[b + 1] += bin_first[b];
      bin_boxes.resize(bin_first[bins_x * bins_z], 0u);
      at.resize(bins_x * bins_z, 0u);
      for (u32 b = 0; b < bins_x * bins_z; ++b)
        at[b] = bin_first[b];
    }
    for (u32 n = 0; n < box_count; ++n) {
      const WindBox& b = boxes[n];
      const f64 half = 0.5 * b.width;
      if (!(half > 0.0)) continue;
      // A cell's slack each side, so a place the zones' own arithmetic rounds in is never a bin
      // the rectangle's rounding left out.
      const f64 x_hi = b.x_lee + k_wake_length * b.cavity + h;
      const f64 x_lo = b.x_up - b.displacement - h;
      const f64 z_lo = b.z_centre - half - h, z_hi = b.z_centre + half + h;
      // Zones wholly off the grid's plan meet no place of it.
      if (desc.bin && (x_hi < 0.0 || x_lo > static_cast<f64>(f.nx) * h || z_hi < 0.0 ||
                       z_lo > static_cast<f64>(f.nz) * h))
        continue;
      const u32 i0 = bin_of(x_lo, bins_x), i1 = bin_of(x_hi, bins_x);
      const u32 k0 = bin_of(z_lo, bins_z), k1 = bin_of(z_hi, bins_z);
      for (u32 bk = k0; bk <= k1; ++bk)
        for (u32 bi = i0; bi <= i1; ++bi) {
          const u32 bin = bk * bins_x + bi;
          if (pass == 0)
            ++bin_first[bin + 1];
          else
            bin_boxes[at[bin]++] = n;
        }
    }
  }

  // The zones' field on the x faces, and the gusts' factor at the cell centres.
  for (u32 k = 0; k < f.nz; ++k) {
    const f64 z = (static_cast<f64>(k) + 0.5) * h;
    const u32 row = bin_of(z, bins_z) * bins_x;
    for (u32 j = 0; j < f.ny; ++j) {
      const f64 y = (static_cast<f64>(j) + 0.5) * hy;
      for (u32 i = 0; i <= f.nx; ++i) {
        const bool west_solid = i > 0 && f.solid[cell_index(f, i - 1, j, k)];
        const bool east_solid = i < f.nx && f.solid[cell_index(f, i, j, k)];
        f64 u = 0.0, t = 1.0;
        if (!west_solid && !east_solid) {
          const f64 x = static_cast<f64>(i) * h;
          const u32 bin = row + bin_of(x, bins_x);
          const u32 first = bin_first[bin], count = bin_first[bin + 1] - first;
          zone_wind(boxes, bin_boxes.data() + first, count, x, y, z, f.z0_m, f.ref_m, u, t);
          ++f.zone_places;
          f.zone_visits += count;
        }
        f.u[u_index(f, i, j, k)] = u;
      }
      for (u32 i = 0; i < f.nx; ++i) {
        f64 u = 0.0, t = 1.0;
        const f64 x = (static_cast<f64>(i) + 0.5) * h;
        const u32 bin = row + bin_of(x, bins_x);
        const u32 first = bin_first[bin], count = bin_first[bin + 1] - first;
        zone_wind(boxes, bin_boxes.data() + first, count, x, y, z, f.z0_m, f.ref_m, u, t);
        ++f.zone_places;
        f.zone_visits += count;
        f.turbulence[cell_index(f, i, j, k)] = f.solid[cell_index(f, i, j, k)] ? 0.0 : t;
      }
    }
  }

  f.zone_seconds =
      std::chrono::duration<f64>(std::chrono::steady_clock::now() - zones_start).count();
  f.divergence_before = max_divergence(f);
  if (!desc.solve) {
    f.divergence_after = f.divergence_before;
    return true;
  }

  // **The mass-consistent step** (Sherman's variational form as URock writes it): u = u0 + ½ α_h²
  // ∂λ/∂x, v = v0 + ½ α_v² ∂λ/∂y, w = w0 + ½ α_h² ∂λ/∂z, with ∇·u = 0; so in each fluid cell
  // Σ c_n (λ_n − λ) = −2 div0 over its open faces, c = α² / h², λ = 0 beyond the open sides.
  // **Vertical line over-relaxation** (W293; wind_field.md, "The solve"): each column's fluid cells
  // are solved together for their vertical coupling (a tridiagonal system, by elimination down and
  // substitution up) and the column over-relaxed towards that solution, the columns of a plane in
  // two colours by the parity of i, the planes in order of k. On a city tile's 4 m by 2 m cells
  // with α_v 3 the vertical coupling cy is 36 times the horizontal cx, which held point relaxation
  // at a fixed ω of 1.8 to thousands of sweeps; a column solve takes the strong coupling whole. One
  // fixed order and no threads, so the bytes depend on nothing but the desc.
  const f64 cx = desc.alpha_h * desc.alpha_h / (h * h);
  const f64 cy = desc.alpha_v * desc.alpha_v / (hy * hy);
  // The solve's arrays, cell for cell the field's for the line solve and padded for the multigrid
  // (src/multigrid.h, `Layout`): `slot` is where a cell is in them.
  multigrid::Layout grid;
  if (desc.multigrid) {
    grid = multigrid::layout_of(f.nx, f.ny, f.nz);
  } else {
    grid.row = f.nx;
    grid.plane = f.nx * f.ny;
    grid.entries = static_cast<u32>(cells);
  }
  const auto slot = [&grid](u32 i, u32 j, u32 k) {
    return grid.origin + k * grid.plane + j * grid.row + i;
  };
  Vector<f64> lambda;
  lambda.resize(grid.entries, 0.0);
  Vector<f64> div0;
  div0.resize(grid.entries, 0.0);
  Vector<u8> faces;
  faces.resize(grid.entries, u8{0});
  for (u32 k = 0; k < f.nz; ++k)
    for (u32 j = 0; j < f.ny; ++j)
      for (u32 i = 0; i < f.nx; ++i) {
        if (f.solid[cell_index(f, i, j, k)]) continue;
        const u32 c = slot(i, j, k);
        div0[c] = cell_divergence(f, i, j, k);
        faces[c] = open_faces(f, i, j, k);
        // The multigrid reads all four neighbours across and trusts a closed side's to be 0.
        ENGINE_ASSERT(!desc.multigrid ||
                          (((faces[c] & 1u) || f.solid[cell_index(f, i - 1, j, k)]) &&
                           ((faces[c] & 2u) || f.solid[cell_index(f, i + 1, j, k)]) &&
                           ((faces[c] & 16u) || f.solid[cell_index(f, i, j, k - 1)]) &&
                           ((faces[c] & 32u) || f.solid[cell_index(f, i, j, k + 1)])),
                      "wind_field: a closed side of a fluid cell has a solid cell behind it");
      }
  u32 iteration = 0;
  // **By multigrid** (W298; wind_field.md, "The solve by multigrid"; src/multigrid.cpp): the same
  // system to the same tolerance, the line relaxation below then given no sweep to do.
  if (desc.multigrid) {
    const multigrid::System system{grid,         cx,          cy,           h,
                                   faces.data(), div0.data(), lambda.data()};
    const multigrid::Limits limits{desc.tolerance, desc.max_iterations, desc.stop,
                                   desc.stop_context};
    const multigrid::Outcome solved = multigrid::solve(system, limits);
    iteration = solved.sweeps;
    f.iterations = solved.sweeps;
    f.cycles = solved.cycles;
    f.cell_sweeps = solved.cell_sweeps;
    f.cycle_factor = solved.last_factor;
    f.omega = 1.0;
    if (solved.end == multigrid::End::stopped) return refuse("the build was stopped");
    // Refused and never solved again by the other solver: a tile whose solve diverged is a fault to
    // be seen, not a field to be handed on.
    if (solved.end == multigrid::End::diverged) return refuse("the multigrid solve diverged");
  } else {
    f.omega = desc.sor_omega > 0.0 ? desc.sor_omega : fitted_omega(f.nx, f.ny, f.nz, cx, cy);
  }
  const u32 line_sweeps = desc.multigrid ? 0u : desc.max_iterations;
  auto neighbours = [&](u32 i, u32 j, u32 k, u8 m, f64& sum, f64& weight) {
    sum = 0.0;
    weight = 0.0;
    if (m & 1u) {
      weight += cx;
      if (i > 0) sum += cx * lambda[static_cast<u32>(cell_index(f, i - 1, j, k))];
    }
    if (m & 2u) {
      weight += cx;
      if (i + 1 < f.nx) sum += cx * lambda[static_cast<u32>(cell_index(f, i + 1, j, k))];
    }
    if (m & 4u) {
      weight += cy;
      sum += cy * lambda[static_cast<u32>(cell_index(f, i, j - 1, k))];
    }
    if (m & 8u) {
      weight += cy;
      if (j + 1 < f.ny) sum += cy * lambda[static_cast<u32>(cell_index(f, i, j + 1, k))];
    }
    if (m & 16u) {
      weight += cx;
      if (k > 0) sum += cx * lambda[static_cast<u32>(cell_index(f, i, j, k - 1))];
    }
    if (m & 32u) {
      weight += cx;
      if (k + 1 < f.nz) sum += cx * lambda[static_cast<u32>(cell_index(f, i, j, k + 1))];
    }
  };
  // One plane's elimination: for each of its cells (row j, column i), the reciprocal of the pivot
  // left after the cells below it in its column, and the right-hand side carried up (then, on the
  // way back down, the column's solution). Two planes of doubles, never a cell's worth of memory.
  const u32 plane = f.nx * f.ny;
  Vector<f64> pivot;
  pivot.resize(desc.multigrid ? 0u : plane, 0.0);
  Vector<f64> carry;
  carry.resize(desc.multigrid ? 0u : plane, 0.0);
  const f64 omega = f.omega;
  for (; iteration < line_sweeps; ++iteration) {
    // A stop asked (W271): a city tile's sector is up to max_iterations sweeps of millions of
    // cells, so the owner's release is answered here, before each sweep, and not after the tile.
    if (desc.stop != nullptr && desc.stop(desc.stop_context)) {
      f.iterations = iteration;
      return refuse("the build was stopped");
    }
    for (u32 k = 0; k < f.nz; ++k) {
      const u32 base = k * plane;
      for (u32 colour = 0; colour < 2; ++colour) {
        // Down the columns (j ascending): the open faces' weight and the horizontal neighbours'
        // λ (the other colour's, and the planes either side) on the diagonal and the right-hand
        // side, the coupling to the cell below eliminated. A cell with no open face (a solid one)
        // is not in the system; one whose face below is open has a fluid cell below in its column.
        for (u32 j = 0; j < f.ny; ++j) {
          const u32 row = j * f.nx;
          for (u32 i = colour; i < f.nx; i += 2) {
            const u32 c = base + row + i;
            const u8 m = faces[c];
            if (m == 0) continue;
            f64 weight = 0.0, sum = 0.0;
            if (m & 1u) {
              weight += cx;
              if (i > 0) sum += lambda[c - 1];
            }
            if (m & 2u) {
              weight += cx;
              if (i + 1 < f.nx) sum += lambda[c + 1];
            }
            if (m & 16u) {
              weight += cx;
              if (k > 0) sum += lambda[c - plane];
            }
            if (m & 32u) {
              weight += cx;
              if (k + 1 < f.nz) sum += lambda[c + plane];
            }
            f64 rhs = cx * sum + 2.0 * div0[c];
            if (m & 8u) weight += cy;  // above: a fluid cell, or λ 0 past the top
            const u32 p = row + i;
            if (m & 4u) {
              weight += cy;
              const f64 below = pivot[p - f.nx];
              weight -= cy * cy * below;
              rhs += cy * carry[p - f.nx] * below;
            }
            // The column is an M-matrix with λ 0 past its top, so every pivot is over zero; a
            // pivot that is not (a sealed pocket of air, which boxes standing on the floor cannot
            // make) leaves that cell's λ where it is.
            pivot[p] = weight > 0.0 ? 1.0 / weight : 0.0;
            carry[p] = rhs;
          }
        }
        // Back up the columns (j descending): each cell's solution from the one above it, and λ
        // over-relaxed towards it.
        for (u32 j = f.ny; j-- > 0;) {
          const u32 row = j * f.nx;
          for (u32 i = colour; i < f.nx; i += 2) {
            const u32 c = base + row + i;
            const u8 m = faces[c];
            if (m == 0) continue;
            const u32 p = row + i;
            if (!(pivot[p] > 0.0)) continue;
            f64 x = carry[p];
            if ((m & 8u) && j + 1 < f.ny) x += cy * carry[p + f.nx];
            x *= pivot[p];
            carry[p] = x;
            lambda[c] += omega * (x - lambda[c]);
          }
        }
      }
    }
    // The divergence is read every eighth sweep: a line sweep converges in tens to hundreds of
    // sweeps where the point sweep took thousands, so a check every sixteenth overshot by more.
    if ((iteration & 7u) != 7u) continue;
    // The divergence the field would have now: div0 + ½ Σ c (λ_n − λ).
    f64 worst = 0.0;
    for (u32 k = 0; k < f.nz; ++k)
      for (u32 j = 0; j < f.ny; ++j)
        for (u32 i = 0; i < f.nx; ++i) {
          const u32 c = static_cast<u32>(cell_index(f, i, j, k));
          if (f.solid[c]) continue;
          f64 sum, weight;
          neighbours(i, j, k, faces[c], sum, weight);
          const f64 d = std::fabs(div0[c] + 0.5 * (sum - weight * lambda[c])) * h;
          worst = d > worst ? d : worst;
        }
    if (worst < desc.tolerance) {
      ++iteration;
      break;
    }
  }
  f.iterations = iteration;
  if (!desc.multigrid) f.cell_sweeps = cells * iteration;

  // The faces moved by the gradient of λ (zero beyond the open sides); fixed faces keep zero.
  auto lam = [&](i64 i, i64 j, i64 k) -> f64 {
    if (i < 0 || j < 0 || k < 0 || i >= i64{f.nx} || j >= i64{f.ny} || k >= i64{f.nz}) return 0.0;
    return lambda[slot(static_cast<u32>(i), static_cast<u32>(j), static_cast<u32>(k))];
  };
  auto solid_at = [&](i64 i, i64 j, i64 k) -> bool {
    if (j < 0) return true;  // the ground
    if (i < 0 || k < 0 || i >= i64{f.nx} || j >= i64{f.ny} || k >= i64{f.nz}) return false;
    return f.solid[cell_index(f, static_cast<u32>(i), static_cast<u32>(j), static_cast<u32>(k))];
  };
  const f64 gx = 0.5 * desc.alpha_h * desc.alpha_h / h;
  const f64 gy = 0.5 * desc.alpha_v * desc.alpha_v / hy;
  for (u32 k = 0; k < f.nz; ++k)
    for (u32 j = 0; j < f.ny; ++j)
      for (u32 i = 0; i <= f.nx; ++i) {
        if (solid_at(i64{i} - 1, j, k) || solid_at(i, j, k)) continue;
        f.u[u_index(f, i, j, k)] += gx * (lam(i, j, k) - lam(i64{i} - 1, j, k));
      }
  for (u32 k = 0; k < f.nz; ++k)
    for (u32 j = 0; j <= f.ny; ++j)
      for (u32 i = 0; i < f.nx; ++i) {
        if (solid_at(i, i64{j} - 1, k) || solid_at(i, j, k)) continue;
        f.v[v_index(f, i, j, k)] += gy * (lam(i, j, k) - lam(i, i64{j} - 1, k));
      }
  for (u32 k = 0; k <= f.nz; ++k)
    for (u32 j = 0; j < f.ny; ++j)
      for (u32 i = 0; i < f.nx; ++i) {
        if (solid_at(i, j, i64{k} - 1) || solid_at(i, j, k)) continue;
        f.w[w_index(f, i, j, k)] += gx * (lam(i, j, k) - lam(i, j, i64{k} - 1));
      }
  f.divergence_after = max_divergence(f);
  return true;
}

Response response_at(const BlockField& f, u32 i, u32 j, u32 k) noexcept {
  Response r;
  if (i >= f.nx || j >= f.ny || k >= f.nz || f.solid[cell_index(f, i, j, k)]) {
    r.along = 0.0;
    r.turbulence = 0.0;
    return r;
  }
  const f64 free = free_profile(f, (static_cast<f64>(j) + 0.5) * f.cell_y_m);
  const f64 u = 0.5 * (f.u[u_index(f, i, j, k)] + f.u[u_index(f, i + 1, j, k)]);
  const f64 v = 0.5 * (f.v[v_index(f, i, j, k)] + f.v[v_index(f, i, j + 1, k)]);
  const f64 w = 0.5 * (f.w[w_index(f, i, j, k)] + f.w[w_index(f, i, j, k + 1)]);
  r.along = u / free;
  r.up = v / free;
  r.across = w / free;
  r.turbulence = f.turbulence[cell_index(f, i, j, k)];
  return r;
}

f64 flow_ratio(const BlockField& f, u32 i, u32 k0, u32 k1, u32 j1) noexcept {
  if (i > f.nx) return 0.0;
  f64 flow = 0.0, open = 0.0;
  for (u32 k = k0; k < k1 && k < f.nz; ++k)
    for (u32 j = 0; j < j1 && j < f.ny; ++j) {
      flow += f.u[u_index(f, i, j, k)];
      open += free_profile(f, (static_cast<f64>(j) + 0.5) * f.cell_y_m);
    }
  return open > 0.0 ? flow / open : 0.0;
}

Encoded encode(const Response& r, bool* clamped) noexcept {
  bool any = false;
  auto q = [&any](f64 x) -> i8 {
    const long n = std::lround(x * k_response_steps);
    if (n < -128 || n > 127) any = true;
    return static_cast<i8>(n < -128 ? -128 : (n > 127 ? 127 : n));
  };
  Encoded e;
  e.along = q(r.along);
  e.across = q(r.across);
  e.up = q(r.up);
  const long t = std::lround(r.turbulence * k_turbulence_steps);
  if (t < 0 || t > 255) any = true;
  e.turbulence = static_cast<u8>(t < 0 ? 0 : (t > 255 ? 255 : t));
  if (clamped != nullptr) *clamped = any;
  return e;
}

Response decode(Encoded e) noexcept {
  Response r;
  r.along = static_cast<f64>(e.along) / k_response_steps;
  r.across = static_cast<f64>(e.across) / k_response_steps;
  r.up = static_cast<f64>(e.up) / k_response_steps;
  r.turbulence = static_cast<f64>(e.turbulence) / k_turbulence_steps;
  return r;
}

u32 encode_layer(const BlockField& f, u32 j, Vector<Encoded>& out) {
  out.clear();
  if (j >= f.ny) return 0;
  out.resize(f.nx * f.nz, Encoded{});
  u32 clamped = 0;
  for (u32 k = 0; k < f.nz; ++k)
    for (u32 i = 0; i < f.nx; ++i) {
      bool c = false;
      out[k * f.nx + i] = encode(response_at(f, i, j, k), &c);
      clamped += c ? 1u : 0u;
    }
  return clamped;
}

}  // namespace engine::wind_field

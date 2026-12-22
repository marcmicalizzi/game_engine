#include "multigrid.h"

#include <core/base/assert.h>
#include <core/containers/vector.h>

#include <algorithm>
#include <cmath>
#include <limits>

// The method and its numbers are docs/experiments/wind-field-multigrid.md's; what the engine chose
// is on docs/subsystems/wind_field.md, "The solve by multigrid".

namespace engine::wind_field::multigrid {

namespace {

inline f64 wide(f32 v) noexcept { return static_cast<f64>(v); }

// **The build's own grid**: a face's coupling is one of two numbers and its cell's mask says which
// faces are open, so a cell's weights are looked up by its mask and nothing in a loop tests a bit.
// A solid cell and a place outside the grid hold lambda 0 and mask 0.
struct FineOperator {
  using Value = f64;
  const u8* faces = nullptr;
  const f64* div0 = nullptr;
  f64* x = nullptr;
  u32 row = 0;
  u32 plane = 0;
  f64 cx = 0.0;
  f64 cy = 0.0;
  f64 weight_of[64] = {};
  f64 below_of[64] = {};
  f64 above_of[64] = {};
  f64 live_of[64] = {};

  explicit FineOperator(const System& s) noexcept
      : faces(s.faces),
        div0(s.div0),
        x(s.lambda),
        row(s.at.row),
        plane(s.at.plane),
        cx(s.cx),
        cy(s.cy) {
    for (u32 m = 1; m < 64; ++m) {
      const u32 sides = (m & 1u) + ((m >> 1) & 1u) + ((m >> 4) & 1u) + ((m >> 5) & 1u);
      const u32 ends = ((m >> 2) & 1u) + ((m >> 3) & 1u);
      weight_of[m] = static_cast<f64>(sides) * cx + static_cast<f64>(ends) * cy;
      below_of[m] = static_cast<f64>((m >> 2) & 1u) * cy;
      above_of[m] = static_cast<f64>((m >> 3) & 1u) * cy;
      live_of[m] = 1.0;
    }
  }
  f64 weight(u32 c) const noexcept { return weight_of[faces[c]]; }
  f64 below(u32 c) const noexcept { return below_of[faces[c]]; }
  f64 above(u32 c) const noexcept { return above_of[faces[c]]; }
  f64 live(u32 c) const noexcept { return live_of[faces[c]]; }
  f64 source(u32 c) const noexcept { return 2.0 * div0[c]; }
  // All four neighbours, whatever the mask says: right only because **what stands behind a fluid
  // cell's closed side is a solid cell, whose lambda is 0** (`build_block_field` asserts it where
  // it fills the mask). A side closed between two fluid cells would need its own coupling here.
  f64 across(u32 c) const noexcept {
    return cx * (x[c - 1] + x[c + 1] + x[c - plane] + x[c + plane]);
  }
  // A face's coupling, from whichever of its two cells is in the grid.
  f64 west_face(u32 c) const noexcept {
    return static_cast<f64>((faces[c] & 1u) | ((faces[c - 1] >> 1) & 1u)) * cx;
  }
  f64 lower_face(u32 c) const noexcept {
    return static_cast<f64>(((faces[c] >> 2) & 1u) | ((faces[c - row] >> 3) & 1u)) * cy;
  }
  f64 south_face(u32 c) const noexcept {
    return static_cast<f64>(((faces[c] >> 4) & 1u) | ((faces[c - plane] >> 5) & 1u)) * cx;
  }
  // 1 where the cell's own face on that side is open (0 west or south, 1 east or north).
  f64 open_x(u32 c, u32 side) const noexcept {
    return static_cast<f64>((faces[c] >> side) & 1u);
  }
  f64 open_z(u32 c, u32 side) const noexcept {
    return static_cast<f64>((faces[c] >> (4u + side)) & 1u);
  }
};

// **A coarser grid**: each face's coupling is its own number, kept with the unknown and the source
// in f32 (a correction is an answer to a residual, so its last bits are the next cycle's), every
// sum formed in f64. A face of zero is closed; a cell all of whose faces are closed is solid.
struct CoarseOperator {
  using Value = f32;
  const f32* b = nullptr;
  const f32* west = nullptr;
  const f32* lower = nullptr;
  const f32* south = nullptr;
  f32* x = nullptr;
  u32 row = 0;
  u32 plane = 0;

  f64 weight(u32 c) const noexcept {
    return wide(west[c]) + wide(west[c + 1]) + wide(south[c]) + wide(south[c + plane]) +
           wide(lower[c]) + wide(lower[c + row]);
  }
  f64 below(u32 c) const noexcept { return wide(lower[c]); }
  f64 above(u32 c) const noexcept { return wide(lower[c + row]); }
  f64 live(u32) const noexcept { return 1.0; }  // a solid cell's couplings are already zero
  f64 source(u32 c) const noexcept { return wide(b[c]); }
  f64 across(u32 c) const noexcept {
    return wide(west[c]) * wide(x[c - 1]) + wide(west[c + 1]) * wide(x[c + 1]) +
           wide(south[c]) * wide(x[c - plane]) + wide(south[c + plane]) * wide(x[c + plane]);
  }
  f64 west_face(u32 c) const noexcept { return wide(west[c]); }
  f64 lower_face(u32 c) const noexcept { return wide(lower[c]); }
  f64 south_face(u32 c) const noexcept { return wide(south[c]); }
  f64 open_x(u32 c, u32 side) const noexcept { return west[c + side] > 0.0f ? 1.0 : 0.0; }
  f64 open_z(u32 c, u32 side) const noexcept { return south[c + side * plane] > 0.0f ? 1.0 : 0.0; }
};

u32 coarser(u32 n) noexcept { return n > 1u ? (n + 1u) / 2u : 1u; }

// **One horizontal axis between two levels.** The coarse cells are pairs of fine ones, the last one
// alone where the count is odd, so a coarse level's cells are not all one width: `edge` keeps where
// each begins, in cells of the build's grid, and everything a distance decides comes from it.
struct Axis {
  u32 n = 0;      // the coarse level's cells
  u32 shift = 0;  // a fine cell's parent is i >> shift; 0 where the axis has one cell already
  Vector<u32> edge;    // n + 1
  Vector<f64> share;   // n + 1: the fine distance over the coarse one between a face's two cells
  Vector<f64> weight;  // a fine cell's: how far from its parent's centre to the next one's
  Vector<u32> side;    // and which next one: 0 the west or south, 1 the east or north
};

// The centre of cell `at - 1` (0: the empty cell before the first, and past the last one likewise),
// where lambda is held at 0: half a cell of the build's grid outside it on every level.
f64 centre(const Vector<u32>& edge, u32 at) noexcept {
  const u32 n = edge.size() - 1u;
  if (at == 0) return -0.5;
  if (at > n) return static_cast<f64>(edge[n]) + 0.5;
  return 0.5 * (static_cast<f64>(edge[at - 1u]) + static_cast<f64>(edge[at]));
}

Axis make_axis(const Vector<u32>& fine) {
  const u32 nf = fine.size() - 1u;
  Axis a;
  a.n = coarser(nf);
  a.shift = nf > 1u ? 1u : 0u;
  a.edge.resize(a.n + 1u, 0u);
  for (u32 i = 0; i <= a.n; ++i)
    a.edge[i] = fine[std::min(i << a.shift, nf)];
  a.share.resize(a.n + 1u, 0.0);
  for (u32 i = 0; i <= a.n; ++i) {
    const u32 f = std::min(i << a.shift, nf);
    a.share[i] = (centre(fine, f + 1u) - centre(fine, f)) /
                 (centre(a.edge, i + 1u) - centre(a.edge, i));
  }
  a.weight.resize(nf, 0.0);
  a.side.resize(nf, 0u);
  for (u32 i = 0; i < nf; ++i) {
    const u32 parent = (i >> a.shift) + 1u;
    const f64 from = centre(a.edge, parent);
    const f64 off = centre(fine, i + 1u) - from;
    a.side[i] = off > 0.0 ? 1u : 0u;
    const f64 next = centre(a.edge, off > 0.0 ? parent + 1u : parent - 1u);
    a.weight[i] = off / (next - from);  // both of one sign, or 0
  }
  return a;
}

struct Level {
  Layout at;
  Axis x_axis;  // from the finer level to this one
  Axis z_axis;
  Vector<f32> x;
  Vector<f32> b;
  Vector<f32> west;
  Vector<f32> lower;
  Vector<f32> south;

  CoarseOperator op() noexcept {
    CoarseOperator o;
    o.b = b.data();
    o.west = west.data();
    o.lower = lower.data();
    o.south = south.data();
    o.x = x.data();
    o.row = at.row;
    o.plane = at.plane;
    return o;
  }
};
constexpr u64 k_level_bytes = 5u * sizeof(f32);

// **The coarse couplings, conserved.** A coarse face carries what its open fine faces carry: their
// couplings summed, times the fine distance over the coarse one between the two cells' centres
// across the wind's plane (a column's layers are the same height on every level). A closed fine
// face adds nothing, so a coarse face is open in proportion to its open fine ones, closed only
// where all of them are, and a passage one cell wide keeps its share of a coarse cell's coupling.
template <class Op>
void coarsen(const Op& fine, const Layout& g, Level& out) {
  const Layout& c = out.at;
  const Axis& ax = out.x_axis;
  const Axis& az = out.z_axis;
  for (u32 k = 0; k < g.nz; ++k)
    for (u32 j = 0; j <= g.ny; ++j) {
      const u32 from = g.origin + k * g.plane + j * g.row;
      const u32 to = c.origin + (k >> az.shift) * c.plane + j * c.row;
      for (u32 i = 0; i < g.nx; ++i)
        out.lower[to + (i >> ax.shift)] += static_cast<f32>(fine.lower_face(from + i));
    }
  for (u32 k = 0; k < g.nz; ++k)
    for (u32 j = 0; j < g.ny; ++j) {
      const u32 from = g.origin + k * g.plane + j * g.row;
      const u32 to = c.origin + (k >> az.shift) * c.plane + j * c.row;
      for (u32 i = 0; i <= c.nx; ++i) {
        const u32 f = std::min(i << ax.shift, g.nx);
        out.west[to + i] += static_cast<f32>(fine.west_face(from + f) * ax.share[i]);
      }
    }
  for (u32 k = 0; k <= c.nz; ++k) {
    const u32 f = std::min(k << az.shift, g.nz);
    for (u32 j = 0; j < g.ny; ++j) {
      const u32 from = g.origin + f * g.plane + j * g.row;
      const u32 to = c.origin + k * c.plane + j * c.row;
      for (u32 i = 0; i < g.nx; ++i)
        out.south[to + (i >> ax.shift)] +=
            static_cast<f32>(fine.south_face(from + i) * az.share[k]);
    }
  }
}

// A pivot under this share of its cell's own weight is a sealed pocket's (a run of air closed all
// round, whose column has no one answer), which boxes standing on the floor cannot make: its cells
// are left at 0. A column open at the top keeps every pivot over half its cell's vertical coupling.
constexpr f64 k_least_pivot = 1.0e-12;

// **One colour of one plane**: the columns with i + k of one parity, each solved whole for its
// vertical coupling (eliminated from the ground up, substituted back from the top), its horizontal
// neighbours, all of the other colour, as they stand. `pivot` and `carry` hold a row of zeros
// before the first layer and `carry` one past the last, so the ground and the top need no test.
template <class Op>
void relax_plane(const Op& op, const Layout& g, u32 k, u32 colour, f64* pivot,
                 f64* carry) noexcept {
  const u32 first = (k + colour) & 1u;
  const u32 base = g.origin + k * g.plane;
  for (u32 j = 0; j < g.ny; ++j) {
    const u32 from = base + j * g.row;
    const u32 at = (j + 1u) * g.nx;
    for (u32 i = first; i < g.nx; i += 2) {
      const u32 c = from + i, p = at + i;
      const f64 low = op.below(c);
      const f64 own = op.weight(c);
      const f64 held = low * pivot[p - g.nx];
      const f64 left = own - low * held;
      pivot[p] = left > k_least_pivot * own ? 1.0 / left : 0.0;
      carry[p] = op.source(c) + op.across(c) + held * carry[p - g.nx];
    }
  }
  for (u32 j = g.ny; j-- > 0;) {
    const u32 from = base + j * g.row;
    const u32 at = (j + 1u) * g.nx;
    for (u32 i = first; i < g.nx; i += 2) {
      const u32 c = from + i, p = at + i;
      const f64 value = (carry[p] + op.above(c) * carry[p + g.nx]) * pivot[p];
      carry[p] = value;
      op.x[c] = static_cast<typename Op::Value>(value);
    }
  }
}

// **`k_sweeps` red-black sweeps in one walk of the planes.** A sweep is every column of one colour,
// then every column of the other; a colour's columns read only the other's, so the planes need not
// all wait for a colour to end: pass p runs p planes behind pass 0, when pass p - 1 has left the
// three planes it reads and pass p + 1 has not reached them. The bytes are those of the passes run
// one after another, and the arrays go through the cache once and not four times. Returns the cells
// relaxed.
template <class Op>
u64 smooth(const Op& op, const Layout& g, Vector<f64>& pivot, Vector<f64>& carry) noexcept {
  constexpr u32 k_passes = 2u * k_sweeps;
  for (u32 i = 0; i < g.nx; ++i) {
    pivot[i] = 0.0;
    carry[i] = 0.0;
    carry[(g.ny + 1u) * g.nx + i] = 0.0;
  }
  for (u32 t = 0; t < g.nz + k_passes - 1u; ++t)
    for (u32 p = 0; p < k_passes && p <= t; ++p)
      if (t - p < g.nz) relax_plane(op, g, t - p, p & 1u, pivot.data(), carry.data());
  return static_cast<u64>(g.nx) * g.ny * g.nz * k_sweeps;
}

// **What is left, handed down**: each cell's residual added into its parent's source (the sum of
// the fine equations is the coarse one), the coarse unknown set to 0; returns the largest
// |residual|, or infinity where any of them is not a finite number. The largest alone would not say
// so (a comparison with a NaN is false, so it is passed over): `stray` is a sum of zeros until a
// residual is infinite or a NaN, and a NaN from then on.
template <class Op>
f64 restrict_residual(const Op& op, const Layout& g, Level& out) noexcept {
  std::fill(out.b.begin(), out.b.end(), 0.0f);
  std::fill(out.x.begin(), out.x.end(), 0.0f);
  const Layout& c = out.at;
  const u32 shift = out.x_axis.shift;
  f64 worst = 0.0, stray = 0.0;
  for (u32 k = 0; k < g.nz; ++k)
    for (u32 j = 0; j < g.ny; ++j) {
      const u32 from = g.origin + k * g.plane + j * g.row;
      const u32 to = c.origin + (k >> out.z_axis.shift) * c.plane + j * c.row;
      for (u32 i = 0; i < g.nx; ++i) {
        const u32 n = from + i;
        const f64 column = op.below(n) * static_cast<f64>(op.x[n - g.row]) +
                           op.above(n) * static_cast<f64>(op.x[n + g.row]);
        const f64 r = op.live(n) * (op.source(n) + op.across(n) + column -
                                    op.weight(n) * static_cast<f64>(op.x[n]));
        out.b[to + (i >> shift)] += static_cast<f32>(r);
        const f64 size = std::fabs(r);
        worst = size > worst ? size : worst;
        stray += r * 0.0;
      }
    }
  return stray == 0.0 ? worst : std::numeric_limits<f64>::infinity();
}

// **The correction, handed up**: linear across the wind's plane from the parent's centre and the
// next one's on each axis (weights 1/2, 1/4, 1/4 where the cells are even), a term left out where
// the cell's own face on that side is closed, so nothing is read through a wall.
template <class Op>
void prolong(const Op& op, const Layout& g, const Level& from) noexcept {
  const Layout& c = from.at;
  const Axis& ax = from.x_axis;
  const Axis& az = from.z_axis;
  for (u32 k = 0; k < g.nz; ++k) {
    const u32 north = az.side[k];
    const f64 wz = az.weight[k];
    for (u32 j = 0; j < g.ny; ++j) {
      const u32 to = g.origin + k * g.plane + j * g.row;
      const u32 parents = c.origin + (k >> az.shift) * c.plane + j * c.row;
      for (u32 i = 0; i < g.nx; ++i) {
        const u32 n = to + i, at = parents + (i >> ax.shift), east = ax.side[i];
        const f64 own = wide(from.x[at]);
        const f64 next_x = wide(from.x[at - 1u + 2u * east]);
        const f64 next_z = wide(from.x[at - c.plane + 2u * north * c.plane]);
        const f64 value = own + ax.weight[i] * op.open_x(n, east) * (next_x - own) +
                          wz * op.open_z(n, north) * (next_z - own);
        op.x[n] += static_cast<typename Op::Value>(op.live(n) * value);
      }
    }
  }
}

u64 scratch_entries(u32 nx, u32 ny) noexcept { return static_cast<u64>(nx) * (ny + 2u); }

}  // namespace

bool layout_fits(u32 nx, u32 ny, u32 nz) noexcept {
  const u64 limit = u64{0xffffffffu};
  const u64 row = u64{nx} + 2u, rows = u64{ny} + 1u, planes = u64{nz} + 2u;
  return row <= limit / rows && row * rows <= limit / planes;
}

Layout layout_of(u32 nx, u32 ny, u32 nz) noexcept {
  Layout at;
  at.nx = nx;
  at.ny = ny;
  at.nz = nz;
  at.row = nx + 2u;
  at.plane = at.row * (ny + 1u);
  at.origin = at.plane + 1u;
  at.entries = at.plane * (nz + 2u);
  return at;
}

u64 solve_bytes(u32 nx, u32 ny, u32 nz) noexcept {
  u64 bytes = u64{layout_of(nx, ny, nz).entries} * (2u * sizeof(f64) + sizeof(u8)) +
              2u * sizeof(f64) * scratch_entries(nx, ny);
  u32 cx = nx, cz = nz;
  do {
    cx = coarser(cx);
    cz = coarser(cz);
    bytes += u64{layout_of(cx, ny, cz).entries} * k_level_bytes;
  } while (cx > 1u || cz > 1u);
  return bytes;
}

Outcome solve(const System& system, const Limits& limits) {
  Outcome out;
  const Layout& g = system.at;
  const FineOperator fine(system);

  // The levels, down to one column: a column is solved whole, so the coarsest answer is exact and
  // no count of sweeps stands for it. At least one, so a build of one column has the same path.
  Vector<Level> levels;
  Vector<u32> x_edge, z_edge;
  x_edge.resize(g.nx + 1u, 0u);
  z_edge.resize(g.nz + 1u, 0u);
  for (u32 i = 0; i <= g.nx; ++i)
    x_edge[i] = i;
  for (u32 k = 0; k <= g.nz; ++k)
    z_edge[k] = k;
  u32 nx = g.nx, nz = g.nz;
  do {
    const u32 n = levels.size();
    levels.push_back(Level{});
    Level& level = levels[n];
    level.x_axis = make_axis(n == 0 ? x_edge : levels[n - 1u].x_axis.edge);
    level.z_axis = make_axis(n == 0 ? z_edge : levels[n - 1u].z_axis.edge);
    nx = level.x_axis.n;
    nz = level.z_axis.n;
    level.at = layout_of(nx, g.ny, nz);
    const u32 entries = level.at.entries;
    level.x.resize(entries, 0.0f);
    level.b.resize(entries, 0.0f);
    level.west.resize(entries, 0.0f);
    level.lower.resize(entries, 0.0f);
    level.south.resize(entries, 0.0f);
    out.bytes += u64{entries} * k_level_bytes;
    if (n == 0)
      coarsen(fine, g, level);
    else
      coarsen(levels[n - 1u].op(), levels[n - 1u].at, level);
  } while (nx > 1u || nz > 1u);
  const u32 count = levels.size();

  Vector<f64> pivot, carry;
  pivot.resize(static_cast<u32>(scratch_entries(g.nx, g.ny)), 0.0);
  carry.resize(static_cast<u32>(scratch_entries(g.nx, g.ny)), 0.0);
  out.bytes += 2u * sizeof(f64) * scratch_entries(g.nx, g.ny);
  ENGINE_ASSERT(out.bytes + u64{g.entries} * (2u * sizeof(f64) + sizeof(u8)) ==
                    solve_bytes(g.nx, g.ny, g.nz),
                "wind_field: a multigrid holds what solve_bytes counts");

  const auto stopped = [&]() {
    if (limits.stop == nullptr || !limits.stop(limits.stop_context)) return false;
    out.end = End::stopped;
    return true;
  };
  const auto smooth_level = [&](u32 n) {
    out.cell_sweeps += smooth(levels[n].op(), levels[n].at, pivot, carry);
  };

  // The residual handed down is also the divergence left (half of it, a cell over U_ref), so the
  // tolerance is read once a cycle and costs no pass of its own. **A residual that is not finite
  // ends the solve as diverged**: the cycle is no proven contraction among buildings (the grounding
  // page), and one grown past what a coarser level's f32 holds comes back as an infinity or a NaN.
  // **So does a solve that meets its ceiling with a residual over the first one it read**: a growth
  // too slow for that overflow is still no answer. Over and not equal: a ceiling met at the first
  // read has that read for both, and a field with nothing to take away has 0 for both. No margin:
  // one would hand on a field known to be worse than it was after two sweeps.
  const f64 k_endless = std::numeric_limits<f64>::infinity();
  f64 first = 0.0, before = 0.0;
  const auto at_ceiling = [&first](f64 last) {
    return last > first ? End::diverged : End::ceiling;
  };
  while (out.sweeps < limits.max_sweeps) {
    if (stopped()) return out;
    out.cell_sweeps += smooth(fine, g, pivot, carry);
    out.sweeps += k_sweeps;
    const f64 worst = restrict_residual(fine, g, levels[0]);
    if (worst == k_endless) {
      out.end = End::diverged;
      return out;
    }
    if (out.cycles > 0)
      out.last_factor = before > 0.0 ? worst / before : 0.0;
    else
      first = worst;
    before = worst;
    if (0.5 * worst * system.cell_m < limits.tolerance) {
      out.end = End::converged;
      return out;
    }
    if (out.sweeps >= limits.max_sweeps) {
      out.end = at_ceiling(worst);
      return out;
    }
    for (u32 n = 0; n + 1u < count; ++n) {
      if (stopped()) return out;
      smooth_level(n);
      restrict_residual(levels[n].op(), levels[n].at, levels[n + 1u]);
    }
    if (stopped()) return out;
    smooth_level(count - 1u);
    for (u32 n = count - 1u; n-- > 0;) {
      prolong(levels[n].op(), levels[n].at, levels[n + 1u]);
      if (stopped()) return out;
      smooth_level(n);
    }
    prolong(fine, g, levels[0]);
    if (stopped()) return out;
    out.cell_sweeps += smooth(fine, g, pivot, carry);
    out.sweeps += k_sweeps;
    ++out.cycles;
  }
  // The ceiling came after a cycle whose residual nothing has read: one more pass, only here (an
  // infinity is over any first one).
  if (out.sweeps > 0) out.end = at_ceiling(restrict_residual(fine, g, levels[0]));
  return out;
}

}  // namespace engine::wind_field::multigrid

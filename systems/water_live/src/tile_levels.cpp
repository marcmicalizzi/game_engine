// A far tile at twice the cell (roadmap W195; docs/experiments/water-nested-tiles.md): the
// reference's form. The rest of TiledArea is tiles.cpp's.
//
// Every awake tile takes one sub-step length. In a sub-step the fine tiles step first, each with a
// halo that holds, beside a coarse tile, the coarse cells' own bed, depth and momenta; then the
// coarse tiles step, taking on such a seam the faces the fine tile's step computed (join_faces)
// and, beside another coarse tile, a halo of its coarse cells. An area's flux edge is shared over
// both by one sum taken before either steps (W379, awake_conveyance).

#include <foundation/tunables/tunables.h>
#include <systems/water_live/tiles.h>

#include <algorithm>
#include <array>
#include <limits>
#include <memory>
#include <span>

namespace engine::water_live {

namespace {

tunables::Float g_wake_m{"water_live.tiles.wake_m", 64.0, 0.0, 4096.0,
                         "Metres from an observer of the simulation within which a tile of a live "
                         "area wakes (ADR-0080 decision 4), read when an area's tiles are made"};
tunables::Float g_hysteresis_m{
    "water_live.tiles.hysteresis_m", 16.0, 0.0, 4096.0,
    "Metres past the wake range a tile is still held awake, and past the coarse range before a "
    "tile goes to twice the cell, read when an area's tiles are made"};
tunables::Float g_coarse_m{
    "water_live.tiles.coarse_m", 0.0, 0.0, 4096.0,
    "Metres from the nearest observer past which (and past the hysteresis) an awake tile steps at "
    "twice the cell (W195), read when an area's tiles are made; 0 (the default): no tile does"};
tunables::Float g_coarse_rise_m{
    "water_live.tiles.coarse_rise_m", 0.05, 0.0, 4096.0,
    "Metres a coarse cell's bed may stand over the lowest of its four fine ones: a tile with more "
    "anywhere steps at the fine cell at any distance (W405), read when an area's tiles are made"};

water_state::Edge kind_of(const water_state::Edges& e, u32 side) noexcept {
  switch (side) {
    case k_edge_west: return e.west;
    case k_edge_east: return e.east;
    case k_edge_south: return e.south;
    default: return e.north;
  }
}

bool is_x_side(u32 side) noexcept { return side == k_edge_west || side == k_edge_east; }

// The k-th cell of the halo on `side` of a coarse tile's grid of gnx x gny cells, and the cell of
// the coarse tile beside it that it stands for. Two tiles that meet have the same cells along it.
struct HaloCell {
  u32 ours = 0;
  u32 theirs = 0;
};

HaloCell halo_cell(const CoarseTile& own, const CoarseTile& other, u32 gnx, u32 gny, u32 side,
                   u32 k) noexcept {
  switch (side) {
    case k_edge_west: return {(own.hs + k) * gnx, k * other.nx + other.nx - 1};
    case k_edge_east: return {(own.hs + k) * gnx + gnx - 1, k * other.nx};
    case k_edge_south: return {own.hw + k, (other.ny - 1) * other.nx + k};
    default: return {(gny - 1) * gnx + own.hw + k, k};
  }
}

// The area's four fine cells of coarse cell (x, y) of a tile whose corner is (x0, y0), in
// FineCells' order.
std::array<u32, 4> area_cells(u32 x0, u32 y0, u32 x, u32 y, u32 nx) noexcept {
  const u32 i = (y0 + 2 * y) * nx + x0 + 2 * x;
  return {i, i + 1, i + nx, i + nx + 1};
}

std::array<f64, 4> four(const Vector<f64>& from, const std::array<u32, 4>& at) noexcept {
  return {from[at[0]], from[at[1]], from[at[2]], from[at[3]]};
}

}  // namespace

TileRanges tile_ranges() noexcept {
  TileRanges r;
  r.wake_m = g_wake_m.get();
  r.hysteresis_m = g_hysteresis_m.get();
  r.coarse_m = g_coarse_m.get();
  r.coarse_rise_m = g_coarse_rise_m.get();
  return r;
}

// ---- a tile's level -----------------------------------------------------------------------------

bool TiledArea::cells_pair(u32 tile) const noexcept {
  const TileRect r = rect(tile);
  return (r.x0 + off_x_) % 2 == 0 && (r.y0 + off_y_) % 2 == 0 && r.nx % 2 == 0 && r.ny % 2 == 0;
}

bool TiledArea::can_coarsen(u32 tile) const noexcept {
  return !feet_ && cells_pair(tile) && !ground_keeps_fine(tile);
}

// The rule on the ground (W405): the one number that bounds both how far over its place a coarse
// cell can hold water and how far under the fine crests it can pass it (levels.h). It reads the bed
// and nothing else, so a tile's answer is the same for as long as the area lives, and no water that
// comes later finds a coarse tile it would not have been given.
f64 TiledArea::coarse_rise_m(u32 tile) const noexcept {
  const Tile& t = tiles_[tile];
  if (t.rise_m >= 0.0) return t.rise_m;
  if (!cells_pair(tile)) return 0.0;
  const TileRect r = rect(tile);
  f64 most = 0.0;
  for (u32 y = 0; y < r.ny / 2; ++y) {
    for (u32 x = 0; x < r.nx / 2; ++x) {
      const f64 rise =
          water_state::coarse_rise(four(desc_.bed_m, area_cells(r.x0, r.y0, x, y, nx_)));
      most = rise > most ? rise : most;
    }
  }
  return most;
}

bool TiledArea::ground_keeps_fine(u32 tile) const noexcept {
  return coarse_rise_m(tile) > ranges_.coarse_rise_m;
}

u32 TiledArea::ground_fine_count() const noexcept {
  u32 n = 0;
  for (u32 i = 0; i < tile_count(); ++i)
    n += ground_keeps_fine(i) ? 1u : 0u;
  return n;
}

bool TiledArea::set_coarse(u32 tile, bool to_coarse) {
  Tile& t = tiles_[tile];
  if (!t.awake) return false;
  if (to_coarse) {
    t.rise_m = coarse_rise_m(tile);  // read once: a tile past the range asks every tick
    if (!can_coarsen(tile)) return false;
  }
  if (t.coarse == to_coarse) return true;
  if (to_coarse) {
    lay_coarse(tile);
    t.grid.reset();
    ++coarse_count_;
    ++account_.coarsened;
  } else {
    lay_page(tile);
    t.twice->grid.reset();
    --coarse_count_;
    ++account_.refined;
  }
  t.coarse = to_coarse;
  if (to_coarse) lay_page(tile);  // the area reads the coarse tile's water from here on
  t.dirty = true;
  for (u32 s = 0; s < 4; ++s) {
    const i32 nb = neighbour(tile, s);
    if (nb >= 0) tiles_[static_cast<u32>(nb)].dirty = true;
  }
  return true;
}

// A tile's level by the observers handed to the tick, so a replay of the ticks takes the same tiles
// to the same levels at the same ticks. With no observer nothing says which tile is far: all fine.
void TiledArea::set_levels(std::span<const TileObserver> observers) {
  kept_fine_count_ = 0;
  for (u32 i = 0; i < tile_count(); ++i) {
    if (!tiles_[i].awake) continue;
    if (observers.empty()) {
      set_coarse(i, false);
      continue;
    }
    f64 nearest = std::numeric_limits<f64>::infinity();
    for (const TileObserver& o : observers) {
      const f64 d = tile_distance(i, o);
      nearest = d < nearest ? d : nearest;
    }
    if (nearest <= ranges_.coarse_m)
      set_coarse(i, false);
    else if (nearest > ranges_.coarse_m + ranges_.hysteresis_m && !set_coarse(i, true))
      kept_fine_count_ += !feet_ && ground_keeps_fine(i) ? 1u : 0u;
  }
}

// The coarse cells from the pages, four a cell.
void TiledArea::lay_coarse(u32 tile) {
  Tile& t = tiles_[tile];
  const TileRect r = rect(tile);
  if (t.twice == nullptr) t.twice = std::make_unique<CoarseTile>();
  CoarseTile& c = *t.twice;
  c.nx = r.nx / 2;
  c.ny = r.ny / 2;
  const u32 n = c.nx * c.ny;
  c.h.resize(n);
  c.hu.resize(n);
  c.hv.resize(n);
  c.bed.resize(n);
  const f64 dry = water_state::Config{}.dry_depth_m;
  for (u32 y = 0; y < c.ny; ++y) {
    for (u32 x = 0; x < c.nx; ++x) {
      const std::array<u32, 4> page = area_cells(0, 0, x, y, r.nx);
      water_state::FineCells fine;
      fine.bed = four(desc_.bed_m, area_cells(r.x0, r.y0, x, y, nx_));
      fine.h = four(t.h, page);
      fine.hu = four(t.hu, page);
      fine.hv = four(t.hv, page);
      const water_state::CoarseCell cell = water_state::coarsen(fine, dry);
      const u32 i = y * c.nx + x;
      c.bed[i] = cell.bed;
      c.h[i] = cell.h;
      c.hu[i] = cell.hu;
      c.hv[i] = cell.hv;
    }
  }
}

// The pages from the coarse cells.
void TiledArea::lay_page(u32 tile) {
  Tile& t = tiles_[tile];
  const TileRect r = rect(tile);
  const CoarseTile& c = *t.twice;
  const f64 dry = water_state::Config{}.dry_depth_m;
  for (u32 y = 0; y < c.ny; ++y) {
    for (u32 x = 0; x < c.nx; ++x) {
      const u32 i = y * c.nx + x;
      const std::array<u32, 4> page = area_cells(0, 0, x, y, r.nx);
      water_state::FineCells fine;
      fine.bed = four(desc_.bed_m, area_cells(r.x0, r.y0, x, y, nx_));
      water_state::refine({c.bed[i], c.h[i], c.hu[i], c.hv[i]}, fine, dry);
      for (u32 k = 0; k < 4; ++k) {
        t.h[page[k]] = fine.h[k];
        t.hu[page[k]] = fine.hu[k];
        t.hv[page[k]] = fine.hv[k];
      }
    }
  }
}

void TiledArea::lay_pages() {
  for (u32 i = 0; i < tile_count(); ++i)
    if (tiles_[i].awake && tiles_[i].coarse) lay_page(i);
}

// ---- the seam, from the fine side ---------------------------------------------------------------

bool TiledArea::coarse_neighbour(u32 tile, u32 side) const noexcept {
  const i32 nb = neighbour(tile, side);
  return nb >= 0 && tiles_[static_cast<u32>(nb)].awake && tiles_[static_cast<u32>(nb)].coarse;
}

// A fine tile's halo beside a coarse one holds the coarse cell itself, its bed or its water, in
// both of the fine cells that stand in it: a constant ghost, the order of the scheme's own
// reconstruction. Its bed is the coarse cell's and not the ground's there, so the face passes water
// only where the coarse cell has some to give.
void TiledArea::lay_coarse_halo(u32 tile, bool beds) {
  Tile& t = tiles_[tile];
  const TileRect r = rect(tile);
  const u32 gnx = t.grid->config().nx;
  for (u32 side = 0; side < 4; ++side) {
    if (!coarse_neighbour(tile, side)) continue;
    const CoarseTile& c = *tiles_[static_cast<u32>(neighbour(tile, side))].twice;
    const bool x_side = is_x_side(side);
    const u32 along = x_side ? r.ny : r.nx;
    for (u32 k = 0; k < along; ++k) {
      const u32 ax = x_side ? (side == k_edge_west ? r.x0 - 1 : r.x0 + r.nx) : r.x0 + k;
      const u32 ay = x_side ? r.y0 + k : (side == k_edge_south ? r.y0 - 1 : r.y0 + r.ny);
      const u32 g = (ay - t.gy0) * gnx + (ax - t.gx0);
      const u32 cx = side == k_edge_west ? c.nx - 1 : (side == k_edge_east ? 0 : k / 2);
      const u32 cy = side == k_edge_south ? c.ny - 1 : (side == k_edge_north ? 0 : k / 2);
      const u32 i = cy * c.nx + cx;
      if (beds) {
        t.bed[g] = c.bed[i];
        continue;
      }
      t.grid->depth()[g] = c.h[i];
      t.grid->momentum_x()[g] = c.hu[i];
      t.grid->momentum_y()[g] = c.hv[i];
    }
  }
}

// ---- the coarse side ----------------------------------------------------------------------------

// As make_grid, at twice the cell: a halo beside another coarse tile, a wall whose faces are given
// beside a fine one, and tile_edges' kinds, discharges and levels on every other side.
void TiledArea::make_coarse_grid(u32 tile) {
  Tile& t = tiles_[tile];
  CoarseTile& c = *t.twice;
  const TileRect r = rect(tile);
  t.edges = tile_edges(tile);
  c.hw = coarse_neighbour(tile, k_edge_west) ? 1u : 0u;
  c.hs = coarse_neighbour(tile, k_edge_south) ? 1u : 0u;
  const u32 he = coarse_neighbour(tile, k_edge_east) ? 1u : 0u;
  const u32 hn = coarse_neighbour(tile, k_edge_north) ? 1u : 0u;
  water_state::Config config;
  config.nx = c.nx + c.hw + he;
  config.ny = c.ny + c.hs + hn;
  config.cell_m = 2.0 * static_cast<f64>(desc_.grid.cell_m);
  config.edges = t.edges.edges;
  // A side's kind over its own cells and a wall at a halo's end cells (W378), as make_grid.
  water_state::EdgeRun listed[4][3];
  for (u32 side = 0; side < 4; ++side) {
    const water_state::Edge kind = kind_of(t.edges.edges, side);
    const u32 low = is_x_side(side) ? c.hs : c.hw;
    const u32 high = is_x_side(side) ? hn : he;
    if (kind == water_state::Edge::closed || low + high == 0) continue;
    u32 runs = 0;
    if (low != 0) listed[side][runs++] = {water_state::Edge::closed, low};
    listed[side][runs++] = {kind, is_x_side(side) ? c.ny : c.nx};
    if (high != 0) listed[side][runs++] = {water_state::Edge::closed, high};
    config.edge_runs[side] = std::span<const water_state::EdgeRun>(listed[side], runs);
  }
  c.grid = std::make_unique<water_state::Solver>(config);
  const u32 n = config.nx * config.ny;
  c.grid_bed.resize(n);
  c.manning.clear();
  c.source.clear();
  if (desc_.manning > 0.0) c.manning.resize(n, desc_.manning);
  if (!desc_.source_m_per_s.empty()) c.source.assign(n, 0.0);
  // Every cell first takes the bed of the own cell nearest it, which only a halo's corner keeps:
  // that cell stays dry and no own cell reads it.
  for (u32 y = 0; y < config.ny; ++y) {
    for (u32 x = 0; x < config.nx; ++x) {
      const u32 ox = x < c.hw ? 0 : std::min(x - c.hw, c.nx - 1);
      const u32 oy = y < c.hs ? 0 : std::min(y - c.hs, c.ny - 1);
      c.grid_bed[y * config.nx + x] = c.bed[oy * c.nx + ox];
    }
  }
  for (u32 y = 0; y < c.ny && !c.source.empty(); ++y)
    for (u32 x = 0; x < c.nx; ++x)
      c.source[(c.hs + y) * config.nx + c.hw + x] = water_state::coarse_mean(
          four(desc_.source_m_per_s, area_cells(r.x0, r.y0, x, y, nx_)));
  for (u32 side = 0; side < 4; ++side) {
    const u32 along = is_x_side(side) ? c.ny : c.nx;
    if (coarse_neighbour(tile, side)) {
      const CoarseTile& other = *tiles_[static_cast<u32>(neighbour(tile, side))].twice;
      for (u32 k = 0; k < along; ++k) {
        const HaloCell at = halo_cell(c, other, config.nx, config.ny, side, k);
        c.grid_bed[at.ours] = other.bed[at.theirs];
      }
    }
    // tile_edges calls a side that faces any awake tile a halo; beside a fine one it is given.
    c.given[side].clear();
    if (t.edges.halo[side] && !coarse_neighbour(tile, side)) c.given[side].resize(along);
  }
  t.dirty = false;
}

void TiledArea::load_coarse_grid(u32 tile) {
  CoarseTile& c = *tiles_[tile].twice;
  water_state::Solver& g = *c.grid;
  const u32 gnx = g.config().nx;
  const u32 gny = g.config().ny;
  std::span<f64> h = g.depth();
  std::span<f64> hu = g.momentum_x();
  std::span<f64> hv = g.momentum_y();
  std::fill(h.begin(), h.end(), 0.0);
  std::fill(hu.begin(), hu.end(), 0.0);
  std::fill(hv.begin(), hv.end(), 0.0);
  for (u32 y = 0; y < c.ny; ++y) {
    for (u32 x = 0; x < c.nx; ++x) {
      const u32 k = (c.hs + y) * gnx + c.hw + x;
      const u32 i = y * c.nx + x;
      h[k] = c.h[i];
      hu[k] = c.hu[i];
      hv[k] = c.hv[i];
    }
  }
  for (u32 side = 0; side < 4; ++side) {
    if (!coarse_neighbour(tile, side)) continue;
    const CoarseTile& other = *tiles_[static_cast<u32>(neighbour(tile, side))].twice;
    for (u32 k = 0; k < (is_x_side(side) ? c.ny : c.nx); ++k) {
      const HaloCell at = halo_cell(c, other, gnx, gny, side, k);
      h[at.ours] = other.h[at.theirs];
      hu[at.ours] = other.hu[at.theirs];
      hv[at.ours] = other.hv[at.theirs];
    }
  }
  g.reset_ledger();
}

// What the fine tile on `side` sent through the seam in the sub-step it has just taken: its own
// faces there, two a coarse face. The coarse tile stands on their high side when the fine one is
// west or south of it.
void TiledArea::gather_faces(u32 tile, u32 side) {
  CoarseTile& c = *tiles_[tile].twice;
  const TileRect r = rect(tile);
  const u32 other = static_cast<u32>(neighbour(tile, side));
  const Tile& o = tiles_[other];
  const TileRect q = rect(other);
  const water_state::Solver& g = *o.grid;
  const bool other_is_low = side == k_edge_west || side == k_edge_south;
  if (is_x_side(side)) {
    const u32 f = (other_is_low ? q.x0 + q.nx : q.x0) - o.gx0;
    for (u32 k = 0; k < c.ny; ++k) {
      const u32 y = r.y0 + 2 * k - o.gy0;
      c.given[side][k] =
          water_state::join_faces(g.x_face(f, y), g.x_face(f, y + 1), !other_is_low);
    }
    return;
  }
  const u32 f = (other_is_low ? q.y0 + q.ny : q.y0) - o.gy0;
  for (u32 k = 0; k < c.nx; ++k) {
    const u32 x = r.x0 + 2 * k - o.gx0;
    c.given[side][k] = water_state::join_faces(g.y_face(x, f), g.y_face(x + 1, f), !other_is_low);
  }
}

// The coarse tiles' half of a sub-step, after every fine tile has stepped by `dt`. False when a
// grid refuses its inputs; `again`, with the shorter length in `dt`, when a baked edge's ghost is
// faster than the cells (the sub-step is then taken again by every tile, as for a fine one). `whole`
// is the area's flux edges in the area's cells (awake_conveyance, W379), half as many of a coarse
// grid's.
bool TiledArea::step_coarse(std::span<const water_state::EdgeWhole, 4> whole, f64& dt,
                            bool& again) {
  for (u32 i = 0; i < tile_count() && !again; ++i) {
    Tile& t = tiles_[i];
    if (!t.awake || !t.coarse) continue;
    CoarseTile& c = *t.twice;
    load_coarse_grid(i);
    water_state::Inputs in;
    in.bed_m = {c.grid_bed.data(), c.grid_bed.size()};
    if (!c.manning.empty()) in.manning = {c.manning.data(), c.manning.size()};
    if (!c.source.empty()) in.source_m_per_s = {c.source.data(), c.source.size()};
    for (u32 e = 0; e < 4; ++e) {
      in.edge_discharge_m3_per_s[e] = t.edges.discharge_m3s[e];
      in.edge_level_m[e] = t.edges.level_datum_m[e];
      if (t.edges.area_edge[e])
        in.edge_whole[e] = {0.5 * whole[e].conveyance, 0.5 * whole[e].cells};
      if (c.given[e].empty()) continue;
      gather_faces(i, e);
      in.edge_faces[e].faces = {c.given[e].data(), c.given[e].size()};
      in.edge_faces[e].first = is_x_side(e) ? c.hs : c.hw;
    }
    const f64 taken = c.grid->step(in, dt);
    if (!(taken > 0.0)) return false;
    if (taken < dt) {
      dt = taken;
      again = true;
    }
  }
  return true;
}

void TiledArea::keep_coarse(u32 tile) {
  CoarseTile& c = *tiles_[tile].twice;
  const water_state::Solver& g = *c.grid;
  const u32 gnx = g.config().nx;
  for (u32 y = 0; y < c.ny; ++y) {
    for (u32 x = 0; x < c.nx; ++x) {
      const u32 k = (c.hs + y) * gnx + c.hw + x;
      const u32 i = y * c.nx + x;
      c.h[i] = g.depth()[k];
      c.hu[i] = g.momentum_x()[k];
      c.hv[i] = g.momentum_y()[k];
    }
  }
}

}  // namespace engine::water_live

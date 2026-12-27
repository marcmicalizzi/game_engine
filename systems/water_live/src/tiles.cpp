// Tiles that wake and retire (roadmap W253; docs/experiments/water-tiles.md): the reference's form.

#include <core/base/assert.h>
#include <systems/water_live/tiles.h>

#include <algorithm>
#include <cmath>
#include <limits>

namespace engine::water_live {

namespace {

// The edges in `EdgeSide` order, as a Solver's `Edges` names them.
water_state::Edge& side_kind(water_state::Edges& e, u32 side) noexcept {
  switch (side) {
    case k_edge_west: return e.west;
    case k_edge_east: return e.east;
    case k_edge_south: return e.south;
    default: return e.north;
  }
}

water_state::Edge side_kind(const water_state::Edges& e, u32 side) noexcept {
  switch (side) {
    case k_edge_west: return e.west;
    case k_edge_east: return e.east;
    case k_edge_south: return e.south;
    default: return e.north;
  }
}

// A cell's index along one side of a tile: the cells of side `side` of `r`, k from the side's low
// end.
void side_cell(const TileRect& r, u32 side, u32 k, u32& x, u32& y) noexcept {
  switch (side) {
    case k_edge_west:
      x = r.x0;
      y = r.y0 + k;
      return;
    case k_edge_east:
      x = r.x0 + r.nx - 1;
      y = r.y0 + k;
      return;
    case k_edge_south:
      x = r.x0 + k;
      y = r.y0;
      return;
    default:
      x = r.x0 + k;
      y = r.y0 + r.ny - 1;
      return;
  }
}

u32 side_length(const TileRect& r, u32 side) noexcept {
  return side == k_edge_west || side == k_edge_east ? r.ny : r.nx;
}

}  // namespace

// The velocity rule and the fastest speeds exactly as `water_state::Solver` takes them
// (velocity_rows, max_speeds and step), so that a step over every tile is the length a Solver over
// the whole area would take.
void TiledArea::fold_speed(f64 h, f64 hu, f64 hv, f64& a, f64& b) noexcept {
  const water_state::Config c{};
  const bool wet = h >= c.dry_depth_m;
  const f64 u = wet ? hu / h : 0.0;
  const f64 v = wet ? hv / h : 0.0;
  const f64 s = std::sqrt(c.gravity * h);
  const f64 au = std::fabs(u) + s;
  const f64 av = std::fabs(v) + s;
  a = au > a ? au : a;
  b = av > b ? av : b;
}

TiledArea::~TiledArea() = default;

bool TiledArea::create(const DomainDesc& desc, const TileRanges& ranges, std::string* error) {
  const auto fail = [error](const char* why) {
    if (error != nullptr) *error = why;
    return false;
  };
  const u32 nx = desc.grid.nx;
  const u32 ny = desc.grid.ny;
  const usize cells = usize{nx} * ny;
  if (nx == 0 || ny == 0 || !(desc.grid.cell_m > 0.0f))
    return fail("a tiled area needs a grid of at least one cell");
  if (desc.bed_m.size() != cells || desc.depth_m.size() != cells)
    return fail("a tiled area's bed and water at tick 0 must cover its grid");
  if ((!desc.hu_m2s.empty() && desc.hu_m2s.size() != cells) ||
      (!desc.hv_m2s.empty() && desc.hv_m2s.size() != cells) ||
      (!desc.source_m_per_s.empty() && desc.source_m_per_s.size() != cells))
    return fail("a tiled area's momenta and sources must cover its grid or be empty");
  // The tiles stand on the world's grid of cells: the corner must be on it.
  const f64 cell = static_cast<f64>(desc.grid.cell_m);
  const f64 corner[2] = {desc.grid.origin.x / cell, desc.grid.origin.z / cell};
  u32 offset[2] = {0, 0};
  for (u32 a = 0; a < 2; ++a) {
    const f64 whole = std::round(corner[a]);
    if (std::fabs(corner[a] - whole) > 1e-6)
      return fail("a tiled area's corner is not on the world's grid of its cells");
    const f64 m = whole - std::floor(whole / k_tile_cells) * k_tile_cells;
    offset[a] = static_cast<u32>(m) % k_tile_cells;
  }
  desc_ = desc;
  ranges_ = ranges;
  nx_ = nx;
  ny_ = ny;
  off_x_ = offset[0];
  off_y_ = offset[1];
  tiles_x_ = (nx + off_x_ + k_tile_cells - 1) / k_tile_cells;
  tiles_y_ = (ny + off_y_ + k_tile_cells - 1) / k_tile_cells;
  tiles_.clear();
  tiles_.resize(tiles_x_ * tiles_y_);
  // What a steady tick would otherwise grow (W336): the check's three readings a tile each, and the
  // decisions, of which one check queues at most a wake for a sleeping tile and a settle for an
  // awake one, each once, and which are applied before the next check reads.
  const u32 count = tile_count();
  check_within_.assign(count, u8{1});
  check_needed_.assign(count, u8{0});
  check_speeds_.assign(count, 0.0);
  pending_.clear();
  pending_.reserve(2u * count);
  account_ = {};
  pages_made_ = 0;
  feet_ = false;
  landing_ = false;
  landed_before_ = false;
  land_m_.clear();
  land_x_.clear();
  land_y_.clear();
  coarse_count_ = 0;
  kept_fine_count_ = 0;
  slow_count_ = 0;
  kept_fast_count_ = 0;
  for (bool& lip : lip_)
    lip = false;
  owed_s_ = 0.0;
  run_substeps_ = 0;
  run_ticks_ = 0;
  return true;
}

// ---- a fall's two ends (W255) -------------------------------------------------------------------

void TiledArea::accept_feet() {
  if (feet_) return;
  // A foot lands on fine cells (W195): from here on can_coarsen refuses every tile.
  for (u32 i = 0; i < tile_count() && coarse_count_ != 0; ++i)
    set_coarse(i, false);
  // Nor on a tile that stands behind the tick it lands in (W436): can_slow refuses every tile too.
  for (u32 i = 0; i < tile_count() && slow_count_ != 0; ++i)
    set_slow(i, false);
  feet_ = true;
  const u32 cells = nx_ * ny_;
  land_m_.assign(cells, 0.0);
  land_x_.assign(cells, 0.0);
  land_y_.assign(cells, 0.0);
  for (Tile& t : tiles_)
    t.dirty = true;
}

bool TiledArea::land(const water_state::Foot& foot, f64 tick_s) {
  if (!feet_) return false;
  const f64 cell = static_cast<f64>(desc_.grid.cell_m);
  const std::span<const water_state::Foot> one(&foot, 1);
  // The momentum first: it refuses all the water's call refuses and more, so a refusal lands
  // nothing.
  if (!water_state::add_foot_momentum(one, tick_s, cell * cell, {land_x_.data(), land_x_.size()},
                                      {land_y_.data(), land_y_.size()}))
    return false;
  if (!water_state::add_foot_sources(one, tick_s, cell * cell, {land_m_.data(), land_m_.size()}))
    return false;
  landing_ = landing_ || foot.volume_m3 > 0.0;
  return true;
}

bool TiledArea::land_toe(const water_state::Foot& foot, const water_state::FootWall& wall,
                         std::span<const f64> behind_m, f64 tick_s) {
  if (!feet_) return false;
  const f64 cell = static_cast<f64>(desc_.grid.cell_m);
  return water_state::add_foot_toe(foot, wall, behind_m, tick_s, cell * cell,
                                   {land_x_.data(), land_x_.size()},
                                   {land_y_.data(), land_y_.size()});
}

f64 TiledArea::asleep_share(std::span<const u32> cells) const noexcept {
  if (cells.empty()) return 1.0;
  u32 asleep = 0;
  for (const u32 cell : cells)
    asleep += tiles_[tile_of_cell(cell)].awake ? 0u : 1u;
  return static_cast<f64>(asleep) / static_cast<f64>(cells.size());
}

f64 TiledArea::baked_out_m3s(u32 tile, u32 side) const noexcept {
  if (!on_edge(tile, side)) return 0.0;
  const TileRect r = rect(tile);
  const f64 outward = side == k_edge_west || side == k_edge_south ? -1.0 : 1.0;
  const Vector<f64>& momentum =
      side == k_edge_west || side == k_edge_east ? desc_.hu_m2s : desc_.hv_m2s;
  if (momentum.empty()) return 0.0;
  f64 out = 0.0;
  for (u32 k = 0; k < side_length(r, side); ++k) {
    u32 x = 0;
    u32 y = 0;
    side_cell(r, side, k, x, y);
    out += outward * momentum[y * nx_ + x] * static_cast<f64>(desc_.grid.cell_m);
  }
  return out;
}

// The tiles' weights are what the baked answer runs in across each one's cells, a tile it runs out
// of or carries nothing over weighing nothing, so the tiles' parts add up to the declared
// discharge, whatever the baked momenta add up to (W380). Where the baked answer runs nothing in
// across any tile (still or dry along the edge) it says nothing of the split, and each tile weighs
// its cells, as the solver shares an edge with no wet cell. Awake tiles divide their parts' sum by
// their live conveyance (W379), so it is that sum an awake tile is handed; with every tile awake
// the two sums are the same additions, the part is 1 and the discharge the declared one to the bit.
f64 TiledArea::awake_flux_part(u32 tile, u32 side) const noexcept {
  f64 live = 0.0;
  f64 whole = 0.0;
  for (const bool by_cells : {false, true}) {
    for (u32 i = 0; i < tile_count(); ++i) {
      if (!on_edge(i, side)) continue;
      const f64 weight =
          by_cells ? static_cast<f64>(side_length(rect(i), side)) : -baked_out_m3s(i, side);
      if (!(weight > 0.0)) continue;
      whole += weight;
      if (i == tile || tiles_[i].awake) live += weight;
    }
    if (whole > 0.0) break;
  }
  return live / whole;
}

// One sum over the awake tiles' own flux cells, tile by tile and cell by cell from the side's low
// end: a single grid's order, and the solver's own expression, so with every tile awake it is that
// grid's sum to the bit. A lone awake tile is the whole edge, whose sum the solver takes itself. A
// tile at twice the cell (W195) sums its own cells, each two of the area's wide.
water_state::EdgeWhole TiledArea::awake_conveyance(u32 side) const noexcept {
  water_state::EdgeWhole whole;
  const f64 dry = water_state::Config{}.dry_depth_m;
  u32 sharers = 0;
  for (u32 i = 0; i < tile_count(); ++i)
    sharers += tiles_[i].awake && on_edge(i, side) ? 1u : 0u;
  if (sharers < 2) return whole;
  for (u32 i = 0; i < tile_count(); ++i) {
    const Tile& t = tiles_[i];
    if (!t.awake || !on_edge(i, side)) continue;
    TileRect r = rect(i);
    if (t.coarse) r = {0, 0, t.twice->nx, t.twice->ny};
    const Vector<f64>& own = t.coarse ? t.twice->h : t.h;
    const f64 width = t.coarse ? 2.0 : 1.0;
    for (u32 k = 0; k < side_length(r, side); ++k) {
      u32 x = 0;
      u32 y = 0;
      side_cell(r, side, k, x, y);
      const f64 h = own[(y - r.y0) * r.nx + (x - r.x0)];
      whole.conveyance += width * water_state::flux_conveyance(h, desc_.manning, dry);
      whole.cells += width;
    }
  }
  return whole;
}

// A tile that wakes or retires changes what the area's flux edge asks of every awake tile on it,
// its neighbour or not (W379): their grids are made again.
void TiledArea::flux_sharers_changed(u32 tile) noexcept {
  for (u32 side = 0; side < 4; ++side) {
    if (side_kind(desc_.edges, side) != water_state::Edge::flux || !on_edge(tile, side)) continue;
    for (u32 i = 0; i < tile_count(); ++i)
      if (on_edge(i, side)) tiles_[i].dirty = true;
  }
}

void TiledArea::need(u32 tile, u64 tick) {
  if (tiles_[tile].awake) return;
  const u64 apply_at = tick + k_check_ticks;
  for (const Decision& d : pending_)
    if (d.tile == tile && d.wake) return;
  pending_.push_back(Decision{apply_at, tile, true});
}

// The tick's feet into the awake tiles' grids, a plane beside the area's own source
// (Inputs::landing_m_per_s) and on the tile's own cells only (a halo's is its own tile's). Run
// again on the first tick that lands nothing, to take the last one's rates out.
void TiledArea::load_feet() {
  if (!landing_ && !landed_before_) return;
  for (u32 i = 0; i < tile_count(); ++i) {
    Tile& t = tiles_[i];
    if (!t.awake) continue;
    if (t.dirty) make_grid(i);
    const TileRect r = rect(i);
    const u32 gnx = t.grid->config().nx;
    for (u32 y = 0; y < r.ny; ++y) {
      for (u32 x = 0; x < r.nx; ++x) {
        const u32 k = (r.y0 + y - t.gy0) * gnx + (r.x0 + x - t.gx0);
        const u32 c = (r.y0 + y) * nx_ + r.x0 + x;
        t.land[k] = land_m_[c];
        t.push_x[k] = land_x_[c];
        t.push_y[k] = land_y_[c];
      }
    }
  }
  landed_before_ = landing_;
}

TileRect TiledArea::rect(u32 tile) const noexcept {
  const u32 tx = tile % tiles_x_;
  const u32 ty = tile / tiles_x_;
  const u32 x0 = tx * k_tile_cells > off_x_ ? tx * k_tile_cells - off_x_ : 0;
  const u32 y0 = ty * k_tile_cells > off_y_ ? ty * k_tile_cells - off_y_ : 0;
  const u32 x1 = std::min(nx_, (tx + 1) * k_tile_cells - off_x_);
  const u32 y1 = std::min(ny_, (ty + 1) * k_tile_cells - off_y_);
  return TileRect{x0, y0, x1 - x0, y1 - y0};
}

u32 TiledArea::awake_count() const noexcept {
  u32 n = 0;
  for (const Tile& t : tiles_)
    n += t.awake ? 1u : 0u;
  return n;
}

u64 TiledArea::page_bytes() const noexcept {
  return u64{3} * k_tile_cells * k_tile_cells * sizeof(f64);
}

u64 TiledArea::card_tile_bytes() noexcept {
  // DeviceStep's per-cell buffers today: two copies of k_state_planes planes, the bed, Manning's n
  // and the source, in floats; and a record per 16 x 16 workgroup (WaterPartial, 32 bytes).
  const u64 cells = u64{k_tile_cells} * k_tile_cells;
  return (2 * u64{k_state_planes} + 3) * cells * sizeof(f32) + (cells / 256) * 32;
}

i32 TiledArea::neighbour(u32 tile, u32 side) const noexcept {
  const u32 tx = tile % tiles_x_;
  const u32 ty = tile / tiles_x_;
  switch (side) {
    case k_edge_west: return tx > 0 ? static_cast<i32>(tile - 1) : -1;
    case k_edge_east: return tx + 1 < tiles_x_ ? static_cast<i32>(tile + 1) : -1;
    case k_edge_south: return ty > 0 ? static_cast<i32>(tile - tiles_x_) : -1;
    default: return ty + 1 < tiles_y_ ? static_cast<i32>(tile + tiles_x_) : -1;
  }
}

f64 TiledArea::bound_at(u32 i) const noexcept {
  const f64 e = k_settle_fraction * desc_.depth_m[i];
  return e > k_settle_floor_m ? e : k_settle_floor_m;
}

f64 TiledArea::tile_distance(u32 tile, const TileObserver& o) const noexcept {
  const TileRect r = rect(tile);
  const f64 cell = static_cast<f64>(desc_.grid.cell_m);
  const f64 x0 = desc_.grid.origin.x + r.x0 * cell;
  const f64 x1 = desc_.grid.origin.x + (r.x0 + r.nx) * cell;
  const f64 z0 = desc_.grid.origin.z + r.y0 * cell;
  const f64 z1 = desc_.grid.origin.z + (r.y0 + r.ny) * cell;
  const f64 dx = o.x < x0 ? x0 - o.x : (o.x > x1 ? o.x - x1 : 0.0);
  const f64 dz = o.z < z0 ? z0 - o.z : (o.z > z1 ? o.z - z1 : 0.0);
  return std::sqrt(dx * dx + dz * dz);
}

bool TiledArea::tile_touches(u32 tile, const TileEvent& e) const noexcept {
  const TileRect r = rect(tile);
  const f64 cell = static_cast<f64>(desc_.grid.cell_m);
  const f64 x0 = desc_.grid.origin.x + r.x0 * cell;
  const f64 x1 = desc_.grid.origin.x + (r.x0 + r.nx) * cell;
  const f64 z0 = desc_.grid.origin.z + r.y0 * cell;
  const f64 z1 = desc_.grid.origin.z + (r.y0 + r.ny) * cell;
  return e.x0 <= x1 && e.x1 >= x0 && e.z0 <= z1 && e.z1 >= z0;
}

u32 TiledArea::need_margin(f64 world_rate) const noexcept {
  const f64 rate = world_rate > 0.0 ? world_rate : 0.0;
  const f64 m = std::ceil(k_need_margin_m * rate / static_cast<f64>(desc_.grid.cell_m));
  const f64 most = k_tile_cells;
  return static_cast<u32>(m < most ? m : most);
}

f64 TiledArea::depth(u32 x, u32 y) const noexcept {
  const u32 t = tile_of(x, y);
  if (!tiles_[t].awake) return desc_.depth_m[y * nx_ + x];
  const TileRect r = rect(t);
  return tiles_[t].h[(y - r.y0) * r.nx + (x - r.x0)];
}

f64 TiledArea::momentum_x(u32 x, u32 y) const noexcept {
  const u32 t = tile_of(x, y);
  if (!tiles_[t].awake) return desc_.hu_m2s.empty() ? 0.0 : desc_.hu_m2s[y * nx_ + x];
  const TileRect r = rect(t);
  return tiles_[t].hu[(y - r.y0) * r.nx + (x - r.x0)];
}

f64 TiledArea::momentum_y(u32 x, u32 y) const noexcept {
  const u32 t = tile_of(x, y);
  if (!tiles_[t].awake) return desc_.hv_m2s.empty() ? 0.0 : desc_.hv_m2s[y * nx_ + x];
  const TileRect r = rect(t);
  return tiles_[t].hv[(y - r.y0) * r.nx + (x - r.x0)];
}

std::span<f64> TiledArea::page_depth(u32 tile) {
  ENGINE_ASSERT(!tiles_[tile].coarse, "water_live: a coarse tile's page is not its state");
  catch_up();
  return {tiles_[tile].h.data(), tiles_[tile].h.size()};
}

f64 TiledArea::volume_m3() const noexcept {
  const f64 area = static_cast<f64>(desc_.grid.cell_m) * static_cast<f64>(desc_.grid.cell_m);
  f64 sum = 0.0;
  for (const Tile& t : tiles_) {
    if (!t.awake) continue;
    for (u32 i = 0; i < t.h.size(); ++i)
      sum += t.h[i] * area;
  }
  return sum;
}

void TiledArea::wake(u32 tile, TileWake reason) {
  Tile& t = tiles_[tile];
  if (t.awake) return;
  catch_up();
  const TileRect r = rect(tile);
  const u32 n = r.nx * r.ny;
  if (t.h.empty()) {  // the pages, made at the first wake and kept (ADR-0081 decision 11)
    t.h.resize(n);
    t.hu.resize(n);
    t.hv.resize(n);
    ++pages_made_;
  }
  const f64 area = static_cast<f64>(desc_.grid.cell_m) * static_cast<f64>(desc_.grid.cell_m);
  f64 laid = 0.0;
  for (u32 y = 0; y < r.ny; ++y) {
    for (u32 x = 0; x < r.nx; ++x) {
      const u32 i = (r.y0 + y) * nx_ + r.x0 + x;
      const u32 k = y * r.nx + x;
      t.h[k] = desc_.depth_m[i];
      t.hu[k] = desc_.hu_m2s.empty() ? 0.0 : desc_.hu_m2s[i];
      t.hv[k] = desc_.hv_m2s.empty() ? 0.0 : desc_.hv_m2s[i];
      laid += t.h[k] * area;
    }
  }
  account_.woken_m3 += laid;
  t.awake = true;
  t.reason = reason;
  t.settled_run = false;
  t.disturbed_at = now_;
  t.dirty = true;
  for (u32 s = 0; s < 4; ++s) {
    const i32 nb = neighbour(tile, s);
    if (nb >= 0) tiles_[static_cast<u32>(nb)].dirty = true;
  }
  flux_sharers_changed(tile);
  ++account_.wakes;
  ++account_.wakes_by[static_cast<u32>(reason)];
}

void TiledArea::retire(u32 tile, bool settled) {
  Tile& t = tiles_[tile];
  if (!t.awake) return;
  catch_up();
  const TileRect r = rect(tile);
  const f64 area = static_cast<f64>(desc_.grid.cell_m) * static_cast<f64>(desc_.grid.cell_m);
  f64 held = 0.0;
  f64 over = 0.0;
  for (u32 y = 0; y < r.ny; ++y) {
    for (u32 x = 0; x < r.nx; ++x) {
      const u32 i = (r.y0 + y) * nx_ + r.x0 + x;
      const f64 h = t.h[y * r.nx + x];
      held += h * area;
      over += (h - desc_.depth_m[i]) * area;
    }
  }
  account_.retired_m3 += held;
  account_.balance_m3 += over;
  ++account_.retires;
  ++(settled ? account_.retires_settled : account_.retires_unheld);
  t.awake = false;
  t.reason = TileWake::none;
  t.settled_run = false;
  t.grid.reset();
  if (t.coarse) {  // its pages, read above, were laid from its cells at the last step (W195)
    t.coarse = false;
    t.twice->grid.reset();
    --coarse_count_;
  }
  if (t.slow) {  // caught up above (W436)
    t.slow = false;
    --slow_count_;
  }
  for (u32 s = 0; s < 4; ++s) {
    const i32 nb = neighbour(tile, s);
    if (nb >= 0) tiles_[static_cast<u32>(nb)].dirty = true;
  }
  flux_sharers_changed(tile);
}

// A side's kinds over the tile's own cells of it; list_edges puts a wall at a halo's end cells
// (W378; docs/experiments/water-tiles.md, "Seams").
TileEdges TiledArea::tile_edges(u32 tile) const {
  TileEdges out;
  for (u32 side = 0; side < 4; ++side) {
    const i32 nb = neighbour(tile, side);
    if (nb >= 0) {
      if (tiles_[static_cast<u32>(nb)].awake)
        out.halo[side] = true;
      else
        seam_runs(tile, side, out.seam[side]);
      continue;
    }
    out.area_edge[side] = true;
    water_state::Edge kind = side_kind(desc_.edges, side);
    if (kind == water_state::Edge::flux) {
      // What the edge's awake tiles bring in together: the discharge the area declares (W380:
      // never the baked momenta themselves, whose sum need not be it) less the sleeping tiles'
      // parts. The step gives this tile its own cells' share of it (W379). Where the sleeping
      // tiles keep it all there is nothing to share.
      const f64 part = awake_flux_part(tile, side);
      if (part > 0.0)
        out.discharge_m3s[side] = desc_.edge_discharge_m3s[side] * part;
      else
        kind = water_state::Edge::outflow;
    } else if (kind == water_state::Edge::stage) {
      out.level_datum_m[side] = desc_.edge_level_m[side] - desc_.grid.origin.y;
    }
    side_kind(out.edges, side) = kind;
  }
  return out;
}

// W251's edge with the baked answer outside it (ADR-0083 decision 4), chosen a border cell at a
// time and joined into runs (W381). A tile at twice the cell reads its two fine cells as one.
void TiledArea::seam_runs(u32 tile, u32 side, Vector<SeamRun>& runs) const {
  runs.clear();
  const TileRect r = rect(tile);
  const water_state::Config c{};
  const f64 cell = static_cast<f64>(desc_.grid.cell_m);
  // Inward along the side's normal: +x at the west side, -x at the east, likewise in y.
  const f64 inward = side == k_edge_west || side == k_edge_south ? 1.0 : -1.0;
  const Vector<f64>& along_normal =
      side == k_edge_west || side == k_edge_east ? desc_.hu_m2s : desc_.hv_m2s;
  const u32 each = tiles_[tile].coarse ? 2u : 1u;
  // The last run's levels, read only while it is a stage run: their sum over its wet cells, how
  // many those are, and the lowest and highest of its border cells'.
  f64 run_sum = 0.0;
  u32 run_wet = 0;
  f64 run_low = 0.0;
  f64 run_high = 0.0;
  for (u32 k = 0; k < side_length(r, side); k += each) {
    f64 inflow = 0.0;
    f64 level = 0.0;
    f64 froude = 0.0;
    u32 wet = 0;
    for (u32 m = k; m < k + each; ++m) {
      u32 x = 0;
      u32 y = 0;
      side_cell(r, side, m, x, y);
      const u32 i = y * nx_ + x;
      const f64 h = desc_.depth_m[i];
      if (!(h >= c.dry_depth_m)) continue;
      const f64 q = along_normal.empty() ? 0.0 : along_normal[i];
      inflow += inward * q * cell;
      level += desc_.bed_m[i] + h;
      const f64 fr = std::fabs(q / h) / std::sqrt(c.gravity * h);
      froude = fr > froude ? fr : froude;
      ++wet;
    }
    water_state::Edge kind = water_state::Edge::outflow;
    if (wet > 0)
      kind = inflow > 0.0   ? water_state::Edge::flux
             : froude > 1.0 ? water_state::Edge::open
                            : water_state::Edge::stage;
    const bool stage = kind == water_state::Edge::stage;
    const f64 mean = wet > 0 ? level / wet : 0.0;
    bool joins = !runs.empty() && runs.back().kind == kind;
    if (joins && stage) {
      // One level serves a run only while its cells' own stand within the settling bound's floor of
      // each other: past that a sloping surface would be held up at one end and down at the other.
      run_low = std::min(run_low, mean);
      run_high = std::max(run_high, mean);
      joins = run_high - run_low <= k_settle_floor_m;
    }
    if (!joins) {
      SeamRun fresh;
      fresh.kind = kind;
      runs.push_back(fresh);
      run_sum = 0.0;
      run_wet = 0;
      run_low = mean;
      run_high = mean;
    }
    SeamRun& run = runs.back();
    ++run.cells;
    if (kind == water_state::Edge::flux) run.discharge_m3s += inflow;
    if (stage) {
      run_sum += level;
      run_wet += wet;
      run.level_datum_m = run_sum / run_wet;
    }
  }
}

// The kinds of a grid's sides as the lists the step takes (W280), over the tile's own cells, with a
// wall at each end that is a halo's (W378). Where a side runs on over a halo's end cell, that cell
// is the awake neighbour's, stepped there under that tile's own edge: walled here, a flux edge's
// discharge is shared over the cells that keep it, and no crossing is counted by two tiles. No cell
// of this tile sees the wall: its faces read the halo's cells as they stood before the sub-step,
// and the halo's own update is thrown away. A seam's runs carry a value each (W316), kept in the
// tile for its sub-steps; an area's edge keeps its one value, which its tiles share (W379).
void TiledArea::list_edges(Tile& t, const u32 (&ends)[4], Vector<water_state::EdgeRun> (&listed)[4],
                           water_state::Config& c) {
  c.edges = t.edges.edges;
  for (u32 side = 0; side < 4; ++side) {
    Vector<f64>& discharge = t.run_discharge_m3s[side];
    Vector<f64>& level = t.run_level_m[side];
    discharge.clear();
    level.clear();
    const Vector<SeamRun>& seam = t.edges.seam[side];
    const bool x_side = side == k_edge_west || side == k_edge_east;
    const u32 low = ends[x_side ? k_edge_south : k_edge_west];
    const u32 high = ends[x_side ? k_edge_north : k_edge_east];
    const water_state::Edge kind = side_kind(t.edges.edges, side);
    if (seam.empty() && (kind == water_state::Edge::closed || low + high == 0)) continue;
    Vector<water_state::EdgeRun>& list = listed[side];
    if (low != 0) list.push_back(water_state::EdgeRun{water_state::Edge::closed, low});
    if (seam.empty())
      list.push_back(water_state::EdgeRun{kind, (x_side ? c.ny : c.nx) - low - high});
    for (const SeamRun& run : seam)
      list.push_back(water_state::EdgeRun{run.kind, run.cells});
    if (high != 0) list.push_back(water_state::EdgeRun{water_state::Edge::closed, high});
    c.edge_runs[side] = std::span<const water_state::EdgeRun>(list.data(), list.size());
    if (seam.empty()) continue;
    discharge.assign(list.size(), 0.0);
    level.assign(list.size(), 0.0);
    const u32 first = low != 0 ? 1u : 0u;
    for (u32 k = 0; k < static_cast<u32>(seam.size()); ++k) {
      discharge[first + k] = seam[k].discharge_m3s;
      level[first + k] = seam[k].level_datum_m;
    }
  }
}

// What one side's edge imposes, into a sub-step's inputs: a seam's values a run, or the one value
// of an area's edge.
void TiledArea::edge_inputs(const Tile& t, u32 side, water_state::Inputs& in) {
  in.edge_discharge_m3_per_s[side] = t.edges.discharge_m3s[side];
  in.edge_level_m[side] = t.edges.level_datum_m[side];
  const Vector<f64>& discharge = t.run_discharge_m3s[side];
  const Vector<f64>& level = t.run_level_m[side];
  if (discharge.empty()) return;
  in.edge_run_discharge_m3_per_s[side] = {discharge.data(), discharge.size()};
  in.edge_run_level_m[side] = {level.data(), level.size()};
}

void TiledArea::make_grid(u32 tile) {
  Tile& t = tiles_[tile];
  if (t.coarse) {
    make_coarse_grid(tile);
    return;
  }
  const TileRect r = rect(tile);
  t.edges = tile_edges(tile);
  // A slow tile has a halo beside another slow one alone: on a side it shares with a tile that
  // steps every sub-step it has a wall whose faces are given (W436, as a coarse tile's are).
  const auto halo_cells = [this, tile, &t](u32 side) {
    return t.edges.halo[side] && (!t.slow || slow_neighbour(tile, side)) ? 1u : 0u;
  };
  const u32 hw = halo_cells(k_edge_west);
  const u32 he = halo_cells(k_edge_east);
  const u32 hs = halo_cells(k_edge_south);
  const u32 hn = halo_cells(k_edge_north);
  t.gx0 = r.x0 - hw;
  t.gy0 = r.y0 - hs;
  water_state::Config c;
  c.nx = r.nx + hw + he;
  c.ny = r.ny + hs + hn;
  c.cell_m = static_cast<f64>(desc_.grid.cell_m);
  const u32 ends[4] = {hw, he, hs, hn};
  Vector<water_state::EdgeRun> listed[4];  // the Solver keeps a copy of its own
  list_edges(t, ends, listed, c);
  t.grid = std::make_unique<water_state::Solver>(c);
  const u32 n = c.nx * c.ny;
  t.bed.resize(n);
  t.manning.clear();
  t.source.clear();
  if (desc_.manning > 0.0) t.manning.resize(n);
  if (!desc_.source_m_per_s.empty()) t.source.resize(n);
  if (feet_) {  // falls land here (W255): load_feet lays a tick's landing over these
    t.land.assign(n, 0.0);
    t.push_x.assign(n, 0.0);
    t.push_y.assign(n, 0.0);
  }
  for (u32 y = 0; y < c.ny; ++y) {
    for (u32 x = 0; x < c.nx; ++x) {
      const u32 k = y * c.nx + x;
      const u32 ax = t.gx0 + x;
      const u32 ay = t.gy0 + y;
      const u32 i = ay * nx_ + ax;
      t.bed[k] = desc_.bed_m[i];
      if (!t.manning.empty()) t.manning[k] = desc_.manning;
      // A source acts on the tile's own cells only: a halo's is its own tile's.
      if (!t.source.empty()) t.source[k] = tile_of(ax, ay) == tile ? desc_.source_m_per_s[i] : 0.0;
    }
  }
  if (coarse_count_ != 0) lay_coarse_halo(tile, true);
  if (t.slow) make_seams(tile);
  t.dirty = false;
}

void TiledArea::load_grid(u32 tile) {
  Tile& t = tiles_[tile];
  water_state::Solver& g = *t.grid;
  const u32 gnx = g.config().nx;
  const u32 gny = g.config().ny;
  std::span<f64> h = g.depth();
  std::span<f64> hu = g.momentum_x();
  std::span<f64> hv = g.momentum_y();
  for (u32 y = 0; y < gny; ++y) {
    for (u32 x = 0; x < gnx; ++x) {
      const u32 k = y * gnx + x;
      const u32 ax = t.gx0 + x;
      const u32 ay = t.gy0 + y;
      const u32 owner = tile_of(ax, ay);
      if (owner != tile &&
          (!tiles_[owner].awake || tiles_[owner].coarse || (t.slow && !tiles_[owner].slow))) {
        // A halo's corner over a sleeping diagonal tile: read by no cell of this tile. Over a
        // coarse tile the page is older than its cells inside an advance (W195): a corner stays
        // dry, so no sub-step is held to it, and a side is laid by lay_coarse_halo below. A slow
        // tile's halo is over slow tiles, and a corner over any other stays dry for the same
        // reason: a run's length does not count it (W436).
        h[k] = 0.0;
        hu[k] = 0.0;
        hv[k] = 0.0;
        continue;
      }
      const Tile& o = tiles_[owner];
      const TileRect r = rect(owner);
      const u32 j = (ay - r.y0) * r.nx + (ax - r.x0);
      h[k] = o.h[j];
      hu[k] = o.hu[j];
      hv[k] = o.hv[j];
    }
  }
  if (coarse_count_ != 0) lay_coarse_halo(tile, false);
  g.reset_ledger();
}

void TiledArea::grid_inputs(const Tile& t, water_state::Inputs& in) const {
  in.bed_m = {t.bed.data(), t.bed.size()};
  if (!t.manning.empty()) in.manning = {t.manning.data(), t.manning.size()};
  if (!t.source.empty()) in.source_m_per_s = {t.source.data(), t.source.size()};
  if (feet_) {
    in.landing_m_per_s = {t.land.data(), t.land.size()};
    in.momentum_source_x_m2_per_s2 = {t.push_x.data(), t.push_x.size()};
    in.momentum_source_y_m2_per_s2 = {t.push_y.data(), t.push_y.size()};
  }
  for (u32 e = 0; e < 4; ++e)
    edge_inputs(t, e, in);
}

void TiledArea::keep_pages(u32 tile) {
  Tile& t = tiles_[tile];
  const TileRect r = rect(tile);
  const water_state::Solver& g = *t.grid;
  const u32 gnx = g.config().nx;
  for (u32 y = 0; y < r.ny; ++y) {
    for (u32 x = 0; x < r.nx; ++x) {
      const u32 k = (r.y0 + y - t.gy0) * gnx + (r.x0 + x - t.gx0);
      const u32 j = y * r.nx + x;
      t.h[j] = g.depth()[k];
      t.hu[j] = g.momentum_x()[k];
      t.hv[j] = g.momentum_y()[k];
    }
  }
}

void TiledArea::count_grid(Tile& t, const water_state::Solver& g) {
  const water_state::Ledger& l = g.ledger();
  account_.source_m3 += l.source_m3;
  account_.roundoff_m3 += l.roundoff_m3;
  for (u32 e = 0; e < 4; ++e) {
    if (t.edges.halo[e]) continue;
    // A side's sum is its own cells': a halo's end cells are walls there (list_edges).
    const f64 out = l.edge_out_m3[e];
    if (t.edges.area_edge[e]) {
      account_.edge_out_m3 += out;
      t.side_out_m3[e] += out;
      continue;
    }
    account_.seam_out_m3 += out;
    // By run, so a side with a stream in and a stream out counts both (W381).
    for (const f64 crossed : g.edge_run_out_m3(e)) {
      if (crossed > 0.0)
        account_.seam_out_by_side_m3[e] += crossed;
      else
        account_.seam_in_by_side_m3[e] -= crossed;
    }
  }
}

// The fastest speeds over every awake cell, as one Solver over the awake cells takes them.
f64 TiledArea::awake_length(f64 max_dt) const noexcept {
  f64 a = 0.0;
  f64 b = 0.0;
  for (const Tile& t : tiles_) {
    if (!t.awake) continue;
    // A coarse tile's own cells (W195), whose length is still held to the fine cell's.
    const Vector<f64>& h = t.coarse ? t.twice->h : t.h;
    const Vector<f64>& hu = t.coarse ? t.twice->hu : t.hu;
    const Vector<f64>& hv = t.coarse ? t.twice->hv : t.hv;
    for (u32 k = 0; k < h.size(); ++k)
      fold_speed(h[k], hu[k], hv[k], a, b);
  }
  const water_state::Config c{};
  const f64 speed = a + b;
  const f64 cell = static_cast<f64>(desc_.grid.cell_m);
  const f64 stable = speed > 0.0 ? c.cfl * cell / speed : std::numeric_limits<f64>::infinity();
  return stable < max_dt ? stable : max_dt;
}

f64 TiledArea::substep(f64 max_dt) {
  for (u32 i = 0; i < tile_count(); ++i)
    if (tiles_[i].awake && tiles_[i].dirty) make_grid(i);
  f64 dt = awake_length(max_dt);
  // The slow tiles' run takes this sub-step in, or closes before it and another opens (W436).
  if (slow_count_ != 0) dt = fit_run(dt, max_dt);
  if (!(dt > 0.0)) return 0.0;
  // The area's flux edges are shared over every awake tile's cells of them by the conveyance the
  // sub-step starts from (W379), which a retry below does not change.
  water_state::EdgeWhole whole[4];
  for (u32 e = 0; e < 4; ++e)
    if (side_kind(desc_.edges, e) == water_state::Edge::flux) whole[e] = awake_conveyance(e);
  // Every awake tile takes the same length. A tile whose baked edges' ghosts are faster than the
  // cells takes a shorter one; the sub-step is then taken again by every tile at that length, from
  // the pages, which nothing has written yet.
  for (;;) {
    bool again = false;
    for (u32 i = 0; i < tile_count() && !again; ++i) {
      Tile& t = tiles_[i];
      if (!t.awake || t.coarse || t.slow) continue;
      load_grid(i);
      water_state::Inputs in;
      grid_inputs(t, in);
      for (u32 e = 0; e < 4; ++e)
        if (t.edges.area_edge[e]) in.edge_whole[e] = whole[e];
      const f64 taken = t.grid->step(in, dt);
      if (!(taken > 0.0)) return 0.0;
      if (taken < dt) {
        dt = taken;
        again = true;
      }
    }
    // The coarse tiles after every fine one, whose faces they take (W195).
    if (coarse_count_ != 0 && !again && !step_coarse(whole, dt, again)) return 0.0;
    if (!again) break;
    ++account_.retries;
  }
  // The tiles' own cells back into their pages, and their account.
  for (u32 i = 0; i < tile_count(); ++i) {
    Tile& t = tiles_[i];
    if (!t.awake || t.slow) continue;
    // A coarse tile's cells are kept by keep_coarse, its pages laid at the end of `advance` (W195).
    if (t.coarse)
      keep_coarse(i);
    else
      keep_pages(i);
    account_.cell_steps += t.coarse ? t.twice->h.size() : t.h.size();
    count_grid(t, t.coarse ? *t.twice->grid : *t.grid);
  }
  ++account_.substeps;
  // What these steps sent into the slow tiles; a run that has no room for another closes (W436).
  if (slow_count_ != 0 && !extend_run(dt)) return 0.0;
  return dt;
}

u64 TiledArea::advance(f64 duration_s) {
  if (awake_count() == 0 || !(duration_s > 0.0)) return 0;
  load_feet();
  u64 steps = 0;
  f64 remaining = duration_s;
  while (remaining > 0.0) {
    const f64 dt = substep(remaining);
    if (!(dt > 0.0)) break;
    ++steps;
    if (dt == remaining) break;
    remaining -= dt;
  }
  if (coarse_count_ != 0) lay_pages();
  if (owed_s_ > 0.0 && ++run_ticks_ >= ranges_.slow_ticks) close_run();  // W436
  return steps;
}

void TiledArea::check(const TileTick& tk) {
  const water_state::Config c{};
  const u32 margin = need_margin(tk.world_rate);
  const f64 cell = static_cast<f64>(desc_.grid.cell_m);
  const u64 apply_at = tk.tick + k_check_ticks;
  const auto queued = [this, apply_at](u32 tile, bool to_wake) {
    for (const Decision& d : pending_)
      if (d.apply_at == apply_at && d.tile == tile && d.wake == to_wake) return true;
    return false;
  };
  // First every awake tile's reading: whether it stands within the bound, its fastest wave, and the
  // needs it makes. A neighbour an awake tile needs does not settle at this check; a sleeping one
  // is woken at apply_at. The three lists were made at `create` and are refilled here: `assign`
  // reuses their capacity, so a check allocates nothing (W336).
  Vector<u8>& within_all = check_within_;
  Vector<u8>& needed = check_needed_;
  Vector<f64>& speeds = check_speeds_;
  within_all.assign(tile_count(), u8{1});
  needed.assign(tile_count(), u8{0});
  speeds.assign(tile_count(), 0.0);
  for (u32 i = 0; i < tile_count(); ++i) {
    Tile& t = tiles_[i];
    if (!t.awake) continue;
    const TileRect r = rect(i);
    bool within = true;
    f64 a = 0.0;
    f64 b = 0.0;
    for (u32 y = 0; y < r.ny; ++y) {
      for (u32 x = 0; x < r.nx; ++x) {
        const u32 k = y * r.nx + x;
        const u32 cell_index = (r.y0 + y) * nx_ + r.x0 + x;
        const f64 live = t.h[k];
        const f64 baked = desc_.depth_m[cell_index];
        fold_speed(live, t.hu[k], t.hv[k], a, b);
        fold_speed(baked, desc_.hu_m2s.empty() ? 0.0 : desc_.hu_m2s[cell_index],
                   desc_.hv_m2s.empty() ? 0.0 : desc_.hv_m2s[cell_index], a, b);
        const bool wet = live >= c.dry_depth_m || baked >= c.dry_depth_m;
        const f64 over = live - baked;  // the same bed: the levels' difference
        if (wet && std::fabs(over) > bound_at(cell_index)) within = false;
        if (!(live >= c.dry_depth_m) || !(over > bound_at(cell_index))) continue;
        // Need: water over the baked answer within the margin of a seam with a sleeping tile.
        const u32 from_side[4] = {x, r.nx - 1 - x, y, r.ny - 1 - y};
        for (u32 s = 0; s < 4; ++s) {
          if (from_side[s] >= margin) continue;
          const i32 nb = neighbour(i, s);
          if (nb < 0) continue;
          if (tiles_[static_cast<u32>(nb)].awake) {
            needed[static_cast<u32>(nb)] = 1;
            continue;
          }
          if (!queued(static_cast<u32>(nb), true))
            pending_.push_back(Decision{apply_at, static_cast<u32>(nb), true});
        }
      }
    }
    within_all[i] = within ? 1 : 0;
    speeds[i] = a > b ? a : b;
  }
  // Then settling: every wet cell within the bound at two checks a crossing apart.
  for (u32 i = 0; i < tile_count(); ++i) {
    Tile& t = tiles_[i];
    if (!t.awake) continue;
    const TileRect r = rect(i);
    if (within_all[i] == 0 || needed[i] != 0) {
      t.settled_run = false;
      continue;
    }
    if (!t.settled_run) {
      // A run begins only at a check after the tile's last wake or event: at the wake's own tick
      // the tile holds the baked answer it was laid from, before anything disturbs it.
      if (tk.tick <= t.disturbed_at) continue;
      t.settled_run = true;
      t.settled_since = tk.tick;
      continue;
    }
    // Two checks a crossing apart: the tile's longer side at its fastest wave, in ticks of this
    // tick's rate.
    const f64 speed = speeds[i];
    u64 crossing = k_check_ticks;
    if (speed > 0.0 && tk.world_rate > 0.0) {
      const f64 s = static_cast<f64>(r.nx > r.ny ? r.nx : r.ny) * cell / speed;
      const f64 ticks = std::ceil(s * 60.0 / tk.world_rate);
      if (ticks > f64(crossing)) crossing = static_cast<u64>(ticks);
    }
    if (tk.tick - t.settled_since >= crossing && !queued(i, false))
      pending_.push_back(Decision{apply_at, i, false});
  }
}

void TiledArea::tick(const TileTick& tk) {
  begin_tick(tk);
  finish_tick(tk);
}

void TiledArea::begin_tick(const TileTick& tk) {
  now_ = tk.tick;
  // The decisions read at tick - k_check_ticks, in the order they were read. One that arrives late
  // (the card's form) is applied at the tick it arrives, and counted there.
  u32 kept = 0;
  for (u32 d = 0; d < pending_.size(); ++d) {
    const Decision dec = pending_[d];
    if (dec.apply_at > tk.tick) {
      pending_[kept++] = dec;
      continue;
    }
    Tile& t = tiles_[dec.tile];
    if (dec.wake) {
      wake(dec.tile, TileWake::need);
    } else if (t.awake && !t.held && !t.linked && t.settled_run) {
      retire(dec.tile, true);
    }
  }
  pending_.resize(kept);
  // Events wake what they touch, at their own tick.
  for (const TileEvent& e : tk.events)
    for (u32 i = 0; i < tile_count(); ++i)
      if (tile_touches(i, e)) {
        wake(i, TileWake::event);
        // An event on a tile an observer woke makes it the event's: what the event disturbed is
        // retired by settling, not by the observers leaving. On a tile already awake it ends any
        // settled run, so a settle decision read before the event is dropped when it falls due
        // and a new run begins at a check after the event.
        Tile& hit = tiles_[i];
        hit.reason = TileWake::event;
        hit.settled_run = false;
        hit.disturbed_at = tk.tick;
      }
  // Observers: within range wakes; beyond range and hysteresis, a tile an observer woke retires,
  // settled or not.
  for (u32 i = 0; i < tile_count(); ++i) {
    f64 nearest = std::numeric_limits<f64>::infinity();
    for (const TileObserver& o : tk.observers) {
      const f64 d = tile_distance(i, o);
      nearest = d < nearest ? d : nearest;
    }
    Tile& t = tiles_[i];
    t.held = nearest <= ranges_.wake_m + ranges_.hysteresis_m;
    if (nearest <= ranges_.wake_m) wake(i, TileWake::observer);
    if (t.awake && t.reason == TileWake::observer && !t.held && !t.linked) retire(i, false);
    t.linked = false;  // a fall that still holds it asks again this tick (hold_linked)
  }
  // The awake tiles' levels, once a tick and never inside a step (W195).
  if (ranges_.coarse_m > 0.0) set_levels(tk.observers);
  // Then their rates, by what the caller says nobody observes (W436).
  if (ranges_.slow_ticks > 1) set_rates(tk.unobserved);
}

void TiledArea::finish_tick(const TileTick& tk) {
  for (Tile& t : tiles_)
    for (f64& out : t.side_out_m3)
      out = 0.0;
  if (tk.length_s > 0.0) advance(tk.length_s);
  if (landing_) {
    std::fill(land_m_.begin(), land_m_.end(), 0.0);
    std::fill(land_x_.begin(), land_x_.end(), 0.0);
    std::fill(land_y_.begin(), land_y_.end(), 0.0);
    landing_ = false;
  }
  if (tk.tick % k_check_ticks != 0) return;
  catch_up();  // a check reads every tile at one time (W436)
  check(tk);
}

}  // namespace engine::water_live

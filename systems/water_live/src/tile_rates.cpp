// A tile nobody observes, at a longer interval (roadmap W436; docs/experiments/water-tiles.md, "A
// tile nobody observes"): the reference's form. The rest of TiledArea is tiles.cpp's.
//
// The slow tiles take one step over a run of the others' sub-steps. While the run is open they are
// not stepped: a tile beside one reads its cells as they stood when the run opened, and what its
// own step sends through their seam is added up, a face at a time. When the run closes every slow
// tile steps once over the whole of it: it takes on such a seam those sums over the run's length,
// and beside another slow tile a halo of its cells, which stood still as its own did.

#include <core/base/assert.h>
#include <systems/water_live/tiles.h>

#include <limits>
#include <memory>
#include <span>

namespace engine::water_live {

namespace {

bool is_x_side(u32 side) noexcept { return side == k_edge_west || side == k_edge_east; }

// The k-th cell of the tile `q` beside ours that touches our side `side`, in its own pages. Two
// tiles that meet have the same cells along the seam.
u32 seam_cell(const TileRect& q, u32 side, u32 k) noexcept {
  switch (side) {
    case k_edge_west: return k * q.nx + q.nx - 1;
    case k_edge_east: return k * q.nx;
    case k_edge_south: return (q.ny - 1) * q.nx + k;
    default: return k;
  }
}

}  // namespace

// ---- which tiles --------------------------------------------------------------------------------

bool TiledArea::can_slow(u32 tile) const noexcept {
  if (ranges_.slow_ticks <= 1 || feet_) return false;
  const Tile& t = tiles_[tile];
  const TileRect r = rect(tile);
  if (!t.awake || t.coarse || r.nx < 2 || r.ny < 2) return false;
  const water_state::Edge kinds[4] = {desc_.edges.west, desc_.edges.east, desc_.edges.south,
                                      desc_.edges.north};
  for (u32 side = 0; side < 4; ++side) {
    if (coarse_neighbour(tile, side)) return false;
    if (!on_edge(tile, side)) continue;
    if (lip_[side]) return false;
    if (kinds[side] != water_state::Edge::closed && kinds[side] != water_state::Edge::outflow)
      return false;
  }
  return true;
}

bool TiledArea::set_slow(u32 tile, bool to_slow) {
  Tile& t = tiles_[tile];
  if (!t.awake || (to_slow && !can_slow(tile))) return false;
  if (t.slow == to_slow) return true;
  catch_up();
  t.slow = to_slow;
  if (to_slow) {
    ++slow_count_;
    ++account_.slowed;
  } else {
    --slow_count_;
    ++account_.resumed;
  }
  t.dirty = true;
  for (u32 s = 0; s < 4; ++s) {
    const i32 nb = neighbour(tile, s);
    if (nb >= 0) tiles_[static_cast<u32>(nb)].dirty = true;
  }
  return true;
}

// A tile's rate by the caller's set alone, so a replay of the ticks takes the same steps. A tile of
// the set that may not be slow is counted: the set asked for it and does not get it.
void TiledArea::set_rates(std::span<const u8> unobserved) {
  kept_fast_count_ = 0;
  for (u32 i = 0; i < tile_count(); ++i) {
    if (!tiles_[i].awake) continue;
    const bool wanted = i < unobserved.size() && unobserved[i] != 0;
    const bool may = wanted && can_slow(i);
    if (wanted && !may) ++kept_fast_count_;
    set_slow(i, may);
  }
}

// A fall reads what its lip lets out at the end of every tick, and a run hands that over only when
// it closes: all at once, or, closed as a tick begins, before the tick's own sum is started.
void TiledArea::accept_lip(u32 side) {
  lip_[side] = true;
  for (u32 i = 0; i < tile_count() && slow_count_ != 0; ++i)
    if (tiles_[i].slow && on_edge(i, side)) set_slow(i, false);
}

bool TiledArea::slow_neighbour(u32 tile, u32 side) const noexcept {
  const i32 nb = neighbour(tile, side);
  return nb >= 0 && tiles_[static_cast<u32>(nb)].slow;
}

// Called as a slow tile's grid is made, with no run open: every change of a neighbour closes it.
void TiledArea::make_seams(u32 tile) {
  Tile& t = tiles_[tile];
  if (t.seams == nullptr) t.seams = std::make_unique<SlowSeams>();
  const TileRect r = rect(tile);
  for (u32 side = 0; side < 4; ++side) {
    const bool given = t.edges.halo[side] && !slow_neighbour(tile, side);
    const u32 faces = given ? (is_x_side(side) ? r.ny : r.nx) : 0;
    t.seams->sent[side].assign(faces, water_state::EdgeFace{});
    t.seams->given[side].assign(faces, water_state::EdgeFace{});
  }
}

// ---- a run --------------------------------------------------------------------------------------

// The longest a run may be from what it has seen: the slow tiles' own limit, their edges' ghosts in
// it, and the step's own condition over the fastest speeds of their cells and of the cells beside
// them at every sub-step so far. Under both no slow cell loses more over the run than it holds
// (docs/experiments/water-tiles.md, "A tile nobody observes").
f64 TiledArea::run_limit() const noexcept {
  const f64 speed = run_a_ + run_b_;
  if (!(speed > 0.0)) return run_own_s_;
  const f64 stable = water_state::Config{}.cfl * static_cast<f64>(desc_.grid.cell_m) / speed;
  return stable < run_own_s_ ? stable : run_own_s_;
}

// The cells across every seam, as they stand now, into the run's fastest speeds.
void TiledArea::fold_seam_cells() noexcept {
  for (u32 i = 0; i < tile_count(); ++i) {
    if (!tiles_[i].slow) continue;
    for (u32 side = 0; side < 4; ++side) {
      const u32 faces = static_cast<u32>(tiles_[i].seams->sent[side].size());
      if (faces == 0) continue;
      const u32 other = static_cast<u32>(neighbour(i, side));
      const Tile& o = tiles_[other];
      const TileRect q = rect(other);
      for (u32 k = 0; k < faces; ++k) {
        const u32 j = seam_cell(q, side, k);
        fold_speed(o.h[j], o.hu[j], o.hv[j], run_a_, run_b_);
      }
    }
  }
}

// The slow tiles' grids loaded with the state the run's one step starts from. Nothing writes a slow
// tile's cells before close_run steps them. False when a grid refuses its inputs.
bool TiledArea::open_run() {
  run_substeps_ = 0;
  run_ticks_ = 0;
  run_own_s_ = std::numeric_limits<f64>::infinity();
  run_a_ = 0.0;
  run_b_ = 0.0;
  for (u32 i = 0; i < tile_count(); ++i) {
    Tile& t = tiles_[i];
    if (!t.slow) continue;
    load_grid(i);
    water_state::Inputs in;
    grid_inputs(t, in);
    const f64 own = t.grid->stable_step(in);
    if (!(own > 0.0)) return false;
    run_own_s_ = own < run_own_s_ ? own : run_own_s_;
    for (u32 k = 0; k < t.h.size(); ++k)
      fold_speed(t.h[k], t.hu[k], t.hv[k], run_a_, run_b_);
    for (Vector<water_state::EdgeFace>& side : t.seams->sent)
      for (water_state::EdgeFace& sum : side)
        sum = {};
  }
  fold_seam_cells();
  return true;
}

// The length of the coming sub-step, `dt` or shorter, with the run it belongs to open. A run it
// would take past its limit closes first, and the sub-step's length is read again from the cells
// that leaves.
f64 TiledArea::fit_run(f64 dt, f64 max_dt) {
  if (owed_s_ > 0.0) {
    fold_seam_cells();
    if (owed_s_ + dt <= run_limit()) return dt;
    if (!close_run()) return 0.0;
    dt = awake_length(max_dt);
  }
  if (!open_run()) return 0.0;
  const f64 limit = run_limit();
  return dt < limit ? dt : limit;
}

// What the tile across `side` sent through the seam in the sub-step of `dt` it has just taken: its
// own faces, one a cell. join_faces of a face with itself is its numbers for one side of it.
void TiledArea::gather_seam(u32 tile, u32 side, f64 dt) {
  SlowSeams& s = *tiles_[tile].seams;
  const TileRect r = rect(tile);
  const u32 other = static_cast<u32>(neighbour(tile, side));
  const Tile& o = tiles_[other];
  const TileRect q = rect(other);
  const water_state::Solver& g = *o.grid;
  const bool x_side = is_x_side(side);
  const bool other_is_low = side == k_edge_west || side == k_edge_south;
  const u32 f = x_side ? (other_is_low ? q.x0 + q.nx : q.x0) - o.gx0
                       : (other_is_low ? q.y0 + q.ny : q.y0) - o.gy0;
  const u32 first = x_side ? r.y0 - o.gy0 : r.x0 - o.gx0;
  for (u32 k = 0; k < s.sent[side].size(); ++k) {
    const water_state::FaceFlux face = x_side ? g.x_face(f, first + k) : g.y_face(first + k, f);
    const water_state::EdgeFace one = water_state::join_faces(face, face, !other_is_low);
    water_state::EdgeFace& sum = s.sent[side][k];
    sum.h += one.h * dt;
    sum.n += one.n * dt;
    sum.t += one.t * dt;
    sum.g += one.g * dt;
    s.given[side][k] = one;
  }
}

// After every other tile has stepped by `dt`. A run with no room for one more sub-step like this
// one closes at once, so where the water allows no longer step no tile is ever behind.
bool TiledArea::extend_run(f64 dt) {
  for (u32 i = 0; i < tile_count(); ++i) {
    if (!tiles_[i].slow) continue;
    for (u32 side = 0; side < 4; ++side)
      if (!tiles_[i].seams->sent[side].empty()) gather_seam(i, side, dt);
  }
  owed_s_ += dt;
  ++run_substeps_;
  return owed_s_ + dt <= run_limit() || close_run();
}

// The slow tiles' one step, over all the run is long. The run is closed after it whatever a grid
// says; false when one refuses its inputs (a face that is not finite), as a sub-step is.
bool TiledArea::close_run() {
  bool stepped = true;
  for (u32 i = 0; i < tile_count(); ++i) {
    Tile& t = tiles_[i];
    if (!t.slow) continue;
    const TileRect r = rect(i);
    water_state::Inputs in;
    grid_inputs(t, in);
    for (u32 e = 0; e < 4; ++e) {
      Vector<water_state::EdgeFace>& given = t.seams->given[e];
      if (given.empty()) continue;
      const Vector<water_state::EdgeFace>& sent = t.seams->sent[e];
      for (u32 k = 0; k < given.size() && run_substeps_ > 1; ++k)
        given[k] = {sent[k].h / owed_s_, sent[k].n / owed_s_, sent[k].t / owed_s_,
                    sent[k].g / owed_s_};
      in.edge_faces[e].faces = {given.data(), given.size()};
      in.edge_faces[e].first = is_x_side(e) ? r.y0 - t.gy0 : r.x0 - t.gx0;
    }
    const f64 taken = t.grid->step(in, owed_s_);
    // open_run read the limit from this same state and these inputs. A shorter step would lose the
    // rest of what the neighbours sent, so it is held in every build.
    ENGINE_VERIFY(!(taken > 0.0) || taken == owed_s_, "water_live: a run longer than its limit");
    stepped = stepped && taken > 0.0;
  }
  for (u32 i = 0; i < tile_count(); ++i) {
    Tile& t = tiles_[i];
    if (!t.slow) continue;
    keep_pages(i);
    account_.cell_steps += t.h.size();
    count_grid(t, *t.grid);
  }
  ++account_.runs;
  account_.run_substeps += run_substeps_;
  owed_s_ = 0.0;
  run_substeps_ = 0;
  run_ticks_ = 0;
  return stepped;
}

f64 TiledArea::crossing_m3() const noexcept {
  if (!(owed_s_ > 0.0)) return 0.0;
  const f64 cell = static_cast<f64>(desc_.grid.cell_m);
  f64 in = 0.0;
  for (const Tile& t : tiles_) {
    if (!t.slow) continue;
    for (u32 side = 0; side < 4; ++side) {
      // A face's flux is along +x or +y: into the tile at its low sides, out of it at the others.
      const f64 inward = side == k_edge_west || side == k_edge_south ? cell : -cell;
      for (const water_state::EdgeFace& sum : t.seams->sent[side])
        in += inward * sum.h;
    }
  }
  return in;
}

}  // namespace engine::water_live

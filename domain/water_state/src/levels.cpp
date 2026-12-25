// Water at two resolutions, two to one (roadmap W195; docs/experiments/water-nested-tiles.md): the
// join at a seam, a cell's change of level, and the faces a step takes as given.

#include <domain/water_state/levels.h>
#include <domain/water_state/water_state.h>

#include <cmath>

namespace engine::water_state {

EdgeFace join_faces(const FaceFlux& a, const FaceFlux& b, bool coarse_is_low) noexcept {
  EdgeFace out;
  out.h = 0.5 * (a.h + b.h);
  out.n = coarse_is_low ? 0.5 * (a.nl + b.nl) : 0.5 * (a.nr + b.nr);
  out.t = 0.5 * (a.t + b.t);
  out.g = 0.5 * (a.g + b.g);
  return out;
}

f64 coarse_rise(const std::array<f64, 4>& bed) noexcept {
  f64 low = bed[0];
  for (const f64 z : bed)
    low = z < low ? z : low;
  return coarse_mean(bed) - low;
}

CoarseCell coarsen(const FineCells& fine, f64 dry_depth_m) noexcept {
  CoarseCell out;
  out.bed = coarse_mean(fine.bed);
  out.h = coarse_mean(fine.h);
  if (out.h >= dry_depth_m) {
    out.hu = coarse_mean(fine.hu);
    out.hv = coarse_mean(fine.hv);
  }
  return out;
}

void refine(const CoarseCell& coarse, FineCells& fine, f64 dry_depth_m) noexcept {
  fine.h = {};
  fine.hu = {};
  fine.hv = {};
  if (!(coarse.h > 0.0)) return;
  // The four from the lowest bed up; equal beds keep their order, so the answer is one answer.
  std::array<u32, 4> order{0, 1, 2, 3};
  for (u32 i = 1; i < 4; ++i)
    for (u32 j = i; j > 0 && fine.bed[order[j]] < fine.bed[order[j - 1]]; --j) {
      const u32 swap = order[j];
      order[j] = order[j - 1];
      order[j - 1] = swap;
    }
  // Heights over the lowest bed: a cell's rise. The level L over it holds the four's water D when
  // the wet ones' L - rise add up to D: with m wet, L = (D + their rises) / m, and m is the first
  // for which the next cell's rise is not under it. The deepest cell holds L, so D >= L, and each
  // wet rise is under L: the sums below are of the size of D and round by a few eps of it.
  const f64 low = fine.bed[order[0]];
  const f64 water = 4.0 * coarse.h;
  f64 rises = 0.0;
  f64 level = water;
  for (u32 m = 1; m <= 4; ++m) {
    rises += fine.bed[order[m - 1]] - low;
    level = (water + rises) / static_cast<f64>(m);
    if (m == 4 || !(fine.bed[order[m]] - low < level)) break;
  }
  for (u32 k = 0; k < 4; ++k) {
    const f64 depth = level - (fine.bed[k] - low);
    fine.h[k] = depth > 0.0 ? depth : 0.0;
  }
  if (!(coarse.h >= dry_depth_m)) return;
  const f64 u = coarse.hu / coarse.h;
  const f64 v = coarse.hv / coarse.h;
  for (u32 k = 0; k < 4; ++k) {
    if (!(fine.h[k] >= dry_depth_m)) continue;
    fine.hu[k] = fine.h[k] * u;
    fine.hv[k] = fine.h[k] * v;
  }
}

// ---- a step's faces, read and given -------------------------------------------------------------

FaceFlux Solver::x_face(u32 f, u32 y) const noexcept {
  const u32 i = y * (config_.nx + 1) + f;
  return {fx_h_[i], fx_nl_[i], fx_nr_[i], fx_t_[i], fx_g_[i]};
}

FaceFlux Solver::y_face(u32 x, u32 r) const noexcept {
  const u32 i = r * config_.nx + x;
  return {fy_h_[i], fy_nl_[i], fy_nr_[i], fy_t_[i], fy_g_[i]};
}

// A given run stands where the edge is a wall, inside its side, and finite; a solver that carries
// quantities is given none, since no face here says what crosses with the water.
bool Solver::edge_faces_fit(const Inputs& in) const noexcept {
  u32 base = 0;
  for (u32 e = 0; e < k_edge_count; ++e) {
    const u32 side = e < 2 ? config_.ny : config_.nx;
    const EdgeFaces& given = in.edge_faces[e];
    const u32 count = static_cast<u32>(given.faces.size());
    if (count != 0) {
      if (config_.carried != 0) return false;
      if (given.faces.size() > side || given.first > side - count) return false;
      for (u32 k = 0; k < count; ++k) {
        if (edge_kind_[base + given.first + k] != Edge::closed) return false;
        const EdgeFace& f = given.faces[k];
        if (!std::isfinite(f.h) || !std::isfinite(f.n) || !std::isfinite(f.t) ||
            !std::isfinite(f.g))
          return false;
      }
    }
    base += side;
  }
  return true;
}

// The given faces over the walls the face passes wrote there, before the update reads them, and
// what crosses them into the ledger: the update counts no wall, so each is counted here and once.
void Solver::take_edge_faces(const Inputs& in, f64 dt) noexcept {
  const u32 nx = config_.nx;
  const u32 ny = config_.ny;
  const f64 edge_volume = dt * config_.cell_m;
  for (u32 e = 0; e < k_edge_count; ++e) {
    const EdgeFaces& given = in.edge_faces[e];
    if (given.faces.empty()) continue;
    const bool x_side = e < 2;
    const bool low_side = e == 0 || e == 2;
    f64 out = 0.0;
    for (u32 k = 0; k < static_cast<u32>(given.faces.size()); ++k) {
      const u32 along = given.first + k;
      const EdgeFace& f = given.faces[k];
      if (x_side) {
        const u32 i = along * (nx + 1) + (low_side ? 0 : nx);
        fx_h_[i] = f.h;
        fx_nl_[i] = f.n;
        fx_nr_[i] = f.n;
        fx_t_[i] = f.t;
        fx_g_[i] = f.g;
      } else {
        const u32 i = (low_side ? 0 : ny * nx) + along;
        fy_h_[i] = f.h;
        fy_nl_[i] = f.n;
        fy_nr_[i] = f.n;
        fy_t_[i] = f.t;
        fy_g_[i] = f.g;
      }
      const f64 crossed = f.h * edge_volume;
      out += low_side ? -crossed : crossed;
    }
    ledger_.edge_out_m3[e] += out;
    ledger_.open_edge_out_m3 += out;
  }
}

}  // namespace engine::water_state

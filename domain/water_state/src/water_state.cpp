#include <core/base/assert.h>
#include <core/jobs/job_system.h>
#include <core/math/deterministic.h>
#include <domain/water_state/water_state.h>

#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

// The scheme, with the paper and equation each part comes from (docs/subsystems/water_state.md,
// "The step"):
//   - the update U' = U - dt/dx (F(i+1/2, left side) - F(i-1/2, right side)), the bed's height at a
//     face the larger of its two cells', each side's depth reconstructed hydrostatically against
//     it, and the normal momentum's flux corrected on each side by g/2 (h^2 - h*^2): the
//     hydrostatic reconstruction, Audusse, Bouchut, Bristeau and Sainte-Marie (2016), (3.1)-(3.5),
//     after Audusse et al. (2004);
//   - where the bed falls under water on the higher cell, the bed's push on that water taken over
//     its own depth down the fall rather than the lower cell's wedge alone (W260, this module's
//     derivation, docs/experiments/steep-slope-form.md, "The mend"), so a sheet on a plane is
//     driven by g h dz whatever its depth against dz and a lake at rest is unchanged to the bit,
//     the fall capped at one cell's width (ADR-0086);
//   - the flux of the system without a bed between the two reconstructed states: the
//     central-upwind flux of Bollermann, Chen, Kurganov and Noelle (2014), (2.8), with its
//     one-sided speeds (2.13)-(2.14), applied across x faces and y faces in turn;
//   - a velocity of zero below the dry depth (the same paper, section 2, eps = 1e-9);
//   - Manning's friction, g n^2 |u| u / h^(1/3) (the grounding page's form), integrated linearly
//     implicitly so it can stop a flow and never reverse it (derived on the page);
//   - the ground's take by Green and Ampt's rate, integrated implicitly (derived on the page);
//   - the dissipation as the residual of each cell's energy balance, with the same flux formula
//     carrying the energy across the faces (derived on the page);
//   - a front, for the foam, as a face whose shallow side shoots into the deep one, the front's own
//     speed taken out by the mass that crosses it (W193, derived on the page), feeding it where the
//     surface rises as a breaking wave's does (Kennedy et al. 2000's onset, ADR-0080) or, by an
//     option that is off, where the front stands (ADR-0091, proposed).

namespace engine::water_state {

namespace {

struct Flux {
  f64 h;  // mass, m^2/s
  f64 n;  // normal momentum, m^3/s^2
  f64 t;  // transverse momentum, m^3/s^2
  f64 g;  // energy over the density, per metre of face, m^4/s^3
};

inline f64 pressure(f64 g, f64 h) noexcept { return 0.5 * g * h * h; }

inline f64 max3(f64 a, f64 b, f64 c) noexcept {
  const f64 m = a > b ? a : b;
  return m > c ? m : c;
}

inline f64 min3(f64 a, f64 b, f64 c) noexcept {
  const f64 m = a < b ? a : b;
  return m < c ? m : c;
}

// Energy over the density, per area, of a state on a bed z: h |u|^2 / 2 + g h^2 / 2 + g h z.
inline f64 energy(f64 g, f64 h, f64 un, f64 ut, f64 z) noexcept {
  return 0.5 * h * (un * un + ut * ut) + pressure(g, h) + g * h * z;
}

// Its flux across a face: u_n (h |u|^2 / 2 + g h^2 + g h z).
inline f64 energy_flux(f64 g, f64 h, f64 un, f64 ut, f64 z) noexcept {
  return un * (0.5 * h * (un * un + ut * ut) + 2.0 * pressure(g, h) + g * h * z);
}

// The flux of the system without a bed between two states, each a depth, a normal velocity and a
// transverse velocity, on the face's bed z. Bollermann et al. (2014), (2.8), with the one-sided
// local speeds of (2.13)-(2.14); the transverse momentum and the energy are the same formula's
// further components. Two identical states give the exact flux of that state, which the formula
// equals in exact arithmetic and which keeps a lake at rest exactly at rest in floating point (the
// flux and the reconstruction's correction then cancel to the bit).
inline Flux face_flux(f64 g, f64 z, f64 hl, f64 ul, f64 vl, f64 hr, f64 ur, f64 vr) noexcept {
  if (hl == hr && ul == ur && vl == vr) {
    const f64 q = hl * ul;
    return {q, q * ul + pressure(g, hl), q * vl, energy_flux(g, hl, ul, vl, z)};
  }
  const f64 cl = std::sqrt(g * hl);
  const f64 cr = std::sqrt(g * hr);
  const f64 ap = max3(ur + cr, ul + cl, 0.0);
  const f64 am = min3(ur - cr, ul - cl, 0.0);
  const f64 span = ap - am;
  if (!(span > 0.0)) return {0.0, 0.0, 0.0, 0.0};
  const f64 ql = hl * ul;
  const f64 qr = hr * ur;
  const f64 apam = ap * am;
  const f64 fh = (ap * ql - am * qr + apam * (hr - hl)) / span;
  const f64 fn =
      (ap * (ql * ul + pressure(g, hl)) - am * (qr * ur + pressure(g, hr)) + apam * (qr - ql)) /
      span;
  const f64 ft = (ap * (ql * vl) - am * (qr * vr) + apam * (hr * vr - hl * vl)) / span;
  const f64 fg = (ap * energy_flux(g, hl, ul, vl, z) - am * energy_flux(g, hr, ur, vr, z) +
                  apam * (energy(g, hr, ur, vr, z) - energy(g, hl, ul, vl, z))) /
                 span;
  return {fh, fn, ft, fg};
}

// The bed's push the hydrostatic reconstruction leaves out under water on a falling bed (W260,
// docs/experiments/steep-slope-form.md, "The mend"). Across a face whose bed falls by dz from the
// higher cell (its own depth `high`) to the lower (`low`), the reconstruction pushes the lower
// cell by its water against a riser, g times the integral over the fall of the lower cell's level
// wedge, max(0, low - t) for t from 0 to dz. The mend takes the depth over the fall as the larger
// of that wedge and the higher cell's own depth, a film that keeps its depth down the half cell,
// and returns the difference, g times the integral of max(0, high - max(0, low - t)):
//   - zero where high <= max(0, low - dz): every lake at rest (low - high == dz) and every
//     shoreline (a dry higher cell, high == 0), to the bit where the depths are exact;
//   - with the riser's push, g high dz on a uniform sheet (high == low), the plane's own drive
//     whatever the sheet's depth against dz, where the reconstruction alone gives
//     g dz (h - dz / 2), or g h^2 / 2 under a sheet thinner than dz;
//   - continuous in all three, and zero on a flat face (dz == 0) and at an edge's ghost.
// With t1 = clamp(low - high, 0, dz) and t2 = min(low, dz) the integral is
// ((t2 - d)^2 - (t1 - d)^2) / 2 + high (dz - t2), d = low - high. It acts on the higher cell's
// water, down the fall.
//
// The fall is capped at dx, one cell's width by default, a face of 45 degrees (ADR-0086, the
// owner's decision of 2026-12-06; Config::push_cap_cells sets another, W309): the push reads the
// bed between two cell centres as a ramp, and past 45 degrees the bed it reads is a riser, which
// pushes only the lower cell's water (the reconstruction's wedge). Uncapped, 1 cm of water over a
// 10 m face inside one 0.25 m cell gains 6.5 m/s in one 60 Hz tick; capped, at most g dt from the
// push. A lake at rest stays exact when the computed
// low - high is at least the fall (always, by a margin, past the cap): then t1 = t2 = the fall and
// both terms are zero to the bit. At or under the cap that is the uncapped push's condition, and
// it can miss by an ulp where the heights are not binary fractions.
inline f64 film_push(f64 g, f64 high, f64 low, f64 dz, f64 dx) noexcept {
  const f64 fall = dz < dx ? dz : dx;
  const f64 d = low - high;
  const f64 t1 = d < 0.0 ? 0.0 : (d < fall ? d : fall);
  const f64 t2 = low < fall ? low : fall;
  const f64 a = t2 - d;
  const f64 b = t1 - d;
  const f64 wedge = 0.5 * (a * a - b * b);
  const f64 film = high * (fall - t2);
  return g * (wedge + film);
}

// h^(1/3) from core/math's deterministic log and exp: the C library's cbrt and pow differ in the
// last bit by library, and the friction decides the momenta.
inline f64 cube_root(f64 h) noexcept { return det::exp(det::log(h) / 3.0); }

// A flux edge's ghost (docs/subsystems/water_state.md, "Edges"; derived there): the ghost carries
// q in, so its outward velocity is -q / h_g, and it keeps the cell's outgoing characteristic,
// -q / h_g + 2 sqrt(g h_g) = r. In s = sqrt(h_g) that is F(s) = 2 sqrt(g) s^3 - r s^2 - q = 0,
// which has one positive root for q > 0 (F(0) = -q, and F rises without bound once it is past its
// one minimum). F is convex right of the root, so Newton's steps from any point right of it fall
// to it monotonically; F(s) >= s^2 (2 sqrt(g) s - max(r, 0) - q) >= 0 for s >= max(1,
// (max(r, 0) + q) / (2 sqrt(g))), which is where they start. Only + - * / decide it, and it stops
// at the first step that does not fall, so it is the same bytes everywhere.
f64 flux_ghost_root(f64 sqrt_g, f64 r, f64 q) noexcept {
  if (!(q > 0.0)) return r > 0.0 ? r / (2.0 * sqrt_g) : 0.0;
  const f64 rp = r > 0.0 ? r : 0.0;
  const f64 start = (rp + q) / (2.0 * sqrt_g);
  f64 s = start > 1.0 ? start : 1.0;
  for (u32 i = 0; i < 128; ++i) {
    const f64 f = (2.0 * sqrt_g * s - r) * s * s - q;
    const f64 d = (6.0 * sqrt_g * s - 2.0 * r) * s;
    const f64 next = s - f / d;
    if (!(next < s)) break;
    s = next;
  }
  return s;
}

constexpr u64 k_fnv_offset = 0xcbf29ce484222325ull;
constexpr u64 k_fnv_prime = 0x100000001b3ull;

u64 fnv_bytes(u64 hash, const f64* data, usize count) noexcept {
  for (usize i = 0; i < count; ++i) {
    u64 bits = 0;
    std::memcpy(&bits, data + i, sizeof bits);
    for (u32 b = 0; b < 8; ++b) {
      hash ^= (bits >> (8 * b)) & 0xffu;
      hash *= k_fnv_prime;
    }
  }
  return hash;
}

}  // namespace

// ---- an edge's kind cell by cell (W280) ---------------------------------------------------------

bool edge_kinds(const Config& config, std::span<Edge> out) noexcept {
  const u32 nx = config.nx;
  const u32 ny = config.ny;
  for (Edge& k : out)
    k = Edge::closed;
  if (out.size() != 2 * (usize{nx} + ny)) return false;
  const std::array<Edge, k_edge_count> one{config.edges.west, config.edges.east, config.edges.south,
                                           config.edges.north};
  usize base = 0;
  bool fit = true;
  for (u32 e = 0; e < k_edge_count; ++e) {
    const u32 count = e < 2 ? ny : nx;
    const std::span<const EdgeRun> runs = config.edge_runs[e];
    if (runs.empty()) {
      for (u32 k = 0; k < count; ++k)
        out[base + k] = one[e];
    } else {
      u64 at = 0;
      for (const EdgeRun& run : runs) {
        if (run.cells == 0 || static_cast<u32>(run.kind) > static_cast<u32>(Edge::critical) ||
            at + run.cells > count) {
          fit = false;
          break;
        }
        for (u32 k = 0; k < run.cells; ++k)
          out[base + at + k] = run.kind;
        at += run.cells;
      }
      if (at != count) fit = false;
    }
    base += count;
  }
  if (!fit)
    for (Edge& k : out)
      k = Edge::closed;
  return fit;
}

CarriedConfig foam_config(const Config& config, FoamWater water, f64 plume_depth_m) noexcept {
  ENGINE_ASSERT(plume_depth_m > 0.0, "water_state: the foam's plume has no depth");
  CarriedConfig foam;
  foam.decay_s =
      water == FoamWater::fresh ? plume_depth_m / k_foam_bubble_rise_m_per_s : k_foam_salt_decay_s;
  foam.per_joule = k_foam_air_share / (config.water_density * config.gravity * plume_depth_m);
  foam.min_speed_m_per_s = k_foam_entrain_speed_m_per_s;
  foam.fronts_only = true;
  return foam;
}

// Mass across a front that moves at c: h_a (u_a - c) = h_b (u_b - c), so the water of the shallow
// side meets it at u_a - c = h_b (u_a - u_b) / (h_b - h_a). With the shallow side on the left that
// is positive into the front, on the right negative, and u_l - u_r has the sign that makes both the
// same number. A front of first order is spread over several faces, and each of those whose
// shallow side still shoots is one (docs/subsystems/water_state.md, "A front, and the foam it
// makes").
f64 front_speed(f64 gravity, f64 dry_depth_m, f64 rise, f64 hl, f64 ul, f64 hr, f64 ur) noexcept {
  const f64 ha = hl < hr ? hl : hr;
  const f64 hb = hl < hr ? hr : hl;
  const f64 dh = hb - ha;
  const f64 du = ul - ur;
  if (!(ha >= dry_depth_m) || !(dh > 0.0) || !(dh >= rise * ha) || !(du > 0.0)) return 0.0;
  const f64 w = hb * du / dh;
  return w >= std::sqrt(gravity * ha) ? w : 0.0;
}

bool front_stands(f64 gravity, f64 hl, f64 ul, f64 hr, f64 ur) noexcept {
  const bool left = hl < hr;  // the shallow side
  const f64 ha = left ? hl : hr;
  const f64 hb = left ? hr : hl;
  const f64 ua = left ? ul : ur;
  const f64 ub = left ? ur : ul;
  return ua * ua >= gravity * ha && ub * ub < gravity * hb;
}

bool surface_breaks(f64 gravity, f64 h0, f64 h1, f64 dt) noexcept {
  const f64 rate = (h1 - h0) / dt;
  return rate >= k_breaking_rise * std::sqrt(gravity * h0);
}

Solver::Solver(const Config& config) : config_(config) {
  ENGINE_ASSERT(config_.carried <= k_max_carried, "water_state: too many carried quantities");
  ENGINE_ASSERT(config_.front_rise > 0.0, "water_state: a front's rise is not positive");
  ENGINE_ASSERT(config_.push_cap_cells >= 0.0, "water_state: the push's cap is negative or NaN");
  if (config_.carried > k_max_carried) config_.carried = k_max_carried;
  if (config_.rows_per_job == 0) config_.rows_per_job = 1;
  cells_ = config_.nx * config_.ny;
  const u32 nx = config_.nx;
  const u32 ny = config_.ny;
  const u32 carried = config_.carried;
  h_.resize(cells_, 0.0);
  hu_.resize(cells_, 0.0);
  hv_.resize(cells_, 0.0);
  ground_.resize(cells_, 0.0);
  carried_.resize(carried * cells_, 0.0);
  speed_.resize(cells_, 0.0);
  tau_x_.resize(cells_, 0.0);
  tau_y_.resize(cells_, 0.0);
  dissipation_.resize(cells_, 0.0);
  u_.resize(cells_, 0.0);
  v_.resize(cells_, 0.0);
  row_a_.resize(ny, 0.0);
  row_b_.resize(ny, 0.0);
  rows_.resize(ny);
  const u32 x_faces = (nx + 1) * ny;
  const u32 y_faces = nx * (ny + 1);
  fx_h_.resize(x_faces, 0.0);
  fx_nl_.resize(x_faces, 0.0);
  fx_nr_.resize(x_faces, 0.0);
  fx_t_.resize(x_faces, 0.0);
  fx_g_.resize(x_faces, 0.0);
  fx_c_.resize(carried * x_faces, 0.0);
  fy_h_.resize(y_faces, 0.0);
  fy_nl_.resize(y_faces, 0.0);
  fy_nr_.resize(y_faces, 0.0);
  fy_t_.resize(y_faces, 0.0);
  fy_g_.resize(y_faces, 0.0);
  fy_c_.resize(carried * y_faces, 0.0);
  bool fronts = false;
  for (u32 k = 0; k < carried; ++k)
    fronts = fronts || config_.carried_config[k].fronts_only;
  if (fronts) {
    fx_w_.resize(x_faces, 0.0);
    fy_w_.resize(y_faces, 0.0);
  }
  const u32 edge_cells = 2 * (nx + ny);
  ghost_h_.resize(edge_cells, 0.0);
  ghost_n_.resize(edge_cells, 0.0);
  ghost_t_.resize(edge_cells, 0.0);
  // The edges' lists, kept here so config_ names no caller's memory (a move keeps the buffer).
  // Counted in the Vector's u32: a list that fits has at most its side's cells as runs.
  u32 listed = 0;
  for (const std::span<const EdgeRun> runs : config_.edge_runs)
    listed += static_cast<u32>(runs.size());
  runs_.resize(listed);
  u32 at = 0;
  for (std::span<const EdgeRun>& runs : config_.edge_runs) {
    const u32 length = static_cast<u32>(runs.size());
    for (u32 k = 0; k < length; ++k)
      runs_[at + k] = runs[k];
    runs = std::span<const EdgeRun>{runs_.data() + at, length};
    at += length;
  }
  edge_kind_.resize(edge_cells, Edge::closed);
  edges_fit_ = edge_kinds(config_, {edge_kind_.data(), edge_kind_.size()});
  for (u32 e = 0, base = 0; e < k_edge_count; ++e) {
    const u32 count = e < 2 ? ny : nx;
    for (u32 k = 0; k < count; ++k) {
      const Edge kind = edge_kind_[base + k];
      edge_open_[e] = edge_open_[e] || kind != Edge::closed;
      edge_ghosts_[e] =
          edge_ghosts_[e] || kind == Edge::flux || kind == Edge::stage || kind == Edge::critical;
      edge_stage_[e] = edge_stage_[e] || kind == Edge::stage;
      flux_cells_[e] += kind == Edge::flux ? 1u : 0u;
    }
    base += count;
  }
  // A value a run (W316): each edge cell's run in its side's list, and each run's flux cells. Only
  // a list that fits is walked; a side with no list keeps run 0, which no value names.
  edge_run_.resize(edge_cells, 0u);
  run_flux_cells_.resize(listed, 0u);
  run_conveyance_.resize(listed, 0.0);
  run_out_.resize(listed, 0.0);
  for (u32 e = 0, base = 0, first = 0; e < k_edge_count; ++e) {
    const u32 count = e < 2 ? ny : nx;
    const std::span<const EdgeRun> runs = config_.edge_runs[e];
    const u32 length = static_cast<u32>(runs.size());
    run_first_[e] = first;
    if (edges_fit_) {
      u32 along = 0;  // a list that fits adds up to its side's cells, so this stays in u32
      for (u32 r = 0; r < length; ++r) {
        for (u32 k = 0; k < runs[r].cells; ++k)
          edge_run_[base + along + k] = r;
        along += runs[r].cells;
        run_flux_cells_[first + r] = runs[r].kind == Edge::flux ? runs[r].cells : 0u;
      }
    }
    first += length;
    base += count;
  }
}

bool Solver::inputs_fit(const Inputs& in) const noexcept {
  const auto fits = [this](std::span<const f64> s) { return s.empty() || s.size() == cells_; };
  if (cells_ == 0) return false;
  if (in.bed_m.size() != cells_) return false;
  if (!fits(in.manning) || !fits(in.source_m_per_s)) return false;
  if (!fits(in.landing_m_per_s) || !fits(in.momentum_source_x_m2_per_s2) ||
      !fits(in.momentum_source_y_m2_per_s2))
    return false;
  const bool k = !in.ground_effective_conductivity_m_per_s.empty();
  const bool s = !in.ground_suction_m.empty();
  const bool c = !in.ground_capacity_m.empty();
  if (k != s || k != c) return false;
  if (!fits(in.ground_effective_conductivity_m_per_s) || !fits(in.ground_suction_m) ||
      !fits(in.ground_capacity_m))
    return false;
  for (u32 q = 0; q < k_max_carried; ++q) {
    if (!fits(in.carried_source[q]) || !fits(in.carried_exchange[q])) return false;
    if (q >= config_.carried && (!in.carried_source[q].empty() || !in.carried_exchange[q].empty()))
      return false;
  }
  if (!edges_fit_) return false;
  if (!edge_faces_fit(in)) return false;  // W195, src/levels.cpp
  for (u32 e = 0; e < k_edge_count; ++e) {
    // A value a run (W316): none, or one a run of the side's list, each read (and so checked) at a
    // run of its kind alone. A side given them does not read its one value, so that is not checked.
    const std::span<const EdgeRun> runs = config_.edge_runs[e];
    const std::span<const f64> run_q = in.edge_run_discharge_m3_per_s[e];
    const std::span<const f64> run_level = in.edge_run_level_m[e];
    if (!run_q.empty() && run_q.size() != runs.size()) return false;
    if (!run_level.empty() && run_level.size() != runs.size()) return false;
    for (usize r = 0; r < runs.size(); ++r) {
      if (!run_q.empty() && runs[r].kind == Edge::flux &&
          (!(run_q[r] >= 0.0) || !std::isfinite(run_q[r])))
        return false;
      if (!run_level.empty() && runs[r].kind == Edge::stage && !std::isfinite(run_level[r]))
        return false;
    }
    if (flux_cells_[e] != 0 && run_q.empty()) {
      const f64 q = in.edge_discharge_m3_per_s[e];
      if (!(q >= 0.0) || !std::isfinite(q)) return false;
    }
    const EdgeWhole& whole = in.edge_whole[e];
    if (flux_cells_[e] != 0 && whole.cells != 0.0 &&
        (!run_q.empty() || !(whole.cells >= static_cast<f64>(flux_cells_[e])) ||
         !std::isfinite(whole.cells) || !(whole.conveyance >= 0.0) ||
         !std::isfinite(whole.conveyance)))
      return false;
    if (edge_stage_[e] && run_level.empty() && !std::isfinite(in.edge_level_m[e])) return false;
  }
  return true;
}

template <class F>
void Solver::for_rows(jobs::JobSystem* jobs, u32 rows, F&& body) {
  if (jobs == nullptr) {
    body(0u, rows);
    return;
  }
  // jobs::parallel_for keeps its chunks in a small vector of 64 and allocates past that, so the
  // rows are dealt in at most 64 chunks: a step allocates nothing at any grid (the bytes do not
  // depend on the chunking).
  const u32 fewest = (rows + 63) / 64;
  const u32 grain = config_.rows_per_job > fewest ? config_.rows_per_job : fewest;
  jobs->parallel_for(jobs::Pool::Performance, rows, grain, std::forward<F>(body));
}

void Solver::velocity_rows(u32 begin, u32 end) noexcept {
  const u32 nx = config_.nx;
  const f64 g = config_.gravity;
  const f64 dry = config_.dry_depth_m;
  for (u32 y = begin; y < end; ++y) {
    f64 a = 0.0;
    f64 b = 0.0;
    for (u32 x = 0; x < nx; ++x) {
      const u32 i = y * nx + x;
      const f64 h = h_[i];
      const bool wet = h >= dry;
      const f64 u = wet ? hu_[i] / h : 0.0;
      const f64 v = wet ? hv_[i] / h : 0.0;
      u_[i] = u;
      v_[i] = v;
      const f64 c = std::sqrt(g * h);
      const f64 au = std::fabs(u) + c;
      const f64 av = std::fabs(v) + c;
      a = au > a ? au : a;
      b = av > b ? av : b;
    }
    row_a_[y] = a;
    row_b_[y] = b;
  }
}

void Solver::max_speeds(jobs::JobSystem* jobs, f64& a, f64& b) {
  for_rows(jobs, config_.ny, [this](u32 begin, u32 end) { velocity_rows(begin, end); });
  // A maximum is the same whatever order it is taken in.
  a = 0.0;
  b = 0.0;
  for (u32 y = 0; y < config_.ny; ++y) {
    a = row_a_[y] > a ? row_a_[y] : a;
    b = row_b_[y] > b ? row_b_[y] : b;
  }
}

f64 Solver::stable_step(jobs::JobSystem* jobs) {
  if (cells_ == 0) return std::numeric_limits<f64>::infinity();
  f64 a = 0.0;
  f64 b = 0.0;
  max_speeds(jobs, a, b);
  const f64 speed = a + b;
  if (!(speed > 0.0)) return std::numeric_limits<f64>::infinity();
  return config_.cfl * config_.cell_m / speed;
}

// step()'s own limit, expression for expression: a step asked for this length takes it whole.
f64 Solver::stable_step(const Inputs& in, jobs::JobSystem* jobs) {
  if (!inputs_fit(in)) return 0.0;
  f64 a = 0.0;
  f64 b = 0.0;
  max_speeds(jobs, a, b);
  ghost_edges(in, a, b);
  const f64 speed = a + b;
  return speed > 0.0 ? config_.cfl * config_.cell_m / speed : std::numeric_limits<f64>::infinity();
}

f64 flux_conveyance(f64 depth_m, f64 manning, f64 dry_depth_m) noexcept {
  if (!(depth_m >= dry_depth_m)) return 0.0;
  const f64 cb = cube_root(depth_m);
  const f64 n = manning > 0.0 ? manning : 1.0;
  return depth_m * cb * cb / n;
}

// ---- the baked edges (W251; docs/subsystems/water_state.md, "Edges") --------------------------
//
// Kept apart from the interior's faces so that a change to the interior's reconstruction and a
// change to an edge meet in small hunks. A flux, stage or critical edge has a ghost cell an edge
// cell, computed here once a step from the state the faces read (before them, so the step's limit
// covers the ghosts' speeds); a wall, an open edge and an outflow-only edge need none, because
// their ghost is the edge cell itself with its normal velocity kept or negated.

void Solver::ghost_edges(const Inputs& in, f64& a, f64& b) noexcept {
  const u32 nx = config_.nx;
  const u32 ny = config_.ny;
  const f64 g = config_.gravity;
  const f64 dry = config_.dry_depth_m;
  const f64 sqrt_g = std::sqrt(g);
  const f64* bed = in.bed_m.data();
  const f64* manning = in.manning.empty() ? nullptr : in.manning.data();
  for (u32 e = 0; e < k_edge_count; ++e) {
    if (!edge_ghosts_[e]) continue;
    const bool x_edge = e < 2;
    const u32 count = x_edge ? ny : nx;
    const u32 base = e == 0 ? 0 : e == 1 ? ny : e == 2 ? 2 * ny : 2 * ny + nx;
    const Edge* kinds = edge_kind_.data() + base;  // the edge's kinds cell by cell (W280)
    // The outward normal along the face's axis: west and south face -x and -y.
    const f64 out_sign = (e == 0 || e == 2) ? -1.0 : 1.0;
    const auto cell_of = [&](u32 k) -> u32 {
      if (e == 0) return k * nx;
      if (e == 1) return k * nx + nx - 1;
      if (e == 2) return k;
      return (ny - 1) * nx + k;
    };
    // A flux edge shares its discharge by each wet cell's conveyance h^(5/3) / n (Manning's law per
    // strip of the section), summed along the edge in its order; with no wet cell, evenly. On a
    // side split by cells, over its flux cells alone; with a value a run (W316), each flux run's
    // discharge over that run's flux cells, its sum taken in the same order over the run alone. On
    // an edge wider than the grid (W379) the sum is the caller's, over the whole edge.
    const std::span<const f64> run_q = in.edge_run_discharge_m3_per_s[e];
    const std::span<const f64> run_level = in.edge_run_level_m[e];
    const u32* run_of = edge_run_.data() + base;
    const u32 first_run = run_first_[e];
    f64 conveyance_sum = 0.0;
    if (flux_cells_[e] != 0) {
      for (u32 r = 0; r < static_cast<u32>(run_q.size()); ++r)
        run_conveyance_[first_run + r] = 0.0;
      for (u32 k = 0; k < count; ++k) {
        if (kinds[k] != Edge::flux) continue;
        const u32 i = cell_of(k);
        const f64 conveyance = flux_conveyance(h_[i], manning != nullptr ? manning[i] : 0.0, dry);
        ghost_h_[base + k] = conveyance;  // kept here until the shares are known
        if (run_q.empty())
          conveyance_sum += conveyance;
        else
          run_conveyance_[first_run + run_of[k]] += conveyance;
      }
    }
    for (u32 k = 0; k < count; ++k) {
      const Edge kind = kinds[k];
      if (kind != Edge::flux && kind != Edge::stage && kind != Edge::critical) continue;
      const u32 i = cell_of(k);
      const f64 h = h_[i];
      const f64 un = x_edge ? u_[i] : v_[i];
      const f64 ut = x_edge ? v_[i] : u_[i];
      const f64 out = out_sign * un;  // the cell's velocity out of the rectangle
      const f64 c = std::sqrt(g * h);
      f64 hg = 0.0;
      f64 out_g = 0.0;
      f64 tg = ut;
      if (kind == Edge::flux) {
        // The side's discharge over its flux cells, or (W316) the cell's run's over the run's.
        f64 discharge = in.edge_discharge_m3_per_s[e];
        f64 sum = conveyance_sum;
        f64 sharers = static_cast<f64>(flux_cells_[e]);
        if (!run_q.empty()) {
          const u32 r = run_of[k];
          discharge = run_q[r];
          sum = run_conveyance_[first_run + r];
          sharers = static_cast<f64>(run_flux_cells_[first_run + r]);
        } else if (in.edge_whole[e].cells != 0.0) {
          sum = in.edge_whole[e].conveyance;
          sharers = in.edge_whole[e].cells;
        }
        const f64 share = sum > 0.0 ? discharge * ghost_h_[base + k] / sum : discharge / sharers;
        const f64 q = share / config_.cell_m;  // into the rectangle, m^2/s
        const f64 s = flux_ghost_root(sqrt_g, out + 2.0 * c, q);
        hg = s * s;
        out_g = hg > 0.0 ? -q / hg : 0.0;
        tg = 0.0;  // the discharge's momentum is normal to the edge
      } else if (kind == Edge::stage) {
        const f64 level = run_level.empty() ? in.edge_level_m[e] : run_level[run_of[k]];
        const f64 depth = level - bed[i];
        hg = depth > 0.0 ? depth : 0.0;
        // The outgoing characteristic u_out + 2 sqrt(g h) kept from the cell; a dry cell has none,
        // and the body beyond it stands at rest.
        out_g = h >= dry && hg >= dry ? out + 2.0 * (c - std::sqrt(g * hg)) : 0.0;
      } else {
        // Critical depth for the cell's specific energy, leaving at its celerity.
        const f64 energy_head = h + out * out / (2.0 * g);
        hg = 2.0 * energy_head / 3.0;
        out_g = std::sqrt(g * hg);
      }
      ghost_h_[base + k] = hg;
      ghost_n_[base + k] = out_sign * out_g;
      ghost_t_[base + k] = tg;
      const f64 speed = std::fabs(out_g) + std::sqrt(g * hg);
      if (x_edge)
        a = speed > a ? speed : a;
      else
        b = speed > b ? speed : b;
    }
  }
}

// The face between an edge cell and its ghost, reconstructed as face() reconstructs any face (the
// ghost stands on the cell's bed); ghost_first when the ghost is the face's left or south side.
void Solver::ghost_face(const f64* bed, u32 cell, u32 ghost, bool ghost_first, f64 cn, f64 ct,
                        const Faces& out, u32 index) noexcept {
  const f64 g = config_.gravity;
  const f64 z = bed[cell];
  const f64 ec = h_[cell] + z - z;
  const f64 eg = ghost_h_[ghost] + z - z;
  const f64 hc = ec > 0.0 ? ec : 0.0;
  const f64 hg = eg > 0.0 ? eg : 0.0;
  const f64 gn = ghost_n_[ghost];
  const f64 gt = ghost_t_[ghost];
  const f64 hl = ghost_first ? hg : hc;
  const f64 hr = ghost_first ? hc : hg;
  const Flux f = ghost_first ? face_flux(g, z, hg, gn, gt, hc, cn, ct)
                             : face_flux(g, z, hc, cn, ct, hg, gn, gt);
  out.h[index] = f.h;
  out.nl[index] = f.n - pressure(g, hl);
  out.nr[index] = f.n - pressure(g, hr);
  out.t[index] = f.t;
  out.g[index] = f.g;
  if (out.w != nullptr) out.w[index] = 0.0;  // a ghost stands for no water, so it makes no front
  const u32 carried = config_.carried;
  if (carried != 0) {
    // Water that comes in carries the edge cell's concentration, as the open edge's copied ghost
    // does; water that leaves carries it out.
    const f64 h_up = h_[cell];
    const bool wet = h_up >= config_.dry_depth_m;
    for (u32 k = 0; k < carried; ++k) {
      const f64 conc = wet ? carried_[k * cells_ + cell] / h_up : 0.0;
      out.c[k * out.count + index] = f.h * conc;
    }
  }
}

// A west (edge 0) or east (edge 1) face in row y. A wall, an open edge and an outflow-only edge
// are face() against the cell itself, its normal velocity negated for a wall, kept for an open
// edge, and for an outflow-only edge kept where it points out or is still and negated where it
// points in, so the mass flux there is the cell's own outflow or zero to the bit.
void Solver::edge_face_x(const f64* bed, u32 edge, u32 y, const Faces& out, u32 index) noexcept {
  const u32 nx = config_.nx;
  const u32 ghost = (edge == 0 ? 0 : config_.ny) + y;
  const Edge kind = edge_kind_[ghost];  // the cell's own kind (W280)
  const u32 cell = y * nx + (edge == 0 ? 0 : nx - 1);
  const f64 u = u_[cell];
  const f64 v = v_[cell];
  if (kind == Edge::closed || kind == Edge::open || kind == Edge::outflow) {
    f64 sign = kind == Edge::open ? 1.0 : -1.0;
    if (kind == Edge::outflow) sign = (edge == 0 ? u <= 0.0 : u >= 0.0) ? 1.0 : -1.0;
    if (edge == 0)
      face(bed, cell, cell, sign * u, v, u, v, out, index);
    else
      face(bed, cell, cell, u, v, sign * u, v, out, index);
    return;
  }
  ghost_face(bed, cell, ghost, edge == 0, u, v, out, index);
}

// A south (edge 2) or north (edge 3) face in column x; as edge_face_x with v normal.
void Solver::edge_face_y(const f64* bed, u32 edge, u32 x, const Faces& out, u32 index) noexcept {
  const u32 nx = config_.nx;
  const u32 ny = config_.ny;
  const u32 ghost = 2 * ny + (edge == 2 ? 0 : nx) + x;
  const Edge kind = edge_kind_[ghost];  // the cell's own kind (W280)
  const u32 cell = edge == 2 ? x : (ny - 1) * nx + x;
  const f64 u = u_[cell];
  const f64 v = v_[cell];
  if (kind == Edge::closed || kind == Edge::open || kind == Edge::outflow) {
    f64 sign = kind == Edge::open ? 1.0 : -1.0;
    if (kind == Edge::outflow) sign = (edge == 2 ? v <= 0.0 : v >= 0.0) ? 1.0 : -1.0;
    if (edge == 2)
      face(bed, cell, cell, sign * v, u, v, u, out, index);
    else
      face(bed, cell, cell, v, u, sign * v, u, out, index);
    return;
  }
  ghost_face(bed, cell, ghost, edge == 2, v, u, out, index);
}

// One face between a left (or south) cell l and a right (or north) cell r; l == r for an edge's
// ghost. `ln`/`rn` are the cells' velocities normal to the face (negated for a closed edge's
// mirrored ghost), `lt`/`rt` along it. Writes the face's mass flux, its normal momentum's flux less
// each side's reconstructed pressure, its transverse momentum's flux, its energy's flux, and each
// carried quantity's flux (the mass flux times the concentration of the cell it comes from).
void Solver::face(const f64* bed, u32 l, u32 r, f64 ln, f64 lt, f64 rn, f64 rt, const Faces& out,
                  u32 index) noexcept {
  const f64 g = config_.gravity;
  const f64 zl = bed[l];
  const f64 zr = bed[r];
  const f64 zf = zl > zr ? zl : zr;
  const f64 el = h_[l] + zl - zf;
  const f64 er = h_[r] + zr - zf;
  const f64 hl = el > 0.0 ? el : 0.0;
  const f64 hr = er > 0.0 ? er : 0.0;
  const Flux f = face_flux(g, zf, hl, ln, lt, hr, rn, rt);
  out.h[index] = f.h;
  f64 nl = f.n - pressure(g, hl);
  f64 nr = f.n - pressure(g, hr);
  // The film's push on the higher cell, down the fall (W260): the left cell's momentum term is
  // subtracted in its update, the right cell's added, so the push enters each with its sign. Its
  // fall is capped at Config::push_cap_cells cells' width (W309), one cell by default.
  const f64 cap = config_.cell_m * config_.push_cap_cells;
  if (zl > zr)
    nl -= film_push(g, h_[l], h_[r], zl - zr, cap);
  else if (zr > zl)
    nr -= film_push(g, h_[r], h_[l], zr - zl, cap);
  out.nl[index] = nl;
  out.nr[index] = nr;
  out.t[index] = f.t;
  out.g[index] = f.g;
  if (out.w != nullptr) {
    const f64 into = front_speed(g, config_.dry_depth_m, config_.front_rise, hl, ln, hr, rn);
    out.w[index] = into > 0.0 && front_stands(g, hl, ln, hr, rn) ? -into : into;
  }
  const u32 carried = config_.carried;
  if (carried != 0) {
    const u32 up = f.h > 0.0 ? l : r;
    const f64 h_up = h_[up];
    const bool wet = h_up >= config_.dry_depth_m;
    for (u32 k = 0; k < carried; ++k) {
      const f64 conc = wet ? carried_[k * cells_ + up] / h_up : 0.0;
      out.c[k * out.count + index] = f.h * conc;
    }
  }
}

void Solver::x_face_rows(const Inputs& in, u32 begin, u32 end) noexcept {
  const u32 nx = config_.nx;
  const Faces out{fx_h_.data(), fx_nl_.data(), fx_nr_.data(), fx_t_.data(),
                  fx_g_.data(), fx_c_.data(),  fx_w_.data(),  (nx + 1) * config_.ny};
  const f64* bed = in.bed_m.data();
  for (u32 y = begin; y < end; ++y) {
    const u32 row = y * nx;
    const u32 frow = y * (nx + 1);
    edge_face_x(bed, 0, y, out, frow);  // the west edge: cell 0 against its ghost
    for (u32 f = 1; f < nx; ++f) {
      const u32 l = row + f - 1;
      const u32 r = row + f;
      face(bed, l, r, u_[l], v_[l], u_[r], v_[r], out, frow + f);
    }
    edge_face_x(bed, 1, y, out, frow + nx);  // the east edge: the last cell against its ghost
  }
}

// Face row r lies south of cell row r; rows 0 and ny are the south and north edges.
void Solver::y_face_rows(const Inputs& in, u32 begin, u32 end) noexcept {
  const u32 nx = config_.nx;
  const u32 ny = config_.ny;
  const Faces out{fy_h_.data(), fy_nl_.data(), fy_nr_.data(), fy_t_.data(),
                  fy_g_.data(), fy_c_.data(),  fy_w_.data(),  nx * (ny + 1)};
  const f64* bed = in.bed_m.data();
  for (u32 r = begin; r < end; ++r) {
    const u32 frow = r * nx;
    if (r == 0) {
      for (u32 x = 0; x < nx; ++x)
        edge_face_y(bed, 2, x, out, frow + x);
    } else if (r == ny) {
      for (u32 x = 0; x < nx; ++x)
        edge_face_y(bed, 3, x, out, frow + x);
    } else {
      for (u32 x = 0; x < nx; ++x) {
        const u32 s = (r - 1) * nx + x;
        const u32 n = r * nx + x;
        face(bed, s, n, v_[s], u_[s], v_[n], u_[n], out, frow + x);
      }
    }
  }
}

void Solver::update_rows(const Inputs& in, f64 dt, u32 begin, u32 end) noexcept {
  const u32 nx = config_.nx;
  const u32 ny = config_.ny;
  const u32 x_faces = (nx + 1) * ny;
  const u32 y_faces = nx * (ny + 1);
  const f64 g = config_.gravity;
  const f64 dry = config_.dry_depth_m;
  const f64 rho = config_.water_density;
  const bool full_implicit = config_.friction_full_implicit;  // W264, hoisted out of the cells
  const f64 area = cell_area_m2();
  const f64 lam = dt / config_.cell_m;
  const f64 edge_volume = dt * config_.cell_m;  // a face's flux times this is m^3
  const u32 carried = config_.carried;
  const f64* bed = in.bed_m.data();
  const f64* manning = in.manning.empty() ? nullptr : in.manning.data();
  const f64* source = in.source_m_per_s.empty() ? nullptr : in.source_m_per_s.data();
  const f64* landing = in.landing_m_per_s.empty() ? nullptr : in.landing_m_per_s.data();
  const f64* push_x =
      in.momentum_source_x_m2_per_s2.empty() ? nullptr : in.momentum_source_x_m2_per_s2.data();
  const f64* push_y =
      in.momentum_source_y_m2_per_s2.empty() ? nullptr : in.momentum_source_y_m2_per_s2.data();
  const f64* ground_k = in.ground_effective_conductivity_m_per_s.empty()
                            ? nullptr
                            : in.ground_effective_conductivity_m_per_s.data();
  const f64* ground_s = in.ground_suction_m.data();
  const f64* ground_cap = in.ground_capacity_m.data();
  const bool fronts = !fx_w_.empty();  // some quantity is fed at fronts only (W193)
  // Each quantity's decay over this step, the same factor in every cell.
  std::array<f64, k_max_carried> keep{};
  for (u32 k = 0; k < carried; ++k) {
    const f64 tau = config_.carried_config[k].decay_s;
    keep[k] = tau > 0.0 ? det::exp(-dt / tau) : 1.0;
  }
  for (u32 y = begin; y < end; ++y) {
    RowSums sums{};
    const u32 frow = y * (nx + 1);
    // Every edge cell that is not a wall counts what crosses it, into its edge's sum and the total.
    if (edge_kind_[y] != Edge::closed) {
      const f64 o = fx_h_[frow] * edge_volume;
      sums.open -= o;
      sums.edge[0] -= o;
      for (u32 k = 0; k < carried; ++k)
        sums.carried[k].open_edge_out -= fx_c_[k * x_faces + frow] * edge_volume;
    }
    if (edge_kind_[ny + y] != Edge::closed) {
      const f64 o = fx_h_[frow + nx] * edge_volume;
      sums.open += o;
      sums.edge[1] += o;
      for (u32 k = 0; k < carried; ++k)
        sums.carried[k].open_edge_out += fx_c_[k * x_faces + frow + nx] * edge_volume;
    }
    if (y == 0 && edge_open_[2]) {
      for (u32 x = 0; x < nx; ++x) {
        if (edge_kind_[2 * ny + x] == Edge::closed) continue;
        const f64 o = fy_h_[x] * edge_volume;
        sums.open -= o;
        sums.edge[2] -= o;
        for (u32 k = 0; k < carried; ++k)
          sums.carried[k].open_edge_out -= fy_c_[k * y_faces + x] * edge_volume;
      }
    }
    if (y + 1 == ny && edge_open_[3]) {
      for (u32 x = 0; x < nx; ++x) {
        if (edge_kind_[2 * ny + nx + x] == Edge::closed) continue;
        const f64 o = fy_h_[ny * nx + x] * edge_volume;
        sums.open += o;
        sums.edge[3] += o;
        for (u32 k = 0; k < carried; ++k)
          sums.carried[k].open_edge_out += fy_c_[k * y_faces + ny * nx + x] * edge_volume;
      }
    }
    for (u32 x = 0; x < nx; ++x) {
      const u32 i = y * nx + x;
      const u32 w = frow + x;
      const u32 e = w + 1;
      const u32 s = y * nx + x;
      const u32 n = s + nx;
      const f64 z = bed[i];
      const f64 h0 = h_[i];
      const f64 energy0 = energy(g, h0, u_[i], v_[i], z);
      f64 h = h0 - lam * ((fx_h_[e] - fx_h_[w]) + (fy_h_[n] - fy_h_[s]));
      f64 hu = hu_[i] - lam * ((fx_nl_[e] - fx_nr_[w]) + (fy_t_[n] - fy_t_[s]));
      f64 hv = hv_[i] - lam * ((fx_t_[e] - fx_t_[w]) + (fy_nl_[n] - fy_nr_[s]));
      for (u32 k = 0; k < carried; ++k) {
        const u32 xo = k * x_faces;
        const u32 yo = k * y_faces;
        f64& q = carried_[k * cells_ + i];
        q = q - lam * ((fx_c_[xo + e] - fx_c_[xo + w]) + (fy_c_[yo + n] - fy_c_[yo + s]));
      }
      // The dissipation: what the cell's energy lost over the transport that the energy's flux
      // through its faces does not account for (docs/subsystems/water_state.md, "The dissipation").
      f64 scheme_loss = 0.0;
      {
        const bool wet = h >= dry;
        const f64 u1 = wet ? hu / h : 0.0;
        const f64 v1 = wet ? hv / h : 0.0;
        const f64 energy1 = energy(g, h > 0.0 ? h : 0.0, u1, v1, z);
        const f64 through = (fx_g_[e] - fx_g_[w]) + (fy_g_[n] - fy_g_[s]);
        scheme_loss = -rho * ((energy1 - energy0) / dt + through / config_.cell_m);
      }
      sums.scheme_loss += scheme_loss * area * dt;
      // The transport's own rise, before the clamp and before any source adds water (W193).
      const bool breaks = fronts && surface_breaks(g, h0, h, dt);
      // Under the step's limit the depth cannot go negative in exact arithmetic
      // (docs/subsystems/water_state.md, "The step's length"); what rounding leaves below zero is
      // clamped and counted.
      if (h < 0.0) {
        sums.roundoff -= h * area;
        h = 0.0;
      }
      if (source != nullptr) {
        const f64 added = source[i] * dt;
        if (added >= 0.0) {
          h += added;
          sums.source += added * area;
        } else {
          const f64 taken = -added < h ? -added : h;
          h -= taken;
          sums.source -= taken * area;
        }
      }
      // A fall's landing water (W255) after the pool's own source, in the card's order, then the
      // horizontal momentum it brings, before the friction; a cell left dry loses that with the
      // rest of its momenta below.
      if (landing != nullptr) {
        const f64 fallen = landing[i] * dt;
        h += fallen;
        sums.source += fallen * area;
      }
      if (push_x != nullptr) hu += push_x[i] * dt;
      if (push_y != nullptr) hv += push_y[i] * dt;
      if (ground_k != nullptr && h > 0.0) {
        // Green and Ampt's rate f = K (1 + psi dtheta / F) integrated implicitly over the step:
        // F' = F + dt K (1 + s / F') has the positive root below, finite from F = 0 on; the take is
        // capped by the water there and the room the store has left.
        const f64 stored = ground_[i];
        const f64 room = ground_cap[i] - stored;
        if (room > 0.0) {
          const f64 kdt = ground_k[i] * dt;
          const f64 b = stored + kdt;
          const f64 next = 0.5 * (b + std::sqrt(b * b + 4.0 * kdt * ground_s[i]));
          f64 take = next - stored;
          take = take < h ? take : h;
          take = take < room ? take : room;
          if (take > 0.0) {
            h -= take;
            ground_[i] = stored + take;
            sums.ground += take * area;
          }
        }
      }
      f64 speed = 0.0;
      f64 tau_x = 0.0;
      f64 tau_y = 0.0;
      f64 friction = 0.0;
      if (h >= dry) {
        if (manning != nullptr) {
          // Manning's friction, the momenta's source -g n^2 |u| u / h^(1/3), taken implicitly in
          // |u|'s coefficient: (hu)' = (hu)* / (1 + dt g n^2 |u*| / h^(4/3)). Fully implicit
          // (W264), |u| at the step's end: |hu'| (1 + s |hu'| / |hu*|) = |hu*| with s the same
          // dt g n^2 |u*| / h^(4/3), whose positive root divides by (1 + sqrt(1 + 4s)) / 2, so a
          // settled sheet's drive and friction balance exactly at any dt.
          const f64 nn = manning[i];
          const f64 u = hu / h;
          const f64 v = hv / h;
          const f64 sp = std::sqrt(u * u + v * v);
          const f64 cb = cube_root(h);
          const f64 k = g * nn * nn * sp / (h * cb);
          const f64 stiff = dt * k;
          const f64 denom =
              full_implicit ? 0.5 * (1.0 + std::sqrt(1.0 + 4.0 * stiff)) : 1.0 + stiff;
          hu = hu / denom;
          hv = hv / denom;
          const f64 u1 = hu / h;
          const f64 v1 = hv / h;
          speed = std::sqrt(u1 * u1 + v1 * v1);
          const f64 coeff = rho * g * nn * nn * speed / cb;
          tau_x = coeff * u1;
          tau_y = coeff * v1;
          friction = coeff * speed * speed;
        } else {
          const f64 u1 = hu / h;
          const f64 v1 = hv / h;
          speed = std::sqrt(u1 * u1 + v1 * v1);
        }
      } else {
        hu = 0.0;
        hv = 0.0;
      }
      sums.friction += friction * area * dt;
      const f64 lost = scheme_loss > 0.0 ? scheme_loss : 0.0;
      const f64 dissipation = lost + friction;
      // The fastest water entering a front through this cell's faces, and entering one that stands;
      // 0 beside none.
      f64 front = 0.0;
      f64 stands = 0.0;
      if (fronts) {
        const std::array<f64, 4> into{fx_w_[w], fx_w_[e], fy_w_[s], fy_w_[n]};
        for (const f64 at : into) {
          const f64 speed_in = at < 0.0 ? -at : at;
          front = speed_in > front ? speed_in : front;
          stands = -at > stands ? -at : stands;
        }
      }
      for (u32 k = 0; k < carried; ++k) {
        const CarriedConfig& cc = config_.carried_config[k];
        CarriedLedger& account = sums.carried[k];
        f64& q = carried_[k * cells_ + i];
        // At fronts only: the scheme's own loss there, where the surface rises as a breaking wave's
        // or (standing_fronts) the front stands, gated by the water entering the front.
        const f64 enters = breaks ? front : (cc.standing_fronts ? stands : 0.0);
        const bool feeds = cc.fronts_only ? enters > 0.0 && enters >= cc.min_speed_m_per_s
                                          : speed >= cc.min_speed_m_per_s;
        if (cc.per_joule > 0.0 && feeds) {
          const f64 made = cc.per_joule * (cc.fronts_only ? lost : dissipation) * dt;
          q += made;
          account.from_dissipation += made * area;
        }
        if (!in.carried_source[k].empty()) {
          const f64 added = in.carried_source[k][i] * dt;
          q += added;
          account.source += added * area;
        }
        if (!in.carried_exchange[k].empty()) {
          f64 moved = in.carried_exchange[k][i] * dt;
          if (moved < 0.0 && -moved > q) moved = -q;  // only what the water holds settles
          q += moved;
          account.exchange += moved * area;
        }
        if (keep[k] != 1.0) {
          const f64 kept = q * keep[k];
          account.decayed += (q - kept) * area;
          q = kept;
        }
      }
      h_[i] = h;
      hu_[i] = hu;
      hv_[i] = hv;
      speed_[i] = speed;
      tau_x_[i] = tau_x;
      tau_y_[i] = tau_y;
      dissipation_[i] = dissipation;
    }
    rows_[y] = sums;
  }
}

void Solver::reset_ledger() noexcept {
  ledger_ = {};
  for (f64& out : run_out_)
    out = 0.0;
}

// What each run of a listed side let out over the step (W255), from the face fluxes the update has
// just read and in its terms. An x side's cells enter one at a time and a y side's as the step's
// sum, which is how the ledger takes a side's own (a row's sums, the rows in order), so a side
// listed as one run holds the ledger's bytes.
void Solver::add_run_sums(f64 dt) noexcept {
  const u32 nx = config_.nx;
  const u32 ny = config_.ny;
  const f64 edge_volume = dt * config_.cell_m;
  for (u32 e = 0; e < k_edge_count; ++e) {
    const std::span<const EdgeRun> runs = config_.edge_runs[e];
    const bool x_side = e < 2;
    const bool low_side = e == 0 || e == 2;
    u32 k = 0;
    for (usize r = 0; r < runs.size(); ++r) {
      const u32 end = k + runs[r].cells;
      if (runs[r].kind == Edge::closed) {
        k = end;
        continue;
      }
      f64& out = run_out_[run_first_[e] + static_cast<u32>(r)];
      f64 along = 0.0;
      for (; k < end; ++k) {
        const f64 flux = e == 0   ? fx_h_[k * (nx + 1)]
                         : e == 1 ? fx_h_[k * (nx + 1) + nx]
                         : e == 2 ? fy_h_[k]
                                  : fy_h_[ny * nx + k];
        const f64 crossed = flux * edge_volume;
        const f64 outward = low_side ? -crossed : crossed;
        if (x_side)
          out += outward;
        else
          along += outward;
      }
      if (!x_side) out += along;
    }
  }
}

f64 Solver::step(const Inputs& in, f64 max_dt, jobs::JobSystem* jobs) {
  if (!inputs_fit(in) || !(max_dt > 0.0)) return 0.0;
  // The cells' fastest speeds (which also fills the velocities the faces read), then the baked
  // edges' ghosts, whose speeds join them.
  f64 a = 0.0;
  f64 b = 0.0;
  max_speeds(jobs, a, b);
  ghost_edges(in, a, b);
  const f64 speed = a + b;
  const f64 stable =
      speed > 0.0 ? config_.cfl * config_.cell_m / speed : std::numeric_limits<f64>::infinity();
  const f64 dt = stable < max_dt ? stable : max_dt;
  for_rows(jobs, config_.ny, [this, &in](u32 begin, u32 end) { x_face_rows(in, begin, end); });
  for_rows(jobs, config_.ny + 1, [this, &in](u32 begin, u32 end) { y_face_rows(in, begin, end); });
  take_edge_faces(in, dt);  // the faces a finer grid gives (W195, src/levels.cpp); none: nothing
  for_rows(jobs, config_.ny,
           [this, &in, dt](u32 begin, u32 end) { update_rows(in, dt, begin, end); });
  // The rows' sums, added in row order: the same bytes at any thread count.
  for (u32 y = 0; y < config_.ny; ++y) {
    const RowSums& r = rows_[y];
    ledger_.source_m3 += r.source;
    ledger_.open_edge_out_m3 += r.open;
    for (u32 e = 0; e < k_edge_count; ++e)
      ledger_.edge_out_m3[e] += r.edge[e];
    ledger_.roundoff_m3 += r.roundoff;
    ledger_.ground_m3 += r.ground;
    ledger_.scheme_loss_j += r.scheme_loss;
    ledger_.friction_work_j += r.friction;
    for (u32 k = 0; k < config_.carried; ++k) {
      CarriedLedger& to = ledger_.carried[k];
      const CarriedLedger& from = r.carried[k];
      to.source += from.source;
      to.from_dissipation += from.from_dissipation;
      to.exchange += from.exchange;
      to.decayed += from.decayed;
      to.open_edge_out += from.open_edge_out;
    }
  }
  add_run_sums(dt);
  ledger_.time_s += dt;
  ledger_.steps += 1;
  return dt;
}

u64 Solver::advance(const Inputs& in, f64 duration_s, jobs::JobSystem* jobs) {
  if (!inputs_fit(in)) return 0;
  u64 steps = 0;
  f64 remaining = duration_s;
  while (remaining > 0.0) {
    const f64 dt = step(in, remaining, jobs);
    if (!(dt > 0.0)) break;
    ++steps;
    if (dt == remaining) break;
    remaining -= dt;
  }
  return steps;
}

f64 Solver::surface_volume_m3() const noexcept {
  f64 sum = 0.0;
  for (u32 i = 0; i < cells_; ++i)
    sum += h_[i];
  return sum * cell_area_m2();
}

f64 Solver::ground_volume_m3() const noexcept {
  f64 sum = 0.0;
  for (u32 i = 0; i < cells_; ++i)
    sum += ground_[i];
  return sum * cell_area_m2();
}

f64 Solver::carried_total(u32 k) const noexcept {
  f64 sum = 0.0;
  for (u32 i = 0; i < cells_; ++i)
    sum += carried_[k * cells_ + i];
  return sum * cell_area_m2();
}

u64 Solver::state_hash() const noexcept {
  u64 hash = k_fnv_offset;
  hash = fnv_bytes(hash, h_.data(), cells_);
  hash = fnv_bytes(hash, hu_.data(), cells_);
  hash = fnv_bytes(hash, hv_.data(), cells_);
  hash = fnv_bytes(hash, ground_.data(), cells_);
  hash = fnv_bytes(hash, carried_.data(), usize{config_.carried} * cells_);
  return hash;
}

}  // namespace engine::water_state

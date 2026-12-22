#include "domain/scene_gen/open_reach.h"

#include "domain/scene_gen/scene_gen.h"
#include "domain/scene_gen/water_outline.h"

#include <core/jobs/job_system.h>
#include <foundation/tunables/tunables.h>

#include <algorithm>
#include <cmath>

namespace engine::scene_gen {
namespace {

tunables::Bool open_reach_switch{
    "water.open_reach", false,
    "Keep an open water body out of ground below its level that its water cannot get to (W325); "
    "read at a scene's load. Off: the plane stands over every hollow below the level."};

constexpr u32 k_band_rows = 64;  // rows a job reads, and columns it reads them by (a tiled ground's
constexpr u32 k_band_cols = 64;  // reader keeps few tiles open)

// Consecutive nodes of one row whose ground is below the level, first and last.
struct Run {
  u32 a = 0;
  u32 b = 0;
};

// A stretch of x that is inside an outline along one row; the high end open for a polygon's
// (water_outline.h's even-odd rule), and as good as open for a circle's.
struct Stretch {
  f64 lo = 0.0;
  f64 hi = 0.0;
};

// The stretches of the row at `z` inside a simple polygon: its edges' crossings, sorted, in pairs.
// `water_polygon_contains`'s own formula, asked once a row instead of once a node.
void polygon_stretches(std::span<const WorldPos> points, f64 z, Vector<f64>& crossings,
                       Vector<Stretch>& out) {
  crossings.clear();
  for (usize i = 0, j = points.size() - 1; i < points.size(); j = i++) {
    const f64 xi = points[i].x, zi = points[i].z, xj = points[j].x, zj = points[j].z;
    if ((zi > z) != (zj > z)) crossings.push_back(xj + (z - zj) * (xi - xj) / (zi - zj));
  }
  std::sort(crossings.begin(), crossings.end());
  for (u32 k = 0; k + 1 < crossings.size(); k += 2)
    out.push_back(Stretch{crossings[k], crossings[k + 1]});
}

// The body's own outline along the row at `z`.
void outline_stretches(const scene::WaterShape& shape, f64 z, Vector<f64>& crossings,
                       Vector<Stretch>& out) {
  if (shape.circle.has_value()) {
    const f64 r = static_cast<f64>(shape.circle->radius_m);
    const f64 dz = z - shape.circle->center.z;
    const f64 rest = r * r - dz * dz;
    if (!(rest >= 0.0)) return;
    const f64 half = std::sqrt(rest);
    out.push_back(Stretch{shape.circle->center.x - half, shape.circle->center.x + half});
    return;
  }
  if (shape.grid.has_value()) {
    const scene::WaterGrid& g = *shape.grid;
    const f64 cell = static_cast<f64>(g.cell_m);
    if (z >= g.corner.z && z < g.corner.z + cell * static_cast<f64>(g.nz))
      out.push_back(Stretch{g.corner.x, g.corner.x + cell * static_cast<f64>(g.nx)});
    return;
  }
  if (shape.polygon.size() >= 3)
    polygon_stretches({shape.polygon.data(), shape.polygon.size()}, z, crossings, out);
}

}  // namespace

bool open_reach_enabled() noexcept { return open_reach_switch.get(); }

OpenReachDomain open_reach_domain(f64 extent_m) noexcept {
  const i64 e = nearest_mm(extent_m);
  return OpenReachDomain{-e, -e, e, e};
}

bool OpenReach::dry_mm(i64 x_mm, i64 z_mm) const noexcept {
  if (table_.empty()) return false;
  const i64 dx = x_mm - corner_x_mm_ + spacing_mm_ / 2;
  const i64 dz = z_mm - corner_z_mm_ + spacing_mm_ / 2;
  if (dx < 0 || dz < 0) return false;
  const i64 nx = dx / spacing_mm_;
  const i64 nz = dz / spacing_mm_;
  if (nx >= i64{blocks_x_} * k_open_reach_block || nz >= i64{blocks_z_} * k_open_reach_block)
    return false;
  const u32 x = static_cast<u32>(nx);
  const u32 z = static_cast<u32>(nz);
  const u32 block = table_[z / k_open_reach_block * blocks_x_ + x / k_open_reach_block];
  if (block == k_open_reach_no_block) return false;
  const u32 at = z % k_open_reach_block * k_open_reach_block + x % k_open_reach_block;
  return ((bits_[block * k_open_reach_block_words + at / 32u] >> (at % 32u)) & 1u) != 0u;
}

bool OpenReach::dry(f64 x, f64 z) const noexcept {
  return !table_.empty() && dry_mm(nearest_mm(x), nearest_mm(z));
}

// One flood: the runs, their groups, and the mask written from them. A class for the friendship.
class OpenReachBuilder {
 public:
  OpenReachBuilder(const scene::WaterBody& body, const Ground& ground,
                   const OpenReachDomain& domain, i64 spacing_mm, u32 cols, u32 rows)
      : body_(body),
        ground_(ground),
        domain_(domain),
        spacing_mm_(spacing_mm),
        cols_(cols),
        rows_(rows) {
    // One the water's reader would refuse is no basin here: it says why when it reads the body.
    for (const scene::WaterBasin& basin : body.basins)
      if (water_polygon_check(basin.outline, "basin's outline", nullptr)) basins_.push_back(&basin);
  }

  void flood(jobs::JobSystem* pool, OpenReach& out, OpenReachReport& report) {
    read_rows(pool);
    join_rows();
    find_dry();
    write(out, report);
    name_basins(report);
    report.runs = runs_.size();
  }

 private:
  // A run's flags.
  static constexpr u8 k_seed = 1;      // holds a node of the outline, the border or a wet basin
  static constexpr u8 k_declared = 2;  // a declared dry basin's nodes, whatever their ground
  static constexpr u8 k_dry = 4;

  struct Band {
    Vector<Run> runs;
    Vector<u8> flags;
    u32 counts[k_band_rows] = {};
  };

  i64 x_mm(u32 col) const noexcept { return domain_.x0_mm + i64{col} * spacing_mm_; }
  i64 z_mm(u32 row) const noexcept { return domain_.z0_mm + i64{row} * spacing_mm_; }
  f64 x_m(u32 col) const noexcept { return static_cast<f64>(x_mm(col)) * 0.001; }

  // The nodes of a row a stretch holds, as a run; false for none.
  bool nodes_in(const Stretch& s, Run& out) const noexcept {
    const f64 x0 = static_cast<f64>(domain_.x0_mm) * 0.001;
    const f64 step = static_cast<f64>(spacing_mm_) * 0.001;
    const f64 last = static_cast<f64>(cols_ - 1);
    u32 a = static_cast<u32>(std::clamp(std::ceil((s.lo - x0) / step), 0.0, last));
    u32 b = static_cast<u32>(std::clamp(std::floor((s.hi - x0) / step), 0.0, last));
    // The division's last bit is settled by the node's own place.
    while (a > 0 && x_m(a - 1) >= s.lo) --a;
    while (a < cols_ - 1 && x_m(a) < s.lo) ++a;
    while (b < cols_ - 1 && x_m(b + 1) < s.hi) ++b;
    while (b > 0 && x_m(b) >= s.hi) --b;
    if (a > b || x_m(a) < s.lo || x_m(b) >= s.hi) return false;
    out = Run{a, b};
    return true;
  }

  // One band of rows: the heights against the level, and the runs with their own flags.
  void read_band(u32 band, Band& out) const {
    const u32 row0 = band * k_band_rows;
    const u32 rows = std::min(k_band_rows, rows_ - row0);
    // 0 at or above the level, 1 below it, 2 in a basin declared dry.
    Vector<u8> node(cols_ * rows, u8{0});
    for (u32 col0 = 0; col0 < cols_; col0 += k_band_cols) {
      const u32 col1 = std::min(cols_, col0 + k_band_cols);
      for (u32 r = 0; r < rows; ++r)
        for (u32 c = col0; c < col1; ++c)
          if (ground_.surface_mm(x_mm(c), z_mm(row0 + r)) < body_.level_m)
            node[r * cols_ + c] = 1;
    }
    Vector<f64> crossings;
    Vector<Stretch> stretches;
    Vector<Run> seeds;
    for (u32 r = 0; r < rows; ++r) {
      const u32 row = row0 + r;
      const f64 z = static_cast<f64>(z_mm(row)) * 0.001;
      u8* const line = node.data() + usize{r} * cols_;
      Run held;
      stretches.clear();
      for (const scene::WaterBasin* basin : basins_)
        if (!basin->wet)
          polygon_stretches({basin->outline.data(), basin->outline.size()}, z, crossings,
                            stretches);
      for (const Stretch& s : stretches)
        if (nodes_in(s, held)) std::fill(line + held.a, line + held.b + 1, u8{2});
      stretches.clear();
      seeds.clear();
      outline_stretches(body_.shape, z, crossings, stretches);
      for (const scene::WaterBasin* basin : basins_)
        if (basin->wet)
          polygon_stretches({basin->outline.data(), basin->outline.size()}, z, crossings,
                            stretches);
      for (const Stretch& s : stretches)
        if (nodes_in(s, held)) seeds.push_back(held);

      const bool border = row == 0 || row + 1 == rows_;
      u32 found = 0;
      for (u32 c = 0; c < cols_;) {
        const u8 kind = line[c];
        if (kind == 0) {
          ++c;
          continue;
        }
        Run run{c, c};
        while (run.b + 1 < cols_ && line[run.b + 1] == kind) ++run.b;
        c = run.b + 1;
        u8 flags = 0;
        if (kind == 2) {
          flags = k_declared;
        } else if (border || run.a == 0 || run.b + 1 == cols_) {
          flags = k_seed;
        } else {
          for (const Run& s : seeds)
            if (s.a <= run.b && run.a <= s.b) flags = k_seed;
        }
        out.runs.push_back(run);
        out.flags.push_back(flags);
        ++found;
      }
      out.counts[r] = found;
    }
  }

  void read_rows(jobs::JobSystem* jobs) {
    const u32 count = (rows_ + k_band_rows - 1) / k_band_rows;
    Vector<Band> bands;
    bands.resize(count);
    if (jobs != nullptr)
      jobs->parallel_for(jobs::Pool::Performance, count, 1, [&](u32 begin, u32 end) {
        for (u32 b = begin; b < end; ++b) read_band(b, bands[b]);
      });
    else
      for (u32 b = 0; b < count; ++b) read_band(b, bands[b]);
    // Together in the rows' order, never in the bands' completion's.
    row_first_.reserve(rows_ + 1);
    row_first_.push_back(0);
    for (u32 row = 0; row < rows_; ++row)
      row_first_.push_back(row_first_.back() + bands[row / k_band_rows].counts[row % k_band_rows]);
    runs_.reserve(row_first_.back());
    flags_.reserve(row_first_.back());
    for (const Band& band : bands) {
      runs_.append(band.runs.begin(), band.runs.end());
      flags_.append(band.flags.begin(), band.flags.end());
    }
  }

  u32 root(u32 run) noexcept {
    while (parent_[run] != run) {
      parent_[run] = parent_[parent_[run]];
      run = parent_[run];
    }
    return run;
  }

  // Runs of neighbouring rows that share a column are joined, to the smaller index; a declared run
  // is joined to nothing.
  void join_rows() {
    const u32 count = static_cast<u32>(runs_.size());
    parent_.resize(count);
    for (u32 i = 0; i < count; ++i) parent_[i] = i;
    for (u32 row = 1; row < rows_; ++row) {
      u32 p = row_first_[row - 1];
      u32 q = row_first_[row];
      const u32 p_end = q;
      const u32 q_end = row_first_[row + 1];
      while (p < p_end && q < q_end) {
        const bool meet = runs_[p].a <= runs_[q].b && runs_[q].a <= runs_[p].b;
        if (meet && ((flags_[p] | flags_[q]) & k_declared) == 0) {
          const u32 rp = root(p);
          const u32 rq = root(q);
          if (rp != rq) parent_[std::max(rp, rq)] = std::min(rp, rq);
        }
        if (runs_[p].b < runs_[q].b)
          ++p;
        else
          ++q;
      }
    }
  }

  void find_dry() {
    const u32 count = static_cast<u32>(runs_.size());
    for (u32 i = 0; i < count; ++i)
      if ((flags_[i] & k_seed) != 0) {
        const u32 r = root(i);
        flags_[r] = static_cast<u8>(flags_[r] | k_seed);
      }
    for (u32 i = 0; i < count; ++i)
      if ((flags_[i] & k_declared) != 0 || (flags_[root(i)] & k_seed) == 0)
        flags_[i] = static_cast<u8>(flags_[i] | k_dry);
  }

  // The first run of `row` that ends at or after `col`; the row's end where there is none.
  u32 run_from(u32 row, u32 col) const noexcept {
    u32 lo = row_first_[row];
    u32 hi = row_first_[row + 1];
    while (lo < hi) {
      const u32 mid = lo + (hi - lo) / 2;
      if (runs_[mid].b < col)
        lo = mid + 1;
      else
        hi = mid;
    }
    return lo;
  }

  // Whether a node is one the body's water reaches.
  bool reached(u32 row, u32 col) const noexcept {
    const u32 r = run_from(row, col);
    return r < row_first_[row + 1] && runs_[r].a <= col && (flags_[r] & k_dry) == 0;
  }

  bool reached_beside(u32 row, u32 col) const noexcept {
    for (u32 z = row > 0 ? row - 1 : 0; z <= std::min(row + 1, rows_ - 1); ++z)
      for (u32 x = col > 0 ? col - 1 : 0; x <= std::min(col + 1, cols_ - 1); ++x)
        if (reached(z, x)) return true;
    return false;
  }

  // Sets a node's bit; whether it was clear.
  static bool mark(OpenReach& out, u32 row, u32 col, u32 row0, u32 col0) {
    const u32 x = col - col0;
    const u32 z = row - row0;
    u32& entry = out.table_[z / k_open_reach_block * out.blocks_x_ + x / k_open_reach_block];
    if (entry == k_open_reach_no_block) {
      entry = static_cast<u32>(out.bits_.size() / k_open_reach_block_words);
      out.bits_.resize(out.bits_.size() + k_open_reach_block_words, 0u);
    }
    const u32 at = z % k_open_reach_block * k_open_reach_block + x % k_open_reach_block;
    u32& word = out.bits_[entry * k_open_reach_block_words + at / 32u];
    const u32 bit = 1u << (at % 32u);
    const bool clear = (word & bit) == 0u;
    word |= bit;
    return clear;
  }

  void write(OpenReach& out, OpenReachReport& report) const {
    u32 row_lo = rows_, row_hi = 0, col_lo = cols_, col_hi = 0;
    for (u32 row = 0; row < rows_; ++row)
      for (u32 i = row_first_[row]; i < row_first_[row + 1]; ++i) {
        if ((flags_[i] & k_dry) == 0) continue;
        row_lo = std::min(row_lo, row);
        row_hi = row;
        col_lo = std::min(col_lo, runs_[i].a);
        col_hi = std::max(col_hi, runs_[i].b);
      }
    if (row_lo == rows_) return;  // nothing is dry: no mask
    // The rim's node either side, inside the domain; then whole blocks of the domain's.
    row_lo = (row_lo > 0 ? row_lo - 1 : 0) / k_open_reach_block;
    col_lo = (col_lo > 0 ? col_lo - 1 : 0) / k_open_reach_block;
    row_hi = std::min(row_hi + 1, rows_ - 1) / k_open_reach_block;
    col_hi = std::min(col_hi + 1, cols_ - 1) / k_open_reach_block;
    const u32 row0 = row_lo * k_open_reach_block;
    const u32 col0 = col_lo * k_open_reach_block;
    out.spacing_mm_ = spacing_mm_;
    out.corner_x_mm_ = x_mm(col0);
    out.corner_z_mm_ = z_mm(row0);
    out.blocks_x_ = col_hi - col_lo + 1;
    out.blocks_z_ = row_hi - row_lo + 1;
    out.table_.resize(out.blocks_x_ * out.blocks_z_, k_open_reach_no_block);
    for (u32 row = 0; row < rows_; ++row)
      for (u32 i = row_first_[row]; i < row_first_[row + 1]; ++i) {
        if ((flags_[i] & k_dry) == 0) continue;
        for (u32 c = runs_[i].a; c <= runs_[i].b; ++c)
          if (mark(out, row, c, row0, col0)) ++report.dry_nodes;
        write_rim(out, report, row, runs_[i], row0, col0);
      }
  }

  // The land beside a dry run, in its row and the two about it: the gaps between their runs.
  void write_rim(OpenReach& out, OpenReachReport& report, u32 row, const Run& run, u32 row0,
                 u32 col0) const {
    const u32 lo = run.a > 0 ? run.a - 1 : 0;
    const u32 hi = std::min(run.b + 1, cols_ - 1);
    for (u32 z = row > 0 ? row - 1 : 0; z <= std::min(row + 1, rows_ - 1); ++z) {
      u32 next = run_from(z, lo);
      for (u32 c = lo; c <= hi;) {
        if (next < row_first_[z + 1] && runs_[next].a <= c) {
          c = runs_[next].b + 1;
          ++next;
          continue;
        }
        if (!reached_beside(z, c) && mark(out, z, c, row0, col0)) ++report.rim_nodes;
        ++c;
      }
    }
  }

  // Every group by its nodes, and the largest by name of place. Neighbouring runs of a declared
  // basin are joined to nothing above, so a declared basin is counted from its own polygon.
  void name_basins(OpenReachReport& report) {
    struct Sum {
      u64 nodes = 0;
      f64 x = 0.0, z = 0.0;  // node indices summed: whole numbers, exact far past the lattice's
    };
    const u32 count = static_cast<u32>(runs_.size());
    Vector<u32> slot(count, 0xffffffffu);
    Vector<Sum> sums;
    for (u32 row = 0; row < rows_; ++row)
      for (u32 i = row_first_[row]; i < row_first_[row + 1]; ++i) {
        if ((flags_[i] & k_dry) == 0 || (flags_[i] & k_declared) != 0) continue;
        u32& at = slot[root(i)];
        if (at == 0xffffffffu) {
          at = static_cast<u32>(sums.size());
          sums.push_back(Sum{});
        }
        const u64 n = u64{runs_[i].b} - runs_[i].a + 1;
        Sum& s = sums[at];
        s.nodes += n;
        s.x += static_cast<f64>(n * (u64{runs_[i].a} + runs_[i].b)) * 0.5;
        s.z += static_cast<f64>(n * row);
      }
    const f64 step = static_cast<f64>(spacing_mm_) * 0.001;
    for (const Sum& s : sums) {
      const f64 n = static_cast<f64>(s.nodes);
      report.largest.push_back(
          OpenReachBasin{static_cast<f64>(domain_.x0_mm) * 0.001 + s.x / n * step,
                         static_cast<f64>(domain_.z0_mm) * 0.001 + s.z / n * step, n * step * step,
                         false});
    }
    for (const scene::WaterBasin* held : basins_) {
      const scene::WaterBasin& basin = *held;
      if (basin.wet) continue;
      OpenReachBasin named;
      named.declared = true;
      const u32 n = basin.outline.size();
      f64 twice = 0.0;
      for (u32 i = 0; i < n; ++i) {
        const WorldPos& p = basin.outline[i];
        const WorldPos& q = basin.outline[(i + 1) % n];
        named.x += p.x / static_cast<f64>(n);
        named.z += p.z / static_cast<f64>(n);
        const f64 px = p.x - basin.outline[0].x, pz = p.z - basin.outline[0].z;
        const f64 qx = q.x - basin.outline[0].x, qz = q.z - basin.outline[0].z;
        twice += px * qz - qx * pz;
      }
      named.area_m2 = std::fabs(twice) * 0.5;
      report.largest.push_back(named);
    }
    report.basins = static_cast<u32>(report.largest.size());
    std::stable_sort(
        report.largest.begin(), report.largest.end(),
        [](const OpenReachBasin& p, const OpenReachBasin& q) { return p.area_m2 > q.area_m2; });
    if (report.largest.size() > k_open_reach_basins_named)
      report.largest.resize(k_open_reach_basins_named);
  }

  const scene::WaterBody& body_;
  const Ground& ground_;
  OpenReachDomain domain_;
  i64 spacing_mm_ = 0;
  u32 cols_ = 0;
  u32 rows_ = 0;
  Vector<const scene::WaterBasin*> basins_;  // the declared ones that are polygons
  Vector<Run> runs_;                         // every row's, in order
  Vector<u8> flags_;                         // a run
  Vector<u32> row_first_;                    // each row's first run, and the end
  Vector<u32> parent_;                       // the groups
};

namespace {

// Whether the block's outline is one to flood from: numbers, a size, a simple polygon. The water's
// reader refuses the rest with its sentence, after the placements.
bool outline_reads(const scene::WaterShape& shape) {
  if (shape.circle.has_value()) {
    const scene::WaterCircle& c = *shape.circle;
    return std::isfinite(c.center.x) && std::isfinite(c.center.z) && std::isfinite(c.radius_m) &&
           c.radius_m > 0.0f;
  }
  if (shape.grid.has_value()) {
    const scene::WaterGrid& g = *shape.grid;
    return std::isfinite(g.corner.x) && std::isfinite(g.corner.z) && std::isfinite(g.cell_m) &&
           g.cell_m > 0.0f;
  }
  return water_polygon_check(shape.polygon, "polygon", nullptr);
}

}  // namespace

bool build_open_reach(const scene::WaterBody& body, const Ground& ground,
                      const OpenReachDomain& domain, const OpenReachOptions& options,
                      jobs::JobSystem* jobs, OpenReach& out, OpenReachReport* report) {
  out = OpenReach{};
  OpenReachReport held;
  OpenReachReport& r = report != nullptr ? *report : held;
  r = OpenReachReport{};
  if (!body.open || body.shape.fill.has_value() || !ground.present()) return false;
  if (!std::isfinite(body.level_m) || !outline_reads(body.shape)) return false;
  if (options.spacing_mm < 1 || options.max_side < 2 || domain.x1_mm <= domain.x0_mm ||
      domain.z1_mm <= domain.z0_mm)
    return false;
  const i64 longest = std::max(domain.x1_mm - domain.x0_mm, domain.z1_mm - domain.z0_mm);
  i64 spacing = options.spacing_mm;
  while (longest / spacing + 1 > i64{options.max_side}) spacing = (spacing * 5 + 3) / 4;
  r.spacing_asked_mm = options.spacing_mm;
  r.spacing_mm = spacing;
  r.nodes_x = static_cast<u32>((domain.x1_mm - domain.x0_mm) / spacing + 1);
  r.nodes_z = static_cast<u32>((domain.z1_mm - domain.z0_mm) / spacing + 1);
  r.heights = u64{r.nodes_x} * r.nodes_z;
  OpenReachBuilder builder(body, ground, domain, spacing, r.nodes_x, r.nodes_z);
  builder.flood(jobs, out, r);
  return true;
}

}  // namespace engine::scene_gen

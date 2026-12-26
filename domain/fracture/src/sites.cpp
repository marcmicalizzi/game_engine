#include "sites.h"

#include <core/hash/hash.h>
#include <core/math/deterministic.h>

#include <algorithm>

namespace engine::fracture {

namespace {

// Twelve bits of metric: a stretch of 16 still leaves 16 along the grain, so the rounding moves
// the stretch by under 2 %.
constexpr i64 k_metric_one = 4096;

// The least room a site keeps, in steps, whatever the options say: far above the lattice's eighth.
constexpr f64 k_least_room = 8.0;

constexpr u32 k_most_levels = 6;
constexpr f64 k_two_pi = 6.283185307179586477;

// A draw in [0, 1) from twenty bits, exact as an f64.
f64 draw(u64 key, u32 which) noexcept {
  return static_cast<f64>(hash_combine(key, which) >> 44) / 1048576.0;
}

i32 to_step(f64 v) noexcept { return static_cast<i32>(std::floor(v + 0.5)); }

// Takes the law's candidates in order and keeps the ones with room.
class SiteSink {
 public:
  SiteSink(const Solid& solid, const i64 (&metric)[3], f64 room, u32 limit, Vector<Site>& out,
           FractureReport& report) noexcept
      : solid_(solid), metric_(metric), room_(room), limit_(limit), out_(out), report_(report) {}

  // False once the ceiling is passed: the caller stops.
  bool offer(const Vec3i& at, u32 unit) {
    bool roomy = true;
    for (u32 f = 0; f < solid_.planes.size(); ++f) {
      const Plane& p = solid_.planes[f];
      const i64 beyond = p.a * at.x + p.b * at.y + p.c * at.z - p.d;
      if (beyond >= 0) return true;  // outside: not a site of this solid at all
      roomy = roomy && static_cast<f64>(-beyond) >= room_ * solid_.plane_lengths[f];
    }
    ++report_.sites_placed;
    for (u32 s = 0; s < out_.size() && roomy; ++s)
      roomy = half_gap_at_least(out_[s].at, at);
    if (!roomy) {
      ++report_.sites_left_out;
      return true;
    }
    if (out_.size() == limit_) return false;
    out_.push_back(Site{at, unit});
    return true;
  }

 private:
  // The wall between two sites is as far from the one as from the other: |delta|^2 / (2 |M delta|)
  // in the metric M, compared squared so that no root is taken.
  bool half_gap_at_least(const Vec3i& p, const Vec3i& q) const noexcept {
    const f64 dx = static_cast<f64>(q.x - p.x);
    const f64 dy = static_cast<f64>(q.y - p.y);
    const f64 dz = static_cast<f64>(q.z - p.z);
    const f64 mx = static_cast<f64>(metric_[0]) * dx;
    const f64 my = static_cast<f64>(metric_[1]) * dy;
    const f64 mz = static_cast<f64>(metric_[2]) * dz;
    const f64 squared = mx * dx + my * dy + mz * dz;
    return squared * squared >= 4.0 * room_ * room_ * (mx * mx + my * my + mz * mz) &&
           squared > 0.0;
  }

  const Solid& solid_;
  const i64 (&metric_)[3];
  f64 room_;
  u32 limit_;
  Vector<Site>& out_;
  FractureReport& report_;
};

struct Span3 {
  f64 lo[3] = {};
  f64 size[3] = {};
};

Span3 bounds_of(const Solid& solid) noexcept {
  Span3 b;
  const i32 lo[3] = {solid.lo.x, solid.lo.y, solid.lo.z};
  const i32 hi[3] = {solid.hi.x, solid.hi.y, solid.hi.z};
  for (u32 k = 0; k < 3; ++k) {
    b.lo[k] = static_cast<f64>(lo[k]);
    b.size[k] = static_cast<f64>(hi[k] - lo[k]);
  }
  return b;
}

// Blocks that halve with one chance, whatever their size: `split_chance`. A block thinner than half
// its widest side, as a slab's are, halves only the sides that are not thin, so a plate breaks in
// its plane until its pieces are as thick as they are wide.
Refusal graded_sites(const Solid& solid, const FractureLaw& law, u32 limit, SiteSink& sink,
                     FractureReport& report) {
  const Span3 bounds = bounds_of(solid);
  const f64 stretch = static_cast<f64>(law.grain_stretch);
  const f64 side = static_cast<f64>(law.top_size_m) / solid.step;
  const f64 wanted[3] = {side * stretch, side, side};
  u32 tops[3] = {1, 1, 1};
  f64 top_count = 1.0;
  f64 size[k_most_levels + 1][3] = {};
  for (u32 k = 0; k < 3; ++k) {
    const f64 n = std::max(1.0, std::ceil(bounds.size[k] / wanted[k]));
    top_count *= n;
    if (top_count > static_cast<f64>(limit)) {
      report.sites_expected = std::max(report.sites_expected, top_count);
      return Refusal::too_many_chunks;
    }
    tops[k] = static_cast<u32>(n);
    size[0][k] = bounds.size[k] / n;
  }

  const f64 chance = law.levels > 0 ? split_chance(static_cast<f64>(law.dimension)) : 0.0;
  const u64 chance_bits = static_cast<u64>(chance * 4294967296.0);
  bool halved[k_most_levels][3] = {};
  f64 generation = top_count;
  f64 expected = 0.0;
  for (u32 level = 0; level < law.levels; ++level) {
    const f64 across[3] = {size[level][0] / stretch, size[level][1], size[level][2]};
    const f64 widest = std::max(across[0], std::max(across[1], across[2]));
    f64 children = 1.0;
    for (u32 k = 0; k < 3; ++k) {
      halved[level][k] = across[k] > widest * 0.5;
      size[level + 1][k] = halved[level][k] ? size[level][k] * 0.5 : size[level][k];
      children *= halved[level][k] ? 2.0 : 1.0;
    }
    expected += generation * (1.0 - chance);
    generation *= children * chance;
  }
  report.sites_expected = expected + generation;

  struct Block {
    f64 lo[3] = {};
    u64 key = 0;
    u32 level = 0;
  };
  Vector<Block> open;
  u32 top = 0;
  for (u32 iy = 0; iy < tops[1]; ++iy) {
    for (u32 iz = 0; iz < tops[2]; ++iz) {
      for (u32 ix = 0; ix < tops[0]; ++ix, ++top) {
        Block root;
        root.lo[0] = bounds.lo[0] + static_cast<f64>(ix) * size[0][0];
        root.lo[1] = bounds.lo[1] + static_cast<f64>(iy) * size[0][1];
        root.lo[2] = bounds.lo[2] + static_cast<f64>(iz) * size[0][2];
        root.key = hash_combine(solid.key, top);
        open.push_back(root);
        while (!open.empty()) {
          const Block block = open.back();
          open.pop_back();
          if (block.level < law.levels && (hash_combine(block.key, 0) >> 32) < chance_bits) {
            // The eighth child first off the stack is the last pushed: any fixed order serves.
            for (u32 child = 0; child < 8; ++child) {
              Block next = block;
              bool real = true;
              for (u32 k = 0; k < 3; ++k) {
                const bool upper = ((child >> k) & 1u) != 0;
                real = real && (!upper || halved[block.level][k]);
                if (upper) next.lo[k] += size[block.level + 1][k];
              }
              if (!real) continue;
              next.key = hash_combine(block.key, 8 + child);
              next.level = block.level + 1;
              open.push_back(next);
            }
            continue;
          }
          const f64* const extent = size[block.level];
          const Vec3i at{to_step(block.lo[0] + draw(block.key, 1) * extent[0]),
                         to_step(block.lo[1] + draw(block.key, 2) * extent[1]),
                         to_step(block.lo[2] + draw(block.key, 3) * extent[2])};
          if (!sink.offer(at, top)) return Refusal::too_many_chunks;
        }
      }
    }
  }
  return Refusal::none;
}

// A product of three rows of coordinates, whose cells are boxes exactly: courses up, units along
// moved a share of a unit each course, and as many thicknesses as the solid has. What is left past
// the last whole cell goes to that cell.
Refusal unit_sites(const Solid& solid, const FractureLaw& law, u32 limit, SiteSink& sink,
                   FractureReport& report) {
  const Span3 bounds = bounds_of(solid);
  const u32 per = law.cells_per_unit;
  const f64 pitch[3] = {static_cast<f64>(law.unit_m.x) / solid.step / static_cast<f64>(per),
                        static_cast<f64>(law.unit_m.y) / solid.step,
                        static_cast<f64>(law.unit_m.z) / solid.step};
  u32 cells[3] = {1, 1, 1};
  f64 total = 1.0;
  for (u32 k = 0; k < 3; ++k) {
    const f64 n = std::max(1.0, std::floor(bounds.size[k] / pitch[k] + 0.5));
    total *= n;
    if (total > static_cast<f64>(limit)) {
      report.sites_expected = std::max(report.sites_expected, total);
      return Refusal::too_many_chunks;
    }
    cells[k] = static_cast<u32>(n);
  }
  report.sites_expected = total;
  const auto place = [&](u32 k, u32 i) noexcept {
    const f64 along = cells[k] == 1 ? bounds.size[k] * 0.5 : (static_cast<f64>(i) + 0.5) * pitch[k];
    return to_step(bounds.lo[k] + along);
  };
  const u32 units_along = (cells[0] + per - 1) / per + 1;
  for (u32 iy = 0; iy < cells[1]; ++iy) {
    const u32 moved = static_cast<u32>(u64{law.course_shift} * iy % per);
    for (u32 iz = 0; iz < cells[2]; ++iz) {
      for (u32 ix = 0; ix < cells[0]; ++ix) {
        const u32 unit = (iy * units_along + (ix + moved) / per) * cells[2] + iz;
        if (!sink.offer(Vec3i{place(0, ix), place(1, iy), place(2, iz)}, unit))
          return Refusal::too_many_chunks;
      }
    }
  }
  return Refusal::none;
}

// A piece at the point struck, then spokes of pieces whose rings grow outward. Every site lies in
// one plane, so every wall runs straight through the thickness.
Refusal radial_sites(const Solid& solid, const FractureLaw& law, u32 limit, SiteSink& sink,
                     FractureReport& report) {
  f64 centre[3] = {};
  for (u32 r = 0; r < 3; ++r) {
    f64 t = 0.0;
    for (usize k = 0; k < 3; ++k)
      t += solid.frame[r][k] * static_cast<f64>(law.centre_m[k]);
    centre[r] = (t - solid.origin[r]) / solid.step;
    if (!(std::fabs(centre[r]) < static_cast<f64>(k_grid_half))) return Refusal::centre_outside;
  }
  const i32 half_way = (solid.lo.y + solid.hi.y) / 2;
  const Vec3i hub{to_step(centre[0]), half_way, to_step(centre[2])};
  for (const Plane& p : solid.planes)
    if (p.a * hub.x + p.b * hub.y + p.c * hub.z >= p.d) return Refusal::centre_outside;

  const Span3 bounds = bounds_of(solid);
  f64 reach_squared = 0.0;
  for (const u32 k : {0u, 2u}) {
    const f64 low = centre[k] - bounds.lo[k];
    const f64 high = bounds.lo[k] + bounds.size[k] - centre[k];
    const f64 most = std::max(low, high);
    reach_squared += most * most;
  }
  const f64 reach = std::sqrt(reach_squared);
  const f64 growth = static_cast<f64>(law.ring_growth);
  const f64 jitter = static_cast<f64>(law.radial_jitter);

  // Rings until the wall inside the next one is past the farthest corner.
  Vector<f64> rings;
  f64 radius = 2.0 * static_cast<f64>(law.first_ring_m) / solid.step;
  f64 wall = radius * 0.5;
  while (wall < reach) {
    rings.push_back(radius);
    report.sites_expected = 1.0 + static_cast<f64>(law.sectors) * static_cast<f64>(rings.size());
    if (report.sites_expected > static_cast<f64>(limit)) return Refusal::too_many_chunks;
    wall = radius * (1.0 + growth) * 0.5;
    radius *= growth;
  }
  report.sites_expected = std::max(report.sites_expected, 1.0);

  if (!sink.offer(hub, 0)) return Refusal::too_many_chunks;
  for (u32 s = 0; s < law.sectors; ++s) {
    const u64 key = hash_combine(solid.key, s);
    const f64 turn = (static_cast<f64>(s) + jitter * (draw(key, 0) - 0.5)) /
                     static_cast<f64>(law.sectors) * k_two_pi;
    const f64 along = det::cos(turn);
    const f64 across = det::sin(turn);
    for (u32 ring = 0; ring < rings.size(); ++ring) {
      const f64 slack = rings[ring] * (1.0 - 1.0 / growth) * 0.5 * jitter;
      const f64 r = rings[ring] + slack * (2.0 * draw(key, 1 + ring) - 1.0);
      const f64 x = centre[0] + r * along;
      const f64 z = centre[2] + r * across;
      // A ring past the solid's own box is past the solid; the test also keeps the cast in range.
      if (std::fabs(x) >= static_cast<f64>(k_grid_half) ||
          std::fabs(z) >= static_cast<f64>(k_grid_half))
        continue;
      if (!sink.offer(Vec3i{to_step(x), half_way, to_step(z)}, 1 + s))
        return Refusal::too_many_chunks;
    }
  }
  return Refusal::none;
}

bool within(f32 v, f32 lo, f32 hi) noexcept { return v >= lo && v <= hi; }  // false for a NaN

constexpr f32 k_longest_m = 1.0e6f;

}  // namespace

Refusal check_law(const FractureLaw& law) noexcept {
  switch (law.kind) {
    case SiteLaw::none: return Refusal::not_brittle;
    case SiteLaw::graded:
      if (law.top_size_m == 0.0f || law.grain_stretch == 0.0f ||
          (law.levels > 0 && law.dimension == 0.0f))
        return Refusal::law_incomplete;
      if (!within(law.top_size_m, 0.0f, k_longest_m) || !within(law.grain_stretch, 1.0f, 16.0f) ||
          law.levels > k_most_levels || (law.levels > 0 && !within(law.dimension, 0.0f, 3.0f)))
        return Refusal::bad_law;
      return Refusal::none;
    case SiteLaw::units:
      if (law.unit_m.x == 0.0f || law.unit_m.y == 0.0f || law.unit_m.z == 0.0f)
        return Refusal::law_incomplete;
      if (!within(law.unit_m.x, 0.0f, k_longest_m) || !within(law.unit_m.y, 0.0f, k_longest_m) ||
          !within(law.unit_m.z, 0.0f, k_longest_m) || law.cells_per_unit < 1 ||
          law.cells_per_unit > 8 || law.course_shift >= law.cells_per_unit)
        return Refusal::bad_law;
      return Refusal::none;
    case SiteLaw::radial:
      if (law.sectors == 0 || law.first_ring_m == 0.0f || law.ring_growth == 0.0f)
        return Refusal::law_incomplete;
      if (law.sectors < 3 || law.sectors > 256 || !within(law.first_ring_m, 0.0f, k_longest_m) ||
          !within(law.ring_growth, 1.05f, 8.0f) || !within(law.radial_jitter, 0.0f, 0.9f) ||
          !within(law.centre_m.x, -k_longest_m, k_longest_m) ||
          !within(law.centre_m.y, -k_longest_m, k_longest_m) ||
          !within(law.centre_m.z, -k_longest_m, k_longest_m))
        return Refusal::bad_law;
      return Refusal::none;
  }
  return Refusal::bad_law;
}

void law_metric(const FractureLaw& law, i64 (&metric)[3]) noexcept {
  metric[0] = metric[1] = metric[2] = 1;
  if (law.kind != SiteLaw::graded || law.grain_stretch == 1.0f) return;
  const f64 stretch = static_cast<f64>(law.grain_stretch);
  metric[0] = static_cast<i64>(static_cast<f64>(k_metric_one) / (stretch * stretch) + 0.5);
  metric[1] = metric[2] = k_metric_one;
}

Refusal place_sites(const Solid& solid, const FractureLaw& law, const FractureOptions& options,
                    const i64 (&metric)[3], Vector<Site>& out, FractureReport& report) {
  if (!(options.min_half_thickness_m >= 0.0f) || options.max_chunks == 0) return Refusal::bad_law;
  const f64 room =
      std::max(k_least_room, static_cast<f64>(options.min_half_thickness_m) / solid.step);
  const u32 limit = std::min(options.max_chunks, k_max_chunks);
  SiteSink sink(solid, metric, room, limit, out, report);
  Refusal refusal = Refusal::bad_law;
  switch (law.kind) {
    case SiteLaw::none: refusal = Refusal::not_brittle; break;
    case SiteLaw::graded: refusal = graded_sites(solid, law, limit, sink, report); break;
    case SiteLaw::units: refusal = unit_sites(solid, law, limit, sink, report); break;
    case SiteLaw::radial: refusal = radial_sites(solid, law, limit, sink, report); break;
  }
  if (refusal != Refusal::none) return refusal;
  // A solid smaller than one block may have drawn no site inside itself: it stays whole.
  if (out.empty()) sink.offer(solid.middle, 0);
  return out.empty() ? Refusal::too_thin : Refusal::none;
}

}  // namespace engine::fracture

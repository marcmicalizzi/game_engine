// Water at two resolutions, two to one (roadmap W195; docs/experiments/water-nested-tiles.md): a
// cell's change of level keeps its water and its momentum, a lake at rest comes back to the bit,
// and a grid steps by the faces it is given exactly as if the cells beyond them were its own. The
// seam between two levels at work is systems/water_live's tests/tile_levels_tests.cpp.
#include <domain/water_state/levels.h>
#include <domain/water_state/water_state.h>

#include <doctest/doctest.h>

#include <array>
#include <cmath>
#include <limits>
#include <vector>

using namespace engine;
using water_state::CoarseCell;
using water_state::Config;
using water_state::Edge;
using water_state::EdgeFace;
using water_state::FineCells;
using water_state::Inputs;
using water_state::Solver;

namespace {

constexpr f64 k_eps = 1.1102230246251565e-16;  // 2^-53, half an ulp of one
constexpr f64 k_dry = 1e-9;

u32 mix(u32 x, u32 y) {
  u32 h = x * 0x9e3779b1u ^ (y + 0x7f4a7c15u) * 0x85ebca77u;
  h ^= h >> 15;
  h *= 0x2c1b3c6du;
  h ^= h >> 12;
  return h;
}

// A fraction in [0, 1) that no short binary fraction holds.
f64 part(u32 x, u32 y) { return static_cast<f64>(mix(x, y) % 9973u) / 9973.0; }

f64 sum_of(const std::array<f64, 4>& v) { return (v[0] + v[1]) + (v[2] + v[3]); }

f64 twice_energy(const FineCells& c) {
  f64 sum = 0.0;
  for (u32 k = 0; k < 4; ++k)
    if (c.h[k] >= k_dry) sum += (c.hu[k] * c.hu[k] + c.hv[k] * c.hv[k]) / c.h[k];
  return sum;
}

}  // namespace

TEST_CASE("water_state: four cells made one and one made four keep the water and the momentum") {
  // 4,000 fours of cells over beds up to half a metre apart, up to 0.4 m deep, a third of them dry,
  // at up to 3 m/s. The bounds are counts of roundings, eps = 2^-53: a mean of four rounds twice
  // (the last product by 1/4 is exact), so four times it is within 2 eps of the terms' own sum;
  // refine's level takes three sums and a quotient of terms no larger than four times the water,
  // and each depth one more, so its four add up to the water within 32 eps of it, with room.
  u32 worst_wet = 0;
  f64 worst_down = 0.0;
  f64 worst_up = 0.0;
  for (u32 n = 0; n < 4000; ++n) {
    FineCells fine;
    u32 wet = 0;
    for (u32 k = 0; k < 4; ++k) {
      fine.bed[k] = 7.0 + 0.5 * part(n, 10 + k);
      fine.h[k] = mix(n, 20 + k) % 3u == 0u ? 0.0 : 0.4 * part(n, 30 + k);
      if (!(fine.h[k] >= k_dry)) fine.h[k] = 0.0;
      fine.hu[k] = fine.h[k] * (6.0 * part(n, 40 + k) - 3.0);
      fine.hv[k] = fine.h[k] * (6.0 * part(n, 50 + k) - 3.0);
      wet += fine.h[k] > 0.0 ? 1u : 0u;
    }
    worst_wet = wet > worst_wet ? wet : worst_wet;
    const f64 water = sum_of(fine.h);
    const CoarseCell c = water_state::coarsen(fine, k_dry);
    worst_down = std::fmax(worst_down, std::fabs(4.0 * c.h - water) - 4.0 * k_eps * water);
    if (c.h >= k_dry) {
      REQUIRE(4.0 * c.hu == sum_of(fine.hu));  // the same sum, the quarter exact
      REQUIRE(4.0 * c.hv == sum_of(fine.hv));
    }
    // No energy of motion is made by the mean: h u^2 is convex in (h, h u).
    const f64 mean_energy = c.h >= k_dry ? 4.0 * (c.hu * c.hu + c.hv * c.hv) / c.h : 0.0;
    REQUIRE(mean_energy <= twice_energy(fine) * (1.0 + 32.0 * k_eps));

    FineCells back;
    back.bed = fine.bed;
    water_state::refine(c, back, k_dry);
    const f64 held = sum_of(back.h);
    worst_up = std::fmax(worst_up, std::fabs(held - 4.0 * c.h) - 32.0 * k_eps * 4.0 * c.h);
    f64 lost = 0.0;  // the momentum of cells left under the dry depth
    for (u32 k = 0; k < 4; ++k) {
      REQUIRE(back.h[k] >= 0.0);
      if (!(back.h[k] >= k_dry)) {
        lost += k_dry * 3.0;
        continue;
      }
      // Each wet cell moves at the coarse cell's velocity, to two roundings each way.
      const f64 u = c.hu / c.h;
      REQUIRE(std::fabs(back.hu[k] / back.h[k] - u) <= 4.0 * k_eps * std::fabs(u));
    }
    const f64 scale = 4.0 * c.h * 3.0;  // no speed here passes 3 m/s
    REQUIRE(std::fabs(sum_of(back.hu) - 4.0 * c.hu) <= lost + 64.0 * k_eps * scale);
    REQUIRE(std::fabs(sum_of(back.hv) - 4.0 * c.hv) <= lost + 64.0 * k_eps * scale);
  }
  CHECK(worst_wet == 4u);
  CHECK(worst_down <= 0.0);
  CHECK(worst_up <= 0.0);
}

TEST_CASE("water_state: a lake at rest made coarse and fine again is the lake to the bit") {
  // Heights in 64ths and a surface at 1: every sum is exact, and a level that divides three cells'
  // water is a multiple of 1/64 again, which division gives exactly. Some of the four stand over
  // the surface in most fours, so the shoreline is in the case: one level over the lowest cells is
  // what the lake was.
  u32 shores = 0;
  for (u32 n = 0; n < 4096; ++n) {
    FineCells lake;
    u32 wet = 0;
    for (u32 k = 0; k < 4; ++k) {
      lake.bed[k] = static_cast<f64>(mix(n, k) % 96u) / 64.0;
      lake.h[k] = lake.bed[k] < 1.0 ? 1.0 - lake.bed[k] : 0.0;
      wet += lake.h[k] > 0.0 ? 1u : 0u;
    }
    shores += wet > 0 && wet < 4 ? 1u : 0u;
    FineCells back;
    back.bed = lake.bed;
    water_state::refine(water_state::coarsen(lake, k_dry), back, k_dry);
    for (u32 k = 0; k < 4; ++k) {
      REQUIRE(back.h[k] == lake.h[k]);
      REQUIRE(back.hu[k] == 0.0);
      REQUIRE(back.hv[k] == 0.0);
    }
  }
  CHECK(shores > 1000u);
}

TEST_CASE("water_state: a coarse cell's water stands over its fine cells' by its rise at most") {
  // W405. A lake at level L over four beds, made one cell: the mean of max(bed, L) is the coarse
  // level, over L by the mean of what the dry ones rise above it. That is largest as L comes down
  // to the lowest bed, where it is the mean bed less the lowest, the rise. 4,000 fours over beds up
  // to half a metre apart, at a level somewhere between their lowest and highest and at one a
  // millionth of the way up, where all but a millionth of the spread is reached. Each figure is a
  // few sums of numbers under 8, so 64 eps of 8 is room.
  constexpr f64 k_room = 64.0 * 8.0 * k_eps;
  f64 most_over = -1.0;
  f64 least_short = 1.0;
  for (u32 n = 0; n < 4000; ++n) {
    FineCells lake;
    f64 low = 8.0;
    f64 high = 0.0;
    for (u32 k = 0; k < 4; ++k) {
      lake.bed[k] = 7.0 + 0.5 * part(n, 60 + k);
      low = std::fmin(low, lake.bed[k]);
      high = std::fmax(high, lake.bed[k]);
    }
    const f64 rise = water_state::coarse_rise(lake.bed);
    REQUIRE(rise >= -k_room);
    for (const f64 up : {1e-6, part(n, 70)}) {
      const f64 level = low + up * (high - low);
      for (u32 k = 0; k < 4; ++k)
        lake.h[k] = std::fmax(0.0, level - lake.bed[k]);
      const CoarseCell c = water_state::coarsen(lake, k_dry);
      if (!(c.h > 0.0)) continue;
      const f64 over = c.bed + c.h - level;
      REQUIRE(over >= -k_room);
      most_over = std::fmax(most_over, over - rise);
      least_short = std::fmin(least_short, rise - over);
    }
  }
  CHECK(most_over <= k_room);
  CHECK(least_short <= 1e-6);  // the bound is reached, not only kept
  CHECK(water_state::coarse_rise({3.1, 3.1, 3.1, 3.1}) == 0.0);
  CHECK(water_state::coarse_rise({0.0, 2.0, 0.0, 2.0}) == 1.0);  // a bank 2 m high in half of it
  CHECK(water_state::coarse_rise({1.0, 0.0, 0.0, 0.0}) == 0.25);
}

namespace {

// The least level at which water passes from cell `from` to every cell of an n x n map, each cell
// joined to the four beside it: over the best path, the highest bed on it, its ends included.
std::vector<f64> passes_at(const std::vector<f64>& bed, u32 n, u32 from) {
  std::vector<f64> level(bed.size(), std::numeric_limits<f64>::infinity());
  level[from] = bed[from];
  for (bool moved = true; moved;) {
    moved = false;
    for (u32 y = 0; y < n; ++y) {
      for (u32 x = 0; x < n; ++x) {
        const u32 i = y * n + x;
        f64 best = level[i];
        if (x > 0) best = std::fmin(best, std::fmax(level[i - 1], bed[i]));
        if (x + 1 < n) best = std::fmin(best, std::fmax(level[i + 1], bed[i]));
        if (y > 0) best = std::fmin(best, std::fmax(level[i - n], bed[i]));
        if (y + 1 < n) best = std::fmin(best, std::fmax(level[i + n], bed[i]));
        if (best < level[i]) {
          level[i] = best;
          moved = true;
        }
      }
    }
  }
  return level;
}

}  // namespace

TEST_CASE("water_state: coarse cells pass water within three rises of where the fine ones do") {
  // W405. No cell of a four stands over their mean by more than three rises (one high cell of four:
  // the mean is a quarter of the way up, and three quarters are left), nor under it by more than
  // one. So where coarse cells pass water at a level, every fine cell along the way is under that
  // level and three rises; and where fine cells do, every coarse cell along their way is under that
  // level and one. The steps of a path are the same on both grids: two fine cells side by side
  // stand in one coarse cell or in two side by side. Sixty maps of 8 x 8 coarse cells, walls and
  // gaps a few cells wide with lumps on them, from the first cell to the last.
  constexpr u32 k_coarse = 8;
  constexpr u32 k_fine = 2 * k_coarse;
  constexpr f64 k_room = 64.0 * 8.0 * k_eps;
  u32 lowered = 0;
  u32 raised = 0;
  for (u32 map = 0; map < 60; ++map) {
    INFO("map " << map);
    std::vector<f64> fine(usize{k_fine} * k_fine);
    for (u32 y = 0; y < k_fine; ++y)
      for (u32 x = 0; x < k_fine; ++x)
        fine[y * k_fine + x] = 0.1 * part(y * k_fine + x, 100 + map) +
                               (mix((x + map) / 3, y / 3 + 7 * map) % 3u == 0u ? 1.0 : 0.0);
    std::vector<f64> coarse(usize{k_coarse} * k_coarse);
    f64 rise = 0.0;
    for (u32 y = 0; y < k_coarse; ++y) {
      for (u32 x = 0; x < k_coarse; ++x) {
        const u32 i = 2 * y * k_fine + 2 * x;
        const std::array<f64, 4> four{fine[i], fine[i + 1], fine[i + k_fine], fine[i + k_fine + 1]};
        coarse[y * k_coarse + x] = water_state::coarse_mean(four);
        rise = std::fmax(rise, water_state::coarse_rise(four));
      }
    }
    const f64 passes = passes_at(coarse, k_coarse, 0)[k_coarse * k_coarse - 1];
    // The fine cells' own answer, between the ends' cells that meet at the least level and at the
    // greatest.
    f64 least = std::numeric_limits<f64>::infinity();
    f64 greatest = 0.0;
    const u32 last = (k_fine - 2) * k_fine + k_fine - 2;
    for (const u32 from : {0u, 1u, k_fine, k_fine + 1}) {
      const std::vector<f64> level = passes_at(fine, k_fine, from);
      for (const u32 to : {last, last + 1, last + k_fine, last + k_fine + 1}) {
        least = std::fmin(least, level[to]);
        greatest = std::fmax(greatest, level[to]);
      }
    }
    CHECK(greatest <= passes + 3.0 * rise + k_room);
    CHECK(least >= passes - rise - k_room);
    lowered += passes < least ? 1u : 0u;
    raised += passes > greatest ? 1u : 0u;
  }
  MESSAGE("of 60 maps the coarse cells pass water sooner in " << lowered << " and later in "
                                                              << raised);
  // Three rises are reached: a wall that steps from one coarse cell to the next between two rows is
  // one high cell of each four, and leaves a quarter of itself.
  const std::array<f64, 4> west{0.0, 1.0, 0.0, 0.0};
  const std::array<f64, 4> east{0.0, 0.0, 1.0, 0.0};
  const f64 sill = std::fmax(water_state::coarse_mean(west), water_state::coarse_mean(east));
  const f64 crest = std::fmin(std::fmax(west[1], east[0]), std::fmax(west[3], east[2]));
  CHECK(crest - sill == 3.0 * water_state::coarse_rise(west));
}

TEST_CASE("water_state: a grid given the faces round it steps as the cells they were taken from") {
  // One grid of 20 x 12 cells over a lumpy bed with a dam, a ledge and friction, and a second
  // of its block of 8 x 6 cells from (5, 3), walls all round, given on all four sides the faces the
  // first computed there. Every sub-step the block starts from the first grid's cells, takes its
  // length, and must end holding its bytes: the given fluxes stand in the update exactly where a
  // face of the block's own would.
  constexpr u32 k_x = 5;
  constexpr u32 k_y = 3;
  Config whole;
  whole.nx = 20;
  whole.ny = 12;
  whole.cell_m = 0.25;
  Config block = whole;
  block.nx = 8;
  block.ny = 6;
  Solver a(whole);
  Solver b(block);
  std::vector<f64> bed(a.cell_count());
  std::vector<f64> manning(a.cell_count(), 0.03);
  std::vector<f64> block_bed(b.cell_count());
  std::vector<f64> block_manning(b.cell_count(), 0.03);
  for (u32 y = 0; y < whole.ny; ++y) {
    for (u32 x = 0; x < whole.nx; ++x) {
      bed[a.index(x, y)] = 0.07 * part(x, y) + (x > 11 && y > 7 ? 0.4 : 0.0);
      a.depth()[a.index(x, y)] = x < 8 ? 0.5 : 0.02;
    }
  }
  for (u32 y = 0; y < block.ny; ++y)
    for (u32 x = 0; x < block.nx; ++x)
      block_bed[b.index(x, y)] = bed[a.index(k_x + x, k_y + y)];
  Inputs in;
  in.bed_m = bed;
  in.manning = manning;
  Inputs given;
  given.bed_m = block_bed;
  given.manning = block_manning;
  const f64 before = b.surface_volume_m3();
  CHECK(before == 0.0);
  u32 differ = 0;
  f64 worst_account = 0.0;
  f64 crossed_most = 0.0;
  for (u32 n = 0; n < 120; ++n) {
    for (u32 y = 0; y < block.ny; ++y) {
      for (u32 x = 0; x < block.nx; ++x) {
        b.depth()[b.index(x, y)] = a.depth()[a.index(k_x + x, k_y + y)];
        b.momentum_x()[b.index(x, y)] = a.momentum_x()[a.index(k_x + x, k_y + y)];
        b.momentum_y()[b.index(x, y)] = a.momentum_y()[a.index(k_x + x, k_y + y)];
      }
    }
    b.reset_ledger();
    const f64 held = b.surface_volume_m3();
    const f64 dt = a.step(in, 1.0);
    REQUIRE(dt > 0.0);
    std::array<std::vector<EdgeFace>, 4> sides;
    for (u32 y = 0; y < block.ny; ++y) {
      // Two equal halves: join_faces of a face with itself is that face, to the bit.
      const water_state::FaceFlux w = a.x_face(k_x, k_y + y);
      const water_state::FaceFlux e = a.x_face(k_x + block.nx, k_y + y);
      sides[0].push_back(water_state::join_faces(w, w, false));
      sides[1].push_back(water_state::join_faces(e, e, true));
    }
    for (u32 x = 0; x < block.nx; ++x) {
      const water_state::FaceFlux s = a.y_face(k_x + x, k_y);
      const water_state::FaceFlux t = a.y_face(k_x + x, k_y + block.ny);
      sides[2].push_back(water_state::join_faces(s, s, false));
      sides[3].push_back(water_state::join_faces(t, t, true));
    }
    for (u32 e = 0; e < 4; ++e)
      given.edge_faces[e].faces = sides[e];
    REQUIRE(b.step(given, dt) == dt);
    for (u32 y = 0; y < block.ny; ++y) {
      for (u32 x = 0; x < block.nx; ++x) {
        const u32 i = b.index(x, y);
        const u32 j = a.index(k_x + x, k_y + y);
        differ += b.depth()[i] != a.depth()[j] ? 1u : 0u;
        differ += b.momentum_x()[i] != a.momentum_x()[j] ? 1u : 0u;
        differ += b.momentum_y()[i] != a.momentum_y()[j] ? 1u : 0u;
        differ += b.dissipation()[i] != a.dissipation()[j] ? 1u : 0u;
      }
    }
    // The block's own account closes over what was given: each cell rounds its water at most four
    // times a step, and a sum over the block's 48 cells 48 times.
    const water_state::Ledger& l = b.ledger();
    const f64 out = l.edge_out_m3[0] + l.edge_out_m3[1] + l.edge_out_m3[2] + l.edge_out_m3[3];
    const f64 error = std::fabs(b.surface_volume_m3() - (held - out + l.roundoff_m3));
    worst_account = std::fmax(worst_account, error / (held > 0.0 ? held : 1.0));
    crossed_most = std::fmax(crossed_most, std::fabs(l.edge_out_m3[0]));
  }
  CHECK(differ == 0u);
  CHECK(crossed_most > 0.0);
  CHECK(worst_account <= 2.0 * (4.0 + 2.0 * 48.0) * k_eps);
}

TEST_CASE("water_state: faces are given only over walls and inside the side and finite") {
  Config config;
  config.nx = 6;
  config.ny = 4;
  config.cell_m = 0.5;
  config.edges.east = Edge::open;
  std::vector<f64> bed(24, 0.0);
  std::vector<EdgeFace> faces(4);
  Inputs in;
  in.bed_m = bed;
  const auto takes = [&](u32 edge, u32 first, u32 count, const Config& c) {
    Solver solver(c);
    for (f64& h : solver.depth())
      h = 0.1;
    Inputs with = in;
    with.edge_faces[edge].faces = std::span<const EdgeFace>(faces.data(), count);
    with.edge_faces[edge].first = first;
    return solver.step(with, 1e-3) > 0.0;
  };
  CHECK(takes(0, 0, 4, config));
  CHECK(takes(0, 1, 3, config));
  CHECK(takes(2, 2, 4, config));
  CHECK_FALSE(takes(0, 1, 4, config));  // past the side's end
  CHECK_FALSE(takes(0, 0xffffffffu, 2, config));
  CHECK_FALSE(takes(1, 0, 4, config));  // the east edge is open
  Config carries = config;
  carries.carried = 1;
  CHECK_FALSE(takes(0, 0, 4, carries));  // nothing says what crosses with the water
  faces[2].n = std::numeric_limits<f64>::quiet_NaN();
  CHECK_FALSE(takes(0, 0, 4, config));
  CHECK(takes(0, 0, 2, config));  // the run stops short of it
}

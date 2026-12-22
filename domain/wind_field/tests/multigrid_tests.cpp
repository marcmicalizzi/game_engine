// The mass-consistent step by multigrid (src/multigrid.h, roadmap W298; wind_field.md, "The solve
// by multigrid"; the method's sources and figures are docs/experiments/wind-field-multigrid.md's)
// held to the line relaxation it stands beside: the same solid cells and, encoded, the same field
// to within a step. The switch is off by default, and the off side's bytes are the goldens of
// wind_field_tests.cpp ("the sector table and an encoded build are the same bytes everywhere"),
// which name no solver. Every count here is a function of the desc; no case reads a clock.
#include "../src/multigrid.h"

#include <core/math/deterministic.h>
#include <domain/wind_field/wind_field.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>
#include <thread>

using namespace engine;
using namespace engine::wind_field;

namespace {

// Twelve boxes 8 to 30 m high, a third of them turned, on a 36 by 40 m lattice: a block of a city
// at a city tile's cells, 4 m across and 2 m up (wind_field_tests.cpp's line solve case has the
// same), the vertical coupling 36 times the horizontal.
struct Block {
  Box boxes[12];
  Block() {
    for (u32 n = 0; n < 12; ++n)
      boxes[n] = Box{40.0 + 36.0 * static_cast<f64>(n % 4),
                     44.0 + 40.0 * static_cast<f64>(n / 4),
                     6.0 + static_cast<f64>(n % 3) * 2.0,
                     5.0 + static_cast<f64>(n % 2) * 3.0,
                     8.0 + static_cast<f64>((n * 5) % 12) * 2.0,
                     n % 3 == 0 ? 0.8 : 1.0,
                     n % 3 == 0 ? 0.6 : 0.0};
  }
  BlockDesc desc(u32 nx, u32 ny, u32 nz) const {
    BlockDesc d;
    d.boxes = boxes;
    d.box_count = 12;
    d.nx = nx;
    d.ny = ny;
    d.nz = nz;
    d.cell_m = 4.0;
    d.cell_y_m = 2.0;
    d.origin_x = -10.0;
    d.origin_z = -20.0;
    d.sector = 1;
    d.z0_m = 0.5;
    return d;
  }
};

struct Apart {
  u32 stepped = 0;  // cells one of the encoding's steps apart
  u32 beyond = 0;   // cells more than one apart
  u32 solid = 0;    // cells solid in one and not in the other
};
Apart compare(const BlockField& a, const BlockField& b) {
  Apart out;
  Vector<Encoded> la, lb;
  for (u32 j = 0; j < a.ny; ++j) {
    encode_layer(a, j, la);
    encode_layer(b, j, lb);
    for (u32 n = 0; n < la.size(); ++n) {
      const i32 most = std::max({std::abs(i32{la[n].along} - i32{lb[n].along}),
                                 std::abs(i32{la[n].across} - i32{lb[n].across}),
                                 std::abs(i32{la[n].up} - i32{lb[n].up})});
      out.stepped += most == 1 ? 1u : 0u;
      out.beyond += most > 1 ? 1u : 0u;
    }
  }
  for (u32 n = 0; n < a.solid.size(); ++n)
    out.solid += a.solid[n] != b.solid[n] ? 1u : 0u;
  return out;
}

bool same_faces(const BlockField& a, const BlockField& b) {
  if (a.u.size() != b.u.size() || a.v.size() != b.v.size() || a.w.size() != b.w.size())
    return false;
  return std::memcmp(a.u.data(), b.u.data(), a.u.size() * sizeof(f64)) == 0 &&
         std::memcmp(a.v.data(), b.v.data(), a.v.size() * sizeof(f64)) == 0 &&
         std::memcmp(a.w.data(), b.w.data(), a.w.size() * sizeof(f64)) == 0;
}

// The cycles a solve takes at one factor a cycle, from the divergence it met to the tolerance.
u32 cycles_at(f64 factor, const BlockField& f, f64 tolerance) {
  return static_cast<u32>(
      std::ceil(std::log(f.divergence_before / tolerance) / std::log(1.0 / factor)));
}

struct StopAfter {
  mutable u32 calls = 0;
  u32 after = 0;
};
bool stop_after(const void* context) noexcept {
  const StopAfter* s = static_cast<const StopAfter*>(context);
  return ++s->calls > s->after;
}

}  // namespace

// **The same field** (the row's bar: "held to the line solve within the encoding's step"): both
// solves leave the divergence under the tolerance, and every encoded cell of every layer is within
// one step (1/32 of the free wind) of the other's. The work of each is printed, not held: this grid
// is small, and what the two cost on a city's is the long form's to say.
TEST_CASE("wind_field: the multigrid solve is the line solve's field within one step") {
  const Block block;
  BlockDesc d = block.desc(48, 60, 48);
  CHECK_FALSE(d.multigrid);  // off is the default
  BlockField line;
  REQUIRE(build_block_field(d, line));
  CHECK(line.cycles == 0u);
  CHECK(line.cell_sweeps == u64{48} * 60u * 48u * line.iterations);
  d.multigrid = true;
  BlockField cycled;
  REQUIRE(build_block_field(d, cycled));
  const Apart apart = compare(line, cycled);
  MESSAGE("multigrid ", cycled.cycles, " cycles, ", cycled.iterations, " sweeps of the grid, ",
          cycled.cell_sweeps, " cells relaxed over every level; line ", line.iterations,
          " sweeps, ", line.cell_sweeps, "; divergence ", cycled.divergence_before, " to ",
          cycled.divergence_after, " and ", line.divergence_after, "; encoded cells a step apart ",
          apart.stepped, ", more than a step ", apart.beyond, " of ",
          cycled.nx * cycled.ny * cycled.nz);
  CHECK(cycled.divergence_before == line.divergence_before);
  CHECK(cycled.divergence_after < d.tolerance);
  CHECK(line.divergence_after < d.tolerance);
  CHECK(cycled.iterations < d.max_iterations);
  CHECK(cycled.cycles > 0u);
  CHECK(cycled.omega == 1.0);
  CHECK(apart.solid == 0u);
  CHECK(apart.beyond == 0u);
}

// **The cycles do not grow with the grid**, which a relaxation's sweeps do and is what the method
// is for. Four times the plan and twice the height, with the line solve's sweeps beside. The factor
// a cycle is printed, the average over the solve and the last cycle's own (nearer what a long solve
// would settle at), and held under a half on average: **a choice**, with its reason on the
// grounding page ("What the cases hold"); no published figure is for this operator.
TEST_CASE("wind_field: the multigrid's cycles do not grow with the grid") {
  constexpr f64 k_most_factor = 0.5;
  const Block block;
  const u32 grids[3][3] = {{48, 30, 48}, {48, 60, 48}, {96, 30, 96}};
  u32 fewest = ~0u, most = 0;
  for (const auto& g : grids) {
    BlockDesc d = block.desc(g[0], g[1], g[2]);
    BlockField line, cycled;
    REQUIRE(build_block_field(d, line));
    d.multigrid = true;
    REQUIRE(build_block_field(d, cycled));
    const u32 bound = cycles_at(k_most_factor, cycled, d.tolerance);
    const f64 factor = std::pow(cycled.divergence_after / cycled.divergence_before,
                                1.0 / static_cast<f64>(std::max(cycled.cycles, 1u)));
    MESSAGE(g[0], " x ", g[1], " x ", g[2], ": ", cycled.cycles, " cycles (", bound,
            " at most), a factor of ", factor, " a cycle on average and ", cycled.cycle_factor,
            " the last, ", cycled.cell_sweeps, " cells relaxed; line ", line.iterations,
            " sweeps, ", line.cell_sweeps);
    CHECK(cycled.divergence_after < d.tolerance);
    CHECK(cycled.iterations < d.max_iterations);
    CHECK(cycled.cycle_factor > 0.0);
    CHECK(cycled.cycles <= bound);
    fewest = std::min(fewest, cycled.cycles);
    most = std::max(most, cycled.cycles);
  }
  CHECK(most <= fewest + 2u);
}

// **A passage one cell wide keeps its flow** (the closed faces carried to the coarser grids in
// proportion): two 20 m blocks with a 2.5 m gap between them in 2.5 m cells, a gap no coarser grid
// has a cell for. The flow through it, over the free field's, is the line solve's.
TEST_CASE("wind_field: a passage one cell wide carries the line solve's flow by multigrid") {
  const Box blocks[2] = {Box{60.0, 35.0, 10.0, 15.0, 20.0}, Box{60.0, 67.5, 10.0, 15.0, 20.0}};
  BlockDesc d;
  d.boxes = blocks;
  d.box_count = 2;
  d.nx = 64;
  d.ny = 20;
  d.nz = 40;
  d.cell_m = 2.5;
  d.cell_y_m = 2.5;
  BlockField line, cycled;
  REQUIRE(build_block_field(d, line));
  d.multigrid = true;
  REQUIRE(build_block_field(d, cycled));
  // The gap is z 50 to 52.5 m, cell 20 of the plane at the blocks' middle (x 60 m, face 24).
  CHECK(line.solid[(20u * 20u) * 64u + 24u] == 0);
  CHECK(line.solid[(19u * 20u) * 64u + 24u] == 1);
  CHECK(line.solid[(21u * 20u) * 64u + 24u] == 1);
  const f64 by_line = flow_ratio(line, 24, 20, 21, 8);
  const f64 by_cycles = flow_ratio(cycled, 24, 20, 21, 8);
  MESSAGE("the one-cell passage's flow over the free field's: line ", by_line, ", multigrid ",
          by_cycles, ", ", cycled.cycles, " cycles");
  CHECK(cycled.divergence_after < d.tolerance);
  CHECK(std::fabs(by_line - by_cycles) < 1.0 / k_response_steps);
}

// **The same bytes twice and on any thread** (AGENTS.md: a result never depends on the thread
// count): a solve is one thread's fixed order, so four at once are four copies of one. Its bytes
// are printed as a hash for the three toolchains to be compared by, and not pinned until they were.
TEST_CASE("wind_field: a multigrid build is the same bytes twice and on four threads at once") {
  const Box boxes[3] = {{30.0, 40.0, 8.0, 8.0, 16.0},
                        {62.0, 28.0, 12.0, 5.0, 24.0, det::cos(0.5), det::sin(0.5)},
                        {58.0, 66.0, 6.0, 14.0, 10.0, det::cos(-0.3), det::sin(-0.3)}};
  BlockDesc d;  // the golden's grid (wind_field_tests.cpp), by the other solve
  d.boxes = boxes;
  d.box_count = 3;
  d.nx = 40;
  d.ny = 12;
  d.nz = 40;
  d.cell_m = 2.5;
  d.cell_y_m = 2.0;
  d.origin_x = 12.0;
  d.origin_z = -18.0;
  d.sector = 3;
  d.z0_m = 0.5;
  d.multigrid = true;
  BlockField first, second;
  REQUIRE(build_block_field(d, first));
  REQUIRE(build_block_field(d, second));
  CHECK(same_faces(first, second));
  BlockField at_once[4];
  bool built[4] = {};
  {
    std::thread threads[4];
    for (u32 t = 0; t < 4; ++t)
      threads[t] = std::thread([&, t] { built[t] = build_block_field(d, at_once[t]); });
    for (std::thread& t : threads)
      t.join();
  }
  for (u32 t = 0; t < 4; ++t) {
    INFO("thread ", t);
    REQUIRE(built[t]);
    CHECK(same_faces(first, at_once[t]));
    CHECK(at_once[t].cycles == first.cycles);
  }
  u64 hash = 0xcbf29ce484222325ull;  // FNV-1a over the faces' bytes and the cycles
  const auto mix = [&hash](const void* data, size_t bytes) {
    const u8* p = static_cast<const u8*>(data);
    for (size_t n = 0; n < bytes; ++n)
      hash = (hash ^ p[n]) * 0x100000001b3ull;
  };
  mix(first.u.data(), first.u.size() * sizeof(f64));
  mix(first.v.data(), first.v.size() * sizeof(f64));
  mix(first.w.data(), first.w.size() * sizeof(f64));
  mix(&first.cycles, sizeof(first.cycles));
  MESSAGE("multigrid golden, printed and not pinned: ", first.cycles, " cycles, faces ", hash);
}

// **A stop is answered before the next smoothing of any level** (wind_field.md, "What a load waits
// for"): 24 cells across are four coarser grids and a last one of one column, so the fourth asking
// is on the third of them, with the build's own grid smoothed once (two sweeps) and no cycle whole.
TEST_CASE("wind_field: a stop asked on a coarser grid gives the multigrid build up there") {
  const Box block[1] = {Box{48.0, 48.0, 6.0, 6.0, 12.0, 1.0, 0.0}};
  BlockDesc d;
  d.boxes = block;
  d.box_count = 1;
  d.nx = 24;
  d.ny = 12;
  d.nz = 24;
  d.cell_m = 4.0;
  d.cell_y_m = 2.0;
  d.z0_m = 0.5;
  d.multigrid = true;
  BlockField whole;
  REQUIRE(build_block_field(d, whole));
  CHECK(whole.cycles > 0u);
  StopAfter stop;
  stop.after = 3;
  d.stop = &stop_after;
  d.stop_context = &stop;
  BlockField stopped;
  std::string error;
  CHECK_FALSE(build_block_field(d, stopped, &error));
  CHECK(error == "the build was stopped");
  CHECK(stop.calls == 4u);
  CHECK(stopped.iterations == 2u);
  CHECK(stopped.cycles == 0u);
  CHECK(stopped.cell_sweeps > u64{24} * 12u * 24u * 2u);
}

// **Every shape of grid**: one column, one row, odd sizes whose last coarse cell is a single fine
// one, a plan long one way. Each converges to the line solve's field; the open field, whose
// divergence is nothing, takes one smoothing, no cycle, and is the same bytes; and the ceiling on
// the sweeps is the desc's.
TEST_CASE("wind_field: a multigrid build takes grids of any shape, the open field and a ceiling") {
  const u32 grids[6][3] = {{1, 8, 1}, {2, 6, 9}, {7, 5, 3}, {33, 9, 17}, {1, 6, 40}, {50, 6, 5}};
  for (const auto& g : grids) {
    INFO("grid ", g[0], " x ", g[1], " x ", g[2]);
    BlockDesc d;
    d.nx = g[0];
    d.ny = g[1];
    d.nz = g[2];
    d.cell_m = 4.0;
    d.cell_y_m = 2.0;
    d.z0_m = 0.5;
    BlockField open_line, open_cycled;
    REQUIRE(build_block_field(d, open_line));
    d.multigrid = true;
    REQUIRE(build_block_field(d, open_cycled));
    CHECK(open_cycled.iterations == 2u);
    CHECK(open_cycled.cycles == 0u);
    CHECK(same_faces(open_line, open_cycled));
    // A block over the middle cell, 4 m high (two of the layers).
    const Box box{2.0 + 4.0 * static_cast<f64>(g[0] / 2), 2.0 + 4.0 * static_cast<f64>(g[2] / 2),
                  2.0, 2.0, 4.0};
    d.boxes = &box;
    d.box_count = 1;
    BlockField cycled, line;
    REQUIRE(build_block_field(d, cycled));
    d.multigrid = false;
    REQUIRE(build_block_field(d, line));
    const Apart apart = compare(line, cycled);
    MESSAGE(g[0], " x ", g[1], " x ", g[2], ": ", cycled.cycles, " cycles, divergence ",
            cycled.divergence_before, " to ", cycled.divergence_after);
    CHECK(cycled.divergence_after < d.tolerance);
    CHECK(apart.solid == 0u);
    CHECK(apart.beyond == 0u);
  }
  const Block block;
  BlockDesc d = block.desc(48, 30, 48);
  d.multigrid = true;
  // Out of sweeps and still shrinking is a field, by either way out of the solve: after a whole
  // cycle (4), and after the next one's first smoothing (6).
  for (const u32 ceiling : {4u, 6u}) {
    INFO("a ceiling of ", ceiling);
    d.max_iterations = ceiling;
    BlockField capped;
    REQUIRE(build_block_field(d, capped));
    CHECK(capped.iterations == ceiling);
    CHECK(capped.cycles == 1u);
    CHECK(capped.divergence_after > d.tolerance);
    CHECK(capped.divergence_after < capped.divergence_before);
  }
}

// **At the ceiling, a residual over the first one read is a divergence, and one under it is not**
// (wind_field.md, "The solve by multigrid"). Two cells side by side whose factor is known by hand:
// each reads the other through a coupling of 1 and its mask opens its top alone, a weight of `top`,
// so with p = 1 / top a sweep multiplies the error by p^2 and a cycle by p^7 (p + (p^2 - 1) / 2).
// (A mask no build makes, the rule `multigrid::System` states broken on purpose: it is what gives a
// growth of a chosen size.) At 0.999 that is 1.009 a cycle, 2.5 times in a hundred cycles and
// nowhere near an infinity; at 2 the error shrinks. Each by both ways out: 4 n sweeps end on the
// last look, 4 n + 2 on the loop's own read. `build_block_field` refuses the one answer and keeps
// the other: the case below, and the ceiling's above.
TEST_CASE("wind_field: a multigrid that grows slowly to its ceiling has diverged") {
  const auto end_of = [](f64 top, f64 divergence, u32 max_sweeps) {
    const multigrid::Layout at = multigrid::layout_of(2, 1, 1);
    Vector<u8> faces;
    Vector<f64> div0, lambda;
    faces.resize(at.entries, u8{0});
    div0.resize(at.entries, 0.0);
    lambda.resize(at.entries, 0.0);
    for (u32 i = 0; i < at.nx; ++i) {
      faces[at.origin + i] = u8{8};  // the top (bit 3)
      div0[at.origin + i] = divergence;
    }
    multigrid::System system;
    system.at = at;
    system.cx = 1.0;
    system.cy = top;
    system.cell_m = 1.0;
    system.faces = faces.data();
    system.div0 = div0.data();
    system.lambda = lambda.data();
    multigrid::Limits limits;
    limits.tolerance = 0.0;  // never met, so every solve here goes to its ceiling
    limits.max_sweeps = max_sweeps;
    return multigrid::solve(system, limits).end;
  };
  CHECK(end_of(0.999, 0.1, 400) == multigrid::End::diverged);
  CHECK(end_of(0.999, 0.1, 402) == multigrid::End::diverged);
  CHECK(end_of(2.0, 0.1, 4) == multigrid::End::ceiling);
  CHECK(end_of(2.0, 0.1, 6) == multigrid::End::ceiling);
  // The first read is the last one too, and a field with nothing to take away: neither has grown.
  CHECK(end_of(0.999, 0.1, 2) == multigrid::End::ceiling);
  CHECK(end_of(2.0, 0.0, 400) == multigrid::End::ceiling);
}

// **A solve that diverges says so** (wind_field.md, "The solve by multigrid"), and is never handed
// on as converged: the largest residual is found by a comparison, which a NaN passes under. The
// solve is asked directly with an open field whose divergence is a NaN in one cell; then with one
// so large (1e300) that it is finite in the build's own grid and not in the coarser levels' f32,
// so that the first cycle itself makes the field no number, met by the next cycle's residual and,
// with the ceiling at that one cycle, by the last look past it. Then the build: a modulus whose
// square is no finite number passes the desc's checks, and the build refuses with the reason.
TEST_CASE("wind_field: a multigrid that diverges is refused and never called converged") {
  const multigrid::Layout at = multigrid::layout_of(8, 4, 8);
  const auto end_of = [&at](f64 everywhere, f64 in_one, u32 max_sweeps) {
    Vector<u8> faces;
    Vector<f64> div0, lambda;
    faces.resize(at.entries, u8{0});
    div0.resize(at.entries, 0.0);
    lambda.resize(at.entries, 0.0);
    for (u32 k = 0; k < at.nz; ++k)
      for (u32 j = 0; j < at.ny; ++j)
        for (u32 i = 0; i < at.nx; ++i) {
          const u32 c = at.origin + k * at.plane + j * at.row + i;
          faces[c] = j == 0 ? u8{59} : u8{63};  // every side open but the ground's (bit 2)
          div0[c] = everywhere;
        }
    div0[at.origin + 3 * at.plane + at.row + 3] = in_one;
    multigrid::System system;
    system.at = at;
    system.cx = 1.0;
    system.cy = 1.0;
    system.cell_m = 1.0;
    system.faces = faces.data();
    system.div0 = div0.data();
    system.lambda = lambda.data();
    multigrid::Limits limits;
    limits.tolerance = 1.0e-4;
    limits.max_sweeps = max_sweeps;
    return multigrid::solve(system, limits).end;
  };
  CHECK(end_of(0.1, 0.2, 400) == multigrid::End::converged);
  CHECK(end_of(0.1, std::numeric_limits<f64>::quiet_NaN(), 400) == multigrid::End::diverged);
  CHECK(end_of(0.1, 1.0e300, 400) == multigrid::End::diverged);
  CHECK(end_of(0.1, 1.0e300, 4) == multigrid::End::diverged);

  const Block block;
  BlockDesc d = block.desc(24, 12, 24);
  d.multigrid = true;
  d.alpha_h = 1.0e200;
  BlockField f;
  std::string error;
  CHECK_FALSE(build_block_field(d, f, &error));
  CHECK(error == "the multigrid solve diverged");
}

// **What a build holds a cell** (wind_field.md, "What a multigrid holds"): the renderer's runners
// are counted against their budget at 52 bytes a cell for the line solve and 60 for this one, so
// the count from the arrays is held under both on a city's grids; and by hand on one cell. By line:
// six faces, the gusts, lambda, div0 and the two scratch doubles (11 doubles) and two bytes, 90. By
// multigrid: the field's 57 bytes, 18 padded cells of 17 bytes, three scratch rows of 16 and one
// coarser level's 18 padded cells of 20, 771. This case holds the count, not the allocation: what
// ties the multigrid's own arrays to the count is the assert at the end of `multigrid::solve`'s
// set-up, checked in a debug build only, and nothing ties the line solve's.
TEST_CASE("wind_field: a build's bytes a cell are the figures the runners' budget counts by") {
  CHECK(build_bytes(1, 1, 1, false) == 90u);
  CHECK(build_bytes(1, 1, 1, true) == 771u);
  const u32 grids[3][3] = {{230, 62, 230}, {100, 60, 100}, {100, 40, 100}};
  for (const auto& g : grids) {
    const u64 cells = u64{g[0]} * g[1] * g[2];
    const u64 line = build_bytes(g[0], g[1], g[2], false);
    const u64 cycled = build_bytes(g[0], g[1], g[2], true);
    MESSAGE(g[0], " x ", g[1], " x ", g[2], ": ",
            static_cast<f64>(line) / static_cast<f64>(cells), " bytes a cell by line, ",
            static_cast<f64>(cycled) / static_cast<f64>(cells), " by multigrid");
    CHECK(line <= 52u * cells);
    CHECK(cycled <= 60u * cells);
    CHECK(cycled > line);
  }
}

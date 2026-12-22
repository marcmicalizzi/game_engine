// G299, stage 1: where a tussock's crowns stand (docs/experiments/sward-crowns-grounding.md,
// sections 3.2 and 3.7). The corner tiles' pattern as a pure function, read over fields of cells
// coloured here by a hash of their own (the placement's colours are a later stage), and the solve
// reading it. A recipe that names no pattern draws the lattice it drew, to the bit.
//
// One tile set holds few distinct crowns (on the tall tussock about two in each of two corner
// patterns, one in four of eight seams and one or two in each of sixteen crosses), so a statistic
// of one field is a sum over a handful of positions and varies from set to set as a sum of random
// phases does. The cases therefore read many sets, each from its own seed, and their bounds are
// derived from that spread beside each one.
#include <core/hash/hash.h>
#include <core/schema/json_reflect.h>
#include <domain/flora/flora.h>
#include <domain/flora/sward.h>

#include <doctest/doctest.h>
#include <test_paths.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using namespace engine;

namespace {

flora::Sward recipe(const char* file) {
  const std::string dir = test::data_path(ENGINE_SOURCE_DIR "/content/test-scenes/meadow",
                                          "content/test-scenes/meadow");
  const std::string path = dir + "/" + file;
  std::ifstream in(path, std::ios::binary);
  REQUIRE_MESSAGE(in.good(), path);
  std::stringstream text;
  text << in.rdbuf();
  flora::FloraFile parsed;
  std::string error;
  REQUIRE_MESSAGE(flora::read_flora_file(text.str(), parsed, error), error);
  REQUIRE(parsed.species == "sward");
  return parsed.sward;
}

// The two tussock recipes of the meadow fixture: tufted hair-grass at 0.5 m (4 crowns a square
// metre, d 0.30 m) and mat-grass at 0.25 m (16, d 0.125 m), each as a corner tile.
constexpr const char* k_tussocks[] = {"tall-tussock.flora.json", "short-tussock.flora.json"};

flora::Sward corner_recipe(const char* file, u64 seed) {
  flora::Sward p = recipe(file);
  p.crown_pattern = flora::CrownPattern::corners;
  p.seed = seed;
  p.fit_lods = false;
  return p;
}

struct TileSet {
  Vector<flora::SwardCrown> own[flora::k_sward_crown_tiles];
  flora::SwardCrownReport report[flora::k_sward_crown_tiles];
};
void tiles_of(flora::Sward p, TileSet& set) {
  for (u32 t = 0; t < flora::k_sward_crown_tiles; ++t) {
    p.crown_corners = t;
    std::string error;
    REQUIRE_MESSAGE(flora::sward_crown_centres(p, set.own[t], &set.report[t], nullptr, &error),
                    error);
  }
}

// The test's own colouring of the vertices (the placement's is a later stage): a bit of a hash of
// the vertex, and a cell's tile from its four corners, c00 + 2 c10 + 4 c01 + 8 c11.
u32 colour_at(u64 seed, i64 x, i64 z) {
  return static_cast<u32>(
             hash_combine(hash_combine(seed, static_cast<u64>(x)), static_cast<u64>(z)) >> 17) &
         1u;
}
u32 tile_at(u64 seed, i64 x, i64 z) {
  return colour_at(seed, x, z) + 2 * colour_at(seed, x + 1, z) + 4 * colour_at(seed, x, z + 1) +
         8 * colour_at(seed, x + 1, z + 1);
}

struct Pt {
  f64 x = 0, z = 0;
};
// A field of n x n cells of side `cell`, crowns in field metres, each cell's crowns contiguous
// from first[cell index].
struct Field {
  u32 n = 0;
  f64 cell = 1;
  Vector<Pt> crowns;
  Vector<flora::SwardCrownRegion> region;  // each crown's
  Vector<u32> first;                       // n * n + 1 entries
};
void corner_field(const TileSet& set, u64 colour_seed, u32 n, f64 cell, Field& f) {
  f = {};
  f.n = n;
  f.cell = cell;
  for (u32 cz = 0; cz < n; ++cz)
    for (u32 cx = 0; cx < n; ++cx) {
      f.first.push_back(f.crowns.size());
      for (const auto& c : set.own[tile_at(colour_seed, cx, cz)]) {
        f.crowns.push_back(Pt{cell * (cx + .5) + c.x, cell * (cz + .5) + c.z});
        f.region.push_back(c.region);
      }
    }
  f.first.push_back(f.crowns.size());
}
// Today's placement of a lattice recipe, for the state the cases tell apart: each cell one of
// eight variants on a quarter turn, both from the cell's hash (G257, G272).
void lattice_field(flora::Sward p, u64 colour_seed, u32 n, Field& f) {
  Vector<flora::SwardCrown> variant[8];
  for (u32 v = 0; v < 8; ++v) {
    p.variant = v;
    REQUIRE(flora::sward_crown_centres(p, variant[v]));
  }
  const f64 cell = static_cast<f64>(p.cell_m);
  f = {};
  f.n = n;
  f.cell = cell;
  for (u32 cz = 0; cz < n; ++cz)
    for (u32 cx = 0; cx < n; ++cx) {
      f.first.push_back(f.crowns.size());
      const u64 h = hash_combine(hash_combine(colour_seed ^ 0x5eedull, cx), cz);
      const u32 turn = static_cast<u32>(h >> 3) & 3u;
      for (const auto& c : variant[(h >> 7) % 8]) {
        const f64 x = turn == 0 ? c.x : turn == 1 ? -c.z : turn == 2 ? -c.x : c.z;
        const f64 z = turn == 0 ? c.z : turn == 1 ? c.x : turn == 2 ? -c.z : -c.x;
        f.crowns.push_back(Pt{cell * (cx + .5) + x, cell * (cz + .5) + z});
        f.region.push_back(flora::SwardCrownRegion::lattice);
      }
    }
  f.first.push_back(f.crowns.size());
}
// The squared magnitude of the mean of exp(i k.x) over the crowns, k = 2 pi (kx, kz) per metre:
// 1 for a perfect lattice at its own wavenumber, about 1/N for N random points.
f64 structure_factor(const Field& f, f64 kx, f64 kz) {
  f64 re = 0, im = 0;
  for (const Pt& c : f.crowns) {
    const f64 phase = 2 * 3.14159265358979323846 * (kx * c.x + kz * c.z);
    re += std::cos(phase);
    im += std::sin(phase);
  }
  const f64 n = static_cast<f64>(f.crowns.size());
  return (re * re + im * im) / (n * n);
}
// Calls `visit(a, b, distance squared)` for every pair of crowns within `reach` (at most two
// cells) whose first crown stands in a cell at least `margin` cells from the field's edge.
template <class Visit>
void pairs_within(const Field& f, f64 reach, u32 margin, const Visit& visit) {
  const i64 span = static_cast<i64>(reach / f.cell) + 1;
  for (u32 cz = margin; cz + margin < f.n; ++cz)
    for (u32 cx = margin; cx + margin < f.n; ++cx)
      for (u32 a = f.first[cz * f.n + cx]; a < f.first[cz * f.n + cx + 1]; ++a)
        for (i64 dz = -span; dz <= span; ++dz)
          for (i64 dx = -span; dx <= span; ++dx) {
            const i64 nx = static_cast<i64>(cx) + dx, nz = static_cast<i64>(cz) + dz;
            if (nx < 0 || nz < 0 || nx >= static_cast<i64>(f.n) || nz >= static_cast<i64>(f.n))
              continue;
            const u32 other = static_cast<u32>(nz) * f.n + static_cast<u32>(nx);
            for (u32 b = f.first[other]; b < f.first[other + 1]; ++b) {
              if (b == a) continue;
              const f64 ex = f.crowns[a].x - f.crowns[b].x, ez = f.crowns[a].z - f.crowns[b].z;
              const f64 q = ex * ex + ez * ez;
              if (q <= reach * reach) visit(a, b, q);
            }
          }
}

}  // namespace

TEST_CASE(
    "sward crowns: a corner-tiled field is regular within a crown's reach and repeats only "
    "at the cell's vectors (G299)") {
  // Per recipe: the sets read, the field's side, and the lattice's pitch (its old wavenumbers).
  struct Read {
    const char* file;
    u32 sets, side;
    f64 pitch;
  };
  const Read reads[] = {{k_tussocks[0], 32, 32, .5}, {k_tussocks[1], 8, 24, .25}};
  for (const Read& read : reads) {
    INFO(std::string(read.file));
    const flora::Sward base = corner_recipe(read.file, 1);
    const f64 d = flora::sward_crown_inhibition_m(base);
    const f64 cell = static_cast<f64>(base.cell_m);
    // g(r) in 0.1 m bins from 1.5 d to 1.5 m, pooled over the sets; the crowns counted from are
    // those two cells or more inside the field, whose 1.5 m disc lies in it.
    constexpr u32 k_bins = 16;
    const f64 r0 = 1.5 * d, reach = 1.5;
    f64 pairs[k_bins] = {};
    f64 expected[k_bins] = {};
    f64 nearest_sq = 1e30, s_corners = 0, s_lattice = 0, s_cell = 0, s_cell_lattice = 0;
    // Exact twins, the same crown repeated at a whole vector of the cells: per region of the crown
    // counted from (corner, seam, cross), at r = cell and at r = sqrt 2 cell.
    f64 twins_axis[3] = {}, twins_diagonal[3] = {}, counted_in[3] = {};
    for (u32 set_index = 0; set_index < read.sets; ++set_index) {
      TileSet set;
      tiles_of(corner_recipe(read.file, 1000 + set_index), set);
      Field f;
      corner_field(set, 77 + set_index, read.side, cell, f);
      pairs_within(f, d * 1.01, 0, [&](u32, u32, f64 q) { nearest_sq = std::min(nearest_sq, q); });
      const f64 density = static_cast<f64>(f.crowns.size()) / (read.side * read.side * cell * cell);
      u32 counted = 0;
      for (u32 cz = 2; cz + 2 < read.side; ++cz)
        for (u32 cx = 2; cx + 2 < read.side; ++cx)
          for (u32 a = f.first[cz * read.side + cx]; a < f.first[cz * read.side + cx + 1]; ++a) {
            ++counted;
            counted_in[static_cast<u32>(f.region[a])] += 1;
          }
      // A pair is a twin when its offset is a whole vector of cells to 1e-9 m; twins are kept out
      // of the bins, which then hold what the pattern is beside its repeats.
      const auto whole = [&](f64 e) { return std::abs(e - cell * std::round(e / cell)) < 1e-9; };
      pairs_within(f, reach, 2, [&](u32 a, u32 b, f64 q) {
        const f64 ex = f.crowns[a].x - f.crowns[b].x, ez = f.crowns[a].z - f.crowns[b].z;
        if (whole(ex) && whole(ez)) {
          const u32 region = static_cast<u32>(f.region[a]);
          if (std::abs(q - cell * cell) < 1e-9) twins_axis[region] += 1;
          if (std::abs(q - 2 * cell * cell) < 1e-9) twins_diagonal[region] += 1;
          return;
        }
        const f64 r = std::sqrt(q);
        if (r < r0) return;
        const u32 bin = static_cast<u32>((r - r0) / .1);
        if (bin < k_bins) pairs[bin] += 1;
      });
      for (u32 bin = 0; bin < k_bins; ++bin) {
        const f64 lo = r0 + .1 * bin, hi = std::min(reach, lo + .1);
        if (hi > lo)
          expected[bin] += counted * density * 3.14159265358979323846 * (hi * hi - lo * lo);
      }
      // The old lattice's wavenumbers, along x and along z.
      const f64 k = 1 / read.pitch;
      s_corners += structure_factor(f, k, 0) + structure_factor(f, 0, k);
      Field lattice;
      flora::Sward old = recipe(read.file);
      old.seed = 1000 + set_index;
      lattice_field(old, 77 + set_index, read.side, lattice);
      s_lattice += structure_factor(lattice, k, 0) + structure_factor(lattice, 0, k);
      // The cell's own wavenumbers, (1, 0), (0, 1) and (1, 1) a cell.
      const f64 q = 1 / cell;
      s_cell += structure_factor(f, q, 0) + structure_factor(f, 0, q) + structure_factor(f, q, q);
      s_cell_lattice += structure_factor(lattice, q, 0) + structure_factor(lattice, 0, q) +
                        structure_factor(lattice, q, q);
    }
    s_corners /= 2 * read.sets;
    s_lattice /= 2 * read.sets;
    s_cell /= 3 * read.sets;
    s_cell_lattice /= 3 * read.sets;
    // No two crowns nearer than d anywhere in any field, across every cell's edges: exact in each
    // tile's frame, and the field's translation by whole cells rounds by under 1e-15 m.
    CHECK(nearest_sq >= d * d * (1 - 1e-12));
    // The structure factor at the old pitch: a lattice keeps (sin kj / kj)^2 of a perfect one's
    // peak, 0.55 on the tall tussock and 0.44 on the short (the grounding page, section 1). The
    // corner tiles keep, in expectation over sets, the corners' share of crowns over C N plus the
    // seams' and crosses' smaller shares: 0.078 on the tall and 0.025 on the short (section 3.6,
    // worked there), each set's value spread as an exponential of that mean, so the mean of
    // 2 x 32 sets has a deviation of 0.010 and of 2 x 8, 0.006. The bound, 0.15, is seven of those
    // over the tall tussock's expectation and under a third of either lattice's.
    MESSAGE("structure factor at the old pitch: corners " << s_corners << ", lattice "
                                                          << s_lattice);
    CHECK(s_corners < .15);
    CHECK(s_lattice > .3);  // the state the bound tells apart
    // At the cell's own wavenumbers the same sum over positions holds (section 3.6): the corners'
    // phases there are not uniform, but the level density cancels their mean against the
    // crosses', so the expectation is again about 0.078 and 0.025. The lattice reads about 0 there
    // (its 2 x 2 and 4 x 4 squares cancel at one cycle a cell). Same bound as the old pitch.
    MESSAGE("structure factor at the cell's wavenumbers: corners " << s_cell << ", lattice "
                                                                   << s_cell_lattice);
    CHECK(s_cell < .15);
    // The twins (section 3.9). Each of a crown's four neighbouring cells along the axes, and each
    // of its four along the diagonals, repeats it exactly when the key it was drawn from repeats
    // there: a corner pattern's colour with probability 1/2 (4/C = 2 twins at each distance), a
    // seam's two colours 1/4 (4/C^2 = 1), a cross's tile 1/16 (4/C^4 = 0.25). The colours are
    // independent hashes and every counted crown has all eight neighbours in the field, so each
    // region's mean is that rate to within a few hundredths over these sets (the short tussock's
    // 1,600 seam crowns, the fewest, spread 0.022); the bounds are 5 % of a corner's rate, a tenth
    // of a seam's and a fifth of a cross's.
    const f64 rate[3] = {2, 1, .25}, slack[3] = {.1, .1, .05};
    for (u32 region = 0; region < 3; ++region) {
      if (!(counted_in[region] > 0)) continue;
      const f64 axis = twins_axis[region] / counted_in[region];
      const f64 diagonal = twins_diagonal[region] / counted_in[region];
      INFO("region " << region << ": " << counted_in[region] << " crowns, twins at the cell "
                     << axis << ", at sqrt 2 cells " << diagonal);
      CHECK(std::abs(axis - rate[region]) <= slack[region]);
      CHECK(std::abs(diagonal - rate[region]) <= slack[region]);
    }
    // g(r) past 1.5 d with the twins left out: what the pattern is beside its repeats. A random
    // sequential fill at this cover (0.28 and 0.20 of the ground) keeps g within 0.1 of 1 from
    // 1.5 d; the sets' few positions add a spread of about 0.15 a set, 0.03 over 32; and in the
    // bins holding r = cell and sqrt 2 cell a twin's own exclusion disc keeps about 0.12 of the
    // pairs out (tall tussock, section 3.9). The bound, 0.25, covers their sum. With the twins in,
    // g there is 1 + T / (lambda 2 pi r 0.1) by section 3.9's T, printed for the record.
    for (u32 bin = 0; bin < k_bins; ++bin) {
      if (!(expected[bin] > 0)) continue;
      const f64 g = pairs[bin] / expected[bin];
      INFO("r from " << r0 + .1 * bin << " m: g without the twins " << g);
      CHECK(std::abs(g - 1) <= .25);
    }
    f64 twins = 0, all = 0;
    for (u32 region = 0; region < 3; ++region) {
      twins += twins_axis[region];
      all += counted_in[region];
    }
    MESSAGE("twins a crown at the cell: " << twins / all);
  }
}

TEST_CASE("sward crowns: neighbouring tiles agree at every edge (G299)") {
  // For every ordered pair of tiles that share an edge's two colours, along x and along z: the
  // crowns within d/2 of the shared edge, those each tile holds and those it knows its neighbour
  // holds, are the same crowns in both frames; and the two tiles' own crowns keep d across it.
  for (const char* file : k_tussocks) {
    for (u64 seed = 1; seed <= 4; ++seed) {
      INFO(std::string(file) << " seed " << seed);
      flora::Sward p = corner_recipe(file, seed);
      const f64 d = flora::sward_crown_inhibition_m(p), cell = static_cast<f64>(p.cell_m);
      constexpr u32 k_tiles = flora::k_sward_crown_tiles;
      Vector<flora::SwardCrown> own[k_tiles], known[k_tiles];
      for (u32 t = 0; t < flora::k_sward_crown_tiles; ++t) {
        p.crown_corners = t;
        REQUIRE(flora::sward_crown_centres(p, own[t], nullptr, &known[t]));
      }
      u32 compared = 0;
      for (u32 along = 0; along < 2; ++along)
        for (u32 t = 0; t < flora::k_sward_crown_tiles; ++t)
          for (u32 u = 0; u < flora::k_sward_crown_tiles; ++u) {
            // Along x the neighbour is at +x: its c00 and c01 are this tile's c10 and c11. Along
            // z it is at +z: its c00 and c10 are this tile's c01 and c11.
            const u32 near_first = along == 0 ? (t >> 1) & 1 : (t >> 2) & 1;
            const u32 their_second = along == 0 ? (u >> 2) & 1 : (u >> 1) & 1;
            const bool first_fits = (u & 1) == near_first;
            const bool second_fits = their_second == ((t >> 3) & 1);
            if (!first_fits || !second_fits) continue;
            const auto across = [&](const flora::SwardCrown& c) { return along == 0 ? c.x : c.z; };
            Vector<Pt> mine, theirs;
            for (const auto* list : {&own[t], &known[t]})
              for (const auto& c : *list)
                if (std::abs(across(c) - cell * .5) < d * .5) mine.push_back(Pt{c.x, c.z});
            for (const auto* list : {&own[u], &known[u]})
              for (const auto& c : *list)
                if (std::abs(across(c) + cell * .5) < d * .5)
                  theirs.push_back(along == 0 ? Pt{c.x + cell, c.z} : Pt{c.x, c.z + cell});
            REQUIRE(mine.size() == theirs.size());
            for (const Pt& a : mine) {
              bool found = false;
              for (const Pt& b : theirs)
                found = found || (std::abs(a.x - b.x) < 1e-12 && std::abs(a.z - b.z) < 1e-12);
              CHECK(found);
            }
            f64 closest_sq = 1e30;
            for (const auto& a : own[t])
              for (const auto& b : own[u]) {
                const f64 ex = a.x - (along == 0 ? b.x + cell : b.x);
                const f64 ez = a.z - (along == 0 ? b.z : b.z + cell);
                closest_sq = std::min(closest_sq, ex * ex + ez * ez);
              }
            CHECK(closest_sq >= d * d * (1 - 1e-12));
            ++compared;
          }
      CHECK(compared == 2u * 16u * 4u);
    }
  }
}

TEST_CASE("sward crowns: the density is level across the cell (G299)") {
  // Over many sets, every tile of each: the crowns a cell against the mean density; each region's
  // crowns against its area (the corners' (cell - d)^2, the bands' the rest); and the crowns binned
  // by x and by z at 0.1 m, each bin against the mean. Sets: 1024 on the tall tussock, 256 on the
  // short, so that the bins' spread over sets (each set a sum of few positions: about 5.5 % of a
  // bin over 256 sets on the tall, 3 % over 1024; 3 % on the short over 256) stays a fifth of the
  // bins' bound.
  struct Read {
    const char* file;
    u32 sets;
  };
  const Read reads[] = {{k_tussocks[0], 1024}, {k_tussocks[1], 256}};
  for (const Read& read : reads) {
    INFO(std::string(read.file));
    const flora::Sward base = corner_recipe(read.file, 1);
    const f64 d = flora::sward_crown_inhibition_m(base), cell = static_cast<f64>(base.cell_m);
    const f64 spacing = static_cast<f64>(base.tussock_spacing_m);
    const f64 lambda = 1 / (spacing * spacing);
    constexpr u32 k_bins = 10;
    f64 by_x[k_bins] = {}, by_z[k_bins] = {};
    f64 total = 0, corner = 0, banded = 0, seam = 0, carried = 0, short_of = 0;
    for (u32 set_index = 0; set_index < read.sets; ++set_index) {
      TileSet set;
      tiles_of(corner_recipe(read.file, 5000 + set_index), set);
      for (u32 t = 0; t < flora::k_sward_crown_tiles; ++t) {
        carried += set.report[t].carried;
        short_of += set.report[t].short_of;
        for (const auto& c : set.own[t]) {
          total += 1;
          corner += c.region == flora::SwardCrownRegion::corner ? 1 : 0;
          banded += c.region == flora::SwardCrownRegion::corner ? 0 : 1;
          seam += c.region == flora::SwardCrownRegion::seam ? 1 : 0;
          const u32 bx = std::min(k_bins - 1, static_cast<u32>((c.x / cell + .5) * k_bins));
          const u32 bz = std::min(k_bins - 1, static_cast<u32>((c.z / cell + .5) * k_bins));
          by_x[bx] += 1;
          by_z[bz] += 1;
        }
      }
    }
    const f64 cells = static_cast<f64>(read.sets) * flora::k_sward_crown_tiles;
    MESSAGE("crowns a cell " << total / cells << " of " << lambda * cell * cell << "; seams "
                             << seam / cells << ", carried " << carried / cells << ", short "
                             << short_of / cells);
    // The mean: each region's count is its expected one rounded by its stream, so the mean is
    // exact but for what a cross could not place. Over these sets its spread is under 0.3 %.
    CHECK(std::abs(total / cells / (lambda * cell * cell) - 1) < .02);
    // The corners' patterns hold their area's share and the bands theirs (seams and crosses
    // together: a seam's shortfall is its crosses' to make up).
    const f64 corner_area = (cell - d) * (cell - d);
    CHECK(std::abs(corner / cells / (lambda * corner_area) - 1) < .03);
    CHECK(std::abs(banded / cells / (lambda * (cell * cell - corner_area)) - 1) < .05);
    // The bins. A random sequential fill crowds the walls of the region it fills, and the bands'
    // own count is pushed off their edges by the corners' crowns beside them: estimated to move a
    // bin by up to about 15 %, read on the first run and the bound then set between it and the
    // failure. A cross left empty takes 60 % or more from the bins over the bands' middle (the
    // regions' counts above catch a seam's share, 30 % of a bin, more surely). Bound 25 %.
    const f64 mean = total / k_bins;
    for (u32 b = 0; b < k_bins; ++b) {
      INFO("bin " << b << ": x " << by_x[b] / mean << ", z " << by_z[b] / mean);
      CHECK(std::abs(by_x[b] / mean - 1) < .25);
      CHECK(std::abs(by_z[b] / mean - 1) < .25);
    }
  }
}

TEST_CASE("sward crowns: a recipe naming no pattern cooks its bytes (G299)") {
  // The five fields at their defaults are left out of the canonical text, so the key and every
  // derived byte of a recipe that names none are what they were; the lattice's crowns are the
  // solve's own (it reads them from `sward_crown_centres`), so its mesh is too. The forms' pins
  // (sward_forms_tests.cpp, sward_tests.cpp, determinism_tests.cpp) hold the rest, unchanged.
  for (const char* file : k_tussocks) {
    INFO(std::string(file));
    flora::FloraFile plain;
    plain.species = "sward";
    plain.sward = recipe(file);
    flora::FloraFile spelled = plain;
    spelled.sward.crown_pattern = flora::CrownPattern::lattice;
    spelled.sward.crown_inhibition_m = 0;
    spelled.sward.crown_clump_share = 0;
    spelled.sward.crown_clump_m = 0;
    spelled.sward.crown_corners = 0;
    const std::string text = flora::canonical_flora_json(plain);
    CHECK(text == flora::canonical_flora_json(spelled));
    for (const char* name : {"crown_pattern", "crown_inhibition_m", "crown_clump_share",
                             "crown_clump_m", "crown_corners"})
      CHECK(text.find(name) == std::string::npos);
    // And a corner recipe's text names its pattern, so it never shares a lattice recipe's key.
    flora::FloraFile cornered = plain;
    cornered.sward.crown_pattern = flora::CrownPattern::corners;
    CHECK(flora::canonical_flora_json(cornered).find("crown_pattern") != std::string::npos);
    // The lattice from `sward_crown_centres`: G137's count, each crown in its own square.
    const flora::Sward p = recipe(file);
    Vector<flora::SwardCrown> crowns;
    REQUIRE(flora::sward_crown_centres(p, crowns));
    const f64 cell = static_cast<f64>(p.cell_m), spacing = static_cast<f64>(p.tussock_spacing_m);
    const u32 side = static_cast<u32>(cell / spacing + .5);
    CHECK(crowns.size() == side * side);
    for (u32 k = 0; k < crowns.size(); ++k) {
      const u32 sx = static_cast<u32>((crowns[k].x + cell * .5) / (cell / side));
      const u32 sz = static_cast<u32>((crowns[k].z + cell * .5) / (cell / side));
      CHECK(sz * side + sx == k);
      CHECK(crowns[k].region == flora::SwardCrownRegion::lattice);
    }
  }
}

TEST_CASE("sward crowns: the pattern's fields roundtrip and are refused by name (G299)") {
  flora::Sward p = corner_recipe(k_tussocks[0], 7);
  p.crown_inhibition_m = .28f;
  p.crown_clump_share = .3f;
  p.crown_clump_m = .35f;
  p.crown_corners = 9;
  flora::Sward back;
  schema::ReadContext read;
  REQUIRE(schema::from_json(back, schema::to_json(p), read));
  CHECK(back == p);
  std::string error;
  CHECK(flora::sward_in_range(p, error));
  const auto refused = [](const flora::Sward& bad, const char* field) {
    std::string why;
    CHECK_FALSE(flora::sward_in_range(bad, why));
    INFO(why);
    CHECK(why.find(field) != std::string::npos);
  };
  flora::Sward bad = p;
  bad.tussock_spacing_m = 0;
  bad.crown_base_m = 0;
  bad.between_share = 0;
  refused(bad, "crown_pattern");  // a sod has no crowns to lay out
  bad = recipe(k_tussocks[0]);
  bad.crown_corners = 3;  // a lattice names no tile
  refused(bad, "crown_corners");
  bad = p;
  bad.crown_inhibition_m = .2f;  // under two clump radii (0.24)
  refused(bad, "crown_inhibition_m");
  bad = p;
  bad.crown_inhibition_m = .5f;  // the spacing, but over 0.4 of the ground: pi / 4
  refused(bad, "crown_inhibition_m");
  bad = p;
  bad.crown_inhibition_m = .33f;  // covers 0.34 of the ground, but over 0.32 of the 1 m cell
  refused(bad, "crown_inhibition_m");
  bad.crown_inhibition_m = .32f;  // at the cap: the seams' slivers take 0.0086 of the cell
  CHECK(flora::sward_in_range(bad, error));
  bad = p;
  bad.clump_radius_m = 0;  // d would be 0, and an offspring could stand on its parent
  bad.crown_inhibition_m = 0;
  bad.crown_clump_m = 0;
  refused(bad, "crown_pattern");
  bad = p;
  bad.crown_clump_share = .95f;
  refused(bad, "crown_clump_share");
  bad = p;
  bad.crown_clump_m = .2f;  // nearer than the inhibition
  refused(bad, "crown_clump_m");
  bad = p;
  bad.crown_corners = 16;
  refused(bad, "crown_corners");
  // With clumps asked, the hard core still holds and some crowns are offspring: over eight sets
  // of sixteen tiles at 0.3, about two in each set's corners and crosses (a region's first crown
  // is never one), so none at all is about e^-16.
  u32 offspring = 0;
  const f64 core_sq = 4 * static_cast<f64>(p.clump_radius_m) * static_cast<f64>(p.clump_radius_m);
  for (u64 seed = 7; seed < 15; ++seed) {
    p.seed = seed;
    for (u32 t = 0; t < flora::k_sward_crown_tiles; ++t) {
      p.crown_corners = t;
      Vector<flora::SwardCrown> crowns;
      REQUIRE(flora::sward_crown_centres(p, crowns));
      for (u32 i = 0; i < crowns.size(); ++i) {
        offspring += crowns[i].offspring ? 1u : 0u;
        for (u32 j = i + 1; j < crowns.size(); ++j) {
          const f64 ex = crowns[i].x - crowns[j].x, ez = crowns[i].z - crowns[j].z;
          CHECK(ex * ex + ez * ez >= core_sq * (1 - 1e-12));
        }
      }
    }
  }
  CHECK(offspring > 0u);
}

TEST_CASE("sward crowns: the tiles' crown centres have a cross-compiler pin (G299)") {
  // Every crown of the sixteen tiles of both tussock recipes at one seed, and of their lattices,
  // folded bit for bit. The construction compares squared distances and draws from integer
  // streams; no square root and no transcendental decide a crown, so every toolchain at either
  // baseline gives these bits. The pin is MSVC's (x64, v3), taken on the first run.
  constexpr u64 k_pin = 5509679331211496202ull;
  u64 bits = 0;
  for (const char* file : k_tussocks) {
    TileSet set;
    tiles_of(corner_recipe(file, 13702), set);
    for (u32 t = 0; t < flora::k_sward_crown_tiles; ++t)
      for (const auto& c : set.own[t]) {
        bits = hash_combine(bits, std::bit_cast<u64>(c.x));
        bits = hash_combine(bits, std::bit_cast<u64>(c.z));
      }
    Vector<flora::SwardCrown> lattice;
    REQUIRE(flora::sward_crown_centres(recipe(file), lattice));
    for (const auto& c : lattice) {
      bits = hash_combine(bits, std::bit_cast<u64>(c.x));
      bits = hash_combine(bits, std::bit_cast<u64>(c.z));
    }
  }
  MESSAGE("crown centres' fold: " << bits);
  CHECK(bits == k_pin);
}

TEST_CASE("sward crowns: a corner tile's leaves follow its crowns (G299)") {
  // Each of the sixteen tiles of the tall tussock solves, for each crown its pattern placed, the
  // leaves a crown holds at the mean density, and the lattice's turf; its leaves are drawn as the
  // lattice's are, so the leaf area a leaf is the lattice's within 2 % (about 640 leaves a tile,
  // sixteen tiles, a leaf's area spread by about 0.4 of its mean: the mean's own spread is under
  // 0.5 %). The turf's short leaves are left out here (`between_share` 0), since a tile of more
  // crowns holds a larger share of long leaves and its mean leaf would differ by that. Over a set
  // the mean crowns a cell is the density case's; so the leaves and the leaf area a square metre.
  const flora::Sward lattice = [] {
    flora::Sward p = recipe(k_tussocks[0]);
    p.fit_lods = false;
    p.between_share = 0;
    return p;
  }();
  assets::MeshData mesh;
  flora::TreeReport base;
  std::string error;
  REQUIRE_MESSAGE(flora::solve_sward(lattice, mesh, &base, &error, nullptr), error);
  const f64 base_area_a_leaf = static_cast<f64>(base.leaf_area_m2) / base.sprays;
  // The lattice recipe's count, as the solve forms it (`tussock_counts`).
  const u32 count = std::max(
      2u, static_cast<u32>(lattice.blades_m2 * static_cast<u32>(lattice.cell_m * lattice.cell_m) *
                           lattice.density));
  const u32 between =
      static_cast<u32>(static_cast<f64>(count) * static_cast<f64>(lattice.between_share));
  const f64 spacing = static_cast<f64>(lattice.tussock_spacing_m);
  const f64 cell = static_cast<f64>(lattice.cell_m);
  const u32 per_crown = std::max(
      1u,
      static_cast<u32>(static_cast<f64>(count - between) * spacing * spacing / (cell * cell) + .5));
  const f64 widen = flora::sward_drawn_width_scale(lattice);
  f64 area_a_leaf = 0;
  for (u32 t = 0; t < flora::k_sward_crown_tiles; ++t) {
    flora::Sward p = corner_recipe(k_tussocks[0], lattice.seed);
    p.between_share = 0;
    p.crown_corners = t;
    p.triangle_budget = 100000;  // a tile of many crowns is over the lattice's; the cook's to size
    Vector<flora::SwardCrown> crowns;
    REQUIRE(flora::sward_crown_centres(p, crowns));
    flora::TreeReport report;
    REQUIRE_MESSAGE(flora::solve_sward(p, mesh, &report, &error, nullptr), error);
    const u32 leaves = std::max(2u, crowns.size() * per_crown + between);
    u32 drawn = 0;  // G265's rule, as `sward_leaf_kept` keeps them
    for (u32 i = 0; i < leaves; ++i) {
      const bool kept =
          widen <= 1 || i == 0 ||
          std::floor(static_cast<f64>(i) / widen) != std::floor(static_cast<f64>(i - 1) / widen);
      drawn += kept ? 1u : 0u;
    }
    INFO("tile " << t << ": " << crowns.size() << " crowns");
    CHECK(report.sprays == drawn);
    area_a_leaf += static_cast<f64>(report.leaf_area_m2) / report.sprays;
  }
  area_a_leaf /= flora::k_sward_crown_tiles;
  MESSAGE("leaf area a leaf: corners " << area_a_leaf << ", lattice " << base_area_a_leaf);
  CHECK(std::abs(area_a_leaf / base_area_a_leaf - 1) < .02);
}

// ---- G263, a sod's rows (grass-sward.md, "Every row of a sod holds its share (G263)") -----------
namespace {
// A sod of `crowns` crowns, one leaf each: the leaves a patch solves are blades_m2 * density, both
// exact in f32 here (a sixteenth is), and 16 is the least blades_m2 a recipe may name.
flora::Sward sod_of(u32 crowns) {
  flora::Sward p = recipe("short-sod.flora.json");
  p.sliver = true;  // blades_m2 up to 32,768
  p.leaves_per_tiller = 1;
  p.tillers_per_clump = 1;
  p.blades_m2 = std::max(16u, crowns);
  p.density = crowns < 16 ? static_cast<f32>(crowns) / 16.0f : 1.0f;
  return p;
}
// The meadow's dense short sod (3 leaves by 4 tillers, 12 a crown) at a class's share of it.
flora::Sward dense_sod(f32 density) {
  flora::Sward p = recipe("short-sod.flora.json");
  p.sliver = true;
  p.blades_m2 = 16384;
  p.density = density;
  return p;
}
// The rows as the crowns' positions show them: a crown's row from its z over the rows' height, the
// crowns a row holds, and `astray`, the crowns that are not in their order's place: out of the
// rows' order, or not alone in their own share of their row's width.
struct SodRead {
  u32 crowns = 0;
  u32 side = 1;
  u32 rows = 1;
  u32 astray = 0;
  std::vector<u32> held;
};
SodRead read_sod(const flora::Sward& p, Vector<flora::SwardCrown>& at) {
  std::string error;
  REQUIRE_MESSAGE(flora::sward_sod_crowns(p, at, &error), error);
  SodRead s;
  s.crowns = at.size();
  while (s.side * s.side < s.crowns)
    ++s.side;
  s.rows = (s.crowns + s.side - 1) / s.side;
  s.held.assign(s.rows, 0u);
  const f64 cell = static_cast<f64>(p.cell_m);
  const auto row_of = [&](const flora::SwardCrown& c) {
    return static_cast<i64>(std::floor((c.z / cell + .5) * s.rows));
  };
  i64 before = 0;
  for (const auto& c : at) {
    const i64 row = row_of(c);
    if (row < before || row >= static_cast<i64>(s.rows)) {
      ++s.astray;
      continue;
    }
    before = row;
    ++s.held[static_cast<usize>(row)];
  }
  if (s.astray != 0) return s;
  u32 k = 0;
  for (const u32 n : s.held)
    for (u32 column = 0; column < n; ++column, ++k)
      s.astray += static_cast<i64>(std::floor((at[k].x / cell + .5) * n)) != column ? 1u : 0u;
  return s;
}
}  // namespace

TEST_CASE("sward crowns: every row of a sod holds its share, whatever the count (G263)") {
  // Every count from 2 to 256 (all the shapes a side of up to 16 gives), the counts round the
  // meadow's full class (36 * 37 to 38 * 37) and the most a square metre may hold. The bounds are
  // the layout's own: with C crowns in R rows, row r's first crown is floor(r C / R + 1/2), so a
  // row holds the floor or the ceiling of C / R, never more than the side, and the first and the
  // last within half a crown of C / R. In integers the last is |2 R n - 2 C| <= R.
  std::vector<u32> counts;
  for (u32 c = 2; c <= 256; ++c)
    counts.push_back(c);
  for (u32 c = 1332; c <= 1406; ++c)
    counts.push_back(c);
  counts.push_back(32768);
  Vector<flora::SwardCrown> at;
  for (const u32 c : counts) {
    INFO(c << " crowns");
    const SodRead s = read_sod(sod_of(c), at);
    REQUIRE(s.crowns == c);
    CHECK(s.astray == 0);
    u32 least = c, most = 0;
    for (const u32 n : s.held) {
      least = std::min(least, n);
      most = std::max(most, n);
    }
    CHECK(most - least <= 1);
    CHECK(least >= 1);
    CHECK(most <= s.side);
    for (const u32 n : {s.held.front(), s.held.back()}) {
      const i64 over = 2 * static_cast<i64>(s.rows) * n - 2 * static_cast<i64>(c);
      CHECK(std::abs(over) <= static_cast<i64>(s.rows));
    }
    // A count of whole rows is laid as it always was: every row the side, crown k in row k / side.
    if (c == s.rows * s.side) CHECK(least == s.side);
  }
}

TEST_CASE("sward crowns: the meadow's classes, row by row (G263)") {
  // Worked by hand from floor(r C / R + 1/2), and what the last row held when every row before it
  // was filled first: 34 of 37 in the dense class, 8 of 27 in its half and 1 of 7 in the short
  // sod's half. `usual` crowns a row, but `other` in the rows named.
  struct Class {
    u32 blades;
    f32 density;
    u32 leaves_per_tiller, tillers_per_clump;
    u32 crowns, rows, usual, other;
    std::vector<u32> others;
  };
  const std::vector<Class> classes = {
      {16384, 1.0f, 3, 4, 1366, 37, 37, 36, {6, 18, 30}},
      {16384, .75f, 3, 4, 1024, 32, 32, 32, {}},
      {16384, .5f, 3, 4, 683, 26, 26, 27, {1, 5, 9, 12, 16, 20, 24}},
      {16384, .25f, 3, 4, 342, 18, 19, 19, {}},
      {1024, 1.0f, 3, 4, 86, 9, 10, 9, {1, 3, 5, 7}},
      {1024, .5f, 3, 4, 43, 7, 6, 7, {3}},
      {1024, .25f, 3, 4, 22, 5, 4, 5, {1, 3}},
      {1024, .75f, 4, 4, 48, 7, 7, 6, {3}},
      {1024, .5f, 4, 4, 32, 6, 5, 6, {1, 4}},
      {192, .5f, 3, 4, 8, 3, 3, 2, {1}},
  };
  Vector<flora::SwardCrown> at;
  for (const Class& c : classes) {
    INFO(c.blades << " blades at " << c.density << ", " << c.crowns << " crowns");
    flora::Sward p = dense_sod(c.density);
    p.blades_m2 = c.blades;
    p.leaves_per_tiller = c.leaves_per_tiller;
    p.tillers_per_clump = c.tillers_per_clump;
    const SodRead s = read_sod(p, at);
    CHECK(s.crowns == c.crowns);
    CHECK(s.astray == 0);
    REQUIRE(s.rows == c.rows);
    for (u32 row = 0; row < c.rows; ++row) {
      INFO("row " << row);
      const bool other = std::find(c.others.begin(), c.others.end(), row) != c.others.end();
      CHECK(s.held[row] == (other ? c.other : c.usual));
    }
  }
}

TEST_CASE("sward crowns: a sod's four sides carry the field's density, whichever meet (G263)") {
  // A settled cell stands on a quarter turn its hash draws, so any two sides of the patch may meet
  // and the density at the joint is the mean of theirs: each side must carry the field's. Read over
  // 64 patches (four seeds, sixteen variants) of the dense class and of its half, in crowns.
  //  - The sides along the rows (z): the first row and the last, C / R crowns each at the field's
  //    density. What they hold is the layout's and not the draw's, within half a crown.
  //  - The sides across them (x), a strip 1 / side wide: a row of n crowns has its end crown in the
  //    strip with the chance n / side, so a patch has C / side there, the field's density exactly,
  //    with the variance sum (n / side)(1 - n / side). Held at five times the 64 patches' spread:
  //    0.5 % of the count in the dense class and 2 % in its half.
  // Filled row by row the last row's side read 0.92 of the field's in the dense class and 0.30 in
  // its half.
  constexpr u32 k_seeds = 4, k_variants = 16, k_patches = k_seeds * k_variants;
  for (const f32 density : {1.0f, .5f}) {
    INFO("density " << density);
    u32 left = 0, right = 0, bottom = 0, top = 0;
    f64 spread = 0, crowns = 0, side = 1, rows = 1;
    Vector<flora::SwardCrown> at;
    for (u32 seed = 0; seed < k_seeds; ++seed)
      for (u32 variant = 0; variant < k_variants; ++variant) {
        flora::Sward p = dense_sod(density);
        p.seed = 8801 + seed;
        p.variant = variant;
        const SodRead s = read_sod(p, at);
        REQUIRE(s.astray == 0);
        crowns = s.crowns;
        side = s.side;
        rows = s.rows;
        for (const u32 n : s.held)
          spread += n / side * (1 - n / side);
        for (const auto& c : at) {  // the cell is a metre
          left += (c.x + .5) * side < 1 ? 1u : 0u;
          right += (c.x + .5) * side >= side - 1 ? 1u : 0u;
          bottom += (c.z + .5) * rows < 1 ? 1u : 0u;
          top += (c.z + .5) * rows >= rows - 1 ? 1u : 0u;
        }
      }
    const f64 across = k_patches * crowns / side, along = k_patches * crowns / rows;
    MESSAGE("sides over the field's density: left " << left / across << ", right " << right / across
                                                    << ", bottom " << bottom / along << ", top "
                                                    << top / along);
    CHECK(std::abs(left - across) <= 5 * std::sqrt(spread));
    CHECK(std::abs(right - across) <= 5 * std::sqrt(spread));
    CHECK(std::abs(bottom - along) <= .5 * k_patches);
    CHECK(std::abs(top - along) <= .5 * k_patches);
  }
}

TEST_CASE("sward crowns: even rows draw no line at the rows' pitch (G263)") {
  // Rows that hold their share must not show as rows. The measure is the tussocks', N times the
  // squared magnitude of the mean of exp(i k.x): N for crowns on a line at the pitch, 1 for crowns
  // thrown at random. A crown is drawn anywhere in its box, so at one cycle a row (z) its phase is
  // uniform and the mean of the sum is zero; at `side` cycles a cell (x) it is zero in a full row,
  // and in a row of side - 1 the boxes' own phases go once round the circle and cancel. The
  // expectation is therefore at most 1, near exponential, and the mean of 64 patches spreads by an
  // eighth: under 2 is eight spreads, and an exponential mean of 64 passes it 3 times in 10^9.
  constexpr u32 k_seeds = 4, k_variants = 16, k_patches = k_seeds * k_variants;
  constexpr f64 k_turn = 2 * 3.14159265358979323846;
  for (const f32 density : {1.0f, .5f}) {
    INFO("density " << density);
    f64 at_columns = 0, at_rows = 0;
    Vector<flora::SwardCrown> at;
    for (u32 seed = 0; seed < k_seeds; ++seed)
      for (u32 variant = 0; variant < k_variants; ++variant) {
        flora::Sward p = dense_sod(density);
        p.seed = 8801 + seed;
        p.variant = variant;
        const SodRead s = read_sod(p, at);
        f64 cx = 0, sx = 0, cz = 0, sz = 0;
        for (const auto& c : at) {
          cx += std::cos(k_turn * s.side * c.x);
          sx += std::sin(k_turn * s.side * c.x);
          cz += std::cos(k_turn * s.rows * c.z);
          sz += std::sin(k_turn * s.rows * c.z);
        }
        at_columns += (cx * cx + sx * sx) / s.crowns;
        at_rows += (cz * cz + sz * sz) / s.crowns;
      }
    MESSAGE("at the columns' pitch " << at_columns / k_patches << ", at the rows' "
                                     << at_rows / k_patches);
    CHECK(at_columns / k_patches < 2);
    CHECK(at_rows / k_patches < 2);
  }
}

TEST_CASE("sward crowns: the solve stands a sod's leaves at its crowns (G263)") {
  // With every tiller gathered (clumpiness 1) to a radius of nothing, a leaf's root is its crown's
  // centre to the bit, and no crown overhangs the cell to be moved in; at the species' own width
  // every leaf solved is drawn, so part i is leaf i. 256 leaves, 12 a crown: 22 crowns in rows of
  // 4 5 4 5 4, the last crown holding 4.
  flora::Sward p = recipe("short-sod.flora.json");
  p.density = .25f;
  p.clumpiness = 1;
  p.clump_radius_m = 0;
  p.species_width = true;
  p.fit_lods = false;
  Vector<flora::SwardCrown> at;
  std::string error;
  REQUIRE_MESSAGE(flora::sward_sod_crowns(p, at, &error), error);
  REQUIRE(at.size() == 22);
  assets::MeshData mesh;
  flora::TreeReport report;
  flora::Motion motion;
  REQUIRE_MESSAGE(flora::solve_sward(p, mesh, &report, &error, &motion), error);
  REQUIRE(report.sprays == 256);
  REQUIRE(motion.parts.size() >= 256);
  u32 astray = 0;
  for (u32 i = 0; i < 256; ++i) {
    const auto& root = motion.parts[i].pivot;
    const auto& crown = at[i / 12];
    astray += root.x != static_cast<f32>(crown.x) || root.z != static_cast<f32>(crown.z) ? 1u : 0u;
  }
  CHECK(astray == 0);
}

TEST_CASE("sward crowns: what a dense sod draws at every rung, its class and its half (G263)") {
  // The meadow's two dense recipes with one coarse blade a crown in each bake group it reaches: the
  // near leaves are a function of the leaf count, the coarse blades of where the crowns stand, so
  // moving crowns moves those by a few. The figures are printed for the page and none is pinned;
  // what is held is what the solve's own rule makes certain: an uncut sliver is one triangle, a
  // coarse blade is drawn by a near leaf of its own, and the report counts every rung.
  for (const char* file : {"tall-sod-crown.flora.json", "short-sod-habit.flora.json"})
    for (const f32 density : {1.0f, .5f}) {
      INFO(file << " at " << density);
      flora::Sward p = recipe(file);
      p.density = density;
      p.fit_lods = false;  // the fit moves widths and a cutoff, no count
      assets::MeshData mesh;
      flora::TreeLevels levels;
      flora::TreeReport report;
      std::string error;
      REQUIRE_MESSAGE(flora::solve_sward(p, mesh, &report, &error, nullptr, &levels), error);
      REQUIRE(levels.levels.size() == 2);
      const u32 leaves = levels.leaf_index_end / 3;
      const u32 coarse = static_cast<u32>(levels.levels[0].indices.size() / 3);
      const u32 cards = static_cast<u32>(levels.levels[1].indices.size() / 3);
      MESSAGE("triangles a patch, " << file << " at " << density << ": near " << leaves
                                    << ", coarse " << coarse << ", cards " << cards
                                    << ", all rungs " << report.triangles);
      CHECK(leaves == report.sprays);
      CHECK(coarse > 0);
      CHECK(coarse <= leaves);
      CHECK(report.triangles == leaves + coarse + cards);
    }
}

TEST_CASE("sward ground: a dense sod's four edges over its middle, over eight patches (G263)") {
  // What the patch's ground image shows of its end rows: the drawn leaves' cover from above in the
  // four texels along each side over the middle's, on two seeds and four variants, the mean and the
  // spread between the patches. One patch's band is four texels deep and its figure is that patch's
  // draw as much as its layout's; and the image wraps, so each side's band also holds the leaves
  // that overhang the opposite one. A reading for the page: no bound on it could be derived, so
  // none is set here. What the end rows hold in crowns, the four sides' case above holds exactly.
  constexpr u32 k_seeds = 2, k_variants = 4, k_patches = k_seeds * k_variants;
  constexpr u32 k_pixels = 256, k_band = 4, k_inset = 32;
  for (const f32 density : {1.0f, .5f}) {
    f64 sum[4]{}, squares[4]{};
    for (u32 seed = 0; seed < k_seeds; ++seed)
      for (u32 variant = 0; variant < k_variants; ++variant) {
        flora::Sward p = dense_sod(density);
        p.seed = 13703 + seed;  // the first is the ground image's own case's (sward_tests.cpp)
        p.variant = variant;
        p.triangle_budget = 22000;
        p.fit_lods = false;
        assets::MeshData mesh;
        flora::TreeLevels levels;
        std::string error;
        REQUIRE_MESSAGE(flora::solve_sward(p, mesh, nullptr, &error, nullptr, &levels), error);
        flora::BakedAtlas top;
        flora::bake_sward_ground(mesh, levels, p.cell_m, k_pixels, top);
        REQUIRE(top.colour.size() == static_cast<usize>(k_pixels) * k_pixels * 4);
        const auto cover = [&](u32 x, u32 y) {
          return static_cast<f64>(top.colour[(static_cast<usize>(y) * k_pixels + x) * 4 + 3]);
        };
        // Sides 0 and 1 are the first and last columns, 2 and 3 the first and last rows.
        f64 side[4]{}, middle[2]{};
        for (u32 along = 0; along < k_pixels; ++along) {
          for (u32 k = 0; k < k_band; ++k) {
            side[0] += cover(k, along);
            side[1] += cover(k_pixels - 1 - k, along);
            side[2] += cover(along, k);
            side[3] += cover(along, k_pixels - 1 - k);
          }
          for (u32 k = k_inset; k < k_pixels - k_inset; ++k) {
            middle[0] += cover(k, along);
            middle[1] += cover(along, k);
          }
        }
        for (u32 i = 0; i < 4; ++i) {
          REQUIRE(middle[i / 2] > 0);
          const f64 share = side[i] / k_band / (middle[i / 2] / (k_pixels - 2 * k_inset));
          sum[i] += share;
          squares[i] += share * share;
        }
      }
    const char* names[4] = {"first column", "last column", "first row", "last row"};
    for (u32 i = 0; i < 4; ++i) {
      const f64 mean = sum[i] / k_patches;
      const f64 variance = std::max(0.0, squares[i] / k_patches - mean * mean);
      MESSAGE("edge over middle at " << density << ", " << names[i] << ": mean " << mean
                                     << ", spread between patches "
                                     << std::sqrt(variance * k_patches / (k_patches - 1)));
    }
  }
}

TEST_CASE("sward crowns: a sod's crowns and a tussock's are each their own call's (G263)") {
  Vector<flora::SwardCrown> at;
  std::string error;
  for (const char* file : k_tussocks) {
    INFO(file);
    at.push_back({});
    CHECK_FALSE(flora::sward_sod_crowns(recipe(file), at, &error));
    CHECK(at.empty());
    CHECK(error.find("tussock") != std::string::npos);
  }
  flora::Sward sod = recipe("short-sod.flora.json");
  CHECK_FALSE(flora::sward_crown_centres(sod, at, nullptr, nullptr, &error));
  CHECK(at.empty());
  sod.leaves_per_tiller = 0;
  CHECK_FALSE(flora::sward_sod_crowns(sod, at, &error));
  CHECK(error.find("leaves_per_tiller") != std::string::npos);
}

// A highlight across the world's horizon (roadmap R539, stage 1a; highlight_horizon_reference.h,
// docs/experiments/highlight-horizon.md), with no device: the share of a specular lobe that comes
// from above the horizon, by the lobe summed and by each closed form that could stand for it. The
// one case holds what the derivations say and nothing else, and prints how far each form is from
// the sum, as the table the page wants (without -s, which prints every check that passes as well):
//
//   engine_gfx_tests --test-case="gfx: the share of a highlight above the horizon*"
#include "energy_fit.h"
#include "highlight_horizon_reference.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iomanip>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

using namespace engine;
namespace ref = engine::brdf_ref;
namespace horizon = engine::horizon_reference;

namespace {

constexpr double k_roughnesses[] = {0.2, 0.25, 0.3, 0.4, 0.5, 0.6, 0.8, 1.0};
constexpr double k_views[] = {0.05, 0.1, 0.2, 0.35, 0.5, 0.7, 0.95, 1.0};
// The lobe is the same on both sides of the view's plane, so half a turn of azimuths is all there
// are.
constexpr double k_azimuths[] = {0.0, 60.0, 120.0, 180.0};
constexpr double k_tilt_step = 15.0;

struct Up {
  double tilt = 0.0;
  double azimuth = 0.0;
};
// Facing up, eleven tilts at four azimuths, facing down. The two ends have no azimuth and are in
// once each.
std::vector<Up> all_ups() {
  std::vector<Up> ups;
  ups.push_back({0.0, 0.0});
  for (u32 i = 1; i < 12; ++i)
    for (const double azimuth : k_azimuths)
      ups.push_back({k_tilt_step * static_cast<double>(i), azimuth});
  ups.push_back({180.0, 0.0});
  return ups;
}

struct Form {
  const char* name;
  double (*share)(double alpha, double v, double a, double y);
};
constexpr Form k_forms[] = {
    {"the normal's cosine lobe (today)", horizon::horizon_normal},
    {"R458's direction", horizon::horizon_along},
    {"S", horizon::horizon_split},
    {"S, the surface's horizon guessed", horizon::horizon_split_own},
    {"the overlap", horizon::horizon_split_overlap},
    {"S to R458 by alpha", horizon::horizon_split_blended},
    {"S guessed, to R458 by alpha", horizon::horizon_split_own_blended},
    {"the overlap to R458 by alpha", horizon::horizon_split_overlap_blended},
    {"S widened about R458's direction", horizon::horizon_wide},
};

// The largest error, with its sign (the form less the sum), and the mean of its size.
struct Misses {
  double worst = 0.0;
  double sum = 0.0;
  u32 count = 0;
  bool add(double error) {
    sum += std::fabs(error);
    ++count;
    if (std::fabs(error) <= std::fabs(worst)) return false;
    worst = error;
    return true;
  }
  double mean() const { return count > 0 ? sum / static_cast<double>(count) : 0.0; }
};
struct Row {
  Misses metal;       // F0 1, the whole grid
  Misses metal_mid;   // F0 1, roughness 0.2 to 0.6
  Misses dielectric;  // F0 0.04, the whole grid
  double roughness = 0.0;
  double n_dot_v = 0.0;
  Up up;
};

std::string table(const std::vector<Row>& rows) {
  std::ostringstream out;
  out << std::fixed;
  out << "| Form | Largest | Where: roughness, n.v, tilt, azimuth | Mean | Largest, 0.2 to 0.6 | "
         "Mean, 0.2 to 0.6 | Largest, F0 0.04 | Mean, F0 0.04 |\n|---|---|---|---|---|---|---|---|";
  for (std::size_t f = 0; f < rows.size(); ++f) {
    const Row& row = rows[f];
    out << "\n| " << k_forms[f].name << std::setprecision(3) << " | " << std::showpos
        << row.metal.worst << std::noshowpos << " | " << std::setprecision(2) << row.roughness
        << ", " << row.n_dot_v << ", " << std::setprecision(0) << row.up.tilt << ", "
        << row.up.azimuth << std::setprecision(3) << " | " << row.metal.mean() << " | "
        << std::showpos << row.metal_mid.worst << std::noshowpos << " | " << row.metal_mid.mean()
        << " | " << std::showpos << row.dielectric.worst << std::noshowpos << " | "
        << row.dielectric.mean() << " |";
  }
  return out.str();
}

}  // namespace

TEST_CASE("gfx: the share of a highlight above the horizon by the lobe summed and by each form") {
  constexpr double k_f0s[] = {1.0, 0.04};
  const ref::Dvec3 normal{0.0, 0.0, 1.0};
  const std::vector<Up> ups = all_ups();
  std::vector<ref::Dvec3> directions;
  directions.reserve(ups.size());
  for (const Up& up : ups)
    directions.push_back(horizon::up_at(up.tilt, up.azimuth));

  std::vector<Row> rows(std::size(k_forms));
  double worst_albedo = 0.0;
  double worst_exact = 0.0;  // the limits a form is exact at
  double worst_lean = 0.0;
  for (const double roughness : k_roughnesses) {
    CAPTURE(roughness);
    const double alpha = ref::alpha_of(roughness);
    for (const double n_dot_v : k_views) {
      CAPTURE(n_dot_v);
      const horizon::LobeSums sums = horizon::sum_lobe(roughness, n_dot_v, directions);
      const ref::Dvec3 view{std::sqrt(1.0 - n_dot_v * n_dot_v), 0.0, n_dot_v};
      const ref::Dvec3 mirror{-view.x, 0.0, view.z};
      const ref::Dvec3 leaned = ref::highlight_direction(normal, view, n_dot_v, alpha);

      // The whole of the sum is the lobe's directional albedo, which energy_fit.h has already: by
      // the same half vectors over half the turn, so to the last few bits, and by its own coarser
      // grid, each within that page's bound on a grid.
      const energy_fit::Albedo same = energy_fit::integrate_albedo(
          roughness, n_dot_v, horizon::k_heights, horizon::k_turns / 2);
      const energy_fit::Albedo other = energy_fit::integrate_albedo(roughness, n_dot_v);
      for (const double f0 : k_f0s) {
        CAPTURE(f0);
        const double whole = sums.whole.at(f0);
        REQUIRE(whole > 0.0);
        CHECK(std::fabs(whole - energy_fit::dielectric_albedo(f0, same.e1, same.b)) < 1e-9);
        const double off = std::fabs(whole - energy_fit::dielectric_albedo(f0, other.e1, other.b));
        worst_albedo = std::max(worst_albedo, off);
        CHECK(off < 2.0 * energy_fit::k_integral_error);

        // Facing up, every light over the surface is over the horizon too, sample by sample; facing
        // down none is.
        REQUIRE(sums.above.front().at(f0) / whole == 1.0);
        REQUIRE(sums.above.back().at(f0) / whole == 0.0);
      }

      for (std::size_t k = 0; k < ups.size(); ++k) {
        const double a = directions[k].z;
        const double y = ref::dot(mirror, directions[k]);
        const horizon::Leaned d = horizon::lean(alpha, n_dot_v, a, y);
        worst_lean = std::max({worst_lean, std::fabs(d.up - ref::dot(leaned, directions[k])),
                               std::fabs(d.normal - leaned.z)});
        const double metal = sums.above[k].at(1.0) / sums.whole.at(1.0);
        const double dielectric = sums.above[k].at(0.04) / sums.whole.at(0.04);
        for (std::size_t f = 0; f < rows.size(); ++f) {
          Row& row = rows[f];
          const double share = k_forms[f].share(alpha, n_dot_v, a, y);
          REQUIRE(std::isfinite(share));
          if (row.metal.add(share - metal)) {
            row.roughness = roughness;
            row.n_dot_v = n_dot_v;
            row.up = ups[k];
          }
          if (roughness <= 0.6) row.metal_mid.add(share - metal);
          row.dielectric.add(share - dielectric);
        }
        if (roughness == 1.0) {
          // Every treatment of the rough end reaches the cosine lobe about the normal at alpha 1.
          const double cosine = 0.5 * (1.0 + a);
          for (const double end : {horizon::horizon_split_blended(alpha, n_dot_v, a, y),
                                   horizon::horizon_split_own_blended(alpha, n_dot_v, a, y),
                                   horizon::horizon_split_overlap_blended(alpha, n_dot_v, a, y),
                                   horizon::horizon_wide(alpha, n_dot_v, a, y)})
            worst_exact = std::max(worst_exact, std::fabs(end - cosine));
        }
      }
      // The two forms with the surface's own horizon in them have a level floor's 1 and a ceiling's
      // 0 at every alpha and view. S has neither, and is not asked.
      for (const auto form : {horizon::horizon_split_own, horizon::horizon_split_overlap}) {
        worst_exact = std::max(worst_exact, std::fabs(form(alpha, n_dot_v, 1.0, n_dot_v) - 1.0));
        worst_exact = std::max(worst_exact, std::fabs(form(alpha, n_dot_v, -1.0, -n_dot_v)));
      }
    }
  }
  // Closed forms at their exact limits, a dozen operations in double from numbers of order one.
  CHECK(worst_exact < 1e-12);
  CHECK(worst_lean < 1e-12);
  MESSAGE("the whole against energy_fit.h's own grid: at most " << worst_albedo);

  // **The sum against itself** at twice the grid both ways. Two things are left on a grid. A row
  // crosses a horizon between two samples, and up to half a step by it is counted on the wrong
  // side: `LobeSums::edge` adds that up from the weights at the crossings themselves. And across
  // the turns a row's share is smooth but at two places, one each side of the view's plane: where a
  // horizon only touches the rows, and, at a grazing view, where a row goes from ending almost at
  // the mirror to running the lobe's whole length, over a width of about n.v. Taken as a step, each
  // costs half a turn's step, so 1 / turns together, for rows of the lobe's mean weight. What the
  // two bounds leave out, the middle rule's error where all is smooth, is of the second order.
  const auto turns_error = [](u32 turns) { return 1.0 / static_cast<double>(turns); };
  double worst_change = 0.0;
  double worst_bound = 0.0;
  // And **S and the overlap against the lobe they are derived for**, over a grid of its own. A row
  // from the middle of the disc to its rim crosses each plane once, half a ring out at most, which
  // is 1/128 of the row for each of the two, with the turns' allowance as above.
  constexpr u32 k_rings = 64;
  const double disc_error =
      2.0 * 0.5 / static_cast<double>(k_rings) + turns_error(horizon::k_turns);
  double worst_split = 0.0;
  double worst_overlap = 0.0;
  for (const double roughness : {0.2, 0.5, 1.0}) {
    CAPTURE(roughness);
    const double alpha = ref::alpha_of(roughness);
    for (const double n_dot_v : {0.05, 0.35, 0.95}) {
      CAPTURE(n_dot_v);
      const horizon::LobeSums coarse = horizon::sum_lobe(roughness, n_dot_v, directions);
      const horizon::LobeSums fine = horizon::sum_lobe(
          roughness, n_dot_v, directions, 2 * horizon::k_heights, 2 * horizon::k_turns);
      const double across = std::sqrt(1.0 - n_dot_v * n_dot_v);
      for (std::size_t k = 0; k < ups.size(); ++k) {
        CAPTURE(ups[k].tilt);
        CAPTURE(ups[k].azimuth);
        for (const double f0 : k_f0s) {
          CAPTURE(f0);
          const double change = std::fabs(coarse.above[k].at(f0) / coarse.whole.at(f0) -
                                          fine.above[k].at(f0) / fine.whole.at(f0));
          const double bound = coarse.edge[k].at(f0) / coarse.whole.at(f0) +
                               fine.edge[k].at(f0) / fine.whole.at(f0) +
                               turns_error(horizon::k_turns) + turns_error(2 * horizon::k_turns);
          REQUIRE(change <= bound);
          worst_change = std::max(worst_change, change);
          worst_bound = std::max(worst_bound, bound);
        }
        const double a = directions[k].z;
        const double y = n_dot_v * directions[k].z - across * directions[k].x;
        const horizon::CosineShares lobe =
            horizon::sum_stretched_cosine(alpha, n_dot_v, directions[k], k_rings, horizon::k_turns);
        const double split = std::fabs(horizon::horizon_split(alpha, n_dot_v, a, y) - lobe.above);
        const double overlap = std::fabs(horizon::horizon_split_overlap(alpha, n_dot_v, a, y) *
                                             horizon::surface_share(alpha, n_dot_v) -
                                         lobe.both);
        REQUIRE(split <= disc_error);
        REQUIRE(overlap <= disc_error);
        worst_split = std::max(worst_split, split);
        worst_overlap = std::max(worst_overlap, overlap);
      }
    }
  }
  MESSAGE("the sum at 256 x 128 against 512 x 256: at most "
          << worst_change << " of the share, where the largest bound is " << worst_bound);
  MESSAGE("the stretched cosine lobe summed: S within " << worst_split << ", the overlap within "
                                                        << worst_overlap << ", of " << disc_error
                                                        << " allowed");

  // Equal radiances above and below are the albedo whatever the horizon, and a radiance on one side
  // is its share of it.
  for (const double tilt : {0.0, 45.0, 90.0, 180.0}) {
    const horizon::HorizonLight even = horizon::horizon_light(0.4, 0.35, tilt, 60.0, 0.6, 1.0, 1.0);
    const horizon::HorizonLight sky = horizon::horizon_light(0.4, 0.35, tilt, 60.0, 0.6, 1.0, 0.0);
    const energy_fit::Albedo whole = energy_fit::integrate_albedo(0.4, 0.35);
    CHECK(std::fabs(even.total - energy_fit::dielectric_albedo(0.6, whole.e1, whole.b)) <
          2.0 * energy_fit::k_integral_error);
    CHECK(std::fabs(sky.total - even.total * sky.sky_share) < 1e-12);
  }

  // What the form is chosen from. Each error is the form's sky share less the sum's.
  MESSAGE("the sky share of a highlight, each form less the lobe summed, over "
          << rows.front().metal.count << " points:\n"
          << table(rows));
}

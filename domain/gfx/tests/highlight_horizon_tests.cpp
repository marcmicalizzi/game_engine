// A highlight across the world's horizon (roadmap R539, stage 1a; highlight_horizon_reference.h,
// docs/experiments/highlight-horizon.md), with no device: the share of a specular lobe that comes
// from above the horizon, by the lobe summed and by each closed form that could stand for it. The
// one case holds what the derivations say, and of the form chosen its constants, its channel and
// what it costs; and it prints how far each form is from the sum at six F0s and from each of the
// sum's two parts, as the tables the page wants (without -s, which prints every check that passes
// as well):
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
#include <limits>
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
    // Refused: its clamp hides a wrong formula (`horizon_split_own`). It is here to show by how
    // much.
    {"refused: S, the surface's horizon guessed", horizon::horizon_split_own},
    {"the overlap", horizon::horizon_split_overlap},
    {"S to R458 by alpha", horizon::horizon_split_blended},
    {"refused: S guessed, to R458 by alpha", horizon::horizon_split_own_blended},
    {"the overlap to R458 by alpha", horizon::horizon_split_overlap_blended},
    {"S widened about R458's direction", horizon::horizon_wide},
    {"the overlap widened about R458's direction", horizon::horizon_wide_overlap},
};
constexpr std::size_t k_plain_count = std::size(k_forms);

// The forms that take the surface's F0, and the two weights of its Fresnel: the ones summed at the
// same point, which say what a form is worth with nothing else wrong, and the resolve's own fit.
struct FormByF0 {
  const char* name;
  double (*share)(double alpha, double v, double a, double y, double f0,
                  const horizon::Weights& summed, const horizon::Weights& fitted);
};
constexpr FormByF0 k_forms_by_f0[] = {
    {"candidate: the overlap, its width by F0",
     [](double alpha, double v, double a, double y, double f0, const horizon::Weights&,
        const horizon::Weights&) { return horizon::horizon_width_by_f0(alpha, v, a, y, f0); }},
    {"candidate: the overlap by the Fresnel split, the lobe's own weights",
     [](double alpha, double v, double a, double y, double f0, const horizon::Weights& summed,
        const horizon::Weights&) {
       return horizon::horizon_by_fresnel(alpha, v, a, y, f0, summed);
     }},
    {"candidate: the overlap by the Fresnel split, the resolve's weights",
     [](double alpha, double v, double a, double y, double f0, const horizon::Weights&,
        const horizon::Weights& fitted) {
       return horizon::horizon_by_fresnel(alpha, v, a, y, f0, fitted);
     }},
    // The form stage 1b builds (R539, 2026-12-27), behind its setting and off by default. It passes
    // the page's criterion in 22 of 24 cells and in its mirror part; in the other two, F0 0.08 and
    // 0.12 over roughness 0.8 and 1, it is behind the overlap widened (`behind_table`, and the
    // page). No ramp is moved for them.
    {"chosen: the overlap, widened by two ramps",
     [](double alpha, double v, double a, double y, double f0, const horizon::Weights&,
        const horizon::Weights&) { return horizon::horizon_two_ramps(alpha, v, a, y, f0); }},
};
constexpr std::size_t k_form_count = k_plain_count + std::size(k_forms_by_f0);

// The last of them and the two forms it goes between, for the tables that lay the three together.
constexpr std::size_t k_overlap = 4;
constexpr std::size_t k_widened = 9;
constexpr std::size_t k_two_ramps = k_form_count - 1;
static_assert(k_forms[k_overlap].share == horizon::horizon_split_overlap);
static_assert(k_forms[k_widened].share == horizon::horizon_wide_overlap);

// The form's three constants, as the page has them and stage 1b's shader is to. Every check of the
// ramps' ends below reads them from the header and moves with them, so they are held here: the F0
// ramp from 0.04 to 0.2, and the roughness ramp, 4 alpha, whole at an alpha of 0.25.
static_assert(horizon::k_dielectric_f0 == 0.04);
static_assert(horizon::k_whole_f0 == 0.2);
static_assert(horizon::k_whole_alpha == 0.25);

const char* name_of(std::size_t form) {
  return form < k_plain_count ? k_forms[form].name : k_forms_by_f0[form - k_plain_count].name;
}

// The engine's dielectric, two between it and the next, a gem's, a dark metal's, and white.
constexpr double k_f0s[] = {0.04, 0.08, 0.12, 0.2, 0.5, 1.0};
constexpr std::size_t k_f0_count = std::size(k_f0s);

// A coloured metal, copper's order of channels: one share by its largest, against each channel's
// own sum.
constexpr ref::Dvec3 k_metal{0.95, 0.64, 0.54};
constexpr double k_metal_f0s[] = {k_metal.x, k_metal.y, k_metal.z};

// A point of the grid.
struct Place {
  double roughness = 0.0;
  double n_dot_v = 0.0;
  Up up;
};

// The largest error, with its sign (the form less the sum) and its place, and the mean of its size.
struct Misses {
  double worst = 0.0;
  Place at;
  double sum = 0.0;
  u32 count = 0;
  void add(double error, const Place& place) {
    sum += std::fabs(error);
    ++count;
    if (std::fabs(error) <= std::fabs(worst)) return;
    worst = error;
    at = place;
  }
  double mean() const { return count > 0 ? sum / static_cast<double>(count) : 0.0; }
};
// A form at one F0.
struct Row {
  Misses all;    // the whole grid
  Misses mid;    // roughness 0.2 to 0.6
  Misses satin;  // of that, 0.2 to 0.3
  Misses dull;   // and 0.4 to 0.6
  Misses rough;  // what is over it, 0.8 and 1
  Misses level;  // a level floor, facing up, whose share is 1: the whole grid
  void add(double share, double truth, const Place& place) {
    all.add(share - truth, place);
    if (place.roughness <= 0.6) {
      mid.add(share - truth, place);
      (place.roughness <= 0.3 ? satin : dull).add(share - truth, place);
    } else {
      rough.add(share - truth, place);
    }
    if (place.up.tilt == 0.0) level.add(share - 1.0, place);  // the sum's is 1 there, exactly
  }
  // A floor that is out by rounding alone is right everywhere.
  bool keeps_a_floor() const { return std::fabs(level.worst) < 1e-12; }
};

// A closed form against one part of the sum alone, the scale's lobe or the bias's. A part returns
// next to nothing at some points (the bias at roughness 0.2, n.v 0.95) and its share there is
// worth as little, so two means weigh each point by what the part returns.
struct PartRow {
  Misses all;
  Misses mid;
  double sized = 0.0;  // the error's size, weighed
  double weight = 0.0;
  double leaned = 0.0;  // the error with its sign, weighed, where the surface faces above the side
  double upper = 0.0;
  void add(double share, double truth, double part, const Place& place) {
    const double error = share - truth;
    all.add(error, place);
    if (place.roughness <= 0.6) mid.add(error, place);
    sized += std::fabs(error) * part;
    weight += part;
    if (place.up.tilt >= 90.0) return;
    leaned += error * part;
    upper += part;
  }
};

// The largest and its place: roughness, n.v, tilt, azimuth.
void put_worst(std::ostringstream& out, const Misses& misses) {
  out << std::setprecision(3) << std::showpos << misses.worst << std::noshowpos << " | "
      << std::setprecision(2) << misses.at.roughness << ", " << misses.at.n_dot_v << ", "
      << std::setprecision(0) << misses.at.up.tilt << ", " << misses.at.up.azimuth
      << std::setprecision(3);
}

// A level floor's share, the worst, and its place: roughness, n.v.
void put_floor(std::ostringstream& out, const Row& row) {
  out << 1.0 + row.level.worst << " | ";
  if (row.keeps_a_floor())
    out << "everywhere |";
  else
    out << std::setprecision(2) << row.level.at.roughness << ", " << row.level.at.n_dot_v << " |";
}

// A row in the columns the form by two ramps is judged by.
void put_judged(std::ostringstream& out, const Row& row) {
  put_worst(out, row.all);
  out << " | " << row.all.mean() << " | " << row.satin.mean() << " | " << row.dull.mean() << " | "
      << row.rough.mean() << " | ";
  put_floor(out, row);
}
constexpr const char* k_judged =
    " | Largest | Where: roughness, n.v, tilt, azimuth | Mean | Mean, 0.2 to 0.3 | "
    "Mean, 0.4 to 0.6 | Mean, 0.8 and 1 | A level floor's share, the worst | "
    "Where: roughness, n.v |\n|---|---|---|---|---|---|---|---|---|---|";

// The two overlaps and the form that goes between them by two ramps, F0 by F0.
std::string judged_table(const std::vector<std::vector<Row>>& tables) {
  std::ostringstream out;
  out << std::fixed << "| F0 | Form" << k_judged;
  for (std::size_t i = 0; i < k_f0_count; ++i)
    for (const std::size_t f : {k_overlap, k_widened, k_two_ramps}) {
      out << "\n| " << std::setprecision(2) << k_f0s[i] << " | " << name_of(f) << " | ";
      put_judged(out, tables[i][f]);
    }
  return out.str();
}

// How far the form by two ramps is behind the nearer of the two overlaps in each of those means:
// under zero, it is nearer than both.
std::string behind_table(const std::vector<std::vector<Row>>& tables) {
  std::ostringstream out;
  out << std::fixed << "| F0 | Mean | Mean, 0.2 to 0.3 | Mean, 0.4 to 0.6 | Mean, 0.8 and 1 |\n"
      << "|---|---|---|---|---|";
  for (std::size_t i = 0; i < k_f0_count; ++i) {
    out << "\n| " << std::setprecision(2) << k_f0s[i] << " |" << std::setprecision(4)
        << std::showpos;
    for (Misses Row::* const band : {&Row::all, &Row::satin, &Row::dull, &Row::rough})
      out << " "
          << (tables[i][k_two_ramps].*band).mean() -
                 std::min((tables[i][k_overlap].*band).mean(), (tables[i][k_widened].*band).mean())
          << " |";
    out << std::noshowpos;
  }
  return out.str();
}

// The coloured metal, one share by its largest channel against each channel's own sum.
std::string metal_table(const std::vector<Row>& metal) {
  std::ostringstream out;
  out << std::fixed << "| Channel | F0" << k_judged;
  for (std::size_t c = 0; c < metal.size(); ++c) {
    out << "\n| " << c << " | " << std::setprecision(2) << k_metal_f0s[c] << " | ";
    put_judged(out, metal[c]);
  }
  return out.str();
}

// The horizon's edge, the mirror on it, up over the eye's side.
constexpr Place k_edge{0.0, 0.5, {30.0, 0.0}};

// What the form by two ramps gives the sky there, less the lobe summed.
double edge_error(double roughness, double f0) {
  const ref::Dvec3 up = horizon::up_at(k_edge.up.tilt, k_edge.up.azimuth);
  const double mirror_up =
      k_edge.n_dot_v * up.z - std::sqrt(1.0 - k_edge.n_dot_v * k_edge.n_dot_v) * up.x;
  const double sum = horizon::horizon_light(roughness, k_edge.n_dot_v, k_edge.up.tilt,
                                            k_edge.up.azimuth, f0, 1.0, 0.0)
                         .sky_share;
  return horizon::horizon_two_ramps(ref::alpha_of(roughness), k_edge.n_dot_v, up.z, mirror_up, f0) -
         sum;
}

// The edge as the surface gets rougher: the two overlaps and the form between them beside the lobe
// summed.
std::string edge_table() {
  constexpr double k_edge_roughnesses[] = {0.05, 0.2, 0.3, 0.4, 0.5};
  const Place edge = k_edge;
  const ref::Dvec3 up = horizon::up_at(edge.up.tilt, edge.up.azimuth);
  const double mirror_up =
      edge.n_dot_v * up.z - std::sqrt(1.0 - edge.n_dot_v * edge.n_dot_v) * up.x;
  std::ostringstream out;
  out << std::fixed << std::setprecision(4)
      << "| Roughness | F0 | The lobe summed | The overlap | Less the sum | The overlap widened | "
         "Widened by two ramps | Less the sum |\n|---|---|---|---|---|---|---|---|";
  for (const double f0 : {1.0, 0.2})
    for (const double roughness : k_edge_roughnesses) {
      const double alpha = ref::alpha_of(roughness);
      const double sum = horizon::horizon_light(roughness, edge.n_dot_v, edge.up.tilt,
                                                edge.up.azimuth, f0, 1.0, 0.0)
                             .sky_share;
      const double plain = horizon::horizon_split_overlap(alpha, edge.n_dot_v, up.z, mirror_up);
      const double ramps = horizon::horizon_two_ramps(alpha, edge.n_dot_v, up.z, mirror_up, f0);
      out << "\n| " << std::setprecision(2) << roughness << " | " << f0 << " | "
          << std::setprecision(4) << sum << " | " << plain << " | " << std::showpos << plain - sum
          << std::noshowpos << " | "
          << horizon::horizon_wide_overlap(alpha, edge.n_dot_v, up.z, mirror_up) << " | " << ramps
          << " | " << std::showpos << ramps - sum << std::noshowpos << " |";
    }
  return out.str();
}

// What the form by two ramps is at its ends, the largest it is out by over every view and up. The
// lobe is in none of it: these are the form against the two it goes between.
struct Ramps {
  double none = 0.0;    // against the plain overlap, where a ramp is 0
  double whole = 0.0;   // against the overlap widened, where both are 1
  double smooth = 0.0;  // against a half, the mirror on the horizon and alpha going to 0
  double by_f0 = 0.0;   // the change across an end of a ramp, as a share of the ramp's own step
  double by_alpha = 0.0;
};
Ramps ramp_ends(const std::vector<ref::Dvec3>& directions) {
  constexpr double k_step = 1e-4;  // to each side of an end
  constexpr double k_f0_step = k_step / (horizon::k_whole_f0 - horizon::k_dielectric_f0);
  constexpr double k_alpha_step = k_step / horizon::k_whole_alpha;
  Ramps ends;
  const auto raise = [](double& worst, double off) { worst = std::max(worst, std::fabs(off)); };
  for (const double v : k_views) {
    const double across = std::sqrt(1.0 - v * v);
    for (const ref::Dvec3& up : directions) {
      const double a = up.z;
      const double y = v * up.z - across * up.x;
      const auto ramps = [&](double alpha, double f0) {
        return horizon::horizon_two_ramps(alpha, v, a, y, f0);
      };
      const auto plain = [&](double alpha) {
        return horizon::horizon_split_overlap(alpha, v, a, y);
      };
      const auto wide = [&](double alpha) { return horizon::horizon_wide_overlap(alpha, v, a, y); };
      for (const double roughness : k_roughnesses) {
        const double alpha = ref::alpha_of(roughness);
        // The F0 ramp is 0 up to the dielectric's: nothing widens, so the axis is the mirror and
        // the half width 2 alpha.
        for (const double f0 : {0.0, 0.02, horizon::k_dielectric_f0})
          raise(ends.none, ramps(alpha, f0) - plain(alpha));
        // From F0 0.2 and alpha a quarter both are 1, and all of alpha widens.
        if (alpha >= horizon::k_whole_alpha)
          for (const double f0 : {horizon::k_whole_f0, 0.5, 1.0})
            raise(ends.whole, ramps(alpha, f0) - wide(alpha));
        // Across the two ends of the F0 ramp.
        for (const double end : {horizon::k_dielectric_f0, horizon::k_whole_f0})
          raise(ends.by_f0, (ramps(alpha, end + k_step) - ramps(alpha, end - k_step)) / k_f0_step);
      }
      for (const double f0 : k_f0s) {
        // A mirror: the roughness ramp is 0 and so is the alpha it scales. By alpha itself, since
        // `alpha_of` stops at the engine's least roughness.
        raise(ends.none, ramps(0.0, f0) - plain(0.0));
        // Across the two ends of the roughness ramp. The lobe widens with alpha as well, whatever
        // the ramp does, so what the form's neighbour there changes by is taken out: the plain
        // overlap at 0, and at a quarter the overlap widened.
        raise(ends.by_alpha, (ramps(k_step, f0) - plain(k_step)) / k_alpha_step);
        if (f0 < horizon::k_whole_f0) continue;
        const double above = horizon::k_whole_alpha + k_step;
        const double below = horizon::k_whole_alpha - k_step;
        raise(ends.by_alpha,
              ((ramps(above, f0) - wide(above)) - (ramps(below, f0) - wide(below))) / k_alpha_step);
      }
    }
    // **The smooth end, which the overlap widened misses.** With the mirror on the horizon, y = 0,
    // and the ramp t, the leaned axis stands alpha t a over the horizon and S is
    // 1/2 (1 + alpha t a / (2 alpha sqrt(a^2 + v^2))) to first order: a half and at most t / 4.
    // With t = 4 alpha that goes to a half as alpha does, and at an alpha of 1e-14 it is there
    // to 1e-14. A ramp by the roughness, alpha's root, would still be 1e-7 out. The surface's own
    // plane is v / (2 alpha) widths away and cuts nothing off. a is s times a cosine when y is 0.
    for (const double turn : {-1.0, -0.5, 0.0, 0.5, 1.0})
      raise(ends.smooth, horizon::horizon_two_ramps(1e-14, v, across * turn, 0.0, 1.0) - 0.5);
  }
  return ends;
}

std::string table(const std::vector<Row>& rows, double f0) {
  std::ostringstream out;
  out << std::fixed << std::setprecision(2) << "| F0 " << f0;
  out << " | Largest | Where: roughness, n.v, tilt, azimuth | Mean | Largest, 0.2 to 0.6 | Where | "
         "Mean, 0.2 to 0.6 | Mean, 0.2 to 0.3 | Mean, 0.4 to 0.6 | A level floor's share, the "
         "worst | Where: roughness, n.v |\n|---|---|---|---|---|---|---|---|---|---|---|";
  for (std::size_t f = 0; f < rows.size(); ++f) {
    const Row& row = rows[f];
    out << "\n| " << name_of(f) << " | ";
    put_worst(out, row.all);
    out << " | " << row.all.mean() << " | ";
    put_worst(out, row.mid);
    out << " | " << row.mid.mean() << " | " << row.satin.mean() << " | " << row.dull.mean()
        << " | ";
    put_floor(out, row);
  }
  return out.str();
}

// Which form fits which part of the sum, of the closed forms that keep a level floor whole.
std::string part_table(const std::vector<PartRow>& parts, const std::vector<Row>& rows) {
  std::ostringstream out;
  out << std::fixed
      << "| Form | Part | Largest | Where: roughness, n.v, tilt, azimuth | Mean | "
         "Largest, 0.2 to 0.6 | Where | Mean, 0.2 to 0.6 | Mean, weighed by the part | "
         "Signed, weighed, tilt under 90 |\n|---|---|---|---|---|---|---|---|---|---|";
  for (std::size_t f = 0; f < k_plain_count; ++f) {
    if (!rows[f].keeps_a_floor()) continue;
    for (std::size_t p = 0; p < 2; ++p) {
      const PartRow& part = parts[2 * f + p];
      out << "\n| " << k_forms[f].name << (p == 0 ? " | scale | " : " | bias | ");
      put_worst(out, part.all);
      out << " | " << part.all.mean() << " | ";
      put_worst(out, part.mid);
      out << " | " << part.mid.mean() << " | " << part.sized / part.weight << " | " << std::showpos
          << part.leaned / part.upper << std::noshowpos << " |";
    }
  }
  return out.str();
}

// Points one by one, for a sum or a form worked out elsewhere to be laid beside: a middling metal
// seen from the side, a rougher one, and a wall seen at grazing. Then the horizon's edge, the
// mirror on it, as the surface gets smoother (the first is smoother than the grid goes): the sum
// goes to a half there, and so does a form that is right at the smooth end.
constexpr Place k_points[] = {{0.3, 0.5, {60.0, 60.0}},  {0.5, 0.5, {75.0, 60.0}},
                              {0.6, 0.1, {90.0, 120.0}}, {0.05, 0.5, {30.0, 0.0}},
                              {0.2, 0.5, {30.0, 0.0}},   {0.3, 0.5, {30.0, 0.0}}};

std::string point_table() {
  std::ostringstream out;
  out << std::fixed << "| Roughness, n.v, tilt, azimuth |";
  for (const Place& point : k_points)
    out << " " << std::setprecision(2) << point.roughness << ", " << point.n_dot_v << ", "
        << std::setprecision(0) << point.up.tilt << ", " << point.up.azimuth << " |";
  out << "\n|---|";
  for (std::size_t i = 0; i < std::size(k_points); ++i)
    out << "---|";
  out << "\n| the lobe summed |" << std::setprecision(4);
  for (const Place& point : k_points)
    out << " "
        << horizon::horizon_light(point.roughness, point.n_dot_v, point.up.tilt, point.up.azimuth,
                                  1.0, 1.0, 0.0)
               .sky_share
        << " |";
  for (const Form& form : k_forms) {
    out << "\n| " << form.name << " |";
    for (const Place& point : k_points) {
      const ref::Dvec3 up = horizon::up_at(point.up.tilt, point.up.azimuth);
      const double across = std::sqrt(1.0 - point.n_dot_v * point.n_dot_v);
      out << " "
          << form.share(ref::alpha_of(point.roughness), point.n_dot_v, up.z,
                        point.n_dot_v * up.z - across * up.x)
          << " |";
    }
  }
  return out.str();
}

}  // namespace

TEST_CASE("gfx: the share of a highlight above the horizon by the lobe summed and by each form") {
  const ref::Dvec3 normal{0.0, 0.0, 1.0};
  const std::vector<Up> ups = all_ups();
  std::vector<ref::Dvec3> directions;
  directions.reserve(ups.size());
  for (const Up& up : ups)
    directions.push_back(horizon::up_at(up.tilt, up.azimuth));

  std::vector<std::vector<Row>> tables(k_f0_count, std::vector<Row>(k_form_count));
  std::vector<Row> metal(std::size(k_metal_f0s));
  std::vector<PartRow> parts(2 * k_plain_count);  // a form's scale, then its bias
  double worst_albedo = 0.0;
  double worst_exact = 0.0;  // the limits a form is exact at
  double worst_lean = 0.0;
  double worst_width = 0.0;      // the ends of the width by F0
  double worst_split_end = 0.0;  // the Fresnel split with one weight at zero
  double worst_weights = 0.0;    // the resolve's two weights against its one number
  double white_apart = 0.0;      // at F0 1, the split and the overlap widened
  u32 floored = 0;               // points where the fit's bias is under zero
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

      // The Fresnel's two parts, as the lobe returns them and as the resolve's fit has them. The
      // fit's bias is the resolve's reflectance at F0 0, which it holds at zero as well; where that
      // is over zero the two parts are its reflectance at every F0, the number it weighs its
      // ambient highlight by.
      const horizon::Weights summed{sums.whole.scale(), sums.whole.bias()};
      const horizon::Weights fitted = horizon::fitted_weights(roughness, n_dot_v);
      REQUIRE(summed.scale > 0.0);
      REQUIRE(summed.bias > 0.0);
      REQUIRE(fitted.scale > 0.0);
      REQUIRE(fitted.bias >= 0.0);
      const double at_zero = ref::env_specular(ref::splat(0.0), roughness, n_dot_v).x;
      worst_weights = std::max(worst_weights, std::fabs(fitted.bias - at_zero));
      if (at_zero > 0.0) {
        for (const double f0 : k_f0s)
          worst_weights = std::max(
              worst_weights, std::fabs(f0 * fitted.scale + fitted.bias -
                                       ref::env_specular(ref::splat(f0), roughness, n_dot_v).x));
      } else {
        ++floored;
      }

      for (std::size_t k = 0; k < ups.size(); ++k) {
        const double a = directions[k].z;
        const double y = ref::dot(mirror, directions[k]);
        const horizon::Leaned d = horizon::lean(alpha, n_dot_v, a, y);
        worst_lean = std::max({worst_lean, std::fabs(d.up - ref::dot(leaned, directions[k])),
                               std::fabs(d.normal - leaned.z)});
        const Place place{roughness, n_dot_v, ups[k]};
        const horizon::Parts& above = sums.above[k];
        for (std::size_t f = 0; f < k_plain_count; ++f) {
          const double share = k_forms[f].share(alpha, n_dot_v, a, y);
          REQUIRE(std::isfinite(share));
          for (std::size_t i = 0; i < k_f0_count; ++i)
            tables[i][f].add(share, above.at(k_f0s[i]) / sums.whole.at(k_f0s[i]), place);
          parts[2 * f].add(share, above.scale() / summed.scale, summed.scale, place);
          parts[2 * f + 1].add(share, above.bias() / summed.bias, summed.bias, place);
        }
        for (std::size_t f = 0; f < std::size(k_forms_by_f0); ++f) {
          for (std::size_t i = 0; i < k_f0_count; ++i) {
            const double share =
                k_forms_by_f0[f].share(alpha, n_dot_v, a, y, k_f0s[i], summed, fitted);
            REQUIRE(share >= 0.0);
            REQUIRE(share <= 1.0 + 1e-12);
            tables[i][k_plain_count + f].add(share, above.at(k_f0s[i]) / sums.whole.at(k_f0s[i]),
                                             place);
          }
        }
        const double one_share = horizon::horizon_two_ramps(alpha, n_dot_v, a, y, k_metal);
        for (std::size_t c = 0; c < metal.size(); ++c)
          metal[c].add(one_share, above.at(k_metal_f0s[c]) / sums.whole.at(k_metal_f0s[c]), place);
        // What the forms by F0 are at their ends: the width by F0 the plain overlap up to the
        // dielectric's F0 and the overlap widened at 1, and the split either of them where the
        // other's weight is zero, at any F0.
        const double plain = horizon::horizon_split_overlap(alpha, n_dot_v, a, y);
        const double wide = horizon::horizon_wide_overlap(alpha, n_dot_v, a, y);
        for (const double f0 : {0.0, 0.02, horizon::k_dielectric_f0})
          worst_width =
              std::max(worst_width,
                       std::fabs(horizon::horizon_width_by_f0(alpha, n_dot_v, a, y, f0) - plain));
        worst_width = std::max(
            worst_width, std::fabs(horizon::horizon_width_by_f0(alpha, n_dot_v, a, y, 1.0) - wide));
        for (const double f0 : k_f0s) {
          const double no_bias =
              horizon::horizon_by_fresnel(alpha, n_dot_v, a, y, f0, {summed.scale, 0.0});
          const double no_scale =
              horizon::horizon_by_fresnel(alpha, n_dot_v, a, y, f0, {0.0, summed.bias});
          worst_split_end =
              std::max({worst_split_end, std::fabs(no_bias - wide), std::fabs(no_scale - plain)});
        }
        const double white = horizon::horizon_by_fresnel(alpha, n_dot_v, a, y, 1.0, summed);
        white_apart = std::max(white_apart, std::fabs(white - wide));
        if (roughness == 1.0) {
          // Every treatment of the rough end reaches the cosine lobe about the normal at alpha 1.
          const double cosine = 0.5 * (1.0 + a);
          for (const double end : {horizon::horizon_split_blended(alpha, n_dot_v, a, y),
                                   horizon::horizon_split_own_blended(alpha, n_dot_v, a, y),
                                   horizon::horizon_split_overlap_blended(alpha, n_dot_v, a, y),
                                   horizon::horizon_wide(alpha, n_dot_v, a, y),
                                   horizon::horizon_wide_overlap(alpha, n_dot_v, a, y)})
            worst_exact = std::max(worst_exact, std::fabs(end - cosine));
        }
      }
      // The three forms with the surface's own horizon in them have a level floor's 1 and a
      // ceiling's 0 at every alpha and view. S has neither, and is not asked.
      for (const auto form : {horizon::horizon_split_own, horizon::horizon_split_overlap,
                              horizon::horizon_wide_overlap}) {
        worst_exact = std::max(worst_exact, std::fabs(form(alpha, n_dot_v, 1.0, n_dot_v) - 1.0));
        worst_exact = std::max(worst_exact, std::fabs(form(alpha, n_dot_v, -1.0, -n_dot_v)));
      }
      // And so have the ones made of them, at every F0.
      for (const FormByF0& form : k_forms_by_f0) {
        for (const double f0 : k_f0s) {
          const double level = form.share(alpha, n_dot_v, 1.0, n_dot_v, f0, summed, fitted);
          const double ceiling = form.share(alpha, n_dot_v, -1.0, -n_dot_v, f0, summed, fitted);
          worst_exact = std::max({worst_exact, std::fabs(level - 1.0), std::fabs(ceiling)});
        }
      }
    }
  }
  // Closed forms at their exact limits, a dozen operations in double from numbers of order one.
  CHECK(worst_exact < 1e-12);
  CHECK(worst_lean < 1e-12);
  CHECK(worst_width < 1e-12);
  CHECK(worst_split_end < 1e-12);
  CHECK(worst_weights < 1e-12);
  const Ramps ramps = ramp_ends(directions);
  CHECK(ramps.none < 1e-12);
  CHECK(ramps.whole < 1e-12);
  CHECK(ramps.smooth < 1e-12);
  // Neither ramp puts a step in the form: across each end it moves, at the points walked, by no
  // more than the ramp does. No bound off them: with up at azimuth 90 and a grazing view the slope
  // is several times the ramp's (the page), and still a kink, not a step.
  CHECK(ramps.by_f0 <= 1.0);
  CHECK(ramps.by_alpha <= 1.0);
  MESSAGE(
      "the overlap widened by two ramps: across the F0 ramp's ends it moves, at the points "
      "walked, by at most "
      << ramps.by_f0 << " of the ramp's step, across the roughness ramp's by " << ramps.by_alpha);

  // The ramps' values, by literals, at points that move with either end.
  CHECK(std::fabs(horizon::ramp_by_f0(0.08) - 0.25) < 1e-12);
  CHECK(std::fabs(horizon::ramp_by_f0(0.12) - 0.5) < 1e-12);
  CHECK(horizon::ramp_by_alpha(0.125) == 0.5);
  // A colour is taken by its largest channel, whichever that is. One channel here is under the F0
  // ramp, one low on it and one at its middle, so the mean and the smallest give other shares: at
  // roughness 0.5, where the second ramp is whole, on the horizon's edge.
  {
    const double alpha = ref::alpha_of(0.5);
    const ref::Dvec3 up = horizon::up_at(k_edge.up.tilt, k_edge.up.azimuth);
    const double v = k_edge.n_dot_v;
    const double y = v * up.z - std::sqrt(1.0 - v * v) * up.x;
    const double largest = horizon::horizon_two_ramps(alpha, v, up.z, y, 0.12);
    for (const ref::Dvec3& colour :
         {ref::Dvec3{0.02, 0.12, 0.06}, ref::Dvec3{0.06, 0.02, 0.12}, ref::Dvec3{0.12, 0.06, 0.02}})
      CHECK(horizon::horizon_two_ramps(alpha, v, up.z, y, colour) == largest);
    const double mean = horizon::horizon_two_ramps(alpha, v, up.z, y, (0.02 + 0.12 + 0.06) / 3.0);
    const double smallest = horizon::horizon_two_ramps(alpha, v, up.z, y, 0.02);
    CHECK(std::fabs(largest - mean) > 0.01);
    CHECK(std::fabs(largest - smallest) > 0.01);
  }
  MESSAGE("the fit's bias is held at zero at " << floored << " of "
                                               << std::size(k_roughnesses) * std::size(k_views)
                                               << " points; at F0 1 the split by the lobe's own "
                                                  "weights and the overlap widened are at most "
                                               << white_apart << " apart");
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
  // And **the sum against its own two parts**: with Schlick's Fresnel it is F0 * scale + bias, both
  // whole and over any horizon, so the sum made with a surface's own F0 in every sample is that to
  // rounding. A sum of n terms none of which is negative is out by at most n eps / 2 of itself, and
  // a term's own few operations by a few eps more. Four sums are in the comparison (the direct one,
  // `white`, and `grazing` twice), none over `white`: n eps of `white` each has them all.
  constexpr double k_samples = static_cast<double>(horizon::k_heights * horizon::k_turns);
  constexpr double k_line_error = 4.0 * k_samples * std::numeric_limits<double>::epsilon();
  double worst_line = 0.0;
  for (const double roughness : {0.2, 0.5, 1.0}) {
    CAPTURE(roughness);
    const double alpha = ref::alpha_of(roughness);
    for (const double n_dot_v : {0.05, 0.35, 0.95}) {
      CAPTURE(n_dot_v);
      const horizon::LobeSums coarse = horizon::sum_lobe(roughness, n_dot_v, directions);
      const horizon::LobeSums fine = horizon::sum_lobe(
          roughness, n_dot_v, directions, 2 * horizon::k_heights, 2 * horizon::k_turns);
      const double across = std::sqrt(1.0 - n_dot_v * n_dot_v);
      // Three passes sum the lobe at the six F0s themselves, a pass's `white` at one of them and
      // its `grazing` at another.
      const auto off_the_line = [&](const horizon::Parts& split, double direct, double f0) {
        const double off = std::fabs(direct - (f0 * split.scale() + split.bias()));
        worst_line = std::max(worst_line, off / coarse.whole.white);
      };
      for (const horizon::Ends& ends :
           {horizon::Ends{0.2, 0.04}, horizon::Ends{0.12, 0.08}, horizon::Ends{1.0, 0.5}}) {
        const horizon::LobeSums direct = horizon::sum_lobe(
            roughness, n_dot_v, directions, horizon::k_heights, horizon::k_turns, ends);
        off_the_line(coarse.whole, direct.whole.white, ends.white);
        off_the_line(coarse.whole, direct.whole.grazing, ends.grazing);
        for (std::size_t k = 0; k < ups.size(); ++k) {
          off_the_line(coarse.above[k], direct.above[k].white, ends.white);
          off_the_line(coarse.above[k], direct.above[k].grazing, ends.grazing);
        }
      }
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
  CHECK(worst_line <= k_line_error);
  MESSAGE("the sum with a surface's own F0 in every sample against F0 * scale + bias: at most "
          << worst_line << " of the white lobe, of " << k_line_error << " allowed");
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
  MESSAGE("the sky share of each part of the sum, each form less the part, over "
          << parts.front().all.count << " points:\n"
          << part_table(parts, tables.front()));
  for (std::size_t i = 0; i < k_f0_count; ++i)
    MESSAGE("the sky share of a highlight, each form less the lobe summed, over "
            << tables[i].front().all.count << " points:\n"
            << table(tables[i], k_f0s[i]));
  MESSAGE("the sky share itself, point by point, for F0 1:\n" << point_table());
  MESSAGE("the two overlaps and the one widened by two ramps, each less the lobe summed:\n"
          << judged_table(tables));
  MESSAGE("the one widened by two ramps, its means less the nearer overlap's:\n"
          << behind_table(tables));
  MESSAGE("a coloured metal, one share by its largest channel, less each channel's own sum:\n"
          << metal_table(metal));
  MESSAGE("the horizon's edge, n.v 0.5, tilt 30, azimuth 0:\n" << edge_table());

  // **What the chosen form costs, held as facts and as no rule's pass or fail**: over roughness 0.8
  // and 1 it is behind the overlap widened at F0 0.08 and 0.12, and nearer than the plain overlap
  // in both; and it is too bright at the horizon's edge. All that can differ between two C
  // libraries is a sample's side of a horizon, one of 32,768.
  MESSAGE("the checks that follow are the costs the page states for the form by two ramps");
  constexpr double k_printed = 5e-4;
  struct Behind {
    std::size_t f0;
    double widened;
  };
  for (const Behind& cell : {Behind{1, 0.0147}, Behind{2, 0.0096}}) {
    CAPTURE(k_f0s[cell.f0]);
    const std::vector<Row>& rows = tables[cell.f0];
    const double ramped = rows[k_two_ramps].rough.mean();
    CHECK(std::fabs(ramped - rows[k_widened].rough.mean() - cell.widened) < k_printed);
    CHECK(ramped - rows[k_overlap].rough.mean() < 0.0);
  }
  CHECK(std::fabs(edge_error(0.3, 1.0) - 0.0279) < k_printed);
  CHECK(std::fabs(edge_error(0.5, 1.0) - 0.0995) < k_printed);
  CHECK(std::fabs(edge_error(0.5, 0.2) - 0.1432) < k_printed);
}

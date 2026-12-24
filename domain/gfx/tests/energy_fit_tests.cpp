// What the engine's specular lobe returns of the light that reaches it, and the fit of it (roadmap
// R386's first stage; energy_fit.h, docs/experiments/brdf-energy-fit.md). No device.
//
// The first three cases hold the **integral** and pass with no coefficient filled in: against two
// closed forms at roughness 1, against a second quadrature, and against itself at twice the
// resolution both ways. The rest hold the **fit**, `k_fit`, to that integral. The last case makes
// the numbers and holds nothing, so it is skipped; it prints each form's coefficients, what each
// reaches and where, ready to paste over `k_fit`:
//
//   engine_gfx_tests --no-skip --test-case="brdf energy: the fitter prints its coefficients"
//
// One table of the integral, 33 roughnesses by 33 views, is made once and shared.

#include "energy_fit.h"

#include <doctest/doctest.h>

#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::energy_fit;

namespace {

// What a case says when it has no fit to read. A string and not a bare pointer, which doctest
// prints as an address.
const std::string& no_fit() {
  static const std::string text =
      "a coefficient of the fit is not a number. Run engine_gfx_tests --no-skip "
      "--test-case=\"brdf energy: the fitter prints its coefficients\" and paste what it prints "
      "for the form it says to over k_fit in energy_fit.h";
  return text;
}

const std::vector<Cell>& check_table() {
  static const std::vector<Cell> cells = integrate_grid(k_check_intervals);
  return cells;
}

std::string number(double value) {
  char text[48];
  std::snprintf(text, sizeof(text), "%.9g", value);
  return text;
}

std::string place(const Cell& cell) {
  return "roughness " + number(cell.roughness) + ", n.v " + number(cell.n_dot_v);
}

template <std::size_t N>
std::string braced(const double (&values)[N]) {
  std::string text = "{";
  for (std::size_t i = 0; i < N; ++i)
    text += (i == 0 ? "" : ", ") + number(values[i]);
  return text + "}";
}

std::string braced(const Coefficients& c) {
  return "{\n    " + braced(c.p) + ",\n    " + braced(c.q) + ",\n    " + number(c.v) + ",\n    " +
         number(c.u) + ",\n    " + braced(c.n) + ",\n    " + braced(c.d) + ",\n    " + braced(c.c) +
         ",\n    " + braced(c.g) + "};";
}

std::string described(const Reading& reading) {
  return "under the integral by at most " + number(reading.under_e1) + " (E1) and " +
         number(reading.under_b) + " (B); lamps on a white metal " + number(reading.lights) +
         " codes dark at " + place(reading.worst_lights) + "; the sky on a black dielectric " +
         number(reading.sky) + " codes bright at F0 " + number(reading.worst_sky_f0) + ", " +
         place(reading.worst_sky) + "; on the other side the lamps at most " +
         number(reading.lights_under) + " codes bright at " + place(reading.worst_lights_under) +
         ", the sky " + number(reading.sky_under) + " codes dark at F0 " +
         number(reading.worst_sky_under_f0) + ", " + place(reading.worst_sky_under);
}

// Where a form is off: the codes over (or, negative, under) at every fourth roughness, a row each,
// and every fourth view of the grid it is judged on, for the lamps or for the sky, whose number is
// the most over of the reflectances it is judged at.
std::string map_of(const Coefficients& c, bool sky) {
  constexpr u32 k_side = k_check_intervals + 1;
  const std::vector<Cell>& cells = check_table();
  std::string text = "\n  roughness \\ n.v";
  char field[32];
  for (u32 j = 0; j < k_side; j += 4) {
    std::snprintf(field, sizeof(field), " %7.4f", cells[j].n_dot_v);
    text += field;
  }
  for (u32 i = 0; i < k_side; i += 4) {
    std::snprintf(field, sizeof(field), "\n  %15.4f", cells[i * k_side].roughness);
    text += field;
    for (u32 j = 0; j < k_side; j += 4) {
      const Cell& cell = cells[i * k_side + j];
      const Fitted<double> fit = evaluate(c, cell.roughness, cell.n_dot_v);
      double codes = codes_lost_by_lights(cell.truth.e1, fit.e1);
      if (sky) {
        codes = -std::numeric_limits<double>::infinity();
        for (const double f0 : k_judged_f0) {
          codes = std::fmax(codes, codes_gained_from_sky(f0, cell.truth, fit.e1, fit.b));
        }
      }
      std::snprintf(field, sizeof(field), " %7.2f", codes);
      text += field;
    }
  }
  return text;
}

// The other side, held to the same bound: the most under in codes, for the lamps and for the sky at
// each reflectance it is judged at.
std::string under_codes_of(const Reading& reading) {
  std::string text = "\n  lamps: " + number(reading.lights_under) + " codes under at " +
                     place(reading.worst_lights_under);
  for (std::size_t i = 0; i < k_judged_f0_count; ++i) {
    text += "\n  the sky at F0 " + number(k_judged_f0[i]) + ": " + number(reading.sky_under_at[i]) +
            " codes under at " + place(reading.worst_sky_under_at[i]);
  }
  return text;
}

// The sky's reading at each reflectance it is judged at: the four that the bound holds.
std::string judged_f0_of(const Reading& reading) {
  std::string text;
  for (std::size_t i = 0; i < k_judged_f0_count; ++i) {
    text += "\n  F0 " + number(k_judged_f0[i]) + ": " + number(reading.sky_at[i]) +
            " codes over at " + place(reading.worst_sky_at[i]) + ", under by at most " +
            number(reading.under_sky_at[i]);
  }
  return text;
}

// And above them, F90 1 still, where E1's share grows. Printed, and held by nothing: at 1 it is E1
// alone, which the lamps' reading holds, and the form kept reads its worst at the four.
std::string higher_f0_of(const Coefficients& c) {
  std::string text;
  for (const double f0 : {0.08, 0.2, 0.5, 1.0}) {
    double most = 0.0;
    Cell where;
    for (const Cell& cell : check_table()) {
      const Fitted<f32> fit =
          evaluate<f32>(c, static_cast<f32>(cell.roughness), static_cast<f32>(cell.n_dot_v));
      const double codes = codes_gained_from_sky(f0, cell.truth, static_cast<double>(fit.e1),
                                                 static_cast<double>(fit.b));
      if (codes > most) {
        most = codes;
        where = cell;
      }
    }
    text += "\n  F0 " + number(f0) + ": " + number(most) + " codes over at " + place(where);
  }
  return text;
}

}  // namespace

TEST_CASE("brdf energy: the integral is its closed forms, and a second quadrature's") {
  // Roughness 1, where the integral is elementary: from the n.v clamp to face on.
  double worst = 0.0;
  for (const double x : {1e-4, 1e-3, 0.01, 0.05, 0.1, 0.25, 0.5, 0.75, 1.0}) {
    const double off = std::abs(integrate_albedo(1.0, x).e1 - e1_at_roughness_one(x));
    CAPTURE(x);
    CHECK(off <= k_integral_error);
    if (off > worst) worst = off;
  }
  MESSAGE("E1 at roughness 1: at most " << worst << " from 1 - x ln((1 + x) / x)");
  const double average = integrate_average(1.0);
  MESSAGE("the average at roughness 1: " << average << ", 4/3 (1 - ln 2) is "
                                         << average_at_roughness_one());
  CHECK(std::abs(average - average_at_roughness_one()) <= k_integral_error);

  // Below it there is no closed form, so a second road: the visible normals. Its own grid has a
  // square root at its edge, which is why it is allowed four times the table's error.
  for (const double roughness : {0.045, 0.1, 0.5}) {
    for (const double x : {0.01, 0.5}) {
      const double first = integrate_albedo(roughness, x).e1;
      const double second = integrate_e1_by_visible_normals(roughness, x);
      CAPTURE(roughness);
      CAPTURE(x);
      CHECK(std::abs(first - second) <= 4.0 * k_integral_error);
    }
  }
}

TEST_CASE("brdf energy: the integral has converged on the table's grid") {
  // Twice the heights and twice the turns. A midpoint rule's error falls fourfold for a smooth
  // integrand and at least twofold for one with a step in it, so what is left after the table's
  // grid is at most twice the change: half the stated error here is all of it there.
  double worst = 0.0;
  Cell where;
  for (const double roughness : {0.045, 0.1, 0.25, 0.5, 1.0}) {
    for (const double x : {1e-4, 0.002, 0.01, 0.1, 1.0}) {
      const Albedo coarse = integrate_albedo(roughness, x);
      const Albedo fine = integrate_albedo(roughness, x, 2 * k_heights, 2 * k_turns);
      const double change = std::fmax(std::abs(coarse.e1 - fine.e1), std::abs(coarse.b - fine.b));
      if (change > worst) {
        worst = change;
        where.roughness = roughness;
        where.n_dot_v = x;
      }
      CHECK(change <= 0.5 * k_integral_error);
    }
  }
  MESSAGE("doubling the grid moves the table by at most " << worst << ", at " << place(where));
}

TEST_CASE("brdf energy: the integral is of the reference's lobe, but for the floor under D") {
  // Everything the integral says about D it says in a closed form, so hold that form to `d_ggx`.
  for (const double roughness : {0.07, 0.25, 1.0}) {
    const double alpha = brdf_ref::alpha_of(roughness);
    for (const double z : {1.0, 0.7, 0.1}) {
      const double side = alpha * std::sqrt(1.0 - z * z);
      const double length = std::sqrt(side * side + z * z);
      CHECK(d_whole(length, alpha) ==
            doctest::Approx(brdf_ref::d_ggx(z / length, alpha)).epsilon(1e-9));
    }
  }
  const Albedo above = integrate_albedo(0.07, 1.0);
  const Albedo above_drawn = integrate_albedo(0.07, 1.0, k_heights, k_turns, true);
  CHECK(above_drawn.e1 == doctest::Approx(above.e1).epsilon(1e-9));

  // At the roughness floor `d_ggx`'s 1e-9 under the denominator is larger than the denominator
  // round the peak, so the drawn lobe is cut flat there. Face on the share it still returns is
  // elementary: the part of the density outside the cut, and a disc of constant D inside it. The
  // fit is made to the whole lobe, which is the larger, so it stays one-sided for the drawn one.
  const double a2 = std::pow(brdf_ref::k_min_roughness, 4.0);
  const double cut = std::sqrt(1e-9 / brdf_ref::k_pi);  // of 1 - (n.h)^2 (1 - a2)
  const double sin2 = (cut - a2) / (1.0 - a2);          // where the cut ends
  const double expected = (1.0 - sin2 / cut) + brdf_ref::k_pi * sin2 * a2 / 1e-9;
  const Albedo whole = integrate_albedo(brdf_ref::k_min_roughness, 1.0);
  const Albedo drawn = integrate_albedo(brdf_ref::k_min_roughness, 1.0, k_heights, k_turns, true);
  MESSAGE("roughness 0.045 face on: the lobe returns " << whole.e1 << ", as drawn " << drawn.e1
                                                       << ", by hand " << expected);
  CHECK(whole.e1 > 0.999);
  CHECK(std::abs(drawn.e1 - expected) <= 2e-3);

  // And what both numbers are, at every point of the table: shares, one within the other.
  double most = 0.0;
  double least_b = 1.0;
  double least_gap = 1.0;
  for (const Cell& cell : check_table()) {
    most = std::fmax(most, cell.truth.e1);
    least_b = std::fmin(least_b, cell.truth.b);
    least_gap = std::fmin(least_gap, cell.truth.e1 - cell.truth.b);
  }
  CHECK(most <= 1.0 + k_integral_error);
  CHECK(least_b >= 0.0);
  CHECK(least_gap >= 0.0);
}

TEST_CASE("brdf energy: the fit is exact where the lobe loses nothing, and has no pole") {
  REQUIRE_MESSAGE(is_filled(k_fit), no_fit());
  // Roughness zero, under the clamp a surface meets: a mirror, whatever the coefficients are.
  for (const double x : {1e-4, 0.01, 0.3, 1.0}) {
    const Fitted<double> mirror = evaluate_unclamped(k_fit, 0.0, x);
    CAPTURE(x);
    CHECK(mirror.e1 == 1.0);
    CHECK(std::abs(mirror.b - std::pow(1.0 - x, 5.0)) <= 1e-12);
  }
  // A ratio's pole can stand between two points of the table, so the denominators are read far more
  // densely than it, in f32: both positive, and the two numbers within what they stand for.
  u32 outside = 0;
  for (u32 i = 0; i <= k_dense; ++i) {
    for (u32 j = 0; j <= k_dense; ++j) {
      const f32 roughness = static_cast<f32>(i) / static_cast<f32>(k_dense);
      const f32 a = static_cast<f32>(j) / static_cast<f32>(k_dense);
      const Fitted<f32> fit = evaluate<f32>(k_fit, roughness, a * a);
      if (!(fit.e1 > 0.0f && fit.e1 <= 1.0f && fit.b >= 0.0f && fit.b <= fit.e1)) ++outside;
    }
  }
  CHECK(poles_of(k_fit) == 0);
  CHECK(outside == 0);
}

TEST_CASE("brdf energy: the fit is within two display codes of the integral, over and under") {
  REQUIRE_MESSAGE(is_filled(k_fit), no_fit());
  const Reading reading = read_fit(k_fit, check_table());
  MESSAGE(described(reading) << "\nthe sky by the dielectric's F0, F90 1:" << judged_f0_of(reading)
                             << "\nand on the under side:" << under_codes_of(reading));
  CHECK(reading.under_e1 <= k_integral_error);
  CHECK(reading.under_b <= k_integral_error);
  CHECK(reading.lights <= k_bound_codes);
  // The sky at every reflectance it is judged at, from an index of refraction of 1 up.
  for (std::size_t i = 0; i < k_judged_f0_count; ++i) {
    CAPTURE(k_judged_f0[i]);
    CHECK(reading.sky_at[i] <= k_bound_codes);
    CHECK(reading.under_sky_at[i] <= k_integral_error);
  }
  CHECK(reading.sky <= k_bound_codes);
  // And the under side in codes, beside its limit in albedo above, which alone lets the steep foot
  // of the display's curve turn a small number into a visible one.
  CHECK(reading.lights_under <= k_bound_codes);
  for (std::size_t i = 0; i < k_judged_f0_count; ++i) {
    CAPTURE(k_judged_f0[i]);
    CHECK(reading.sky_under_at[i] <= k_bound_codes);
  }
}

TEST_CASE("brdf energy: the fit falls with roughness where the integral does") {
  REQUIRE_MESSAGE(is_filled(k_fit), no_fit());
  // From n.v 0.25 up, a rougher white metal returns less, all the way. Nearer grazing neither does:
  // the integral falls and rises again. What is held is the largest climb over the least so far.
  double truth_climb = 0.0;
  double fit_climb = 0.0;
  u32 columns = 0;
  const std::vector<Cell>& cells = check_table();
  constexpr u32 k_side = k_check_intervals + 1;
  for (u32 j = 0; j < k_side; ++j) {
    if (cells[j].n_dot_v < 0.25) continue;
    ++columns;
    double least_truth = 1.0 + k_integral_error;
    double least_fit = 1.0;
    for (u32 i = 0; i < k_side; ++i) {
      const Cell& cell = cells[static_cast<std::size_t>(i) * k_side + j];
      const double fit = evaluate(k_fit, cell.roughness, cell.n_dot_v).e1;
      truth_climb = std::fmax(truth_climb, cell.truth.e1 - least_truth);
      fit_climb = std::fmax(fit_climb, fit - least_fit);
      least_truth = std::fmin(least_truth, cell.truth.e1);
      least_fit = std::fmin(least_fit, fit);
    }
  }
  CHECK(columns >= 16);
  MESSAGE("largest climb with roughness: integral " << truth_climb << ", fit " << fit_climb);
  CHECK(truth_climb <= k_integral_error);
  CHECK(fit_climb <= k_integral_error);
}

TEST_CASE("brdf energy: a surface compensated by the fit returns no more than it receives") {
  REQUIRE_MESSAGE(is_filled(k_fit), no_fit());
  // The white furnace of the model the later stage draws, by arithmetic on the integrals: both
  // corrections are functions of the view alone, so they come out of the integral over the light.
  //
  //   c = 1 / E1' - 1                     from the fit (primed)
  //   specular = (1 + F0 c) E(F0, F90)    what the lobe returns, multiplied
  //   diffuse  = a (1 - m) (1 - (1 + Fd c) E'(Fd, F90d))
  //
  // with Fd, F90d the dielectric's reflectance and F0, F90 its blend with the base a by the
  // metallic m. A white metal is a = m = 1; a white dielectric a = 1, m = 0.
  double most = 0.0;            // everything but the corner below
  double most_in_corner = 0.0;  // a partial metal that declares an F90 under 1
  double least_metal = 1.0;
  double least_dielectric = 1.0;
  Cell where;
  for (const Cell& cell : check_table()) {
    const Fitted<f32> fit =
        evaluate<f32>(k_fit, static_cast<f32>(cell.roughness), static_cast<f32>(cell.n_dot_v));
    const double e1 = static_cast<double>(fit.e1);
    const double b = static_cast<double>(fit.b);
    const double c = 1.0 / e1 - 1.0;
    for (const double fd : {0.0, 0.02, 0.04, 0.08, 0.2, 0.5, 1.0}) {
      for (const double towards_white : {0.0, 0.5, 1.0}) {
        const double f90d = fd + (1.0 - fd) * towards_white;
        const double kept = 1.0 - (1.0 + fd * c) * (fd * e1 + (f90d - fd) * b);
        for (const double a : {0.0, 0.18, 0.5, 1.0}) {
          for (const double m : {0.0, 0.25, 0.5, 0.75, 1.0}) {
            const double f0 = fd + (a - fd) * m;
            const double f90 = f90d + (1.0 - f90d) * m;
            const double lobe = f0 * cell.truth.e1 + (f90 - f0) * cell.truth.b;
            const double specular = (1.0 + f0 * c) * lobe;
            const double returned = specular + a * (1.0 - m) * kept;
            const bool corner = f90d < 1.0 && m > 0.0 && m < 1.0;
            if (corner) {
              most_in_corner = std::fmax(most_in_corner, returned);
            } else if (returned > most) {
              most = returned;
              where = cell;
            }
            if (a == 1.0 && m == 1.0) least_metal = std::fmin(least_metal, returned);
            if (a == 1.0 && m == 0.0 && fd == 0.04 && f90d == 1.0) {
              least_dielectric = std::fmin(least_dielectric, returned);
            }
          }
        }
      }
    }
  }
  MESSAGE("returned of what arrives: at most "
          << most << " at " << place(where) << " (" << most_in_corner
          << " for a partial metal with an F90 under 1); a "
             "white metal at least "
          << least_metal << ", a white dielectric at least " << least_dielectric);
  // The integral's own error, over the least a white metal returns (0.307), is 0.0016: nothing
  // finer can be said of a sum made with it. The uncompensated model reaches 1.856 and falls to
  // 0.307 (docs/experiments/brdf-energy-grounding.md).
  constexpr double k_slack = 0.002;
  CHECK(most <= 1.0 + k_slack);
  // Apart, because the page's proof does not cover it: if this alone fails, the model of the later
  // stage is at fault and not the fit.
  CHECK(most_in_corner <= 1.0 + k_slack);
  // Two display codes under white, from below.
  CHECK(least_metal >= 0.98);
  CHECK(least_dielectric >= 0.98);
}

TEST_CASE("brdf energy: the fit of the hemisphere average") {
  REQUIRE_MESSAGE(is_filled(k_fit), no_fit());
  double worst = 0.0;
  for (u32 i = 0; i <= 8; ++i) {
    const double s = static_cast<double>(i) / 8.0;
    const double roughness = brdf_ref::k_min_roughness + (1.0 - brdf_ref::k_min_roughness) * s;
    const double truth = integrate_average(roughness);
    const double fit = evaluate_average(k_fit, roughness);
    MESSAGE("average at roughness " << roughness << ": " << truth << ", fit " << fit);
    const double codes = std::abs(display_codes(fit) - display_codes(truth));
    CHECK(codes <= k_bound_codes);
    if (codes > worst) worst = codes;
  }
  MESSAGE("the average's fit is at most " << worst << " codes off");
}

TEST_CASE("brdf energy: the fitter prints its coefficients" * doctest::skip()) {
  const std::vector<Cell> cells = integrate_grid(k_fit_intervals);
  // Between the judging grid's points, at thrice its density: read, and held by nothing.
  const std::vector<Cell> between = integrate_grid(3 * k_check_intervals);
  const struct {
    const char* name;
    const Form& form;
  } forms[] = {{"first", k_first_form},
               {"second", k_second_form},
               {"third", k_third_form},
               {"fourth", k_fourth_form}};
  for (const auto& entry : forms) {
    Coefficients c{};
    const bool one_sided = fit_all(cells, entry.form, c);
    // What the cases above will ask of it, so what is printed says whether to paste it. If no form
    // meets the bound, these lines are the report of the best each reached.
    const Reading judged = read_fit(c, check_table());
    // `sky` and `sky_under` are the worst of the four reflectances, over and under, in codes. What
    // each is under by in albedo needs no line here: it is F0 of what E1 is under by and 1 - F0 of
    // what B is.
    const bool meets = one_sided && judged.under_e1 <= k_integral_error &&
                       judged.under_b <= k_integral_error && judged.lights <= k_bound_codes &&
                       judged.sky <= k_bound_codes && judged.lights_under <= k_bound_codes &&
                       judged.sky_under <= k_bound_codes && poles_of(c) == 0;
    const std::size_t numbers = taken(entry.form.p) + taken(entry.form.q) + taken(entry.form.n) +
                                taken(entry.form.d) + (entry.form.u ? 2 : 1);
    // Strings, because doctest prints a bare `const char*` as an address.
    const std::string verdict =
        std::string("the ") + entry.name + " form, " + std::to_string(numbers) + " numbers, " +
        (meets ? "MEETS the bound" : "MISSES the bound: do not paste it") +
        (one_sided ? "" : " (no round was one-sided and without a pole)") +
        "; its worst reading is " +
        (judged.sky > judged.lights
             ? number(judged.sky) + " codes over, the sky at F0 " + number(judged.worst_sky_f0) +
                   ", " + place(judged.worst_sky)
             : number(judged.lights) + " codes over, the lamps at " + place(judged.worst_lights));
    MESSAGE(verdict << "\ninline constexpr Coefficients k_fit = " << braced(c)
                    << "\non the grid it was fitted on: " << described(read_fit(c, cells))
                    << "\non the grid it is judged on: " << described(judged)
                    << "\nand between its points: " << described(read_fit(c, between))
                    << "\nthe lamps, codes over:" << map_of(c, false)
                    << "\nthe sky, codes over:" << map_of(c, true)
                    << "\nthe sky by the dielectric's F0, F90 1, judged:" << judged_f0_of(judged)
                    << "\nand on the under side:" << under_codes_of(judged)
                    << "\nand above, held by nothing:" << higher_f0_of(c));
    CHECK(is_filled(c));
  }
}

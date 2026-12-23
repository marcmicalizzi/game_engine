// A live body's flow, drawn on its surface (roadmap R274; docs/subsystems/water.md, "The flow's own
// surface"), with no device: what the reference in double (water_live_detail_reference.h) says the
// shader draws, held against what it must be. No case here needs a card and none returns early. The
// shader is held to the reference by the device cases in water_live_ground_tests.cpp (the ground's
// pixels) and water_shading_tests.cpp (the body's own).
#include "water_live_detail_reference.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

using namespace engine;
namespace wref = engine::water_ref;

namespace {

wref::LiveFlow flow_of(double u, double w, double depth) {
  wref::LiveFlow f;
  f.velocity = {u, w};
  f.depth = depth;
  return f;
}

// The flows the statistics are taken on: a riffle inside the flume's range, a stream a metre deep
// inside it too, and the same past the critical flow; the sampling step keeps many cells of the
// widest pattern of each inside the sample.
struct Sampled {
  const char* name;
  wref::LiveFlow flow;
  double step_m;
};
std::vector<Sampled> sampled_flows() {
  return {{"10 cm at 0.47 m/s", flow_of(0.42, 0.21, 0.1), 0.83},
          {"1 m at 1.5 m/s", flow_of(-1.4, 0.54, 1.0), 0.83},
          {"1 m at 4 m/s", flow_of(3.6, -1.75, 1.0), 3.31}};
}

double square(const wref::Slope2& s) { return wref::dot2(s, s); }

// How far `value` is from `wanted`, as a share of it. Not doctest's Approx, whose tolerance is on
// 1 plus the value and so says nothing of a variance of a thousandth.
double off_by(double value, double wanted) { return std::abs(value / wanted - 1.0); }

}  // namespace

// The three numbers every variance below is counted by: the mean square of the noise's gradient,
// 0.780230 a cell squared, its root mean square wavenumber, 4.0949 radians a cell, and a twelfth of
// the gradient's own mean square wavenumber, 2.1277, which is what a pixel blurs of a slope; all
// worked out by hand beside the shader's constants. Averaged here over 128 by 128 cells, 36 points
// each, whose own scatter is about 1 % (the third over every fifth point each way, which still
// falls on all 36 places of a cell); and the gradient is the value's derivative.
TEST_CASE("water reference: the flow detail's noise is as steep and as long as its budget says") {
  constexpr int k_cells = 128;
  constexpr int k_points = 6;
  double steep = 0.0;
  double steep_x = 0.0;
  double high = 0.0;
  double bent = 0.0;        // the slope's own gradient, squared
  double bent_steep = 0.0;  // the slope squared at the same points
  for (int j = 0; j < k_cells * k_points; ++j) {
    for (int i = 0; i < k_cells * k_points; ++i) {
      const double px = (i + 0.5) / k_points - 40.0;
      const double pz = (j + 0.5) / k_points - 70.0;
      const wref::ChannelNoise n = wref::channel_noise(px, pz, 628u);
      steep += square(n.slope);
      steep_x += n.slope.x * n.slope.x;
      high += n.value * n.value;
      if (i % 5 != 0 || j % 5 != 0) continue;
      constexpr double k_apart = 1.0e-4;
      const wref::Slope2 along_x = wref::channel_noise(px + k_apart, pz, 628u).slope -
                                   wref::channel_noise(px - k_apart, pz, 628u).slope;
      const wref::Slope2 along_z = wref::channel_noise(px, pz + k_apart, 628u).slope -
                                   wref::channel_noise(px, pz - k_apart, 628u).slope;
      bent += (square(along_x) + square(along_z)) / (4.0 * k_apart * k_apart);
      bent_steep += square(n.slope);
    }
  }
  const double count = static_cast<double>(k_cells * k_points) * (k_cells * k_points);
  const double wavenumber = std::sqrt(steep / high);
  MESSAGE("mean square gradient " << steep / count << ", wavenumber " << wavenumber
                                  << " a cell, along x " << steep_x / steep
                                  << " of it; a pixel's blur " << bent / bent_steep / 12.0);
  CHECK(off_by(steep / count, wref::k_live_noise_grad2) < 0.04);
  CHECK(off_by(wavenumber, wref::k_live_noise_wavenumber) < 0.04);
  // The height's own figure, 4.0949^2 / 12 = 1.397, is a third under it.
  CHECK(off_by(bent / bent_steep / 12.0, wref::k_live_noise_blur) < 0.06);
  CHECK(off_by(steep_x / steep, 0.5) < 0.06);
  constexpr double h = 1.0e-5;
  for (const double x : {-3.7, 0.31, 12.62}) {
    for (const double z : {-8.45, 0.77, 5.12}) {
      const wref::ChannelNoise n = wref::channel_noise(x, z, 1700u);
      const double dx = (wref::channel_noise(x + h, z, 1700u).value -
                         wref::channel_noise(x - h, z, 1700u).value) /
                        (2.0 * h);
      const double dz = (wref::channel_noise(x, z + h, 1700u).value -
                         wref::channel_noise(x, z - h, 1700u).value) /
                        (2.0 * h);
      CHECK(std::abs(n.slope.x - dx) < 1.0e-6);
      CHECK(std::abs(n.slope.z - dz) < 1.0e-6);
    }
  }
}

// **One budget** (the row's first rule): at every speed, depth and pixel, by R273's law and by
// W365's, what the lobe keeps plus what is drawn is the law's variance, neither is under 0, and the
// drawn part's root mean square slope is never over 0.12. A pixel wider than the pattern draws none
// and the lobe has all of it; with no pixel, water over 2 cm draws the whole of it up to that cap.
TEST_CASE("water reference: the flow detail and the lobe share one variance") {
  u32 drew = 0;
  u32 asked = 0;
  double worst = 0.0;
  for (const bool flume : {false, true}) {
    for (const double depth : {0.003, 0.01, 0.03, 0.06, 0.1, 0.5, 2.0}) {
      for (u32 i = 0; i <= 60; ++i) {
        const double speed = 0.1 * i;
        const wref::LiveFlow f = flow_of(0.8 * speed, -0.6 * speed, depth);
        const double total = wref::live_total(f, flume);
        for (const double footprint : {0.0, 0.004, 0.03, 0.2, 50.0}) {
          const wref::LiveDetail d =
              wref::live_detail(f, 0.25, 1.7 + 0.31 * i, -2.3, 0.4, footprint, flume);
          worst = std::max(worst, std::abs(d.dropped + d.drawn - total));
          CHECK(d.dropped >= 0.0);
          CHECK(d.drawn >= 0.0);
          CHECK(d.drawn <= 0.12 * 0.12 * (1.0 + 1e-12));
          ++asked;
          if (d.drawn > 0.0) ++drew;
          if (footprint == 50.0) CHECK(d.drawn == 0.0);
          if (footprint == 0.0 && depth >= 0.03 && total > 2.0e-7)
            CHECK(off_by(d.drawn, std::min(total, 0.12 * 0.12)) < 1.0e-9);
        }
      }
    }
  }
  MESSAGE(drew << " of " << asked << " drew; the lobe and the drawn part are off the law by "
               << worst << " at most");
  CHECK(worst < 1.0e-12);
  CHECK(drew * 4 > asked);
  // The law is the one in force: a riffle's budget by W365 and by R273.
  const wref::LiveFlow riffle = flow_of(0.47, 0.0, 0.1);
  CHECK(off_by(wref::live_total(riffle, true), 0.048 * 0.048) < 1.0e-9);
  CHECK(off_by(wref::live_total(riffle, false), std::pow(0.015 * 0.47 / std::sqrt(0.981), 2.0)) <
        1.0e-9);
}

// **And the ripples are as steep as the budget says they are**: the mean square of the slope drawn,
// over a wide sample at three times, against the variance taken out of the lobe for it, the carried
// and the standing part each and together, with no pixel and with one that filters. 10 % is about
// three times the sample's own scatter.
TEST_CASE("water reference: the drawn slope has the variance the lobe gave up") {
  constexpr int k_side = 160;
  for (const Sampled& s : sampled_flows()) {
    for (const double footprint : {0.0, 0.06}) {
      CAPTURE(std::string(s.name));
      CAPTURE(footprint);
      double carried = 0.0;
      double standing = 0.0;
      double both = 0.0;
      double drawn = 0.0;
      double drawn_standing = 0.0;
      for (const double time : {0.0, 0.33, 0.61}) {
        for (int j = 0; j < k_side; ++j) {
          for (int i = 0; i < k_side; ++i) {
            const wref::LiveDetail d = wref::live_detail(
                s.flow, 0.5, s.step_m * i - 31.7, s.step_m * j + 12.9, time, footprint, true);
            carried += square(d.carried);
            standing += square(d.standing);
            both += square(d.slope());
            drawn = d.drawn;  // the same at every place
            drawn_standing = d.drawn_standing;
          }
        }
      }
      const double count = 3.0 * k_side * k_side;
      MESSAGE(std::string(s.name) << ", a pixel of " << footprint << " m: drawn " << both / count
                                  << " of " << drawn << ", standing " << standing / count << " of "
                                  << drawn_standing);
      REQUIRE(drawn > 0.0);
      CHECK(off_by(both / count, drawn) < 0.10);
      CHECK(off_by(carried / count, drawn - drawn_standing) < 0.10);
      if (footprint == 0.0) {
        REQUIRE(drawn_standing > 0.0);
        CHECK(off_by(standing / count, drawn_standing) < 0.10);
      }
    }
  }
}

// **The blend of the two copies keeps the variance** through the cycle: the sum of the squared
// weights falls to a half midway, and the norm takes that back exactly. By the weights, and by the
// slope drawn: its mean square is the same where the copies are near equal as where one is alone.
TEST_CASE("water reference: the carried pattern does not fade as its copies change over") {
  double least = 1.0;
  double most = 0.0;
  double off = 0.0;
  for (u32 i = 0; i < 640; ++i) {
    const wref::LivePhases ph = wref::live_phases({0.5, 0.2}, 0.7 * i, -0.4 * i, i / 64.0);
    const double sum = ph.weight[0] * ph.weight[0] + ph.weight[1] * ph.weight[1];
    least = std::min(least, sum);
    most = std::max(most, sum);
    off = std::max(off, std::abs(sum * ph.norm * ph.norm - 1.0));
    CHECK(ph.weight[0] + ph.weight[1] == doctest::Approx(1.0).epsilon(1e-9));
  }
  CHECK(least < 0.51);
  CHECK(least >= 0.5 - 1e-9);
  CHECK(most > 0.95);
  CHECK(off < 1.0e-12);

  const wref::LiveFlow f = flow_of(0.42, 0.21, 0.1);
  double alone = 0.0;
  double shared = 0.0;
  u32 n_alone = 0;
  u32 n_shared = 0;
  for (int j = 0; j < 260; ++j) {
    for (int i = 0; i < 260; ++i) {
      const double x = 0.83 * i;
      const double z = 0.83 * j;
      const wref::LivePhases ph =
          wref::live_phases(f.velocity * wref::k_live_surface_factor, x, z, 0.2);
      const double apart = std::abs(ph.weight[0] - ph.weight[1]);
      if (apart > 0.2 && apart < 0.8) continue;
      double drawn = 0.0;
      const double s = square(wref::live_carried_slope(f, 0.5, x, z, 0.2, 0.0, 1.0, &drawn));
      if (apart <= 0.2) {
        shared += s;
        ++n_shared;
      } else {
        alone += s;
        ++n_alone;
      }
    }
  }
  REQUIRE(n_alone > 2000);
  REQUIRE(n_shared > 2000);
  MESSAGE("mean square " << alone / n_alone << " with one copy, " << shared / n_shared
                         << " with both, of 1");
  CHECK(off_by(shared / n_shared, alone / n_alone) < 0.15);  // without the norm, off by a half
}

// **What a pixel can hold**: nothing of a pattern of cells under two pixels, so none aliases; more
// with every step nearer, by small steps, and nearly all from eight pixels a cell; all of it
// where there is no pixel.
TEST_CASE("water reference: the flow detail fades in with the pixel and never steps") {
  CHECK(wref::live_detail_kept(0.25, 0.0) == 1.0);
  CHECK(wref::live_detail_kept(0.25, -1.0) == 1.0);
  CHECK(wref::live_detail_kept(1.0, 0.5) == 0.0);
  CHECK(wref::live_detail_kept(1.0, 3.0) == 0.0);
  CHECK(wref::live_detail_kept(8.0, 1.0) > 0.96);  // 1 - 2.1277 / 64 = 0.967
  // At 4K and 60 degrees from 1.9 m up, a pixel 200 m away is 11 m long: no octave of a 0.25 m
  // grid is drawn there, nor a crest pattern whose cells are under 22 m.
  for (const double cell : {0.0625, 0.125, 0.25, 16.0})
    CHECK(wref::live_detail_kept(cell, 11.0) == 0.0);
  double last = 0.0;
  double step = 0.0;
  double fell = 0.0;
  for (u32 i = 1; i <= 4000; ++i) {
    const double kept = wref::live_detail_kept(0.01 * i, 1.0);
    step = std::max(step, kept - last);
    fell = std::max(fell, last - kept);
    last = kept;
  }
  CHECK(fell <= 0.0);
  CHECK(step < 0.011);
  CHECK(last < 1.0);
}

// **The standing wavelength is the dispersion relation's.** The closed form against the relation
// solved: without surface tension within 0.6 % over every depth the wave can stand on; with it,
// from 0.28 m/s, within 1 % from 7 cm up, 2 % at 4 cm and 8 % at 2 cm (0.5, 1.6 and 7.0 when the
// bounds were set, solved apart from this code): in the shallows the deep wave's tension is too
// much.
// And against the wavenumbers the flume's authors give for their twelve runs with waves (Dolcetti
// and others 2016, Table II, in their form for a sheared current, which this is not) within 10 %:
// the 0.95 was worked from those same runs, so that holds the spread about it and not its middle.
TEST_CASE("water reference: the standing crests' wavelength is the stationary wave's") {
  double worst = 0.0;
  for (double y = 1.0 / 0.9; y < 12.0; y += 0.01) {
    double lo = 1.0e-6;  // x coth(x) = y, rising in x
    double hi = y;
    for (u32 i = 0; i < 80; ++i) {
      const double x = 0.5 * (lo + hi);
      (x / std::tanh(x) < y ? lo : hi) = x;
    }
    worst = std::max(worst, std::abs(std::sqrt(y * y - std::exp(1.0 - y)) / hi - 1.0));
  }
  MESSAGE("the closed form is off the gravity wave's relation by " << 100.0 * worst << " %");
  CHECK(worst < 0.006);

  struct Depth {
    double metres;
    double allowed;
  };
  constexpr Depth k_depths[] = {{0.02, 0.08}, {0.04, 0.02}, {0.07, 0.01}, {0.1, 0.01},
                                {0.3, 0.01},  {1.0, 0.01},  {3.0, 0.01}};
  u32 solved = 0;
  for (const Depth& at : k_depths) {
    const double depth = at.metres;
    double worst_tension = 0.0;
    for (u32 i = 28; i <= 300; ++i) {
      const double surface = 0.01 * i;
      const double u = 0.95 * surface;
      if (9.81 * depth < 1.12 * u * u) continue;  // past the longest wave drawn
      // The phase speed falls with the wavenumber down to the slowest wave's, sqrt(g / T).
      double lo = 1.0e-4;
      double hi = std::sqrt(9.81 / wref::k_live_standing_tension);
      for (u32 n = 0; n < 80; ++n) {
        const double k = 0.5 * (lo + hi);
        const double c2 = (9.81 / k + wref::k_live_standing_tension * k) * std::tanh(k * depth);
        (c2 > u * u ? lo : hi) = k;
      }
      worst_tension =
          std::max(worst_tension, std::abs(wref::live_standing_k(surface, depth) / hi - 1.0));
      ++solved;
    }
    MESSAGE("with surface tension over " << depth << " m by " << 100.0 * worst_tension << " %");
    CHECK(worst_tension > 0.0);
    CHECK(worst_tension < at.allowed);
  }
  CHECK(solved > 500);

  struct Run {
    double depth_mm;
    double surface;
    double k;
  };
  constexpr Run k_runs[] = {{72.9, 0.35, 89.7},  {101.0, 0.41, 63.6}, {42.2, 0.30, 131.5},
                            {101.3, 0.49, 45.1}, {43.0, 0.34, 99.7},  {73.1, 0.46, 52.4},
                            {40.5, 0.36, 89.5},  {43.4, 0.40, 72.6},  {99.0, 0.60, 31.4},
                            {72.4, 0.54, 39.4},  {43.1, 0.43, 63.8},  {73.2, 0.58, 34.8}};
  for (const Run& run : k_runs) {
    const double k = wref::live_standing_k(run.surface, 0.001 * run.depth_mm);
    MESSAGE(run.depth_mm << " mm at " << run.surface << " m/s: " << k << " rad/m against "
                         << run.k);
    CHECK(off_by(k, run.k) < 0.10);
  }
}

// **The ladder of cells is the wanted wavelength, and no crest moves**: the two rungs' weights give
// the wanted mean square height for the slope, at every wanted cell, and along a rising speed the
// standing slope at a place moves by no more than its weights do, across the powers of two as well,
// where a pattern made at the wanted size itself would swim.
TEST_CASE("water reference: the standing crests change with the flow without a step") {
  for (double wanted = 0.02; wanted < 9.0; wanted *= 1.013) {
    const wref::LiveRungs r = wref::live_rungs(wanted);
    CHECK(r.upper >= 0.0);
    CHECK(r.upper <= 1.0);
    CHECK(off_by((1.0 - r.upper) * r.cell * r.cell + r.upper * 4.0 * r.cell * r.cell,
                 wanted * wanted) < 1.0e-9);
  }
  double largest = 0.0;
  double step = 0.0;
  u32 rungs = 0;
  int rung = 1000;
  wref::Slope2 last;
  for (u32 i = 0; i <= 8000; ++i) {
    const wref::LiveFlow f = flow_of(0.35 + 1.0e-4 * i, 0.0, 0.2);
    double drawn = 0.0;
    const wref::Slope2 s = wref::live_standing(f, 3.37, -1.91, 0.0, 1.0, &drawn);
    if (i > 0) step = std::max(step, wref::length2(s - last));
    last = s;
    largest = std::max(largest, wref::length2(s));
    const int here = wref::live_rungs(wref::k_live_noise_wavenumber /
                                      wref::live_standing_k(7.0 / 6.0 * f.velocity.x, 0.2))
                         .rung;
    if (here != rung) ++rungs;
    rung = here;
  }
  MESSAGE("along " << rungs << " rungs the slope moves by " << step
                   << " a step of 0.1 mm/s at most and reaches " << largest << ", of a rms of 1");
  CHECK(rungs >= 3);
  CHECK(step < 0.12);
}

// **Where crests stand and how**: none under 0.23 m/s of the surface or a surface Froude number of
// 0.30, whole at the flume's runs; across the flow up to the critical flow, and past it two sets of
// fronts at asin(1 / Fr) to it, one each side, the second as strong as the first from Fr 1.2.
// Nothing was read past a surface Froude number of 0.68: the fronts are the engine's own, held here
// to what they are said to be.
TEST_CASE("water reference: crests stand only on a current fast enough and turn to fronts") {
  CHECK(wref::live_stands(0.23, 0.6) == 0.0);
  CHECK(wref::live_stands(0.19, 0.6) == 0.0);
  CHECK(wref::live_stands(1.0, 0.30) == 0.0);
  CHECK(wref::live_stands(0.30, 0.41) == doctest::Approx(1.0).epsilon(1e-9));
  const wref::LiveDetail slow =
      wref::live_detail(flow_of(0.19 * 6.0 / 7.0, 0.0, 0.0422), 0.25, 0.4, 0.9, 0.3, 0.0, true);
  CHECK(slow.drawn > 0.0);
  CHECK(slow.drawn_standing == 0.0);
  CHECK(slow.standing.x == 0.0);
  CHECK(slow.standing.z == 0.0);
  const wref::LiveDetail run =
      wref::live_detail(flow_of(0.47, 0.0, 0.1), 0.25, 0.4, 0.9, 0.3, 0.0, true);
  CHECK(off_by(run.drawn_standing, wref::k_live_standing_share * run.drawn) < 1.0e-9);
  // The share, from the flume's authors' model (the grounding page, "What R274 draws of it"): the
  // slope's variance at the stationary wavenumber, the mean over the two exponents, times what a
  // Poisson spread of 0.698 holds within 30 degrees of the flow.
  const double half_turn = 2.0 * std::acos(0.0);  // pi
  constexpr double k_spread = 0.698;
  constexpr double k_ratio = (1.0 + k_spread) / (1.0 - k_spread);
  const double both_ways = (k_ratio + 1.0 / k_ratio) / (2.0 * half_turn);  // 0.923
  const double at_k0 = 0.5 * (1.0 / (1.0 + both_ways / 2.0) + 1.0 / (1.0 + both_ways / 4.0));
  const double within = std::atan(k_ratio * std::tan(half_turn / 12.0)) * 2.0 / half_turn;
  CHECK(off_by(at_k0 * within, wref::k_live_standing_share) < 0.01);

  const wref::Slope2 d{0.6, -0.8};
  const wref::LiveFronts tranquil = wref::live_fronts(d, 0.7);
  CHECK(tranquil.second == 0.0);
  CHECK(tranquil.left.x == doctest::Approx(d.x));
  CHECK(tranquil.left.z == doctest::Approx(d.z));
  for (const double froude : {1.05, 1.2, 1.7, 3.0}) {
    CAPTURE(froude);
    const wref::LiveFronts f = wref::live_fronts(d, froude);
    // A front lies square to its normal, so its angle to the flow has the sine the normal's cosine.
    const double left = std::asin(wref::dot2(f.left, d));
    const double right = std::asin(wref::dot2(f.right, d));
    CHECK(left == doctest::Approx(std::asin(1.0 / froude)).epsilon(1e-9));
    CHECK(right == doctest::Approx(std::asin(1.0 / froude)).epsilon(1e-9));
    CHECK(wref::length2(f.left) == doctest::Approx(1.0).epsilon(1e-9));
    // One each side of the flow.
    CHECK((f.left.z * d.x - f.left.x * d.z) * (f.right.z * d.x - f.right.x * d.z) < 0.0);
    CHECK(f.second == doctest::Approx(0.5 * std::min((froude - 1.0) / 0.2, 1.0)).epsilon(1e-9));
  }
}

// **What moves and what stands** (the row's own rule), on a uniform flow, a tenth of a second
// apart: of the shifts from none to twice the surface's u dt, the carried pattern at the later time
// best matches the earlier at u dt, where what is left is the copies' change-over alone; and the
// standing part is the same number at both times, to the bit.
TEST_CASE("water reference: the carried pattern goes with the water and the crests stay") {
  const wref::LiveFlow f = flow_of(0.42, 0.21, 0.1);
  constexpr double k_dt = 0.1;
  constexpr double k_time = 0.27;
  const wref::Slope2 move = f.velocity * (wref::k_live_surface_factor * k_dt);
  double best = 1.0e30;
  int best_at = -1;
  double at_rest = 0.0;
  double at_move = 0.0;
  for (int m = 0; m <= 20; ++m) {
    double apart = 0.0;
    for (int j = 0; j < 70; ++j) {
      for (int i = 0; i < 70; ++i) {
        const double x = 0.47 * i;
        const double z = 0.47 * j;
        const wref::LiveDetail before = wref::live_detail(f, 0.5, x, z, k_time, 0.0, true);
        const wref::LiveDetail after = wref::live_detail(
            f, 0.5, x + 0.1 * m * move.x, z + 0.1 * m * move.z, k_time + k_dt, 0.0, true);
        apart += square(after.carried - before.carried);
        if (m == 0) {
          REQUIRE(square(before.standing) > 0.0);
          CHECK(after.standing.x == before.standing.x);
          CHECK(after.standing.z == before.standing.z);
        }
      }
    }
    if (m == 0) at_rest = apart;
    if (m == 10) at_move = apart;
    if (apart < best) {
      best = apart;
      best_at = m;
    }
  }
  MESSAGE("best at " << best_at << " tenths of u dt (" << wref::length2(move) << " m); "
                     << at_move / at_rest << " of the difference at no shift");
  CHECK(std::abs(best_at - 10) <= 1);
  CHECK(at_move < 0.35 * at_rest);

  // The water's clock wraps at 1,024 s, a whole number of cycles: no jump there.
  const wref::LiveDetail end = wref::live_detail(f, 0.5, 1.3, 2.9, 1024.0, 0.0, true);
  const wref::LiveDetail start = wref::live_detail(f, 0.5, 1.3, 2.9, 0.0, 0.0, true);
  CHECK(wref::length2(end.carried) > 0.0);
  CHECK(wref::length2(end.carried - start.carried) < 1.0e-6 * wref::length2(start.carried));
}

// **Still water is flat**: at no speed the slope added is 0 and the lobe takes nothing, exactly, at
// any time and depth; under a few centimetres a second, and in a film under 5 mm, nothing is drawn
// and the lobe keeps the law's whole variance.
TEST_CASE("water reference: still water has no ripple") {
  for (const bool flume : {false, true}) {
    for (const double depth : {0.004, 0.05, 1.0, 4.0}) {
      for (const double time : {0.0, 0.31, 700.2}) {
        const wref::LiveDetail d =
            wref::live_detail(flow_of(0.0, 0.0, depth), 0.25, 3.1, -4.7, time, 0.01, flume);
        CHECK(d.slope().x == 0.0);
        CHECK(d.slope().z == 0.0);
        CHECK(d.drawn == 0.0);
        CHECK(d.dropped == 0.0);
      }
    }
    for (const wref::LiveFlow& f : {flow_of(0.02, 0.0, 1.0), flow_of(0.6, 0.0, 0.005)}) {
      const wref::LiveDetail d = wref::live_detail(f, 0.25, 3.1, -4.7, 0.3, 0.0, flume);
      CHECK(d.slope().x == 0.0);
      CHECK(d.slope().z == 0.0);
      CHECK(d.dropped == wref::live_total(f, flume));
      CHECK(d.dropped > 0.0);
    }
  }
}

// **The flow read out of the state**: a uniform flow's own velocity and depth anywhere; between
// cells of different velocity never outside theirs; a cell a tenth of a millimetre deep at 50 m/s
// beside 10 cm at 1 m/s hardly counts; dry cells give nothing, not even their momenta; one field
// across the line through a column of centres; and a grid with no Manning's n reads no momentum,
// whose planes it need not have.
TEST_CASE("water reference: the flow between cells is the water's mean and none where dry") {
  constexpr u32 k_n = 8;
  gfx::WaterLiveGrid grid{};
  grid.nx = k_n;
  grid.ny = k_n;
  grid.cell_m = 0.5f;
  grid.origin_x = -2.0f;
  grid.origin_z = -2.0f;
  grid.dry_depth_m = 1.0e-9f;
  grid.manning_n = 0.04f;
  std::vector<f32> state(3 * k_n * k_n, 0.0f);
  const auto set = [&](u32 x, u32 z, f32 h, f32 u, f32 w) {
    const u32 k = z * k_n + x;
    state[k] = h;
    state[k + k_n * k_n] = h * u;
    state[k + 2 * k_n * k_n] = h * w;
  };
  for (u32 z = 0; z < k_n; ++z)
    for (u32 x = 0; x < k_n; ++x)
      set(x, z, 0.1f, 0.5f, -0.25f);
  for (const double x : {-2.0, -1.13, 0.0, 0.61, 2.0}) {
    const wref::LiveFlow f = wref::live_flow(grid, state.data(), x, 0.37);
    CHECK(f.depth == doctest::Approx(0.1).epsilon(1e-6));
    CHECK(f.velocity.x == doctest::Approx(0.5).epsilon(1e-6));
    CHECK(f.velocity.z == doctest::Approx(-0.25).epsilon(1e-6));
  }
  CHECK(wref::live_flow(grid, state.data(), 2.01, 0.0).depth == 0.0);  // off the grid
  // Columns 0 to 3 at 1 m/s and 10 cm; 4 at 2 m/s and 5 cm; 5 a film at 50 m/s; 6 and 7 dry with
  // momenta left in them, which no solver leaves and nothing may read.
  for (u32 z = 0; z < k_n; ++z) {
    for (u32 x = 0; x < 4; ++x)
      set(x, z, 0.1f, 1.0f, 0.0f);
    set(4, z, 0.05f, 2.0f, 0.0f);
    set(5, z, 1.0e-4f, 50.0f, 0.0f);
    for (u32 x = 6; x < k_n; ++x) {
      set(x, z, 0.0f, 0.0f, 0.0f);
      state[z * k_n + x + k_n * k_n] = 9.0f;
    }
  }
  const auto centre = [](u32 x) { return -2.0 + 0.5 * (x + 0.5); };
  for (u32 i = 0; i <= 100; ++i) {
    const double x = centre(3) + 0.5 * (i / 100.0);
    const wref::LiveFlow f = wref::live_flow(grid, state.data(), x, 0.1);
    CHECK(f.velocity.x >= 1.0 - 1e-6);
    CHECK(f.velocity.x <= 2.0 + 1e-6);
  }
  const wref::LiveFlow beside = wref::live_flow(grid, state.data(), centre(4) + 0.25, 0.1);
  CHECK(beside.velocity.x < 2.2);  // (0.05 x 2 + 1e-4 x 50) / 0.0501 = 2.096
  CHECK(beside.velocity.x > 2.0);
  const wref::LiveFlow edge = wref::live_flow(grid, state.data(), centre(5) + 0.25, 0.1);
  CHECK(off_by(edge.velocity.x, 50.0) < 1.0e-4);  // the wet corner's alone
  CHECK(off_by(edge.depth, 1.0e-4) < 1.0e-4);
  const wref::LiveFlow dry = wref::live_flow(grid, state.data(), centre(6) + 0.2, 0.1);
  CHECK(dry.depth == 0.0);
  CHECK(dry.velocity.x == 0.0);
  for (const u32 column : {3u, 4u}) {
    const wref::LiveFlow a = wref::live_flow(grid, state.data(), centre(column) - 1.0e-7, 0.1);
    const wref::LiveFlow b = wref::live_flow(grid, state.data(), centre(column) + 1.0e-7, 0.1);
    CHECK(std::abs(a.velocity.x - b.velocity.x) < 1.0e-5);
    CHECK(std::abs(a.depth - b.depth) < 1.0e-6);
  }
  grid.manning_n = 0.0f;
  const std::vector<f32> depths_alone(k_n * k_n, 0.1f);
  const wref::LiveFlow none = wref::live_flow(grid, depths_alone.data(), 0.0, 0.0);
  CHECK(none.depth == 0.0);
  CHECK(none.velocity.x == 0.0);
}

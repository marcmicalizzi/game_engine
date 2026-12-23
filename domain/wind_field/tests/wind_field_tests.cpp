// The wind field's reference against the literature's numbers (docs/subsystems/wind_field.md,
// "Invariants"; the numbers are docs/experiments/wind-among-obstacles.md's). Three kinds of case,
// told apart in each one's comment: the closed forms against their own formula or table (they
// check the code, not the model); **the calibration set**, the cube's reattachment and the
// passage's flow, on which the vertical modulus 3 was chosen, so they cannot judge it; and **the
// held-out case**, a configuration the modulus was not chosen on.
#include <core/math/deterministic.h>
#include <domain/wind_field/wind_field.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>

using namespace engine;
using namespace engine::wind_field;

namespace {

// A cube of 20 m in a grid of 2.5 m cells, the wind to +x: 120 by 50 by 80 m, the cube's upwind
// face at x 30 m and its centre at z 40 m (both on cell boundaries).
BlockDesc cube_desc(const Box* box) {
  BlockDesc d;
  d.boxes = box;
  d.box_count = 1;
  d.nx = 48;
  d.ny = 20;
  d.nz = 32;
  d.cell_m = 2.5;
  d.cell_y_m = 2.5;
  return d;
}

// Where the floor's wind along the centreline turns from reversed to forward behind the leeward
// face at `x_lee`, metres past the face: the cavity's reattachment.
f64 reattachment(const BlockField& f, f64 x_lee, u32 k_left, u32 k_right) {
  bool reversed = false;
  f64 last_x = 0.0, last_u = 0.0;
  for (u32 i = 0; i < f.nx; ++i) {
    const f64 x = (static_cast<f64>(i) + 0.5) * f.cell_m;
    if (x < x_lee) continue;
    const f64 u = 0.5 * (response_at(f, i, 0, k_left).along + response_at(f, i, 0, k_right).along);
    if (u < 0.0) reversed = true;
    if (reversed && u >= 0.0) return last_x + (x - last_x) * (-last_u / (u - last_u)) - x_lee;
    last_x = x;
    last_u = u;
  }
  return -1.0;
}

// Two 20 by 30 by 20 m blocks side by side across the wind, a 10 m gap centred at z `zc`, their
// middle at x `xc`, in a grid of 2.5 m cells `nx` by `ny` by `nz`.
BlockDesc passage_desc(Box* blocks, u32 nx, u32 ny, u32 nz, f64 xc, f64 zc) {
  blocks[0] = Box{xc, zc - 20.0, 10.0, 15.0, 20.0};
  blocks[1] = Box{xc, zc + 20.0, 10.0, 15.0, 20.0};
  BlockDesc d;
  d.boxes = blocks;
  d.box_count = 2;
  d.nx = nx;
  d.ny = ny;
  d.nz = nz;
  d.cell_m = 2.5;
  d.cell_y_m = 2.5;
  return d;
}

// The response's along at the gap's centre at 2 m, between the cell centres at 1.25 and 3.75 m.
f64 along_at_2m(const BlockField& f, u32 i, u32 k) {
  return 0.7 * response_at(f, i, 0, k).along + 0.3 * response_at(f, i, 1, k).along;
}

}  // namespace

TEST_CASE("wind_field declares a determinism stance") {
  CHECK(std::string_view{k_determinism} == "derived");
  CHECK(k_sectors == 16u);
}

TEST_CASE("wind_field: a block's cavity and displacement are Fackrell's and URock's lengths") {
  // A closed form against its own formula. A cube: 1.452 H, inside the spread of four LES runs
  // ERCOFTAC lists (1.43 to 1.72 H) about Martinuzzi and Tropea's one measurement, 1.612 H for a
  // cube in a developed channel flow (not a log-law boundary layer).
  CHECK(cavity_length(1.0, 1.0, 1.0) == doctest::Approx(1.8 / 1.24));
  CHECK(cavity_length(20.0, 20.0, 20.0) / 20.0 > 1.43);
  CHECK(cavity_length(20.0, 20.0, 20.0) / 20.0 < 1.72);
  // A slab four times as wide as tall, a tower a quarter: the grounding page's 3.7 H and 0.64 H.
  CHECK(cavity_length(4.0, 1.0, 1.0) == doctest::Approx(3.673).epsilon(1e-3));
  CHECK(cavity_length(0.25, 0.25, 1.0) == doctest::Approx(0.643).epsilon(2e-3));
  CHECK(displacement_length(1.0, 1.0) == doctest::Approx(1.5 / 1.8));
  CHECK(cavity_length(0.0, 1.0, 1.0) == 0.0);
}

// **The cavity's law is its source's** (W352; wind-among-obstacles.md, "The cavity's floor, read
// again"): the zones' field alone, no step, behind a 20 m cube whose centreline lies on a row of
// cell centres (so the plan's lateral factor is exactly 1), against URock's B3 computed here in
// double from the cube's own numbers: −V(H) (1 − d / D_z)², D_z = D √(1 − y² / H²) (`at_height`),
// D Fackrell's length. Three distances behind the face (the x faces at 2.5, 7.5 and 12.5 m) at two
// heights (the rows at 1.25 and 13.75 m), each inside the ellipsoid. The form this replaces,
// −V(H) (1 − d / D)(1 − y² / H²)², differs at every one of the six.
TEST_CASE("wind_field: the cavity's zone is URock's B3 on a cube's centreline") {
  // The leeward face at x 50 m, the middle at z 41.25 m, which is row 16's cell centres.
  const Box cube{40.0, 41.25, 10.0, 10.0, 20.0};
  BlockDesc desc = cube_desc(&cube);
  desc.solve = false;
  BlockField zones;
  REQUIRE(build_block_field(desc, zones));
  const f64 height = 20.0;
  const f64 cavity = cavity_length(20.0, 20.0, height);
  // V(H), the profile's wind at the roof over the reference wind.
  const f64 roof = std::log(height / desc.z0_m) / std::log(desc.ref_m / desc.z0_m);
  const u32 k = 16;
  for (u32 j : {0u, 5u}) {
    const f64 y = (static_cast<f64>(j) + 0.5) * desc.cell_y_m;
    const f64 at_height = cavity * std::sqrt(1.0 - (y / height) * (y / height));
    for (u32 i : {21u, 23u, 25u}) {
      const f64 d = static_cast<f64>(i) * desc.cell_m - 50.0;
      REQUIRE(d < at_height);  // inside the ellipsoid
      const f64 share = 1.0 - d / at_height;
      const f64 b3 = -roof * share * share;
      const f64 was = -roof * (1.0 - d / cavity) * (1.0 - (y / height) * (y / height)) *
                      (1.0 - (y / height) * (y / height));
      const f64 u = zones.u[(static_cast<size_t>(k) * zones.ny + j) * (zones.nx + 1) + i];
      MESSAGE("d ", d, " m, y ", y, " m: zones ", u, ", B3 ", b3, " (the form before W352 ", was,
              ")");
      CHECK(u == doctest::Approx(b3).epsilon(1.0e-12));
    }
  }
}

TEST_CASE("wind_field: a street canyon's regime is Oke's by its height to width") {
  CHECK(canyon_regime(4.0, 20.0) == CanyonRegime::isolated_roughness);  // H/W 0.2
  CHECK(canyon_regime(10.0, 20.0) == CanyonRegime::wake_interference);  // 0.5
  CHECK(canyon_regime(20.0, 20.0) == CanyonRegime::skimming);           // 1.0
  CHECK(canyon_regime(6.0, 20.0) == CanyonRegime::wake_interference);   // 0.3, the boundary
  CHECK(canyon_regime(14.0, 20.0) == CanyonRegime::skimming);           // 0.7
}

TEST_CASE("wind_field: a windbreak's lee is the extension service's table") {
  // The rows at their classes' middles (EC 91-1763-B as Utah State reproduces it).
  const f64 x[5] = {5.0, 10.0, 15.0, 20.0, 30.0};
  const f64 conifer[5] = {0.30, 0.50, 0.60, 0.75, 0.95};
  const f64 fence[5] = {0.25, 0.70, 0.90, 0.95, 1.00};
  for (u32 n = 0; n < 5; ++n) {
    CHECK(windbreak_share(x[n], 0.5) == doctest::Approx(conifer[n]));
    CHECK(windbreak_share(x[n], 1.0) == doctest::Approx(fence[n]));
  }
  // Under 20 % density no shelter; upwind and far downwind the open wind.
  CHECK(windbreak_share(5.0, 0.15) == 1.0);
  CHECK(windbreak_share(-3.0, 0.5) == 1.0);
  CHECK(windbreak_share(45.0, 0.5) == 1.0);
  // Denser is deeper close in: a fence's 5 H under a deciduous belt's.
  CHECK(windbreak_share(5.0, 1.0) < windbreak_share(5.0, 0.3));
}

TEST_CASE("wind_field: a canopy's profile and a ridge's crest") {
  // Cionco's exponential with a spruce's 2.4: 0.30 of the top's wind at half the height.
  CHECK(canopy_share(0.5, 2.4) == doctest::Approx(std::exp(-1.2)));
  CHECK(canopy_share(1.5, 2.4) == 1.0);
  // Taylor and Lee: a 100 m ridge of 250 m half-length speeds the crest up by 0.8; a hill 0.64.
  CHECK(ridge_speed_up(100.0, 250.0, true) == doctest::Approx(0.8));
  CHECK(ridge_speed_up(100.0, 250.0, false) == doctest::Approx(0.64));
}

TEST_CASE("wind_field: the maximum upwind slope is sheltered behind a ridge, exposed before it") {
  // A ridge across x at i = 20, 30 m high, on a 40 by 8 grid of 10 m cells; the wind to +x.
  f64 h[40 * 8];
  for (u32 k = 0; k < 8; ++k)
    for (u32 i = 0; i < 40; ++i) {
      const f64 d = std::fabs(static_cast<f64>(i) - 20.0);
      h[k * 40 + i] = d < 5.0 ? 30.0 * (1.0 - d / 5.0) : 0.0;
    }
  const Heights g{h, 40, 8, 10.0};
  const f64 lee = max_upwind_slope(g, 24, 4, 1.0, 0.0, 300.0);
  const f64 windward = max_upwind_slope(g, 17, 4, 1.0, 0.0, 300.0);
  const f64 crest = max_upwind_slope(g, 20, 4, 1.0, 0.0, 300.0);
  CHECK(lee > 0.0);       // sheltered: the ridge stands upwind
  CHECK(crest < 0.0);     // exposed: the ground falls away upwind of the crest
  CHECK(windward < lee);  // the windward slope is less sheltered than the lee
  const f64 flat[4] = {0.0, 0.0, 0.0, 0.0};
  CHECK(max_upwind_slope(Heights{flat, 2, 2, 10.0}, 1, 1, 1.0, 0.0, 100.0) == 0.0);
}

// **The calibration set** (with the passage below): the vertical modulus 3 was chosen on this case
// and the passage's, so it cannot judge the modulus. The bounds are the four LES runs' spread round
// one measurement (1.612 H, a cube in a channel flow); the model's 1.451 H is Fackrell's prescribed
// 1.452 H surviving the step (1.365 H before it as this reads it, a straight line between cell
// centres across a law that meets zero with no slope), so the case is loose: it tests the formula
// and that the step does not destroy it, not the solver's own answer. With the cavity's form
// before W352 (2026-12-23) the two were 1.491 and 1.454 H.
TEST_CASE("wind_field: calibration: behind a cube the floor's wind reattaches in the LES spread") {
  const Box cube{40.0, 40.0, 10.0, 10.0, 20.0};
  BlockDesc desc = cube_desc(&cube);
  BlockField zones, solved;
  desc.solve = false;
  REQUIRE(build_block_field(desc, zones));
  desc.solve = true;
  REQUIRE(build_block_field(desc, solved));
  const f64 before = reattachment(zones, 50.0, 15, 16) / 20.0;
  const f64 after = reattachment(solved, 50.0, 15, 16) / 20.0;
  MESSAGE("cube reattachment / H: zones ", before, ", solved ", after,
          " (Martinuzzi and Tropea "
          "1.612, LES 1.43 to 1.72); iterations ",
          solved.iterations);
  CHECK(after > 1.43);
  CHECK(after < 1.72);
  // The floor's wind in the cavity blows back towards the face (its strength is the cavity
  // profile's, which no measurement read tonight checks: docs/subsystems/wind_field.md), and the
  // gusts are the cavity's.
  MESSAGE("the floor 3.75 m behind the face: ", response_at(solved, 21, 0, 15).along,
          " of the free wind at 1.25 m");
  CHECK(response_at(solved, 21, 0, 15).along < 0.0);
  CHECK(response_at(solved, 21, 0, 15).turbulence == doctest::Approx(k_cavity_turbulence));
}

TEST_CASE("wind_field: the mass-consistent step leaves the divergence under its tolerance") {
  const Box cube{40.0, 40.0, 10.0, 10.0, 20.0};
  BlockDesc desc = cube_desc(&cube);
  BlockField f;
  REQUIRE(build_block_field(desc, f));
  MESSAGE("divergence before ", f.divergence_before, ", after ", f.divergence_after,
          ", iterations ", f.iterations);
  CHECK(f.iterations < desc.max_iterations);
  CHECK(f.divergence_after < desc.tolerance);
  CHECK(f.divergence_before > 100.0 * f.divergence_after);
}

// **The calibration set** (with the cube above): the vertical modulus 3 was chosen on this case.
// Blocken et al. 2007: through a passage between two parallel buildings the flow is at most 8 %
// over the free field's. Two 20 by 30 by 20 m blocks side by side across the wind, a 10 m gap, in
// a domain that confines the flow (24 % frontal blockage; the page's sweep shows how much of the
// ratio is the box's doing).
TEST_CASE("wind_field: calibration: a passage between two buildings is no nozzle") {
  Box blocks[2];
  BlockDesc desc = passage_desc(blocks, 64, 20, 40, 60.0, 50.0);
  BlockField f;
  REQUIRE(build_block_field(desc, f));
  // The plane through the blocks' middle (x 60 m, face 24), the gap z 45 to 55 (cells 18 to 22),
  // from the ground to the roofs (8 cells).
  const f64 ratio = flow_ratio(f, 24, 18, 22, 8);
  MESSAGE("passage flow over the free field's: ", ratio, "; along at 2 m in the gap's middle ",
          along_at_2m(f, 23, 20), " of the free wind there");
  CHECK(ratio <= 1.08);
  CHECK(ratio > 0.5);
  // URock's equal moduli (1 and 1) push the blocked wind through the gap instead of over the
  // roofs: the Venturi effect the measurements deny. Why the reference's vertical modulus is 3.
  desc.alpha_v = 1.0;
  BlockField equal;
  REQUIRE(build_block_field(desc, equal));
  const f64 equal_ratio = flow_ratio(equal, 24, 18, 22, 8);
  MESSAGE("with equal moduli: ", equal_ratio, "; along at 2 m ", along_at_2m(equal, 23, 20));
  CHECK(equal_ratio > 1.08);
}

// **The held-out case**: the modulus was not chosen on it. Blocken, Moonen, Stathopoulos and
// Carmeliet 2008 (J. Eng. Mech. 134(12); its abstract and the search's excerpts, the paper itself
// not read): through a converging passage between two perpendicular buildings the flow rate stays
// below the free field's at every passage width they tried. Here two long narrow slabs, 60 by 10
// by 20 m, at right angles to each other and each at 45 degrees to the wind, open upwind and
// leaving a gap of about 20 m (one height) at their downwind ends. The source's own dimensions
// and widths were not read, so the configuration is the kind theirs is, not theirs; the domain
// confines the flow as the passage's does (about 25 % frontal blockage).
// **The row's open promise** (W214): the model gives 1.21 of the free field's flow (1.58 with
// URock's moduli) where the source finds under 1, so the tuned modulus cuts the excess from 0.58
// to 0.21 and does not remove it. Committed failing, `may_fail`, and never mended by retuning the
// modulus: the next leg's moduli and zones are what it waits for (docs/subsystems/wind_field.md).
TEST_CASE("wind_field: held out: a converging passage carries less than the free field" *
          doctest::may_fail()) {
  const f64 r = 0.70710678118654752;
  Box arms[2] = {{110.0 - 30.0 * r, 93.6 + 30.0 * r, 30.0, 5.0, 20.0, r, -r},
                 {110.0 - 30.0 * r, 66.4 - 30.0 * r, 30.0, 5.0, 20.0, r, r}};
  BlockDesc desc;
  desc.boxes = arms;
  desc.box_count = 2;
  desc.nx = 80;
  desc.ny = 20;
  desc.nz = 64;
  desc.cell_m = 2.5;
  desc.cell_y_m = 2.5;
  BlockField f;
  REQUIRE(build_block_field(desc, f));
  // The plane at x 107.5 m (face 43), across the slabs' downwind ends: the gap is the run of open
  // cells either side of the centre z 80 m in the two columns that share the face.
  const u32 face = 43;
  auto open = [&](u32 k) {
    return f.solid[(k * f.ny) * f.nx + face - 1] == 0 && f.solid[(k * f.ny) * f.nx + face] == 0;
  };
  u32 k0 = 32, k1 = 32;
  while (k0 > 0 && open(k0 - 1))
    --k0;
  while (k1 < f.nz && open(k1))
    ++k1;
  REQUIRE(k0 > 0);
  REQUIRE(k1 < f.nz);
  const f64 ratio = flow_ratio(f, face, k0, k1, 8);
  desc.alpha_v = 1.0;
  BlockField equal;
  REQUIRE(build_block_field(desc, equal));
  MESSAGE("converging passage, gap ", static_cast<f64>(k1 - k0) * 2.5,
          " m: flow over the free "
          "field's ",
          ratio, " (the source: under 1 at every width), along at 2 m ", along_at_2m(f, face, 32),
          "; with equal moduli ", flow_ratio(equal, face, k0, k1, 8));
  CHECK(ratio < 1.0);
}

// A box's axis is read: an oblong 10 by 20 m box turned a quarter stands on the cells of the same
// box with its sides swapped, and not on the cells of the box unturned.
TEST_CASE("wind_field: a build is the same bytes twice, and an oblong turned a quarter is read") {
  const Box cube{40.0, 40.0, 10.0, 10.0, 20.0};
  BlockDesc desc = cube_desc(&cube);
  BlockField a, b;
  REQUIRE(build_block_field(desc, a));
  REQUIRE(build_block_field(desc, b));
  REQUIRE(a.u.size() == b.u.size());
  CHECK(std::memcmp(a.u.data(), b.u.data(), a.u.size() * sizeof(f64)) == 0);
  CHECK(std::memcmp(a.w.data(), b.w.data(), a.w.size() * sizeof(f64)) == 0);
  const Box turned{40.0, 40.0, 5.0, 10.0, 20.0, 0.0, 1.0};  // its x axis along +z
  const Box swapped{40.0, 40.0, 10.0, 5.0, 20.0};
  const Box unturned{40.0, 40.0, 5.0, 10.0, 20.0};
  BlockField ft, fs, fu;
  REQUIRE(build_block_field(cube_desc(&turned), ft));
  REQUIRE(build_block_field(cube_desc(&swapped), fs));
  REQUIRE(build_block_field(cube_desc(&unturned), fu));
  u32 same = 0, differ = 0;
  for (u32 n = 0; n < ft.solid.size(); ++n) {
    same += ft.solid[n] == fs.solid[n] ? 1u : 0u;
    differ += ft.solid[n] != fu.solid[n] ? 1u : 0u;
  }
  CHECK(same == ft.solid.size());
  CHECK(differ > 0u);
}

TEST_CASE("wind_field: four bytes keep a response to a 64th and say when they clamp") {
  const Response r{0.73, -0.41, 0.12, 1.5};
  bool clamped = true;
  const Response back = decode(encode(r, &clamped));
  CHECK_FALSE(clamped);
  CHECK(std::fabs(back.along - r.along) <= 1.0 / 64.0);
  CHECK(std::fabs(back.across - r.across) <= 1.0 / 64.0);
  CHECK(std::fabs(back.up - r.up) <= 1.0 / 64.0);
  CHECK(std::fabs(back.turbulence - r.turbulence) <= 1.0 / 128.0);
  // A tower's foot at three times the free wind is inside the range now.
  CHECK(decode(encode(Response{3.0, -3.0, 0.0, 1.0})).along == doctest::Approx(3.0));
  const Encoded e = encode(Response{5.0, -5.0, 0.0, 9.0}, &clamped);
  CHECK(clamped);
  CHECK(e.along == 127);
  CHECK(e.across == -128);
  CHECK(e.turbulence == 255);
}

// A build whose layer the encoding clamps says how many cells it clamped: a 160 m tower over rough
// ground (z0 1 m), whose floor's response at 1.25 m reaches 4.07 of the free wind there and clamps
// two cells at +-4; a cube over the default ground clamps none. The tower was 120 m until W352
// (2026-12-23): under the cavity's former law its floor reached 4.16 and clamped two cells, and
// under URock's B3 it stays inside 3.63 and clamps none, so the case had no clamp left to count.
// The taller tower gives it one again; the check itself is as it was.
TEST_CASE("wind_field: a layer the encoding clamps counts its clamped cells") {
  const Box tower{40.0, 40.0, 10.0, 10.0, 160.0};
  BlockDesc desc = cube_desc(&tower);
  desc.ny = 80;
  desc.z0_m = 1.0;
  BlockField f;
  REQUIRE(build_block_field(desc, f));
  Vector<Encoded> layer;
  const u32 tower_clamped = encode_layer(f, 0, layer);
  CHECK(layer.size() == f.nx * f.nz);
  const Box cube{40.0, 40.0, 10.0, 10.0, 20.0};
  BlockField c;
  REQUIRE(build_block_field(cube_desc(&cube), c));
  const u32 cube_clamped = encode_layer(c, 0, layer);
  MESSAGE("cells clamped at the floor: the tower ", tower_clamped, ", the cube ", cube_clamped);
  CHECK(tower_clamped > 0u);
  CHECK(cube_clamped == 0u);
}

TEST_CASE("wind_field: a desc is validated at the door") {
  BlockDesc open;
  open.box_count = 3;  // and no boxes: the open field, not a fault
  BlockField f;
  std::string error;
  REQUIRE(build_block_field(open, f, &error));
  CHECK(error.empty());
  u32 solid = 0;
  for (u32 n = 0; n < f.solid.size(); ++n)
    solid += f.solid[n];
  CHECK(solid == 0u);
  CHECK(response_at(f, 5, 3, 5).along == doctest::Approx(1.0));
  CHECK(f.divergence_after < 1e-12);

  auto refused = [](BlockDesc d) {
    BlockField out;
    std::string why;
    const bool built = build_block_field(d, out, &why);
    MESSAGE("refused: ", why);
    return !built && !why.empty() && out.u.empty();
  };
  BlockDesc d;
  d.z0_m = 0.0;
  CHECK(refused(d));
  d = BlockDesc{};
  d.z0_m = -0.1;
  CHECK(refused(d));
  d = BlockDesc{};
  d.ref_m = d.z0_m;
  CHECK(refused(d));
  d = BlockDesc{};
  d.nx = 65536;
  d.ny = 65536;
  d.nz = 1;
  CHECK(refused(d));
  d = BlockDesc{};
  d.nx = 4096;
  d.ny = 4096;
  d.nz = 256;  // 2^32 cells, past the index type
  CHECK(refused(d));
  d = BlockDesc{};
  d.nz = 0;
  CHECK(refused(d));
  d = BlockDesc{};
  d.sor_omega = 2.0;
  CHECK(refused(d));
  d = BlockDesc{};
  d.sor_omega = -0.5;  // 0 is the fit; below it is refused
  CHECK(refused(d));
}

// **The over-relaxation** (W293; wind_field.md, "The solve"): 0, the default, is Young's optimum
// for the line iteration by the page's formula (on the default grid, 32 × 16 × 32 cells of 2 m with
// α 1 and 3, every angle is π / 33); a named ω inside (0, 2) is the solve's exactly, so the fitted
// value given back builds the same faces to the bit, and ω 1 (line Gauss–Seidel) takes more sweeps.
TEST_CASE("wind_field: the solve's over-relaxation is fitted at 0 and taken as given otherwise") {
  const Box box{20.0, 30.0, 4.0, 6.0, 10.0, 1.0, 0.0};
  BlockDesc fit;
  fit.boxes = &box;
  fit.box_count = 1;
  BlockField fitted;
  REQUIRE(build_block_field(fit, fitted));
  const f64 cx = 1.0 / 4.0, cy = 9.0 / 4.0, c = std::cos(3.14159265358979323846 / 33.0);
  const f64 mu = 2.0 * cx * (c + c) / (4.0 * cx + 2.0 * cy * (1.0 - c));
  CHECK(fitted.omega == doctest::Approx(2.0 / (1.0 + std::sqrt(1.0 - mu * mu))));
  CHECK(fitted.omega > 1.0);
  CHECK(fitted.omega < 2.0);
  BlockDesc named = fit;
  named.sor_omega = fitted.omega;
  BlockField same;
  REQUIRE(build_block_field(named, same));
  CHECK(same.omega == fitted.omega);
  CHECK(same.iterations == fitted.iterations);
  REQUIRE(same.u.size() == fitted.u.size());
  CHECK(std::memcmp(same.u.data(), fitted.u.data(), fitted.u.size() * sizeof(f64)) == 0);
  named.sor_omega = 1.0;
  BlockField plain;
  REQUIRE(build_block_field(named, plain));
  MESSAGE("fitted omega ", fitted.omega, ": ", fitted.iterations,
          " sweeps; omega 1: ", plain.iterations);
  CHECK(plain.omega == 1.0);
  CHECK(plain.divergence_after < named.tolerance);
  CHECK(plain.iterations > fitted.iterations);
}

// **The same bytes from every toolchain** (docs/subsystems/wind_field.md, "Determinism"): the
// sector table is exact on the axes and unit everywhere, and a build turned off the grid, among
// three boxes one of them yawed, encodes its floor and its 6 m layer to bytes whose hash is pinned:
// taken on MSVC (x64, msvc-release and msvc-debug) and reproduced by Clang 18 (linux-clang-debug)
// and GCC 13 (linux-gcc-release) until W352, whose value was taken on those two and is MSVC's to
// reproduce (below). A move of it is a change of the build's arithmetic, said in the commit.
TEST_CASE("wind_field: the sector table and an encoded build are the same bytes everywhere") {
  CHECK(sector_to(0).x == 1.0);
  CHECK(sector_to(0).z == 0.0);
  CHECK(sector_to(4).x == 0.0);
  CHECK(sector_to(4).z == 1.0);
  CHECK(sector_to(8).x == -1.0);
  CHECK(sector_to(12).z == -1.0);
  for (u32 s = 0; s < k_sectors; ++s) {
    const SectorTo to = sector_to(s);
    CHECK(std::fabs(to.x * to.x + to.z * to.z - 1.0) < 1.0e-15);
    const f64 a = static_cast<f64>(s) * 3.14159265358979323846 / 8.0;
    CHECK(std::fabs(to.x - std::cos(a)) < 1.0e-15);
    CHECK(std::fabs(to.z - std::sin(a)) < 1.0e-15);
  }
  const Box boxes[3] = {{30.0, 40.0, 8.0, 8.0, 16.0},
                        {62.0, 28.0, 12.0, 5.0, 24.0, det::cos(0.5), det::sin(0.5)},
                        {58.0, 66.0, 6.0, 14.0, 10.0, det::cos(-0.3), det::sin(-0.3)}};
  BlockDesc desc;
  desc.boxes = boxes;
  desc.box_count = 3;
  desc.nx = 40;
  desc.ny = 12;
  desc.nz = 40;
  desc.cell_m = 2.5;
  desc.cell_y_m = 2.0;
  desc.origin_x = 12.0;
  desc.origin_z = -18.0;
  desc.sector = 3;
  desc.z0_m = 0.5;
  BlockField f;
  REQUIRE(build_block_field(desc, f));
  u64 hash = 0xcbf29ce484222325ull;  // FNV-1a over the two layers' bytes and the sweeps
  const auto mix = [&hash](const void* data, size_t bytes) {
    const u8* p = static_cast<const u8*>(data);
    for (size_t n = 0; n < bytes; ++n)
      hash = (hash ^ p[n]) * 0x100000001b3ull;
  };
  u32 solid = 0;
  for (u32 n = 0; n < f.solid.size(); ++n)
    solid += f.solid[n];
  Vector<Encoded> layer;
  for (u32 j : {0u, 3u}) {
    CHECK(encode_layer(f, j, layer) == 0u);
    mix(layer.data(), layer.size() * sizeof(Encoded));
  }
  mix(&f.iterations, sizeof(f.iterations));
  mix(&solid, sizeof(solid));
  // And the faces themselves, every bit: the encoding's 1/32 steps hide a last bit, so this is what
  // a toolchain that computed one face differently would move. It records the bytes the three
  // toolchains agree on; it does not by itself prove the C library is off the build's path (with
  // std::pow and std::log put back the hash did not move on MSVC, whose answers at these arguments
  // are the ports' to the bit). What holds that today is the code as read: no libm call is left on
  // the build's path and the sector table is literal constants (roadmap T248: a lint for it).
  u64 faces = 0xcbf29ce484222325ull;
  std::swap(faces, hash);
  mix(f.u.data(), f.u.size() * sizeof(f64));
  mix(f.v.data(), f.v.size() * sizeof(f64));
  mix(f.w.data(), f.w.size() * sizeof(f64));
  std::swap(faces, hash);
  MESSAGE("golden: solid ", solid, ", sweeps ", f.iterations, ", encoded ", hash, ", faces ",
          faces);
  CHECK(solid == 288u);
  // Moved by W293 (2026-12-06): the vertical line solve at its fitted ω leaves λ, and so every
  // face, at another point inside the tolerance, in 16 sweeps where the point relaxation took 48.
  // Moved by W352 (2026-12-23): the cavity's zone is URock's B3, so every face a cavity reaches
  // and every face the step moves after it changed (0x1184aed29f243e56 and 0x14e55c59065ee8cd
  // before). Taken on Clang 18 (linux-clang-debug) and GCC 13 (linux-gcc-release), which agree;
  // MSVC has not run it and must reproduce it.
  CHECK(hash == 0xd8b0ca239e709919ull);
  CHECK(faces == 0x678578317825b862ull);
  desc.sector = k_sectors;  // a seventeenth sector is refused, never wrapped
  std::string error;
  CHECK_FALSE(build_block_field(desc, f, &error));
  CHECK(error == "the sector is not one of the sixteen");
}

// **The zones binned are the zones** (W271; wind_field.md, "What a place's zones look at"): a
// lattice of 100 blocks, some turned, in a grid of 4 m cells, the wind on a diagonal sector. The
// binned build visits a place's handful of boxes, where the unbinned one visits all 100 at every
// place, and its faces, gusts and solid cells are the same bits: a box outside a place's bin gives
// it nothing, and the wake's product keeps the boxes' order. Without the bins a sector costs its
// cells times its boxes, which on a city's core tile is hours (W276).
TEST_CASE("wind_field: the zones binned are the zones every box gives, with a handful a place") {
  Box boxes[100];
  for (u32 n = 0; n < 100; ++n) {
    const f64 turn = (n % 3 == 0) ? 0.6 : 0.0;
    boxes[n] = Box{40.0 + 30.0 * static_cast<f64>(n % 10),
                   40.0 + 30.0 * static_cast<f64>(n / 10),
                   6.0 + static_cast<f64>(n % 4),
                   5.0 + static_cast<f64>(n % 3),
                   8.0 + static_cast<f64>((n * 7) % 13),
                   turn == 0.0 ? 1.0 : 0.8,
                   turn == 0.0 ? 0.0 : 0.6};
  }
  BlockDesc d;
  d.boxes = boxes;
  d.box_count = 100;
  d.nx = 96;
  d.ny = 12;
  d.nz = 96;
  d.cell_m = 4.0;
  d.cell_y_m = 2.0;
  d.origin_x = -20.0;
  d.origin_z = 0.0;
  d.sector = 2;
  d.z0_m = 0.5;
  d.solve = false;
  BlockField binned, every;
  REQUIRE(build_block_field(d, binned));
  d.bin = false;
  REQUIRE(build_block_field(d, every));
  const f64 per_binned =
      static_cast<f64>(binned.zone_visits) / static_cast<f64>(binned.zone_places);
  const f64 per_every = static_cast<f64>(every.zone_visits) / static_cast<f64>(every.zone_places);
  MESSAGE("a place's comparisons: binned ", per_binned, ", every box ", per_every, " (",
          binned.zone_places, " places)");
  CHECK(binned.zone_places == every.zone_places);
  CHECK(per_every == 100.0);
  CHECK(per_binned < 20.0);
  REQUIRE(binned.u.size() == every.u.size());
  CHECK(std::memcmp(binned.u.data(), every.u.data(), every.u.size() * sizeof(f64)) == 0);
  CHECK(std::memcmp(binned.turbulence.data(), every.turbulence.data(),
                    every.turbulence.size() * sizeof(f64)) == 0);
  CHECK(std::memcmp(binned.solid.data(), every.solid.data(), every.solid.size()) == 0);
}

namespace {

// **The point relaxation the build solved with until W293, kept only here** (wind_field.md, "The
// solve"): Gauss–Seidel cell by cell at a fixed ω of 1.8 in one order, the divergence read every
// sixteenth sweep, then the faces moved by λ's gradient, as `build_block_field` did. The case below
// holds the line solve to it; nothing at run time calls it.
struct PointSolve {
  BlockField field;
  u32 sweeps = 0;
};
PointSolve point_relaxation(BlockDesc desc) {
  PointSolve out;
  desc.solve = false;
  BlockField& f = out.field;
  REQUIRE(build_block_field(desc, f));
  const u32 nx = f.nx, ny = f.ny, nz = f.nz;
  const auto cell = [&](u32 i, u32 j, u32 k) { return (k * ny + j) * nx + i; };
  const auto ui = [&](u32 i, u32 j, u32 k) { return (k * ny + j) * (nx + 1) + i; };
  const auto vi = [&](u32 i, u32 j, u32 k) { return (k * (ny + 1) + j) * nx + i; };
  const f64 h = f.cell_m, hy = f.cell_y_m;
  const f64 cx = desc.alpha_h * desc.alpha_h / (h * h);
  const f64 cy = desc.alpha_v * desc.alpha_v / (hy * hy);
  const u32 cells = nx * ny * nz;
  Vector<f64> lambda, div0;
  Vector<u8> faces;
  lambda.resize(cells, 0.0);
  div0.resize(cells, 0.0);
  faces.resize(cells, u8{0});
  for (u32 k = 0; k < nz; ++k)
    for (u32 j = 0; j < ny; ++j)
      for (u32 i = 0; i < nx; ++i) {
        const u32 c = cell(i, j, k);
        if (f.solid[c]) continue;
        div0[c] = (f.u[ui(i + 1, j, k)] - f.u[ui(i, j, k)]) / h +
                  (f.v[vi(i, j + 1, k)] - f.v[vi(i, j, k)]) / hy +
                  (f.w[cell(i, j, k) + nx * ny] - f.w[cell(i, j, k)]) / h;
        u8 m = 0;
        if (i == 0 || !f.solid[c - 1]) m |= 1u;
        if (i + 1 == nx || !f.solid[c + 1]) m |= 2u;
        if (j > 0 && !f.solid[c - nx]) m |= 4u;
        if (j + 1 == ny || !f.solid[c + nx]) m |= 8u;
        if (k == 0 || !f.solid[c - nx * ny]) m |= 16u;
        if (k + 1 == nz || !f.solid[c + nx * ny]) m |= 32u;
        faces[c] = m;
      }
  const auto neighbours = [&](u32 i, u32 j, u32 k, u8 m, f64& sum, f64& weight) {
    const u32 c = cell(i, j, k);
    sum = 0.0;
    weight = 0.0;
    // Each open face: its weight, and its neighbour's λ (0 past an open side of the domain).
    const bool open[6] = {(m & 1u) != 0, (m & 2u) != 0,  (m & 4u) != 0,
                          (m & 8u) != 0, (m & 16u) != 0, (m & 32u) != 0};
    const bool inside[6] = {i > 0, i + 1 < nx, true, j + 1 < ny, k > 0, k + 1 < nz};
    const u32 at[6] = {c - 1, c + 1, c - nx, c + nx, c - nx * ny, c + nx * ny};
    const f64 coupling[6] = {cx, cx, cy, cy, cx, cx};
    for (u32 n = 0; n < 6; ++n) {
      if (!open[n]) continue;
      weight += coupling[n];
      if (inside[n]) sum += coupling[n] * lambda[at[n]];
    }
  };
  u32 it = 0;
  for (; it < desc.max_iterations; ++it) {
    for (u32 k = 0; k < nz; ++k)
      for (u32 j = 0; j < ny; ++j)
        for (u32 i = 0; i < nx; ++i) {
          const u32 c = cell(i, j, k);
          if (f.solid[c] || faces[c] == 0) continue;
          f64 sum, weight;
          neighbours(i, j, k, faces[c], sum, weight);
          lambda[c] += 1.8 * ((sum + 2.0 * div0[c]) / weight - lambda[c]);
        }
    if ((it & 15u) != 15u) continue;
    f64 worst = 0.0;
    for (u32 k = 0; k < nz; ++k)
      for (u32 j = 0; j < ny; ++j)
        for (u32 i = 0; i < nx; ++i) {
          const u32 c = cell(i, j, k);
          if (f.solid[c]) continue;
          f64 sum, weight;
          neighbours(i, j, k, faces[c], sum, weight);
          worst = std::max(worst, std::fabs(div0[c] + 0.5 * (sum - weight * lambda[c])) * h);
        }
    if (worst < desc.tolerance) {
      ++it;
      break;
    }
  }
  out.sweeps = it;
  const auto lam = [&](i64 i, i64 j, i64 k) -> f64 {
    if (i < 0 || j < 0 || k < 0 || i >= i64{nx} || j >= i64{ny} || k >= i64{nz}) return 0.0;
    return lambda[cell(static_cast<u32>(i), static_cast<u32>(j), static_cast<u32>(k))];
  };
  const auto solid_at = [&](i64 i, i64 j, i64 k) -> bool {
    if (j < 0) return true;
    if (i < 0 || k < 0 || i >= i64{nx} || j >= i64{ny} || k >= i64{nz}) return false;
    return f.solid[cell(static_cast<u32>(i), static_cast<u32>(j), static_cast<u32>(k))] != 0;
  };
  const f64 gx = 0.5 * desc.alpha_h * desc.alpha_h / h;
  const f64 gy = 0.5 * desc.alpha_v * desc.alpha_v / hy;
  for (u32 k = 0; k < nz; ++k)
    for (u32 j = 0; j < ny; ++j)
      for (u32 i = 0; i <= nx; ++i)
        if (!solid_at(i64{i} - 1, j, k) && !solid_at(i, j, k))
          f.u[ui(i, j, k)] += gx * (lam(i, j, k) - lam(i64{i} - 1, j, k));
  for (u32 k = 0; k < nz; ++k)
    for (u32 j = 0; j <= ny; ++j)
      for (u32 i = 0; i < nx; ++i)
        if (!solid_at(i, i64{j} - 1, k) && !solid_at(i, j, k))
          f.v[vi(i, j, k)] += gy * (lam(i, j, k) - lam(i, i64{j} - 1, k));
  for (u32 k = 0; k <= nz; ++k)
    for (u32 j = 0; j < ny; ++j)
      for (u32 i = 0; i < nx; ++i)
        if (!solid_at(i, j, i64{k} - 1) && !solid_at(i, j, k))
          f.w[(k * ny + j) * nx + i] += gx * (lam(i, j, k) - lam(i, j, i64{k} - 1));
  f.iterations = it;
  f.divergence_after = max_divergence(f);
  return out;
}

}  // namespace

// **The line solve against the point relaxation it replaced** (W293; wind_field.md, "The solve"):
// a block of a city at a city tile's cells, 4 m across and 2 m up (the vertical coupling 36 times
// the horizontal), twelve boxes 8 to 30 m high on a diagonal sector, under a lid at 120 m: 60
// layers, about the outskirts tile's sector grids' 62, and four heights of these boxes where a
// tile's rule would give 2.5 (the ratio grows with the grid's height, and at 60 m it was 7.5, 32
// sweeps against 240, measured in msvc-release, so the bar holds here and not on a lower lid; the
// city tiles' 23 to 28 times are the page's). Both solves leave the
// divergence under the tolerance; the line solve does it in under a tenth of the sweeps; and the
// field they leave is the same solid cells and, encoded, the same bytes at every cell of every
// layer to within one of the encoding's steps (1/32 of the free wind), with how many cells take a
// step printed.
TEST_CASE("wind_field: the line solve reaches the tolerance in a tenth of the point sweeps") {
  Box boxes[12];
  for (u32 n = 0; n < 12; ++n)
    boxes[n] = Box{40.0 + 36.0 * static_cast<f64>(n % 4),
                   44.0 + 40.0 * static_cast<f64>(n / 4),
                   6.0 + static_cast<f64>(n % 3) * 2.0,
                   5.0 + static_cast<f64>(n % 2) * 3.0,
                   8.0 + static_cast<f64>((n * 5) % 12) * 2.0,
                   n % 3 == 0 ? 0.8 : 1.0,
                   n % 3 == 0 ? 0.6 : 0.0};
  BlockDesc d;
  d.boxes = boxes;
  d.box_count = 12;
  d.nx = 48;
  d.ny = 60;
  d.nz = 48;
  d.cell_m = 4.0;
  d.cell_y_m = 2.0;
  d.origin_x = -10.0;
  d.origin_z = -20.0;
  d.sector = 1;
  d.z0_m = 0.5;
  BlockField line;
  REQUIRE(build_block_field(d, line));
  const PointSolve point = point_relaxation(d);
  const BlockField& old = point.field;
  u32 stepped = 0, beyond = 0, solid_differ = 0;
  Vector<Encoded> a, b;
  for (u32 j = 0; j < line.ny; ++j) {
    encode_layer(line, j, a);
    encode_layer(old, j, b);
    REQUIRE(a.size() == b.size());
    for (u32 n = 0; n < a.size(); ++n) {
      const i32 most = std::max({std::abs(i32{a[n].along} - i32{b[n].along}),
                                 std::abs(i32{a[n].across} - i32{b[n].across}),
                                 std::abs(i32{a[n].up} - i32{b[n].up})});
      stepped += most == 1 ? 1u : 0u;
      beyond += most > 1 ? 1u : 0u;
    }
  }
  for (u32 n = 0; n < line.solid.size(); ++n)
    solid_differ += line.solid[n] != old.solid[n] ? 1u : 0u;
  MESSAGE("sweeps: line ", line.iterations, " at the fitted omega ", line.omega, ", point ",
          point.sweeps, " at 1.8; divergence left ", line.divergence_after, " and ",
          old.divergence_after, "; encoded cells a step apart ", stepped, ", more than a step ",
          beyond, " of ", line.nx * line.ny * line.nz);
  CHECK(solid_differ == 0u);
  CHECK(line.divergence_after < d.tolerance);
  CHECK(old.divergence_after < d.tolerance);
  CHECK(10u * line.iterations <= point.sweeps);
  CHECK(beyond == 0u);
}

namespace {

// A stop that answers false `after` times and then true, counting the times it is asked.
struct StopAfter {
  mutable u32 calls = 0;
  u32 after = 0;
};
bool stop_after(const void* context) noexcept {
  const StopAfter* s = static_cast<const StopAfter*>(context);
  return ++s->calls > s->after;
}

}  // namespace

// **A stop is answered at the next sweep** (W271; wind_field.md, "What a load waits for"): a city
// tile's sector is up to `max_iterations` sweeps of millions of cells, so the renderer's release
// asks the solve itself. Asked before each sweep and answering true at its sixth asking, the build
// gives up with five sweeps done, counted in sweeps and never in time; unasked, the same desc
// solves to its tolerance.
TEST_CASE("wind_field: a stop asked during the solve gives the build up at the next sweep") {
  const Box block[1] = {Box{48.0, 48.0, 6.0, 6.0, 12.0, 1.0, 0.0}};
  BlockDesc d;
  d.boxes = block;
  d.box_count = 1;
  d.nx = 24;
  d.ny = 12;
  d.nz = 24;
  d.cell_m = 4.0;
  d.cell_y_m = 2.0;
  d.sector = 0;
  d.z0_m = 0.5;
  BlockField whole;
  REQUIRE(build_block_field(d, whole));
  CHECK(whole.iterations > 5u);
  StopAfter stop;
  stop.after = 5;
  d.stop = &stop_after;
  d.stop_context = &stop;
  BlockField stopped;
  std::string error;
  CHECK_FALSE(build_block_field(d, stopped, &error));
  CHECK(error == "the build was stopped");
  CHECK(stopped.iterations == 5u);
  CHECK(stop.calls == 6u);
}

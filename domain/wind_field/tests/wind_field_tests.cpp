// The wind field's reference held to the literature's own numbers (docs/subsystems/wind_field.md,
// "How it is tested"; the numbers are docs/experiments/wind-among-obstacles.md's).
#include <domain/wind_field/wind_field.h>

#include <doctest/doctest.h>

#include <cmath>
#include <cstring>
#include <string_view>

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

}  // namespace

TEST_CASE("wind_field declares a determinism stance") {
  CHECK(std::string_view{k_determinism} == "derived");
  CHECK(k_sectors == 16u);
}

TEST_CASE("wind_field: a block's cavity and displacement are Fackrell's and URock's lengths") {
  // A cube: 1.452 H, inside the LES range ERCOFTAC gives about Martinuzzi and Tropea's measured
  // 1.612 H (1.43 to 1.72 H).
  CHECK(cavity_length(1.0, 1.0, 1.0) == doctest::Approx(1.8 / 1.24));
  CHECK(cavity_length(20.0, 20.0, 20.0) / 20.0 > 1.43);
  CHECK(cavity_length(20.0, 20.0, 20.0) / 20.0 < 1.72);
  // A slab four times as wide as tall, a tower a quarter: the grounding page's 3.7 H and 0.64 H.
  CHECK(cavity_length(4.0, 1.0, 1.0) == doctest::Approx(3.673).epsilon(1e-3));
  CHECK(cavity_length(0.25, 0.25, 1.0) == doctest::Approx(0.643).epsilon(2e-3));
  CHECK(displacement_length(1.0, 1.0) == doctest::Approx(1.5 / 1.8));
  CHECK(cavity_length(0.0, 1.0, 1.0) == 0.0);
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

TEST_CASE("wind_field: behind a cube the floor's wind reattaches inside the measured range") {
  const Box cube{40.0, 40.0, 10.0, 10.0, 0.0, 20.0};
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
  const Box cube{40.0, 40.0, 10.0, 10.0, 0.0, 20.0};
  BlockDesc desc = cube_desc(&cube);
  BlockField f;
  REQUIRE(build_block_field(desc, f));
  MESSAGE("divergence before ", f.divergence_before, ", after ", f.divergence_after,
          ", iterations ", f.iterations);
  CHECK(f.iterations < desc.max_iterations);
  CHECK(f.divergence_after < desc.tolerance);
  CHECK(f.divergence_before > 100.0 * f.divergence_after);
}

TEST_CASE("wind_field: a passage between two buildings is no nozzle") {
  // Blocken et al. 2007: through a passage between two parallel buildings the flow is at most 8 %
  // over the free field's. Two 20 by 30 by 20 m blocks side by side across the wind, a 10 m gap.
  const Box blocks[2] = {{60.0, 30.0, 10.0, 15.0, 0.0, 20.0}, {60.0, 70.0, 10.0, 15.0, 0.0, 20.0}};
  BlockDesc desc;
  desc.boxes = blocks;
  desc.box_count = 2;
  desc.nx = 64;
  desc.ny = 20;
  desc.nz = 40;
  desc.cell_m = 2.5;
  desc.cell_y_m = 2.5;
  BlockField f;
  REQUIRE(build_block_field(desc, f));
  // The plane through the blocks' middle (x 60 m, face 24), the gap z 45 to 55 (cells 18 to 22),
  // from the ground to the roofs (8 cells).
  const f64 ratio = flow_ratio(f, 24, 18, 22, 8);
  MESSAGE("passage flow over the free field's: ", ratio);
  CHECK(ratio <= 1.08);
  CHECK(ratio > 0.5);
  // URock's equal moduli (1 and 1) push the blocked wind through the gap instead of over the
  // roofs: the Venturi effect the measurements deny. Why the reference's vertical modulus is 3.
  desc.alpha_v = 1.0;
  BlockField equal;
  REQUIRE(build_block_field(desc, equal));
  const f64 equal_ratio = flow_ratio(equal, 24, 18, 22, 8);
  MESSAGE("with equal moduli: ", equal_ratio);
  CHECK(equal_ratio > 1.08);
}

TEST_CASE("wind_field: a build is the same bytes twice, and a cube turned a quarter stands alike") {
  const Box cube{40.0, 40.0, 10.0, 10.0, 0.0, 20.0};
  BlockDesc desc = cube_desc(&cube);
  BlockField a, b;
  REQUIRE(build_block_field(desc, a));
  REQUIRE(build_block_field(desc, b));
  REQUIRE(a.u.size() == b.u.size());
  CHECK(std::memcmp(a.u.data(), b.u.data(), a.u.size() * sizeof(f64)) == 0);
  CHECK(std::memcmp(a.w.data(), b.w.data(), a.w.size() * sizeof(f64)) == 0);
  // The cube turned a quarter about its centre: the same solid cells (the yaw is read).
  const Box turned{40.0, 40.0, 10.0, 10.0, 1.5707963267948966, 20.0};
  BlockDesc t = cube_desc(&turned);
  BlockField c;
  REQUIRE(build_block_field(t, c));
  u32 same = 0;
  for (u32 n = 0; n < a.solid.size(); ++n)
    same += a.solid[n] == c.solid[n] ? 1u : 0u;
  CHECK(same == a.solid.size());
}

TEST_CASE("wind_field: four bytes keep a response to a 128th") {
  const Response r{0.73, -0.41, 0.12, 1.5};
  const Response back = decode(encode(r));
  CHECK(std::fabs(back.along - r.along) <= 1.0 / 128.0);
  CHECK(std::fabs(back.across - r.across) <= 1.0 / 128.0);
  CHECK(std::fabs(back.up - r.up) <= 1.0 / 128.0);
  CHECK(std::fabs(back.turbulence - r.turbulence) <= 1.0 / 128.0);
  const Encoded e = encode(Response{5.0, -5.0, 0.0, 9.0});
  CHECK(e.along == 127);
  CHECK(e.across == -128);
  CHECK(e.turbulence == 255);
}

// Which lights reach a point (light_grid.h; R87; docs/subsystems/renderer.md, "Lights by reach"):
// no device. The promise the culled picture rests on — a light whose windowed inverse square is
// above zero at a point has its bit in the point's cell — checked with the shader's f32 arithmetic
// on the distance and on the cell. `lamp_tests.cpp` holds the GPU's culled picture to the
// unculled one's bytes.

#include <domain/gfx/light_grid.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <random>
#include <span>
#include <vector>

using namespace engine;
using namespace engine::gfx;

namespace {

// brdf.slang's `brdf_distance_attenuation`, operation for operation in f32.
f32 attenuation(Vec3 light, f32 radius, Vec3 p) {
  const Vec3 d{light.x - p.x, light.y - p.y, light.z - p.z};
  const f32 distance_sq = d.x * d.x + d.y * d.y + d.z * d.z;
  f32 ratio = distance_sq / std::max(radius * radius, 1e-8f);
  ratio = std::clamp(ratio, 0.0f, 1.0f);
  const f32 window = 1.0f - ratio * ratio;
  return window * window / std::max(distance_sq, 1e-8f);
}

ResolveLight point(Vec3 at, f32 reach) {
  ResolveLight light{};
  light.position_radius = Vec4{at, reach};
  light.color_intensity = Vec4{1.0f, 1.0f, 1.0f, 1.0f};
  light.direction_type = Vec4{0.0f, 0.0f, 0.0f, k_light_point};
  return light;
}

ResolveLight moon() {
  ResolveLight light{};
  light.position_radius = Vec4{0.0f, 1.0f, 0.0f, 0.0f};
  light.color_intensity = Vec4{1.0f, 1.0f, 1.0f, 1e-6f};
  light.direction_type = Vec4{0.0f, 0.0f, 0.0f, k_light_directional};
  return light;
}

bool has_bit(const LightGrid& grid, const std::vector<u32>& cells, u32 cell, u32 light) {
  const u32 bit = light - grid.first;
  return (cells[u64{cell} * grid.words + bit / 32] >> (bit % 32) & 1u) != 0;
}

// Every light that reaches `p` (attenuation above zero) is walked there: a leading one, or a bit
// of the cell the reader finds.
u32 check_point(const std::vector<ResolveLight>& lights, const LightGrid& grid,
                const std::vector<u32>& cells, Vec3 p) {
  u32 reached = 0;
  u32 cell = 0;
  const bool inside = light_grid_cell(grid, p, cell);
  for (u32 i = grid.first; i < lights.size(); ++i) {
    if (!(attenuation(lights[i].position_radius.xyz(), lights[i].position_radius.w, p) > 0.0f))
      continue;
    ++reached;
    REQUIRE(inside);
    CHECK(has_bit(grid, cells, cell, i));
  }
  return reached;
}

// What a reader sums at a point: each light's colour by its attenuation, in f32, over the lights
// its walk visits in the array's order (material.slang, `light_walk_begin` and `light_walk_next`).
// With no grid that is the whole array; with one, the leading lights and then the bits of the
// point's cell, none outside the box. A light whose attenuation is zero is passed over, as
// `light_sample` returning false is by every reader.
struct Summed {
  Vec3 light{};
  std::vector<u32> reaching;  // the lights that added a term, in the order they did
  u32 visited = 0;
  u32 not_clear = 0;  // lights the grid left out whose (d/r)^2 was not over 1 by 0.005
};
Summed sum_at(const std::vector<ResolveLight>& lights, const LightGrid* grid,
              const std::vector<u32>& cells, Vec3 p) {
  Summed s;
  u32 cell = 0;
  const bool inside = grid != nullptr && light_grid_cell(*grid, p, cell);
  for (u32 i = 0; i < lights.size(); ++i) {
    const ResolveLight& light = lights[i];
    const Vec3 at = light.position_radius.xyz();
    const f32 r = light.position_radius.w;
    if (grid != nullptr && i >= grid->first && !(inside && has_bit(*grid, cells, cell, i))) {
      const Vec3 d{at.x - p.x, at.y - p.y, at.z - p.z};
      const f32 ratio = (d.x * d.x + d.y * d.y + d.z * d.z) / std::max(r * r, 1e-8f);
      s.not_clear += ratio > 1.005f ? 0u : 1u;
      continue;
    }
    ++s.visited;
    const f32 a = light.direction_type.w >= 1.5f ? 1.0f : attenuation(at, r, p);
    if (a <= 0.0f) continue;
    const f32 scale = light.color_intensity.w * a;
    s.light.x += light.color_intensity.x * scale;
    s.light.y += light.color_intensity.y * scale;
    s.light.z += light.color_intensity.z * scale;
    s.reaching.push_back(i);
  }
  return s;
}
bool same_bits(Vec3 a, Vec3 b) {
  return std::bit_cast<u32>(a.x) == std::bit_cast<u32>(b.x) &&
         std::bit_cast<u32>(a.y) == std::bit_cast<u32>(b.y) &&
         std::bit_cast<u32>(a.z) == std::bit_cast<u32>(b.z);
}

}  // namespace

TEST_CASE("light grid: every light that reaches a point is in the point's cell") {
  std::mt19937 rng(87);
  std::uniform_real_distribution<f32> unit(0.0f, 1.0f);
  std::vector<u32> cells(k_light_grid_words);
  u32 reached = 0;
  u32 near_edge = 0;
  // Villages of lamps at 0, near the origin, and two kilometres from the eye (the frame's space
  // is the eye's), small reaches and large, a few lights and the frame's room.
  const f32 offsets[] = {0.0f, 37.5f, 2000.0f};
  const u32 counts[] = {1, 5, 64, 322};
  for (f32 offset : offsets) {
    for (u32 count : counts) {
      std::vector<ResolveLight> lights;
      lights.push_back(moon());
      for (u32 i = 0; i < count; ++i) {
        const Vec3 at{offset + 120.0f * unit(rng), 2.6f + 4.0f * unit(rng),
                      -offset + 120.0f * unit(rng)};
        lights.push_back(point(at, (i % 7 == 0) ? 0.25f + unit(rng) : 2.0f + 30.0f * unit(rng)));
      }
      LightGrid grid;
      REQUIRE(build_light_grid(lights, cells, grid));
      CHECK(grid.first == 1);
      CHECK(grid.count == lights.size());
      CHECK(grid.words == (count + 31) / 32);
      CHECK(u64{grid.cells} * grid.words <= k_light_grid_words);
      // Points scattered over the village, and points just inside each light's reach.
      for (u32 k = 0; k < 4000; ++k) {
        const Vec3 p{offset - 20.0f + 160.0f * unit(rng), -5.0f + 20.0f * unit(rng),
                     -offset - 20.0f + 160.0f * unit(rng)};
        reached += check_point(lights, grid, cells, p);
      }
      for (u32 i = 1; i < lights.size(); ++i) {
        const Vec3 c = lights[i].position_radius.xyz();
        const f32 r = lights[i].position_radius.w;
        for (u32 k = 0; k < 16; ++k) {
          Vec3 d{unit(rng) - 0.5f, unit(rng) - 0.5f, unit(rng) - 0.5f};
          const f32 len = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
          const f32 s = r * (0.999f + 0.0009f * unit(rng)) / std::max(len, 1e-6f);
          const Vec3 p{c.x + d.x * s, c.y + d.y * s, c.z + d.z * s};
          if (attenuation(c, r, p) > 0.0f) ++near_edge;
          reached += check_point(lights, grid, cells, p);
        }
      }
    }
  }
  CHECK(reached > 10000);
  CHECK(near_edge > 1000);
}

TEST_CASE("light grid: the walk keeps the array's order and its leading lights") {
  std::vector<u32> cells(k_light_grid_words);
  std::vector<ResolveLight> lights = {moon(), point({0.0f, 2.0f, 0.0f}, 5.0f),
                                      point({3.0f, 2.0f, 0.0f}, 5.0f),
                                      point({40.0f, 2.0f, 0.0f}, 5.0f)};
  LightGrid grid;
  REQUIRE(build_light_grid(lights, cells, grid));
  CHECK(grid.first == 1);
  u32 cell = 0;
  REQUIRE(light_grid_cell(grid, Vec3{1.5f, 1.0f, 0.0f}, cell));
  CHECK(has_bit(grid, cells, cell, 1));
  CHECK(has_bit(grid, cells, cell, 2));
  CHECK_FALSE(has_bit(grid, cells, cell, 3));  // 38 m from a 5 m reach
  // Far from every sphere: outside the box, or a cell with no bit.
  if (light_grid_cell(grid, Vec3{20.0f, 2.0f, 30.0f}, cell)) {
    for (u32 w = 0; w < grid.words; ++w)
      CHECK(cells[u64{cell} * grid.words + w] == 0u);
  }
  CHECK_FALSE(light_grid_cell(grid, Vec3{500.0f, 2.0f, 0.0f}, cell));
}

TEST_CASE("light grid: no grid where the walk must be the whole array") {
  std::vector<u32> cells(k_light_grid_words);
  LightGrid grid;
  // Nothing but the moon, or nothing at all: nothing to cull.
  std::vector<ResolveLight> only_moon = {moon()};
  CHECK_FALSE(build_light_grid(only_moon, cells, grid));
  CHECK_FALSE(build_light_grid(std::span<const ResolveLight>{}, cells, grid));
  // A light with no reach behind one with a reach: the leading walk could not keep the order.
  std::vector<ResolveLight> behind = {point({0.0f, 0.0f, 0.0f}, 3.0f), moon()};
  CHECK_FALSE(build_light_grid(behind, cells, grid));
  // No room for a cell.
  std::vector<ResolveLight> one = {point({0.0f, 0.0f, 0.0f}, 3.0f)};
  CHECK_FALSE(build_light_grid(one, std::span<u32>{}, grid));
}

// L2 of R87's review: a position or a reach that is not a finite number builds no grid (the readers
// walk the whole array), and returns rather than reaching a cast of NaN or a loop that never ends.
TEST_CASE("light grid: a light that is not a finite number builds no grid") {
  std::vector<u32> cells(k_light_grid_words);
  const f32 bad[] = {std::numeric_limits<f32>::quiet_NaN(), std::numeric_limits<f32>::infinity(),
                     -std::numeric_limits<f32>::infinity()};
  u32 refused = 0;
  for (f32 v : bad) {
    for (int field = 0; field < 4; ++field) {
      std::vector<ResolveLight> lights = {moon(), point({1.0f, 2.0f, 3.0f}, 5.0f),
                                          point({4.0f, 2.0f, -3.0f}, 8.0f)};
      Vec4& pr = lights[2].position_radius;
      (field == 0 ? pr.x : field == 1 ? pr.y : field == 2 ? pr.z : pr.w) = v;
      LightGrid grid;
      CHECK_FALSE(build_light_grid(lights, cells, grid));
      ++refused;
    }
  }
  CHECK(refused == 12);
}

// L1 of R87's review: the falloff divides by max(r^2, 1e-8), so a light of radius zero is not dark
// within 1e-4 m of it, and the culled walk keeps it wherever the unculled one would light.
TEST_CASE("light grid: a light of zero reach is walked where its falloff is above zero") {
  std::vector<u32> cells(k_light_grid_words);
  for (f32 offset : {0.0f, 2000.0f}) {
    const Vec3 at{offset, 2.0f, -offset};
    std::vector<ResolveLight> lights = {moon(), point(at, 0.0f),
                                        point({offset + 30.0f, 2.0f, -offset}, 6.0f)};
    LightGrid grid;
    REQUIRE(build_light_grid(lights, cells, grid));
    // 5e-5 m above and below it: (d/r)^2 about 0.25 against the 1e-8 floor, so the unculled walk
    // lights them, at an attenuation near 1e8; and the light's own position.
    const Vec3 above{at.x, at.y + 5e-5f, at.z};
    const Vec3 below{at.x, at.y - 5e-5f, at.z};
    CHECK(attenuation(at, 0.0f, above) > 1e7f);
    CHECK(attenuation(at, 0.0f, below) > 1e7f);
    u32 reached = check_point(lights, grid, cells, above);
    reached += check_point(lights, grid, cells, at);
    reached += check_point(lights, grid, cells, below);
    CHECK(reached == 3);
    // A tenth of a millimetre away and further it lights nothing, culled or not.
    CHECK(attenuation(at, 0.0f, Vec3{at.x, at.y + 2e-4f, at.z}) == 0.0f);
  }
}

// L3 of R87's review: the error `light_grid_margin`'s cell term exists for is the reader's f32 cell
// arithmetic at a cell's face. Points one, two and three ulps either side of every face a light's
// sphere crosses, on the light's own line and out at its reach, near the eye and two kilometres
// from it, each held culled against unculled with the reader's f32 operations.
TEST_CASE("light grid: points within ulps of a cell's face") {
  std::vector<u32> cells(k_light_grid_words);
  std::mt19937 rng(8703);
  std::uniform_real_distribution<f32> unit(0.0f, 1.0f);
  const f32 up = std::numeric_limits<f32>::infinity();
  u32 reached = 0;
  u32 straddles = 0;
  for (f32 offset : {0.0f, 2000.0f}) {
    std::vector<ResolveLight> lights = {moon()};
    for (u32 i = 0; i < 24; ++i) {
      lights.push_back(
          point({offset + 60.0f * unit(rng), 2.6f + unit(rng), -offset + 60.0f * unit(rng)},
                6.0f + 4.0f * unit(rng)));
    }
    LightGrid grid;
    REQUIRE(build_light_grid(lights, cells, grid));
    const f32 o[3] = {grid.origin_inv_cell.x, grid.origin_inv_cell.y, grid.origin_inv_cell.z};
    const f32 inv = grid.origin_inv_cell.w;
    const i32 dims[3] = {static_cast<i32>(grid.dims_x), static_cast<i32>(grid.dims_y),
                         static_cast<i32>(grid.dims_z)};
    for (u32 i = 1; i < lights.size(); ++i) {
      const f32 c[3] = {lights[i].position_radius.x, lights[i].position_radius.y,
                        lights[i].position_radius.z};
      const f32 r = lights[i].position_radius.w;
      for (int a = 0; a < 3; ++a) {
        const int b = (a + 1) % 3;
        const i32 k0 = std::max(1, static_cast<i32>(std::floor((c[a] - r - o[a]) * inv)));
        const i32 k1 = std::min(dims[a] - 1, static_cast<i32>(std::ceil((c[a] + r - o[a]) * inv)));
        for (i32 k = k0; k <= k1; ++k) {
          const f32 face = o[a] + static_cast<f32>(k) / inv;
          const f32 along = face - c[a];
          const f32 rest = (0.9999f * r) * (0.9999f * r) - along * along;
          const f32 h = rest > 0.0f ? std::sqrt(rest) : 0.0f;  // out to the reach on axis b
          f32 x = face;
          for (int s = 0; s < 3; ++s)
            x = std::nextafter(x, -up);
          u32 last = ~0u;
          for (int s = 0; s < 7; ++s, x = std::nextafter(x, up)) {
            for (f32 side : {0.0f, h, -h}) {
              f32 q[3] = {c[0], c[1], c[2]};
              q[a] = x;
              q[b] = c[b] + side;
              const Vec3 p{q[0], q[1], q[2]};
              reached += check_point(lights, grid, cells, p);
              u32 cell = 0;
              if (side == 0.0f && light_grid_cell(grid, p, cell)) {
                if (last != ~0u && cell != last) ++straddles;
                last = cell;
              }
            }
          }
        }
      }
    }
  }
  CHECK(reached > 10000);
  CHECK(straddles > 500);  // the walks crossed faces, not only approached them
}

TEST_CASE("light grid: more lights make coarser cells, never fewer lights") {
  std::vector<u32> cells(k_light_grid_words);
  std::vector<ResolveLight> lights;
  for (u32 i = 0; i < 322; ++i) {
    lights.push_back(
        point({static_cast<f32>(i % 18) * 30.0f, 2.6f, static_cast<f32>(i / 18) * 30.0f}, 28.0f));
  }
  LightGrid grid;
  REQUIRE(build_light_grid(lights, cells, grid));
  CHECK(grid.words == 11);
  CHECK(u64{grid.cells} * grid.words <= k_light_grid_words);
  // Every light set at least the cell it stands in.
  for (u32 i = 0; i < lights.size(); ++i) {
    u32 cell = 0;
    REQUIRE(light_grid_cell(grid, lights[i].position_radius.xyz(), cell));
    CHECK(has_bit(grid, cells, cell, i));
  }
}

// R87's mend: where every light of the grid reaches a point's cell, the grid culls nothing there
// and the renderer walks the whole array at the eye's say (the same picture, the cheaper walk).
TEST_CASE("light grid: a cell holding every light culls nothing there") {
  std::vector<u32> cells(k_light_grid_words);
  // Four fires of 75 m round a 60 m street: the eye's cell holds all four.
  std::vector<ResolveLight> fires = {
      moon(), point({-26.0f, 0.0f, -19.0f}, 75.0f), point({-26.0f, 0.0f, -4.0f}, 75.0f),
      point({-26.0f, 0.0f, 11.0f}, 75.0f), point({-26.0f, 0.0f, 26.0f}, 75.0f)};
  LightGrid grid;
  REQUIRE(build_light_grid(fires, cells, grid));
  CHECK_FALSE(light_grid_culls_at(grid, cells, Vec3{0.0f, 1.7f, 0.0f}));
  // Far out in the box, past some of the spheres: it culls there.
  CHECK(light_grid_culls_at(grid, cells, Vec3{-26.0f, 0.0f, 98.0f}));
  // Outside the box nothing reaches: every light is culled.
  CHECK(light_grid_culls_at(grid, cells, Vec3{500.0f, 0.0f, 0.0f}));
  // Lamps of 8 m on a street: the eye's cell holds a few of them, not all.
  std::vector<ResolveLight> lamps = {moon()};
  for (u32 i = 0; i < 16; ++i) {
    lamps.push_back(point(
        {static_cast<f32>(i % 4) * 15.0f - 22.5f, 2.6f, static_cast<f32>(i / 4) * 15.0f - 22.5f},
        8.0f));
  }
  REQUIRE(build_light_grid(lamps, cells, grid));
  CHECK(light_grid_culls_at(grid, cells, Vec3{0.0f, 1.7f, 0.0f}));
}

// R217: the renderer skips the build where every light reaches the eye, because the grid would be
// dropped by the test above. That skip has to be no wider than the drop: wherever it says every
// light reaches, a grid built anyway holds every light in that point's cell.
TEST_CASE("light grid: lights that all reach a point are a grid that culls nothing there") {
  std::vector<u32> cells(k_light_grid_words);
  // The stand-in's two lights (lighting.cpp): reaches of four scene radii round a scene of 400 m.
  const f32 radius = 400.0f;
  std::vector<ResolveLight> stand_in = {point({540.0f, 280.0f, 0.0f}, 4.0f * radius),
                                        point({-540.0f, -140.0f, 0.0f}, 4.0f * radius)};
  CHECK(light_grid_reaches_all(stand_in, Vec3{}));
  LightGrid grid;
  REQUIRE(build_light_grid(stand_in, cells, grid));
  CHECK_FALSE(light_grid_culls_at(grid, cells, Vec3{}));
  // A moon ahead of them is walked at every point and is no reason to build.
  std::vector<ResolveLight> with_moon = {moon(), stand_in[0], stand_in[1]};
  CHECK(light_grid_reaches_all(with_moon, Vec3{}));
  // One light short of the point: build, and the grid may cull there.
  std::vector<ResolveLight> short_of = {point({0.0f, 0.0f, 30.0f}, 20.0f), stand_in[0]};
  CHECK_FALSE(light_grid_reaches_all(short_of, Vec3{}));
  // No light with a reach, a directional light behind a finite one, a reach that is not finite:
  // the build decides those, so the skip says no.
  CHECK_FALSE(light_grid_reaches_all(std::vector<ResolveLight>{moon()}, Vec3{}));
  CHECK_FALSE(light_grid_reaches_all(std::vector<ResolveLight>{stand_in[0], moon()}, Vec3{}));
  CHECK_FALSE(light_grid_reaches_all(
      std::vector<ResolveLight>{point({0.0f, 0.0f, 0.0f}, std::numeric_limits<f32>::infinity())},
      Vec3{}));
  // The other direction, at its boundary: a light whose reach falls short of the point by a
  // thousandth of the distance says no, and one that passes it by a thousandth says yes (a
  // thousandth is far above f32's rounding of a 30 m distance, about 2e-6 m).
  const f32 d = 30.0f;
  CHECK_FALSE(light_grid_reaches_all(
      std::vector<ResolveLight>{point({0.0f, 0.0f, d}, d * 0.999f), stand_in[0]}, Vec3{}));
  CHECK(light_grid_reaches_all(
      std::vector<ResolveLight>{point({0.0f, 0.0f, d}, d * 1.001f), stand_in[0]}, Vec3{}));
  // Random scenes, both directions: wherever the skip says yes at a point every light reaches it
  // (f64, by hand) and the built grid culls nothing there; wherever it says no a light falls short.
  // The numbers come from mt19937's own words, which the standard fixes, and never from a
  // distribution, whose algorithm each standard library chooses (so the scenes, and the counts
  // below, are the same on every toolchain); each is drawn in its own statement, because the order
  // a function's arguments are evaluated in is unspecified.
  std::mt19937 rng(217);
  const auto uniform = [&rng](f32 lo, f32 hi) {
    return lo + (hi - lo) * (static_cast<f32>(rng() >> 8) * (1.0f / 16777216.0f));
  };
  u32 yes = 0;
  u32 no = 0;
  for (u32 trial = 0; trial < 400; ++trial) {
    std::vector<ResolveLight> lights;
    const u32 n = 1 + trial % 9;
    for (u32 i = 0; i < n; ++i) {
      const f32 x = uniform(-200.0f, 200.0f);
      const f32 y = uniform(-200.0f, 200.0f) * 0.1f;
      const f32 z = uniform(-200.0f, 200.0f);
      const f32 r = uniform(1.0f, 400.0f);
      lights.push_back(point({x, y, z}, r));
    }
    const f32 ex = uniform(-200.0f, 200.0f) * 0.25f;
    const f32 ez = uniform(-200.0f, 200.0f) * 0.25f;
    const Vec3 eye{ex, 1.7f, ez};
    bool all = true;
    for (const ResolveLight& light : lights) {
      const f64 dx = static_cast<f64>(light.position_radius.x) - static_cast<f64>(eye.x);
      const f64 dy = static_cast<f64>(light.position_radius.y) - static_cast<f64>(eye.y);
      const f64 dz = static_cast<f64>(light.position_radius.z) - static_cast<f64>(eye.z);
      const f64 reach = static_cast<f64>(light.position_radius.w);
      all = all && dx * dx + dy * dy + dz * dz <= reach * reach;
    }
    const bool said = light_grid_reaches_all(lights, eye);
    CHECK(said == all);
    if (!said) {
      ++no;
      continue;
    }
    ++yes;
    REQUIRE(build_light_grid(lights, cells, grid));
    CHECK_FALSE(light_grid_culls_at(grid, cells, eye));
  }
  CHECK(yes > 20);
  CHECK(no > 20);
}

// R214: the frame's build decides from the cells as chosen what `light_grid_culls_at` read off them
// once filled, so it keeps exactly the grids that were kept, bit for bit, and fills no other: over
// scenes whose lights stand anywhere, and scenes of a ring round the eye whose reaches fall just
// short of it or just past, where a light that does not reach the eye is still in its cell.
TEST_CASE("light grid: a frame's grid is built where it culls at the eye and nowhere else") {
  std::mt19937 rng(214);
  // From mt19937's own words, each in its own statement (R217's case above says why).
  const auto uniform = [&rng](f32 lo, f32 hi) {
    return lo + (hi - lo) * (static_cast<f32>(rng() >> 8) * (1.0f / 16777216.0f));
  };
  std::vector<u32> built_cells(k_light_grid_words);
  std::vector<u32> cells(k_light_grid_words);
  u32 kept = 0;
  u32 kept_of_one = 0;
  u32 dropped = 0;   // a grid was filled to be thrown away before R214
  u32 reaching = 0;  // R217's: every light reaches the eye, and no cell is chosen
  u32 wrong = 0;
  for (u32 trial = 0; trial < 600; ++trial) {
    std::vector<ResolveLight> lights;
    if (trial % 3 == 0) lights.push_back(moon());
    const u32 n = 1 + trial % 7;
    for (u32 i = 0; i < n; ++i) {
      if (trial % 2 == 0) {
        const f32 x = uniform(-200.0f, 200.0f);
        const f32 y = uniform(-20.0f, 20.0f);
        const f32 z = uniform(-200.0f, 200.0f);
        const f32 r = uniform(1.0f, 400.0f);
        lights.push_back(point({x, y, z}, r));
      } else {
        const f32 turn = uniform(0.0f, 6.28f);
        const f32 d = uniform(80.0f, 120.0f);
        const f32 r = d * uniform(0.93f, 1.05f);
        lights.push_back(point({d * std::cos(turn), 0.0f, d * std::sin(turn)}, r));
      }
    }
    LightGrid built;
    REQUIRE(build_light_grid(lights, built_cells, built));
    const bool culls = light_grid_culls_at(built, built_cells, Vec3{});
    cells[0] = 0xdeadbeefu;
    LightGrid grid;
    const bool said = build_light_grid_at(lights, Vec3{}, cells, grid);
    wrong += said == culls ? 0u : 1u;
    if (!said) {
      const bool untouched =
          cells[0] == 0xdeadbeefu && grid.cells == 0 && grid.words == 0 && grid.count == 0;
      wrong += untouched ? 0u : 1u;
      (light_grid_reaches_all(lights, Vec3{}) ? reaching : dropped) += 1;
      continue;
    }
    ++kept;
    kept_of_one += n == 1 ? 1u : 0u;
    const u64 bytes = light_grid_bytes(built);
    REQUIRE(light_grid_bytes(grid) == bytes);
    const bool same = std::memcmp(&grid, &built, sizeof(grid)) == 0 &&
                      std::memcmp(cells.data(), built_cells.data(), bytes - sizeof(grid)) == 0;
    wrong += same ? 0u : 1u;
  }
  MESSAGE("kept " << kept << " (" << kept_of_one << " of one light), dropped " << dropped
                  << ", reaching " << reaching);
  CHECK(wrong == 0);
  CHECK(kept > 50);
  CHECK(kept_of_one > 0);  // a single light out of the eye's reach keeps its grid
  CHECK(dropped > 20);
  CHECK(reaching > 20);
}

// R214, and the promise the skipped build rests on: at every point of a frame without its grid, not
// only at the eye, the whole array sums to the light the grid's walk summed, bit for bit, from the
// same lights in the same order. The grid is built here as it was before the skip and read beside
// the array, at points all over the scene and either side of each light's reach. `spared` counts
// the points where that grid left out a light the eye's cell holds, which is where the skip could
// have shown. The same lights in the same order is also what the shadow rays' cap ranks and what a
// traced hit's choice of one lamp steps by, so neither moves.
TEST_CASE("light grid: a frame without its grid sums the light the grid summed") {
  std::mt19937 rng(2140);
  const auto uniform = [&rng](f32 lo, f32 hi) {
    return lo + (hi - lo) * (static_cast<f32>(rng() >> 8) * (1.0f / 16777216.0f));
  };
  std::vector<u32> built_cells(k_light_grid_words);
  std::vector<u32> cells(k_light_grid_words);
  const std::vector<u32> none;
  u32 one_kept = 0;  // scenes of one light whose grid culls at the eye, and is built
  u32 of_one = 0;    // scenes of one light, which the eye's cell holds: no grid
  u32 of_more = 0;   // scenes of more whose eye's cell would hold every light
  u32 wrong = 0;
  u32 not_clear = 0;
  u32 spared = 0;
  u32 lit = 0;
  for (u32 trial = 0; trial < 300; ++trial) {
    std::vector<ResolveLight> lights;
    if (trial % 4 == 0) lights.push_back(moon());
    const u32 n = 1 + trial % 6;
    for (u32 i = 0; i < n; ++i) {
      const f32 turn = uniform(0.0f, 6.28f);
      const f32 d = uniform(20.0f, 120.0f);
      const f32 y = uniform(-4.0f, 8.0f);
      const f32 r = d * uniform(0.97f, 1.4f);
      ResolveLight light = point({d * std::cos(turn), y, d * std::sin(turn)}, r);
      light.color_intensity.x = uniform(0.2f, 1.0f);
      light.color_intensity.y = uniform(0.2f, 1.0f);
      light.color_intensity.z = uniform(0.2f, 1.0f);
      light.color_intensity.w = uniform(0.1f, 250.0f);
      lights.push_back(light);
    }
    LightGrid grid;
    if (build_light_grid_at(lights, Vec3{}, cells, grid)) {  // the grid is read as it was
      one_kept += n == 1 ? 1u : 0u;
      continue;
    }
    (n == 1 ? of_one : of_more) += 1;
    LightGrid built;
    REQUIRE(build_light_grid(lights, built_cells, built));
    std::vector<Vec3> points;
    for (u32 k = 0; k < 200; ++k) {
      const f32 x = uniform(-260.0f, 260.0f);
      const f32 y = uniform(-10.0f, 10.0f);
      const f32 z = uniform(-260.0f, 260.0f);
      points.push_back(Vec3{x, y, z});
    }
    for (const ResolveLight& light : lights) {
      if (light.direction_type.w >= 1.5f) continue;
      for (u32 k = 0; k < 16; ++k) {
        const f32 turn = uniform(0.0f, 6.28f);
        const f32 s = light.position_radius.w * uniform(0.98f, 1.02f);
        points.push_back(Vec3{light.position_radius.x + s * std::cos(turn), light.position_radius.y,
                              light.position_radius.z + s * std::sin(turn)});
      }
    }
    for (const Vec3& p : points) {
      const Summed whole = sum_at(lights, nullptr, none, p);
      const Summed by_grid = sum_at(lights, &built, built_cells, p);
      const bool same = same_bits(whole.light, by_grid.light) && whole.reaching == by_grid.reaching;
      wrong += same && whole.visited == lights.size() ? 0u : 1u;
      not_clear += by_grid.not_clear;
      spared += by_grid.visited < whole.visited ? 1u : 0u;
      lit += whole.reaching.size() > built.first ? 1u : 0u;  // by a light with a reach
    }
  }
  MESSAGE("of one " << of_one << " (" << one_kept << " more kept their grid), of more " << of_more
                    << ", spared " << spared << ", lit " << lit);
  CHECK(wrong == 0);
  CHECK(not_clear == 0);
  CHECK(of_one + one_kept == 50);  // every scene of one light
  CHECK(of_one > 0);
  CHECK(of_more > 60);
  CHECK(spared > 10000);
  CHECK(lit > 2000);
}

// R214: one light with a reach is no grid where it reaches the eye, and `build_light_grid`'s where
// it does not, behind a moon or alone. The far one is what `k_light_grid_least_lights` of 2 would
// drop.
TEST_CASE(
    "light grid: a frame of one light with a reach walks its array where it reaches the eye") {
  std::vector<u32> cells(k_light_grid_words, 0xdeadbeefu);
  LightGrid grid;
  const ResolveLight fire = point({30.0f, 0.0f, 0.0f}, 82.0f);
  const ResolveLight far_lamp = point({300.0f, 0.0f, 0.0f}, 8.0f);
  CHECK_FALSE(build_light_grid_at(std::vector<ResolveLight>{fire}, Vec3{}, cells, grid));
  CHECK_FALSE(build_light_grid_at(std::vector<ResolveLight>{moon(), fire}, Vec3{}, cells, grid));
  CHECK_FALSE(build_light_grid_at(std::vector<ResolveLight>{moon()}, Vec3{}, cells, grid));
  CHECK_FALSE(build_light_grid_at(std::span<const ResolveLight>{}, Vec3{}, cells, grid));
  CHECK(cells[0] == 0xdeadbeefu);  // nothing was written to learn it
  std::vector<u32> built_cells(k_light_grid_words);
  for (const bool behind_a_moon : {false, true}) {
    CAPTURE(behind_a_moon);
    std::vector<ResolveLight> lights;
    if (behind_a_moon) lights.push_back(moon());
    lights.push_back(far_lamp);
    LightGrid built;
    REQUIRE(build_light_grid(lights, built_cells, built));
    REQUIRE(build_light_grid_at(lights, Vec3{}, cells, grid));
    CHECK(std::memcmp(&grid, &built, sizeof(grid)) == 0);
    CHECK(std::memcmp(cells.data(), built_cells.data(), light_grid_bytes(built) - sizeof(built)) ==
          0);
  }
  const std::vector<ResolveLight> two = {moon(), fire, far_lamp};
  CHECK(build_light_grid_at(two, Vec3{}, cells, grid));
  CHECK(grid.count == 3);
}

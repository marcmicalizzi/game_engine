// A ground made of triangles, asked for its height (docs/subsystems/mesh_ground.md; roadmap T149).
// The bounds beside the checks are derived there or here; none is tuned.
#include <core/memory/memory.h>
#include <domain/mesh_ground/mesh_ground.h>
#include <domain/scene_gen/scene_gen.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <span>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

using namespace engine;
using namespace engine::mesh_ground;

// The header spells the type for itself, so that the module needs nothing of scene_gen's.
static_assert(std::is_same_v<mesh_ground::HeightFn, scene_gen::HeightFn>);

namespace {

// A triangle list to hand over: it outlives the `GroundMesh` that views it.
struct Soup {
  std::vector<Vec3> positions;
  std::vector<u32> indices;
};

GroundMesh mesh_of(const Soup& soup, WorldPos at = {}, Mat3 linear = {}) {
  GroundMesh mesh;
  mesh.positions = soup.positions;
  mesh.indices = soup.indices;
  mesh.translation = at;
  mesh.linear = linear;
  return mesh;
}

// Two triangles of four corners, the diagonal from `a` to `c`.
void add_quad(Soup& soup, Vec3 a, Vec3 b, Vec3 c, Vec3 d) {
  const u32 at = static_cast<u32>(soup.positions.size());
  for (const Vec3 p : {a, b, c, d})
    soup.positions.push_back(p);
  for (const u32 k : {0u, 2u, 1u, 0u, 3u, 2u})
    soup.indices.push_back(at + k);
}

// `nx` by `nz` quads `pitch` metres a side from (x0, z0), sharing their corners, at heights
// `y(x, z)` of the float32 corner; each quad's diagonal runs from its least corner to its greatest.
template <class HeightAt>
Soup lattice(u32 nx, u32 nz, f32 pitch, f32 x0, f32 z0, HeightAt&& y) {
  Soup soup;
  for (u32 j = 0; j <= nz; ++j) {
    for (u32 i = 0; i <= nx; ++i) {
      const f32 x = x0 + static_cast<f32>(i) * pitch, z = z0 + static_cast<f32>(j) * pitch;
      soup.positions.push_back(Vec3{x, y(x, z), z});
    }
  }
  const u32 row = nx + 1;
  for (u32 j = 0; j < nz; ++j) {
    for (u32 i = 0; i < nx; ++i) {
      const u32 a = j * row + i, b = a + 1, c = a + row + 1, d = a + row;
      for (const u32 k : {a, c, b, a, d, c})
        soup.indices.push_back(k);
    }
  }
  return soup;
}

MeshGround built(std::span<const GroundMesh> meshes, MeshGroundConfig config = {}) {
  MeshGround ground;
  std::string error;
  const bool ok = ground.build(meshes, config, error);
  REQUIRE_MESSAGE(ok, error);
  return ground;
}
MeshGround built(const GroundMesh& mesh, MeshGroundConfig config = {}) {
  return built(std::span<const GroundMesh>(&mesh, 1), config);
}

// A stream of numbers with no library's distribution in it.
struct Draw {
  u64 state = 0x9E3779B97F4A7C15ull;
  u64 next() noexcept {
    state = state * 6364136223846793005ull + 1442695040888963407ull;
    return state >> 33;
  }
  i64 between(i64 low, i64 high) noexcept {
    return low + static_cast<i64>(next() % static_cast<u64>(high - low + 1));
  }
};

struct Point {
  i64 x_mm, z_mm;
};
std::vector<Point> points(u32 count, i64 half_mm) {
  Draw draw;
  std::vector<Point> out;
  for (u32 k = 0; k < count; ++k) {
    const i64 x = draw.between(-half_mm, half_mm);
    out.push_back({x, draw.between(-half_mm, half_mm)});
  }
  return out;
}

// An answer: whether there was ground, and where.
struct Answer {
  bool found = false;
  f64 y = 0.0;
  bool operator==(const Answer&) const = default;
};
Answer ask(const MeshGround& ground, i64 x_mm, i64 z_mm) {
  Answer a;
  a.found = ground.height(x_mm, z_mm, a.y);
  return a;
}

f32 waves(f32 x, f32 z) { return 2.0f * std::sin(0.5f * x) * std::cos(0.5f * z); }

}  // namespace

TEST_CASE("mesh ground: a flat quad answers its height inside and on its edges, and none outside") {
  Soup soup;
  add_quad(soup, {0, 2, 0}, {4, 2, 0}, {4, 2, 4}, {0, 2, 4});
  const MeshGround ground = built(mesh_of(soup));
  CHECK(ground.triangles() == 2);
  CHECK(ground.upright() == 0);
  u32 wrong = 0;
  for (i64 z = 0; z <= 4000; z += 50) {
    for (i64 x = 0; x <= 4000; x += 50)
      wrong += ask(ground, x, z) == Answer{true, 2.0} ? 0u : 1u;
  }
  CHECK(wrong == 0);
  // A millimetre out on each side, and past what a subtraction from the origin could hold.
  for (i64 along = 0; along <= 4000; along += 500) {
    CHECK_FALSE(ask(ground, -1, along).found);
    CHECK_FALSE(ask(ground, 4001, along).found);
    CHECK_FALSE(ask(ground, along, -1).found);
    CHECK_FALSE(ask(ground, along, 4001).found);
  }
  constexpr i64 k_low = std::numeric_limits<i64>::min(), k_high = std::numeric_limits<i64>::max();
  CHECK_FALSE(ask(ground, k_low, k_high).found);
  CHECK_FALSE(ask(ground, k_high, k_low).found);
  // Nothing is written where there is no ground.
  f64 y = -77.0;
  CHECK_FALSE(ground.height(-1, 0, y));
  CHECK(y == -77.0);
}

TEST_CASE("mesh ground: a tilted plane is its equation to a millimetre") {
  const auto plane = [](f64 x, f64 z) { return 1.5 + 0.25 * x - 0.5 * z; };
  Soup soup;
  add_quad(soup, {0, 1.5f, 0}, {10, 4.0f, 0}, {10, -1.0f, 10}, {0, -3.5f, 10});
  // Where the mesh stands is no whole number of anything.
  const MeshGround ground = built(mesh_of(soup, WorldPos{0.3, 7.7, -0.7}));
  u32 none = 0;
  f64 worst = 0.0;
  for (i64 z = -700; z <= 9300; z += 100) {
    for (i64 x = 300; x <= 10300; x += 100) {
      const Answer a = ask(ground, x, z);
      if (!a.found) {
        ++none;
        continue;
      }
      const f64 wanted = 7.7 + plane(static_cast<f64>(x) / 1000.0 - 0.3,
                                     static_cast<f64>(z) / 1000.0 + 0.7);
      worst = std::max(worst, std::abs(a.y - wanted));
    }
  }
  CHECK(none == 0);
  CHECK(worst < 1.0e-3);
}

TEST_CASE("mesh ground: a corner, an edge and a diagonal are covered, the outermost ones too") {
  // Nineteen quads of a float32 decimetre: the last column stands at 1.8999999762 m, a fifth of a
  // step short of the 1.9 m a caller asks at (mesh_ground.md, "The edge rule").
  const Soup soup = lattice(19, 19, 0.1f, 0.0f, 0.0f, [](f32 x, f32 z) { return x + z; });
  const MeshGround ground = built(mesh_of(soup));
  REQUIRE(ground.steps_per_metre() == (1u << 23));
  u32 none = 0;
  f64 worst = 0.0;
  const auto look = [&](i64 x, i64 z) {
    const Answer a = ask(ground, x, z);
    if (!a.found) {
      ++none;
    } else {
      worst = std::max(worst, std::abs(a.y - static_cast<f64>(x + z) / 1000.0));
    }
  };
  for (i64 j = 0; j <= 19; ++j) {
    for (i64 i = 0; i <= 19; ++i) {
      look(i * 100, j * 100);
      for (i64 t = 1; t < 100; ++t) {
        if (i < 19) look(i * 100 + t, j * 100);
        if (j < 19) look(i * 100, j * 100 + t);
        if (i < 19 && j < 19) look(i * 100 + t, j * 100 + t);
      }
    }
  }
  CHECK(none == 0);
  CHECK(worst < 1.0e-5);
}

TEST_CASE("mesh ground: a turned lattice has no hole in it") {
  // Every edge at an angle no grid has. 0.25 m quads from -5 m to 5 m, asked inside the circle that
  // the turned square always holds.
  const Soup soup = lattice(40, 40, 0.25f, -5.0f, -5.0f, waves);
  const f32 c = std::cos(0.3f), s = std::sin(0.3f);
  const Mat3 turn{Vec3{c, 0, -s}, Vec3{0, 1, 0}, Vec3{s, 0, c}};
  const MeshGround ground = built(mesh_of(soup, WorldPos{0.1, 0.0, 0.2}, turn));
  u32 none = 0, asked = 0;
  for (i64 z = -4900; z <= 4900; z += 23) {
    for (i64 x = -4900; x <= 4900; x += 23) {
      if (x * x + z * z > 4900 * 4900) continue;
      ++asked;
      none += ask(ground, x + 100, z + 200).found ? 0u : 1u;
    }
  }
  CHECK(asked > 100000);
  CHECK(none == 0);
}

TEST_CASE("mesh ground: two meshes laid to touch leave no gap between them") {
  // One edge at 0.05 m written twice: -0.85 and the float32 of 0.9, which is 24 nm short of it, and
  // the second mesh's own place. In steps the first is 838860.4 and the second 838860.8, so they
  // are laid on 838860 and 838861, and a caller's 50 mm falls between the two.
  Soup soup;
  add_quad(soup, {0, 0, 0}, {0.9f, 0, 0}, {0.9f, 0, 0.9f}, {0, 0, 0.9f});
  const GroundMesh meshes[] = {mesh_of(soup, WorldPos{-0.85, 0.0, -0.85}),
                               mesh_of(soup, WorldPos{0.05, 0.0, -0.85}),
                               mesh_of(soup, WorldPos{-0.85, 0.0, 0.05}),
                               mesh_of(soup, WorldPos{0.05, 0.0, 0.05})};
  const MeshGround ground = built(std::span<const GroundMesh>(meshes));
  REQUIRE(ground.steps_per_metre() == (1u << 24));
  u32 none = 0;
  for (i64 along = -850; along <= 950; ++along) {
    for (i64 across = 49; across <= 51; ++across) {
      none += ask(ground, across, along).found ? 0u : 1u;
      none += ask(ground, along, across).found ? 0u : 1u;
    }
  }
  CHECK(none == 0);
}

TEST_CASE("mesh ground: a bridge is its deck, and asked from under it the ground") {
  Soup soup;
  add_quad(soup, {-10, 0, -10}, {10, 0, -10}, {10, 0, 10}, {-10, 0, 10});
  add_quad(soup, {-10, 5, -2}, {10, 5, -2}, {10, 5, 2}, {-10, 5, 2});
  const MeshGround ground = built(mesh_of(soup));
  CHECK(ask(ground, 1000, 0) == Answer{true, 5.0});
  CHECK(ask(ground, 1000, 3000) == Answer{true, 0.0});
  f64 y = -77.0;
  CHECK(ground.height_below(1000, 0, 4.9, y));
  CHECK(y == 0.0);
  // At the ceiling counts as under it.
  CHECK(ground.height_below(1000, 0, 5.0, y));
  CHECK(y == 5.0);
  y = -77.0;
  CHECK_FALSE(ground.height_below(1000, 0, -0.1, y));
  CHECK_FALSE(ground.height_below(1000, 0, std::numeric_limits<f64>::quiet_NaN(), y));
  CHECK(y == -77.0);
}

TEST_CASE("mesh ground: a wall alone is no ground, and is counted") {
  // One along x and one along a line no grid has, both leaning by a hair no builder of walls would
  // see: 60 nm at the top, a little over half a step here, so a top can round to the next step.
  Soup walls;
  add_quad(walls, {0, 0, 0}, {4, 0, 0}, {4, 3, 0}, {0, 3, 0});
  add_quad(walls, {0.1f, 0, 1.3f}, {3.7f, 0, 2.9f}, {3.7f, 3, 2.9f}, {0.1f, 3, 1.3f});
  const Mat3 hair{Vec3{1, 0, 0}, Vec3{0, 1, 2.0e-8f}, Vec3{0, 0, 1}};
  const MeshGround ground = built(mesh_of(walls, {}, hair));
  CHECK(ground.steps_per_metre() == (1u << 23));
  CHECK(ground.empty());
  CHECK(ground.triangles() == 0);
  CHECK(ground.upright() == 4);
  for (i64 x = 0; x <= 4000; x += 100) {
    CHECK_FALSE(ask(ground, x, 0).found);
    CHECK_FALSE(ask(ground, x, 1300).found);
  }
  // One that leans has a footprint, and is ground: 0.3 m out over 3 m up, half way at half height.
  Soup leaning;
  add_quad(leaning, {0, 0, 0}, {4, 0, 0}, {4, 3, 0.3f}, {0, 3, 0.3f});
  const MeshGround slope = built(mesh_of(leaning));
  CHECK(slope.upright() == 0);
  const Answer half = ask(slope, 2000, 150);
  CHECK(half.found);
  CHECK(std::abs(half.y - 1.5) < 1.0e-5);
}

TEST_CASE("mesh ground: a lattice of a known function is its own flat triangles") {
  constexpr f64 k_pitch = 0.5;
  const Soup soup = lattice(32, 32, 0.5f, -8.0f, -8.0f, waves);
  const MeshGround ground = built(mesh_of(soup));
  const auto corner = [&](i64 i, i64 j) {
    return static_cast<f64>(soup.positions[static_cast<usize>(j * 33 + i)].y);
  };
  u32 none = 0;
  f64 from_flat = 0.0, from_function = 0.0;
  for (i64 z = -8000; z < 8000; z += 37) {
    for (i64 x = -8000; x < 8000; x += 37) {
      const Answer a = ask(ground, x, z);
      if (!a.found) {
        ++none;
        continue;
      }
      const i64 i = (x + 8000) / 500, j = (z + 8000) / 500;
      const f64 u = static_cast<f64>((x + 8000) % 500) / 500.0;
      const f64 v = static_cast<f64>((z + 8000) % 500) / 500.0;
      const f64 ya = corner(i, j), yb = corner(i + 1, j), yc = corner(i + 1, j + 1);
      const f64 yd = corner(i, j + 1);
      const f64 flat =
          u >= v ? ya + u * (yb - ya) + v * (yc - yb) : ya + v * (yd - ya) + u * (yc - yd);
      from_flat = std::max(from_flat, std::abs(a.y - flat));
      const f64 meant = 2.0 * std::sin(0.0005 * static_cast<f64>(x)) *
                        std::cos(0.0005 * static_cast<f64>(z));
      from_function = std::max(from_function, std::abs(a.y - meant));
    }
  }
  CHECK(none == 0);
  // Two roundings to a float32 of heights under 4 m.
  CHECK(from_flat < 1.0e-6);
  // The function's curvature is 2 * 0.5^2 at the most, so a flat triangle whose circle has a radius
  // of pitch / sqrt(2) misses it by half of that times the radius squared: 0.03125 m. It comes near
  // (the middle of a diagonal), so an answer that never strays is not from these triangles.
  constexpr f64 k_bound = 0.5 * (2.0 * 0.25) * (k_pitch * k_pitch / 2.0);
  CHECK(from_function < k_bound + 1.0e-6);
  CHECK(from_function > 0.5 * k_bound);
}

TEST_CASE("mesh ground: moved 420 km by whole metres, the same heights to the bit") {
  const Soup soup = lattice(60, 60, 0.1f, -3.0f, -3.0f, waves);
  const WorldPos here{0.25, 0.5, -3.0};
  const MeshGround home = built(mesh_of(soup, here));
  const MeshGround away = built(mesh_of(soup, here + DVec3{420000.0, 0.0, -310000.0}));
  CHECK(away.steps_per_metre() == home.steps_per_metre());
  CHECK(away.references() == home.references());
  CHECK(away.origin() == home.origin() + DVec3{420000.0, 0.0, -310000.0});
  u32 found = 0, differ = 0;
  for (const Point p : points(20000, 7000)) {
    const Answer a = ask(home, p.x_mm, p.z_mm);
    found += a.found ? 1u : 0u;
    differ += a == ask(away, p.x_mm + 420000000, p.z_mm - 310000000) ? 0u : 1u;
  }
  CHECK(found > 1000);
  CHECK(differ == 0);
}

TEST_CASE("mesh ground: the triangles in any order, in any number of meshes, are one ground") {
  Soup soup = lattice(24, 24, 0.25f, -3.0f, -3.0f, waves);
  add_quad(soup, {-2, 3, -1}, {2, 3, -1}, {2, 3.5f, 1}, {-2, 3.5f, 1});  // two surfaces in places
  const MeshGround ground = built(mesh_of(soup));
  // Shuffled whole, then cut in two and handed over second half first.
  Soup shuffled = soup;
  Draw draw;
  for (usize t = shuffled.indices.size() / 3 - 1; t > 0; --t) {
    const usize other = static_cast<usize>(draw.between(0, static_cast<i64>(t)));
    for (usize k = 0; k < 3; ++k)
      std::swap(shuffled.indices[t * 3 + k], shuffled.indices[other * 3 + k]);
  }
  const usize half = shuffled.indices.size() / 6 * 3;
  GroundMesh first = mesh_of(shuffled), second = mesh_of(shuffled);
  first.indices = first.indices.subspan(half);
  second.indices = second.indices.first(half);
  const GroundMesh parts[] = {first, second};
  const MeshGround again = built(std::span<const GroundMesh>(parts));
  CHECK(again.triangles() == ground.triangles());
  CHECK(again.cell_mm() == ground.cell_mm());
  u32 found = 0, differ = 0;
  for (const Point p : points(20000, 3500)) {
    const Answer a = ask(ground, p.x_mm, p.z_mm);
    found += a.found ? 1u : 0u;
    differ += a == ask(again, p.x_mm, p.z_mm) ? 0u : 1u;
  }
  CHECK(found > 1000);
  CHECK(differ == 0);
}

TEST_CASE("mesh ground: as a HeightFn it falls back where it has no triangle") {
  Soup soup;
  add_quad(soup, {0, 2, 0}, {4, 2, 0}, {4, 2, 4}, {0, 2, 4});
  const MeshGround ground = built(mesh_of(soup));
  struct Terrain {
    f64 base = 0.0;
    static f64 at(const void* context, i64 x_mm, i64) noexcept {
      return static_cast<const Terrain*>(context)->base + static_cast<f64>(x_mm) / 1000.0;
    }
  };
  const Terrain terrain{10.0};
  GroundHeight over_terrain;
  over_terrain.ground = &ground;
  over_terrain.fallback = &Terrain::at;
  over_terrain.fallback_context = &terrain;
  over_terrain.fallback_y = -99.0;
  scene_gen::Ground g;
  g.surface_fn = &GroundHeight::at;
  g.context = &over_terrain;
  CHECK(g.surface_mm(1000, 1000) == 2.0);
  CHECK(g.surface_mm(5000, 1000) == 15.0);
  CHECK(g.floor_mm(-3000, 1000) == 7.0);
  CHECK(g.surface(WorldPos{4.0, 123.0, 4.0}) == 2.0);
  // With no function, the constant; with no ground either, the constant everywhere.
  GroundHeight over_nothing;
  over_nothing.ground = &ground;
  over_nothing.fallback_y = -1.25;
  CHECK(GroundHeight::at(&over_nothing, 1000, 1000) == 2.0);
  CHECK(GroundHeight::at(&over_nothing, 5000, 1000) == -1.25);
  over_nothing.ground = nullptr;
  CHECK(GroundHeight::at(&over_nothing, 1000, 1000) == -1.25);
}

TEST_CASE("mesh ground: its cells and what they list are bounded, whatever the triangles' sizes") {
  // One triangle of 4 km under ten thousand of a metre.
  Soup one_huge = lattice(100, 50, 1.0f, 0.0f, 0.0f, [](f32, f32) { return 0.0f; });
  {
    const u32 at = static_cast<u32>(one_huge.positions.size());
    for (const Vec3 p : {Vec3{-1000, -10, -1000}, Vec3{-1000, -10, 3000}, Vec3{3000, -10, -1000}})
      one_huge.positions.push_back(p);
    for (const u32 k : {0u, 1u, 2u})
      one_huge.indices.push_back(at + k);
  }
  // A hundred of a kilometre among nine hundred of a decimetre, the hundred listed in every cell.
  Soup many_huge = lattice(30, 15, 0.1f, 0.0f, 0.0f, [](f32, f32) { return 200.0f; });
  for (u32 k = 0; k < 100; ++k) {
    const u32 at = static_cast<u32>(many_huge.positions.size());
    const f32 y = static_cast<f32>(k);
    for (const Vec3 p : {Vec3{0, y, 0}, Vec3{0, y, 1000}, Vec3{1000, y, 0}})
      many_huge.positions.push_back(p);
    for (const u32 corner : {0u, 1u, 2u})
      many_huge.indices.push_back(at + corner);
  }
  MeshGroundConfig config;
  config.max_cells = 4096;
  const auto within = [&](const MeshGround& ground) {
    const u64 cells = u64{ground.cells_x()} * ground.cells_z(), n = ground.triangles();
    CHECK(cells <= config.max_cells);
    CHECK(cells <= 2 * n);
    CHECK(ground.references() <= 8 * n + cells);
    CHECK(ground.bytes() ==
          sizeof(MeshGround) + n * 36 + (cells + 1 + u64{ground.references()}) * 4);
  };
  const MeshGround one = built(mesh_of(one_huge), config);
  within(one);
  CHECK(one.triangles() == 10001);
  CHECK(ask(one, 50000, 25000) == Answer{true, 0.0});
  CHECK(ask(one, 200000, 25000) == Answer{true, -10.0});
  CHECK_FALSE(ask(one, 2900000, 2900000).found);
  const MeshGround many = built(mesh_of(many_huge), config);
  within(many);
  CHECK(many.triangles() == 1000);
  CHECK(ask(many, 1000, 1000) == Answer{true, 200.0});
  CHECK(ask(many, 400000, 400000) == Answer{true, 99.0});
  // The bound left to itself is the triangles' own.
  const MeshGround unbounded = built(mesh_of(one_huge));
  CHECK(u64{unbounded.cells_x()} * unbounded.cells_z() <= 20002);
}

TEST_CASE("mesh ground: the cells left of and before the origin are their own") {
  // Metre quads from -8 m to 8 m under 36 cells of 3.058 m: a cell is wider than a triangle, so a
  // point looked up in the next cell can find nothing. A quotient cut towards zero does that to the
  // points before the origin.
  const Soup soup =
      lattice(16, 16, 1.0f, -8.0f, -8.0f, [](f32 x, f32 z) { return 0.5f * x + 0.25f * z; });
  MeshGroundConfig config;
  config.max_cells = 36;
  const MeshGround ground = built(mesh_of(soup), config);
  CHECK(ground.origin() == WorldPos{0.0, 0.0, 0.0});
  CHECK(ground.cell_mm() == 3058);
  CHECK(ground.cells_x() == 6);
  CHECK(ground.cells_z() == 6);
  u32 none = 0;
  f64 worst = 0.0;
  for (i64 z = -8000; z <= 8000; z += 50) {
    for (i64 x = -8000; x <= 8000; x += 50) {
      const Answer a = ask(ground, x, z);
      if (!a.found) {
        ++none;
        continue;
      }
      worst = std::max(worst, std::abs(a.y - (0.0005 * static_cast<f64>(x) +
                                              0.00025 * static_cast<f64>(z))));
    }
  }
  CHECK(none == 0);
  CHECK(worst < 1.0e-9);
}

TEST_CASE("mesh ground: what it cannot build it refuses with a sentence, and stays as it was") {
  Soup good;
  add_quad(good, {0, 2, 0}, {4, 2, 0}, {4, 2, 4}, {0, 2, 4});
  MeshGround ground = built(mesh_of(good));
  const auto refused = [&](const GroundMesh& mesh, const char* words,
                           MeshGroundConfig config = {}) {
    const GroundMesh meshes[] = {mesh_of(good), mesh};
    std::string error;
    const bool ok = ground.build(meshes, config, error);
    INFO(error);
    CHECK_FALSE(ok);
    const bool said = error.find(words) != std::string::npos;
    CHECK(said);
    CHECK(ask(ground, 1000, 1000) == Answer{true, 2.0});
  };
  constexpr f32 k_nan = std::numeric_limits<f32>::quiet_NaN();
  constexpr f32 k_inf = std::numeric_limits<f32>::infinity();
  Soup past = good;
  past.indices[4] = 9;
  refused(mesh_of(past), "ground mesh 1: index 4 names position 9, and the mesh has 4");
  Soup nan = good;
  nan.positions[3].y = k_nan;
  refused(mesh_of(nan), "ground mesh 1: position 3 is not finite");
  Soup endless = good;
  endless.positions[2].x = k_inf;
  refused(mesh_of(endless), "ground mesh 1: position 2 is not finite");
  Soup short_one = good;
  short_one.indices.pop_back();
  refused(mesh_of(short_one), "ground mesh 1 has 5 indices, which is not three a triangle");
  refused(mesh_of(good, WorldPos{std::numeric_limits<f64>::quiet_NaN(), 0.0, 0.0}),
          "ground mesh 1 stands at no place in the world");
  refused(mesh_of(good, {}, Mat3{Vec3{k_nan, 0, 0}, Vec3{0, 1, 0}, Vec3{0, 0, 1}}),
          "ground mesh 1 is turned or scaled by a number that is not finite");
  // 400 km apart, each reaches 200 km from the middle.
  refused(mesh_of(good, WorldPos{400000.0, 0.0, 0.0}), "one ground reaches 131072 m at most");
  MeshGroundConfig few;
  few.max_cells = 3;
  refused(mesh_of(good), "takes from 4 to", few);
  // A position no triangle names is not read, and no triangles at all is a ground with none.
  Soup spare = good;
  spare.positions.push_back(Vec3{k_nan, k_nan, k_nan});
  CHECK(built(mesh_of(spare)).triangles() == 2);
  const MeshGround nothing = built(std::span<const GroundMesh>{});
  CHECK(nothing.empty());
  CHECK_FALSE(ask(nothing, 0, 0).found);
}

TEST_CASE("mesh ground: eight threads get one thread's answers, and a query allocates nothing") {
  const Soup soup = lattice(80, 80, 0.25f, -10.0f, -10.0f, waves);
  const u64 before_build = mem::allocations_on_thread();
  const MeshGround ground = built(mesh_of(soup));
  // The counter sees this module's memory, so its standing still below means something.
  CHECK(mem::allocations_on_thread() > before_build);
  const std::vector<Point> asked = points(50000, 11000);
  std::vector<Answer> alone(asked.size());
  const u64 before = mem::allocations_on_thread();
  for (usize k = 0; k < asked.size(); ++k)
    alone[k].found = ground.height(asked[k].x_mm, asked[k].z_mm, alone[k].y);
  CHECK(mem::allocations_on_thread() == before);
  // The points reach a metre past the lattice on every side, so some find ground and some do not:
  // threads that agree on nothing but "none" would hold nothing.
  usize found = 0;
  for (const Answer& a : alone)
    found += a.found ? 1u : 0u;
  MESSAGE("points that found ground: " << found << " of " << asked.size());
  CHECK(found > 0);
  CHECK(found < asked.size());
  std::atomic<u32> differ{0};
  std::vector<std::thread> threads;
  for (usize t = 0; t < 8; ++t) {
    threads.emplace_back([&, t] {
      u32 wrong = 0;
      for (usize k = 0; k < asked.size(); ++k) {
        const usize at = (k + t * 6151) % asked.size();
        wrong += ask(ground, asked[at].x_mm, asked[at].z_mm) == alone[at] ? 0u : 1u;
      }
      differ.fetch_add(wrong);
    });
  }
  for (std::thread& t : threads)
    t.join();
  CHECK(differ.load() == 0);
}

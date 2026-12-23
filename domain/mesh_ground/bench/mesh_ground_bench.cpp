// What a mesh ground costs (docs/subsystems/mesh_ground.md, "What it costs"; roadmap T149): a
// million triangles built, and a million heights asked, at random and along a line. Items are
// triangles in the first and heights in the others; the first's bytes are what the ground holds, so
// bytes over items is its bytes a triangle. The last row is the worst ground for a query: one huge
// triangle holds the cells large, and a cell lists the small ones by the thousand.
#include <core/base/assert.h>
#include <domain/mesh_ground/mesh_ground.h>
#include <foundation/bench/bench.h>

#include <cmath>
#include <span>
#include <string>

using namespace engine;
using namespace engine::mesh_ground;

namespace {

// Quarter-metre quads over rolling ground, as a hand-made ground's near mesh has them: 1000 by 500
// of them is a million triangles over 250 by 125 m.
constexpr f32 k_pitch = 0.25f;

struct Patch {
  Vector<Vec3> positions;
  Vector<u32> indices;
  u32 quads_x = 0;
  u32 quads_z = 0;
};

Patch rolling(u32 quads_x, u32 quads_z, f32 pitch) {
  Patch p;
  p.quads_x = quads_x;
  p.quads_z = quads_z;
  for (u32 j = 0; j <= quads_z; ++j) {
    for (u32 i = 0; i <= quads_x; ++i) {
      const f32 x = static_cast<f32>(i) * pitch, z = static_cast<f32>(j) * pitch;
      p.positions.push_back(Vec3{x, 3.0f * std::sin(0.05f * x) * std::cos(0.07f * z), z});
    }
  }
  const u32 row = quads_x + 1;
  for (u32 j = 0; j < quads_z; ++j) {
    for (u32 i = 0; i < quads_x; ++i) {
      const u32 a = j * row + i, b = a + 1, c = a + row + 1, d = a + row;
      for (const u32 k : {a, c, b, a, d, c})
        p.indices.push_back(k);
    }
  }
  return p;
}

const Patch& patch() {
  static const Patch made =
      bench::smoke_mode() ? rolling(40, 20, k_pitch) : rolling(1000, 500, k_pitch);
  return made;
}

bool build(const Patch& p, MeshGround& out) {
  GroundMesh mesh;
  mesh.positions = {p.positions.data(), p.positions.size()};
  mesh.indices = {p.indices.data(), p.indices.size()};
  std::string error;
  return out.build(std::span<const GroundMesh>(&mesh, 1), MeshGroundConfig{}, error);
}

const MeshGround& ground() {
  static const MeshGround made = [] {
    MeshGround g;
    ENGINE_VERIFY(build(patch(), g), "mesh_ground bench: the ground did not build");
    return g;
  }();
  return made;
}

// Ten thousand triangles over 100 by 50 m, and one with legs of 4 km under them: the tests' ground
// of two scales, the same in a smoke run.
const MeshGround& two_scales() {
  static const MeshGround made = [] {
    Patch p = rolling(100, 50, 1.0f);
    const u32 at = p.positions.size();
    for (const Vec3 corner :
         {Vec3{-1000, -10, -1000}, Vec3{-1000, -10, 3000}, Vec3{3000, -10, -1000}})
      p.positions.push_back(corner);
    for (const u32 k : {0u, 1u, 2u})
      p.indices.push_back(at + k);
    MeshGround g;
    ENGINE_VERIFY(build(p, g), "mesh_ground bench: the ground of two scales did not build");
    return g;
  }();
  return made;
}

struct Point {
  i64 x_mm, z_mm;
};

// The points are made before the clock starts: what is timed reads them in order, and the ground.
void ask(bench::State& state, const MeshGround& g, const Vector<Point>& points) {
  state.set_items(points.size());
  while (state.keep_running()) {
    f64 sum = 0.0;
    u32 found = 0;
    for (const Point& p : points) {
      f64 y = 0.0;
      if (g.height(p.x_mm, p.z_mm, y)) {
        sum += y;
        ++found;
      }
    }
    bench::keep(sum);
    bench::keep(found);
  }
}

u32 point_count() { return bench::smoke_mode() ? 1000u : 1000000u; }
i64 extent_mm(u32 quads) { return static_cast<i64>(quads) * 250; }

// Points at random over a rectangle from the origin, millimetres.
Vector<Point> scattered(u32 count, i64 across, i64 along) {
  Vector<Point> out;
  u64 draw = 0x9E3779B97F4A7C15ull;
  const auto next = [&draw](i64 below) {
    draw = draw * 6364136223846793005ull + 1442695040888963407ull;
    return static_cast<i64>((draw >> 33) % static_cast<u64>(below));
  };
  for (u32 k = 0; k < count; ++k) {
    const i64 x = next(across);
    out.push_back({x, next(along)});
  }
  return out;
}

ENGINE_BENCH(ground_build, "mesh_ground.build") {
  const Patch& p = patch();
  u64 bytes = 0, triangles = 0;
  while (state.keep_running()) {
    MeshGround made;
    const bool ok = build(p, made);
    bench::keep(ok);
    ENGINE_VERIFY(ok, "mesh_ground bench: the build that is timed failed");
    bytes = made.bytes();
    triangles = made.triangles();
  }
  state.set_items(triangles);
  state.set_bytes(bytes);
}

ENGINE_BENCH(ground_height_random, "mesh_ground.height.random") {
  static const Vector<Point> points =
      scattered(point_count(), extent_mm(patch().quads_x), extent_mm(patch().quads_z));
  ask(state, ground(), points);
}

// From one corner of the patch to the other, so that a height is mostly the last one's cell.
ENGINE_BENCH(ground_height_line, "mesh_ground.height.line") {
  static const Vector<Point> points = [] {
    const i64 count = static_cast<i64>(point_count());
    const i64 across = extent_mm(patch().quads_x), along = extent_mm(patch().quads_z);
    Vector<Point> out;
    for (i64 k = 0; k < count; ++k)
      out.push_back({k * across / count, k * along / count});
    return out;
  }();
  ask(state, ground(), points);
}

// Among the small triangles of a ground of two scales: fewer heights, each a long list's.
ENGINE_BENCH(ground_height_two_scales, "mesh_ground.height.two_scales") {
  static const Vector<Point> points =
      scattered(bench::smoke_mode() ? 100u : 10000u, 100000, 50000);
  ask(state, two_scales(), points);
}

}  // namespace

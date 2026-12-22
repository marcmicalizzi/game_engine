// What a mesh ground costs (docs/subsystems/mesh_ground.md, "What it costs"; roadmap T149): a
// million triangles built, and a million heights asked, at random and along a line. Items are
// triangles in the first and heights in the others; the first's bytes are what the ground holds, so
// bytes over items is its bytes a triangle.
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

const Patch& patch() {
  static const Patch made = [] {
    Patch p;
    p.quads_x = bench::smoke_mode() ? 40u : 1000u;
    p.quads_z = bench::smoke_mode() ? 20u : 500u;
    for (u32 j = 0; j <= p.quads_z; ++j) {
      for (u32 i = 0; i <= p.quads_x; ++i) {
        const f32 x = static_cast<f32>(i) * k_pitch, z = static_cast<f32>(j) * k_pitch;
        p.positions.push_back(Vec3{x, 3.0f * std::sin(0.05f * x) * std::cos(0.07f * z), z});
      }
    }
    const u32 row = p.quads_x + 1;
    for (u32 j = 0; j < p.quads_z; ++j) {
      for (u32 i = 0; i < p.quads_x; ++i) {
        const u32 a = j * row + i, b = a + 1, c = a + row + 1, d = a + row;
        for (const u32 k : {a, c, b, a, d, c})
          p.indices.push_back(k);
      }
    }
    return p;
  }();
  return made;
}

bool build(MeshGround& out) {
  const Patch& p = patch();
  GroundMesh mesh;
  mesh.positions = {p.positions.data(), p.positions.size()};
  mesh.indices = {p.indices.data(), p.indices.size()};
  std::string error;
  return out.build(std::span<const GroundMesh>(&mesh, 1), MeshGroundConfig{}, error);
}

const MeshGround& ground() {
  static const MeshGround made = [] {
    MeshGround g;
    build(g);
    return g;
  }();
  return made;
}

struct Point {
  i64 x_mm, z_mm;
};

// The points are made before the clock starts: what is timed reads them in order, and the ground.
void ask(bench::State& state, const Vector<Point>& points) {
  const MeshGround& g = ground();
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

ENGINE_BENCH(ground_build, "mesh_ground.build") {
  patch();
  u64 bytes = 0, triangles = 0;
  while (state.keep_running()) {
    MeshGround made;
    const bool ok = build(made);
    bench::keep(ok);
    bytes = made.bytes();
    triangles = made.triangles();
  }
  state.set_items(triangles);
  state.set_bytes(bytes);
}

ENGINE_BENCH(ground_height_random, "mesh_ground.height.random") {
  static const Vector<Point> points = [] {
    const u64 across = static_cast<u64>(extent_mm(patch().quads_x));
    const u64 along = static_cast<u64>(extent_mm(patch().quads_z));
    Vector<Point> out;
    u64 draw = 0x9E3779B97F4A7C15ull;
    const auto next = [&draw](u64 below) {
      draw = draw * 6364136223846793005ull + 1442695040888963407ull;
      return static_cast<i64>((draw >> 33) % below);
    };
    for (u32 k = 0; k < point_count(); ++k) {
      const i64 x = next(across);
      out.push_back({x, next(along)});
    }
    return out;
  }();
  ask(state, points);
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
  ask(state, points);
}

}  // namespace

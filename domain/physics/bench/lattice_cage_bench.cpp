// What cutting a lattice cage from a closed mesh costs (C47): a sphere of 4,512 triangles at the
// default budget. The content build pays it once an asset; items are cages, so the rate is cages a
// second on one thread.

#include <core/containers/vector.h>
#include <core/math/math.h>
#include <domain/physics/lattice_cage.h>
#include <foundation/bench/bench.h>

#include <cmath>

using namespace engine;
using namespace engine::physics;

namespace {

void make_sphere(u32 rings, u32 segments, f32 radius, Vector<Vec3>& positions,
                 Vector<u32>& indices) {
  positions.push_back(Vec3(0.0f, radius, 0.0f));
  for (u32 r = 1; r < rings; ++r) {
    const f32 theta = k_pi * static_cast<f32>(r) / static_cast<f32>(rings);
    for (u32 s = 0; s < segments; ++s) {
      const f32 phi = 2.0f * k_pi * static_cast<f32>(s) / static_cast<f32>(segments);
      positions.push_back(Vec3(radius * std::sin(theta) * std::cos(phi), radius * std::cos(theta),
                               radius * std::sin(theta) * std::sin(phi)));
    }
  }
  positions.push_back(Vec3(0.0f, -radius, 0.0f));
  const auto ring = [segments](u32 r, u32 s) { return 1 + (r - 1) * segments + s % segments; };
  const auto triangle = [&indices](u32 a, u32 b, u32 c) {
    indices.push_back(a);
    indices.push_back(b);
    indices.push_back(c);
  };
  for (u32 s = 0; s < segments; ++s) {
    triangle(0, ring(1, s + 1), ring(1, s));
    for (u32 r = 1; r + 1 < rings; ++r) {
      triangle(ring(r, s), ring(r, s + 1), ring(r + 1, s));
      triangle(ring(r, s + 1), ring(r + 1, s + 1), ring(r + 1, s));
    }
    triangle(ring(rings - 1, s), ring(rings - 1, s + 1), positions.size() - 1);
  }
}

}  // namespace

ENGINE_BENCH(physics_lattice_cage, "physics.lattice_cage.sphere_4512") {
  Vector<Vec3> positions;
  Vector<u32> indices;
  make_sphere(48, 48, 0.3f, positions, indices);
  LatticeCage cage;
  while (state.keep_running()) {
    build_lattice_cage(positions, indices, LatticeCageOptions{}, cage);
    bench::keep(cage.report.elements);
  }
  state.set_items(1);
}

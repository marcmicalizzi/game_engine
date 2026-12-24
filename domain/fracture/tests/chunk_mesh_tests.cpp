// A chunk as a mesh: the solid's surface carried over, the break's own marked.
#include "solids.h"

using namespace engine;
using namespace engine::fracture;
using namespace engine::fracture::test;

namespace {

constexpr u32 k_inside = 99;

Vec3 twice_area(const ChunkMesh& m, u32 triangle) {
  const Vec3 a = m.positions[m.indices[triangle * 3]];
  const Vec3 b = m.positions[m.indices[triangle * 3 + 1]];
  const Vec3 c = m.positions[m.indices[triangle * 3 + 2]];
  return cross(b - a, c - a);
}

}  // namespace

TEST_CASE("fracture: a chunk's surface keeps the source's normal, UV and material") {
  const TestSolid box = make_box({-1.0f, 0.0f, -0.5f}, {1.0f, 1.0f, 0.5f});
  const SolidSource source = box.source();
  Fracture f;
  REQUIRE(fracture_solid(source, blocks(0.5f, 1), {}, f) == Refusal::none);

  f64 surface = 0.0;
  f64 off_uv = 0.0;
  f64 off_normal = 0.0;
  u32 wrong_mark = 0;
  u32 turned_in = 0;
  for (u32 c = 0; c < f.chunks.size(); ++c) {
    ChunkMesh m;
    append_chunk_mesh(f, c, source, InteriorSurface{k_inside, 0.5f}, false, m);
    REQUIRE(m.normals.size() == m.positions.size());
    REQUIRE(m.uvs.size() == m.positions.size());
    REQUIRE(m.triangle_materials.size() * 3 == m.indices.size());
    REQUIRE(m.triangle_interior.size() == m.triangle_materials.size());
    const Vec3 middle = f.chunks[c].centroid_m;
    f64 volume = 0.0;
    for (u32 t = 0; t < m.triangle_materials.size(); ++t) {
      const Vec3 n = twice_area(m, t);
      const Vec3 a = m.positions[m.indices[t * 3]];
      volume += static_cast<f64>(dot(a - middle, n)) / 6.0;
      // A sliver as thin as the lattice may face anywhere; nothing a pixel could see may.
      if (length(n) > 1.0e-5f && dot(n, m.normals[m.indices[t * 3]]) < 0.0f) ++turned_in;
      const u32 material = m.triangle_materials[t];
      if ((m.triangle_interior[t] != 0) != (material == k_inside)) ++wrong_mark;
      if (material == k_inside) continue;
      surface += static_cast<f64>(length(n)) * 0.5;
      // Face `material` of the box is its corners 4 * material on, mapped in metres from the first.
      REQUIRE(material < 6);
      const Vec3 from = box.positions[material * 4];
      const Vec3 u = normalize(box.positions[material * 4 + 1] - from);
      const Vec3 v = cross(box.normals[material * 4], u);
      for (u32 k = 0; k < 3; ++k) {
        const u32 i = m.indices[t * 3 + k];
        const Vec2 wanted{dot(m.positions[i] - from, u), dot(m.positions[i] - from, v)};
        off_uv = std::max(off_uv, static_cast<f64>(length(m.uvs[i] - wanted)));
        off_normal = std::max(
            off_normal, static_cast<f64>(length(m.normals[i] - box.normals[material * 4])));
      }
    }
    CHECK(volume == doctest::Approx(static_cast<f64>(f.chunks[c].volume_m3)).epsilon(1.0e-3));
  }
  CHECK(surface == doctest::Approx(10.0).epsilon(1.0e-5));  // 2 (2 + 2 + 1)
  CHECK(off_uv < 1.0e-5);
  CHECK(off_normal < 1.0e-5);
  CHECK(wrong_mark == 0);
  CHECK(turned_in == 0);
}

TEST_CASE("fracture: a standing solid's surface alone is closed and has no inside") {
  const TestSolid box = make_box({0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f});
  const SolidSource source = box.bare();  // no attributes: the facet's normal and metres
  Fracture f;
  REQUIRE(fracture_solid(source, blocks(0.25f, 0), {}, f) == Refusal::none);
  ChunkMesh m;
  for (u32 c = 0; c < f.chunks.size(); ++c)
    append_chunk_mesh(f, c, source, InteriorSurface{k_inside, 1.0f}, true, m);
  f64 volume = 0.0;
  for (u32 t = 0; t < m.triangle_materials.size(); ++t) {
    CHECK(m.triangle_interior[t] == 0);
    CHECK(m.triangle_materials[t] == 0);
    volume += static_cast<f64>(dot(m.positions[m.indices[t * 3]], twice_area(m, t))) / 6.0;
  }
  CHECK(volume == doctest::Approx(1.0).epsilon(1.0e-5));
}

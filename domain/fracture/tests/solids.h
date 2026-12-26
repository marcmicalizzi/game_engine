#pragma once

// The solids the cases break, and the one check of every exact promise at once.

#include "../src/sites.h"
#include "../src/solid.h"

#include <core/containers/hash_map.h>
#include <core/math/deterministic.h>
#include <domain/fracture/fracture.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <span>

namespace engine::fracture::test {

struct TestSolid {
  Vector<Vec3> positions;
  Vector<Vec3> normals;
  Vector<Vec2> uvs;
  Vector<u32> indices;
  Vector<u32> materials;

  SolidSource source() const {
    return SolidSource{{positions.data(), positions.size()},
                       {indices.data(), indices.size()},
                       {normals.data(), normals.size()},
                       {uvs.data(), uvs.size()},
                       {materials.data(), materials.size()}};
  }

  // Bare positions and indices, for a case about shape alone.
  SolidSource bare() const {
    SolidSource s = source();
    s.normals = {};
    s.uvs = {};
    s.triangle_materials = {};
    return s;
  }

  // A flat polygon as a fan, counter-clockwise from outside, its UVs in its own plane in metres.
  void face(std::span<const Vec3> ring, u32 material) {
    const u32 base = positions.size();
    const Vec3 n = normalize(cross(ring[1] - ring[0], ring[2] - ring[0]));
    const Vec3 u = normalize(ring[1] - ring[0]);
    const Vec3 v = cross(n, u);
    for (const Vec3& p : ring) {
      positions.push_back(p);
      normals.push_back(n);
      uvs.push_back(Vec2{dot(p - ring[0], u), dot(p - ring[0], v)});
    }
    for (u32 k = 1; k + 1 < ring.size(); ++k) {
      indices.push_back(base);
      indices.push_back(base + k);
      indices.push_back(base + k + 1);
      materials.push_back(material);
    }
  }
};

// Six faces of four corners each; face f carries material f. `turn` rows are the box's axes.
inline TestSolid make_box(const Vec3& lo, const Vec3& hi, const Vec3 (&turn)[3]) {
  TestSolid s;
  Vec3 corner[8];
  for (u32 i = 0; i < 8; ++i)
    corner[i] = turn[0] * ((i & 1u) != 0 ? hi.x : lo.x) + turn[1] * ((i & 2u) != 0 ? hi.y : lo.y) +
                turn[2] * ((i & 4u) != 0 ? hi.z : lo.z);
  constexpr u32 k_faces[6][4] = {{1, 3, 7, 5}, {0, 4, 6, 2}, {2, 6, 7, 3},
                                 {0, 1, 5, 4}, {4, 5, 7, 6}, {0, 2, 3, 1}};
  for (u32 f = 0; f < 6; ++f) {
    const Vec3 ring[4] = {corner[k_faces[f][0]], corner[k_faces[f][1]], corner[k_faces[f][2]],
                          corner[k_faces[f][3]]};
    s.face(ring, f);
  }
  return s;
}

inline TestSolid make_box(const Vec3& lo, const Vec3& hi) {
  const Vec3 axes[3] = {{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}};
  return make_box(lo, hi, axes);
}

// A turn about no axis of the grid, from Euler's four-square identity: its entries are exact
// quotients of small integers, so no toolchain's trigonometry is in it.
inline TestSolid make_turned_box(const Vec3& lo, const Vec3& hi) {
  constexpr f32 k = 1.0f / 30.0f;  // the quaternion (1, 2, 3, 4), whose square is 30
  const Vec3 axes[3] = {Vec3{-20.0f, 20.0f, 10.0f} * k, Vec3{4.0f, -10.0f, 28.0f} * k,
                        Vec3{22.0f, 20.0f, 4.0f} * k};
  return make_box(lo, hi, axes);
}

// A loft of regular rings about y, (radius, height) each: `sides` flat staves in every band.
inline TestSolid make_drum(u32 sides, std::span<const Vec2> profile) {
  TestSolid s;
  const auto at = [&](u32 ring, u32 side) {
    const f64 share = static_cast<f64>(side % sides) / static_cast<f64>(sides);
    const f64 turn = 6.283185307179586477 * share;
    const f64 r = static_cast<f64>(profile[ring].x);
    return Vec3{static_cast<f32>(r * det::cos(turn)), profile[ring].y,
                static_cast<f32>(r * det::sin(turn))};
  };
  Vector<Vec3> bottom;
  Vector<Vec3> top;
  const u32 last = static_cast<u32>(profile.size()) - 1;
  for (u32 i = 0; i < sides; ++i) {
    bottom.push_back(at(0, i));
    top.push_back(at(last, sides - i));
  }
  s.face({bottom.data(), bottom.size()}, 0);
  s.face({top.data(), top.size()}, 1);
  for (u32 band = 0; band < last; ++band) {
    for (u32 i = 0; i < sides; ++i) {
      const Vec3 ring[4] = {at(band, i), at(band + 1, i), at(band + 1, i + 1), at(band, i + 1)};
      s.face(ring, 2);
    }
  }
  return s;
}

inline TestSolid make_barrel() {
  const Vec2 profile[4] = {{0.75f, -1.0f}, {1.0f, -0.25f}, {1.0f, 0.25f}, {0.75f, 1.0f}};
  return make_drum(24, profile);
}

inline FractureLaw blocks(f32 top_size_m, u32 levels) {
  FractureLaw law = law_of(FractureMaterial::stone);
  law.top_size_m = top_size_m;
  law.levels = levels;
  return law;
}

// Every promise of docs/subsystems/fracture.md that holds for any solid and any law, from what the
// public result says, with the solid's own planes built again from the source.
inline void check_promises(const SolidSource& source, const FractureLaw& law,
                           const FractureOptions& options, const Fracture& f,
                           const FractureReport& report) {
  REQUIRE(!f.chunks.empty());
  REQUIRE(f.sites.size() == f.chunks.size());
  REQUIRE(f.lattice.size() == f.positions.size());
  Solid solid;
  FractureReport again;
  REQUIRE(build_solid(source, law, options, solid, again) == Refusal::none);
  REQUIRE(solid.planes.size() == f.facets.size());

  // A corner rounded to an eighth moves at most sqrt(3)/16 of a step.
  constexpr f64 k_rounding = 0.1083;
  const auto beyond = [](const Plane& p, const Vec3i& v) {
    const f64 a = static_cast<f64>(p.a);
    const f64 b = static_cast<f64>(p.b);
    const f64 c = static_cast<f64>(p.c);
    const f64 side = a * static_cast<f64>(v.x) + b * static_cast<f64>(v.y) +
                     c * static_cast<f64>(v.z) - 8.0 * static_cast<f64>(p.d);
    return side / (8.0 * std::sqrt(a * a + b * b + c * c));  // steps
  };
  const auto wall = [&](u32 self, u32 other) {
    const Vec3i& p = f.sites[self];
    const Vec3i& q = f.sites[other];
    Plane plane;
    plane.a = 2 * f.metric[0] * (i64{q.x} - p.x);
    plane.b = 2 * f.metric[1] * (i64{q.y} - p.y);
    plane.c = 2 * f.metric[2] * (i64{q.z} - p.z);
    plane.d = f.metric[0] * (i64{q.x} * q.x - i64{p.x} * p.x) +
              f.metric[1] * (i64{q.y} * q.y - i64{p.y} * p.y) +
              f.metric[2] * (i64{q.z} * q.z - i64{p.z} * p.z);
    return plane;
  };

  u32 outside_solid = 0;
  u32 across_a_wall = 0;
  u32 off_its_face = 0;
  u32 unpaired = 0;
  u32 not_reversed = 0;
  u32 open_edges = 0;
  u32 wrong_vertices = 0;
  u32 no_room = 0;
  f64 volume = 0.0;
  for (u32 c = 0; c < f.chunks.size(); ++c) {
    const Chunk& chunk = f.chunks[c];
    volume += static_cast<f64>(chunk.volume_m3);
    if (!(chunk.volume_m3 > 0.0f)) ++no_room;
    if (static_cast<f64>(chunk.inner_radius_m) <
        static_cast<f64>(options.min_half_thickness_m) * 0.999)
      ++no_room;

    // Inside every plane of the solid, and on its own side of the wall with every other site: with
    // both, each chunk is convex and no two share more than the rounding.
    for (u32 k = 0; k < chunk.vertex_count; ++k) {
      const Vec3i& v = f.lattice[f.chunk_vertices[chunk.first_vertex + k]];
      if (k > 0 && f.chunk_vertices[chunk.first_vertex + k - 1] >=
                       f.chunk_vertices[chunk.first_vertex + k])
        ++wrong_vertices;
      for (const Plane& p : solid.planes)
        if (beyond(p, v) > k_rounding) ++outside_solid;
      for (u32 other = 0; other < f.sites.size(); ++other)
        if (other != c && beyond(wall(c, other), v) > k_rounding) ++across_a_wall;
    }

    HashMap<u64, i32> edges;
    for (u32 i = chunk.first_face; i < chunk.first_face + chunk.face_count; ++i) {
      const ChunkFace& face = f.faces[i];
      const bool inside = (face.flags & k_face_interior) != 0;
      const Plane plane = inside ? wall(c, face.other) : solid.planes[face.other];
      for (u32 k = 0; k < face.count; ++k) {
        const u32 u = f.loops[face.first + k];
        const u32 v = f.loops[face.first + (k + 1) % face.count];
        // A corner of a face that is not in the chunk's own list is one no hull is given.
        const u32* const list = f.chunk_vertices.data() + chunk.first_vertex;
        if (!std::binary_search(list, list + chunk.vertex_count, u)) ++wrong_vertices;
        if (std::fabs(beyond(plane, f.lattice[u])) > k_rounding) ++off_its_face;
        edges[u < v ? (u64{u} << 32) | v : (u64{v} << 32) | u] += u < v ? 1 : -1;
      }
      if (!inside) {
        if (face.twin != k_no_chunk) ++unpaired;
        continue;
      }
      if (face.twin >= f.faces.size() || f.faces[face.twin].twin != i ||
          f.faces[face.twin].other != c || f.faces[face.twin].count != face.count) {
        ++unpaired;
        continue;
      }
      const ChunkFace& twin = f.faces[face.twin];
      for (u32 k = 0; k < face.count; ++k)
        if (f.loops[face.first + k] != f.loops[twin.first + (face.count - k) % face.count])
          ++not_reversed;
    }
    for (const i32 balance : edges.values())
      if (balance != 0) ++open_edges;
  }
  CHECK(outside_solid == 0);
  CHECK(across_a_wall == 0);
  CHECK(off_its_face == 0);
  CHECK(unpaired == 0);
  CHECK(not_reversed == 0);
  CHECK(open_edges == 0);
  CHECK(wrong_vertices == 0);
  CHECK(no_room == 0);
  CHECK(std::fabs(report.chunks_volume_m3 - report.solid_volume_m3) <= report.volume_bound_m3);
  CHECK(volume == doctest::Approx(report.chunks_volume_m3).epsilon(1.0e-5));
  CHECK(report.sites_placed - report.sites_left_out <= f.chunks.size());
}

}  // namespace engine::fracture::test

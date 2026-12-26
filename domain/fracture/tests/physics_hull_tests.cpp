// Every chunk is a hull the physics backend takes as it is, with no second pass. Compiled only
// where the physics capability is (CMakeLists.txt).
#include "solids.h"

#include <domain/physics/physics.h>

using namespace engine;
using namespace engine::fracture;
using namespace engine::fracture::test;

namespace {

// Assumed, not derived: 1 mm on each axis, sqrt(3) of it over three, and the rest an f32's. The
// backend (its hull builder's `AssignPointToFace`) leaves a corner out when it stands within 1 mm
// of a face's plane and within 1 mm of that face's edges, so within 1.42 mm of the face; but the
// bounds may miss a different corner on each axis, and faces move as the hull grows. Judge a red by
// the gap the case prints and the chunk's own corners, not by a wider constant.
constexpr f32 k_reach_tolerance = 0.00175f;

}  // namespace

TEST_CASE("fracture: physics takes every chunk of a wall, a barrel and a pane as a hull") {
  physics::World world;
  physics::WorldOptions world_options;
  world_options.max_bodies = 16;
  world_options.max_body_pairs = 64;
  world_options.max_contact_constraints = 64;
  world_options.debris_cap = 4;
  world_options.max_constraints = 0;
  REQUIRE(world.init(world_options) == physics::Status::Ok);

  const auto take_all = [&](const SolidSource& source, const FractureLaw& law) {
    Fracture f;
    const Refusal refusal = fracture_solid(source, law, {}, f);
    INFO(refusal_text(refusal));
    REQUIRE(refusal == Refusal::none);
    u32 refused = 0;
    u32 shrunk = 0;
    u32 most = 0;
    f32 widest_gap = 0.0f;
    Vector<Vec3> points;
    for (const Chunk& chunk : f.chunks) {
      points.clear();
      for (u32 k = 0; k < chunk.vertex_count; ++k)
        points.push_back(f.positions[f.chunk_vertices[chunk.first_vertex + k]] - chunk.centroid_m);
      // From the faces and not from the points, so a corner missing from the list shows.
      Aabb3 wanted = Aabb3::empty();
      for (u32 i = chunk.first_face; i < chunk.first_face + chunk.face_count; ++i)
        for (u32 k = 0; k < f.faces[i].count; ++k)
          wanted.expand(f.positions[f.loops[f.faces[i].first + k]] - chunk.centroid_m);
      most = std::max(most, chunk.vertex_count);
      physics::ShapeId shape;
      if (world.create_convex_hull({points.data(), points.size()}, shape) != physics::Status::Ok) {
        ++refused;
        continue;
      }
      // Taking the points is not keeping them: the hull reaches as far as the chunk each way, to
      // the backend's tolerance. Its volume is not checked; the physics module does not tell it.
      Aabb3 got;
      REQUIRE(world.shape_bounds(shape, got));
      const f32 gap = std::max(length(got.min - wanted.min), length(got.max - wanted.max));
      widest_gap = std::max(widest_gap, gap);
      if (!(gap <= k_reach_tolerance)) ++shrunk;
    }
    MESSAGE("chunks ", f.chunks.size(), ", corners at most ", most, ", widest gap in metres ",
            widest_gap);
    CHECK(refused == 0);
    CHECK(shrunk == 0);
    CHECK(most <= k_physics_hull_points);
  };

  const TestSolid wall = make_box({-1.1f, 0.0f, -0.05f}, {1.1f, 0.9f, 0.05f});
  take_all(wall.source(), law_of(FractureMaterial::brickwork));
  const TestSolid barrel = make_barrel();
  take_all(barrel.source(), blocks(0.75f, 1));
  const TestSolid pane = make_box({0.0f, 0.0f, 0.0f}, {1.0f, 0.75f, 0.0078125f});
  FractureLaw glass = law_of(FractureMaterial::annealed_glass);
  glass.centre_m = Vec3{0.375f, 0.5f, 0.00390625f};
  glass.sectors = 12;
  glass.first_ring_m = 0.05f;
  glass.ring_growth = 1.6f;
  take_all(pane.source(), glass);
}

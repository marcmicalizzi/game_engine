// Every chunk is a hull the physics backend takes as it is, with no second pass. Compiled only
// where the physics capability is (CMakeLists.txt).
#include "solids.h"

#include <domain/physics/physics.h>

using namespace engine;
using namespace engine::fracture;
using namespace engine::fracture::test;

namespace {

// The backend leaves out a point within 1 mm of the hull it has: sqrt(3) of that over three axes,
// and the rest is an f32's.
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
    Vector<Vec3> points;
    for (const Chunk& chunk : f.chunks) {
      points.clear();
      Aabb3 wanted = Aabb3::empty();
      for (u32 k = 0; k < chunk.vertex_count; ++k) {
        points.push_back(f.positions[f.chunk_vertices[chunk.first_vertex + k]] - chunk.centroid_m);
        wanted.expand(points.back());
      }
      most = std::max(most, chunk.vertex_count);
      physics::ShapeId shape;
      if (world.create_convex_hull({points.data(), points.size()}, shape) != physics::Status::Ok) {
        ++refused;
        continue;
      }
      // Taking the points is not keeping them: the hull reaches as far as the chunk each way, to
      // the backend's tolerance. Its volume is not checked; the physics module does not tell it.
      Aabb3 got;
      if (!world.shape_bounds(shape, got) || length(got.min - wanted.min) > k_reach_tolerance ||
          length(got.max - wanted.max) > k_reach_tolerance)
        ++shrunk;
    }
    MESSAGE("chunks ", f.chunks.size(), ", corners at most ", most);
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

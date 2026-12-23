// Every chunk is a hull the physics backend takes as it is, with no second pass. Compiled only
// where the physics capability is (CMakeLists.txt).
#include "solids.h"

#include <domain/physics/physics.h>

using namespace engine;
using namespace engine::fracture;
using namespace engine::fracture::test;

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
    u32 most = 0;
    Vector<Vec3> points;
    for (const Chunk& chunk : f.chunks) {
      points.clear();
      for (u32 k = 0; k < chunk.vertex_count; ++k)
        points.push_back(f.positions[f.chunk_vertices[chunk.first_vertex + k]] - chunk.centroid_m);
      most = std::max(most, chunk.vertex_count);
      physics::ShapeId shape;
      if (world.create_convex_hull({points.data(), points.size()}, shape) != physics::Status::Ok)
        ++refused;
    }
    MESSAGE("chunks ", f.chunks.size(), ", corners at most ", most);
    CHECK(refused == 0);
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

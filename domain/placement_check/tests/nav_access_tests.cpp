// The access rule over the engine's own navigation mesh (placement_check.md, "Behind the table: the
// navigation mesh"): `CheckNav`'s two functions on `nav::NavMesh::find_nearest` and
// `nav::RegionGraph::connected`. Compiled where the configuration has the nav capability
// (CMakeLists.txt); the rule itself is tested without it in placement_check_tests.cpp.
#include <core/containers/vector.h>
#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/nav/nav_mesh.h>
#include <domain/nav/region_graph.h>
#include <domain/nav/tile.h>
#include <domain/placement_check/placement_check.h>

#include <doctest/doctest.h>

#include <span>

using namespace engine;
using namespace engine::placement_check;

namespace {

// A floor's top, or a wall's, as two triangles wound counter-clockwise from above.
void add_top(Vector<Vec3>& vertices, Vector<u32>& indices, f32 x0, f32 x1, f32 y, f32 z0, f32 z1) {
  const u32 base = vertices.size();
  vertices.push_back(Vec3(x0, y, z0));
  vertices.push_back(Vec3(x0, y, z1));
  vertices.push_back(Vec3(x1, y, z1));
  vertices.push_back(Vec3(x1, y, z0));
  for (const u32 i : {0u, 1u, 2u, 0u, 2u, 3u})
    indices.push_back(base + i);
}

// Two floors, 128 m by 64, with four metres of nothing between them: the tile west of x = 64 holds
// one and the tile east of it the other, and nothing joins them. The mesh is in a frame whose
// origin is `origin`, as a mesh's float32 places have to be far from the world's.
struct Floors {
  WorldPos origin{};
  nav::NavBuildParams params;
  nav::NavMesh mesh;
  nav::RegionGraph graph;

  bool build() {
    params.agent_radius = 0.5f;
    params.height_min = -8.0f;
    params.height_max = 32.0f;
    nav::NavMeshOptions options;
    options.origin = params.origin;
    options.tile_size = params.tile_size;
    options.max_tiles = 16;
    if (mesh.init(options) != nav::Status::Ok) return false;

    Vector<Vec3> vertices;
    Vector<u32> indices;
    add_top(vertices, indices, 0.0f, 62.0f, 0.0f, 0.0f, 64.0f);
    add_top(vertices, indices, 66.0f, 128.0f, 0.0f, 0.0f, 64.0f);
    nav::TileGeometry geometry;
    geometry.vertices = std::span<const Vec3>(vertices.data(), vertices.size());
    geometry.indices = std::span<const u32>(indices.data(), indices.size());
    for (i32 x = 0; x < 2; ++x) {
      nav::NavTileData tile;
      if (nav::build_tile(params, nav::TileCoord{x, 0}, geometry, tile) != nav::Status::Ok)
        return false;
      if (!tile.walkable() || mesh.add_tile(tile) != nav::Status::Ok) return false;
      graph.set_tile(tile);
    }
    return true;
  }
};

bool floors_nearest(const void* context, WorldPos at, f64 within_m, WorldPos& out) {
  const Floors& floors = *static_cast<const Floors*>(context);
  nav::NavPoint point;
  const Vec3 half(static_cast<f32>(within_m));
  if (!floors.mesh.find_nearest(relative(at, floors.origin), half, nav::PathFilter{}, point))
    return false;
  out = absolute(floors.origin, point.position);
  return true;
}

bool floors_connected(const void* context, WorldPos from, WorldPos to) {
  const Floors& floors = *static_cast<const Floors*>(context);
  return floors.graph.connected(relative(from, floors.origin), relative(to, floors.origin));
}

// The table a host fills, its walker's width from the parameters the mesh was built with.
CheckNav nav_of(const Floors& floors) {
  CheckNav nav;
  nav.nearest = &floors_nearest;
  nav.connected = &floors_connected;
  nav.context = &floors;
  nav.start = floors.origin + DVec3{8.0, 0.0, 8.0};
  nav.walker_width_m = 2.0 * static_cast<f64>(floors.params.agent_radius);
  return nav;
}

}  // namespace

TEST_CASE("placement_check: a host fills the walker's width from the mesh's build parameters") {
  Floors floors;
  REQUIRE(floors.build());
  const CheckNav nav = nav_of(floors);
  PlacedBox box;
  box.id = Id128::from_parts(1, 1);
  box.box = Aabb3{Vec3(-0.5f, 0.0f, -0.5f), Vec3(0.5f, 1.0f, 0.5f)};
  box.position = WorldPos{20.0, 0.0, 20.0};
  box.flags = k_needs_access;
  const CheckReport report =
      check(std::span<const PlacedBox>(&box, 1), CheckConfig{}, CheckGround{}, &nav);
  // Twice this mesh's radius of 0.5 m, and not twice nav's default of 0.6.
  CHECK(report.used.access_step_m == 1.0);
  CHECK(report.findings.empty());
}

TEST_CASE("placement_check: the navigation mesh answers for access") {
  Floors floors;
  floors.origin = WorldPos{420000.0, 0.0, -420000.0};
  REQUIRE(floors.build());
  const CheckNav nav = nav_of(floors);

  const DVec3 places[4] = {
      DVec3{20.0, 0.0, 20.0},   // on the start's floor
      DVec3{62.5, 0.0, 40.0},   // over its edge, which the mesh keeps the walker's radius from
      DVec3{100.0, 0.0, 20.0},  // on the other floor
      DVec3{20.0, 0.0, 90.0},   // 26 m past both
  };
  Vector<PlacedBox> boxes;
  for (u32 i = 0; i < 4; ++i) {
    PlacedBox box;
    box.id = Id128::from_parts(1, i + 1u);
    box.box = Aabb3{Vec3(-0.5f, 0.0f, -0.5f), Vec3(0.5f, 1.0f, 0.5f)};
    box.position = floors.origin + places[i];
    box.flags = k_needs_access;
    boxes.push_back(box);
  }
  const CheckReport report = check(std::span<const PlacedBox>(boxes.data(), boxes.size()),
                                   CheckConfig{}, CheckGround{}, &nav);
  REQUIRE(report.findings.size() == 2u);
  CHECK(report.findings[0].rule == Rule::Unreachable);
  CHECK(report.findings[0].id == Id128::from_parts(1, 3));
  CHECK(report.findings[0].detail == Detail::NotConnected);
  // The mesh's surface is within a cell of the floor it was built from.
  CHECK(report.findings[0].distance_m < 0.5);
  CHECK(report.findings[1].rule == Rule::Unreachable);
  CHECK(report.findings[1].id == Id128::from_parts(1, 4));
  CHECK(report.findings[1].detail == Detail::NoWalkablePoint);
}

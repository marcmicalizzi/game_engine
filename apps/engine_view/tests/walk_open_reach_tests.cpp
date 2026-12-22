// A walker on a floor over a basin the sea cannot get to (roadmap W325; docs/subsystems/water.md,
// "Where its water can get to", "Wading"): the walled basin lies 8 m and more under the sea's level
// with a step in its ground, and the floor half a metre under it, which is what stopped a walker in
// a corridor under a city: over its feet the water capability answered the sea's level less the
// ground 8 m down, and at the step it was deeper ahead. No GPU and no window; the walker is
// physics', since a walker that follows the ground has no floor to stand on.
#include "../walk.h"

#include <domain/geometry/cluster_lod.h>
#include <domain/scene_gen/scene_gen.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/terrain.h>

#include <doctest/doctest.h>

#include <cmath>
#include <span>
#include <string>

#if ENGINE_VIEW_WATER
#include <systems/water/water.h>

using namespace engine;

namespace {

constexpr f64 k_level = 0.0;
constexpr f32 k_floor = -0.46f;

// A plain a metre over the level; the sea's ground west of x = -40; and a basin 40 m square about
// the origin, 8 m under the level and 12 m past x = 0.5: a walker over it wades at a quarter of 1.5
// m/s and is within the chest's quarter metre of the step after two thirds of a second.
f64 station_ground(const void*, i64 x_mm, i64 z_mm) noexcept {
  if (x_mm < -40000) return -8.0;
  if (x_mm > -20000 && x_mm < 20000 && z_mm > -20000 && z_mm < 20000)
    return x_mm > 500 ? -12.0 : -8.0;
  return 1.0;
}

scene_gen::Ground ground_here() {
  scene_gen::Ground g;
  g.surface_fn = &station_ground;
  return g;
}

scene::WaterBody sea_block() {
  scene::WaterBody b;
  b.name = "sea";
  b.level_m = k_level;
  b.open = true;
  const f64 corners[4][2] = {{-60.0, -10.0}, {-44.0, -10.0}, {-44.0, 10.0}, {-60.0, 10.0}};
  for (const auto& c : corners) b.shape.polygon.push_back(WorldPos{c[0], 0.0, c[1]});
  return b;
}

// engine-view's wading (main.cpp's `Wading::depth`), over this ground: the depth of the water over
// the terrain under the walker, as where it stands on the terrain.
struct Station {
  water::Body sea;
  scene_gen::Ground ground;
};
f32 station_depth(const void* context, WorldPos at, const view::WadeFloor&) noexcept {
  const Station& s = *static_cast<const Station*>(context);
  return water::depth_at(std::span<const water::Body>(&s.sea, 1), s.ground, at);
}
// The same, over the floor where it stands on one.
f32 station_depth_over(const void* context, WorldPos at, const view::WadeFloor& under) noexcept {
  const Station& s = *static_cast<const Station*>(context);
  const std::span<const water::Body> bodies(&s.sea, 1);
  return under.terrain ? water::depth_at(bodies, s.ground, at)
                       : water::depth_over(bodies, s.ground, at, under.height_m);
}

// The station's floor, 20 m square: one box, its top at `k_floor`, over no terrain of the walker's.
renderer::SceneData floor_scene() {
  renderer::SceneData scene;
  const Vec3 corners[8] = {{-0.5f, -0.5f, -0.5f}, {0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, -0.5f},
                           {-0.5f, 0.5f, -0.5f},  {-0.5f, -0.5f, 0.5f}, {0.5f, -0.5f, 0.5f},
                           {0.5f, 0.5f, 0.5f},    {-0.5f, 0.5f, 0.5f}};
  const u32 faces[36] = {0, 3, 2, 0, 2, 1, 4, 5, 6, 4, 6, 7, 0, 4, 7, 0, 7, 3,
                         1, 2, 6, 1, 6, 5, 0, 1, 5, 0, 5, 4, 3, 7, 6, 3, 6, 2};
  std::string error;
  geometry::ClusterLodMesh cube;
  REQUIRE_MESSAGE(geometry::build_cluster_lod(std::span<const Vec3>(corners, 8),
                                              std::span<const u32>(faces, 36),
                                              geometry::ClusterLodOptions{}, cube, &error),
                  error);
  REQUIRE_MESSAGE(
      geometry::merge_cluster_meshes(std::span<const geometry::ClusterLodMesh>(&cube, 1), scene.lod,
                                     scene.parts, &error),
      error);
  scene.mesh_fit.resize(scene.parts.size(), Mat4::identity());
  renderer::SceneInstance instance;
  instance.transform.position = Vec3{0.0f, k_floor - 1.0f, 0.0f};
  gfx::InstanceDesc desc;
  REQUIRE_MESSAGE(renderer::make_instance(scene, instance, 0, desc, &error), error);
  scene.instances.push_back(desc);
  renderer::PropCollider box;
  box.shape = renderer::PropShape::box;
  box.half_extents = Vec3{10.0f, 0.5f, 10.0f};
  box.center = Vec3{0.0f, 0.5f, 0.0f};
  scene.colliders.push_back(box);
  scene.instance_colliders.push_back(static_cast<u16>(scene.colliders.size()));
  scene.pair_count = scene.parts[0].cluster_count;
  return scene;
}

struct Walked {
  bool physical = false;
  f64 x = 0.0;
  view::WalkStats stats;
};
// Dropped at the floor's middle and walked east for two seconds, over the basin's step.
Walked walk(const renderer::SceneData& scene, view::DepthFn depth, const Station& station) {
  view::Walker walker;
  std::string error;
  REQUIRE_MESSAGE(walker.start(view::WalkParams{}, 240, scene, &error), error);
  Walked out;
  out.physical = std::string(walker.collision()) == "physics";
  if (!out.physical) return out;
  walker.set_water(depth, &station);
  (void)walker.drop(WorldPos{0.0, static_cast<f64>(k_floor) + 5.0, 0.0});
  REQUIRE_FALSE(walker.refused());
  view::WalkInput in;
  in.move = Vec2{0.0f, 1.0f};
  in.yaw = -1.5707963f;  // +x
  for (u32 t = 0; t < 480; ++t) (void)walker.step(in);
  out.x = walker.feet().x;
  out.stats = walker.stats();
  return out;
}

}  // namespace

TEST_CASE("walk: a floor over a basin the sea cannot get to is dry, over a step in its ground") {
  Station station;
  std::string error;
  REQUIRE_MESSAGE(water::read_body(sea_block(), station.sea, &error), error);
  station.ground = ground_here();
  const renderer::SceneData scene = floor_scene();
  const Walked was = walk(scene, &station_depth, station);
  if (!was.physical) {
    MESSAGE("no physics in this build: no floor to stand on");
    return;
  }
  // As it was: the sea over the ground 8 m down, and at the step deeper ahead, a wall.
  MESSAGE("without the mask: x " << was.x << ", " << was.stats.max_depth_m << " m deep, "
                                 << was.stats.stopped_ticks << " ticks stopped");
  CHECK(was.stats.stopped_ticks > 0u);
  CHECK(was.x < 0.6);
  const Walked over = walk(scene, &station_depth_over, station);
  CHECK(over.stats.max_depth_m > 0.4f);  // and the sea stood 0.46 m over the floor itself

  REQUIRE(scene_gen::build_open_reach(sea_block(), station.ground,
                                      scene_gen::open_reach_domain(64.0), {}, nullptr,
                                      station.sea.reach));
  REQUIRE_FALSE(station.sea.reach.empty());
  for (const view::DepthFn depth : {&station_depth, &station_depth_over}) {
    const Walked is = walk(scene, depth, station);
    MESSAGE("with it: x " << is.x << ", " << is.stats.max_depth_m << " m deep, "
                          << is.stats.stopped_ticks << " ticks stopped");
    CHECK(is.stats.max_depth_m == 0.0f);
    CHECK(is.stats.wading_ticks == 0u);
    CHECK(is.stats.stopped_ticks == 0u);
    CHECK(is.x > 2.9);  // full speed: 3 m in 2 s
  }
}

#endif

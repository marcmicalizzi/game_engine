// A space under the terrain in the collision ground (scene_collision.h, `ground_under` and
// `follow`; terrain.md, "Spaces under the ground"; roadmap W323): a point inside one has no
// heightfield under it, a walker there goes nowhere when the ground over it moves, and the form
// that asks about a column answers the heightfield as it did.
#include <domain/physics/character.h>
#include <domain/physics/physics.h>
#include <domain/scene_gen/scene_gen.h>
#include <domain/scene_gen/tile_source.h>
#include <systems/renderer/scene.h>
#include <systems/scene_collision/scene_collision.h>
#include <systems/world/world.h>

#include <doctest/doctest.h>

#include <span>
#include <string>

using namespace engine;
using namespace engine::scene_collision;

namespace {

void level_destroy(void*) noexcept {}
f32 level_height(const void*, f32, f32) noexcept { return 0.0f; }
constexpr scene_gen::GroundOps k_level_ops{.destroy = &level_destroy, .height = &level_height};

// A ground that is level and moves: its height, everywhere, is the time asked for, in metres.
bool rising_heights(const void*, f64 time_s, i64, i64, i32, i32, u32 nx, u32 nz, u32, u32,
                    std::span<f32> out) noexcept {
  for (u32 k = 0; k < nx * nz; ++k)
    out[k] = static_cast<f32>(time_s);
  return true;
}
f64 rising_travel(const void*, f64 from_s, f64 to_s, i64) noexcept {
  return to_s > from_s ? to_s - from_s : from_s - to_s;
}
constexpr scene_gen::TileSourceOps k_rising_ops{.heights = &rising_heights,
                                                .travel_m = &rising_travel};

constexpr f64 k_cx = 16.0, k_cz = 16.0;  // the room's middle
constexpr f64 k_room_floor = -4.0;

// An 8 m square round (`k_cx`, `k_cz`), from a tenth of a metre under the room's floor to 2 m over
// the ground's first height: a room open to the sky, which therefore spans 0 m.
scene::TerrainSpace room_space() {
  scene::TerrainSpace space;
  space.name = "dock";
  space.polygon = {WorldPos{k_cx - 4.0, 0.0, k_cz - 4.0}, WorldPos{k_cx + 4.0, 0.0, k_cz - 4.0},
                   WorldPos{k_cx + 4.0, 0.0, k_cz + 4.0}, WorldPos{k_cx - 4.0, 0.0, k_cz + 4.0}};
  space.floor_m = k_room_floor - 0.1;
  space.roof_m = 2.0;
  return space;
}

struct Risen {
  WorldPos before{};  // the feet standing on the room's floor, the ground at 0
  WorldPos after{};   // and once the ground has risen to 1 m and the walker has followed it
  u64 lifts = 0;
  u64 carries = 0;
};

// A walker on a floor 4 m under a ground that then rises a metre, the room declared or not. The
// ground's questions are asked here too, where the consumer that answers them is alive.
Risen stand_under_rising_ground(bool declared) {
  scene_gen::GroundProvider ground(&k_level_ops, nullptr);
  const scene_gen::TileSource rising(&k_rising_ops, nullptr);
  renderer::SceneData scene;
  if (declared) {
    const scene::TerrainSpace space = room_space();
    std::string why;
    REQUIRE_MESSAGE(scene.terrain.spaces.build({&space, 1}, {}, &why), why);
  }
  physics::World physics;
  physics::WorldOptions options;
  options.max_bodies = 256;
  options.max_body_pairs = 1024;
  options.max_contact_constraints = 1024;
  REQUIRE(physics.init(options) == physics::Status::Ok);
  physics::ShapeId floor_shape;
  REQUIRE(physics.create_box(Vec3{4.0f, 0.5f, 4.0f}, floor_shape) == physics::Status::Ok);
  physics::BodyDesc floor;
  floor.shape = floor_shape;
  floor.transform.position = WorldPos{k_cx, k_room_floor - 0.5, k_cz};
  floor.motion = physics::MotionType::Static;
  floor.layer = physics::Layer::Static;
  physics::BodyId floor_body;
  REQUIRE(physics.create_body(floor, floor_body) == physics::Status::Ok);

  SceneCollision collision;
  std::string error;
  REQUIRE_MESSAGE(collision.create(physics, scene, &ground, Config{}, &error, &rising), error);
  GroundTime time;
  time.moving = true;  // both fields at 0 s: the ground at 0 m
  collision.set_ground_time(time);
  world::RingParams params;
  params.tile_size = 32.0f;
  params.ring_count = 1;
  for (f32& r : params.radius)
    r = 0.0f;
  params.radius[0] = 1.5f;
  world::World ring(params);
  ring.add_consumer(collision.consumer());
  sim::ObserverSet at;
  at.add(WorldPos{k_cx, 0.0, k_cz}, 1.0f);
  ring.update(at, 0, true);

  physics::CharacterBody walker;
  physics::CharacterConfig config;
  config.step_hz = 240;
  REQUIRE(walker.create(physics, config, WorldPos{k_cx, k_room_floor + 0.02, k_cz}) ==
          physics::Status::Ok);
  for (u32 k = 0; k < 60; ++k)
    REQUIRE(walker.step(physics::CharacterInput{}) == physics::Status::Ok);
  Risen out;
  out.before = walker.feet();

  time.time_b = 1.0;
  time.blend = 1.0;  // the second field alone: the ground at 1 m
  collision.set_ground_time(time);
  collision.follow(walker);
  out.after = walker.feet();
  out.lifts = collision.stats().lifts;
  out.carries = collision.stats().carries;

  // **The column form** reads no height and no space: the heightfield's 1 m over the room, asked as
  // the walker's `collision_ground` asks it, with y = 0 for want of a height, which the space
  // spans.
  f32 y = -100.0f;
  REQUIRE(collision.ground_height(WorldPos{k_cx, 0.0, k_cz}, y));
  CHECK(y == 1.0f);
  // **The point form**: none in the room, the heightfield over its roof and beside its footprint.
  const f64 heights[2] = {k_room_floor, 0.0};
  for (const f64 h : heights) {
    y = -100.0f;
    CHECK(collision.ground_under(WorldPos{k_cx, h, k_cz}, y) == !declared);
    CHECK(y == (declared ? -100.0f : 1.0f));  // a refused question writes nothing
  }
  REQUIRE(collision.ground_under(WorldPos{k_cx, 2.5, k_cz}, y));
  CHECK(y == 1.0f);
  REQUIRE(collision.ground_under(WorldPos{k_cx + 6.0, k_room_floor, k_cz}, y));
  CHECK(y == 1.0f);
  return out;
}

}  // namespace

TEST_CASE(
    "scene_collision: no ground under a point in a declared space, and a walker there is not "
    "lifted") {
  // Not declared, the walker in the room is a walker under the collision ground, which `follow`
  // never leaves there: it is put on the surface, through the ceiling a room would have.
  const Risen bare = stand_under_rising_ground(false);
  MESSAGE("not declared: feet from " << bare.before.y << " to " << bare.after.y << ", "
                                     << bare.lifts << " lifts, " << bare.carries << " carries");
  CHECK(bare.before.y < k_room_floor + 0.1);
  CHECK(bare.lifts == 1u);
  CHECK(bare.after.y >= 1.0);
  // Declared, the ground overhead is not its ground: no lift, no carry, the feet to the bit.
  const Risen room = stand_under_rising_ground(true);
  MESSAGE("declared: feet from " << room.before.y << " to " << room.after.y << ", " << room.lifts
                                 << " lifts, " << room.carries << " carries");
  CHECK(room.before == bare.before);  // the space moved nothing before the ground did
  CHECK(room.lifts == 0u);
  CHECK(room.carries == 0u);
  CHECK(room.after == room.before);
}

// An open body kept to where its water can get to, on the CPU (roadmap W325;
// docs/subsystems/water.md, "Where its water can get to"): no device. Every point rule of the
// capability dry in a walled basin and as it was in a bay joined to the sea, the block's declared
// basins refused by the outlines' own sentence, the GPU's bytes answering what the mask answers in
// the instance's frame, and the constant set by a scene that holds a mask and by nothing else.
#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/gfx/open_reach.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/resolve_classes.h>
#include <domain/scene_gen/scene_gen.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/scene_pipeline_list.h>
#include <systems/renderer/water_open_reach.h>
#include <systems/water/query.h>
#include <systems/water/water.h>

#include <doctest/doctest.h>

#include <cmath>
#include <span>
#include <string>
#include <utility>

using namespace engine;
using namespace engine::renderer;

namespace {

// A plain 1 m over the level (0): the sea's ground west of x = -40, a basin 8 m deep at (20, 20)
// with upright walls, and, where asked, a channel 4 m wide and 2 m deep between them.
struct Coast {
  bool channel = false;
};
f64 coast_height(const void* context, i64 x_mm, i64 z_mm) noexcept {
  const Coast& coast = *static_cast<const Coast*>(context);
  if (x_mm < -40000) return -8.0;
  if (x_mm > 10000 && x_mm < 30000 && z_mm > 10000 && z_mm < 30000) return -8.0;
  if (coast.channel && x_mm < 11000 && z_mm > 18000 && z_mm < 22000) return -2.0;
  return 1.0;
}
scene_gen::Ground ground_of(const Coast& coast) {
  scene_gen::Ground g;
  g.surface_fn = &coast_height;
  g.context = &coast;
  return g;
}

scene::WaterBody sea_block() {
  scene::WaterBody b;
  b.name = "sea";
  b.level_m = 0.0;
  b.open = true;
  for (const Vec2 p : {Vec2{-60.0f, -20.0f}, Vec2{-44.0f, -20.0f}, Vec2{-44.0f, 20.0f},
                       Vec2{-60.0f, 20.0f}})
    b.shape.polygon.push_back(
        WorldPos{static_cast<f64>(p.x), 0.0, static_cast<f64>(p.y)});
  return b;
}

scene_gen::OpenReach reach_of(const Coast& coast) {
  scene_gen::OpenReach reach;
  REQUIRE(scene_gen::build_open_reach(sea_block(), ground_of(coast),
                                      scene_gen::open_reach_domain(64.0), {}, nullptr, reach));
  return reach;
}

water::Body sea(const Coast* reached) {
  water::Body body;
  std::string error;
  REQUIRE_MESSAGE(water::read_body(sea_block(), body, &error), error);
  CHECK(body.reach.empty());  // the holder's to fill
  if (reached != nullptr) body.reach = reach_of(*reached);
  return body;
}

u32 spec_value(const gfx::Specialization& spec, u32 id) {
  for (u32 i = 0; i < spec.count; ++i)
    if (spec.ids[i] == id) return spec.values[i];
  return ~0u;
}

}  // namespace

TEST_CASE("water: an inland basin under an open body's level is dry in every point rule") {
  const Coast coast;
  const scene_gen::Ground ground = ground_of(coast);
  const water::Body before = sea(nullptr);
  const water::Body after = sea(&coast);
  const std::span<const water::Body> was(&before, 1);
  const std::span<const water::Body> is(&after, 1);
  water::WaterQuery query;
  query.add_body(after, water::DepthMap{});
  query.prepare(&ground);
  // The basin's middle, a node from its wall, and hard against it.
  for (const Vec2 p : {Vec2{20.0f, 20.0f}, Vec2{29.0f, 12.0f}, Vec2{10.1f, 20.0f}}) {
    CAPTURE(p.x);
    const WorldPos at{static_cast<f64>(p.x), 0.0, static_cast<f64>(p.y)};
    CHECK(water::depth_at(was, ground, at) == 8.0f);  // the sea in a cellar
    CHECK(water::depth_at(is, ground, at) == 0.0f);
    CHECK(water::depth_over(was, ground, at, -7.5) == 7.5f);
    CHECK(water::depth_over(is, ground, at, -7.5) == 0.0f);
    water::WaterPoint point;
    query.sample(at, point);
    CHECK_FALSE(point.wet);
  }
  // The sea, inside its outline and past it.
  for (const f64 x : {-50.0, -41.0}) {
    CAPTURE(x);
    const WorldPos at{x, 0.0, 10.0};
    CHECK(water::depth_at(is, ground, at) == 8.0f);
    water::WaterPoint point;
    query.sample(at, point);
    CHECK(point.wet);
    CHECK(point.depth == 8.0f);
  }
}

TEST_CASE("water: a bay joined to the sea by a 4 m channel floods as it did") {
  const Coast coast{true};
  const scene_gen::Ground ground = ground_of(coast);
  const water::Body before = sea(nullptr);
  const water::Body after = sea(&coast);
  CHECK(after.reach.empty());
  u32 wet = 0;
  u32 differ = 0;
  for (f64 z = -60.0; z <= 60.0; z += 0.75)
    for (f64 x = -62.0; x <= 60.0; x += 0.75) {
      const WorldPos at{x, 0.0, z};
      const f32 a = water::depth_at(std::span<const water::Body>(&before, 1), ground, at);
      const f32 b = water::depth_at(std::span<const water::Body>(&after, 1), ground, at);
      wet += b > 0.0f ? 1u : 0u;
      differ += a == b ? 0u : 1u;
    }
  CHECK(differ == 0u);
  CHECK(wet > 1000u);
  CHECK(water::depth_at(std::span<const water::Body>(&after, 1), ground,
                        WorldPos{20.0, 0.0, 20.0}) == 8.0f);
}

TEST_CASE("water: a declared basin that is no polygon is refused by name") {
  scene::WaterBody block = sea_block();
  scene::WaterBasin good;
  for (const Vec2 p : {Vec2{12.0f, 12.0f}, Vec2{28.0f, 12.0f}, Vec2{20.0f, 28.0f}})
    good.outline.push_back(WorldPos{static_cast<f64>(p.x), 0.0, static_cast<f64>(p.y)});
  block.basins.push_back(good);
  water::Body body;
  std::string error;
  REQUIRE_MESSAGE(water::read_body(block, body, &error), error);
  scene::WaterBasin line = good;
  line.outline.resize(2);
  block.basins.push_back(line);
  CHECK_FALSE(water::read_body(block, body, &error));
  CHECK(error.find("basin 1") != std::string::npos);
}

// open_reach.slang's arithmetic, by its mirror in gfx/open_reach.h: f32, from the body's instance.
TEST_CASE("water: the mask's GPU bytes answer what the mask answers") {
  const Coast coast;
  const scene_gen::OpenReach reach = reach_of(coast);
  REQUIRE_FALSE(reach.empty());
  const WorldPos place{-52.0, 0.0, 0.25};  // the instance's
  gfx::OpenReachMask mask;
  mask.corner = Vec2{static_cast<f32>(static_cast<f64>(reach.corner_x_mm()) * 0.001 - place.x),
                     static_cast<f32>(static_cast<f64>(reach.corner_z_mm()) * 0.001 - place.z)};
  mask.inv_spacing = 1.0f;
  mask.blocks_x = reach.blocks_x();
  mask.blocks_z = reach.blocks_z();
  Vector<u8> bytes;
  gfx::open_reach_bytes(mask, reach.table(), reach.bits(), bytes);
  CHECK(u64{bytes.size()} == sizeof(gfx::OpenReachMask) + reach.bytes());
  u32 dry = 0;
  u32 differ = 0;
  // A quarter metre off the nodes and off the lines halfway between them, where f32 and whole
  // millimetres may round to different nodes; and well past the mask on every side.
  for (i32 z = -300; z <= 300; ++z)
    for (i32 x = -300; x <= 300; ++x)
      for (const f64 off : {-0.25, 0.25}) {
        const f64 wx = static_cast<f64>(x) + off;
        const f64 wz = static_cast<f64>(z) - off;
        const bool cpu = reach.dry(wx, wz);
        const bool gpu = gfx::open_reach_dry(
            bytes, Vec2{static_cast<f32>(wx - place.x), static_cast<f32>(wz - place.z)});
        dry += cpu ? 1u : 0u;
        differ += cpu == gpu ? 0u : 1u;
      }
  CHECK(differ == 0u);
  CHECK(dry == 2u * 21u * 21u);  // the basin's nodes and its rim, twice

  // The two words of the optics entry: an address in, and none in an entry as it is made.
  gfx::ResolveMaterial optics{};
  optics.metallic_roughness_texture = gfx::k_no_texture;
  optics.normal_texture = gfx::k_no_texture;
  CHECK_FALSE(gfx::holds_open_reach(optics));
  gfx::set_open_reach(optics, 0x0000000212345680ull);
  CHECK(gfx::holds_open_reach(optics));
  CHECK(optics.metallic_roughness_texture == 0x12345680u);
  CHECK(optics.normal_texture == 0x2u);
}

TEST_CASE("water: the reach's constant follows the scene's mask, and its switch is off") {
  CHECK_FALSE(scene_gen::open_reach_enabled());  // the default
  ScenePipelineFacts facts;
  facts.water = true;
  CHECK_FALSE(facts.open_reach);
  for (const bool shadows : {true, false}) {
    CAPTURE(shadows);
    facts.open_reach = false;
    const ResolvePipelineChoice off = resolve_pipeline_choice(facts, shadows, 0);
    CHECK(spec_value(off.specialization, gfx::k_spec_water_open_reach) == ~0u);
    // The switch turned after a load moves no pipeline: the scene holds what it was loaded with.
    REQUIRE(tunables::apply_overrides("water.open_reach=true"));
    const ResolvePipelineChoice late = resolve_pipeline_choice(facts, shadows, 0);
    REQUIRE(tunables::apply_overrides("water.open_reach=false"));
    CHECK(late.specialization.count == off.specialization.count);
    facts.open_reach = true;
    const ResolvePipelineChoice on = resolve_pipeline_choice(facts, shadows, 0);
    CHECK(spec_value(on.specialization, gfx::k_spec_water_open_reach) == 1u);
    CHECK(on.specialization.count == off.specialization.count + 1u);
    CHECK(std::string(on.module) == std::string(off.module));
  }
  // Without water no module declares it.
  ScenePipelineFacts dry;
  dry.open_reach = true;
  CHECK(spec_value(resolve_pipeline_choice(dry, true, 0).specialization,
                   gfx::k_spec_water_open_reach) == ~0u);
  for (u32 c = 0; c < gfx::k_resolve_classes; ++c) {
    CAPTURE(c);
    gfx::Specialization spec;
    water_open_reach_specialize_class(spec, false, c);
    CHECK(spec.count == 0u);
    water_open_reach_specialize_class(spec, true, c);
    CHECK(spec.count == ((gfx::k_resolve_class_water_mask & (1u << c)) != 0u ? 1u : 0u));
  }
}

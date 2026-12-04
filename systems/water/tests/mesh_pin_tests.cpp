// A pin of the meshes the rings' plan lays (roadmap W249; docs/subsystems/water_live.md, "Beside
// baked water"): W249 moved `build_mesh`'s loop for circles and stars into `plan_rings`, which the
// rim's reach without a mesh shares, and the meshes must be the bytes they were. Its own file and
// nothing but `read_body` and `build_mesh`, so it compiles against the module as it stood before.
#include <core/hash/hash.h>
#include <core/math/world.h>
#include <domain/scene_gen/scene_gen.h>
#include <systems/water/water.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <schemas/scene.h>
#include <string>
#include <vector>

using namespace engine;

namespace {

// The seven bodies' meshes hashed; taken on MSVC at 51cec2fdd, before the plan was shared.
constexpr u64 k_mesh_pin = 0x19d23854cee7235bull;

// outline_index_tests.cpp's ground: a plain at 0 with a bowl under the sea and one under the lake.
f64 bowl_depth(f64 x, f64 z, f64 cx, f64 cz, f64 radius, f64 depth) {
  const f64 r2 = ((x - cx) * (x - cx) + (z - cz) * (z - cz)) / (radius * radius);
  return r2 < 1.0 ? -depth * (1.0 - r2) : 0.0;
}

f64 bowls(const void*, i64 x_mm, i64 z_mm) noexcept {
  const f64 x = static_cast<f64>(x_mm) / 1000.0;
  const f64 z = static_cast<f64>(z_mm) / 1000.0;
  return std::min(bowl_depth(x, z, 170.0, 12.0, 70.0, 4.0),
                  bowl_depth(x, z, 16.0, -60.0, 18.0, 2.0));
}

// outline_index_tests.cpp's star-shaped outline: `n` points about (cx, cz).
scene::WaterBody jagged(const char* name, f64 level, bool open, f64 cx, f64 cz, f64 r, f64 a,
                        u32 n) {
  scene::WaterBody b;
  b.name = name;
  b.level_m = level;
  b.open = open;
  b.wind_m_s = 7.0f;
  b.wind_follow = false;
  for (u32 i = 0; i < n; ++i) {
    const f64 t = 6.283185307179586 * static_cast<f64>(i) / static_cast<f64>(n);
    const f64 radius = r + a * std::sin(7.0 * t) + 0.5 * a * std::sin(23.0 * t);
    b.shape.polygon.push_back(WorldPos{cx + radius * std::cos(t), 0.0, cz + radius * std::sin(t)});
  }
  return b;
}

}  // namespace
TEST_CASE("body mesh: the bodies the rim's reach meets mesh to the bytes they did") {
  // W249's plan (`plan_rings`) lays every circle's and star's mesh, the forest's sea's included: a
  // hash of the seven bodies' meshes, positions, UVs and indices, over the counted ground.
  scene_gen::Ground ground;
  ground.surface_fn = &bowls;
  std::vector<scene::WaterBody> blocks;
  blocks.push_back(jagged("sea", -1.0, true, 170.0, 12.0, 45.0, 3.0, 1500));
  blocks.push_back(jagged("lake", -0.5, false, 16.0, -60.0, 12.0, 1.5, 400));
  {
    scene::WaterBody b;
    b.name = "round";
    b.level_m = -0.5;
    b.wind_m_s = 7.0f;
    b.wind_follow = false;
    scene::WaterCircle c;
    c.center = WorldPos{16.0, 0.0, -60.0};
    c.radius_m = 15.5f;
    b.shape.circle = c;
    blocks.push_back(b);
  }
  {
    scene::WaterBody b;
    b.name = "tidal";
    b.level_m = -1.0;
    b.open = true;
    b.wind_m_s = 0.0f;
    b.tide_m = 0.8f;
    scene::WaterCircle c;
    c.center = WorldPos{170.0, 0.0, 12.0};
    c.radius_m = 55.0f;
    b.shape.circle = c;
    blocks.push_back(b);
  }
  {
    scene::WaterBody b;
    b.name = "wide";
    b.level_m = -1.0;
    b.open = true;
    b.wind_m_s = 7.0f;
    b.wind_follow = false;
    b.shape.polygon = {WorldPos{120.0, 0.0, -1800.0}, WorldPos{1020.0, 0.0, -1800.0},
                       WorldPos{1020.0, 0.0, 1800.0}, WorldPos{120.0, 0.0, 1800.0}};
    blocks.push_back(b);
  }
  {
    scene::WaterBody b = jagged("calm", -0.5, false, 16.0, -60.0, 12.0, 1.5, 400);
    b.wind_m_s = 0.0f;
    blocks.push_back(b);
  }
  {
    scene::WaterBody b;
    b.name = "c";
    b.level_m = -0.5;
    b.wind_m_s = 7.0f;
    b.wind_follow = false;
    b.shape.polygon = {WorldPos{6, 0, -70},  WorldPos{26, 0, -70}, WorldPos{26, 0, -66},
                       WorldPos{10, 0, -66}, WorldPos{10, 0, -54}, WorldPos{26, 0, -54},
                       WorldPos{26, 0, -50}, WorldPos{6, 0, -50}};
    blocks.push_back(b);
  }
  u64 h = hash_bytes("water.mesh.pin", 14);
  for (const scene::WaterBody& block : blocks) {
    water::Body body;
    std::string error;
    REQUIRE_MESSAGE(water::read_body(block, body, &error), error);
    water::Mesh mesh;
    REQUIRE_MESSAGE(water::build_mesh(body, ground, mesh, &error), error);
    h = hash_bytes(mesh.positions.data(), mesh.positions.size() * sizeof(Vec3), h);
    h = hash_bytes(mesh.normals.data(), mesh.normals.size() * sizeof(Vec3), h);
    h = hash_bytes(mesh.uvs.data(), mesh.uvs.size() * sizeof(Vec2), h);
    h = hash_bytes(mesh.indices.data(), mesh.indices.size() * sizeof(u32), h);
    MESSAGE(block.name << ": " << mesh.positions.size() << " vertices, " << mesh.indices.size()
                       << " indices");
  }
  MESSAGE("the seven meshes' hash " << h);
  CHECK(h == k_mesh_pin);
}

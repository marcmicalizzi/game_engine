// The puddles' shader (roadmap W409; shaders/standing_water.slang; docs/subsystems/terrain.md,
// "Standing water") against its double mirror (standing_water_reference.h) at places named by their
// frame: the depth, the film's weight, the surface laid by it, and the wetness it gives dry ground,
// whose film is that weight and no more. And the same module without the scene's constant, which
// reads nothing and gives back what it was handed, bit for bit.

#include "standing_water_reference.h"

#include <core/math/math.h>
#include <domain/gfx/commands.h>
#include <domain/gfx/device.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/resources.h>
#include <domain/gfx/visibility_resolve.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <shaders/standing_water_probe.spv.h>
#include <string>

using namespace engine;
namespace sr = engine::gfx::standing_water_reference;

namespace {
// Shallow water with an edge in every cell or two, so the film's ramp is crossed often.
i32 rippled(i64 gx, i64 gz) {
  return static_cast<i32>(((7 * gx + 5 * gz) % 61 + 61) % 61) - 20;
}
}  // namespace

TEST_CASE("gfx: a puddle's shader agrees with its double reference, and without the constant is the "
          "ground") {
  gfx::Device device;
  std::string error;
  if (!device.create(gfx::DeviceOptions{}, &error)) {
    MESSAGE("no device: " << error);
    return;
  }
  const auto module =
      gfx::create_shader_module(device, shaders::k_standing_water_probe_spirv,
                                shaders::k_standing_water_probe_spirv_size, &error);
  REQUIRE_MESSAGE(module.valid(), error);
  gfx::ComputePipeline stated, plain;
  gfx::Specialization spec;
  spec.set(gfx::k_spec_scene_standing_water, 1u);
  REQUIRE_MESSAGE(gfx::create_compute_pipeline(device, module, "puddle_probe_main", {}, 32, spec,
                                               stated, &error),
                  error);
  REQUIRE_MESSAGE(gfx::create_compute_pipeline(device, module, "puddle_probe_main", {}, 32, plain,
                                               &error),
                  error);
  sr::Level level;
  level.tile_x0 = -2;
  level.tile_z0 = -1;
  level.tiles_x = 3;
  level.tiles_z = 2;
  level.spacing_mm = 100;
  level.cells = 32;
  level.gap = 4;
  level.units = &rippled;
  const Vector<u32> map = sr::build(level);
  struct Point {
    i32 cell[3];
    f32 roughness;
    f32 local[3];
    f32 metallic;
    f32 normal[4];
    f32 specular[4];
  };
  static_assert(sizeof(Point) == 64);
  Vector<Point> points;
  for (i64 z = -3400; z < 3500; z += 173)
    for (i64 x = -6700; x < 3500; x += 97) {
      Point p{};
      p.cell[0] = x < 0 ? -1 : 0;
      p.cell[2] = z < 0 ? -1 : 0;
      p.local[0] = static_cast<f32>(static_cast<f64>(x < 0 ? x + 64000 : x) / 1000.0);
      p.local[2] = static_cast<f32>(static_cast<f64>(z < 0 ? z + 64000 : z) / 1000.0);
      p.roughness = 0.9f;
      p.metallic = 0.5f;
      p.normal[0] = 0.48f;
      p.normal[1] = 0.8f;
      p.normal[2] = 0.36f;
      p.specular[0] = 0.02f;
      p.specular[3] = 0.1f;
      points.push_back(p);
    }
  const u32 count = points.size();
  const auto storage = gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress;
  gfx::BufferResource water, record, input, output;
  REQUIRE(gfx::create_buffer(device, u64{map.size()} * 4, storage, true, water, &error));
  std::memcpy(water.mapped, map.data(), u64{map.size()} * 4);
  gfx::TerrainRecord rec;
  rec.standing_water = water.address;
  REQUIRE(gfx::create_buffer(device, sizeof(rec), storage, true, record, &error));
  std::memcpy(record.mapped, &rec, sizeof(rec));
  REQUIRE(gfx::create_buffer(device, u64{count} * sizeof(Point), storage, true, input, &error));
  std::memcpy(input.mapped, points.data(), u64{count} * sizeof(Point));
  REQUIRE(gfx::create_buffer(device, u64{count} * 4 * sizeof(Vec4), storage, true, output, &error));
  struct Params {
    u64 output;
    u64 record;
    u64 points;
    u32 count;
    u32 pad;
  };
  const Params params{output.address, record.address, input.address, count, 0};
  const auto run = [&](const gfx::ComputePipeline& pipeline) {
    std::memset(output.mapped, 0xFF, u64{count} * 4 * sizeof(Vec4));
    REQUIRE_MESSAGE(gfx::submit_immediate(
                        device,
                        [&](gfx::CommandList cb) {
                          cb.bind_pipeline(gfx::BindPoint::Compute, pipeline.pipeline);
                          cb.push_constants(pipeline.layout, gfx::ShaderStage::Compute, 0,
                                            sizeof(params), &params);
                          cb.dispatch((count + 63) / 64, 1, 1);
                        },
                        &error),
                    error);
  };
  const auto* got = static_cast<const Vec4*>(output.mapped);

  run(stated);
  f64 worst_depth = 0.0, worst_cover = 0.0, worst_normal = 0.0, worst_material = 0.0;
  f64 worst_film = 0.0;
  u32 whole = 0, part = 0, dry = 0, filmed = 0;
  for (u32 i = 0; i < count; ++i) {
    const Point& p = points[i];
    // The place the floats name, metres turned to millimetres as the reference reads them.
    const f64 x_mm = static_cast<f64>(p.cell[0]) * 64000.0 + static_cast<f64>(p.local[0]) * 1000.0;
    const f64 z_mm = static_cast<f64>(p.cell[2]) * 64000.0 + static_cast<f64>(p.local[2]) * 1000.0;
    f64 depth = 0.0;
    const bool has = sr::depth(level, x_mm, z_mm, depth);
    const f64 cover = has ? sr::cover(depth) : 0.0;
    ++(cover >= 1.0 ? whole : (cover > 0.0 ? part : dry));
    const Vec4 pool = got[4 * i], laid = got[4 * i + 1], specular = got[4 * i + 2];
    // Dry ground's film is the cover at every depth, a thin film no whole one; and none where the
    // switch for every film is off.
    const Vec4 wetted = got[4 * i + 3];
    worst_film = std::max(worst_film, std::abs(static_cast<f64>(wetted.y) - cover));
    worst_film = std::max(worst_film, std::abs(static_cast<f64>(wetted.z) - cover));
    filmed += wetted.w == -1.0f ? 0u : 1u;
    worst_depth = std::max(worst_depth,
                           std::abs(static_cast<f64>(pool.y) - (has ? std::max(depth, 0.0) : 0.0)));
    worst_cover = std::max(worst_cover, std::abs(static_cast<f64>(pool.x) - cover));
    const f64 normal[3] = {static_cast<f64>(p.normal[0]), static_cast<f64>(p.normal[1]),
                           static_cast<f64>(p.normal[2])};
    const f64 declared[4] = {static_cast<f64>(p.specular[0]), static_cast<f64>(p.specular[1]),
                             static_cast<f64>(p.specular[2]), static_cast<f64>(p.specular[3])};
    const sr::Laid want = sr::lay(normal, static_cast<f64>(p.roughness),
                                  static_cast<f64>(p.metallic), declared, cover);
    const f64 n[3] = {static_cast<f64>(laid.x), static_cast<f64>(laid.y), static_cast<f64>(laid.z)};
    for (u32 k = 0; k < 3; ++k)
      worst_normal = std::max(worst_normal, std::abs(n[k] - want.normal[k]));
    const f64 s[4] = {static_cast<f64>(specular.x), static_cast<f64>(specular.y),
                      static_cast<f64>(specular.z), static_cast<f64>(specular.w)};
    for (u32 k = 0; k < 4; ++k)
      worst_material = std::max(worst_material, std::abs(s[k] - want.specular[k]));
    worst_material =
        std::max(worst_material, std::abs(static_cast<f64>(laid.w) - want.roughness));
    worst_material = std::max(worst_material, std::abs(static_cast<f64>(pool.w) - want.metallic));
  }
  MESSAGE("puddles, GPU against double: " << whole << " whole, " << part << " at an edge, " << dry
                                          << " dry; depth " << worst_depth << " m, cover "
                                          << worst_cover << ", normal " << worst_normal
                                          << ", material " << worst_material << ", film "
                                          << worst_film);
  CHECK(whole > 500u);
  CHECK(part > 100u);
  CHECK(dry > 1000u);
  // A frame's place is a float of metres in a 64 m cell, 4e-6 m wide: over a 100 mm cell whose
  // points differ by at most 6 mm that is 2.4e-7 m of depth, and 1.3e-4 of the film's weight.
  CHECK(worst_depth < 2e-6);
  CHECK(worst_cover < 1e-3);
  CHECK(worst_normal < 1e-3);
  CHECK(worst_material < 1e-3);
  CHECK(worst_film < 1e-3);
  CHECK(filmed == 0u);

  // Turned red by one line: `if (!k_scene_standing_water) return pool;` in `standing_water_at`.
  run(plain);
  u32 changed = 0;
  for (u32 i = 0; i < count; ++i) {
    const Point& p = points[i];
    const Vec4 pool = got[4 * i], laid = got[4 * i + 1], specular = got[4 * i + 2];
    const Vec4 wetted = got[4 * i + 3];
    const bool same = pool.x == 0.0f && pool.y == 0.0f && pool.z == 0.0f && pool.w == p.metallic &&
                      wetted.x == 0.0f && wetted.y == 0.0f && wetted.z == 0.0f &&
                      wetted.w == -1.0f &&
                      laid.x == p.normal[0] && laid.y == p.normal[1] && laid.z == p.normal[2] &&
                      laid.w == p.roughness && specular.x == p.specular[0] &&
                      specular.y == p.specular[1] && specular.z == p.specular[2] &&
                      specular.w == p.specular[3];
    changed += same ? 0u : 1u;
  }
  CHECK(changed == 0u);
  for (auto* b : {&water, &record, &input, &output})
    gfx::destroy_buffer(device, *b);
  gfx::destroy_compute_pipeline(device, stated);
  gfx::destroy_compute_pipeline(device, plain);
  gfx::destroy_shader_module(device, module);
  device.destroy();
}

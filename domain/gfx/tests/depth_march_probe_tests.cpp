// The depth march on a card is its mirror's (roadmap R462; docs/subsystems/water.md, "Reflections
// without rays"): shaders/depth_march.slang through a compute probe over made-up frames, each ray
// held to depth_march.h's answer for it. Any device with a compute queue; no ray query, no scene.
#include "depth_march_picture.h"
#include "raster_path.h"

#include <core/math/math.h>
#include <domain/gfx/commands.h>
#include <domain/gfx/depth_march.h>
#include <domain/gfx/device.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/resources.h>

#include <doctest/doctest.h>

#include <cmath>
#include <cstring>
#include <shaders/depth_march_probe.spv.h>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::gfx::test_march;

TEST_CASE("gfx: the depth march on a card is its mirror's") {
  gfx::Device device;
  if (!gfx_test::open_device(device)) return;  // the device a forced test profile names, or a skip
  std::string error;
  constexpr f32 water_y = -2.0f;
  constexpr f32 reach = 4000.0f;
  constexpr f32 thickness = 0.1f;
  // A wall behind, a bar and a post in front of it, and a low bank to the right.
  const Picture picture = draw_picture({{40.0f, -30.0f, 8.0f, -2.0f, 10.0f, 10u},
                                        {5.0f, -30.0f, 30.0f, -0.15f, -0.05f, 11u},
                                        {25.0f, -4.0f, -3.5f, -2.0f, 6.0f, 12u},
                                        {60.0f, 8.0f, 60.0f, -2.0f, 1.0f, 13u}},
                                       water_y, 0.15f);
  std::vector<u64> words(picture.depth.size());
  for (usize i = 0; i < words.size(); ++i) {
    u32 bits = 0;
    std::memcpy(&bits, &picture.depth[i], sizeof(bits));
    // The id half holds a number the march must not read as depth.
    words[i] = (u64{bits} << 32u) | (bits != 0u ? 0xffffff00u + (static_cast<u32>(i) & 0xffu) : 0u);
  }
  constexpr u32 across = 24;
  constexpr u32 along = 32;
  constexpr u32 count = across * along;
  std::vector<Vec4> rays;
  for (u32 j = 0; j < along; ++j) {
    for (u32 i = 0; i < across; ++i) {
      const f32 away = 4.0f * std::pow(1.09f, static_cast<f32>(j));
      const f32 x = (static_cast<f32>(i) / static_cast<f32>(across - 1u) - 0.5f) * away;
      const Vec3 direction = mirrored(x, water_y, away);
      rays.push_back(Vec4{x, water_y, -away, reach});
      rays.push_back(Vec4{direction.x, direction.y, direction.z, thickness});
    }
  }
  struct ProbeParams {
    Mat4 view_proj;
    u64 visibility = 0;
    u64 rays = 0;
    u64 out = 0;
    u32 width = 0;
    u32 height = 0;
    u32 count = 0;
    u32 steps = 0;
  };
  static_assert(sizeof(ProbeParams) == 104);
  constexpr gfx::BufferUsage usage =
      gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress;
  gfx::BufferResource b_words, b_rays, b_out;
  REQUIRE_MESSAGE(
      gfx::create_buffer(device, words.size() * sizeof(u64), usage, true, b_words, &error), error);
  REQUIRE_MESSAGE(
      gfx::create_buffer(device, rays.size() * sizeof(Vec4), usage, true, b_rays, &error), error);
  REQUIRE_MESSAGE(
      gfx::create_buffer(device, rays.size() * sizeof(Vec4), usage, true, b_out, &error), error);
  std::memcpy(b_words.mapped, words.data(), words.size() * sizeof(u64));
  std::memcpy(b_rays.mapped, rays.data(), rays.size() * sizeof(Vec4));
  gfx::ShaderModuleHandle module =
      gfx::create_shader_module(device, shaders::k_depth_march_probe_spirv,
                                shaders::k_depth_march_probe_spirv_size, &error);
  REQUIRE_MESSAGE(module.valid(), error);
  gfx::ComputePipeline pipeline;
  REQUIRE_MESSAGE(gfx::create_compute_pipeline(device, module, "depth_march_probe_main", {},
                                               sizeof(ProbeParams), pipeline, &error),
                  error);
  for (const u32 steps : {0u, 8u, 32u, 128u}) {
    CAPTURE(steps);
    ProbeParams params;
    params.view_proj = picture.view.view_proj;
    params.visibility = b_words.address;
    params.rays = b_rays.address;
    params.out = b_out.address;
    params.width = picture.view.width;
    params.height = picture.view.height;
    params.count = count;
    params.steps = steps;
    REQUIRE_MESSAGE(gfx::submit_immediate(
                        device,
                        [&](gfx::CommandList cb) {
                          cb.bind_pipeline(gfx::BindPoint::Compute, pipeline.pipeline);
                          cb.push_constants(pipeline.layout, gfx::ShaderStage::Compute, 0,
                                            sizeof(params), &params);
                          cb.dispatch((count + 63u) / 64u, 1, 1);
                        },
                        &error),
                    error);
    // Float against float by the same steps, but a driver may fuse a product with a sum: a sample
    // on a pixel's edge or a crossing on a halving's middle may fall to the other side, which moves
    // an answer by a pixel's walk, or a belief next to nothing to nothing. More than that is a
    // fault, and so is any of it at more than one ray in a hundred.
    const auto* results = static_cast<const Vec4*>(b_out.mapped);
    const auto depth_at = [&](u32 x, u32 y) { return picture.at(x, y); };
    u32 met = 0, apart = 0;
    for (u32 i = 0; i < count; ++i) {
      const Vec4 from = rays[2 * i];
      const Vec4 to = rays[2 * i + 1];
      gfx::DepthMarchHit hit;
      const bool here =
          gfx::depth_march(picture.view, Vec3{from.x, from.y, from.z}, Vec3{to.x, to.y, to.z},
                           from.w, steps, to.w, depth_at, hit);
      met += here ? 1u : 0u;
      const Vec4 a = results[2 * i];
      const Vec4 b = results[2 * i + 1];
      const bool there = a.x != 0.0f;
      const bool same = here == there && a.y == static_cast<f32>(hit.x) &&
                        a.z == static_cast<f32>(hit.y) &&
                        std::fabs(a.w - hit.t) <= 1e-3f * hit.t + 1e-4f &&
                        std::fabs(b.x - hit.walk_m) <= 0.02f * hit.walk_m + 1e-3f &&
                        std::fabs(b.z - hit.belief) <= 0.02f;
      if (!same) ++apart;
    }
    MESSAGE(steps << " steps: " << met << " of " << count << " rays met something, " << apart
                  << " answered otherwise on the card");
    CHECK(apart <= count / 100u);
    CHECK((steps == 0u ? met == 0u : met > count / 8u));
  }
  gfx::destroy_compute_pipeline(device, pipeline);
  gfx::destroy_shader_module(device, module);
  gfx::destroy_buffer(device, b_words);
  gfx::destroy_buffer(device, b_rays);
  gfx::destroy_buffer(device, b_out);
  device.destroy();
}

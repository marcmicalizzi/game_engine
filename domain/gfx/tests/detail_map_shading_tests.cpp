// detail_map.slang on the device against its mirror in double (detail_map_reference.h, R468): the
// filter's own case (terrain_material_tests.cpp, "gfx: normal filtering agrees with the double
// reference") extended to a second set over the first.
#include "detail_map_reference.h"

#include <core/math/math.h>
#include <domain/gfx/backend/vulkan/vulkan.h>
#include <domain/gfx/commands.h>
#include <domain/gfx/device.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/resources.h>

#include <doctest/doctest.h>

#include <cmath>
#include <shaders/detail_map_probe.spv.h>
#include <string>
#include <vector>

using namespace engine;

TEST_CASE("gfx: a detail map's fade and its lost slope agree with the double reference") {
  gfx::Device device;
  std::string error;
  if (!device.create(gfx::DeviceOptions{}, &error)) {
    MESSAGE("no device: " << error);
    return;
  }
  const auto module = gfx::create_shader_module(device, shaders::k_detail_map_probe_spirv,
                                                shaders::k_detail_map_probe_spirv_size, &error);
  REQUIRE_MESSAGE(module.valid(), error);
  gfx::ComputePipeline pipeline;
  REQUIRE_MESSAGE(
      gfx::create_compute_pipeline(device, module, "detail_main", {}, 16, pipeline, &error), error);
  constexpr u32 k_count = 512;
  gfx::BufferResource output;
  REQUIRE_MESSAGE(
      gfx::create_buffer(device, 2 * k_count * sizeof(Vec4),
                         gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress, true,
                         output, &error),
      error);
  struct Params {
    u64 output;
    u32 count;
    u32 pad;
  };
  const Params params{output.address, k_count, 0};
  REQUIRE_MESSAGE(gfx::submit_immediate(
                      device,
                      [&](gfx::CommandList cb) {
                        cb.bind_pipeline(gfx::BindPoint::Compute, pipeline.pipeline);
                        cb.push_constants(pipeline.layout, gfx::ShaderStage::Compute, 0,
                                          sizeof(params), &params);
                        cb.dispatch(k_count / 64u, 1, 1);
                      },
                      &error),
                  error);
  // The grid is detail_map_probe.slang's, written twice.
  const std::vector<double> means = {0.5,    0.375,  0.25,   0.125,  0.0625, 0.0625, 0.0625,
                                     0.0625, 0.0625, 0.0625, 0.0625, 0.0625, 0.0625};
  const auto* values = static_cast<const Vec4*>(output.mapped);
  double worst = 0;
  const auto near_to = [&](f32 card, double expected) {
    const double off = std::abs(static_cast<double>(card) - expected);
    worst = off > worst ? off : worst;
    CHECK(off < 1e-5);
  };
  u32 whole = 0;
  u32 gone = 0;
  for (u32 i = 0; i < k_count; ++i) {
    CAPTURE(i);
    const double footprint = static_cast<double>(1u + i / 64u) / 256.0;
    const double f = detail_ref::share(footprint, 1.0 / 128.0, 1.0 / 32.0);
    const double read = detail_ref::level_square(means, detail_ref::level(footprint, 256.0));
    const detail_ref::Slope s =
        detail_ref::slope(0.25 + static_cast<double>(i % 8u) / 16.0,
                          0.25 + static_cast<double>((i / 8u) % 8u) / 16.0,
                          0.5 * static_cast<double>(1u + i % 3u));
    const detail_ref::Laid laid = detail_ref::lay(f, s, means[0], read);
    const double factor = 1.0 + f * 0.5 * 0.25;
    near_to(values[2 * i].x, f);
    near_to(values[2 * i].y, laid.lost);
    near_to(values[2 * i].z, detail_ref::roughness(0.25, factor, laid.lost));
    near_to(values[2 * i].w, 0.25 * factor);
    near_to(values[2 * i + 1].x, laid.drawn.x);
    near_to(values[2 * i + 1].y, laid.drawn.y);
    // Two channels' factors multiplied: the second's map is black, so its factor is 1.
    near_to(values[2 * i + 1].z, 1.0 + f * 0.5 * 0.5);
    near_to(values[2 * i + 1].w, read);
    whole += f == 1.0 ? 1u : 0u;
    gone += f == 0.0 ? 1u : 0u;
  }
  MESSAGE("a detail map against its double: at most " << worst << " apart");
  // Both ends of the fade are in the grid, and the ramp between them.
  CHECK(whole == 128u);
  CHECK(gone == 64u);
  gfx::destroy_buffer(device, output);
  gfx::destroy_compute_pipeline(device, pipeline);
  gfx::destroy_shader_module(device, module);
  device.destroy();
}

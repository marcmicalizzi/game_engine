// Snow on things (roadmap W410; docs/subsystems/renderer.md, "Snow on things"): the shader's own
// arithmetic against snow_cover_reference.h in double, 1,920 m up and a hundred thousand kilometres
// out, where a rule that formed a world height would be metres wrong.
#include "snow_cover_reference.h"

#include <core/containers/vector.h>
#include <core/math/math.h>
#include <domain/gfx/commands.h>
#include <domain/gfx/device.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/resources.h>

#include <doctest/doctest.h>

#include <cmath>
#include <cstring>
#include <shaders/snow_cover_probe.spv.h>
#include <string>

using namespace engine;
namespace ref = snow_ref;

// Turns red with `line_cell` left out of `snow_rule`, with the hold left out of `snow_weight`, or
// with either side's blend changed alone.
TEST_CASE("gfx: the shader's snow is the reference's (W410)") {
  gfx::Device device;
  std::string error;
  if (!device.create(gfx::DeviceOptions{}, &error)) {
    MESSAGE("no device: " << error);
    return;
  }
  const auto module = gfx::create_shader_module(device, shaders::k_snow_cover_probe_spirv,
                                                shaders::k_snow_cover_probe_spirv_size, &error);
  REQUIRE_MESSAGE(module.valid(), error);
  struct Params {
    u64 output;
    u64 input;
    u32 count;
    u32 pad;
  };
  gfx::ComputePipeline pipeline;
  REQUIRE_MESSAGE(gfx::create_compute_pipeline(device, module, "probe_main", {}, sizeof(Params),
                                               pipeline, &error),
                  error);
  struct Probe {
    f32 normal_height[4];
    f32 weight[4];
  };
  constexpr u32 k_count = 1024;
  constexpr gfx::BufferUsage k_usage =
      gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress;
  gfx::BufferResource input;
  gfx::BufferResource output;
  REQUIRE_MESSAGE(
      gfx::create_buffer(device, k_count * sizeof(Probe), k_usage, true, input, &error), error);
  REQUIRE_MESSAGE(
      gfx::create_buffer(device, u64{3} * k_count * sizeof(Vec4), k_usage, true, output, &error),
      error);
  Vector<Probe> probes;
  for (u32 i = 0; i < k_count; ++i) {
    // Every 0.7 degree of pitch by every 45 of azimuth, 2 to 23 m into the snowline's cell.
    const ref::Vec n = ref::tilted(0.7 * static_cast<double>(i / 8), 45.0 * (i % 8));
    Probe p;
    p.normal_height[0] = static_cast<f32>(n.x);
    p.normal_height[1] = static_cast<f32>(n.y);
    p.normal_height[2] = static_cast<f32>(n.z);
    p.normal_height[3] = 2.0f + static_cast<f32>(i % 43) * 0.5f;
    p.weight[0] = static_cast<f32>(i % 65) / 64.0f;
    p.weight[1] = static_cast<f32>(i % 9) / 8.0f;
    p.weight[2] = static_cast<f32>(i % 4) * 0.25f;
    p.weight[3] = 1.0f + static_cast<f32>(i % 3) * 0.5f;
    probes.push_back(p);
  }
  std::memcpy(input.mapped, probes.data(), k_count * sizeof(Probe));
  const Params params{output.address, input.address, k_count, 0};
  REQUIRE_MESSAGE(gfx::submit_immediate(
                      device,
                      [&](gfx::CommandList cb) {
                        cb.bind_pipeline(gfx::BindPoint::Compute, pipeline.pipeline);
                        cb.push_constants(pipeline.layout, gfx::ShaderStage::Compute, 0,
                                          sizeof(params), &params);
                        cb.dispatch(k_count / 64, 1, 1);
                      },
                      &error),
                  error);
  ref::Rule rule;
  rule.snowline = 12.5;
  rule.blend = 8.0;
  rule.aspect = 6.0;
  const ref::Surface under{{0.30, 0.22, 0.12}, 0.25};
  const auto* values = static_cast<const Vec4*>(output.mapped);
  u32 partial = 0;
  // Single precision over tangents to 1.6 (a step's inner slope is 1.5 over 0.32) and heights to a
  // hundred metres (7.6e-6 a unit, 1.5 over 8 m): under 2e-5; the bound leaves a device's division
  // and root, a few units in the last place each, a factor of ten.
  constexpr double k_bound = 2e-4;
  for (u32 i = 0; i < k_count; ++i) {
    const Probe& p = probes[i];
    const ref::Vec n{static_cast<double>(p.normal_height[0]),
                     static_cast<double>(p.normal_height[1]),
                     static_cast<double>(p.normal_height[2])};
    const double height = static_cast<double>(p.normal_height[3]);
    const double w = ref::rule(rule, height, n);
    partial += w > 0.0 && w < 1.0 ? 1u : 0u;
    CHECK(std::abs(static_cast<double>(values[3 * i].x) - w) < k_bound);
    CHECK(std::abs(static_cast<double>(values[3 * i].y) - 0.5 * ref::rule(rule, height, n, 30.0)) <
          k_bound);
    const double s = static_cast<double>(p.weight[0]);
    const double layer = static_cast<double>(p.weight[1]);
    const double blend = static_cast<double>(p.weight[2]);
    CHECK(std::abs(static_cast<double>(values[3 * i].z) - ref::share(s, layer, blend, true)) <
          2e-6);
    CHECK(values[3 * i].w == p.weight[0]);
    const ref::Surface laid =
        ref::lay(under, s, ref::Vec{0.93, 0.95, 0.97}, static_cast<double>(p.weight[3]));
    CHECK(std::abs(static_cast<double>(values[3 * i + 1].x) - laid.albedo.x) < 5e-6);
    CHECK(std::abs(static_cast<double>(values[3 * i + 1].z) - laid.albedo.z) < 5e-6);
    CHECK(std::abs(static_cast<double>(values[3 * i + 1].w) - laid.metallic) < 5e-6);
    CHECK(std::abs(static_cast<double>(values[3 * i + 2].x) - 4.0 * (1.0 - s)) < 2e-6);
  }
  CHECK(partial > 100);  // the edges are asked, not only the ends
  gfx::destroy_buffer(device, input);
  gfx::destroy_buffer(device, output);
  gfx::destroy_compute_pipeline(device, pipeline);
  gfx::destroy_shader_module(device, module);
  device.destroy();
}

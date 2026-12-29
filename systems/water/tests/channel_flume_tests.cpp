// A baked stream's stationary wave held to a flume's table (roadmap W387;
// docs/experiments/stream-stationary-wave.md; docs/subsystems/water.md, "The surface over the
// clasts"), behind `renderer.water.channel_flume`, off: the wave's length run by run against the
// thirteen flows of the table; the height's floor and the lobe's share, which are one variance;
// both continuous in the speed and the depth; the switch's word on the pipelines, absent while it
// is off; and on a GPU, water.slang's four functions against their double mirror, the relief and
// the whole surface with the constant unset, set to 0 and set to 1.
#include <core/base/types.h>
#include <core/math/math.h>
#include <domain/gfx/device.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/resolve_classes.h>
#include <domain/gfx/resources.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/scene_pipeline_list.h>
#include <systems/renderer/water_channel_flume.h>
#include <systems/water/channel.h>

#include <doctest/doctest.h>
#include <test_device.h>
#if __has_include(<shaders/clast_probe.spv.h>)
#include <shaders/clast_probe.spv.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::renderer;

namespace {

// **The flume's thirteen flows** (Dolcetti, Horoshenkov, Krynkin and Tait 2016, their table of
// conditions, CC BY 4.0; the page has how it was read): the depth, the surface's mean speed, the
// surface's rms height and the wavenumber of the wave that stands, 0 in the run where none did.
struct FlumeRun {
  f64 depth_m;
  f64 surface_mps;
  f64 sigma_m;
  f64 wavenumber;
};
constexpr FlumeRun k_runs[] = {
    {0.0422, 0.19, 0.00005, 0.0},   {0.0729, 0.35, 0.00040, 89.7}, {0.1010, 0.41, 0.00050, 63.6},
    {0.0422, 0.30, 0.00025, 131.5}, {0.1013, 0.49, 0.00179, 45.1}, {0.0430, 0.34, 0.00049, 99.7},
    {0.0731, 0.46, 0.00121, 52.4},  {0.0405, 0.36, 0.00034, 89.5}, {0.0434, 0.40, 0.00046, 72.6},
    {0.0990, 0.60, 0.00203, 31.4},  {0.0724, 0.54, 0.00117, 39.4}, {0.0431, 0.43, 0.00057, 63.8},
    {0.0732, 0.58, 0.00110, 34.8}};

// `got` within `rel` of `want` and `abs` beside it. Not doctest's Approx, whose tolerance has a
// floor of its epsilon times one, wider than every slope here.
bool within(f64 got, f64 want, f64 rel, f64 abs) {
  return std::fabs(got - want) <= rel * std::fabs(want) + abs;
}

// The vertical's mean the engine draws a surface speed from: 6/7 of it.
f64 mean_of(const FlumeRun& run) { return run.surface_mps / water::k_channel_surface_factor; }

// What the switch draws at a vertical: the wavenumber, the peak slope k a, and the slope variance
// of the wave and the lobe together.
struct Drawn {
  f64 k = 0.0;
  f64 peak = 0.0;
  f64 lobe = 0.0;
  f64 variance = 0.0;
};
Drawn drawn(f64 mean, f64 depth_m, f64 sigma_m, f64 grain_m) {
  Drawn d;
  d.k = water::channel_stationary_k(water::channel_wave_speed(mean, depth_m), depth_m);
  if (!(d.k > 0.0)) return d;
  const f64 height = water::channel_flume_height_m(d.k, sigma_m, grain_m, depth_m, mean);
  d.peak = d.k * height;
  d.lobe = water::channel_flume_lobe(d.k, height, depth_m, mean);
  d.variance = 0.5 * d.peak * d.peak + d.lobe;
  return d;
}

// A bed whose own wave is nothing beside the floor, so that the floor is what is read.
constexpr f64 k_flat_sigma = 1e-6;
constexpr f64 k_flat_grain = 0.1;

// `renderer.water.channel_flume` held at a value while this lives, and put back after.
struct FlumeHeld {
  tunables::Tunable* tunable = tunables::find("renderer.water.channel_flume");
  std::string previous;
  explicit FlumeHeld(const char* value) {
    REQUIRE(tunable != nullptr);
    tunable->append_value(previous);
    REQUIRE(tunable->set_from_text(value));
  }
  ~FlumeHeld() {
    if (tunable != nullptr) (void)tunable->set_from_text(previous);
  }
  FlumeHeld(const FlumeHeld&) = delete;
  FlumeHeld& operator=(const FlumeHeld&) = delete;
};

// The value `gfx::k_spec_water_channel_flume` has in `spec`, or ~0 where it is not set.
u32 flume_in(const gfx::Specialization& spec) {
  for (u32 i = 0; i < spec.count; ++i)
    if (spec.ids[i] == gfx::k_spec_water_channel_flume) return spec.values[i];
  return ~0u;
}

}  // namespace

TEST_CASE("water channel flume: the wave's length is the table's, run by run") {
  // From the surface's speed as the engine has it (7/6 of the mean it draws from), each run's
  // wavenumber within 9 % and their mean within 2 %: by the page's arithmetic the ratios run from
  // 0.922 at the fastest to 1.055 at the slowest and average 0.992. The mean's own wave, which is
  // what the switch's off side draws, is more than a tenth too short in every run.
  f64 sum = 0.0;
  u32 standing = 0;
  for (const FlumeRun& run : k_runs) {
    CAPTURE(run.surface_mps);
    CAPTURE(run.depth_m);
    const f64 mean = mean_of(run);
    const f64 k = water::channel_stationary_k(water::channel_wave_speed(mean, run.depth_m),
                                              run.depth_m);
    if (!(run.wavenumber > 0.0)) {
      CHECK(k == 0.0);  // the flow under the waves' least speed stands none, there and here
      continue;
    }
    ++standing;
    const f64 ratio = k / run.wavenumber;
    CHECK(std::fabs(ratio - 1.0) < 0.09);
    sum += ratio;
    CHECK(water::channel_stationary_k(mean, run.depth_m) > 1.1 * run.wavenumber);
  }
  REQUIRE(standing == 12u);
  CHECK(std::fabs(sum / standing - 1.0) < 0.02);
}

TEST_CASE("water channel flume: the wave and the lobe carry the flume's slope between them") {
  // The floor alone: the standing part 0.47 of the variance, the rest in the lobe, their sum the
  // square of 0.048 at every flow that stands a wave (within 4 %: the fade over the cut keeps
  // 0.984 of the slope at the slowest), inside the band the table's own k sigma spans.
  f64 table_sum = 0.0, table_lo = 1.0, table_hi = 0.0;
  for (const FlumeRun& run : k_runs) {
    CAPTURE(run.surface_mps);
    CAPTURE(run.depth_m);
    const Drawn d = drawn(mean_of(run), run.depth_m, k_flat_sigma, k_flat_grain);
    if (!(run.wavenumber > 0.0)) {
      CHECK(d.variance == 0.0);
      continue;
    }
    const f64 table = run.wavenumber * run.sigma_m;
    table_sum += table;
    table_lo = std::min(table_lo, table);
    table_hi = std::max(table_hi, table);
    const f64 whole = water::k_channel_flume_slope * water::k_channel_flume_slope;
    CHECK(within(d.variance, whole, 0.04, 0.0));
    CHECK(within(0.5 * d.peak * d.peak, water::k_channel_flume_standing * d.variance, 1e-6, 0.0));
    CHECK(std::sqrt(d.variance) > table_lo);
    // The flume's own spheres, 25.4 mm across, taken as 6 mm of relief (an assumption, the
    // page's): the sum never falls under the flume's where the bed's wave rises over the floor.
    const Drawn bed = drawn(mean_of(run), run.depth_m, 0.006, 0.0254);
    CHECK(bed.variance >= d.variance * (1.0 - 1e-9));
    CHECK(bed.peak >= d.peak * (1.0 - 1e-9));
  }
  // The slope pinned is the table's: k sigma averages 0.045, and the page's factor from the wave
  // that stands to the whole surface is 1.03 to 1.09.
  CHECK(within(table_sum / 12.0, 0.045, 0.02, 0.0));
  CHECK(water::k_channel_flume_slope > 1.03 * table_sum / 12.0);
  CHECK(water::k_channel_flume_slope < 1.09 * table_sum / 12.0);
  CHECK(water::k_channel_flume_slope < table_hi);
}

TEST_CASE("water channel flume: a riffle's wave and still water are what they were") {
  // From a mean Froude number of 0.8 up the current is the mean and the bed's wave is at its bound,
  // so the riffle of water.md's table (0.10 m, 0.8 m/s) is drawn as with the switch off, and its
  // lobe takes nothing: the wave is steeper than the flume's whole surface.
  const f64 h = 0.10, u = 0.8;
  CHECK(within(water::channel_wave_speed(u, h), u, 1e-12, 0.0));
  const f64 k = water::channel_stationary_k(u, h);
  REQUIRE(k > 0.0);
  const Drawn riffle = drawn(u, h, 0.05, 0.1);
  CHECK(within(riffle.k, k, 1e-9, 0.0));
  CHECK(within(riffle.peak, k * water::channel_clast_height_m(k, 0.05, 0.1, h, u), 1e-9, 0.0));
  CHECK(riffle.lobe == 0.0);
  // The pool of the same table, water at rest and a Froude number past 1 stand nothing.
  CHECK(drawn(0.15, 0.6, 0.05, 0.1).variance == 0.0);
  CHECK(drawn(0.0, 0.6, 0.05, 0.1).variance == 0.0);
  CHECK(drawn(1.1, 0.10, 0.05, 0.1).variance == 0.0);
  // The run (0.25 m, 0.6 m/s) is where the switch is seen: a longer wave, over the bed's own
  // height, and never past the bed's bound.
  const Drawn run = drawn(0.6, 0.25, 0.05, 0.1);
  const f64 k_was = water::channel_stationary_k(0.6, 0.25);
  const f64 was = k_was * water::channel_clast_height_m(k_was, 0.05, 0.1, 0.25, 0.6);
  CHECK(run.k < 0.9 * k_was);
  CHECK(run.peak > 3.0 * was);
  CHECK(run.peak < water::k_channel_wave_steepness);
}

TEST_CASE("water channel flume: the current rises with the mean, and nothing steps") {
  // 1 mm/s at a time from under the cut to a Froude number of 0.95, over a bed of clasts and over
  // one of none: the current rises at every step, the peak slope moves by no more than W172's own
  // bound (0.015; 0.0094 at 2 cm by the page's arithmetic) and the slope variance of the wave and
  // the lobe by no more than 0.001 (5.1e-4 there).
  for (const f64 sigma : {0.05, k_flat_sigma}) {
    for (const f64 h : {0.01, 0.02, 0.05, 0.1, 0.25, 0.5, 1.0}) {
      CAPTURE(sigma);
      CAPTURE(h);
      const f64 top = std::min(0.95 * std::sqrt(water::k_gravity * h), 1.6);
      Drawn before = drawn(0.15, h, sigma, 0.1);
      f64 current = water::channel_wave_speed(0.15, h);
      f64 peak_step = 0.0, variance_step = 0.0;
      u32 falls = 0;
      const u32 steps = static_cast<u32>((top - 0.15) / 0.001);
      REQUIRE(steps > 50u);
      for (u32 i = 1; i <= steps; ++i) {
        const f64 mean = 0.15 + 0.001 * i;
        const Drawn d = drawn(mean, h, sigma, 0.1);
        const f64 next = water::channel_wave_speed(mean, h);
        if (!(next > current)) ++falls;
        peak_step = std::max(peak_step, std::fabs(d.peak - before.peak));
        variance_step = std::max(variance_step, std::fabs(d.variance - before.variance));
        before = d;
        current = next;
      }
      CHECK(falls == 0u);
      CHECK(peak_step < 0.015);
      CHECK(variance_step < 0.001);
    }
  }
  // And a millimetre of depth at a time, at three speeds, from a Froude number squared of 0.9 to
  // 0.8 m of water (0.0081 at the most, at 0.3 m/s).
  for (const f64 mean : {0.3, 0.6, 0.9}) {
    CAPTURE(mean);
    f64 h = mean * mean / (0.9 * water::k_gravity);
    Drawn before = drawn(mean, h, 0.05, 0.1);
    f64 peak_step = 0.0;
    for (; h < 0.8; h += 0.001) {
      const Drawn d = drawn(mean, h, 0.05, 0.1);
      peak_step = std::max(peak_step, std::fabs(d.peak - before.peak));
      before = d;
    }
    CHECK(peak_step < 0.015);
  }
}

TEST_CASE("water channel flume: the switch is off, and moves no pipeline while it is off") {
  CHECK(!water_channel_flume_tunable());  // the default
  ScenePipelineFacts facts;
  facts.water = true;
  for (const bool shadows : {true, false}) {
    CAPTURE(shadows);
    const FlumeHeld off_held("false");
    const ResolvePipelineChoice off = resolve_pipeline_choice(facts, shadows, 0);
    CHECK(flume_in(off.specialization) == ~0u);
    const FlumeHeld on_held("true");
    const ResolvePipelineChoice on = resolve_pipeline_choice(facts, shadows, 0);
    CHECK(flume_in(on.specialization) == 1u);
    CHECK(on.specialization.count == off.specialization.count + 1u);
    CHECK(std::string(on.module) == std::string(off.module));
    // A scene with no water has no module that declares it.
    const ResolvePipelineChoice dry = resolve_pipeline_choice(ScenePipelineFacts{}, shadows, 0);
    CHECK(flume_in(dry.specialization) == ~0u);
  }
  // The class fold sets it on the classes that may run the water module alone.
  for (u32 c = 0; c < gfx::k_resolve_classes; ++c) {
    CAPTURE(c);
    gfx::Specialization spec;
    water_channel_flume_specialize_class(spec, c);
    CHECK(spec.count == 0u);
    const FlumeHeld on_held("true");
    water_channel_flume_specialize_class(spec, c);
    const bool water = (gfx::k_resolve_class_water_mask & (1u << c)) != 0u;
    CHECK(spec.count == (water ? 1u : 0u));
  }
}

#if __has_include(<shaders/clast_probe.spv.h>)
namespace {

struct ProbeParams {
  u64 cases = 0;
  u64 out = 0;
  u32 count = 0;
  u32 pad = 0;
};
static_assert(sizeof(ProbeParams) == 24);

// One dispatch of the probe's `entry` with `spec`: `per_point` Vec4 a point in, one out.
void probe(const gfx::Device& device, gfx::ShaderModuleHandle module, const char* entry,
           const gfx::Specialization& spec, const std::vector<Vec4>& in, u32 per_point,
           std::vector<Vec4>& out) {
  std::string error;
  const u32 count = static_cast<u32>(in.size()) / per_point;
  REQUIRE(count > 0u);
  gfx::ComputePipeline pipeline;
  REQUIRE_MESSAGE(gfx::create_compute_pipeline(device, module, entry, {}, sizeof(ProbeParams),
                                               spec, pipeline, &error),
                  error);
  constexpr gfx::BufferUsage k_usage =
      gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress;
  gfx::BufferResource b_in, b_out;
  REQUIRE_MESSAGE(gfx::create_buffer(device, sizeof(Vec4) * in.size(), k_usage, true, b_in, &error),
                  error);
  REQUIRE_MESSAGE(gfx::create_buffer(device, sizeof(Vec4) * count, k_usage, true, b_out, &error),
                  error);
  std::memcpy(b_in.mapped, in.data(), sizeof(Vec4) * in.size());
  ProbeParams params;
  params.cases = b_in.address;
  params.out = b_out.address;
  params.count = count;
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
  const auto* mapped = static_cast<const Vec4*>(b_out.mapped);
  out.assign(mapped, mapped + count);
  gfx::destroy_buffer(device, b_in);
  gfx::destroy_buffer(device, b_out);
  gfx::destroy_compute_pipeline(device, pipeline);
}

bool same_bytes(const std::vector<Vec4>& a, const std::vector<Vec4>& b) {
  return a.size() == b.size() && !a.empty() &&
         std::memcmp(a.data(), b.data(), sizeof(Vec4) * a.size()) == 0;
}

}  // namespace
#endif

TEST_CASE("water channel flume: the shader's wave is its double mirror's, and off is the base's") {
#if __has_include(<shaders/clast_probe.spv.h>)
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("renderer unavailable here: " << error);
    return;
  }
  gfx::ShaderModuleHandle module = gfx::create_shader_module(
      device, shaders::k_clast_probe_spirv, shaders::k_clast_probe_spirv_size, &error);
  REQUIRE_MESSAGE(module.valid(), error);
  const gfx::Specialization unset;
  gfx::Specialization zero, one;
  zero.set(gfx::k_spec_water_channel_flume, 0u);
  one.set(gfx::k_spec_water_channel_flume, 1u);

  // **The four functions**, float against double from the same float inputs: the table's thirteen
  // flows over the page's spheres, and water.md's riffle, run and pool. The current within 1e-5
  // (a square root and a lerp), k within 1e-4 and the height within 3e-3, W172's own tolerances for
  // the same functions, and the lobe within twice the height's on the wave's variance, 2e-5: it is
  // the difference of two variances of 0.0023 at the most.
  {
    std::vector<Vec4> in;
    for (const FlumeRun& run : k_runs)
      in.push_back(Vec4{static_cast<f32>(run.depth_m), static_cast<f32>(mean_of(run)), 0.006f,
                        0.0254f});
    in.push_back(Vec4{0.1f, 0.8f, 0.05f, 0.1f});
    in.push_back(Vec4{0.25f, 0.6f, 0.05f, 0.1f});
    in.push_back(Vec4{0.6f, 0.15f, 0.05f, 0.1f});
    std::vector<Vec4> out;
    probe(device, module, "flume_probe_main", unset, in, 1, out);
    REQUIRE(out.size() == in.size());
    u32 standing = 0;
    for (usize i = 0; i < in.size(); ++i) {
      CAPTURE(i);
      const f64 h = static_cast<f64>(in[i].x), mean = static_cast<f64>(in[i].y);
      const f64 sigma = static_cast<f64>(in[i].z), grain = static_cast<f64>(in[i].w);
      const f64 current = water::channel_wave_speed(mean, h);
      const f64 k = water::channel_stationary_k(current, h);
      CHECK(within(static_cast<f64>(out[i].x), current, 1e-5, 1e-7));
      CHECK(within(static_cast<f64>(out[i].y), k, 1e-4, 1e-6));
      const f64 height =
          k > 0.0 ? water::channel_flume_height_m(k, sigma, grain, h, mean) : 0.0;
      const f64 lobe = k > 0.0 ? water::channel_flume_lobe(k, height, h, mean) : 0.0;
      CHECK(within(static_cast<f64>(out[i].z), height, 3e-3, 1e-7));
      CHECK(within(static_cast<f64>(out[i].w), lobe, 0.0, 2e-5));
      if (k > 0.0) ++standing;
    }
    CHECK(standing == 14u);  // twelve flows of the table, the riffle and the run
  }

  // **The relief and the surface on the run** (0.25 m; a section at 0.7 m/s, whose thalweg's mean
  // is 0.9 of it, 0.63), near (a footprint of 0, the whole wave drawn) and far (10 m, none of it).
  const f32 depth = 0.25f, section = 0.7f, mean = 0.63f;
  constexpr u32 k_points = 64;
  const auto points = [&](f32 sigma, f32 grain, f32 footprint, f32 last) {
    std::vector<Vec4> in;
    for (u32 i = 0; i < k_points; ++i) {
      const f32 x = 0.137f * static_cast<f32>(i), tau = 0.61f + 0.29f * static_cast<f32>(i);
      in.push_back(Vec4{x, 0.3f, 1.0f / section, 0.0f});
      in.push_back(Vec4{tau, depth, mean, section});
      in.push_back(Vec4{sigma, grain, footprint, last});
    }
    return in;
  };
  // The constant unset and set to its default are one program: the same bytes, near and far. Set to
  // 1 the clasts' surface moves and a smooth bed's does not, to 1e-6: that is another program of
  // the same arithmetic, whose rounding is the compiler's.
  for (const f32 footprint : {0.0f, 10.0f}) {
    CAPTURE(footprint);
    std::vector<Vec4> a, b, c;
    const std::vector<Vec4> relief = points(0.05f, 0.1f, footprint, 0.0f);
    probe(device, module, "relief_probe_main", unset, relief, 3, a);
    probe(device, module, "relief_probe_main", zero, relief, 3, b);
    probe(device, module, "relief_probe_main", one, relief, 3, c);
    CHECK(same_bytes(a, b));
    CHECK(!same_bytes(a, c));
    const std::vector<Vec4> clasts = points(0.05f, 0.1f, footprint, 0.05f);
    probe(device, module, "surface_probe_main", unset, clasts, 3, a);
    probe(device, module, "surface_probe_main", zero, clasts, 3, b);
    probe(device, module, "surface_probe_main", one, clasts, 3, c);
    CHECK(same_bytes(a, b));
    CHECK(!same_bytes(a, c));
    const std::vector<Vec4> smooth = points(0.0f, 0.0f, footprint, 0.05f);
    probe(device, module, "surface_probe_main", unset, smooth, 3, a);
    probe(device, module, "surface_probe_main", one, smooth, 3, c);
    REQUIRE(a.size() == c.size());
    f64 worst = 0.0;
    for (usize i = 0; i < a.size(); ++i) {
      worst = std::max(worst, std::fabs(static_cast<f64>(a[i].x) - static_cast<f64>(c[i].x)));
      worst = std::max(worst, std::fabs(static_cast<f64>(a[i].y) - static_cast<f64>(c[i].y)));
      worst = std::max(worst, std::fabs(static_cast<f64>(a[i].z) - static_cast<f64>(c[i].z)));
    }
    CHECK(worst <= 1e-6);
  }

  // **One variance, near and far, and the lobe holds it.** Near, what is left to the lobe is the
  // moving part alone; far, the whole. The far wave's part is taken at the two whole counts of
  // cycles either side of k, so it is the mirror's within 5 % and not to a rounding. The lobe's
  // alpha squared is a slope variance (`water_roughness`): the surface's over the smooth bed's of
  // the same pixel is that same number.
  {
    const Drawn d = drawn(static_cast<f64>(mean), static_cast<f64>(depth),
                          static_cast<f64>(0.05f), static_cast<f64>(0.1f));
    REQUIRE(d.lobe > 1e-4);
    std::vector<Vec4> near_relief, far_relief, near_clasts, near_smooth, far_clasts, far_smooth;
    probe(device, module, "relief_probe_main", one, points(0.05f, 0.1f, 0.0f, 0.0f), 3,
          near_relief);
    probe(device, module, "relief_probe_main", one, points(0.05f, 0.1f, 10.0f, 0.0f), 3,
          far_relief);
    probe(device, module, "surface_probe_main", one, points(0.05f, 0.1f, 0.0f, 0.05f), 3,
          near_clasts);
    probe(device, module, "surface_probe_main", one, points(0.0f, 0.0f, 0.0f, 0.05f), 3,
          near_smooth);
    probe(device, module, "surface_probe_main", one, points(0.05f, 0.1f, 10.0f, 0.05f), 3,
          far_clasts);
    probe(device, module, "surface_probe_main", one, points(0.0f, 0.0f, 10.0f, 0.05f), 3,
          far_smooth);
    const auto gained = [](const Vec4& with, const Vec4& without) {
      const f64 a = static_cast<f64>(with.z), b = static_cast<f64>(without.z);
      return a * a * a * a - b * b * b * b;
    };
    f64 steepest = 0.0;
    for (u32 i = 0; i < k_points; ++i) {
      CAPTURE(i);
      CHECK(within(static_cast<f64>(near_relief[i].z), d.lobe, 0.0, 2e-5));
      CHECK(within(static_cast<f64>(far_relief[i].z), d.variance, 0.05, 0.0));
      CHECK(far_relief[i].x == 0.0f);
      CHECK(within(gained(near_clasts[i], near_smooth[i]), d.lobe, 0.0, 3e-5));
      CHECK(within(gained(far_clasts[i], far_smooth[i]), d.variance, 0.05, 1e-5));
      steepest = std::max(steepest, std::fabs(static_cast<f64>(near_relief[i].x)));
    }
    CHECK(steepest > 0.02);  // the wave is there, of a peak slope of 0.047
    CHECK(steepest < 0.12);
  }
  gfx::destroy_shader_module(device, module);
  device.destroy();
#else
  MESSAGE("no clast probe in this build");
#endif
}

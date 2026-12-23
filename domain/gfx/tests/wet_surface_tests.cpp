// A surface the rain has wet (roadmap W408; shaders/wet_surface.slang;
// docs/subsystems/materials.md, "A wet surface"): the term against the figures of
// docs/experiments/wet-surfaces-grounding.md and against the wet ground's own, off any device; and
// on one the shader against its double mirror (wet_surface_reference.h) and what a point reads of a
// table laid here.

#include "wet_surface_reference.h"

#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/gfx/commands.h>
#include <domain/gfx/device.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/resources.h>
#include <domain/gfx/wet_surface.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <shaders/wet_surface_probe.spv.h>
#include <string>

using namespace engine;
namespace wr = engine::gfx::wet_reference;
namespace ws = engine::gfx::wet_surface_reference;

namespace {

ws::Wet grey(f64 albedo, f64 roughness, f64 metallic, f64 s, f64 porosity) {
  const f64 dry[3] = {albedo, albedo, albedo};
  return ws::term(dry, roughness, metallic, s, porosity);
}

constexpr f64 k_one_of_255 = 1.0 / 255.0;

}  // namespace

// The page's measured walls. The bound is half of what one brick differs from the next (a standard
// deviation of 0.197 over the 23), and for a paver the rounding of its two printed digits with it.
// Red with the darkening's weight halved in `wet_surface_term`'s mirror: 0.785 for the brick.
TEST_CASE("gfx: a wet wall darkens as the bricks and pavers measured") {
  constexpr f64 k_half_spread = 0.197 / 2.0;
  constexpr f64 k_brick = 0.326;
  const f64 brick = grey(0.294, 0.9, 0.0, 1.0, k_brick).albedo[0] / 0.294;
  const f64 topped = brick + wr::k_film_f0 / 0.294;
  MESSAGE("brick: wet over dry " << brick << ", " << topped << " with the water's top; measured "
                                 << "0.659");
  CHECK(std::abs(brick - 0.659) <= k_half_spread);
  CHECK(std::abs(topped - 0.659) <= k_half_spread);

  struct Paver {
    f64 dry;
    f64 measured;
  };
  // The middle of each printed dry range, and the wet over dry the page gives. Concrete has no
  // porosity on the page: under standing water the rule asks none, so any does.
  const Paver pavers[] = {{0.285, 0.67}, {0.22, 0.68}, {0.26, 0.73}, {0.27, 0.74}};
  for (const Paver& p : pavers) {
    const f64 got = grey(p.dry, 0.9, 0.0, 1.0, 0.1).albedo[0] / p.dry + wr::k_film_f0 / p.dry;
    const f64 digits = 0.005 / p.dry * (1.0 + p.measured);
    CAPTURE(p.dry);
    CAPTURE(got);
    CHECK(std::abs(got - p.measured) <= k_half_spread + digits);
  }
}

// What the page says of the kinds with nothing measured: a porous one is the ground's rule to the
// bit of it, a tight stone hardly darkens damp, a sealed one never, and a metal is left as it is.
// Red for the first with a second darkening written here; for the sealed with the `porosity > 0`
// test taken out of the term, which darkens a glaze by its film.
TEST_CASE("gfx: a wet surface is the wet ground's rule, by its pores") {
  for (f64 a = 0.0; a <= 1.0; a += 0.1) {
    for (f64 s = 0.0; s <= 1.0001; s += 0.05) {
      for (const f64 porosity : {0.3, 0.326, 0.547, 0.714}) {
        const ws::Wet wet = grey(a, 0.8, 0.0, s, porosity);
        CHECK(std::abs(wet.albedo[0] - wr::albedo(a, s, porosity, 0.0)) <= 1e-12);
        CHECK(std::abs(wet.roughness - (s > 0.0 ? wr::roughness(0.8, s, 0.0) : 0.8)) <= 1e-12);
      }
      const ws::Wet sealed = grey(a, 0.8, 0.0, s, 0.0);
      CHECK(sealed.albedo[0] == a);
      CHECK(sealed.topped == 0.0);
      if (s <= wr::k_film_from) CHECK(std::abs(sealed.roughness - 0.8) <= 1e-12);
      const ws::Wet metal = grey(a, 0.8, 1.0, s, 0.326);
      CHECK(metal.albedo[0] == a);
      CHECK(metal.roughness == 0.8);
      // Granite, 0.017: at 0.8 of its pores full, a weight of 0.045 over at most half the light.
      if (a > 0.0 && s <= 0.8) CHECK(grey(a, 0.8, 0.0, s, 0.017).albedo[0] >= 0.976 * a);
    }
  }
  CHECK(std::abs(grey(0.5, 0.8, 0.0, 1.0, 0.0).roughness - wr::k_film_roughness) <= 1e-12);
}

// The upload's own roughness (wet_surface.h), which decides what may reflect.
TEST_CASE("gfx: the upload's wet roughness is the term's") {
  CHECK(static_cast<f64>(gfx::k_wet_surface_porosity_full) == doctest::Approx(wr::k_porosity_full));
  f64 worst = 0.0;
  for (u32 i = 0; i < 11u * 21u * 8u; ++i) {
    const f32 r = static_cast<f32>(i % 11u) / 10.0f;
    const f32 s = static_cast<f32>((i / 11u) % 21u) / 20.0f;
    const f32 porosity = static_cast<f32>((i / 231u) % 8u) / 10.0f;
    const f64 want = grey(0.5, static_cast<f64>(r), 0.0, static_cast<f64>(s),
                          static_cast<f64>(porosity))
                         .roughness;
    worst = std::max(worst,
                     std::abs(static_cast<f64>(gfx::wet_surface_roughness(r, s, porosity)) - want));
  }
  MESSAGE("the upload's wet roughness: worst " << worst);
  CHECK(worst < 1e-5);
}

namespace {

// One dispatch of an entry of the probe into `out`, two Vec4s an index at the most.
struct Probe {
  gfx::Device device;
  gfx::ShaderModuleHandle module;
  gfx::ComputePipeline pipeline;
  gfx::BufferResource output;
  gfx::BufferResource table;
  std::string error;

  bool open(const char* entry, u32 groups) {
    if (!device.create(gfx::DeviceOptions{}, &error)) return false;
    module = gfx::create_shader_module(device, shaders::k_wet_surface_probe_spirv,
                                       shaders::k_wet_surface_probe_spirv_size, &error);
    REQUIRE_MESSAGE(module.valid(), error);
    REQUIRE_MESSAGE(gfx::create_compute_pipeline(device, module, entry, {}, 24, pipeline, &error),
                    error);
    const gfx::BufferUsage usage =
        gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress;
    REQUIRE_MESSAGE(gfx::create_buffer(device, u64{groups} * 64 * 2 * sizeof(Vec4), usage, true,
                                       output, &error),
                    error);
    REQUIRE_MESSAGE(gfx::create_buffer(device, 4 * sizeof(gfx::ResolveMaterial), usage, true,
                                       table, &error),
                    error);
    return true;
  }
  void run(u32 count, u32 groups) {
    struct Params {
      u64 output;
      u64 table;
      u32 count;
      u32 pad;
    };
    const Params params{output.address, table.address, count, 0};
    REQUIRE_MESSAGE(gfx::submit_immediate(
                        device,
                        [&](gfx::CommandList cb) {
                          cb.bind_pipeline(gfx::BindPoint::Compute, pipeline.pipeline);
                          cb.push_constants(pipeline.layout, gfx::ShaderStage::Compute, 0,
                                            sizeof(params), &params);
                          cb.dispatch(groups, 1, 1);
                        },
                        &error),
                    error);
  }
  void close_all() {
    gfx::destroy_buffer(device, table);
    gfx::destroy_buffer(device, output);
    gfx::destroy_compute_pipeline(device, pipeline);
    gfx::destroy_shader_module(device, module);
    device.destroy();
  }
};

}  // namespace

// Red with any constant or weight of wet_surface.slang moved past a code of 255.
TEST_CASE("gfx: the wet surface's term agrees with its double reference") {
  constexpr u32 k_count = 17 * 11 * 6 * 3;  // 3,366
  constexpr u32 k_groups = (k_count + 63) / 64;
  Probe probe;
  if (!probe.open("term_main", k_groups)) {
    MESSAGE("no device: " << probe.error);
    return;
  }
  probe.run(k_count, k_groups);
  const auto* v = static_cast<const Vec4*>(probe.output.mapped);
  f64 worst_albedo = 0.0, worst_roughness = 0.0, worst_topped = 0.0;
  u32 dry_moved = 0, darker = 0;
  for (u32 i = 0; i < k_count; ++i) {
    // The inputs as the probe makes them, in float.
    const f32 a = static_cast<f32>(i % 17u) / 16.0f;
    const f32 s = static_cast<f32>((i / 17u) % 11u) / 10.0f;
    const f32 porosity = static_cast<f32>((i / 187u) % 6u) / 10.0f;
    const f32 metallic = static_cast<f32>((i / 1122u) % 3u) / 2.0f;
    const f32 roughness = 0.04f + static_cast<f32>(i % 13u) * 0.075f;
    const f64 dry[3] = {static_cast<f64>(a), static_cast<f64>(0.5f * a),
                        static_cast<f64>(0.1f + 0.8f * a * a)};
    const ws::Wet want = ws::term(dry, static_cast<f64>(roughness), static_cast<f64>(metallic),
                                  static_cast<f64>(s), static_cast<f64>(porosity));
    const f64 got[3] = {static_cast<f64>(v[2 * i].x), static_cast<f64>(v[2 * i].y),
                        static_cast<f64>(v[2 * i].z)};
    for (u32 c = 0; c < 3; ++c) {
      worst_albedo = std::max(worst_albedo, std::abs(got[c] - want.albedo[c]));
      if (got[c] < dry[c] - k_one_of_255) ++darker;
    }
    worst_roughness =
        std::max(worst_roughness, std::abs(static_cast<f64>(v[2 * i].w) - want.roughness));
    worst_topped =
        std::max(worst_topped, std::abs(static_cast<f64>(v[2 * i + 1].x) - want.topped));
    if (s == 0.0f && v[2 * i + 1].y != 1.0f) ++dry_moved;
  }
  MESSAGE("wet surface vs double: albedo " << worst_albedo << ", roughness " << worst_roughness
                                           << ", topped " << worst_topped << "; " << darker
                                           << " channels darkened");
  CHECK(worst_albedo < k_one_of_255);
  CHECK(worst_roughness < k_one_of_255);
  CHECK(worst_topped < k_one_of_255);
  CHECK(dry_moved == 0u);  // s = 0 is the dry surface's bits
  CHECK(darker > 0u);
  probe.close_all();
}

// The records as the shader mirrors them, and the band's box and height met by an instance of
// another cell. Red with a field of either mirror moved, or the band's cell left out of the
// difference.
TEST_CASE("gfx: a wet surface reads its word and its waterline from the table") {
  constexpr u32 k_count = 16 * 16;
  constexpr u32 k_groups = k_count / 64;
  constexpr u32 k_rows = 40;
  Probe probe;
  if (!probe.open("reach_main", k_groups)) {
    MESSAGE("no device: " << probe.error);
    return;
  }
  gfx::WetSurfaceRecord record;
  record.wetness = 0.25f;
  record.first_word = 1;
  record.word_count = k_rows;
  record.first_band = 3;
  record.band_count = 1;
  gfx::WetSurfaceWords words[2];
  for (u32 row = 0; row < k_rows; ++row)
    if (row % 3u != 0u)
      words[row / 32u].word[row % 32u] = gfx::wet_surface_word(static_cast<f32>(row) / 100.0f);
  // Still water from x -2 to 6 and z 120 to 140, its level half a metre up, half a metre of band.
  const WorldCell corner = to_cell(WorldPos{-2.0, 0.5, 120.0});
  gfx::WetSurfaceBand band;
  band.cell = corner.cell;
  band.level = corner.local.y;
  band.lo = Vec2{corner.local.x, corner.local.z};
  band.hi = Vec2{corner.local.x + 8.0f, corner.local.z + 20.0f};
  band.height = 0.5f;
  auto* entry = static_cast<u8*>(probe.table.mapped);
  std::memcpy(entry, &record, sizeof(record));
  std::memcpy(entry + 128, words, sizeof(words));
  std::memcpy(entry + 384, &band, sizeof(band));
  probe.run(k_count, k_groups);

  const auto* v = static_cast<const Vec4*>(probe.output.mapped);
  f64 worst = 0.0, worst_word = 0.0;
  u32 inside = 0;
  for (u32 i = 0; i < k_count; ++i) {
    // The probe's instance stands at x = -64 + 60 and z = 128 + 1.
    const f64 x = -4.0 + static_cast<f64>(i % 16u);
    const f64 y = static_cast<f64>(static_cast<f32>(i / 16u) * 0.1f);
    const bool in_box = x >= -2.0 && x <= 6.0;
    const f64 want = std::max(0.25, in_box ? wr::fringe(y - 0.5, 0.5) : 0.0);
    if (in_box && want > 0.25) ++inside;
    worst = std::max(worst, std::abs(static_cast<f64>(v[i].x) - want));
    const f64 word = i < k_rows && i % 3u != 0u ? static_cast<f64>(i) / 100.0 : -1.0;
    worst_word = std::max(worst_word, std::abs(static_cast<f64>(v[i].y) - word));
  }
  MESSAGE("the table's reach: saturation " << worst << ", porosity " << worst_word << ", " << inside
                                           << " points in the band");
  CHECK(worst < k_one_of_255);
  CHECK(worst_word < 1e-6);
  CHECK(inside > 0u);
  probe.close_all();
}

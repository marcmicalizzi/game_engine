// Wet ground is a material (roadmap S99; shaders/wet_ground.slang; docs/subsystems/terrain.md,
// "Wet ground"): the shader's response against its double mirror (wet_reference.h) at 1 of 255
// over albedo x saturation x porosity x film; s = 0 the dry sample's bits; the roughness curve
// monotone and bounded; the fringe's curve.

#include "wet_reference.h"

#include <core/math/math.h>
#include <domain/gfx/commands.h>
#include <domain/gfx/device.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/resources.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <shaders/terrain_material_probe.spv.h>
#include <string>

using namespace engine;
namespace wr = engine::gfx::wet_reference;

TEST_CASE("gfx: the wet ground's response agrees with its double reference") {
  gfx::Device device;
  std::string error;
  if (!device.create(gfx::DeviceOptions{}, &error)) {
    MESSAGE("no device: " << error);
    return;
  }
  const auto module =
      gfx::create_shader_module(device, shaders::k_terrain_material_probe_spirv,
                                shaders::k_terrain_material_probe_spirv_size, &error);
  REQUIRE_MESSAGE(module.valid(), error);
  gfx::ComputePipeline pipeline;
  REQUIRE_MESSAGE(
      gfx::create_compute_pipeline(device, module, "wet_main", {}, 16, pipeline, &error), error);
  constexpr u32 k_count = 17 * 11 * 6 * 3;  // 3,366
  constexpr u32 k_groups = (k_count + 63) / 64;
  gfx::BufferResource output;
  REQUIRE_MESSAGE(
      gfx::create_buffer(device, k_groups * 64 * 3 * sizeof(Vec4),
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
                        cb.dispatch(k_groups, 1, 1);
                      },
                      &error),
                  error);
  const auto* v = static_cast<const Vec4*>(output.mapped);
  f64 worst_albedo = 0.0, worst_roughness = 0.0, worst_film = 0.0, worst_fringe = 0.0;
  u32 not_identical = 0, darker = 0;
  for (u32 i = 0; i < k_count; ++i) {
    const f64 a = static_cast<f64>(i % 17u) / 16.0;
    const f64 s = static_cast<f64>((i / 17u) % 11u) / 10.0;
    const f64 porosity = static_cast<f64>((i / 187u) % 6u) / 5.0;
    const f64 film = static_cast<f64>((i / 1122u) % 3u) / 2.0;
    // The dry sample as the probe made it, in float.
    const f32 af = static_cast<f32>(i % 17u) / 16.0f;
    const f64 dry[3] = {static_cast<f64>(af), static_cast<f64>(0.5f * af),
                        static_cast<f64>(0.1f + 0.8f * af * af)};
    const f64 r = static_cast<f64>(0.04f + static_cast<f32>(i % 13u) * 0.075f);
    const f64 got[3] = {static_cast<f64>(v[3 * i].x), static_cast<f64>(v[3 * i].y),
                        static_cast<f64>(v[3 * i].z)};
    for (u32 c = 0; c < 3; ++c) {
      const f64 want = s > 0.0 ? wr::albedo(dry[c], s, porosity, film) : dry[c];
      worst_albedo = std::max(worst_albedo, std::abs(got[c] - want));
      if (got[c] < dry[c]) ++darker;
    }
    const f64 want_r = s > 0.0 ? wr::roughness(r, s, film) : r;
    worst_roughness = std::max(worst_roughness, std::abs(static_cast<f64>(v[3 * i].w) - want_r));
    worst_film =
        std::max(worst_film, std::abs(static_cast<f64>(v[3 * i + 1].x) - wr::film(s, film)));
    const f64 h = static_cast<f64>((static_cast<f32>(i % 23u) - 3.0f) * 0.05f);
    const f64 fm = static_cast<f64>(0.025f + static_cast<f32>(i % 5u) * 0.25f);
    worst_fringe =
        std::max(worst_fringe, std::abs(static_cast<f64>(v[3 * i + 1].y) - wr::fringe(h, fm)));
    if (v[3 * i + 2].x != 1.0f) ++not_identical;
    (void)a;
  }
  MESSAGE("wet ground vs double: albedo " << worst_albedo << ", roughness " << worst_roughness
                                          << ", film " << worst_film << ", fringe " << worst_fringe
                                          << "; " << darker << " channels darkened");
  constexpr f64 k_one_of_255 = 1.0 / 255.0;
  CHECK(worst_albedo < k_one_of_255);
  CHECK(worst_roughness < k_one_of_255);
  CHECK(worst_film < k_one_of_255);
  CHECK(worst_fringe < k_one_of_255);
  CHECK(not_identical == 0u);  // s = 0 is the dry sample's bits
  CHECK(darker > 0u);
  gfx::destroy_buffer(device, output);
  gfx::destroy_compute_pipeline(device, pipeline);
  gfx::destroy_shader_module(device, module);
  device.destroy();
}

TEST_CASE("gfx: the wet ground's model is monotone and bounded") {
  // Roughness: never above its own, never below the smaller of its own and the film's, and
  // non-increasing in the saturation and in the film.
  for (f64 r = 0.02; r <= 1.0; r += 0.07) {
    for (f64 f = 0.0; f <= 1.0; f += 0.25) {
      f64 last = r;
      for (f64 s = 0.0; s <= 1.0001; s += 0.01) {
        const f64 w = wr::roughness(r, s, f);
        CHECK(w <= r + 1e-12);
        CHECK(w >= std::min(r * wr::k_damp_roughness, wr::k_film_roughness) - 1e-12);
        CHECK(w <= last + 1e-12);
        last = w;
        CHECK(wr::roughness(r, s, std::min(f + 0.25, 1.0)) <= w + 1e-12);
      }
    }
  }
  // Lekner and Dorf: wet is never lighter; damp, with no water standing (s under the film's 0.85),
  // a substrate of little porosity darkens less; under water standing on it, as much (W164).
  for (f64 a = 0.0; a <= 1.0; a += 0.05) {
    CHECK(wr::darkening(a) <= 1.0);
    CHECK(wr::albedo(a, 1.0, 0.4, 0.0) <= a + 1e-12);
    CHECK(wr::albedo(a, 0.8, 0.05, 0.0) >= wr::albedo(a, 0.8, 0.4, 0.0) - 1e-12);  // rock, damp
    CHECK(std::abs(wr::albedo(a, 0.8, 0.05, 1.0) - wr::albedo(a, 0.8, 0.4, 1.0)) <= 1e-12);
  }
  // Sand of albedo 0.4 saturated keeps 0.61 of itself (shore.md's figure); dark soil of 0.15, 0.53.
  CHECK(wr::darkening(0.4) == doctest::Approx(0.6067).epsilon(0.001));
  CHECK(wr::darkening(0.15) == doctest::Approx(0.5286).epsilon(0.001));
  // The fringe: 1 at and under the waterline, 0 at its top, falling between.
  CHECK(wr::fringe(-0.1, 0.4) == 1.0);
  CHECK(wr::fringe(0.0, 0.4) == 1.0);
  CHECK(wr::fringe(0.2, 0.4) == doctest::Approx(0.5));
  CHECK(wr::fringe(0.4, 0.4) == 0.0);
  // No film below the free water: the damp band is matte.
  CHECK(wr::film(0.8, 0.0) == 0.0);
  CHECK(wr::film(1.0, 0.0) == 1.0);
}

// The reference against its source (W161): the shader and its mirror share one expression, so a
// wrong constant would pass the comparison above. The whole factor at saturation 1 and full
// porosity, wet over dry, holds the table the grounding page computes from Lekner and Dorf's r_e
// and n (docs/experiments/sand-and-snow-substrates-2026-11-02.md, its table of wet over dry by dry
// albedo) to the table's three decimals, and Angstrom's dry sand of 0.182 wets to the 0.098 the
// page quotes against his measured 0.091. The table's last column, 0.696 at 0.62, is the
// formula's 0.69549 rounded up, so it is left out rather than held to a looser bound.
TEST_CASE("gfx: the wet ground's reference reproduces Lekner and Dorf's factors") {
  constexpr f64 k_table_half_digit = 0.0005;
  struct Row {
    f64 dry;
    f64 factor;
  };
  const Row table[] = {{0.0, 0.491}, {0.182, 0.537}, {0.30, 0.572}, {0.42, 0.613}, {0.55, 0.664}};
  for (const Row& row : table) {
    const f64 factor =
        row.dry > 0.0 ? wr::albedo(row.dry, 1.0, 1.0, 0.0) / row.dry : wr::darkening(0.0);
    MESSAGE("dry " << row.dry << ": wet over dry " << factor << " (the table's " << row.factor
                   << ")");
    CHECK(std::abs(factor - row.factor) <= k_table_half_digit);
  }
  CHECK(std::abs(wr::albedo(0.182, 1.0, 1.0, 0.0) - 0.098) <= k_table_half_digit);
}

// **The water's top counted once** (W164; docs/experiments/wet-ground-grounding.md, "The count of
// the top"): the single count pinned against the grounding page's numbers. Under one air-water top
// Lekner and Dorf's Eq. 1 at the film's diffuse reflectances is a (1 - r_e)(1 - r_i) / (1 - r_i a)
// with 1 - r_i = (1 - r_e) / n^2, so the bed the volume tier lights, the top's two transmissions
// taken out, is a / (n^2 (1 - r_i a)): the factor times 1 / (1 - r_e)^2 = 1.146321, an identity.
// Counted twice, a bed is (1 - r_e)^2 = 0.872356 of itself: 12.8 % too dark, the "about 13 %".
TEST_CASE("gfx: under standing water the bed counts the water's top once") {
  // The identity, on a grid, and the shader's rounded constant against it (7 figures).
  for (f64 a = 0.0; a <= 1.0; a += 0.01)
    CHECK(std::abs(wr::bed_factor(a) - wr::darkening(a) * wr::untop()) <= 1e-12);
  CHECK(std::abs(wr::untop() - wr::k_untop_shader) <= 5e-7);
  CHECK(std::abs((1.0 - 1.0 / wr::untop()) - 0.1276) <= 0.00005);
  // The grounding page's table of today's factor (wet over dry at saturation 1, its "today"
  // column: 0.503, 0.537, 0.572, 0.624, 0.695 and 0.791 at 0.05 to 0.80), each to three decimals:
  // the bed under the tier is that times 1.146321, to the table's half digit carried through.
  struct Row {
    f64 dry;
    f64 today;
  };
  const Row table[] = {{0.05, 0.503}, {0.18, 0.537}, {0.30, 0.572},
                       {0.45, 0.624}, {0.62, 0.695}, {0.80, 0.791}};
  for (const Row& row : table) {
    const f64 bed = wr::bed_of_dry(row.dry, 1.0, 1.0, 1.0) / row.dry;
    MESSAGE("dry " << row.dry << ": the bed under the tier " << bed << " of dry, against "
                   << row.today * wr::untop() << " from the page's " << row.today);
    CHECK(std::abs(bed - row.today * wr::untop()) <= 0.0005 * wr::untop() + 1e-6);
  }
  // Angstrom's sand, 0.182: the bed under the tier through the top's two hemispherical
  // transmissions, (1 - r_e)^2, once, is 0.0978, the wetted 0.098 the page quotes, to the half
  // digit.
  const f64 sand = wr::bed_of_dry(0.182, 1.0, 1.0, 1.0);
  CHECK(std::abs(sand / wr::untop() - 0.098) <= 0.0005);
  // **Never brighter under water, whatever the porosity**: the bed takes no porosity (Lekner and
  // Dorf's Eq. 1 is a film over a rough surface), and through the tier's two transmissions at
  // their largest — the sun overhead, the view straight down, (1 - F0)^2 = 0.96028 — it stays at
  // or under the dry albedo up to a = 0.968 (0.5628 x 0.96028 / (1 - 0.47436 a) = 1 there).
  const f64 most = (1.0 - wr::k_film_f0) * (1.0 - wr::k_film_f0);
  for (f64 a = 0.01; a <= 0.95; a += 0.01) CHECK(wr::bed_of_dry(a, 1.0, 1.0, 1.0) * most <= a);
  // What fails it: the porosity weighting the bed (S99's weight under a single count, which a held
  // branch tried on 2026-12-02): a rock of porosity 0.05 at 0.15 comes out 1.014 of dry.
  const f64 weighted =
      0.15 * (1.0 + (wr::darkening(0.15) - 1.0) * (0.05 / wr::k_porosity_full)) * wr::untop();
  CHECK(weighted * most > 0.15);
}

// **The bed's shade is one across the kinds of water over it** (W164): the bed's light, per unit
// of the sun's normal irradiance on a level bed and per unit of the sky's, at each of the places
// the water changes kind over the same ground, from the forms the resolve draws (wet_ground.slang,
// water.slang's `water_volume` at no length and `water_radiance_volume`). `t(c)` is a level top's
// transmission, 1 - Schlick at water's F0. Each pair is a bound derived beside it, and each says
// what today's forms (the factor's hemispherical top kept under the tier as well) give.
TEST_CASE("gfx: the bed's shade is one where only the water over it changes") {
  const auto t = [](f64 c) { return 1.0 - wr::schlick(c); };
  f64 worst_edge = 0.0, worst_front_sun = 0.0, worst_bared = 0.0, worst_fade = 0.0;
  f64 worst_end = 0.0;
  f64 today_front = 1.0, today_bared = 1.0;
  for (f64 a = 0.05; a <= 0.951; a += 0.05) {
    const f64 full = wr::albedo(a, 1.0, 0.5, 1.0);  // a times the factor, a whole weight
    for (f64 cs = 0.2; cs <= 1.0001; cs += 0.1) {
      for (f64 cv = 0.1; cv <= 1.0001; cv += 0.1) {
        // The sun's term. Inside the mesh under a whole top: the bed, in through t(cs), out
        // through t(cv). The ground beside the mesh under the whole sheet: the film's share with
        // its top taken out, through the sheet's same two. Ahead of the front and on the bared
        // bottom: the filmed ground in air, its top in its albedo, no transmission of the tier's.
        const f64 mesh = wr::bed(full, 1.0, cs, cv) * t(cs) * t(cv);
        const f64 sheet = wr::untop_of(full, 1.0) * t(cs) * t(cv);
        const f64 ahead = wr::film_top(full, 1.0, cs, cv);
        const f64 bared = wr::bed(full, 0.0, cs, cv);
        // 1. The mesh's edge inside a sheet: one function either side, to rounding.
        worst_edge = std::max(worst_edge, std::abs(mesh - sheet) / mesh);
        // 2. Across a swash's front, the sun's term: the same two transmissions, at the same two
        // angles, counted by the tier behind it and by the albedo ahead; to rounding.
        worst_front_sun = std::max(worst_front_sun, std::abs(sheet - ahead) / sheet);
        // 3. The bared bottom inside the mesh against the ground beside it: one form.
        worst_bared = std::max(worst_bared, std::abs(bared - ahead) / ahead);
        // 4. A top faded out at a still waterline (the shore's fade, top 1 to 0) ends where the
        // ground in air is, and never steps on the way. The bed's light is full k A B C, with
        // A = T + (1 - T) top (T = t(cs) t(cv)), B = 1 - (1 - t(cs)) top, C = 1 - (1 - t(cv)) top,
        // each in [0, 1], so a step of 0.05 in the top moves it by at most
        // 0.05 full k ((1 - T) + (1 - t(cs)) + (1 - t(cv))): over `mesh`, the bound below.
        const f64 big_t = t(cs) * t(cv);
        const f64 fade_bound =
            0.05 * ((1.0 - big_t) + (1.0 - t(cs)) + (1.0 - t(cv))) / big_t + 1e-9;
        f64 last = mesh;
        for (u32 k = 1; k <= 20; ++k) {
          const f64 tk = 1.0 - 0.05 * static_cast<f64>(k);
          const f64 in_s = (1.0 - tk) + tk * t(cs);
          const f64 out = 1.0 - (1.0 - t(cv)) * tk;
          const f64 here = wr::bed(full, tk, cs, cv) * in_s * out;
          worst_fade = std::max(worst_fade, (std::abs(here - last) / mesh) / fade_bound);
          last = here;
        }
        worst_end = std::max(worst_end, std::abs(last - ahead) / ahead);
        // Today's forms: the bed under the tier (and the sheet's) kept the factor's own top, a
        // whole weight, and took the tier's two again; the filmed ground and the bared bottom kept
        // it alone, the bared bottom with the tier's way in as well.
        today_front = std::min(today_front, (full * t(cs) * t(cv)) / full);
        today_bared = std::min(today_bared, (full * t(cs)) / full);
      }
    }
  }
  MESSAGE("bed-only: mesh's edge " << worst_edge << ", front (sun) " << worst_front_sun
                                   << ", bared " << worst_bared << ", fade's worst step "
                                   << worst_fade << " of its bound, its end " << worst_end
                                   << "; today's front " << today_front << ", today's bared "
                                   << today_bared);
  // To the double's rounding through a product of four: the forms share one constant, so its own
  // rounding (the shader's 7 figures) cancels between them.
  constexpr f64 k_rounding = 1e-12;
  CHECK(worst_edge <= k_rounding);
  CHECK(worst_front_sun <= k_rounding);
  CHECK(worst_bared <= k_rounding);
  CHECK(worst_fade <= 1.0);
  CHECK(worst_end <= k_rounding);
  // Today's forms break the front and the bared bottom's bounds by the tier's transmissions
  // (0.95 and 0.98 at a 37 degree look down under a high sun; far more at the grid's grazing
  // corners); the mesh's edge they do not, since both its sides counted the top twice alike.
  CHECK(1.0 - today_front > k_rounding);
  CHECK(1.0 - today_bared > k_rounding);
}

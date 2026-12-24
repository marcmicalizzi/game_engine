// The laws a smooth surface's mirror ray is gated by, on the CPU and with no device (roadmap R253;
// docs/subsystems/renderer.md, "Reflections on smooth surfaces"): the cut's weight by distance
// (reflect_cut.h, mirrored by surface_reflect.slang's `surface_reflect_near`), and the surface
// class's guard on the may-reflect bit (R71; `gfx::set_may_reflect`, `gfx::material_reflects`).
#include <domain/gfx/reflect_cut.h>
#include <domain/gfx/visibility_resolve.h>

#include <doctest/doctest.h>

#include <initializer_list>
#include <limits>

using namespace engine;

TEST_CASE("reflect cut: whole to three quarters of the distance, nothing from it on") {
  // Off: every pixel traces, at any distance.
  for (const f32 d : {0.0f, 1.0f, 400.0f, 4000.0f, 1.0e6f})
    CHECK(gfx::reflect_cut_weight(d, 0u) == 1.0f);
  for (const u32 cut : {1u, 16u, 100u, 4000u}) {
    CAPTURE(cut);
    const f32 end = static_cast<f32>(cut);
    const f32 start = end * (1.0f - gfx::k_reflect_cut_fade);
    CHECK(gfx::reflect_cut_weight(0.0f, cut) == 1.0f);
    CHECK(gfx::reflect_cut_weight(start, cut) == 1.0f);
    CHECK(gfx::reflect_cut_weight(0.5f * (start + end), cut) == doctest::Approx(0.5f));
    // At the cut itself no ray leaves, and none past it.
    CHECK(gfx::reflect_cut_weight(end, cut) == 0.0f);
    CHECK(gfx::reflect_cut_weight(end * 1.5f, cut) == 0.0f);
    CHECK(gfx::reflect_cut_weight(1.0e6f, cut) == 0.0f);
    // It only falls, and never by more than its slope over the step: no line at either end.
    constexpr u32 k_steps = 1000;
    const f32 step = end * 1.25f / static_cast<f32>(k_steps);
    const f32 most = step / (end * gfx::k_reflect_cut_fade) + 1.0e-4f;
    f32 before = 1.0f;
    bool falls = true;
    bool smooth = true;
    for (u32 i = 1; i <= k_steps; ++i) {
      const f32 now = gfx::reflect_cut_weight(step * static_cast<f32>(i), cut);
      falls = falls && now <= before;
      smooth = smooth && before - now <= most;
      before = now;
    }
    CHECK(falls);
    CHECK(smooth);
    CHECK(before == 0.0f);
  }
  // A distance that is no number traces nothing, as the shader's `saturate` gives it.
  CHECK(gfx::reflect_cut_weight(std::numeric_limits<f32>::quiet_NaN(), 16u) == 0.0f);
}

TEST_CASE("surface reflect: only the surface class may carry the bit, by its factor and its map") {
  const auto row = [](u32 flags, f32 roughness) {
    gfx::ResolveMaterial material;
    material.flags = flags;
    material.albedo.w = roughness;
    return material;
  };
  // Every way a material is of another class: water, a terrain root, a foliage byte (its lowest
  // and highest bits, each alone).
  const u32 others[] = {gfx::k_material_water, gfx::k_material_terrain_layers, 1u << 24, 1u << 31};
  for (const u32 flags : others) {
    CAPTURE(flags);
    CHECK_FALSE(gfx::material_surface_class(flags));
    // As smooth as a mirror, and still not flagged.
    gfx::ResolveMaterial material = row(flags, 0.0f);
    gfx::set_may_reflect(material, 1.0f);
    CHECK(material.flags == flags);
    CHECK_FALSE(gfx::material_reflects(material));
    // A row that keeps the bit from before it took its class does not read as reflecting.
    material.flags |= gfx::k_material_may_reflect;
    CHECK_FALSE(gfx::material_reflects(material));
    // And the setter takes it away.
    gfx::set_may_reflect(material, 1.0f);
    CHECK(material.flags == flags);
  }
  // The surface class, with and without a common bit beside it.
  for (const u32 flags : {0u, gfx::k_material_mipped, gfx::k_material_alpha_mask}) {
    CAPTURE(flags);
    CHECK(gfx::material_surface_class(flags));
    const auto reflects = [&](f32 factor, f32 least) {
      gfx::ResolveMaterial material = row(flags, factor);
      gfx::set_may_reflect(material, least);
      CHECK((material.flags & ~gfx::k_material_may_reflect) == flags);
      return gfx::material_reflects(material);
    };
    // No map (a least of 1): the factor's own test, strictly under the end.
    CHECK(reflects(0.06f, 1.0f));
    CHECK_FALSE(reflects(gfx::k_reflect_roughness_end, 1.0f));
    CHECK_FALSE(reflects(0.8f, 1.0f));
    // A map: the factor times the least it can give, so an imported pane (a factor of 1 over a
    // map of 0.06) flags and a rough map does not.
    CHECK(reflects(1.0f, 0.06f));
    CHECK_FALSE(reflects(1.0f, 0.8f));
    CHECK(reflects(0.5f, 0.3f));
    CHECK_FALSE(reflects(0.5f, 0.5f));
    // A map whose least is not known passes 0: it flags, and never loses a reflection.
    CHECK(reflects(1.0f, 0.0f));
  }
  // A flagged row whose roughness rises past the end loses the bit.
  gfx::ResolveMaterial material = row(0u, 0.06f);
  gfx::set_may_reflect(material, 1.0f);
  REQUIRE(gfx::material_reflects(material));
  material.albedo.w = 0.5f;
  gfx::set_may_reflect(material, 1.0f);
  CHECK_FALSE(gfx::material_reflects(material));
}

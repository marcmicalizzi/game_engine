// R235, a pane seen through (docs/subsystems/renderer.md, "Glass seen through"; brdf.slang, "a pane
// seen through"): the record `gfx::set_transmission` packs, and the shares in the double-precision
// reference (brdf_reference.h), which the resolve's arithmetic mirrors.
//
// - The record: the factor in `uv_offset.w`, clamped, under bit 20 of the surface class; a factor
// of
//   zero or a NaN is an opaque material, and an alpha-tested one, or one of another class, is
//   refused and keeps its word.
// - The shares: what a pane reflects at a view and what it lets through never sum past one in a
//   channel, at any roughness, view, base colour, metallic and factor; with the whole factor the
//   diffuse it keeps is none, so the three together are at most one; with none it is the material
//   it was. This holds the **reference**'s arithmetic (brdf_reference.h), which restates the
//   shader's formulas in double: it is not the shader's own arithmetic, which the renderer's cases
//   (surface_transmit_tests.cpp) hold by counts on the device.
// - A metallic pane keeps its base colour for its reflectance (R235's mend): the transmission takes
//   the diffuse lobe alone, so a pane of metallic 1 reflects what a metal of that colour reflects,
//   and is not a black mirror.
// - A pane that gives up its share with nothing traced through it (R270) returns no more than the
//   opaque material and no less than its reflection, by the factor's share of the diffuse lobe.

#include "brdf_reference.h"

#include <domain/gfx/visibility_resolve.h>

#include <doctest/doctest.h>

#include <cmath>
#include <limits>

using namespace engine;
namespace ref = engine::brdf_ref;

TEST_CASE("transmission: the record holds the factor under the surface class's bit") {
  gfx::ResolveMaterial pane;
  CHECK(gfx::set_transmission(pane, 0.75f));
  CHECK(gfx::material_transmits(pane));
  CHECK(gfx::material_transmission(pane) == 0.75f);
  CHECK((pane.flags & gfx::k_material_transmits) == (1u << 20));

  gfx::ResolveMaterial over;
  CHECK(gfx::set_transmission(over, 3.0f));
  CHECK(gfx::material_transmission(over) == 1.0f);

  for (const f32 none : {0.0f, -1.0f, std::numeric_limits<f32>::quiet_NaN()}) {
    gfx::ResolveMaterial opaque;
    CHECK(gfx::set_transmission(opaque, none));
    CHECK_FALSE(gfx::material_transmits(opaque));
    CHECK(gfx::material_transmission(opaque) == 0.0f);
    CHECK(opaque.uv_offset.w == 0.0f);
  }

  // An alpha-tested pane keeps its mask: the two would share `uv_offset.w`.
  gfx::ResolveMaterial masked;
  gfx::set_alpha_mask(masked, 0.5f, 0.8f);
  CHECK_FALSE(gfx::set_transmission(masked, 1.0f));
  CHECK_FALSE(gfx::material_transmits(masked));
  CHECK(masked.uv_offset.w == 0.8f);

  // Bit 20 is the water class's shore bit: a water material never reads as a pane.
  gfx::ResolveMaterial water;
  water.flags = gfx::k_material_water | gfx::k_material_water_shore;
  CHECK_FALSE(gfx::material_transmits(water));
  CHECK_FALSE(gfx::set_transmission(water, 1.0f));
  CHECK((water.flags & gfx::k_material_water_shore) != 0u);  // the water's own bit, untouched
}

TEST_CASE("transmission: a pane's reflected and transmitted shares never sum past one") {
  const ref::Dvec3 bases[] = {{1, 1, 1}, {0.92, 0.96, 0.95}, {0.55, 0.72, 0.9}, {0, 0, 0}};
  const f64 roughnesses[] = {0.0, 0.06, 0.15, 0.5, 1.0};
  const f64 views[] = {1.0, 0.7, 0.3, 0.05, 0.0};
  const f64 metals[] = {0.0, 0.5, 1.0};
  const f64 factors[] = {0.0, 0.5, 1.0};
  u32 checked = 0;
  f64 most = 0.0;
  for (const ref::Dvec3 base : bases) {
    for (const f64 roughness : roughnesses) {
      for (const f64 n_dot_v : views) {
        for (const f64 metallic : metals) {
          for (const f64 t : factors) {
            ref::Surface s;
            s.albedo = base;
            s.diffuse_keep = ref::transmitting_keep(t);
            s.roughness = roughness;
            s.metallic = metallic;
            const ref::Dvec3 share = ref::env_specular_of(s, n_dot_v);
            const ref::Dvec3 through = ref::transmitted_share(base, metallic, t, share);
            const ref::Dvec3 diffuse = ref::env_albedo(s, n_dot_v) * (1.0 - metallic);
            const f64 sums[3] = {share.x + through.x, share.y + through.y, share.z + through.z};
            for (const f64 sum : sums) {
              CHECK(sum <= 1.0 + 1e-12);
              most = sum > most ? sum : most;
            }
            if (t == 1.0) {
              // The whole factor: the diffuse lobe is all transmission.
              CHECK(diffuse.x == 0.0);
              CHECK(share.x + through.x + diffuse.x <= 1.0 + 1e-12);
            }
            if (t == 0.0) {
              CHECK(through.x == 0.0);
              CHECK(s.diffuse_keep == 1.0);
            }
            ++checked;
          }
        }
      }
    }
  }
  MESSAGE("combinations " << checked << ", the largest reflected plus transmitted " << most);
  CHECK(checked == 4u * 5u * 5u * 3u * 3u);
}

TEST_CASE(
    "transmission: a metallic pane reflects its base colour, and only its diffuse is given up") {
  const ref::Dvec3 bases[] = {{1, 1, 1}, {0.95, 0.64, 0.54}, {0.55, 0.72, 0.9}};
  const f64 roughnesses[] = {0.06, 0.5};
  const f64 views[] = {1.0, 0.5, 0.1};
  const f64 metals[] = {0.5, 1.0};
  u32 checked = 0;
  for (const ref::Dvec3 base : bases) {
    for (const f64 roughness : roughnesses) {
      for (const f64 n_dot_v : views) {
        for (const f64 metallic : metals) {
          ref::Surface opaque;
          opaque.albedo = base;
          opaque.roughness = roughness;
          opaque.metallic = metallic;
          ref::Surface pane = opaque;
          pane.diffuse_keep = ref::transmitting_keep(1.0);
          // The reflectance is the opaque material's, channel for channel: the albedo was kept.
          const ref::Dvec3 own = ref::env_specular_of(opaque, n_dot_v);
          const ref::Dvec3 seen = ref::env_specular_of(pane, n_dot_v);
          CHECK(seen.x == own.x);
          CHECK(seen.y == own.y);
          CHECK(seen.z == own.z);
          // A metal reflects its colour: at metallic 1 and face on, five times the 4 % of a
          // dielectric and more, where a reduced albedo made it about none.
          if (metallic == 1.0 && n_dot_v == 1.0) CHECK(seen.x > 5.0 * 0.04);
          // The diffuse lobe alone is given up: none of it is left at the whole factor.
          CHECK(ref::env_albedo(pane, n_dot_v).x == 0.0);
          const ref::Dvec3 light = ref::normalize(ref::Dvec3{0.3, 1.0, 0.2});
          pane.normal = opaque.normal = ref::Dvec3{0, 1, 0};
          pane.view = opaque.view = ref::Dvec3{std::sqrt(1.0 - n_dot_v * n_dot_v), n_dot_v, 0.0};
          // The direct light's specular lobe is the opaque one's (its Fresnel reads the albedo);
          // the pane's is no more than it.
          const ref::Dvec3 a = ref::eval(opaque, light);
          const ref::Dvec3 b = ref::eval(pane, light);
          CHECK(b.x <= a.x);
          CHECK(b.x > 0.0);
          ++checked;
        }
      }
    }
  }
  CHECK(checked == 3u * 2u * 3u * 2u);
}

// R270 (renderer.md, "A pane not seen through"): with nothing traced through it, a pane that gives
// up its share reflects what it reflected and scatters less, so it returns no more light than the
// opaque material did, and no less than its reflectance. The sum is over one light and over the
// ambient, in the reference's arithmetic.
TEST_CASE("transmission: a pane with nothing traced through it returns no more than an opaque") {
  const ref::Dvec3 bases[] = {{1, 1, 1}, {0.92, 0.96, 0.95}, {0.55, 0.72, 0.9}};
  const f64 roughnesses[] = {0.06, 0.5, 1.0};
  const f64 views[] = {1.0, 0.5, 0.1};
  const f64 metals[] = {0.0, 0.5, 1.0};
  const f64 factors[] = {0.0, 0.5, 1.0};
  const ref::Dvec3 light = ref::normalize(ref::Dvec3{0.3, 1.0, 0.2});
  u32 checked = 0;
  for (const ref::Dvec3 base : bases) {
    for (const f64 roughness : roughnesses) {
      for (const f64 n_dot_v : views) {
        for (const f64 metallic : metals) {
          for (const f64 t : factors) {
            ref::Surface opaque;
            opaque.albedo = base;
            opaque.roughness = roughness;
            opaque.metallic = metallic;
            opaque.normal = ref::Dvec3{0, 1, 0};
            opaque.view = ref::Dvec3{std::sqrt(1.0 - n_dot_v * n_dot_v), n_dot_v, 0.0};
            ref::Surface pane = opaque;
            pane.diffuse_keep = ref::transmitting_keep(t);
            // The reflection alone: the whole diffuse lobe given up.
            ref::Surface mirror = opaque;
            mirror.diffuse_keep = 0.0;
            const ref::Dvec3 a = ref::eval(opaque, light);
            const ref::Dvec3 b = ref::eval(pane, light);
            const ref::Dvec3 least = ref::eval(mirror, light);
            CHECK(b.x <= a.x);
            CHECK(b.y <= a.y);
            CHECK(b.z <= a.z);
            CHECK(b.x >= least.x);
            CHECK(b.y >= least.y);
            CHECK(b.z >= least.z);
            // What it gave up is the factor's share of the diffuse lobe, neither more nor less.
            CHECK(a.y - b.y == doctest::Approx(t * (a.y - least.y)).epsilon(1e-9));
            const ref::Dvec3 whole = ref::env_albedo(opaque, n_dot_v);
            const ref::Dvec3 kept = ref::env_albedo(pane, n_dot_v);
            CHECK(kept.y == doctest::Approx((1.0 - t) * whole.y).epsilon(1e-12));
            // A metal transmits nothing and has no diffuse lobe to give up.
            if (metallic == 1.0) CHECK(b.y == a.y);
            // A dielectric pane is the opaque material of 1 - t of its colour, which is the
            // material the renderer's case paints by hand (surface_transmit_tests.cpp).
            if (metallic == 0.0) {
              ref::Surface painted = opaque;
              painted.albedo = base * (1.0 - t);
              const ref::Dvec3 p = ref::eval(painted, light);
              CHECK(p.y == doctest::Approx(b.y).epsilon(1e-12));
            }
            ++checked;
          }
        }
      }
    }
  }
  CHECK(checked == 3u * 3u * 3u * 3u * 3u);
}

// The sward vertex's own shade (G245; docs/experiments/grass-kinds.md, "The vertex's own shade"),
// with no device: the f32 form the shader runs (gfx::sward_shade_at and sward_shade_albedo,
// shaders/sward_shade.slang operation for operation) against the double-precision mirror at the
// bytes' ends and middle and on more than one leaf's material, the neutral record, what a dead leaf
// and a card of dead leaves transmit (G312), the fade and whose band ends it, and the cooked
// occlusion against a canopy's own.
#include "sward_shade_reference.h"

#include <domain/gfx/cluster_cull.h>
#include <domain/gfx/sward_shade.h>

#include <doctest/doctest.h>

#include <cmath>
#include <initializer_list>

using namespace engine;
namespace ref = engine::gfx::sward_shade_reference;

namespace {

u32 record(u32 ao, u32 hue, u32 age) { return ao | (128u << 8) | (hue << 16) | (age << 24); }

constexpr Vec3 k_middle{0.25f, 0.25f, 0.5f};  // sums to 1 exactly in f32

// Leaves' materials: the sward's default blade, a lighter leaf, and one whose green is over the
// near-infrared's, which the chlorophyll does not move.
constexpr double k_leaves[3][3] = {{0.055, 0.12, 0.035}, {0.1, 0.2, 0.05}, {0.2, 0.4, 0.1}};

Vec3 to_f32(const double (&c)[3]) {
  return Vec3{static_cast<f32>(c[0]), static_cast<f32>(c[1]), static_cast<f32>(c[2])};
}

}  // namespace

TEST_CASE("gfx: a neutral record shades nothing, exactly") {
  const u32 n = gfx::k_sward_shade_neutral;
  // Barycentrics that do not sum to 1 in f32, as a pixel's need not.
  const gfx::SwardShade s = gfx::sward_shade_at(n, n, n, Vec3{0.3f, 0.3f, 0.41f}, 1.0f);
  CHECK(s.chlorophyll == 1.0f);
  CHECK(s.age == 0.0f);
  CHECK(s.sky == 1.0f);
  for (const auto& leaf : k_leaves) {
    const Vec3 base = to_f32(leaf);
    const Vec3 same = gfx::sward_shade_albedo(base, s.chlorophyll, s.age);
    CHECK(same.x == base.x);
    CHECK(same.y == base.y);
    CHECK(same.z == base.z);
  }
}

TEST_CASE("gfx: sward_shade_at is the mirror in f32 at the bytes' ends and middle") {
  // A dozen rounded f32 operations over constants rounded once: under 1e-5 relative.
  u32 compared = 0;
  for (const u32 ao : {0u, 89u, 172u, 255u}) {
    for (const u32 hue : {0u, 102u, 128u, 153u, 255u}) {
      for (const u32 age : {0u, 128u, 255u}) {
        for (const f32 distance : {0.5f, 10.5f, 14.0f, 21.0f, 60.0f}) {
          const u32 r = record(ao, hue, age);
          const gfx::SwardShade s =
              gfx::sward_shade_at(r, r, r, k_middle, gfx::sward_shade_weight(21.0f, distance));
          INFO("ao " << ao << ", hue " << hue << ", age " << age << ", distance " << distance);
          for (const auto& leaf : k_leaves) {
            const Vec3 a = gfx::sward_shade_albedo(to_f32(leaf), s.chlorophyll, s.age);
            const f32 got[3] = {a.x, a.y, a.z};
            for (int k = 0; k < 3; ++k) {
              const double want = ref::albedo(k, leaf, hue / 128.0, age / 255.0);
              CHECK(std::abs(static_cast<double>(got[k]) - want) <= 1e-5 * want);
            }
          }
          const double sky = ref::sky(ao / 255.0, static_cast<double>(distance), 10.5, 21.0);
          CHECK(std::abs(static_cast<double>(s.sky) - sky) <= 1e-5);
          compared += 1;
        }
      }
    }
  }
  CHECK(compared == 4u * 5u * 3u * 5u);
}

TEST_CASE("gfx: a dead leaf is one colour whatever the live one's material is") {
  for (const auto& leaf : k_leaves) {
    const Vec3 dead = gfx::sward_shade_albedo(to_f32(leaf), 0.8f, 1.0f);
    CHECK(std::abs(static_cast<double>(dead.x) - ref::senesced(0)) <= 1e-6);
    CHECK(std::abs(static_cast<double>(dead.y) - ref::senesced(1)) <= 1e-6);
    CHECK(std::abs(static_cast<double>(dead.z) - ref::senesced(2)) <= 1e-6);
  }
  // A black material and a leaf with no chlorophyll divide by nothing.
  const Vec3 black = gfx::sward_shade_albedo(Vec3{}, 0.0f, 0.0f);
  CHECK(black.y == 0.0f);
}

TEST_CASE("gfx: a dead leaf transmits less of what it reflects, and a card its leaves' mean") {
  // G312. One leaf, live or dead: its material's share times the factor. A card of a dead share:
  // its mean albedo times its share is the light its leaves, each with its own, send through. The
  // near form and the cards so transmit the same light, which one factor for both would not give:
  // at a quarter dead the default blade's red is 0.963 of a live one's by area and 0.911 by light.
  CHECK(std::abs(ref::dead_transmit() - 0.8516129) <= 1e-7);
  CHECK(gfx::sward_shade_transmit(0.0f) == 1.0f);
  CHECK(std::abs(static_cast<double>(gfx::sward_shade_transmit(1.0f)) - ref::dead_transmit()) <=
        1e-6);
  const double share = 0.8;
  for (const auto& leaf : k_leaves) {
    for (const u32 hue : {102u, 128u, 153u}) {
      const f32 chlorophyll = static_cast<f32>(hue) / 128.0f;
      const Vec3 live = gfx::sward_shade_albedo(to_f32(leaf), chlorophyll, 0.0f);
      const Vec3 same = gfx::sward_shade_transmit_mean(live, 0.0f);
      CHECK(same.x == 1.0f);
      CHECK(same.y == 1.0f);
      CHECK(same.z == 1.0f);
      for (const u32 age : {26u, 64u, 128u, 255u}) {
        INFO("hue " << hue << ", age " << age);
        const f32 dead = static_cast<f32>(age) / 255.0f;
        const Vec3 a = gfx::sward_shade_albedo(to_f32(leaf), chlorophyll, dead);
        const Vec3 t = gfx::sward_shade_transmit_mean(a, dead);
        const double got[3] = {static_cast<double>(a.x) * static_cast<double>(t.x) * share,
                               static_cast<double>(a.y) * static_cast<double>(t.y) * share,
                               static_cast<double>(a.z) * static_cast<double>(t.z) * share};
        for (int k = 0; k < 3; ++k) {
          const double want = ref::transmitted(k, leaf, hue / 128.0, age / 255.0, share);
          CHECK(std::abs(got[k] - want) <= 1e-5 * want);
        }
        // A whole dead surface is one dead leaf, whichever of the two asks.
        if (age == 255u) CHECK(std::abs(t.y - gfx::sward_shade_transmit(1.0f)) <= 1e-6f);
      }
    }
  }
}

TEST_CASE("gfx: a sward's shade is interpolated between its corners") {
  const gfx::SwardShade s = gfx::sward_shade_at(record(89, 102, 0), record(89, 102, 0),
                                                record(255, 153, 0), k_middle, 1.0f);
  CHECK(std::abs(static_cast<double>(s.sky) - (89.0 + 255.0) / 510.0) <= 1e-5);
  CHECK(std::abs(static_cast<double>(s.chlorophyll) - 127.5 / 128.0) <= 1e-5);
}

TEST_CASE("gfx: the sward's occlusion is gone where the hand-off starts, and its tones are not") {
  CHECK(gfx::sward_shade_weight(21.0f, 0.0f) == 1.0f);
  CHECK(gfx::sward_shade_weight(21.0f, 10.4f) == 1.0f);
  CHECK(std::abs(gfx::sward_shade_weight(21.0f, 15.75f) - 0.5f) <= 1e-5f);
  CHECK(gfx::sward_shade_weight(21.0f, 21.0f) == 0.0f);
  CHECK(gfx::sward_shade_weight(0.0f, 0.0f) == 0.0f);  // a band that starts at the eye
  const u32 straw = record(89, 128, 255);
  const gfx::SwardShade far =
      gfx::sward_shade_at(straw, straw, straw, k_middle, gfx::sward_shade_weight(21.0f, 40.0f));
  CHECK(far.sky == 1.0f);
  CHECK(far.age == 1.0f);
}

TEST_CASE("gfx: the occlusion's fade ends where the instance's own hand-off starts") {
  const u32 fade = gfx::pack_sward_shade_fade(21.0f);
  CHECK(fade == 2100u);
  gfx::InstanceDesc instance{};
  // No role: the constant's, and so with a density share, which such an instance may carry alone.
  CHECK(gfx::sward_shade_end_m(instance, fade) == 21.0f);
  const u32 own = gfx::with_handoff_thinning(gfx::pack_handoff_band(5.0f, 9.0f), 12u);
  gfx::set_instance_handoff(instance, 0u, own, 0u);
  CHECK(gfx::sward_shade_end_m(instance, fade) == 21.0f);
  // Either form of a hand-off: its own band's start, whatever the constant says.
  for (const u32 role : {gfx::k_instance_handoff_near, gfx::k_instance_handoff_far}) {
    gfx::set_instance_handoff(instance, role, own, 0u);
    CHECK(gfx::sward_shade_end_m(instance, fade) == 5.0f);
  }
  // The default band's start is the constant's to the bit, so the two agree in a default session.
  gfx::set_instance_handoff(instance, gfx::k_instance_handoff_near,
                            gfx::pack_handoff_band(21.0f, 29.0f), 0u);
  CHECK(gfx::sward_shade_end_m(instance, fade) == gfx::sward_shade_fade_end(fade));
  // The word is never 0, which is the pipeline without the read.
  CHECK(gfx::pack_sward_shade_fade(0.0f) == 1u);
  CHECK(gfx::pack_sward_shade_fade(-5.0f) == 1u);
  CHECK(gfx::pack_sward_shade_fade(1.0e6f) == 65535u);
}

TEST_CASE("gfx: the cooked occlusion is the thinnest sward canopy's share of the sky") {
  // The cook's byte is 89 + 166 arc. A canopy of leaf area 1.5, the least the sward's forms carry,
  // leaves 0.353 of a uniform sky at its root (erect leaves, chi 0.5) and the byte says 0.349. Half
  // way up the byte is lighter than the law, 0.675 against 0.561, and a denser canopy is darker
  // than the byte at every depth: the reading darkens no sward by more than its own canopy would,
  // but for 0.004 at the thinnest one's root.
  CHECK(std::abs(89.0 / 255.0 - ref::diffuse_share(1.5, 0.5, 1.0)) <= 0.01);
  CHECK(std::abs(ref::diffuse_share(1.5, 0.5, 0.5) - 0.561) <= 0.001);
  for (const double lai : {2.0, 2.5, 4.0}) {
    for (const double above : {0.25, 0.5, 0.75, 1.0}) {
      INFO("leaf area " << lai << ", above " << above);
      const double stored = (89.0 + 166.0 * (1.0 - above)) / 255.0;
      const bool lighter = stored >= ref::diffuse_share(lai, 0.5, above);
      CHECK(lighter);
    }
  }
}

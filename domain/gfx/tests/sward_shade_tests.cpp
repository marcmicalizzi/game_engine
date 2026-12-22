// The sward vertex's own shade (G245; docs/experiments/grass-kinds.md, "The vertex's own shade"),
// with no device: the f32 form the shader runs (gfx::sward_shade_at, shaders/sward_shade.slang
// operation for operation) against the double-precision mirror at the bytes' ends and middle, the
// neutral record, the fade, and the cooked occlusion against a canopy's own.
#include "sward_shade_reference.h"

#include <domain/gfx/sward_shade.h>

#include <doctest/doctest.h>

#include <cmath>
#include <initializer_list>

using namespace engine;
namespace ref = engine::gfx::sward_shade_reference;

namespace {

u32 record(u32 ao, u32 hue, u32 age) { return ao | (128u << 8) | (hue << 16) | (age << 24); }

constexpr Vec3 k_middle{0.25f, 0.25f, 0.5f};  // sums to 1 exactly in f32

}  // namespace

TEST_CASE("gfx: a neutral record shades nothing, exactly") {
  const u32 n = gfx::k_sward_shade_neutral;
  const u32 fade = gfx::pack_sward_shade_fade(21.0f);
  // Barycentrics that do not sum to 1 in f32, as a pixel's need not.
  const gfx::SwardShade s = gfx::sward_shade_at(n, n, n, Vec3{0.3f, 0.3f, 0.41f}, fade, 1.0f);
  CHECK(s.tone.x == 1.0f);
  CHECK(s.tone.y == 1.0f);
  CHECK(s.tone.z == 1.0f);
  CHECK(s.sky == 1.0f);
}

TEST_CASE("gfx: sward_shade_at is the mirror in f32 at the bytes' ends and middle") {
  // A dozen rounded f32 operations over constants rounded once: under 1e-5 relative.
  const u32 fade = gfx::pack_sward_shade_fade(21.0f);
  u32 compared = 0;
  for (const u32 ao : {0u, 89u, 172u, 255u}) {
    for (const u32 hue : {0u, 102u, 128u, 153u, 255u}) {
      for (const u32 age : {0u, 128u, 255u}) {
        for (const f32 distance : {0.5f, 10.5f, 14.0f, 21.0f, 60.0f}) {
          const u32 r = record(ao, hue, age);
          const gfx::SwardShade s = gfx::sward_shade_at(r, r, r, k_middle, fade, distance);
          INFO("ao " << ao << ", hue " << hue << ", age " << age << ", distance " << distance);
          const f32 got[3] = {s.tone.x, s.tone.y, s.tone.z};
          for (int k = 0; k < 3; ++k) {
            const double want = ref::tone(k, hue / 128.0, age / 255.0);
            CHECK(std::abs(static_cast<double>(got[k]) - want) <= 1e-5 * want);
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

TEST_CASE("gfx: a sward's shade is interpolated between its corners") {
  const u32 fade = gfx::pack_sward_shade_fade(21.0f);
  const gfx::SwardShade s = gfx::sward_shade_at(record(89, 102, 0), record(89, 102, 0),
                                                record(255, 153, 0), k_middle, fade, 1.0f);
  CHECK(std::abs(static_cast<double>(s.sky) - (89.0 + 255.0) / 510.0) <= 1e-5);
  CHECK(std::abs(static_cast<double>(s.tone.y) - ref::tone(1, 127.5 / 128.0, 0.0)) <= 1e-5);
}

TEST_CASE("gfx: the sward's occlusion is gone where the hand-off starts, and its tones are not") {
  const u32 fade = gfx::pack_sward_shade_fade(21.0f);
  CHECK(fade == (105u | (210u << 16)));
  CHECK(gfx::sward_shade_weight(fade, 0.0f) == 1.0f);
  CHECK(gfx::sward_shade_weight(fade, 10.4f) == 1.0f);
  CHECK(std::abs(gfx::sward_shade_weight(fade, 15.75f) - 0.5f) <= 1e-5f);
  CHECK(gfx::sward_shade_weight(fade, 21.01f) == 0.0f);
  const u32 straw = record(89, 128, 255);
  const gfx::SwardShade far = gfx::sward_shade_at(straw, straw, straw, k_middle, fade, 40.0f);
  CHECK(far.sky == 1.0f);
  const bool straw_kept = far.tone.x > 4.0f;
  CHECK(straw_kept);
  // The word is never 0, which is the pipeline without the read.
  CHECK(gfx::pack_sward_shade_fade(0.0f) != 0u);
  CHECK(gfx::pack_sward_shade_fade(-5.0f) != 0u);
  CHECK((gfx::pack_sward_shade_fade(1.0e6f) >> 16) == 65535u);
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

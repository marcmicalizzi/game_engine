// What decides, before any frame, which materials and which pipelines reflect (roadmap R253, R71;
// docs/subsystems/renderer.md, "Reflections on smooth surfaces"): the least an image can give,
// found from a decoded image and from a built one, and `renderer.reflect.cut_m`'s word on the
// resolve's pipelines. No case opens a device.
#include <core/containers/vector.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/reflect_cut.h>
#include <domain/gfx/visibility_resolve.h>
#include <domain/texture/texture_build.h>
#include <domain/texture/texture_file.h>
#include <foundation/image/decode.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/scene_pipeline_list.h>
#include <systems/renderer/surface_reflect.h>

#include <doctest/doctest.h>

#include <string>

namespace engine::renderer::detail {
// gpu_scene_textures.cpp's, declared here as gpu_scene.cpp declares them.
bool built_texture_least_of(const texture::TextureData& t, Vec4& least, Vector<u8>& rgba);
bool decoded_texture_least_of(const image::Image& decoded, bool srgb, Vec4& least);
}  // namespace engine::renderer::detail

using namespace engine;
using namespace engine::renderer;
// By a name of its own: `detail` alone is `engine::detail` as well under the two directives.
namespace load = engine::renderer::detail;

namespace {

// A `width` x `height` RGBA image whose texel (x, y) is `texel(x, y, rgba)`.
template <typename Texel>
image::Image image_of(u32 width, u32 height, Texel&& texel) {
  image::Image out;
  out.width = width;
  out.height = height;
  out.channels = 4;
  out.pixels.resize(width * height * 4u);
  for (u32 y = 0; y < height; ++y)
    for (u32 x = 0; x < width; ++x)
      texel(x, y, &out.pixels[(y * width + x) * 4u]);
  return out;
}

void fill(u8* rgba, u32 r, u32 g, u32 b, u32 a) {
  rgba[0] = static_cast<u8>(r);
  rgba[1] = static_cast<u8>(g);
  rgba[2] = static_cast<u8>(b);
  rgba[3] = static_cast<u8>(a);
}

f32 unit(u32 code) { return static_cast<f32>(code) / 255.0f; }

// The value `id` has in `spec`, or `~0u` where it is not set.
u32 spec_value(const gfx::Specialization& spec, u32 id) {
  for (u32 i = 0; i < spec.count; ++i)
    if (spec.ids[i] == id) return spec.values[i];
  return ~0u;
}

}  // namespace

TEST_CASE("surface reflect: the least of a decoded image is its cells' least mean") {
  Vec4 least{};
  // One value everywhere is that value, in every channel.
  const image::Image flat =
      image_of(64, 64, [](u32, u32, u8* t) { fill(t, 200, 15, 3, 255); });
  REQUIRE(load::decoded_texture_least_of(flat, false, least));
  CHECK(least.x == unit(200));
  CHECK(least.y == unit(15));
  CHECK(least.z == unit(3));
  CHECK(least.w == unit(255));

  // Panes between rough mullions, eight texels each: the panes', and each channel on its own (the
  // red's least stands where the green's greatest does).
  const image::Image stripes = image_of(64, 64, [](u32 x, u32, u8* t) {
    const bool pane = (x / 8u) % 2u == 0u;
    fill(t, pane ? 240u : 10u, pane ? 15u : 204u, 0, 255);
  });
  REQUIRE(load::decoded_texture_least_of(stripes, false, least));
  CHECK(least.x == unit(10));
  CHECK(least.y == unit(15));

  // A speckle is averaged away: in a 128 x 128 image a cell is 4 x 4 texels, and one texel of 0 in
  // each leaves the mean of fifteen of 204 and it, 191.25, which rounds to 191.
  const image::Image speckle = image_of(128, 128, [](u32 x, u32 y, u8* t) {
    fill(t, 0, x % 4u == 1u && y % 4u == 2u ? 0u : 204u, 0, 255);
  });
  REQUIRE(load::decoded_texture_least_of(speckle, false, least));
  CHECK(least.y == unit(191));
  // And a smooth patch as wide as one cell is not: the least is the patch's.
  const image::Image patch = image_of(128, 128, [](u32 x, u32 y, u8* t) {
    fill(t, 0, x / 4u == 7u && y / 4u == 30u ? 15u : 204u, 0, 255);
  });
  REQUIRE(load::decoded_texture_least_of(patch, false, least));
  CHECK(least.y == unit(15));
}

TEST_CASE("surface reflect: a decoded image's least in linear light, at any size, or none") {
  Vec4 least{};
  // An sRGB image's colours are read in linear light and its alpha is not.
  const image::Image grey =
      image_of(32, 32, [](u32, u32, u8* t) { fill(t, 128, 128, 128, 128); });
  REQUIRE(load::decoded_texture_least_of(grey, true, least));
  CHECK(least.x == texture::srgb8_to_linear(128));
  CHECK(least.y == least.x);
  CHECK(least.z == least.x);
  CHECK(least.w == unit(128));
  CHECK(least.x < least.w);

  // Under 32 texels a side a cell is a texel, and the last row and column of a size that is no
  // multiple of a cell are read: the one dark texel in the far corner is found.
  for (const u32 side : {1u, 2u, 7u, 31u, 33u, 63u, 65u}) {
    CAPTURE(side);
    const image::Image corner = image_of(side, side, [&](u32 x, u32 y, u8* t) {
      fill(t, 0, x + 1u == side && y + 1u == side ? 15u : 204u, 0, 255);
    });
    REQUIRE(load::decoded_texture_least_of(corner, false, least));
    // 65 texels make cells of two, and the far corner's cell is cut to the one texel left.
    CHECK(least.y == unit(15));
  }
  // Not square: 96 x 8 is cells of three texels by one.
  const image::Image wide = image_of(96, 8, [](u32 x, u32 y, u8* t) {
    fill(t, 0, x / 3u == 5u && y == 6u ? 15u : 204u, 0, 255);
  });
  REQUIRE(load::decoded_texture_least_of(wide, false, least));
  CHECK(least.y == unit(15));

  // Nothing to read, or fewer bytes than the size says: no answer, and nothing past the end read.
  CHECK_FALSE(load::decoded_texture_least_of(image::Image{}, false, least));
  image::Image cut_short = image_of(16, 16, [](u32, u32, u8* t) { fill(t, 1, 1, 1, 1); });
  cut_short.pixels.resize(cut_short.pixels.size() - 1u);
  CHECK_FALSE(load::decoded_texture_least_of(cut_short, false, least));
}

TEST_CASE("surface reflect: a built image's least is read at its first level of 1,024 texels") {
  // Two levels by hand, uncompressed: 64 x 64 at 15 and 32 x 32 at 204. The second is the first of
  // at most 1,024 texels, so it is the one read.
  texture::TextureData built;
  built.width = 64;
  built.height = 64;
  built.levels.push_back(texture::TextureFileLevel{64, 64, 0, 64 * 64 * 4});
  built.levels.push_back(texture::TextureFileLevel{32, 32, 64 * 64 * 4, 32 * 32 * 4});
  built.data.resize(64 * 64 * 4 + 32 * 32 * 4, u8{204});
  for (u32 i = 0; i < 64u * 64u * 4u; ++i)
    built.data[i] = 15;
  Vec4 least{};
  Vector<u8> texels;  // one for every read, as the scene keeps one (W385): none leaves a trace
  REQUIRE(load::built_texture_least_of(built, least, texels));
  CHECK(least.y == unit(204));
  // One chain of nothing but larger levels is read at its last.
  built.levels.resize(1);
  REQUIRE(load::built_texture_least_of(built, least, texels));
  CHECK(least.y == unit(15));
  // No level: no answer, and the material's bound is then the unknown one, which flags.
  built.levels.clear();
  CHECK_FALSE(load::built_texture_least_of(built, least, texels));
}

// The words a pipeline is given, which is all a case with no device can see: what the driver makes
// of the same words over the new SPIR-V is read from its pipeline statistics, not here.
TEST_CASE("reflect cut: the switch is off, and gives no pipeline a word while it is off") {
  struct Reset {
    ~Reset() { (void)tunables::apply_overrides("renderer.reflect.cut_m=0"); }
  } reset;
  CHECK(surface_reflect_cut_m() == 0u);  // the default
  ScenePipelineFacts facts;
  facts.reflect = true;
  const ResolvePipelineChoice off = resolve_pipeline_choice(facts, true, 0);
  CHECK(spec_value(off.specialization, gfx::k_spec_scene_reflect) == 1u);
  CHECK(spec_value(off.specialization, gfx::k_spec_reflect_cut) == ~0u);

  REQUIRE(tunables::apply_overrides("renderer.reflect.cut_m=100"));
  CHECK(surface_reflect_cut_m() == 100u);
  const ResolvePipelineChoice on = resolve_pipeline_choice(facts, true, 0);
  CHECK(spec_value(on.specialization, gfx::k_spec_reflect_cut) == 100u);
  CHECK(on.specialization.count == off.specialization.count + 1u);
  CHECK(std::string(on.module) == std::string(off.module));  // one SPIR-V, folded by the driver
  // Every other word is the one it was.
  for (u32 i = 0; i < off.specialization.count; ++i) {
    CHECK(spec_value(on.specialization, off.specialization.ids[i]) ==
          off.specialization.values[i]);
  }
  // Untraced, or a scene with no smooth material: no ray to cut, and no word.
  const ResolvePipelineChoice untraced = resolve_pipeline_choice(facts, false, 0);
  CHECK(spec_value(untraced.specialization, gfx::k_spec_reflect_cut) == ~0u);
  const ResolvePipelineChoice rough = resolve_pipeline_choice(ScenePipelineFacts{}, true, 0);
  CHECK(spec_value(rough.specialization, gfx::k_spec_reflect_cut) == ~0u);
  // The class fold sets it by the same call.
  gfx::Specialization spec;
  surface_reflect_cut_specialize(spec, false);
  CHECK(spec.count == 0u);
  surface_reflect_cut_specialize(spec, true);
  CHECK(spec.count == 1u);
  CHECK(spec_value(spec, gfx::k_spec_reflect_cut) == 100u);
  // Back at 0, the words are the ones before.
  REQUIRE(tunables::apply_overrides("renderer.reflect.cut_m=0"));
  const ResolvePipelineChoice back = resolve_pipeline_choice(facts, true, 0);
  CHECK(back.specialization.count == off.specialization.count);
  CHECK(spec_value(back.specialization, gfx::k_spec_reflect_cut) == ~0u);
}

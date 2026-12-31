// A lamp's picture (lamp_picture.h; renderer.md, "A lamp's picture"; roadmap R459): the block read
// and each refusal by its field; the record at the world's clock and the light's word that finds it;
// a lamp with none the light it was and no pipeline given the constant; the pattern's filter on the
// CPU reference against a sum over its window; and on a GPU a lamp with bars that have moved, and
// one with an image, on a floor held to the BSDF's CPU reference (brdf_reference.h's
// `picture_attenuation`) under traced shadows and the maps, and the reference path tracer held to
// the same. Every image here is written by the case.

#include "test_device.h"

#include <core/math/world.h>
#include <domain/gfx/device.h>
#include <domain/gfx/lamp_picture.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/image/png.h>
#include <foundation/io/vfs.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/early_pipelines.h>
#include <systems/renderer/fire.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/lamp_picture.h>
#include <systems/renderer/lighting.h>
#include <systems/renderer/reference.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_pipeline_descs.h>
#include <systems/renderer/scene_pipeline_list.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <bit>
#include <brdf_reference.h>
#include <cmath>
#include <cstring>
#include <span>
#include <string>
#include <string_view>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr f64 k_pi_d = 3.14159265358979323846;

std::string scene_json(const std::string& lamps) {
  return R"({"format":"engine.scene.v1","name":"pictures","terrain":{"size":17,"extent":16,"seed":1},
      "lamps":[)" +
         lamps + "]}";
}

// The slide the image cases throw: four texels a side, every one another colour, so a picture
// thrown mirrored, turned or upside down is another picture.
constexpr u32 k_side = 4;
void slide_texels(u8 (&out)[k_side * k_side * 4]) {
  for (u32 y = 0; y < k_side; ++y) {
    for (u32 x = 0; x < k_side; ++x) {
      u8* t = out + (y * k_side + x) * 4;
      t[0] = static_cast<u8>(40u + 70u * x);
      t[1] = static_cast<u8>(40u + 70u * y);
      t[2] = static_cast<u8>((x + y) % 2u == 0u ? 230u : 60u);
      t[3] = 255u;
    }
  }
}
bool write_slide(const std::string& path) {
  u8 texels[k_side * k_side * 4];
  slide_texels(texels);
  return image::write_png(path, k_side, k_side, 4, std::span<const u8>(texels, sizeof(texels))) ==
         io::Status::Ok;
}

// The lamps of the device cases: 3 m over the floor, straight down, a 40-degree cone.
std::string lamp_over_floor(const std::string& picture) {
  return R"({"name":"slide","position":[0,3,0],"direction":[0,-1,0],"intensity":5,"reach_m":12,
      "inner_cone_deg":38,"outer_cone_deg":40)" +
         picture + "}";
}

bool read_lamps(const test::TempDir& dir, const std::string& lamps, SceneDesc& desc,
                std::string& error) {
  const std::string path = dir.file("pictures.json");
  const std::string text = scene_json(lamps);
  if (io::write_file(path, text) != io::Status::Ok) {
    error = "the case could not write its scene";
    return false;
  }
  return read_scene_file(path, desc, error);
}

u32 constant_of(const gfx::Specialization& spec, u32 id) {
  for (u32 i = 0; i < spec.count; ++i)
    if (spec.ids[i] == id) return spec.values[i];
  return ~0u;  // not given
}

}  // namespace

TEST_CASE("lamp picture: the block is read, one image once, and a refusal names its field") {
  const test::TempDir tmp("renderer_lamp_picture_read");
  REQUIRE(tmp.ok());
  REQUIRE(write_slide(tmp.file("slide.png")));
  REQUIRE(io::write_file(tmp.file("words.png"), std::string("not an image")) == io::Status::Ok);
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(
      read_lamps(tmp,
                 R"({"name":"a","position":[0,8,0],"direction":[0,-1,0],
          "picture":{"pattern":"Bars","period":0.25,"open":0.4,"drift":[0.1,0]}},
       {"name":"b","position":[9,8,0],"direction":[0,-1,0],"picture":{"image":"slide.png"}},
       {"name":"c","position":[18,8,0],"direction":[1,0,0],"outer_cone_deg":30,
          "picture":{"image":"slide.png","half_angle_deg":20}},
       {"name":"d","position":[27,8,0],"direction":[0,-1,0]},
       {"name":"e","position":[36,8,0],"direction":[0,-1,0],
          "picture":{"image":"slide.png","repeat":true,"drift":[0,0.5]}})",
                 desc, error),
      error);
  REQUIRE(desc.lamps.size() == 5);
  REQUIRE(desc.lamp_pictures.size() == 4);
  // One image, whichever lamps name it; tiled it is another, being filtered another way at its edge.
  REQUIRE(desc.lamp_slides.size() == 2);
  CHECK(desc.lamp_slides[0].width == k_side);
  CHECK(desc.lamp_slides[0].height == k_side);
  CHECK_FALSE(desc.lamp_slides[0].repeat);
  CHECK(desc.lamp_slides[1].repeat);
  CHECK(desc.lamps[0].picture == 1u);
  CHECK(desc.lamps[1].picture == 2u);
  CHECK(desc.lamps[2].picture == 3u);
  CHECK(desc.lamps[3].picture == 0u);  // names none: R239's lamp
  CHECK(desc.lamps[3].picture_u == Vec3{});
  CHECK(desc.lamps[4].picture == 4u);
  const LampPictureDesc& bars = desc.lamp_pictures[0];
  CHECK(bars.kind == gfx::k_lamp_picture_bars);
  CHECK(bars.period == 0.25f);
  CHECK(bars.open == 0.4f);
  CHECK(bars.drift.x == 0.1f);
  CHECK(desc.lamp_pictures[1].kind == gfx::k_lamp_picture_image);
  CHECK(desc.lamp_pictures[2].slide == desc.lamp_pictures[1].slide);
  CHECK(desc.lamp_pictures[3].slide == 1u);
  CHECK(desc.lamp_pictures[3].kind == (gfx::k_lamp_picture_image | gfx::k_lamp_picture_repeat));
  // The width reaches the named angle.
  const f64 reaches = static_cast<f64>(desc.lamp_pictures[2].widths_a_slope) *
                      std::tan(20.0 * k_pi_d / 180.0);
  CHECK(reaches == doctest::Approx(0.5).epsilon(1e-6));
  // Unnamed, the width is the frame's +x for a lamp straight down and level for one that is not.
  CHECK(desc.lamps[0].picture_u.x == doctest::Approx(1.0));
  CHECK(desc.lamps[2].picture_u.y == 0.0f);
  CHECK(std::fabs(desc.lamps[2].picture_u.z) == doctest::Approx(1.0));

  const auto refused = [&](const std::string& lamp, const char* phrase) {
    SceneDesc bad;
    std::string why;
    const bool read = read_lamps(tmp, lamp, bad, why);
    CHECK_FALSE(read);
    MESSAGE(why);
    CHECK_MESSAGE(why.find(phrase) != std::string::npos, std::string(phrase));
  };
  const auto down = [](const char* picture) {
    return std::string(R"({"name":"x","position":[0,8,0],"direction":[0,-1,0],"picture":)") +
           picture + "}";
  };
  // An image it cannot read: not there, no image, and (at the load, below) one cut short.
  refused(down(R"({"image":"absent.png"})"), "picture.image");
  refused(down(R"({"image":"words.png"})"), "picture.image");
  refused(down(R"({})"), "picture.image");
  refused(down(R"({"image":"slide.png","pattern":"Bars"})"), "picture.image");
  refused(R"({"name":"x","position":[0,8,0],"picture":{"pattern":"Bars"}})", "picture.pattern");
  refused(down(R"({"pattern":"Bars","period":0})"), "picture.period");
  refused(down(R"({"pattern":"Bars","open":0})"), "picture.open");
  refused(down(R"({"pattern":"Bars","open":1.5})"), "picture.open");
  refused(down(R"({"image":"slide.png","period":0.5})"), "picture.period");
  refused(down(R"({"pattern":"Grid","repeat":true})"), "picture.repeat");
  refused(down(R"({"image":"slide.png","drift":[1,0]})"), "picture.drift");
  refused(down(R"({"pattern":"Bars","drift":[1000,0]})"), "picture.drift");
  refused(down(R"({"pattern":"Bars","half_angle_deg":85})"), "picture.half_angle_deg");
  // An angle under the narrowest a picture is thrown over, named or the cone's.
  refused(down(R"({"pattern":"Bars","half_angle_deg":0.01})"), "picture.half_angle_deg");
  refused(R"({"name":"x","position":[0,8,0],"direction":[0,-1,0],"outer_cone_deg":0.01,
      "picture":{"pattern":"Bars"}})",
          "picture.half_angle_deg");
  refused(down(R"({"pattern":"Bars","u_axis":[1,0.1,0]})"), "picture.u_axis");

  // **An image that declares a content class is refused**, and so is one whose sidecar cannot be
  // read; one that declares every category `none` is an image like another. The image is this
  // case's sixteen squares whatever its sidecar says of it.
  REQUIRE(write_slide(tmp.file("tagged.png")));
  const std::string sidecar = tmp.file("tagged.provenance.json");
  const std::string tagged = down(R"({"image":"tagged.png"})");
  REQUIRE(io::write_file(sidecar, std::string(R"({"content_classes":{"violence":"mild"}})")) ==
          io::Status::Ok);
  refused(tagged, "content class");
  REQUIRE(io::write_file(sidecar, std::string(R"({"content_classes":{"fixture_glow":"dim"}})")) ==
          io::Status::Ok);  // a category nobody defines
  refused(tagged, "content class");
  REQUIRE(io::write_file(sidecar, std::string(R"({"content_classes":{"violence":"none"}})")) ==
          io::Status::Ok);
  SceneDesc clear;
  CHECK_MESSAGE(read_lamps(tmp, tagged, clear, error), error);
  CHECK(clear.lamp_slides.size() == 1);
}

TEST_CASE("lamp picture: an image is built as a chain, and one cut short is refused by its field") {
  const test::TempDir tmp("renderer_lamp_picture_build");
  REQUIRE(tmp.ok());
  REQUIRE(write_slide(tmp.file("slide.png")));
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(read_lamps(tmp, lamp_over_floor(R"(,"picture":{"image":"slide.png"})"), desc,
                             error),
                  error);
  REQUIRE(desc.lamp_slides.size() == 1);
  LampSlide& slide = desc.lamp_slides[0];
  REQUIRE_MESSAGE(build_lamp_slide(slide, std::string(), false, &error), error);
  REQUIRE(slide.texture.levels.size() == 3);  // 4, 2 and 1 texels a side
  u8 texels[k_side * k_side * 4];
  slide_texels(texels);
  const std::span<const u8> top = slide.texture.level_bytes(0);
  REQUIRE(top.size() == sizeof(texels));
  CHECK(std::memcmp(top.data(), texels, sizeof(texels)) == 0);  // its own bytes, uncompressed
  CHECK(slide.encoded.empty());

  // The header reads and the picture does not: refused where it is decoded, by the same field.
  std::string whole;
  REQUIRE(io::read_file(tmp.file("slide.png"), whole) == io::Status::Ok);
  REQUIRE(whole.size() > 60);
  const std::string cut = whole.substr(0, 45);  // the signature, the header and no pixel
  REQUIRE(io::write_file(tmp.file("slide.png"), cut) == io::Status::Ok);
  SceneDesc shorter;
  if (!read_lamps(tmp, lamp_over_floor(R"(,"picture":{"image":"slide.png"})"), shorter, error)) {
    MESSAGE("refused as the scene is read: " << error);
    CHECK(error.find("picture.image") != std::string::npos);
    return;
  }
  REQUIRE(shorter.lamp_slides.size() == 1);
  error.clear();
  CHECK_FALSE(build_lamp_slide(shorter.lamp_slides[0], std::string(), false, &error));
  MESSAGE(error);
  CHECK(error.find("picture.image") != std::string::npos);
  CHECK(error.find("slide.png") != std::string::npos);
}

TEST_CASE("lamp picture: the record moves with the world's clock, and one clock gives one record") {
  LampPictureDesc bars;
  bars.kind = gfx::k_lamp_picture_bars;
  bars.widths_a_slope = 0.75f;
  bars.period = 0.25f;
  bars.open = 0.5f;
  bars.drift = Vec2{0.1f, 0.0f};
  const Vec3 ahead{1.0f, 0.0f, 0.0f};
  const Vec3 level{0.0f, 0.0f, 1.0f};
  const gfx::LampPicture still = lamp_picture_record(bars, 1.0, ahead, level, LampSlideSlots{}, 0.0);
  CHECK(still.scale.x == 4.0f);  // four periods a width
  CHECK(still.scale.y == 4.0f);
  CHECK(still.offset.x == 0.0f);
  CHECK(still.v_axis == Vec3{0.0f, -1.0f, 0.0f});  // down the picture is down
  CHECK(still.widths_a_slope == 0.75f);
  const gfx::LampPicture moved =
      lamp_picture_record(bars, 1.0, ahead, level, LampSlideSlots{}, 0.75);
  CHECK(moved.offset.x == doctest::Approx(0.3).epsilon(1e-6));  // 0.075 widths, four periods each
  CHECK(moved.offset.y == 0.0f);
  // Ten years and 126 million periods in, the phase is still read to a millionth of one: it is
  // reduced before it is a float, whose step there would be eight whole periods.
  const f64 years = 315360000.0;
  const gfx::LampPicture late =
      lamp_picture_record(bars, 1.0, ahead, level, LampSlideSlots{}, years + 0.75);
  const f64 drifted = static_cast<f64>(0.1f) * (years + 0.75) * 4.0;  // the f32's own tenth
  CHECK(late.offset.x == doctest::Approx(drifted - std::floor(drifted)).epsilon(1e-6));
  CHECK(late.offset.x >= 0.0f);
  CHECK(late.offset.x < 1.0f);
  const gfx::LampPicture again =
      lamp_picture_record(bars, 1.0, ahead, level, LampSlideSlots{}, years + 0.75);
  CHECK(std::memcmp(&late, &again, sizeof(late)) == 0);

  // An image keeps its texels square: twice as wide as it is high, its height is half its width.
  LampPictureDesc image;
  image.kind = gfx::k_lamp_picture_image;
  const gfx::LampPicture wide =
      lamp_picture_record(image, 2.0, ahead, level, LampSlideSlots{11u, 3u}, 0.0);
  CHECK(wide.scale.x == 1.0f);
  CHECK(wide.scale.y == 2.0f);
  CHECK(wide.image == 11u);
  CHECK(wide.sampler_slot == 3u);

  // The light's word: a float a spot's readers read as a spot, and the distance back out of it.
  CHECK(gfx::lamp_picture_steps(gfx::k_light_spot) == 0u);
  CHECK(gfx::lamp_picture_steps(gfx::k_light_directional) == 0u);
  CHECK(gfx::lamp_picture_steps(0.0f) == 0u);
  for (const u32 steps : {1u, 2u, 500u, 65535u, gfx::k_lamp_picture_max_steps}) {
    CAPTURE(steps);
    const f32 word = gfx::lamp_picture_word(steps);
    CHECK(word > gfx::k_light_spot);
    CHECK(word < 1.5f);
    CHECK(gfx::lamp_picture_steps(word) == steps);
  }
}

TEST_CASE("lamp picture: the light says where its record is, and a lamp with none is as it was") {
  FireDesc plain;
  plain.lamp = true;
  plain.name = "head";
  plain.position = WorldPos{0.0, 8.0, 0.0};
  plain.intensity = 250.0f;
  plain.direction = Vec3{0.0f, -1.0f, 0.0f};
  plain.cos_inner = 0.9f;
  plain.cos_outer = 0.7f;
  plain.radius_m = 0.1f;
  plain.reach_m = 60.0f;
  FireDesc pictured = plain;
  pictured.picture = 1u;
  pictured.picture_u = Vec3{1.0f, 0.0f, 0.0f};
  FireDesc out_of_light = pictured;
  out_of_light.intensity = 0.0f;
  SceneData data;
  data.lamps.push_back(out_of_light);  // takes no place in the array, and no record
  data.lamps.push_back(plain);
  data.lamps.push_back(pictured);
  LampPictureDesc bars;
  bars.period = 0.5f;
  data.lamp_pictures.push_back(bars);
  FireSet set;
  set.reset(data);
  Vector<FrameFire> burnt;
  set.burn_lamps(1.0f, burnt);
  const std::span<const FrameFire> lamps(burnt.data(), burnt.size());
  FrameLighting lighting;
  const u32 first = lighting.light_count;
  const u32 added = add_lamp_lights(lamps, WorldPos{0.0, 0.0, 0.0}, lighting);
  REQUIRE(added == 2u);
  const gfx::ResolveLight before = lighting.lights[first];
  const gfx::ResolveLight before_second = lighting.lights[first + 1];
  gfx::LampPicture records[4];
  const u32 written = write_lamp_pictures(
      lamps, std::span<const LampPictureDesc>(data.lamp_pictures.data(), data.lamp_pictures.size()),
      std::span<const LampSlide>(), std::span<const LampSlideSlots>(), 0.0, first, 100u, lighting,
      std::span<gfx::LampPicture>(records, 4));
  REQUIRE(written == 1u);
  // The plain lamp's light is the same 64 bytes, its word exactly a spot's.
  const gfx::ResolveLight& after = lighting.lights[first];
  CHECK(std::memcmp(&after, &before, sizeof(before)) == 0);
  CHECK(std::bit_cast<u32>(after.direction_type.w) == std::bit_cast<u32>(gfx::k_light_spot));
  // The pictured one differs in that word alone, which counts from itself to its record.
  gfx::ResolveLight marked = lighting.lights[first + 1];
  CHECK(gfx::lamp_picture_steps(marked.direction_type.w) == 100u - (first + 1u));
  marked.direction_type.w = gfx::k_light_spot;
  CHECK(std::memcmp(&marked, &before_second, sizeof(marked)) == 0);
  CHECK(records[0].kind == gfx::k_lamp_picture_bars);
  CHECK(records[0].u_axis == Vec3{1.0f, 0.0f, 0.0f});
  CHECK(records[0].scale.x == 2.0f);
  CHECK(records[1].kind == 0u);
  // No room for a record leaves the lamp without its picture and never pointing past the room.
  FrameLighting full;
  REQUIRE(add_lamp_lights(lamps, WorldPos{0.0, 0.0, 0.0}, full) == 2u);
  CHECK(write_lamp_pictures(
            lamps,
            std::span<const LampPictureDesc>(data.lamp_pictures.data(), data.lamp_pictures.size()),
            std::span<const LampSlide>(), std::span<const LampSlideSlots>(), 0.0, first, 100u, full,
            std::span<gfx::LampPicture>()) == 0u);
  CHECK(std::memcmp(&full.lights[first + 1], &before_second, sizeof(before_second)) == 0);
}

TEST_CASE("lamp picture: a scene with none gives no pipeline the constant") {
  for (const bool shadows : {false, true}) {
    CAPTURE(shadows);
    ScenePipelineFacts facts;
    const ResolvePipelineChoice off = resolve_pipeline_choice(facts, shadows, 0);
    const gfx::Specialization bounce_off = scene_gi_sample_specialization(facts, 0, 0);
    facts.lamp_pictures = true;
    const ResolvePipelineChoice on = resolve_pipeline_choice(facts, shadows, 0);
    const gfx::Specialization bounce_on = scene_gi_sample_specialization(facts, 0, 0);
    CHECK(constant_of(off.specialization, gfx::k_spec_scene_lamp_pictures) == ~0u);
    CHECK(constant_of(bounce_off, gfx::k_spec_scene_lamp_pictures) == ~0u);
    CHECK(constant_of(on.specialization, gfx::k_spec_scene_lamp_pictures) == 1u);
    CHECK(constant_of(bounce_on, gfx::k_spec_scene_lamp_pictures) == 1u);
    // One word more and nothing else moved.
    CHECK(std::string(on.module) == std::string(off.module));
    REQUIRE(on.specialization.count == off.specialization.count + 1u);
    for (u32 i = 0; i < off.specialization.count; ++i) {
      CHECK(constant_of(on.specialization, off.specialization.ids[i]) ==
            off.specialization.values[i]);
    }
    CHECK(bounce_on.count == bounce_off.count + 1u);
  }
  // Said by a pictured lamp the frame will light, of the scene's or a prop's, alike from the
  // description the early compile reads and from the loaded scene; and by nothing else.
  FireDesc plain;
  plain.lamp = true;
  plain.direction = Vec3{0.0f, -1.0f, 0.0f};
  FireDesc pictured = plain;
  pictured.picture = 1u;
  ResolvedSettings resolved;
  resolved.settings.scene_lights = true;
  const gfx::Format format = gfx::Format::R8G8B8A8Unorm;
  SceneDesc desc;
  SceneData data;
  desc.lamps.push_back(plain);
  data.lamps.push_back(plain);
  CHECK_FALSE(scene_light_bits(resolved, desc).pictures);
  CHECK_FALSE(scene_light_bits(resolved, data).pictures);
  CHECK_FALSE(predict_resolve_variant(desc, resolved, format).lamp_pictures);
  desc.lamps.push_back(pictured);
  data.lamps.push_back(pictured);
  CHECK(scene_light_bits(resolved, desc).pictures);
  CHECK(scene_light_bits(resolved, data).pictures);
  CHECK(predict_resolve_variant(desc, resolved, format).lamp_pictures);
  // The diagnostic word is left alone: a picture is no web.
  CHECK(scene_light_bits(resolved, data).webs == 0u);
  SceneData propped;
  SceneProp prop;
  prop.lamp = pictured;
  propped.props.push_back(prop);
  CHECK(scene_light_bits(resolved, propped).pictures);
  resolved.settings.scene_lights = false;
  CHECK_FALSE(scene_light_bits(resolved, data).pictures);
}

// The reference's box filter against the sum it stands for, which is what lets the device cases
// hold the shader to it: a window of every width from a hundredth of a period to forty of them.
TEST_CASE("lamp picture: the pattern's filter is its window's average, at every width") {
  for (const f64 open : {0.1, 0.5, 0.9, 1.0}) {
    for (const f64 w : {0.01, 0.2, 0.7, 1.0, 3.3, 40.0}) {
      for (const f64 x : {-7.3, -0.05, 0.0, 0.31, 0.5, 12.9}) {
        constexpr u32 k_steps = 20000;
        u32 lit = 0;
        for (u32 i = 0; i < k_steps; ++i) {
          const f64 at = x + w * ((static_cast<f64>(i) + 0.5) / k_steps - 0.5);
          lit += at - std::floor(at) < open ? 1u : 0u;
        }
        const f64 summed = static_cast<f64>(lit) / k_steps;
        CAPTURE(open);
        CAPTURE(w);
        CAPTURE(x);
        // A step of the sum is lost at each edge the window holds, two a period and two more.
        const f64 slack = (2.0 * w + 4.0) / k_steps;
        CHECK(std::fabs(brdf_ref::picture_pulse(x, w, open) - summed) <= slack);
      }
    }
  }
}

// ---- on a GPU
// ------------------------------------------------------------------------------------

namespace {

constexpr u32 k_width = 256;
constexpr u32 k_height = 192;
constexpr f64 k_albedo = 0.5;
constexpr f64 k_world_time_s = 0.75;

void put_f32(std::string& bytes, f32 v) {
  char b[4];
  std::memcpy(b, &v, 4);
  bytes.append(b, 4);
}

// A floor, 8 m either side of the origin at y = 0, facing up, grey and fully rough: one quad,
// written as a glTF with its buffer beside it (lamp_web_tests.cpp's).
bool write_floor(const test::TempDir& dir, std::string& gltf_path) {
  std::string bytes;
  const f32 corners[4][2] = {{-8.0f, -8.0f}, {8.0f, -8.0f}, {8.0f, 8.0f}, {-8.0f, 8.0f}};
  for (const auto& c : corners) {
    put_f32(bytes, c[0]);
    put_f32(bytes, 0.0f);
    put_f32(bytes, c[1]);
  }
  for (u32 i = 0; i < 4; ++i) {
    put_f32(bytes, 0.0f);
    put_f32(bytes, 1.0f);
    put_f32(bytes, 0.0f);
  }
  for (u32 i = 0; i < 8; ++i)
    put_f32(bytes, 0.0f);
  for (const u32 i : {0u, 3u, 2u, 0u, 2u, 1u}) {
    char b[4];
    std::memcpy(b, &i, 4);
    bytes.append(b, 4);
  }
  if (io::write_file(dir.file("floor.bin"), bytes) != io::Status::Ok) return false;
  const std::string json =
      R"({"asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0]}],
  "nodes": [{"mesh": 0, "name": "floor"}],
  "meshes": [{"name": "floor", "primitives": [{"attributes": {"POSITION": 0, "NORMAL": 1,
    "TEXCOORD_0": 2}, "indices": 3, "material": 0}]}],
  "materials": [{"name": "grey", "pbrMetallicRoughness": {"baseColorFactor": [0.5, 0.5, 0.5, 1],
    "metallicFactor": 0, "roughnessFactor": 1}}],
  "buffers": [{"byteLength": 152, "uri": "floor.bin"}],
  "bufferViews": [{"buffer": 0, "byteOffset": 0, "byteLength": 48},
    {"buffer": 0, "byteOffset": 48, "byteLength": 48},
    {"buffer": 0, "byteOffset": 96, "byteLength": 32},
    {"buffer": 0, "byteOffset": 128, "byteLength": 24}],
  "accessors": [
    {"bufferView": 0, "componentType": 5126, "count": 4, "type": "VEC3",
     "min": [-8, 0, -8], "max": [8, 0, 8]},
    {"bufferView": 1, "componentType": 5126, "count": 4, "type": "VEC3"},
    {"bufferView": 2, "componentType": 5126, "count": 4, "type": "VEC2"},
    {"bufferView": 3, "componentType": 5125, "count": 6, "type": "SCALAR"}]})";
  gltf_path = dir.file("floor.gltf");
  return io::write_file(gltf_path, json) == io::Status::Ok;
}

bool open_device(gfx::Device& device) {
  std::string error;
  if (!device.create(renderer_test::device_options(), &error) ||
      !device.features().buffer_int64_atomics) {
    MESSAGE("skipped: no device with 64-bit buffer atomics: " << error);
    return false;
  }
  return true;
}

struct PictureRig {
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  std::string error;

  // The floor under the lamps `lamps` holds, with their pictures; null for the floor alone.
  bool build(const gfx::Device& device, const std::string& mesh, ShadowMode shadows,
             const SceneDesc* lamps) {
    SceneDesc desc;
    desc.meshes.push_back(mesh);
    desc.cache = false;
    if (lamps != nullptr) {
      desc.lamps = lamps->lamps;
      desc.lamp_pictures = lamps->lamp_pictures;
      desc.lamp_slides = lamps->lamp_slides;
    }
    if (!load_scene(desc, data, error)) return false;
    RenderSettings settings;
    settings.shadows = shadows;
    settings.lights = false;  // the stand-in's two lights out: the lamp is the only one
    settings.dither = false;
    resolve_settings(settings, device.features(), &data, resolved);
    if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
      error = "unavailable";
      return false;
    }
    if (!scene.create(device, data, resolved, &error)) return false;
    SceneRenderer::Desc rd;
    rd.width = k_width;
    rd.height = k_height;
    rd.color_format = gfx::Format::R16G16B16A16Sfloat;
    rd.display = gfx::DisplayEncoding::Linear;
    return renderer.create(device, scene, resolved, rd, &error);
  }
};

const Vec3 k_eye{0.0f, 9.0f, 7.0f};
const f32 k_fov_y = 70.0f * 3.14159265f / 180.0f;

FrameDesc look() {
  FrameDesc frame;
  frame.camera.position = absolute(WorldPos::origin(), k_eye);
  frame.camera.target = WorldPos{0.0, 0.0, 0.0};
  frame.camera.fov_y = k_fov_y;
  frame.camera.znear = 0.05f;
  frame.world_time_s = k_world_time_s;
  return frame;
}

// Where the ray through (`x`, `y`) in pixels from the picture's corner (row 0 the top) meets the
// floor's plane, as look_at and the projection lay it out.
bool floor_at(f64 x, f64 y, brdf_ref::Dvec3& p) {
  const Vec3 to_target = Vec3{0.0f, 0.0f, 0.0f} - k_eye;
  const Vec3 f = normalize(to_target);
  const Vec3 side = cross(f, Vec3{0.0f, 1.0f, 0.0f});
  const Vec3 s = normalize(side);
  const Vec3 u = cross(s, f);
  const f64 t = std::tan(0.5 * static_cast<f64>(k_fov_y));
  const f64 aspect = static_cast<f64>(k_width) / k_height;
  const f64 xn = (2.0 * x / k_width - 1.0) * t * aspect;
  const f64 yn = (1.0 - 2.0 * y / k_height) * t;
  const brdf_ref::Dvec3 d =
      brdf_ref::dvec3(f) + brdf_ref::dvec3(s) * xn + brdf_ref::dvec3(u) * yn;
  if (!(d.y < -1e-3)) return false;
  const brdf_ref::Dvec3 e = brdf_ref::dvec3(k_eye);
  p = e + d * (-e.y / d.y);
  p.y = 0.0;
  return true;
}

// The two pictures the cases throw, written out by hand from the scenes' own numbers and never read
// back from the record: straight down, the width along +x and down the picture +z, so the top of
// the picture is the side of the floor away from the eye.
brdf_ref::Picture bars_by_hand() {
  brdf_ref::Picture out;
  out.u = brdf_ref::Dvec3{1.0, 0.0, 0.0};
  out.v = brdf_ref::Dvec3{0.0, 0.0, 1.0};
  out.widths_a_slope = 0.5 / std::tan(40.0 * k_pi_d / 180.0);  // the cone's half-angle
  out.scale_x = 4.0;                                           // a period of a quarter
  out.scale_y = 4.0;
  out.offset_x = 0.3;  // a tenth of a width a second for 0.75 s, in periods
  out.open = 0.5;
  return out;
}
brdf_ref::Picture slide_by_hand(const u8 (&texels)[k_side * k_side * 4]) {
  brdf_ref::Picture out = bars_by_hand();
  out.widths_a_slope = 0.5 / std::tan(25.0 * k_pi_d / 180.0);  // the picture's own, in a wider cone
  out.scale_x = 1.0;
  out.scale_y = 1.0;
  out.offset_x = 0.0;
  out.texels = texels;
  out.width = k_side;
  out.height = k_side;
  return out;
}
const char* const k_bars = R"(,"picture":{"pattern":"Bars","period":0.25,"open":0.5,"drift":[0.1,0]})";
const char* const k_slide = R"(,"picture":{"image":"slide.png","half_angle_deg":25})";

// The lamp's light the floor returns at `p` towards the eye, its picture asked over the two steps;
// `through` is the picture's own share, and `plain` the light with no picture.
brdf_ref::Dvec3 floor_light(const FireDesc& lamp, const brdf_ref::Picture& picture,
                            brdf_ref::Dvec3 p, brdf_ref::Dvec3 dp_dx, brdf_ref::Dvec3 dp_dy,
                            brdf_ref::Dvec3& through, brdf_ref::Dvec3& plain) {
  brdf_ref::Surface surface;
  surface.position = p;
  surface.normal = brdf_ref::Dvec3{0.0, 1.0, 0.0};
  const brdf_ref::Dvec3 to_eye = brdf_ref::dvec3(k_eye) - p;
  surface.view = brdf_ref::normalize(to_eye);
  surface.albedo = brdf_ref::splat(k_albedo);
  surface.roughness = 1.0;
  const brdf_ref::Dvec3 at{lamp.position.x, lamp.position.y, lamp.position.z};
  const brdf_ref::Dvec3 to_light = at - p;
  const brdf_ref::Dvec3 l = brdf_ref::normalize(to_light);
  const brdf_ref::Dvec3 axis = brdf_ref::dvec3(lamp.direction);
  const f64 d2 = brdf_ref::dot(to_light, to_light);
  const f64 windowed = brdf_ref::distance_attenuation(d2, static_cast<f64>(lamp.reach_m));
  const f64 coned = brdf_ref::spot_attenuation(-l, axis, static_cast<f64>(lamp.cos_inner),
                                               static_cast<f64>(lamp.cos_outer));
  const brdf_ref::Dvec3 radiance =
      brdf_ref::dvec3(lamp.color) * (static_cast<f64>(lamp.intensity) * windowed * coned);
  through = brdf_ref::picture_attenuation(-to_light, axis, picture, dp_dx, dp_dy);
  plain = brdf_ref::direct(surface, l, radiance);
  return brdf_ref::direct(surface, l, radiance * through);
}

// What was held, so that a case that held nothing fails.
struct Held {
  u32 lit = 0;      // in the cone, the picture letting more than nine tenths of a channel through
  u32 dark = 0;     // in the cone, and nothing let through
  u32 partial = 0;  // between the two
  u32 outside = 0;  // past the cone
  u32 left_out = 0;
  u32 over = 0;  // channels past the allowance: none
  f64 worst = 0.0;
};

// Every floor pixel of `got` (linear light, the lamp's alone, three floats a pixel) against the
// reference, within R86's allowance (2 % and 0.002). `filtered`: the resolve's, asked over the
// pixel's own steps; otherwise the path tracer's, asked at the point, where a pixel within a
// centimetre of a pattern's edge is left out, since the two stand on either side of it.
template <class Got>
Held hold(const Got& got, const FireDesc& lamp, const brdf_ref::Picture& picture, bool filtered) {
  Held held;
  for (u32 py = 0; py < k_height; ++py) {
    for (u32 px = 0; px < k_width; ++px) {
      const f64 cx = px + 0.5;
      const f64 cy = py + 0.5;
      constexpr f64 k_h = 1e-3;
      brdf_ref::Dvec3 p, right, left, below, above;
      const bool seen = floor_at(cx, cy, p) && floor_at(cx + k_h, cy, right) &&
                        floor_at(cx - k_h, cy, left) && floor_at(cx, cy + k_h, below) &&
                        floor_at(cx, cy - k_h, above);
      if (!seen || std::fabs(p.x) > 7.5 || std::fabs(p.z) > 7.5) continue;
      brdf_ref::Dvec3 dp_dx{};
      brdf_ref::Dvec3 dp_dy{};
      if (filtered) {
        dp_dx = (right - left) * (0.5 / k_h);
        dp_dy = (below - above) * (0.5 / k_h);
      }
      brdf_ref::Dvec3 through, plain;
      const brdf_ref::Dvec3 want = floor_light(lamp, picture, p, dp_dx, dp_dy, through, plain);
      if (!filtered && picture.texels == nullptr) {
        brdf_ref::Dvec3 wide, unused;
        (void)floor_light(lamp, picture, p, brdf_ref::Dvec3{0.02, 0.0, 0.0}, brdf_ref::Dvec3{}, wide,
                          unused);
        if (std::fabs(wide.x - through.x) > 1e-9) {
          ++held.left_out;
          continue;
        }
      }
      const f64 wants[3] = {want.x, want.y, want.z};
      for (u32 ch = 0; ch < 3; ++ch) {
        const f64 have = got(px, py, ch);
        const f64 err = std::fabs(have - wants[ch]) / (std::fabs(wants[ch]) * 0.02 + 2e-3);
        held.worst = std::max(held.worst, err);
        if (err <= 1.0) continue;
        if (held.over++ < 20u) {
          MESSAGE("pixel " << px << "," << py << " (" << p.x << ", " << p.z << ") channel " << ch
                           << ": " << have << " against the reference's " << wants[ch]);
        }
      }
      const f64 most = std::max(through.x, std::max(through.y, through.z));
      if (plain.y <= 0.0) {
        ++held.outside;
      } else if (most > 0.9) {
        ++held.lit;
      } else if (most <= 0.0) {
        ++held.dark;
      } else {
        ++held.partial;
      }
    }
  }
  MESSAGE("floor pixels held: " << held.lit << " let through, " << held.partial << " in part, "
                                << held.dark << " dark in the cone, " << held.outside
                                << " past it, " << held.left_out << " left out; the worst at "
                                << held.worst << " of the allowance");
  CHECK(held.over == 0u);
  return held;
}

// One picture on the floor through the resolve. False where the shadows are not available here.
bool picture_on_the_floor(const gfx::Device& device, const test::TempDir& dir, ShadowMode shadows,
                          const char* picture_json, const brdf_ref::Picture& picture, Held& held) {
  std::string floor_gltf;
  REQUIRE(write_floor(dir, floor_gltf));
  SceneDesc lamps;
  std::string error;
  REQUIRE_MESSAGE(read_lamps(dir, lamp_over_floor(picture_json), lamps, error), error);
  REQUIRE(lamps.lamps.size() == 1);
  PictureRig lit;
  if (!lit.build(device, floor_gltf, shadows, &lamps)) {
    REQUIRE_MESSAGE(lit.error == "unavailable", lit.error);
    return false;
  }
  PictureRig dark;
  REQUIRE_MESSAGE(dark.build(device, floor_gltf, shadows, nullptr), dark.error);
  CHECK(lit.renderer.lamp_pictures());
  CHECK_FALSE(dark.renderer.lamp_pictures());
  CaptureChannels channels;
  channels.color = false;
  channels.light = true;
  CapturedFrame a, b, again;
  REQUIRE_MESSAGE(lit.renderer.capture(look(), channels, a, &lit.error), lit.error);
  REQUIRE_MESSAGE(dark.renderer.capture(look(), channels, b, &dark.error), dark.error);
  CHECK(lit.renderer.stats().lamp_lights == 1);
  REQUIRE(a.light.size() == u32{k_width} * k_height * 3);
  REQUIRE(b.light.size() == a.light.size());
  held = hold(
      [&](u32 px, u32 py, u32 ch) {
        const u32 i = (py * k_width + px) * 3 + ch;
        return static_cast<f64>(a.light[i]) - static_cast<f64>(b.light[i]);
      },
      lamps.lamps[0], picture, true);
  // The same hour of the world's clock again: the same bytes.
  REQUIRE_MESSAGE(lit.renderer.capture(look(), channels, again, &lit.error), lit.error);
  REQUIRE(again.light.size() == a.light.size());
  CHECK(std::memcmp(again.light.data(), a.light.data(), size_t{a.light.size()} * sizeof(f32)) == 0);
  return true;
}

void bars_on_the_floor(ShadowMode shadows, const char* name) {
  gfx::Device device;
  if (!open_device(device)) return;
  const test::TempDir dir("renderer_lamp_picture_bars");
  Held held;
  if (!picture_on_the_floor(device, dir, shadows, k_bars, bars_by_hand(), held)) {
    MESSAGE("skipped: " << std::string(name) << " is not available here");
    return;
  }
  // The cone's disc is 2.5 m in radius and about 2,270 pixels, half of it behind the bars and a
  // pixel in eight across an edge.
  CHECK(held.lit > 600);
  CHECK(held.dark > 600);
  CHECK(held.partial > 80);
  CHECK(held.outside > 5000);
}

}  // namespace

TEST_CASE("lamp picture: bars that have moved on a floor are the reference's, rays") {
  bars_on_the_floor(ShadowMode::RayTraced, "rays");
}

TEST_CASE("lamp picture: bars that have moved on a floor are the reference's, maps") {
  bars_on_the_floor(ShadowMode::Cascaded, "maps");
}

TEST_CASE("lamp picture: an image on a floor tints it as the reference's, dark past its border") {
  gfx::Device device;
  if (!open_device(device)) return;
  const test::TempDir dir("renderer_lamp_picture_image");
  REQUIRE(write_slide(dir.file("slide.png")));
  u8 texels[k_side * k_side * 4];
  slide_texels(texels);
  Held held;
  if (!picture_on_the_floor(device, dir, ShadowMode::RayTraced, k_slide, slide_by_hand(texels),
                            held)) {
    MESSAGE("skipped: traced shadows are not available here");
    return;
  }
  // The slide is a square 2.8 m a side, about 890 pixels, in the cone's 2,270.
  CHECK(held.partial + held.lit > 600);
  CHECK(held.dark > 800);
}

TEST_CASE("lamp picture: the reference path tracer throws the same bars and the same image") {
  gfx::Device device;
  if (!open_device(device)) return;
  const test::TempDir dir("renderer_lamp_picture_traced");
  REQUIRE(write_slide(dir.file("slide.png")));
  std::string floor_gltf;
  REQUIRE(write_floor(dir, floor_gltf));
  u8 texels[k_side * k_side * 4];
  slide_texels(texels);
  const auto trace = [&](PictureRig& rig, ReferenceFrame& out) {
    ReferenceRenderer reference;
    REQUIRE_MESSAGE(reference.create(device, rig.scene, rig.renderer, {}, &rig.error), rig.error);
    ReferenceSettings settings;
    settings.spp = 1;
    settings.batch = 1;
    settings.max_bounces = 0;  // the direct light alone
    settings.pixel_center = true;
    settings.one_lamp = false;
    settings.world_time_s = k_world_time_s;
    REQUIRE_MESSAGE(reference.render(look().camera, settings, out, &rig.error), rig.error);
    REQUIRE(out.hdr.size() == u32{k_width} * k_height * 4);
  };
  PictureRig dark;
  if (!dark.build(device, floor_gltf, ShadowMode::RayTraced, nullptr)) {
    REQUIRE_MESSAGE(dark.error == "unavailable", dark.error);
    MESSAGE("skipped: traced shadows are not available here");
    return;
  }
  std::string why;
  if (!reference_available(dark.resolved, device, &why)) {
    MESSAGE("skipped: no reference path tracer here: " << why);
    return;
  }
  ReferenceFrame off;
  trace(dark, off);
  for (const bool image : {false, true}) {
    CAPTURE(image);
    SceneDesc lamps;
    std::string error;
    REQUIRE_MESSAGE(read_lamps(dir, lamp_over_floor(image ? k_slide : k_bars), lamps, error), error);
    PictureRig lit;
    REQUIRE_MESSAGE(lit.build(device, floor_gltf, ShadowMode::RayTraced, &lamps), lit.error);
    ReferenceFrame on;
    trace(lit, on);
    const brdf_ref::Picture picture = image ? slide_by_hand(texels) : bars_by_hand();
    const Held held = hold(
        [&](u32 px, u32 py, u32 ch) {
          const u32 i = (py * k_width + px) * 4 + ch;
          return static_cast<f64>(on.hdr[i]) - static_cast<f64>(off.hdr[i]);
        },
        lamps.lamps[0], picture, false);
    CHECK(held.dark > 600);
    CHECK(held.lit + held.partial > 600);
  }
}

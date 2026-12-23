#pragma once

// **A lamp throws a picture** (roadmap R459; docs/subsystems/renderer.md, "A lamp's picture"): the
// block a lamp's `picture` is (`engine.scene.LampPicture`), read and checked; the images such blocks
// name, each a derived texture as a material's is; and one frame's records, which the shaders read
// a lamp's light through (gfx/lamp_picture.h). A scene whose lamps name none holds nothing of this.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/math.h>
#include <domain/gfx/lamp_picture.h>
#include <domain/texture/texture_file.h>

#include <span>
#include <string>
#include <string_view>

namespace engine::scene {
struct Lamp;
}  // namespace engine::scene

namespace engine::renderer {

struct FireDesc;
struct FrameFire;
struct FrameLighting;

// The widest half-angle a picture is thrown over: its plane's tangent runs away towards 90 degrees,
// and at 80 a picture's edge is already 5.7 times as far off the axis as the plane is from the lamp.
inline constexpr f32 k_lamp_picture_max_half_deg = 80.0f;
// The narrowest: 0.5 / tan of an angle near zero is no float, and the shader multiplies by it.
inline constexpr f32 k_lamp_picture_min_half_deg = 0.1f;
// The shortest period of a pattern, as a share of the picture's width, and the fastest drift, in
// widths a second.
inline constexpr f32 k_lamp_picture_min_period = 0.001f;
inline constexpr f32 k_lamp_picture_max_drift = 100.0f;
// The largest side of an image a lamp throws, texels.
inline constexpr u32 k_lamp_picture_max_side = 8192;

// One lamp's picture as its block gave it. Its width's direction is the lamp's
// (`FireDesc::picture_u`), since a placed prop turns it.
struct LampPictureDesc {
  u32 kind = gfx::k_lamp_picture_bars;  // gfx::k_lamp_picture_*, the repeat bit with an image's
  u32 slide = 0;                        // an image's index in the scene's `lamp_slides`
  f32 widths_a_slope = 0.5f;            // 0.5 / tan(half angle)
  f32 period = 0.125f;                  // a pattern's, in widths
  f32 open = 0.5f;                      // and its lit share
  Vec2 drift{};                         // widths a second of the world's clock, right and down
};

// **One image the scene's lamps throw**, once however many lamps name it the same way (the same
// resolved path, tiled or not: the two are filtered differently at the border, so they are two
// textures). `read_lamp_picture` fills all but `texture`; `build_lamp_slide` fills that.
struct LampSlide {
  std::string path;
  std::string named_by;  // the lamp that named it first, for the refusal of one that does not decode
  bool repeat = false;
  u32 width = 0;  // the image's own, texels
  u32 height = 0;
  std::string encoded;           // the file's bytes, until the texture is built
  texture::TextureData texture;  // sRGB RGBA8 with its mip chain
};

// The `picture` of a lamp's block, after `read_lamp` and `read_lamp_web` have read the rest into
// `out`: the description appended to `pictures`, its image (relative to `scene_dir`, or as given if
// absolute) read and probed into `slides` unless it is there already, and `out.picture` set to the
// description's index plus one with `out.picture_u` the width's direction, unit and perpendicular
// to `out.direction`. True with nothing done for a block with no picture. False with a sentence
// naming the field, "picture.<field>: ...": a picture on a point lamp, an image with a pattern or
// neither, a number out of range, a `u_axis` along the light, or an image that is not there, is no
// image, is past `k_lamp_picture_max_side`, or **declares a content class** (a view's policy decides
// meshes and not lamps yet, so a classed image is refused rather than thrown past the policy).
bool read_lamp_picture(const scene::Lamp& in, std::string_view scene_dir,
                       Vector<LampPictureDesc>& pictures, Vector<LampSlide>& slides, FireDesc& out,
                       std::string* error);

// Builds a slide's texture from its `encoded` bytes, which it then lets go: read back from
// `<ddc>/textures/` where that key is built already, and written there when `cache` says so and
// `ddc` is not empty, as every image a material samples is. RGBA8 and not block-compressed: a slide
// is one image magnified over a whole floor, where a block's edges would be drawn metres long, and
// it is read on devices without the compressed formats too. Does nothing for a slide already built.
// False with "picture.image: <path>: why".
bool build_lamp_slide(LampSlide& slide, const std::string& ddc, bool cache, std::string* error);

// A slide's place in the scene's bindless set.
struct LampSlideSlots {
  u32 image = 0;
  u32 sampler_slot = 0;
};

// One light's record at the world's clock. `aspect` is the image's width over its height (1 for a
// pattern, whose squares are square); `axis` and `u` are unit and perpendicular, in the world's axes.
// The drift is reduced to a fraction of a period (or of a tile) in f64 before it is an f32, so a
// clock years in is as smooth as one at zero and one clock gives one record.
gfx::LampPicture lamp_picture_record(const LampPictureDesc& desc, f64 aspect, Vec3 axis, Vec3 u,
                                     LampSlideSlots slots, f64 world_time_s) noexcept;

// **The frame's pictures.** `lamps` are the frame's, as `add_lamp_lights` was handed them, and
// `first_light` is where in `lighting` it put the first; `record_steps` is how many 64-byte steps
// `out` lies past the light array's head. Writes a record into `out` for each pictured lamp the
// array holds and marks its light with the distance (`gfx::lamp_picture_word`); returns how many.
// The walk is `add_lamp_lights`' own, skip for skip. Allocates nothing.
u32 write_lamp_pictures(std::span<const FrameFire> lamps, std::span<const LampPictureDesc> pictures,
                        std::span<const LampSlide> slides, std::span<const LampSlideSlots> slots,
                        f64 world_time_s, u32 first_light, u32 record_steps, FrameLighting& lighting,
                        std::span<gfx::LampPicture> out) noexcept;

}  // namespace engine::renderer

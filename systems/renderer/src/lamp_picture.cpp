// A lamp's picture (lamp_picture.h; docs/subsystems/renderer.md, "A lamp's picture"; roadmap R459):
// the block checked by field, its image read and built as a material's is, and the frame's records.

#include <core/hash/hash.h>
#include <domain/gfx/lamp_picture.h>
#include <domain/texture/texture_build.h>
#include <domain/texture/texture_file.h>
#include <foundation/content_class/content_class.h>
#include <foundation/image/decode.h>
#include <foundation/io/vfs.h>
#include <systems/renderer/admission.h>
#include <systems/renderer/fire.h>
#include <systems/renderer/lamp_picture.h>
#include <systems/renderer/lighting.h>
#include <systems/renderer/scene.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <schemas/scene.h>
#include <utility>

namespace engine::renderer {

namespace {

constexpr f64 k_radians_a_degree = 3.14159265358979323846 / 180.0;

bool finite3(const Vec3& v) noexcept {
  return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

Vec3 to_vec3(f64 x, f64 y, f64 z) noexcept {
  return Vec3{static_cast<f32>(x), static_cast<f32>(y), static_cast<f32>(z)};
}

// The fraction of `x` in [0, 1) as an f32: the reduction in f64, and a value that rounds up to 1 is
// the 0 it stands for.
f32 fraction(f64 x) noexcept {
  const f32 f = static_cast<f32>(x - std::floor(x));
  return f < 1.0f ? f : 0.0f;
}

// The way the picture's width runs with none named: level, so the picture stands upright, which is
// axis x up; and the frame's +x (the web's own basis) for a light within about 2.6 degrees of up or
// down, where no level direction is the obvious one.
Vec3 upright_width(const Vec3& axis) noexcept {
  const f64 x = -static_cast<f64>(axis.z);
  const f64 z = static_cast<f64>(axis.x);
  const f64 length = std::sqrt(x * x + z * z);
  if (std::fabs(axis.y) < 0.999f && length > 1.0e-6) return to_vec3(x / length, 0.0, z / length);
  Vec3 first{};
  Vec3 second{};
  gfx::web_axis_basis(axis, first, second);
  return first;
}

}  // namespace

bool read_lamp_picture(const scene::Lamp& in, std::string_view scene_dir,
                       Vector<LampPictureDesc>& pictures, Vector<LampSlide>& slides, FireDesc& out,
                       std::string* error) {
  if (!in.picture.has_value()) return true;
  const scene::LampPicture& block = *in.picture;
  const auto fail = [&](const std::string& what) {
    if (error != nullptr) *error = "picture." + what;
    return false;
  };
  const bool imaged = !block.image.empty();
  const bool patterned = block.pattern != scene::LampPattern::None;
  if (imaged && patterned) return fail("image: the picture has a pattern too: name one of them");
  if (!imaged && !patterned) return fail("image: the picture has neither an image nor a pattern");
  const Vec3 axis = out.direction;  // unit since read_lamp; a web's nadir where none was named
  if (axis.x == 0.0f && axis.y == 0.0f && axis.z == 0.0f)
    return fail(std::string(imaged ? "image" : "pattern") +
                ": a point lamp has no axis to throw it along: name a direction");

  LampPictureDesc made;
  if (patterned) {
    if (block.pattern != scene::LampPattern::Bars && block.pattern != scene::LampPattern::Grid)
      return fail("pattern: not one of the patterns");
    if (block.repeat) return fail("repeat: read only with an image (a pattern repeats)");
    if (!std::isfinite(block.period) || block.period < k_lamp_picture_min_period ||
        block.period > 1.0f)
      return fail("period: not in [0.001, 1]");
    if (!std::isfinite(block.open) || !(block.open > 0.0f) || block.open > 1.0f)
      return fail("open: not in (0, 1]");
    made.kind = block.pattern == scene::LampPattern::Bars ? gfx::k_lamp_picture_bars
                                                          : gfx::k_lamp_picture_grid;
    made.period = block.period;
    made.open = block.open;
  } else {
    const scene::LampPicture defaults{};
    if (block.period != defaults.period) return fail("period: read only with a pattern");
    if (block.open != defaults.open) return fail("open: read only with a pattern");
    made.kind = gfx::k_lamp_picture_image | (block.repeat ? gfx::k_lamp_picture_repeat : 0u);
  }

  if (!std::isfinite(block.drift.x) || !std::isfinite(block.drift.y) ||
      std::fabs(block.drift.x) > k_lamp_picture_max_drift ||
      std::fabs(block.drift.y) > k_lamp_picture_max_drift)
    return fail("drift: not two numbers within 100 widths a second");
  if (imaged && !block.repeat && (block.drift.x != 0.0f || block.drift.y != 0.0f))
    return fail("drift: an image that moves has to repeat, or it leaves the light");
  made.drift = Vec2{block.drift.x, block.drift.y};

  f32 half_deg = block.half_angle_deg;
  if (half_deg == 0.0f) {
    if (!in.profile.empty())
      return fail("half_angle_deg: a lamp with a profile has no cone to take it from: name it");
    half_deg = in.outer_cone_deg;
    if (!(half_deg >= k_lamp_picture_min_half_deg) || half_deg > k_lamp_picture_max_half_deg)
      return fail("half_angle_deg: the cone is not within the 0.1 to 80 degrees a picture is "
                  "thrown over: name it");
  } else if (!(half_deg >= k_lamp_picture_min_half_deg) || half_deg > k_lamp_picture_max_half_deg) {
    return fail("half_angle_deg: not in [0.1, 80], or 0 for the cone's");  // NaN too
  }
  made.widths_a_slope =
      static_cast<f32>(0.5 / std::tan(static_cast<f64>(half_deg) * k_radians_a_degree));

  if (!finite3(block.u_axis)) return fail("u_axis: not three finite numbers");
  Vec3 width = upright_width(axis);
  if (block.u_axis.x != 0.0f || block.u_axis.y != 0.0f || block.u_axis.z != 0.0f) {
    const f64 x = static_cast<f64>(block.u_axis.x);
    const f64 y = static_cast<f64>(block.u_axis.y);
    const f64 z = static_cast<f64>(block.u_axis.z);
    const f64 length = std::sqrt(x * x + y * y + z * z);
    if (!(length >= 1.0e-6)) return fail("u_axis: too short to have a direction");
    const f64 ax = static_cast<f64>(axis.x);
    const f64 ay = static_cast<f64>(axis.y);
    const f64 az = static_cast<f64>(axis.z);
    const f64 along = (x * ax + y * ay + z * az) / length;
    if (std::fabs(along) > 0.017452406437283512)  // sin 1 degree
      return fail("u_axis: not within a degree of perpendicular to the light's direction");
    const f64 px = x / length - ax * along;
    const f64 py = y / length - ay * along;
    const f64 pz = z / length - az * along;
    const f64 across = std::sqrt(px * px + py * py + pz * pz);
    width = to_vec3(px / across, py / across, pz / across);
  }

  if (imaged) {
    const std::string path =
        io::is_absolute_path(block.image) ? block.image : io::join_path(scene_dir, block.image);
    u32 index = slides.size();
    for (u32 i = 0; i < slides.size(); ++i) {
      if (slides[i].path == path && slides[i].repeat == block.repeat) {
        index = i;
        break;
      }
    }
    if (index == slides.size()) {
      LampSlide slide;
      slide.path = path;
      slide.named_by = in.name;
      slide.repeat = block.repeat;
      if (io::read_file(path, slide.encoded) != io::Status::Ok || slide.encoded.empty())
        return fail("image: " + path + ": cannot be read");
      image::ImageInfo info;
      std::string why;
      const std::span<const u8> bytes(reinterpret_cast<const u8*>(slide.encoded.data()),
                                      slide.encoded.size());
      if (!image::probe_image(bytes, info, &why)) return fail("image: " + path + ": " + why);
      if (info.width == 0 || info.height == 0 || info.width > k_lamp_picture_max_side ||
          info.height > k_lamp_picture_max_side)
        return fail("image: " + path + ": " + std::to_string(info.width) + " by " +
                    std::to_string(info.height) + " texels, not within 1 to 8192 a side");
      const content_class::Categories categories;
      const ReadClass declared = read_sidecar_class(path, categories);
      if (declared.unreadable || !content_class::is_none(declared.classes))
        return fail("image: " + path +
                    ": declares a content class (or one that cannot be read), and a view's policy "
                    "does not reach a lamp's picture yet");
      slide.width = info.width;
      slide.height = info.height;
      slides.push_back(std::move(slide));
    }
    made.slide = index;
  }
  pictures.push_back(made);
  out.picture = pictures.size();
  out.picture_u = width;
  return true;
}

bool build_lamp_slide(LampSlide& slide, const std::string& ddc, bool cache, std::string* error) {
  if (!slide.texture.levels.empty()) return true;
  texture::TextureBuildOptions options;
  options.format = texture::FormatChoice::rgba8;
  options.color_space = texture::ColorSpace::srgb;
  options.edge_x = slide.repeat ? texture::EdgeMode::repeat : texture::EdgeMode::clamp;
  options.edge_y = options.edge_x;
  const u64 source_hash = hash_bytes(slide.encoded.data(), slide.encoded.size());
  const u64 key = texture::texture_cache_key(source_hash, options);
  const bool cached = cache && !ddc.empty();
  const std::string entry = cached ? texture::texture_cache_path(ddc, key) : std::string();
  if (cached && io::exists(entry)) {
    texture::TextureData found;
    if (texture::read_texture_file(entry, found) && found.source_hash == source_hash &&
        found.build_key == key) {
      slide.texture = std::move(found);
      slide.encoded = std::string();
      return true;
    }
  }
  const std::span<const u8> bytes(reinterpret_cast<const u8*>(slide.encoded.data()),
                                  slide.encoded.size());
  std::string why;
  if (!texture::build_texture_from_encoded(bytes, options, slide.texture, nullptr, &why)) {
    slide.texture = texture::TextureData{};
    if (error != nullptr)
      *error = "lamp \"" + slide.named_by + "\": picture.image: " + slide.path + ": " + why;
    return false;
  }
  if (cached) {
    // A cache that cannot be written costs the next load a build and this one nothing.
    (void)io::make_directories(io::parent_path(entry));
    (void)texture::write_texture_file(entry, slide.texture);
  }
  slide.encoded = std::string();
  return true;
}

gfx::LampPicture lamp_picture_record(const LampPictureDesc& desc, f64 aspect, Vec3 axis, Vec3 u,
                                     LampSlideSlots slots, f64 world_time_s) noexcept {
  gfx::LampPicture out;
  out.u_axis = u;
  out.widths_a_slope = desc.widths_a_slope;
  out.v_axis = Vec3{axis.y * u.z - axis.z * u.y, axis.z * u.x - axis.x * u.z,
                    axis.x * u.y - axis.y * u.x};
  const bool imaged = (desc.kind & gfx::k_lamp_picture_kind_mask) == gfx::k_lamp_picture_image;
  const f64 scale_x = imaged ? 1.0 : 1.0 / static_cast<f64>(desc.period);
  const f64 scale_y = imaged ? aspect : scale_x;
  out.scale = Vec2{static_cast<f32>(scale_x), static_cast<f32>(scale_y)};
  out.offset = Vec2{fraction(static_cast<f64>(desc.drift.x) * world_time_s * scale_x),
                    fraction(static_cast<f64>(desc.drift.y) * world_time_s * scale_y)};
  out.open = desc.open;
  out.kind = desc.kind;
  out.image = imaged ? slots.image : 0u;
  out.sampler_slot = imaged ? slots.sampler_slot : 0u;
  return out;
}

u32 write_lamp_pictures(std::span<const FrameFire> lamps, std::span<const LampPictureDesc> pictures,
                        std::span<const LampSlide> slides, std::span<const LampSlideSlots> slots,
                        f64 world_time_s, u32 first_light, u32 record_steps, FrameLighting& lighting,
                        std::span<gfx::LampPicture> out) noexcept {
  u32 written = 0;
  u32 light = first_light;
  const u32 n = std::min(static_cast<u32>(lamps.size()), k_max_lamps);
  // `add_lamp_lights`' walk: a lamp with no light took no place in the array, and the array's room
  // ends the walk.
  for (u32 i = 0; i < n && light < lighting.light_count; ++i) {
    const FrameFire& lamp = lamps[i];
    if (!(lamp.intensity > 0.0f)) continue;
    const u32 at = light++;
    if (lamp.picture == 0u || lamp.picture > pictures.size() || written >= out.size()) continue;
    if (lighting.lights[at].direction_type.w != gfx::k_light_spot) continue;
    const LampPictureDesc& desc = pictures[lamp.picture - 1u];
    LampSlideSlots place;
    f64 aspect = 1.0;
    if ((desc.kind & gfx::k_lamp_picture_kind_mask) == gfx::k_lamp_picture_image) {
      if (desc.slide >= slots.size() || desc.slide >= slides.size()) continue;
      const LampSlide& slide = slides[desc.slide];
      place = slots[desc.slide];
      aspect = static_cast<f64>(slide.width) / static_cast<f64>(std::max(slide.height, 1u));
    }
    const u32 steps = record_steps + written - at;
    if (steps == 0u || steps > gfx::k_lamp_picture_max_steps) continue;
    const gfx::LampPicture record =
        lamp_picture_record(desc, aspect, lamp.direction, lamp.picture_u, place, world_time_s);
    std::memcpy(static_cast<void*>(&out[written]), &record, sizeof(record));
    lighting.lights[at].direction_type.w = gfx::lamp_picture_word(steps);
    ++written;
  }
  return written;
}

}  // namespace engine::renderer

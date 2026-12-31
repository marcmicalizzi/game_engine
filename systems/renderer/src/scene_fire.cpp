// Fires (fire.h; docs/subsystems/renderer.md, "Fires"; roadmap R85): the scene file's block read
// and checked, a fire burnt at a clock, the nearest of a frame's fires into its light array, and
// the set of fires a renderer keeps — the scene's own and its placed props'. Lamps (R86,
// renderer.md "Lamps") are fires' lights with no flame: read, kept, placed and lit here too.

#include <core/math/deterministic.h>
#include <domain/assets/photometric.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/io/vfs.h>
#include <systems/renderer/fire.h>
#include <systems/renderer/lamp_picture.h>
#include <systems/renderer/lighting.h>
#include <systems/renderer/scene.h>

#include <algorithm>
#include <cmath>
#include <scene_fire.h>
#include <string>
#include <string_view>
#include <utility>

namespace engine::renderer {

namespace {

bool in_range(f32 v, f32 lo, f32 hi) noexcept { return std::isfinite(v) && v >= lo && v <= hi; }

// The seed's phase for sine `i`, in [0, 1): a fixed integer hash, the same on every toolchain.
f64 flicker_phase(u32 seed, u32 i) noexcept {
  u32 h = seed * 0x9E3779B9u ^ (i + 1u) * 0x85EBCA6Bu;
  h ^= h >> 15;
  h *= 0x2C1B3C6Du;
  h ^= h >> 12;
  h *= 0x297A2D39u;
  h ^= h >> 15;
  return static_cast<f64>(h >> 8) * (1.0 / 16777216.0);
}

// An axis declared perpendicular to a lamp's own (a web's C0, a picture's width) as a placed
// instance turns it: mapped as the prop's geometry is, then made perpendicular to the turned `axis`
// again (a scale that is not uniform tilts the two apart); where that leaves nothing, the basis's
// own first axis, as an unnamed one is.
Vec3 turn_across(const Transform3& t, const Vec3& declared, const Vec3& axis) noexcept {
  const Vec3 scaled{declared.x * t.scale.x, declared.y * t.scale.y, declared.z * t.scale.z};
  const Vec3 turned = rotate(t.rotation, scaled);
  const f32 along = dot(turned, axis);
  const Vec3 lift = axis * along;  // one call a statement (MSVC's by-value miscompile)
  const Vec3 across = turned - lift;
  const f32 across_length = std::sqrt(dot(across, across));
  if (across_length > 1e-6f && std::isfinite(across_length)) return across * (1.0f / across_length);
  Vec3 first{};
  Vec3 second{};
  gfx::web_axis_basis(axis, first, second);
  return first;
}

}  // namespace

bool read_fire(const scene::Fire& in, FireDesc& out, std::string* error) {
  const auto fail = [&](const char* what) {
    if (error != nullptr) *error = what;
    return false;
  };
  if (!world_cell_valid(in.position) || !std::isfinite(in.position.x) ||
      !std::isfinite(in.position.y) || !std::isfinite(in.position.z))
    return fail("position is not a position in the world");
  if (!in_range(in.radius_m, 0.01f, 20.0f)) return fail("radius_m is not in [0.01, 20]");
  if (!in_range(in.height_m, 0.01f, 50.0f)) return fail("height_m is not in [0.01, 50]");
  if (!in_range(in.intensity, 0.0f, 1.0e7f)) return fail("intensity is not in [0, 1e7]");
  if (!in_range(in.color_k, 1000.0f, 25000.0f)) return fail("color_k is not in [1000, 25000]");
  if (!in_range(in.smoke.density, 0.0f, 1.0f)) return fail("smoke.density is not in [0, 1]");
  if (!in_range(in.smoke.rise_m_s, 0.0f, 20.0f)) return fail("smoke.rise_m_s is not in [0, 20]");
  if (!in_range(in.smoke.spread, 0.0f, 5.0f)) return fail("smoke.spread is not in [0, 5]");
  if (!in_range(in.flicker, 0.0f, 1.0f)) return fail("flicker is not in [0, 1]");
  out = FireDesc{};
  out.name = in.name;
  out.position = in.position;
  out.radius_m = in.radius_m;
  out.height_m = in.height_m;
  out.intensity = in.intensity;
  out.color_k = in.color_k;
  out.smoke_density = in.smoke.density;
  out.smoke_rise_m_s = in.smoke.rise_m_s;
  out.smoke_spread = in.smoke.spread;
  out.flicker = in.flicker;
  out.seed = in.seed;
  return true;
}

bool read_lamp(const scene::Lamp& in, FireDesc& out, std::string* error) {
  const auto fail = [&](const char* what) {
    if (error != nullptr) *error = what;
    return false;
  };
  if (!world_cell_valid(in.position) || !std::isfinite(in.position.x) ||
      !std::isfinite(in.position.y) || !std::isfinite(in.position.z))
    return fail("position is not a position in the world");
  if (!in_range(in.color.x, 0.0f, 1000.0f) || !in_range(in.color.y, 0.0f, 1000.0f) ||
      !in_range(in.color.z, 0.0f, 1000.0f))
    return fail("color is not three numbers in [0, 1000]");
  // A temperature in the colour's place (R464), 0 for none. Each refusal says which way it is
  // wrong, and the range is the fit's own, so nothing is clamped (fire.h, `k_lamp_min_kelvin`).
  const bool warmed = in.color_k != 0.0f;  // true of a value that is not a number
  if (warmed) {
    if (!std::isfinite(in.color_k)) return fail("color_k is not a number");
    if (in.color_k < k_lamp_min_kelvin)
      return fail("color_k is below 1667 kelvin (0, or absent, for no temperature)");
    if (in.color_k > k_lamp_max_kelvin) return fail("color_k is above 25000 kelvin");
    if (in.color.x != 0.0f || in.color.y != 0.0f || in.color.z != 0.0f)
      return fail("color and color_k are both given: a lamp's colour is one of the two");
  }
  if (!in_range(in.intensity, 0.0f, 1.0e7f)) return fail("intensity is not in [0, 1e7]");
  if (!in_range(in.reach_m, 0.0f, k_fire_max_reach_m)) return fail("reach_m is not in [0, 400]");
  if (!in_range(in.radius_m, 0.0f, 5.0f)) return fail("radius_m is not in [0, 5]");
  // A spot's cone (R239): checked whether or not a direction names one, since a cone on a point
  // lamp is an author's slip either way.
  if (!std::isfinite(in.direction.x) || !std::isfinite(in.direction.y) ||
      !std::isfinite(in.direction.z))
    return fail("direction is not three finite numbers");
  const f64 dx = static_cast<f64>(in.direction.x);
  const f64 dy = static_cast<f64>(in.direction.y);
  const f64 dz = static_cast<f64>(in.direction.z);
  const f64 length = std::sqrt(dx * dx + dy * dy + dz * dz);
  const bool spot = dx != 0.0 || dy != 0.0 || dz != 0.0;
  if (spot && !(length >= 1.0e-6))
    return fail("direction is too short to have one (all zero for a point lamp)");
  if (!std::isfinite(in.outer_cone_deg) || !(in.outer_cone_deg > 0.0f) ||
      !(in.outer_cone_deg < 180.0f))
    return fail("outer_cone_deg is not in (0, 180)");
  if (!in_range(in.inner_cone_deg, 0.0f, in.outer_cone_deg))
    return fail("inner_cone_deg is not in [0, outer_cone_deg]");
  // A photometric web (R389): the web is the lamp's candela and its cone, so a block that also
  // names either is refused rather than one of the two silently ignored; and the web's own fields
  // on a lamp without one are an author's slip, as a cone on a point lamp is.
  const bool webbed = !in.profile.empty();
  if (!std::isfinite(in.c0_axis.x) || !std::isfinite(in.c0_axis.y) || !std::isfinite(in.c0_axis.z))
    return fail("c0_axis is not three finite numbers");
  const f64 cx = static_cast<f64>(in.c0_axis.x);
  const f64 cy = static_cast<f64>(in.c0_axis.y);
  const f64 cz = static_cast<f64>(in.c0_axis.z);
  const bool c0_named = cx != 0.0 || cy != 0.0 || cz != 0.0;
  if (!webbed && (c0_named || in.flux_lm != 0.0f))
    return fail("c0_axis and flux_lm are read only with a profile");
  if (webbed) {
    if (in.intensity != 40.0f)
      return fail(
          "intensity is not read with a profile (the web gives the candela): leave it "
          "out, or name flux_lm");
    if (in.inner_cone_deg != 0.0f || in.outer_cone_deg != 45.0f)
      return fail(
          "inner_cone_deg and outer_cone_deg are not read with a profile (the web is "
          "the cone): leave them out");
    if (!in_range(in.flux_lm, 0.0f, 1.0e7f)) return fail("flux_lm is not in [0, 1e7]");
  }
  out = FireDesc{};
  if (webbed) {
    // The nadir: the direction, or straight down; the C0 axis made exactly perpendicular to it in
    // f64, or the basis's own first axis (gfx::web_axis_basis) where the block names none.
    const f64 nx = spot ? dx / length : 0.0;
    const f64 ny = spot ? dy / length : -1.0;
    const f64 nz = spot ? dz / length : 0.0;
    out.direction = Vec3{static_cast<f32>(nx), static_cast<f32>(ny), static_cast<f32>(nz)};
    if (c0_named) {
      const f64 c_length = std::sqrt(cx * cx + cy * cy + cz * cz);
      if (!(c_length >= 1.0e-6)) return fail("c0_axis is too short to have one");
      const f64 along = (cx * nx + cy * ny + cz * nz) / c_length;
      if (std::fabs(along) > 0.017452406437283512)  // sin 1 degree
        return fail("c0_axis is not within a degree of perpendicular to the direction");
      const f64 px = cx / c_length - nx * along;
      const f64 py = cy / c_length - ny * along;
      const f64 pz = cz / c_length - nz * along;
      const f64 p_length = std::sqrt(px * px + py * py + pz * pz);
      out.c0_axis = Vec3{static_cast<f32>(px / p_length), static_cast<f32>(py / p_length),
                         static_cast<f32>(pz / p_length)};
    } else {
      Vec3 second{};
      gfx::web_axis_basis(out.direction, out.c0_axis, second);
    }
  } else if (spot) {
    constexpr f64 k_degree = 3.14159265358979323846 / 180.0;
    out.direction = Vec3{static_cast<f32>(dx / length), static_cast<f32>(dy / length),
                         static_cast<f32>(dz / length)};
    out.cos_inner = static_cast<f32>(std::cos(static_cast<f64>(in.inner_cone_deg) * k_degree));
    out.cos_outer = static_cast<f32>(std::cos(static_cast<f64>(in.outer_cone_deg) * k_degree));
  }
  out.radius_m = in.radius_m;  // the globe's: where a shadow ray stops short of the light
  out.name = in.name;
  out.position = in.position;
  out.intensity = in.intensity;
  out.smoke_density = 0.0f;
  out.flicker = 0.0f;
  out.lamp = true;
  out.reach_m = in.reach_m;
  // Its chromaticity at a luminance of 1, as a fire's blackbody is, so `intensity` is candela.
  const f64 r = static_cast<f64>(in.color.x);
  const f64 g = static_cast<f64>(in.color.y);
  const f64 b = static_cast<f64>(in.color.z);
  const f64 luminance = 0.2126 * r + 0.7152 * g + 0.0722 * b;
  out.color = luminance > 0.0
                  ? Vec3{static_cast<f32>(r / luminance), static_cast<f32>(g / luminance),
                         static_cast<f32>(b / luminance)}
                  : Vec3{1.0f, 1.0f, 1.0f};
  if (warmed) out.color = blackbody_rgb(in.color_k);  // of luminance 1 too
  out.shadow = in.shadow;
  return true;
}

bool read_lamp_web(const scene::Lamp& in, std::string_view scene_dir, Vector<LampWeb>& webs,
                   FireDesc& out, std::string* error) {
  if (in.profile.empty()) return true;
  const auto fail = [&](const std::string& what) {
    if (error != nullptr) *error = "profile: " + what;
    return false;
  };
  const std::string path =
      io::is_absolute_path(in.profile) ? in.profile : io::join_path(scene_dir, in.profile);
  u32 index = webs.size();
  for (u32 i = 0; i < webs.size(); ++i) {
    if (webs[i].path == path) {
      index = i;
      break;
    }
  }
  if (index == webs.size()) {
    LampWeb web;
    web.path = path;
    assets::PhotometricWeb table;
    std::string why;
    if (!assets::read_photometric_web(path, table, &why)) return fail(why);
    if (!assets::resample_web(table, web.image, &why)) return fail(path + ": " + why);
    web.flux_lm = assets::web_flux_lm(table);
    // The cone that bounds the web, for a pipeline made without its constant: to the first row
    // of the image past the last one with light in it, softened over ten degrees inside.
    u32 last_lit = 0;
    for (u32 r = 0; r < gfx::k_web_rows; ++r) {
      for (u32 j = 0; j < gfx::k_web_columns; ++j) {
        if (web.image.halves[r * gfx::k_web_columns + j] != 0u) last_lit = r;
      }
    }
    web.cut_deg = std::min(180.0, static_cast<f64>(last_lit + 1u) * (180.0 / 128.0));
    webs.push_back(std::move(web));
  }
  const LampWeb& web = webs[index];
  f64 peak = static_cast<f64>(web.image.peak_cd);
  if (in.flux_lm > 0.0f) {
    if (!(web.flux_lm > 0.0)) return fail(path + ": the web gives no light to scale to flux_lm");
    peak *= static_cast<f64>(in.flux_lm) / web.flux_lm;
  }
  if (!(peak <= 1.0e7))
    return fail(path + ": a peak of " + std::to_string(peak) + " cd, past the 1e7 a lamp takes");
  constexpr f64 k_degree = 3.14159265358979323846 / 180.0;
  out.web = index + 1u;
  out.intensity = static_cast<f32>(peak);
  out.cos_outer = static_cast<f32>(std::cos(web.cut_deg * k_degree));
  out.cos_inner = static_cast<f32>(std::cos(std::max(0.0, web.cut_deg - 10.0) * k_degree));
  return true;
}

bool read_scene_lamps(const scene::Scene& file, const std::string& path, SceneDesc& out,
                      std::string& error) {
  out.lamps.clear();
  out.lamp_webs.clear();
  out.lamp_pictures.clear();  // R459
  out.lamp_slides.clear();
  const std::string_view dir = io::parent_path(path);
  if (file.lamps.size() > k_max_lamps) {
    error = path + ": lamps: " + std::to_string(file.lamps.size()) + " lamps, more than the " +
            std::to_string(k_max_lamps) + " a frame lights";
    return false;
  }
  for (u32 i = 0; i < file.lamps.size(); ++i) {
    FireDesc lamp;
    std::string why;
    if (!read_lamp(file.lamps[i], lamp, &why) ||
        !read_lamp_web(file.lamps[i], dir, out.lamp_webs, lamp, &why) ||
        !read_lamp_picture(file.lamps[i], dir, out.lamp_pictures, out.lamp_slides, lamp, &why)) {
      error = path + ": lamps " + std::to_string(i) + " (\"" + file.lamps[i].name + "\"): " + why;
      return false;
    }
    out.lamps.push_back(std::move(lamp));
  }
  return true;
}

bool read_scene_fires(const scene::Scene& file, const std::string& path, SceneDesc& out,
                      std::string& error) {
  out.fires.clear();
  if (file.fires.size() > k_max_fires) {
    error = path + ": fires: " + std::to_string(file.fires.size()) + " fires, more than the " +
            std::to_string(k_max_fires) + " a frame keeps";
    return false;
  }
  for (u32 i = 0; i < file.fires.size(); ++i) {
    FireDesc fire;
    std::string why;
    if (!read_fire(file.fires[i], fire, &why)) {
      error = path + ": fires " + std::to_string(i) + " (\"" + file.fires[i].name + "\"): " + why;
      return false;
    }
    out.fires.push_back(std::move(fire));
  }
  return true;
}

Vec3 blackbody_rgb(f32 kelvin) noexcept {
  // Kim, Kim, Lee, Kim and Yoon's cubic fit of the Planckian locus (2002), valid 1,667 to 25,000 K.
  const f64 t = std::clamp(static_cast<f64>(kelvin), 1667.0, 25000.0);
  const f64 i1 = 1.0e3 / t;
  const f64 i2 = i1 * i1;
  const f64 i3 = i2 * i1;
  const f64 x = t <= 4000.0 ? -0.2661239 * i3 - 0.2343589 * i2 + 0.8776956 * i1 + 0.179910
                            : -3.0258469 * i3 + 2.1070379 * i2 + 0.2226347 * i1 + 0.240390;
  const f64 x2 = x * x;
  const f64 x3 = x2 * x;
  f64 y = 0.0;
  if (t <= 2222.0) {
    y = -1.1063814 * x3 - 1.34811020 * x2 + 2.18555832 * x - 0.20219683;
  } else if (t <= 4000.0) {
    y = -0.9549476 * x3 - 1.37418593 * x2 + 2.09137015 * x - 0.16748867;
  } else {
    y = 3.0817580 * x3 - 5.87338670 * x2 + 3.75112997 * x - 0.37001483;
  }
  const f64 cx = x / y;
  const f64 cz = (1.0 - x - y) / y;
  f64 r = 3.2404542 * cx - 1.5371385 - 0.4985314 * cz;
  f64 g = -0.9692660 * cx + 1.8760108 + 0.0415560 * cz;
  f64 b = 0.0556434 * cx - 0.2040259 + 1.0572252 * cz;
  r = std::max(r, 0.0);
  g = std::max(g, 0.0);
  b = std::max(b, 0.0);
  const f64 luminance = 0.2126 * r + 0.7152 * g + 0.0722 * b;
  if (!(luminance > 0.0)) return Vec3{1.0f, 1.0f, 1.0f};
  return Vec3{static_cast<f32>(r / luminance), static_cast<f32>(g / luminance),
              static_cast<f32>(b / luminance)};
}

f32 fire_flicker_signal(u32 seed, f64 time_s) noexcept {
  constexpr f64 k_turn = 6.283185307179586476925286766559;
  f64 sum = 0.0;
  for (u32 i = 0; i < 4; ++i) {
    // The cycle reduced in f64 (exact: a floor and a subtraction), so the sine's argument is in
    // [0, 2 pi) at any clock and det::sin is exact enough.
    const f64 cycles = time_s * static_cast<f64>(k_fire_flicker_hz[i]) + flicker_phase(seed, i);
    const f64 frac = cycles - std::floor(cycles);
    sum += static_cast<f64>(k_fire_flicker_weight[i]) * det::sin(k_turn * frac);
  }
  return static_cast<f32>(std::clamp(sum, -1.0, 1.0));
}

f32 fire_light_reach(f32 intensity) noexcept {
  if (!(intensity > 0.0f)) return 0.0f;
  return std::min(std::sqrt(intensity / k_fire_reach_illuminance), k_fire_max_reach_m);
}

FrameFire burn_fire(const FireDesc& desc, const WorldPos& base, f32 scale, f64 time_s,
                    f32 units) noexcept {
  FrameFire out;
  const f32 s = std::isfinite(scale) && scale > 0.0f ? scale : 1.0f;
  out.base = base;
  out.radius_m = desc.radius_m * s;
  out.height_m = desc.height_m * s;
  out.base_intensity = desc.intensity * s * s;
  const f32 signal = desc.flicker > 0.0f ? fire_flicker_signal(desc.seed, time_s) : 0.0f;
  out.intensity = out.base_intensity * (1.0f + k_fire_flicker_intensity * desc.flicker * signal);
  out.color = blackbody_rgb(desc.color_k * (1.0f + k_fire_flicker_kelvin * desc.flicker * signal));
  // The reach is the brightest the flicker gets, so the window does not breathe with it.
  out.reach_m =
      fire_light_reach(out.base_intensity * (1.0f + k_fire_flicker_intensity * desc.flicker));
  out.intensity *= units;
  out.base_intensity *= units;
  out.flame_color = blackbody_rgb(desc.color_k);
  out.smoke_density = desc.smoke_density;
  out.smoke_rise_m_s = desc.smoke_rise_m_s;
  out.smoke_spread = desc.smoke_spread;
  out.flicker = desc.flicker;
  out.seed = desc.seed;
  return out;
}

FrameFire burn_lamp(const FireDesc& desc, const WorldPos& base, f32 scale, f32 units) noexcept {
  FrameFire out;
  const f32 s = std::isfinite(scale) && scale > 0.0f ? scale : 1.0f;
  out.base = base;
  // A lamp: its own colour and intensity, steady, at the reach it names or the fire's rule; a
  // prop's scale scales it as a fire's does (the intensity by the square).
  out.base_intensity = desc.intensity * s * s;
  out.reach_m = desc.reach_m > 0.0f ? std::min(desc.reach_m * s, k_fire_max_reach_m)
                                    : fire_light_reach(out.base_intensity);
  out.base_intensity *= units;
  out.intensity = out.base_intensity;
  out.color = desc.color;
  out.flame_color = desc.color;
  out.radius_m = desc.radius_m * s;  // the globe's, where its shadow rays stop
  out.height_m = 0.0f;
  out.smoke_density = 0.0f;
  out.flicker = 0.0f;
  out.seed = desc.seed;
  // A spot's cone (R239): the scene's lamp's axis as read; a placed prop's is turned by the caller.
  out.direction = desc.direction;
  out.cos_inner = desc.cos_inner;
  out.cos_outer = desc.cos_outer;
  // A web (R389): its slot as bound, and its C0 axis, turned by the caller with the direction.
  out.web = desc.web;
  out.c0_axis = desc.c0_axis;
  out.shadow = desc.shadow;  // R464: a placed prop's lamp comes through here too
  // A picture (R459), the same way.
  out.picture = desc.picture;
  out.picture_u = desc.picture_u;
  return out;
}

u32 add_fire_lights(std::span<const FrameFire> fires, const WorldPos& eye,
                    FrameLighting& out) noexcept {
  u32 added = 0;
  // Every fire, in its order (R87): a pixel walks only the lights that reach it
  // (gfx/light_grid.h), so a fire far from the eye costs the pixels it lights and nothing else.
  const u32 n = std::min(static_cast<u32>(fires.size()), k_max_fires);
  for (u32 i = 0; i < n && out.light_count < k_frame_lights; ++i) {
    if (!(fires[i].intensity > 0.0f)) continue;
    const FrameFire& f = fires[i];
    const WorldPos at =
        f.base + DVec3{0.0, static_cast<f64>(k_fire_light_height * f.height_m), 0.0};
    gfx::ResolveLight& light = out.lights[out.light_count++];
    light = gfx::ResolveLight{};
    light.position_radius = Vec4{relative(at, eye), f.reach_m};
    light.color_intensity = Vec4{f.color, f.intensity};
    light.direction_type = Vec4{0.0f, 0.0f, 0.0f, gfx::k_light_point};
    ++added;
  }
  return added;
}

// `bench/lamps_bench.cpp`'s `fill` is a hand copy of this for counts past the frame's room: the two
// move together.
u32 add_lamp_lights(std::span<const FrameFire> lamps, const WorldPos& eye,
                    FrameLighting& out) noexcept {
  u32 added = 0;
  const u32 n = std::min(static_cast<u32>(lamps.size()), k_max_lamps);
  for (u32 i = 0; i < n && out.light_count < k_frame_lights; ++i) {
    const FrameFire& l = lamps[i];
    if (!(l.intensity > 0.0f)) continue;
    gfx::ResolveLight& light = out.lights[out.light_count++];
    light = gfx::ResolveLight{};
    light.position_radius = Vec4{relative(l.base, eye), l.reach_m};
    light.color_intensity = Vec4{l.color, l.intensity};
    if (l.direction.x != 0.0f || l.direction.y != 0.0f || l.direction.z != 0.0f) {
      // A spot (R239): the resolve's own cone (`brdf_spot_attenuation`), its axis in the world's
      // axes, which are the frame's (the eye moves the origin, never the axes); the globe's radius
      // beside the cone's cosines in the same vector.
      light.direction_type = Vec4{l.direction, gfx::k_light_spot};
      light.spot = Vec4{l.cos_inner, l.cos_outer, l.radius_m, 0.0f};
      // A web (R389): its word in spot.w, the cone beside it the one that bounds the web. The
      // angle is taken here, each frame, from the axes as placed: a few lamps' atan2, no state.
      if (l.web != 0u) {
        const u32 turns = gfx::web_axis_turns16(l.direction, l.c0_axis);
        light.spot.w = gfx::web_light_word(l.web - 1u, turns);
      }
    } else {
      light.direction_type = Vec4{0.0f, 0.0f, 0.0f, gfx::k_light_point};
      light.spot = Vec4{0.0f, 0.0f, l.radius_m, 0.0f};  // the globe: shadow rays stop at its glass
    }
    // R464: a lamp that casts no shadow has no ray to stop, so the radius's place says so.
    if (!l.shadow) light.spot.z = gfx::k_light_unshadowed;
    ++added;
  }
  return added;
}

void FireSet::reset(const SceneData& scene) {
  fixed_.clear();
  prop_fires_.clear();
  mesh_fire_.clear();
  placed_.clear();
  placed_.reserve(k_max_fires);
  fixed_lamps_.clear();
  prop_lamps_.clear();
  mesh_lamp_.clear();
  placed_lamps_.clear();
  placed_lamps_.reserve(k_max_lamps);
  lamps_refused_ = 0;
  for (const FireDesc& fire : scene.fires) {
    if (fixed_.size() >= k_max_fires) break;
    fixed_.push_back(fire);
  }
  // The file's lamps were refused past k_max_lamps when it was read (read_scene_lamps).
  for (const FireDesc& lamp : scene.lamps) {
    if (fixed_lamps_.size() >= k_max_lamps) break;
    fixed_lamps_.push_back(lamp);
  }
  mesh_fire_.resize(scene.parts.size(), 0u);
  mesh_lamp_.resize(scene.parts.size(), 0u);
  for (const SceneProp& prop : scene.props) {
    if (prop.mesh >= mesh_fire_.size()) continue;
    if (prop.fire.has_value()) {
      prop_fires_.push_back(*prop.fire);
      mesh_fire_[prop.mesh] = static_cast<u32>(prop_fires_.size());
    }
    if (prop.lamp.has_value()) {
      prop_lamps_.push_back(*prop.lamp);
      mesh_lamp_[prop.mesh] = static_cast<u32>(prop_lamps_.size());
    }
  }
}

void FireSet::place(std::span<const SceneInstance> tail) noexcept {
  placed_.clear();
  placed_lamps_.clear();
  lamps_refused_ = 0;
  if (prop_fires_.empty() && prop_lamps_.empty()) return;
  add(tail);
}

// The tail as blocks that may name their own instances (`DynamicBlock::instances`, W81), in the
// blocks' order, which is the tail's.
void FireSet::place(std::span<const SceneInstance> tail,
                    std::span<const DynamicBlock> blocks) noexcept {
  placed_.clear();
  placed_lamps_.clear();
  lamps_refused_ = 0;
  if (prop_fires_.empty() && prop_lamps_.empty()) return;
  if (blocks.empty()) {
    add(tail);
    return;
  }
  for (const DynamicBlock& block : blocks) {
    add(block.instances != nullptr ? std::span<const SceneInstance>(block.instances, block.count)
                                   : tail.subspan(block.first, block.count));
  }
}

void FireSet::place_at(const SceneInstance& instance, const FireDesc& desc, u32 index,
                       Vector<Placed>& out) noexcept {
  const Transform3& t = instance.transform;
  const Vec3 offset{static_cast<f32>(desc.position.x) * t.scale.x,
                    static_cast<f32>(desc.position.y) * t.scale.y,
                    static_cast<f32>(desc.position.z) * t.scale.z};
  const Vec3 turned = rotate(t.rotation, offset) + t.position;
  Placed p;
  p.desc = index;
  p.base = instance.origin + DVec3{turned};
  p.scale = std::max(t.scale.x, std::max(t.scale.y, t.scale.z));
  // A lamp's cone turns with the instance (R239): its axis mapped as the prop's geometry is —
  // scaled per axis, then turned — and put back to unit length. One call a statement (AGENTS.md:
  // MSVC's by-value miscompile).
  if (desc.direction.x != 0.0f || desc.direction.y != 0.0f || desc.direction.z != 0.0f) {
    const Vec3 scaled{desc.direction.x * t.scale.x, desc.direction.y * t.scale.y,
                      desc.direction.z * t.scale.z};
    const Vec3 axis = rotate(t.rotation, scaled);
    const f32 length = std::sqrt(dot(axis, axis));
    if (length > 1e-6f && std::isfinite(length)) {
      p.direction = axis * (1.0f / length);
    } else {
      // A scale that zeroes the axis (or none finite): the rotation alone turns the declared axis,
      // which `read_lamp` gave unit length, so the lamp stays a spot and never lights upward as a
      // point lamp would.
      const Vec3 turned_axis = rotate(t.rotation, desc.direction);
      const f32 turned_length = std::sqrt(dot(turned_axis, turned_axis));
      p.direction = desc.direction;
      if (turned_length > 0.0f && std::isfinite(turned_length))
        p.direction = turned_axis * (1.0f / turned_length);
    }
  }
  // A web's C0 axis (R389) and a picture's width (R459) turn with it.
  if (desc.web != 0u) p.c0_axis = turn_across(t, desc.c0_axis, p.direction);
  if (desc.picture != 0u) p.picture_u = turn_across(t, desc.picture_u, p.direction);
  out.push_back(p);
}

void FireSet::add(std::span<const SceneInstance> tail) noexcept {
  for (const SceneInstance& instance : tail) {
    if (instance.mesh >= mesh_fire_.size()) continue;
    if (mesh_fire_[instance.mesh] != 0 && fixed_.size() + placed_.size() < k_max_fires) {
      const u32 index = mesh_fire_[instance.mesh] - 1;
      place_at(instance, prop_fires_[index], index, placed_);
    }
    if (mesh_lamp_[instance.mesh] != 0) {
      // Past the frame's room a lamp is counted, never dropped unsaid (fire.h, k_max_lamps).
      if (fixed_lamps_.size() + placed_lamps_.size() >= k_max_lamps) {
        ++lamps_refused_;
        continue;
      }
      const u32 index = mesh_lamp_[instance.mesh] - 1;
      place_at(instance, prop_lamps_[index], index, placed_lamps_);
    }
  }
}

void FireSet::burn(f64 time_s, f32 units, Vector<FrameFire>& out) const {
  out.clear();
  for (const FireDesc& fire : fixed_)
    out.push_back(burn_fire(fire, fire.position, 1.0f, time_s, units));
  for (const Placed& p : placed_)
    out.push_back(burn_fire(prop_fires_[p.desc], p.base, p.scale, time_s, units));
}

void FireSet::burn_lamps(f32 units, Vector<FrameFire>& out) const {
  out.clear();
  for (const FireDesc& lamp : fixed_lamps_)
    out.push_back(burn_lamp(lamp, lamp.position, 1.0f, units));
  for (const Placed& p : placed_lamps_) {
    out.push_back(burn_lamp(prop_lamps_[p.desc], p.base, p.scale, units));
    out.back().direction = p.direction;  // the cone turned with its instance (place_at)
    out.back().c0_axis = p.c0_axis;      // and a web's C0 axis with it (R389)
    out.back().picture_u = p.picture_u;  // and a picture's width (R459)
  }
}

void FireSet::bind_webs(std::span<const u32> slots) noexcept {
  // `reset` copied each lamp's index plus one; here it becomes its image's slot plus one, or 0 —
  // the bounding cone — for an index with no slot or a slot the light's word cannot hold.
  const auto bind = [&](FireDesc& lamp) {
    if (lamp.web == 0u) return;
    const u32 index = lamp.web - 1u;
    const bool held = index < slots.size() && slots[index] <= gfx::k_web_max_slot;
    lamp.web = held ? slots[index] + 1u : 0u;
  };
  for (FireDesc& lamp : fixed_lamps_)
    bind(lamp);
  for (FireDesc& lamp : prop_lamps_)
    bind(lamp);
}

}  // namespace engine::renderer

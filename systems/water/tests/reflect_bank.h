#pragma once

// The bank whose ground a ray's hit takes the material of (reflect_bank_tests.cpp's reflection,
// reflect_scene_tests.cpp's bounce): a ground of its own (scene_gen's registrar pattern) and not
// the renderer's, a bowl whose banks are a two-layer palette under ground masks, the first layer,
// grass, south of z = 0 and the second, sand, north of it. One registration for the executable: a
// name registered twice stops the program, so the registrar is one inline variable and not one a
// file.

#include <core/base/types.h>
#include <domain/gfx/device.h>
#include <domain/scene_gen/ground_masks.h>
#include <domain/scene_gen/scene_gen.h>
#include <foundation/tunables/tunables.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <span>
#include <string>

namespace engine::reflect_bank {

// The bowl: level at -3 m within 15 m of the origin, rising 0.4 m a metre beyond, so a pool at
// -1 m meets its banks 20 m out and the far bank stands 16.6 m high at the terrain's edge (64 m).
inline f32 bowl(f64 x, f64 z) noexcept {
  const f64 r = std::sqrt(x * x + z * z);
  return static_cast<f32>(-3.0 + 0.4 * std::max(r - 15.0, 0.0));
}
inline f32 bank_height(const void*, f32 x, f32 z) noexcept {
  return bowl(static_cast<f64>(x), static_cast<f64>(z));
}
inline f32 bank_height_mm(const void*, f64, i64 x, i64 z) noexcept {
  return bowl(static_cast<f64>(x) * 0.001, static_cast<f64>(z) * 0.001);
}
inline f32 bank_surface_mm(const void*, i64 x, i64 z) noexcept {
  return bowl(static_cast<f64>(x) * 0.001, static_cast<f64>(z) * 0.001);
}

// The mask level: 16 m tiles of 8 cells at 2 m over [-64, 64] m, palette layer 0 (grass) south of
// z = 0 and layer 1 (sand) north of it, half each on the seam's points.
inline constexpr u32 k_cells = 8;
inline constexpr i64 k_spacing_mm = 2000;
inline constexpr i32 k_tile_lo = -4;
inline constexpr i32 k_tile_hi = 3;
inline bool bank_mask_info(const void*, scene_gen::GroundMaskInfo& out) noexcept {
  out = scene_gen::GroundMaskInfo{};
  out.spacing_mm = k_spacing_mm;
  out.cells = k_cells;
  out.tile_min_x = out.tile_min_z = k_tile_lo;
  out.tile_max_x = out.tile_max_z = k_tile_hi;
  out.palette = 2;
  out.budget = 2;
  return true;
}
inline bool bank_mask_present(const void*, i32 tx, i32 tz) noexcept {
  return tx >= k_tile_lo && tx <= k_tile_hi && tz >= k_tile_lo && tz <= k_tile_hi;
}
inline bool bank_mask_tile(const void*, i32 tx, i32 tz, std::span<u32> words) noexcept {
  if (!bank_mask_present(nullptr, tx, tz)) return false;
  for (u32& w : words)
    w = 0;
  words[0] = 0u | (1u << 8) | 0xFFFF0000u;
  for (u32 m = 0; m < scene_gen::mask_mips(k_cells); ++m) {
    const u32 side = scene_gen::mask_mip_side(k_cells, m);
    for (u32 b = 0; b < side; ++b)
      for (u32 a = 0; a < side; ++a) {
        const i64 z = static_cast<i64>(tz) * k_cells + (static_cast<i64>(b) << m);
        const u32 grass = z < 0 ? 255u : (z == 0 ? 128u : 0u);
        const u32 p = scene_gen::mask_mip_offset(k_cells, m) + b * side + a;
        words[1 + p] = grass | ((255u - grass) << 8);
      }
  }
  return true;
}
inline constexpr scene_gen::GroundMaskOps k_bank_mask_ops{
    .present = &bank_mask_present, .info = &bank_mask_info, .tile = &bank_mask_tile};
inline bool bank_masks(const void*, scene_gen::GroundMasks& out, std::string*) {
  out = scene_gen::GroundMasks{&k_bank_mask_ops, nullptr};
  return true;
}
inline constexpr scene_gen::GroundOps k_bank_ops{.destroy = nullptr,
                                                 .height = &bank_height,
                                                 .floor = nullptr,
                                                 .grid = nullptr,
                                                 .evaluate = nullptr,
                                                 .travel_m = nullptr,
                                                 .wind = nullptr,
                                                 .transport = nullptr,
                                                 .make_rings = nullptr,
                                                 .open_tiles = nullptr,
                                                 .record = nullptr,
                                                 .height_mm = &bank_height_mm,
                                                 .surface_mm = &bank_surface_mm,
                                                 .floor_mm = &bank_surface_mm,
                                                 .tile_source = nullptr,
                                                 .masks = &bank_masks};
inline bool bank_make(const scene::Terrain&, const scene_gen::Context&,
                      scene_gen::GroundProvider& out, std::string*) {
  out = scene_gen::GroundProvider(&k_bank_ops, nullptr);
  return true;
}
inline constexpr scene_gen::GroundProviderDesc k_bank_provider{
    .name = "reflect_bank_probe", .make = &bank_make, .flags = 0};
inline const scene_gen::Registrar k_bank_registrar{k_bank_provider};

// The palette's two layers: their tints are their mean colours (no images).
inline constexpr f32 k_grass[3] = {0.10f, 0.35f, 0.06f};
inline constexpr f32 k_sand[3] = {0.65f, 0.52f, 0.32f};

// Asked of the device the case opens: a case that opens the test profile's device
// (`renderer_test::device_options()`) asks with the same options, or it asks the card as it is.
// engine-lint: allow-test-device-profile the default is for cases whose subject is a traced ray
inline bool ray_queries_here(const gfx::DeviceOptions& options = gfx::DeviceOptions{}) {
  gfx::Device probe;
  std::string why;
  if (!probe.create(options, &why)) {
    MESSAGE("renderer unavailable here: " << why);
    return false;
  }
  const bool ok = probe.features().buffer_int64_atomics && probe.features().ray_query &&
                  probe.features().acceleration_structure;
  probe.destroy();
  if (!ok) MESSAGE("no 64-bit atomics or ray queries here: the water reflects the sky alone");
  return ok;
}

// The reflection's own default put back when a case that set it ends.
struct RestoreReflect {
  ~RestoreReflect() { (void)tunables::apply_overrides("renderer.water.reflect=1"); }
};

inline f64 linear(u8 code) {
  const f64 c = static_cast<f64>(code) / 255.0;
  return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
}

}  // namespace engine::reflect_bank

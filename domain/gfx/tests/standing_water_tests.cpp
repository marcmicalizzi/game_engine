// The puddles' map as a pixel reads it (roadmap W409; docs/subsystems/terrain.md, "Standing
// water"), with no device: `gfx::standing_water_depth_m` is the shader's lookup operation for
// operation, held here against the same lattice in double — over tile seams, the level's rim, a tile
// that is not stored and places 100,000 km out — and a puddle's edge found through it from eyes at
// different places and distances. What the shader makes of it is standing_water_probe_tests.cpp's,
// on a device.

#include "standing_water_reference.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>

using namespace engine;
namespace sr = engine::gfx::standing_water_reference;

namespace {

// Any value in -1000 .. 1000 by place, so a wrong neighbour is a wrong answer.
i32 scattered(i64 gx, i64 gz) {
  return static_cast<i32>(((37 * gx + 11 * gz) % 2001 + 2001) % 2001) - 1000;
}
// A street's profile across x: 2 percent of fall from a crown 44.4 mm over the water to each kerb,
// 25.6 mm of water there; the edge is 2.22 m from the crown, between two lattice points.
i32 street(i64 gx, i64) { return static_cast<i32>(20 * (gx < 0 ? -gx : gx)) - 444; }

// A place seen from an eye, as a frame gives it to the shader (visibility_resolve.slang): the eye's
// 64 m cell, its place in the cell, and the point from the eye, each a float; the sum in
// millimetres is `standing_water_at`'s.
struct Eye {
  i32 cell[2];
  f32 local[2];
};
bool seen_from(const Eye& eye, std::span<const u32> map, f64 x_m, f64 z_m, f32& depth_m) {
  const auto part = [](i32 cell, f32 local, f64 at) {
    const f32 point = static_cast<f32>(at - (static_cast<f64>(cell) * 64.0 + static_cast<f64>(local)));
    return (local + 0.0f + point) * 1000.0f;
  };
  return gfx::standing_water_depth_m(map, eye.cell[0], eye.cell[1],
                                     part(eye.cell[0], eye.local[0], x_m),
                                     part(eye.cell[1], eye.local[1], z_m), depth_m);
}

}  // namespace

TEST_CASE("gfx: the puddles' lookup is the lattice's own depth at every place") {
  sr::Level level;
  level.tiles_x = 3;
  level.tiles_z = 2;
  level.spacing_mm = 100;
  level.cells = 32;
  level.gap = 4;
  level.units = &scattered;
  // Tile (-2, -1) first, 3.2 m a tile; and the same level 100,000 km out.
  const i32 far_cell = 1562500;
  const i64 far_mm = static_cast<i64>(far_cell) * 64000;
  u32 inside = 0, outside = 0;
  f64 worst = 0.0;
  for (const i64 origin_mm : {i64{0}, far_mm}) {
    const i64 tile_mm = i64{100} * 32;
    REQUIRE(origin_mm % tile_mm == 0);
    level.tile_x0 = static_cast<i32>(origin_mm / tile_mm) - 2;
    level.tile_z0 = static_cast<i32>(origin_mm / tile_mm) - 1;
    const Vector<u32> map = sr::build(level);
    const i32 cell0 = static_cast<i32>(origin_mm / 64000);
    // Across every tile and past both rims, by steps that share no factor with the spacing.
    for (i64 z = -3400; z < 3500; z += 173)
      for (i64 x = -6700; x < 3500; x += 97)
        for (const f32 sub : {0.0f, 0.5f}) {
          const i32 cx = cell0 + (x < 0 ? -1 : 0), cz = cell0 + (z < 0 ? -1 : 0);
          const f32 lx = static_cast<f32>(x < 0 ? x + 64000 : x) + sub;
          const f32 lz = static_cast<f32>(z < 0 ? z + 64000 : z) + sub;
          f32 got = 0.0f;
          f64 want = 0.0;
          const bool ok = gfx::standing_water_depth_m(
              std::span<const u32>(map.data(), map.size()), cx, cz, lx, lz, got);
          const bool has = sr::depth(level, static_cast<f64>(cx) * 64000.0 + static_cast<f64>(lx),
                                     static_cast<f64>(cz) * 64000.0 + static_cast<f64>(lz), want);
          CHECK(ok == has);
          ++(has ? inside : outside);
          worst = std::max(worst, std::abs(static_cast<f64>(got) - want));
          CHECK(std::abs(static_cast<f64>(gfx::standing_water_cover(got)) - sr::cover(want)) <
                1e-3);  // 2e-6 m of depth over the film's 1.9e-3 m
        }
  }
  MESSAGE("puddles' lookup: " << inside << " places read, " << outside
                              << " past the level or its gap, worst " << worst << " m");
  CHECK(inside > 4000u);
  CHECK(outside > 1000u);
  CHECK(worst < 2e-6);
}

TEST_CASE("gfx: a puddle's edge is one place from every eye") {
  sr::Level level;
  level.tile_x0 = -2;
  level.tile_z0 = -1;
  level.tiles_x = 4;
  level.tiles_z = 2;
  level.spacing_mm = 100;
  level.cells = 32;
  level.units = &street;
  const Vector<u32> built = sr::build(level);
  const std::span<const u32> map(built.data(), built.size());
  // Over the puddle; ten metres back; two hundred and forty metres off, three cells away. Nothing of
  // a distance, a level of detail or a drawn triangle goes in, so the eye can only move the edge by
  // what its floats round.
  const Eye eyes[] = {{{0, 0}, {2.0f, 0.5f}}, {{-1, 0}, {53.7f, 1.3f}}, {{3, -2}, {48.31f, 11.9f}}};
  const f64 want = 2.22;  // 444 units at 20 a tenth of a metre
  for (const Eye& eye : eyes) {
    f64 dry = 1.5, wet = 3.0;
    f32 d = 0.0f;
    REQUIRE(seen_from(eye, map, dry, 0.77, d));
    REQUIRE(d < 0.0f);
    REQUIRE(seen_from(eye, map, wet, 0.77, d));
    REQUIRE(d > 0.0f);
    for (u32 k = 0; k < 40; ++k) {
      const f64 mid = 0.5 * (dry + wet);
      REQUIRE(seen_from(eye, map, mid, 0.77, d));
      (d > 0.0f ? wet : dry) = mid;
    }
    // A float at 240 m is a hundredth of a millimetre wide, and the sum of three is taken in one of
    // a cell's size: a tenth of a millimetre holds them all. The lattice is a hundred.
    CHECK(std::abs(wet - want) < 1e-4);
  }
}

TEST_CASE("gfx: the film's weight grows from its edge and is never negative") {
  CHECK(gfx::standing_water_cover(-1.0f) == 0.0f);
  CHECK(gfx::standing_water_cover(0.0f) == 0.0f);
  CHECK(gfx::standing_water_cover(gfx::k_standing_water_whole_m) == 1.0f);
  CHECK(gfx::standing_water_cover(0.1f) == 1.0f);
  f32 last = 0.0f;
  for (u32 k = 0; k <= 100; ++k) {
    const f32 c = gfx::standing_water_cover(static_cast<f32>(k) * 3e-5f);
    CHECK(c >= last);
    last = c;
  }
  // The point's encoding, at its ends.
  const u32 words[2] = {0x8000u | (0x7FFFu << 16), 0xFFFFu | (1u << 16)};
  CHECK(gfx::standing_water_point(words, 0) == gfx::k_standing_water_dry);
  CHECK(gfx::standing_water_point(words, 1) == 32767);
  CHECK(gfx::standing_water_point(words, 2) == -1);
  CHECK(gfx::standing_water_point(words, 3) == 1);
}

// A decal's box, its block and its blend on the CPU (decal.h, decal_reference.h; R467;
// docs/subsystems/renderer.md, "Projected decals"): no device. The promises held here are the ones
// the picture rests on: the grid never leaves out a box that covers a point, a walk by the grid
// meets the boxes in the scene's order, and the block of a scene and an eye moved together by whole
// cells is the same bytes. `systems/renderer/tests/decal_scene_tests.cpp` holds the shader's blend
// to `decal_reference.h`.

#include "decal_reference.h"

#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/gfx/decal.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <random>
#include <span>
#include <vector>

using namespace engine;
using namespace engine::gfx;

namespace {

// A block as decal.slang reads it, taken back out of the bytes.
struct Block {
  DecalHeader header;
  std::vector<DecalBox> boxes;
  LightGrid grid;
  std::vector<u32> cells;
};

Block read_block(const std::vector<u8>& bytes) {
  Block b;
  REQUIRE(bytes.size() >= sizeof(DecalHeader));
  std::memcpy(static_cast<void*>(&b.header), bytes.data(), sizeof(DecalHeader));
  REQUIRE(bytes.size() >= sizeof(DecalHeader) + usize{b.header.count} * sizeof(DecalBox));
  b.boxes.resize(b.header.count);
  std::memcpy(static_cast<void*>(b.boxes.data()), bytes.data() + sizeof(DecalHeader),
              b.boxes.size() * sizeof(DecalBox));
  if (b.header.grid == 0) return b;
  REQUIRE(bytes.size() >= usize{b.header.grid} + sizeof(LightGrid));
  std::memcpy(static_cast<void*>(&b.grid), bytes.data() + b.header.grid, sizeof(LightGrid));
  REQUIRE(bytes.size() == usize{b.header.grid} + light_grid_bytes(b.grid));
  b.cells.resize(usize{b.grid.cells} * b.grid.words);
  std::memcpy(b.cells.data(), bytes.data() + b.header.grid + sizeof(LightGrid),
              b.cells.size() * sizeof(u32));
  return b;
}

std::vector<u8> write_block(const std::vector<DecalPlace>& places, usize grid_words) {
  std::vector<DecalBox> boxes(places.size());
  std::vector<ResolveLight> reach(places.size());
  for (usize i = 0; i < places.size(); ++i) {
    place_decal(places[i], boxes[i]);
    boxes[i].material = static_cast<u32>(i);
    reach[i] = decal_reach(places[i]);
  }
  std::vector<u32> cells(grid_words);
  std::vector<u8> out(decal_block_room(static_cast<u32>(places.size())));
  out.resize(write_decal_block(boxes, reach, cells, out.data()));
  return out;
}

// decal.slang's test of a box, in f32.
Vec3 in_box(const DecalBox& box, Vec3 p) {
  const Vec3 d{p.x - box.rows[0].w, p.y - box.rows[1].w, p.z - box.rows[2].w};
  return Vec3{dot(box.rows[0].xyz(), d), dot(box.rows[1].xyz(), d), dot(box.rows[2].xyz(), d)};
}
bool covers(const DecalBox& box, Vec3 p) {
  const Vec3 q = in_box(box, p);
  return std::fabs(q.x) <= 0.5f && std::fabs(q.y) <= 0.5f && std::fabs(q.z) <= 0.5f;
}

// The boxes that cover `p`, in the order decal.slang's walk meets them: one walk, in which a block
// with no grid has every box's bit set (R572). A bit past the last box would index past `boxes`.
std::vector<u32> walked(const Block& b, Vec3 p) {
  std::vector<u32> met;
  const bool gridded = b.header.grid != 0;
  u32 cell = 0;
  if (gridded && !light_grid_cell(b.grid, p, cell)) return met;
  const u32 words = gridded ? b.grid.words : (b.header.count + 31u) / 32u;
  for (u32 w = 0; w < words; ++w) {
    u32 bits = 0;
    if (gridded) {
      bits = b.cells[usize{cell} * b.grid.words + w];
    } else {
      const u32 left = b.header.count - w * 32u;
      bits = left >= 32u ? 0xffffffffu : (1u << left) - 1u;
    }
    for (u32 k = 0; k < 32; ++k)
      if ((bits >> k & 1u) != 0 && covers(b.boxes[w * 32 + k], p)) met.push_back(w * 32 + k);
  }
  return met;
}
std::vector<u32> covering(const Block& b, Vec3 p) {
  std::vector<u32> all;
  for (u32 i = 0; i < b.header.count; ++i)
    if (covers(b.boxes[i], p)) all.push_back(i);
  return all;
}

std::vector<DecalPlace> scattered(u32 count, u32 seed) {
  std::mt19937 rng(seed);
  std::uniform_real_distribution<f32> unit(0.0f, 1.0f);
  std::vector<DecalPlace> places;
  for (u32 i = 0; i < count; ++i) {
    DecalPlace place;
    place.centre = Vec3{(unit(rng) - 0.5f) * 40.0f, (unit(rng) - 0.5f) * 6.0f,
                        (unit(rng) - 0.5f) * 40.0f};
    const Vec3 axis = normalize(Vec3{unit(rng) - 0.5f, unit(rng) + 0.1f, unit(rng) - 0.5f});
    place.turn = quat_from_axis_angle(axis, unit(rng) * 6.0f);
    place.size = Vec3{0.2f + 3.0f * unit(rng), 0.1f + unit(rng), 0.2f + 3.0f * unit(rng)};
    places.push_back(place);
  }
  return places;
}

brdf_ref::Dvec3 as_double(Vec3 v) { return brdf_ref::dvec3(v); }

}  // namespace

TEST_CASE("decal: a point's place in its box is the reference's, and the faces are at a half") {
  for (const DecalPlace& place : scattered(24, 11)) {
    DecalBox box;
    place_decal(place, box);
    decal_ref::Box ref;
    ref.centre = as_double(place.centre);
    ref.axis[0] = as_double(rotate(place.turn, Vec3{1.0f, 0.0f, 0.0f}));
    ref.axis[1] = as_double(rotate(place.turn, Vec3{0.0f, 1.0f, 0.0f}));
    ref.axis[2] = as_double(rotate(place.turn, Vec3{0.0f, 0.0f, 1.0f}));
    ref.size = as_double(place.size);
    for (const Vec3 q : {Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.5f, -0.5f, 0.5f}, Vec3{-0.25f, 0.5f, 0.1f},
                         Vec3{0.7f, 0.0f, -0.9f}}) {
      const Vec3 local{q.x * place.size.x, q.y * place.size.y, q.z * place.size.z};
      const Vec3 p = place.centre + rotate(place.turn, local);
      const Vec3 got = in_box(box, p);
      const brdf_ref::Dvec3 want = decal_ref::in_box(ref, as_double(p));
      // A place 25 m out is read to a few of its own last bits, over a box as thin as 0.1 m.
      CHECK(std::fabs(static_cast<double>(got.x) - want.x) < 1e-4);
      CHECK(std::fabs(static_cast<double>(got.y) - want.y) < 1e-4);
      CHECK(std::fabs(static_cast<double>(got.z) - want.z) < 1e-4);
      CHECK(std::fabs(got.x - q.x) < 1e-4f);
      CHECK(std::fabs(got.y - q.y) < 1e-4f);
      CHECK(std::fabs(got.z - q.z) < 1e-4f);
    }
  }
}

TEST_CASE("decal: the grid leaves out no box that covers a point, and keeps the scene's order") {
  u32 covered = 0;
  u32 stacked = 0;
  for (const u32 count : {1u, 16u, 33u, k_max_decals}) {
    CAPTURE(count);
    const std::vector<DecalPlace> places = scattered(count, 100 + count);
    const Block listed = read_block(write_block(places, k_decal_grid_words));
    const Block plain = read_block(write_block(places, 0));
    REQUIRE(listed.header.count == count);
    REQUIRE(listed.header.grid == sizeof(DecalHeader) + usize{count} * sizeof(DecalBox));
    REQUIRE(plain.header.grid == 0u);  // no working words: no grid, and every box is walked
    CHECK(listed.grid.first == 0u);    // a decal reaches a sphere's length and no further
    std::vector<Vec3> points;
    for (const DecalPlace& place : places) {
      // The box's corners, which touch its sphere, a hair inside them, its faces and its middle.
      for (const f32 s : {0.5f, 0.4999f, 0.25f, 0.0f}) {
        for (u32 c = 0; c < 8; ++c) {
          const Vec3 local{(c & 1u) != 0 ? s * place.size.x : -s * place.size.x,
                           (c & 2u) != 0 ? s * place.size.y : -s * place.size.y,
                           (c & 4u) != 0 ? s * place.size.z : -s * place.size.z};
          points.push_back(place.centre + rotate(place.turn, local));
        }
      }
    }
    for (const Vec3 p : points) {
      const std::vector<u32> want = covering(plain, p);
      covered += want.empty() ? 0u : 1u;
      stacked += want.size() > 1 ? 1u : 0u;
      CHECK(walked(listed, p) == want);
      CHECK(walked(plain, p) == want);
      CHECK(std::is_sorted(want.begin(), want.end()));
    }
  }
  CHECK(covered > 1000u);  // or the case held nothing
  CHECK(stacked > 0u);
}

TEST_CASE("decal: a block is a function of the scene and moves with the eye by whole cells") {
  const std::vector<DecalPlace> places = scattered(40, 7);
  const std::vector<u8> once = write_block(places, k_decal_grid_words);
  CHECK(once == write_block(places, k_decal_grid_words));

  // As the renderer places them: a centre of the world to its cell, and from the eye.
  const auto moved = [&](f64 cells) {
    const f64 by = cells * k_world_cell_m;
    const WorldEye eye = to_eye(WorldPos{3.25 + by, 1.5, -7.75 - by});
    std::vector<DecalPlace> out = places;
    for (DecalPlace& place : out) {
      const WorldPos at{static_cast<f64>(std::floor(place.centre.x * 1024.0f)) / 1024.0 + by,
                        static_cast<f64>(std::floor(place.centre.y * 1024.0f)) / 1024.0,
                        static_cast<f64>(std::floor(place.centre.z * 1024.0f)) / 1024.0 - by};
      place.centre = relative(to_cell(at), eye);
    }
    return write_block(out, k_decal_grid_words);
  };
  const std::vector<u8> home = moved(0.0);
  for (const f64 cells : {1.0, 6548.0, 1562500.0}) {
    CAPTURE(cells);
    CHECK(moved(cells) == home);
  }
}

TEST_CASE("decal: none asks for no room and writes nothing, and more than the bound is refused") {
  CHECK(decal_block_room(0) == 0u);
  u8 untouched[4] = {1, 2, 3, 4};
  CHECK(write_decal_block({}, {}, {}, untouched) == 0u);
  CHECK(untouched[0] == 1u);
  CHECK(untouched[3] == 4u);

  const std::vector<DecalBox> many(k_max_decals + 1);
  const std::vector<ResolveLight> reach(k_max_decals + 1);
  CHECK(write_decal_block(many, reach, {}, untouched) == 0u);
  CHECK(untouched[0] == 1u);
  // A full block stays in its room.
  const std::vector<DecalPlace> full = scattered(k_max_decals, 3);
  CHECK(write_block(full, k_decal_grid_words).size() <= decal_block_room(k_max_decals));
}

TEST_CASE("decal: the facing's fade ends where it says, and a later box lies over an earlier") {
  decal_ref::Box box;
  const auto facing = [](double degrees) {
    const double a = degrees * brdf_ref::k_pi / 180.0;
    return brdf_ref::Dvec3{std::sin(a), std::cos(a), 0.0};
  };
  CHECK(decal_ref::facing_fade(box, facing(0.0)) == doctest::Approx(1.0));
  CHECK(decal_ref::facing_fade(box, facing(59.9)) == doctest::Approx(1.0));
  CHECK(decal_ref::facing_fade(box, facing(80.1)) == doctest::Approx(0.0));
  CHECK(decal_ref::facing_fade(box, facing(180.0)) == doctest::Approx(0.0));
  double last = 1.0;
  for (double degrees = 60.0; degrees <= 80.0; degrees += 1.0) {
    const double fade = decal_ref::facing_fade(box, facing(degrees));
    CHECK(fade <= last + 1e-12);
    last = fade;
  }

  const brdf_ref::Dvec3 up{0.0, 1.0, 0.0};
  decal_ref::Surface stone;
  stone.albedo = brdf_ref::splat(0.5);
  stone.normal = up;
  decal_ref::Layer red;
  red.albedo = {1.0, 0.0, 0.0};
  red.roughness = 0.4;
  decal_ref::Layer blue;
  blue.albedo = {0.0, 0.0, 1.0};
  blue.roughness = 0.8;
  box.opacity = 0.75;
  const auto stacked = [&](const decal_ref::Layer& below, const decal_ref::Layer& above) {
    return decal_ref::over(box, above, false, {}, up,
                           decal_ref::over(box, below, false, {}, up, stone));
  };
  const decal_ref::Surface blue_last = stacked(red, blue);
  const decal_ref::Surface red_last = stacked(blue, red);
  CHECK(blue_last.albedo.z == doctest::Approx(0.75 + 0.25 * 0.25 * 0.5));
  CHECK(blue_last.albedo.x == doctest::Approx(0.25 * (0.75 + 0.25 * 0.5)));
  CHECK(red_last.albedo.x == doctest::Approx(blue_last.albedo.z));
  CHECK(red_last.albedo.z == doctest::Approx(blue_last.albedo.x));
  // Outside the box nothing moves.
  const decal_ref::Surface outside = decal_ref::over(box, red, false, {0.6, 0.0, 0.0}, up, stone);
  CHECK(outside.albedo.x == stone.albedo.x);
  CHECK(outside.roughness == stone.roughness);
}

// The normal map's frame knows the box and the surface's normal and nothing of the mesh, so two
// meshes that meet with one normal take one frame. Over a rounded corner it turns with the surface.
TEST_CASE("decal: the normal map's frame is orthonormal and turns with a rounded corner") {
  const decal_ref::Box box;
  brdf_ref::Dvec3 tangent;
  brdf_ref::Dvec3 bitangent;
  REQUIRE(decal_ref::frame_of(box, {0.0, 1.0, 0.0}, tangent, bitangent));
  CHECK(tangent.x == doctest::Approx(1.0));
  CHECK(bitangent.z == doctest::Approx(-1.0));  // up the image, whose rows run along +z

  for (const bool about_x : {false, true}) {
    CAPTURE(about_x);
    brdf_ref::Dvec3 before_t;
    brdf_ref::Dvec3 before_b;
    for (u32 i = 0; i <= 80; ++i) {
      const double a = static_cast<double>(i) * brdf_ref::k_pi / 180.0;
      const brdf_ref::Dvec3 facing = about_x ? brdf_ref::Dvec3{0.0, std::cos(a), std::sin(a)}
                                             : brdf_ref::Dvec3{std::sin(a), std::cos(a), 0.0};
      REQUIRE(decal_ref::frame_of(box, facing, tangent, bitangent));
      CHECK(brdf_ref::dot(tangent, tangent) == doctest::Approx(1.0));
      CHECK(brdf_ref::dot(bitangent, bitangent) == doctest::Approx(1.0));
      CHECK(std::fabs(brdf_ref::dot(tangent, facing)) < 1e-12);
      CHECK(std::fabs(brdf_ref::dot(tangent, bitangent)) < 1e-12);
      if (i != 0) {
        // One degree of the surface turns the frame by one degree at most.
        const double step = std::cos(1.001 * brdf_ref::k_pi / 180.0);
        CHECK(brdf_ref::dot(tangent, before_t) >= step);
        CHECK(brdf_ref::dot(bitangent, before_b) >= step);
      }
      before_t = tangent;
      before_b = bitangent;
    }
  }
  // Across the image's width there is no frame, and the surface keeps its own normal.
  CHECK_FALSE(decal_ref::frame_of(box, {1.0, 0.0, 0.0}, tangent, bitangent));
}

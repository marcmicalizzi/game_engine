// What stands overhead: the map's word and its sampler (domain/gfx/overhead.h;
// docs/subsystems/precipitation.md, "The overhead map"), over maps written by hand. No device.
#include <core/containers/vector.h>
#include <domain/gfx/overhead.h>

#include <doctest/doctest.h>

#include <cmath>

using namespace engine;

namespace {

struct Map {
  Vector<u32> words;
  Map() {
    words.resize(gfx::k_overhead_cells * gfx::k_overhead_cells);
    for (u32& w : words)
      w = gfx::k_overhead_open;
  }
  // The whole of a world cell (x, z counted in cells) covered at `top` metres over the base.
  void cover(i64 x, i64 z, f32 top, u32 mask = 0xffffu) {
    const u32 tx = static_cast<u32>(x & static_cast<i64>(gfx::k_overhead_cells - 1));
    const u32 tz = static_cast<u32>(z & static_cast<i64>(gfx::k_overhead_cells - 1));
    words[tz * gfx::k_overhead_cells + tx] = gfx::overhead_word(
        static_cast<i32>(std::floor(top * gfx::k_overhead_steps + 0.5f)), mask);
  }
};

}  // namespace

TEST_CASE("overhead: a word holds a signed height and sixteen bits") {
  for (const i32 steps : {-32767, -1, 0, 1, 96, 32767}) {
    const u32 word = gfx::overhead_word(steps, 0xa5a5u);
    CHECK(gfx::overhead_steps_of(word) == steps);
    CHECK((word >> 16) == 0xa5a5u);
  }
  CHECK(gfx::overhead_steps_of(gfx::k_overhead_open) == gfx::k_overhead_none);
  CHECK((gfx::k_overhead_open >> 16) == 0u);
}

TEST_CASE("overhead: a point is covered by what is above it and by nothing beside or below") {
  Map map;
  // One cell of the world, [10, 10.5) by [-3, -2.5), at 3 m.
  map.cover(20, -6, 3.0f);
  const WorldPos eye{9.3, 1.7, -4.1};
  const gfx::OverheadParams p = gfx::overhead_params(eye, 0.0, 1);
  const auto covered = [&](f64 x, f64 y, f64 z, f32 margin) {
    return gfx::overhead_covered(p, map.words.data(), relative(WorldPos{x, y, z}, eye), margin);
  };
  CHECK(covered(10.25, 1.0, -2.75, 0.25f));
  CHECK_FALSE(covered(10.25, 2.9, -2.75, 0.25f));  // within the margin of its top
  CHECK(covered(10.25, 2.9, -2.75, 0.0f));
  CHECK_FALSE(covered(10.25, 3.5, -2.75, 0.0f));  // on top of it
  CHECK_FALSE(covered(10.75, 1.0, -2.75, 0.25f));
  CHECK_FALSE(covered(10.25, 1.0, -3.25, 0.25f));
  // No map: nothing is overhead.
  CHECK_FALSE(gfx::overhead_covered(p, nullptr, relative(WorldPos{10.25, 1.0, -2.75}, eye), 0.0f));
}

TEST_CASE("overhead: a cell's bits put an edge to an eighth of a metre") {
  Map map;
  // The two western columns of sub-cells: x below the cell's middle.
  map.cover(0, 0, 2.0f, 0x3333u);
  const WorldPos eye{0.1, 0.0, 0.1};
  const gfx::OverheadParams p = gfx::overhead_params(eye, 0.0, 1);
  for (u32 i = 0; i < 4; ++i) {
    for (u32 k = 0; k < 4; ++k) {
      const WorldPos at{0.0625 + 0.125 * static_cast<f64>(i), 0.5,
                        0.0625 + 0.125 * static_cast<f64>(k)};
      CAPTURE(i);
      CAPTURE(k);
      CHECK(gfx::overhead_covered(p, map.words.data(), relative(at, eye), 0.0f) == (i < 2));
    }
  }
}

TEST_CASE("overhead: the window ends six blocks past the eye's, and the wrap is not read") {
  Map map;
  for (u32& w : map.words)
    w = gfx::overhead_word(320, 0xffffu);  // 10 m over everything
  for (const f64 x : {0.0, 3.9, 7.99, -0.01, -5.0, 1000.3}) {
    const WorldPos eye{x, 0.0, -x};
    const gfx::OverheadParams p = gfx::overhead_params(eye, 0.0, 1);
    CAPTURE(x);
    CHECK(p.frac.x >= 0.0f);
    CHECK(p.frac.x < 1.0f);
    CHECK(p.eye_cell[0] >= 0);
    CHECK(p.eye_cell[0] < static_cast<i32>(gfx::k_overhead_cells));
    const auto at = [&](f32 dx) {
      return gfx::overhead_covered(p, map.words.data(), Vec3{dx, 0.0f, 0.0f}, 0.0f);
    };
    // 48 m is inside whatever the eye's place in its block; 56 m and over is outside.
    CHECK(at(47.9f));
    CHECK(at(-47.9f));
    CHECK_FALSE(at(56.1f));
    CHECK_FALSE(at(-56.1f));
    CHECK_FALSE(at(1.0e9f));  // past an integer's range too
  }
}

TEST_CASE("overhead: moved by whole world cells a reader has the same answers") {
  // The map is two world cells a side, so a move of an odd number of them stands at the other half
  // of the map: the eye's cell there moves with the world, and nothing else of the block does.
  constexpr i64 k_wrap = static_cast<i64>(gfx::k_overhead_cells - 1);
  for (const f64 shift : {64.0, -6400.0, 420.0e3 - 32.0}) {
    const f64 cells = std::floor(shift / 64.0) * 64.0;
    const WorldPos a{12.34, 5.6, -78.9};
    const WorldPos b{a.x + cells, a.y + cells, a.z - cells};
    const gfx::OverheadParams p = gfx::overhead_params(a, 0.0, 7);
    const gfx::OverheadParams q = gfx::overhead_params(b, cells, 7);
    CAPTURE(shift);
    // An f64 four hundred kilometres out steps by 6e-11 m: the two agree to a float's last bits.
    CHECK(std::fabs(p.frac.x - q.frac.x) < 1.0e-6f);
    CHECK(std::fabs(p.frac.y - q.frac.y) < 1.0e-6f);
    const i64 moved = static_cast<i64>(cells / static_cast<f64>(gfx::k_overhead_cell_m));
    CHECK(q.eye_cell[0] == static_cast<i32>((p.eye_cell[0] + moved) & k_wrap));
    CHECK(q.eye_cell[1] == static_cast<i32>((p.eye_cell[1] - moved) & k_wrap));
    CHECK(p.first[0] == q.first[0]);
    CHECK(p.first[1] == q.first[1]);
    CHECK(std::fabs(p.base - q.base) < 1.0e-6f);
    // The same roofs over both, some of them in part, asked at every sub-cell's centre round them.
    Map here;
    Map there;
    for (i64 i = 0; i < 12; ++i) {
      const i64 x = 20 + i;
      const i64 z = -160 + (i * 5) % 7;
      const f32 top = 2.0f + 0.25f * static_cast<f32>(i);
      const u32 mask = 0xffffu >> static_cast<u32>(i);
      here.cover(x, z, top, mask);
      there.cover(x + moved, z - moved, top, mask);
    }
    u32 covered = 0;
    u32 differ = 0;
    for (u32 i = 0; i < 64; ++i) {
      for (u32 k = 0; k < 64; ++k) {
        const WorldPos at{9.0625 + 0.125 * static_cast<f64>(i), 5.6,
                          -81.0 + 0.0625 + 0.125 * static_cast<f64>(k)};
        const Vec3 rel = relative(at, a);
        const Vec3 rel_there = relative(WorldPos{at.x + cells, at.y + cells, at.z - cells}, b);
        f32 top_here = 0.0f;
        f32 top_there = 0.0f;
        const bool one = gfx::overhead_top(p, here.words.data(), Vec2{rel.x, rel.z}, top_here);
        const bool two =
            gfx::overhead_top(q, there.words.data(), Vec2{rel_there.x, rel_there.z}, top_there);
        covered += one ? 1u : 0u;
        differ += one != two || std::fabs(top_here - top_there) > 1.0e-5f ? 1u : 0u;
      }
    }
    CHECK(covered > 40);
    CHECK(differ == 0);
  }
}

TEST_CASE("overhead: rain driven under a roof's edge wets what the slanted path reaches") {
  Map map;
  // A roof 3 m up over [0, 4) by [0, 4).
  for (i64 z = 0; z < 8; ++z) {
    for (i64 x = 0; x < 8; ++x)
      map.cover(x, z, 3.0f);
  }
  const WorldPos eye{2.0, 0.0, 2.0};
  const gfx::OverheadParams p = gfx::overhead_params(eye, 0.0, 1);
  const auto dry = [&](f64 x, Vec2 slope) {
    return gfx::overhead_sheltered(p, map.words.data(), relative(WorldPos{x, 0.0, 2.0}, eye), slope,
                                   0.25f);
  };
  // No wind: the whole of the roof's plan is dry and nothing beside it is.
  CHECK(dry(0.1, Vec2{}));
  CHECK(dry(3.9, Vec2{}));
  CHECK_FALSE(dry(4.1, Vec2{}));
  // Half a metre over the ground a metre of fall, towards +x: 1.5 m of the upwind side is wet.
  CHECK_FALSE(dry(1.4, Vec2{0.5f, 0.0f}));
  CHECK(dry(1.6, Vec2{0.5f, 0.0f}));
  CHECK(dry(3.9, Vec2{0.5f, 0.0f}));
}

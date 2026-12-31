// The sun's visibility in the air under traced shadows (R465), with no device
// (docs/subsystems/volumetrics.md, "Shafts under traced shadows"): the lattice stands still in the
// world as the eye moves and crosses a 64 m cell, every cell has a place of its own, every cell is
// asked once in its frames, the filter leaves a lit neighbourhood exactly lit, and the cells a
// frame asks are all the cells its froxels read. The functions are the shader's, name for name.

#include <core/containers/vector.h>
#include <core/math/math.h>
#include <core/math/world.h>
#include <systems/volumetrics/sun_volume.h>

#include <doctest/doctest.h>
#include <test_paths.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <string>

using namespace engine;
using namespace engine::volumetrics;

namespace {

const Vec3 k_sun = normalize(Vec3{0.4f, 0.8f, 0.45f});  // slices across y

// A world place of a cell's middle, in f64, from what the card is given and the eye.
DVec3 world_of(const SunVolumeParams& p, const WorldEye& eye, u32 level, const u32 c[3]) {
  const Vec3 x = sun_volume_centre(p, level, c);
  const WorldPos e = to_world(eye);
  return DVec3{e.x + static_cast<f64>(x.x), e.y + static_cast<f64>(x.y),
               e.z + static_cast<f64>(x.z)};
}

// The buffer a frame would leave, every cell asked, for a world whose blockers are `blocked`.
template <typename Blocked>
Vector<u32> fill(const SunVolumeParams& p, const WorldEye& eye, Blocked&& blocked) {
  Vector<u32> cells;
  cells.resize(usize{p.level_words} * p.levels * 2u, 0u);
  for (u32 l = 0; l < p.levels; ++l) {
    for (u32 a = 0; a < p.side / 2u; ++a) {
      for (u32 v = 0; v < p.side; ++v) {
        for (u32 u = 0; u < p.side; ++u) {
          const u32 c[3] = {u, v, a};
          u32 bit = 0;
          const u32 word = sun_volume_word(p, l, c, bit);
          cells[word * 2u + 1u] |= 1u << bit;
          if (blocked(world_of(p, eye, l, c))) cells[word * 2u] |= 1u << bit;
        }
      }
    }
  }
  return cells;
}

// A repeatable spread of numbers in [0, 1).
struct Spread {
  u32 state = 1u;
  f32 next() {
    state = state * 1664525u + 1013904223u;
    return static_cast<f32>(state >> 8) / 16777216.0f;
  }
};

SunVolumeParams laid(const SunVolumeDesc& desc, Vec3 sun, const WorldEye& eye,
                     SunVolumeState& state) {
  SunVolumeParams p{};
  p.sun.w = 1.1f;
  p.near_m = 0.5f;
  sun_volume_layout(desc, sun, eye, state, p);
  return p;
}

}  // namespace

TEST_CASE("volumetrics: a sun volume's request is brought to one that can be made") {
  const SunVolumeDesc low = sun_volume_desc(0.01f, 0, 0, 0);
  CHECK(low.cell_m == 0.125f);
  CHECK(low.side == 64u);
  CHECK(low.levels == 1u);
  CHECK(low.refresh == 1u);
  const SunVolumeDesc high = sun_volume_desc(9.0f, 500, 50, 50);
  CHECK(high.cell_m == 1.0f);
  CHECK(high.side == 128u);
  CHECK(high.levels == k_sun_volume_max_levels);
  CHECK(high.refresh == 8u);
  CHECK(sun_volume_desc(0.3f, 64, 6, 3).cell_m == 0.25f);
  CHECK(sun_volume_desc(0.3f, 64, 6, 3).refresh == 2u);
  // Two bits a cell: the figures of the grounding page.
  CHECK(sun_volume_bytes(sun_volume_desc(0.25f, 64, 6, 1)) == 196608u);
  CHECK(sun_volume_bytes(sun_volume_desc(0.25f, 128, 5, 1)) == 1310720u);
}

TEST_CASE("volumetrics: the sun volume's axis is the sun's longest, and its order goes back") {
  CHECK(sun_volume_axis(Vec3{0.9f, 0.1f, -0.2f}) == 0u);
  CHECK(sun_volume_axis(Vec3{0.1f, -0.9f, 0.2f}) == 1u);
  CHECK(sun_volume_axis(Vec3{0.1f, 0.2f, -0.9f}) == 2u);
  CHECK(sun_volume_axis(Vec3{0.5f, 0.5f, 0.5f}) == 0u);  // the lowest of equals
  const Vec3 x{1.0f, 2.0f, 3.0f};
  for (u32 axis = 0; axis < 3; ++axis) {
    const Vec3 uva = sun_volume_to_uva(axis, x);
    CHECK(uva.z == x[axis]);
    CHECK(sun_volume_from_uva(axis, uva) == x);
  }
}

TEST_CASE("volumetrics: the sun volume's cells stand still in the world as the eye moves") {
  // 420 km out, where one float of an absolute position is 31 mm; then a quarter metre on, across
  // the corner of a 64 m cell, and across the world's own corner.
  struct Move {
    WorldPos from;
    WorldPos to;
  };
  const Move moves[] = {
      {WorldPos{420000.30, 2.0, 100.0}, WorldPos{420000.55, 2.0, 100.0}},
      {WorldPos{63.9, 2.0, -0.1}, WorldPos{64.1, 2.0, 0.1}},
      {WorldPos{-64.05, 63.95, -128.02}, WorldPos{-63.95, 64.05, -127.98}},
  };
  const Vec3 suns[] = {k_sun, normalize(Vec3{0.9f, 0.3f, 0.2f}), normalize(Vec3{-0.2f, 0.3f, -0.9f})};
  const SunVolumeDesc desc = sun_volume_desc(0.25f, 64, 6, 4);
  for (const Vec3 sun : suns) {
    for (const Move& move : moves) {
      SunVolumeState state;
      const WorldEye a = to_eye(move.from);
      const WorldEye b = to_eye(move.to);
      const SunVolumeParams before = laid(desc, sun, a, state);
      const SunVolumeParams after = laid(desc, sun, b, state);
      CHECK(before.level[0].kept == 0u);
      REQUIRE(after.level[0].kept == 1u);
      for (u32 l = 0; l < desc.levels; ++l) {
        const u32 c[3] = {30, 33, 15};  // well inside, so it is in both windows
        const u32 was[3] = {static_cast<u32>(30 + after.level[l].shift[0]),
                            static_cast<u32>(33 + after.level[l].shift[1]),
                            static_cast<u32>(15 + after.level[l].shift[2])};
        CHECK(sun_volume_kept(after, l, c));
        // One place in the world, to what a float holds of a level's half width beside the eye...
        const DVec3 now = world_of(after, b, l, c);
        const DVec3 then = world_of(before, a, l, was);
        const f64 slack = 4.0e-6 * static_cast<f64>(desc.side) *
                          static_cast<f64>(before.level[l].cell);
        CHECK(std::fabs(now.x - then.x) < slack);
        CHECK(std::fabs(now.y - then.y) < slack);
        CHECK(std::fabs(now.z - then.z) < slack);
        // ... and one place in the buffer.
        u32 bit_now = 0;
        u32 bit_then = 0;
        CHECK(sun_volume_word(after, l, c, bit_now) == sun_volume_word(before, l, was, bit_then));
        CHECK(bit_now == bit_then);
      }
    }
  }
  // The grounding page's worked example, on x (the volume's v under this sun): the point 30.125 m
  // into its 64 m cell, from an eye 32.3 m in and from one a quarter metre further.
  SunVolumeState state;
  const SunVolumeParams p = laid(desc, k_sun, to_eye(WorldPos{420000.30, 2.0, 100.0}), state);
  const SunVolumeParams q = laid(desc, k_sun, to_eye(WorldPos{420000.55, 2.0, 100.0}), state);
  CHECK(p.level[0].corner[1] == doctest::Approx(-8.05).epsilon(1e-5));
  CHECK(q.level[0].corner[1] == doctest::Approx(-8.05).epsilon(1e-5));
  CHECK(q.level[0].shift[1] == 1);
  const u32 c23[3] = {0, 23, 0};
  const u32 c22[3] = {0, 22, 0};
  CHECK(sun_volume_centre(p, 0, c23).x == doctest::Approx(-2.175).epsilon(1e-5));
  CHECK(sun_volume_centre(q, 0, c22).x == doctest::Approx(-2.425).epsilon(1e-5));
}

TEST_CASE("volumetrics: a world moved by whole cells asks the same rays with the same pattern") {
  // Whole 1024ths of a metre, so that the move is exact in f64 (world_translation_tests.cpp).
  const WorldPos here{10.3125, 1.75, -40.1875};
  const WorldPos moved{10.3125 + 64.0 * 6548.0, 1.75 - 64.0 * 3.0, -40.1875 + 64.0 * 156250.0};
  Spread spread;
  for (const f32 cell_m : {0.25f, 1.0f}) {
    const SunVolumeDesc desc = sun_volume_desc(cell_m, 64, 6, 1);
    SunVolumeState state_here;
    SunVolumeState state_moved;
    const SunVolumeParams p = laid(desc, k_sun, to_eye(here), state_here);
    const SunVolumeParams q = laid(desc, k_sun, to_eye(moved), state_moved);
    // A card's quotient of 64 m by a step may be a few units in the last place under the whole
    // number: the same block with its steps that much long has the same key. At a first cell of a
    // metre the last level's slice is 64 m, where a cut quotient would mask nothing.
    SunVolumeParams longer = q;
    for (SunVolumeLevel& level : longer.level) {
      for (u32 k = 0; k < 3; ++k) {
        level.cell = std::nextafter(level.cell, 1.0e6f);
        level.slice = std::nextafter(level.slice, 1.0e6f);
      }
    }
    u32 wrong = 0;
    for (u32 l = 0; l < desc.levels; ++l) {
      for (u32 n = 0; n < 200; ++n) {
        const u32 c[3] = {static_cast<u32>(spread.next() * 64.0f),
                          static_cast<u32>(spread.next() * 64.0f),
                          static_cast<u32>(spread.next() * 32.0f)};
        wrong += sun_volume_centre(p, l, c) == sun_volume_centre(q, l, c) ? 0u : 1u;
        u32 a[3];
        u32 b[3];
        sun_volume_cell_index(p, l, c, a);
        sun_volume_cell_index(q, l, c, b);
        u32 near_whole[3];
        sun_volume_cell_index(longer, l, c, near_whole);
        for (u32 i = 0; i < 3; ++i) {
          wrong += a[i] != b[i] ? 1u : 0u;
          wrong += a[i] != near_whole[i] ? 1u : 0u;
        }
      }
    }
    CHECK(wrong == 0u);
  }
}

TEST_CASE("volumetrics: every cell of the sun volume has a bit of its own") {
  const SunVolumeDesc desc = sun_volume_desc(0.25f, 64, 2, 1);
  SunVolumeState state;
  const SunVolumeParams p = laid(desc, k_sun, to_eye(WorldPos{-1234.5, 77.7, 910.1}), state);
  Vector<u32> seen;
  seen.resize(usize{p.level_words} * p.levels, 0u);
  u32 twice = 0;
  for (u32 l = 0; l < p.levels; ++l) {
    for (u32 a = 0; a < 32; ++a) {
      for (u32 v = 0; v < 64; ++v) {
        for (u32 u = 0; u < 64; ++u) {
          const u32 c[3] = {u, v, a};
          u32 bit = 0;
          const u32 word = sun_volume_word(p, l, c, bit);
          REQUIRE(word < seen.size());
          twice += (seen[word] >> bit) & 1u;
          seen[word] |= 1u << bit;
        }
      }
    }
  }
  CHECK(twice == 0u);
  u32 empty = 0;
  for (const u32 word : seen)
    empty += word != 0xffffffffu ? 1u : 0u;
  CHECK(empty == 0u);
}

TEST_CASE("volumetrics: every cell of the sun volume is asked once in its frames") {
  for (const u32 refresh : {1u, 2u, 4u, 8u}) {
    const SunVolumeDesc desc = sun_volume_desc(0.25f, 64, 1, refresh);
    SunVolumeState state;
    u32 asked[8][8][8] = {};
    for (u32 frame = 0; frame < refresh; ++frame) {
      const SunVolumeParams p = laid(desc, k_sun, to_eye(WorldPos{-3.0, 5.0, 7.0}), state);
      u32 of_frame = 0;
      for (u32 a = 0; a < 8; ++a) {
        for (u32 v = 0; v < 8; ++v) {
          for (u32 u = 0; u < 8; ++u) {
            const u32 c[3] = {u, v, a};
            if (!sun_volume_turn(p, 0, c)) continue;
            ++asked[a][v][u];
            ++of_frame;
          }
        }
      }
      CHECK(of_frame == 512u / refresh);  // an even share a frame
    }
    u32 wrong = 0;
    for (const auto& slice : asked)
      for (const auto& row : slice)
        for (const u32 n : row)
          wrong += n != 1u ? 1u : 0u;
    CHECK(wrong == 0u);
  }
}

TEST_CASE("volumetrics: a jump of the sun, a turned axis and a stopped volume keep nothing") {
  const SunVolumeDesc desc = sun_volume_desc(0.25f, 64, 2, 8);
  const WorldEye eye = to_eye(WorldPos{1.0, 2.0, 3.0});
  SunVolumeState state;
  (void)laid(desc, k_sun, eye, state);
  CHECK(laid(desc, k_sun, eye, state).level[1].kept == 1u);
  // A real day's quarter of a second is some 0.001 degrees; an hour's jump is fifteen.
  CHECK(laid(desc, normalize(k_sun + Vec3{1.0e-5f, 0.0f, 0.0f}), eye, state).level[1].kept == 1u);
  CHECK(laid(desc, normalize(k_sun + Vec3{0.1f, 0.0f, 0.0f}), eye, state).level[1].kept == 0u);
  CHECK(laid(desc, normalize(Vec3{0.9f, 0.3f, 0.2f}), eye, state).level[1].kept == 0u);
  state.valid = false;
  CHECK(laid(desc, normalize(Vec3{0.9f, 0.3f, 0.2f}), eye, state).level[1].kept == 0u);
}

TEST_CASE("volumetrics: the sun volume's spline is a share of one, the same from either side") {
  for (u32 i = 0; i <= 64; ++i) {
    const f32 t = static_cast<f32>(i) / 64.0f;
    f32 w[4];
    f32 m[4];
    sun_volume_spline(t, w);
    sun_volume_spline(1.0f - t, m);
    CHECK(w[0] + w[1] + w[2] + w[3] == doctest::Approx(1.0).epsilon(1e-6));
    for (u32 k = 0; k < 4; ++k) {
      CHECK(w[k] >= 0.0f);
      CHECK(w[k] == doctest::Approx(static_cast<f64>(m[3 - k])).epsilon(1e-6));
    }
  }
}

TEST_CASE("volumetrics: lit air reads exactly lit and shaded air exactly dark, at every level") {
  const Vec3 suns[] = {k_sun, normalize(Vec3{0.9f, 0.3f, 0.2f}), normalize(Vec3{-0.2f, 0.3f, -0.9f})};
  const SunVolumeDesc desc = sun_volume_desc(0.25f, 64, 3, 1);
  const WorldEye eye = to_eye(WorldPos{420000.3, -17.2, 63.99});
  for (const Vec3 sun : suns) {
    SunVolumeState state;
    const SunVolumeParams p = laid(desc, sun, eye, state);
    const Vector<u32> lit = fill(p, eye, [](DVec3) { return false; });
    const Vector<u32> dark = fill(p, eye, [](DVec3) { return true; });
    // As far as the last level answers alone: 20 cells of a metre.
    const f32 reach = 20.0f * p.level[2].cell;
    Spread spread;
    u32 missing = 0;
    u32 wrong = 0;
    for (u32 i = 0; i < 4000; ++i) {
      // Half the points in the first level's reach, so every level is read.
      const f32 r = (i & 1u) != 0 ? reach : 0.25f * reach;
      const Vec3 x{(spread.next() * 2.0f - 1.0f) * r, (spread.next() * 2.0f - 1.0f) * r,
                   (spread.next() * 2.0f - 1.0f) * r};
      wrong += sun_volume_lit(p, lit.data(), x, &missing) != 1.0f ? 1u : 0u;
      // Two levels' mix of nothing and nothing is nothing.
      wrong += sun_volume_lit(p, dark.data(), x, &missing) != 0.0f ? 1u : 0u;
    }
    CHECK(wrong == 0u);
    CHECK(missing == 0u);  // every cell a read wants is inside its window
    // Past the last level the air is lit, and it fades to it.
    CHECK(sun_volume_lit(p, dark.data(), Vec3{0.0f, 25.0f, 0.0f}) == 1.0f);
    const f32 half_way = sun_volume_lit(p, dark.data(), Vec3{0.0f, 22.0f, 0.0f});
    CHECK(half_way == doctest::Approx(0.5).epsilon(1e-4));
  }
}

TEST_CASE("volumetrics: open air over flat ground is lit but for a low sun's bounded loss") {
  // Level ground at zero, whose rays from under it are blocked and from over it are not.
  const f32 eye_height = 1.75f;
  const WorldEye eye = to_eye(WorldPos{10.3125, 1.75, -40.1875});
  const SunVolumeDesc desc = sun_volume_desc(0.25f, 64, 3, 1);
  const auto read = [&](Vec3 sun, bool low) {
    SunVolumeState state;
    const SunVolumeParams p = laid(desc, sun, eye, state);
    const Vector<u32> cells = fill(p, eye, [](DVec3 x) { return x.y < 0.0; });
    Spread spread;
    f32 darkest = 1.0f;
    u32 wrong = 0;
    for (u32 i = 0; i < 4000; ++i) {
      const f32 height = 0.01f + spread.next() * 6.0f;
      const Vec3 x{(spread.next() * 2.0f - 1.0f) * 19.0f, height - eye_height,
                   (spread.next() * 2.0f - 1.0f) * 19.0f};
      const f32 lit = sun_volume_lit(p, cells.data(), x);
      darkest = std::min(darkest, lit);
      u32 level = 0;
      f32 next = 0.0f;
      const f32 r = std::max({std::fabs(x.x), std::fabs(x.y), std::fabs(x.z)});
      REQUIRE(sun_volume_pick(p, r, level, next));
      // The spline's two cells, of the coarser level where two are mixed.
      const f32 two_cells = p.level[level].cell * (next > 0.0f ? 4.0f : 2.0f);
      if (!low || height > two_cells) wrong += lit != 1.0f ? 1u : 0u;
    }
    CHECK(wrong == 0u);
    return darkest;
  };
  // Level slices, and only those sunward of the point: nothing under the ground is read.
  CHECK(read(k_sun, false) == 1.0f);
  // Upright slices (the sun 15 degrees up): over two cells nothing is, and under that at most the
  // half of the spline's weight that lies below its middle, since this ground is a step of the
  // lattice at every level (just above a plane of points it can be five sixths). It is the
  // lattice's error and not physics: open air is lit. A stated limit.
  const f32 darkest = read(normalize(Vec3{0.9f, 0.25f, 0.2f}), true);
  CHECK(darkest < 1.0f);
  CHECK(darkest > 0.49f);
}

TEST_CASE("volumetrics: a roof's shadow in the air lies along the sun and stays where the roof is") {
  // A roof six metres square, asked of the world and not of the eye.
  // Its edges are off the lattice's quarter metres, so no cell's ray meets one to the last bit.
  const DVec3 roof{420000.53, 14.0, -200.0};
  const auto blocked = [&](DVec3 x) {
    if (x.y >= roof.y) return false;
    const f64 up = (roof.y - x.y) / static_cast<f64>(k_sun.y);
    const f64 hit_x = x.x + static_cast<f64>(k_sun.x) * up;
    const f64 hit_z = x.z + static_cast<f64>(k_sun.z) * up;
    return std::fabs(hit_x - roof.x) < 3.0 && std::fabs(hit_z - roof.z) < 3.0;
  };
  // A place `down` metres along the sun's line from the roof, `aside` metres off it along x.
  const auto place = [&](f64 down, f64 aside) {
    return DVec3{roof.x - static_cast<f64>(k_sun.x) * down + aside,
                 roof.y - static_cast<f64>(k_sun.y) * down,
                 roof.z - static_cast<f64>(k_sun.z) * down};
  };
  const SunVolumeDesc desc = sun_volume_desc(0.25f, 64, 3, 1);
  const WorldPos eyes[] = {WorldPos{420000.0, 11.7, -200.0}, WorldPos{420000.27, 11.75, -199.6}};
  const f64 asides[] = {0.0, 2.2, 2.8, 3.0, 3.2, 3.8, 5.0};
  f32 read[2][7] = {};
  for (u32 e = 0; e < 2; ++e) {
    const WorldEye eye = to_eye(eyes[e]);
    SunVolumeState state;
    const SunVolumeParams p = laid(desc, k_sun, eye, state);
    const Vector<u32> cells = fill(p, eye, blocked);
    const auto at = [&](DVec3 x) {
      const Vec3 from{static_cast<f32>(x.x - eyes[e].x), static_cast<f32>(x.y - eyes[e].y),
                      static_cast<f32>(x.z - eyes[e].z)};
      return sun_volume_lit(p, cells.data(), from);
    };
    for (u32 i = 0; i < 7; ++i)
      read[e][i] = at(place(2.0, asides[i]));
    CHECK(read[e][0] == 0.0f);  // under the middle
    CHECK(read[e][6] == 1.0f);  // two metres past the edge
    for (u32 i = 1; i < 7; ++i)
      CHECK(read[e][i] >= read[e][i - 1] - 1.0e-5f);
    // The edge itself: between the two (two thirds a cell at its steepest, half a cell of the
    // lattice's own place), over the spline's cells and no wider.
    CHECK(read[e][3] > 0.1f);
    CHECK(read[e][3] < 0.9f);
    CHECK(read[e][1] < 0.01f);
    CHECK(read[e][5] > 0.99f);
    CHECK(at(place(-1.0, 0.0)) == 1.0f);  // the air over it
  }
  // The eye moved, inside the finest level both times: the same air has the same shadow. This is
  // what a slow turn rests on, which moves no eye and so no cell at all.
  for (u32 i = 0; i < 7; ++i)
    CHECK(read[0][i] == doctest::Approx(static_cast<f64>(read[1][i])).epsilon(1e-3));
}

TEST_CASE("volumetrics: a frame asks every cell its froxels read, and few of the others") {
  const SunVolumeDesc desc = sun_volume_desc(0.25f, 64, 3, 1);
  const WorldEye eye = to_eye(WorldPos{10.3, 1.7, -40.2});
  renderer::FramePassView view;
  view.source_width = 640;
  view.source_height = 360;
  view.width = 640;
  view.height = 360;
  view.view_proj = perspective_reversed_z(1.047f, 16.0f / 9.0f, 0.05f) *
                   look_at(Vec3{}, Vec3{0.3f, -0.1f, -1.0f}, Vec3{0.0f, 1.0f, 0.0f});
  view.clip_to_eye = inverse(view.view_proj);
  const Vec3 suns[] = {k_sun, normalize(Vec3{0.9f, 0.25f, 0.2f}), normalize(Vec3{0.2f, 0.3f, -0.9f})};
  for (const Vec3 sun : suns) {
    SunVolumeState state;
    SunVolumeParams p = laid(desc, sun, eye, state);
    p.view_count = 1;
    sun_volume_view(view, 160, 90, p.view[0]);
    REQUIRE(p.view[0].width == 640u);
    REQUIRE(p.view[0].tile_w == 32u);
    REQUIRE(p.view[0].tile_h == 30u);
    // A wall 4 m off over the picture's left half, open ground at 15 m over the right.
    f32 tiles[k_sun_tiles];
    for (u32 y = 0; y < k_sun_tiles_y; ++y)
      for (u32 x = 0; x < k_sun_tiles_x; ++x)
        tiles[y * k_sun_tiles_x + x] = x < k_sun_tiles_x / 2 ? 4.0f : 15.0f;
    Vector<u32> cells;
    cells.resize(usize{p.level_words} * p.levels * 2u, 0u);
    u32 asked = 0;
    for (u32 l = 0; l < p.levels; ++l) {
      for (u32 a = 0; a < 32; ++a) {
        for (u32 v = 0; v < 64; ++v) {
          for (u32 u = 0; u < 64; ++u) {
            const u32 c[3] = {u, v, a};
            if (!sun_volume_needed(p, tiles, l, c)) continue;
            u32 bit = 0;
            const u32 word = sun_volume_word(p, l, c, bit);
            cells[word * 2u + 1u] |= 1u << bit;
            ++asked;
          }
        }
      }
    }
    MESSAGE("asked " << asked << " of " << p.levels * 131072u << " cells");
    CHECK(asked < p.levels * 131072u / 3u);
    // Every point a pixel can read: a froxel column to either side of it, and as deep as the slice
    // behind its surface.
    Spread spread;
    u32 missing = 0;
    for (u32 i = 0; i < 20000; ++i) {
      const f32 px = spread.next() * 2.0f - 1.0f;
      const f32 py = spread.next() * 2.0f - 1.0f;
      const f32 far_m = px < 0.0f ? 4.0f : 15.0f;
      const f32 nx = std::clamp(px + (spread.next() * 2.0f - 1.0f) * p.view[0].column_x, -0.99f, 0.99f);
      const f32 ny = std::clamp(py + (spread.next() * 2.0f - 1.0f) * p.view[0].column_y, -0.98f, 0.98f);
      const Vec4 h = view.clip_to_eye * Vec4{nx, ny, 0.5f, 1.0f};
      const Vec3 dir = normalize(h.xyz() * (1.0f / h.w));
      const f32 d = p.near_m + spread.next() * (far_m * p.sun.w - p.near_m) * 0.9999f;
      (void)sun_volume_lit(p, cells.data(), dir * d, &missing);
    }
    CHECK(missing == 0u);
  }
}

// Every source the fill lights by the sun asks the volume where there is one: in medium.slang's text
// each gather of the maps, but the function's own line, stands on the other side of an
// `#ifdef MEDIUM_SUN_VOLUME`, and each side is there once a source (the dust's line, which the plumes
// and the smoke share, and the water fog's, R466). A source added with the maps alone is red here.
TEST_CASE("volumetrics: every light the medium's fill takes from the sun has the volume's side") {
  const std::string path =
      test::data_path(ENGINE_SOURCE_DIR "/systems/volumetrics/shaders/medium.slang",
                      "systems/volumetrics/shaders/medium.slang");
  if (!test::path_exists(path)) {
    MESSAGE("not in this bundle: " << path);
    return;
  }
  std::ifstream file(path);
  REQUIRE(file.good());
  u32 maps = 0;
  u32 volumes = 0;
  u32 number = 0;
  u32 depth = 0;  // inside such a block, 1 and one more for each condition nested in it
  bool other = false;  // past the block's own #else
  std::string line;
  while (std::getline(file, line)) {
    ++number;
    const usize first = line.find_first_not_of(" \t");
    const std::string text = first == std::string::npos ? std::string() : line.substr(first);
    if (depth == 0 && text.rfind("#ifdef MEDIUM_SUN_VOLUME", 0) == 0) {
      depth = 1;
      other = false;
      continue;
    }
    if (depth != 0) {
      if (text.rfind("#if", 0) == 0) ++depth;
      if (text.rfind("#endif", 0) == 0) --depth;
      if (depth == 1 && text.rfind("#else", 0) == 0) other = true;
    }
    if (text.rfind("//", 0) == 0) continue;
    if (line.find("sun_volume_lit(") != std::string::npos) {
      ++volumes;
      CHECK_MESSAGE((depth != 0 && !other), "line " << number << ": " << line);
    }
    if (line.find("medium_cascade(") != std::string::npos &&
        text.rfind("float medium_cascade(", 0) != 0) {
      ++maps;
      CHECK_MESSAGE((depth != 0 && other), "line " << number << ": " << line);
    }
  }
  CHECK(depth == 0u);
  CHECK(maps == 2u);
  CHECK(volumes == 2u);
}

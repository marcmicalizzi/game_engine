// The edge filter's rule on the CPU (roadmap R478; systems/renderer/edge_filter.h, which
// shaders/edge_filter.slang repeats; docs/experiments/one-frame-edge-filter.md). No device: a case
// draws its own picture of visibility words and asks what each pixel takes of its neighbours.
//
// Two colours meet at most edges below, so a filtered picture is one number a pixel: how much of
// the front colour it shows, 0 or 1 as drawn.

#include "../src/edge_filter_pass.h"

#include <core/containers/vector.h>
#include <core/math/math.h>
#include <domain/gfx/display.h>
#include <domain/gfx/view_ray.h>
#include <foundation/image/exr.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/edge_filter.h>
#include <systems/renderer/lighting.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/view_set.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <string>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr u32 k_size = 64;
constexpr f32 k_pitch = 0.0005346f;  // the 3840 x 2160, 60 degree target's, radians a pixel

u64 word_of(f32 depth, u32 id) {
  return (u64{std::bit_cast<u32>(depth)} << 32) | id;
}

// A picture of words, how many of them a rule loaded, and whether it ever asked for one outside.
struct Words {
  Vector<u64> data;
  mutable u32 loads = 0;
  mutable u32 outside = 0;
  Words() { data.resize(k_size * k_size); }
  u64& at(u32 x, u32 y) { return data[y * k_size + x]; }
  u64 operator()(i32 x, i32 y) const {
    ++loads;
    const i32 size = static_cast<i32>(k_size);
    if (x < 0 || y < 0 || x >= size || y >= size) {
      ++outside;
      return 0;
    }
    return data[static_cast<u32>(y) * k_size + static_cast<u32>(x)];
  }
};

EdgeView square_view() {
  EdgeView view;
  view.visibility = 1;  // the words are the functor's; not 0, as a view that is filtered
  view.width = k_size;
  view.height = k_size;
  view.pitch_x = view.pitch_y = k_pitch;
  view.origin_x = view.origin_y = -0.5f * static_cast<f32>(k_size - 1) * k_pitch;
  return view;
}

// The front colour's share of a pixel after the filter, from `front`, its 0 or 1 as drawn.
template <class Front>
f64 filtered(const EdgeView& view, const Words& words, const Front& front, i32 x, i32 y) {
  const EdgeWeights w = edge_weights(view, words, x, y);
  const f64 own = front(x, y);
  f64 out = own * (1.0 - static_cast<f64>(w.sum()));
  if (w.above > 0.0f) out += static_cast<f64>(w.above) * front(x, y - 1);
  if (w.below > 0.0f) out += static_cast<f64>(w.below) * front(x, y + 1);
  if (w.left > 0.0f) out += static_cast<f64>(w.left) * front(x - 1, y);
  if (w.right > 0.0f) out += static_cast<f64>(w.right) * front(x + 1, y);
  return out;
}

// Everything under the line y = start + x / run (rows run down) is a surface ten metres off in
// front of nothing, sampled at the pixels' centres.
struct Slope {
  f64 start = 0.0;
  f64 run = 1.0;
  f64 height(f64 x) const { return start + x / run; }
  bool under(i32 x, i32 y) const {
    return static_cast<f64>(y) + 0.5 > height(static_cast<f64>(x) + 0.5);
  }
  f64 operator()(i32 x, i32 y) const { return under(x, y) ? 1.0 : 0.0; }
  // The surface's share of the pixel's square: the true picture, by the midpoint rule over 512
  // columns, whose error for a line is far under the margins below.
  f64 coverage(i32 x, i32 y) const {
    f64 sum = 0.0;
    for (u32 k = 0; k < 512; ++k) {
      const f64 h = height(static_cast<f64>(x) + (static_cast<f64>(k) + 0.5) / 512.0);
      sum += std::clamp(static_cast<f64>(y) + 1.0 - h, 0.0, 1.0);
    }
    return sum / 512.0;
  }
};

Words draw(const Slope& slope) {
  Words words;
  for (u32 y = 0; y < k_size; ++y) {
    for (u32 x = 0; x < k_size; ++x) {
      if (slope.under(static_cast<i32>(x), static_cast<i32>(y)))
        words.at(x, y) = word_of(0.01f, 0x100);
    }
  }
  return words;
}

// A tunable set for the length of a scope.
struct ScopedTunable {
  tunables::Tunable* tunable = nullptr;
  std::string previous;
  ScopedTunable(const char* name, const char* value) {
    tunable = tunables::find(name);
    REQUIRE_MESSAGE(tunable != nullptr, name);
    tunable->append_value(previous);
    REQUIRE(tunable->set_from_text(value));
  }
  ~ScopedTunable() {
    if (tunable != nullptr) (void)tunable->set_from_text(previous);
  }
};

EdgeKind turned(EdgeKind kind) {
  if (kind == EdgeKind::FirstNearer) return EdgeKind::SecondNearer;
  if (kind == EdgeKind::SecondNearer) return EdgeKind::FirstNearer;
  return kind;
}

}  // namespace

TEST_CASE("edge filter: an edge read from its other end is the same edge, to the bit") {
  // Words that are neither like nor unlike by design: depths from a small generator over a range
  // that gives breaks, creases and joins, ids that repeat, and holes.
  u32 state = 0x2545F491u;
  const auto next = [&]() {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
  };
  u32 kinds[4] = {};
  for (u32 round = 0; round < 20000; ++round) {
    u64 w[4];
    const u32 spread = 1u << (next() % 20u);
    for (u64& word : w) {
      const f32 depth = 0.01f + 1e-9f * static_cast<f32>(next() % spread);
      word = next() % 9u == 0u ? 0 : word_of(depth, next() % 3u);
    }
    const f32 along = 1e-3f * static_cast<f32>(next() % 1001u) - 0.5f;
    const f32 across = 1e-3f * static_cast<f32>(next() % 1001u) - 0.5f;
    const EdgeKind one = edge_between(w[0], w[1], w[2], w[3], k_pitch, along, across);
    const EdgeKind other = edge_between(w[3], w[2], w[1], w[0], k_pitch, -along, across);
    REQUIRE(other == turned(one));
    ++kinds[static_cast<u32>(one)];
  }
  MESSAGE("none " << kinds[0] << ", first " << kinds[1] << ", second " << kinds[2] << ", crease "
                  << kinds[3]);
  CHECK(kinds[0] > 0);
  CHECK(kinds[1] > 0);
  CHECK(kinds[2] > 0);
}

TEST_CASE("edge filter: one triangle and one plane hold no edge; a break and a corner do") {
  // Depth along the line for a plane of relative slope g a unit of tangent, at pixel i from the
  // pair's middle, whose own tangent is 0.
  const auto plane = [](f32 g, f32 pixels) { return 0.01f * (1.0f + g * k_pitch * pixels); };
  for (const f32 g : {0.0f, 0.7f, -2.0f, 12.0f}) {
    CAPTURE(g);
    // Four tiles of one ground, each its own instance: joined, however steeply it is seen.
    CHECK(edge_between(word_of(plane(g, -1.5f), 1), word_of(plane(g, -0.5f), 2),
                       word_of(plane(g, 0.5f), 3), word_of(plane(g, 1.5f), 4), k_pitch, 0.0f,
                       0.0f) == EdgeKind::None);
  }
  // One triangle is never an edge, whatever its depths say.
  CHECK(edge_between(word_of(0.01f, 5), word_of(0.01f, 5), word_of(0.002f, 5), word_of(0.002f, 5),
                     k_pitch, 0.0f, 0.0f) == EdgeKind::None);
  // Nothing behind, and nothing at all.
  CHECK(edge_between(0, word_of(0.01f, 5), 0, 0, k_pitch, 0.0f, 0.0f) == EdgeKind::FirstNearer);
  CHECK(edge_between(0, 0, word_of(0.01f, 5), 0, k_pitch, 0.0f, 0.0f) == EdgeKind::SecondNearer);
  CHECK(edge_between(0, 0, 0, word_of(0.01f, 5), k_pitch, 0.0f, 0.0f) == EdgeKind::None);
  // A second wall face on, five footprints behind the first, is a break; half of one is not.
  const auto behind = [](f32 footprints) { return 0.01f / (1.0f + footprints * k_pitch); };
  const auto step = [&](f32 footprints) {
    const f32 d = behind(footprints);
    return edge_between(word_of(0.01f, 1), word_of(0.01f, 1), word_of(d, 2), word_of(d, 2), k_pitch,
                        0.0f, 0.0f);
  };
  CHECK(step(5.0f) == EdgeKind::FirstNearer);
  CHECK(step(0.5f) == EdgeKind::None);
  // Two walls meeting at the middle, each turned from the eye by half the angle: with u and v 0 the
  // slope of a wall turned by t is tan t.
  const auto corner = [&](f32 degrees) {
    const f32 g = std::tan(0.5f * radians(degrees));
    return edge_between(word_of(plane(g, -1.5f), 1), word_of(plane(g, -0.5f), 1),
                        word_of(plane(-g, 0.5f), 2), word_of(plane(-g, 1.5f), 2), k_pitch, 0.0f,
                        0.0f);
  };
  CHECK(corner(90.0f) == EdgeKind::Crease);
  CHECK(corner(40.0f) == EdgeKind::Crease);
  CHECK(corner(20.0f) == EdgeKind::None);
}

TEST_CASE("edge filter: a share is within a half, and a step gives as much as it takes") {
  for (i32 run = 1; run <= k_edge_reach; ++run) {
    CAPTURE(run);
    f64 first = 0.0;
    f64 second = 0.0;
    for (i32 a = 0; a < run; ++a) {
      const EdgeShare s = edge_share(EdgeEnd{a, 1}, EdgeEnd{run - 1 - a, -1});
      CHECK(s.first >= 0.0f);
      CHECK(s.second >= 0.0f);
      CHECK(s.first + s.second < 0.5f);
      first += static_cast<f64>(s.first);
      second += static_cast<f64>(s.second);
      // Read from the other end it is the same step.
      const EdgeShare r = edge_share(EdgeEnd{run - 1 - a, -1}, EdgeEnd{a, 1});
      CHECK(std::fabs(r.first - s.first) <= 1e-6f);
      CHECK(std::fabs(r.second - s.second) <= 1e-6f);
    }
    // Each half of a step is a triangle half a pixel high and half the step long.
    CHECK(std::fabs(first - run / 8.0) <= 1e-5);
    CHECK(std::fabs(second - run / 8.0) <= 1e-5);
    // Beside the step's end: a half less half of one part in its length.
    if (run >= 2) {
      const EdgeShare end = edge_share(EdgeEnd{0, 1}, EdgeEnd{run - 1, -1});
      CHECK(std::fabs(static_cast<f64>(end.first) - (0.5 - 0.5 / run)) <= 1e-6);
    }
  }
  // Ends that turn alike, and ends that do not turn, give nothing at all.
  for (const i32 turn : {-1, 0, 1}) {
    const EdgeShare s = edge_share(EdgeEnd{0, turn}, EdgeEnd{3, turn});
    CHECK(s.first == 0.0f);
    CHECK(s.second == 0.0f);
  }
  // The pixel's own part never falls under a half, and an axis's tie is taken by halves.
  const EdgeWeights over = edge_choose(EdgeWeights{0.4f, 0.4f, 0.1f, 0.0f});
  CHECK(over.sum() <= 0.5f + 1e-6f);
  CHECK(over.left == 0.0f);
  const EdgeWeights tie = edge_choose(EdgeWeights{0.125f, 0.0f, 0.0f, 0.125f});
  CHECK(tie.above == 0.0625f);
  CHECK(tie.right == 0.0625f);
}

// The far half's nothing is 0 and not a rounding: a share over 0, however small, sends a pixel
// through the mix. The near half's is over 0 to its last pixel, so the cut is at the middle.
TEST_CASE("edge filter: one end gives its step's near half a share and the far half exactly none") {
  for (i32 run = 1; run <= 2 * k_edge_reach + 1; ++run) {
    CAPTURE(run);
    for (i32 a = 0; a < run; ++a) {
      if (a > k_edge_reach || run - 1 - a > k_edge_reach) continue;  // past what a walk returns
      CAPTURE(a);
      const EdgeEnd turned{a, 1};
      const EdgeEnd straight{run - 1 - a, 0};
      const bool near_half = 2 * a < run;
      const EdgeShare from_a = edge_share(turned, straight);
      const EdgeShare from_b = edge_share(straight, turned);
      CHECK((from_a.first > 0.0f) == near_half);
      CHECK((from_b.first > 0.0f) == near_half);
      if (!near_half) {
        CHECK(from_a.first == 0.0f);
        CHECK(from_b.first == 0.0f);
      }
      CHECK(from_a.second == 0.0f);
      CHECK(from_b.second == 0.0f);
    }
  }
}

TEST_CASE("edge filter: a slanted silhouette is its true coverage to half a step's rise") {
  const EdgeView view = square_view();
  for (const i32 run : {2, 3, 4, 6, 8}) {
    for (u32 k = 0; k < 8; ++k) {
      CAPTURE(run);
      CAPTURE(k);
      // Off the lattice by a hundredth, so no sample lies on the line.
      const Slope slope{10.01 + 0.125 * k, static_cast<f64>(run)};
      const Words words = draw(slope);
      f64 worst = 0.0;
      f64 error = 0.0;
      f64 drawn = 0.0;
      // Ten columns in from either side, where every step's two ends are inside the view.
      for (i32 y = 4; y < static_cast<i32>(k_size) - 4; ++y) {
        for (i32 x = 10; x < static_cast<i32>(k_size) - 10; ++x) {
          const f64 truth = slope.coverage(x, y);
          const f64 e = std::fabs(filtered(view, words, slope, x, y) - truth);
          worst = std::max(worst, e);
          error += e;
          drawn += std::fabs(slope(x, y) - truth);
        }
      }
      // The guessed line crosses half a pixel at the step's ends and the true one somewhere in the
      // column beside them: half a column off at most, which is 1 / (2 run) of a pixel in height.
      CHECK(worst <= 0.5 / run + 2e-3);
      CHECK(error < drawn);
    }
  }
}

TEST_CASE("edge filter: a silhouette that slides moves a pixel by a step's rise, not by all") {
  const EdgeView view = square_view();
  for (const i32 run : {2, 4, 8}) {
    CAPTURE(run);
    f64 worst = 0.0;
    f64 worst_drawn = 0.0;
    Slope last{10.003, static_cast<f64>(run)};
    Words last_words = draw(last);
    for (u32 k = 1; k <= 16; ++k) {
      const Slope slope{10.003 + 0.0625 * k, static_cast<f64>(run)};  // under a column a move
      const Words words = draw(slope);
      for (i32 y = 4; y < static_cast<i32>(k_size) - 4; ++y) {
        for (i32 x = 10; x < static_cast<i32>(k_size) - 10; ++x) {
          worst = std::max(worst, std::fabs(filtered(view, words, slope, x, y) -
                                            filtered(view, last_words, last, x, y)));
          worst_drawn = std::max(worst_drawn, std::fabs(slope(x, y) - last(x, y)));
        }
      }
      last = slope;
      last_words = words;
    }
    CHECK(worst_drawn == 1.0);
    CHECK(worst <= 1.0 / run + 1e-5);
  }
}

TEST_CASE("edge filter: a slope of even steps keeps the picture's light") {
  const EdgeView view = square_view();
  for (const i32 run : {2, 4, 8}) {
    CAPTURE(run);
    const Slope slope{10.01, static_cast<f64>(run)};
    const Words words = draw(slope);
    f64 before = 0.0;
    f64 after = 0.0;
    // Whole steps of the staircase, so each one's two halves are both inside.
    for (i32 y = 2; y < static_cast<i32>(k_size) - 2; ++y) {
      for (i32 x = 16; x < 48; ++x) {
        before += slope(x, y);
        after += filtered(view, words, slope, x, y);
      }
    }
    CHECK(std::fabs(after - before) <= 1e-3);
  }
}

TEST_CASE("edge filter: a lone pixel, a level line, a box and a sign's face are left as drawn") {
  const EdgeView view = square_view();
  const auto untouched = [&](const Words& words) {
    u32 moved = 0;
    for (i32 y = 0; y < static_cast<i32>(k_size); ++y)
      for (i32 x = 0; x < static_cast<i32>(k_size); ++x)
        moved += edge_weights(view, words, x, y).sum() != 0.0f ? 1u : 0u;
    return moved == 0;
  };
  Words lone;
  lone.at(20, 20) = word_of(0.01f, 0x100);
  CHECK(untouched(lone));

  Words line;  // one pixel wide, across the whole view and up it
  for (u32 i = 0; i < k_size; ++i) {
    line.at(i, 30) = word_of(0.01f, 0x100);
    line.at(12, i) = word_of(0.01f, 0x100);
  }
  CHECK(untouched(line));

  Words box;  // square to the picture: four corners, no step
  for (u32 y = 20; y < 40; ++y)
    for (u32 x = 20; x < 26; ++x)
      box.at(x, y) = word_of(0.01f, 0x100);
  CHECK(untouched(box));

  // A sign seen at a slant: two triangles of one quad over the whole view, whatever is painted on
  // it. Its words are all the filter sees, so no letter is an edge.
  Words sign;
  for (u32 y = 0; y < k_size; ++y) {
    for (u32 x = 0; x < k_size; ++x) {
      const f32 depth = 0.01f * (1.0f + 1.5f * k_pitch * static_cast<f32>(x) -
                                 0.8f * k_pitch * static_cast<f32>(y));
      sign.at(x, y) = word_of(depth, x + y < k_size ? 0x100u : 0x101u);
    }
  }
  CHECK(untouched(sign));
}

TEST_CASE("edge filter: a slanted line one pixel wide keeps each column's light and half of each") {
  const EdgeView view = square_view();
  for (const i32 run : {2, 4, 7}) {
    CAPTURE(run);
    Words words;
    const auto line = [run](i32 x, i32 y) { return y == 10 + x / run ? 1.0 : 0.0; };
    for (i32 y = 0; y < static_cast<i32>(k_size); ++y)
      for (i32 x = 0; x < static_cast<i32>(k_size); ++x)
        if (line(x, y) != 0.0)
          words.at(static_cast<u32>(x), static_cast<u32>(y)) = word_of(0.01f, 0x100);
    u32 spread = 0;
    for (i32 x = 16; x < 48; ++x) {
      f64 column = 0.0;
      for (i32 y = 4; y < static_cast<i32>(k_size) - 4; ++y) {
        const f64 light = filtered(view, words, line, x, y);
        column += light;
        if (line(x, y) != 0.0) {
          CHECK(light >= 0.5 - 1e-6);
          spread += light < 1.0 ? 1u : 0u;
        }
      }
      CHECK(std::fabs(column - 1.0) <= 1e-5);
    }
    CHECK(spread > 0);
  }
}

TEST_CASE("edge filter: a pixel loads eight words where nothing meets, and never past the cap") {
  const EdgeView view = square_view();
  Words flat;
  for (u64& w : flat.data)
    w = word_of(0.01f, 0x100);
  (void)edge_weights(view, flat, 30, 30);
  CHECK(flat.loads == 8);
  u32 most = 0;
  u32 outside = 0;
  const auto count = [&](const Words& words) {
    for (i32 y = 0; y < static_cast<i32>(k_size); ++y) {
      for (i32 x = 0; x < static_cast<i32>(k_size); ++x) {
        words.loads = 0;
        (void)edge_weights(view, words, x, y);
        most = std::max(most, words.loads);
      }
    }
    outside += words.outside;
  };
  count(draw(Slope{10.01, 8.0}));
  count(draw(Slope{10.01, 1.0}));
  // Two lines that cross run past the reach on all four sides of the pixel they share.
  Words cross;
  for (u32 i = 0; i < k_size; ++i) {
    cross.at(i, 30) = word_of(0.01f, 0x100);
    cross.at(30, i) = word_of(0.01f, 0x101);
  }
  count(cross);
  Words board;  // every pixel an edge on every side
  for (u32 y = 0; y < k_size; ++y)
    for (u32 x = 0; x < k_size; ++x)
      if (((x ^ y) & 1u) != 0u) board.at(x, y) = word_of(0.01f, 0x100);
  count(board);
  MESSAGE("the most words a pixel loaded: " << most << " of " << k_edge_max_loads);
  CHECK(most > 8);
  CHECK(most <= k_edge_max_loads);
  CHECK(outside == 0);  // up to the view's own border, no word past it is asked for
}

// How a drawn case has to read the stand-in sky's clear on an scRGB target ("edge filter: a display
// look tones each pixel before the mix", edge_filter_frame_tests.cpp), by the arithmetic of the
// stores alone. The clear is kept as a half float twice: in the linear image at its own light,
// which is what a tap reads, and in the target at 200 / 80 of it, which is what a pixel nobody
// mixes shows. The case's bound is two stores: the surface's in the unfiltered picture and the
// mixed pixel's. A reference that takes the clear from the target brings a third. It is outside the
// bound where the store of a drawn pixel cuts, and by as much as a card has shown where a clear's
// does too. One that takes the clear from the linear image is inside, whether a card rounds a
// clear, or a drawn pixel, to the nearest or cuts it.
TEST_CASE("edge filter: a mix with the clear reads the half the shader reads") {
  // What a half float holds of a positive value: the nearest, or the last one not over it.
  const auto stored = [](f32 value, bool cut) {
    const u16 half = image::half_from_f32(value);
    const f32 nearest = image::f32_from_half(half);
    if (!cut || nearest <= value) return nearest;
    return image::f32_from_half(static_cast<u16>(half - 1u));
  };
  REQUIRE(stored(1.0f, true) == 1.0f);
  REQUIRE(stored(1.0f + 0.75f / 1024.0f, false) == 1.0f + 1.0f / 1024.0f);
  REQUIRE(stored(1.0f + 0.75f / 1024.0f, true) == 1.0f);
  const f32 scale = gfx::k_default_paper_white_nits / gfx::k_scrgb_unit_nits;
  REQUIRE(scale == 2.5f);  // a power of two would store the two clears alike
  const auto shown = [scale](f32 in_target) { return static_cast<f64>(in_target / scale); };
  const auto bound = [](f64 want) { return want / 1024.0 + 1e-5; };  // the drawn case's

  constexpr f64 k_drawn_worst = 0.000573748;  // what a card's 28 pixels were off by, at most
  constexpr u32 k_grounds = 397;
  constexpr u32 k_shares = 211;
  const f32 clear_codes[3] = {k_sky.x, k_sky.y, k_sky.z};
  for (const bool clear_cuts : {false, true}) {
    for (const bool pixel_cuts : {false, true}) {
      CAPTURE(clear_cuts);
      CAPTURE(pixel_cuts);
      f64 clears_apart = 0.0;
      u32 target_off = 0;       // mixes off by a reference that reads the target's clear
      f64 target_worst = 0.0;   // the most one of them is off
      u32 linear_off = 0;       // by one that reads the linear image's
      f64 linear_filled = 0.0;  // the most of its bound a mix takes
      for (const f32 code : clear_codes) {
        const f32 light = gfx::sdr_decode(code);
        const f32 tap = stored(light, clear_cuts);
        const f64 linear_clear = static_cast<f64>(tap);
        const f64 target_clear = shown(stored(light * scale, clear_cuts));
        clears_apart = std::max(clears_apart, std::fabs(linear_clear - target_clear));
        CHECK(std::fabs(linear_clear - target_clear) <= bound(target_clear));
        for (u32 g = 0; g < k_grounds; ++g) {
          // A surface's light as the look shows it, up to paper white.
          const f32 ground = (static_cast<f32>(g) + 0.5f) / static_cast<f32>(k_grounds);
          const f64 drawn = shown(stored(ground * scale, pixel_cuts));
          for (u32 s = 0; s < k_shares; ++s) {
            const f32 share = (static_cast<f32>(s) + 0.5f) / static_cast<f32>(k_shares);
            const f64 got =
                shown(stored((tap * (1.0f - share) + ground * share) * scale, pixel_cuts));
            const auto mix = [&](f64 clear) {
              return clear * (1.0 - static_cast<f64>(share)) + drawn * static_cast<f64>(share);
            };
            const f64 by_target = std::fabs(got - mix(target_clear));
            if (by_target > bound(mix(target_clear))) {
              ++target_off;
              target_worst = std::max(target_worst, by_target);
            }
            const f64 by_linear = std::fabs(got - mix(linear_clear));
            linear_off += by_linear > bound(mix(linear_clear)) ? 1u : 0u;
            linear_filled = std::max(linear_filled, by_linear / bound(mix(linear_clear)));
          }
        }
      }
      const std::string clear_store = clear_cuts ? "cut" : "to the nearest";
      const std::string pixel_store = pixel_cuts ? "cut" : "to the nearest";
      MESSAGE("a clear " << clear_store << " and a pixel " << pixel_store << ": the two clears "
                         << clears_apart << " apart at most; by the target's clear " << target_off
                         << " of " << 3 * k_grounds * k_shares << " mixes off, worst by "
                         << target_worst << "; by the linear image's " << linear_off
                         << " off, at most " << linear_filled << " of the bound");
      REQUIRE(clears_apart > 0.0);
      CHECK(linear_off == 0);
      if (clear_cuts && pixel_cuts) {
        CHECK(target_off > 0);
        CHECK(target_worst >= k_drawn_worst);  // so this is enough to be what the card showed
      }
    }
  }
}

TEST_CASE("edge filter: a view's tangents are its projection's, on its axis, turned and off it") {
  constexpr u32 w = 640;
  constexpr u32 h = 360;
  const f32 fov = radians(60.0f);
  constexpr f32 columns = static_cast<f32>(w);
  constexpr f32 rows = static_cast<f32>(h);
  const f32 aspect = columns / rows;
  const f32 half = std::tan(0.5f * fov);
  const Vec3 towards = normalize(Vec3{0.35f, -0.12f, -1.0f});
  const Mat4 look = look_at(Vec3{}, towards, Vec3{0.0f, 1.0f, 0.0f});
  const EdgeView centred =
      edge_view(gfx::clip_to_ray(perspective_reversed_z(fov, aspect, 0.05f), look), w, h);
  CHECK(centred.width == w);
  CHECK(centred.height == h);
  CHECK(centred.pitch_y == doctest::Approx(2.0f * half / rows).epsilon(1e-4));
  CHECK(centred.pitch_x == doctest::Approx(centred.pitch_y).epsilon(1e-4));
  const f32 left = -half * aspect * (1.0f - 1.0f / columns);
  CHECK(centred.origin_x == doctest::Approx(left).epsilon(1e-4));
  CHECK(centred.origin_y == doctest::Approx(-half * (1.0f - 1.0f / rows)).epsilon(1e-4));
  // A side monitor's rectangle: from 0.2 to 1.4 to the right, from 0.5 below to 0.4 above.
  const EdgeView off = edge_view(
      gfx::clip_to_ray(off_center_reversed_z(0.2f * 0.05f, 1.4f * 0.05f, -0.5f * 0.05f,
                                             0.4f * 0.05f, 0.05f),
                       look),
      w, h);
  CHECK(off.pitch_x == doctest::Approx(1.2f / columns).epsilon(1e-4));
  CHECK(off.pitch_y == doctest::Approx(0.9f / rows).epsilon(1e-4));
  CHECK(off.origin_x == doctest::Approx(0.2f + 0.6f / columns).epsilon(1e-3));
  CHECK(off.origin_y == doctest::Approx(-0.4f + 0.45f / rows).epsilon(1e-3));  // rows run down

  // A view as the pass hands it on, and the two it leaves alone.
  FramePassView view;
  view.width = view.source_width = w;
  view.height = view.source_height = h;
  view.visibility = 4096;
  view.clip_to_ray = gfx::clip_to_ray(perspective_reversed_z(fov, aspect, 0.05f), look);
  CHECK(edge_view_of(view).visibility == 4096);
  FramePassView wide = view;
  wide.source_width = 2 * w;
  wide.panini = true;
  CHECK(edge_view_of(wide).visibility == 0);
  FramePassView none = view;
  none.clip_to_ray = Mat4{Vec4{}, Vec4{}, Vec4{}, Vec4{}};
  CHECK(edge_view_of(none).visibility == 0);
  CHECK(edge_view_address(0, 3) == 0);
  CHECK(edge_view_address(4096, 3) == 4096 + 96);
}

TEST_CASE("edge filter: off by default, and it stands aside where frames are sampled over time") {
  gfx::DeviceFeatures features;
  features.mesh_shader = true;
  features.buffer_int64_atomics = true;
  const auto resolved = [&](RasterMode raster) {
    RenderSettings asked;
    asked.raster = raster;
    asked.shadows = ShadowMode::Off;
    ResolvedSettings out;
    resolve_settings(asked, features, nullptr, out);
    return out;
  };
  CHECK_FALSE(resolved(RasterMode::Hardware).edge_filter);
  const ScopedTunable on("renderer.edge_filter", "true");
  CHECK(resolved(RasterMode::Hardware).edge_filter);
  CHECK(resolved(RasterMode::Vertex).edge_filter);
  CHECK_FALSE(resolved(RasterMode::Direct).edge_filter);
  {
    // One frame at an offset is one frame's picture still.
    const ScopedTunable inputs("renderer.reconstruction.inputs", "true");
    CHECK(resolved(RasterMode::Hardware).edge_filter);
  }
  for (const char* mode : {"on", "mean"}) {
    CAPTURE(mode);
    const ScopedTunable accumulation("renderer.reconstruction.accumulation", mode);
    const ResolvedSettings out = resolved(RasterMode::Hardware);
    REQUIRE(out.accumulation != Accumulation::Off);
    CHECK_FALSE(out.edge_filter);
  }
  {
    const ScopedTunable provider("renderer.reconstruction.provider", "another");
    CHECK_FALSE(resolved(RasterMode::Hardware).edge_filter);
  }
}

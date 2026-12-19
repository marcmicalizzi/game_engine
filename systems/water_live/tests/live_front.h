#pragma once

// The drawn front's own-cell step, measured (roadmap W250;
// (docs/experiments/live-waterline-grounding.md, "A front's fresh cell (W250)")): how deep one
// tick of the world leaves a freshly wet cell beside the water it came from, and how far that
// moves the edge the drawn body shows in the frame it wets. The body draws each vertex by
// `live_water_vertex` (domain/gfx/shaders/deform.slang): `vertex_height` below is that rule in
// double, the datum's level zero, so the edge it draws is the frame's up to the float shader's
// rounding. It is a third copy of the rule (after the shader and deform_tests.cpp's float mirror,
// which names this file): a change to the rule changes it too, or these numbers go stale with no
// case failing. The water is the dam break of content/test-scenes/live-water-drawn and
// the hollow of content/test-scenes/live-water-hollow, stepped a tick a frame (the world's own rate
// at 60 frames a second) on the reference (live_front_tests.cpp) and on the card
// (live_front_device_tests.cpp); each frame the state is read back and measured, so every number
// here is what a viewer's frame would have drawn. Since W282 (2026-12-16) the same runs also draw
// by `Rule::kept`, the candidate's weight kept from frame to frame, which is not in the shader yet:
// these cases are its acceptance before it is built.

#include <core/base/types.h>
#include <core/math/world.h>
#include <domain/gfx/water_swash.h>
#include <domain/scene_gen/terrain_features.h>
#include <domain/water_state/water_state.h>
#include <systems/water_live/live_water.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <schemas/scene.h>
#include <string>
#include <utility>
#include <vector>

namespace engine::live_front {

// The grid's dry depth and park as the renderer gives them (gpu_scene.cpp's live grid).
inline constexpr f64 k_dry_m = 1.0e-9;
inline constexpr f64 k_park_m = gfx::k_water_bank_park_m;
// One tick of the world, as the host hands it to the card (a float).
inline constexpr f64 k_tick_s = static_cast<f64>(static_cast<f32>(1.0 / 60.0));

// A domain as the drawn body reads it: the grid, the bed above the datum as the card holds it (each
// height rounded to a float once) and the cells a source covers.
struct Field {
  u32 nx = 0;
  u32 ny = 0;
  std::vector<f64> bed;
  std::vector<bool> source;
};

inline Field field_of(const water_live::DomainDesc& d) {
  Field f;
  f.nx = d.grid.nx;
  f.ny = d.grid.ny;
  const u32 cells = f.nx * f.ny;
  f.bed.resize(cells);
  f.source.resize(cells, false);
  for (u32 i = 0; i < cells; ++i) {
    f.bed[i] = static_cast<f64>(static_cast<f32>(d.bed_m[i]));
    if (!d.source_m_per_s.empty() && d.source_m_per_s[i] != 0.0) f.source[i] = true;
  }
  return f;
}

// The four neighbours, then the two the mesh's diagonal joins a vertex to: deform.slang's order.
inline constexpr i32 k_step[6][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}, {1, -1}, {-1, 1}};

// Which rule draws a vertex: `live_water_vertex` as built (W192, W233, W242), or the fresh front's
// candidate W250 measured and did not build: a wet cell much thinner than a deeper wet neighbour
// whose level stands over its own by more than the bed rises to it, with no deeper water ahead of
// it, is drawn part way from where it would stand dry to its level, by twice its depth over that
// deficit, so the edge moves on as the cell fills instead of stepping when it wets. It takes the
// dam break's steps of half a cell or more from 42 frames to 2 and moves the hollow's edge back in
// frames where the rule as built never does (the page has the numbers), so it is kept here only as
// the measured alternative. `kept` is W282's: the same drawing, by a weight a cell keeps from frame
// to frame (`keep_weights`), which only rises while the cell stays wet, so a neighbour deepening
// faster than the cell cannot lower it as it lowers the candidate's.
enum class Rule : u8 { as_built = 0, fresh_front = 1, kept = 2 };

// The weight the candidate draws wet cell (x, z) by this frame: twice its depth over its deficit to
// a deeper wet 4-neighbour, under 1, where it is that thin; 1 where nothing makes it fresh (it is
// then drawn at its level, as built). Shared by `fresh_front` and `kept`, so the two read one
// weight and differ only in whether it is kept.
inline f64 fresh_weight(const Field& f, const std::vector<f64>& h, i32 x, i32 z) {
  const auto inside = [&](i32 cx, i32 cz) {
    return cx >= 0 && cz >= 0 && cx < static_cast<i32>(f.nx) && cz < static_cast<i32>(f.ny);
  };
  const auto at_cell = [&](i32 cx, i32 cz) {
    return static_cast<usize>(cz) * f.nx + static_cast<usize>(cx);
  };
  const auto level = [&](i32 cx, i32 cz, f64& out) {
    if (!inside(cx, cz)) return false;
    const usize at = at_cell(cx, cz);
    out = f.bed[at] + h[at];
    return h[at] > k_dry_m;
  };
  f64 self = 0.0;
  if (!level(x, z, self)) return 1.0;
  const f64 own = h[at_cell(x, z)];
  f64 deficit = 0.0;
  for (u32 k = 0; k < 4; ++k) {
    f64 n = 0.0;
    if (!level(x + k_step[k][0], z + k_step[k][1], n)) continue;
    const f64 deeper = h[at_cell(x + k_step[k][0], z + k_step[k][1])];
    if (!(deeper > own)) continue;
    const f64 rise = std::max(f.bed[at_cell(x, z)] - (n - deeper), 0.0);
    const f64 lack = std::min(n - self, deeper - own) - rise;
    if (!(lack > 0.0)) continue;
    const i32 ax = x - k_step[k][0];
    const i32 az = z - k_step[k][1];
    const f64 ahead = inside(ax, az) ? h[at_cell(ax, az)] : 0.0;
    const f64 clear = std::clamp(1.0 - ahead / own, 0.0, 1.0);
    deficit = std::max(deficit, lack * clear);
  }
  if (!(deficit > 2.0 * own)) return 1.0;
  return 2.0 * own / deficit;
}

// The vertex at cell (x, z)'s centre, by `rule`; `kept` the cells' kept weights, which `Rule::kept`
// reads (and only it).
inline f64 vertex_height(const Field& f, const std::vector<f64>& h, i32 x, i32 z,
                         Rule rule = Rule::as_built, const std::vector<f64>* kept = nullptr) {
  const auto inside = [&](i32 cx, i32 cz) {
    return cx >= 0 && cz >= 0 && cx < static_cast<i32>(f.nx) && cz < static_cast<i32>(f.ny);
  };
  const auto at_cell = [&](i32 cx, i32 cz) {
    return static_cast<usize>(cz) * f.nx + static_cast<usize>(cx);
  };
  const auto level = [&](i32 cx, i32 cz, f64& out) {
    if (!inside(cx, cz)) return false;
    const usize at = at_cell(cx, cz);
    out = f.bed[at] + h[at];
    return h[at] > k_dry_m;
  };
  f64 self = 0.0;
  const bool wet = level(x, z, self);
  if (wet && rule == Rule::as_built) return self;
  const f64 own = wet ? h[at_cell(x, z)] : 0.0;
  f64 weight = 1.0;
  if (wet) {
    const bool keeps = rule == Rule::kept && kept != nullptr;
    weight = keeps ? (*kept)[at_cell(x, z)] : fresh_weight(f, h, x, z);
    if (!(weight < 1.0)) return self;
  }
  const f64 ground = f.bed[at_cell(x, z)];
  bool bank = false;
  f64 lowest = 0.0;
  f64 sink = k_park_m;
  for (const auto& s : k_step) {
    f64 n = 0.0;
    if (!level(x + s[0], z + s[1], n)) continue;
    if (wet && !(h[at_cell(x + s[0], z + s[1])] > own)) continue;  // a wet vertex: deeper ones only
    f64 carried = n;
    f64 beyond = 0.0;
    if (level(x + 2 * s[0], z + 2 * s[1], beyond))
      carried = std::min(std::max(n + (n - beyond), n - k_park_m), n + k_park_m);
    if (std::min(n, carried) <= ground) {
      const f64 at = std::min(carried, ground);
      lowest = bank ? std::min(lowest, at) : at;
      bank = true;
    } else {
      sink = std::min(sink, std::min(n, carried) - ground);
    }
  }
  const f64 dry = bank ? lowest : ground - sink;
  return wet ? dry + weight * (self - dry) : dry;
}
// Where the drawn depth crosses `depth` along the line of vertices from cell (x, z) on by
// (dx, dz): between the first vertex whose drawn surface stands more than `depth` over its ground
// and the next that does not (both linear along a mesh edge, the ground the bed), in cells from
// (x, z). Depth 0 is the drawn edge; the shading fades a film over its last 3 cm (water.md, "How a
// live body is shaded"), so the contours at a few millimetres and centimetres are where a viewer
// sees the water end. False when (x, z) does not stand over it or nothing within `reach` cells is
// under it.
inline bool edge_along(const Field& f, const std::vector<f64>& h, i32 x, i32 z, i32 dx, i32 dz,
                       u32 reach, f64 depth, f64& at, Rule rule = Rule::as_built,
                       const std::vector<f64>* kept = nullptr) {
  const auto over = [&](i32 cx, i32 cz) {
    return vertex_height(f, h, cx, cz, rule, kept) -
           f.bed[static_cast<usize>(cz) * f.nx + static_cast<usize>(cx)] - depth;
  };
  f64 e0 = over(x, z);
  if (!(e0 > 0.0)) return false;
  for (u32 i = 0; i < reach; ++i) {
    const i32 cx = x + static_cast<i32>(i + 1) * dx;
    const i32 cz = z + static_cast<i32>(i + 1) * dz;
    if (cx < 0 || cz < 0 || cx >= static_cast<i32>(f.nx) || cz >= static_cast<i32>(f.ny))
      return false;
    const f64 e1 = over(cx, cz);
    if (!(e1 > 0.0)) {
      at = static_cast<f64>(i) + e0 / (e0 - e1);
      return true;
    }
    e0 = e1;
  }
  return false;
}

// **W282's word, one a cell, kept from frame to frame**
// (docs/experiments/live-waterline-grounding.md, "A front's fresh cell with memory (W282)"): 1 for
// a cell wet in the start state, 0 for a dry one.
inline void start_weights(const Field& f, const std::vector<f64>& h, std::vector<f64>& w) {
  const usize cells = usize{f.nx} * f.ny;
  w.assign(cells, 0.0);
  for (usize i = 0; i < cells; ++i)
    if (h[i] > k_dry_m) w[i] = 1.0;
}

// One frame's keeping: a dry cell's weight goes to 0; a wet cell's to the larger of what it held
// and this frame's `fresh_weight`, so it only rises while the cell stays wet and stays 1 once it
// is 1. A cell that wets this frame starts from 0, so it is drawn by this frame's weight as the
// candidate draws it; after that its weight never falls under any frame's candidate weight.
inline void keep_weights(const Field& f, const std::vector<f64>& h, std::vector<f64>& w) {
  for (u32 z = 0; z < f.ny; ++z) {
    for (u32 x = 0; x < f.nx; ++x) {
      const usize i = usize{z} * f.nx + x;
      if (!(h[i] > k_dry_m)) {
        w[i] = 0.0;
        continue;
      }
      if (!(w[i] < 1.0)) continue;
      w[i] = std::max(w[i], fresh_weight(f, h, static_cast<i32>(x), static_cast<i32>(z)));
    }
  }
}

// A histogram over fixed edges: bin 0 is under edges[0], bin k is [edges[k - 1], edges[k]), the
// last at or over the last edge.
struct Bins {
  std::string name;
  std::vector<f64> edges;
  std::vector<u64> counts;
  Bins(const char* label, std::vector<f64> at) : name(label), edges(std::move(at)) {
    counts.resize(edges.size() + 1, 0);
  }
  void add(f64 v) {
    usize k = 0;
    while (k < edges.size() && v >= edges[k])
      ++k;
    ++counts[k];
  }
  std::string text() const {
    std::string out = name + ":";
    char cell[64];
    for (usize k = 0; k < counts.size(); ++k) {
      if (k == 0)
        std::snprintf(cell, sizeof(cell), " <%g:%llu", edges[0],
                      static_cast<unsigned long long>(counts[k]));
      else if (k == edges.size())
        std::snprintf(cell, sizeof(cell), " >=%g:%llu", edges[k - 1],
                      static_cast<unsigned long long>(counts[k]));
      else
        std::snprintf(cell, sizeof(cell), " [%g,%g):%llu", edges[k - 1], edges[k],
                      static_cast<unsigned long long>(counts[k]));
      out += cell;
    }
    return out;
  }
};

// One contour of the followed line, frame by frame.
struct Track {
  f64 depth = 0.0;
  bool have_last = false;
  f64 first_at = -1.0;
  f64 last_at = 0.0;
  u64 frames = 0;
  u64 retreats = 0;  // frames whose contour moved back by more than 0.05 of a cell
  u64 big = 0;       // frames whose contour moved on by half a cell or more (W282)
  f64 retreat_max = 0.0;
  f64 advance_max = 0.0;
  Bins step{"a frame's move, cells",
            {-0.25, -0.05, -0.001, 0.001, 0.05, 0.1, 0.25, 0.5, 0.75, 1.0}};
  // The contour's place in every frame measured, NaN where none was found, so two rules' runs over
  // the same states can be compared frame by frame (`out_of_order`).
  std::vector<f64> by_frame;

  explicit Track(f64 contour) : depth(contour) {}
  void add(f64 at) {
    by_frame.push_back(at);
    if (have_last) {
      const f64 moved = at - last_at;
      step.add(moved);
      ++frames;
      if (moved < -0.05) {
        ++retreats;
        retreat_max = std::max(retreat_max, -moved);
      }
      if (moved >= 0.5) ++big;
      advance_max = std::max(advance_max, moved);
    } else {
      first_at = at;
    }
    have_last = true;
    last_at = at;
  }
  void miss() { by_frame.push_back(std::numeric_limits<f64>::quiet_NaN()); }
};

// The frames, of those where both found the contour, in which `low`'s stands more than 1e-6 of a
// cell on from `high`'s; `compared` counts the frames both found. W282's kept weight is at least
// the candidate's and at most 1 in every cell and frame, a dry vertex is drawn alike by all three
// rules, and a vertex's drawn height rises with its weight (it is its dry stand, at or under its
// bed, plus the weight times the way up to its level), so the place `edge_along` finds can only
// rise with the heights: the kept rule's contour stands at or on from the candidate's and at or
// behind the rule as built's, frame by frame. Every step of that arithmetic is monotone in the one
// operand that differs, except where a kept weight within about 1e-7 of 1 lets `dry + w (self -
// dry)` round an ulp of the height (2e-16 m on a bed near 1 m) over `self`; over a crossing whose
// drop is a few nanometres that moves a place by about 1e-7 of a cell. So the slack is 1e-6 of a
// cell, ten times that, and still 50,000 times under the smallest move the cases count (0.05).
inline u64 out_of_order(const Track& low, const Track& high, u64& compared) {
  u64 bad = 0;
  compared = 0;
  const usize n = std::min(low.by_frame.size(), high.by_frame.size());
  for (usize i = 0; i < n; ++i) {
    const f64 a = low.by_frame[i];
    const f64 b = high.by_frame[i];
    if (std::isnan(a) || std::isnan(b)) continue;
    ++compared;
    if (a > b + 1.0e-6) ++bad;
  }
  return bad;
}

// The most, over the frames where both found the contour, that `low`'s stands behind `high`'s, in
// cells; 0 when it never does. The kept rule's lag behind the rule as built (W282).
inline f64 most_behind(const Track& low, const Track& high) {
  f64 most = 0.0;
  const usize n = std::min(low.by_frame.size(), high.by_frame.size());
  for (usize i = 0; i < n; ++i) {
    const f64 a = low.by_frame[i];
    const f64 b = high.by_frame[i];
    if (std::isnan(a) || std::isnan(b)) continue;
    most = std::max(most, b - a);
  }
  return most;
}

// What a run's frames showed.
struct Measure {
  Rule rule = Rule::as_built;
  // Every cell that turned wet in a frame (a source's own cells left out).
  u64 frames = 0;
  u64 frames_wetting = 0;
  u64 wettings = 0;
  u64 source_cells = 0;    // wet in a frame and under a source: not counted
  u64 lone = 0;            // wet with no wet 4-neighbour
  u64 from_new_water = 0;  // its deepest wet neighbour was itself dry the frame before
  u64 no_edge = 0;         // no edge along the line, before or after (a wet run past four cells)
  Bins depth_mm{"first-wet depth, mm", {1e-4, 1e-3, 1e-2, 0.1, 1.0, 10.0}};
  Bins ratio{"over its deepest wet neighbour's", {1e-4, 1e-3, 1e-2, 0.05, 0.1, 0.25, 0.5, 1.0}};
  Bins jump{"the edge's move along that line in the frame, cells",
            {-0.25, -0.05, 0.05, 0.1, 0.25, 0.5, 0.75, 1.0}};
  Bins jump_cm{"the 1 cm contour's move along that line in the frame, cells",
               {-0.25, -0.05, 0.05, 0.1, 0.25, 0.5, 0.75, 1.0}};
  f64 jump_sum = 0.0;
  f64 jump_max = 0.0;
  u64 jumps = 0;
  u64 jumps_cm = 0;
  // One line of vertices followed east from a wet start: four contours' places every frame.
  bool line = false;
  i32 line_x = 0;
  i32 line_z = 0;
  std::vector<Track> tracks{Track(0.0), Track(0.001), Track(0.01), Track(0.03)};
  // `Rule::kept`'s words: the frame before's and this frame's, made from the first frame's `before`
  // by `start_weights` and kept by `keep_weights` from then on.
  bool kept_started = false;
  std::vector<f64> kept_before;
  std::vector<f64> kept_after;
  u64 kept_part_way = 0;  // wet cells drawn part way to their level, summed over the frames

  void follow(i32 x, i32 z) {
    line = true;
    line_x = x;
    line_z = z;
  }

  // One frame: `before` the depths drawn the frame before, `after` this frame's.
  void frame(const Field& f, const std::vector<f64>& before, const std::vector<f64>& after) {
    const std::vector<f64>* was_kept = nullptr;
    const std::vector<f64>* now_kept = nullptr;
    if (rule == Rule::kept) {
      if (!kept_started) {
        start_weights(f, before, kept_before);
        kept_started = true;
      }
      kept_after = kept_before;
      keep_weights(f, after, kept_after);
      for (const f64 w : kept_after)
        if (w > 0.0 && w < 1.0) ++kept_part_way;
      was_kept = &kept_before;
      now_kept = &kept_after;
    }
    frame_drawn(f, before, after, was_kept, now_kept);
    if (rule == Rule::kept) kept_before.swap(kept_after);
  }

  // The frame's measures, each state drawn by `rule` with its kept weights where it keeps them.
  void frame_drawn(const Field& f, const std::vector<f64>& before, const std::vector<f64>& after,
                   const std::vector<f64>* was_kept, const std::vector<f64>* now_kept) {
    ++frames;
    u64 here = 0;
    for (u32 z = 0; z < f.ny; ++z) {
      for (u32 x = 0; x < f.nx; ++x) {
        const usize i = usize{z} * f.nx + x;
        if (!(after[i] > k_dry_m) || before[i] > k_dry_m) continue;
        if (f.source[i]) {
          ++source_cells;
          continue;
        }
        // The deepest wet 4-neighbour this frame: the water it came from.
        i32 sx = -1;
        i32 sz = -1;
        f64 deepest = 0.0;
        for (u32 k = 0; k < 4; ++k) {
          const i32 cx = static_cast<i32>(x) + k_step[k][0];
          const i32 cz = static_cast<i32>(z) + k_step[k][1];
          if (cx < 0 || cz < 0 || cx >= static_cast<i32>(f.nx) || cz >= static_cast<i32>(f.ny))
            continue;
          const f64 d = after[static_cast<usize>(cz) * f.nx + static_cast<usize>(cx)];
          if (d > k_dry_m && d > deepest) {
            deepest = d;
            sx = cx;
            sz = cz;
          }
        }
        ++wettings;
        ++here;
        depth_mm.add(after[i] * 1000.0);
        if (sx < 0) {
          ++lone;
          continue;
        }
        ratio.add(after[i] / deepest);
        if (!(before[static_cast<usize>(sz) * f.nx + static_cast<usize>(sx)] > k_dry_m)) {
          ++from_new_water;
          continue;
        }
        const i32 dx = static_cast<i32>(x) - sx;
        const i32 dz = static_cast<i32>(z) - sz;
        f64 was = 0.0;
        f64 now = 0.0;
        if (!edge_along(f, before, sx, sz, dx, dz, 4, 0.0, was, rule, was_kept) ||
            !edge_along(f, after, sx, sz, dx, dz, 4, 0.0, now, rule, now_kept)) {
          ++no_edge;
          continue;
        }
        const f64 moved = now - was;
        jump.add(moved);
        jump_sum += moved;
        jump_max = std::max(jump_max, moved);
        ++jumps;
        if (edge_along(f, before, sx, sz, dx, dz, 4, 0.01, was, rule, was_kept) &&
            edge_along(f, after, sx, sz, dx, dz, 4, 0.01, now, rule, now_kept)) {
          jump_cm.add(now - was);
          ++jumps_cm;
        }
      }
    }
    if (here != 0) ++frames_wetting;
    if (line) {
      for (Track& t : tracks) {
        f64 at = 0.0;
        if (edge_along(f, after, line_x, line_z, 1, 0, f.nx, t.depth, at, rule, now_kept))
          t.add(at);
        else
          t.miss();
      }
    }
  }

  void report(const char* label) const {
    char head[640];
    std::snprintf(
        head, sizeof(head),
        "%s: %llu frames, %llu with a cell wetting; %llu cells wet (%llu with no wet "
        "neighbour, %llu beside water itself new this frame, %llu with no edge in reach, "
        "%llu sources' own not counted); the edge's move at a wetting: mean %.3f, "
        "largest %.3f cells over %llu; the 1 cm contour's over %llu",
        label, static_cast<unsigned long long>(frames),
        static_cast<unsigned long long>(frames_wetting), static_cast<unsigned long long>(wettings),
        static_cast<unsigned long long>(lone), static_cast<unsigned long long>(from_new_water),
        static_cast<unsigned long long>(no_edge), static_cast<unsigned long long>(source_cells),
        jumps != 0 ? jump_sum / static_cast<f64>(jumps) : 0.0, jump_max,
        static_cast<unsigned long long>(jumps), static_cast<unsigned long long>(jumps_cm));
    MESSAGE(head);
    const std::string name = label;
    MESSAGE((name + ": " + depth_mm.text()));
    MESSAGE((name + ": " + ratio.text()));
    MESSAGE((name + ": " + jump.text()));
    MESSAGE((name + ": " + jump_cm.text()));
    if (rule == Rule::kept) {
      MESSAGE((name + ": wet cells drawn part way, summed over the frames: " +
               std::to_string(kept_part_way)));
    }
    if (!line) return;
    for (const Track& t : tracks) {
      char tail[640];
      std::snprintf(tail, sizeof(tail),
                    "%s: the line from cell (%d, %d) east, the %g m contour: %llu frames "
                    "followed, %.3f to %.3f cells on; %llu frames moved back over 0.05 of a cell "
                    "(most %.3f), %llu moved on half a cell or more, most forward %.3f",
                    label, line_x, line_z, t.depth, static_cast<unsigned long long>(t.frames),
                    t.first_at, t.last_at, static_cast<unsigned long long>(t.retreats),
                    t.retreat_max, static_cast<unsigned long long>(t.big), t.advance_max);
      MESSAGE(tail << "; " << t.step.text());
    }
  }
};

// **W282's acceptance** (2026-12-16; the page's "A front's fresh cell with memory (W282)"), over
// three measures of one run: `built` drawn as built, `fresh` by the candidate, `kept` by the
// candidate's weight kept from frame to frame. The bar, set before the run from what a viewer can
// see at the drawn scale (the page's section gives each reason):
// - no contour moves back by more than 0.05 of a cell in any frame (as built's own standard, and
//   W250's reason for not building the candidate: an edge that goes back and forth reads as
//   flicker), so every one of the candidate's backward moves must go;
// - the 0 contour moves on by half a cell or more in at most a quarter of as built's frames (42 on
//   the break, 74 on the hollow: at most 10 and 18);
// - the 1 mm, 1 cm and 3 cm contours do so in no more frames than as built (8, 0 and 0 on the
//   hollow: the 1 cm and 3 cm contours are where the shading shows the water's end);
// - the 1 cm and 3 cm contours never stand more than half a cell behind as built's, in any frame:
//   the visible end may not lag by more than the step the row takes out.
// Each of those is an `answer_` check: red there is the row's answer, recorded on the page, not a
// case to mend. The `fault_` checks are the case's own consistency (every contour found; the kept
// rule's contour between the candidate's and as built's, which `out_of_order` shows exact): red
// there is a fault of the harness, to be mended before any answer is read. The 0 contour's lag is
// reported, not bounded: it lies over nanometre films under the shading's fade, and it goes to the
// owner with the switch's default.
inline void check_kept(const Measure& built, const Measure& fresh, const Measure& kept) {
  REQUIRE(kept.tracks.size() == 4u);
  REQUIRE(built.tracks.size() == 4u);
  REQUIRE(fresh.tracks.size() == 4u);
  for (usize c = 0; c < kept.tracks.size(); ++c) {
    const Track& t = kept.tracks[c];
    const std::string contour = "the " + std::to_string(t.depth) + " m contour";
    INFO(contour);
    const bool fault_found = t.frames > 0u;
    CHECK(fault_found);
    const bool answer_never_back = t.retreats == 0u;
    CHECK(answer_never_back);
    u64 compared = 0;
    const bool fault_not_under_candidate =
        out_of_order(fresh.tracks[c], t, compared) == 0u && compared > 0u;
    CHECK(fault_not_under_candidate);
    const bool fault_not_past_built =
        out_of_order(t, built.tracks[c], compared) == 0u && compared > 0u;
    CHECK(fault_not_past_built);
  }
  const bool answer_steps_quartered = 4u * kept.tracks[0].big <= built.tracks[0].big;
  CHECK(answer_steps_quartered);
  for (usize c = 1; c < kept.tracks.size(); ++c) {
    const std::string contour = "the " + std::to_string(kept.tracks[c].depth) + " m contour";
    INFO(contour);
    const bool answer_no_more_steps = kept.tracks[c].big <= built.tracks[c].big;
    CHECK(answer_no_more_steps);
  }
  const f64 lag_1cm = most_behind(kept.tracks[2], built.tracks[2]);
  const f64 lag_3cm = most_behind(kept.tracks[3], built.tracks[3]);
  const bool answer_lag_within_half = lag_1cm <= 0.5 && lag_3cm <= 0.5;
  CHECK(answer_lag_within_half);
  const std::string lag =
      "steps of half a cell or more at the drawn edge: as built " +
      std::to_string(built.tracks[0].big) + ", candidate " + std::to_string(fresh.tracks[0].big) +
      ", kept " + std::to_string(kept.tracks[0].big) + "; the kept rule's most behind as built, " +
      "cells: 0 contour " + std::to_string(most_behind(kept.tracks[0], built.tracks[0])) +
      ", 1 cm " + std::to_string(lag_1cm) + ", 3 cm " + std::to_string(lag_3cm) +
      "; the drawn edge's last place: as built " + std::to_string(built.tracks[0].last_at) +
      ", candidate " + std::to_string(fresh.tracks[0].last_at) + ", kept " +
      std::to_string(kept.tracks[0].last_at);
  MESSAGE(lag);
}

// content/test-scenes/live-water-drawn's block: a 48 m by 32 m basin of 0.25 m cells, walls for
// edges, 0.4 m of water behind a dam along its western 12 m, Manning's n 0.02, a flat floor.
inline scene::LiveWater dam_block() {
  scene::LiveWater block;
  block.name = "basin";
  block.tier = scene::LiveWaterTier::Live;
  block.origin = WorldPos{-24.0, 0.0, -16.0};
  block.size = Vec2{48.0f, 32.0f};
  block.cell_m = 0.25f;
  block.manning = 0.02f;
  scene::LiveWaterRegion water;
  water.min = Vec2{0.0f, 0.0f};
  water.max = Vec2{12.0f, 32.0f};
  water.level_m = 0.4f;
  block.water.push_back(water);
  return block;
}

// content/test-scenes/live-water-hollow's ground: its ridges and basins, which with no dunes are
// the whole of the waves' height (renderer terrain.cpp's `waves_height`, the same sum). The scene
// draws them on a 0.25 m grid of the same function, within 7.8 mm of it at the cells' centres (the
// scene's README): the bed here is the function, not the drawn grid.
struct HollowGround {
  std::vector<scene::Ridge> ridges;
  std::vector<scene::Basin> basins;
};

inline HollowGround hollow_ground() {
  HollowGround g;
  const auto ridge = [&](f32 x0, f32 z0, f32 x1, f32 z1, f32 height, f32 width) {
    scene::Ridge r;
    r.from = Vec2{x0, z0};
    r.to = Vec2{x1, z1};
    r.height = height;
    r.width = width;
    r.roughness = 0.0f;
    g.ridges.push_back(r);
  };
  ridge(-12, -30, -12, 30, 2.0f, 20.0f);
  ridge(-30, -5, 5, -5, 0.6f, 4.5f);
  ridge(-30, 5, 5, 5, 0.6f, 4.5f);
  ridge(21, -6, 40, -6, 0.6f, 2.5f);
  ridge(21, 6, 40, 6, 0.6f, 2.5f);
  const auto basin = [&](f32 x, f32 z, f32 radius, f32 depth) {
    scene::Basin b;
    b.center = Vec2{x, z};
    b.radius = radius;
    b.depth = depth;
    g.basins.push_back(b);
  };
  basin(0, 0, 3.5f, 0.65f);
  basin(13.5f, 0, 9.0f, 0.85f);
  basin(40, 0, 22.0f, 3.5f);
  return g;
}

inline bool hollow_height(const void* context, f64 x, f64 z, f64& out_m) {
  const auto& g = *static_cast<const HollowGround*>(context);
  const scene_gen::TerrainFeatures f = scene_gen::terrain_features(
      1, {g.ridges.data(), g.ridges.size()}, {g.basins.data(), g.basins.size()},
      static_cast<f32>(x), static_cast<f32>(z));
  out_m = static_cast<f64>(0.0f + f.ridges + f.basins);
  return true;
}

// The hollow's block: 36 m by 28 m of 0.25 m cells from (-10, -14), datum -1.5 m, Manning's n 0.04,
// the bed from the ground, the east edge open, a source of 0.6 m^3/s over 2 m by 2 m.
inline scene::LiveWater hollow_block() {
  scene::LiveWater block;
  block.name = "hollow";
  block.tier = scene::LiveWaterTier::Live;
  block.origin = WorldPos{-10.0, -1.5, -14.0};
  block.size = Vec2{36.0f, 28.0f};
  block.cell_m = 0.25f;
  block.manning = 0.04f;
  block.bed_from_ground = true;
  block.east.kind = scene::LiveWaterEdgeKind::Open;
  scene::LiveWaterSource source;
  source.min = Vec2{3.0f, 13.0f};
  source.max = Vec2{5.0f, 15.0f};
  source.discharge_m3s = 0.6f;
  block.sources.push_back(source);
  return block;
}

// The two domains, made as the host makes them.
inline water_live::DomainDesc dam_domain() {
  water_live::DomainDesc d;
  std::string error;
  REQUIRE_MESSAGE(water_live::domain_from_block(dam_block(), d, &error), error);
  return d;
}

inline water_live::DomainDesc hollow_domain(const HollowGround& ground) {
  water_live::DomainDesc d;
  std::string error;
  const water_live::DomainGround g{&hollow_height, &ground};
  REQUIRE_MESSAGE(water_live::domain_from_block(hollow_block(), d, &error, &g), error);
  return d;
}

// The line each run follows: the dam break's middle row from its western wall; the hollow's row
// through the source and the hollow's centre (world z = 0), from the source's east half.
inline void follow_dam(Measure& m, const Field& f) { m.follow(0, static_cast<i32>(f.ny / 2)); }
inline void follow_hollow(Measure& m) { m.follow(18, 56); }

}  // namespace engine::live_front

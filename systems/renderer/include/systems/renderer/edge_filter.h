#pragma once

// **The edge filter's rule on the CPU** (roadmap R478; docs/subsystems/renderer.md, "The edge
// filter"; docs/experiments/one-frame-edge-filter.md, which designs it). shaders/edge_filter.slang
// is the same functions by the same names in the same order: change one and the other in the same
// commit. No device here and none needed: every function takes the visibility buffer as `words`, a
// callable from a pixel of the view to its word, so a case draws its own picture of words.
//
// **Where the shares are used** (`edge_tap`, `edge_blend` in shaders/frame_encode.slang): the
// exposure, the white balance, the display's curve and its clip, **the edge filter**, the interface
// (an HDR target's), the transfer, the dither, the one quantization.
//
// A word is the visibility buffer's: reversed-Z depth bits in the high 32, `pair << 8 | triangle`
// in the low 32, 0 where nothing was drawn. The depth is the near plane over the distance along the
// view's axis, so over one plane it is linear across the picture, and that is all the geometry the
// filter reads: no corner of a triangle, no position, no scene table.

#include <core/base/types.h>
#include <core/math/math.h>

#include <bit>
#include <cmath>

namespace engine::renderer {

// One view as the encode reads it, one a view in the frame slot's block (src/edge_filter_pass.h);
// edge_filter.slang mirrors it.
struct EdgeView {
  u64 visibility = 0;  // the view's words; 0: the view is not filtered
  u32 width = 0;
  u32 height = 0;
  // The tangent of a pixel's direction from the view's axis: `origin + pixel * pitch` at the
  // pixel's centre, x to the right and y down.
  f32 pitch_x = 0.0f;
  f32 pitch_y = 0.0f;
  f32 origin_x = 0.0f;
  f32 origin_y = 0.0f;
};
static_assert(sizeof(EdgeView) == 32, "edge_filter.slang's EdgeView");

// The pixels a boundary is followed each way: the walk's cap, whatever the picture. This engine's
// choice too, for the words it bounds.
inline constexpr i32 k_edge_reach = 8;
// How far a step in depth must miss what each side's slope makes of it, in footprints of the nearer
// surface, to be a break. A choice of this engine's (the grounding page), not a source's.
inline constexpr f32 k_edge_break = 1.0f;
// The tangent of the angle between two planes past which their meeting is a crease: 30 degrees,
// chosen the same way.
inline constexpr f32 k_edge_crease = 0.57735027f;
// The most words one pixel may load: four sides, each the pair's 4 and two walks of at most
// `k_edge_reach` steps of 4 and 8 at the end.
inline constexpr u32 k_edge_max_loads = 4 * (4 + 2 * (4 * static_cast<u32>(k_edge_reach) + 8));

// What stands between two pixels. A boundary is followed only along its own kind, so the two sides
// of a line one pixel wide are two boundaries.
enum class EdgeKind : u32 {
  None = 0,
  FirstNearer = 1,   // a break, the first pixel's surface in front (or the second empty)
  SecondNearer = 2,  // a break the other way
  Crease = 3,        // two planes that meet at an angle
};

struct EdgePixel {
  i32 x = 0;
  i32 y = 0;
};
constexpr EdgePixel operator+(EdgePixel a, EdgePixel b) noexcept { return {a.x + b.x, a.y + b.y}; }
constexpr EdgePixel operator-(EdgePixel a, EdgePixel b) noexcept { return {a.x - b.x, a.y - b.y}; }

constexpr f32 edge_depth(u64 word) noexcept {
  return std::bit_cast<f32>(static_cast<u32>(word >> 32));
}
constexpr u32 edge_id(u64 word) noexcept { return static_cast<u32>(word & 0xFFFFFFFFu); }

// The kind of the edge between `a` and `b`, with `a_out` beyond `a` and `b_out` beyond `b` on their
// line (0 where empty or outside the view). `pitch` is the tangent a pixel along that line, `along`
// the pair's middle's tangent along it and `across` the one across it. Read from the other end —
// the four words turned round and `along` negated — the answer is the same with the nearer side
// swapped, to the bit. The shader marks the depths' differences and the break's (`exact_sub`), so
// that its compilers keep them as they are written here; this build regroups nothing.
inline EdgeKind edge_between(u64 a_out, u64 a, u64 b, u64 b_out, f32 pitch, f32 along,
                             f32 across) noexcept {
  if (a == 0 && b == 0) return EdgeKind::None;
  if (b == 0) return EdgeKind::FirstNearer;
  if (a == 0) return EdgeKind::SecondNearer;
  if (edge_id(a) == edge_id(b)) return EdgeKind::None;
  const f32 da = edge_depth(a);
  const f32 db = edge_depth(b);
  const f32 unit = (da > db ? da : db) * pitch;  // a footprint of the nearer surface, as depth
  const f32 jump = (db - da) / unit;
  const f32 slope_a = a_out != 0 ? (da - edge_depth(a_out)) / unit : 0.0f;
  const f32 slope_b = b_out != 0 ? (edge_depth(b_out) - db) / unit : 0.0f;
  if (std::fabs(jump - slope_a) > k_edge_break + std::fabs(slope_a) &&
      std::fabs(jump - slope_b) > k_edge_break + std::fabs(slope_b)) {
    return da > db ? EdgeKind::FirstNearer : EdgeKind::SecondNearer;
  }
  // The angle needs each side's own plane, so two pixels of one triangle on either side.
  if (a_out == 0 || b_out == 0) return EdgeKind::None;
  if (edge_id(a_out) != edge_id(a) || edge_id(b_out) != edge_id(b)) return EdgeKind::None;
  // Each side's line in the plane of the eye and the row: with g the relative change of depth a
  // unit of tangent, the line runs along (1 - g u, -g sqrt(1 + v^2)).
  const f32 ga = (da - edge_depth(a_out)) / (da * pitch);
  const f32 gb = (edge_depth(b_out) - db) / (db * pitch);
  const f32 stretch = 1.0f + across * across;
  const f32 cosine = (1.0f - ga * along) * (1.0f - gb * along) + ga * gb * stretch;
  const f32 sine = std::fabs(ga - gb) * std::sqrt(stretch);
  return cosine <= 0.0f || sine > k_edge_crease * cosine ? EdgeKind::Crease : EdgeKind::None;
}

inline bool edge_inside(const EdgeView& view, EdgePixel p) noexcept {
  return p.x >= 0 && p.y >= 0 && p.x < static_cast<i32>(view.width) &&
         p.y < static_cast<i32>(view.height);
}

// The edge between `p` and the pixel `step` beyond it (one along +x or one along +y). None where
// either is outside the view.
template <class Words>
EdgeKind edge_at(const EdgeView& view, const Words& words, EdgePixel p, EdgePixel step) {
  const EdgePixel q = p + step;
  if (!edge_inside(view, p) || !edge_inside(view, q)) return EdgeKind::None;
  const u64 a = words(p.x, p.y);
  const u64 b = words(q.x, q.y);
  // One triangle, or nothing drawn at either: most of any picture, and no more is read for it.
  if (edge_id(a) == edge_id(b) && (a == 0) == (b == 0)) return EdgeKind::None;
  const EdgePixel before = p - step;
  const EdgePixel after = q + step;
  const u64 a_out = edge_inside(view, before) ? words(before.x, before.y) : u64{0};
  const u64 b_out = edge_inside(view, after) ? words(after.x, after.y) : u64{0};
  const f32 u = view.origin_x + static_cast<f32>(p.x) * view.pitch_x;
  const f32 v = view.origin_y + static_cast<f32>(p.y) * view.pitch_y;
  if (step.x != 0) {
    return edge_between(a_out, a, b, b_out, view.pitch_x, u + 0.5f * view.pitch_x, v);
  }
  return edge_between(a_out, a, b, b_out, view.pitch_y, v + 0.5f * view.pitch_y, u);
}

// One end of a boundary seen from one of its pixels: the pixels it runs on past that one, and which
// way it turns there — +1 back towards the first pixel's side, -1 on towards the second's, 0 where
// it does neither, both, leaves the view, or was not found within `k_edge_reach`.
struct EdgeEnd {
  i32 length = 0;
  i32 turn = 0;
};

template <class Words>
EdgeEnd edge_end(const EdgeView& view, const Words& words, EdgePixel p, EdgePixel step,
                 EdgePixel along, EdgeKind kind) {
  EdgeEnd end;
  end.length = k_edge_reach;
  EdgePixel q = p;
  for (i32 i = 1; i <= k_edge_reach; ++i) {
    q = q + along;
    if (edge_at(view, words, q, step) == kind) continue;
    end.length = i - 1;
    const i32 back = edge_at(view, words, q - step, step) == kind ? 1 : 0;
    const i32 on = edge_at(view, words, q + step, step) == kind ? 1 : 0;
    end.turn = back - on;
    break;
  }
  return end;
}

// The area between the boundary and the guessed line from a step's end to `t` pixels along it: the
// line stands half a pixel off at the end and meets the boundary `half_run` pixels on.
constexpr f32 edge_wedge(f32 t, f32 half_run) noexcept {
  const f32 s = t < half_run ? t : half_run;
  return 0.5f * (s - s * s / (2.0f * half_run));
}

// How much a boundary's two pixels take from each other: `first` the share of the second's colour
// in the first pixel, `second` the other way.
struct EdgeShare {
  f32 first = 0.0f;
  f32 second = 0.0f;
};

// A pixel `a.length` from one end of its boundary and `b.length` from the other. Two ends that turn
// opposite ways are a step of a slanted line, and give two wedges; one end alone gives its own; two
// that turn alike, or none found, give nothing.
constexpr EdgeShare edge_share(EdgeEnd a, EdgeEnd b) noexcept {
  EdgeShare share;
  if (a.turn == b.turn) return share;
  const f32 to_a = static_cast<f32>(a.length);
  const f32 to_b = static_cast<f32>(b.length);
  const f32 half_run = 0.5f * (to_a + to_b + 1.0f);
  // Past the guessed line's meeting with the boundary an end gives nothing: both wedges are the
  // whole one. Asked and not left to their difference, so that a compiler that rounds the two
  // apart gives no share of a rounding's size where there is none.
  if (a.turn != 0 && to_a < half_run) {
    const f32 area = edge_wedge(to_a + 1.0f, half_run) - edge_wedge(to_a, half_run);
    (a.turn > 0 ? share.first : share.second) += area;
  }
  if (b.turn != 0 && to_b < half_run) {
    const f32 area = edge_wedge(to_b + 1.0f, half_run) - edge_wedge(to_b, half_run);
    (b.turn > 0 ? share.first : share.second) += area;
  }
  return share;
}

template <class Words>
EdgeShare edge_side(const EdgeView& view, const Words& words, EdgePixel p, EdgePixel step,
                    EdgePixel along) {
  const EdgeKind kind = edge_at(view, words, p, step);
  if (kind == EdgeKind::None) return EdgeShare{};
  const EdgePixel back{-along.x, -along.y};
  return edge_share(edge_end(view, words, p, step, back, kind),
                    edge_end(view, words, p, step, along, kind));
}

// The share a pixel takes of each of its four neighbours; what is left is its own.
struct EdgeWeights {
  f32 above = 0.0f;
  f32 below = 0.0f;
  f32 left = 0.0f;
  f32 right = 0.0f;
  constexpr f32 sum() const noexcept { return above + below + left + right; }
};

// One axis a pixel, the one with more to give, half of each where they are equal (a line at 45
// degrees is an edge along both and is counted once), and never more than half in all.
constexpr EdgeWeights edge_choose(EdgeWeights w) noexcept {
  const f32 rows = w.above + w.below;
  const f32 columns = w.left + w.right;
  const f32 total = rows > columns ? rows : columns;
  if (total <= 0.0f) return EdgeWeights{};
  const f32 cap = total > 0.5f ? 0.5f / total : 1.0f;
  const f32 row_part = rows > columns ? cap : (rows == columns ? 0.5f * cap : 0.0f);
  const f32 column_part = cap - row_part;
  return EdgeWeights{w.above * row_part, w.below * row_part, w.left * column_part,
                     w.right * column_part};
}

template <class Words>
EdgeWeights edge_weights(const EdgeView& view, const Words& words, i32 x, i32 y) {
  const EdgePixel p{x, y};
  const EdgePixel across{1, 0};
  const EdgePixel down{0, 1};
  EdgeWeights w;
  w.above = edge_side(view, words, p - down, down, across).second;
  w.below = edge_side(view, words, p, down, across).first;
  w.left = edge_side(view, words, p - across, across, down).second;
  w.right = edge_side(view, words, p, across, down).first;
  return edge_choose(w);
}

// A view's block but for its words, from the matrix its rays are made with (`FramePassView::
// clip_to_ray`): the picture's plane one unit in front of the eye, whatever way the view is turned
// and however far off its axis its rectangle lies. A matrix that makes no such plane gives a view
// of no pitch, which `EdgeFilterPass` leaves unfiltered.
inline EdgeView edge_view(const Mat4& clip_to_ray, u32 width, u32 height) noexcept {
  EdgeView view;
  if (width == 0 || height == 0) return view;
  const auto column = [&](u32 c) {
    return Vec3{clip_to_ray.at(0, c), clip_to_ray.at(1, c), clip_to_ray.at(2, c)};
  };
  const Vec3 right = column(0);   // the ray's change over a unit of clip x
  const Vec3 up = column(1);      // and of clip y
  const Vec3 centre = column(3);  // the ray at clip (0, 0)
  const f32 reach_x = length(right);
  const f32 reach_y = length(up);
  const Vec3 axis = cross(right, up);
  const f32 area = length(axis);
  if (!(reach_x > 0.0f) || !(reach_y > 0.0f) || !(area > 0.0f)) return view;
  const f32 distance_to_plane = std::fabs(dot(centre, axis)) / area;
  if (!(distance_to_plane > 0.0f)) return view;
  const f32 half_x = reach_x / distance_to_plane;  // the tangent half the picture spans
  const f32 half_y = reach_y / distance_to_plane;
  const f32 shift_x = dot(centre, right) / (reach_x * distance_to_plane);
  const f32 shift_y = dot(centre, up) / (reach_y * distance_to_plane);
  view.width = width;
  view.height = height;
  view.pitch_x = 2.0f * half_x / static_cast<f32>(width);
  view.pitch_y = 2.0f * half_y / static_cast<f32>(height);
  view.origin_x = shift_x - half_x + 0.5f * view.pitch_x;
  view.origin_y = -shift_y - half_y + 0.5f * view.pitch_y;  // clip y is up, a row's is down
  return view;
}

// The view `v` of a block of views, as the encode's push names it; 0 where there is no block.
constexpr u64 edge_view_address(u64 block, u32 v) noexcept {
  return block == 0 ? 0 : block + u64{v} * sizeof(EdgeView);
}

}  // namespace engine::renderer

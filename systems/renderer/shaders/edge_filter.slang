// The edge filter's rule (roadmap R478; docs/subsystems/renderer.md, "The edge filter";
// docs/experiments/one-frame-edge-filter.md, which designs it). The same functions as
// include/systems/renderer/edge_filter.h by the same names in the same order: change one and the
// other in the same commit; edge_filter_frame_tests.cpp draws the two against each other.
//
// No bindings and no entry points: frame_encode.slang and frame_encode_look.slang include it for the
// modules that filter (frame_encode_edges.slang, frame_encode_look_edges.slang) and for no other. It
// reads the visibility buffer's words and nothing else of the scene.
//
// Where the shares are used: the exposure, the white balance, the display's curve and its clip,
// **the edge filter**, the interface (an HDR target's), the transfer, the dither, the one
// quantization.

#ifndef ENGINE_EDGE_FILTER_SLANG
#define ENGINE_EDGE_FILTER_SLANG

#include "../../../domain/gfx/shaders/exact.slang"

// edge_filter.h's EdgeView (32 bytes).
struct EdgeView {
  uint64_t visibility;  // 0: the view is not filtered
  uint width;
  uint height;
  float2 pitch;   // the tangent a pixel, x right and y down
  float2 origin;  // the tangent at pixel (0, 0)'s centre
};

static const int k_edge_reach = 8;
static const float k_edge_break = 1.0;
static const float k_edge_crease = 0.57735027;

// edge_filter.h's EdgeKind.
static const uint k_edge_none = 0;
static const uint k_edge_first_nearer = 1;
static const uint k_edge_second_nearer = 2;
static const uint k_edge_crease_kind = 3;

float edge_depth(uint64_t word) { return asfloat(uint(word >> 32)); }
uint edge_id(uint64_t word) { return uint(word); }  // the low half

uint edge_between(uint64_t a_out, uint64_t a, uint64_t b, uint64_t b_out, float pitch, float along,
                  float across) {
  if (a == 0 && b == 0) return k_edge_none;
  if (b == 0) return k_edge_first_nearer;
  if (a == 0) return k_edge_second_nearer;
  if (edge_id(a) == edge_id(b)) return k_edge_none;
  const float da = edge_depth(a);
  const float db = edge_depth(b);
  const float unit = max(da, db) * pitch;
  // Marked, so that no compiler takes the divisor out of `jump - slope` and adds the depths in
  // another order: that rounds at the depths' size and not their differences', and may move a break
  // (docs/experiments/exact-arithmetic-in-shaders.md).
  const float rise = exact_sub(db, da);
  const float rise_a = exact_sub(da, edge_depth(a_out));
  const float rise_b = exact_sub(edge_depth(b_out), db);
  const float jump = rise / unit;
  const float slope_a = a_out != 0 ? rise_a / unit : 0.0;
  const float slope_b = b_out != 0 ? rise_b / unit : 0.0;
  const float miss_a = exact_sub(jump, slope_a);
  const float miss_b = exact_sub(jump, slope_b);
  if (abs(miss_a) > k_edge_break + abs(slope_a) && abs(miss_b) > k_edge_break + abs(slope_b)) {
    return da > db ? k_edge_first_nearer : k_edge_second_nearer;
  }
  if (a_out == 0 || b_out == 0) return k_edge_none;
  if (edge_id(a_out) != edge_id(a) || edge_id(b_out) != edge_id(b)) return k_edge_none;
  const float ga = rise_a / (da * pitch);
  const float gb = rise_b / (db * pitch);
  const float stretch = 1.0 + across * across;
  const float cosine = (1.0 - ga * along) * (1.0 - gb * along) + ga * gb * stretch;
  const float sine = abs(ga - gb) * sqrt(stretch);
  return cosine <= 0.0 || sine > k_edge_crease * cosine ? k_edge_crease_kind : k_edge_none;
}

bool edge_inside(EdgeView view, int2 p) {
  return p.x >= 0 && p.y >= 0 && p.x < int(view.width) && p.y < int(view.height);
}

// Inside the view only.
uint64_t edge_word(EdgeView view, int2 p) {
  return ((uint64_t*)view.visibility)[uint(p.y) * view.width + uint(p.x)];
}

uint edge_at(EdgeView view, int2 p, int2 step) {
  const int2 q = p + step;
  if (!edge_inside(view, p) || !edge_inside(view, q)) return k_edge_none;
  const uint64_t a = edge_word(view, p);
  const uint64_t b = edge_word(view, q);
  if (edge_id(a) == edge_id(b) && (a == 0) == (b == 0)) return k_edge_none;
  uint64_t a_out = 0;
  uint64_t b_out = 0;
  if (edge_inside(view, p - step)) a_out = edge_word(view, p - step);
  if (edge_inside(view, q + step)) b_out = edge_word(view, q + step);
  const float2 at = view.origin + float2(p) * view.pitch;
  if (step.x != 0) {
    return edge_between(a_out, a, b, b_out, view.pitch.x, at.x + 0.5 * view.pitch.x, at.y);
  }
  return edge_between(a_out, a, b, b_out, view.pitch.y, at.y + 0.5 * view.pitch.y, at.x);
}

struct EdgeEnd {
  int length;
  int turn;
};

// The one loop whose length the picture decides, `k_edge_reach` steps at most.
EdgeEnd edge_end(EdgeView view, int2 p, int2 step, int2 along, uint kind) {
  EdgeEnd end;
  end.length = k_edge_reach;
  end.turn = 0;
  int2 q = p;
  for (int i = 1; i <= k_edge_reach; ++i) {
    q += along;
    if (edge_at(view, q, step) == kind) continue;
    end.length = i - 1;
    const int back = edge_at(view, q - step, step) == kind ? 1 : 0;
    const int on = edge_at(view, q + step, step) == kind ? 1 : 0;
    end.turn = back - on;
    break;
  }
  return end;
}

float edge_wedge(float t, float half_run) {
  const float s = min(t, half_run);
  return 0.5 * (s - s * s / (2.0 * half_run));
}

// x: the share of the second pixel's colour in the first; y: the other way.
float2 edge_share(EdgeEnd a, EdgeEnd b) {
  float2 share = float2(0.0);
  if (a.turn == b.turn) return share;
  const float to_a = float(a.length);
  const float to_b = float(b.length);
  const float half_run = 0.5 * (to_a + to_b + 1.0);
  // Past the guessed line's meeting with the boundary an end gives nothing: both wedges are the
  // whole one. Asked and not left to their difference, so that a compiler that rounds the two
  // apart gives no share of a rounding's size where there is none.
  if (a.turn != 0 && to_a < half_run) {
    const float area = edge_wedge(to_a + 1.0, half_run) - edge_wedge(to_a, half_run);
    if (a.turn > 0) share.x += area;
    else share.y += area;
  }
  if (b.turn != 0 && to_b < half_run) {
    const float area = edge_wedge(to_b + 1.0, half_run) - edge_wedge(to_b, half_run);
    if (b.turn > 0) share.x += area;
    else share.y += area;
  }
  return share;
}

float2 edge_side(EdgeView view, int2 p, int2 step, int2 along) {
  const uint kind = edge_at(view, p, step);
  if (kind == k_edge_none) return float2(0.0);
  return edge_share(edge_end(view, p, step, -along, kind), edge_end(view, p, step, along, kind));
}

// x above, y below, z left, w right (edge_filter.h's EdgeWeights).
float4 edge_choose(float4 w) {
  const float rows = w.x + w.y;
  const float columns = w.z + w.w;
  const float total = max(rows, columns);
  if (total <= 0.0) return float4(0.0);
  const float cap = total > 0.5 ? 0.5 / total : 1.0;
  const float row_part = rows > columns ? cap : (rows == columns ? 0.5 * cap : 0.0);
  const float column_part = cap - row_part;
  return w * float4(row_part, row_part, column_part, column_part);
}

float4 edge_weights(EdgeView view, int2 p) {
  const int2 across = int2(1, 0);
  const int2 down = int2(0, 1);
  float4 w;
  w.x = edge_side(view, p - down, down, across).y;
  w.y = edge_side(view, p, down, across).x;
  w.z = edge_side(view, p - across, across, down).y;
  w.w = edge_side(view, p, across, down).x;
  return edge_choose(w);
}

#endif  // ENGINE_EDGE_FILTER_SLANG

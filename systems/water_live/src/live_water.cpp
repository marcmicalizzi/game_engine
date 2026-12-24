#include <domain/gfx/gpu_timer.h>
#include <domain/gfx/render_graph.h>
#include <domain/sim/scheduler.h>
#include <foundation/tunables/tunables.h>
#include <systems/water_live/live_water.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <schemas/scene.h>
#include <utility>

// A scene's live domain (docs/subsystems/water_live.md, "A scene's domain" and "Where a step runs
// in a frame"; ADR-0081). The host's half: the list of owed ticks, the arming, the read-backs.

namespace engine::water_live {

namespace {

constexpr u32 k_most_cells_a_side = 4096;

bool fail(std::string* error, const std::string& message) {
  if (error != nullptr) *error = message;
  return false;
}

// A block's four edges in `EdgeSide` order (W279; water_live.md, "An edge's kind").
std::array<const scene::LiveWaterEdge*, 4> block_edges(const scene::LiveWater& block) {
  return {&block.west, &block.east, &block.south, &block.north};
}

// The step's kind for a scene's: the schema names the step's own kinds, in its order.
water_state::Edge step_edge(scene::LiveWaterEdgeKind kind) {
  switch (kind) {
    case scene::LiveWaterEdgeKind::Wall: return water_state::Edge::closed;
    case scene::LiveWaterEdgeKind::Open: return water_state::Edge::open;
    case scene::LiveWaterEdgeKind::Outflow: return water_state::Edge::outflow;
    case scene::LiveWaterEdgeKind::Flux: return water_state::Edge::flux;
    case scene::LiveWaterEdgeKind::Stage: return water_state::Edge::stage;
    case scene::LiveWaterEdgeKind::Critical: return water_state::Edge::critical;
  }
  return water_state::Edge::closed;
}

// Whether water may come in through an edge of this kind on its own: a wall, or an outflow-only
// edge's wall wherever the edge cell's flow points in (W229), brings none, so a stream that runs
// in there is the domain's source; every other kind draws or holds water from outside.
bool edge_shut_to_inflow(scene::LiveWaterEdgeKind kind) {
  return kind == scene::LiveWaterEdgeKind::Wall || kind == scene::LiveWaterEdgeKind::Outflow;
}

// Whether a cell centre at (x, z), metres from the domain's corner, is inside [min, max).
bool inside(f64 x, f64 z, Vec2 min, Vec2 max) {
  return x >= static_cast<f64>(min.x) && x < static_cast<f64>(max.x) &&
         z >= static_cast<f64>(min.y) && z < static_cast<f64>(max.y);
}

// The ticks' system: each tick of the world appends itself to the domain's owed list. Derived: it
// reads no hashed state and nothing hashed reads what it writes (ADR-0081 decision 9).
void ticks_tick(sim::SystemContext& context, sim::Batch) {
  static_cast<LiveWater*>(context.context)->owe_tick(context.tick.value);
}

// A world rectangle over x and z.
struct Rect {
  f64 x0 = 0.0, z0 = 0.0, x1 = 0.0, z1 = 0.0;
};

Rect domain_rect(const scene::LiveWater& block) {
  return {block.origin.x, block.origin.z, block.origin.x + static_cast<f64>(block.size.x),
          block.origin.z + static_cast<f64>(block.size.y)};
}

void grow(Rect& r, bool& any, f64 x, f64 z) {
  if (!any) {
    r = {x, z, x, z};
    any = true;
    return;
  }
  r.x0 = std::min(r.x0, x);
  r.z0 = std::min(r.z0, z);
  r.x1 = std::max(r.x1, x);
  r.z1 = std::max(r.z1, z);
}

bool overlaps(const Rect& a, const Rect& b) {
  return a.x0 < b.x1 && b.x0 < a.x1 && a.z0 < b.z1 && b.z0 < a.z1;
}

bool within(const Rect& inner, const Rect& outer) {
  return inner.x0 >= outer.x0 && inner.x1 <= outer.x1 && inner.z0 >= outer.z0 &&
         inner.z1 <= outer.z1;
}

// A body's footprint: its circle's square, its polygon's bounds, or a fill's bound's. A fill with
// no bound is judged by its seed alone: its outline is the reader's flood, which this rule does not
// see, and its seed's square out to `max_extent_m` (500 m by default) would refuse every domain
// within half a kilometre of a pond (water_live.md, "Beside baked water").
Rect body_rect(const scene::WaterBody& body) {
  Rect r;
  bool any = false;
  const scene::WaterShape& s = body.shape;
  if (s.circle) {
    const f64 rad = static_cast<f64>(s.circle->radius_m);
    grow(r, any, s.circle->center.x - rad, s.circle->center.z - rad);
    grow(r, any, s.circle->center.x + rad, s.circle->center.z + rad);
  } else if (!s.polygon.empty()) {
    for (const WorldPos& p : s.polygon)
      grow(r, any, p.x, p.z);
  } else if (s.fill) {
    if (!s.fill->bound.empty()) {
      for (const WorldPos& p : s.fill->bound)
        grow(r, any, p.x, p.z);
    } else {
      grow(r, any, s.fill->seed.x - 1e-3, s.fill->seed.z - 1e-3);
      grow(r, any, s.fill->seed.x + 1e-3, s.fill->seed.z + 1e-3);
    }
  }
  return r;
}

// Whether a channel's footprint crosses `area`: segment by segment, each segment's bounds out to
// the channel's widest reach either side, so a winding stream is judged where it runs and not by
// the box round its whole centreline. `hit`, when given, is grown by every segment's bounds that
// cross it (the rough footprint the predicate is then asked over, W223).
bool channel_overlaps(const scene::WaterChannel& channel, const Rect& area, Rect* hit = nullptr) {
  // W223: the drawn sheet runs half a metre past the wet edge under the bank (the water
  // capability's `k_channel_under_bank_m`); the rough footprint takes a metre, so it holds it.
  f64 reach = hit != nullptr ? 1.0 : 0.0;
  for (const f32 w : channel.width_m)
    reach = std::max(reach, 0.5 * static_cast<f64>(w));
  f64 wet = 0.0;
  for (const f32 w : channel.wet_left_m)
    wet = std::max(wet, static_cast<f64>(w));
  for (const f32 w : channel.wet_right_m)
    wet = std::max(wet, static_cast<f64>(w));
  reach = std::max(reach, wet + (hit != nullptr ? 1.0 : 0.0));
  const u32 n = static_cast<u32>(channel.points.size());
  bool any_hit = false;
  for (u32 k = 0; k < n; ++k) {
    const WorldPos& a = channel.points[k];
    const WorldPos& b = channel.points[k + 1 < n ? k + 1 : k];
    Rect r;
    bool any = false;
    grow(r, any, std::min(a.x, b.x) - reach, std::min(a.z, b.z) - reach);
    grow(r, any, std::max(a.x, b.x) + reach, std::max(a.z, b.z) + reach);
    if (!overlaps(r, area)) continue;
    if (hit == nullptr) return true;
    grow(*hit, any_hit, r.x0, r.z0);
    grow(*hit, any_hit, r.x1, r.z1);
  }
  return any_hit;
}

// A body's rough footprint for the predicate (W223): a superset of everything it draws. A fill
// with no bound reaches at most `max_extent_m` from its seed; an open body's sea goes on past its
// outline, so it is everywhere.
Rect body_rough(const scene::WaterBody& body) {
  const scene::WaterShape& s = body.shape;
  if (body.open) return {-1e300, -1e300, 1e300, 1e300};
  if (s.fill && s.fill->bound.empty()) {
    const f64 e = static_cast<f64>(s.fill->max_extent_m) + 1.0;
    return {s.fill->seed.x - e, s.fill->seed.z - e, s.fill->seed.x + e, s.fill->seed.z + e};
  }
  Rect r = body_rect(body);
  // A lattice cell's interpolation past the outline; and a closed body with a wind draws its
  // swash's rim over the bank, at most 60 m past the outline (the water capability's
  // `rim_rings`), which the host's answer then measures from the body's own mesh.
  const f64 past = !s.fill && body.wind_m_s > 0.0f ? 61.0 : 1.0;
  r.x0 -= past;
  r.z0 -= past;
  r.x1 += past;
  r.z1 += past;
  return r;
}

// **The one question** (W223; water_live.md, "Beside baked water"): whether baked water `index`
// (a channel or a body) is drawn at world (x, z), by the host's answer.
bool baked_drawn(const DomainWaters& waters, bool channel, u32 index, f64 x, f64 z) {
  return waters.drawn.at(waters.drawn.context, channel, index, x, z);
}

// The domain's cells whose centres lie inside `r`, as [x0, x1) x [y0, y1).
void cells_in(const scene::LiveWater& block, u32 nx, u32 ny, const Rect& r, u32& x0, u32& x1,
              u32& y0, u32& y1) {
  const f64 cell = static_cast<f64>(block.cell_m);
  const auto range = [cell](f64 lo, f64 hi, u32 n, u32& a, u32& b) {
    // centre (i + 0.5) * cell in [lo, hi): i in [ceil(lo / cell - 0.5), ceil(hi / cell - 0.5))
    const f64 fa = std::ceil(lo / cell - 0.5);
    const f64 fb = std::ceil(hi / cell - 0.5);
    a = fa <= 0.0 ? 0u : (fa >= static_cast<f64>(n) ? n : static_cast<u32>(fa));
    b = fb <= 0.0 ? 0u : (fb >= static_cast<f64>(n) ? n : static_cast<u32>(fb));
    if (b < a) b = a;
  };
  range(r.x0 - block.origin.x, r.x1 - block.origin.x, nx, x0, x1);
  range(r.z0 - block.origin.z, r.z1 - block.origin.z, ny, y0, y1);
}

// The first of the domain's cell centres inside `rough` at which water (channel, index) is drawn;
// false where it is drawn at none. `asked` counts the questions.
bool first_drawn_cell(const scene::LiveWater& block, u32 nx, u32 ny, const DomainWaters& waters,
                      bool channel, u32 index, const Rect& rough, u32& cx, u32& cy, u64& asked) {
  u32 x0 = 0, x1 = 0, y0 = 0, y1 = 0;
  cells_in(block, nx, ny, rough, x0, x1, y0, y1);
  const f64 cell = static_cast<f64>(block.cell_m);
  for (u32 y = y0; y < y1; ++y) {
    for (u32 x = x0; x < x1; ++x) {
      ++asked;
      if (baked_drawn(waters, channel, index, block.origin.x + (x + 0.5) * cell,
                      block.origin.z + (y + 0.5) * cell)) {
        cx = x;
        cy = y;
        return true;
      }
    }
  }
  return false;
}

// The block's grid, as `domain_from_block` makes it (0 where it is not whole).
void grid_of(const scene::LiveWater& block, u32& nx, u32& ny) {
  const f64 cell = static_cast<f64>(block.cell_m);
  nx = 0;
  ny = 0;
  if (!(cell > 0.0)) return;
  const f64 fx = std::round(static_cast<f64>(block.size.x) / cell);
  const f64 fz = std::round(static_cast<f64>(block.size.y) / cell);
  if (fx >= 1.0 && fx <= k_most_cells_a_side) nx = static_cast<u32>(fx);
  if (fz >= 1.0 && fz <= k_most_cells_a_side) ny = static_cast<u32>(fz);
}

// Even-odd: whether world (x, z) is inside the polygon.
template <typename Points>
bool in_polygon(const Points& poly, f64 x, f64 z) {
  bool in = false;
  if (poly.size() < 3) return false;
  const u32 n = static_cast<u32>(poly.size());
  for (u32 i = 0, j = n - 1; i < n; j = i++) {
    const f64 zi = poly[i].z;
    const f64 zj = poly[j].z;
    if ((zi > z) != (zj > z)) {
      const f64 xc = poly[j].x + (z - zj) * (poly[i].x - poly[j].x) / (zi - zj);
      if (x < xc) in = !in;
    }
  }
  return in;
}

// Whether a circle's or a polygon's outline covers world (x, z); a fill is flooded on the grid
// after the bed is known (`flood_start`).
bool start_covers(const scene::WaterBody& body, f64 x, f64 z) {
  const scene::WaterShape& s = body.shape;
  if (s.circle) {
    const f64 dx = x - s.circle->center.x;
    const f64 dz = z - s.circle->center.z;
    const f64 r = static_cast<f64>(s.circle->radius_m);
    return dx * dx + dz * dz <= r * r;
  }
  if (!s.polygon.empty()) return in_polygon(s.polygon, x, z);
  return false;
}

std::string metres(f64 v) {
  char text[32];
  std::snprintf(text, sizeof text, "%.3f", v);
  return text;
}

// W246: adds `cells` questions and the time since `start` to the water's entry, made the first
// time the water is met (the channels share one).
void charge(Vector<BakedWaterCost>* by_water, bool channel, u32 index, const std::string& name,
            u64 cells, std::chrono::steady_clock::time_point start) {
  if (by_water == nullptr) return;
  const f64 ms =
      std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - start).count();
  for (BakedWaterCost& c : *by_water) {
    if (c.channels != channel || (!channel && c.index != index)) continue;
    c.cells_asked += cells;
    c.ms += ms;
    return;
  }
  BakedWaterCost c;
  if (!channel) c.name = name;
  c.channels = channel;
  c.index = channel ? 0u : index;
  c.cells_asked = cells;
  c.ms = ms;
  by_water->push_back(std::move(c));
}

}  // namespace

bool check_baked_water(const scene::LiveWater& block, const DomainWaters& waters,
                       std::string* error, u64* cells_asked, Vector<BakedWaterCost>* by_water) {
  const Rect domain = domain_rect(block);
  const std::string who = "live_water \"" + block.name + "\"";
  u32 nx = 0, ny = 0;
  grid_of(block, nx, ny);
  u64 asked = 0;
  const bool drawn = waters.drawn.at != nullptr;
  // W223: with the host's answer, a water is refused only where it is drawn at one of the domain's
  // cell centres; without it, by its rough footprint, as W211 judged it.
  const auto at = [&](u32 cx, u32 cy) {
    const f64 cell = static_cast<f64>(block.cell_m);
    return " (it is drawn at world (" + metres(block.origin.x + (cx + 0.5) * cell) + ", " +
           metres(block.origin.z + (cy + 0.5) * cell) + "), the domain's cell (" +
           std::to_string(cx) + ", " + std::to_string(cy) + "))";
  };
  for (u32 k = 0; k < static_cast<u32>(waters.bodies.size()); ++k) {
    const scene::WaterBody& body = waters.bodies[k];
    if (!block.start_body.empty() && body.name == block.start_body) {
      if (!within(body_rect(body), domain))
        return fail(error, who + " starts from the baked body \"" + body.name +
                               "\", which does not lie wholly inside the domain");
      continue;
    }
    const std::string sentence = who + " and the baked water body \"" + body.name +
                                 "\" cover the same ground: name the body as the domain's "
                                 "start_body, or move one of them";
    if (!drawn) {
      if (overlaps(body_rect(body), domain)) return fail(error, sentence);
      continue;
    }
    const Rect rough = body_rough(body);
    if (!overlaps(rough, domain)) continue;
    u32 cx = 0, cy = 0;
    const auto start = std::chrono::steady_clock::now();
    const u64 before = asked;
    const bool hit = first_drawn_cell(block, nx, ny, waters, false, k, rough, cx, cy, asked);
    charge(by_water, false, k, body.name, asked - before, start);  // W246
    if (hit) {
      if (cells_asked != nullptr) *cells_asked = asked;
      return fail(error, sentence + at(cx, cy));
    }
  }
  // W246: the channels together, their footprints' walk included.
  const auto channels_start = std::chrono::steady_clock::now();
  const u64 channels_before = asked;
  const auto charge_channels = [&] {
    if (drawn && !waters.channels.empty())
      charge(by_water, true, 0, std::string(), asked - channels_before, channels_start);
  };
  for (u32 k = 0; k < static_cast<u32>(waters.channels.size()); ++k) {
    if (k == waters.claimed_channel) continue;  // W252: a mixed area's reach, claimed
    const scene::WaterChannel& channel = waters.channels[k];
    const std::string sentence = who + " and the baked water channel \"" + channel.name +
                                 "\" cover the same ground: a channel inside a live domain is a "
                                 "later stage's";
    if (!drawn) {
      if (channel_overlaps(channel, domain)) return fail(error, sentence);
      continue;
    }
    Rect rough;
    u32 cx = 0, cy = 0;
    if (channel_overlaps(channel, domain, &rough) &&
        first_drawn_cell(block, nx, ny, waters, true, k, rough, cx, cy, asked)) {
      charge_channels();
      if (cells_asked != nullptr) *cells_asked = asked;
      return fail(error, sentence + at(cx, cy));
    }
  }
  charge_channels();
  if (cells_asked != nullptr) *cells_asked = asked;
  return true;
}

void edge_meets(const scene::LiveWater& block, const DomainWaters& waters, EdgeMeets out[4],
                u64* cells_asked, Vector<BakedWaterCost>* by_water) {
  for (u32 e = 0; e < 4; ++e)
    out[e] = EdgeMeets{};
  u32 nx = 0, ny = 0;
  grid_of(block, nx, ny);
  if (waters.drawn.at == nullptr || nx == 0 || ny == 0) return;
  // Every edge but a wall lets water across, and what crosses it is counted (W279).
  const std::array<const scene::LiveWaterEdge*, 4> sides = block_edges(block);
  bool open[4];
  for (u32 e = 0; e < 4; ++e)
    open[e] = sides[e]->kind != scene::LiveWaterEdgeKind::Wall;
  const f64 cell = static_cast<f64>(block.cell_m);
  const f64 reach = static_cast<f64>(k_meet_rows) * cell;
  const Rect d = domain_rect(block);
  u64 asked = 0;
  for (u32 e = 0; e < 4; ++e) {
    if (!open[e]) continue;
    const bool along_z = e == k_edge_west || e == k_edge_east;
    const u32 n = along_z ? ny : nx;
    EdgeMeets& m = out[e];
    m.edge_cells = n;
    // The strip `k_meet_rows` cells wide past the edge, for the rough footprints.
    Rect strip = d;
    if (e == k_edge_west) {
      strip.x1 = d.x0;
      strip.x0 = d.x0 - reach;
    } else if (e == k_edge_east) {
      strip.x0 = d.x1;
      strip.x1 = d.x1 + reach;
    } else if (e == k_edge_south) {
      strip.z1 = d.z0;
      strip.z0 = d.z0 - reach;
    } else {
      strip.z0 = d.z1;
      strip.z1 = d.z1 + reach;
    }
    // How many of the edge's cells water (channel, k) is drawn past, and the first and last.
    const auto take = [&](bool channel, u32 k, const std::string& name) {
      u32 met = 0, first = 0, last = 0;
      for (u32 i = 0; i < n; ++i) {
        const f64 along = (i + 0.5) * cell;
        bool hit = false;
        for (u32 r = 0; r < k_meet_rows && !hit; ++r) {
          const f64 past = (r + 0.5) * cell;
          f64 x = d.x0 + along;
          f64 z = d.z0 + along;
          if (e == k_edge_west) x = d.x0 - past;
          if (e == k_edge_east) x = d.x1 + past;
          if (e == k_edge_south) z = d.z0 - past;
          if (e == k_edge_north) z = d.z1 + past;
          ++asked;
          hit = baked_drawn(waters, channel, k, x, z);
        }
        if (!hit) continue;
        if (met == 0) first = i;
        last = i;
        ++met;
      }
      if (met <= m.cells) return;
      m.name = name;
      m.channel = channel;
      m.index = k;
      m.cells = met;
      m.first = first;
      m.last = last;
    };
    for (u32 k = 0; k < static_cast<u32>(waters.bodies.size()); ++k) {
      const scene::WaterBody& body = waters.bodies[k];
      if (!block.start_body.empty() && body.name == block.start_body) continue;
      if (!overlaps(body_rough(body), strip)) continue;
      const auto start = std::chrono::steady_clock::now();
      const u64 before = asked;
      take(false, k, body.name);
      charge(by_water, false, k, body.name, asked - before, start);  // W246
    }
    const auto channels_start = std::chrono::steady_clock::now();
    const u64 channels_before = asked;
    for (u32 k = 0; k < static_cast<u32>(waters.channels.size()); ++k) {
      Rect rough;
      if (channel_overlaps(waters.channels[k], strip, &rough))
        take(true, k, waters.channels[k].name);
    }
    if (!waters.channels.empty())
      charge(by_water, true, 0, std::string(), asked - channels_before, channels_start);
  }
  if (cells_asked != nullptr) *cells_asked += asked;
}

void edge_inflows(const scene::LiveWater& block, std::span<const scene::WaterChannel> channels,
                  Vector<EdgeInflow>& out) {
  out.clear();
  u32 nx = 0, ny = 0;
  grid_of(block, nx, ny);
  if (nx == 0 || ny == 0) return;
  const f64 cell = static_cast<f64>(block.cell_m);
  const f64 reach = static_cast<f64>(k_meet_rows) * cell;
  const Rect d = domain_rect(block);
  const std::array<const scene::LiveWaterEdge*, 4> sides = block_edges(block);
  const f64 heading_cos = std::cos(k_inflow_heading_deg * 3.14159265358979323846 / 180.0);
  for (u32 k = 0; k < static_cast<u32>(channels.size()); ++k) {
    const scene::WaterChannel& c = channels[k];
    const u32 n = static_cast<u32>(c.points.size());
    // Every station's arrays as long as its points (the scene's reader refuses a channel whose
    // are not; the rule's own callers may not have read it).
    if (n < 2 || c.discharge_m3s.size() < n || c.wet_left_m.size() < n || c.wet_right_m.size() < n)
      continue;
    const WorldPos& p = c.points[n - 1];
    const WorldPos& q = c.points[n - 2];
    const f64 hx = p.x - q.x;
    const f64 hz = p.z - q.z;
    const f64 length = std::sqrt(hx * hx + hz * hz);
    if (!(length > 0.0)) continue;
    for (u32 e = 0; e < 4; ++e) {
      // How far the station stands outside the edge's line, where it is along the edge, and the
      // inward normal.
      f64 outside = 0.0, along = 0.0, in_x = 0.0, in_z = 0.0;
      u32 cells = nx;
      if (e == k_edge_west) {
        outside = d.x0 - p.x;
        along = p.z - d.z0;
        in_x = 1.0;
        cells = ny;
      } else if (e == k_edge_east) {
        outside = p.x - d.x1;
        along = p.z - d.z0;
        in_x = -1.0;
        cells = ny;
      } else if (e == k_edge_south) {
        outside = d.z0 - p.z;
        along = p.x - d.x0;
        in_z = 1.0;
      } else {
        outside = p.z - d.z1;
        along = p.x - d.x0;
        in_z = -1.0;
      }
      const f64 extent = static_cast<f64>(cells) * cell;
      if (outside < 0.0 || outside > reach || along < 0.0 || along > extent) continue;
      // Heading in within `k_inflow_heading_deg` of the inward normal: one heading out, along the
      // edge or across it at a slant would lay its wet reach along the edge's whole length.
      if (!((hx * in_x + hz * in_z) / length >= heading_cos)) continue;
      // The edge's cells whose centres on the edge's line lie within the station's wet reach,
      // left the side of (-hz, hx).
      const f64 lx = -hz / length;
      const f64 lz = hx / length;
      const f64 wet_l = static_cast<f64>(c.wet_left_m[n - 1]);
      const f64 wet_r = static_cast<f64>(c.wet_right_m[n - 1]);
      EdgeInflow in;
      in.channel = c.name;
      in.index = k;
      in.edge = e;
      // Only through an edge that brings no water of its own (W229: an open edge's ghost draws
      // water in; W279: a flux, stage or brink edge's holds what is outside it).
      in.taken = edge_shut_to_inflow(sides[e]->kind);
      bool any = false;
      for (u32 i = 0; i < cells; ++i) {
        const f64 s = (i + 0.5) * cell;
        const f64 x = e == k_edge_west ? d.x0 : (e == k_edge_east ? d.x1 : d.x0 + s);
        const f64 z = e == k_edge_south ? d.z0 : (e == k_edge_north ? d.z1 : d.z0 + s);
        const f64 lateral = (x - p.x) * lx + (z - p.z) * lz;
        if (lateral < -wet_r || lateral > wet_l) continue;
        if (!any) in.first = i;
        in.last = i;
        any = true;
      }
      if (!any) {  // a stream narrower than a cell: the cell it enters through
        const f64 i = std::floor(along / cell);
        in.first = in.last = i >= static_cast<f64>(cells) ? cells - 1 : static_cast<u32>(i);
      }
      in.discharge_m3s = static_cast<f64>(c.discharge_m3s[n - 1]);
      out.push_back(std::move(in));
      break;  // one edge a stream
    }
  }
}

bool domain_from_block(const scene::LiveWater& block, DomainDesc& out, std::string* error,
                       const DomainGround* ground, const DomainWaters* waters) {
  out = DomainDesc{};
  out.name = block.name;
  out.live = block.tier == scene::LiveWaterTier::Live;
  out.bed_from_ground = block.bed_from_ground;
  out.start_body = block.start_body;
  const f64 cell = static_cast<f64>(block.cell_m);
  if (!(cell > 0.0)) return fail(error, "live_water.cell_m must be above 0");
  const f64 sx = static_cast<f64>(block.size.x) / cell;
  const f64 sz = static_cast<f64>(block.size.y) / cell;
  const f64 nx = std::round(sx);
  const f64 nz = std::round(sz);
  if (!(nx >= 1.0) || !(nz >= 1.0) || std::fabs(sx - nx) > 1e-6 * nx ||
      std::fabs(sz - nz) > 1e-6 * nz)
    return fail(error, "live_water.size must be a whole number of cells each way, at least one");
  if (nx > k_most_cells_a_side || nz > k_most_cells_a_side)
    return fail(error, "live_water is past 4096 cells a side");
  out.grid.nx = static_cast<u32>(nx);
  out.grid.ny = static_cast<u32>(nz);
  out.grid.cell_m = block.cell_m;
  out.grid.origin = block.origin;
  out.manning = static_cast<f64>(block.manning);
  if (!(out.manning >= 0.0)) return fail(error, "live_water.manning must be 0 or above");
  if (block.bed_from_ground && (ground == nullptr || ground->height == nullptr))
    return fail(error, "live_water.bed_from_ground: the scene has no ground to take the bed from");
  // The rule beside baked water, before anything is sampled (water_live.md, "Beside baked water").
  const scene::WaterBody* start = nullptr;
  if (!block.start_body.empty()) {
    if (waters != nullptr) {
      for (const scene::WaterBody& body : waters->bodies)
        if (body.name == block.start_body) start = &body;
    }
    if (start == nullptr)
      return fail(error, "live_water.start_body names \"" + block.start_body +
                             "\", which is not one of the scene's water bodies");
  }
  if (out.live && waters != nullptr) {
    const auto start_check = std::chrono::steady_clock::now();
    const bool ok =
        check_baked_water(block, *waters, error, &out.baked_cells_asked, &out.baked_by_water);
    if (ok)  // W223's edges
      edge_meets(block, *waters, out.meets, &out.baked_cells_asked, &out.baked_by_water);
    out.baked_check_ms =
        std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - start_check)
            .count();
    if (!ok) return false;
  }
  // A baked block steps nothing, so it takes no water from a body: its fill is never flooded over
  // the floor it does not sample (the tier's documented fallback loads as it did).
  if (!out.live) start = nullptr;
  // W279 (water_live.md, "An edge's kind"): each edge's kind is the step's, and a flux edge's
  // discharge and a stage edge's level are what the step's edges are set to (`LiveWater::create`,
  // `DeviceStep::set_edges`), held through every tick. A value its kind does not read is refused.
  const std::array<const scene::LiveWaterEdge*, 4> sides = block_edges(block);
  water_state::Edge* kinds[4] = {&out.edges.west, &out.edges.east, &out.edges.south,
                                 &out.edges.north};
  for (u32 e = 0; e < 4; ++e) {
    const scene::LiveWaterEdge& side = *sides[e];
    const std::string at_edge = std::string("live_water.") + k_edge_names[e];
    const f64 q = static_cast<f64>(side.discharge_m3s);
    // A scene's read refuses a kind past the last; a block made in code is held to it here, since
    // the step would run one as a wall while the meets and the inflows took it for something else.
    if (static_cast<u32>(side.kind) > static_cast<u32>(scene::LiveWaterEdgeKind::Critical))
      return fail(error, at_edge + ".kind " + std::to_string(static_cast<u32>(side.kind)) +
                             " is not an edge kind (0 to 5)");
    if (side.kind == scene::LiveWaterEdgeKind::Flux) {
      if (!(q >= 0.0) || !std::isfinite(q))
        return fail(error, at_edge + ".discharge_m3s must be a finite discharge, 0 or above");
    } else if (q != 0.0) {
      return fail(error, at_edge + ".discharge_m3s is read only by a Flux edge");
    }
    if (side.kind == scene::LiveWaterEdgeKind::Stage) {
      if (!std::isfinite(side.level_m))
        return fail(error, at_edge + ".level_m must be a finite world height");
    } else if (side.level_m != 0.0) {
      return fail(error, at_edge + ".level_m is read only by a Stage edge");
    }
    *kinds[e] = step_edge(side.kind);
    out.edge_discharge_m3s[e] = q;
    out.edge_level_m[e] = side.level_m;
  }
  const u32 cells = out.grid.nx * out.grid.ny;
  out.bed_m.resize(cells, 0.0);
  out.depth_m.resize(cells, 0.0);
  // The sources: each discharge over the cells whose centres it covers, as a rate per area.
  if (!block.sources.empty()) {
    out.source_m_per_s.resize(cells, 0.0);
    const f64 area = cell * cell;
    for (u32 k = 0; k < static_cast<u32>(block.sources.size()); ++k) {
      const scene::LiveWaterSource& src = block.sources[k];
      // Only the rectangle's own range of cells (and one either side) is asked, not the grid.
      const auto range = [cell](f64 lo, f64 hi, u32 n, u32& a, u32& b) {
        const f64 fa = std::floor(lo / cell) - 1.0;
        const f64 fb = std::ceil(hi / cell) + 1.0;
        a = fa <= 0.0 ? 0u : (fa >= static_cast<f64>(n) ? n : static_cast<u32>(fa));
        b = fb <= 0.0 ? 0u : (fb >= static_cast<f64>(n) ? n : static_cast<u32>(fb));
      };
      u32 x0 = 0, x1 = 0, y0 = 0, y1 = 0;
      range(static_cast<f64>(src.min.x), static_cast<f64>(src.max.x), out.grid.nx, x0, x1);
      range(static_cast<f64>(src.min.y), static_cast<f64>(src.max.y), out.grid.ny, y0, y1);
      u32 covered = 0;
      for (u32 y = y0; y < y1; ++y)
        for (u32 x = x0; x < x1; ++x)
          if (inside((x + 0.5) * cell, (y + 0.5) * cell, src.min, src.max)) ++covered;
      if (covered == 0)
        return fail(error, "live_water.sources[" + std::to_string(k) +
                               "] covers no cell's centre: a source must cover at least one cell");
      const f64 q = static_cast<f64>(src.discharge_m3s);
      const f64 rate = q / (static_cast<f64>(covered) * area);
      for (u32 y = y0; y < y1; ++y)
        for (u32 x = x0; x < x1; ++x)
          if (inside((x + 0.5) * cell, (y + 0.5) * cell, src.min, src.max))
            out.source_m_per_s[y * out.grid.nx + x] += rate;
      out.discharge_m3s += q;
    }
  }
  // W223: a baked channel that runs in through an edge is a source over the edge's own row of
  // cells under its wet reach (water_live.md, "A stream that runs in").
  if (out.live && waters != nullptr) {
    edge_inflows(block, waters->channels, out.inflows);
    for (const EdgeInflow& in : out.inflows) {
      if (!in.taken || in.index == waters->claimed_channel) continue;  // open edge; W252's reach
      if (out.source_m_per_s.empty()) out.source_m_per_s.resize(cells, 0.0);
      const f64 rate = in.discharge_m3s / (static_cast<f64>(in.last - in.first + 1) * cell * cell);
      for (u32 i = in.first; i <= in.last; ++i) {
        const u32 x = in.edge == k_edge_west ? 0 : (in.edge == k_edge_east ? out.grid.nx - 1 : i);
        const u32 y = in.edge == k_edge_south ? 0 : (in.edge == k_edge_north ? out.grid.ny - 1 : i);
        out.source_m_per_s[y * out.grid.nx + x] += rate;
      }
      out.discharge_m3s += in.discharge_m3s;
    }
  }
  const f64 datum = block.origin.y;
  // W240: the bed's own span, the host's ground asked at every cell's centre, timed alone so the
  // host's `bed_load_ms` holds the bed and nothing else (water_live.md, "When.").
  if (block.bed_from_ground) {
    const auto start_bed = std::chrono::steady_clock::now();
    for (u32 y = 0; y < out.grid.ny; ++y) {
      for (u32 x = 0; x < out.grid.nx; ++x) {
        const f64 wx = block.origin.x + (x + 0.5) * cell;
        const f64 wz = block.origin.z + (y + 0.5) * cell;
        f64 h = 0.0;
        if (!ground->height(ground->context, wx, wz, h) || !(h == h))
          return fail(error, "live_water.bed_from_ground: no ground under cell (" +
                                 std::to_string(x) + ", " + std::to_string(y) + ") at world (" +
                                 metres(wx) + ", " + metres(wz) + ")");
        out.bed_m[y * out.grid.nx + x] = h - datum;
      }
    }
    out.bed_ms =
        std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - start_bed)
            .count();
  }
  for (u32 y = 0; y < out.grid.ny; ++y) {
    for (u32 x = 0; x < out.grid.nx; ++x) {
      const f64 cx = (x + 0.5) * cell;
      const f64 cz = (y + 0.5) * cell;
      const f64 wx = block.origin.x + cx;
      const f64 wz = block.origin.z + cz;
      f64 bed = out.bed_m[y * out.grid.nx + x];  // the ground's, or 0 (the floor)
      for (const scene::LiveWaterBox& box : block.boxes) {
        if (inside(cx, cz, box.min, box.max)) bed = std::max(bed, static_cast<f64>(box.height_m));
      }
      // (A box or ramp over the ground: the highest wins, so a dam stands on real ground.)
      for (const scene::LiveWaterRamp& ramp : block.ramps) {
        if (!inside(cx, cz, ramp.min, ramp.max)) continue;
        const f64 lo = static_cast<f64>(ramp.along_z ? ramp.min.y : ramp.min.x);
        const f64 hi = static_cast<f64>(ramp.along_z ? ramp.max.y : ramp.max.x);
        const f64 at = ramp.along_z ? cz : cx;
        const f64 t = hi > lo ? (at - lo) / (hi - lo) : 0.0;
        const f64 h = static_cast<f64>(ramp.from_m) +
                      (static_cast<f64>(ramp.to_m) - static_cast<f64>(ramp.from_m)) * t;
        bed = std::max(bed, h);
      }
      f64 level = -std::numeric_limits<f64>::infinity();
      for (const scene::LiveWaterRegion& region : block.water) {
        if (region.seed.has_value()) continue;  // W371: flooded below, once the bed is whole
        if (inside(cx, cz, region.min, region.max))
          level = std::max(level, static_cast<f64>(region.level_m));
      }
      if (start != nullptr && start_covers(*start, wx, wz))
        level = std::max(level, start->level_m - datum);
      const u32 i = y * out.grid.nx + x;
      out.bed_m[i] = bed;
      out.depth_m[i] = level > bed ? level - bed : 0.0;
    }
  }
  if (start != nullptr && start->shape.fill) {
    // A body that fills: flooded on the domain's grid from its seed's cell over the cells whose bed
    // is below its level (four neighbours, inside its bound where it has one), as the reader floods
    // its own lattice. A flood that reaches the domain's edge spills past it: refused.
    const scene::WaterFill& fill = *start->shape.fill;
    const f64 level = start->level_m - datum;
    const f64 seed_x = (fill.seed.x - block.origin.x) / cell;
    const f64 seed_z = (fill.seed.z - block.origin.z) / cell;
    if (!(seed_x >= 0.0 && seed_z >= 0.0 && seed_x < out.grid.nx && seed_z < out.grid.ny))
      return fail(error,
                  "live_water.start_body \"" + start->name + "\": its seed is outside the domain");
    const u32 row = out.grid.nx;
    const u32 seed = static_cast<u32>(seed_z) * row + static_cast<u32>(seed_x);
    if (!(out.bed_m[seed] < level))
      return fail(error, "live_water.start_body \"" + start->name +
                             "\": the bed at its seed stands at or above its level");
    Vector<u8> seen;
    seen.resize(cells, 0);
    Vector<u32> todo;
    todo.push_back(seed);
    seen[seed] = 1;
    while (!todo.empty()) {
      const u32 i = todo.back();
      todo.pop_back();
      const u32 x = i % row;
      const u32 y = i / row;
      if (x == 0 || y == 0 || x + 1 == row || y + 1 == out.grid.ny)
        return fail(error, "live_water.start_body \"" + start->name +
                               "\" fills past the domain's edge: it must lie wholly inside");
      out.depth_m[i] = std::max(out.depth_m[i], level - out.bed_m[i]);
      const u32 next[4] = {i - 1, i + 1, i - row, i + row};
      for (const u32 j : next) {
        if (seen[j] != 0 || !(out.bed_m[j] < level)) continue;
        if (!fill.bound.empty() && !in_polygon(fill.bound, block.origin.x + (j % row + 0.5) * cell,
                                               block.origin.z + (j / row + 0.5) * cell))
          continue;
        seen[j] = 1;
        todo.push_back(j);
      }
    }
  }
  // W371 (water_live.md, "A region filled from a seed"): a region with a seed is flooded on the
  // domain's grid from the seed's cell over the cells whose bed is below its level, four
  // neighbours, stopped at its rectangle (a cell's centre inside it, as an unseeded region decides),
  // so a hollow under the level that its water does not reach stays dry. The highest level wins
  // as it does over a rectangle: a flooded cell's depth is the larger of the two. A baked block
  // floods none, as it floods no start body: it steps nothing over a floor it does not sample.
  for (u32 k = 0; out.live && k < static_cast<u32>(block.water.size()); ++k) {
    const scene::LiveWaterRegion& region = block.water[k];
    if (!region.seed.has_value()) continue;
    const std::string who = "live_water.water[" + std::to_string(k) + "]";
    const Vec2 seed_at = *region.seed;
    const f64 sx_m = static_cast<f64>(seed_at.x);
    const f64 sz_m = static_cast<f64>(seed_at.y);
    if (!inside(sx_m, sz_m, region.min, region.max))
      return fail(error, who + ".seed lies outside the region's rectangle");
    const f64 fx = sx_m / cell;
    const f64 fz = sz_m / cell;
    if (!(fx >= 0.0 && fz >= 0.0 && fx < static_cast<f64>(out.grid.nx) &&
          fz < static_cast<f64>(out.grid.ny)))
      return fail(error, who + ".seed lies outside the domain");
    const u32 row = out.grid.nx;
    const u32 rows = out.grid.ny;
    const u32 first = static_cast<u32>(fz) * row + static_cast<u32>(fx);
    const f64 level = static_cast<f64>(region.level_m);
    const auto in_bound = [&](u32 i) {
      const f64 at_x = (static_cast<f64>(i % row) + 0.5) * cell;
      const f64 at_z = (static_cast<f64>(i / row) + 0.5) * cell;
      return inside(at_x, at_z, region.min, region.max);
    };
    if (!in_bound(first))
      return fail(error, who + ".seed's cell has its centre outside the region's rectangle");
    if (!(out.bed_m[first] < level))
      return fail(error, who + ": the bed at its seed stands at or above its level");
    Vector<u8> seen;
    seen.resize(cells, 0);
    Vector<u32> todo;
    todo.push_back(first);
    seen[first] = 1;
    while (!todo.empty()) {
      const u32 i = todo.back();
      todo.pop_back();
      out.depth_m[i] = std::max(out.depth_m[i], level - out.bed_m[i]);
      const u32 x = i % row;
      const u32 y = i / row;
      u32 next[4];
      u32 n = 0;
      if (x > 0) next[n++] = i - 1;
      if (x + 1 < row) next[n++] = i + 1;
      if (y > 0) next[n++] = i - row;
      if (y + 1 < rows) next[n++] = i + row;
      for (u32 m = 0; m < n; ++m) {
        const u32 j = next[m];
        if (seen[j] != 0 || !(out.bed_m[j] < level) || !in_bound(j)) continue;
        seen[j] = 1;
        todo.push_back(j);
      }
    }
  }
  return true;
}

// ---- the owed ticks
// ------------------------------------------------------------------------------

void OwedTicks::owe(const OwedTick& tick) noexcept {
  if (!frozen_ && count_ >= k_freeze_lag_ticks) {
    frozen_ = true;
    ++freezes_;
  }
  if (frozen_ || count_ >= k_owed_capacity) {
    if (dropped_ == 0) first_dropped_ = tick.tick;
    ++dropped_;
    return;
  }
  ring_[(head_ + count_) % k_owed_capacity] = tick;
  ++count_;
}

u32 OwedTicks::take(u32 most, OwedTick* out) noexcept {
  u32 n = 0;
  while (n < most && count_ != 0) {
    out[n++] = ring_[head_];
    head_ = (head_ + 1) % k_owed_capacity;
    --count_;
  }
  if (count_ == 0) frozen_ = false;
  return n;
}

void OwedTicks::clear() noexcept { *this = OwedTicks{}; }

// ---- the domain
// ------------------------------------------------------------------------------------

LiveWater::~LiveWater() { destroy(); }

u32 LiveWater::ticks_per_frame() const noexcept {
  const u32 per = options_.slots_per_tick == 0 ? 1 : options_.slots_per_tick;
  const u32 n = options_.max_slots / per;
  return n == 0 ? 1 : (n > k_owed_capacity ? k_owed_capacity : n);
}

namespace {

// The step's grid and edges as a domain gives them, one function for `LiveWater::create` and for
// the trial before the scene's read (W227), so the two make the same step.
water_state::Config step_config(const DomainDesc& domain, const LiveOptions& options) noexcept {
  water_state::Config config;
  config.nx = domain.grid.nx;
  config.ny = domain.grid.ny;
  config.cell_m = static_cast<f64>(domain.grid.cell_m);
  config.edges = domain.edges;  // walls unless the block opened them (W211)
  // A side split by cells (W305): the step copies the lists.
  for (u32 e = 0; e < water_state::k_edge_count; ++e)
    config.edge_runs[e] = {domain.edge_runs[e].data(), domain.edge_runs[e].size()};
  if (options.foam) {
    config.carried = 1;
    config.carried_config[0] =
        water_state::foam_config(config, options.foam_water, options.foam_plume_m);
    config.carried_config[0].standing_fronts = options.foam_standing;
  }
  return config;
}

// W403: a flight turns the wet workgroups on by name, with no rebuild; a host that sets the option
// has them whatever this says. Read once, as a domain is made.
tunables::Bool g_wet_groups{
    "water_live.step.wet_groups", false,
    "Whether a live domain's step runs only the workgroups its water is in or can reach (W403): "
    "the same bytes as stepping every cell; read when the domain is made"};

// The step's form, the same for the trial and for the domain, as step_config is.
StepOptions step_options(const LiveOptions& options) noexcept {
  StepOptions step = options.step;
  step.wet_groups = step.wet_groups || (g_wet_groups.get() && !step.stored_faces);
  return step;
}

}  // namespace

bool try_live_step(const gfx::Device& device, const DomainDesc& domain, const LiveOptions& options,
                   std::string* why) {
  DeviceStep step;  // let go at the end of the scope: the trial keeps nothing on the device
  if (options.foam && !(options.foam_plume_m > 0.0))
    return fail(why, "water_live: a foam whose plume has no depth");
  return step.create(device, step_config(domain, options), step_options(options), why);
}

bool try_live_step(const gfx::Device& device, const scene::LiveWater& block,
                   const LiveOptions& options, std::string* why) {
  // Only what the step is made from: the grid and the edges. The bed's ground, the start body and
  // the baked water beside the domain are the load's, read after this answer.
  scene::LiveWater shape = block;
  shape.bed_from_ground = false;
  shape.start_body.clear();
  // W371: a seeded region floods the bed it is read over, which the trial does not sample.
  for (scene::LiveWaterRegion& region : shape.water)
    region.seed.reset();
  DomainDesc domain;
  if (!domain_from_block(shape, domain, why)) return false;
  return try_live_step(device, domain, options, why);
}

bool LiveWater::create(const gfx::Device& device, const DomainDesc& domain,
                       const LiveOptions& options, std::string* error) {
  destroy();
  options_ = options;
  if (options_.slots_per_tick == 0) options_.slots_per_tick = 1;
  grid_ = domain.grid;
  name_ = domain.name;
  if (options.foam && !(options.foam_plume_m > 0.0))
    return fail(error, "water_live: a foam whose plume has no depth");
  const water_state::Config config = step_config(domain, options);
  const u32 cells = config.nx * config.ny;
  if (domain.bed_m.size() != cells || domain.depth_m.size() != cells ||
      (!domain.source_m_per_s.empty() && domain.source_m_per_s.size() != cells) ||
      (!domain.hu_m2s.empty() && domain.hu_m2s.size() != cells) ||
      domain.hv_m2s.size() != domain.hu_m2s.size())
    return fail(error, "water_live: a domain whose bed, water or sources do not fit its grid");
  if (!step_.create(device, config, step_options(options_), error)) return false;
  device_ = &device;
  Vector<f64> zero;
  zero.resize(cells, 0.0);
  // W252: a mixed area's start moves along its reach; every other domain's is at rest.
  const bool moving = !domain.hu_m2s.empty();
  const f64* hu = moving ? domain.hu_m2s.data() : zero.data();
  const f64* hv = moving ? domain.hv_m2s.data() : zero.data();
  std::array<f64, water_state::k_edge_count> edge_q{}, edge_level{};
  for (u32 e = 0; e < water_state::k_edge_count; ++e) {
    edge_q[e] = domain.edge_discharge_m3s[e];
    edge_level[e] = domain.edge_level_m[e];
  }
  Vector<f64> manning;
  if (domain.manning > 0.0) manning.resize(cells, domain.manning);
  // The sources with the compensated remainder, the frame step's one form ("Sources", above): a
  // stream's rate spread over a few cells is a few millimetres a tick, but a spring's or a seep's
  // is under the last bit of a metre's depth, and the coarser clock cannot follow the card's
  // sub-steps.
  if (!step_.set_bed({domain.bed_m.data(), cells}, 0.0, error) ||
      !step_.set_manning({manning.data(), manning.size()}, error) ||
      !step_.set_source({domain.source_m_per_s.data(), domain.source_m_per_s.size()}, 1,
                        !domain.source_m_per_s.empty(), error) ||
      !step_.set_edges(edge_q, edge_level, domain.grid.origin.y, error) ||
      !step_.write_state({domain.depth_m.data(), cells}, {hu, cells}, {hv, cells}, error)) {
    destroy();
    return false;
  }
  const u64 block = u64{ticks_per_frame()} * sizeof(WaterLedger);
  if (!gfx::create_buffer(device, block * k_max_frame_slots, gfx::BufferUsage::TransferDst, true,
                          readback_, error)) {
    destroy();
    return false;
  }
  const f64 area = static_cast<f64>(grid_.cell_m) * static_cast<f64>(grid_.cell_m);
  initial_volume_m3_ = 0.0;
  for (u32 i = 0; i < cells; ++i)
    initial_volume_m3_ += static_cast<f64>(static_cast<f32>(domain.depth_m[i])) * area;
  committed_copy_ = step_.current_copy();
  start_depth_.resize(cells, 0.0);
  for (u32 i = 0; i < cells; ++i)
    start_depth_[i] = domain.depth_m[i];
  start_hu_.clear();
  start_hv_.clear();
  if (moving) {
    start_hu_.resize(cells, 0.0);
    start_hv_.resize(cells, 0.0);
    for (u32 i = 0; i < cells; ++i) {
      start_hu_[i] = domain.hu_m2s[i];
      start_hv_[i] = domain.hv_m2s[i];
    }
  }
  zeros_ = std::move(zero);
  discharge_m3s_ = domain.discharge_m3s;
  edges_ = domain.edges;
  return true;
}

bool LiveWater::restart(std::string* error) {
  if (!stepping()) return fail(error, "water_live: no domain");
  const u32 cells = step_.cell_count();
  step_.set_current_copy(committed_copy_);
  const bool moving = !start_hu_.empty();  // W252
  if (!step_.write_state({start_depth_.data(), cells},
                         {moving ? start_hu_.data() : zeros_.data(), cells},
                         {moving ? start_hv_.data() : zeros_.data(), cells}, error))
    return false;
  owed_.empty();
  armed_count_ = 0;
  recorded_slot_ = -1;
  last_steps_ = 0;
  // A read-back from before the restart describes the state that went (ADR-0081 decision 7).
  for (SlotRead& r : reads_) {
    if (r.pending) stats_.ticks_unread += r.count;
    r = SlotRead{};
  }
  committed_copy_ = step_.current_copy();
  ++stats_.restarts;
  // The ledger was emptied with the water: what the last read-back said is the water that went.
  stats_.source_m3 = 0.0;
  stats_.open_out_m3 = 0.0;
  for (f64& e : stats_.open_edge_m3)
    e = 0.0;
  stats_.roundoff_m3 = 0.0;
  return true;
}

void LiveWater::destroy() noexcept {
  if (readback_.buffer.valid() && device_ != nullptr) gfx::destroy_buffer(*device_, readback_);
  readback_ = {};
  step_.destroy();
  owed_.clear();
  armed_count_ = 0;
  committed_tick_ = 0;
  committed_copy_ = 0;
  recorded_slot_ = -1;
  recorded_tick_ = 0;
  sequence_ = 0;
  last_steps_ = 0;
  for (SlotRead& r : reads_)
    r = SlotRead{};
  imported_graph_ = nullptr;
  imports_valid_ = false;
  stats_ = LiveStats{};
  start_depth_.clear();
  zeros_.clear();
  discharge_m3s_ = 0.0;
  edges_ = water_state::Edges{};
  device_ = nullptr;
}

u16 LiveWater::install(sim::SimScheduler& scheduler) {
  sim::SystemDesc desc;
  desc.name = "water_live.ticks";
  desc.phase = sim::TickPhase::PostPhysics;
  desc.determinism = sim::Determinism::Derived;
  desc.writes_resources = sim::resource_mask("water_live.owed_ticks");
  desc.context = this;
  desc.tick = &ticks_tick;
  return scheduler.add_system(desc);
}

void LiveWater::owe_tick(u64 tick) noexcept {
  ++stats_.ticks_owed;
  OwedTick owed;
  owed.tick = tick;
  const f64 rate = world_rate_;
  if (rate > 0.0 && rate <= k_fastest_world_rate)
    owed.length_s = static_cast<f32>(rate / static_cast<f64>(k_tick_hz));
  owed_.owe(owed);
}

void LiveWater::prepare() noexcept {
  if (!stepping()) return;
  stats_.most_lag = std::max(stats_.most_lag, owed_.size());
  // A recording that never reached the queue keeps its ticks: they are recorded again.
  if (armed_count_ != 0) return;
  armed_count_ = owed_.take(ticks_per_frame(), armed_);
}

bool LiveWater::record(gfx::RenderGraph& graph, gfx::GpuTimer* timer, const char* zone, u32 slot,
                       std::string* error) {
  imported_graph_ = &graph;
  imports_valid_ = false;
  recorded_slot_ = -1;
  recorded_graph_ = nullptr;
  if (!stepping()) return true;
  if (slot >= k_max_frame_slots)
    return fail(error, "water_live: a frame slot past the four the step keeps read-backs for");
  // The slot's last read-back: begin_frame has waited for the recording that wrote it.
  if (reads_[slot].pending) fold(slot);
  if (armed_count_ == 0) return true;
  u32 stepping_ticks = 0;
  for (u32 k = 0; k < armed_count_; ++k) {
    lengths_[k] = armed_[k].length_s;
    if (armed_[k].length_s > 0.0f) ++stepping_ticks;
  }
  // From the copy the last committed recording left, whatever a failed recording did.
  step_.set_current_copy(committed_copy_);
  if (stepping_ticks != 0) {
    const u64 offset = u64{slot} * ticks_per_frame() * sizeof(WaterLedger);
    imports_ = step_.record_ticks(graph, {lengths_, armed_count_}, options_.slots_per_tick,
                                  readback_, offset, timer, zone);
    imports_valid_ = true;
    recorded_graph_ = &graph;
  }
  recorded_slot_ = static_cast<i32>(slot);
  recorded_tick_ = armed_[armed_count_ - 1].tick;
  ++stats_.recordings;
  return true;
}

void LiveWater::commit(u32 slot) noexcept {
  if (armed_count_ == 0 || recorded_slot_ != static_cast<i32>(slot)) return;
  SlotRead& r = reads_[slot];
  r.pending = false;
  r.count = 0;
  for (u32 k = 0; k < armed_count_; ++k) {
    if (armed_[k].length_s > 0.0f)
      r.ticks[r.count++] = armed_[k].tick;
    else
      ++stats_.ticks_still;
  }
  r.pending = r.count != 0;
  r.sequence = ++sequence_;
  stats_.ticks_committed += armed_count_;
  ++stats_.commits;
  committed_tick_ = recorded_tick_;
  committed_copy_ = step_.current_copy();
  armed_count_ = 0;
  recorded_slot_ = -1;
  recorded_graph_ = nullptr;
}

void LiveWater::fold(u32 slot) noexcept {
  SlotRead& r = reads_[slot];
  if (!r.pending) return;
  const u64 offset = u64{slot} * ticks_per_frame() * sizeof(WaterLedger);
  const auto* bytes = static_cast<const u8*>(readback_.mapped) + offset;
  for (u32 k = 0; k < r.count; ++k) {
    WaterLedger l;
    std::memcpy(&l, bytes + u64{k} * sizeof(WaterLedger), sizeof l);
    const u64 steps = l.steps;
    const u32 taken = static_cast<u32>(steps - last_steps_);
    last_steps_ = steps;
    stats_.substeps += taken;
    stats_.most_substeps = std::max(stats_.most_substeps, taken);
    if (l.remaining_s > 0.0f) ++stats_.overruns;
    stats_.time_s = static_cast<f64>(l.time_hi) + static_cast<f64>(l.time_lo);
    stats_.source_m3 = static_cast<f64>(l.source_hi) + static_cast<f64>(l.source_lo);
    stats_.open_out_m3 = open_edges_m3(l, stats_.open_edge_m3);
    stats_.roundoff_m3 = static_cast<f64>(l.roundoff_hi) + static_cast<f64>(l.roundoff_lo);
    stats_.last_tick_read = r.ticks[k];
    ++stats_.ticks_read;
  }
  r.pending = false;
}

void LiveWater::finish() noexcept {
  for (;;) {
    u32 best = k_max_frame_slots;
    for (u32 s = 0; s < k_max_frame_slots; ++s) {
      if (reads_[s].pending &&
          (best == k_max_frame_slots || reads_[s].sequence < reads_[best].sequence))
        best = s;
    }
    if (best == k_max_frame_slots) return;
    fold(best);
  }
}

StateView LiveWater::reader(gfx::RenderGraph& graph) {
  StateView view;
  if (!stepping()) return view;
  if (!imports_valid_ || imported_graph_ != &graph) {
    imports_ = step_.import_for_reader(graph);
    imported_graph_ = &graph;
    imports_valid_ = true;
  }
  // This recording's step, if it recorded, left the copy it wrote; otherwise the last committed one
  // holds the state (a recording that was never submitted changed nothing on the card).
  // Only in the graph that recording built: a reader of another graph (the recording never
  // reached the queue) reads the committed copy.
  const bool here = recorded_slot_ >= 0 && recorded_graph_ == &graph;
  const u32 copy = here ? step_.current_copy() : committed_copy_;
  view.state = imports_.state[copy];
  view.bed = imports_.bed;
  view.state_address = step_.state_buffer(copy).address;
  view.bed_address = step_.bed_buffer().address;
  view.tick = here ? recorded_tick_ : committed_tick_;
  return view;
}

bool LiveWater::read_volume(f64& volume_m3, std::string* error) {
  if (!stepping()) return fail(error, "water_live: no domain");
  const u32 cells = step_.cell_count();
  Vector<f32> planes;
  planes.resize(step_.state_planes() * cells, 0.0f);
  step_.set_current_copy(committed_copy_);
  if (!step_.read_state_bits({planes.data(), planes.size()}, error)) return false;
  const f64 area = static_cast<f64>(grid_.cell_m) * static_cast<f64>(grid_.cell_m);
  volume_m3 = 0.0;
  for (u32 i = 0; i < cells; ++i)
    volume_m3 += static_cast<f64>(planes[i]) * area;
  return true;
}

bool LiveWater::read_account(Account& out, std::string* error) {
  out = Account{};
  if (!stepping()) return fail(error, "water_live: no domain");
  const u32 cells = step_.cell_count();
  Vector<f32> planes;
  planes.resize(step_.state_planes() * cells, 0.0f);
  step_.set_current_copy(committed_copy_);
  if (!step_.read_state_bits({planes.data(), planes.size()}, error)) return false;
  const f64 area = static_cast<f64>(grid_.cell_m) * static_cast<f64>(grid_.cell_m);
  for (u32 i = 0; i < cells; ++i) {
    const f64 h = static_cast<f64>(planes[i]);
    out.volume_m3 += h * area;
    out.remainder_m3 += static_cast<f64>(planes[3 * cells + i]) * area;
    out.max_depth_m = std::max(out.max_depth_m, h);
    if (h > 0.0) ++out.wet_cells;
  }
  return true;
}

// W224 (water_live.md, "A mask region over a live domain"): wet as the read-back counts it, a
// depth above zero, so the outline and `wet_cells` of a state read at tick 0 are the same cells.
u64 wet_cells(const DomainDesc& domain, scene::TerrainMaskCells& out) {
  out = scene::TerrainMaskCells{};
  out.corner = domain.grid.origin;
  out.nx = domain.grid.nx;
  out.nz = domain.grid.ny;
  out.cell_m = domain.grid.cell_m;
  const u32 cells = domain.grid.nx * domain.grid.ny;
  u64 wet = 0;
  u32 run = 0;
  bool in = false;  // the runs start with the cells out
  for (u32 c = 0; c < cells; ++c) {
    const bool here = c < domain.depth_m.size() && domain.depth_m[c] > 0.0;
    if (here != in) {
      out.runs.push_back(run);
      run = 0;
      in = here;
    }
    ++run;
    if (here) ++wet;
  }
  out.runs.push_back(run);
  return wet;
}

// W372 (water_live.md, "A mask region over a live domain"): the four-neighbour piece of the wet
// cells holding the point's cell, by the same flood the start state's fills take, then its runs.
bool wet_piece(const DomainDesc& domain, f64 x, f64 z, scene::TerrainMaskCells& out, u64& wet,
               std::string* why) {
  out = scene::TerrainMaskCells{};
  wet = 0;
  const u32 row = domain.grid.nx;
  const u32 rows = domain.grid.ny;
  const u32 cells = row * rows;
  const f64 cell = static_cast<f64>(domain.grid.cell_m);
  const f64 fx = (x - domain.grid.origin.x) / cell;
  const f64 fz = (z - domain.grid.origin.z) / cell;
  if (!(cell > 0.0) || domain.depth_m.size() != cells ||
      !(fx >= 0.0 && fz >= 0.0 && fx < static_cast<f64>(row) && fz < static_cast<f64>(rows)))
    return fail(why, "the point (" + metres(x) + ", " + metres(z) + ") lies off the live water \"" +
                         domain.name + "\"");
  const u32 first = static_cast<u32>(fz) * row + static_cast<u32>(fx);
  if (!(domain.depth_m[first] > 0.0))
    return fail(why, "the point (" + metres(x) + ", " + metres(z) + ") is over a dry cell (" +
                         std::to_string(first % row) + ", " + std::to_string(first / row) +
                         ") of the live water \"" + domain.name +
                         "\" at tick 0: a piece is named by a point over its water");
  Vector<u8> in;
  in.resize(cells, 0);
  Vector<u32> todo;
  todo.push_back(first);
  in[first] = 1;
  while (!todo.empty()) {
    const u32 i = todo.back();
    todo.pop_back();
    ++wet;
    const u32 cx = i % row;
    const u32 cy = i / row;
    u32 next[4];
    u32 n = 0;
    if (cx > 0) next[n++] = i - 1;
    if (cx + 1 < row) next[n++] = i + 1;
    if (cy > 0) next[n++] = i - row;
    if (cy + 1 < rows) next[n++] = i + row;
    for (u32 m = 0; m < n; ++m) {
      const u32 j = next[m];
      if (in[j] != 0 || !(domain.depth_m[j] > 0.0)) continue;
      in[j] = 1;
      todo.push_back(j);
    }
  }
  out.corner = domain.grid.origin;
  out.nx = row;
  out.nz = rows;
  out.cell_m = domain.grid.cell_m;
  u32 run = 0;
  bool inside_run = false;  // the runs start with the cells out
  for (u32 c = 0; c < cells; ++c) {
    const bool here = in[c] != 0;
    if (here != inside_run) {
      out.runs.push_back(run);
      run = 0;
      inside_run = here;
    }
    ++run;
  }
  out.runs.push_back(run);
  return true;
}

}  // namespace engine::water_live

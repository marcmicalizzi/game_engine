#include <systems/water_live/mixed_area.h>

#include <algorithm>
#include <cmath>
#include <limits>

// A mixed area (roadmap W252; ADR-0083; docs/subsystems/water_live.md, "A mixed area"): the
// channel's live reach found from its own stations, the domain cut at its two ends, W251's baked
// edges at those ends, and the stations' answer laid on the cells as the water at tick 0.

namespace engine::water_live {

namespace {

constexpr f64 k_pi = 3.14159265358979323846;
// A channel's flags (domain/scene_gen/water_channel.h, which this module does not link): bit 5,
// a fall's lip. A run stops at a lip: the fall stays baked and its pool below is another reach.
constexpr u16 k_flag_lip = u16{1} << 5;

bool fail(std::string* error, const std::string& message) {
  if (error != nullptr) *error = message;
  return false;
}

bool is_lip(const scene::WaterChannel& c, u32 i) {
  return i < c.flags.size() && (c.flags[i] & k_flag_lip) != 0;
}

// The station's place on the area's axis.
f64 on_axis(const WorldPos& p, u32 axis) { return axis == 0 ? p.x : p.z; }

void set_edge(water_state::Edges& edges, u32 side, water_state::Edge kind) {
  if (side == k_edge_west) edges.west = kind;
  if (side == k_edge_east) edges.east = kind;
  if (side == k_edge_south) edges.south = kind;
  if (side == k_edge_north) edges.north = kind;
}

}  // namespace

bool station_live(const scene::WaterChannel& channel, u32 i) noexcept {
  if (i >= channel.slope.size()) return false;
  const f64 slope = static_cast<f64>(channel.slope[i]);
  if (!(slope < k_live_reach_ceiling)) return false;  // never past it, whatever the class says
  if (i < channel.reach.size())
    return channel.reach[i] <= 2;  // dune-ripple, pool-riffle, plane-bed
  return slope < k_live_reach_slope;
}

bool check_mixed_area(const scene::LiveWater& area, std::string* error) {
  const std::string who = "live_water \"" + area.name + "\" (Mixed)";
  if (!area.boxes.empty() || !area.ramps.empty() || !area.water.empty() || !area.sources.empty() ||
      !area.start_body.empty() || area.west.kind != scene::LiveWaterEdgeKind::Wall ||
      area.east.kind != scene::LiveWaterEdgeKind::Wall ||
      area.south.kind != scene::LiveWaterEdgeKind::Wall ||
      area.north.kind != scene::LiveWaterEdgeKind::Wall)
    return fail(error, who +
                           " names water of its own (boxes, ramps, water, sources, an edge that is "
                           "not a wall or a start body): a mixed area's water is found from the "
                           "baked answer, not named (ADR-0083 decision 1)");
  if (!area.bed_from_ground)
    return fail(error, who + ": its bed must be the scene's ground (bed_from_ground)");
  const f64 cell = static_cast<f64>(area.cell_m);
  if (cell != 0.25 && cell != 0.5 && cell != 1.0 && cell != 2.0)
    return fail(error, who + ": its cell_m must be one of the four classes, 0.25, 0.5, 1 or 2 m");
  // On its cells' grid in the world, so its tiles (W253) and every area of a class share one grid.
  const auto on_grid = [cell](f64 v) {
    const f64 k = v / cell;
    return std::fabs(k - std::round(k)) <= 1e-6 * std::max(1.0, std::fabs(k));
  };
  if (!on_grid(area.origin.x) || !on_grid(area.origin.z))
    return fail(error, who +
                           ": its corner must stand on its cells' grid in the world (x and z "
                           "whole numbers of cell_m)");
  return true;
}

void mixed_reaches(const scene::LiveWater& area, std::span<const scene::WaterChannel> channels,
                   Vector<MixedReach>& out) {
  out.clear();
  const f64 x0 = area.origin.x;
  const f64 z0 = area.origin.z;
  const f64 x1 = x0 + static_cast<f64>(area.size.x);
  const f64 z1 = z0 + static_cast<f64>(area.size.y);
  for (u32 k = 0; k < static_cast<u32>(channels.size()); ++k) {
    const scene::WaterChannel& c = channels[k];
    const u32 n = static_cast<u32>(c.points.size());
    if (n < 2 || c.discharge_m3s.size() < n || c.froude.size() < n || c.wet_left_m.size() < n ||
        c.wet_right_m.size() < n || c.slope.size() < n || c.depth_m.size() < n ||
        c.speed_mps.size() < n)
      continue;
    const auto live_inside = [&](u32 i) {
      const WorldPos& p = c.points[i];
      return p.x >= x0 && p.x <= x1 && p.z >= z0 && p.z <= z1 && station_live(c, i);
    };
    u32 i = 0;
    while (i < n) {
      if (!live_inside(i)) {
        ++i;
        continue;
      }
      u32 j = i;
      while (j + 1 < n && live_inside(j + 1) && !is_lip(c, j))
        ++j;
      if (j > i) {
        MixedReach r;
        r.channel = c.name;
        r.index = k;
        r.first = i;
        r.last = j;
        const f64 dx = c.points[j].x - c.points[i].x;
        const f64 dz = c.points[j].z - c.points[i].z;
        r.axis = std::fabs(dx) >= std::fabs(dz) ? 0u : 1u;
        r.forward = (r.axis == 0 ? dx : dz) > 0.0;
        if (r.axis == 0) {
          r.inflow_edge = r.forward ? k_edge_west : k_edge_east;
          r.outflow_edge = r.forward ? k_edge_east : k_edge_west;
        } else {
          r.inflow_edge = r.forward ? k_edge_south : k_edge_north;
          r.outflow_edge = r.forward ? k_edge_north : k_edge_south;
        }
        r.steep_above = i > 0 && !station_live(c, i - 1);
        r.steep_below = (j + 1 < n && !station_live(c, j + 1)) || is_lip(c, j);
        r.froude_in = static_cast<f64>(c.froude[i]);
        r.froude_out = static_cast<f64>(c.froude[j]);
        r.inflow_m3s = static_cast<f64>(c.discharge_m3s[i]);
        r.outflow_level = c.points[j].y;
        // Decision 4's table: a subcritical inflow takes its discharge (a supercritical one would
        // take its depth too, which no edge does yet: `mixed_domain` refuses it); the outflow
        // meets a brink where the reach ends on a steep one, else its level or nothing by its
        // Froude number.
        r.inflow = water_state::Edge::flux;
        if (r.steep_below)
          r.outflow = water_state::Edge::critical;
        else
          r.outflow = r.froude_out < 1.0 ? water_state::Edge::stage : water_state::Edge::open;
        out.push_back(std::move(r));
      }
      i = j + 1;
    }
  }
}

bool mixed_domain(const scene::LiveWater& area, std::span<const MixedReach> reaches, u32 which,
                  const DomainWaters& waters, const DomainGround& ground, DomainDesc& out,
                  MixedStart* start_out, std::string* error) {
  out = DomainDesc{};
  if (!check_mixed_area(area, error)) return false;
  const std::string who = "live_water \"" + area.name + "\" (Mixed)";
  if (reaches.empty())
    return fail(error, who +
                           " holds no live reach: no channel runs two stations through it at a "
                           "slope the rule lets live (ADR-0083 decision 2)");
  if (which >= reaches.size())
    return fail(error, who + ": reach " + std::to_string(which) + " of a list of " +
                           std::to_string(reaches.size()));
  const MixedReach& r = reaches[which];
  // The list is `mixed_reaches`' over these channels: a reach naming a channel or stations they do
  // not hold is the caller's mistake, refused rather than read past an array's end.
  if (r.index >= waters.channels.size() || waters.channels[r.index].name != r.channel ||
      !(r.first < r.last) || r.last >= waters.channels[r.index].points.size() ||
      r.last >= waters.channels[r.index].discharge_m3s.size() ||
      r.last >= waters.channels[r.index].speed_mps.size() ||
      r.last >= waters.channels[r.index].wet_left_m.size() ||
      r.last >= waters.channels[r.index].wet_right_m.size())
    return fail(error, who + ": reach " + std::to_string(which) + " (\"" + r.channel +
                           "\") is not one the channels given hold");
  const scene::WaterChannel& c = waters.channels[r.index];
  if (!(r.froude_in < 1.0))
    return fail(error, who + ": the reach of \"" + c.name + "\" enters supercritical (Froude " +
                           std::to_string(r.froude_in) + " at station " + std::to_string(r.first) +
                           "), which takes its depth from outside as well as its discharge: no "
                           "such edge is built (ADR-0083 decision 4)");
  // Each end's stretch within `k_mixed_heading_deg` of the axis, the right way.
  const f64 lean_cos = std::cos(k_mixed_heading_deg * k_pi / 180.0);
  const auto leans = [&](u32 a, u32 b) {
    const f64 dx = c.points[b].x - c.points[a].x;
    const f64 dz = c.points[b].z - c.points[a].z;
    const f64 length = std::sqrt(dx * dx + dz * dz);
    const f64 along = (r.axis == 0 ? dx : dz) * (r.forward ? 1.0 : -1.0);
    return !(length > 0.0) || !(along / length >= lean_cos);
  };
  if (leans(r.first, r.first + 1) || leans(r.last - 1, r.last))
    return fail(error, who + ": the reach of \"" + c.name +
                           "\" meets the area's cut at a slant (more than 60 degrees from its "
                           "axis): the edge would lay the stream's section along its length");
  // The cut: along the axis at the two end stations, each moved to the nearest cell line inside
  // the area; across it the area's whole extent.
  const f64 cell = static_cast<f64>(area.cell_m);
  const f64 low = r.axis == 0 ? area.origin.x : area.origin.z;
  const f64 extent = static_cast<f64>(r.axis == 0 ? area.size.x : area.size.y);
  const f64 lines = std::round(extent / cell);
  const auto line = [&](f64 v) {
    const f64 k = std::round((v - low) / cell);
    return k < 0.0 ? 0.0 : (k > lines ? lines : k);
  };
  f64 a = line(on_axis(c.points[r.first], r.axis));
  f64 b = line(on_axis(c.points[r.last], r.axis));
  if (a > b) std::swap(a, b);
  if (b - a < 2.0)
    return fail(error, who + ": the reach of \"" + c.name + "\" is under two cells long");
  scene::LiveWater cut = area;
  cut.tier = scene::LiveWaterTier::Live;
  if (r.axis == 0) {
    cut.origin.x = low + a * cell;
    cut.size.x = static_cast<f32>((b - a) * cell);
  } else {
    cut.origin.z = low + a * cell;
    cut.size.y = static_cast<f32>((b - a) * cell);
  }
  DomainWaters claimed = waters;
  claimed.claimed_channel = r.index;
  if (!domain_from_block(cut, out, error, &ground, &claimed)) return false;
  // The reach's own channel is the domain's water, not a stream that runs in.
  Vector<EdgeInflow> inflows;
  for (EdgeInflow& in : out.inflows)
    if (in.index != r.index) inflows.push_back(std::move(in));
  out.inflows = std::move(inflows);
  out.live = true;
  out.manning =
      area.manning > 0.0f ? static_cast<f64>(area.manning) : static_cast<f64>(c.manning_n);
  // Decision 4: the two ends, and a dry bank along each side.
  out.edges = water_state::Edges{water_state::Edge::outflow, water_state::Edge::outflow,
                                 water_state::Edge::outflow, water_state::Edge::outflow};
  set_edge(out.edges, r.inflow_edge, r.inflow);
  set_edge(out.edges, r.outflow_edge, r.outflow);
  out.edge_discharge_m3s[r.inflow_edge] = r.inflow_m3s;
  out.edge_level_m[r.outflow_edge] = r.outflow_level;

  // The water at tick 0: the stations' answer laid on the cells.
  const u32 nx = out.grid.nx;
  const u32 ny = out.grid.ny;
  const u32 cells = nx * ny;
  const f64 datum = out.grid.origin.y;
  out.hu_m2s.resize(cells, 0.0);
  out.hv_m2s.resize(cells, 0.0);
  Vector<f64> q_at;  // each wet cell's discharge, interpolated
  q_at.resize(cells, 0.0);
  Vector<f64> tx, tz;  // each wet cell's tangent, downstream
  tx.resize(cells, 0.0);
  tz.resize(cells, 0.0);
  const bool drawn = waters.drawn.at != nullptr;
  for (u32 y = 0; y < ny; ++y) {
    for (u32 x = 0; x < nx; ++x) {
      const f64 wx = out.grid.origin.x + (x + 0.5) * cell;
      const f64 wz = out.grid.origin.z + (y + 0.5) * cell;
      // The stretch the cell lies abeam of: the nearest of the reach's, the lowest of a tie.
      u32 s = r.first;
      f64 t = 0.0;
      f64 best = std::numeric_limits<f64>::infinity();
      for (u32 k = r.first; k < r.last; ++k) {
        const WorldPos& p = c.points[k];
        const WorldPos& q = c.points[k + 1];
        const f64 dx = q.x - p.x;
        const f64 dz = q.z - p.z;
        const f64 l2 = dx * dx + dz * dz;
        f64 u = l2 > 0.0 ? ((wx - p.x) * dx + (wz - p.z) * dz) / l2 : 0.0;
        u = u < 0.0 ? 0.0 : (u > 1.0 ? 1.0 : u);
        const f64 ex = p.x + u * dx - wx;
        const f64 ez = p.z + u * dz - wz;
        const f64 d2 = ex * ex + ez * ez;
        if (d2 < best) {
          best = d2;
          s = k;
          t = u;
        }
      }
      const WorldPos& p = c.points[s];
      const WorldPos& q = c.points[s + 1];
      const f64 dx = q.x - p.x;
      const f64 dz = q.z - p.z;
      const f64 length = std::sqrt(dx * dx + dz * dz);
      bool wet = false;
      if (drawn) {
        wet = waters.drawn.at(waters.drawn.context, true, r.index, wx, wz);
      } else if (length > 0.0) {
        // Without the host's answer: inside the stations' wet reach, left the side of (-dz, dx).
        const f64 lateral = ((wx - p.x) * -dz + (wz - p.z) * dx) / length;
        const f64 wl0 = static_cast<f64>(c.wet_left_m[s]);
        const f64 wr0 = static_cast<f64>(c.wet_right_m[s]);
        const f64 wl = wl0 + t * (static_cast<f64>(c.wet_left_m[s + 1]) - wl0);
        const f64 wr = wr0 + t * (static_cast<f64>(c.wet_right_m[s + 1]) - wr0);
        wet = lateral >= -wr && lateral <= wl;
      }
      const u32 i = y * nx + x;
      const f64 level = p.y + t * (q.y - p.y) - datum;
      if (!wet || !(level > out.bed_m[i]) || !(length > 0.0)) continue;
      out.depth_m[i] = level - out.bed_m[i];
      const f64 q0 = static_cast<f64>(c.discharge_m3s[s]);
      q_at[i] = q0 + t * (static_cast<f64>(c.discharge_m3s[s + 1]) - q0);
      tx[i] = dx / length;  // the stations run downstream
      tz[i] = dz / length;
    }
  }
  // Each row across the axis carries its stations' discharge, shared by conveyance h^(5/3) / n (n
  // is one over the area, so it cancels) and scaled so the row's flux along the axis is exact
  // where the stream crosses the row once within the lean the ends are held to.
  MixedStart st;
  const u32 rows = r.axis == 0 ? nx : ny;
  const u32 across = r.axis == 0 ? ny : nx;
  for (u32 k = 0; k < rows; ++k) {
    f64 weight = 0.0;
    f64 weighted_q = 0.0;
    for (u32 j = 0; j < across; ++j) {
      const u32 i = r.axis == 0 ? j * nx + k : k * nx + j;
      if (!(out.depth_m[i] > 0.0)) continue;
      const f64 w = std::pow(out.depth_m[i], 5.0 / 3.0);
      weight += w;
      weighted_q += w * q_at[i];
    }
    if (!(weight > 0.0)) continue;
    ++st.sections;
    const f64 section_q = weighted_q / weight;
    f64 carried = 0.0;
    for (u32 j = 0; j < across; ++j) {
      const u32 i = r.axis == 0 ? j * nx + k : k * nx + j;
      if (!(out.depth_m[i] > 0.0)) continue;
      const f64 lean = std::max(std::fabs(r.axis == 0 ? tx[i] : tz[i]), lean_cos);
      const f64 m = section_q * (std::pow(out.depth_m[i], 5.0 / 3.0) / weight) / (cell * lean);
      out.hu_m2s[i] = m * tx[i];
      out.hv_m2s[i] = m * tz[i];
      carried += (r.axis == 0 ? out.hu_m2s[i] : out.hv_m2s[i]) * cell;
    }
    st.worst_section = std::max(st.worst_section, std::fabs(std::fabs(carried) - section_q));
  }
  for (u32 i = 0; i < cells; ++i) {
    if (!(out.depth_m[i] > 0.0)) continue;
    ++st.wet_cells;
    st.volume_m3 += out.depth_m[i] * cell * cell;
  }
  // The stations' own volume between the two ends: their wetted areas, discharge over speed.
  for (u32 k = r.first; k < r.last; ++k) {
    const auto area_at = [&c](u32 i) {
      const f64 v = static_cast<f64>(c.speed_mps[i]);
      return v > 0.0 ? static_cast<f64>(c.discharge_m3s[i]) / v : 0.0;
    };
    const f64 dx = c.points[k + 1].x - c.points[k].x;
    const f64 dz = c.points[k + 1].z - c.points[k].z;
    st.stations_m3 += 0.5 * (area_at(k) + area_at(k + 1)) * std::sqrt(dx * dx + dz * dz);
  }
  if (start_out != nullptr) *start_out = st;
  return true;
}

}  // namespace engine::water_live

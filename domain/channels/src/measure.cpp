// What the water's description draws, measured (W91; channels.md, "Against the proof of
// concept"): the falls the flowing water will draw and the ribbon edges that stand over the ground.
// And what the plan's lines do to one another: the courses inside a larger stream's flood bed
// (W450; channels.md, "A small stream inside a larger one's flood bed").
#include "detail.h"

#include <domain/channels/discharge.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace engine::channels {
namespace {
using namespace detail;

f64 number_of(const JsonValue& v) {
  f64 out = 0;
  return v.get_f64(out) ? out : 0.0;
}
}  // namespace

WaterStats measure_water(const JsonValue& blocks, const scene_gen::Ground& ground,
                         const scene_gen::Exclusion* water, const f64* region, f64 border_m) {
  WaterStats out;
  if (!blocks.is_array()) return out;
  for (const JsonValue& block : blocks.as_array()) {
    const JsonValue* points = block.find("points");
    const JsonValue* widths = block.find("width_m");
    if (points == nullptr || widths == nullptr || !points->is_array() || !widths->is_array())
      continue;
    const JsonValue* reach = block.find("reach");
    const u32 m = points->as_array().size();
    if (m < 2 || widths->as_array().size() != m) continue;
    Vector<f64> x(m), y(m), z(m), w(m);
    Vector<u8> r(m, 0);
    for (u32 i = 0; i < m; ++i) {
      const JsonValue& p = (*points)[i];
      x[i] = number_of(p.as_array()[0]);
      y[i] = number_of(p.as_array()[1]);
      z[i] = number_of(p.as_array()[2]);
      w[i] = number_of((*widths)[i]);
      if (reach != nullptr && reach->is_array() && i < reach->as_array().size())
        r[i] = static_cast<u8>(std::min(6.0, number_of((*reach)[i])));
    }
    out.points += m;
    if (const JsonValue* depths = block.find("depth_m"); depths != nullptr && depths->is_array()) {
      for (const JsonValue& d : depths->as_array()) {
        if (number_of(d) > 0) continue;
        if (out.depths_not_positive++ == 0) {
          const JsonValue* first = block.find("name");
          if (first != nullptr && first->is_string())
            out.depth_block = std::string(first->as_string());
        }
      }
    }
    bool in_fall = false;
    for (u32 i = 0; i + 1 < m; ++i) {
      const f64 run = std::hypot(x[i + 1] - x[i], z[i + 1] - z[i]);
      const f64 drop = y[i] - y[i + 1];
      ++out.stretches;
      ++out.stretches_by_reach[r[i]];
      // water::stretch_falls: a drop of at least the horizontal run.
      const bool falls = drop > 0 && drop >= run;
      if (falls) {
        ++out.fall_stretches;
        ++out.fall_stretches_by_reach[r[i]];
        out.highest_fall_m = std::max(out.highest_fall_m, drop);
        if (!in_fall) ++out.falls;
      }
      in_fall = falls;
    }
    const JsonValue* name = block.find("name");
    for (u32 i = 0; i < m; ++i) {
      if (water != nullptr && water->body_count() > 0 &&
          water->excluded_mm(ground, scene_gen::nearest_mm(x[i]), scene_gen::nearest_mm(z[i]),
                             scene_gen::k_exclude_water))
        continue;
      // The heading as the water's mesher takes it: the mean of the two stretches' directions.
      f64 hx = 0, hz = 0;
      for (const u32 a : {i > 0 ? i - 1 : 0u, i}) {
        const u32 b = std::min(a + 1, m - 1);
        const f64 dx = x[b] - x[a], dz = z[b] - z[a], l = std::hypot(dx, dz);
        if (a != b && l > 0) {
          hx += dx / l;
          hz += dz / l;
        }
      }
      const f64 hl = std::hypot(hx, hz);
      if (!(hl > 0)) continue;
      const f64 ax = -hz / hl, az = hx / hl, e = k_ribbon_half_widths * w[i];
      const bool border =
          region != nullptr && (x[i] - region[0] < border_m || z[i] - region[1] < border_m ||
                                region[2] - x[i] < border_m || region[3] - z[i] < border_m);
      const std::string block_name =
          name != nullptr && name->is_string() ? std::string(name->as_string()) : std::string();
      for (const f64 side : {-1.0, 1.0}) {
        const f64 ex = x[i] + side * ax * e, ez = z[i] + side * az * e;
        const f64 over =
            y[i] - ground.surface_mm(scene_gen::nearest_mm(ex), scene_gen::nearest_mm(ez));
        if (border) {
          if (over > .05) {
            ++out.border_edges_above_005;
            if (std::find(out.border_blocks.begin(), out.border_blocks.end(), block_name) ==
                out.border_blocks.end())
              out.border_blocks.push_back(block_name);
          }
          out.border_edge_max_m = std::max(out.border_edge_max_m, over);
          continue;
        }
        ++out.edges;
        out.edges_above_005 += over > .05 ? 1u : 0u;
        out.edges_above_03 += over > .3 ? 1u : 0u;
        if (over > out.edge_max_m) {
          out.edge_max_m = over;
          out.edge_max_at = WorldPos{ex, y[i], ez};
          out.edge_max_block = block_name;
        }
      }
    }
  }
  return out;
}

SeatStats measure_seat(const ChannelLayer& p, const ChannelNetwork& n,
                       const scene_gen::Ground& ground) {
  SeatStats out;
  const auto g_at = [&](f64 x, f64 z) {
    return ground.surface_mm(scene_gen::nearest_mm(x), scene_gen::nearest_mm(z));
  };
  for (const ChannelLink& link : n.links) {
    const u32 m = std::min<u32>(link.keep, link.line.size());
    if (m < 3 || link.bed.size() != link.line.size()) continue;
    Vector<f64> s(link.line.size(), 0.0);
    for (u32 i = 1; i < link.line.size(); ++i)
      s[i] = s[i - 1] + std::hypot(link.line[i].at.x - link.line[i - 1].at.x,
                                   link.line[i].at.z - link.line[i - 1].at.z);
    for (u32 i = 0; i < m; ++i) {
      const ChannelPoint& pt = link.line[i];
      const f64 w = wide(pt.width_m);
      if (w < wide(p.bar_min_width_m) || (i < link.knick.size() && link.knick[i])) continue;
      // A fan opens into a water body, whose level stands over its banks: not read.
      if (link.mouth &&
          s.back() - s[i] < wide(p.fan_widths) * wide(link.line[link.line.size() - 1].width_m))
        continue;
      // Nor does a tributary's mouth: over its confluence grade it opens into its trunk, whose
      // banks stand over it, and its downhill bank there is the trunk's channel.
      if (link.trunk != ~0u &&
          s[m - 1] - s[i] < wide(p.confluence_widths) * wide(link.line[m - 1].width_m))
        continue;
      // The heading over a width: the chord between the points half a width either way, over
      // the whole line as the seat reads it.
      u32 a = i, b = i;
      while (a > 0 && s[i] - s[a] < .5 * w)
        --a;
      while (b + 1 < link.line.size() && s[b] - s[i] < .5 * w)
        ++b;
      const f64 tx = link.line[b].at.x - link.line[a].at.x;
      const f64 tz = link.line[b].at.z - link.line[a].at.z;
      const f64 tl = std::hypot(tx, tz);
      if (!(tl > 0)) continue;
      const f64 lx = -tz / tl, lz = tx / tl;  // the left, (-dz, dx)
      const f64 seat = i < link.seat.size() ? wide(link.seat[i]) : 0.0;
      const f64 top = pt.at.y - seat;
      const BendSection section =
          bend_section(p, w, wide(pt.depth_m), i < link.asym.size() ? wide(link.asym[i]) : 0.0,
                       i < link.swell.size() ? wide(link.swell[i]) : 0.0);
      const f64 half = .5 * section.width;
      const f64 lower = std::min(g_at(pt.at.x + lx * half, pt.at.z + lz * half),
                                 g_at(pt.at.x - lx * half, pt.at.z - lz * half));
      const f64 run = i + 1 < m ? s[i + 1] - s[i] : 0.0;
      ++out.points;
      if (seat > 0) out.seated_line_m += run;
      out.seat_max_m = std::max(out.seat_max_m, seat);
      const f64 over = top - lower;
      if (over > k_seat_bound_m) {
        ++out.bank_over;
        out.bank_over_line_m += run;
      }
      if (over > out.bank_over_m) {
        out.bank_over_m = over;
        out.bank_over_at = WorldPos{pt.at.x, top, pt.at.z};
      }
      // The flood bed: its level a share of the thalweg under the top, at each side's reach.
      const f64 thalweg = section_of(w, wide(pt.depth_m), wide(p.bank_slope)).thalweg;
      const f64 level = top - wide(p.flood_bed_depth) * thalweg;
      for (const f64 side : {1.0, -1.0}) {
        const Vector<f32>& reach = side > 0 ? link.flood_left : link.flood_right;
        // A side with no bed of its own reaches the channel's bank (half the width): not read.
        if (i >= reach.size() || !(wide(reach[i]) > std::max(half, .5 * w) + .05)) continue;
        const f64 r = wide(reach[i]);
        ++out.flood_sides;
        const f64 flood = level - g_at(pt.at.x + side * lx * r, pt.at.z + side * lz * r);
        if (flood > k_seat_bound_m) ++out.flood_over;
        if (flood > out.flood_over_m) {
          out.flood_over_m = flood;
          out.flood_over_at = WorldPos{pt.at.x + side * lx * r, level, pt.at.z + side * lz * r};
        }
      }
    }
  }
  return out;
}

namespace {
// Where a flood bed may lie: one cell of the index, one link, and the stretches of its line
// [first, end) whose bed's box touches the cell (stretch i runs from point i to point i + 1).
struct BedMark {
  u64 cell = 0;
  u32 link = 0;
  u32 first = 0;
  u32 end = 0;
};
// A point of a course inside another link's bed, by its nearest place on that link's line.
struct BedPlace {
  u32 link = 0;       // the bed's
  u32 point = 0;      // the course's
  f64 d2 = 0;         // the distance between the two, squared
  f64 along = 0;      // the place's distance down the bed's line, metres
  f64 width = 0;      // the bed's two reaches there, together
  f64 discharge = 0;  // the bed's link's, at the stretch's upper point
  bool left = false;  // which side of the bed's line the point stands
};
// Points [first, last] of a course inside one bed.
struct BedStretch {
  u32 first = 0;
  u32 last = 0;
  u32 link = 0;
  f64 discharge = 0;       // the greatest beside the stretch
  f64 along = 0;           // metres gone down the bed's line, negative up it
  f64 width = 0;           // the bed's widest beside the stretch
  bool from_left = false;  // the sides of its first and last point
  bool to_left = false;
};

i32 cell_of(f64 v, f64 cell) { return static_cast<i32>(std::floor(v / cell)); }
u64 cell_key(i32 cx, i32 cz) {
  return (static_cast<u64>(static_cast<u32>(cz)) << 32) | static_cast<u64>(static_cast<u32>(cx));
}
f64 reach_at(const Vector<f32>& reach, u32 i) { return i < reach.size() ? wide(reach[i]) : 0.0; }

// Whether stretch `i` of `link`'s flood bed holds (x, z), and by which place. The reading is the
// cut's (tileset, `TerrainEdits::segment_at`): the nearest place held to the stretch's two ends,
// the reach read between them, left the side of (-dz, dx). Past a stretch's end the cut blends its
// two sides by the direction; here the point's own side alone is read.
bool bed_holds(const ChannelLink& link, const Vector<f64>& s, u32 i, f64 x, f64 z, BedPlace& out) {
  const WorldPos& a = link.line[i].at;
  const WorldPos& b = link.line[i + 1].at;
  const f64 ex = b.x - a.x, ez = b.z - a.z;
  const f64 len2 = ex * ex + ez * ez;
  if (!(len2 > 0)) return false;
  const f64 t = std::clamp(((x - a.x) * ex + (z - a.z) * ez) / len2, 0.0, 1.0);
  const f64 dx = x - (a.x + t * ex), dz = z - (a.z + t * ez);
  const auto read = [&](const Vector<f32>& reach) {
    const f64 r0 = reach_at(reach, i), r1 = reach_at(reach, i + 1);
    return r0 + t * (r1 - r0);
  };
  const f64 left = read(link.flood_left), right = read(link.flood_right);
  out.left = ex * (z - a.z) - ez * (x - a.x) >= 0;
  const f64 reach = out.left ? left : right;
  out.d2 = dx * dx + dz * dz;
  out.along = s[i] + t * (s[i + 1] - s[i]);
  out.width = left + right;
  return out.d2 < reach * reach;
}
}  // namespace

void CoursesInBeds::add(const CoursesInBeds& other) {
  links += other.links;
  farther_along_than_wide += other.farther_along_than_wide;
  crossings += other.crossings;
  course_m += other.course_m;
  marks += other.marks;
  for (const CourseInBed& c : other.courses)
    courses.push_back(c);
}

CoursesInBeds courses_in_beds(const ChannelLayer& p, const ChannelNetwork& n,
                              const NetworkFlow& flow) {
  CoursesInBeds out;
  const u32 count = n.links.size();
  if (flow.links.size() != count) return out;
  // The index's cell is the lattice's (a network made by hand may name none), and no less than an
  // eighth of the widest reach, so that a wide bed's box is a few hundred cells and not the square
  // of its width. A mark only nominates a stretch and `bed_holds` decides, so the size moves what
  // the count costs and nothing it finds.
  f64 widest = 0;
  for (const ChannelLink& link : n.links) {
    for (const f32 reach : link.flood_left)
      widest = std::max(widest, wide(reach));
    for (const f32 reach : link.flood_right)
      widest = std::max(widest, wide(reach));
  }
  const f64 cell = std::max({1.0, static_cast<f64>(n.spacing_mm) / 1000.0, widest / 8});
  // Every line's distances, and the cells each flood bed's box touches. A mark is laid once a
  // cell's length of line and not once a stretch, since a line's points stand far closer together
  // than the lattice's. A block's box is a cell's length of line, a step and the widest reach on
  // each side: 18 cells across and so 20 touched at the most, 400 marks, where no step is longer
  // than a cell.
  Vector<Vector<f64>> s(count);
  Vector<BedMark> marks;
  for (u32 k = 0; k < count; ++k) {
    const ChannelLink& link = n.links[k];
    const u32 m = link.line.size();
    s[k].assign(m, 0.0);
    for (u32 i = 1; i < m; ++i) {
      const f64 dx = link.line[i].at.x - link.line[i - 1].at.x;
      const f64 dz = link.line[i].at.z - link.line[i - 1].at.z;
      s[k][i] = s[k][i - 1] + std::sqrt(dx * dx + dz * dz);
    }
    const auto reach = [&](u32 i) {
      return std::max(reach_at(link.flood_left, i), reach_at(link.flood_right, i));
    };
    for (u32 i = 0; i + 1 < m;) {
      if (!(reach(i) > 0) && !(reach(i + 1) > 0)) {
        ++i;
        continue;
      }
      const u32 first = i;
      const WorldPos& from = link.line[first].at;
      f64 x0 = from.x, x1 = from.x, z0 = from.z, z1 = from.z, r = reach(first);
      do {
        ++i;
        const WorldPos& at = link.line[i].at;
        x0 = std::min(x0, at.x);
        x1 = std::max(x1, at.x);
        z0 = std::min(z0, at.z);
        z1 = std::max(z1, at.z);
        r = std::max(r, reach(i));
      } while (i + 1 < m && s[k][i] - s[k][first] < cell);
      // A millimetre more, the plan's own step, so that no rounding here loses a point.
      r += 1e-3;
      const i32 cx0 = cell_of(x0 - r, cell), cx1 = cell_of(x1 + r, cell);
      const i32 cz0 = cell_of(z0 - r, cell), cz1 = cell_of(z1 + r, cell);
      for (i32 cz = cz0; cz <= cz1; ++cz)
        for (i32 cx = cx0; cx <= cx1; ++cx)
          marks.push_back(BedMark{cell_key(cx, cz), k, first, i});
    }
  }
  out.marks = marks.size();
  if (marks.empty()) return out;
  std::sort(marks.begin(), marks.end(), [](const BedMark& a, const BedMark& b) {
    if (a.cell != b.cell) return a.cell < b.cell;
    return a.link != b.link ? a.link < b.link : a.first < b.first;
  });

  const auto name_of = [&](u32 k) { return p.name + " link " + std::to_string(k); };
  Vector<BedPlace> places;
  Vector<BedStretch> stretches;
  Vector<BedStretch> beds;
  for (u32 k = 0; k < count; ++k) {
    const ChannelLink& link = n.links[k];
    const u32 m = std::min<u32>(link.keep, link.line.size());
    const Vector<f64>& mine = flow.links[k].discharge;
    if (mine.size() != link.line.size()) continue;
    // Each kept point against the larger links marked in its cell: at most one place a link.
    places.clear();
    u64 held = 0;
    u32 begin = 0, end = 0;
    for (u32 i = 0; i < m; ++i) {
      const f64 x = link.line[i].at.x, z = link.line[i].at.z;
      const u64 key = cell_key(cell_of(x, cell), cell_of(z, cell));
      if (i == 0 || key != held) {
        held = key;
        const BedMark* at =
            std::lower_bound(marks.begin(), marks.end(), key,
                             [](const BedMark& mark, u64 wanted) { return mark.cell < wanted; });
        begin = static_cast<u32>(at - marks.begin());
        end = begin;
        while (end < marks.size() && marks[end].cell == key)
          ++end;
      }
      for (u32 q = begin; q < end; ++q) {
        const BedMark& mark = marks[q];
        const Vector<f64>& theirs = flow.links[mark.link].discharge;
        if (mark.link == k || theirs.size() != n.links[mark.link].line.size()) continue;
        for (u32 j = mark.first; j < mark.end; ++j) {
          if (!(theirs[j] > mine[i])) continue;
          BedPlace here;
          if (!bed_holds(n.links[mark.link], s[mark.link], j, x, z, here)) continue;
          here.link = mark.link;
          here.point = i;
          here.discharge = theirs[j];
          // The marks of a cell are in order of link and then of stretch, so of two places as
          // near the upper one stays.
          if (!places.empty() && places.back().point == i && places.back().link == mark.link) {
            if (here.d2 < places.back().d2) places.back() = here;
          } else {
            places.push_back(here);
          }
        }
      }
    }
    // By bed, then down the course: every stretch with no point between out of the bed.
    std::sort(places.begin(), places.end(), [](const BedPlace& a, const BedPlace& b) {
      return a.link != b.link ? a.link < b.link : a.point < b.point;
    });
    stretches.clear();
    for (u32 i = 0; i < places.size();) {
      BedStretch found;
      found.first = found.last = places[i].point;
      found.link = places[i].link;
      found.discharge = places[i].discharge;
      found.width = places[i].width;
      found.from_left = found.to_left = places[i].left;
      for (++i;
           i < places.size() && places[i].link == found.link && places[i].point == found.last + 1;
           ++i) {
        // No step longer than the course's own: where the larger line winds, the nearest place
        // jumps from one limb to the next, which is no distance gone along it.
        const f64 step = s[k][places[i].point] - s[k][found.last];
        found.along += std::clamp(places[i].along - places[i - 1].along, -step, step);
        found.width = std::max(found.width, places[i].width);
        found.discharge = std::max(found.discharge, places[i].discharge);
        found.to_left = places[i].left;
        found.last = places[i].point;
      }
      stretches.push_back(found);
    }
    // Stretches that share a point, or follow one another, are one course.
    std::sort(stretches.begin(), stretches.end(), [](const BedStretch& a, const BedStretch& b) {
      return a.first != b.first ? a.first < b.first : a.link < b.link;
    });
    for (u32 i = 0; i < stretches.size();) {
      // One entry a bed, each bed's stretches in this course summed in it: a course can leave a
      // bed and come back to it with another bed holding it between.
      const u32 first = stretches[i].first;
      u32 last = stretches[i].last;
      beds.clear();
      beds.push_back(stretches[i]);
      for (++i; i < stretches.size() && stretches[i].first <= last + 1; ++i) {
        const BedStretch& next = stretches[i];
        last = std::max(last, next.last);
        BedStretch* bed = std::find_if(beds.begin(), beds.end(),
                                       [&](const BedStretch& b) { return b.link == next.link; });
        if (bed == beds.end()) {
          beds.push_back(next);
          continue;
        }
        bed->last = next.last;
        bed->to_left = next.to_left;
        bed->along += next.along;
        bed->width = std::max(bed->width, next.width);
        bed->discharge = std::max(bed->discharge, next.discharge);
      }
      std::sort(beds.begin(), beds.end(), [](const BedStretch& a, const BedStretch& b) {
        return a.discharge != b.discharge ? a.discharge > b.discharge : a.link < b.link;
      });
      CourseInBed course;
      course.link = name_of(k);
      course.from = link.line[first].at;
      course.to = link.line[last].at;
      course.length_m = s[k][last] - s[k][first];
      // Every bed is named, each with its own figures. The course is one, and counts once in each
      // count: farther along than wide if it does in any of its beds, crossing if it crosses any.
      for (const BedStretch& bed : beds) {
        BedOfCourse one;
        one.inside = name_of(bed.link);
        one.along_m = std::fabs(bed.along);
        one.bed_width_m = bed.width;
        one.farther_along_than_wide = one.along_m > one.bed_width_m;
        // Into the bed and out of it again, not begun or ended there.
        one.crosses = bed.first > 0 && bed.last + 1 < m && bed.from_left != bed.to_left;
        course.farther_along_than_wide =
            course.farther_along_than_wide || one.farther_along_than_wide;
        course.crosses = course.crosses || one.crosses;
        course.beds.push_back(std::move(one));
      }
      out.farther_along_than_wide += course.farther_along_than_wide ? 1u : 0u;
      out.crossings += course.crosses ? 1u : 0u;
      out.course_m += course.length_m;
      out.courses.push_back(std::move(course));
    }
    out.links += stretches.empty() ? 0u : 1u;
  }
  return out;
}

JsonValue courses_in_beds_json(const CoursesInBeds& found) {
  const auto place = [](const WorldPos& at) {
    JsonValue out = JsonValue::array();
    out.push_back(JsonValue(round_to(at.x, 1e3)));
    out.push_back(JsonValue(round_to(at.z, 1e3)));
    return out;
  };
  JsonValue list = JsonValue::array();
  for (const CourseInBed& c : found.courses) {
    JsonValue one = JsonValue::object();
    one["link"] = JsonValue(c.link);
    one["course_m"] = JsonValue(round_to(c.length_m, 1e3));
    one["farther_along_than_wide"] = JsonValue(c.farther_along_than_wide);
    one["crosses"] = JsonValue(c.crosses);
    one["from"] = place(c.from);
    one["to"] = place(c.to);
    JsonValue beds = JsonValue::array();
    for (const BedOfCourse& b : c.beds) {
      JsonValue bed = JsonValue::object();
      bed["inside"] = JsonValue(b.inside);
      bed["along_m"] = JsonValue(round_to(b.along_m, 1e3));
      bed["bed_width_m"] = JsonValue(round_to(b.bed_width_m, 1e3));
      bed["farther_along_than_wide"] = JsonValue(b.farther_along_than_wide);
      bed["crosses"] = JsonValue(b.crosses);
      beds.push_back(std::move(bed));
    }
    one["beds"] = std::move(beds);
    list.push_back(std::move(one));
  }
  JsonValue out = JsonValue::object();
  out["links"] = JsonValue(found.links);
  out["courses"] = JsonValue(found.courses.size());
  out["farther_along_than_wide"] = JsonValue(found.farther_along_than_wide);
  out["crossings"] = JsonValue(found.crossings);
  out["course_m"] = JsonValue(round_to(found.course_m, 1e3));
  out["list"] = std::move(list);
  return out;
}

std::string course_in_bed_text(const CourseInBed& c) {
  char length[48];
  std::snprintf(length, sizeof(length), " runs %.1f m", c.length_m);
  char ends[160];
  std::snprintf(ends, sizeof(ends), ", from (%.1f, %.1f) to (%.1f, %.1f)", c.from.x, c.from.z,
                c.to.x, c.to.z);
  // One bed is said in the sentence; of several each is named after it, the largest stream's first.
  std::string beds;
  for (const BedOfCourse& b : c.beds) {
    char along[128];
    std::snprintf(along, sizeof(along), ", %.1f m along it where the bed is %.1f m wide%s",
                  b.along_m, b.bed_width_m, b.crosses ? ", and crosses it" : "");
    beds += (beds.empty() ? "" : "; ") + b.inside + along;
  }
  if (c.beds.size() == 1) return c.link + length + " inside the flood bed of " + beds + ends;
  return c.link + length + " inside the flood beds of " + std::to_string(c.beds.size()) +
         " larger links" + ends + ": " + beds;
}

}  // namespace engine::channels

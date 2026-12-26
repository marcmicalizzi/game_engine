#include <domain/placement_check/placement_check.h>

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <limits>
#include <utility>

namespace engine::placement_check {
namespace {

constexpr f64 k_infinity = std::numeric_limits<f64>::infinity();

// The ground under a box is asked no more than a metre apart, and at no more than 81 points a box
// (9 by 9). A side is never asked at more than 40, so that the other always has room for its two
// corners: 2 * 40 and the middle are 81.
constexpr f64 k_sample_step_m = 1.0;
constexpr u32 k_max_samples = 81;
constexpr u32 k_max_side = 40;
// The sides of a foot, each of which is asked for access from one point at the least.
constexpr u32 k_sides = 4;
// Two boxes share a place in plan when they overlap there by more than a millimetre: a crate beside
// another is not held up by it.
constexpr f64 k_plan_touch_m = 0.001;
// The square of the sine under which two edges are parallel and their cross product is no axis: a
// millionth of a radian, above what a float32 quaternion leaves between two axes meant to agree.
constexpr f64 k_parallel_sq = 1.0e-12;
// The square of a quaternion's length under which it names no rotation.
constexpr f64 k_no_rotation_sq = 1.0e-12;

// A placed box in the world, in f64: its middle, its unit axes, half its size along each, and its
// upright bounds.
struct Solid {
  WorldPos centre{};
  DVec3 axis[3];
  f64 half[3]{};
  WorldPos lo{};
  WorldPos hi{};
  // Where it comes nearest the ground, and how far above it that is.
  WorldPos gap_at{};
  f64 gap = 0.0;
  u32 box = 0;         // in the caller's span
  bool stands = true;  // on the ground, on a box that stands, or allowed to float
};

i64 to_mm(f64 metres) noexcept { return static_cast<i64>(std::floor(metres * 1000.0 + 0.5)); }

f64 ground_height(const CheckGround& ground, WorldPos at) noexcept {
  return ground.height_fn != nullptr ? ground.height_fn(ground.context, to_mm(at.x), to_mm(at.z))
                                     : 0.0;
}

bool finite(Vec3 v) noexcept {
  return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

bool finite(const PlacedBox& box) noexcept {
  return finite(box.box.min) && finite(box.box.max) && finite(box.scale) &&
         std::isfinite(box.position.x) && std::isfinite(box.position.y) &&
         std::isfinite(box.position.z) && std::isfinite(box.rotation.x) &&
         std::isfinite(box.rotation.y) && std::isfinite(box.rotation.z) &&
         std::isfinite(box.rotation.w);
}

// The box in the world, or what is wrong with it.
Detail make_solid(const PlacedBox& in, Solid& out) noexcept {
  if (!finite(in)) return Detail::NotFinite;
  if (in.box.is_empty()) return Detail::EmptyBox;

  const f64 x = static_cast<f64>(in.rotation.x), y = static_cast<f64>(in.rotation.y);
  const f64 z = static_cast<f64>(in.rotation.z), w = static_cast<f64>(in.rotation.w);
  const f64 length_sq = x * x + y * y + z * z + w * w;
  if (length_sq < k_no_rotation_sq) return Detail::NoRotation;
  // Over the length squared, so that a quaternion a float32 left off unit length still turns by
  // axes of unit length.
  const f64 s = 2.0 / length_sq;
  out.axis[0] = DVec3{1.0 - s * (y * y + z * z), s * (x * y + w * z), s * (x * z - w * y)};
  out.axis[1] = DVec3{s * (x * y - w * z), 1.0 - s * (x * x + z * z), s * (y * z + w * x)};
  out.axis[2] = DVec3{s * (x * z + w * y), s * (y * z - w * x), 1.0 - s * (x * x + y * y)};

  const DVec3 least{in.box.min}, most{in.box.max}, scale{in.scale};
  out.half[0] = 0.5 * (most.x - least.x) * std::fabs(scale.x);
  out.half[1] = 0.5 * (most.y - least.y) * std::fabs(scale.y);
  out.half[2] = 0.5 * (most.z - least.z) * std::fabs(scale.z);
  out.centre = in.position + (out.axis[0] * (0.5 * (least.x + most.x) * scale.x) +
                              out.axis[1] * (0.5 * (least.y + most.y) * scale.y) +
                              out.axis[2] * (0.5 * (least.z + most.z) * scale.z));
  DVec3 reach;
  for (u32 i = 0; i < 3; ++i) {
    reach.x += std::fabs(out.axis[i].x) * out.half[i];
    reach.y += std::fabs(out.axis[i].y) * out.half[i];
    reach.z += std::fabs(out.axis[i].z) * out.half[i];
  }
  out.lo = out.centre - reach;
  out.hi = out.centre + reach;
  // Past here a coordinate in millimetres is far inside an i64.
  if (!world_cell_valid(out.lo) || !world_cell_valid(out.hi)) return Detail::OutsideWorld;
  return Detail::None;
}

// ---- the ground under a box ---------------------------------------------------------------------

// The face of a box that looks down the most, which holds its lowest corner: its middle, and from
// there to its edge along each of its two sides.
struct Foot {
  WorldPos middle{};
  DVec3 to_u, to_v;
  f64 length_u = 0.0, length_v = 0.0;
  WorldPos at(f64 u, f64 v) const noexcept { return middle + (to_u * u + to_v * v); }
};

Foot foot_of(const Solid& solid) noexcept {
  u32 down = 0;
  for (u32 i = 1; i < 3; ++i) {
    if (std::fabs(solid.axis[i].y) > std::fabs(solid.axis[down].y)) down = i;
  }
  const u32 u = (down + 1) % 3, v = (down + 2) % 3;
  const f64 side = solid.axis[down].y > 0.0 ? -solid.half[down] : solid.half[down];
  Foot foot;
  foot.middle = solid.centre + solid.axis[down] * side;
  foot.to_u = solid.axis[u] * solid.half[u];
  foot.to_v = solid.axis[v] * solid.half[v];
  foot.length_u = 2.0 * solid.half[u];
  foot.length_v = 2.0 * solid.half[v];
  return foot;
}

// The points along a side `length` long that are no more than a step apart, both ends counted.
u32 side_samples(f64 length) noexcept {
  const f64 steps = std::ceil(length / k_sample_step_m);
  if (steps >= static_cast<f64>(k_max_side - 1)) return k_max_side;
  return steps < 1.0 ? 2u : static_cast<u32>(steps) + 1u;
}

struct Grid {
  u32 u = 2;
  u32 v = 2;
  bool has_middle() const noexcept { return u % 2 == 1 && v % 2 == 1; }
  u32 points() const noexcept { return u * v + (has_middle() ? 0u : 1u); }
};

// The grid over a foot: a point a metre at the coarsest while the cap allows it, and past that a
// point taken from whichever side is the finer, so a long wall keeps its points along its length.
Grid grid_of(const Foot& foot) noexcept {
  Grid grid{side_samples(foot.length_u), side_samples(foot.length_v)};
  while (grid.points() > k_max_samples) {
    const f64 step_u = foot.length_u / static_cast<f64>(grid.u - 1u);
    const f64 step_v = foot.length_v / static_cast<f64>(grid.v - 1u);
    if (grid.v == 2u || (grid.u > 2u && step_u <= step_v)) {
      --grid.u;
    } else {
      --grid.v;
    }
  }
  return grid;
}

struct Under {
  WorldPos at{};            // the sample nearest above the ground
  f64 gap = k_infinity;     // how far above it is, negative where it is sunk
  f64 lowest = k_infinity;  // the lowest ground sampled
  bool any = false;         // whether any sample found ground
};

void sample(const CheckGround& ground, WorldPos at, Under& under) noexcept {
  const f64 height = ground_height(ground, at);
  if (!std::isfinite(height)) return;
  under.any = true;
  under.lowest = std::min(under.lowest, height);
  const f64 gap = at.y - height;
  if (gap < under.gap) {
    under.gap = gap;
    under.at = at;
  }
}

Under ground_under(const CheckGround& ground, const Foot& foot) noexcept {
  Under under;
  // The middle first, so that on level ground, where every sample ties, it is the one named.
  sample(ground, foot.middle, under);
  const Grid grid = grid_of(foot);
  for (u32 j = 0; j < grid.v; ++j) {
    const f64 v = static_cast<f64>(2u * j) / static_cast<f64>(grid.v - 1u) - 1.0;
    for (u32 i = 0; i < grid.u; ++i) {
      if (grid.has_middle() && 2u * i == grid.u - 1u && 2u * j == grid.v - 1u) continue;
      const f64 u = static_cast<f64>(2u * i) / static_cast<f64>(grid.u - 1u) - 1.0;
      sample(ground, foot.at(u, v), under);
    }
  }
  return under;
}

// ---- two boxes ----------------------------------------------------------------------------------

DVec3 cross_of(DVec3 a, DVec3 b) noexcept {
  return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

f64 reach_along(const Solid& solid, DVec3 unit) noexcept {
  return std::fabs(dot(solid.axis[0], unit)) * solid.half[0] +
         std::fabs(dot(solid.axis[1], unit)) * solid.half[1] +
         std::fabs(dot(solid.axis[2], unit)) * solid.half[2];
}

// How far the two overlap along a unit axis, or, negative, the gap between them.
f64 overlap_along(const Solid& a, const Solid& b, DVec3 unit) noexcept {
  return reach_along(a, unit) + reach_along(b, unit) - std::fabs(dot(b.centre - a.centre, unit));
}

// The least the two overlap along any separating axis — the faces of each and the crosses of their
// edges, fifteen — which is how far one must move to leave the other. It stops at the first axis
// that is no more than `enough`, so an answer at or under it is only that.
f64 least_overlap(const Solid& a, const Solid& b, f64 enough) noexcept {
  f64 least = k_infinity;
  for (u32 i = 0; i < 3; ++i) {
    least = std::min(least, overlap_along(a, b, a.axis[i]));
    least = std::min(least, overlap_along(a, b, b.axis[i]));
    if (least <= enough) return least;
  }
  for (u32 i = 0; i < 3; ++i) {
    for (u32 j = 0; j < 3; ++j) {
      const DVec3 across = cross_of(a.axis[i], b.axis[j]);
      const f64 length_sq = length_squared(across);
      if (length_sq <= k_parallel_sq) continue;
      least = std::min(least, overlap_along(a, b, across / std::sqrt(length_sq)));
      if (least <= enough) return least;
    }
  }
  return least;
}

// Whether the two share a place seen from above. A box seen from above is a convex outline whose
// sides are its edges flattened, so the axes that can part two of them are across those edges, six.
bool share_plan(const Solid& a, const Solid& b) noexcept {
  for (u32 i = 0; i < 6; ++i) {
    const DVec3 edge = i < 3 ? a.axis[i] : b.axis[i - 3];
    const DVec3 across{edge.z, 0.0, -edge.x};
    const f64 length_sq = length_squared(across);
    if (length_sq <= k_parallel_sq) continue;  // an upright edge is a corner from above
    if (overlap_along(a, b, across / std::sqrt(length_sq)) <= k_plan_touch_m) return false;
  }
  return true;
}

// Whether `upper` would rest on `lower`, whether or not `lower` stands. The lower box begins below
// the upper one, always: it is what lets one pass from the lowest up settle a stack.
bool rests_on(const Solid& upper, const Solid& lower, f64 float_m) noexcept {
  return lower.lo.y < upper.lo.y && std::fabs(upper.lo.y - lower.hi.y) <= float_m &&
         share_plan(upper, lower);
}

WorldPos middle_of_overlap(const Solid& a, const Solid& b) noexcept {
  return {0.5 * (std::max(a.lo.x, b.lo.x) + std::min(a.hi.x, b.hi.x)),
          0.5 * (std::max(a.lo.y, b.lo.y) + std::min(a.hi.y, b.hi.y)),
          0.5 * (std::max(a.lo.z, b.lo.z) + std::min(a.hi.z, b.hi.z))};
}

// ---- the report ---------------------------------------------------------------------------------

// The report's order: every field, so that two findings neither of which comes first are the same
// bytes.
bool before(const Finding& a, const Finding& b) noexcept {
  if (a.rule != b.rule) return a.rule < b.rule;
  if (a.id != b.id) return a.id < b.id;
  if (a.other != b.other) return a.other < b.other;
  if (a.detail != b.detail) return a.detail < b.detail;
  if (a.step_widened != b.step_widened) return b.step_widened;
  if (a.distance_m != b.distance_m) return a.distance_m < b.distance_m;
  if (a.at.x != b.at.x) return a.at.x < b.at.x;
  if (a.at.y != b.at.y) return a.at.y < b.at.y;
  return a.at.z < b.at.z;
}

Finding make_finding(Rule rule, Detail detail, Id128 id, Id128 other, f64 distance_m,
                     WorldPos at) noexcept {
  Finding finding;
  finding.id = id;
  finding.other = other;
  finding.at = at;
  finding.distance_m = distance_m;
  finding.rule = rule;
  finding.detail = detail;
  return finding;
}

// Each rule's findings, held to a little over twice the cap while they are collected: what is
// dropped is what sorts past the cap, so the ones kept are the first of all of them.
class Collector {
 public:
  explicit Collector(u32 cap) noexcept : cap_(cap) {}

  void add(const Finding& finding) {
    const u32 rule = static_cast<u32>(finding.rule);
    ++found_[rule];
    Vector<Finding>& list = lists_[rule];
    list.push_back(finding);
    if (static_cast<u64>(list.size()) >= 2u * static_cast<u64>(cap_) + 1024u) {
      std::nth_element(list.begin(), list.begin() + cap_, list.end(), before);
      list.resize(cap_);
    }
  }

  void finish(CheckReport& report) {
    for (u32 rule = 0; rule < k_rule_count; ++rule) {
      Vector<Finding>& list = lists_[rule];
      std::sort(list.begin(), list.end(), before);
      if (list.size() > cap_) list.resize(cap_);
      report.findings.append(std::span<const Finding>(list.data(), list.size()));
      report.found[rule] = found_[rule];
    }
  }

 private:
  Vector<Finding> lists_[k_rule_count];
  u64 found_[k_rule_count]{};
  u32 cap_ = 0;
};

f64 tolerance_or(f64 given, f64 fallback) noexcept {
  return std::isfinite(given) && given >= 0.0 ? given : fallback;
}

bool is_spacing(f64 metres) noexcept {
  return std::isfinite(metres) && metres >= k_least_access_step_m;
}

CheckConfig usable(const CheckConfig& given) noexcept {
  const CheckConfig defaults;
  CheckConfig used = given;
  used.float_m = tolerance_or(given.float_m, defaults.float_m);
  used.overlap_m = tolerance_or(given.overlap_m, defaults.overlap_m);
  used.access_m = tolerance_or(given.access_m, defaults.access_m);
  used.access_step_m = is_spacing(given.access_step_m) ? given.access_step_m : 0.0;
  used.max_access_points = std::max(given.max_access_points, k_sides);
  return used;
}

// ---- neighbours ---------------------------------------------------------------------------------

// A box's upright bounds as the sweep reads them, in the order of the axis it runs along.
struct Swept {
  f64 lo[3]{};
  f64 hi[3]{};
  u32 solid = 0;
};

// How far apart the ends of the middle half of `values` are: of N sorted, (N - 1) / 4 are left out
// at each end, so of four or fewer none is. It is a function of the values alone, whatever order
// they came in, and leaves them in another. There is one at the least, and all are finite.
f64 middle_half(Vector<f64>& values) noexcept {
  const u32 last = values.size() - 1u;
  const u32 first_kept = last / 4u;
  const u32 last_kept = last - first_kept;
  std::nth_element(values.begin(), values.begin() + first_kept, values.end());
  // Read before the second search, which may move it: that is of the values from there on, since
  // none of them is less.
  const f64 least_kept = values[first_kept];
  std::nth_element(values.begin() + first_kept, values.begin() + last_kept, values.end());
  return values[last_kept] - least_kept;
}

// The world axis to sort along: the one the middle half of the solids' middles is spread along the
// furthest. Not all of them: one box far above the rest, as a record with a wrong scale is, would
// turn the sort upright, where boxes on level ground all overlap. Of equal spreads x comes first,
// then z.
u32 sweep_axis(const Vector<Solid>& solids) {
  Vector<f64> values;
  values.resize(solids.size());
  f64 spread[3]{};
  for (u32 axis = 0; axis < 3; ++axis) {
    for (u32 i = 0; i < solids.size(); ++i) {
      const WorldPos& centre = solids[i].centre;
      values[i] = axis == 0 ? centre.x : (axis == 1 ? centre.y : centre.z);
    }
    spread[axis] = middle_half(values);
  }
  u32 along = 0;
  if (spread[2] > spread[0]) along = 2;
  if (spread[1] > spread[along]) along = 1;
  return along;
}

// Calls `visit(i, j)` for every pair of solids whose upright bounds meet, or come within `float_m`
// of it up and down (a box a finger over another still rests on it). The solids are sorted along
// one world axis, and each is compared with those that begin before it ends: a pair apart on that
// axis is never looked at. That is all it spares: boxes that all overlap along that axis are all
// compared, bounds to bounds (`pairs_swept`). Which pairs are visited does not depend on the axis:
// a pair that meets on all three meets on the one sorted along, and no other is visited.
template <class Visit>
void sweep(const Vector<Solid>& solids, f64 float_m, CheckReport& report, Visit&& visit) {
  if (solids.empty()) return;
  Vector<Swept> swept;
  swept.reserve(solids.size());
  for (u32 i = 0; i < solids.size(); ++i) {
    const Solid& solid = solids[i];
    Swept& row = swept.emplace_back();
    row.lo[0] = solid.lo.x;
    row.lo[1] = solid.lo.y;
    row.lo[2] = solid.lo.z;
    row.hi[0] = solid.hi.x;
    row.hi[1] = solid.hi.y;
    row.hi[2] = solid.hi.z;
    row.solid = i;
  }
  const u32 along = sweep_axis(solids);
  std::sort(swept.begin(), swept.end(),
            [along](const Swept& a, const Swept& b) { return a.lo[along] < b.lo[along]; });

  const f64 slack[3] = {0.0, float_m, 0.0};
  for (u32 i = 0; i < swept.size(); ++i) {
    const Swept& a = swept[i];
    const f64 end = a.hi[along] + slack[along];
    for (u32 j = i + 1; j < swept.size() && swept[j].lo[along] <= end; ++j) {
      const Swept& b = swept[j];
      ++report.pairs_swept;
      bool meet = true;
      for (u32 k = 0; k < 3; ++k) {
        if (a.lo[k] > b.hi[k] + slack[k] || b.lo[k] > a.hi[k] + slack[k]) meet = false;
      }
      if (!meet) continue;
      ++report.pairs_tested;
      visit(a.solid, b.solid);
    }
  }
}

struct Support {
  u32 upper = 0;
  u32 lower = 0;
};

// ---- access -------------------------------------------------------------------------------------

// The walkable point nearest a box of those the start is not joined to.
struct Nearest {
  WorldPos at{};
  f64 away = k_infinity;
};

// Whether a walker from the start gets within `access_m` of `from`, a point of a box's foot.
bool reached(const CheckNav& nav, const CheckGround& ground, WorldPos from, f64 access_m,
             Nearest& nearest) {
  // From the ground where the foot is sunk in it.
  const f64 height = ground_height(ground, from);
  if (std::isfinite(height)) from.y = std::max(from.y, height);
  WorldPos walkable{};
  if (!nav.nearest(nav.context, from, access_m, walkable)) return false;
  const f64 away = length(walkable - from);
  if (!(away <= access_m)) return false;
  if (nav.connected(nav.context, nav.start, walkable)) return true;
  if (away < nearest.away) {
    nearest.away = away;
    nearest.at = walkable;
  }
  return false;
}

// How many points stand `step` apart along a side: one at the least, and one more a whole step.
u64 points_along(f64 side, f64 step) noexcept { return 1u + static_cast<u64>(side / step); }

// Where the `i`th of them stands, from -1 to 1 along the side. The row is centred, so what is left
// of the side past its whole steps is shared by the two ends, less than half a step each, and a
// point comes from its index alone, never from the point before it.
f64 point_along(u64 i, u64 count, f64 side, f64 step) noexcept {
  if (count == 1u) return 0.0;  // which a side of no length has
  return (2.0 * static_cast<f64>(i) - static_cast<f64>(count - 1u)) * (step / side);
}

// The points a foot is asked from: how many along each of its two kinds of side, and how far apart.
struct Outline {
  f64 step = 0.0;
  u64 count_u = 1;
  u64 count_v = 1;
  bool widened = false;
};

// At `step`, or, where the four sides would hold more than `max_points` (four at the least), at the
// step that shares the whole steps the bound leaves between a long side and a short one by length.
// Two sides u + v long hold no more than (u + v) / step whole steps between them, so at that step
// they hold no more than was left.
Outline outline_of(const Foot& foot, f64 step, u32 max_points) noexcept {
  Outline outline;
  outline.step = step;
  outline.count_u = points_along(foot.length_u, step);
  outline.count_v = points_along(foot.length_v, step);
  if (2u * (outline.count_u + outline.count_v) <= max_points) return outline;
  const u32 whole_steps = (max_points - k_sides) / 2u;
  outline.widened = true;
  outline.step = whole_steps == 0u
                     ? k_infinity
                     : (foot.length_u + foot.length_v) / static_cast<f64>(whole_steps);
  outline.count_u = points_along(foot.length_u, outline.step);
  outline.count_v = points_along(foot.length_v, outline.step);
  return outline;
}

// Asks for walkable ground from points along the foot's four sides: a hut's middle is farther from
// the ground outside it than its wall is, and a long wall may be met anywhere. True when the step
// was widened to `max_points`.
bool check_access(const CheckNav& nav, const CheckGround& ground, const Solid& solid, Id128 id,
                  f64 access_m, f64 step, u32 max_points, Collector& out) {
  const Foot foot = foot_of(solid);
  const Outline outline = outline_of(foot, step, max_points);
  Nearest nearest;
  for (const f64 end : {-1.0, 1.0}) {
    for (u64 i = 0; i < outline.count_u; ++i) {
      const f64 u = point_along(i, outline.count_u, foot.length_u, outline.step);
      if (reached(nav, ground, foot.at(u, end), access_m, nearest)) return outline.widened;
    }
    for (u64 i = 0; i < outline.count_v; ++i) {
      const f64 v = point_along(i, outline.count_v, foot.length_v, outline.step);
      if (reached(nav, ground, foot.at(end, v), access_m, nearest)) return outline.widened;
    }
  }
  const bool near_one = nearest.away <= access_m;
  Finding finding = make_finding(
      Rule::Unreachable, near_one ? Detail::NotConnected : Detail::NoWalkablePoint, id, Id128{},
      near_one ? nearest.away : access_m, near_one ? nearest.at : foot.middle);
  finding.step_widened = outline.widened;
  out.add(finding);
  return outline.widened;
}

}  // namespace

const char* rule_name(Rule rule) noexcept {
  switch (rule) {
    case Rule::Floating: return "placement.floating";
    case Rule::Buried: return "placement.buried";
    case Rule::Interpenetrating: return "placement.interpenetrating";
    case Rule::Unreachable: return "placement.unreachable";
    case Rule::InvalidBox: return "placement.invalid_box";
  }
  return "placement.unknown";
}

const char* detail_name(Detail detail) noexcept {
  switch (detail) {
    case Detail::None: return "";
    case Detail::NoWalkablePoint: return "no_walkable_point";
    case Detail::NotConnected: return "not_connected";
    case Detail::NotFinite: return "not_finite";
    case Detail::EmptyBox: return "empty_box";
    case Detail::NoRotation: return "no_rotation";
    case Detail::OutsideWorld: return "outside_world";
    case Detail::NoWalkerWidth: return "no_walker_width";
  }
  return "unknown";
}

u64 CheckReport::omitted(Rule rule) const noexcept {
  const u64 all = found[static_cast<u32>(rule)];
  return all > used.max_per_rule ? all - used.max_per_rule : 0u;
}

CheckReport check(std::span<const PlacedBox> boxes, const CheckConfig& config,
                  const CheckGround& ground, const CheckNav* nav) {
  CheckReport report;
  report.used = usable(config);
  const CheckConfig& used = report.used;
  Collector out(used.max_per_rule);

  // Each box in the world, and what the ground under it says.
  Vector<Solid> solids;
  solids.reserve(static_cast<u32>(boxes.size()));
  for (usize i = 0; i < boxes.size(); ++i) {
    const PlacedBox& box = boxes[i];
    Solid solid;
    const Detail wrong = make_solid(box, solid);
    if (wrong != Detail::None) {
      // A place that is not a number is no place to look, and no number a report can carry.
      const WorldPos at = wrong == Detail::NotFinite ? WorldPos{} : box.position;
      out.add(make_finding(Rule::InvalidBox, wrong, box.id, Id128{}, 0.0, at));
      continue;
    }
    solid.box = static_cast<u32>(i);
    const Under under = ground_under(ground, foot_of(solid));
    solid.gap = under.gap;
    solid.gap_at = under.at;
    if (!under.any) {
      ++report.without_ground;
    } else {
      solid.stands = under.gap <= used.float_m || (box.flags & k_may_float) != 0;
      if (solid.hi.y < under.lowest) {
        out.add(make_finding(Rule::Buried, Detail::None, box.id, Id128{},
                             under.lowest - solid.hi.y,
                             WorldPos{solid.centre.x, solid.hi.y, solid.centre.z}));
      }
    }
    solids.push_back(solid);
  }

  // Each pair of neighbours once: do they stand in one another, and would one hold the other up.
  Vector<Support> supports;
  sweep(solids, used.float_m, report, [&](u32 first, u32 second) {
    // The smaller id first, so that neither the arithmetic nor the finding knows the order the
    // boxes came in.
    if (boxes[solids[second].box].id < boxes[solids[first].box].id) std::swap(first, second);
    const Solid& a = solids[first];
    const Solid& b = solids[second];
    const PlacedBox& box_a = boxes[a.box];
    const PlacedBox& box_b = boxes[b.box];
    if (((box_a.flags | box_b.flags) & k_may_overlap) == 0) {
      const f64 depth = least_overlap(a, b, used.overlap_m);
      if (depth > used.overlap_m) {
        out.add(make_finding(Rule::Interpenetrating, Detail::None, box_a.id, box_b.id, depth,
                             middle_of_overlap(a, b)));
      }
    }
    if (!a.stands && rests_on(a, b, used.float_m)) supports.push_back(Support{first, second});
    if (!b.stands && rests_on(b, a, used.float_m)) supports.push_back(Support{second, first});
  });

  // What stands on something that stands. From the lowest upper box up: the lower box of a pair
  // begins below its upper one (`rests_on`), so by the time a pair is read every pair that could
  // settle its lower box has been, and one pass settles a stack of any height.
  std::sort(supports.begin(), supports.end(), [&solids](const Support& a, const Support& b) {
    return solids[a.upper].lo.y < solids[b.upper].lo.y;
  });
  for (const Support& support : supports) {
    if (solids[support.lower].stands) solids[support.upper].stands = true;
  }

  const bool ask_access = nav != nullptr && nav->nearest != nullptr && nav->connected != nullptr;
  if (ask_access && used.access_step_m == 0.0 && is_spacing(nav->walker_width_m))
    report.used.access_step_m = nav->walker_width_m;
  for (const Solid& solid : solids) {
    const PlacedBox& box = boxes[solid.box];
    if (!solid.stands) {
      out.add(make_finding(Rule::Floating, Detail::None, box.id, Id128{}, solid.gap, solid.gap_at));
    }
    if (!ask_access || (box.flags & k_needs_access) == 0) continue;
    if (used.access_step_m == 0.0) {
      ++report.access_unasked;
    } else if (check_access(*nav, ground, solid, box.id, used.access_m, used.access_step_m,
                            used.max_access_points, out)) {
      ++report.access_widened;
    }
  }
  // Once for the table, and not for each box that would have asked it: the fault is the table's.
  if (report.access_unasked > 0u) {
    out.add(make_finding(Rule::Unreachable, Detail::NoWalkerWidth, Id128{}, Id128{}, 0.0,
                         WorldPos{}));
  }

  out.finish(report);
  return report;
}

}  // namespace engine::placement_check

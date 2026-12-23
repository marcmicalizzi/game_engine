// placement_check (docs/subsystems/placement_check.md; roadmap G19): each rule on a scene small
// enough to work out by hand, the limits the page states pinned as limits, and the two properties a
// report rests on — the order the boxes came in does not show, and neither does where the world is.
#include <core/containers/vector.h>
#include <core/ids/id128.h>
#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/placement_check/placement_check.h>
#include <domain/scene_gen/scene_gen.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>

using namespace engine;
using namespace engine::placement_check;

// A `scene_gen::Ground`'s functions are handed over as they are: the two are one type.
static_assert(std::is_same_v<placement_check::HeightFn, scene_gen::HeightFn>);

namespace {

Id128 id_of(u64 n) { return Id128::from_parts(1, n); }

// A box `size` across, standing on its position: its base is at the position's height and its
// middle over the position.
PlacedBox standing(u64 n, WorldPos at, Vec3 size = Vec3::one(), u32 flags = 0) {
  PlacedBox box;
  box.id = id_of(n);
  box.box.min = Vec3(-0.5f * size.x, 0.0f, -0.5f * size.z);
  box.box.max = Vec3(0.5f * size.x, size.y, 0.5f * size.z);
  box.position = at;
  box.flags = flags;
  return box;
}

// Ground that rises `rise` metres a metre of x from `origin_x_mm`, with, between two places of x, a
// strip at a height of its own: a pit or a ridge. It counts what it is asked.
struct Slope {
  f64 rise = 0.0;
  f64 base = 0.0;
  i64 origin_x_mm = 0;
  i64 strip_from_mm = 0;
  i64 strip_to_mm = 0;  // no strip while it is not past the first
  f64 strip = 0.0;
  mutable u32 asked = 0;
};

f64 slope_height(const void* context, i64 x_mm, i64 z_mm) noexcept {
  (void)z_mm;
  const Slope& slope = *static_cast<const Slope*>(context);
  ++slope.asked;
  const i64 x = x_mm - slope.origin_x_mm;
  if (x > slope.strip_from_mm && x < slope.strip_to_mm) return slope.strip;
  return slope.base + slope.rise * (static_cast<f64>(x) * 0.001);
}

CheckGround ground_of(const Slope& slope) { return CheckGround{&slope_height, &slope}; }

f64 no_height(const void* context, i64 x_mm, i64 z_mm) noexcept {
  (void)context;
  (void)x_mm;
  (void)z_mm;
  return std::numeric_limits<f64>::quiet_NaN();
}

// A floor at height 0, walkable up to `edge` in x and again from `island` on; the two are not
// joined.
struct Walk {
  f64 edge = 10.0;
  f64 island = 20.0;
};

bool walk_nearest(const void* context, WorldPos at, f64 within_m, WorldPos& out) {
  (void)within_m;  // wider than it was asked, which the check has to measure for itself
  const Walk& walk = *static_cast<const Walk*>(context);
  f64 x = at.x;
  if (x > walk.edge && x < walk.island) {
    x = x - walk.edge < walk.island - x ? walk.edge : walk.island;
  }
  out = WorldPos{x, 0.0, at.z};
  return true;
}

bool walk_connected(const void* context, WorldPos from, WorldPos to) {
  const Walk& walk = *static_cast<const Walk*>(context);
  return (from.x <= walk.edge) == (to.x <= walk.edge);
}

CheckNav nav_of(const Walk& walk) {
  CheckNav nav;
  nav.nearest = &walk_nearest;
  nav.connected = &walk_connected;
  nav.context = &walk;
  nav.start = WorldPos{walk.edge - 1.0, 0.0, 0.0};
  nav.walker_width_m = 1.2;
  return nav;
}

// Walkable ground from `x0` to `x1` and from `z` on, joined to the start or not. It counts what it
// is asked.
struct Strip {
  f64 x0 = 0.0;
  f64 x1 = 0.0;
  f64 z = 0.0;
  bool joined = true;
  mutable u32 asked = 0;
};

bool strip_nearest(const void* context, WorldPos at, f64 within_m, WorldPos& out) {
  (void)within_m;
  const Strip& strip = *static_cast<const Strip*>(context);
  ++strip.asked;
  out = WorldPos{std::min(std::max(at.x, strip.x0), strip.x1), 0.0, std::max(at.z, strip.z)};
  return true;
}

bool strip_connected(const void* context, WorldPos from, WorldPos to) {
  (void)from;
  (void)to;
  return static_cast<const Strip*>(context)->joined;
}

// The report on one box, its base at the origin, that a walker `width_m` wide needs a way to.
CheckReport check_access_to(Vec3 size, const Strip& strip, const CheckConfig& config,
                            f64 width_m = 1.2) {
  const PlacedBox box = standing(1, WorldPos{0.0, 0.0, 0.0}, size, k_needs_access);
  CheckNav nav;
  nav.nearest = &strip_nearest;
  nav.connected = &strip_connected;
  nav.context = &strip;
  nav.walker_width_m = width_m;
  return check(std::span<const PlacedBox>(&box, 1), config, CheckGround{}, &nav);
}

CheckReport check_on(const Vector<PlacedBox>& boxes, const CheckGround& ground,
                     const CheckNav* nav = nullptr) {
  return check(std::span<const PlacedBox>(boxes.data(), boxes.size()), CheckConfig{}, ground, nav);
}

u64 found(const CheckReport& report, Rule rule) { return report.found[static_cast<u32>(rule)]; }

bool same_bytes(const CheckReport& a, const CheckReport& b) {
  if (a.findings.size() != b.findings.size()) return false;
  if (a.findings.empty()) return true;
  return std::memcmp(a.findings.data(), b.findings.data(),
                     static_cast<usize>(a.findings.size()) * sizeof(Finding)) == 0;
}

// The same numbers on every machine: a test's own generator, not the C library's.
struct Draw {
  u64 state = 1;
  u32 next() {
    state = state * 6364136223846793005ull + 1442695040888963407ull;
    return static_cast<u32>(state >> 33);
  }
  f64 between(f64 lo, f64 hi) {
    return lo + (hi - lo) * (static_cast<f64>(next()) / 2147483648.0);
  }
};

// `side` by `side` boxes a metre across standing on the ground, two metres apart, by x and then z.
Vector<PlacedBox> square_grid(u32 side) {
  Vector<PlacedBox> boxes;
  for (u32 i = 0; i < side; ++i) {
    for (u32 j = 0; j < side; ++j) {
      const WorldPos at{2.0 * static_cast<f64>(i), 0.0, 2.0 * static_cast<f64>(j)};
      boxes.push_back(standing(static_cast<u64>(i) * side + j + 1u, at));
    }
  }
  return boxes;
}

void shuffle(Vector<PlacedBox>& boxes, Draw& draw) {
  for (u32 i = boxes.size(); i > 1; --i)
    std::swap(boxes[i - 1], boxes[draw.next() % i]);
}

}  // namespace

TEST_CASE("placement_check: a box on flat ground is nothing to report") {
  const Vector<PlacedBox> boxes{standing(1, WorldPos{0.0, 0.0, 0.0})};
  const CheckReport report = check_on(boxes, CheckGround{});
  CHECK(report.findings.empty());
  CHECK(report.without_ground == 0u);
}

TEST_CASE("placement_check: a raised box floats by the height it was raised") {
  const Vector<PlacedBox> boxes{standing(1, WorldPos{3.0, 0.1, -2.0}),
                                standing(2, WorldPos{9.0, 0.04, -2.0}),
                                standing(3, WorldPos{15.0, 7.0, 0.0}, Vec3::one(), k_may_float)};
  const CheckReport report = check_on(boxes, CheckGround{});
  // The second is inside the tolerance, and the third is said to float.
  REQUIRE(report.findings.size() == 1u);
  const Finding& finding = report.findings[0];
  CHECK(finding.rule == Rule::Floating);
  CHECK(finding.id == id_of(1));
  CHECK(finding.other.is_null());
  CHECK(finding.distance_m == doctest::Approx(0.1).epsilon(1e-9));
  // Every sample ties on flat ground, and the middle is the one named.
  CHECK(finding.at.x == doctest::Approx(3.0));
  CHECK(finding.at.y == doctest::Approx(0.1));
  CHECK(finding.at.z == doctest::Approx(-2.0));
}

TEST_CASE("placement_check: on a slope a box is held by the edge that touches") {
  Slope slope;
  slope.rise = 0.5;
  // Two metres across: its uphill edge is at x = 1, where the ground is at 0.5 m, and its downhill
  // edge hangs a metre over the ground.
  const Vector<PlacedBox> touching{standing(1, WorldPos{0.0, 0.5, 0.0}, Vec3(2.0f, 1.0f, 2.0f))};
  CHECK(check_on(touching, ground_of(slope)).findings.empty());

  const Vector<PlacedBox> raised{standing(1, WorldPos{0.0, 0.6, 0.0}, Vec3(2.0f, 1.0f, 2.0f))};
  const CheckReport report = check_on(raised, ground_of(slope));
  REQUIRE(report.findings.size() == 1u);
  CHECK(report.findings[0].rule == Rule::Floating);
  CHECK(report.findings[0].distance_m == doctest::Approx(0.1).epsilon(1e-9));
  CHECK(report.findings[0].at.x == doctest::Approx(1.0));
}

TEST_CASE("placement_check: a slab laid along a slope floats by the gap under it, not by its "
          "lowest corner") {
  Slope slope;
  slope.rise = 0.5;
  PlacedBox slab = standing(1, WorldPos{0.0, 1.0, 0.0}, Vec3(8.0f, 0.5f, 2.0f));
  slab.rotation = quat_from_axis_angle(Vec3::unit_z(), std::atan(0.5f));
  // Its underside is parallel to the ground and a metre above it all along. Its lowest corner is at
  // -0.79 m and the highest ground under it at 1.79 m, so a check of those two would call it sunk.
  const CheckReport report = check_on(Vector<PlacedBox>{slab}, ground_of(slope));
  REQUIRE(report.findings.size() == 1u);
  CHECK(report.findings[0].rule == Rule::Floating);
  CHECK(report.findings[0].distance_m == doctest::Approx(1.0).epsilon(1e-3));
}

TEST_CASE("placement_check: a box under the ground is buried, and one that shows is not") {
  const Vector<PlacedBox> boxes{standing(1, WorldPos{0.0, -1.5, 0.0}),
                                standing(2, WorldPos{5.0, -0.9, 0.0})};
  const CheckReport report = check_on(boxes, CheckGround{});
  REQUIRE(report.findings.size() == 1u);
  CHECK(report.findings[0].rule == Rule::Buried);
  CHECK(report.findings[0].id == id_of(1));
  CHECK(report.findings[0].distance_m == doctest::Approx(0.5).epsilon(1e-9));
  CHECK(report.findings[0].at.y == doctest::Approx(-0.5));
}

TEST_CASE("placement_check: a stack stands on what it stands on") {
  // The highest first, so that a check in the order given would meet each box before its support.
  const Vector<PlacedBox> stack{
      standing(1, WorldPos{0.0, 3.0, 0.0}), standing(2, WorldPos{0.0, 2.0, 0.0}),
      standing(3, WorldPos{0.0, 1.0, 0.0}), standing(4, WorldPos{0.0, 0.0, 0.0})};
  CHECK(check_on(stack, CheckGround{}).findings.empty());

  // With three boxes some fifty metres to either side the sweep runs along x, where the stack's
  // boxes tie and its pairs do not come from the lowest up: the pass has to put them in order
  // itself. Three, because the axis is chosen by the middle half of the boxes: of these ten, by the
  // third and the eighth, which are 100 m apart in x and 1 m in height.
  Vector<PlacedBox> wide = stack;
  for (u32 n = 0; n < 3; ++n) {
    const f64 out = 50.0 + 2.0 * static_cast<f64>(n);
    wide.push_back(standing(5u + 2u * n, WorldPos{-out, 0.0, 0.0}));
    wide.push_back(standing(6u + 2u * n, WorldPos{out, 0.0, 0.0}));
  }
  CHECK(check_on(wide, CheckGround{}).findings.empty());

  // The lowest taken away: the three that stood on it all float, each by its height over the
  // ground.
  const Vector<PlacedBox> without{stack[0], stack[1], stack[2]};
  const CheckReport report = check_on(without, CheckGround{});
  REQUIRE(report.findings.size() == 3u);
  for (u32 i = 0; i < 3; ++i) {
    CHECK(report.findings[i].rule == Rule::Floating);
    CHECK(report.findings[i].id == id_of(i + 1u));
    CHECK(report.findings[i].distance_m == doctest::Approx(3.0 - static_cast<f64>(i)));
  }
}

TEST_CASE("placement_check: what holds a box up is under it, stands, and may be a thin post") {
  SUBCASE("a slab on four posts") {
    // Posts a tenth of a metre across at 1.2 m, between the slab's samples at 0.5 and 1.5 m: the
    // outlines are compared, not the samples.
    Vector<PlacedBox> boxes{standing(1, WorldPos{0.0, 2.0, 0.0}, Vec3(3.0f, 0.2f, 3.0f))};
    const Vec3 post(0.1f, 2.0f, 0.1f);
    boxes.push_back(standing(2, WorldPos{-1.2, 0.0, -1.2}, post));
    boxes.push_back(standing(3, WorldPos{1.2, 0.0, -1.2}, post));
    boxes.push_back(standing(4, WorldPos{-1.2, 0.0, 1.2}, post));
    boxes.push_back(standing(5, WorldPos{1.2, 0.0, 1.2}, post));
    CHECK(check_on(boxes, CheckGround{}).findings.empty());
  }
  SUBCASE("a crate beside the one at its height is not held by it") {
    const Vector<PlacedBox> boxes{standing(1, WorldPos{0.0, 0.0, 0.0}),
                                  standing(2, WorldPos{1.0, 1.0, 0.0})};
    const CheckReport report = check_on(boxes, CheckGround{});
    REQUIRE(report.findings.size() == 1u);
    CHECK(report.findings[0].rule == Rule::Floating);
    CHECK(report.findings[0].id == id_of(2));
  }
  SUBCASE("a box that may float holds up what is on it") {
    const Vector<PlacedBox> boxes{standing(1, WorldPos{0.0, 5.0, 0.0}, Vec3::one(), k_may_float),
                                  standing(2, WorldPos{0.0, 6.0, 0.0})};
    CHECK(check_on(boxes, CheckGround{}).findings.empty());
  }
  SUBCASE("to within the tolerance and no farther") {
    // The holder's top is at 1 m and `float_m` is 0.05. At 1.049 the box is 0.049 over it and
    // rests; at 1.051 it is 0.051 over it, does not, and floats by its height over the ground.
    Vector<PlacedBox> boxes{standing(1, WorldPos{0.0, 0.0, 0.0}),
                            standing(2, WorldPos{0.0, 1.049, 0.0})};
    CHECK(check_on(boxes, CheckGround{}).findings.empty());
    boxes[1].position.y = 1.051;
    const CheckReport report = check_on(boxes, CheckGround{});
    REQUIRE(report.findings.size() == 1u);
    CHECK(report.findings[0].rule == Rule::Floating);
    CHECK(report.findings[0].id == id_of(2));
    CHECK(report.findings[0].distance_m == doctest::Approx(1.051).epsilon(1e-9));
    // Sunk 0.049 into it, it rests too, and 0.049 is inside `overlap_m`.
    boxes[1].position.y = 0.951;
    CHECK(check_on(boxes, CheckGround{}).findings.empty());
  }
}

TEST_CASE("placement_check: two boxes in one another are one finding that names both") {
  const PlacedBox first = standing(1, WorldPos{0.0, 0.0, 0.0});
  const Vector<PlacedBox> touching{first, standing(2, WorldPos{0.99, 0.0, 0.0})};
  CHECK(check_on(touching, CheckGround{}).findings.empty());

  // The larger id first in the input, and still second in the finding.
  Vector<PlacedBox> sunk{standing(2, WorldPos{0.8, 0.0, 0.0}), first};
  const CheckReport report = check_on(sunk, CheckGround{});
  REQUIRE(report.findings.size() == 1u);
  const Finding& finding = report.findings[0];
  CHECK(finding.rule == Rule::Interpenetrating);
  CHECK(finding.id == id_of(1));
  CHECK(finding.other == id_of(2));
  CHECK(finding.distance_m == doctest::Approx(0.2).epsilon(1e-9));
  CHECK(finding.at.x == doctest::Approx(0.4));
  CHECK(finding.at.y == doctest::Approx(0.5));

  // One of the two saying it may is enough.
  sunk[0].flags = k_may_overlap;
  CHECK(check_on(sunk, CheckGround{}).findings.empty());
}

TEST_CASE("placement_check: turned boxes are parted by their own faces") {
  const f64 c = std::sqrt(0.5);
  const Quat yaw = quat_from_axis_angle(Vec3::unit_y(), radians(45.0f));
  const Vec3 plank(4.0f, 1.0f, 1.0f);
  PlacedBox a = standing(1, WorldPos{0.0, 0.0, 0.0}, plank);
  a.rotation = yaw;
  // Side by side across their width, half a metre between them; their upright bounds, 3.54 m
  // square, overlap by 2.47 m both ways.
  PlacedBox b = standing(2, WorldPos{1.5 * c, 0.0, 1.5 * c}, plank);
  b.rotation = yaw;
  const CheckReport apart = check_on(Vector<PlacedBox>{a, b}, CheckGround{});
  CHECK(apart.pairs_tested == 1u);
  CHECK(apart.findings.empty());

  b.position = WorldPos{0.8 * c, 0.0, 0.8 * c};
  const CheckReport report = check_on(Vector<PlacedBox>{a, b}, CheckGround{});
  REQUIRE(report.findings.size() == 1u);
  CHECK(report.findings[0].rule == Rule::Interpenetrating);
  CHECK(report.findings[0].distance_m == doctest::Approx(0.2).epsilon(1e-6));
}

TEST_CASE("placement_check: two boxes edge to edge are parted by the cross of their edges alone") {
  // A cube standing on its edge, turned so that the edge it meets the other cube's with lies across
  // no world axis: every face of either and the upright bounds overlap by 0.29 m or more, and only
  // the cross of the two edges shows the 0.086 m between them (sqrt(2) = 1.4142 of reach, 1.5 m
  // apart).
  const f64 c = std::sqrt(0.5);
  PlacedBox a;
  a.id = id_of(1);
  a.box = Aabb3{Vec3(-0.5f), Vec3(0.5f)};
  a.rotation = quat_from_axis_angle(Vec3::unit_z(), radians(45.0f)) *
               quat_from_axis_angle(Vec3::unit_x(), radians(45.0f));
  a.flags = k_may_float;
  PlacedBox b = a;
  b.id = id_of(2);
  b.rotation = Quat::identity();
  b.position = WorldPos{-1.5 * c, 1.5 * c, 0.0};
  const CheckReport apart = check_on(Vector<PlacedBox>{a, b}, CheckGround{});
  CHECK(apart.pairs_tested == 1u);
  CHECK(apart.findings.empty());

  // 1.3 m apart along the same line, they are 0.114 m in, and that line is the way out.
  b.position = WorldPos{-1.3 * c, 1.3 * c, 0.0};
  const CheckReport report = check_on(Vector<PlacedBox>{a, b}, CheckGround{});
  REQUIRE(report.findings.size() == 1u);
  CHECK(report.findings[0].rule == Rule::Interpenetrating);
  // The sweep meets the second box first: its bounds begin at x = -1.42 and the first's at -0.85.
  // The finding still names the smaller id first.
  CHECK(report.findings[0].id == id_of(1));
  CHECK(report.findings[0].other == id_of(2));
  CHECK(report.findings[0].distance_m == doctest::Approx(std::sqrt(2.0) - 1.3).epsilon(1e-5));
}

TEST_CASE("placement_check: what lies between two samples is not seen, a limit") {
  // Two metres across: asked at x = -1, 0 and 1. The strip is from 0.2 to 0.8.
  const Vec3 size(2.0f, 1.0f, 2.0f);
  Slope strip;
  strip.strip_from_mm = 200;
  strip.strip_to_mm = 800;
  SUBCASE("a pit under a box that stands") {
    strip.strip = -10.0;
    const Vector<PlacedBox> boxes{standing(1, WorldPos{0.0, 0.0, 0.0}, size)};
    CHECK(check_on(boxes, ground_of(strip)).findings.empty());
    CHECK(strip.asked == 9u);
  }
  SUBCASE("a pit that opens on a box said to be buried") {
    strip.strip = -10.0;
    const Vector<PlacedBox> boxes{standing(1, WorldPos{0.0, -1.5, 0.0}, size)};
    const CheckReport report = check_on(boxes, ground_of(strip));
    REQUIRE(report.findings.size() == 1u);
    CHECK(report.findings[0].rule == Rule::Buried);
    CHECK(report.findings[0].distance_m == doctest::Approx(0.5));
  }
  SUBCASE("a ridge that holds a box said to float") {
    strip.base = -1.0;
    strip.strip = 0.0;
    const Vector<PlacedBox> boxes{standing(1, WorldPos{0.0, 0.0, 0.0}, size)};
    const CheckReport report = check_on(boxes, ground_of(strip));
    REQUIRE(report.findings.size() == 1u);
    CHECK(report.findings[0].rule == Rule::Floating);
    CHECK(report.findings[0].distance_m == doctest::Approx(1.0));
    // The same ridge under a sample is seen.
    strip.strip_from_mm = -300;
    strip.strip_to_mm = 300;
    CHECK(check_on(boxes, ground_of(strip)).findings.empty());
  }
}

TEST_CASE("placement_check: the ground is asked a metre apart, and 81 times a box at the most") {
  struct Case {
    Vec3 size;
    u32 asked;
  };
  const Case cases[] = {
      {Vec3(1.0f, 1.0f, 1.0f), 5},       // four corners and the middle
      {Vec3(2.0f, 1.0f, 2.0f), 9},       // three by three, whose middle is the box's
      {Vec3(8.0f, 1.0f, 8.0f), 81},      // nine by nine: the last size at a metre
      {Vec3(20.0f, 1.0f, 1.0f), 43},     // a wall: 21 by two and the middle
      {Vec3(100.0f, 1.0f, 1.0f), 81},    // 40 by two and the middle
      {Vec3(100.0f, 1.0f, 100.0f), 81},  // nine by nine, 12.5 m apart
  };
  for (const Case& c : cases) {
    CAPTURE(c.size.x);
    CAPTURE(c.size.z);
    const Slope flat;
    const Vector<PlacedBox> boxes{standing(1, WorldPos{0.0, 0.0, 0.0}, c.size)};
    CHECK(check_on(boxes, ground_of(flat)).findings.empty());
    CHECK(flat.asked == c.asked);
  }
}

TEST_CASE("placement_check: a box over no ground is counted and not judged") {
  const Vector<PlacedBox> boxes{standing(1, WorldPos{0.0, 40.0, 0.0})};
  const CheckReport report = check_on(boxes, CheckGround{&no_height, nullptr});
  CHECK(report.findings.empty());
  CHECK(report.without_ground == 1u);
}

TEST_CASE("placement_check: a box is reached, too far, or on an island") {
  const Walk walk;  // walkable to x = 10 and from x = 20
  const CheckNav nav = nav_of(walk);
  const Vec3 one = Vec3::one();
  const Vector<PlacedBox> boxes{
      standing(1, WorldPos{5.0, 0.0, 0.0}, one, k_needs_access),
      standing(2, WorldPos{15.0, 0.0, 0.0}, one, k_needs_access),  // 4.5 m from either floor
      standing(3, WorldPos{25.0, 0.0, 0.0}, one, k_needs_access),  // on the far floor
      standing(4, WorldPos{11.0, 0.0, 0.0}, one, k_needs_access),  // half a metre off the edge
      // A hut six metres across: its wall is a metre from the floor and its middle four.
      standing(5, WorldPos{14.0, 0.0, 20.0}, Vec3(6.0f, 3.0f, 6.0f), k_needs_access),
      standing(6, WorldPos{15.0, 0.0, 40.0}),  // as far as the second, and nobody needs it
  };
  const CheckReport report = check_on(boxes, CheckGround{}, &nav);
  REQUIRE(report.findings.size() == 2u);
  const Finding& too_far = report.findings[0];
  CHECK(too_far.rule == Rule::Unreachable);
  CHECK(too_far.detail == Detail::NoWalkablePoint);
  CHECK(too_far.id == id_of(2));
  CHECK(too_far.distance_m == 2.0);
  CHECK(too_far.at.x == doctest::Approx(15.0));
  const Finding& island = report.findings[1];
  CHECK(island.rule == Rule::Unreachable);
  CHECK(island.detail == Detail::NotConnected);
  CHECK(island.id == id_of(3));
  CHECK(island.distance_m == doctest::Approx(0.0));

  // With no mesh to ask, and with a table that has no functions, the rule is not asked.
  CHECK(check_on(boxes, CheckGround{}).findings.empty());
  const CheckNav nothing;
  CHECK(check_on(boxes, CheckGround{}, &nothing).findings.empty());
}

TEST_CASE("placement_check: a long wall is reached by the one stretch of it a path meets") {
  // A wall 100 m long and 1 m thick, and a path that comes within 1.5 m of its front between x = 24
  // and 26 and nowhere else.
  const Vec3 wall(100.0f, 3.0f, 1.0f);
  Strip path;
  path.x0 = 24.0;
  path.x1 = 26.0;
  path.z = 2.0;
  // 84 points along its front, 1.2 m apart and the middle two 0.6 m either side of x = 0: the ones
  // at 24.6 and 25.8 are in the stretch.
  CHECK(check_access_to(wall, path, CheckConfig{}).findings.empty());

  // Asked every 50 m, at both ends and the middle, the nearest point is 24 m along from the path.
  CheckConfig coarse;
  coarse.access_step_m = 50.0;
  const CheckReport report = check_access_to(wall, path, coarse);
  REQUIRE(report.findings.size() == 1u);
  CHECK(report.findings[0].rule == Rule::Unreachable);
  CHECK(report.findings[0].detail == Detail::NoWalkablePoint);
}

TEST_CASE("placement_check: access is asked along each side, a step apart and once at the least") {
  struct Case {
    Vec3 size;
    u32 asked;
  };
  const Case cases[] = {
      {Vec3(1.0f, 1.0f, 1.0f), 4},      // shorter than a step: the middle of each side
      {Vec3(0.0f, 1.0f, 0.0f), 4},      // no length at all, and still one a side
      {Vec3(3.0f, 1.0f, 3.0f), 12},     // two whole steps, so three a side
      {Vec3(100.0f, 1.0f, 1.0f), 170},  // 83 whole steps: 84 a long side and one a short one
  };
  // Too far for any point to reach, so that every one is asked.
  Strip nowhere;
  nowhere.z = 1000.0;
  for (const Case& c : cases) {
    CAPTURE(c.size.x);
    nowhere.asked = 0;
    const CheckReport report = check_access_to(c.size, nowhere, CheckConfig{});
    CHECK(report.findings.size() == 1u);
    CHECK(nowhere.asked == c.asked);
  }

  // The row along a side is centred: three metres hold points at -1.2, 0 and 1.2. The place at
  // (2, 1.5) is 0.5 m past the point at (1.5, 1.2) in x and 0.3 m in z, and no other is as near.
  // A row begun at a corner would have its last point at 0.9, 0.78 m away.
  Strip place;
  place.x0 = 2.0;
  place.x1 = 2.0;
  place.z = 1.5;
  place.joined = false;
  const CheckReport report = check_access_to(Vec3(3.0f, 1.0f, 3.0f), place, CheckConfig{});
  REQUIRE(report.findings.size() == 1u);
  CHECK(report.findings[0].detail == Detail::NotConnected);
  CHECK(report.findings[0].distance_m == doctest::Approx(std::sqrt(0.34)).epsilon(1e-9));
}

TEST_CASE("placement_check: a spacing that is none is the walker's width, and the report says") {
  CHECK(CheckConfig{}.access_step_m == 0.0);
  const f64 none[] = {0.0, -1.0, 0.001, std::numeric_limits<f64>::quiet_NaN(),
                      std::numeric_limits<f64>::infinity()};
  Strip nowhere;
  nowhere.z = 1000.0;
  for (const f64 step : none) {
    CAPTURE(step);
    CheckConfig config;
    config.access_step_m = step;
    nowhere.asked = 0;
    const CheckReport report = check_access_to(Vec3(3.0f, 1.0f, 3.0f), nowhere, config);
    CHECK(report.used.access_step_m == 1.2);
    CHECK(nowhere.asked == 12u);
    // A wider walker is asked for at its own width: one whole step of two metres, two a side.
    nowhere.asked = 0;
    const CheckReport wide = check_access_to(Vec3(3.0f, 1.0f, 3.0f), nowhere, config, 2.0);
    CHECK(wide.used.access_step_m == 2.0);
    CHECK(nowhere.asked == 8u);
  }
  // One that is a spacing is used: seven points a side at half a metre.
  CheckConfig config;
  config.access_step_m = 0.5;
  nowhere.asked = 0;
  const CheckReport report = check_access_to(Vec3(3.0f, 1.0f, 3.0f), nowhere, config);
  CHECK(report.used.access_step_m == 0.5);
  CHECK(nowhere.asked == 28u);
}

TEST_CASE("placement_check: a walker of no width is refused once, and no box is asked about") {
  const f64 none[] = {0.0, -1.2, 0.001, std::numeric_limits<f64>::quiet_NaN(),
                      std::numeric_limits<f64>::infinity()};
  Strip here;  // walkable at the box itself, so that a box asked about would be reached
  CheckNav nav;
  nav.nearest = &strip_nearest;
  nav.connected = &strip_connected;
  nav.context = &here;
  const Vec3 one = Vec3::one();
  const Vector<PlacedBox> boxes{standing(1, WorldPos{0.0, 0.0, 0.0}, one, k_needs_access),
                                standing(2, WorldPos{5.0, 0.0, 0.0}, one, k_needs_access)};
  const Vector<PlacedBox> unasked{standing(1, WorldPos{0.0, 0.0, 0.0}, one)};
  CheckConfig spaced;
  spaced.access_step_m = 0.5;
  for (const f64 width : none) {
    CAPTURE(width);
    nav.walker_width_m = width;
    here.asked = 0;
    const CheckReport report = check_on(boxes, CheckGround{}, &nav);
    // One for the table, of no box, and not one a box.
    REQUIRE(report.findings.size() == 1u);
    CHECK(report.findings[0].rule == Rule::Unreachable);
    CHECK(report.findings[0].detail == Detail::NoWalkerWidth);
    CHECK(report.findings[0].id == Id128{});
    CHECK(report.used.access_step_m == 0.0);
    CHECK(here.asked == 0u);
    CHECK(report.access_unasked == 2u);  // and how many boxes it left unjudged

    // Where no box needs access, and where the spacing is named, nobody needs the width.
    const CheckReport none_needs = check_on(unasked, CheckGround{}, &nav);
    CHECK(none_needs.findings.empty());
    CHECK(none_needs.access_unasked == 0u);
    const CheckReport named = check(std::span<const PlacedBox>(boxes.data(), 1), spaced,
                                    CheckGround{}, &nav);
    CHECK(named.findings.empty());
    CHECK(named.access_unasked == 0u);
    CHECK(here.asked > 0u);
  }
}

TEST_CASE("placement_check: a box past the most points is asked at a step widened to fit") {
  struct Case {
    Vec3 size;
    u32 most;
    u32 asked;
    bool widened;
  };
  const u32 by_default = CheckConfig{}.max_access_points;
  CHECK(by_default == 4096u);
  const Case cases[] = {
      // Four whole steps of 1.2 m a side: five points, twenty in all, which is the bound.
      {Vec3(5.0f, 1.0f, 5.0f), 20, 20, false},
      // Five points and six are 22. Eight whole steps are left to 12 m, 1.5 m each: four and five.
      {Vec3(5.0f, 1.0f, 7.0f), 20, 18, true},
      // No room for a step: the middle of each side.
      {Vec3(5.0f, 1.0f, 7.0f), 0, 4, true},
      // 1,023 whole steps a side: 1,024 points, and 4,096 in all.
      {Vec3(1228.0f, 1.0f, 1228.0f), by_default, 4096, false},
      // 1,084 and 1,001 are 4,170. 2,046 steps to 2,501 m: 1,063.5 and 982.5 of them.
      {Vec3(1300.0f, 1.0f, 1201.0f), by_default, 4094, true},
      // A thousand kilometres by seven hundred, a scale gone wrong: 1,203.5 steps and 842.5.
      {Vec3(1.0e6f, 1.0f, 7.0e5f), by_default, 4094, true},
  };
  // Too far for any point to reach, so that every one is asked.
  Strip nowhere;
  nowhere.z = 1.0e7;
  for (const Case& c : cases) {
    CAPTURE(c.size.x);
    CAPTURE(c.most);
    CheckConfig config;
    config.max_access_points = c.most;
    nowhere.asked = 0;
    const CheckReport report = check_access_to(c.size, nowhere, config);
    CHECK(nowhere.asked == c.asked);
    CHECK(report.used.max_access_points == std::max(c.most, 4u));
    CHECK(report.used.access_step_m == 1.2);
    CHECK(report.access_widened == (c.widened ? 1u : 0u));
    REQUIRE(report.findings.size() == 1u);
    CHECK(report.findings[0].step_widened == c.widened);
  }
}

TEST_CASE("placement_check: a widened step can miss the one way in, and its finding says so") {
  // The long wall again, reached between x = 24 and 26 alone. Ten points leave three whole steps to
  // 101 m: a third of that apart, at -33.7, 0 and 33.7, and the last is 7.7 m from the path.
  const Vec3 wall(100.0f, 3.0f, 1.0f);
  Strip path;
  path.x0 = 24.0;
  path.x1 = 26.0;
  path.z = 2.0;
  CheckConfig few;
  few.max_access_points = 10;
  const CheckReport missed = check_access_to(wall, path, few);
  CHECK(path.asked == 8u);
  CHECK(missed.access_widened == 1u);
  REQUIRE(missed.findings.size() == 1u);
  CHECK(missed.findings[0].detail == Detail::NoWalkablePoint);
  CHECK(missed.findings[0].step_widened);

  // A box reached at a widened step is reached: counted, and nothing found.
  path.x0 = 33.0;
  path.x1 = 34.0;
  const CheckReport met = check_access_to(wall, path, few);
  CHECK(met.access_widened == 1u);
  CHECK(met.findings.empty());
}

TEST_CASE("placement_check: the order the boxes came in does not show") {
  Draw draw;
  Vector<PlacedBox> boxes;
  for (u64 n = 1; n <= 240; ++n) {
    const WorldPos at{draw.between(-10.0, 10.0), draw.between(-3.0, 3.0),
                      draw.between(-10.0, 10.0)};
    // In braces, whose order is the order written on every compiler.
    const Vec3 size{static_cast<f32>(draw.between(0.5, 2.0)),
                    static_cast<f32>(draw.between(0.5, 2.0)),
                    static_cast<f32>(draw.between(0.5, 2.0))};
    PlacedBox box = standing(n, at, size, draw.next() % 8u);
    // Not of unit length, as nothing says it must be.
    box.rotation = Quat{static_cast<f32>(draw.between(-0.5, 0.5)),
                        static_cast<f32>(draw.between(-0.5, 0.5)),
                        static_cast<f32>(draw.between(-0.5, 0.5)), 1.0f};
    boxes.push_back(box);
  }
  boxes[17].position.x = std::numeric_limits<f64>::quiet_NaN();
  Slope slope;
  slope.rise = 0.1;
  Walk walk;
  walk.edge = 0.0;
  walk.island = 5.0;
  const CheckNav nav = nav_of(walk);

  const CheckReport first = check_on(boxes, ground_of(slope), &nav);
  // The premise: every rule has something to put in order.
  for (u32 rule = 0; rule < k_rule_count; ++rule) {
    CAPTURE(rule);
    CHECK(first.found[rule] > 0u);
  }
  for (u32 i = 1; i < first.findings.size(); ++i) {
    const Finding& a = first.findings[i - 1];
    const Finding& b = first.findings[i];
    const bool in_order = a.rule < b.rule || (a.rule == b.rule && a.id < b.id) ||
                          (a.rule == b.rule && a.id == b.id && a.other < b.other);
    CHECK(in_order);
  }

  CheckConfig capped;
  capped.max_per_rule = 5;
  const CheckReport first_capped =
      check(std::span<const PlacedBox>(boxes.data(), boxes.size()), capped, ground_of(slope), &nav);
  for (u32 round = 0; round < 5; ++round) {
    CAPTURE(round);
    shuffle(boxes, draw);
    const CheckReport again = check_on(boxes, ground_of(slope), &nav);
    CHECK(same_bytes(first, again));
    CHECK(again.pairs_swept == first.pairs_swept);
    CHECK(again.pairs_tested == first.pairs_tested);
    const CheckReport again_capped = check(std::span<const PlacedBox>(boxes.data(), boxes.size()),
                                           capped, ground_of(slope), &nav);
    CHECK(same_bytes(first_capped, again_capped));
  }
}

TEST_CASE("placement_check: a rule past its cap keeps the first and counts the rest") {
  // Past twice the cap and a thousand more, where the collector drops what cannot be kept; the
  // largest ids first, so that what it dropped first is what a list in the order given would keep.
  Vector<PlacedBox> boxes;
  for (u64 n = 1200; n >= 1; --n)
    boxes.push_back(standing(n, WorldPos{2.0 * static_cast<f64>(n), 5.0, 0.0}));
  CheckConfig config;
  config.max_per_rule = 10;
  const CheckReport report = check(std::span<const PlacedBox>(boxes.data(), boxes.size()), config,
                                   CheckGround{}, nullptr);
  REQUIRE(report.findings.size() == 10u);
  for (u32 i = 0; i < 10; ++i)
    CHECK(report.findings[i].id == id_of(i + 1u));
  CHECK(found(report, Rule::Floating) == 1200u);
  CHECK(report.omitted(Rule::Floating) == 1190u);
  CHECK(report.omitted(Rule::Buried) == 0u);
}

TEST_CASE("placement_check: 420 km from the origin the distances are the same to a millimetre") {
  const auto run = [](DVec3 origin) {
    Vector<PlacedBox> boxes{
        standing(1, WorldPos{0.1, 0.0, 0.0} + origin),
        standing(2, WorldPos{0.93, 0.0, 0.2} + origin),
        standing(3, WorldPos{10.3, 5.0, 4.0} + origin, Vec3(1.7f, 1.0f, 0.6f)),
        standing(4, WorldPos{20.0, -3.0, 0.0} + origin),
    };
    boxes[2].rotation = quat_from_axis_angle(Vec3::unit_y(), 0.3f);
    Slope slope;
    slope.rise = 0.1;
    slope.origin_x_mm = static_cast<i64>(origin.x) * 1000;
    return check_on(boxes, ground_of(slope));
  };
  const CheckReport here = run(DVec3{0.0, 0.0, 0.0});
  const CheckReport there = run(DVec3{420000.0, 0.0, -420000.0});
  REQUIRE(here.findings.size() == 3u);
  REQUIRE(there.findings.size() == 3u);
  CHECK(here.findings[0].rule == Rule::Floating);
  CHECK(here.findings[1].rule == Rule::Buried);
  CHECK(here.findings[1].distance_m == doctest::Approx(3.95).epsilon(1e-6));
  CHECK(here.findings[2].rule == Rule::Interpenetrating);
  CHECK(here.findings[2].distance_m == doctest::Approx(0.17).epsilon(1e-9));
  for (u32 i = 0; i < 3; ++i) {
    CAPTURE(i);
    CHECK(there.findings[i].rule == here.findings[i].rule);
    CHECK(there.findings[i].id == here.findings[i].id);
    CHECK(there.findings[i].other == here.findings[i].other);
    const f64 moved_m = std::fabs(there.findings[i].distance_m - here.findings[i].distance_m);
    CAPTURE(moved_m);
    CHECK(moved_m < 0.001);
  }
}

TEST_CASE("placement_check: a sort along one axis brings neighbours together, and its limit") {
  constexpr u32 k_side = 100;
  constexpr u64 k_count = 10000;
  SUBCASE("a square grid") {
    const CheckReport report = check_on(square_grid(k_side), CheckGround{});
    CHECK(report.findings.empty());
    // The boxes of one row of x meet along x, and no two rows do: 100 rows of 100 * 99 / 2. The
    // bound is half the grid's side a box, where every pair would be 5,000 a box.
    CHECK(report.pairs_swept == 495000u);
    CHECK(report.pairs_swept <= k_count * k_side / 2u);
    CHECK(report.pairs_tested == 0u);
  }
  SUBCASE("a line along any axis") {
    // Sorted along the axis the boxes are spread along: none meets the next.
    const DVec3 steps[3] = {DVec3{2.0, 0.0, 0.0}, DVec3{0.0, 2.0, 0.0}, DVec3{0.0, 0.0, 2.0}};
    for (const DVec3& step : steps) {
      Vector<PlacedBox> boxes;
      for (u64 n = 0; n < k_count; ++n) {
        boxes.push_back(standing(n + 1u, WorldPos{} + step * static_cast<f64>(n), Vec3::one(),
                                 k_may_float));
      }
      const CheckReport report = check_on(boxes, CheckGround{});
      CHECK(report.findings.empty());
      CHECK(report.pairs_swept == 0u);
    }
  }
  SUBCASE("beams side by side, where the sweep spares nothing") {
    // 200 beams of 100 m along x, each 0.25 m on from the last in x and 0.2 m in z. They are spread
    // the furthest along x (49.75 m against 39.8 m), where every one overlaps every other: all
    // 200 * 199 / 2 pairs are brought together. Their bounds are 0.1 m apart in z, so none is
    // tested.
    Vector<PlacedBox> boxes;
    for (u32 n = 0; n < 200; ++n) {
      const WorldPos at{0.25 * static_cast<f64>(n), 0.0, 0.2 * static_cast<f64>(n)};
      boxes.push_back(standing(n + 1u, at, Vec3(100.0f, 1.0f, 0.1f)));
    }
    const CheckReport report = check_on(boxes, CheckGround{});
    CHECK(report.findings.empty());
    CHECK(report.pairs_swept == 19900u);
    CHECK(report.pairs_tested == 0u);
  }
}

TEST_CASE("placement_check: one box far above the rest does not turn the sweep upright") {
  // The square grid's 10,000 boxes are 495,000 pairs along x. Sorted upright they are every pair,
  // 49,995,000, since all of them stand on one level. One box more may add a pair with each.
  constexpr u64 k_grid_pairs = 495000;
  constexpr u64 k_grid_boxes = 10000;
  SUBCASE("scaled a million times too large on every axis") {
    // Its middle is 500 km up, and it holds the whole grid: a pair with each, all of them tested.
    Vector<PlacedBox> boxes = square_grid(100);
    boxes.push_back(standing(k_grid_boxes + 1u, WorldPos{99.0, 0.0, 99.0}, Vec3(1.0e6f),
                             k_may_overlap));
    const CheckReport report = check_on(boxes, CheckGround{});
    CHECK(report.findings.empty());
    CHECK(report.pairs_swept == k_grid_pairs + k_grid_boxes);
    CHECK(report.pairs_tested == k_grid_boxes);
  }
  SUBCASE("placed a thousand kilometres up") {
    // Over the first row, whose hundred boxes it meets along x and none of them in height.
    Vector<PlacedBox> boxes = square_grid(100);
    boxes.push_back(
        standing(k_grid_boxes + 1u, WorldPos{0.0, 1.0e6, 0.0}, Vec3::one(), k_may_float));
    const CheckReport report = check_on(boxes, CheckGround{});
    CHECK(report.findings.empty());
    CHECK(report.pairs_swept == k_grid_pairs + 100u);
    CHECK(report.pairs_tested == 0u);
  }
  SUBCASE("a quarter of the boxes in one tall column do, a limit") {
    // Seventy boxes in a row, and over its first a column with a kilometre between box and box. Of
    // 93 boxes 23 are left out at each end, so 23 in the column choose nothing; of 94 it is 23
    // still, and the 24th is the middle half's last. Then the row's 70 * 69 / 2 pairs are compared.
    Vector<PlacedBox> boxes;
    for (u32 n = 0; n < 70; ++n)
      boxes.push_back(standing(n + 1u, WorldPos{2.0 * static_cast<f64>(n), 0.0, 0.0}));
    for (u32 n = 1; n <= 23; ++n) {
      const WorldPos at{0.0, 1000.0 * static_cast<f64>(n), 0.0};
      boxes.push_back(standing(70u + n, at, Vec3::one(), k_may_float));
    }
    // Two boxes of the row moved half into the next, the second of which is sunk 0.2 m: sorted
    // upright it is the lowest of all, so the last pair met along x is then the first, turned.
    boxes[1].position.x = 3.5;
    boxes[10].position.x = 21.5;
    boxes[11].position.y = -0.2;
    // Along x the column's boxes and the row's first are one place: 24 * 23 / 2 pairs, and the two.
    const CheckReport level = check_on(boxes, CheckGround{});
    CHECK(level.pairs_swept == 278u);
    CHECK(level.pairs_tested == 2u);
    REQUIRE(level.findings.size() == 2u);
    CHECK(level.findings[0].id == id_of(2));
    CHECK(level.findings[0].other == id_of(3));
    CHECK(level.findings[1].id == id_of(11));
    CHECK(level.findings[1].other == id_of(12));
    boxes.push_back(standing(94, WorldPos{0.0, 24000.0, 0.0}, Vec3::one(), k_may_float));
    const CheckReport upright = check_on(boxes, CheckGround{});
    CHECK(upright.pairs_swept == 2415u);
    CHECK(upright.pairs_tested == 2u);
    // What is found does not know which axis was swept.
    CHECK(same_bytes(level, upright));
  }
}

TEST_CASE("placement_check: a box that cannot be placed is refused by its id") {
  const WorldPos at{0.0, 0.0, 0.0};
  Vector<PlacedBox> boxes{standing(1, at), standing(2, at), standing(3, at), standing(4, at),
                          standing(5, at), standing(6, at)};
  boxes[1].position.y = std::numeric_limits<f64>::quiet_NaN();
  boxes[2].scale.x = std::numeric_limits<f32>::infinity();
  boxes[3].box = Aabb3::empty();
  boxes[4].rotation = Quat(0.0f, 0.0f, 0.0f, 0.0f);
  boxes[5].position.x = 1.0e12;
  const CheckReport report = check_on(boxes, CheckGround{});
  // Five refusals, and nothing said of the good box they would have stood in.
  REQUIRE(report.findings.size() == 5u);
  const Detail expected[5] = {Detail::NotFinite, Detail::NotFinite, Detail::EmptyBox,
                              Detail::NoRotation, Detail::OutsideWorld};
  for (u32 i = 0; i < 5; ++i) {
    CAPTURE(i);
    CHECK(report.findings[i].rule == Rule::InvalidBox);
    CHECK(report.findings[i].id == id_of(i + 2u));
    CHECK(report.findings[i].detail == expected[i]);
    // No number a report could not carry.
    CHECK(std::isfinite(report.findings[i].at.y));
  }
}

TEST_CASE("placement_check: a tolerance that is no tolerance is the default, and the report says") {
  CheckConfig config;
  config.float_m = std::numeric_limits<f64>::quiet_NaN();
  config.overlap_m = -1.0;
  config.access_m = 3.0;
  const Vector<PlacedBox> boxes{standing(1, WorldPos{0.0, 0.1, 0.0})};
  const CheckReport report =
      check(std::span<const PlacedBox>(boxes.data(), boxes.size()), config, CheckGround{}, nullptr);
  CHECK(report.used.float_m == 0.05);
  CHECK(report.used.overlap_m == 0.05);
  CHECK(report.used.access_m == 3.0);
  CHECK(report.findings.size() == 1u);
}

TEST_CASE("placement_check: the rules have the names a diagnostic carries") {
  CHECK(std::string_view(rule_name(Rule::Floating)) == "placement.floating");
  CHECK(std::string_view(rule_name(Rule::Buried)) == "placement.buried");
  CHECK(std::string_view(rule_name(Rule::Interpenetrating)) == "placement.interpenetrating");
  CHECK(std::string_view(rule_name(Rule::Unreachable)) == "placement.unreachable");
  CHECK(std::string_view(rule_name(Rule::InvalidBox)) == "placement.invalid_box");
  CHECK(std::string_view(detail_name(Detail::NotConnected)) == "not_connected");
  CHECK(std::string_view(detail_name(Detail::NoWalkerWidth)) == "no_walker_width");
}

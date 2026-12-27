// A network's water from its sources (channels.md, "Discharge"; roadmap W120 stage A): the
// discharge summed down the links and conserved at a confluence, a point source joining
// everything downstream of it, a link wet from where its discharge is a sheet's, and the
// planner's links solved downstream first so a tributary meets its main stem's level. And the
// courses inside a larger stream's flood bed (W450), whose larger is the discharge's to say.
#include <domain/channels/discharge.h>
#include <domain/channels/falls.h>
#include <domain/channels/flow_fixture.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <string>

using namespace engine;
using namespace engine::channels;

namespace {

ChannelLink link_of(std::initializer_list<u32> cells, f64 x0, f64 z0, f64 x1, f64 z1, f32 area0,
                    f32 area1, f32 width, u32 points = 11) {
  ChannelLink link;
  for (const u32 c : cells)
    link.cells.push_back(c);
  for (u32 i = 0; i < points; ++i) {
    const f64 u = static_cast<f64>(i) / static_cast<f64>(points - 1);
    ChannelPoint p;
    p.at = WorldPos{x0 + u * (x1 - x0), 0.0, z0 + u * (z1 - z0)};
    p.width_m = width;
    p.depth_m = 0.3f;
    p.area_m2 = area0 + static_cast<f32>(u) * (area1 - area0);
    link.line.push_back(p);
  }
  link.keep = points;
  link.seed = 77;
  return link;
}

// Two tributaries (links 0 and 1) meeting at cell 12, where link 2 begins. (Not `fork`: that is
// POSIX's, and Clang and GCC find the call ambiguous.)
ChannelNetwork forked_network() {
  ChannelNetwork n;
  n.links.push_back(link_of({10, 11, 12}, 0, 100, 100, 0, 2e5f, 6e5f, 1.0f));
  n.links.push_back(link_of({20, 21, 12}, 0, -100, 100, 0, 1e5f, 3e5f, 1.0f));
  n.links.push_back(link_of({12, 13, 14}, 100, 0, 300, 0, 9e5f, 15e5f, 2.0f));
  return n;
}

f64 fixture_height(const void*, i64 x_mm, i64 z_mm) noexcept {
  return flow_fixture_ground(static_cast<f64>(x_mm) / 1000.0, static_cast<f64>(z_mm) / 1000.0);
}

}  // namespace

TEST_CASE("discharge: runoff over the catchment, summed down the links and conserved") {
  ChannelLayer layer;
  const ChannelNetwork n = forked_network();
  NetworkFlow flow;
  std::string error;
  REQUIRE_MESSAGE(network_flow(layer, n, flow, error), error);
  REQUIRE(flow.links.size() == 3);
  CHECK(flow.links[0].down == 2u);
  CHECK(flow.links[1].down == 2u);
  CHECK(flow.links[2].down == ~0u);
  // 30 l/s a km2 at the default: 6e5 m2 gives 18 l/s.
  CHECK(flow.links[0].tail_m3s == doctest::Approx(0.018));
  CHECK(flow.links[1].tail_m3s == doctest::Approx(0.009));
  // The confluence: what the two bring is what the stem begins with (its area is theirs).
  CHECK(flow.links[2].discharge[0] ==
        doctest::Approx(flow.links[0].tail_m3s + flow.links[1].tail_m3s));
  CHECK(flow.links[2].tail_m3s == doctest::Approx(0.045));
  CHECK(flow.largest_m3s == doctest::Approx(0.045));
  // The stage of the year scales all of it; the runoff is the scene's.
  layer.flow.stage = 0.5f;
  layer.flow.runoff_l_s_km2 = 60.0f;
  NetworkFlow same;
  REQUIRE(network_flow(layer, n, same, error));
  CHECK(same.links[2].tail_m3s == doctest::Approx(0.045));
  layer.flow.stage = 3.0f;
  REQUIRE(network_flow(layer, n, same, error));
  CHECK(same.links[2].tail_m3s == doctest::Approx(0.27));
}

TEST_CASE("discharge: a link is wet from where its water is a sheet over its bed") {
  ChannelLayer layer;
  const ChannelNetwork n = forked_network();
  NetworkFlow flow;
  std::string error;
  REQUIRE(network_flow(layer, n, flow, error));
  // A sheet's: a critical depth of 1 cm, 3.13 l/s a metre of bed.
  const f64 sheet = std::sqrt(9.81 * 1e-6);
  CHECK(sheet == doctest::Approx(0.003132).epsilon(1e-3));
  CHECK(critical_depth(sheet) == doctest::Approx(0.01).epsilon(1e-9));
  // Link 0 (a metre wide, 6 to 18 l/s): wet from its head. Link 1 (3 to 9 l/s): from where it
  // passes 3.13 l/s. Link 2 (2 m wide, 27 to 45 l/s): from its head.
  CHECK(flow.links[0].reason == DryReason::Wet);
  CHECK(flow.links[0].first_wet == 0);
  CHECK(flow.links[1].reason == DryReason::Wet);
  CHECK(flow.links[1].first_wet == 1);
  CHECK(flow.links[1].discharge[0] < sheet);
  CHECK(flow.links[1].discharge[1] >= sheet);
  CHECK(flow.links[2].first_wet == 0);
  CHECK(flow.wet == 3);
  // A dry late summer: a tenth of the mean. The small tributary is a gully, and says so.
  layer.flow.stage = 0.1f;
  REQUIRE(network_flow(layer, n, flow, error));
  CHECK(flow.links[0].reason == DryReason::UnderSheet);
  CHECK(flow.links[1].reason == DryReason::UnderSheet);
  CHECK(flow.links[1].first_wet == 11);
  CHECK(flow.links[1].tail_sheet_m < 0.01);
  CHECK(flow.links[2].reason == DryReason::UnderSheet);  // 4.5 l/s over 2 m
  CHECK(flow.wet == 0);
  CHECK(flow.dry_under_sheet == 3);
  CHECK(flow.dry_m > 0.0);
  // A tributary inside its main stem's banks has nothing to carry it.
  ChannelNetwork inside = forked_network();
  inside.links[1].keep = 1;
  layer.flow.stage = 1.0f;
  REQUIRE(network_flow(layer, inside, flow, error));
  CHECK(flow.links[1].reason == DryReason::TooShort);
  CHECK(flow.dry_too_short == 1);
}

TEST_CASE("discharge: a point source joins its link and everything downstream of it") {
  ChannelLayer layer;
  layer.flow.stage = 0.1f;  // every link dry by its rain alone
  ChannelSource spring;
  spring.name = "spring";
  spring.at = WorldPos{52.0, 0.0, -48.0};  // by link 1's sixth point (50, -50)
  spring.flow_m3s = 0.2f;
  layer.flow.sources.push_back(spring);
  const ChannelNetwork n = forked_network();
  NetworkFlow flow, bare;
  std::string error;
  REQUIRE_MESSAGE(network_flow(layer, n, flow, error), error);
  ChannelLayer no_spring = layer;
  no_spring.flow.sources.clear();
  REQUIRE(network_flow(no_spring, n, bare, error));
  CHECK(flow.sources == 1);
  const f64 gives = 0.2 * 0.1;  // a spring scales with the year's stage
  for (u32 i = 0; i < 11; ++i) {
    CHECK(flow.links[0].discharge[i] == bare.links[0].discharge[i]);  // the other tributary: none
    CHECK(flow.links[1].discharge[i] ==
          doctest::Approx(bare.links[1].discharge[i] + (i >= 5 ? gives : 0.0)));
    CHECK(flow.links[2].discharge[i] == doctest::Approx(bare.links[2].discharge[i] + gives));
  }
  // The spring is what makes its tributary and the stem run, from where it rises.
  CHECK(flow.links[0].reason == DryReason::UnderSheet);
  CHECK(flow.links[1].reason == DryReason::Wet);
  CHECK(flow.links[1].first_wet == 5);
  CHECK(flow.links[2].reason == DryReason::Wet);
  CHECK(flow.links[1].sources_m3s == doctest::Approx(gives));
  // A melt has its own season, whatever the year's stage.
  layer.flow.sources[0].kind = ChannelSourceKind::Melt;
  layer.flow.sources[0].season = 0.5f;
  REQUIRE(network_flow(layer, n, flow, error));
  CHECK(flow.links[2].discharge[0] == doctest::Approx(bare.links[2].discharge[0] + 0.1));
  // A source on no channel is refused by name.
  layer.flow.sources[0].at = WorldPos{50.0, 0.0, 400.0};
  CHECK_FALSE(network_flow(layer, n, flow, error));
  CHECK_MESSAGE(error.find("the source \"spring\" stands on no channel") != std::string::npos,
                error);
  layer.flow.sources[0].at = spring.at;
  layer.flow.sources[0].flow_m3s = 0.0f;
  CHECK_FALSE(network_flow(layer, n, flow, error));
  layer.flow.sources.clear();
  layer.flow.runoff_l_s_km2 = 500.0f;
  CHECK_FALSE(network_flow(layer, n, flow, error));
}

TEST_CASE("discharge: naming a source re-plans nothing") {
  ChannelLayer layer;
  layer.name = "region";
  const u64 before = plan_layer_hash(layer);
  ChannelSource spring;
  spring.name = "spring";
  spring.flow_m3s = 0.2f;
  layer.flow.sources.push_back(spring);
  layer.flow.stage = 0.3f;
  layer.flow.runoff_l_s_km2 = 12.0f;
  CHECK(plan_layer_hash(layer) == before);
  layer.bank_slope = 1.5f;
  CHECK(plan_layer_hash(layer) != before);
}

TEST_CASE("discharge: the planner's links are solved downstream first, and meet") {
  // The fixture's uniform trench as two links, one flowing into the other at x = 38.
  ChannelLayer layer;
  layer.name = "trench";
  layer.flow.runoff_l_s_km2 = 30.0f;
  ChannelNetwork n;
  n.links.push_back(link_of({1, 2, 3}, 8, -20, 38, -20, 2.6e7f, 2.6e7f, 8.0f, 31));
  n.links.push_back(link_of({3, 4, 5}, 38, -20, 48, -20, 2.6e7f, 2.6e7f, 8.0f, 11));
  for (ChannelLink& link : n.links)
    link.reach.assign(link.line.size(), 2);
  NetworkFlow flow;
  std::string error;
  REQUIRE_MESSAGE(network_flow(layer, n, flow, error), error);
  CHECK(flow.links[0].down == 1u);
  CHECK(flow.wet == 2);
  scene_gen::Ground ground;
  ground.surface_fn = &fixture_height;
  ProfileOptions options;
  options.resistance = Resistance::Manning;
  Vector<SolvedLink> solved;
  REQUIRE_MESSAGE(solve_network(layer, n, flow, ground, options, nullptr, solved, error), error);
  REQUIRE(solved.size() == 2);
  REQUIRE(solved[0].wet);
  REQUIRE(solved[1].wet);
  const scene::WaterChannel& upper = solved[0].block;
  const scene::WaterChannel& lower = solved[1].block;
  CHECK(upper.name == "trench link 0");
  CHECK(lower.name == "trench link 1");
  REQUIRE_MESSAGE(scene_gen::water_channel_solved(upper, &error), error);
  REQUIRE_MESSAGE(scene_gen::water_channel_solved(lower, &error), error);
  // The tributary's last station carries the stem's level there, to the millimetre, as a
  // confluence's control.
  const u32 last = upper.points.size() - 1;
  CHECK(upper.points[last].x == lower.points[0].x);
  CHECK(upper.points[last].y == lower.points[0].y);
  CHECK(upper.flags[last] ==
        scene_gen::channel_control_flags(scene_gen::ChannelControl::Confluence));
  CHECK(lower.flags[0] == 0);
  // One reach in two links is the reach: normal depth for 0.78 m3/s throughout.
  const f64 depth = trapezoid_normal(Trapezoid{2.0, 1.0}, 0.78, 0.04, 0.01);
  for (const f32 d : upper.depth_m)
    CHECK(static_cast<f64>(d) == doctest::Approx(depth).epsilon(2e-3));
  for (const f32 d : lower.depth_m)
    CHECK(static_cast<f64>(d) == doctest::Approx(depth).epsilon(2e-3));
  // The planner's own arrays ride along: a reach code a station, the seed.
  CHECK(upper.reach.size() == upper.points.size());
  CHECK(upper.reach[0] == 2);
  CHECK(upper.seed == 77u);
  // A dry network solves to nothing, and says which links.
  layer.flow.stage = 0.0f;
  REQUIRE(network_flow(layer, n, flow, error));
  REQUIRE(solve_network(layer, n, flow, ground, options, nullptr, solved, error));
  CHECK_FALSE(solved[0].wet);
  CHECK_FALSE(solved[1].wet);
}

// ---- W450: a small stream inside a larger one's flood bed
// ---------------------------------------------------------------------------

namespace {

// A line through corners on whole metres, a point a step: each leg in as many equal steps as its
// longer side has metres, so a leg along an axis has a point a metre and every coordinate here is
// a whole or a half metre, exact.
ChannelLink walked(std::initializer_list<WorldPos> corners, f32 area, u32 first_cell) {
  ChannelLink link;
  link.cells.push_back(first_cell);
  link.cells.push_back(first_cell + 1);
  const WorldPos* last = nullptr;
  const auto put = [&](f64 x, f64 z) {
    ChannelPoint p;
    p.at = WorldPos{x, 0.0, z};
    p.width_m = 1.0f;
    p.depth_m = 0.3f;
    p.area_m2 = area;
    link.line.push_back(p);
  };
  for (const WorldPos& corner : corners) {
    if (last == nullptr) {
      put(corner.x, corner.z);
    } else {
      const f64 dx = corner.x - last->x, dz = corner.z - last->z;
      const u32 steps = static_cast<u32>(std::max(std::fabs(dx), std::fabs(dz)));
      for (u32 i = 1; i <= steps; ++i)
        put(last->x + i * (dx / steps), last->z + i * (dz / steps));
    }
    last = &corner;
  }
  link.keep = link.line.size();
  return link;
}

void give_bed(ChannelLink& link, f32 left, f32 right) {
  link.flood_left.assign(link.line.size(), left);
  link.flood_right.assign(link.line.size(), right);
}

// The larger stream of these cases: 200 m along z = 0 toward +x, 3 m^3/s at the default runoff (30
// l/s a km^2 over 100 km^2), its bed 12 m to the left, which is +z, and 5 m to the right.
ChannelLink river() {
  ChannelLink link = walked({WorldPos{0, 0, 0}, WorldPos{200, 0, 0}}, 1e8f, 100);
  give_bed(link, 12.0f, 5.0f);
  return link;
}
bool in_river_bed(const WorldPos& at) { return at.x >= 0 && at.x <= 200 && at.z > -5 && at.z < 12; }
u32 points_in_river_bed(const ChannelLink& link) {
  u32 inside = 0;
  for (const ChannelPoint& p : link.line)
    inside += in_river_bed(p.at) ? 1u : 0u;
  return inside;
}
// 6 l/s that comes down x = 30 from z = 30, runs a hundred metres along z = `along_z` and goes back
// up x = 130.
ChannelLink brook(f64 along_z, f64 from_z, f32 area = 2e5f) {
  return walked({WorldPos{30, 0, from_z}, WorldPos{30, 0, along_z}, WorldPos{130, 0, along_z},
                 WorldPos{130, 0, from_z}},
                area, 200);
}

CoursesInBeds count_courses(const ChannelLayer& layer, const ChannelNetwork& n, NetworkFlow& flow) {
  std::string error;
  REQUIRE_MESSAGE(network_flow(layer, n, flow, error), error);
  // No two of these lines have joined: none flows into another, none is another's tributary.
  for (u32 k = 0; k < n.links.size(); ++k) {
    REQUIRE(flow.links[k].down == ~0u);
    REQUIRE(n.links[k].trunk == ~0u);
  }
  return courses_in_beds(layer, n, flow);
}

}  // namespace

TEST_CASE("discharge: a small stream inside a larger one's flood bed is counted and named") {
  ChannelLayer layer;
  layer.name = "region";
  ChannelNetwork n;
  n.links.push_back(river());
  n.links.push_back(brook(6, 30));
  // The premise: the bed holds the brook from its point 19, at z = 11, to its point 129, at z = 11
  // again. At z = 12 it stands on the bed's edge, which is outside.
  const ChannelLink& course = n.links[1];
  REQUIRE(course.line.size() == 149);
  REQUIRE(points_in_river_bed(course) == 111);
  REQUIRE(course.line[18].at == WorldPos{30, 0, 12});
  REQUIRE_FALSE(in_river_bed(course.line[18].at));
  REQUIRE(in_river_bed(course.line[19].at));
  REQUIRE(in_river_bed(course.line[129].at));
  NetworkFlow flow;
  const CoursesInBeds found = count_courses(layer, n, flow);
  REQUIRE(flow.links[0].discharge[0] > flow.links[1].discharge[0]);
  CHECK(found.links == 1);
  CHECK(found.course_m == 110.0);
  REQUIRE(found.courses.size() == 1);
  CHECK(found.courses[0].link == "region link 1");
  CHECK(found.courses[0].from == WorldPos{30, 0, 11});
  CHECK(found.courses[0].to == WorldPos{130, 0, 11});
  CHECK(found.courses[0].length_m == 110.0);
  // A hundred metres down a bed of 12 and 5, in on the river's left and out on its left.
  REQUIRE(found.courses[0].beds.size() == 1);
  CHECK(found.courses[0].beds[0].inside == "region link 0");
  CHECK(found.courses[0].beds[0].along_m == 100.0);
  CHECK(found.courses[0].beds[0].bed_width_m == 17.0);
  CHECK(found.courses[0].beds[0].farther_along_than_wide);
  CHECK_FALSE(found.courses[0].beds[0].crosses);
  CHECK(found.courses[0].farther_along_than_wide);
  CHECK_FALSE(found.courses[0].crosses);
  CHECK(found.farther_along_than_wide == 1);
  CHECK(found.crossings == 0);
  CHECK(course_in_bed_text(found.courses[0]) ==
        "region link 1 runs 110.0 m inside the flood bed of region link 0, 100.0 m along it where "
        "the bed is 17.0 m wide, from (30.0, 11.0) to (130.0, 11.0)");
  const JsonValue printed = courses_in_beds_json(found);
  f64 number = 0;
  REQUIRE(printed.find("links") != nullptr);
  REQUIRE(printed.find("links")->get_f64(number));
  CHECK(number == 1.0);
  REQUIRE(printed.find("course_m")->get_f64(number));
  CHECK(number == 110.0);
  REQUIRE(printed.find("list")->size() == 1);
  const JsonValue& row = (*printed.find("list"))[0];
  CHECK(row.find("link")->as_string() == "region link 1");
  REQUIRE(row.find("beds")->size() == 1);
  const JsonValue& bed = (*row.find("beds"))[0];
  CHECK(bed.find("inside")->as_string() == "region link 0");
  REQUIRE(printed.find("courses")->get_f64(number));
  CHECK(number == 1.0);
  REQUIRE(printed.find("farther_along_than_wide")->get_f64(number));
  CHECK(number == 1.0);
  REQUIRE(printed.find("crossings")->get_f64(number));
  CHECK(number == 0.0);
  REQUIRE(bed.find("along_m")->get_f64(number));
  CHECK(number == 100.0);
  REQUIRE(bed.find("bed_width_m")->get_f64(number));
  CHECK(number == 17.0);
  CoursesInBeds both = found;
  both.add(found);
  CHECK(both.links == 2);
  CHECK(both.farther_along_than_wide == 2);
  CHECK(both.course_m == 220.0);
  CHECK(both.courses.size() == 2);

  // The index's cell is the lattice's, and the answer is not the cell's: smaller than the bed, and
  // wider than all of it.
  for (const i64 spacing_mm : {4000, 40000}) {
    n.spacing_mm = spacing_mm;
    const CoursesInBeds coarse = count_courses(layer, n, flow);
    REQUIRE(coarse.courses.size() == 1);
    CHECK(course_in_bed_text(coarse.courses[0]) == course_in_bed_text(found.courses[0]));
  }
  n.spacing_mm = 4000;

  // The larger is the one with more water, whichever comes first.
  ChannelNetwork turned;
  turned.links.push_back(brook(6, 30));
  turned.links.push_back(river());
  const CoursesInBeds other = count_courses(layer, turned, flow);
  REQUIRE(other.courses.size() == 1);
  CHECK(other.courses[0].link == "region link 0");
  REQUIRE(other.courses[0].beds.size() == 1);
  CHECK(other.courses[0].beds[0].inside == "region link 1");
  CHECK(other.course_m == 110.0);

  // The bed's two sides are its own: 6 m to the right of the river is past its 5 m there, and 4 m
  // is inside it, the hundred metres of that leg and no more.
  n.links[1] = brook(-6, -30);
  REQUIRE(points_in_river_bed(n.links[1]) == 0);
  CHECK(count_courses(layer, n, flow).links == 0);
  n.links[1] = brook(-4, -30);
  REQUIRE(points_in_river_bed(n.links[1]) == 101);
  CHECK(count_courses(layer, n, flow).course_m == 100.0);

  // Past `keep` a tributary has joined its trunk, and is not read: with 60 points kept the course
  // is points 19 to 59, 35 m along the bed. With 36 it is points 19 to 35, 5 m down to z = 6 and 11
  // along a bed 17 m wide: counted, and not among those that go farther along than it is wide.
  n.links[1] = brook(6, 30);
  n.links[1].keep = 60;
  const CoursesInBeds joined = count_courses(layer, n, flow);
  REQUIRE(joined.courses.size() == 1);
  CHECK(joined.course_m == 40.0);
  CHECK(joined.courses[0].to == WorldPos{65, 0, 6});
  REQUIRE(joined.courses[0].beds.size() == 1);
  CHECK(joined.courses[0].beds[0].along_m == 35.0);
  CHECK(joined.farther_along_than_wide == 1);
  n.links[1].keep = 36;
  const CoursesInBeds brief = count_courses(layer, n, flow);
  REQUIRE(brief.courses.size() == 1);
  CHECK(brief.links == 1);
  CHECK(brief.course_m == 16.0);
  REQUIRE(brief.courses[0].beds.size() == 1);
  CHECK(brief.courses[0].beds[0].along_m == 11.0);
  CHECK(brief.courses[0].beds[0].bed_width_m == 17.0);
  CHECK(brief.courses[0].to == WorldPos{41, 0, 6});
  CHECK(brief.farther_along_than_wide == 0);
  CHECK(brief.crossings == 0);
  // One point inside, the first past the edge, is a course of no length.
  n.links[1].keep = 20;
  const CoursesInBeds point = count_courses(layer, n, flow);
  REQUIRE(point.courses.size() == 1);
  CHECK(point.course_m == 0.0);
  CHECK(point.courses[0].from == WorldPos{30, 0, 11});
  CHECK(point.courses[0].to == WorldPos{30, 0, 11});
  n.links[1].keep = 19;
  CHECK(count_courses(layer, n, flow).courses.empty());
}

TEST_CASE("discharge: a course that crosses a larger stream's flood bed is counted as crossing") {
  ChannelLayer layer;
  layer.name = "region";
  NetworkFlow flow;
  ChannelNetwork n;
  n.links.push_back(river());
  // Straight across: 16 points in the bed, z = 11 to -4, and no way along it.
  n.links.push_back(walked({WorldPos{100, 0, 40}, WorldPos{100, 0, -40}}, 2e5f, 200));
  REQUIRE(points_in_river_bed(n.links[1]) == 16);
  const CoursesInBeds straight = count_courses(layer, n, flow);
  REQUIRE(straight.courses.size() == 1);
  CHECK(straight.links == 1);
  CHECK(straight.crossings == 1);
  CHECK(straight.farther_along_than_wide == 0);
  CHECK(straight.courses[0].crosses);
  REQUIRE(straight.courses[0].beds.size() == 1);
  CHECK(straight.courses[0].beds[0].crosses);
  CHECK(straight.courses[0].beds[0].along_m == 0.0);
  CHECK(straight.courses[0].beds[0].bed_width_m == 17.0);
  CHECK(course_in_bed_text(straight.courses[0]) ==
        "region link 1 runs 15.0 m inside the flood bed of region link 0, 0.0 m along it where the "
        "bed is 17.0 m wide, and crosses it, from (100.0, 11.0) to (100.0, -4.0)");
  // Ended at z = -4, inside, it has not left the bed, and is no crossing.
  n.links[1].keep = 45;
  REQUIRE(n.links[1].line[44].at == WorldPos{100, 0, -4});
  const CoursesInBeds ended = count_courses(layer, n, flow);
  REQUIRE(ended.courses.size() == 1);
  CHECK(ended.course_m == 15.0);
  CHECK(ended.crossings == 0);
  // At 45 degrees: 15 m along a bed 17 m wide, in 15 steps of the root of 2.
  n.links[1] = walked({WorldPos{80, 0, 40}, WorldPos{160, 0, -40}}, 2e5f, 200);
  REQUIRE(points_in_river_bed(n.links[1]) == 16);
  const CoursesInBeds diagonal = count_courses(layer, n, flow);
  REQUIRE(diagonal.courses.size() == 1);
  CHECK(diagonal.course_m == doctest::Approx(15.0 * std::sqrt(2.0)));
  REQUIRE(diagonal.courses[0].beds.size() == 1);
  CHECK(diagonal.courses[0].beds[0].along_m == doctest::Approx(15.0));
  CHECK(diagonal.crossings == 1);
  CHECK(diagonal.farther_along_than_wide == 0);
  // One across to two along: 32 m along it, which is more than its width, and across it too, in 32
  // steps of the root of 1.25.
  n.links[1] = walked({WorldPos{40, 0, 40}, WorldPos{200, 0, -40}}, 2e5f, 200);
  REQUIRE(points_in_river_bed(n.links[1]) == 33);
  const CoursesInBeds slanted = count_courses(layer, n, flow);
  CHECK(slanted.links == 1);
  CHECK(slanted.course_m == doctest::Approx(32.0 * std::sqrt(1.25)));
  REQUIRE(slanted.courses.size() == 1);
  REQUIRE(slanted.courses[0].beds.size() == 1);
  CHECK(slanted.courses[0].beds[0].along_m == doctest::Approx(32.0));
  CHECK(slanted.farther_along_than_wide == 1);
  CHECK(slanted.crossings == 1);

  // A river that turns back on itself 20 m over: its two limbs' beds, 12 m to the left of each,
  // overlap. A course straight across both is nearest one limb and then the other, 120 m on down
  // the river's line in one step of a metre: that step is counted as the metre the course went. It
  // comes in on the river's right and, past both limbs, leaves on its right: no crossing.
  n.links[0] =
      walked({WorldPos{0, 0, 0}, WorldPos{100, 0, 0}, WorldPos{100, 0, 20}, WorldPos{0, 0, 20}},
             1e8f, 100);
  give_bed(n.links[0], 12.0f, 5.0f);
  n.links[1] = walked({WorldPos{50, 0, -20}, WorldPos{50, 0, 40}}, 2e5f, 200);
  u32 held = 0;
  for (const ChannelPoint& p : n.links[1].line)
    held += (p.at.z > -5 && p.at.z < 12) || (p.at.z > 8 && p.at.z < 25) ? 1u : 0u;
  REQUIRE(held == 29);
  const CoursesInBeds both_limbs = count_courses(layer, n, flow);
  REQUIRE(both_limbs.courses.size() == 1);
  CHECK(both_limbs.course_m == 28.0);
  REQUIRE(both_limbs.courses[0].beds.size() == 1);
  CHECK(both_limbs.courses[0].beds[0].along_m == 1.0);
  CHECK(both_limbs.farther_along_than_wide == 0);
  CHECK(both_limbs.crossings == 0);
}

TEST_CASE("discharge: a course is found in a bed of any width at a bounded cost") {
  ChannelLayer layer;
  layer.name = "region";
  NetworkFlow flow;
  ChannelNetwork n;
  n.links.push_back(river());
  give_bed(n.links[0], 250.0f, 250.0f);
  // 40 m down to z = 240, a hundred along and 40 back: the bed's last ten metres, z = 249 to 240,
  // whose marks are the farthest from the river's own line. 9 + 100 + 9 m, points 31 to 149.
  n.links.push_back(brook(240, 280));
  REQUIRE(n.links[1].line.size() == 181);
  REQUIRE(n.links[1].line[30].at == WorldPos{30, 0, 250});
  REQUIRE(n.links[1].line[149].at == WorldPos{130, 0, 249});
  // On the 4 m lattice the cell is an eighth of the 250 m reach, 31.25 m, so the river's 200 m are
  // seven blocks of line, 32 m each and the last 8, and each is under the page's 400 marks. A cell
  // of the lattice's own 4 m would make fifty blocks of some 127 by 127 cells, 800,000 marks.
  n.spacing_mm = 4000;
  const u64 most_marks = 7 * 400;
  const CoursesInBeds found = count_courses(layer, n, flow);
  REQUIRE_MESSAGE(found.marks <= most_marks, found.marks);
  REQUIRE(found.marks > 0);
  CHECK(found.links == 1);
  CHECK(found.farther_along_than_wide == 0);
  CHECK(found.crossings == 0);
  REQUIRE(found.courses.size() == 1);
  const std::string said =
      "region link 1 runs 118.0 m inside the flood bed of region link 0, 100.0 m along it where "
      "the bed is 500.0 m wide, from (30.0, 249.0) to (130.0, 249.0)";
  CHECK(course_in_bed_text(found.courses[0]) == said);
  // With no lattice named, and with one coarser than that eighth.
  for (const i64 spacing_mm : {0, 40000}) {
    n.spacing_mm = spacing_mm;
    const CoursesInBeds again = count_courses(layer, n, flow);
    REQUIRE_MESSAGE(again.marks <= most_marks, again.marks);
    REQUIRE(again.courses.size() == 1);
    CHECK(course_in_bed_text(again.courses[0]) == said);
  }
  // The same on the river's other side, where z runs below zero.
  n.links[1] = brook(-240, -280);
  const CoursesInBeds right = count_courses(layer, n, flow);
  REQUIRE(right.courses.size() == 1);
  CHECK(right.course_m == 118.0);
  CHECK(right.courses[0].from == WorldPos{30, 0, -249});
}

TEST_CASE("discharge: a course beside a stream that runs at a slant is measured square to it") {
  ChannelLayer layer;
  layer.name = "region";
  NetworkFlow flow;
  ChannelNetwork n;
  // Four along x to three along z, 160 steps of (1, 0.75), 1.25 m each: 200 m, exact. The bed is
  // the river's of the cases above, 12 m to the left, which is (-0.6, 0.8), and 5 to the right.
  n.links.push_back(walked({WorldPos{0, 0, 0}, WorldPos{160, 0, 120}}, 1e8f, 100));
  give_bed(n.links[0], 12.0f, 5.0f);
  REQUIRE(n.links[0].line[1].at == WorldPos{1, 0, 0.75});
  // Beside it, from its 25th metre to its 175th, `left_m` to its left: 120 of the same steps, each
  // square to one of the river's own points. Five times that distance is 4 z - 3 x, exact.
  const auto beside = [&](f64 left_m) {
    const f64 x = -0.6 * left_m, z = 0.8 * left_m;
    ChannelLink link = walked({WorldPos{20, 0, 15}, WorldPos{140, 0, 105}}, 2e5f, 200);
    for (ChannelPoint& p : link.line) {
      p.at.x += std::round(2 * x) / 2;
      p.at.z += std::round(2 * z) / 2;
      REQUIRE(4 * p.at.z - 3 * p.at.x == 5 * left_m);
    }
    REQUIRE(link.line.size() == 121);
    return link;
  };
  // 10 m to the left is inside the 12 there and 2.5 to the right inside the 5: the whole 150 m,
  // begun and ended in the bed.
  for (const f64 left_m : {10.0, -2.5}) {
    n.links.resize(1);
    n.links.push_back(beside(left_m));
    const CoursesInBeds found = count_courses(layer, n, flow);
    REQUIRE(found.courses.size() == 1);
    CHECK(found.course_m == 150.0);
    REQUIRE(found.courses[0].beds.size() == 1);
    CHECK(found.courses[0].beds[0].along_m == 150.0);
    CHECK(found.courses[0].beds[0].bed_width_m == 17.0);
    CHECK(found.farther_along_than_wide == 1);
    CHECK(found.crossings == 0);
  }
  // 15 m to the left is past the bed, 5 to the right on its edge and 10 to the right past it.
  for (const f64 left_m : {15.0, -5.0, -10.0}) {
    n.links.resize(1);
    n.links.push_back(beside(left_m));
    CHECK(count_courses(layer, n, flow).courses.empty());
  }
  // Square across it at its hundredth metre, from 20 m to the right to 20 to the left in steps of
  // 1.25: 3.75 m on the right, where the fourth is the edge, and 11.25 on the left. 15 m, none of
  // them along it.
  n.links.resize(1);
  n.links.push_back(walked({WorldPos{92, 0, 44}, WorldPos{68, 0, 76}}, 2e5f, 200));
  REQUIRE(n.links[1].line[16].at == WorldPos{80, 0, 60});
  const CoursesInBeds across = count_courses(layer, n, flow);
  REQUIRE(across.courses.size() == 1);
  CHECK(across.course_m == 15.0);
  CHECK(across.courses[0].from == WorldPos{82.25, 0, 57});
  CHECK(across.courses[0].to == WorldPos{73.25, 0, 69});
  REQUIRE(across.courses[0].beds.size() == 1);
  CHECK(across.courses[0].beds[0].along_m == 0.0);
  CHECK(across.crossings == 1);
  CHECK(across.farther_along_than_wide == 0);
}

TEST_CASE("discharge: a course is counted in the bed of no stream that is not larger") {
  ChannelLayer layer;
  NetworkFlow flow;
  // The line that is counted above, in a bed whose stream carries less than it does, and as much.
  for (const f32 area : {2e8f, 1e8f}) {
    ChannelNetwork n;
    n.links.push_back(river());
    n.links.push_back(brook(6, 30, area));
    REQUIRE(points_in_river_bed(n.links[1]) == 111);
    const CoursesInBeds found = count_courses(layer, n, flow);
    REQUIRE(flow.links[1].discharge[0] >= flow.links[0].discharge[0]);
    CHECK(found.links == 0);
    CHECK(found.course_m == 0.0);
    CHECK(found.courses.empty());
  }
  // A stream alone is in no bed, its own included.
  ChannelNetwork alone;
  alone.links.push_back(river());
  REQUIRE(points_in_river_bed(alone.links[0]) == 201);
  CHECK(count_courses(layer, alone, flow).links == 0);
  // With no water in the year there is no larger one.
  ChannelNetwork n;
  n.links.push_back(river());
  n.links.push_back(brook(6, 30));
  CHECK(count_courses(layer, n, flow).links == 1);
  layer.flow.stage = 0.0f;
  CHECK(count_courses(layer, n, flow).links == 0);
  // The forked network of the cases above has no flood bed.
  layer.flow.stage = 1.0f;
  const ChannelNetwork forked = forked_network();
  std::string error;
  REQUIRE(network_flow(layer, forked, flow, error));
  for (const ChannelLink& link : forked.links)
    REQUIRE(link.flood_left.empty());
  CHECK(courses_in_beds(layer, forked, flow).links == 0);
}

TEST_CASE("discharge: a course inside two larger beds at once is counted once") {
  ChannelLayer layer;
  layer.name = "region";
  ChannelNetwork n;
  n.links.push_back(river());
  n.links.push_back(brook(6, 30));
  // A second stream along z = 20 with half the river's water and 15 m of bed each side: it holds
  // the whole of the brook, and neither of the two streams' lines is in the other's bed.
  n.links.push_back(walked({WorldPos{0, 0, 20}, WorldPos{200, 0, 20}}, 5e7f, 300));
  give_bed(n.links[2], 15.0f, 15.0f);
  REQUIRE(points_in_river_bed(n.links[1]) == 111);
  REQUIRE(points_in_river_bed(n.links[2]) == 0);
  for (const ChannelPoint& p : n.links[1].line)
    REQUIRE(std::fabs(p.at.z - 20) < 15);
  NetworkFlow flow;
  const CoursesInBeds found = count_courses(layer, n, flow);
  REQUIRE(flow.links[0].discharge[0] > flow.links[2].discharge[0]);
  REQUIRE(flow.links[2].discharge[0] > flow.links[1].discharge[0]);
  // The brook's whole line once, 24 + 100 + 24 m, and both beds named, the larger stream's first.
  CHECK(found.links == 1);
  CHECK(found.course_m == 148.0);
  REQUIRE(found.courses.size() == 1);
  REQUIRE(found.courses[0].beds.size() == 2);
  CHECK(found.farther_along_than_wide == 1);
  CHECK(found.crossings == 0);
  CHECK(course_in_bed_text(found.courses[0]) ==
        "region link 1 runs 148.0 m inside the flood beds of 2 larger links, from (30.0, 30.0) to "
        "(130.0, 30.0): region link 0, 100.0 m along it where the bed is 17.0 m wide; region link "
        "2, 100.0 m along it where the bed is 30.0 m wide");
}

TEST_CASE("discharge: a course down one larger bed and across another names both") {
  ChannelLayer layer;
  layer.name = "region";
  NetworkFlow flow;
  // The river and the second stream of the case above.
  ChannelNetwork n;
  n.links.push_back(river());
  n.links.push_back(brook(6, 30));
  n.links.push_back(walked({WorldPos{0, 0, 20}, WorldPos{200, 0, 20}}, 5e7f, 300));
  give_bed(n.links[2], 15.0f, 15.0f);
  // Down the second stream's bed and then straight across the river's: 14 m to z = 16, a hundred
  // along the second bed, 30 m wide, and 20 more to z = -4, the river's last metre inside. It only
  // crosses the river's bed, and the second bed, in which it begins, is why it goes farther along
  // than wide: both are named, each with its own.
  n.links[1] = walked(
      {WorldPos{30, 0, 30}, WorldPos{30, 0, 16}, WorldPos{130, 0, 16}, WorldPos{130, 0, -30}}, 2e5f,
      200);
  REQUIRE(points_in_river_bed(n.links[1]) == 16);
  const CoursesInBeds onward = count_courses(layer, n, flow);
  REQUIRE(onward.courses.size() == 1);
  CHECK(onward.course_m == 134.0);
  CHECK(onward.courses[0].to == WorldPos{130, 0, -4});
  CHECK(onward.crossings == 1);
  CHECK(onward.farther_along_than_wide == 1);
  REQUIRE(onward.courses[0].beds.size() == 2);
  const BedOfCourse& crossed = onward.courses[0].beds[0];
  CHECK(crossed.inside == "region link 0");
  CHECK(crossed.along_m == 0.0);
  CHECK(crossed.bed_width_m == 17.0);
  CHECK(crossed.crosses);
  CHECK_FALSE(crossed.farther_along_than_wide);
  const BedOfCourse& followed = onward.courses[0].beds[1];
  CHECK(followed.inside == "region link 2");
  CHECK(followed.along_m == 100.0);
  CHECK(followed.bed_width_m == 30.0);
  CHECK_FALSE(followed.crosses);
  CHECK(followed.farther_along_than_wide);
  const JsonValue printed = courses_in_beds_json(onward);
  REQUIRE(printed.find("list")->size() == 1);
  const JsonValue& rows = *(*printed.find("list"))[0].find("beds");
  REQUIRE(rows.size() == 2);
  CHECK(rows[0].find("inside")->as_string() == "region link 0");
  CHECK(rows[1].find("inside")->as_string() == "region link 2");
  CHECK(course_in_bed_text(onward.courses[0]) ==
        "region link 1 runs 134.0 m inside the flood beds of 2 larger links, from (30.0, 30.0) to "
        "(130.0, -4.0): region link 0, 0.0 m along it where the bed is 17.0 m wide, and crosses "
        "it; region link 2, 100.0 m along it where the bed is 30.0 m wide");

  // Straight across the second bed, z = 34 to 6, and ended in the river's, at z = 2: it crosses
  // the lesser of its two beds and not the greater, and is one crossing.
  n.links[1] = walked({WorldPos{100, 0, 40}, WorldPos{100, 0, 2}}, 2e5f, 200);
  REQUIRE(points_in_river_bed(n.links[1]) == 10);
  const CoursesInBeds ended = count_courses(layer, n, flow);
  REQUIRE(ended.courses.size() == 1);
  CHECK(ended.course_m == 32.0);
  CHECK(ended.crossings == 1);
  CHECK(ended.farther_along_than_wide == 0);
  REQUIRE(ended.courses[0].beds.size() == 2);
  CHECK_FALSE(ended.courses[0].beds[0].crosses);
  CHECK(ended.courses[0].beds[1].crosses);
}

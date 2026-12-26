// Tests for the support capability (ADR-0027; docs/subsystems/support.md, "Invariants"). Every
// case runs without a GPU. After every query the state is held to a linear recomputation
// (`State::check`); reference_tests.cpp holds the query to the rule evaluated over the whole graph.
#include "support_fixtures.h"

#include <domain/support/support.h>

#include <doctest/doctest.h>

#include <string_view>
#include <vector>

using namespace engine;
using namespace support_test;
using support::BuildStatus;
using support::Category;
using support::DamageStatus;
using support::ElementStatus;

namespace {

using Ids = std::vector<u32>;

struct Built {
  support::Graph graph;
  support::State state;
  support::Report report;
};

// Builds and resets; a sound object reports nothing as built.
void build(Built& b, const Object& o, const support::Settings& settings = {}) {
  const support::BuildResult r = b.graph.build(o.desc(), settings);
  REQUIRE(r.status == BuildStatus::built);
  b.state.reset(b.graph, b.report);
  REQUIRE(b.state.check(b.graph));
}

ElementStatus status(const Built& b, u32 id) { return b.state.element(b.graph, id).status; }

// The weight that reaches the ground is the weight of what stands: no newton is lost or made.
bool conserves(const Built& b) {
  u64 standing = 0;
  u64 grounded = 0;
  for (const support::Node& n : b.graph.nodes()) {
    const support::ElementState s = b.state.element(b.graph, n.id);
    if (s.status != ElementStatus::standing) continue;
    standing += support::weight_n(n.mass_kg);
    if ((n.flags & support::k_node_grounded) != 0) grounded += s.load_n;
  }
  return standing == grounded;
}

}  // namespace

TEST_CASE("support: the defaults are the stated choices") {
  // The constants' own values, held so that a change of one is seen. They are stated choices and
  // not published values: SOURCE-OWED (docs/experiments/support-strengths.md), until the library
  // they were transcribed in has had its licence read on its host's own page, and then its figures.
  // The choices are EN 338:2016's classes C16 and D30 as that library has them, the standard not
  // opened: compression perpendicular to the grain (not parallel, a post's), bending, both
  // characteristic, and the mean density (not the characteristic 310 and 530).
  const support::Strength soft = support::strength_of(Category::timber_softwood);
  CHECK(soft.bearing_kpa == 2200u);
  CHECK(soft.bending_kpa == 16000u);
  CHECK(soft.density_kg_m3 == 370u);
  const support::Strength hard = support::strength_of(Category::timber_hardwood);
  CHECK(hard.bearing_kpa == 5300u);
  CHECK(hard.bending_kpa == 30000u);
  CHECK(hard.density_kg_m3 == 640u);
  // No source read, no strength, off by default.
  const support::Settings settings;
  for (Category c : {Category::brick, Category::rubble_stone, Category::thatch, Category::tile}) {
    CHECK(support::strength_of(c).bearing_kpa == 0u);
    CHECK_FALSE(support::category_on(settings, c));
    CHECK(support::bearing_capacity_n(c, 100) == 0u);
  }
  CHECK(support::category_on(settings, Category::timber_softwood));
  CHECK(support::category_on(settings, Category::timber_hardwood));
  // The chosen 2,200 kPa over 100 cm^2 is 22 kN; the capacity saturates rather than wraps.
  CHECK(support::bearing_capacity_n(Category::timber_softwood, 100) == 22000u);
  CHECK(support::bearing_capacity_n(Category::timber_hardwood, 0xFFFFFFFFu) == 0xFFFFFFFFu);
  // 9.80665 N a kilogram, to the nearest newton.
  CHECK(support::weight_n(0) == 0u);
  CHECK(support::weight_n(1) == 10u);
  CHECK(support::weight_n(60) == 588u);
  CHECK(support::weight_n(1000) == 9807u);
  CHECK(support::weight_n(0xFFFFFFFFu) == 42119241024ull);
}

TEST_CASE("support: a post under a beam") {
  SUBCASE("one post: the beam is reported") {
    Object o;
    o.element(1, 40, true);
    o.element(10, 60);
    o.path(10, 1, 22000);
    Built b;
    build(b, o);
    CHECK(b.report.group_count() == 0u);
    CHECK(b.state.element(b.graph, 1).load_n == 392u + 588u);
    CHECK(b.state.destroy(b.graph, 1, b.report) == DamageStatus::applied);
    REQUIRE(b.report.group_count() == 1u);
    CHECK(ids(b.report.group(0)) == Ids{10});
    CHECK(status(b, 1) == ElementStatus::destroyed);
    CHECK(status(b, 10) == ElementStatus::fallen);
    CHECK(b.report.broken.empty());
    CHECK(b.state.check(b.graph));
  }
  SUBCASE("a second post: it is not") {
    Object o;
    o.element(1, 40, true);
    o.element(2, 40, true);
    o.element(10, 60);
    o.path(10, 1, 22000);
    o.path(10, 2, 22000);
    Built b;
    build(b, o);
    CHECK(b.state.element(b.graph, 1).load_n == 392u + 294u);
    CHECK(b.state.element(b.graph, 2).load_n == 392u + 294u);
    CHECK(b.state.destroy(b.graph, 1, b.report) == DamageStatus::applied);
    CHECK(b.report.group_count() == 0u);
    CHECK(b.report.elements.empty());
    CHECK(status(b, 10) == ElementStatus::standing);
    CHECK(b.state.element(b.graph, 2).load_n == 392u + 588u);
    CHECK(b.state.element(b.graph, 10).depth == 1u);
    CHECK(conserves(b));
    CHECK(b.state.check(b.graph));
  }
}

TEST_CASE("support: a chain is resolved in one query and a fixed order") {
  // A roof on two beams, each beam on two posts. A beam's bearing takes half the beam's load
  // and not all of it; a roof's takes the whole roof.
  Object o;
  for (u32 p = 1; p <= 4; ++p)
    o.element(p, 40, true);
  o.element(20, 100);
  o.element(21, 100);
  o.element(30, 1000);
  o.path(20, 1, 4000);
  o.path(20, 2, 4000);
  o.path(21, 3, 4000);
  o.path(21, 4, 4000);
  o.path(30, 20, 10000);
  o.path(30, 21, 10000);
  Built b;
  build(b, o);
  CHECK(b.report.group_count() == 0u);
  // 9807 N of roof: the odd newton to the first beam in id order.
  CHECK(b.state.element(b.graph, 20).load_n == 981u + 4904u);
  CHECK(b.state.element(b.graph, 21).load_n == 981u + 4903u);
  CHECK(conserves(b));

  // One post goes. Its beam's other bearing takes 5885 N and breaks; the beam falls; the roof
  // sits on the second beam alone, whose two bearings take 5394 N each and break together.
  CHECK(b.state.destroy(b.graph, 1, b.report) == DamageStatus::applied);
  CHECK(b.report.rounds == 3u);
  REQUIRE(b.report.broken.size() == 3u);
  CHECK(b.report.broken[0].from == 20u);
  CHECK(b.report.broken[0].to == 2u);
  CHECK(b.report.broken[1].from == 21u);
  CHECK(b.report.broken[1].to == 3u);
  CHECK(b.report.broken[2].from == 21u);
  CHECK(b.report.broken[2].to == 4u);
  // The roof still joins the two beams: one group, in id order.
  REQUIRE(b.report.group_count() == 1u);
  CHECK(ids(b.report.group(0)) == Ids{20, 21, 30});
  CHECK(b.state.capacity_left(b.graph, 20, 2) == 0u);
  CHECK(b.state.capacity_left(b.graph, 30, 20) == 10000u);
  CHECK(conserves(b));
  CHECK(b.state.check(b.graph));

  // The same damage on a fresh instance: the same answer and the same state.
  support::State again;
  support::Report report;
  again.reset(b.graph, report);
  CHECK(again.destroy(b.graph, 1, report) == DamageStatus::applied);
  CHECK(again.hash(b.graph) == b.state.hash(b.graph));
  CHECK(ids(report.group(0)) == Ids{20, 21, 30});
}

TEST_CASE("support: groups come in id order") {
  // Post 1 holds 50; post 2 holds 40, which holds 41.
  Object o;
  o.element(2, 40, true);
  o.element(1, 40, true);
  o.element(50, 10);
  o.element(41, 10);
  o.element(40, 10);
  o.path(50, 1, 1000);
  o.path(40, 2, 1000);
  o.path(41, 40, 1000);
  Built b;
  build(b, o);
  const u32 both[] = {2, 1};
  CHECK(b.state.destroy(b.graph, both, b.report) == DamageStatus::applied);
  REQUIRE(b.report.group_count() == 2u);
  CHECK(ids(b.report.group(0)) == Ids{40, 41});
  CHECK(ids(b.report.group(1)) == Ids{50});
  CHECK(b.state.check(b.graph));
}

TEST_CASE("support: elements holding only each other are unsupported") {
  SUBCASE("a ring on a post, when the post goes") {
    Object o;
    o.element(1, 40, true);
    o.element(10, 30);
    o.element(11, 30);
    o.path(10, 1, 5000);
    o.path(10, 11, 5000);
    o.path(11, 10, 5000);
    Built b;
    build(b, o);
    CHECK(b.report.group_count() == 0u);
    // 11 rests on 10 and not the other way round: 10 is the nearer the ground.
    CHECK(b.state.element(b.graph, 10).depth == 1u);
    CHECK(b.state.element(b.graph, 11).depth == 2u);
    CHECK(b.state.element(b.graph, 10).load_n == 294u + 294u);
    CHECK(b.state.element(b.graph, 11).load_n == 294u);
    CHECK(conserves(b));
    CHECK(b.state.destroy(b.graph, 1, b.report) == DamageStatus::applied);
    REQUIRE(b.report.group_count() == 1u);
    CHECK(ids(b.report.group(0)) == Ids{10, 11});
    CHECK(b.state.check(b.graph));
  }
  SUBCASE("a ring on nothing, as built") {
    Object o;
    o.element(1, 40, true);
    o.element(20, 30);
    o.element(21, 30);
    o.element(22, 30);
    o.path(20, 21, 5000);
    o.path(21, 22, 5000);
    o.path(22, 20, 5000);
    support::Graph graph;
    support::State state;
    support::Report as_built;
    REQUIRE(graph.build(o.desc(), {}).status == BuildStatus::built);
    state.reset(graph, as_built);
    REQUIRE(as_built.group_count() == 1u);
    CHECK(ids(as_built.group(0)) == Ids{20, 21, 22});
    CHECK(state.element(graph, 1).status == ElementStatus::standing);
    CHECK(state.check(graph));
  }
}

TEST_CASE("support: damage in one house visits none of its neighbour's elements") {
  u64 visits[2] = {0, 0};
  const u32 sizes[2] = {4, 64};
  for (u32 s = 0; s < 2; ++s) {
    Object o;
    for (u32 h = 0; h < sizes[s]; ++h)
      add_frame(o, h * 100);
    Built b;
    build(b, o);
    CHECK(b.report.group_count() == 0u);
    // Both posts under one plate of house 2: the plate falls, the rafters hold on the other.
    const u32 posts[] = {200, 201};
    CHECK(b.state.destroy(b.graph, posts, b.report) == DamageStatus::applied);
    REQUIRE(b.report.group_count() == 1u);
    CHECK(ids(b.report.group(0)) == Ids{204});
    CHECK(b.state.check(b.graph));
    visits[s] = b.report.visits;
    u32 in_house = 0;
    for (const support::Node& n : b.graph.nodes()) {
      const bool visited = b.state.visited(b.graph, n.id);
      if (n.id / 100 == 2) {
        in_house += visited ? 1u : 0u;
      } else {
        CHECK_FALSE(visited);
      }
    }
    CHECK(in_house > 0u);
    CHECK(in_house <= k_frame_elements);
  }
  // The cost is the house's, whatever the settlement's size.
  CHECK(visits[0] == visits[1]);
  CHECK(visits[0] > 0u);
  CHECK(visits[0] < 200u);
}

TEST_CASE("support: a query reads only what the damage can affect") {
  // One rafter of a frame: its battens lean on their other rafter. The posts under the plates
  // carry less, so they are read; nothing of the next frame is.
  Object o;
  add_frame(o, 0);
  add_frame(o, 100);
  Built b;
  build(b, o);
  CHECK(b.state.destroy(b.graph, 6, b.report) == DamageStatus::applied);
  CHECK(b.report.group_count() == 0u);
  CHECK(b.report.rounds == 1u);
  CHECK(b.state.visited(b.graph, 10));
  CHECK(b.state.visited(b.graph, 4));
  CHECK(b.state.visited(b.graph, 0));
  for (u32 id = 100; id < 100 + k_frame_elements; ++id)
    CHECK_FALSE(b.state.visited(b.graph, id));
  CHECK(conserves(b));
  CHECK(b.state.check(b.graph));
}

TEST_CASE("support: Indestructible, a category off and the global switch give no graph") {
  Object o;
  add_frame(o, 0);
  support::Graph graph;
  support::State state;
  support::Report report;

  const auto expect_nothing = [&](BuildStatus expected) {
    CHECK(graph.empty());
    CHECK(graph.element_count() == 0u);
    CHECK(graph.path_count() == 0u);
    CHECK(graph.bytes() == 0u);
    state.reset(graph, report);
    CHECK(state.bytes() == 0u);
    CHECK(state.destroy(graph, 0, report) == DamageStatus::no_graph);
    CHECK(state.weaken(graph, 0, 1, report) == DamageStatus::no_graph);
    CHECK(report.visits == 0u);
    CHECK(report.group_count() == 0u);
    CHECK_FALSE(support::is_refusal(expected));
  };

  SUBCASE("the global switch") {
    support::Settings settings;
    settings.enabled = false;
    CHECK(graph.build(o.desc(), settings).status == BuildStatus::switched_off);
    expect_nothing(BuildStatus::switched_off);
  }
  SUBCASE("the object's flag") {
    o.indestructible = true;
    CHECK(graph.build(o.desc(), {}).status == BuildStatus::indestructible);
    expect_nothing(BuildStatus::indestructible);
  }
  SUBCASE("every element's flag") {
    for (support::ElementDesc& e : o.elements)
      e.tag.indestructible = true;
    CHECK(graph.build(o.desc(), {}).status == BuildStatus::indestructible);
    expect_nothing(BuildStatus::indestructible);
  }
  SUBCASE("the category's override") {
    support::Settings settings;
    settings.force_off = 1u << static_cast<u32>(Category::timber_softwood);
    CHECK(graph.build(o.desc(), settings).status == BuildStatus::category_off);
    expect_nothing(BuildStatus::category_off);
    // Off wins over on.
    settings.force_on = settings.force_off;
    CHECK(graph.build(o.desc(), settings).status == BuildStatus::category_off);
  }
  SUBCASE("a category with no recorded strength") {
    for (support::ElementDesc& e : o.elements)
      e.tag.category = Category::rubble_stone;
    CHECK(graph.build(o.desc(), {}).status == BuildStatus::category_off);
    expect_nothing(BuildStatus::category_off);
    // The override the other way: the capacities are the caller's own.
    support::Settings settings;
    settings.force_on = 1u << static_cast<u32>(Category::rubble_stone);
    CHECK(graph.build(o.desc(), settings).status == BuildStatus::built);
    CHECK(graph.element_count() == k_frame_elements);
    CHECK(graph.bytes() > 0u);
  }
  SUBCASE("no tagged element") {
    Object none;
    CHECK(graph.build(none.desc(), {}).status == BuildStatus::no_elements);
    expect_nothing(BuildStatus::no_elements);
  }
  SUBCASE("a graph that was built is released by a build that is off") {
    CHECK(graph.build(o.desc(), {}).status == BuildStatus::built);
    state.reset(graph, report);
    CHECK(state.bytes() > 0u);
    support::Settings settings;
    settings.enabled = false;
    CHECK(graph.build(o.desc(), settings).status == BuildStatus::switched_off);
    expect_nothing(BuildStatus::switched_off);
  }
}

TEST_CASE("support: an element that cannot fail holds what rests on it as the ground does") {
  // A timber beam on two brick walls, which stand on a stone footing. Brick and stone are off
  // by default: the walls are never damaged, and what the description says they rest on is not
  // read.
  Object o;
  o.element(1, 5000, true, Category::rubble_stone);
  o.element(2, 2000, false, Category::brick);
  o.element(3, 2000, false, Category::brick);
  o.element(4, 200, false, Category::timber_hardwood, true);
  o.element(10, 80);
  o.path(2, 1, 100000);
  o.path(3, 1, 100000);
  o.path(4, 2, 100000);
  o.path(10, 2, 9000);
  o.path(10, 3, 9000);
  o.path(10, 4, 9000);
  Built b;
  build(b, o);
  CHECK(b.graph.element_count() == 5u);
  CHECK(b.graph.path_count() == 3u);
  CHECK(b.state.destroy(b.graph, 2, b.report) == DamageStatus::fixed);
  CHECK(b.state.destroy(b.graph, 4, b.report) == DamageStatus::fixed);
  CHECK(b.state.weaken(b.graph, 1, 10, b.report) == DamageStatus::fixed);
  CHECK(b.report.visits == 0u);
  CHECK(b.state.element(b.graph, 10).depth == 1u);
  CHECK(b.state.destroy(b.graph, 10, b.report) == DamageStatus::applied);
  CHECK(b.report.group_count() == 0u);
  CHECK(b.state.destroy(b.graph, 10, b.report) == DamageStatus::gone);
  CHECK(b.state.destroy(b.graph, 99, b.report) == DamageStatus::unknown_element);
  CHECK(b.state.check(b.graph));
}

TEST_CASE("support: weakening takes capacity and brings down what the rest cannot carry") {
  Object o;
  o.element(1, 40, true);
  o.element(2, 40, true);
  o.element(10, 600);
  o.path(10, 1, 4000);
  o.path(10, 2, 4000);
  Built b;
  build(b, o);
  // 5884 N on two bearings of 4000 N: 2942 N each.
  CHECK(b.state.weaken(b.graph, 1, 500, b.report) == DamageStatus::applied);
  CHECK(b.report.group_count() == 0u);
  CHECK(b.report.broken.empty());
  CHECK(b.state.capacity_left(b.graph, 10, 1) == 3500u);
  CHECK(b.state.check(b.graph));
  // 2900 N left under 2942 N: it breaks, and the other cannot take the whole.
  CHECK(b.state.weaken(b.graph, 1, 600, b.report) == DamageStatus::applied);
  CHECK(b.report.rounds == 3u);
  REQUIRE(b.report.broken.size() == 2u);
  CHECK(b.report.broken[0].to == 1u);
  CHECK(b.report.broken[1].to == 2u);
  REQUIRE(b.report.group_count() == 1u);
  CHECK(ids(b.report.group(0)) == Ids{10});
  CHECK(b.state.check(b.graph));
  // A loss past what is left leaves nothing, not a wrapped number.
  CHECK(b.state.weaken(b.graph, 2, 0xFFFFFFFFu, b.report) == DamageStatus::applied);
  CHECK(b.state.capacity_left(b.graph, 10, 2) == 0u);
}

TEST_CASE("support: the order of damages, where it matters and where it does not") {
  SUBCASE("no path breaks: the state is the set of what was destroyed") {
    Object o;
    add_frame(o, 0);
    add_frame(o, 100);
    Built a;
    Built b;
    Built c;
    build(a, o);
    build(b, o);
    build(c, o);
    const u32 damages[] = {6, 104, 8, 100, 12};
    for (u32 i = 0; i < 5; ++i) {
      CHECK(a.state.destroy(a.graph, damages[i], a.report) == DamageStatus::applied);
      CHECK(a.report.broken.empty());
      CHECK(b.state.destroy(b.graph, damages[4 - i], b.report) == DamageStatus::applied);
      CHECK(b.report.broken.empty());
    }
    CHECK(c.state.destroy(c.graph, damages, c.report) == DamageStatus::applied);
    CHECK(a.state.hash(a.graph) == b.state.hash(b.graph));
    CHECK(a.state.hash(a.graph) == c.state.hash(c.graph));
    CHECK(a.state.check(a.graph));
    CHECK(status(a, 13) == ElementStatus::standing);
  }
  SUBCASE("a path breaks in one order and not in the other: the states differ") {
    // A load on a beam on two posts; a bearing takes half of beam and load, or the beam alone.
    Object o;
    o.element(1, 40, true);
    o.element(2, 40, true);
    o.element(10, 100);
    o.element(20, 500);
    o.path(10, 1, 4000);
    o.path(10, 2, 4000);
    o.path(20, 10, 10000);
    Built load_first;
    Built post_first;
    Built at_once;
    build(load_first, o);
    build(post_first, o);
    build(at_once, o);
    // The load goes, then a post: the beam alone is 981 N on one bearing.
    CHECK(load_first.state.destroy(load_first.graph, 20, load_first.report) ==
          DamageStatus::applied);
    CHECK(load_first.state.destroy(load_first.graph, 1, load_first.report) ==
          DamageStatus::applied);
    CHECK(status(load_first, 10) == ElementStatus::standing);
    // The post goes while the load is on: 5884 N on one bearing, and both come down.
    CHECK(post_first.state.destroy(post_first.graph, 1, post_first.report) ==
          DamageStatus::applied);
    REQUIRE(post_first.report.group_count() == 1u);
    CHECK(ids(post_first.report.group(0)) == Ids{10, 20});
    CHECK(post_first.state.destroy(post_first.graph, 20, post_first.report) == DamageStatus::gone);
    CHECK(status(post_first, 10) == ElementStatus::fallen);
    CHECK(load_first.state.hash(load_first.graph) != post_first.state.hash(post_first.graph));
    // In the same instant the load is gone before any share is dealt.
    const u32 both[] = {1, 20};
    CHECK(at_once.state.destroy(at_once.graph, both, at_once.report) == DamageStatus::applied);
    CHECK(at_once.state.hash(at_once.graph) == load_first.state.hash(load_first.graph));
  }
}

TEST_CASE("support: malformed input is refused and leaves no graph") {
  support::Graph graph;
  const auto refused = [&](const Object& o, BuildStatus expected, u32 index) {
    const support::BuildResult r = graph.build(o.desc(), {});
    CHECK(r.status == expected);
    CHECK(r.index == index);
    CHECK(support::is_refusal(r.status));
    CHECK(graph.empty());
    CHECK(graph.bytes() == 0u);
  };
  Object base;
  base.element(1, 40, true);
  base.element(10, 60);
  base.path(10, 1, 1000);
  CHECK(graph.build(base.desc(), {}).status == BuildStatus::built);

  SUBCASE("an edge to nothing") {
    Object o = base;
    o.path(10, 7, 1000);
    refused(o, BuildStatus::path_to_nothing, 1);
    Object from = base;
    from.path(7, 1, 1000);
    refused(from, BuildStatus::path_to_nothing, 1);
  }
  SUBCASE("a capacity below zero") {
    Object o = base;
    o.element(11, 60);
    o.path(11, 1, -1);
    refused(o, BuildStatus::negative_capacity, 1);
  }
  SUBCASE("a capacity past what a path records") {
    Object o = base;
    o.element(11, 60);
    o.path(11, 1, 0x100000000ll);
    refused(o, BuildStatus::capacity_too_large, 1);
  }
  SUBCASE("no grounded element") {
    Object o;
    o.element(10, 60);
    o.element(11, 60);
    o.path(10, 11, 1000);
    refused(o, BuildStatus::no_ground, 0);
  }
  SUBCASE("two elements with one id") {
    Object o = base;
    o.element(10, 5);
    refused(o, BuildStatus::duplicate_element, 2);
  }
  SUBCASE("a path from an element to itself") {
    Object o = base;
    o.path(10, 10, 1000);
    refused(o, BuildStatus::path_to_itself, 1);
  }
  SUBCASE("the same path twice") {
    Object o = base;
    o.path(10, 1, 500);
    refused(o, BuildStatus::duplicate_path, 1);
  }
  SUBCASE("a grounded element resting on another") {
    Object o = base;
    o.element(2, 40, true);
    o.path(1, 2, 1000);
    refused(o, BuildStatus::grounded_has_support, 1);
  }
  SUBCASE("a path of no capacity is a path that holds nothing, not a refusal") {
    Object o = base;
    o.element(11, 60);
    o.path(11, 1, 0);
    support::State state;
    support::Report as_built;
    REQUIRE(graph.build(o.desc(), {}).status == BuildStatus::built);
    state.reset(graph, as_built);
    REQUIRE(as_built.group_count() == 1u);
    CHECK(ids(as_built.group(0)) == Ids{11});
  }
}

TEST_CASE("support: a graph does not depend on the order it was described in") {
  Object o;
  add_frame(o, 0);
  Object reversed;
  for (usize i = o.elements.size(); i-- > 0;)
    reversed.elements.push_back(o.elements[i]);
  for (usize i = o.paths.size(); i-- > 0;)
    reversed.paths.push_back(o.paths[i]);
  support::Graph a;
  support::Graph b;
  REQUIRE(a.build(o.desc(), {}).status == BuildStatus::built);
  REQUIRE(b.build(reversed.desc(), {}).status == BuildStatus::built);
  CHECK(a.hash() == b.hash());
  CHECK(a.element_count() == k_frame_elements);
  CHECK(a.path_count() == 21u);
  // Three flat arrays: an element 24 bytes (and one past the end), a path 12 and 4.
  CHECK(a.bytes() == (k_frame_elements + 1) * 24u + 21u * 16u);
}

TEST_CASE("support: a pinned hash over a seeded frame") {
  // Eight frames whose bearings a seed sizes between 5 and 20 cm^2, so some carry their frame
  // and some do not; then forty seeded damages. The numbers were taken on Clang and repeated on
  // GCC, and are owed from MSVC, where they should be the same: nothing here is a float, and
  // nothing depends on a container's order. The bearings take their capacity from the softwood
  // default, which is SOURCE-OWED: if that value changes, these numbers are taken again.
  Rng rng{46};
  Object o;
  for (u32 h = 0; h < 8; ++h)
    add_frame(o, h * 100, 5 + rng.below(16));
  support::Graph graph;
  support::State state;
  support::Report report;
  REQUIRE(graph.build(o.desc(), {}).status == BuildStatus::built);
  state.reset(graph, report);
  REQUIRE(state.check(graph));
  u64 fallen = report.elements.size();
  u64 broken = report.broken.size();
  const u64 as_built = state.hash(graph);
  for (u32 i = 0; i < 40; ++i) {
    // One draw a statement: the order of an expression's operands is the compiler's to choose.
    const u32 house = rng.below(8);
    const u32 id = house * 100 + rng.below(k_frame_elements);
    if (rng.below(3) == 0) {
      state.weaken(graph, id, 200 + rng.below(4000), report);
    } else {
      state.destroy(graph, id, report);
    }
    fallen += report.elements.size();
    broken += report.broken.size();
    REQUIRE(state.check(graph));
  }
  CHECK(graph.hash() == 17578836910410621124ull);
  CHECK(as_built == 8920168114235555372ull);
  CHECK(state.hash(graph) == 16711100552542184652ull);
  CHECK(fallen == 40u);
  CHECK(broken == 13u);
}

TEST_CASE("support declares a determinism stance and its tiers") {
  CHECK(std::string_view{support::k_determinism} == "hashed");
  // The query runs at every tier, and the same way (docs/subsystems/support.md, "LOD policy").
  CHECK(support::k_lod_tiers == 0b1111u);
}

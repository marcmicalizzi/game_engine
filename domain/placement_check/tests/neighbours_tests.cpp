// The check's search for neighbours (docs/subsystems/placement_check.md, "The search for
// neighbours"; roadmap G319): the pairs of the sort it took the place of, item for item, over
// generated placements, and a cost that grows as the boxes do where the sort's grew as their pairs.
#include "../src/neighbours.h"
#include "axis_sweep.h"
#include "neighbour_scenes.h"

#include <core/containers/vector.h>
#include <domain/placement_check/placement_check.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <string>
#include <utility>

using namespace engine;
using namespace engine::placement_check;

namespace {

struct Shape {
  const char* name;
  Vector<PlacedBox> (*make)(u32 count, u32 seed);
  bool any_meet;
};

const Shape all_shapes[] = {
    {"square_scatter", &scenes::square_scatter, false},
    {"beams", &scenes::beams, false},
    {"tall_column", &scenes::tall_column, false},
    {"crowd", &scenes::crowd, false},
    {"crossed_beams", &scenes::crossed_beams, false},
    {"woven_beams", &scenes::woven_beams, false},
    {"meeting_beams", &scenes::meeting_beams, true},
    {"heap", &scenes::heap, true},
    {"on_whole_metres", &scenes::on_whole_metres, true},
    {"misscaled", &scenes::misscaled, true},
};

// Pairs as one number each, the smaller of the two in its upper half. In order, a pair met twice is
// there twice.
struct Found {
  Vector<u64> pairs;
  void operator()(u32 a, u32 b) {
    pairs.push_back((static_cast<u64>(std::min(a, b)) << 32) | std::max(a, b));
  }
  void put_in_order() { std::sort(pairs.begin(), pairs.end()); }
};

bool same_pairs(const Found& a, const Found& b) {
  return a.pairs.size() == b.pairs.size() &&
         std::equal(a.pairs.begin(), a.pairs.end(), b.pairs.begin());
}

NeighbourCost search(Vector<UprightBounds> bounds, Found& out) {
  const NeighbourCost cost = meeting_pairs(bounds.begin(), bounds.end(), out);
  out.put_in_order();
  return cost;
}

NeighbourCost sort_along_one_axis(Vector<UprightBounds> bounds, Found& out) {
  const NeighbourCost cost = reference::axis_sweep(bounds, out);
  out.put_in_order();
  return cost;
}

// Each with each: the rule itself.
void each_with_each(const Vector<UprightBounds>& bounds, Found& out) {
  for (u32 i = 0; i < bounds.size(); ++i) {
    for (u32 j = i + 1; j < bounds.size(); ++j) {
      if (meet(bounds[i], bounds[j])) out(bounds[i].solid, bounds[j].solid);
    }
  }
  out.put_in_order();
}

void shuffle(Vector<UprightBounds>& bounds, u32 seed) {
  for (u32 i = bounds.size(); i > 1; --i)
    std::swap(bounds[i - 1u], bounds[scenes::mix(seed + i) % i]);
}

}  // namespace

TEST_CASE("placement_check: the search finds the pairs the sort along one axis found") {
  for (const Shape& shape : all_shapes) {
    CAPTURE(std::string(shape.name));
    for (const u32 seed : {1u, 70001u, 140001u, 210001u}) {
      CAPTURE(seed);
      for (const f64 float_m : {0.0, 0.05}) {
        CAPTURE(float_m);
        const Vector<UprightBounds> bounds = scenes::upright_bounds(shape.make(800, seed), float_m);
        Found ruled, sorted, searched;
        each_with_each(bounds, ruled);
        const NeighbourCost before = sort_along_one_axis(bounds, sorted);
        const NeighbourCost now = search(bounds, searched);
        CHECK(ruled.pairs.empty() != shape.any_meet);
        CHECK(same_pairs(ruled, sorted));
        CHECK(same_pairs(ruled, searched));
        CHECK(now.met == before.met);
        CHECK(now.met == ruled.pairs.size());
        CHECK(now.swept >= now.met);
      }
    }
  }
}

TEST_CASE("placement_check: long beams that cross are met, every pair of them") {
  // Three kinds of 16 x 16 beams. Two kinds share one axis neither lies along: 16 planes of it,
  // each with 16 beams of the one across 16 of the other. For three pairs of kinds, 3 x 16^3.
  constexpr u32 side = 16;
  constexpr u32 count = 3u * side * side;
  constexpr u64 crossings = 3u * side * side * side;
  static_assert(count == 768u && crossings == 12288u);
  for (const f64 float_m : {0.0, 0.05}) {
    CAPTURE(float_m);
    const Vector<UprightBounds> bounds =
        scenes::upright_bounds(scenes::meeting_beams(count, 1), float_m);
    Found ruled, sorted, searched;
    each_with_each(bounds, ruled);
    sort_along_one_axis(bounds, sorted);
    const NeighbourCost cost = search(bounds, searched);
    CHECK(ruled.pairs.size() == crossings);
    CHECK(sorted.pairs.size() == crossings);
    CHECK(searched.pairs.size() == crossings);
    CHECK(cost.met == crossings);
    CHECK(same_pairs(ruled, sorted));
    CHECK(same_pairs(ruled, searched));
  }
}

TEST_CASE("placement_check: the search is right about a few boxes and about none") {
  // Up to past twice what is compared each with each, where the first cuts come.
  for (const Shape& shape : all_shapes) {
    CAPTURE(std::string(shape.name));
    for (u32 count = 0; count <= 40; ++count) {
      CAPTURE(count);
      const Vector<UprightBounds> bounds = scenes::upright_bounds(shape.make(count, count), 0.05);
      Found ruled, searched;
      each_with_each(bounds, ruled);
      search(bounds, searched);
      CHECK(same_pairs(ruled, searched));
    }
  }
}

TEST_CASE("placement_check: boxes all in one place, and all through one, are every pair once") {
  constexpr u32 count = 100;
  constexpr u64 every_pair = 4950;
  Vector<UprightBounds> bounds;
  SUBCASE("in one place") {
    for (u32 n = 0; n < count; ++n)
      bounds.push_back(UprightBounds{{1.0, 2.0, 3.0}, {2.0, 3.0, 4.0}, n});
  }
  SUBCASE("with no size at one point") {
    for (u32 n = 0; n < count; ++n)
      bounds.push_back(UprightBounds{{1.0, 2.0, 3.0}, {1.0, 2.0, 3.0}, n});
  }
  SUBCASE("each within the last") {
    for (u32 n = 0; n < count; ++n) {
      const f64 reach = static_cast<f64>(count - n);
      bounds.push_back(UprightBounds{{-reach, -reach, -reach}, {reach, reach, reach}, n});
    }
  }
  Found searched;
  const NeighbourCost cost = search(bounds, searched);
  CHECK(cost.met == every_pair);
  CHECK(searched.pairs.size() == every_pair);
  // No pair twice.
  CHECK(std::adjacent_find(searched.pairs.begin(), searched.pairs.end()) == searched.pairs.end());
}

TEST_CASE("placement_check: the search costs the same whatever order the boxes came in") {
  for (const Shape& shape : all_shapes) {
    CAPTURE(std::string(shape.name));
    Vector<UprightBounds> bounds = scenes::upright_bounds(shape.make(1200, 1), 0.05);
    Found first_found;
    const NeighbourCost first = search(bounds, first_found);
    for (u32 round = 0; round < 3; ++round) {
      CAPTURE(round);
      shuffle(bounds, 5000u * (round + 1u));
      Found again_found;
      const NeighbourCost again = search(bounds, again_found);
      CHECK(again.swept == first.swept);
      CHECK(again.met == first.met);
      CHECK(same_pairs(first_found, again_found));
    }
  }
}

TEST_CASE("placement_check: the search's cost grows as the boxes where none meet") {
  // Thirty-two pairs a box is no count of a case but room over what the cuts leave, some eight a
  // box in the last sets alone: at the larger size every pair is 4,096 a box.
  for (const Shape& shape : all_shapes) {
    if (shape.any_meet) continue;
    CAPTURE(std::string(shape.name));
    for (const u32 count : {1024u, 8192u}) {
      CAPTURE(count);
      Found searched;
      const NeighbourCost cost =
          search(scenes::upright_bounds(shape.make(count, 1), 0.05), searched);
      CAPTURE(cost.swept);
      CHECK(cost.met == 0u);
      CHECK(cost.swept <= 32u * static_cast<u64>(count));
    }
  }
  // The premise: these three are the shapes the sort compared a good part of every pair of, half of
  // N squared, a quarter and a twelfth.
  constexpr u32 count = 4096;
  for (const auto make : {&scenes::beams, &scenes::tall_column, &scenes::crowd}) {
    Found sorted;
    const NeighbourCost cost =
        sort_along_one_axis(scenes::upright_bounds(make(count, 1), 0.05), sorted);
    CHECK(cost.met == 0u);
    CHECK(cost.swept > static_cast<u64>(count) * count / 16u);
  }
}

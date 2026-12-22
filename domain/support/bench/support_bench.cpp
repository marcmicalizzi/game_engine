// Micro-benchmarks for the support capability (docs/plan/11-performance-principles.md §11.8).
//
// support.damage and support.probe: one damage query in one house of a settlement of N houses
// (the argument), each a timber frame of 14 elements and 21 paths, all in one graph. The cost
// must not grow with N: the query reads the damaged house and nothing else
// (docs/subsystems/support.md, "The query"); what does grow with N is the memory the houses are
// spread over, since each iteration takes the next house.
//
// support.build and support.reset: a settlement's graph from its description, and an instance's
// first settle, the one pass over the whole graph. Items are elements.
#include <domain/support/support.h>
#include <foundation/bench/bench.h>

#include <vector>

using namespace engine;

namespace {

struct Settlement {
  std::vector<support::ElementDesc> elements;
  std::vector<support::PathDesc> paths;

  void element(u32 id, u32 mass_kg, bool grounded) {
    support::ElementDesc e;
    e.id = id;
    e.tag.mass_kg = mass_kg;
    e.tag.grounded = grounded;
    elements.push_back(e);
  }

  // The tests' frame: four posts, two plates, four rafters, three battens, a covering. Every
  // capacity is a bearing's, compression perpendicular to the grain of the member on top.
  void frame(u32 base) {
    const i64 cap = support::bearing_capacity_n(support::Category::timber_softwood, 100);
    for (u32 i = 0; i < 4; ++i)
      element(base + i, 40, true);
    element(base + 4, 60, false);
    element(base + 5, 60, false);
    paths.push_back({base + 4, base + 0, cap});
    paths.push_back({base + 4, base + 1, cap});
    paths.push_back({base + 5, base + 2, cap});
    paths.push_back({base + 5, base + 3, cap});
    for (u32 i = 0; i < 4; ++i) {
      element(base + 6 + i, 25, false);
      paths.push_back({base + 6 + i, base + 4, cap});
      paths.push_back({base + 6 + i, base + 5, cap});
    }
    for (u32 i = 0; i < 3; ++i) {
      element(base + 10 + i, 10, false);
      paths.push_back({base + 10 + i, base + 6 + i, cap});
      paths.push_back({base + 10 + i, base + 7 + i, cap});
    }
    element(base + 13, 300, false);
    for (u32 i = 0; i < 3; ++i)
      paths.push_back({base + 13, base + 10 + i, cap});
  }

  explicit Settlement(u32 houses) {
    for (u32 h = 0; h < houses; ++h)
      frame(h * 16);
  }

  support::ObjectDesc desc() const {
    support::ObjectDesc d;
    d.elements = elements;
    d.paths = paths;
    return d;
  }
};

}  // namespace

ENGINE_BENCH_ARGS(support_damage, "support.damage", 1, 64, 4096) {
  const u32 houses = static_cast<u32>(state.arg());
  const Settlement settlement(houses);
  support::Graph graph;
  graph.build(settlement.desc(), {});
  support::State settled;
  support::Report report;
  settled.reset(graph, report);
  support::State instance = settled;
  // Both posts under one plate of a house: the plate falls, the roof holds on the other plate.
  // Each iteration damages the next house, so nothing is put back until every house has been
  // hit once, and that copy is outside the timing.
  u32 house = 0;
  u64 visits = 0;
  while (state.keep_running()) {
    const u32 posts[] = {house * 16, house * 16 + 1};
    instance.destroy(graph, posts, report);
    visits += report.visits;
    bench::keep(report.elements.size());
    if (++house == houses) {
      state.pause_timing();
      instance = settled;
      house = 0;
      state.resume_timing();
    }
  }
  bench::keep(visits);
  state.set_items(1);
}

// A damage that brings nothing down: every bearing of one rafter loses no capacity, so the
// query reads what the rafter can affect and changes nothing. No state is put back.
ENGINE_BENCH_ARGS(support_probe, "support.probe", 1, 64, 4096) {
  const u32 houses = static_cast<u32>(state.arg());
  const Settlement settlement(houses);
  support::Graph graph;
  graph.build(settlement.desc(), {});
  support::State instance;
  support::Report report;
  instance.reset(graph, report);
  u32 house = 0;
  while (state.keep_running()) {
    instance.weaken(graph, house * 16 + 7, 0, report);
    bench::keep(report.visits);
    house = house + 1 == houses ? 0 : house + 1;
  }
  state.set_items(1);
}

ENGINE_BENCH_ARGS(support_build, "support.build", 1, 64, 4096) {
  const u32 houses = static_cast<u32>(state.arg());
  const Settlement settlement(houses);
  support::Graph graph;
  while (state.keep_running()) {
    bench::keep(graph.build(settlement.desc(), {}).status);
  }
  state.set_items(graph.element_count());
}

ENGINE_BENCH_ARGS(support_reset, "support.reset", 1, 64, 4096) {
  const u32 houses = static_cast<u32>(state.arg());
  const Settlement settlement(houses);
  support::Graph graph;
  graph.build(settlement.desc(), {});
  support::State instance;
  support::Report report;
  while (state.keep_running()) {
    instance.reset(graph, report);
    bench::keep(report.rounds);
  }
  state.set_items(graph.element_count());
}

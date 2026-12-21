// The query against the rule (docs/subsystems/support.md, "The rule"): the same rule evaluated
// over the whole graph every round, with nothing kept between rounds and nothing local, on
// seeded random graphs with rings in them. The query must end in the same state and report the
// same groups and the same broken paths, damage after damage.
#include "support_fixtures.h"

#include <domain/support/support.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <vector>

using namespace engine;
using namespace support_test;
using support::ElementStatus;

namespace {

struct Reference {
  const support::Graph* graph = nullptr;
  std::vector<ElementStatus> status;
  std::vector<u32> capacity;
  std::vector<u32> depth;
  std::vector<u64> load;
  // The last settle's answer.
  std::vector<std::vector<u32>> groups;
  std::vector<support::BrokenPath> broken;
  u32 rounds = 0;

  bool standing(u32 n) const { return status[n] == ElementStatus::standing; }
  bool grounded(u32 n) const { return (graph->nodes()[n].flags & support::k_node_grounded) != 0; }
  bool bears(u32 n, u32 e) const {
    const u32 m = graph->edges()[e].to;
    if (capacity[e] == 0 || !standing(m)) return false;
    return graph->nodes()[m].ring != graph->nodes()[n].ring || depth[m] < depth[n];
  }

  void reset(const support::Graph& g) {
    graph = &g;
    const u32 count = g.element_count();
    status.assign(count, ElementStatus::standing);
    depth.assign(count, support::k_none);
    load.assign(count, 0);
    capacity.clear();
    for (const support::Edge& e : g.edges())
      capacity.push_back(e.capacity_n);
    settle();
  }

  void settle() {
    const u32 count = graph->element_count();
    const auto edges = graph->edges();
    const auto nodes = graph->nodes();
    std::vector<u32> fell;
    groups.clear();
    broken.clear();
    rounds = 0;
    for (;;) {
      ++rounds;
      // Depths: fixed-point relaxation, the slow and obvious way.
      for (u32 n = 0; n < count; ++n) {
        depth[n] = standing(n) && grounded(n) ? 0u : support::k_none;
      }
      for (bool changed = true; changed;) {
        changed = false;
        for (u32 e = 0; e < edges.size(); ++e) {
          const u32 p = edges[e].from;
          const u32 m = edges[e].to;
          if (capacity[e] == 0 || !standing(p) || !standing(m)) continue;
          if (depth[m] == support::k_none || depth[p] <= depth[m] + 1) continue;
          depth[p] = depth[m] + 1;
          changed = true;
        }
      }
      for (u32 n = 0; n < count; ++n) {
        if (standing(n) && depth[n] == support::k_none) {
          status[n] = ElementStatus::fallen;
          fell.push_back(n);
        }
      }
      // Loads, from the top.
      std::vector<u32> order;
      for (u32 n = 0; n < count; ++n) {
        load[n] = standing(n) ? support::weight_n(nodes[n].mass_kg) : 0u;
        if (standing(n)) order.push_back(n);
      }
      std::sort(order.begin(), order.end(), [&](u32 a, u32 b) {
        if (nodes[a].ring != nodes[b].ring) return nodes[a].ring > nodes[b].ring;
        if (depth[a] != depth[b]) return depth[a] > depth[b];
        return a < b;
      });
      std::vector<u32> breaking;
      for (u32 p : order) {
        if (grounded(p)) continue;
        std::vector<u32> bearers;
        for (u32 e = nodes[p].first_support; e < nodes[p].first_support + graph->supports(p).size();
             ++e) {
          if (bears(p, e)) bearers.push_back(e);
        }
        REQUIRE(!bearers.empty());
        const u64 each = load[p] / bearers.size();
        const u64 odd = load[p] % bearers.size();
        for (u32 j = 0; j < bearers.size(); ++j) {
          const u64 share = each + (j < odd ? 1u : 0u);
          load[edges[bearers[j]].to] += share;
          if (share > capacity[bearers[j]]) breaking.push_back(bearers[j]);
        }
      }
      if (breaking.empty()) break;
      std::sort(breaking.begin(), breaking.end());
      for (u32 e : breaking) {
        capacity[e] = 0;
        broken.push_back({nodes[edges[e].from].id, nodes[edges[e].to].id});
      }
    }
    // Groups: flood the fallen over the paths with capacity left.
    std::sort(fell.begin(), fell.end());
    std::vector<u32> label(count, support::k_none);
    for (u32 seed : fell) {
      if (label[seed] != support::k_none) continue;
      std::vector<u32> group{seed};
      label[seed] = seed;
      for (usize i = 0; i < group.size(); ++i) {
        for (u32 e = 0; e < edges.size(); ++e) {
          if (capacity[e] == 0) continue;
          const u32 a = edges[e].from;
          const u32 b = edges[e].to;
          const u32 other = a == group[i] ? b : b == group[i] ? a : support::k_none;
          if (other == support::k_none || label[other] != support::k_none) continue;
          if (!std::binary_search(fell.begin(), fell.end(), other)) continue;
          label[other] = seed;
          group.push_back(other);
        }
      }
      std::sort(group.begin(), group.end());
      for (u32& n : group)
        n = nodes[n].id;
      groups.push_back(group);
    }
  }

  void destroy(u32 n) {
    status[n] = ElementStatus::destroyed;
    settle();
  }

  void weaken(u32 n, u32 loss) {
    const auto edges = graph->edges();
    for (u32 e = 0; e < edges.size(); ++e) {
      if (edges[e].from != n && edges[e].to != n) continue;
      capacity[e] = capacity[e] > loss ? capacity[e] - loss : 0u;
    }
    settle();
  }
};

void expect_same(const Reference& ref, const support::Graph& graph, const support::State& state,
                 const support::Report& report) {
  REQUIRE(state.check(graph));
  const auto nodes = graph.nodes();
  const auto edges = graph.edges();
  for (u32 n = 0; n < nodes.size(); ++n) {
    const support::ElementState s = state.element(graph, nodes[n].id);
    REQUIRE(s.status == ref.status[n]);
    REQUIRE(s.depth == ref.depth[n]);
    REQUIRE(s.load_n == ref.load[n]);
  }
  for (u32 e = 0; e < edges.size(); ++e) {
    REQUIRE(state.capacity_left(graph, nodes[edges[e].from].id, nodes[edges[e].to].id) ==
            ref.capacity[e]);
  }
  REQUIRE(report.rounds == ref.rounds);
  REQUIRE(report.group_count() == ref.groups.size());
  for (u32 g = 0; g < report.group_count(); ++g)
    REQUIRE(ids(report.group(g)) == ref.groups[g]);
  REQUIRE(report.broken.size() == ref.broken.size());
  for (usize i = 0; i < ref.broken.size(); ++i) {
    REQUIRE(report.broken[i].from == ref.broken[i].from);
    REQUIRE(report.broken[i].to == ref.broken[i].to);
  }
}

// A seeded object: layers of elements, each resting on one to three of the layer below with
// capacities from ample to tight, and now and then a path back up, which makes a ring.
Object random_object(Rng& rng, u32 layers, u32 width) {
  Object o;
  std::vector<std::vector<u32>> ids_by_layer(layers);
  u32 next = 1;
  for (u32 l = 0; l < layers; ++l) {
    const u32 here = 1 + rng.below(width);
    for (u32 i = 0; i < here; ++i) {
      const u32 id = next;
      next += 1 + rng.below(3);
      // One draw a statement: the order of a call's arguments is the compiler's to choose.
      const u32 mass = 5 + rng.below(200);
      const bool grounded = l == 0 || rng.below(12) == 0;
      o.element(id, mass, grounded);
      ids_by_layer[l].push_back(id);
    }
  }
  const auto capacity = [&]() -> i64 {
    switch (rng.below(8)) {
      case 0: return 100 + rng.below(1200);
      case 1:
      case 2:
      case 3: return 1200 + rng.below(3000);
      default: return 5000 + rng.below(60000);
    }
  };
  const auto add = [&](u32 from, u32 to) {
    if (from == to) return;
    for (const support::ElementDesc& e : o.elements) {
      if (e.id == from && e.tag.grounded) return;
    }
    for (const support::PathDesc& p : o.paths) {
      if (p.from == from && p.to == to) return;
    }
    o.path(from, to, capacity());
  };
  for (u32 l = 1; l < layers; ++l) {
    for (u32 id : ids_by_layer[l]) {
      const u32 supports = 1 + rng.below(3);
      for (u32 s = 0; s < supports; ++s) {
        // Mostly the layer below, sometimes two below, sometimes a neighbour.
        const u32 pick = rng.below(10);
        const u32 target = pick < 7 ? l - 1 : pick < 9 && l >= 2 ? l - 2 : l;
        add(id, ids_by_layer[target][rng.below(static_cast<u32>(ids_by_layer[target].size()))]);
      }
      // A path back up.
      if (l + 1 < layers && rng.below(6) == 0) {
        add(id, ids_by_layer[l + 1][rng.below(static_cast<u32>(ids_by_layer[l + 1].size()))]);
      }
    }
  }
  return o;
}

}  // namespace

TEST_CASE("support: the local query is the rule over the whole graph") {
  u32 with_rings = 0;
  u32 with_breaks = 0;
  u32 with_falls = 0;
  u32 unsound = 0;
  for (u64 seed = 1; seed <= 500; ++seed) {
    Rng rng{seed * 7919};
    const u32 layers = 3 + rng.below(6);
    const u32 width = 2 + rng.below(7);
    const Object o = random_object(rng, layers, width);
    support::Graph graph;
    const support::BuildResult built = graph.build(o.desc(), {});
    REQUIRE(built.status == support::BuildStatus::built);
    u32 rings = 0;
    for (const support::Node& n : graph.nodes())
      rings = std::max(rings, n.ring + 1);
    with_rings += rings < graph.element_count() ? 1u : 0u;

    support::State state;
    support::Report report;
    Reference ref;
    state.reset(graph, report);
    ref.reset(graph);
    expect_same(ref, graph, state, report);
    unsound += report.broken.empty() && report.group_count() == 0 ? 0u : 1u;

    const u32 damages = 1 + rng.below(12);
    for (u32 d = 0; d < damages; ++d) {
      const u32 n = rng.below(graph.element_count());
      const u32 id = graph.nodes()[n].id;
      if (ref.status[n] != ElementStatus::standing) {
        REQUIRE(state.destroy(graph, id, report) == support::DamageStatus::gone);
        continue;
      }
      if (rng.below(2) == 0) {
        const u32 loss = 100 + rng.below(5000);
        REQUIRE(state.weaken(graph, id, loss, report) == support::DamageStatus::applied);
        ref.weaken(n, loss);
      } else {
        REQUIRE(state.destroy(graph, id, report) == support::DamageStatus::applied);
        ref.destroy(n);
      }
      expect_same(ref, graph, state, report);
      with_breaks += report.broken.empty() ? 0u : 1u;
      with_falls += report.group_count() != 0 ? 1u : 0u;
    }
  }
  // The seeds cover what they are for.
  CHECK(unsound >= 100u);
  CHECK(500u - unsound >= 30u);
  CHECK(with_rings >= 30u);
  CHECK(with_breaks >= 100u);
  CHECK(with_falls >= 100u);
}

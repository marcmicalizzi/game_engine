#include <core/base/assert.h>
#include <core/hash/hash.h>
#include <domain/support/support.h>

#include <algorithm>
#include <functional>
#include <utility>

// The load rule and the query (docs/subsystems/support.md, "The rule" and "The query").
//
// The rule, as a function of what stands and what capacity each path has left:
//   * an element's depth is the fewest live paths from it to the ground; with none it is
//     unsupported and falls;
//   * an element's support bears it when the path has capacity left, the support stands, and the
//     support is in another ring or strictly nearer the ground (so loads never go round);
//   * an element carries its weight and every share dealt to it, and deals that load evenly over
//     the supports that bear it, the odd newtons to the first in id order;
//   * a path whose share exceeds its capacity breaks; every such path of a round breaks at once,
//     and the round is run again until none does.
//
// The query evaluates that rule only where a damage can have changed it: depths upward of what
// broke, loads downward of what changed.

namespace engine::support {

namespace {

// Deals `load` over `count` bearers: the share of the bearer at place `j`.
constexpr u64 share_of(u64 load, u32 count, u32 j) noexcept {
  return load / count + (j < load % count ? 1u : 0u);
}

// Loads are dealt from the top: a higher ring first, and within a ring the deeper element.
struct DealOrder {
  const Graph* graph;
  const Vector<ElementState>* elements;
  bool operator()(u32 a, u32 b) const noexcept {
    const u32 ra = graph->nodes()[a].ring;
    const u32 rb = graph->nodes()[b].ring;
    if (ra != rb) return ra > rb;
    const u32 da = (*elements)[a].depth;
    const u32 db = (*elements)[b].depth;
    if (da != db) return da > db;
    return a < b;
  }
};

u32 edge_index(const Graph& graph, u32 from, u32 to) noexcept {
  const Node& n = graph.nodes()[from];
  const std::span<const Edge> edges = graph.edges();
  u32 lo = n.first_support;
  u32 hi = lo + static_cast<u32>(graph.supports(from).size());
  const u32 end = hi;
  while (lo < hi) {
    const u32 mid = lo + (hi - lo) / 2;
    if (edges[mid].to < to) {
      lo = mid + 1;
    } else {
      hi = mid;
    }
  }
  return lo < end && edges[lo].to == to ? lo : k_none;
}

}  // namespace

void Report::clear() noexcept {
  elements.clear();
  group_begin.clear();
  broken.clear();
  visits = 0;
  rounds = 0;
}

bool State::bears(const Graph& graph, u32 node, u32 edge) const noexcept {
  if (capacity_[edge] == 0) return false;
  const u32 m = graph.edges()[edge].to;
  if (!standing(m)) return false;
  return graph.nodes()[m].ring != graph.nodes()[node].ring ||
         elements_[m].depth < elements_[node].depth;
}

void State::touch(u32 node) noexcept {
  marks_[node].touch = query_;
  ++visits_;
}

void State::begin_query(Report& report) noexcept {
  report.clear();
  visits_ = 0;
  // The marks compare equal to the round or the query that set them, so a counter that came
  // back to an old value would read stale marks as fresh: clear them before it can.
  // A query goes round at most once more than there are paths to break.
  if (query_ == k_none - 1 || round_ >= k_none - capacity_.size() - 2) {
    for (Mark& m : marks_)
      m = Mark{0, 0, 0, 0, 0, 0};
    query_ = 0;
    round_ = 0;
  }
  ++query_;
  fallen_.clear();
}

usize State::bytes() const noexcept {
  return elements_.capacity() * sizeof(ElementState) + capacity_.capacity() * sizeof(u32) +
         marks_.capacity() * sizeof(Mark) +
         (seeds_up_.capacity() + seeds_down_.capacity() + up_.capacity() + down_.capacity() +
          pushers_.capacity() + breaking_.capacity() + fallen_.capacity()) *
             sizeof(u32) +
         heap_.capacity() * sizeof(u64);
}

void State::reset(const Graph& graph, Report& as_built) {
  const u32 count = graph.element_count();
  const u32 edge_count = graph.path_count();
  if (count == 0) {
    // An object that is off: hold nothing.
    *this = State{};
    as_built.clear();
    return;
  }
  elements_.resize(count);
  capacity_.resize(edge_count);
  marks_.resize(count);
  query_ = 0;
  round_ = 0;
  seeds_up_.clear();
  seeds_down_.clear();
  for (u32 n = 0; n < count; ++n) {
    const Node& node = graph.nodes()[n];
    const bool grounded = (node.flags & k_node_grounded) != 0;
    elements_[n] =
        ElementState{weight_n(node.mass_kg), grounded ? 0u : k_none, ElementStatus::standing};
    marks_[n] = Mark{0, 0, 0, 0, 0, 0};
    if (!grounded) seeds_up_.push_back(n);
  }
  for (u32 e = 0; e < edge_count; ++e)
    capacity_[e] = graph.edges()[e].capacity_n;
  begin_query(as_built);
  resolve(graph, as_built);
}

DamageStatus State::destroy(const Graph& graph, u32 element, Report& report) {
  return destroy(graph, std::span<const u32>(&element, 1), report);
}

DamageStatus State::destroy(const Graph& graph, std::span<const u32> elements, Report& report) {
  report.clear();
  if (graph.empty()) return DamageStatus::no_graph;
  ENGINE_ASSERT(elements_.size() == graph.element_count(), "state was not reset with this graph");
  for (u32 id : elements) {
    const u32 n = graph.find(id);
    if (n == k_none) return DamageStatus::unknown_element;
    if ((graph.nodes()[n].flags & k_node_fixed) != 0) return DamageStatus::fixed;
    if (!standing(n)) return DamageStatus::gone;
  }
  begin_query(report);
  for (u32 id : elements) {
    const u32 n = graph.find(id);
    touch(n);
    if (!standing(n)) continue;  // named twice
    // What rested on it may have lost its way down; what it rested on carries less.
    for (u32 e : graph.dependents(n)) {
      if (capacity_[e] != 0) seeds_up_.push_back(graph.edges()[e].from);
    }
    const u32 first = graph.nodes()[n].first_support;
    const u32 supports = static_cast<u32>(graph.supports(n).size());
    for (u32 e = first; e < first + supports; ++e) {
      if (capacity_[e] != 0) seeds_down_.push_back(graph.edges()[e].to);
    }
    elements_[n] = ElementState{0, k_none, ElementStatus::destroyed};
  }
  resolve(graph, report);
  return DamageStatus::applied;
}

DamageStatus State::weaken(const Graph& graph, u32 element, u32 loss_n, Report& report) {
  report.clear();
  if (graph.empty()) return DamageStatus::no_graph;
  ENGINE_ASSERT(elements_.size() == graph.element_count(), "state was not reset with this graph");
  const u32 n = graph.find(element);
  if (n == k_none) return DamageStatus::unknown_element;
  if ((graph.nodes()[n].flags & k_node_fixed) != 0) return DamageStatus::fixed;
  if (!standing(n)) return DamageStatus::gone;
  begin_query(report);
  touch(n);
  const auto take = [&](u32 e) {
    if (capacity_[e] == 0) return;
    const Edge& edge = graph.edges()[e];
    capacity_[e] = capacity_[e] > loss_n ? capacity_[e] - loss_n : 0u;
    // A path that died may have been the way down; one that only lost capacity is tested
    // against the share it already carries. Either way both ends are looked at again.
    if (capacity_[e] == 0) seeds_up_.push_back(edge.from);
    seeds_down_.push_back(edge.from);
    seeds_down_.push_back(edge.to);
  };
  const u32 first = graph.nodes()[n].first_support;
  const u32 supports = static_cast<u32>(graph.supports(n).size());
  for (u32 e = first; e < first + supports; ++e)
    take(e);
  for (u32 e : graph.dependents(n))
    take(e);
  resolve(graph, report);
  return DamageStatus::applied;
}

void State::resolve(const Graph& graph, Report& report) {
  const std::span<const Node> nodes = graph.nodes();
  const std::span<const Edge> edges = graph.edges();
  const auto grounded = [&](u32 n) { return (nodes[n].flags & k_node_grounded) != 0; };
  const auto supports_of = [&](u32 n) {
    return std::pair<u32, u32>{nodes[n].first_support,
                               nodes[n].first_support + static_cast<u32>(graph.supports(n).size())};
  };

  for (;;) {
    ++round_;
    ++report.rounds;

    // 1. Whose depth may have changed: everything that rests, through live paths, on a seed.
    up_.clear();
    for (u32 s : seeds_up_) {
      touch(s);
      if (standing(s) && !grounded(s) && marks_[s].up != round_) {
        marks_[s].up = round_;
        up_.push_back(s);
      }
    }
    seeds_up_.clear();
    for (usize i = 0; i < up_.size(); ++i) {
      for (u32 e : graph.dependents(up_[i])) {
        if (capacity_[e] == 0) continue;
        const u32 p = edges[e].from;
        touch(p);
        if (standing(p) && marks_[p].up != round_) {
          marks_[p].up = round_;
          up_.push_back(p);
        }
      }
    }

    // 2. Their depths again. A support outside the set kept its depth, so it seeds the search;
    // inside the set the depths are relaxed nearest first. Whatever a member rested on may
    // carry something else now, so it is looked at when the loads are.
    heap_.clear();
    for (u32 n : up_) {
      u32 best = k_none;
      const auto [first, last] = supports_of(n);
      for (u32 e = first; e < last; ++e) {
        if (capacity_[e] == 0) continue;
        const u32 m = edges[e].to;
        touch(m);
        if (!standing(m) || marks_[m].up == round_) continue;
        seeds_down_.push_back(m);
        best = std::min(best, elements_[m].depth + 1);
      }
      elements_[n].depth = best;
      if (best != k_none) {
        heap_.push_back(static_cast<u64>(best) << 32 | n);
        std::push_heap(heap_.begin(), heap_.end(), std::greater<u64>());
      }
    }
    while (!heap_.empty()) {
      std::pop_heap(heap_.begin(), heap_.end(), std::greater<u64>());
      const u64 top = heap_.back();
      heap_.pop_back();
      const u32 n = static_cast<u32>(top);
      const u32 depth = static_cast<u32>(top >> 32);
      if (elements_[n].depth != depth) continue;  // an older, longer way
      for (u32 e : graph.dependents(n)) {
        if (capacity_[e] == 0) continue;
        const u32 p = edges[e].from;
        if (marks_[p].up != round_ || elements_[p].depth <= depth + 1) continue;
        elements_[p].depth = depth + 1;
        heap_.push_back(static_cast<u64>(depth + 1) << 32 | p);
        std::push_heap(heap_.begin(), heap_.end(), std::greater<u64>());
      }
    }

    // 3. No way down: it falls.
    for (u32 n : up_) {
      if (elements_[n].depth != k_none) continue;
      elements_[n] = ElementState{0, k_none, ElementStatus::fallen};
      marks_[n].fell = query_;
      fallen_.push_back(n);
    }

    // 4. Whose load may have changed: the set itself, what it rested on, and everything below
    // either through the paths that bear now.
    down_.clear();
    const auto add_down = [&](u32 n) {
      if (standing(n) && marks_[n].down != round_) {
        marks_[n].down = round_;
        down_.push_back(n);
      }
    };
    for (u32 n : up_)
      add_down(n);
    for (u32 n : seeds_down_) {
      touch(n);
      add_down(n);
    }
    seeds_down_.clear();
    for (usize i = 0; i < down_.size(); ++i) {
      const u32 n = down_[i];
      if (grounded(n)) continue;
      const auto [first, last] = supports_of(n);
      for (u32 e = first; e < last; ++e) {
        if (!bears(graph, n, e)) continue;
        touch(edges[e].to);
        add_down(edges[e].to);
      }
    }

    // 5. Their loads again, dealt from the top. An element outside the set that bears on a
    // member kept its load and its bearers, so it deals too, but only the members collect.
    pushers_.clear();
    for (u32 n : down_) {
      marks_[n].push = round_;
      pushers_.push_back(n);
      elements_[n].load_n = weight_n(nodes[n].mass_kg);
    }
    for (u32 n : down_) {
      for (u32 e : graph.dependents(n)) {
        if (capacity_[e] == 0) continue;
        const u32 p = edges[e].from;
        touch(p);
        if (!standing(p) || marks_[p].push == round_ || !bears(graph, p, e)) continue;
        marks_[p].push = round_;
        pushers_.push_back(p);
      }
    }
    std::sort(pushers_.begin(), pushers_.end(), DealOrder{&graph, &elements_});
    breaking_.clear();
    for (u32 p : pushers_) {
      if (grounded(p)) continue;
      const auto [first, last] = supports_of(p);
      u32 bearers = 0;
      for (u32 e = first; e < last; ++e)
        bearers += bears(graph, p, e) ? 1u : 0u;
      ENGINE_ASSERT(bearers != 0, "a standing element has a support nearer the ground");
      const u64 load = elements_[p].load_n;
      const bool member = marks_[p].down == round_;
      u32 j = 0;
      for (u32 e = first; e < last; ++e) {
        if (!bears(graph, p, e)) continue;
        const u64 share = share_of(load, bearers, j++);
        const u32 m = edges[e].to;
        if (marks_[m].down == round_) elements_[m].load_n += share;
        // Only a member's shares can have changed.
        if (member && share > capacity_[e]) breaking_.push_back(e);
      }
    }

    // 6. Every path that carries more than it has left breaks, all at once; then round again.
    if (breaking_.empty()) break;
    std::sort(breaking_.begin(), breaking_.end());
    for (u32 e : breaking_) {
      capacity_[e] = 0;
      report.broken.push_back(BrokenPath{nodes[edges[e].from].id, nodes[edges[e].to].id});
      seeds_up_.push_back(edges[e].from);
      seeds_down_.push_back(edges[e].to);
    }
  }

  group_fallen(graph, report);
  report.visits = visits_;
}

void State::group_fallen(const Graph& graph, Report& report) {
  if (fallen_.empty()) {
    report.group_begin.push_back(0);
    return;
  }
  // What fell and still hangs together is one group: union the fallen over the paths between
  // them that have capacity left, the smaller index the root, so a group's root is its smallest.
  std::sort(fallen_.begin(), fallen_.end());
  const u32 count = static_cast<u32>(fallen_.size());
  up_.clear();  // the parents, by place among the fallen
  for (u32 i = 0; i < count; ++i) {
    marks_[fallen_[i]].local = i;
    up_.push_back(i);
  }
  const auto root = [&](u32 i) {
    while (up_[i] != i) {
      up_[i] = up_[up_[i]];
      i = up_[i];
    }
    return i;
  };
  for (u32 i = 0; i < count; ++i) {
    const u32 n = fallen_[i];
    const u32 first = graph.nodes()[n].first_support;
    const u32 last = first + static_cast<u32>(graph.supports(n).size());
    for (u32 e = first; e < last; ++e) {
      const u32 m = graph.edges()[e].to;
      if (capacity_[e] == 0 || marks_[m].fell != query_) continue;
      const u32 a = root(i);
      const u32 b = root(marks_[m].local);
      if (a < b) {
        up_[b] = a;
      } else {
        up_[a] = b;
      }
    }
  }
  heap_.clear();  // (root, place) pairs: sorted, they are the groups in order
  for (u32 i = 0; i < count; ++i)
    heap_.push_back(static_cast<u64>(root(i)) << 32 | i);
  std::sort(heap_.begin(), heap_.end());
  for (u32 i = 0; i < count; ++i) {
    if (i == 0 || heap_[i] >> 32 != heap_[i - 1] >> 32) report.group_begin.push_back(i);
    report.elements.push_back(graph.nodes()[fallen_[static_cast<u32>(heap_[i])]].id);
  }
  report.group_begin.push_back(count);
  heap_.clear();
  up_.clear();
}

u64 State::hash(const Graph& graph) const noexcept {
  u64 h = graph.hash();
  h = hash_bytes(elements_.data(), elements_.size() * sizeof(ElementState), h);
  return hash_bytes(capacity_.data(), capacity_.size() * sizeof(u32), h);
}

ElementState State::element(const Graph& graph, u32 id) const noexcept {
  const u32 n = graph.find(id);
  if (n == k_none || n >= elements_.size())
    return ElementState{0, k_none, ElementStatus::destroyed};
  return elements_[n];
}

u32 State::capacity_left(const Graph& graph, u32 from, u32 to) const noexcept {
  const u32 a = graph.find(from);
  const u32 b = graph.find(to);
  if (a == k_none || b == k_none || capacity_.empty()) return 0;
  const u32 e = edge_index(graph, a, b);
  return e == k_none ? 0u : capacity_[e];
}

bool State::visited(const Graph& graph, u32 id) const noexcept {
  const u32 n = graph.find(id);
  return n != k_none && n < marks_.size() && marks_[n].touch == query_;
}

bool State::check(const Graph& graph) const {
  const u32 count = graph.element_count();
  if (elements_.size() != count || capacity_.size() != graph.path_count()) return false;
  const std::span<const Node> nodes = graph.nodes();
  const std::span<const Edge> edges = graph.edges();

  // Depths: one breadth-first walk up from the ground over the live paths.
  Vector<u32> depth;
  Vector<u32> queue;
  depth.resize(count);
  for (u32 n = 0; n < count; ++n) {
    depth[n] = k_none;
    if (standing(n) && (nodes[n].flags & k_node_grounded) != 0) {
      depth[n] = 0;
      queue.push_back(n);
    }
  }
  for (usize i = 0; i < queue.size(); ++i) {
    const u32 n = queue[i];
    for (u32 e : graph.dependents(n)) {
      const u32 p = edges[e].from;
      if (capacity_[e] == 0 || !standing(p) || depth[p] != k_none) continue;
      depth[p] = depth[n] + 1;
      queue.push_back(p);
    }
  }
  for (u32 n = 0; n < count; ++n) {
    if (elements_[n].depth != depth[n]) return false;
    if (standing(n) && depth[n] == k_none) return false;
    if (!standing(n) && elements_[n].load_n != 0) return false;
  }

  // Loads: every standing element deals, from the top.
  Vector<u64> load;
  Vector<u32> order;
  load.resize(count);
  for (u32 n = 0; n < count; ++n) {
    load[n] = standing(n) ? weight_n(nodes[n].mass_kg) : 0u;
    if (standing(n)) order.push_back(n);
  }
  std::sort(order.begin(), order.end(), DealOrder{&graph, &elements_});
  for (u32 p : order) {
    if ((nodes[p].flags & k_node_grounded) != 0) continue;
    const u32 first = nodes[p].first_support;
    const u32 last = first + static_cast<u32>(graph.supports(p).size());
    u32 bearers = 0;
    for (u32 e = first; e < last; ++e)
      bearers += bears(graph, p, e) ? 1u : 0u;
    if (bearers == 0) return false;
    u32 j = 0;
    for (u32 e = first; e < last; ++e) {
      if (!bears(graph, p, e)) continue;
      const u64 share = share_of(load[p], bearers, j++);
      if (share > capacity_[e]) return false;
      load[edges[e].to] += share;
    }
  }
  for (u32 n = 0; n < count; ++n) {
    if (elements_[n].load_n != load[n]) return false;
  }
  return true;
}

}  // namespace engine::support

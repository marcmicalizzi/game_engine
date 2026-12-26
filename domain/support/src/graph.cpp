#include <core/hash/hash.h>
#include <domain/support/support.h>

#include <algorithm>

namespace engine::support {

namespace {

// The default strengths (docs/experiments/support-strengths.md has the sources and what was and
// was not read). Timber: EN 338:2016, in this order: the characteristic (5th-percentile, not
// average) compression strength PERPENDICULAR to the grain f_c,90,k, the characteristic bending
// strength f_m,k and the MEAN density rho_mean, class C16 of Table 1 for softwood and D30 of
// Table 3 for hardwood. Compression PARALLEL to the grain, a post's own strength, is 17 and
// 24 N/mm^2 for the two and is in no row here: nothing in this stage needs it. The timber values
// are a library's transcription of the standard, the standard itself not opened: they are to be
// checked against it. The other four have no number here because no source for one has been read:
// they define no strength, so they are off by default (ADR-0020) until a row is cited.
//
// SOURCE-OWED, every figure of the two timber rows: the library's licence read on its host's own
// page, at the commit the grounding page names, and then the figures read from the library there.
// Until both are done the six are stated choices and pin nothing.
constexpr Strength k_strengths[k_category_count] = {
    // SOURCE-OWED: timber_softwood, C16: f_c,90,k 2.2, f_m,k 16 N/mm^2, rho_mean 370.
    {2200, 16000, 370},
    // SOURCE-OWED: timber_hardwood, D30: f_c,90,k 5.3, f_m,k 30 N/mm^2, rho_mean 640. From the
    // same transcription; its bearing value, 5300 kPa, was found in that transcription alone.
    {5300, 30000, 640},
    {0, 0, 0},  // brick
    {0, 0, 0},  // rubble_stone
    {0, 0, 0},  // thatch
    {0, 0, 0},  // tile
};

template <class T>
void release(Vector<T>& v) noexcept {
  Vector<T> empty;
  v.swap(empty);
}

struct PendingEdge {
  Edge edge;
  u32 input;
};

}  // namespace

Strength strength_of(Category category) noexcept {
  const u32 c = static_cast<u32>(category);
  return c < k_category_count ? k_strengths[c] : Strength{};
}

bool category_on(const Settings& settings, Category category) noexcept {
  const u32 c = static_cast<u32>(category);
  if (!settings.enabled || c >= k_category_count) return false;
  const u32 bit = 1u << c;
  if ((settings.force_off & bit) != 0) return false;
  if ((settings.force_on & bit) != 0) return true;
  return k_strengths[c].bearing_kpa != 0;
}

u32 bearing_capacity_n(Category category, u32 area_cm2) noexcept {
  // 1 kPa over 1 cm^2 is a tenth of a newton.
  const u64 n = static_cast<u64>(strength_of(category).bearing_kpa) * area_cm2 / 10u;
  return n > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<u32>(n);
}

usize Graph::bytes() const noexcept {
  return nodes_.capacity() * sizeof(Node) + edges_.capacity() * sizeof(Edge) +
         dependents_.capacity() * sizeof(u32);
}

u32 Graph::find(u32 id) const noexcept {
  u32 lo = 0;
  u32 hi = element_count();
  while (lo < hi) {
    const u32 mid = lo + (hi - lo) / 2;
    if (nodes_[mid].id < id) {
      lo = mid + 1;
    } else {
      hi = mid;
    }
  }
  return lo < element_count() && nodes_[lo].id == id ? lo : k_none;
}

BuildResult Graph::build(const ObjectDesc& object, const Settings& settings) {
  release(nodes_);
  release(edges_);
  release(dependents_);
  hash_ = 0;

  // The three ways of being off, before anything is allocated; the first two read no element.
  if (!settings.enabled) return {BuildStatus::switched_off, 0};
  if (object.indestructible) return {BuildStatus::indestructible, 0};
  if (object.elements.empty()) return {BuildStatus::no_elements, 0};
  // An element or a path is a u32 index, `k_none` names none, and there is one node past the last.
  if (object.elements.size() >= k_none || object.paths.size() >= k_none) {
    return {BuildStatus::too_many, 0};
  }
  bool any_destructible = false;
  bool all_flagged = true;
  for (const ElementDesc& e : object.elements) {
    any_destructible |= !e.tag.indestructible && category_on(settings, e.tag.category);
    all_flagged &= e.tag.indestructible;
  }
  if (!any_destructible) {
    return {all_flagged ? BuildStatus::indestructible : BuildStatus::category_off, 0};
  }

  const auto refuse = [this](BuildStatus status, u32 index) {
    release(nodes_);
    release(edges_);
    release(dependents_);
    return BuildResult{status, index};
  };

  // Nodes in id order.
  const u32 count = static_cast<u32>(object.elements.size());
  Vector<u32> order;
  order.resize(count);
  for (u32 i = 0; i < count; ++i)
    order[i] = i;
  std::sort(order.begin(), order.end(), [&](u32 a, u32 b) {
    const u32 ia = object.elements[a].id;
    const u32 ib = object.elements[b].id;
    return ia != ib ? ia < ib : a < b;
  });
  nodes_.resize(count + 1);
  bool any_ground = false;
  for (u32 i = 0; i < count; ++i) {
    const ElementDesc& e = object.elements[order[i]];
    if (i > 0 && object.elements[order[i - 1]].id == e.id) {
      return refuse(BuildStatus::duplicate_element, order[i]);
    }
    // An element that cannot fail holds what rests on it as the ground does.
    const bool fixed = e.tag.indestructible || !category_on(settings, e.tag.category);
    u32 flags = static_cast<u32>(e.tag.category) << 8;
    if (fixed) flags |= k_node_fixed | k_node_grounded;
    if (e.tag.grounded) flags |= k_node_grounded;
    any_ground |= (flags & k_node_grounded) != 0;
    nodes_[i] = Node{e.id, e.tag.mass_kg, 0, 0, 0, flags};
  }
  nodes_[count] = Node{0, 0, 0, 0, 0, 0};

  // Edges, checked one by one in the order given, then sorted by (from, to).
  Vector<PendingEdge> pending;
  const u32 given = static_cast<u32>(object.paths.size());
  pending.reserve(given);
  for (u32 i = 0; i < given; ++i) {
    const PathDesc& p = object.paths[i];
    const u32 from = find(p.from);
    const u32 to = find(p.to);
    if (from == k_none || to == k_none) return refuse(BuildStatus::path_to_nothing, i);
    if (from == to) return refuse(BuildStatus::path_to_itself, i);
    if (p.capacity_n < 0) return refuse(BuildStatus::negative_capacity, i);
    if (p.capacity_n > 0xFFFFFFFFll) return refuse(BuildStatus::capacity_too_large, i);
    if (object.elements[order[from]].tag.grounded) {
      return refuse(BuildStatus::grounded_has_support, i);
    }
    // A fixed element bears into nothing: what it rests on cannot matter.
    if ((nodes_[from].flags & k_node_fixed) != 0) continue;
    pending.push_back(PendingEdge{Edge{from, to, static_cast<u32>(p.capacity_n)}, i});
  }
  if (!any_ground) return refuse(BuildStatus::no_ground, 0);
  std::sort(pending.begin(), pending.end(), [](const PendingEdge& a, const PendingEdge& b) {
    if (a.edge.from != b.edge.from) return a.edge.from < b.edge.from;
    if (a.edge.to != b.edge.to) return a.edge.to < b.edge.to;
    return a.input < b.input;
  });
  const u32 edge_count = static_cast<u32>(pending.size());
  edges_.resize(edge_count);
  for (u32 i = 0; i < edge_count; ++i) {
    if (i > 0 && pending[i - 1].edge.from == pending[i].edge.from &&
        pending[i - 1].edge.to == pending[i].edge.to) {
      return refuse(BuildStatus::duplicate_path, pending[i].input);
    }
    edges_[i] = pending[i].edge;
  }

  // The two offset tables. Supports: the edges are already grouped by `from`.
  {
    u32 e = 0;
    for (u32 n = 0; n <= count; ++n) {
      while (e < edge_count && edges_[e].from < n)
        ++e;
      nodes_[n].first_support = e;
    }
  }
  // Dependents: a counting sort of the edge indices by `to`; within one `to` the indices stay
  // ascending, which is `from` order.
  dependents_.resize(edge_count);
  {
    Vector<u32> fill;
    fill.resize(count + 1);
    for (u32 n = 0; n <= count; ++n)
      fill[n] = 0;
    for (u32 e = 0; e < edge_count; ++e)
      ++fill[edges_[e].to];
    u32 at = 0;
    for (u32 n = 0; n <= count; ++n) {
      nodes_[n].first_dependent = at;
      const u32 here = fill[n];
      fill[n] = at;
      at += here;
    }
    for (u32 e = 0; e < edge_count; ++e)
      dependents_[fill[edges_[e].to]++] = e;
  }

  // Rings: the strongly connected components, by Tarjan's algorithm with its own stack. A
  // component is finished only after every component it rests on, so numbering them as they
  // finish numbers the ground first.
  {
    Vector<u32> index;
    Vector<u32> low;
    Vector<u32> cursor;
    Vector<u32> stack;
    Vector<u32> calls;
    Vector<u8> stacked;
    index.resize(count);
    low.resize(count);
    cursor.resize(count);
    stacked.resize(count);
    for (u32 n = 0; n < count; ++n) {
      index[n] = k_none;
      stacked[n] = 0;
    }
    u32 next_index = 0;
    u32 next_ring = 0;
    for (u32 root = 0; root < count; ++root) {
      if (index[root] != k_none) continue;
      calls.push_back(root);
      while (!calls.empty()) {
        const u32 n = calls.back();
        if (index[n] == k_none) {
          index[n] = low[n] = next_index++;
          cursor[n] = nodes_[n].first_support;
          stack.push_back(n);
          stacked[n] = 1;
        }
        bool descended = false;
        while (cursor[n] < nodes_[n + 1].first_support) {
          const u32 m = edges_[cursor[n]].to;
          if (index[m] == k_none) {
            calls.push_back(m);
            descended = true;
            break;
          }
          if (stacked[m] != 0) low[n] = std::min(low[n], index[m]);
          ++cursor[n];
        }
        if (descended) continue;
        calls.pop_back();
        if (!calls.empty()) {
          const u32 parent = calls.back();
          low[parent] = std::min(low[parent], low[n]);
          ++cursor[parent];
        }
        if (low[n] == index[n]) {
          u32 m;
          do {
            m = stack.back();
            stack.pop_back();
            stacked[m] = 0;
            nodes_[m].ring = next_ring;
          } while (m != n);
          ++next_ring;
        }
      }
    }
  }

  nodes_.shrink_to_fit();
  dependents_.shrink_to_fit();
  edges_.shrink_to_fit();
  hash_ = hash_bytes(nodes_.data(), nodes_.size() * sizeof(Node));
  hash_ = hash_bytes(edges_.data(), edges_.size() * sizeof(Edge), hash_);
  return {BuildStatus::built, 0};
}

}  // namespace engine::support

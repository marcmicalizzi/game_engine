#pragma once

// support capability (ADR-0027; docs/plan/02-architecture.md §2.8,
// docs/plan/05-simulation.md §5.8 and §5.15, ADR-0020; roadmap S46).
//
// A support graph answers one question: when this element is damaged, what is no longer held up?
// Nodes are elements (a material category, a mass, whether it rests on the ground); edges are
// load paths, each with a capacity in whole newtons. The module owns the graph (`Graph`, built
// once from tagged elements, shared by every instance of the object), the state of one instance
// (`State`: which elements stand, what each carries, the capacity each path has left) and the
// damage query, which starts at the damaged element and reads only what that element can affect.
// It moves nothing, draws nothing and saves nothing: a query's answer is a list of unsupported
// groups for whoever turns them into bodies. It is **not a structural analysis**: no moment, no
// stiffness, no buckling; a load divides evenly over the supports that bear it and a path breaks
// when its share exceeds its capacity. docs/subsystems/support.md is the contract.
//
// Scaffolded by tools/new-capability.ps1. The module is additive by construction: nothing under
// core/ or foundation/, the render graph, the scheduler, or another capability is edited to add
// it, and ENGINE_WITH_SUPPORT=OFF (or ENGINE_MINIMAL=ON) removes it from the build
// entirely. The list is ADR-0027 decision 2; docs/subsystems/support.md says why each open box is
// open.
//
//   [x] schema types      schemas/support.schema: Category, Element (the tag), Settings
//   [-] scheduler entry   none: nothing here ticks; a query runs when a damage arrives
//   [-] render passes     none: the module draws nothing
//   [-] derived data      none yet: the build from a building's description is the next stage
//   [-] protocol methods  none
//   [-] tunables          none: ADR-0020's switches arrive in Settings, filled by its owner
//   [x] LOD policy        k_lod_tiers below: the query is the same at every tier
//   [x] determinism       k_determinism below; integers only, the state hashed
//   [x] zero cost unused  an object that is off gets an empty Graph: no bytes, no visits
//   [x] docs, tests, size table
//   [x] bench             bench/support_bench.cpp

#include <core/base/types.h>
#include <core/containers/vector.h>

#include <schemas/support.h>
#include <span>

namespace engine::support {

/// Determinism stance (ADR-0010): "hashed". The graph and an instance's state are integers, a
/// query is a function of the two and the damage, and nothing in it depends on the order memory
/// was visited in, on a float or on the toolchain; `State::hash` is the same on every machine.
inline constexpr const char* k_determinism = "hashed";

/// LOD tiers the query runs at, one bit per tier (ADR-0010): all four. A query is a local walk on
/// damage and there is no per-tick work at any tier (plan 05 §5.15, "Structural load"); a tier
/// decides only what its consumer does with the groups (bodies near, a variant swap far), which
/// is the collapse's policy and not this module's. The state may not depend on an observer.
inline constexpr u32 k_lod_tiers = 0b1111u;

/// How many categories `Category` names. `Settings`' masks are bit `1 << category`.
inline constexpr u32 k_category_count = 6;

/// "No element" and "no depth": an index or a distance that names nothing.
inline constexpr u32 k_none = 0xFFFFFFFFu;

// ---- the defaults (ADR-0020) -------------------------------------------------------------------

/// A category's default strengths, with where each came from on
/// docs/experiments/support-strengths.md (today timber's alone: a library's transcription of the
/// standard, the standard itself not opened, and SOURCE-OWED: stated choices until the library's
/// licence is read on its host's own page and the figures are read from it). All zero: no source
/// has been read for it yet, so the category defines no strength and is off by default. The two
/// strengths are characteristic values: the 5th percentile, which 95 pieces in 100 exceed, not an
/// average.
struct Strength {
  /// Compression PERPENDICULAR to the grain (timber's f_c,90,k), kPa (kN/m^2): what a bearing
  /// surface carries where one member sits on another and is pressed across its grain. It is
  /// **not** what a post carries along its own length: that is compression parallel to the grain
  /// (f_c,0,k), five to eight times this for timber, and no default records it yet.
  u32 bearing_kpa = 0;
  /// Bending strength (timber's f_m,k), kPa.
  u32 bending_kpa = 0;
  /// MEAN density (timber's rho_mean, not the characteristic rho_k), kg/m^3: the one for an
  /// element's mass when it is not stated.
  u32 density_kg_m3 = 0;
};

/// The default strengths of a category; all zero for one no source has been read for.
Strength strength_of(Category category) noexcept;

/// Whether elements of a category are destructible under these settings: the global switch on,
/// the category not forced off, and either forced on or a default strength recorded for it.
bool category_on(const Settings& settings, Category category) noexcept;

/// An element's weight in whole newtons: its mass times the standard acceleration of gravity,
/// 9.80665 m/s^2, rounded to nearest.
constexpr u64 weight_n(u32 mass_kg) noexcept {
  return (static_cast<u64>(mass_kg) * 980665u + 50000u) / 100000u;
}

/// What a bearing surface of a category carries by default, whole newtons: its compression
/// strength perpendicular to the grain times the area, rounded down and held to what a path can
/// record. 0 for a category with no recorded strength. The capacity of the contact between two
/// members, never of a post loaded along its grain.
u32 bearing_capacity_n(Category category, u32 area_cm2) noexcept;

// ---- what a graph is built from ----------------------------------------------------------------

/// One tagged element of an object: the caller's id for it, unique in the object, and its tag.
struct ElementDesc {
  u32 id = 0;
  Element tag;
};

/// One load path: `from` rests on `to`, which can take up to `capacity_n` newtons from it. Signed
/// so that a capacity below zero is refused rather than read as a large one.
struct PathDesc {
  u32 from = 0;
  u32 to = 0;
  i64 capacity_n = 0;
};

/// One object: its elements, its paths, and ADR-0020's per-object flag.
struct ObjectDesc {
  std::span<const ElementDesc> elements;
  std::span<const PathDesc> paths;
  bool indestructible = false;
};

/// What a build did. The first five are answers; the rest are refusals of malformed input, and
/// every refusal leaves the graph empty.
enum class BuildStatus : u8 {
  built = 0,
  /// The global switch is off: no graph, and no element was read.
  switched_off = 1,
  /// The object is Indestructible, or every element of it is: no graph.
  indestructible = 2,
  /// Every element's category is off (or the element Indestructible): no graph.
  category_off = 3,
  /// The object has no tagged element: no graph.
  no_elements = 4,

  /// Two elements share an id. `index`: the second one's place in `elements`.
  duplicate_element = 16,
  /// A path names an element the object does not have: an edge to nothing. `index`: the path.
  path_to_nothing = 17,
  /// A path from an element to itself.
  path_to_itself = 18,
  /// Two paths join the same pair in the same direction.
  duplicate_path = 19,
  /// A capacity below zero.
  negative_capacity = 20,
  /// A capacity past what a path records (2^32 - 1 newtons).
  capacity_too_large = 21,
  /// An element tagged `grounded` rests on another: it would carry nothing there.
  grounded_has_support = 22,
  /// No element rests on the ground, so nothing could be held up.
  no_ground = 23,
  /// More elements or paths than a 32-bit index names (2^32 - 2 of either). Nothing was read.
  too_many = 24,
};

constexpr bool is_refusal(BuildStatus status) noexcept { return static_cast<u8>(status) >= 16; }

struct BuildResult {
  BuildStatus status = BuildStatus::built;
  /// For a refusal, the offending element's or path's index in its span; otherwise 0.
  u32 index = 0;
};

// ---- the graph ---------------------------------------------------------------------------------

/// One element, 24 bytes. Nodes are sorted by `id`, so an element's index is its rank and every
/// list the module returns in index order is in id order.
struct Node {
  u32 id;
  u32 mass_kg;
  /// Where its supports start in the edges, which are sorted by (`from`, `to`); the next node's
  /// value ends them (there is one node past the last for that).
  u32 first_support;
  /// Where its dependents start in the dependents' list, the edges that rest on it.
  u32 first_dependent;
  /// Which ring it belongs to: the elements that, as built, each rest on every other through
  /// some chain of paths (a strongly connected component; one element alone for most). Rings are
  /// numbered ground first: a path between two rings leads from a higher number to a lower.
  u32 ring;
  /// `k_node_*` bits, and the category in bits 8 to 15.
  u32 flags;
};

inline constexpr u32 k_node_grounded = 1u << 0;  // a path that reaches it has reached the ground
inline constexpr u32 k_node_fixed = 1u << 1;     // Indestructible or its category off: no damage

/// One load path, 12 bytes: node `from` rests on node `to`.
struct Edge {
  u32 from;
  u32 to;
  u32 capacity_n;
};

/// An object's support graph: compressed adjacency in three flat arrays, immutable once built,
/// shared by every instance of the object. Empty for an object that is off.
class Graph {
 public:
  /// Builds the graph of an object under the settings, replacing what was here. An object that
  /// is off (the status says which way) or refused leaves the graph empty: zero bytes.
  BuildResult build(const ObjectDesc& object, const Settings& settings);

  bool empty() const noexcept { return nodes_.empty(); }
  u32 element_count() const noexcept {
    return nodes_.empty() ? 0u : static_cast<u32>(nodes_.size() - 1);
  }
  u32 path_count() const noexcept { return static_cast<u32>(edges_.size()); }

  /// The heap bytes the graph holds. 0 for an object that is off.
  usize bytes() const noexcept;

  /// A hash of the nodes and edges: the same object under the same settings, the same number.
  u64 hash() const noexcept { return hash_; }

  /// The index of the element with this id, or `k_none`.
  u32 find(u32 id) const noexcept;

  /// The elements in id order, without the one past the end.
  std::span<const Node> nodes() const noexcept { return {nodes_.data(), element_count()}; }
  std::span<const Edge> edges() const noexcept { return {edges_.data(), edges_.size()}; }

  /// The edges out of a node (what it rests on) and the indices of the edges into it (what rests
  /// on it), each in the other end's id order.
  std::span<const Edge> supports(u32 node) const noexcept {
    return {edges_.data() + nodes_[node].first_support,
            nodes_[node + 1].first_support - nodes_[node].first_support};
  }
  std::span<const u32> dependents(u32 node) const noexcept {
    return {dependents_.data() + nodes_[node].first_dependent,
            nodes_[node + 1].first_dependent - nodes_[node].first_dependent};
  }

 private:
  Vector<Node> nodes_;
  Vector<Edge> edges_;
  Vector<u32> dependents_;
  u64 hash_ = 0;
};

// ---- one instance's state and the query --------------------------------------------------------

enum class ElementStatus : u32 {
  standing = 0,
  /// Destroyed by a damage.
  destroyed = 1,
  /// Found unsupported by a query and reported in a group.
  fallen = 2,
};

/// One element's state, 16 bytes with no padding, hashed as its bytes.
struct ElementState {
  /// What it carries, newtons: its own weight and every share that reaches it. 0 unless standing.
  u64 load_n;
  /// Paths to the ground by the shortest way with capacity left; 0 on the ground, `k_none`
  /// unless standing.
  u32 depth;
  ElementStatus status;
};

/// A path a query broke, by its elements' ids.
struct BrokenPath {
  u32 from;
  u32 to;
};

/// A query's answer, owned by the caller and reused, so a warm one allocates nothing.
struct Report {
  /// The elements no longer held up, group after group. A group is what still hangs together
  /// (elements joined by paths with capacity left); its elements are in id order and the groups
  /// are in the order of their smallest id.
  Vector<u32> elements;
  /// Group g is `elements[group_begin[g]]` up to `elements[group_begin[g + 1]]`.
  Vector<u32> group_begin;
  /// The paths whose share exceeded their capacity, round by round and within a round in
  /// (`from`, `to`) order.
  Vector<BrokenPath> broken;
  /// How many times the query came to an element. Finding which supports bear an element it came
  /// to looks at each of them once more, one path down, and that look is not counted.
  u64 visits = 0;
  /// How many times it went round: once, and once more for each time paths broke. Nothing caps
  /// it but the object's paths, since every round but the last breaks at least one.
  u32 rounds = 0;

  u32 group_count() const noexcept {
    return group_begin.empty() ? 0u : static_cast<u32>(group_begin.size() - 1);
  }
  std::span<const u32> group(u32 g) const noexcept {
    return {elements.data() + group_begin[g], group_begin[g + 1] - group_begin[g]};
  }
  void clear() noexcept;
};

enum class DamageStatus : u8 {
  applied = 0,
  /// The object has no graph: it is off, and nothing was read.
  no_graph = 1,
  /// No element has this id.
  unknown_element = 2,
  /// The element is Indestructible or its category is off.
  fixed = 3,
  /// The element was destroyed or fell before.
  gone = 4,
};

/// The state of one instance of an object: per element what it carries and whether it stands, per
/// path the capacity left. Every query takes the graph the state was reset with.
class State {
 public:
  /// Sets every element standing and every path whole, then settles: an object that cannot carry
  /// itself as built breaks and drops what it must, reported in `as_built` (empty for a sound
  /// one). The one pass over the whole graph; every later query is local.
  void reset(const Graph& graph, Report& as_built);

  /// Destroys one element and reports what is no longer held up. The element itself is not in
  /// the groups: it is gone, not fallen.
  DamageStatus destroy(const Graph& graph, u32 element, Report& report);

  /// Destroys several elements at once: one query, as if they went in the same instant. The
  /// first element that cannot be destroyed is the status and nothing is changed.
  DamageStatus destroy(const Graph& graph, std::span<const u32> elements, Report& report);

  /// Takes `loss_n` newtons of capacity from every path with capacity left that the element
  /// rests on or bears (none below zero), and reports what that brings down.
  DamageStatus weaken(const Graph& graph, u32 element, u32 loss_n, Report& report);

  /// A hash of the graph and this state. The same damages on the same object, the same number
  /// on every machine.
  u64 hash(const Graph& graph) const noexcept;

  /// Recomputes every depth and load from the standing elements and the capacities, linearly,
  /// and holds the state to it: true when they agree, no standing element is cut off from the
  /// ground and no path carries more than it has left. The tests call it after every query.
  bool check(const Graph& graph) const;

  /// One element's state, by id. An unknown id is destroyed-and-empty.
  ElementState element(const Graph& graph, u32 id) const noexcept;
  /// The capacity a path has left, or 0 when there is no such path.
  u32 capacity_left(const Graph& graph, u32 from, u32 to) const noexcept;
  /// Whether the last query came to this element, as `Report::visits` counts it.
  bool visited(const Graph& graph, u32 id) const noexcept;

  /// The heap bytes the state holds, scratch included. 0 for an object that is off.
  usize bytes() const noexcept;

 private:
  struct Mark {
    u32 up;     // the round it joined the set whose depth is repaired
    u32 down;   // the round it joined the set whose load is recomputed
    u32 push;   // the round it joined the set whose shares are dealt
    u32 touch;  // the query that last read it
    u32 fell;   // the query it fell in
    u32 local;  // its place among that query's fallen
  };

  bool standing(u32 node) const noexcept {
    return elements_[node].status == ElementStatus::standing;
  }
  bool bears(const Graph& graph, u32 node, u32 edge) const noexcept;
  void touch(u32 node) noexcept;
  void begin_query(Report& report) noexcept;
  void resolve(const Graph& graph, Report& report);
  void group_fallen(const Graph& graph, Report& report);

  // Hashed.
  Vector<ElementState> elements_;
  Vector<u32> capacity_;

  // Scratch, never hashed. The marks are sized at reset; the lists grow to what a query pushes
  // and keep it.
  Vector<Mark> marks_;
  Vector<u32> seeds_up_;
  Vector<u32> seeds_down_;
  Vector<u32> up_;
  Vector<u32> down_;
  Vector<u32> pushers_;
  Vector<u32> breaking_;
  Vector<u32> fallen_;
  Vector<u64> heap_;
  u64 visits_ = 0;
  u32 round_ = 0;
  u32 query_ = 0;
};

}  // namespace engine::support

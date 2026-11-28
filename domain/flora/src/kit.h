#pragma once

// The species solvers' shared kit (docs/subsystems/flora.md, "Determinism"): f64 vectors rounded to
// the mesh's f32 once, the splitmix64 streams, the emitter that writes a vertex with its motion
// attributes, and the two shapes the branching species are made of — a tube along a grown axis
// (trunk and branches) and a spray of cards on a twig (leaves and needles). Internal to the module.
//
// Everything here is IEEE `+ - * /` and `sqrt` in f64 with the deterministic sines, so a mesh built
// from it is a function of its parameters' bits on every toolchain.

#include "skirt.h"

#include <core/math/deterministic.h>
#include <domain/assets/gltf.h>
#include <domain/flora/impostor.h>
#include <domain/flora/motion.h>
#include <domain/flora/trees.h>

#include <cmath>
#include <string_view>

namespace engine::flora::detail {

inline constexpr f64 k_pi = 3.14159265358979323846;
inline constexpr f64 k_degree = k_pi / 180.0;
inline constexpr f64 k_golden_angle = 2.39996322972865332;  // pi (3 - sqrt 5): 137.5 degrees

struct D3 {
  f64 x = 0.0;
  f64 y = 0.0;
  f64 z = 0.0;
};
inline D3 operator+(D3 a, D3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline D3 operator-(D3 a, D3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline D3 operator*(D3 a, f64 s) { return {a.x * s, a.y * s, a.z * s}; }
inline f64 dot(D3 a, D3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline D3 cross(D3 a, D3 b) {
  return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline f64 length_of(D3 a) { return std::sqrt(dot(a, a)); }
inline D3 normalized(D3 a) {
  const f64 length = std::sqrt(dot(a, a));
  return length > 0.0 ? a * (1.0 / length) : D3{0.0, 1.0, 0.0};
}
inline Vec3 to_f32(D3 a) {
  return Vec3{static_cast<f32>(a.x), static_cast<f32>(a.y), static_cast<f32>(a.z)};
}
inline D3 from_f32(Vec3 a) {
  return D3{static_cast<f64>(a.x), static_cast<f64>(a.y), static_cast<f64>(a.z)};
}
inline f64 lerp(f64 a, f64 b, f64 t) { return a + (b - a) * t; }
inline f64 clamp01(f64 t) { return t < 0.0 ? 0.0 : (t > 1.0 ? 1.0 : t); }
inline f64 smoothstep01(f64 t) {
  const f64 c = clamp01(t);
  return c * c * (3.0 - 2.0 * c);
}
inline constexpr D3 k_up{0.0, 1.0, 0.0};

// A unit vector perpendicular to `d`: the one nearest to `hint` (which must not be parallel).
inline D3 perpendicular(D3 d, D3 hint) { return normalized(hint - d * dot(hint, d)); }
// `v` turned by `angle` about the unit axis `axis` (Rodrigues).
inline D3 rotate(D3 v, D3 axis, f64 angle) {
  const f64 c = det::cos(angle);
  const f64 s = det::sin(angle);
  return v * c + cross(axis, v) * s + axis * (dot(axis, v) * (1.0 - c));
}

// splitmix64 (Steele, Lea and Flood 2014): every draw is integer arithmetic on the seed, and a
// draw's float is its top 53 bits scaled by a power of two, so it is exact on every target.
struct Rng {
  u64 state;
  explicit Rng(u64 seed) : state(seed) {}
  u64 next() {
    state += 0x9E3779B97F4A7C15ull;
    u64 z = state;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
  }
  f64 unit() { return static_cast<f64>(next() >> 11) * (1.0 / 9007199254740992.0); }  // [0, 1)
  f64 symmetric() { return unit() * 2.0 - 1.0; }                                      // [-1, 1)
};
// An independent stream: a part's draws never move another part's.
inline Rng stream_of(u64 seed, u64 stream) {
  Rng mix(seed ^ (stream * 0xD1B54A32D192ED03ull));
  return Rng(mix.next());
}

// Every vertex is emitted with the part it belongs to and its bend weight (motion.h): the part is
// set once per part, the weight per station along it.
// Cold build-time rules; no per-frame storage. Amplitudes are relative to the core radius.
struct WoodProfile {
  f64 collar = 0.0;
  f64 flare = 0.0;
  f64 fluting = 0.0;
  f64 oval = 0.0;
  f64 knots = 0.0;
  u64 seed = 1;
};

enum class LeafPlacement : u8 {
  spray,
  opposite_simple,
  alternate_simple,
  opposite_compound,
  alternate_compound
};

struct GrowthRules {
  LeafPlacement leaf_placement = LeafPlacement::spray;
  bool terminal_leaf = false;
  bool opposite = false;
  bool layered = false;
  bool irregular_stations = false;
  f64 crown_power = 0.9;
  f64 trunk_fraction = 1.0;  // decurrent scaffolds take over below the requested crown height
  f64 spray_lift = 1.0;
  f64 droop = 0.0;
  f64 renewal = 0.0;  // old crowns carry shoots farther in along existing scaffolds
  // Emission only: allocation, twig spacing and the triangle plan keep their original dimensions.
  f64 leaf_length_scale = 1.0;
  f64 leaf_width_scale = 1.0;
  // Zero preserves legacy solvers. Named profiles use green wood values, not dry specific gravity.
  f64 wood_rupture_mpa = 0.0;
  f64 wood_density = 0.0;
  WoodProfile wood{0.35, 0.3, 0.06, 0.04, 0.06, 1};
};

// First-order scaffold bound for a level pipe-model cantilever under its green self-weight:
// sigma = 2 rho g L^2 / r. Same 0.6 duration / 2 safety allowance as the ancient.
// This is not the ancient's recursive crown-load model (nor a wind/snow/platform load check).
inline f64 supported_length(f64 requested, f64 radius, const GrowthRules& rules) {
  if (rules.wood_rupture_mpa <= 0.0 || rules.wood_density <= 0.0) return requested;
  const f64 limit =
      std::sqrt(rules.wood_rupture_mpa * 1.0e6 * 0.3 * radius / (2.0 * rules.wood_density * 9.81));
  return requested < limit ? requested : limit;
}

bool solve_broadleaf_rules(const Broadleaf& params, const GrowthRules& rules, assets::MeshData& out,
                           TreeReport* report, std::string* error, Motion* motion,
                           TreeLevels* levels);
bool solve_conifer_rules(const Conifer& params, const GrowthRules& rules, assets::MeshData& out,
                         TreeReport* report, std::string* error, Motion* motion,
                         TreeLevels* levels);

struct Emitter {
  assets::MeshData& mesh;
  Motion& motion;
  u32 part = k_trunk_part;
  f64 weight = 0.0;
  WoodProfile wood{};
  // Optional meshing-only seat for an end-on scaffold joint. Its first ring is buried in
  // the parent's terminal wood; the structural axis and motion pivot remain unchanged.
  bool seated = false;
  D3 seat_origin{};
  D3 seat_tangent{};
  bool swept_seat = false;
  f64 seat_radius = 0.0;
  f64 seat_length = 0.0;  // zero preserves the legacy two-radius seat
  // The next tube is a tree's stem standing on the ground: `build_tube` carries it on below its
  // bottom ring as a skirt (`build_skirt`; flora.md, "The trunk's skirt", G201).
  bool skirt = false;
  u32 vertex(D3 position, D3 normal, f64 u, f64 v) {
    const u32 index = mesh.positions.size();
    mesh.positions.push_back(to_f32(position));
    mesh.normals.push_back(to_f32(normalized(normal)));
    mesh.uvs.push_back(Vec2{static_cast<f32>(u), static_cast<f32>(v)});
    motion.vertex_part.push_back(part);
    motion.vertex_weight.push_back(static_cast<f32>(clamp01(weight)));
    return index;
  }
  void triangle(u32 a, u32 b, u32 c) {
    mesh.indices.push_back(a);
    mesh.indices.push_back(b);
    mesh.indices.push_back(c);
  }
  // A triangle wound so that its face normal looks along `hint`.
  void face(u32 a, u32 b, u32 c, D3 hint) {
    const Vec3 nf =
        cross(mesh.positions[b] - mesh.positions[a], mesh.positions[c] - mesh.positions[a]);
    const f64 facing = static_cast<f64>(nf.x) * hint.x + static_cast<f64>(nf.y) * hint.y +
                       static_cast<f64>(nf.z) * hint.z;
    if (facing >= 0.0) {
      triangle(a, b, c);
    } else {
      triangle(a, c, b);
    }
  }
  // Opens a part: its record, and the part every vertex until the next one belongs to. Returns
  // its id.
  u32 begin_part(D3 pivot, D3 direction, f64 length, u32 parent) {
    part = motion.parts.size();
    geometry::ClusterFileMotionPart record;
    record.pivot = to_f32(pivot);
    record.direction = to_f32(normalized(direction));
    record.length = static_cast<f32>(length);
    record.parent = parent;
    motion.parts.push_back(record);
    weight = 0.0;
    return part;
  }
};

// **Foliage optics** (R164; flora.md, "Foliage optics";
// docs/experiments/foliage-two-sided-light.md): what this generator declares for its own thin
// parts. A broadleaf's leaf (and a fern's or a palm's frond) is a sheet that transmits about 0.8 of
// what it reflects in the green (a birch's two are "similar", Lukeš et al. 2013; broadleaf means
// over the visible 0.55 to 0.75, Majasalmi and Bright 2019); a conifer's needle card is needles all
// round its twigs, whose normals are a sphere's for most of the card, each passing about half what
// it reflects: a Norway spruce needle at 560 nm reflects 0.165 and transmits 0.085 in its first
// year, 0.139 and 0.059 after (Hovi et al. 2022, supplement table S1.5), 0.52 and 0.42 of it.
inline constexpr f32 k_leaf_transmission = 0.8f;
inline constexpr f32 k_needle_transmission = 0.47f;
inline constexpr f32 k_needle_spread = 0.8f;

// **The parts that transmit** (R240): the one table `material` below gives its optics from and the
// generator's foliage word reads (flora.cpp, `generator_foliage`, over a species' parts), so the
// word a scene's early compile asks is what the build makes. A part not named here (bark, a root's
// bark, a blade, a dead frond, a flower) carries none. The one exception is the date palm, whose
// solver makes its own materials (palm.cpp, `material`) with none although it has a "frond":
// `generator_foliage` holds it out by species, and flora_tests.cpp's loop over every species holds
// the word to the build.
struct PartOptics {
  std::string_view part;
  f32 transmission;
  f32 spread;
};
inline constexpr PartOptics k_part_optics[] = {{"leaf", k_leaf_transmission, 0.0f},
                                               {"frond", k_leaf_transmission, 0.0f},
                                               {"needles", k_needle_transmission, k_needle_spread}};
inline constexpr const PartOptics* part_optics(std::string_view part) noexcept {
  for (const PartOptics& row : k_part_optics)
    if (row.part == part) return &row;
  return nullptr;
}

inline assets::Material material(const char* name, Vec4 colour, f32 roughness, bool two_sided) {
  assets::Material m;
  m.name = name;
  m.base_color = colour;
  m.metallic = 0.0f;
  m.roughness = roughness;
  m.double_sided = two_sided;
  if (const PartOptics* optics = two_sided ? part_optics(name) : nullptr; optics != nullptr) {
    m.transmission = optics->transmission;
    if (optics->spread > 0.0f) m.normal_spread = optics->spread;
  }
  return m;
}

// ---- an axis grown from a bud -------------------------------------------------------------------
//
// A branch's centre line: `rows + 1` points from its base, each step `length / rows` along a
// direction that turns towards `pull` (the light, or gravity) by `pull` radians a metre — through
// the plane of the two, so the turn is a rotation and never a renormalized blend — and wanders by
// up to `wiggle` radians a step from the seed. Parallel-transported frames go with it, so a tube
// swept along it never twists.

struct RadiusKnot {
  f64 arc = 0;
  f64 radius = 0;
};
struct Axis {
  Vector<RadiusKnot> radii;  // cold branch-aware profile; empty keeps legacy linear taper
  Vector<D3> point;
  Vector<D3> tangent;
  Vector<D3> normal;  // a frame across the tangent, transported along it
  Vector<f64> arc;
  f64 length = 0.0;
  bool uniform_steps = true;
};

Axis grow_axis(D3 base, D3 direction, f64 length, u32 rows, D3 pull, f64 pull_per_m, f64 wiggle,
               Rng& rng);

// The point and tangent at `arc` along the axis, interpolated between its rows.
D3 axis_point(const Axis& axis, f64 arc);
D3 axis_tangent(const Axis& axis, f64 arc);

// The same axis at `rows` even steps, its frame transported anew: how a shoot grown at the
// structure's resolution is meshed at the budget's, so the budget never moves a shoot.
Axis resample_axis(const Axis& axis, u32 rows, f64 seat_length = 0.0);
D3 tube_sweep_offset(const Axis& axis, const Emitter& out, f64 arc, bool derivative);
f64 axis_radius(const Axis& axis, f64 r0, f64 r1, f64 arc);
// ---- a tube -------------------------------------------------------------------------------------
//
// A tapered closed tube along an axis: `sides` round (one seam column), the radius linear from `r0`
// at the base to `r1` at the tip, closed by a cone to the tip point. The base is open: a branch's
// base is inside its parent. UVs in metres — u round the circumference, v along the axis, plus
// `uv_offset` — so a tiled bark set (a `tile_m` repeat) lays on it unstretched (flora.md,
// "Materials"). Every vertex's weight is its row's arc over the axis's length. The caller opens the
// part.

inline u32 tube_triangles(u32 rows, u32 sides) { return rows * sides * 2 + sides; }
void build_tube(const Axis& axis, f64 r0, f64 r1, u32 sides, Vec2 uv_offset, Emitter& out,
                bool flat_tip = false);

// ---- the trunk's skirt (G201; skirt.h) ----------------------------------------------------------
//
// Under the ring of `sides + 1` vertices from `first`, round `centre` (the axis's foot): one ring
// of `sides + 1` vertices straight below it, appended after the tube it continues (its part, bend
// weight zero, the collar's normals, its u and its v in the trunk's metres continued below zero),
// open at the bottom, two triangles a side. Appended whole, so the mesh less its skirt is the mesh
// it was, vertex for vertex.
void build_skirt(u32 first, u32 sides, D3 centre, Emitter& out);

// ---- a spray of cards ---------------------------------------------------------------------------
//
// Leaves or needle bundles on a twig: the twig's centre line from `from` to the axis's tip divided
// into `cards` equal steps, and on each step two cards — one either side — whose base is that step
// of the centre line and which stand out from it at `angle` towards the tip, `lift` out of the
// spray's plane, `card_length` long. Consecutive cards share their centre-line vertices, so a
// spray is **one connected surface** the LOD builder can collapse along the twig (flora.md, "What
// the harness taught"), two-sided, and its UVs give every card the **full card** — card i spans
// u in [i, i + 1], one side v in [0, 1] and the other [0, -1] — so a one-leaf image (sampled with
// repeat) lies on each card whole. `side` is the spray's plane's lateral, perpendicular to the
// axis. Weights are each card's station on the axis.

inline u32 spray_triangles(u32 cards) { return cards * 4; }
void build_spray(const Axis& axis, f64 from, u32 cards, f64 card_length, f64 angle, f64 lift,
                 f64 droop, D3 side, Emitter& out);

// Independent blades on a supporting twig, or compound leaves on their own nonwoody rachises.
void build_simple_leaves(const Axis& axis, u32 pairs, f64 length, f64 width, f64 angle,
                         LeafPlacement placement, Rng& rng, Emitter& out);
void build_compound_leaves(const Axis& twig, u32 pairs, f64 length, f64 width, f64 angle,
                           LeafPlacement placement, Rng& rng, Emitter& out, bool rachises = false);
u32 compound_triangles(u32 pairs, bool terminal);

// ---- the second batch of species: the birch, the willow, the orchard tree, the ancient tree ----
//
// Added after everything above and changing none of it, so the palm's, the broadleaf's and the
// conifer's bytes stay pinned (flora.md, "Determinism").

// `grow_axis` whose turn towards `pull` starts only at arc `pull_from`: a shoot that runs straight
// for a stretch and then bends (the megaflora's limbs, a willow's arch). The wander applies along
// the whole axis, and the draws are the same two a step as `grow_axis`'s. With `pull_from` 0 it is
// `grow_axis`.
Axis grow_axis_after(D3 base, D3 direction, f64 length, u32 rows, D3 pull, f64 pull_per_m,
                     f64 pull_from, f64 wiggle, Rng& rng);

// The first `rows + 1` points of an axis, its length theirs: a hanging curtain cut where it would
// reach the ground. The steps stay even, so `axis_point` reads it as it reads any axis.
Axis truncate_axis(const Axis& axis, u32 rows);

// A child's direction: `angle` from the parent's tangent at `arc`, towards `azimuth` round it, and
// the unit radial it leaves along (the broadleaf's rule, for the species after it).
D3 branch_direction(const Axis& parent, f64 arc, f64 azimuth, f64 angle, D3* radial_out);

// The pipe model's radius: the root's times (tips over total)^(1/2.5).
f64 pipe_radius_of(f64 root_radius, f64 tips, f64 total);

// Opens a part as `Emitter::begin_part` does and records its structural row beside it
// (structure.h): its radius at the base and at the tip, and its flags.
u32 begin_structural_part(Emitter& out, D3 pivot, D3 direction, f64 length, u32 parent, f64 r0,
                          f64 r1, u32 flags);

// Flags `k_foliage` on the structural row of every part a vertex of the triangles in
// [`first_index`, `index_end`) of `mesh` rides — the leaf or needle cards — so the walker's push
// reaches a leafy twig or a needled branch as far as its leaves stand out (A45; flora.md, "The
// structural table"). Nothing where the motion carries no table.
void mark_foliage(const assets::MeshData& mesh, u32 first_index, u32 index_end, Motion& motion);

// A tube along a shoot's grown axis, resampled at `rows`, as its own structural part. Returns the
// part.
u32 emit_tube_part(Emitter& out, const Axis& axis, f64 r0, f64 r1, u32 rows, u32 sides, u32 parent,
                   u32 flags);

// A spray of cards along a shoot's grown axis as its own part, with no wood (radii zero), its plane
// laid level. Returns the part.
u32 emit_spray_part(Emitter& out, const Axis& axis, u32 parent, u32 cards, f64 card_length,
                    f64 angle, f64 lift, f64 droop);

// Replaces the normals of the vertices from `first_vertex` on with the area-weighted normals of
// the triangles from `first_index` on — how a spray's cards get a surface's normals.
void smooth_normals(assets::MeshData& mesh, u32 first_vertex, u32 first_index);

// ---- the allometric crown (G72; docs/experiments/tree-allometry.md, flora.md "Allometry") ------
//
// The recursion every converted species grows its crown with, from the shoots of its named orders
// (the broadleaf's trunk and limbs, the ancient tree's limbs past their runs and its trunk's top).
// A shoot of base radius R carries laterals along its distal part and a **leader** at its tip, and
// the children's cross-sections sum to the parent's with exponent `area_exponent` (the pipe model,
// da Vinci's rule): R^D = sum r_child^D, the leader taking `leader_share` of the area and the
// laterals the rest equally. The recursion stops where a shoot's thinnest child would fall below
// `twig_radius`: that shoot is a **terminal twig**, `twig_length` long whatever the tree's size
// (Corner's rules: the terminal unit is the species', not the tree's), and its leaves are cards of
// the species' own size. So the order count and the twig count follow from the sizes — about
// (R / r_twig)^D twigs — and a bigger tree is more tree, not a scaled-up one.
//
// The structure never depends on the budget: every shoot is grown once, from a stream of its own
// (its index in the depth-first order), and a plan only says how much of it is meshed. Shoots of a
// radius class at or above the part class are motion parts with grown axes (their count capped, so
// a tree has thousands of parts, not millions); every finer shoot is **folded** into its nearest
// part — a straight segment that rides the part at the station it leaves it, meshed as a tube or
// not at all by the plan, its leaves always.

inline constexpr u32 k_crown_none = 0xFFFFFFFFu;
inline constexpr u32 k_crown_terminal = 1u;       // a terminal twig: it carries leaves
inline constexpr u32 k_crown_part = 2u;           // a motion part with a grown axis
inline constexpr u32 k_crown_continuation = 16u;  // explicit continuation of a named stem
inline constexpr u32 k_crown_stem_relay = 8u;     // final scaffold(s) continue the stem
inline constexpr u32 k_crown_named = 4u;          // a shoot of the species' named orders

struct CrownSpec {
  bool opposite = false;    // paired lateral buds, successive pairs decussate
  f64 area_exponent = 2.0;  // D in R^D = sum r^D
  f64 leader_share = 0.3;   // the leader's share of a node's cross-section
  u32 laterals = 3;         // laterals on a shoot of the recursion (Rb - 1, capped)
  f64 length_ratio = 0.63;  // a child's length over its parent's
  f64 twig_radius = 0.004;
  f64 twig_length = 0.8;
  f64 branch_angle = 0.7;  // a lateral's angle from its parent, radians
  f64 leader_angle = 0.2;  // the leader's
  f64 upturn = 0.35;       // radians a shoot turns towards the light over its length
  f64 wander = 0.08;       // radians a grown step wanders
  f64 from = 0.3;          // laterals leave from this share of their parent's length on
  u32 part_cap = 2000;     // the most recursion shoots that are motion parts
  u64 seed = 1;
  u64 stream = 1000;  // the streams of the recursion's shoots start here
  // The pendulous habit (G81, the birch; zero for every other species, whose bytes it leaves as
  // they were): a shoot of radius class `droop_class` or finer leaves its parent turned towards the
  // ground by `droop` radians times (droop_class + 1 - class) / (droop_class + 1) — the branchlets
  // hang, their parents arch — never past straight down. No draw is added.
  f64 droop = 0.0;
  i32 droop_class = 0;
};

struct CrownNode {
  D3 base;
  D3 tip;
  D3 dir;  // the tangent at the base
  f64 r0 = 0.0;
  f64 r1 = 0.0;
  f64 length = 0.0;
  f64 parent_arc = 0.0;        // attachment station, independent of mesh resolution
  u32 parent = k_crown_none;   // index into the nodes
  u32 generation = 0;          // below the named orders
  i32 cls = 0;                 // radius class: twigs are 0, each class a pipe step thicker
  u32 axis = k_crown_none;     // index into the axes, for a named shoot or a part
  u32 part = k_crown_none;     // the part it is, or rides, set by the emission
  u32 carrier = k_crown_none;  // the part node a folded shoot rides (itself for a part)
  f64 weight = 0.0;            // where a folded shoot rides its part
  u32 cards = 0;               // a twig's leaf cards a side
  u32 flags = 0;
};

// A named shoot the recursion grows from: the cross-section its children share (its radius where
// they leave it), its laterals' count and length, and where they start.
struct CrownRoot {
  u32 node = 0;
  f64 radius = 0.0;
  u32 laterals = 0;
  f64 lateral_length = 0.0;  // the first lateral's; later ones shorter, the leader the last's
  f64 from = 0.25;
  f64 to = 0.95;
  f64 spread_scale = 1.0;
};

struct StemRelay {
  u32 stem = 0;
  u32 child = 0;
  f64 station = 0;
  f64 child_arc = 0;
  Axis mesh_axis;
};
struct Crown {
  Vector<StemRelay> relays;
  bool tapered = false;  // opt-in profiles also bury and sweep their branch bases
  LeafPlacement leaf_placement = LeafPlacement::spray;
  u64 leaf_seed = 1;
  f64 leaf_width = 0.8;  // independent leaf card width / length
  f64 leaf_length = 0.1;
  f64 emitted_width_ratio = 1.0;  // width scale / length scale; allocation width stays unchanged
  bool terminal_leaf = false;     // odd-pinnate compound sprays (ash), only at the finest leaf rung
  Vector<CrownNode> nodes;        // the named shoots first, then the recursion depth-first
  Vector<Axis> axes;
  Vector<u32> twigs;  // node indices of the terminal twigs, depth-first
  u32 first_recursion = 0;
  i32 part_class = 0;  // recursion shoots of this class and up are parts
  u32 recursion_parts = 0;
  u32 laterals =
      3;  // a recursion shoot's laterals: each merged level stands for laterals + 1 times the twigs
  u32 orders = 0;       // the most orders from the first named shoot to a twig, both counted
  f64 footprint = 0.0;  // m^2: shoot-tip hull, with a four-leaf-length-squared sapling area floor
  f64 card_step = 0.0;  // along a twig, one card's base
};

// The leader's radius under a node of base radius `radius`: what a root's own tube tapers to.
f64 crown_leader_radius(const CrownSpec& spec, f64 radius);

// Share named crown support with an explicit upper leader before growing recursion.
bool crown_allocate_upper(Crown& crown, Vector<CrownRoot>& roots, u32 stem, const CrownSpec& spec);
// Trim a mature stem and grow its explicit continuation smoothly before crown_grow.
void crown_finish_stem(Crown& crown, u32 stem, f64 exponent = 2.0);
void crown_join_relays(Crown& crown);
void crown_fit_motion(const Crown& crown, Motion& motion);
Axis crown_sample_stem(const Crown& crown, u32 stem, u32 rows);
Axis crown_sample_branch(const Crown& crown, u32 index, u32 rows, f64 seat_length);
void crown_bind_relays(Crown& crown, const Vector<u32>& first, u32 rows, u32 sides, u32 child_rows,
                       u32 child_sides, assets::MeshData& mesh, Motion& motion);
// Add the small residual axial shoot after crown_grow; never another recursive crown.
void crown_add_apex(Crown& crown, u32 stem, const CrownSpec& spec);
// Reconcile cross-sections, taper and attachment seats, parents first. Opt-in for broadleaf/birch.
void crown_taper(Crown& crown, f64 exponent);
void crown_seat(const Crown& crown, u32 node, Emitter& out);

// Adds a named shoot (with its grown axis) and returns its node.
u32 crown_add_named(Crown& crown, const Axis& axis, f64 r0, f64 r1, u32 parent);

// Grows the recursion from the roots, assigns the part class and fills the footprint.
void crown_grow(Crown& crown, const CrownSpec& spec, const Vector<CrownRoot>& roots,
                u32 named_generations);

// Distributes `cards` one-sided leaf cards over the twigs (as evenly as integers go, depth-first,
// each twig at most `cap` a side) and sets each twig's count a side.
void crown_distribute_leaves(Crown& crown, f64 cards, u32 cap);

// The spray's leaf spacing (G129 follow-up; flora.md, "Allometry"): a twig holds at most
// floor(length / `card_step`) cards a side, never more than `cap`, so a card keeps its
// species' area. `crown.card_step` must be set.
u32 crown_twig_room(const Crown& crown, const CrownNode& twig, u32 cap);

// The pipe model's leafy twigs (Shinozaki et al. 1964): a terminal shoot of base radius r is
// (r / twig_radius)^area_exponent unit pipes, each serving one twig's leaves. Where the twigs
// cannot hold `cards` (both sides) at the leaf spacing, the shoots' spare pipes leave them as
// short leafy twigs of the species' radius and length, spread over the crown by spare pipes, as
// many as the deficit needs and never more than the pipes allow. A crown whose twigs already hold
// the even distribution is not touched. Returns the twigs added; `crown.card_step` must be set.
u32 crown_add_leaf_twigs(Crown& crown, const CrownSpec& spec, f64 cards, u32 cap);

// `crown_distribute_leaves` where it fits every twig's room; otherwise the cards fill the twigs'
// rooms as evenly as integers go (a common level, the remainder spread over the twigs with room).
void crown_distribute_spaced(Crown& crown, f64 cards, u32 cap);

// How much of the structure a mesh carries (the ladder's rungs move these and nothing else).
struct CrownPlan {
  f64 edge_m = 0.12;  // a tube's circumference step: sides = 2 pi r / edge, 3 to `max_sides`
  u32 max_sides = 12;
  f64 row_m = 1.0;                // a part tube's rows: one per this many metres, 1 to 8
  i32 wood_class = 0;             // folded shoots of this class and up are tubes
  u32 merge = 0;                  // leaf cards merged this many generations up their twigs
  u32 halvings = 0;               // merged sprays' cards halved this many times
  bool flat_folded_tips = false;  // a closed polygon cap saves two triangles per fine tube
};

u32 crown_tube_sides(const CrownPlan& plan, f64 radius);
u32 crown_part_rows(const CrownPlan& plan, f64 length);

// The triangles a plan makes of the recursion (the named shoots are the species').
u32 crown_triangles(const Crown& crown, const CrownPlan& plan);

// The bark of the recursion: every part a tube and a part of its own, every folded shoot of the
// plan's classes a tube in its part. Parents first, so the part ids are dense; `structural` also
// records each part's structural row.
void crown_emit_wood(Crown& crown, const CrownPlan& plan, Emitter& out, bool structural);

// Where one spray of the leaves landed: the node it grows on (a twig, or with the plan's merge the
// sub-tree root), and its runs of the mesh's indices and vertices.
struct SprayRange {
  u32 node = 0;
  u32 first_index = 0;
  u32 index_count = 0;
  u32 first_vertex = 0;
  u32 vertex_count = 0;
};

// The leaves: a spray of the twig's cards on every leafy twig, `card_length` long with the step
// `crown.card_step` along it — or, with the plan's merge, one spray per sub-tree root standing for
// its twigs' leaves, its cards sized to the sub-tree's extent. Returns the longest card built.
// `sprays`, when given, receives every spray's ranges in emission order (the impostor chain's).
f64 crown_emit_leaves(const Crown& crown, const CrownPlan& plan, Emitter& out, f64 card_length,
                      f64 angle, f64 lift, f64 droop, Vector<SprayRange>* sprays = nullptr);

// ---- the impostor chain (R89; impostor.h, flora.md "The impostor chain") ----------------------
//
// Appended after everything above and changing none of it: a solver that is not asked for levels
// emits the bytes it did.

// The branch-group levels above the finest leaves: at step k every spray's leaves gather on their
// sub-tree root k orders further up (never past a part), and each sub-tree becomes **one card** in
// the plane its leaves lie nearest (the least-variance plane of their vertices), the size of their
// extent in it, sampling one of `spec.representatives` baked tiles. The cards are appended to the
// mesh past everything (with their motion: the root's carrier part), their triangles kept in the
// level's own indices. Stops where a step merges nothing more.
void crown_levels(const Crown& crown, const CrownPlan& plan, const Vector<SprayRange>& sprays,
                  const ImpostorSpec& spec, Emitter& out, TreeLevels& levels);

// The whole-tree impostor as the last level: four vertical planes through the trunk's axis 45
// degrees apart and one level plane at the crown's centre, each the size of the tree in it, each
// with a tile of its own view of the bark and the finest leaves (`mesh.indices` up to
// `levels.leaf_index_end`). Riding the trunk (`part`).
void tree_star(const ImpostorSpec& spec, u32 part, Emitter& out, TreeLevels& levels);

// The crown as `CrownShoot` rows (trees.h), in node order.
void crown_table(const Crown& crown, Vector<CrownShoot>& out);

// The one-sided area of the triangles from `first_index` on.
f64 triangles_area(const assets::MeshData& mesh, u32 first_index);

// ---- the understory (G75; flora.md "The understory") -------------------------------------------
//
// Added after everything above and changing none of it, so every tree's bytes stay pinned.

// `build_spray` with a card length per station: `lengths` holds `cards + 1` lengths, station k's
// cards that long — a fern's pinnae, longest below the middle and shortening to the tip, and a
// stipe of cards a few millimetres long that is the bare stalk drawn as a ribbon of the same
// surface. Every other rule is `build_spray`'s: one connected surface, the full card per image.
void build_spray_profile(const Axis& axis, f64 from, u32 cards, const Vector<f64>& lengths,
                         f64 angle, f64 lift, f64 droop, D3 side, Emitter& out);

// A blade: a strip along the axis's rows, `width` across at the base, its edges straight to 0.65
// of its length and closing to a point at the tip (so the rows between collapse first), its plane
// across `side`. UVs the full card: u across in [0, 1] at the base's width, v along in [0, 1].
// Weights are each row's arc over the length. `segments` quads, the last a triangle.
inline u32 blade_triangles(u32 segments) { return 2 * segments - 1; }
void build_blade(const Axis& axis, f64 width, D3 side, Emitter& out);

// A leaf card: a diamond from `base` out along `direction` for `length`, widest (`width`) at 0.35
// of it, its tip sunk by `droop` of the length, its plane across `side`. Two triangles, the UVs
// the full card. Every vertex's weight is the caller's.
inline constexpr u32 k_leaf_card_triangles = 2;
void build_leaf_card(D3 base, D3 direction, D3 side, f64 length, f64 width, f64 droop,
                     Emitter& out);

// Independent full-image quads on opposite nodes; the image's stalk is at bottom centre.
// Successive pairs rotate about the shoot. A separate seed stream never moves woody axes.
void build_opposite_leaves(const Axis& axis, u32 pairs, f64 length, f64 width, f64 angle, Rng& rng,
                           Emitter& out);

}  // namespace engine::flora::detail

#include "kit.h"

#include <core/base/assert.h>
#include <core/hash/hash.h>
#include <domain/flora/sward.h>
#include <domain/texture/texture_build.h>
#include <foundation/image/decode.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <utility>

namespace engine::flora {
namespace {
using namespace detail;
// Exact source ranges and missing density evidence: docs/experiments/grass-sward.md.
constexpr SwardProfile k_profiles[] = {
    {"tall_fescue", .05f, .70f, .003f, .013f, 3080, 3093, "open panicle"},
    {"perennial_ryegrass", .03f, .20f, .002f, .006f, 5815, 7414, "spike"},
    {"timothy", .04f, .20f, .003f, .009f, 0, 0, "spiciform panicle"},
    {"cocksfoot", .10f, .45f, .002f, .014f, 0, 0, "fascicled panicle"},
    {"wood_melick", .05f, .20f, .003f, .007f, 0, 0, "open panicle"},
    {"wavy_hairgrass", .05f, .20f, .0003f, .0008f, 0, 0, "open panicle"},
    {"bent", .02f, .15f, .001f, .004f, 0, 0, "open panicle"},
    {"red_fescue", .03f, .40f, .0005f, .001f, 0, 0, "panicle"},
    // G137: Kew GrassBase (Clayton et al.): Deschampsia cespitosa blades 10-60 cm x 2-5 mm, densely
    // caespitose; Nardus stricta blades 4-30 cm x 0.5-1 mm, caespitose (grass-sward.md).
    {"tufted_hairgrass", .10f, .60f, .002f, .005f, 0, 0, "open panicle"},
    {"mat_grass", .04f, .30f, .0005f, .001f, 0, 0, "one-sided spike"},
    // G238, a lawn's kinds (grass-kinds.md, "A lawn of several kinds (G238)"). Kentucky bluegrass:
    // blades 5-30 cm (Go Botany), 2-4 mm (NC State TurfFiles; Flora of New Zealand V's usual).
    {"kentucky_bluegrass", .05f, .30f, .002f, .004f, 0, 0, "panicle"},
    // Creeping bentgrass: blades 2-10 cm x 2-5 mm (Go Botany; NC State TurfFiles' 2-5 mm).
    {"creeping_bentgrass", .02f, .10f, .002f, .005f, 0, 0, "panicle"},
    // Chewings fescue, the red fescue with no rhizomes: the species' blades 2-25 cm x 0.3-0.7 mm,
    // round in section (Flora of New Zealand V, Festuca rubra).
    {"chewings_fescue", .02f, .25f, .0003f, .0007f, 0, 0, "panicle"},
    // Hard fescue: blades 8-30 cm, plicate, 0.4-0.6 mm wide (Aiken and others, DELTA).
    {"hard_fescue", .08f, .30f, .0004f, .0006f, 0, 0, "panicle"},
    // Annual bluegrass: blades 1-10 cm x 1-6 mm (Go Botany).
    {"annual_bluegrass", .01f, .10f, .001f, .006f, 0, 0, "panicle"},
};
// G261, `species_habit` (grass-kinds.md, "A shoot that stands as its species does (G261)"): the
// share of a leaf's length its erect sheath holds, the angle from upright at which the blade
// leaves it for a shoot's youngest leaf and for its oldest, and the oldest's droop. Mat-grass's
// blades are hard and spread at right angles to the sheath at maturity (Flora of New Zealand V).
// Red fescue's 5 and 40 are chosen: what was read (Go Botany) is the flag leaf's, the culm's
// topmost, upright or under 45 degrees out from the stem, which bounds no vegetative leaf; with
// the jitter and the droop the oldest blade can leave its collar past 45. Bent's stance was not
// read and takes red fescue's. The sheath's share and the droop are chosen.
struct SwardHabit {
  std::string_view species;
  f64 sheath, young_deg, old_deg, droop;
};
constexpr SwardHabit k_habits[] = {
    {"red_fescue", .25, 5, 40, .15},
    {"bent", .25, 5, 40, .15},
    {"mat_grass", .30, 10, 80, 0},
};
constexpr f64 k_habit_jitter_deg = 8;  // chosen: a leaf's own spread about its rank's angle
const SwardHabit* sward_habit(std::string_view species) noexcept {
  for (const SwardHabit& h : k_habits)
    if (h.species == species) return &h;
  return nullptr;
}
struct Blade {
  D3 root, heading;
  f64 length, width, lean, droop, twist;
  // G261: with a sheath, the leaf rises straight for `sheath` of its axis and its blade leaves at
  // the angle whose sine and cosine these are; with none, today's lean and droop from the root.
  f64 sheath = 0, collar_sin = 0, collar_cos = 1;
  f64 tip = 1;
  u32 group;
  u8 hue, age;
  u32 shoot =
      0;  // G255: the leaves of one shoot share it (a sliver's coarse blade stands for them)
  u32 crown = 0;  // G256: the leaves of one crown share it (`coarse_crown`'s blade stands for them)
  u8 kind = 0;    // G238: the leaf's kind in the recipe's mix, 0 the lead
};
// What fit_lods scales in one coarse blade: its rows of edge pairs, and whether a pointed tip
// follows.
struct CoarseShape {
  u32 pairs;
  bool apex;
};
SwardCoverage measure_sward_impl(const assets::MeshData& mesh, const TreeLevels& levels,
                                 const image::Image& card_image, u32 pixels, u32 first, u32 end,
                                 f64 across = .8660254037844386, f64 up = .5);
void fit_lods(assets::MeshData& mesh, TreeLevels& levels, u32 coarse_first,
              const Vector<CoarseShape>& shapes);

// A quadratic centre line, normalized to the requested polyline arc length. Both rungs use
// these same fine samples, so lowering tessellation does not redraw the plant's random choices.
Axis blade_axis(const Blade& b) {
  Axis axis;
  constexpr u32 rows = 24;
  f64 arc = 0;
  for (u32 r = 0; r <= rows; ++r) {
    const f64 t = static_cast<f64>(r) / rows;
    D3 p = k_up * (t - b.droop * t * t) + b.heading * (b.lean * t * t);
    D3 tangent = k_up * (1 - 2 * b.droop * t) + b.heading * (2 * b.lean * t);
    if (b.sheath > 0) {
      // G261: up the sheath, then the blade from its top at the collar's angle, drooping.
      const f64 s = b.sheath, u = t <= s ? 0 : (t - s) / (1 - s);
      p = k_up * std::min(t, s) +
          (k_up * (u * b.collar_cos - b.droop * u * u) + b.heading * (u * b.collar_sin)) * (1 - s);
      tangent = t <= s ? k_up : k_up * (b.collar_cos - 2 * b.droop * u) + b.heading * b.collar_sin;
    }
    if (r != 0) arc += length_of(p - axis.point.back());
    axis.point.push_back(p);
    axis.tangent.push_back(normalized(tangent));
    axis.normal.push_back(normalized(cross(b.heading, k_up)));
    axis.arc.push_back(arc);
  }
  const f64 scale = b.length / arc;
  for (u32 r = 0; r <= rows; ++r) {
    axis.point[r] = b.root + axis.point[r] * scale;
    axis.arc[r] *= scale;
  }
  axis.length = b.length;
  return axis;
}

// Defoliation removes the upper axis, retaining the original taper and a full-width cut end.
// Keep the first upward crossing, removing the detached tip even when an outer leaf arches down.
void clip_blade(Blade& b, Axis& axis, f64 height) {
  if (!(height > 0)) return;
  for (u32 r = 1; r < axis.point.size(); ++r) {
    if (axis.point[r].y < height) continue;
    const f64 t = (height - axis.point[r - 1].y) / (axis.point[r].y - axis.point[r - 1].y);
    axis.point[r] = axis.point[r - 1] + (axis.point[r] - axis.point[r - 1]) * t;
    axis.tangent[r] = normalized(axis.tangent[r - 1] * (1 - t) + axis.tangent[r] * t);
    axis.arc[r] = lerp(axis.arc[r - 1], axis.arc[r], t);
    axis.length = axis.arc[r];
    b.tip = axis.length / b.length;
    b.length = axis.length;
    axis.point.resize(r + 1);
    axis.tangent.resize(r + 1);
    axis.normal.resize(r + 1);
    axis.arc.resize(r + 1);
    return;
  }
}

void ribbon(const Blade& b, const Axis& fine, u32 segments, f64 width_scale, Emitter& emit) {
  const u32 first = emit.mesh.positions.size();
  for (u32 r = 0; r <= segments; ++r) {
    // Both rungs include the taper shoulder: uniform samples lost leaf area at two segments.
    const f64 t = r == segments ? 1
                                : (b.tip > .65 ? .65 / b.tip * r / (segments - 1)
                                               : static_cast<f64>(r) / segments);
    const f64 arc = t * fine.length;
    u32 row = 1;
    while (row + 1 < fine.arc.size() && fine.arc[row] < arc)
      ++row;
    const f64 blend = (arc - fine.arc[row - 1]) / (fine.arc[row] - fine.arc[row - 1]);
    const D3 point = fine.point[row - 1] + (fine.point[row] - fine.point[row - 1]) * blend;
    const D3 tangent = normalized(fine.tangent[row - 1] * (1 - blend) + fine.tangent[row] * blend);
    D3 side = rotate(normalized(cross(b.heading, k_up)), tangent, b.twist * t);
    if (r == segments && b.tip < 1) side = normalized(D3{side.x, 0, side.z});
    const D3 normal = normalized(cross(side, tangent));
    emit.weight = t;
    if (r == segments && b.tip == 1) {
      emit.vertex(point, normal, .5, 1);
    } else {
      const f64 natural_t = t * b.tip;
      const f64 taper = natural_t <= .65 ? 1 : (1 - natural_t) / .35;
      const D3 half = side * (b.width * width_scale * taper * .5);
      emit.vertex(point - half, normal, 0, t);
      emit.vertex(point + half, normal, 1, t);
    }
  }
  for (u32 r = 0; r < segments; ++r) {
    const u32 a = first + r * 2;
    emit.triangle(a, a + 1, a + 2);
    if (r + 1 < segments || b.tip < 1) emit.triangle(a + 1, a + 3, a + 2);
  }
}

// G255 (grass-kinds.md, section 6): a leaf as one triangle, the base `width` across the leaf's
// first direction and the apex its tip, a straight chord of the curved axis; a cut leaf ends in a
// flat edge at the width the ribbon keeps there, two triangles. Same winding and normal sense as
// `ribbon`.
void sliver(const Blade& b, const Axis& fine, f64 width, Emitter& emit) {
  const u32 first = emit.mesh.positions.size();
  const D3 base = fine.point.front();
  const D3 top = fine.point.back();
  const D3 side = normalized(cross(b.heading, k_up));
  const D3 chord = top - base;
  const D3 along = length_of(chord) > 1e-9 ? normalized(chord) : k_up;
  const D3 normal = normalized(cross(side, along));
  const D3 half = side * (width * .5);
  emit.weight = 0;
  emit.vertex(base - half, normal, 0, 0);
  emit.vertex(base + half, normal, 1, 0);
  emit.weight = 1;
  if (b.tip < 1) {
    const f64 taper = b.tip <= .65 ? 1 : (1 - b.tip) / .35;
    const D3 flat = normalized(D3{side.x, 0, side.z}) * (width * taper * .5);
    emit.vertex(top - flat, normal, 0, 1);
    emit.vertex(top + flat, normal, 1, 1);
    emit.triangle(first, first + 1, first + 2);
    emit.triangle(first + 1, first + 3, first + 2);
  } else {
    emit.vertex(top, normal, .5, 1);
    emit.triangle(first, first + 1, first + 2);
  }
}

// G256 (`shared_base`): a leaf as one triangle from its shoot's base edge, the two vertices at
// `base` that the shoot's first leaf emitted across `side`, to the leaf's own tip; a cut leaf ends
// in a flat edge at its own width, two triangles. A grass shoot's leaves stand in two ranks in one
// plane, so one base edge serves them all. Same winding and normal sense as `sliver`.
void sliver_from(const Blade& b, const Axis& fine, u32 base, D3 side, Emitter& emit) {
  const u32 first = emit.mesh.positions.size();
  const D3 top = fine.point.back();
  const D3 chord = top - fine.point.front();
  const D3 along = length_of(chord) > 1e-9 ? normalized(chord) : k_up;
  const D3 normal = normalized(cross(side, along));
  emit.weight = 1;
  if (b.tip < 1) {
    const f64 taper = b.tip <= .65 ? 1 : (1 - b.tip) / .35;
    const D3 flat = normalized(D3{side.x, 0, side.z}) * (b.width * taper * .5);
    emit.vertex(top - flat, normal, 0, 1);
    emit.vertex(top + flat, normal, 1, 1);
    emit.triangle(base, base + 1, first);
    emit.triangle(base + 1, first + 1, first);
  } else {
    emit.vertex(top, normal, .5, 1);
    emit.triangle(base, base + 1, first);
  }
}

void card(const BakeView& view, u32 tile, u32 columns, u32 rows, u32 px, Emitter& emit) {
  const u32 first = emit.mesh.positions.size();
  const f64 u0 = (static_cast<f64>((tile % columns) * px) + 1) / (columns * px);
  const f64 v0 = (static_cast<f64>((tile / columns) * px) + 1) / (rows * px);
  for (u32 v = 0; v < 2; ++v) {
    for (u32 u = 0; u < 2; ++u) {
      const f64 a = static_cast<f64>(u ? view.u_max : view.u_min);
      const f64 b = static_cast<f64>(v ? view.v_max : view.v_min);
      const D3 p = from_f32(view.origin) + from_f32(view.u_axis) * a + from_f32(view.v_axis) * b;
      emit.weight = clamp01(p.y / static_cast<f64>(emit.motion.parts[emit.part].length));
      emit.vertex(p, from_f32(view.normal), u0 + static_cast<f64>(u * (px - 2)) / (columns * px),
                  v0 + static_cast<f64>(v * (px - 2)) / (rows * px));
    }
  }
  emit.triangle(first, first + 1, first + 2);
  emit.triangle(first + 1, first + 3, first + 2);
}
}  // namespace

std::span<const SwardProfile> sward_profiles() noexcept { return k_profiles; }
const SwardProfile* sward_profile(std::string_view name) noexcept {
  for (const auto& p : k_profiles)
    if (p.name == name) return &p;
  return nullptr;
}
namespace {
// A recipe's grown leaf: the profile's length at the middle of its growth range (G137's reading,
// shared by `sward_recipe_form` and G302's rule).
f64 sward_grown_length_m(const SwardProfile& profile, const Sward& p) noexcept {
  return lerp(static_cast<f64>(profile.length_min_m), static_cast<f64>(profile.length_max_m),
              .5 * (static_cast<f64>(p.growth_min) + static_cast<f64>(p.growth)));
}
}  // namespace
f64 sward_drawn_height_m(const Sward& params) noexcept {
  const SwardProfile* profile = sward_profile(params.species);
  if (profile == nullptr) return 0;
  const f64 grown = sward_grown_length_m(*profile, params);
  const f64 cut = static_cast<f64>(params.cut_height_m);
  return cut > 0 && cut < grown ? cut : grown;
}
f64 sward_default_leaf_floor_m(const Sward& params) noexcept {
  return sward_drawn_height_m(params) < k_sward_short_height_m ? k_sward_short_leaf_floor_m
                                                               : k_sward_leaf_floor_m;
}
f64 sward_leaf_floor_m(const Sward& params) noexcept {
  return params.leaf_floor_mm > 0 ? static_cast<f64>(params.leaf_floor_mm) / 1000.0
                                  : sward_default_leaf_floor_m(params);
}
f64 sward_drawn_width_scale(const SwardProfile& profile, f64 floor_m) noexcept {
  const f64 mean =
      .5 * (static_cast<f64>(profile.width_min_m) + static_cast<f64>(profile.width_max_m));
  return mean > 0 && mean < floor_m ? floor_m / mean : 1.0;
}
f64 sward_drawn_width_scale(const Sward& params) noexcept {
  const SwardProfile* profile = sward_profile(params.species);
  return params.species_width || profile == nullptr
             ? 1.0
             : sward_drawn_width_scale(*profile, sward_leaf_floor_m(params));
}
namespace {
// G238 (grass-kinds.md, "A lawn of several kinds (G238)"): one kind a patch draws, its profile and
// what its leaves are drawn wider by at the recipe's floor.
struct SwardKind {
  const SwardProfile* profile = nullptr;
  f64 widen = 1;
};
// The kinds a recipe draws, the lead first, and their count: one for a recipe that names no mix,
// whose lead is drawn exactly as before. The floor is the recipe's (its lead's height decides it).
// Assumes the recipe is in range.
u32 sward_kinds(const Sward& p, SwardKind (&out)[k_sward_mix_most + 1]) noexcept {
  ENGINE_ASSERT(p.mix.size() <= k_sward_mix_most, "a mix in range");
  const f64 floor_m = sward_leaf_floor_m(p);
  u32 n = 0;
  out[n++] = {sward_profile(p.species), sward_drawn_width_scale(p)};
  for (const SwardShare& s : p.mix) {
    const SwardProfile* profile = sward_profile(s.species);
    out[n++] = {profile, p.species_width ? 1.0 : sward_drawn_width_scale(*profile, floor_m)};
  }
  return n;
}
// A mix in range: a sod's, at most three kinds beside the lead, each a profile named once and not
// the lead, each share 0.01..0.99 and their sum at most 0.99, so the lead keeps at least 0.01.
bool sward_mix_in_range(const Sward& p) noexcept {
  if (p.mix.empty()) return true;
  if (p.mix.size() > k_sward_mix_most || p.tussock_spacing_m > 0) return false;
  f64 sum = 0;
  for (u32 k = 0; k < p.mix.size(); ++k) {
    const SwardShare& s = p.mix[k];
    if (sward_profile(s.species) == nullptr || s.species == p.species) return false;
    for (u32 j = 0; j < k; ++j)
      if (p.mix[j].species == s.species) return false;
    if (!(s.share >= .01f && s.share <= .99f)) return false;
    sum += static_cast<f64>(s.share);
  }
  // Shares are written as decimals and read as f32: each is within half an f32 ulp below 1 of what
  // was written (under 3e-8), so three are within 9e-8 of the written sum. 1e-6 of slack takes
  // every two-decimal mix that sums to 0.99 (.33 three times, .49 and .5) and still refuses 0.991.
  return sum <= .99 + 1e-6;
}
// G238: kind k's share of a patch's crowns: the mix's entry, or the lead's 1 minus their sum.
f64 sward_kind_share(const Sward& p, u32 k) noexcept {
  if (k > 0) return static_cast<f64>(p.mix[k - 1].share);
  f64 lead = 1;
  for (const SwardShare& s : p.mix)
    lead -= static_cast<f64>(s.share);
  return lead;
}
}  // namespace
bool sward_crown_kinds(const Sward& p, Vector<u8>& out) {
  out.clear();
  std::string why;
  if (!sward_in_range(p, why) || p.tussock_spacing_m > 0) return false;
  // `solve_sward`'s leaves and crowns for a sod.
  const u32 area = static_cast<u32>(p.cell_m * p.cell_m);
  const u32 count = std::max(2u, static_cast<u32>(p.blades_m2 * area * p.density));
  const u32 leaves_per_crown = p.leaves_per_tiller * p.tillers_per_clump;
  const u32 crowns = (count + leaves_per_crown - 1) / leaves_per_crown;
  out.assign(crowns, u8{0});
  if (p.mix.empty()) return true;
  // Each kind's crowns: its share of them rounded down, then one more each to the kinds with the
  // largest remainders, the earlier kind first on a tie, so the shares hold to a crown.
  const u32 kinds = static_cast<u32>(p.mix.size()) + 1;
  u32 crowns_of[k_sward_mix_most + 1]{};
  f64 rest[k_sward_mix_most + 1]{};
  u32 given = 0;
  for (u32 k = 0; k < kinds; ++k) {
    const f64 exact = sward_kind_share(p, k) * static_cast<f64>(crowns);
    crowns_of[k] = static_cast<u32>(std::floor(exact));
    rest[k] = exact - static_cast<f64>(crowns_of[k]);
    given += crowns_of[k];
  }
  for (; given < crowns; ++given) {
    u32 best = 0;
    for (u32 k = 1; k < kinds; ++k)
      if (rest[k] > rest[best]) best = k;
    ++crowns_of[best];
    rest[best] = -1;
  }
  u32 at = 0;
  for (u32 k = 0; k < kinds; ++k)
    for (u32 j = 0; j < crowns_of[k] && at < crowns; ++j)
      out[at++] = static_cast<u8>(k);
  // Dealt over the patch by a shuffle from the recipe's seed and variant, a stream of its own, so
  // no other draw of the patch moves.
  const u64 seed = p.seed ^ (static_cast<u64>(p.variant) * 0x9e3779b97f4a7c15ull);
  Rng deal = stream_of(seed ^ 0x6d6978ull, 1);  // "mix"
  for (u32 i = crowns; i-- > 1;) {
    const u32 j = static_cast<u32>(deal.next() % (static_cast<u64>(i) + 1));
    std::swap(out[i], out[j]);
  }
  return true;
}
f64 sward_height_scale_m(const Sward& p) noexcept {
  const SwardProfile* lead = sward_profile(p.species);
  if (lead == nullptr) return 0;
  f32 longest = lead->length_max_m;
  for (const SwardShare& s : p.mix)
    if (const SwardProfile* profile = sward_profile(s.species); profile != nullptr)
      longest = std::max(longest, profile->length_max_m);
  return static_cast<f64>(longest);
}
f64 sward_kind_drawn_width_scale(const Sward& p, u32 kind) noexcept {
  if (sward_profile(p.species) == nullptr || !sward_mix_in_range(p)) return 1;
  SwardKind kinds[k_sward_mix_most + 1];
  const u32 n = sward_kinds(p, kinds);
  return kind < n ? kinds[kind].widen : 1;
}
namespace {
// G265: whether leaf `i` of a sward drawn `widen` times its species' width is one of those drawn:
// the first, and from there the first index past each further multiple of `widen`, so
// ceil(count / widen) leaves stand for `count` at the same leaf area. Whole by index, never by
// position, so a crown's and a shoot's leaves stay contiguous and the drawn leaves keep their
// own roots, axes and lengths; the ranks of a shoot are taken in turn.
bool sward_leaf_kept(u32 i, f64 widen) noexcept {
  return widen <= 1 || i == 0 ||
         std::floor(static_cast<f64>(i) / widen) != std::floor(static_cast<f64>(i - 1) / widen);
}

// G137's tussock layout and G299's corner tile beside it: how many leaves a patch solves, how many
// of them are the turf between the crowns, and how many each crown holds. One function, so that
// the solve and `sward_crown_centres` count the same crowns. A sod has no crowns here.
struct TussockCounts {
  u32 count = 0;         // leaves solved
  u32 between = 0;       // of them, the turf between the crowns
  u32 crown_blades = 0;  // of them, the crowns' own
  u32 t_side = 1;        // the lattice's crowns a side
  u32 per_crown = 0;     // leaves a crown
  u32 t_crowns = 0;      // crowns
};
TussockCounts tussock_counts(const Sward& p, u32 corner_crowns) noexcept {
  const u32 area = static_cast<u32>(p.cell_m * p.cell_m);
  const bool tussock = p.tussock_spacing_m > 0;
  const f64 cell = static_cast<f64>(p.cell_m);
  TussockCounts c;
  c.count = std::max(2u, static_cast<u32>(p.blades_m2 * area * p.density));
  c.between =
      tussock ? static_cast<u32>(static_cast<f64>(c.count) * static_cast<f64>(p.between_share)) : 0;
  c.crown_blades = c.count - c.between;
  c.t_side = tussock
                 ? std::max(1u, static_cast<u32>(cell / static_cast<f64>(p.tussock_spacing_m) + .5))
                 : 1u;
  c.per_crown = (c.crown_blades + c.t_side * c.t_side - 1) / (c.t_side * c.t_side);
  c.t_crowns = tussock ? (c.crown_blades + c.per_crown - 1) / c.per_crown : 0;
  if (tussock && p.crown_pattern == CrownPattern::corners) {
    // G299 (sward-crowns-grounding.md, section 3.2): a crown holds what a crown holds at the mean
    // density, 1 / spacing^2, and a tile solves the crowns its pattern placed, so its leaves follow
    // its crowns and the set's mean is the lattice's. The turf between is the lattice's.
    const f64 spacing = static_cast<f64>(p.tussock_spacing_m);
    c.per_crown = std::max(
        1u, static_cast<u32>(static_cast<f64>(c.crown_blades) * spacing * spacing / (cell * cell) +
                             .5));
    c.t_crowns = corner_crowns;
    c.crown_blades = corner_crowns * c.per_crown;
    c.count = std::max(2u, c.crown_blades + c.between);
    c.between = c.count - c.crown_blades;
  }
  return c;
}

// ---- G299, the corner tiles (sward-crowns-grounding.md, section 3.2) ----------------------------
// The construction, in one cell of side `cell` (half `h`) and the inhibition distance `d`:
//  - a vertex's pattern stands in the square of side `cell` round it, at least d/2 inside it, so
//    two vertices' patterns are at least d apart and need not know each other;
//  - what is left is a band d wide along every line through the cells' middles. Within d/2 of an
//    edge the band is that edge's seam, a function of the edge's two corners: thrown against both
//    corners' patterns, and kept at least d/2 off the two diagonals through each of its vertices,
//    so the four seams round a vertex, which do not know each other, stay d apart;
//  - the rest of the bands in a cell, at least d/2 from its every edge, is the cell's cross: it
//    knows its four corners and so its four seams, and a neighbour's cross is d away.
// The page's first form took the seams to d from the edge; two seams round one vertex then came
// within sqrt(2) (h - 3d/2) of each other, under d for every d over 0.2265 of the cell, the tall
// tussock's 0.30 among them. The diagonals' margin leaves four slivers a seam with no crown, legs
// d (1 + 1/sqrt 2) - h where that is positive: 7.3e-5 m^2 each at the tall tussock's, none at the
// short tussock's.
constexpr f64 k_inv_sqrt2 = .70710678118654752440;
constexpr u32 k_crown_restarts = 8;  // fills of a region tried before its shortfall stands
constexpr u32 k_crown_throws = 256;  // throws for one crown within one fill
constexpr u64 k_crown_salt = 0x63726f776e706174ull;
struct TileSpec {
  f64 cell = 1, half = .5, d = .3, lambda = 4, core = 0, clump_share = 0, clump_m = 0;
  u64 seed = 1;
};
struct P2 {
  f64 u = 0, v = 0;
  bool offspring = false;
};
// A count with the mean `expected`: its floor, and one more with the fraction's chance.
u32 stochastic_count(f64 expected, Rng& rng) {
  const f64 whole = std::floor(expected);
  return static_cast<u32>(whole) + (rng.unit() < expected - whole ? 1u : 0u);
}
bool too_near(const Vector<P2>& crowns, f64 u, f64 v, f64 limit_sq) {
  for (const P2& c : crowns) {
    const f64 du = c.u - u, dv = c.v - v;
    if (du * du + dv * dv < limit_sq) return true;
  }
  return false;
}
// Fills a region with `asked` crowns by random sequential throws in its box [lo, hi]^2 held to
// `inside`: a crown is kept where nothing of `fixed` and nothing it placed is nearer than d, or,
// for an offspring, than the crowns' hard core. Up to k_crown_restarts fills, each from its own
// stream; the first that holds `asked` stands, else the one that held most.
template <class Inside>
void fill_region(const TileSpec& s, u64 key, u32 asked, f64 lo_u, f64 hi_u, f64 lo_v, f64 hi_v,
                 const Vector<P2>& fixed, const Inside& inside, Vector<P2>& out) {
  out.clear();
  if (asked == 0) return;
  Vector<P2> trial;
  for (u32 restart = 0; restart < k_crown_restarts; ++restart) {
    Rng rng = stream_of(s.seed ^ k_crown_salt, hash_combine(key, restart));
    trial.clear();
    for (u32 n = 0; n < asked; ++n) {
      const bool offspring = !trial.empty() && rng.unit() < s.clump_share;
      P2 parent{};
      if (offspring) parent = trial[static_cast<u32>(rng.next() % trial.size())];
      const f64 limit_sq = offspring ? s.core * s.core : s.d * s.d;
      for (u32 t = 0; t < k_crown_throws; ++t) {
        f64 u = 0, v = 0;
        if (offspring) {
          const f64 du = rng.symmetric() * s.clump_m, dv = rng.symmetric() * s.clump_m;
          if (du * du + dv * dv > s.clump_m * s.clump_m) continue;
          u = parent.u + du;
          v = parent.v + dv;
        } else {
          u = lo_u + (hi_u - lo_u) * rng.unit();
          v = lo_v + (hi_v - lo_v) * rng.unit();
        }
        if (!inside(u, v) || too_near(fixed, u, v, limit_sq) || too_near(trial, u, v, limit_sq))
          continue;
        trial.push_back(P2{u, v, offspring});
        break;
      }
    }
    if (trial.size() > out.size()) out = trial;
    if (out.size() == asked) return;
  }
}
u64 crown_key(u64 kind, u64 a, u64 b = 0, u64 c = 0, u64 e = 0) {
  return hash_combine(hash_combine(hash_combine(hash_combine(kind, a), b), c), e);
}
// One vertex's pattern for colour `colour`, in the vertex's frame (u along x, v along z).
void corner_pattern(const TileSpec& s, u32 colour, Vector<P2>& out) {
  const f64 reach = s.half - s.d * .5;
  Rng count_rng = stream_of(s.seed ^ k_crown_salt, crown_key(1, colour));
  const u32 asked = stochastic_count(s.lambda * (s.cell - s.d) * (s.cell - s.d), count_rng);
  const Vector<P2> none;
  fill_region(
      s, crown_key(2, colour), asked, -reach, reach, -reach, reach, none,
      [reach](f64 u, f64 v) { return u >= -reach && u <= reach && v >= -reach && v <= reach; },
      out);
}
// The legs of the slivers the diagonals' margin takes from a seam, 0 where it takes none.
f64 seam_sliver(const TileSpec& s) { return std::max(0.0, s.d * (1 + k_inv_sqrt2) - s.half); }
// One edge's seam, in the edge's frame: u along the edge from its first vertex (`a`, at -h) to its
// second (`b`, at +h), v across it; `orientation` 0 for an edge along x, 1 along z. `ca`, `cb`:
// the two vertices' patterns in their own frames. `asked` returns what it asked for.
void seam_pattern(const TileSpec& s, u32 orientation, u32 a, u32 b, const Vector<P2>& ca,
                  const Vector<P2>& cb, Vector<P2>& out, u32& asked) {
  Vector<P2> fixed;
  // A vertex frame's x and z are the edge frame's u and v along x, and v and u along z.
  for (const P2& c : ca)
    fixed.push_back(orientation == 0 ? P2{c.u - s.half, c.v, c.offspring}
                                     : P2{c.v - s.half, c.u, c.offspring});
  for (const P2& c : cb)
    fixed.push_back(orientation == 0 ? P2{c.u + s.half, c.v, c.offspring}
                                     : P2{c.v + s.half, c.u, c.offspring});
  const f64 r = s.d * .5, margin = s.d * k_inv_sqrt2, sliver = seam_sliver(s);
  Rng count_rng = stream_of(s.seed ^ k_crown_salt, crown_key(3, orientation, a, b));
  asked = stochastic_count(s.lambda * (s.d * s.d - 2 * sliver * sliver), count_rng);
  const f64 h = s.half;
  fill_region(
      s, crown_key(4, orientation, a, b), asked, -r, r, -r, r, fixed,
      [r, h, margin](f64 u, f64 v) {
        const f64 au = u < 0 ? -u : u, av = v < 0 ? -v : v;
        return au <= r && av <= r && h - au - av >= margin;
      },
      out);
}
}  // namespace

f64 sward_crown_inhibition_m(const Sward& params) noexcept {
  return params.crown_inhibition_m > 0 ? static_cast<f64>(params.crown_inhibition_m)
                                       : 2.5 * static_cast<f64>(params.clump_radius_m);
}

namespace {
// G299: whether the inhibition distance in use fits the construction: at most 0.32 of the cell and
// covering at most 0.4 of the ground at the mean density, lambda pi (d/2)^2, which random
// sequential throws fill well short of their limit. Past (2 + sqrt 2)^-1 = 0.293 of the cell a
// seam loses four slivers of leg t = d (1 + 1/sqrt 2) - cell/2 to the diagonals' margin; at 0.32
// they take 4 t^2 = 0.0086 of the cell, and past sqrt 2 - 1 = 0.414 they meet and leave a grid of
// holes at the edges' middles (27 % of the cell empty at 0.45; sward-crowns-grounding.md, 3.2).
constexpr f64 k_crown_inhibition_cap = .32;
bool crown_inhibition_fits(const Sward& p) noexcept {
  const f64 d = sward_crown_inhibition_m(p), spacing = static_cast<f64>(p.tussock_spacing_m);
  return spacing > 0 && d <= static_cast<f64>(p.cell_m) * k_crown_inhibition_cap &&
         d * d * k_pi * .25 <= .4 * spacing * spacing;
}
}  // namespace

namespace {
// G263, a sod's crowns (grass-sward.md, "Every row of a sod holds its share (G263)"): `crowns`
// laid in `rows` rows over the cell, the first row and the last each within half a crown of the
// mean and no two rows more than one apart. With t = crowns / rows, row r starts at the crown
// nearest r t, floor(r t + 1/2), so the odd crowns are dealt over the rows at an even step and the
// pattern is centred: a row an edge has is as full as the one across the seam, on any quarter turn.
// Where every row holds `side` (crowns = rows * side) it is the row-by-row fill it replaces, crown
// k in row k / side at column k % side. Integers only, so the same rows from every toolchain; the
// largest product is 2 rows crowns, 9.5e7 for the most leaves a recipe may solve at one a crown
// (131,072 of them in 362 rows).
struct SodRows {
  u32 crowns = 0;
  u32 side = 1;  // the least with side * side >= crowns: a full row's crowns
  u32 rows = 1;
  // The first crown of row `row`; `crowns` for `rows` itself.
  u32 first(u32 row) const noexcept { return (2 * row * crowns + rows) / (2 * rows); }
  // The row crown `crown` stands in: the largest r with first(r) <= crown.
  u32 row_of(u32 crown) const noexcept { return (rows * (2 * crown + 1) - 1) / (2 * crowns); }
};
SodRows sod_rows(const Sward& p, u32 leaves) noexcept {
  const u32 leaves_per_crown = p.leaves_per_tiller * p.tillers_per_clump;
  SodRows r;
  r.crowns = (leaves + leaves_per_crown - 1) / leaves_per_crown;
  while (r.side * r.side < r.crowns)
    ++r.side;
  r.rows = (r.crowns + r.side - 1) / r.side;
  return r;
}
// Each crown drawn anywhere in its own box, its row's height by its share of the row's width. The
// draw is what leaves no line of crowns at the rows' pitch: a crown at the middle of its box would
// put one there.
void lay_sod_crowns(const Sward& p, const SodRows& r, Vector<SwardCrown>& out) {
  const u64 seed = p.seed ^ (static_cast<u64>(p.variant) * 0x9e3779b97f4a7c15ull);
  const f64 cell = static_cast<f64>(p.cell_m);
  out.reserve(r.crowns);
  for (u32 crown = 0; crown < r.crowns; ++crown) {
    Rng crng = stream_of(seed ^ 0x63726f776eull, crown + 1);
    const u32 row = r.row_of(crown);
    const u32 row_first = r.first(row);
    const u32 row_count = r.first(row + 1) - row_first;
    SwardCrown k;
    k.x = ((crown - row_first + crng.unit()) / row_count - .5) * cell;
    k.z = ((row + crng.unit()) / r.rows - .5) * cell;
    out.push_back(k);
  }
}
}  // namespace

bool sward_sod_crowns(const Sward& p, Vector<SwardCrown>& out, std::string* error) {
  out.clear();
  std::string why;
  if (!sward_in_range(p, why) || p.tussock_spacing_m > 0) {
    if (error != nullptr) *error = why.empty() ? "engine.flora.Sward is no sod (a tussock)" : why;
    return false;
  }
  lay_sod_crowns(p, sod_rows(p, tussock_counts(p, 0).count), out);
  return true;
}

bool sward_crown_centres(const Sward& p, Vector<SwardCrown>& out, SwardCrownReport* report,
                         Vector<SwardCrown>* known, std::string* error) {
  out.clear();
  if (report != nullptr) *report = {};
  if (known != nullptr) known->clear();
  std::string why;
  if (!sward_in_range(p, why) || p.tussock_spacing_m == 0) {
    if (error != nullptr) *error = why.empty() ? "engine.flora.Sward has no crowns (a sod)" : why;
    return false;
  }
  const f64 cell = static_cast<f64>(p.cell_m), half = cell * .5;
  if (p.crown_pattern == CrownPattern::lattice) {
    // G137's lattice, in the solve's own arithmetic (it reads its crowns from here), so a recipe
    // that names no pattern draws the bits it did.
    const TussockCounts c = tussock_counts(p, 0);
    const u64 seed = p.seed ^ (static_cast<u64>(p.variant) * 0x9e3779b97f4a7c15ull);
    const f64 crown_r = static_cast<f64>(p.clump_radius_m);
    for (u32 crown = 0; crown < c.t_crowns; ++crown) {
      Rng crng = stream_of(seed ^ 0x7475737365ull, crown + 1);
      const f64 s = cell / c.t_side;
      const f64 slack = std::max(0.0, s - 2 * crown_r) * .4;
      SwardCrown k;
      k.x = (crown % c.t_side + .5) * s - half + crng.symmetric() * slack;
      k.z = (crown / c.t_side + .5) * s - half + crng.symmetric() * slack;
      out.push_back(k);
    }
    if (report != nullptr) report->asked = report->placed = out.size();
    return true;
  }
  TileSpec s;
  s.cell = cell;
  s.half = half;
  s.d = sward_crown_inhibition_m(p);
  const f64 spacing = static_cast<f64>(p.tussock_spacing_m);
  s.lambda = 1.0 / (spacing * spacing);
  s.core = 2 * static_cast<f64>(p.clump_radius_m);
  s.clump_share = static_cast<f64>(p.crown_clump_share);
  s.clump_m = p.crown_clump_m > 0 ? static_cast<f64>(p.crown_clump_m)
                                  : 3 * static_cast<f64>(p.clump_radius_m);
  s.seed = p.seed;  // never the variant: every tile of the set shares its corners and seams
  // The corners' colours, c00 at (-h, -h), c10 at (+h, -h), c01 at (-h, +h), c11 at (+h, +h).
  u32 colour[4] = {0, 0, 0, 0};
  for (u32 k = 0, rest = p.crown_corners; k < 4; ++k, rest /= k_sward_crown_colours)
    colour[k] = rest % k_sward_crown_colours;
  Vector<P2> corner[4];
  for (u32 k = 0; k < 4; ++k)
    corner_pattern(s, colour[k], corner[k]);
  const auto put = [&](f64 x, f64 z, SwardCrownRegion region, bool offspring, bool own) {
    SwardCrown k;
    k.x = x;
    k.z = z;
    k.region = region;
    k.offspring = offspring;
    if (own)
      out.push_back(k);
    else if (known != nullptr)
      known->push_back(k);
  };
  // A vertex's crowns are this cell's where they stand on the cell's side of it, decided from the
  // crown's own offset, so that the four cells round the vertex share them out exactly.
  for (u32 k = 0; k < 4; ++k) {
    const f64 sx = (k & 1u) != 0 ? 1.0 : -1.0, sz = (k & 2u) != 0 ? 1.0 : -1.0;
    for (const P2& c : corner[k]) {
      const bool own = (sx < 0 ? c.u >= 0 : c.u < 0) && (sz < 0 ? c.v >= 0 : c.v < 0);
      put(sx * half + c.u, sz * half + c.v, SwardCrownRegion::corner, c.offspring, own);
    }
  }
  // The four edges: bottom (z = -h, c00 to c10) and top (z = +h, c01 to c11) along x; left
  // (x = -h, c00 to c01) and right (x = +h, c10 to c11) along z. The cell is on the edge's +v side
  // for the bottom and the left, its -v side for the top and the right.
  struct Edge {
    u32 orientation, a, b;
    f64 at;
    bool cell_on_plus;
  };
  const Edge edges[4] = {{0, 0, 1, -half, true},
                         {0, 2, 3, half, false},
                         {1, 0, 2, -half, true},
                         {1, 1, 3, half, false}};
  Vector<P2> seam[4];
  u32 seam_short[4] = {0, 0, 0, 0};
  for (u32 e = 0; e < 4; ++e) {
    const Edge& edge = edges[e];
    u32 asked = 0;
    seam_pattern(s, edge.orientation, colour[edge.a], colour[edge.b], corner[edge.a],
                 corner[edge.b], seam[e], asked);
    seam_short[e] = asked - seam[e].size();
    for (const P2& c : seam[e]) {
      const bool own = edge.cell_on_plus ? c.v >= 0 : c.v < 0;
      if (edge.orientation == 0)
        put(c.u, edge.at + c.v, SwardCrownRegion::seam, c.offspring, own);
      else
        put(edge.at + c.v, c.u, SwardCrownRegion::seam, c.offspring, own);
    }
  }
  // The cross knows every crown of its four corners and four seams, in the cell's frame.
  Vector<P2> fixed;
  for (u32 k = 0; k < 4; ++k) {
    const f64 sx = (k & 1u) != 0 ? 1.0 : -1.0, sz = (k & 2u) != 0 ? 1.0 : -1.0;
    for (const P2& c : corner[k])
      fixed.push_back(P2{sx * half + c.u, sz * half + c.v, c.offspring});
  }
  for (u32 e = 0; e < 4; ++e)
    for (const P2& c : seam[e])
      fixed.push_back(edges[e].orientation == 0 ? P2{c.u, edges[e].at + c.v, c.offspring}
                                                : P2{edges[e].at + c.v, c.u, c.offspring});
  const f64 r = s.d * .5, reach = half - r;
  Rng count_rng = stream_of(s.seed ^ k_crown_salt, crown_key(5, p.crown_corners));
  u32 asked = stochastic_count(s.lambda * (2 * s.d * (cell - s.d) - s.d * s.d), count_rng);
  // A seam's shortfall is its two cells' to make up, each crown with an even chance in each, so
  // the field's mean density holds.
  u32 carried = 0;
  for (u32 e = 0; e < 4; ++e)
    for (u32 n = 0; n < seam_short[e]; ++n)
      carried += count_rng.unit() < .5 ? 1u : 0u;
  asked += carried;
  Vector<P2> cross;
  fill_region(
      s, crown_key(6, p.crown_corners), asked, -reach, reach, -reach, reach, fixed,
      [r, reach](f64 u, f64 v) {
        const f64 au = u < 0 ? -u : u, av = v < 0 ? -v : v;
        return au <= reach && av <= reach && (au <= r || av <= r);
      },
      cross);
  for (const P2& c : cross)
    put(c.u, c.v, SwardCrownRegion::cross, c.offspring, true);
  if (report != nullptr) {
    report->asked = asked;
    report->placed = out.size();
    report->carried = carried;
    report->short_of = asked - cross.size();
  }
  return true;
}
bool sward_in_range(const Sward& p, std::string& error) {
  const char* field = nullptr;
  if (sward_profile(p.species) == nullptr)
    field = "species";
  else if (p.variant > 15)
    field = "variant (0..15)";
  else if (p.cell_m != 1 && p.cell_m != 2)
    field = "cell_m (1 or 2)";
  else if (p.blades_m2 < 16 || p.blades_m2 > (p.sliver ? 32768u : 1024u))
    field = "blades_m2 (16..1024, or 16..32768 with sliver)";
  else if ((p.coarse_crown || p.shared_base) && !p.sliver)
    field = "coarse_crown and shared_base (each needs sliver)";
  else if (p.species_habit && sward_habit(p.species) == nullptr)
    field = "species_habit (red_fescue, bent or mat_grass)";
  else if (!sward_mix_in_range(p))  // G238
    field =
        "mix (a sod's, at most 3 profiles besides species, each named once, each share "
        "0.01..0.99 and their sum at most 0.99)";
  else if (!(p.leaf_floor_mm == 0 ||
             (p.leaf_floor_mm >= k_sward_leaf_floor_min_mm && p.leaf_floor_mm <= 16.0f)))
    field = "leaf_floor_mm (0, or 2.5..16)";  // G298: under the owner's finest leaf is refused
  else if (p.leaf_floor_mm > 0 && p.species_width)
    field = "leaf_floor_mm and species_width (one or the other)";
  else if (p.caster_leaves == 1 || p.caster_leaves > 8 || (p.caster_leaves != 0 && p.sliver))
    field = "caster_leaves (0, or 2..8 without sliver)";  // G274
  else if (!(p.density >= .0625f && p.density <= 1))
    field = "density (0.0625..1)";
  else if (!(p.growth >= 0 && p.growth <= 1))
    field = "growth (0..1)";
  else if (!(p.growth_min >= 0 && p.growth_min <= p.growth))
    field = "growth_min (0..growth)";
  else if (p.leaves_per_tiller < 1 || p.leaves_per_tiller > 8)
    field = "leaves_per_tiller (1..8)";
  else if (p.tillers_per_clump < 1 || p.tillers_per_clump > 32)
    field = "tillers_per_clump (1..32)";
  else if (!(p.clumpiness >= 0 && p.clumpiness <= 1))
    field = "clumpiness (0..1)";
  else if (!(p.clump_radius_m >= 0 && p.clump_radius_m <= .25f))
    field = "clump_radius_m (0..0.25)";
  else if (!(p.cut_height_m >= 0 && p.cut_height_m <= 1))
    field = "cut_height_m (0..1)";
  else if (!(p.cut_variation >= 0 && p.cut_variation <= .9f))
    field = "cut_variation (0..0.9)";
  else if (!(p.tussock_spacing_m == 0 || (p.tussock_spacing_m >= .2f && p.tussock_spacing_m <= 1 &&
                                          p.tussock_spacing_m >= 2 * p.clump_radius_m)))
    field = "tussock_spacing_m (0, or 0.2..1 and at least 2 clump_radius_m)";
  else if (!(p.crown_base_m >= 0 && p.crown_base_m <= .3f) ||
           (p.crown_base_m > 0 && p.tussock_spacing_m == 0))
    field = "crown_base_m (0..0.3, a tussock's only)";
  else if (!(p.between_share >= 0 && p.between_share <= .9f) ||
           (p.between_share > 0 && p.tussock_spacing_m == 0))
    field = "between_share (0..0.9, a tussock's only)";
  else if (!(p.between_growth >= 0 && p.between_growth <= 1))
    field = "between_growth (0..1)";
  else if (!(p.straw_share >= 0 && p.straw_share <= 1))
    field = "straw_share (0..1)";
  else if (!(p.card_cutoff >= .05f && p.card_cutoff <= .95f))
    field = "card_cutoff (0.05..0.95)";
  else if (p.segments < 2 || p.segments > 3)
    field = "segments (2 or 3)";
  else if (p.triangle_budget > 100000)
    field = "triangle_budget (0..100000)";
  else if (p.card_px < 32 || p.card_px > 256 || (p.card_px & (p.card_px - 1)) != 0)
    field = "card_px (power of two 32..256)";
  // G299 (sward-crowns-grounding.md, section 3.2): the crown pattern's fields, a tussock's only.
  else if (p.crown_pattern == CrownPattern::corners && p.tussock_spacing_m == 0)
    field = "crown_pattern (corners is a tussock's only)";
  else if (p.crown_pattern == CrownPattern::corners && p.clump_radius_m == 0)
    field = "crown_pattern (corners needs a clump_radius_m above 0)";  // else d is 0
  else if (p.crown_pattern != CrownPattern::corners &&
           (p.crown_inhibition_m != 0 || p.crown_clump_share != 0 || p.crown_clump_m != 0 ||
            p.crown_corners != 0))
    field = "crown_inhibition_m, crown_clump_share, crown_clump_m, crown_corners (corners only)";
  else if (!(p.crown_inhibition_m == 0 || (p.crown_inhibition_m >= 2 * p.clump_radius_m &&
                                           p.crown_inhibition_m <= p.tussock_spacing_m)))
    field = "crown_inhibition_m (0, or 2 clump_radius_m..tussock_spacing_m)";
  else if (p.crown_pattern == CrownPattern::corners && !crown_inhibition_fits(p))
    field = "crown_inhibition_m (at most 0.32 of the cell, covering at most 0.4 of the ground)";
  else if (!(p.crown_clump_share >= 0 && p.crown_clump_share <= .9f))
    field = "crown_clump_share (0..0.9)";
  else if (!(p.crown_clump_m == 0 ||
             (static_cast<f64>(p.crown_clump_m) >= sward_crown_inhibition_m(p) &&
              p.crown_clump_m <= 1)))
    field = "crown_clump_m (0, or crown_inhibition_m..1)";
  else if (p.crown_corners >= k_sward_crown_tiles)
    field = "crown_corners (0..15)";
  if (field != nullptr) {
    error = std::string("engine.flora.Sward invalid ") + field;
    return false;
  }
  return true;
}

bool solve_sward(const Sward& p, assets::MeshData& out, TreeReport* report, std::string* error,
                 Motion* motion, TreeLevels* levels,
                 Vector<geometry::ClusterFileSwardVertex>* attributes) {
  out = {};
  if (motion != nullptr) *motion = {};
  if (levels != nullptr) *levels = {};
  if (attributes != nullptr) attributes->clear();
  std::string why;
  if (!sward_in_range(p, why)) {
    if (error) *error = why;
    return false;
  }
  // G238: the patch's kinds, the lead first (one with no mix), and each crown's kind.
  SwardKind kinds[k_sward_mix_most + 1];
  const u32 kind_count = sward_kinds(p, kinds);
  Vector<u8> crown_kind;  // empty with no mix: every leaf the lead's, and no draw made
  if (!p.mix.empty() && !sward_crown_kinds(p, crown_kind)) {
    if (error) *error = "engine.flora.Sward invalid mix";
    return false;
  }
  const u32 lpc = p.leaves_per_tiller * p.tillers_per_clump;  // a sod's crown, as below
  const auto leaf_kind = [&crown_kind, lpc](u32 leaf) -> u32 {
    return crown_kind.empty() ? 0u : crown_kind[leaf / lpc];
  };
  // The longest leaf of any kind, which the far forms must hold, and the widest and longest leaf
  // the levels' errors are set by: the lead's with no mix, and a mix's kinds' at their shares, so a
  // fifth of wide ryegrass in a bluegrass lawn does not carry the whole near band half as far again
  // (grass-kinds.md, "The cost, worked by hand"); its own leaves step a little coarser.
  f32 longest = 0;
  f64 mean_widest = 0, mean_longest = 0;
  for (u32 k = 0; k < kind_count; ++k) {
    longest = std::max(longest, kinds[k].profile->length_max_m);
    mean_widest += sward_kind_share(p, k) * static_cast<f64>(kinds[k].profile->width_max_m);
    mean_longest += sward_kind_share(p, k) * static_cast<f64>(kinds[k].profile->length_max_m);
  }
  const f32 band_width =
      kind_count == 1 ? kinds[0].profile->width_max_m : static_cast<f32>(mean_widest);
  const f32 band_length = kind_count == 1 ? longest : static_cast<f32>(mean_longest);
  const u32 area = static_cast<u32>(p.cell_m * p.cell_m);
  // G137's tussock layout, or G299's corner tile, whose crowns come first: its leaves follow them.
  const bool tussock = p.tussock_spacing_m > 0;
  const bool corners = tussock && p.crown_pattern == CrownPattern::corners;
  Vector<SwardCrown> crown_at;
  if (tussock && !sward_crown_centres(p, crown_at, nullptr, nullptr, error)) return false;
  const TussockCounts layout = tussock_counts(p, crown_at.size());
  const u32 count = layout.count;
  // G265: a profile finer than the near leaf's floor draws one leaf in `widen` at `widen` times its
  // width (grass-kinds.md, "A near blade no finer than the eye can hold (G265)"). Every leaf is
  // still solved, so those drawn are the leaves they were, wider. G238: each kind of a mix keeps
  // its own one in `widen` by its own leaves' order, which with one kind is the leaf's index.
  bool widened = false;
  for (u32 k = 0; k < kind_count; ++k)
    widened = widened || kinds[k].widen > 1;
  u32 drawn = 0;
  {
    u32 seen[k_sward_mix_most + 1]{};
    for (u32 i = 0; i < count; ++i) {
      const u32 k = leaf_kind(i);
      drawn += sward_leaf_kept(seen[k]++, kinds[k].widen) ? 1u : 0u;
    }
  }
  const u32 group_side = 4u * static_cast<u32>(p.cell_m);
  const u32 groups = group_side * group_side;
  // A cut leaf can have one extra end triangle. Budget conservatively before allocating.
  const u32 cut_extra = p.cut_height_m > 0 ? 1u : 0u;
  const u32 triangles =
      drawn * (blade_triangles(p.segments) + blade_triangles(2) + 2 * cut_extra) + groups * 6;
  const u32 budget = p.triangle_budget != 0 ? p.triangle_budget : 2400u * area;
  if (!p.sliver && triangles > budget) {
    if (error)
      *error = "engine.flora.Sward triangle_budget needs " + std::to_string(triangles) +
               " for all levels; lower blades_m2 explicitly";
    return false;
  }
  // A vertex names its motion part in 16 bits (section 36): every leaf is one, and so is every
  // bake group's cards.
  if (drawn + groups > 65535u) {
    if (error)
      *error = "engine.flora.Sward needs " + std::to_string(drawn + groups) +
               " motion parts, over 65,535; lower blades_m2 or cell_m";
    return false;
  }
  // Leaf material stays index 0: no bark, no collider, and no dependency on a material pack.
  // G141: a live grass leaf's visible albedo (grass-sward.md, "The canopy's colour").
  out.materials.push_back(
      material("blade", {k_sward_leaf_albedo[0], k_sward_leaf_albedo[1], k_sward_leaf_albedo[2], 1},
               .7f, true));
  Motion parts;
  Emitter emit{out, parts};
  Vector<Blade> blades;
  Vector<Axis> axes;
  Vector<BakeRange> ranges;
  const u32 leaves_per_crown = p.leaves_per_tiller * p.tillers_per_clump;
  // G263: a sod's crowns, every row holding its share. A tussock's are above.
  const SodRows sod = sod_rows(p, count);
  if (!tussock) lay_sod_crowns(p, sod, crown_at);
  const f64 cell = static_cast<f64>(p.cell_m);
  const f64 half = cell * .5;
  const u64 seed = p.seed ^ (static_cast<u64>(p.variant) * 0x9e3779b97f4a7c15ull);
  // G137, the tussock layout: `t_side` crowns a side on a lattice of the spacing, each holding
  // `per_crown` of the first `crown_blades` blades, and the rest spread between them as short turf.
  // A crown moves at most 0.4 of what the spacing leaves beyond its radius, so neighbours' roots
  // stay at least a fifth of (spacing - 2 radius) apart. The sod layout below is untouched.
  // G299: a corner tile's crowns stand where `sward_crown_centres` put them, as many as it placed,
  // each holding the leaves a crown holds at the mean density (`tussock_counts`).
  const u32 between = layout.between;
  const u32 crown_blades = layout.crown_blades;
  const u32 per_crown = layout.per_crown;
  const u32 t_crowns = layout.t_crowns;
  ENGINE_ASSERT(!tussock || crown_at.size() == t_crowns, "a crown centre for every crown");
  const f64 crown_r = static_cast<f64>(p.clump_radius_m);
  // G255: a sliver sward's shoots (its coarse blades): a sod's tillers, a tussock's tillers by
  // crown, and each leaf of the turf between its own. Exact for a sod; for a tussock at most a few
  // over where the last crown holds fewer leaves.
  const u32 lpt = p.leaves_per_tiller;
  const u32 crown_shoots = (per_crown + lpt - 1) / lpt;
  if (p.sliver) {
    const u32 all_shoots = tussock ? t_crowns * crown_shoots + between : (count + lpt - 1) / lpt;
    // G265: a widened sward draws no more shoots than leaves.
    const u32 shoots = widened ? std::min(drawn, all_shoots) : all_shoots;
    const u32 sliver_triangles = (drawn + shoots) * (1 + cut_extra) + groups * 6;
    if (sliver_triangles > budget) {
      out = {};
      if (error)
        *error = "engine.flora.Sward triangle_budget needs " + std::to_string(sliver_triangles) +
                 " for all levels; lower blades_m2 explicitly";
      return false;
    }
  }
  for (u32 i = 0; i < count; ++i) {
    Rng rng = stream_of(seed, i + 1);
    Blade b{};
    u32 leaf = i % p.leaves_per_tiller;
    f64 shoot_angle = 0;
    if (!tussock) {
      const u32 crown = i / leaves_per_crown;
      const u32 tiller = i / p.leaves_per_tiller;
      Rng trng = stream_of(seed ^ 0x74696c6c6572ull, tiller + 1);
      b.shoot = tiller;
      b.crown = crown;
      const D3 centre{crown_at[crown].x, 0, crown_at[crown].z};  // `lay_sod_crowns`
      shoot_angle = trng.unit() * 2 * k_pi;
      const f64 radius = std::sqrt(trng.unit()) * static_cast<f64>(p.clump_radius_m);
      const f64 spread = cell / sod.side * .45;
      const f64 gather = static_cast<f64>(p.clumpiness);
      b.root =
          centre + D3{lerp(trng.symmetric() * spread, det::cos(shoot_angle) * radius, gather), 0,
                      lerp(trng.symmetric() * spread, det::sin(shoot_angle) * radius, gather)};
    } else if (i < crown_blades) {
      const u32 crown = i / per_crown;
      const u32 local = i - crown * per_crown;
      leaf = local % p.leaves_per_tiller;
      const u32 tiller = local / p.leaves_per_tiller;
      Rng trng = stream_of(seed ^ 0x74696c6c6572ull, (static_cast<u64>(crown) << 20) + tiller + 1);
      b.shoot = crown * crown_shoots + tiller;
      b.crown = crown;
      // G137's lattice point and its jitter, or G299's corner tile's crown (`sward_crown_centres`).
      const D3 centre{crown_at[crown].x, 0, crown_at[crown].z};
      shoot_angle = trng.unit() * 2 * k_pi;
      const f64 radius = std::sqrt(trng.unit()) * crown_r;
      // The raised base: a dome over the crown, its rim at the ground.
      const f64 rim = crown_r > 0 ? radius / crown_r : 0;
      b.root = centre + D3{det::cos(shoot_angle) * radius,
                           static_cast<f64>(p.crown_base_m) * (1 - rim * rim),
                           det::sin(shoot_angle) * radius};
    } else {
      // Short turf between the crowns, single leaves anywhere in the cell.
      Rng trng = stream_of(seed ^ 0x6265747765656eull, i + 1);
      b.shoot = t_crowns * crown_shoots + (i - crown_blades);
      b.crown = t_crowns + (i - crown_blades);  // a leaf of the turf between is its own crown
      shoot_angle = trng.unit() * 2 * k_pi;
      b.root = D3{(trng.unit() - .5) * cell, 0, (trng.unit() - .5) * cell};
      leaf = 0;
    }
    const bool turf = tussock && i >= crown_blades;
    // Leaves alternate around a shared basal shoot; a little twist avoids identical fans.
    const f64 angle = shoot_angle + (leaf % 2) * k_pi + .15 * rng.symmetric();
    b.heading = {det::cos(angle), 0, det::sin(angle)};
    const f64 grow =
        turf ? static_cast<f64>(p.between_growth) * rng.unit()
             : lerp(static_cast<f64>(p.growth_min), static_cast<f64>(p.growth), rng.unit());
    // G238: the leaf's kind (its crown's) gives its ranges and its stance; the draws are the same.
    b.kind = static_cast<u8>(leaf_kind(i));
    const SwardProfile& profile = *kinds[b.kind].profile;
    const SwardHabit* habit = p.species_habit ? sward_habit(profile.name) : nullptr;  // G261
    b.length =
        lerp(static_cast<f64>(profile.length_min_m), static_cast<f64>(profile.length_max_m), grow);
    b.width = lerp(static_cast<f64>(profile.width_min_m), static_cast<f64>(profile.width_max_m),
                   rng.unit());
    const f64 outer =
        !turf && p.leaves_per_tiller > 1 ? static_cast<f64>(leaf) / (p.leaves_per_tiller - 1) : 0;
    const f64 lean_draw = rng.unit();
    if (habit != nullptr) {
      // G261: the shoot's youngest leaf (`outer` 0) near upright, its oldest at the species'
      // widest, each spread about its rank's angle; the same draw as the lean, so the rest of
      // the leaf's choices are the ones it had.
      const f64 deg = std::clamp(
          lerp(habit->young_deg, habit->old_deg, outer) + (2 * lean_draw - 1) * k_habit_jitter_deg,
          0.0, 85.0);
      b.collar_sin = det::sin(deg * (k_pi / 180));
      b.collar_cos = det::cos(deg * (k_pi / 180));
      b.sheath = habit->sheath;
      b.lean = 0;
      b.droop = habit->droop * outer;
    } else {
      b.lean = .2 + .7 * outer + .35 * lean_draw;
      b.droop = .65 * outer;
    }
    b.twist = .2 * rng.symmetric();
    b.hue = static_cast<u8>(102 + rng.next() % 52);
    b.age = rng.unit() < static_cast<f64>(p.straw_share) ? 255 : 0;
    Axis axis = blade_axis(b);
    clip_blade(b, axis,
               static_cast<f64>(p.cut_height_m) *
                   (1 + static_cast<f64>(p.cut_variation) * rng.symmetric()));
    blades.push_back(b);
    axes.push_back(std::move(axis));
  }
  // Roots belong to the cell; foliage may overhang it. Confining the entire leaf created bald
  // seams between tiled stands. Actual mesh bounds include the overhang for culling/streaming.
  // Translate a whole crown at a boundary so individual shoots keep their shared roots.
  // G299: never a corner tile's crown, whose centre is its pattern's and is held d from every other
  // across the cell's edges: its roots may stand over the edge, as its leaves do, and the cell
  // beside it draws no crown there.
  const u32 groups_of_roots = tussock ? t_crowns + between : sod.crowns;
  for (u32 crown = corners ? t_crowns : 0u; crown < groups_of_roots; ++crown) {
    u32 first = crown * leaves_per_crown, end = std::min(count, first + leaves_per_crown);
    if (tussock) {
      first = crown < t_crowns ? crown * per_crown : crown_blades + (crown - t_crowns);
      end = crown < t_crowns ? std::min(crown_blades, first + per_crown) : first + 1;
    }
    D3 lo{1e30, 0, 1e30}, hi{-1e30, 0, -1e30};
    for (u32 i = first; i < end; ++i) {
      const D3 v = blades[i].root;
      lo.x = std::min(lo.x, v.x);
      lo.z = std::min(lo.z, v.z);
      hi.x = std::max(hi.x, v.x);
      hi.z = std::max(hi.z, v.z);
    }
    const D3 shift{std::max(0.0, -half - lo.x) - std::max(0.0, hi.x - half), 0,
                   std::max(0.0, -half - lo.z) - std::max(0.0, hi.z - half)};
    for (u32 i = first; i < end; ++i) {
      blades[i].root = blades[i].root + shift;
      for (D3& v : axes[i].point)
        v = v + shift;
    }
  }
  // G265: the leaves drawn, each `widen` times as wide, in their order (a crown's and a shoot's
  // leaves stay contiguous for the coarse rung). From here a leaf is one of these. G238: each kind
  // by its own `widen` and its own leaves' order, as `drawn` was counted.
  if (widened) {
    u32 kept = 0;
    u32 seen[k_sward_mix_most + 1]{};
    for (u32 i = 0; i < count; ++i) {
      const u32 k = blades[i].kind;
      if (!sward_leaf_kept(seen[k]++, kinds[k].widen)) continue;
      if (kept != i) {
        blades[kept] = blades[i];
        axes[kept] = std::move(axes[i]);
      }
      blades[kept].width *= kinds[k].widen;
      ++kept;
    }
    blades.resize(kept);
    axes.resize(kept);
  }
  ENGINE_ASSERT(blades.size() == drawn, "the drawn leaves are the kept ones");
  u32 shoot_base = 0;
  D3 shoot_side{};
  for (u32 i = 0; i < drawn; ++i) {
    Blade& b = blades[i];
    const Axis& axis = axes[i];
    const u32 gx =
        static_cast<u32>(std::clamp((b.root.x + half) * 4, 0.0, static_cast<f64>(group_side - 1)));
    const u32 gz =
        static_cast<u32>(std::clamp((b.root.z + half) * 4, 0.0, static_cast<f64>(group_side - 1)));
    b.group = gz * group_side + gx;
    begin_structural_part(emit, b.root, axis.tangent[0], axis.length, geometry::k_motion_no_parent,
                          0, 0, 0);
    const u32 first = out.indices.size();
    if (p.sliver && p.shared_base) {
      // G256: the shoot's first leaf lays its base edge, across its own heading at the mean of the
      // shoot's leaf widths (the shoot's leaf area kept), and every leaf of the shoot stands on it.
      if (i == 0 || b.shoot != blades[i - 1].shoot) {
        shoot_side = normalized(cross(b.heading, k_up));
        f64 width = 0;
        u32 leaves = 0;
        for (u32 j = i; j < drawn && blades[j].shoot == b.shoot; ++j, ++leaves)
          width += blades[j].width;
        const D3 chord = axis.point.back() - axis.point.front();
        const D3 along = length_of(chord) > 1e-9 ? normalized(chord) : k_up;
        const D3 base_half = shoot_side * (width / leaves * .5);
        emit.weight = 0;
        shoot_base = emit.vertex(axis.point.front() - base_half, cross(shoot_side, along), 0, 0);
        emit.vertex(axis.point.front() + base_half, cross(shoot_side, along), 1, 0);
      }
      sliver_from(b, axis, shoot_base, shoot_side, emit);
    } else if (p.sliver)
      sliver(b, axis, b.width, emit);
    else
      ribbon(b, axis, p.segments, 1, emit);
    ranges.push_back({first, out.indices.size() - first});
  }
  const u32 near_end = out.indices.size();
  const f32 near_area = static_cast<f32>(triangles_area(out, 0));
  out.primitives.push_back({0, near_end, 0});
  const u32 coarse_first_vertex = out.positions.size();
  TreeLevels chain;
  chain.leaf_first_index = 0;
  chain.leaf_index_end = near_end;
  // G236: **the levels nest by bake group** (geometry's `build_cluster_lod_hierarchy`, as the
  // alpine mat's and the trees' do): a near blade's triangles name its group and the group's coarse
  // ribbons name it too, so the blades hand over to the coarse rung on the sphere of the coarse
  // level's cluster group above them (at the default recipe one bake group each, because a group's
  // ribbons fill more than one cluster) and **no decimation runs**. The cards are one element,
  // under which every coarse group stands: sixteen elements of 12 vertices would be cut into runs
  // of at most a cluster's 64 (5 + 5 + 5 + 1, four clusters where the patch had three), and the
  // card rung is every far patch of a world's sward; the coarse-to-card switch (about 62 m at
  // 3840 x 2160) is past the near form's band, so per-group spheres there buy nothing. Until this
  // date the near rung was decimated as any mesh is before the first authored level, six levels
  // down to 20 triangles a patch, and those levels (blades collapsed at a few millimetres of error,
  // most of the patch's coverage gone) were kept off the picture only by the coverage word they
  // inherited from the coarse rung, which handed the whole patch to the coarse ribbons at five
  // times their geometric distance (grass-sward.md, "The steps between the sward's levels (G236)").
  // Elements are the groups that hold a blade, in order.
  Vector<u32> element_of_group(groups, ~0u);
  u32 elements = 0;
  for (const Blade& b : blades)
    element_of_group[b.group] = 0;
  for (u32 g = 0; g < groups; ++g)
    if (element_of_group[g] == 0) element_of_group[g] = elements++;
  chain.leaf_element.resize(near_end / 3, 0u);
  for (u32 i = 0; i < drawn; ++i) {
    for (u32 t = ranges[i].first_index; t < ranges[i].first_index + ranges[i].index_count; t += 3)
      chain.leaf_element[t / 3] = element_of_group[blades[i].group];
  }
  TreeLevel coarse;
  // G265: the species' widest leaf, not the drawn one, so a widened sward hands its near leaves to
  // the coarse rung where its species' did, and that rung's blades (a shoot's or a crown's summed
  // width) are the ones the owner walked; only the near side of the step moves, toward them.
  // G238: of a mix, its kinds' widest leaf at their shares (`band_width`; the lead's with no mix).
  coarse.error = band_width * 2;
  coarse.feature_m = longest;
  // Empty jobs distinguish a geometric rung from baked impostors in the sward build.
  // Keep every shoot and its width. Removing leaves from unrelated crowns made sparse
  // patches shift across the LOD boundary; reduce curve sampling instead.
  // G255: a sliver sward's coarse rung is one sliver a shoot, on its first leaf's axis at the
  // shoot's summed leaf width: a drawn blade standing for the leaves it no longer draws one by one.
  Vector<CoarseShape> shapes;
  for (u32 i = 0; i < drawn; ++i) {
    const u32 before = out.indices.size();
    emit.part = i;
    if (p.sliver && p.coarse_crown) {
      // G256: one sliver a crown, drawn by the crown's first leaf in each bake group the crown
      // reaches at the summed width of its leaves there, so a group's coarse blades stand for its
      // own near leaves and the levels still nest by group. A crown's leaves are contiguous.
      bool seen = false;
      for (u32 j = i; j-- > 0 && blades[j].crown == blades[i].crown && !seen;)
        seen = blades[j].group == blades[i].group;
      if (seen) continue;
      f64 width = 0;
      for (u32 j = i; j < drawn && blades[j].crown == blades[i].crown; ++j)
        if (blades[j].group == blades[i].group) width += blades[j].width;
      sliver(blades[i], axes[i], width, emit);
      shapes.push_back({blades[i].tip < 1 ? 2u : 1u, blades[i].tip == 1});
    } else if (p.sliver) {
      if (i > 0 && blades[i].shoot == blades[i - 1].shoot) continue;
      f64 width = 0;
      for (u32 j = i; j < drawn && blades[j].shoot == blades[i].shoot; ++j)
        width += blades[j].width;
      sliver(blades[i], axes[i], width, emit);
      shapes.push_back({blades[i].tip < 1 ? 2u : 1u, blades[i].tip == 1});
    } else {
      ribbon(blades[i], axes[i], 2, 1, emit);
      shapes.push_back({blades[i].tip < 1 ? 3u : 2u, blades[i].tip == 1});
    }
    for (u32 t = before; t < out.indices.size(); t += 3)
      coarse.element_of_triangle.push_back(element_of_group[blades[i].group]);
  }
  for (u32 i = near_end; i < out.indices.size(); ++i)
    coarse.indices.push_back(out.indices[i]);
  out.indices.resize(near_end);
  coarse.elements = elements;
  coarse.parent_of_element.assign(elements, 0u);  // every group's ribbons stand under the cards
  chain.levels.push_back(std::move(coarse));
  TreeLevel cards;
  cards.error = std::max(.05f, band_length * .5f);
  cards.feature_m = longest;
  cards.tile_px = p.card_px;
  cards.alpha_cutoff = p.card_cutoff;
  cards.columns = group_side * 3;
  cards.rows = group_side;
  for (u32 group = 0; group < groups; ++group) {
    Vector<BakeRange> selected;
    D3 lo{1e30, 1e30, 1e30}, hi{-1e30, -1e30, -1e30};
    for (u32 i = 0; i < drawn; ++i) {
      if (blades[i].group != group) continue;
      selected.push_back(ranges[i]);
      for (u32 j = ranges[i].first_index; j < ranges[i].first_index + ranges[i].index_count; ++j) {
        const Vec3 v = out.positions[out.indices[j]];
        lo = {std::min(lo.x, static_cast<f64>(v.x)), std::min(lo.y, static_cast<f64>(v.y)),
              std::min(lo.z, static_cast<f64>(v.z))};
        hi = {std::max(hi.x, static_cast<f64>(v.x)), std::max(hi.y, static_cast<f64>(v.y)),
              std::max(hi.z, static_cast<f64>(v.z))};
      }
    }
    if (selected.empty()) continue;
    const u32 cards_before = out.indices.size();
    const D3 centre = (lo + hi) * .5;
    begin_structural_part(emit, {centre.x, 0, centre.z}, k_up, hi.y, geometry::k_motion_no_parent,
                          0, 0, 0);
    for (u32 plane = 0; plane < 3; ++plane) {
      BakeJob job;
      job.group = group;
      job.tile = group * 3 + plane;
      job.card_tile = job.tile;
      job.ranges = selected;
      job.view.origin = to_f32(centre);
      if (plane == 0) {
        job.view.u_axis = {1, 0, 0};
        job.view.v_axis = {0, 1, 0};
        job.view.normal = {0, 0, 1};
        job.view.u_min = static_cast<f32>(lo.x - centre.x);
        job.view.u_max = static_cast<f32>(hi.x - centre.x);
        job.view.v_min = static_cast<f32>(lo.y - centre.y);
        job.view.v_max = static_cast<f32>(hi.y - centre.y);
      } else if (plane == 1) {
        job.view.u_axis = {0, 0, 1};
        job.view.v_axis = {0, 1, 0};
        job.view.normal = {-1, 0, 0};
        job.view.u_min = static_cast<f32>(lo.z - centre.z);
        job.view.u_max = static_cast<f32>(hi.z - centre.z);
        job.view.v_min = static_cast<f32>(lo.y - centre.y);
        job.view.v_max = static_cast<f32>(hi.y - centre.y);
      } else {
        job.view.u_axis = {1, 0, 0};
        job.view.v_axis = {0, 0, 1};
        job.view.normal = {0, -1, 0};
        job.view.u_min = static_cast<f32>(lo.x - centre.x);
        job.view.u_max = static_cast<f32>(hi.x - centre.x);
        job.view.v_min = static_cast<f32>(lo.z - centre.z);
        job.view.v_max = static_cast<f32>(hi.z - centre.z);
      }
      job.card = job.view;
      const f32 um = (job.view.u_max - job.view.u_min) / (p.card_px - 2);
      const f32 vm = (job.view.v_max - job.view.v_min) / (p.card_px - 2);
      job.view.u_min -= um;
      job.view.u_max += um;
      job.view.v_min -= vm;
      job.view.v_max += vm;
      card(job.card, job.tile, cards.columns, cards.rows, p.card_px, emit);
      cards.jobs.push_back(std::move(job));
    }
    for (u32 t = cards_before; t < out.indices.size(); t += 3)
      cards.element_of_triangle.push_back(0u);
    ++cards.groups;
  }
  cards.elements = 1;  // the last level, one element: no parents
  for (u32 i = near_end; i < out.indices.size(); ++i)
    cards.indices.push_back(out.indices[i]);
  out.indices.resize(near_end);
  cards.texel_m = longest / (2 * p.card_px);
  cards.parallax_m = cards.error;
  chain.levels.push_back(std::move(cards));
  if (p.fit_lods) fit_lods(out, chain, coarse_first_vertex, shapes);
  // G274 (flora.md, "The near sward's caster rung"; grass-shadows-g249.md, section 11): a rung no
  // picture draws, for the near field's caster cut alone. A pruned stand: one drawn leaf in
  // `caster_leaves` kept on its own axis at two segments, widened so that it carries the leaf area
  // of those it stands for. The kept leaves are chosen farthest first by the distance a sun ray
  // sees between two leaves (the most their fine axes lie apart at one row), the first drawn leaf
  // first, so a leaf stands for its likes nearby whatever shoot they grow on; every dropped leaf
  // goes to its nearest kept. The rung's error is that distance, the largest over the patch, plus
  // half the width the ribbon adds over the leaf's own; lifted just over the coarse rung's, and a
  // rung that cannot stand under the cards' error is not built. Built after the chain is fitted,
  // so a recipe without it cooks the bytes it did.
  if (p.caster_leaves >= 2 && chain.levels.size() >= 2) {
    const f64 coarse_error = static_cast<f64>(chain.levels.front().error);
    const f64 cards_error = static_cast<f64>(chain.levels.back().error);
    // The drawn leaves, by their index in `blades` and `axes`, which hold the drawn leaves alone
    // and already at their drawn widths (G265's `widen` applied once, above). The choice costs
    // n * n / caster_leaves * 25 row distances: 9 M for G237's 1,024 leaves at 3, and at worst
    // (a 2 m cell at 1,024 a square metre, 4,096 leaves, at 2) about 210 M, seconds of a cook.
    ENGINE_ASSERT(axes.size() == blades.size() && blades.size() == drawn,
                  "the caster rung reads the drawn leaves");
    Vector<u32> leaves;
    for (u32 i = 0; i < drawn; ++i)
      leaves.push_back(i);
    const u32 n = leaves.size();
    const u32 keep = (n + p.caster_leaves - 1) / p.caster_leaves;
    const auto apart = [&](u32 first_leaf, u32 second_leaf) {
      const Axis& x = axes[first_leaf];
      const Axis& y = axes[second_leaf];
      const u32 rows = std::max(x.point.size(), y.point.size());
      f64 most = 0;
      for (u32 r = 0; r < rows; ++r) {
        const D3 d =
            x.point[std::min(r, x.point.size() - 1)] - y.point[std::min(r, y.point.size() - 1)];
        most = std::max(most, length_of(d));
      }
      return most;
    };
    Vector<u32> kept;          // indices into `leaves`
    Vector<u32> nearest_kept;  // each drawn leaf's, as an index into `kept`
    Vector<f64> nearest_m;     // and how far it lies from it
    nearest_kept.resize(n, 0u);
    nearest_m.resize(n, 0.0);
    if (n > 0) kept.push_back(0);
    for (u32 k = 0; k < n; ++k)
      nearest_m[k] = apart(leaves[k], leaves[0]);
    while (n > 0 && kept.size() < keep) {
      u32 farthest = 0;
      for (u32 k = 1; k < n; ++k)
        if (nearest_m[k] > nearest_m[farthest]) farthest = k;
      if (!(nearest_m[farthest] > 0)) break;  // every leaf stands on a kept one already
      const u32 slot = kept.size();
      kept.push_back(farthest);
      for (u32 k = 0; k < n; ++k) {
        const f64 d = apart(leaves[k], leaves[farthest]);
        if (d < nearest_m[k]) {
          nearest_m[k] = d;
          nearest_kept[k] = slot;
        }
      }
    }
    // The leaf area each kept leaf stands for, its own included, and the width that carries it.
    Vector<f64> stands_for;
    stands_for.resize(kept.size(), 0.0);
    for (u32 k = 0; k < n; ++k)
      stands_for[nearest_kept[k]] += blades[leaves[k]].width * axes[leaves[k]].arc.back();
    const auto kept_width = [&](u32 slot) {
      return stands_for[slot] / axes[leaves[kept[slot]]].arc.back();
    };
    f64 measured = 0;
    for (u32 k = 0; k < n; ++k) {
      const f64 added = kept_width(nearest_kept[k]) - blades[leaves[k]].width;
      measured = std::max(measured, nearest_m[k] + std::max(0.0, added) * .5);
    }
    const u32 caster_first = out.indices.size();
    for (u32 slot = 0; slot < kept.size(); ++slot) {
      const u32 i = leaves[kept[slot]];
      emit.part = i;
      ENGINE_ASSERT(i < blades.size(), "a kept leaf is a drawn leaf");
      ribbon(blades[i], axes[i], 2, kept_width(slot) / blades[i].width, emit);
    }
    const f32 rung_error = static_cast<f32>(std::max(measured, coarse_error * (1 + 1.0 / 1024)));
    if (rung_error < static_cast<f32>(cards_error)) {
      for (u32 i = caster_first; i < out.indices.size(); ++i)
        chain.caster_indices.push_back(out.indices[i]);
      chain.caster_error = rung_error;
      chain.caster_parent_error = static_cast<f32>(cards_error);
    }
    chain.caster_kept = kept.size();
    chain.caster_measured_m = static_cast<f32>(measured);
    out.indices.resize(caster_first);
  }
  if (attributes != nullptr) {
    for (u32 v = 0; v < parts.vertex_part.size(); ++v) {
      const u32 part = parts.vertex_part[v];
      const u8 hue = part < blades.size() ? blades[part].hue : 128;
      const u8 age = part < blades.size() ? blades[part].age : 0;
      attributes->push_back({static_cast<u8>(89 + 166 * parts.vertex_weight[v]), 128, hue, age});
    }
  }
  if (report != nullptr) {
    *report = {};
    report->triangles = near_end / 3;
    for (const auto& level : chain.levels)
      report->triangles += level.indices.size() / 3;
    report->leaf_triangles = report->triangles;
    report->vertices = out.positions.size();
    report->parts = parts.parts.size();
    report->sprays = drawn;
    report->leaf_area_m2 = near_area;
    report->leaf_area_index = near_area / static_cast<f32>(area);
  }
  if (motion != nullptr) *motion = std::move(parts);
  if (levels != nullptr) *levels = std::move(chain);
  return true;
}

void bake_sward_ground(const assets::MeshData& mesh, const TreeLevels& levels, f32 cell_m,
                       u32 pixels, BakedAtlas& out, Vector<f32>* height) {
  // G257 (grass-sward.md, "Cells that tile and a ground image that wraps"): the image tiles the
  // ground a metre at a time, and the patch's leaves overhang its cell, so the top view is the
  // patch's as its neighbours would show it — the leaves past each edge drawn in at the opposite
  // one, from the patch's eight copies a cell away, under the bake's own depth test. Cut at the
  // cell, the image lost the overhang's cover along every edge and from above showed a grid of
  // seams a metre apart.
  const u32 leaf_end = levels.leaf_index_end;
  const u32 vertices = static_cast<u32>(mesh.positions.size());
  assets::MeshData wrapped;
  wrapped.positions.reserve(static_cast<usize>(vertices) * 9u);
  wrapped.uvs.reserve(static_cast<usize>(vertices) * 9u);
  wrapped.indices.reserve(static_cast<usize>(leaf_end) * 9u);
  for (u32 copy = 0; copy < 9; ++copy) {
    // The cell itself first, so a tie at equal depth keeps the triangle it always did.
    const u32 k = (copy + 4) % 9;
    const f32 du = (static_cast<f32>(k % 3) - 1.0f) * cell_m;
    const f32 dv = (static_cast<f32>(k / 3) - 1.0f) * cell_m;
    const u32 base = copy * vertices;
    for (u32 v = 0; v < vertices; ++v) {
      const Vec3 q = mesh.positions[v];
      wrapped.positions.push_back({q.x + du, q.y, q.z + dv});
      wrapped.uvs.push_back(v < mesh.uvs.size() ? mesh.uvs[v] : Vec2{});
    }
    for (u32 i = 0; i < leaf_end; ++i)
      wrapped.indices.push_back(mesh.indices[i] + base);
  }
  TreeLevels leaves;
  leaves.leaf_first_index = 0;
  leaves.leaf_index_end = static_cast<u32>(wrapped.indices.size());
  TreeLevel level;
  level.tile_px = pixels;
  BakeJob job;
  job.view.u_axis = {1, 0, 0};
  job.view.v_axis = {0, 0, 1};
  job.view.normal = {0, 1, 0};
  job.view.u_min = job.view.v_min = -.5f * cell_m;
  job.view.u_max = job.view.v_max = .5f * cell_m;
  job.ranges.push_back({0, leaves.leaf_index_end});
  job.card = job.view;
  level.jobs.push_back(std::move(job));
  BakeLook look;
  look.leaf = mesh.materials[0].base_color;
  bake_level(wrapped, leaves, level, look, out, height);
}

// ---- G141: the ground under the sward (flora.md, "The ground under the sward") ----------------
SwardFloorMix sward_floor_mix(SwardForm form, f64 wet, f64 shade) noexcept {
  // Shares of the floor (what is not a live leaf seen from above): grass-sward.md, "The floor under
  // a sward", has the pin-point classes they are read from and which are design choices.
  SwardFloorMix m;
  switch (form) {
    case SwardForm::tall_tussock: m = {.72, .10, .18}; break;
    case SwardForm::short_tussock: m = {.50, .20, .30}; break;
    case SwardForm::tall_sod: m = {.70, .25, .05}; break;
    case SwardForm::short_sod: m = {.40, .52, .08}; break;
    default: m = {.55, .30, .15}; break;
  }
  // Wet ground and shade favour bryophytes: a share of the soil and then of the thatch moves to
  // moss.
  const f64 w = clamp01(wet), s = clamp01(shade);
  const f64 from_soil = std::min(m.soil, .5 * w * m.soil + .3 * s * m.soil);
  m.soil -= from_soil;
  const f64 from_thatch = (.3 * w + .2 * s) * m.thatch;
  m.thatch -= from_thatch;
  m.moss = 1 - m.thatch - m.soil;
  return m;
}
SwardFloorMix sward_site_floor(const SwardStature& rule, const SwardSite& site) noexcept {
  return sward_floor_mix(sward_site_form(rule, site), site.wet, site.shade);
}
SwardForm sward_recipe_form(const Sward& p) noexcept {
  const SwardProfile* profile = sward_profile(p.species);
  const bool tussock = p.tussock_spacing_m > 0;
  if (profile == nullptr) return tussock ? SwardForm::short_tussock : SwardForm::short_sod;
  const bool tall = sward_grown_length_m(*profile, p) >= .2;
  return tussock ? (tall ? SwardForm::tall_tussock : SwardForm::short_tussock)
                 : (tall ? SwardForm::tall_sod : SwardForm::short_sod);
}
SwardFloor sward_default_floor(SwardForm form) {
  SwardFloor f;
  f.mix = sward_floor_mix(form);
  // Linear albedos inside the published visible ranges (grass-sward.md, "The floor under a sward"):
  // standing litter pale and rising to the red, bryophytes dark, a moist organic loam between.
  f.thatch.colour = {.18f, .145f, .09f};
  f.thatch.roughness = .80f;
  f.moss.colour = {.045f, .075f, .025f};
  f.moss.roughness = .95f;
  f.soil.colour = {.085f, .065f, .045f};
  f.soil.roughness = .92f;
  // Grassland leaf area indices by form (grass-sward.md, "The floor under a sward").
  f.canopy_lai = form == SwardForm::tall_sod       ? 4.0
                 : form == SwardForm::tall_tussock ? 3.0
                 : form == SwardForm::short_sod    ? 2.0
                                                   : 1.5;
  f.standing_dead = form == SwardForm::tall_tussock    ? .25
                    : form == SwardForm::short_tussock ? .15
                    : form == SwardForm::tall_sod      ? .08
                                                       : .03;
  return f;
}
f64 sward_blades_for_cover(f64 blades_m2, f64 blade_cover, f64 target) noexcept {
  if (!(blade_cover > 0) || !(blade_cover < 1) || !(target > 0)) return 0;
  return blades_m2 * det::log(1 - std::min(target, .999)) / det::log(1 - blade_cover);
}
f64 sward_canopy_transmission(f64 leaf_area_index) noexcept {
  return std::max(k_sward_transmission_floor,
                  det::exp(-k_sward_extinction * std::max(0.0, leaf_area_index)));
}
namespace {
u64 floor_hash(u64 seed, u64 a, u64 b) {
  Rng r(seed ^ (a * 0x9E3779B97F4A7C15ull) ^ (b * 0xC2B2AE3D27D4EB4Full));
  return r.next();
}
f64 hash_unit(u64 h) { return static_cast<f64>(h >> 11) * (1.0 / 9007199254740992.0); }
// A pack role's texel, nearest, repeating every `tile_m` over a cell of `cell_m`.
const u8* role_texel(const image::Image& image, u32 x, u32 y, u32 pixels, f64 cell_m, f64 tile_m) {
  const f64 scale = cell_m / std::max(tile_m, 1e-3);
  const u32 u = static_cast<u32>(static_cast<f64>(x) * scale * image.width / pixels) % image.width;
  const u32 v =
      static_cast<u32>(static_cast<f64>(y) * scale * image.height / pixels) % image.height;
  return &image.pixels[(v * image.width + u) * image.channels];
}
struct FloorTexel {
  f64 colour[3]{};
  f64 roughness = .9, height_m = 0;
  u8 part = 0;
};
// Wrapped value noise on a lattice of `k` a side, smoothstep-bilinear, in [0, 1].
f64 wrapped_noise(u64 seed, f64 u, f64 v, u32 k) {
  const f64 x = u * k, y = v * k;
  const f64 fx = std::floor(x), fy = std::floor(y);
  const i64 ix = static_cast<i64>(fx), iy = static_cast<i64>(fy);
  const auto node = [&](i64 i, i64 j) {
    const u64 wi = static_cast<u64>(((i % k) + k) % k), wj = static_cast<u64>(((j % k) + k) % k);
    return hash_unit(floor_hash(seed, wi + 1, wj + 1));
  };
  const f64 tx = x - fx, ty = y - fy;
  const f64 sx = tx * tx * (3 - 2 * tx), sy = ty * ty * (3 - 2 * ty);
  const f64 a = lerp(node(ix, iy), node(ix + 1, iy), sx);
  const f64 b = lerp(node(ix, iy + 1), node(ix + 1, iy + 1), sx);
  return lerp(a, b, sy);
}
D3 part_colour(const SwardFloorPart& p, u32 x, u32 y, u32 pixels, f64 cell_m) {
  if (p.colour_image != nullptr && !p.colour_image->pixels.empty()) {
    const u8* t = role_texel(*p.colour_image, x, y, pixels, cell_m, static_cast<f64>(p.tile_m));
    const u32 ch = p.colour_image->channels;
    return {static_cast<f64>(texture::srgb8_to_linear(t[0])),
            static_cast<f64>(texture::srgb8_to_linear(t[ch > 1 ? 1 : 0])),
            static_cast<f64>(texture::srgb8_to_linear(t[ch > 2 ? 2 : 0]))};
  }
  return {static_cast<f64>(p.colour.x), static_cast<f64>(p.colour.y), static_cast<f64>(p.colour.z)};
}
f64 part_roughness(const SwardFloorPart& p, u32 x, u32 y, u32 pixels, f64 cell_m) {
  if (p.roughness_image != nullptr && !p.roughness_image->pixels.empty()) {
    const u8* t = role_texel(*p.roughness_image, x, y, pixels, cell_m, static_cast<f64>(p.tile_m));
    return (p.roughness_image->channels > 1 ? t[1] : t[0]) / 255.0;
  }
  return static_cast<f64>(p.roughness);
}
// The procedural floor (flora.md, "The ground under the sward"): an underlay of moss and soil from
// two octaves of wrapped value noise (8 and 2.5 cm), split at the moss share's quantile so the
// shares are exact, softly; over it the thatch as dead leaf fragments 3 to 9 cm long and 1 to 4 mm
// wide at random turns, as many as a Poisson cover of the thatch's share asks, each its own tone,
// stacked.
Vector<FloorTexel> build_floor(const SwardFloor& bed, u32 pixels, f64 cell_m) {
  const u32 n = pixels * pixels;
  Vector<FloorTexel> out;
  out.resize(n);
  Vector<f64> field;
  field.resize(n);
  const u32 k1 = std::max(2u, static_cast<u32>(12 * cell_m + .5));
  const u32 k2 = std::max(4u, static_cast<u32>(40 * cell_m + .5));
  for (u32 y = 0; y < pixels; ++y) {
    for (u32 x = 0; x < pixels; ++x) {
      const f64 u = (x + .5) / pixels, v = (y + .5) / pixels;
      field[y * pixels + x] = .7 * wrapped_noise(bed.seed ^ 0x756e646572ull, u, v, k1) +
                              .3 * wrapped_noise(bed.seed ^ 0x66696e65ull, u, v, k2);
    }
  }
  Vector<f64> sorted = field;
  std::sort(sorted.begin(), sorted.end());
  const f64 under = bed.mix.moss + bed.mix.soil;
  const f64 q = under > 0 ? bed.mix.moss / under : 0;
  const f64 threshold = sorted[std::min(n - 1, static_cast<u32>(q * n))];
  Vector<f64> thatch;
  thatch.assign(n, 0.0);
  for (u32 y = 0; y < pixels; ++y) {
    for (u32 x = 0; x < pixels; ++x) {
      const u32 i = y * pixels + x;
      const f64 grain = hash_unit(floor_hash(bed.seed ^ 0x677261696eull, x + 1, y + 1));
      const f64 moss =
          q <= 0 ? 0 : (q >= 1 ? 1 : 1 - smoothstep01((field[i] - threshold) / .04 + .5));
      const D3 m = part_colour(bed.moss, x, y, pixels, cell_m) * (.8 + .4 * grain);
      const D3 s = part_colour(bed.soil, x, y, pixels, cell_m) * (.92 + .16 * grain);
      const D3 c = m * moss + s * (1 - moss);
      FloorTexel& t = out[i];
      t.colour[0] = c.x;
      t.colour[1] = c.y;
      t.colour[2] = c.z;
      t.roughness = moss * part_roughness(bed.moss, x, y, pixels, cell_m) +
                    (1 - moss) * part_roughness(bed.soil, x, y, pixels, cell_m);
      // Moss cushions rise to 8 mm where the noise is deepest under the threshold.
      t.height_m =
          .008 * moss * std::clamp((threshold - field[i]) * 6 + .3, 0.0, 1.0) + .001 * grain;
      t.part = moss >= .5 ? 1 : 2;
    }
  }
  // The thatch: N fragments of mean area L w cover a share s of the ground with probability
  // 1 - exp(-N L w / A) (Poisson), so N = -ln(1 - s) A / (L w).
  const f64 share = std::min(bed.mix.thatch, .98);
  const f64 area = cell_m * cell_m;
  const f64 mean_area = .06 * .0025;
  const u32 fragments =
      share > 0 ? static_cast<u32>(-det::log(1 - share) * area / mean_area + .5) : 0u;
  const f64 texel = cell_m / pixels;
  Rng rng = stream_of(bed.seed ^ 0x7468617463680ull, 1);
  for (u32 f = 0; f < fragments; ++f) {
    const f64 cx = rng.unit() * cell_m, cy = rng.unit() * cell_m;
    const f64 angle = rng.unit() * k_pi;
    const f64 half = .5 * (.03 + .06 * rng.unit());
    const f64 width = .001 + .003 * rng.unit();
    const f64 tone = .7 + .5 * rng.unit();
    const f64 rough = static_cast<f64>(bed.thatch.roughness) + .06 * (rng.unit() - .5);
    const f64 dx = det::cos(angle), dy = det::sin(angle);
    const f64 reach = half + width;
    const i64 x0 = static_cast<i64>(std::floor((cx - reach) / texel));
    const i64 x1 = static_cast<i64>(std::floor((cx + reach) / texel));
    const i64 y0 = static_cast<i64>(std::floor((cy - reach) / texel));
    const i64 y1 = static_cast<i64>(std::floor((cy + reach) / texel));
    for (i64 py = y0; py <= y1; ++py) {
      for (i64 px = x0; px <= x1; ++px) {
        const f64 ox = (static_cast<f64>(px) + .5) * texel - cx;
        const f64 oy = (static_cast<f64>(py) + .5) * texel - cy;
        const f64 along = std::clamp(ox * dx + oy * dy, -half, half);
        const f64 ex = ox - along * dx, ey = oy - along * dy;
        const f64 d = std::sqrt(ex * ex + ey * ey);
        const f64 a = std::clamp(.5 + (.5 * width - d) / texel, 0.0, 1.0);
        if (a <= 0) continue;
        const u32 wx = static_cast<u32>(((px % pixels) + pixels) % pixels);
        const u32 wy = static_cast<u32>(((py % pixels) + pixels) % pixels);
        const u32 i = wy * pixels + wx;
        FloorTexel& t = out[i];
        const D3 c = part_colour(bed.thatch, wx, wy, pixels, cell_m) * tone;
        t.colour[0] = lerp(t.colour[0], c.x, a);
        t.colour[1] = lerp(t.colour[1], c.y, a);
        t.colour[2] = lerp(t.colour[2], c.z, a);
        t.roughness = lerp(t.roughness, rough, a);
        t.height_m = std::min(.015, t.height_m + .002 * a);
        thatch[i] = 1 - (1 - thatch[i]) * (1 - a);
      }
    }
  }
  for (u32 i = 0; i < n; ++i)
    if (thatch[i] >= .5) out[i].part = 0;
  return out;
}
}  // namespace

bool bake_sward_ground_over(const Sward& params, const assets::MeshData& mesh,
                            const TreeLevels& levels, f64 leaf_area_index, const SwardFloor& bed,
                            u32 pixels, SwardGround& out, std::string* error) {
  out = {};
  const SwardProfile* profile = sward_profile(params.species);
  if (profile == nullptr || !sward_mix_in_range(params) || mesh.materials.empty() || pixels < 8 ||
      pixels > 4096) {
    if (error) *error = "sward ground: needs a solved sward, a mix in range and 8..4096 pixels";
    return false;
  }
  const f64 shares = bed.mix.thatch + bed.mix.moss + bed.mix.soil;
  if (!(bed.mix.thatch >= 0 && bed.mix.moss >= 0 && bed.mix.soil >= 0) ||
      !(std::abs(shares - 1) < 1e-9) || !(bed.standing_dead >= 0 && bed.standing_dead <= 1)) {
    if (error) *error = "sward ground: the floor's shares must be non-negative and sum to one";
    return false;
  }
  BakedAtlas bake;
  Vector<f32> depth;
  bake_sward_ground(mesh, levels, params.cell_m, pixels, bake, &depth);
  const u32 n = pixels * pixels;
  const f64 cell_m = static_cast<f64>(params.cell_m);
  Vector<FloorTexel> ground = build_floor(bed, pixels, cell_m);
  out.pixels = pixels;
  const f64 drawn_lai = std::max(0.0, leaf_area_index);
  const f64 canopy_lai = std::max(drawn_lai, bed.canopy_lai);
  out.transmission = sward_canopy_transmission(canopy_lai);
  const f64 t = out.transmission;
  // The floor lies in the whole canopy's shade.
  for (FloorTexel& f : ground)
    for (f64& c : f.colour)
      c *= t;
  // The undrawn leaves (flora.md, "Near and far"): live leaves lying over the floor whose cover
  // from straight above is the gap law for the leaf area the engine does not draw, each at a depth
  // in that leaf area and darker by exp(-0.5 L above it), the deepest painted first. Their widths
  // are the profile's, their lengths as seen from above half its grown range.
  const f64 undrawn = std::max(0.0, canopy_lai - drawn_lai);
  out.live_target = 1 - det::exp(-k_sward_extinction * undrawn);
  // G238: a mix's undrawn leaves are its kinds' at their shares (of the shoots, so of the leaves),
  // each kind by a draw of a stream of its own; the leaf area they share is the shares' mean.
  SwardKind kinds[k_sward_mix_most + 1];
  const u32 kind_count = sward_kinds(params, kinds);
  f64 kind_share[k_sward_mix_most + 1]{};
  for (u32 k = 0; k < kind_count; ++k)
    kind_share[k] = sward_kind_share(params, k);
  const auto half_length = [&kinds](u32 k, bool longest) {
    return .5 * static_cast<f64>(longest ? kinds[k].profile->length_max_m
                                         : kinds[k].profile->length_min_m);
  };
  f64 leaf_area = 0;
  for (u32 k = 0; k < kind_count; ++k)
    leaf_area += kind_share[k] * .25 *
                 (static_cast<f64>(kinds[k].profile->width_min_m) +
                  static_cast<f64>(kinds[k].profile->width_max_m)) *
                 (half_length(k, false) + half_length(k, true));
  const f64 w0 = static_cast<f64>(profile->width_min_m),
            w1 = static_cast<f64>(profile->width_max_m);
  const f64 l0 = .5 * static_cast<f64>(profile->length_min_m);
  const f64 l1 = .5 * static_cast<f64>(profile->length_max_m);
  if (kind_count == 1) leaf_area = .25 * (w0 + w1) * (l0 + l1);  // today's arithmetic, to the bit
  const u32 leaves =
      out.live_target > 0
          ? static_cast<u32>(
                -det::log(1 - std::min(out.live_target, .999)) * cell_m * cell_m / leaf_area + .5)
          : 0u;
  struct Leaf {
    f64 above, cx, cy, angle, half, width, tone, top;
  };
  Vector<Leaf> live;
  live.reserve(leaves);
  Rng lr = stream_of(bed.seed ^ 0x6c697665ull, 1);
  Rng kr = stream_of(bed.seed ^ 0x6b696e64ull, 1);  // "kind": drawn only for a mix
  for (u32 k = 0; k < leaves; ++k) {
    f64 a0 = w0, a1 = w1, h0 = l0, h1 = l1;
    if (kind_count > 1) {
      const f64 u = kr.unit();
      u32 kind = 0;
      for (f64 below = kind_share[0]; kind + 1 < kind_count && u >= below;)
        below += kind_share[++kind];
      a0 = static_cast<f64>(kinds[kind].profile->width_min_m);
      a1 = static_cast<f64>(kinds[kind].profile->width_max_m);
      h0 = half_length(kind, false);
      h1 = half_length(kind, true);
    }
    Leaf leaf;
    leaf.above = lr.unit() * undrawn;
    leaf.cx = lr.unit() * cell_m;
    leaf.cy = lr.unit() * cell_m;
    leaf.angle = lr.unit() * k_pi;
    leaf.half = .5 * lerp(h0, h1, lr.unit());
    leaf.width = lerp(a0, a1, lr.unit());
    leaf.tone = det::exp(-k_sward_extinction * leaf.above) * (.85 + .3 * lr.unit());
    leaf.top = .5 * (h0 + h1);
    live.push_back(leaf);
  }
  std::sort(live.begin(), live.end(), [](const Leaf& a, const Leaf& b) {
    return a.above > b.above || (a.above == b.above && a.cx < b.cx);
  });
  Vector<f64> live_cover;
  live_cover.assign(n, 0.0);
  const f64 texel_m = cell_m / pixels;
  const f64 blade_roughness = static_cast<f64>(mesh.materials[0].roughness);
  const f64 length = sward_height_scale_m(params);  // G238: the longest kind's
  for (const Leaf& leaf : live) {
    const f64 leaf_top = leaf.top;
    const f64 dx = det::cos(leaf.angle), dy = det::sin(leaf.angle);
    const f64 reach = leaf.half + leaf.width + texel_m;
    const i64 x0 = static_cast<i64>(std::floor((leaf.cx - reach) / texel_m));
    const i64 x1 = static_cast<i64>(std::floor((leaf.cx + reach) / texel_m));
    const i64 y0 = static_cast<i64>(std::floor((leaf.cy - reach) / texel_m));
    const i64 y1 = static_cast<i64>(std::floor((leaf.cy + reach) / texel_m));
    const f64 h = leaf_top * (undrawn > 0 ? 1 - leaf.above / undrawn : 1);
    for (i64 py = y0; py <= y1; ++py) {
      for (i64 px = x0; px <= x1; ++px) {
        const f64 ox = (static_cast<f64>(px) + .5) * texel_m - leaf.cx;
        const f64 oy = (static_cast<f64>(py) + .5) * texel_m - leaf.cy;
        const f64 along = std::clamp(ox * dx + oy * dy, -leaf.half, leaf.half);
        const f64 ex = ox - along * dx, ey = oy - along * dy;
        const f64 d = std::sqrt(ex * ex + ey * ey);
        // A box filter a texel wide across the leaf: the overlap of the leaf's width with the
        // texel's, so a leaf thinner than a texel keeps its area and the cover follows the gap law.
        const f64 a = std::max(0.0, std::min(d + .5 * leaf.width, .5 * texel_m) -
                                        std::max(d - .5 * leaf.width, -.5 * texel_m)) /
                      texel_m;
        if (a <= 0) continue;
        const u32 wx = static_cast<u32>(((px % pixels) + pixels) % pixels);
        const u32 wy = static_cast<u32>(((py % pixels) + pixels) % pixels);
        const u32 i = wy * pixels + wx;
        const f64 ak = std::min(a, 1.0);
        FloorTexel& g = ground[i];
        for (u32 c = 0; c < 3; ++c)
          g.colour[c] = lerp(g.colour[c], static_cast<f64>(k_sward_leaf_albedo[c]) * leaf.tone, ak);
        g.roughness = lerp(g.roughness, blade_roughness, ak);
        g.height_m = lerp(g.height_m, std::max(g.height_m, h), ak);
        live_cover[i] = 1 - (1 - live_cover[i]) * (1 - ak);
      }
    }
  }
  out.colour.assign(n * 4, u8{0});
  out.normal.assign(n * 4, u8{0});
  out.roughness.assign(n, u8{0});
  out.height.assign(n, u8{0});
  out.part.assign(n, u8{0});
  f64 near_sum[3]{}, cover_sum = 0, live_sum = 0;
  u64 floor_count[3]{};
  for (u32 y = 0; y < pixels; ++y) {
    for (u32 x = 0; x < pixels; ++x) {
      const u32 i = y * pixels + x;
      const FloorTexel& f = ground[i];
      const f64 c = bake.colour[i * 4 + 3] / 255.0;
      // The drawn blades' top view over the baked leaves and the floor: colour, roughness, normal
      // and height the drawn blade's by its cover, the ground's between.
      for (u32 k = 0; k < 3; ++k) {
        const f64 blade =
            c > 0 ? static_cast<f64>(texture::srgb8_to_linear(bake.colour[i * 4 + k])) : 0.0;
        const u8 code =
            texture::linear_to_srgb8(static_cast<f32>(c * blade + (1 - c) * f.colour[k]));
        out.colour[i * 4 + k] = code;
        near_sum[k] += static_cast<f64>(texture::srgb8_to_linear(code));
      }
      out.colour[i * 4 + 3] = 255;
      const f64 r = c * blade_roughness + (1 - c) * f.roughness;
      out.roughness[i] = static_cast<u8>(std::clamp(std::floor(r * 255 + .5), 0.0, 255.0));
      const f64 blade_h = c > 0 ? std::clamp(static_cast<f64>(depth[i]) / length, 0.0, 1.0) : 0.0;
      const f64 h = c * blade_h + (1 - c) * std::clamp(f.height_m / length, 0.0, 1.0);
      out.height[i] = static_cast<u8>(std::clamp(std::floor(h * 255 + .5), 0.0, 255.0));
      // The ground's normal from its height's central differences, wrapped; the drawn blade's from
      // the bake where it covers. OpenGL +Y: the image's up is the tangent's y, opposite the rows.
      const u32 xl = (x + pixels - 1) % pixels, xr = (x + 1) % pixels;
      const u32 yu = (y + pixels - 1) % pixels, yd = (y + 1) % pixels;
      const f64 dhdx =
          (ground[y * pixels + xr].height_m - ground[y * pixels + xl].height_m) / (2 * texel_m);
      const f64 dhdrow =
          (ground[yd * pixels + x].height_m - ground[yu * pixels + x].height_m) / (2 * texel_m);
      const D3 under = normalized(D3{-.5 * dhdx, .5 * dhdrow, 1});
      D3 top = under;
      if (c > 0)
        top = normalized(D3{bake.normal[i * 4] / 127.5 - 1, bake.normal[i * 4 + 1] / 127.5 - 1,
                            bake.normal[i * 4 + 2] / 127.5 - 1});
      const D3 nrm = normalized(top * c + under * (1 - c));
      const f64 nv[3] = {nrm.x, nrm.y, nrm.z};
      for (u32 k = 0; k < 3; ++k)
        out.normal[i * 4 + k] =
            static_cast<u8>(std::clamp(std::floor((nv[k] * .5 + .5) * 255 + .5), 0.0, 255.0));
      out.normal[i * 4 + 3] = 255;
      out.part[i] = c >= .5 ? 3 : (live_cover[i] >= .5 ? 4 : f.part);
      cover_sum += c;
      live_sum += live_cover[i];
      ++floor_count[f.part];
    }
  }
  const f64 inv = 1.0 / static_cast<f64>(n);
  out.near_mean = Vec3{static_cast<f32>(near_sum[0] * inv), static_cast<f32>(near_sum[1] * inv),
                       static_cast<f32>(near_sum[2] * inv)};
  out.blade_cover = cover_sum * inv;
  out.live_cover = live_sum * inv;
  for (u32 k = 0; k < 3; ++k)
    out.floor_share[k] = static_cast<f64>(floor_count[k]) * inv;
  // G255: the canopy's cover from straight above, which the drawn blades' falls short of.
  out.target_cover = 1 - det::exp(-k_sward_extinction * canopy_lai);
  // Far: the real canopy along a low view, 1 - exp(-0.5 LAI / sin(elevation)) of it (about one for
  // every form), its colour the green canopy's with the form's standing dead, over the near ground.
  const f64 elevation = k_sward_far_elevation_deg * (k_pi / 180);
  out.view_cover = 1 - det::exp(-k_sward_extinction * canopy_lai / det::sin(elevation));
  const f64 dead = bed.standing_dead;
  const f64 near_mean[3] = {near_sum[0] * inv, near_sum[1] * inv, near_sum[2] * inv};
  f64 far[3];
  for (u32 k = 0; k < 3; ++k) {
    const f64 canopy = (1 - dead) * k_sward_canopy_albedo[k] + dead * k_sward_dead_canopy_albedo[k];
    far[k] = out.view_cover * canopy + (1 - out.view_cover) * near_mean[k];
  }
  out.far_colour =
      Vec3{static_cast<f32>(far[0]), static_cast<f32>(far[1]), static_cast<f32>(far[2])};
  return true;
}
namespace {
image::Image card_image_for(const assets::MeshData& mesh, const TreeLevels& levels) {
  BakeLook look;
  look.leaf = mesh.materials[0].base_color;
  BakedAtlas cards;
  bake_level(mesh, levels, levels.levels[1], look, cards);
  image::Image image;
  image.width = cards.width;
  image.height = cards.height;
  image.channels = 4;
  image.pixels = std::move(cards.colour);
  return image;
}
// `across` and `up` are the view direction's horizontal and vertical parts: 30 degrees of
// elevation, the cook's fit, unless a caller names another (G136's coverage against elevation).
SwardCoverage measure_sward_impl(const assets::MeshData& mesh, const TreeLevels& levels,
                                 const image::Image& card_image, u32 pixels, u32 first, u32 end,
                                 f64 across, f64 up) {
  SwardCoverage result;
  if (levels.levels.size() != 2 || mesh.materials.empty()) return result;
  BakeLook look;
  look.leaf = mesh.materials[0].base_color;
  for (u32 view = 0; view < 4; ++view) {
    const f64 angle = view * .5 * k_pi;
    const D3 n{det::cos(angle) * across, up, det::sin(angle) * across};
    const D3 u = normalized(cross(k_up, n));
    const D3 v = normalized(cross(n, u));
    BakeView frame;
    frame.u_axis = to_f32(u);
    frame.v_axis = to_f32(v);
    frame.normal = to_f32(n);
    f64 u0 = 1e30, u1 = -1e30, v0 = 1e30, v1 = -1e30;
    for (const Vec3& p : mesh.positions) {
      const D3 q = from_f32(p);
      const f64 pu = detail::dot(q, u), pv = detail::dot(q, v);
      u0 = std::min(u0, pu);
      u1 = std::max(u1, pu);
      v0 = std::min(v0, pv);
      v1 = std::max(v1, pv);
    }
    frame.u_min = static_cast<f32>(u0);
    frame.u_max = static_cast<f32>(u1);
    frame.v_min = static_cast<f32>(v0);
    frame.v_max = static_cast<f32>(v1);
    for (u32 tier = first; tier < end; ++tier) {
      assets::MeshData source = mesh;
      if (tier != 0) source.indices = levels.levels[tier - 1].indices;
      TreeLevels source_levels;
      source_levels.leaf_index_end = source.indices.size();
      TreeLevel probe;
      probe.tile_px = pixels;
      BakeJob job;
      job.view = job.card = frame;
      job.ranges.push_back({0, source.indices.size()});
      probe.jobs.push_back(std::move(job));
      BakeLook sample = look;
      if (tier == 2) {
        sample.leaf = {1, 1, 1, 1};
        sample.leaf_image = &card_image;
        sample.leaf_cutoff = levels.levels[1].alpha_cutoff;
      }
      BakedAtlas projected;
      bake_level(source, source_levels, probe, sample, projected);
      u64 coverage = 0;
      for (u32 i = 3; i < projected.colour.size(); i += 4)
        coverage += projected.colour[i];
      result.fraction[tier][view] =
          static_cast<f32>(static_cast<f64>(coverage) / (pixels * pixels * 255));
    }
  }
  return result;
}

void fit_lods(assets::MeshData& mesh, TreeLevels& levels, u32 coarse_first,
              const Vector<CoarseShape>& shapes) {
  // Cold cook only. Four directions prevent fitting one flattering side; the public 256 px
  // probe independently measures the result. This fits area, not pixelwise shape or parallax.
  constexpr u32 pixels = 128;
  const image::Image empty;
  const auto reference = measure_sward_impl(mesh, levels, empty, pixels, 0, 2);
  auto measured = reference;
  f64 near_sum = 0;
  for (f32 v : measured.fraction[0])
    near_sum += static_cast<f64>(v);
  if (!(near_sum > 0)) return;
  f64 width = 1;
  // Coarse proxy width may change by at most a quarter; the natural near leaves never change.
  for (u32 iteration = 0; iteration < 3; ++iteration) {
    f64 coarse_sum = 0;
    for (f32 v : measured.fraction[1])
      coarse_sum += static_cast<f64>(v);
    if (!(coarse_sum > 0)) break;
    const f64 next = std::clamp(width * near_sum / coarse_sum, .75, 1.25);
    if (std::abs(next - width) < .001) break;
    const f32 factor = static_cast<f32>(next / width);
    // Each coarse blade is pairs of edge vertices, optionally followed by one pointed tip.
    u32 at = coarse_first;
    for (const CoarseShape& shape : shapes) {
      for (u32 row = 0; row < shape.pairs; ++row) {
        const Vec3 centre = (mesh.positions[at] + mesh.positions[at + 1]) * .5f;
        mesh.positions[at] = centre + (mesh.positions[at] - centre) * factor;
        mesh.positions[at + 1] = centre + (mesh.positions[at + 1] - centre) * factor;
        at += 2;
      }
      if (shape.apex) ++at;
    }
    width = next;
    measured = measure_sward_impl(mesh, levels, empty, pixels, 1, 2);
  }
  const auto image = card_image_for(mesh, levels);
  f32 low = .05f, high = .95f, best = levels.levels[1].alpha_cutoff;
  f64 best_error = 1e30;
  for (u32 iteration = 0; iteration < 7; ++iteration) {
    const auto cards = measure_sward_impl(mesh, levels, image, pixels, 2, 3);
    f64 error = 0, sum = 0;
    for (u32 view = 0; view < 4; ++view) {
      const f64 near = static_cast<f64>(reference.fraction[0][view]);
      if (near > 0)
        error = std::max(error, std::abs(static_cast<f64>(cards.fraction[2][view]) / near - 1));
      sum += static_cast<f64>(cards.fraction[2][view]);
    }
    const f32 cutoff = levels.levels[1].alpha_cutoff;
    if (error < best_error) {
      best_error = error;
      best = cutoff;
    }
    if (sum > near_sum)
      low = cutoff;
    else
      high = cutoff;
    levels.levels[1].alpha_cutoff = (low + high) * .5f;
  }
  levels.levels[1].alpha_cutoff = best;
}
}  // namespace
// `sward_atan` below is a port of fdlibm's s_atan.c (version 1.3 95/01/18), whose notice, as
// its licence asks, is preserved here (third_party/LICENSES.md, "Ported, not vendored"):
//
// ====================================================
// Copyright (C) 1993 by Sun Microsystems, Inc. All rights reserved.
//
// Developed at SunSoft, a Sun Microsystems, Inc. business.
// Permission to use, copy, modify, and distribute this
// software is freely granted, provided that this notice
// is preserved.
// ====================================================
//
// fdlibm's s_atan.c (Sun Microsystems, 1993), the reference the FreeBSD and glibc arctangents
// descend from: reduce |x| to |t| <= 7/16 against atan(0.5), atan(1), atan(1.5) or atan(inf), each
// in a high and a low part, then an odd polynomial of degree 23. Its coefficients are written as
// their bit patterns, as core/math/deterministic.h writes its own, so no decimal conversion stands
// between the source and the constant. IEEE + - * / only and contraction off: the same bits on
// every toolchain. fdlibm states an error under 1 ulp; the forms tests hold it to 2 against
// `std::atan`.
f64 sward_atan(f64 x) noexcept {
  constexpr auto b = [](u64 v) { return std::bit_cast<f64>(v); };
  static constexpr f64 hi[4] = {b(0x3FDDAC670561BB4Full), b(0x3FE921FB54442D18ull),
                                b(0x3FEF730BD281F69Bull), b(0x3FF921FB54442D18ull)};
  static constexpr f64 lo[4] = {b(0x3C7A2B7F222F65E2ull), b(0x3C81A62633145C07ull),
                                b(0x3C7007887AF0CBBDull), b(0x3C91A62633145C07ull)};
  static constexpr f64 at[11] = {
      b(0x3FD555555555550Dull), b(0xBFC999999998EBC4ull), b(0x3FC24924920083FFull),
      b(0xBFBC71C6FE231671ull), b(0x3FB745CDC54C206Eull), b(0xBFB3B0F2AF749A6Dull),
      b(0x3FB10D66A0D03D51ull), b(0xBFADDE2D52DEFD9Aull), b(0x3FA97B4B24760DEBull),
      b(0xBFA2B4442C6A6C2Full), b(0x3F90AD3AE322DA11ull)};
  const u64 bits = std::bit_cast<u64>(x);
  const bool negative = (bits >> 63) != 0;
  const u32 ix = static_cast<u32>(bits >> 32) & 0x7fffffffu;
  if (ix >= 0x44100000u) {  // |x| >= 2^66, or not a number
    if (x != x) return x;
    return negative ? -(hi[3] + lo[3]) : hi[3] + lo[3];
  }
  int id = -1;
  f64 t = x;
  if (ix < 0x3fdc0000u) {            // |x| < 7/16
    if (ix < 0x3e400000u) return x;  // |x| < 2^-27: atan(x) rounds to x
  } else {
    t = negative ? -x : x;
    if (ix < 0x3ff30000u) {    // |x| < 19/16
      if (ix < 0x3fe60000u) {  // 7/16 <= |x| < 11/16
        id = 0;
        t = (2.0 * t - 1.0) / (2.0 + t);
      } else {  // 11/16 <= |x| < 19/16
        id = 1;
        t = (t - 1.0) / (t + 1.0);
      }
    } else if (ix < 0x40038000u) {  // 19/16 <= |x| < 39/16
      id = 2;
      t = (t - 1.5) / (1.0 + 1.5 * t);
    } else {  // 39/16 <= |x| < 2^66
      id = 3;
      t = -1.0 / t;
    }
  }
  const f64 z = t * t, w = z * z;
  const f64 s1 = z * (at[0] + w * (at[2] + w * (at[4] + w * (at[6] + w * (at[8] + w * at[10])))));
  const f64 s2 = w * (at[1] + w * (at[3] + w * (at[5] + w * (at[7] + w * at[9]))));
  if (id < 0) return t - t * (s1 + s2);
  const f64 r = hi[id] - ((t * (s1 + s2) - lo[id]) - t);
  return negative ? -r : r;
}
namespace {
// G138: whether a cell takes a score's positive form. `across` is the score's change over the
// band's width; inside the band the positive form's share is a smoothstep of the cell's distance
// from the boundary, read as score / gradient, reaching 5 % and 95 % at half the band to each side,
// and the cell's own uniform `draw` decides. A band or a gradient of zero is the score's sign,
// G137's line.
bool positive(f64 score, f64 across, f64 draw) noexcept {
  if (!(across > 0)) return score > 0;
  return draw < smoothstep01(.5 + k_sward_band_span * score / across);
}
}  // namespace
SwardForm sward_site_form(const SwardStature& r, const SwardSite& s) noexcept {
  const f64 lo = static_cast<f64>(r.slope_lo_deg), hi = static_cast<f64>(r.slope_hi_deg);
  const f64 steep =
      hi > lo ? smoothstep01((s.slope_deg - lo) / (hi - lo)) : (s.slope_deg >= lo ? 1 : 0);
  const f64 wet = clamp01(s.wet), shade = clamp01(s.shade);
  const f64 tall = static_cast<f64>(r.tall_bias) +
                   static_cast<f64>(r.noise) * (2 * s.noise_tall - 1) +
                   static_cast<f64>(r.wet_tall) * wet + static_cast<f64>(r.steep_tall) * steep +
                   static_cast<f64>(r.shade_tall) * shade;
  const f64 tussock =
      static_cast<f64>(r.tussock_bias) + static_cast<f64>(r.noise) * (2 * s.noise_tussock - 1) +
      static_cast<f64>(r.wet_tussock) * wet + static_cast<f64>(r.steep_tussock) * steep +
      static_cast<f64>(r.shade_tussock) * shade;
  // G138, the band (flora.md, "Where two forms meet"): a score's change across the band's width is
  // its gradient times the width, and the gradient is the mosaic noise's (the term that draws a
  // meadow's patches), 2 |noise| per unit of the noise's own.
  const f64 band = static_cast<f64>(r.band_m), weight = 2 * std::fabs(static_cast<f64>(r.noise));
  const bool is_tall = positive(tall, band * weight * s.gradient_tall, s.draw_tall);
  const bool is_tussock = positive(tussock, band * weight * s.gradient_tussock, s.draw_tussock);
  if (is_tall) return is_tussock ? SwardForm::tall_tussock : SwardForm::tall_sod;
  return is_tussock ? SwardForm::short_tussock : SwardForm::short_sod;
}
namespace {
// The mosaic noise's four nodes and the eased fractions between them, shared by the value and its
// gradient so the two are the same arithmetic.
struct MosaicCell {
  f64 n00, n10, n01, n11, ux, uz, tx, tz;
};
MosaicCell mosaic_cell(u64 seed, f64 x_m, f64 z_m, f64 scale_m) noexcept {
  const f64 fx = x_m / scale_m, fz = z_m / scale_m;
  const f64 x0 = std::floor(fx), z0 = std::floor(fz);
  const i64 ix = static_cast<i64>(x0), iz = static_cast<i64>(z0);
  const auto ease = [](f64 t) { return t * t * (3 - 2 * t); };
  const auto node = [seed](i64 a, i64 b) {
    const u64 h = hash_combine(hash_combine(seed, static_cast<u64>(a)), static_cast<u64>(b));
    return static_cast<f64>(h >> 11) / 9007199254740992.0;
  };
  MosaicCell c;
  c.ux = fx - x0;
  c.uz = fz - z0;
  c.tx = ease(c.ux);
  c.tz = ease(c.uz);
  c.n00 = node(ix, iz);
  c.n10 = node(ix + 1, iz);
  c.n01 = node(ix, iz + 1);
  c.n11 = node(ix + 1, iz + 1);
  return c;
}
f64 mosaic_value(const MosaicCell& c) noexcept {
  return lerp(lerp(c.n00, c.n10, c.tx), lerp(c.n01, c.n11, c.tx), c.tz);
}
}  // namespace
f64 sward_mosaic_noise(u64 seed, f64 x_m, f64 z_m, f64 scale_m) noexcept {
  return mosaic_value(mosaic_cell(seed, x_m, z_m, scale_m));
}
f64 sward_mosaic_noise_gradient(u64 seed, f64 x_m, f64 z_m, f64 scale_m, f64& d_x,
                                f64& d_z) noexcept {
  const MosaicCell c = mosaic_cell(seed, x_m, z_m, scale_m);
  // d/du of the ease u^2 (3 - 2u) is 6u(1 - u); the lattice is scale_m metres a side.
  const f64 ex = 6 * c.ux * (1 - c.ux) / scale_m, ez = 6 * c.uz * (1 - c.uz) / scale_m;
  d_x = ex * lerp(c.n10 - c.n00, c.n11 - c.n01, c.tz);
  d_z = ez * (lerp(c.n01, c.n11, c.tx) - lerp(c.n00, c.n10, c.tx));
  return mosaic_value(c);
}
SwardCoverage measure_sward_coverage(const assets::MeshData& mesh, const TreeLevels& levels) {
  if (levels.levels.size() != 2 || mesh.materials.empty()) return {};
  return measure_sward_impl(mesh, levels, card_image_for(mesh, levels), 256, 0, 3);
}
SwardCoverage measure_sward_coverage_at(const assets::MeshData& mesh, const TreeLevels& levels,
                                        f64 elevation_deg) {
  if (levels.levels.size() != 2 || mesh.materials.empty()) return {};
  const f64 e = elevation_deg * (k_pi / 180.0);
  return measure_sward_impl(mesh, levels, card_image_for(mesh, levels), 256, 0, 3, det::cos(e),
                            det::sin(e));
}
}  // namespace engine::flora

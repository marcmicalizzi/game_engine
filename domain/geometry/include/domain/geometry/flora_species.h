#pragma once

// Species identifiers and motion traits carried by generated geometry. This contract remains
// readable without the optional flora solver (like ClusterFileMotionPart); growth stays in flora.
#include <core/base/types.h>

#include <string_view>

namespace engine::geometry {
enum class FloraSpecies : u8 {
  date_palm,
  broadleaf,
  conifer,
  birch,
  willow,
  orchard,
  ancient,
  shrub,
  fern,
  tuft,
  herb,
  maple,
  oak,
  elm,
  walnut,
  beech,
  ash,
  pine,
  spruce,
  cedar,
  juniper,
  aspen,
  fir,
  hemlock,
  alder,
  sward,
  cover,
  ivy,
  roots,
  litter,
  basswood,
  black_cherry,
  sycamore,
  beaked_hazel,
  bearberry,
  blackberry,
  red_osier_dogwood,
  big_sagebrush,
  sedge,
  tussock,
  rush,
  reed,
  cattail,
  arrowhead,
  water_lily,
  pond_lily,
  silene_acaulis,
  saxifraga_paniculata,
  salix_herbacea,
  meadow
};
// **How a species moves** (renderer.md, "The flora stage"; R95). `parts`: posed per part on the
// CPU, parent-first, each instance a run of the frame's part-pose table (the trees). `field`: posed
// on the GPU by the pool pass from the wind at the vertex, with no CPU state and no pose table —
// one parentless part per blade, its root the part's pivot (the sward, grass-sward.md's contract).
// `none`: a contract that does not move at all — the cover capability's moss and lichen mats
// (domain/cover), whose part 0 is a geometry-less root only so collision leaves them out. The
// renderer draws such a mesh rigid without a warning, rather than refusing it as a tree.
enum class FloraMotionKind : u8 { parts, field, none };
// **How a species casts** (renderer.md, "The caster policy"; R95). `traced`: in the ray tracing
// chain's records at all; `cascades`: how many of the sun's nearest cascades it is drawn into (0
// none, `k_flora_all_cascades` every one); `rest_pose`: a cascade draws it from the grid, never
// from the deformed-vertex pool. Three bytes, alignment 1.
inline constexpr u8 k_flora_all_cascades = 0xFF;
struct FloraCasterPolicy {
  bool traced = true;
  u8 cascades = k_flora_all_cascades;
  bool rest_pose = false;
};
// **What a species' crown sounds like in the wind** (world_sound.md, "A crown's class is
// declared"; S112-3): `blade`, a broadleaf's leaves; `needle`, a conifer's needles (`needle_um`
// their width); `none`, not a crown — the ground's cover, the grasses, sedges and reeds, the water
// plants, the alpine mats and the low shrubs, whose rustle is not the canopy's law. A species is
// silent until it declares one, so a new species is never heard as a broadleaf by default.
enum class FloraCanopy : u8 { none, blade, needle };
struct FloraSpeciesInfo {
  FloraSpecies id;
  std::string_view name;
  bool profile;  // the Tree recipe family; named shrub recipes use ShrubGrowth instead
  u32 triangle_budget;
  f32 compliance[4];
  // A tree's defaults: posed by parts, traced, in every cascade, casting its swaying pose.
  FloraMotionKind motion = FloraMotionKind::parts;
  FloraCasterPolicy casters{};
  // Its crown's sound (in the padding the struct already had: 56 bytes either way). The needles'
  // width as the material generator draws a spray (matgen.schema's `Spray.needle_width_um`, 1,200
  // by default, its Scots pine 1,700); 0 where it is not a conifer.
  FloraCanopy canopy = FloraCanopy::none;
  u16 needle_um = 0;
};
// Named profiles own their budgets here; legacy solvers retain their schema defaults (zero here).
inline constexpr FloraSpeciesInfo k_flora_species[] = {
    {FloraSpecies::date_palm,
     "date_palm",
     false,
     0,
     {.012f, .10f, .12f, .14f},
     FloraMotionKind::parts,
     {},
     FloraCanopy::blade},
    {FloraSpecies::broadleaf,
     "broadleaf",
     false,
     0,
     {.006f, .03f, .07f, .12f},
     FloraMotionKind::parts,
     {},
     FloraCanopy::blade},
    {FloraSpecies::conifer,
     "conifer",
     false,
     0,
     {.008f, .035f, .06f, .08f},
     FloraMotionKind::parts,
     {},
     FloraCanopy::needle,
     1200},
    {FloraSpecies::birch,
     "birch",
     false,
     0,
     {.015f, .05f, .09f, .14f},
     FloraMotionKind::parts,
     {},
     FloraCanopy::blade},
    {FloraSpecies::willow,
     "willow",
     false,
     0,
     {.006f, .03f, .08f, .16f},
     FloraMotionKind::parts,
     {},
     FloraCanopy::blade},
    {FloraSpecies::orchard,
     "orchard",
     false,
     0,
     {.006f, .025f, .06f, .10f},
     FloraMotionKind::parts,
     {},
     FloraCanopy::blade},
    {FloraSpecies::ancient,
     "ancient",
     false,
     0,
     {.0015f, .008f, .04f, .10f},
     FloraMotionKind::parts,
     {},
     FloraCanopy::blade},
    {FloraSpecies::shrub,
     "shrub",
     false,
     0,
     {.01f, .07f, .10f, .14f},
     FloraMotionKind::parts,
     {},
     FloraCanopy::blade},
    {FloraSpecies::fern, "fern", false, 0, {.01f, .18f, .20f, .22f}},
    {FloraSpecies::tuft, "tuft", false, 0, {.01f, .20f, .22f, .26f}},
    {FloraSpecies::herb, "herb", false, 0, {.01f, .16f, .18f, .20f}},
    {FloraSpecies::maple,
     "maple",
     true,
     200000,
     {.006f, .03f, .07f, .12f},
     FloraMotionKind::parts,
     {},
     FloraCanopy::blade},
    {FloraSpecies::oak,
     "oak",
     true,
     400000,
     {.006f, .03f, .07f, .12f},
     FloraMotionKind::parts,
     {},
     FloraCanopy::blade},
    {FloraSpecies::elm,
     "elm",
     true,
     1000000,
     {.006f, .03f, .07f, .12f},
     FloraMotionKind::parts,
     {},
     FloraCanopy::blade},
    {FloraSpecies::walnut,
     "walnut",
     true,
     1000000,
     {.006f, .03f, .07f, .12f},
     FloraMotionKind::parts,
     {},
     FloraCanopy::blade},
    {FloraSpecies::beech,
     "beech",
     true,
     900000,
     {.006f, .03f, .07f, .12f},
     FloraMotionKind::parts,
     {},
     FloraCanopy::blade},
    {FloraSpecies::ash,
     "ash",
     true,
     400000,
     {.006f, .03f, .07f, .12f},
     FloraMotionKind::parts,
     {},
     FloraCanopy::blade},
    {FloraSpecies::pine,
     "pine",
     true,
     60000,
     {.008f, .035f, .06f, .08f},
     FloraMotionKind::parts,
     {},
     FloraCanopy::needle,
     1700},
    {FloraSpecies::spruce,
     "spruce",
     true,
     60000,
     {.008f, .035f, .06f, .08f},
     FloraMotionKind::parts,
     {},
     FloraCanopy::needle,
     1200},
    {FloraSpecies::cedar,
     "cedar",
     true,
     80000,
     {.008f, .035f, .06f, .08f},
     FloraMotionKind::parts,
     {},
     FloraCanopy::needle,
     1200},
    {FloraSpecies::juniper,
     "juniper",
     true,
     30000,
     {.008f, .035f, .06f, .08f},
     FloraMotionKind::parts,
     {},
     FloraCanopy::needle,
     1200},
    {FloraSpecies::aspen,
     "aspen",
     true,
     300000,
     {.012f, .05f, .09f, .14f},
     FloraMotionKind::parts,
     {},
     FloraCanopy::blade},
    {FloraSpecies::fir,
     "fir",
     true,
     60000,
     {.008f, .035f, .06f, .08f},
     FloraMotionKind::parts,
     {},
     FloraCanopy::needle,
     1200},
    {FloraSpecies::hemlock,
     "hemlock",
     true,
     80000,
     {.008f, .04f, .08f, .12f},
     FloraMotionKind::parts,
     {},
     FloraCanopy::needle,
     1200},
    {FloraSpecies::alder,
     "alder",
     true,
     400000,
     {.01f, .04f, .08f, .12f},
     FloraMotionKind::parts,
     {},
     FloraCanopy::blade},
    // Posed as a field on the GPU (R95), with Tuft's blade compliance (the leaf class, read once
    // per mesh). It casts into the nearest cascade alone, from its rest pose, and is never traced:
    // grass-sward.md's "Confirmed wire contract", the owner's policy of 2026-10-25.
    {FloraSpecies::sward,
     "sward",
     false,
     2400,
     {.20f, .20f, .20f, .20f},
     FloraMotionKind::field,
     {false, 1, true}},
    // The cover capability's mats (cover.md): they stand still, so no compliance and no sway; they
    // cast as anything rigid does.
    {FloraSpecies::cover, "cover", false, 0, {0.0f, 0.0f, 0.0f, 0.0f}, FloraMotionKind::none},
    // Hanging ivy stems use a bounded young-climber analogue: 2.8 times oak's compliance,
    // from 8600 / 3074 MPa (ivy-stem-mechanics.md). This is not a measured Hedera modulus.
    {FloraSpecies::ivy, "ivy", false, 0, {.0168f, .084f, .196f, .336f}},
    // Terrain-fitted tree roots are rigid, with no per-instance wind state.
    {FloraSpecies::roots, "roots", false, 12000, {0, 0, 0, 0}, FloraMotionKind::none},
    // Fine, settled debris: rigid, untraced and only the nearest cascade (G103).
    {FloraSpecies::litter,
     "litter",
     false,
     0,
     {0, 0, 0, 0},
     FloraMotionKind::none,
     {false, 1, true}},
    {FloraSpecies::basswood,
     "basswood",
     true,
     400000,
     {.006f, .03f, .07f, .12f},
     FloraMotionKind::parts,
     {},
     FloraCanopy::blade},
    {FloraSpecies::black_cherry,
     "black_cherry",
     true,
     400000,
     {.006f, .03f, .07f, .12f},
     FloraMotionKind::parts,
     {},
     FloraCanopy::blade},
    {FloraSpecies::sycamore,
     "sycamore",
     true,
     600000,
     {.006f, .03f, .07f, .12f},
     FloraMotionKind::parts,
     {},
     FloraCanopy::blade},
    // Shrub growth profiles, separate from the tree-profile family. The inherited shrub
    // compliance is an authored analogue, not measured species biomechanics (G107).
    {FloraSpecies::beaked_hazel,
     "beaked_hazel",
     false,
     30000,
     {.01f, .07f, .10f, .14f},
     FloraMotionKind::parts,
     {},
     FloraCanopy::blade},
    {FloraSpecies::bearberry, "bearberry", false, 12000, {.01f, .07f, .10f, .14f}},
    {FloraSpecies::blackberry, "blackberry", false, 30000, {.01f, .07f, .10f, .14f}},
    {FloraSpecies::red_osier_dogwood,
     "red_osier_dogwood",
     false,
     90000,
     {.01f, .07f, .10f, .14f},
     FloraMotionKind::parts,
     {},
     FloraCanopy::blade},
    {FloraSpecies::big_sagebrush, "big_sagebrush", false, 16000, {.01f, .07f, .10f, .14f}},
    // Wetland dimensions and authored compliance: wetland-plants.md (G116).
    {FloraSpecies::sedge,
     "sedge",
     false,
     6000,
     {.12f, .12f, .12f, .12f},
     FloraMotionKind::field,
     {false, 1, true}},
    {FloraSpecies::tussock,
     "tussock",
     false,
     8000,
     {.12f, .12f, .12f, .12f},
     FloraMotionKind::field,
     {false, 1, true}},
    {FloraSpecies::rush,
     "rush",
     false,
     6000,
     {.08f, .08f, .08f, .08f},
     FloraMotionKind::field,
     {false, 1, true}},
    {FloraSpecies::reed,
     "reed",
     false,
     8000,
     {.08f, .08f, .08f, .08f},
     FloraMotionKind::field,
     {false, 1, true}},
    {FloraSpecies::cattail,
     "cattail",
     false,
     8000,
     {.08f, .08f, .08f, .08f},
     FloraMotionKind::field,
     {false, 1, true}},
    {FloraSpecies::arrowhead,
     "arrowhead",
     false,
     4000,
     {.08f, .08f, .08f, .08f},
     FloraMotionKind::field,
     {false, 1, true}},
    {FloraSpecies::water_lily,
     "water_lily",
     false,
     2000,
     {0, 0, 0, 0},
     FloraMotionKind::none,
     {false, 1, true}},
    {FloraSpecies::pond_lily,
     "pond_lily",
     false,
     2000,
     {0, 0, 0, 0},
     FloraMotionKind::none,
     {false, 1, true}},
    // G125: centimetre-high alpine mats are rigid, noncolliding, nearest-cascade cover.
    {FloraSpecies::silene_acaulis,
     "silene_acaulis",
     false,
     32000,
     {0, 0, 0, 0},
     FloraMotionKind::none,
     {false, 1, true}},
    {FloraSpecies::saxifraga_paniculata,
     "saxifraga_paniculata",
     false,
     4000,
     {0, 0, 0, 0},
     FloraMotionKind::none,
     {false, 1, true}},
    {FloraSpecies::salix_herbacea,
     "salix_herbacea",
     false,
     8000,
     {0, 0, 0, 0},
     FloraMotionKind::none,
     {false, 1, true}},
    // G167: a meadow's plants, a drift of one species' herbs a cell (flora.md, "The meadow at whole
    // density"), posed as a field like the sward: every plant one parentless part from its base, so
    // a tile holds the community's whole density with no run of the pose table. A herb's stem is
    // stiffer than a grass blade: the sedge's compliance (chosen), cast like the sward's.
    {FloraSpecies::meadow,
     "meadow",
     false,
     4000,
     {.12f, .12f, .12f, .12f},
     FloraMotionKind::field,
     {false, 1, true}},
};
constexpr bool valid_flora_catalogue() {
  for (u32 i = 0; i < sizeof(k_flora_species) / sizeof(k_flora_species[0]); ++i) {
    const auto& info = k_flora_species[i];
    if (static_cast<u32>(info.id) != i || info.name.empty()) return false;
    if (info.profile && info.triangle_budget < 8000) return false;
    for (const f32 value : info.compliance) {
      if (info.motion == FloraMotionKind::none ? value != 0.0f : !(value > 0.0f && value <= 1.0f))
        return false;
    }
    // A field species casts from a bounded set of cascades: one that cast its swaying pose into
    // every cascade would pay the pool pass once a cascade for every blade of grass.
    if (info.motion == FloraMotionKind::field && info.casters.cascades == k_flora_all_cascades)
      return false;
    // A conifer says how wide its needles are, and nothing else does (S112-3).
    if ((info.canopy == FloraCanopy::needle) != (info.needle_um != 0)) return false;
    for (u32 j = 0; j < i; ++j)
      if (k_flora_species[j].name == info.name) return false;
  }
  return true;
}
static_assert(valid_flora_catalogue(),
              "every species needs a unique name, budget and motion traits");
constexpr const FloraSpeciesInfo* flora_species_info(std::string_view name) {
  for (const auto& info : k_flora_species)
    if (info.name == name) return &info;
  return nullptr;
}
constexpr const FloraSpeciesInfo& flora_species_info(FloraSpecies id) {
  return k_flora_species[static_cast<u32>(id)];
}
// **Light through a grass blade** (G237;
// docs/experiments/grass-kinds.md, "7. Light through a blade"): the share of what it reflects a
// live grass leaf passes through its sheet, in the foliage optics' terms (`Material::transmission`,
// R164). Measured visible means read: crop leaves (maize and wheat among them) reflect 0.08 and
// transmit 0.05 (0.63 of it), C3 grasses reflect 0.05 with transmittance taken as the crops' (1.0
// of it; Majasalmi and Bright 2019); 0.8 is the middle of that range and the broadleaf's own rule
// (kit.h).
inline constexpr f32 k_grass_blade_transmission = 0.8f;
// The transmission a species' **two-sided material that declares no optics of its own** takes at
// the load when the renderer's `renderer.sward.transmission` is on (G237): the sward's blades and
// the cards and ribbons that stand for them, which its cooked containers carry with none, so the
// switch moves no cooked byte. Zero for every other species and for any material that declares its
// own optics: a tree's leaves carry theirs in the container (domain/flora's `kit.h`). The load and
// the early compile's worker both ask this one function.
constexpr f32 flora_blade_transmission(std::string_view species, bool double_sided,
                                       f32 transmission, f32 spread) noexcept {
  if (!double_sided || transmission > 0.0f || spread > 0.0f) return transmission;
  return species == "sward" ? k_grass_blade_transmission : transmission;
}
}  // namespace engine::geometry

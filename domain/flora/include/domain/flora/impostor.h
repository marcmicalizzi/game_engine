#pragma once

// The impostor chain of a tree (docs/subsystems/flora.md, "The impostor chain"; roadmap R89;
// docs/experiments/tree-allometry.md, "What the AAA pipelines do with a million leaves"): above the
// tree's finest leaves, **authored levels** of its cluster DAG — branch-group cards, one card a
// sub-tree standing for its leaves, merged one order further up at each level — and at the root a
// **whole-tree impostor**, a star of planes through the trunk. Every card and every plane carries a
// view of the solver's own finest geometry, **baked on the CPU** into an atlas (colour with the
// alpha the leaves cut, a tangent-space normal and, where the pack has a roughness image, a
// roughness), so a far card is the near twigs seen from afar — with the pack's normal map and
// roughness carried across (G93) — and needs no lab image. The levels are what
// `geometry::build_cluster_lod_levels` takes; the errors are geometric and honest, so the LOD
// selector needs no change.
//
// Deterministic like the solver: IEEE + - * / and sqrt only, a rasterizer in integer fixed point,
// and the same bytes from every toolchain (flora.md, "Determinism").

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/math.h>
#include <domain/assets/gltf.h>
#include <foundation/image/decode.h>

namespace engine::flora {

// One orthographic view the bake draws: from the side `normal` points to, looking back along it,
// over the rectangle [u_min, u_max] x [v_min, v_max] of the plane through `origin` that `u_axis`
// and `v_axis` span. Pixel row j of the tile is v = v_min + (j + 0.5) / rows of the extent, so the
// tile reads with the UV a card's quad carries.
struct BakeView {
  Vec3 origin{};
  Vec3 u_axis{1.0f, 0.0f, 0.0f};
  Vec3 v_axis{0.0f, 1.0f, 0.0f};
  Vec3 normal{0.0f, 0.0f, 1.0f};
  f32 u_min = 0.0f, u_max = 1.0f;
  f32 v_min = 0.0f, v_max = 1.0f;
};

// What a view draws: triangles of the solver's mesh, by range of `mesh.indices` or of a level's own
// indices, and the tile of the atlas it goes in.
struct BakeRange {
  u32 first_index = 0;
  u32 index_count = 0;
};
struct BakeJob {
  BakeView view;
  Vector<BakeRange> ranges;  // into the mesh's indices
  u32 tile = 0;              // row-major in the level's atlas
  // The card the job's geometry is drawn as (its rectangle exactly, no margin) and the tile that
  // card samples, which for a branch-group card is the one its root's hash picks and not always the
  // job's own: what the coverage bake compares the geometry against ("The coverage bake").
  BakeView card;
  u32 card_tile = 0;
  u32 group = 0;  // jobs of one volume are contiguous and are measured together
};

// What an authored level stands for.
enum class ImpostorKind : u32 {
  branch_group = 1,  // three orthogonal cards per subtree, merged `merge` orders up its twigs
  tree = 2,          // the whole tree: four vertical directions, each split into depth slices
};

// One authored level above the finest leaves.
struct TreeLevel {
  ImpostorKind kind = ImpostorKind::branch_group;
  u32 merge = 0;              // orders up the twigs a card's sub-tree reaches; 0 for the tree
  f32 error = 0.0f;           // mesh-space, metres: the cut's (geometry.md, "Authored levels")
  Vector<u32> indices;        // its triangles over the mesh's positions (appended past the finest)
  u32 groups = 0;             // the cards (planes for the tree)
  u32 tile_px = 64;           // a tile's side in texels
  u32 columns = 1, rows = 1;  // the atlas's tiles
  Vector<BakeJob> jobs;       // one per tile drawn
  // The largest distance any vertex of the geometry a card stands for lies from its card's plane
  // (the parallax term of `error`) and half a texel of the largest card (the bake's resolution).
  f32 parallax_m = 0.0f;
  f32 texel_m = 0.0f;
  // How the level nests (geometry's `build_cluster_lod_hierarchy`): every triangle's element — a
  // card, or the star as one — and every element's parent element in the next level (empty for the
  // last), so each card switches on its own sub-tree's sphere.
  Vector<u32> element_of_triangle;
  Vector<u32> parent_of_element;
  u32 elements = 0;
  // The coverage error (R91; flora.md, "The coverage bake"): `feature_m`, the size of what the
  // level stands in for (a leaf for the first branch-group level, a card of the level below for the
  // next), times `difference`, what the level changes at the pixel over a ring of views (0..1).
  // `difference` and `coverage_m` are filled by `measure_level`.
  f32 feature_m = 0.0f;
  f32 difference = 0.0f;
  f32 coverage_m = 0.0f;
  f32 alpha_cutoff = 0.5f;  // baked card material and coverage measurement use the same threshold
  // The bake keeps the geometry's coverage under the mask (G120; `ImpostorSpec::coverage_dither`),
  // each covered texel passing it with the probability of its coverage times `coverage_scale` /
  // 256, which `bake_matched` fits so the cards draw as much as the geometry does.
  bool coverage_dither = false;
  u32 coverage_scale = 256;
  // The least coverage error the level may carry, in metres (G123; flora.md, "The shrub"): the
  // container build takes the larger of this and `feature_m` times the measured difference. Zero,
  // every level but a shrub's star, is the measured error alone.
  f32 coverage_floor_m = 0.0f;
};

// Linear factors and optional decoded material images. Pure callers without images use the
// solver colours and optional ellipse outline; content-build hosts supply actual material pixels.
struct BakeLook {
  Vec4 bark{0.27f, 0.22f, 0.17f, 1.0f};
  Vec4 leaf{0.09f, 0.22f, 0.06f, 1.0f};
  bool leaf_outline = false;
  // Optional decoded sRGB base-colour image from the build host, with straight alpha.
  const image::Image* leaf_image = nullptr;
  const image::Image* bark_image = nullptr;
  Vec2 bark_scale{1, 1};
  f32 leaf_cutoff = .5f;
  // **The rest of the pack (G93; flora.md, "The impostor chain")**: optional decoded images of the
  // two materials' tangent-space normal maps (OpenGL convention, as the lab writes them) and of
  // their glTF metallic-roughness images (G the roughness). A material with a normal image has each
  // covered sample's shading normal bent by the map, in the frame of its own triangle's UVs, the
  // way the near surface bends it, with `*_normal_scale` the material's `normalTexture.scale`; a
  // material with a roughness image has each sample's roughness read from it times
  // `*_roughness`, and without one `*_roughness` is the scalar itself. The UV scales are the
  // sampled slot's own (a bark's are the pack's metres). With no image of either kind the bake is
  // byte for byte what it was.
  const image::Image* leaf_normal_image = nullptr;
  const image::Image* bark_normal_image = nullptr;
  const image::Image* leaf_roughness_image = nullptr;
  const image::Image* bark_roughness_image = nullptr;
  Vec2 bark_normal_uv_scale{1, 1};
  Vec2 bark_roughness_uv_scale{1, 1};
  f32 leaf_normal_scale = 1.0f;
  f32 bark_normal_scale = 1.0f;
  f32 leaf_roughness = 0.6f;
  f32 bark_roughness = 0.6f;
};

// Everything the solver hands the container build beyond its mesh: the levels above the finest
// leaves (rising errors, the tree's last), and where in `mesh.indices` the bark and the finest
// leaves are (what a view draws, and what is bark rather than leaf).
struct TreeLevels {
  Vector<TreeLevel> levels;
  u32 leaf_first_index = 0;  // mesh.indices from here to the finest leaves' end are leaves
  u32 leaf_index_end = 0;
  // Every finest leaf triangle's element of the first level (its sub-tree's card), in index order.
  Vector<u32> leaf_element;
  // G274: a rung no picture draws, built for the near field's caster cut alone (flora.md, "The near
  // sward's caster rung"): its triangles over the mesh's positions, its error, and the error of the
  // level above it in the chain (the cards'), which the container build turns into its clusters'
  // negative parent error (geometry's `make_caster_rung`). Empty, and both errors 0, for none: every
  // solver but a sward that asks for one (`Sward::caster_leaves`).
  Vector<u32> caster_indices;
  f32 caster_error = 0.0f;
  f32 caster_parent_error = 0.0f;
  // What the cook found whether or not it built the rung, for its provenance: the leaves kept and
  // the largest distance, metres, from a drawn leaf to the kept one standing for it (with half the
  // width added), before the lift over the coarse rung's error.
  u32 caster_kept = 0;
  f32 caster_measured_m = 0.0f;
};

// How finely the chain is baked: a branch-group card's tile and a whole-tree view's, in texels;
// zero builds none of that kind.
struct ImpostorSpec {
  u32 card_px = 64;
  u32 tree_px = 256;
  u32 representatives = 16;  // tiles a branch-group level's cards share (flora.md has why)
  u32 most_levels = 6;       // branch-group levels at most
  // **Coverage kept under the mask** (G120; flora.md, "The coverage under the mask"): a texel's
  // alpha is the share of its samples the geometry covers, and the card is alpha-tested at one
  // half, so a texel a quarter covered draws nothing and one three quarters covered draws whole —
  // a coin the broadleaf's opaque leaves hardly notice and a conifer's foliated-shoot images, a
  // quarter to a third opaque, toss on most of the crown. With this set each covered texel passes
  // the mask with the probability of its coverage times the level's `coverage_scale`, against a
  // threshold hashed from its place in the atlas (alpha distribution, Yuksel 2018; hashed alpha
  // testing, Wyman and McGuire 2017, done once at the bake), and `bake_matched` fits the scale so
  // the level draws as much as the geometry does: the share of a region's texels the mask keeps is
  // then a number the bake chose, and the texture step's coverage-preserving mips keep that share
  // at every level. Off, the bake is byte for byte what it was.
  bool coverage_dither = false;
  // **The star's least coverage error** (G123; flora.md, "The shrub"), metres, copied into the
  // star's `TreeLevel::coverage_floor_m`. A star standing straight over the finest geometry (no
  // branch-group level beneath it, as a shrub's) measures its difference at a leaf's scale, so its
  // coverage error is a leaf's and it replaces a thicket a few metres out, every stem drawn once a
  // direction; the shrub sets this from its stems so the star waits until they are sub-pixel.
  f32 coverage_floor_m = 0.0f;
  static constexpr u32 k_card_planes = 3;  // orthogonal views retain edge-on volume
  static constexpr u32 k_tree_slices = 4;  // depth layers in each far-tree vertical view
};

// A baked atlas: RGBA8 colour (sRGB, alpha the coverage the leaves cut) and RGBA8 tangent-space
// normal (xyz remapped to 0..1, alpha the same coverage), `width` x `height`, rows top first. When
// the look names a roughness image of either material, `roughness` is a third RGBA8 image in glTF's
// metallic-roughness packing — R 255, G the covered samples' mean roughness, B 0 (metallic), A 255,
// a texel nothing covers holding G 255 — and otherwise it stays empty, so a bake without one is
// the two images it always was.
struct BakedAtlas {
  u32 width = 0;
  u32 height = 0;
  Vector<u8> colour;
  Vector<u8> normal;
  Vector<u8> roughness;
};

// Draws one level's jobs over `mesh` into its atlas. `levels.leaf_first_index` says which of the
// mesh's triangles are leaves (shaded by `look.leaf`, cut by the outline when it asks) and which
// bark. Pure and single-threaded; the same bytes on every toolchain.
void bake_level(const assets::MeshData& mesh, const TreeLevels& levels, const TreeLevel& level,
                const BakeLook& look, BakedAtlas& out, Vector<f32>* depth = nullptr);

// **The coverage bake** (flora.md, "The coverage bake"; R91): every job's geometry and the card or
// cards that stand for it (the level's own atlas, `baked`), drawn on the CPU by the bake's
// rasterizer from a ring of views — eight azimuths at the horizon and four at 30 degrees above and
// below — at a resolution of four texels to `level.feature_m`, and compared texel by texel: the
// coverage difference (the summed absolute difference over the summed larger coverage, a soft one
// minus the overlap) and the colour difference where both draw, combined as 1 - (1 - a)(1 - c).
// Returns that difference, 0..1. Pure; the same bytes on every toolchain.
//
// `detail`, when given, receives what was pooled (G120): the two terms, and the coverage each side
// drew summed over every texel of every view, so a caller can say how much of the geometry's
// silhouette — a crown's needle mass — the level keeps (`kept`, the cards' over the geometry's).
struct LevelMeasure {
  f64 coverage = 0.0;  // the summed |a - b| over the summed max(a, b)
  f64 colour = 0.0;    // the mean colour difference where both draw, 0..1
  f64 geometry = 0.0;  // the summed coverage of the finest geometry, in texels
  f64 cards = 0.0;     // the summed coverage of the level's cards, in texels
  f64 kept = 0.0;      // cards / geometry
};
f32 measure_level(const assets::MeshData& mesh, const TreeLevels& levels, const TreeLevel& level,
                  const BakeLook& look, const BakedAtlas& baked, LevelMeasure* detail = nullptr);

// **The coverage match** (G120; flora.md, "The coverage under the mask"): bakes the level and
// measures it, and returns `measure_level`'s difference. A level without `coverage_dither` is one
// bake and one measure, the bytes they always were. A coverage-kept level whose cards draw more
// than the geometry over the measuring ring (`LevelMeasure::kept` above one: a star's four
// directions each carry every needle, so a sparse crown is drawn up to four times over between its
// planes) is fitted: `coverage_scale` is solved for kept = 1 by three steps of regula falsi from
// the bracket (0, 0)–(256, kept), the scales on a 1/256 grid, each trial the same bake under
// another mask (the coverage is read back from the alpha, so nothing is drawn again) and one
// measure, and the trial whose kept is nearest one is the answer — deterministic, and never above
// 256 (a texel cannot draw more needle than it has). `level.coverage_scale` is set to the one kept;
// `detail` receives its measure.
f32 bake_matched(const assets::MeshData& mesh, const TreeLevels& levels, TreeLevel& level,
                 const BakeLook& look, BakedAtlas& out, LevelMeasure* detail = nullptr);

}  // namespace engine::flora

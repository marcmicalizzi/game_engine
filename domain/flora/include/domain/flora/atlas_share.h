#pragma once

// Atlases shared by a species and a size class (docs/subsystems/flora.md, "Atlases shared by a size
// class"; roadmap G230). Every tree recipe bakes card and far atlases of its own (impostor.h), so a
// scene that shapes each tree by its own height and crown pays textures by the recipe. A recipe
// that sets `share_atlases` draws the baked pictures of its class's **stand-in** instead: a tree of
// the same species grown from the class alone. Every tree of the class works out the same stand-in,
// so the images they embed are the same bytes, which are one built texture and one upload
// (renderer.md, "One upload per distinct image"), whichever trees a scene or a tile names and in
// whatever order they are cooked.
//
// Deterministic like the solver: the class is found by comparing against a ladder of products of
// the recipe's own f64 step, never by a logarithm, and the stand-in's size with + - * / and sqrt,
// which IEEE rounds one way everywhere (contraction is off, ADR-0035). Whether a level is shared is
// decided by `measure_level`, whose ring of views takes the sine and cosine of twelve fixed angles
// from the C library, as every fitted atlas already does (`bake_matched`).

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/assets/gltf.h>
#include <domain/flora/impostor.h>
#include <domain/flora/motion.h>
#include <domain/flora/trees.h>

#include <schemas/flora.h>
#include <string>

namespace engine::flora {

// The sharing's version: mixed into the container's source hash of a recipe that shares, and of no
// other. Bump it with a change to the classes, to the stand-in or to what is accepted.
inline constexpr u32 k_atlas_share_version = 1;

// One size class to the next is the recipe's `FloraFile::atlas_class_step`; its default, and that
// the default has no source, are said there. These are the steps a recipe may ask for, authored:
// from the least, the ladder's 24 rungs end past 169 m, so the open class above them holds no tree
// the solver grows (60 m tall, limbs to 0.9 of that); at the most, a tree is already twice or half
// its stand-in.
inline constexpr f64 k_least_class_step = 1.25;
inline constexpr f64 k_most_class_step = 4.0;
// Whether a step is one of those; false, with a sentence naming the field, for any other and a NaN.
// At one or under, the ladder would never rise: every class but the first and the last empty.
bool class_step_in_range(f64 step, std::string& error);

// How far the shared cards' coverage may stand from the tree's own leaves, either way, before the
// tree keeps its own atlas (`LevelMeasure::kept` within 1 -+ this). SOURCE-OWED: authored, with no
// source for what a viewer sees at the switch. What the tree holds either side of it: a tree's own
// cards are fitted within about a tenth, and levels that drew a third too much were worth a row to
// mend (G121; flora.md, "The coverage under the mask").
inline constexpr f64 k_shared_kept_tolerance = 0.25;

// A crown as built, measured on the finest leaves: the clear stem below them, their height from the
// lowest to the highest, and twice their farthest reach from the trunk's axis. Metres.
struct CrownSize {
  f64 clear_m = 0.0;
  f64 length_m = 0.0;
  f64 width_m = 0.0;
};
CrownSize measure_crown(const assets::MeshData& mesh, const TreeLevels& levels,
                        const Motion& motion);

// The class: each measure's rung on the ladder 1 m, `step` m, its square, ...; rung 0 is everything
// under a metre, and a measure on a rung's edge is the rung above's. A class means nothing without
// its step, which both functions take in range.
struct CrownClass {
  u32 clear = 0;
  u32 length = 0;
  u32 width = 0;
  bool operator==(const CrownClass&) const = default;
};
CrownClass crown_class(const CrownSize& size, f64 step);
// The size at the class's middle: each rung's geometric mean, and for rung 0, which has no lower
// edge, 1 / sqrt(step) m, as if it had one a step below.
CrownSize crown_class_size(const CrownClass& of, f64 step);

// The recipe of the tree whose bake stands for a class of `file`'s step: the species' reference
// profile at the class's middle size, seeded by the class, with `file`'s materials, tile sizes and
// triangle budget (which decides whether a leaf card is a leaf or a cluster of them, so what a tile
// shows). Nothing else of `file` reaches it, its age, site and vitality included, so every tree of
// a class names the same one. The size is what the profile is asked for, held to `Tree`'s ranges;
// what it grows to is not measured against the class. False when the step is out of range, the
// species has no growth profile (`Tree`) to be grown from a size, or none of that size in range.
bool atlas_stand_in(const FloraFile& file, const CrownClass& of, FloraFile& out);

// A level of the chain that takes the stand-in's atlas: its images, and the coverage bake's
// difference measured between this tree's own leaves and those images.
struct SharedLevel {
  bool used = false;
  BakedAtlas atlas;
  f32 difference = 0.0f;
};

// Finds the class of the solved tree, bakes its stand-in and hands back, per level of `chain`,
// the atlas the level takes from it. A level is shared only when both trees lay it out alike and
// the shared cards draw this tree's coverage to `k_shared_kept_tolerance`; any other keeps the bake
// of its own that it had. The star's planes move to where the stand-in's stand, scaled to this
// tree's height and reach, so the trunk painted in each tile stands on this tree's trunk; its error
// is measured again. `report`, when given, receives the class and the number of levels shared.
// False, with a sentence, when the recipe's step is out of range or the stand-in did not solve.
bool share_atlases(const FloraFile& file, const BakeLook& look, const Motion& motion,
                   assets::MeshData& mesh, TreeLevels& chain, Vector<SharedLevel>& shared,
                   TreeReport* report, std::string& error);

}  // namespace engine::flora

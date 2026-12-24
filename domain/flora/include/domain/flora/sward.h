#pragma once

// G90: pure build-time sward geometry and the baked source of cards and ground.
#include <domain/flora/impostor.h>
#include <domain/flora/motion.h>
#include <domain/flora/trees.h>
#include <domain/geometry/cluster_file.h>

#include <schemas/flora.h>
#include <span>
#include <string>
#include <string_view>

namespace engine::flora {
// 6 (G137): the tussock layout, the raised crown base, the between-crown turf and two profiles.
// 7 (G138): the stature rule's transition band, and the slope's arctangent the sward's own.
// 8 (G141): the blade's albedo a live grass leaf's measured visible one.
// 9 (G236): the coarse rung's coverage error its geometric error at the geometric threshold.
// 10 (G265): a profile finer than the near leaf's floor drawn as fewer, wider leaves.
// 10 (G257, the same release): the ground image's top view of the drawn leaves wraps at the cell's
//    edges.
// 11 (G302): the engine's near-leaf floor 8 mm, 5 mm for a short sward, so a recipe that names none
//    draws other leaves.
inline constexpr u32 k_sward_version = 11;
struct SwardProfile {
  std::string_view name;
  f32 length_min_m, length_max_m, width_min_m, width_max_m;
  // Zero means no species-specific field measurement found, not zero biological density.
  u32 tillers_min_m2, tillers_max_m2;
  std::string_view seed_head;
};
std::span<const SwardProfile> sward_profiles() noexcept;
const SwardProfile* sward_profile(std::string_view name) noexcept;
// G265, the near leaf's floor (grass-kinds.md, "A near blade no finer than the eye can hold
// (G265)"): the owner's eye on the meadows of 2026-12-04 took the short sod's leaf as drawn (bent,
// 1-4 mm, 2.5 mm at its mean) as the finest that reads as grass and red fescue's (0.75 mm at its
// mean) as "random static" near. The floor is a drawn leaf's mean width in projected size at the
// near band: 1.59 px at 3840 x 2160 and the renderer's 55 degrees vertical, where a standing eye
// (1.7 m) on a level view first sees the ground (3.27 m), which is 2.5 mm there. That finest leaf
// is now the least a recipe may name (below); the engine's own floor is the owner's default.
// G302 (sward-leaf-floor.md, "The owner's decision: 8 mm", and "The rule: 8 mm, 5 mm where the
// sward is short"): walked at 2.5, 5 and 8 mm, 8 mm read best in almost every case (5.08 px at that
// eye), and the owner's side-by-side pictures of turf at real density took 5 mm for the short
// swards, where an 8 mm leaf four to six times as long as it is wide reads stubby. So a recipe that
// names no floor draws to `sward_default_leaf_floor_m`: 8 mm, or 5 mm where the sward it draws is
// shorter than `k_sward_short_height_m`. At 8 mm every profile but the two broadest (tall fescue's
// and cocksfoot's 8 mm means) is widened.
inline constexpr f64 k_sward_leaf_floor_m = .008;
// A short sward's floor (the owner's floor for very fine grass), and the height under which a sward
// is short: about a hand's breadth, between the mown, grazed and trodden turf (3.5 to 8 cm) and the
// uncut stands the owner took at 8 mm (16 cm and taller).
inline constexpr f64 k_sward_short_leaf_floor_m = .005;
inline constexpr f64 k_sward_short_height_m = .10;
// The least floor a recipe may name, millimetres (G265's finest leaf that reads as grass, the
// engine's floor until G302); the most is 16 mm.
inline constexpr f32 k_sward_leaf_floor_min_mm = 2.5f;
// The height the rule reads, metres: the profile's leaf length at the middle of the recipe's growth
// range (`growth_min` to `growth`, as `sward_recipe_form` reads it), or its `cut_height_m` where it
// names one and that is lower (a mown or grazed sward's height is its cut's). The leaf's length and
// not its standing height, since lean depends on the shoot; a leaf stands no higher. 0 for a
// recipe that names no profile.
f64 sward_drawn_height_m(const Sward& params) noexcept;
// G302: the floor a recipe that names none draws to: `k_sward_short_leaf_floor_m` where
// `sward_drawn_height_m` is under `k_sward_short_height_m`, else `k_sward_leaf_floor_m`. A pure
// function of the recipe, IEEE arithmetic.
f64 sward_default_leaf_floor_m(const Sward& params) noexcept;
// G298 (docs/experiments/sward-leaf-floor.md): a recipe may name its floor, `leaf_floor_mm`,
// 2.5 to 16 mm (`sward_in_range`); under `k_sward_leaf_floor_min_mm` is refused, and a named floor
// is kept whatever the sward's height.
// The floor a recipe draws to, metres: its `leaf_floor_mm` over 1000 where it names one, else
// `sward_default_leaf_floor_m`. 8 and 5 mm named are the engine's two floors to the bit (8, 5 and
// 1000 are exact and the division rounds once, as the literals do), so a recipe that names the one
// the rule chose draws the bytes one that names none does; 2.5 mm named draws what the engine's
// floor drew before G302.
f64 sward_leaf_floor_m(const Sward& params) noexcept;
// What a profile's leaves are drawn wider by: the floor over the profile's mean width, or 1 where
// that mean is at the floor or over it. Its leaves are then drawn at that many times their measured
// width, one in that many by index, so the leaf area and the cover from above hold. A pure
// function, IEEE arithmetic. The floor is a caller's: a recipe's is the overload below's.
f64 sward_drawn_width_scale(const SwardProfile& profile, f64 floor_m) noexcept;
// The same for a recipe, at its floor (`sward_leaf_floor_m`): 1 when it asks for its species' own
// width (`species_width`) or names no profile.
f64 sward_drawn_width_scale(const Sward& params) noexcept;
// ---- G238, a lawn of several kinds (grass-kinds.md, "A lawn of several kinds (G238)") ----------
// A recipe's `mix` names up to this many kinds beside its lead `species`: four kinds a patch.
inline constexpr u32 k_sward_mix_most = 3;
// The kind of each crown of a sod's patch, in the solve's crown order: 0 the lead, k the mix's k-th
// entry. Each kind holds its share of the crowns (the lead 1 minus the mix's) rounded down, and the
// crowns left go one each to the largest remainders, the earlier kind first on a tie, so a patch
// holds its shares to a crown; they are dealt over the patch by a shuffle from the recipe's seed
// and variant in a stream no other draw reads. All zero, with no draw, for a recipe that names no
// mix. False with `out` empty for a recipe out of range or a tussock.
bool sward_crown_kinds(const Sward& params, Vector<u8>& out);
// What the ground's height image is scaled to (and a cook's `ground_height_scale_m`): the longest
// `length_max_m` of the recipe's kinds, its lead's with no mix. 0 for a recipe naming no profile.
f64 sward_height_scale_m(const Sward& params) noexcept;
// How many times its species' width kind `kind` of the recipe is drawn at: 0 the lead (what
// `sward_drawn_width_scale(params)` gives), 1.. the mix's entries in order; 1 past the last kind or
// for a recipe out of range.
f64 sward_kind_drawn_width_scale(const Sward& params, u32 kind) noexcept;
// G246: the mean width the recipe's leaves are drawn at, metres, its widest kind's where it names a
// mix, so that no kind's mean leaf is handed over while it covers more than the width named: what an
// entry's `SwardPlacements::leaf_width_mm` asks for. 0 for a recipe naming no profile.
f64 sward_drawn_leaf_width_m(const Sward& params) noexcept;
bool sward_in_range(const Sward& params, std::string& error);
bool solve_sward(const Sward& params, assets::MeshData& out, TreeReport* report, std::string* error,
                 Motion* motion, TreeLevels* levels = nullptr,
                 Vector<geometry::ClusterFileSwardVertex>* attributes = nullptr);
// Orthographic top view of the same rest mesh, wrapped at the cell's edges (G257: the leaves that
// overhang one edge drawn in at the opposite one, as the tiled ground shows them). Uncovered pixels
// retain alpha zero;
// the cook combines them with its explicitly chosen soil, rather than inventing blade coverage.
void bake_sward_ground(const assets::MeshData& mesh, const TreeLevels& levels, f32 cell_m,
                       u32 pixels, BakedAtlas& out, Vector<f32>* height = nullptr);
// Fraction of a common orthographic frame covered from four azimuths at 30 degrees elevation.
// Rows: near, coarse, cards; columns: 0,90,180,270 degrees. Cards use their authored cutoff.
struct SwardCoverage {
  f32 fraction[3][4]{};
};
SwardCoverage measure_sward_coverage(const assets::MeshData& mesh, const TreeLevels& levels);
// The same at another elevation of the view, degrees (G136: the card against the near form as the
// view grazes; grass-sward.md, "Coverage against elevation").
SwardCoverage measure_sward_coverage_at(const assets::MeshData& mesh, const TreeLevels& levels,
                                        f64 elevation_deg);

// ---- G299, where a tussock's crowns stand (docs/experiments/sward-crowns-grounding.md) ---------
// A vertex of the cell grid takes one of `k_sward_crown_colours` colours, and a corner tile is the
// patch cooked for its four corners' colours: `k_sward_crown_tiles` tiles a density class.
inline constexpr u32 k_sward_crown_colours = 2;
inline constexpr u32 k_sward_crown_tiles = 16;
// Where a crown came from: a corner's pattern (one a colour), an edge's seam (one an ordered pair
// of colours and an orientation), the cell's own cross, or G137's lattice.
enum class SwardCrownRegion : u8 { corner, seam, cross, lattice };
// One crown's centre, metres, in the cell's frame (its centre at the origin, x and z the mesh's).
struct SwardCrown {
  f64 x = 0, z = 0;
  SwardCrownRegion region = SwardCrownRegion::lattice;
  bool offspring = false;  // drawn near an earlier crown of its region (`crown_clump_share`)
};
// What a corner tile's cross asked and what the tile holds. A seam that runs out of room hands its
// shortfall to the crosses of the two cells beside it, each crown with an even chance in each
// (`carried`, what this tile's cross took on for its four seams); a cross that runs out of room is
// `short_of`, and lowers the field's density by that much (the density case holds the mean).
struct SwardCrownReport {
  u32 asked = 0;     // the cross's count, `carried` included (a lattice: its crowns)
  u32 placed = 0;    // the crowns the tile holds, its corners' and seams' shares included
  u32 carried = 0;   // the seams' shortfall its cross took on
  u32 short_of = 0;  // what its cross could not place
};
// The inhibition distance in use, metres: `crown_inhibition_m`, or 2.5 clump_radius_m where it is 0
// (sward-crowns-grounding.md, section 2.3: Hovanes et al. 2018's scale on the tall tussock).
f64 sward_crown_inhibition_m(const Sward& params) noexcept;
// A tussock recipe's crown centres, in the order the solve gives each crown its leaves: with
// `lattice` G137's jittered lattice, the same bits the solve drew before G299; with `corners` the
// tile `crown_corners` of the set, its crowns in four steps (each a corner's pattern, each edge's
// seam, the cell's cross, offspring among them), every distance compared squared, every draw from
// an integer stream: no square root and no transcendental, so the same bits on every toolchain.
// `known`, where given, takes the crowns of the tile's four corners' patterns and four seams that
// stand in a neighbouring cell (the ones both cells draw the same), in this cell's frame. False
// for a recipe out of range or not a tussock, with the reason in `error`.
bool sward_crown_centres(const Sward& params, Vector<SwardCrown>& out,
                         SwardCrownReport* report = nullptr, Vector<SwardCrown>* known = nullptr,
                         std::string* error = nullptr);

// G137, the stature rule (flora.md, "Growth forms by site"). What a cell's site gives it: the
// wetness (0..1), the slope in degrees, the shade (0..1) and two values of the mosaic noise (0..1).
// G138 (flora.md, "Where two forms meet"): the two noises' gradient magnitudes there, per metre,
// which turn the band's metres into score, and two uniforms in [0, 1) from the cell's hash that
// draw its form inside the band. A gradient of zero leaves the score's sign to decide, as G137 did.
struct SwardSite {
  f64 wet = 0, slope_deg = 0, shade = 0;
  f64 noise_tall = .5, noise_tussock = .5;
  f64 gradient_tall = 0, gradient_tussock = 0;
  f64 draw_tall = .5, draw_tussock = .5;
};
// The arctangent the stature rule's slope and the patch's lean are measured with: fdlibm's, in
// plain IEEE arithmetic, so a form decided on a slope is the same bits on every toolchain (a
// builder asks the C library for no decision). Within 2 ulp of `std::atan` (the forms tests hold
// it).
f64 sward_atan(f64 x) noexcept;
// The form the rule picks for a site: never `any`. A pure function of its arguments.
SwardForm sward_site_form(const SwardStature& rule, const SwardSite& site) noexcept;
// Value noise in [0, 1] at (x_m, z_m) over a lattice of scale_m, its nodes' values hashes of
// seed and the node: smoothstep-bilinear, so it is continuous and its patches are the scale's.
f64 sward_mosaic_noise(u64 seed, f64 x_m, f64 z_m, f64 scale_m) noexcept;
// The same value, to the bit, and its gradient (per metre) from the same four nodes: the derivative
// of the smoothstep-bilinear interpolation, no further hash and no further sample (G138).
f64 sward_mosaic_noise_gradient(u64 seed, f64 x_m, f64 z_m, f64 scale_m, f64& d_x,
                                f64& d_z) noexcept;
// G138: the share of a smoothstep's unit over which it rises from 5 % to 95 %, 2u with
// u^3 - 0.75 u + 0.225 = 0 (smoothstep(1/2 + u) = 0.95): how the band's metres become the ramp's.
inline constexpr f64 k_sward_band_span = 0.7292992756568325;

// ---- G141, the ground under the sward (flora.md, "The ground under the sward") -----------------
// What lies under a sward between its blades, as shares of the floor that sum to one: standing and
// fallen dead leaves (thatch), bryophytes and bare soil (grass-sward.md, "The floor under a
// sward").
struct SwardFloorMix {
  f64 thatch = 0, moss = 0, soil = 0;
};
// The floor a form stands in: a tussock in thatch and soil, a sod on a closed mat of thatch and
// moss. `wet` and `shade` (0..1, the stature rule's own inputs) move share from soil and thatch to
// moss. A pure function; the shares sum to one.
SwardFloorMix sward_floor_mix(SwardForm form, f64 wet = 0, f64 shade = 0) noexcept;
// The floor under a cell, from the stature rule's own inputs: the form `sward_site_form` picks
// there, and the same site's wetness and shade.
SwardFloorMix sward_site_floor(const SwardStature& rule, const SwardSite& site) noexcept;
// The form a recipe draws, for a bake that is not told: a tussock where it has a crown spacing,
// tall where its leaves' grown length is 0.2 m or more (the stature rule's tall forms' range).
SwardForm sward_recipe_form(const Sward& params) noexcept;
// One part of the floor: its linear albedo and roughness, or a pack role's images in their place
// (sRGB colour; glTF metallic-roughness, G the roughness), repeating every `tile_m`.
struct SwardFloorPart {
  Vec3 colour{};
  f32 roughness = 0.9f;
  const image::Image* colour_image = nullptr;
  const image::Image* roughness_image = nullptr;
  f32 tile_m = 1.0f;
};
struct SwardFloor {
  SwardFloorMix mix;
  SwardFloorPart thatch, moss, soil;
  u64 seed = 1;
  // The leaf area index of the real canopy the drawn blades stand for: it shades the floor, its
  // undrawn leaves lie baked over the floor, and it hides the floor from afar (grass-sward.md). The
  // drawn swards carry a tenth to a hundredth of it.
  f64 canopy_lai = 2;
  // The share of the canopy that is standing dead leaf (a tussock's straw), which tints its far
  // colour.
  f64 standing_dead = 0;
};
// G168 (meadow-community.md, "The wet margin's colour (G168)"): the share of a stand's standing
// dead that ground of wetness 1 does without. That the dry side carries more is the page's reading
// of a meadow's spectra; how much more is a design value, twice, as wetness halves the floor's
// soil. SOURCE-OWED: a measured share of standing dead by soil moisture.
inline constexpr f64 k_sward_wet_dead = 0.5;
// The dead share left at `wet` (0..1), falling evenly with it: `dead` to the bit at 0.
f64 sward_wet_dead(f64 dead, f64 wet) noexcept;
// The procedural floor's parts at their stated albedos and roughness (grass-sward.md), in `form`'s
// shares, with the form's canopy leaf area and standing dead; on ground of wetness `wet` (G168) the
// floor `sward_floor_mix` gives there and the standing dead `sward_wet_dead` leaves. The leaf area
// is the form's at any wetness, and the soil's albedo is dry soil's: the terrain darkens wet soil.
SwardFloor sward_default_floor(SwardForm form, f64 wet = 0);
// Visible albedos, linear, as band means (grass-sward.md, "The canopy's colour"): a single live
// grass leaf (the drawn blade's material), a closed green grass canopy, and a canopy of standing
// dead leaf.
inline constexpr f32 k_sward_leaf_albedo[3] = {.055f, .12f, .035f};
inline constexpr f64 k_sward_canopy_albedo[3] = {.04, .085, .025};
inline constexpr f64 k_sward_dead_canopy_albedo[3] = {.16, .135, .085};
// The ground's two colours (flora.md, "Near and far"). Near the eye the image: the undrawn live
// leaves, darker with depth, over the floor in the canopy's shade, under the drawn blades' top
// view. Past the sward's reach `far_colour`, the real canopy seen at a low elevation, which the
// cook writes into the scene's layer as its `far_color`.
struct SwardGround {
  u32 pixels = 0;
  Vector<u8> colour;     // RGBA8, RGB sRGB, opaque
  Vector<u8> normal;     // RGBA8, OpenGL tangent space
  Vector<u8> roughness;  // R8, linear
  Vector<u8> height;     // R8, linear, of the profile's longest leaf
  // R8, what the texel is: 0 thatch, 1 moss, 2 soil, 3 drawn blade (bake cover >= 1/2), 4 a baked
  // live leaf (its cover >= 1/2).
  Vector<u8> part;
  Vec3 near_mean{};      // linear, of the image
  Vec3 far_colour{};     // linear, the canopy's colour seen at k_sward_far_elevation_deg
  f64 blade_cover = 0;   // the drawn blades' mean cover from above
  f64 live_target = 0;   // the gap law's cover for the undrawn leaf area, 1 - exp(-0.5 L)
  f64 live_cover = 0;    // the baked live leaves' achieved mean cover from above
  f64 transmission = 1;  // the canopy's diffuse transmission to the floor
  f64 view_cover = 0;    // the real canopy's cover at k_sward_far_elevation_deg
  f64 floor_share[3]{};  // the parts' achieved shares of the floor texels
  // G255: the real canopy's cover from straight above, 1 - exp(-0.5 L) for the canopy leaf area
  // the bake stands for, which `blade_cover` falls short of (grass-kinds.md, section 6).
  f64 target_cover = 0;
};
// G255: the drawn leaves a square metre that would hide `target` of the ground from straight above,
// at the leaf shape that hides `blade_cover` with `blades_m2` of them: the gap law's count,
// blades_m2 ln(1 - target) / ln(1 - blade_cover). Zero where the drawn leaves hide nothing.
f64 sward_blades_for_cover(f64 blades_m2, f64 blade_cover, f64 target) noexcept;
// The canopy's transmission to the floor: exp(-k LAI), k = 0.5, floored at 0.25. The bake takes the
// larger of the drawn sward's leaf area index and the floor's `canopy_lai`.
inline constexpr f64 k_sward_extinction = 0.5;
inline constexpr f64 k_sward_transmission_floor = 0.25;
// The elevation the far colour sees the canopy at: the lowest the card is held to the near form at
// (G136), and steeper than a walker's view of the ground past the sward's reach (under 4 degrees).
inline constexpr f64 k_sward_far_elevation_deg = 10;
f64 sward_canopy_transmission(f64 leaf_area_index) noexcept;
// The sward's top view composed over `floor` at `pixels` a side (one cell): colour, normal,
// roughness and height are the floor's between blades and the blade's on a blade, by the bake's
// cover. Deterministic: hashes, IEEE arithmetic, a sort, and the engine's own exp, log, sin, cos.
bool bake_sward_ground_over(const Sward& params, const assets::MeshData& mesh,
                            const TreeLevels& levels, f64 leaf_area_index, const SwardFloor& floor,
                            u32 pixels, SwardGround& out, std::string* error);
// **G275, the far card's steps** (grass-sward.md, "The far card's steps (G275)"): the card of a
// patch is one group of three cards a bake group (16 a square metre), and a step is that card with
// some groups left out, so a class's far form can be drawn at a share of its density with no pose,
// no shader and no word an instance. A step is named in sixteenths of the patch's drawn leaves.
inline constexpr u32 k_sward_card_sixteenths = 16;
struct SwardCardStep {
  // The groups kept, by their place among the card level's occupied groups, ascending.
  Vector<u32> groups;
  Vector<u32> indices;  // the kept cards' triangles, over the solver's vertices
  // The share of the patch's drawn leaves whose groups are kept: the step's sixteenths to within
  // half a group's leaves (exactly them where every group holds the same leaves).
  f64 share = 0;
};
// Step `sixteenths` (1..16; 16 is the whole card) of the card level `levels` ends in. One order of
// the groups is drawn from the patch's seed and variant, spread over the patch as an ordered
// dither's thresholds are, and a step keeps the start of it whose leaves are nearest its share, at
// least one group: so every step's groups are among the next one's. Integers alone.
bool sward_card_step(const Sward& params, const TreeLevels& levels, u32 sixteenths,
                     SwardCardStep& out, std::string* error);
// The step's container: `patch` (the whole patch's, `build_flora_container`'s) with its mesh
// replaced by the kept cards, at one level that every distance draws, in the card's own material.
// The materials, the texture records and the images are the patch's, so the steps of a class share
// its one built atlas; the build key is the step's own. `mesh`, `motion`, `levels` and `attributes`
// are the solve's `patch` was built from, `lod` the options it was built with.
bool build_sward_card_step(const Sward& params, const geometry::ClusterFileData& patch,
                           const assets::MeshData& mesh, const Motion& motion,
                           const TreeLevels& levels,
                           std::span<const geometry::ClusterFileSwardVertex> attributes,
                           u32 sixteenths, const geometry::ClusterLodOptions& lod,
                           geometry::ClusterFileData& out, SwardCardStep* kept, std::string* error);
}  // namespace engine::flora

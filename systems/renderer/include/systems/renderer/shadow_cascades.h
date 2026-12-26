#pragma once

// The sun's cascaded shadow maps, fit to the camera (docs/subsystems/renderer.md, "Shadows";
// docs/plan/04-renderer.md §4.4). Pure arithmetic on the CPU, once a frame: which spheres of the
// world the cascades cover, where their texel grids sit, and the matrices the cull pass, the
// rasterizers and the resolve all use. Nothing here touches a device, so the fit is tested on
// every machine.
//
// **The fit.** The camera's depth from its near plane to the shadow distance is cut into
// `cascades` slices, logarithmically: slice i ends at `near * (far / near)^((i + 1) / n)`, so each
// cascade covers the same ratio of depths and its texels stay about as large, on screen, as the
// next one's. `far` is the far side of the scene's bounds unless the caller gives a distance, and
// the first slice starts at the nearest the scene's bounds come to the camera — a camera 150 units
// from a 100-unit scene spends its cascades on the 50 to 250 units the scene can occupy and not on
// the empty 50 in front of it — with the logarithm's base never under a thousandth of `far`,
// which is what keeps a camera standing inside a 5 km terrain from spending its first cascade on
// its own feet. Each slice's cascade is the smallest
// sphere centred on the camera's forward axis that holds the slice's corners in every view of
// the layout: a sphere, not a box, because a sphere is the same size whichever way the camera
// turns, so a rotating camera keeps its texels the same size and a static shadow does not
// swim. Its radius is rounded up to a 64th of its power of two for the same reason, so that the
// float noise of a moving camera cannot change a texel's size between frames, and its centre is
// snapped to a whole texel across the light (`gfx::shadow_snap`'s rule, in the world and in f64),
// so that a camera that moves moves the grid by whole texels. A cascade whose sphere would hold the
// whole scene's bounds is replaced by them, and is the last: every receiver there is is inside it.
// That is the common case for a camera framing an object — engine-view's orbit frames a mesh with a
// frustum wider than the mesh, so its first slice already holds it and the frame draws **one**
// cascade, every texel on the scene — and it is why a frame may draw fewer cascades than the atlas
// holds.
//
// **The depth range.** A cascade holds every caster between the light and its receivers: its
// depth runs from the sphere's far side, away from the light, to the far side of the scene's
// bounds towards it. That is what lets a caster outside the camera's frustum cast into the
// picture — a tree behind the camera, a card above it — which the ray-traced shadows, built from
// the camera's cut, cannot do.
//
// **Ground laid round the eye** (`ShadowFit::ground_reach_m`, R436) is in none of the scene's
// bounds, which are the load's. Given how far it is drawn, the fit starts at the near plane (there
// is ground at the eye's feet), takes no cascade for the whole scene that does not hold that
// ground, and runs every cascade's depth to the ground's far side towards the light as well.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/math.h>
#include <domain/geometry/cluster.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/gfx/visibility_resolve.h>

#include <span>

namespace engine::renderer {

class ViewSet;
struct Camera;

// The constant half of the maps' depth bias, in texels of each cascade's own size. The receiver
// plane (evaluated per texel in the resolve) is exact for a flat receiver at any angle; this covers
// what is not flat across the filter's 4 x 4 footprint — curvature, a neighbouring triangle — and
// the float error between the resolve's reconstruction and the rasterizer. Measured, not guessed:
// docs/subsystems/renderer.md, "Shadows", has the acne and light-leak counts it was chosen by.
inline constexpr f32 k_shadow_bias_texels = 0.5f;
// The receiver plane's depth slope is clamped here, tan(83 degrees): past it a surface is so near
// grazing that the plane's prediction two texels away means nothing, and the sun's term there is
// N.L < 0.12 of its peak anyway.
inline constexpr f32 k_shadow_max_slope = 8.0f;
// How far the lookup leaves the surface along its geometric normal at a grazing or back-facing
// surface, in texels of the cascade read; (1 - N.L) of it elsewhere (gfx::ShadowMapParams).
//
// **Three eighths of a texel, measured against the rays as they leave a surface today** (F23,
// renderer.md "Cascaded shadow maps"). It was three texels from 2026-09-24, chosen against shadow
// rays that left their surface by a thousandth of the scene's radius — millimetres on a Khronos
// sample, enough to skim a low-poly crease or terminator clear, which three texels of lift
// matched. Since c5d23997 (2026-09-26) a ray leaves by one step of its receiver's own grid, so it
// sees the crease's self-shadow, and three texels of lift lit 192–5,247 interior pixels a sample
// that the rays shadow. Over the seven samples at 2048 texels (acne / leaks): 3 texels 1 / 9,569,
// 1 texel 0 / 101, half 0 / 13, three eighths 0 / 3, a quarter 0 / 3, an eighth 6 / 1, a
// sixteenth 25 / 0, none 1,769 / 0. Three eighths is the top of the range with no acne and the
// fewest leaks, a quarter of a texel from where acne starts, and the smallest the world-translation
// cases
// (`world_translation_tests.cpp`) hold to the same bytes at every whole-cell move: at a quarter
// the cubes' grazing faces answer by the texel grid's phase, 26–55 colour bytes outside the
// shadows' edges. The three leaks left are the FlightHelmet's
// coiled hose, a caster thinner than the last cascade's texel (0 / 0 at 4,096 texels).
inline constexpr f32 k_shadow_normal_offset_texels = 0.375f;
// The first split is at least this fraction of the shadow distance from the camera.
inline constexpr f32 k_shadow_near_ratio = 1.0e-3f;

struct ShadowFit {
  u32 cascades = 4;       // 1 .. gfx::k_max_shadow_cascades
  u32 resolution = 2048;  // texels per cascade side
  f32 distance = 0.0f;    // camera depth the last cascade reaches; 0: the scene's far side
  // **Where the maps begin** (R103; renderer.md, "Rays near, maps far"): the distance from the eye
  // nearer than which no receiver reads them — the hybrid's ray distance — or 0, where geometry
  // begins. The first slice then starts at the least view depth a point that far from the eye can
  // have in any view of the layout (the distance over the view's widest corner's secant), so every
  // receiver that reads the maps is in a slice and none is spent on the rays' side.
  f32 begin_distance = 0.0f;
  // How far from the eye the ground laid round it is drawn, metres (`GpuScene::sweep_ground_m`), or
  // 0: the scene's bounds alone, as before R436. `distance` still says how deep the maps reach.
  f32 ground_reach_m = 0.0f;
};

struct ShadowCascades {
  u32 count = 0;  // may be fewer than asked: see "A cascade whose sphere would hold the scene"
  u32 resolution = 0;
  gfx::ShadowLight light;
  gfx::ShadowCascade cascades[gfx::k_max_shadow_cascades];
  // The spheres the cascades cover (snapped), in the frame's space, and the camera depths each was
  // fit to.
  Vec3 centers[gfx::k_max_shadow_cascades] = {};
  f32 radii[gfx::k_max_shadow_cascades] = {};
  f32 splits[gfx::k_max_shadow_cascades + 1] = {};
  // Whether cascade i is the scene's own bounds rather than a slice's sphere.
  bool scene_bounds[gfx::k_max_shadow_cascades] = {};
};

// The frame's cascades, from the camera the frame is drawn with and the layout it is drawn
// through (`views` must have been updated with `camera`). `towards_sun` is the sun vector of the
// frame's lighting; the scene's bounds are its bounding sphere.
//
// **In the frame's space** (ADR-0053): the fit is done in f64 relative to the camera's eye, which
// is the frame's origin, and every matrix, centre and sphere out of it is in that space, as the
// resolve's surfaces are. A cascade's centre is snapped to whole texels across the light **in the
// world's light space, in f64**, and the snapped centre is then expressed relative to the eye: a
// texel is a fixed piece of the world for as long as the sun stands still, wherever the eye is, so
// a static caster's shadow never steps. The price is that a scene and its camera moved by whole
// cells are not on the same texel grid, so their maps differ by where the grid falls on a shadow's
// edge (renderer.md, "Cascaded shadow maps"; the translation suite leaves that band out).
void fit_shadow_cascades(const ViewSet& views, const Camera& camera, Vec3 towards_sun,
                         WorldPos scene_center, f32 scene_radius, const ShadowFit& fit,
                         ShadowCascades& out) noexcept;

// The block the resolve reads the maps through: the cascades, the light's frame, the atlas's
// bindless slot and width in tiles (the cascades it was allocated for, which a frame may not
// all use), and a nearest-filtering sampler's slot.
void shadow_map_params(const ShadowCascades& cascades, u32 texture, u32 tiles, u32 sampler,
                       gfx::ShadowMapParams& out) noexcept;

// **The meshes that face the sky everywhere** (S105; renderer.md, "The ground takes the picture's
// cut in every cascade"): one word per mesh of `parts`, 1 where every triangle of the mesh as it
// was built — its finest level, the surface the picture draws up close — turns its face above the
// horizon, else 0. The coarser levels are not asked: they stand for that surface, and simplifying a
// flat one folds a triangle over in its own plane now and then (the S105 bay's water has six such
// in its coarser levels, one of 0.3 m², each facing straight down), which no more turns the surface
// to the ground than it was. Each cluster is answered by its
// normal cone (`geometry::ClusterDesc::cone`) where the cone can: a cone of axis a and cutoff
// c = sin(half-angle) holds its normals within the half-angle of a, and every one of them points
// above the horizon exactly when a.y > c — the cone test's own rule
// (`geometry::cluster_backfacing`) for a view straight up from beneath the apex, on the packed
// values, whose cutoff rounds up. Where there is no cone, or the cone reaches past the horizon, by
// the cluster's float triangles, a triangle with no area facing nowhere. The cull pass takes such a
// mesh's instances out of the cascades' texel cut by world error (gfx::CullParams::sky_facing). It
// is a property of the asset's geometry, measured in its own space, so an imported ground, a deck
// or a water body is one by the same rule as the scene's own grid; a closed mesh is not. A mesh
// taken for one draws a finer cut into the maps than it needed, never a wrong one, and one missed
// keeps R103's cut, so an instance that turns its mesh over costs pairs and nothing else. A mesh
// whose leaves are not in `mesh` (a paged scene keeps them in its pages) is 0, which keeps the
// texel cut. Returns how many are 1.
u32 sky_facing_meshes(const geometry::ClusterMesh& mesh,
                      std::span<const geometry::ClusterMeshPart> parts, Vector<u32>& out);

}  // namespace engine::renderer

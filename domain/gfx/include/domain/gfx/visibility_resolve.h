#pragma once

// Parameters of the visibility resolve (shaders/visibility_resolve.slang): the first material
// pass. Read through a device address; the fragment pass pushes only the address. A pixel's id
// is `pair << 8 | triangle`, the scene's pair, so the resolve reads the scene's pair table
// (`pairs`) to recover the (instance, cluster) the rasterizer drew — and, for a deformed instance,
// this view's `pair_entries` for the visible entry whose pool block holds its positions — decodes
// the positions off that instance's mesh's 16-bit grid (`MeshDesc` in cluster_cull.h) and
// transforms them by the instance's world matrix: exactly the triangle that was drawn. Materials
// are a flat table indexed per cluster plus the instance's `material_base`, which is enough until
// the material graph arrives. Shading is the physically based BSDF of shaders/brdf.slang (GGX
// specular, Lambert diffuse) under a directional sun, a list of analytic lights, and a hemisphere
// of sky above the horizon and lit ground below it. A light whose bit is set in `shadow_flags` is
// shadowed by a ray query against the top-level structure in bindless slot `scene` — the one the
// frame built from the same visible list the rasterizer drew from, so the shadows are cast by
// exactly the geometry in the picture — or, with `k_shadow_cascades`, the sun is shadowed by the
// cascaded depth maps behind `shadow_maps`, filtered (the baseline tier's shadow, for a device
// without ray queries).
//
// **One resolve per view.** A `renderer::ViewSet` (docs/plan/04-renderer.md §4.6) puts N views in
// one color target, so the pass runs once per view with that view's viewport rectangle and that
// view's region of the visibility buffer. `view_x`/`view_y` are the rectangle's origin, which the
// shader subtracts from `SV_Position` to get back to a view-local pixel, `out_width`/`out_height`
// are the rectangle's extent, and `width`/`height` stay the extent of the visibility region the
// ids were rasterized into — the same number for every view that draws rectilinearly, and a wider
// one for a **Panini** view, whose rectilinear source is oversampled and resampled here.

#include <core/base/types.h>
#include <core/math/math.h>
#include <domain/gfx/cluster_cull.h>

#include <bit>
#include <cmath>
#include <cstddef>
#include <cstring>

namespace engine::gfx {

inline constexpr u32 k_no_texture = 0xFFFFFFFFu;

// ResolveParams::scene when the frame has no top-level structure: no shadow ray is traced.
inline constexpr u32 k_no_scene = 0xFFFFFFFFu;

// ResolveParams::shadow_flags. The first two say **which** lights are shadowed, the third **how**:
// the resolve's shadow query is one function with two implementations, a ray query against the
// top-level structure in `scene`, and a filtered lookup in the cascaded shadow maps behind
// `shadow_maps` when `k_shadow_cascades` is set. The maps shadow one light, `ShadowMapParams::
// light`: the sun, or on a sky's night the moon (a directional light of the array, which is when
// the renderer sets `k_shadow_lights` beside the maps); every other light is unshadowed under them,
// but for a spot lamp with a map of its own (R461, off by default; lamp_shadow_map.h), whose frame
// sets `k_shadow_lights` as well.
inline constexpr u32 k_shadow_sun = 1u;       // the directional sun casts
inline constexpr u32 k_shadow_lights = 2u;    // the lights of the array cast
inline constexpr u32 k_shadow_cascades = 4u;  // the sun's shadow comes from the cascaded maps
// The frame has alpha-tested materials (`k_material_alpha_mask`): a shadow ray decides each
// non-opaque candidate — a masked pair by its mask, a shadow caster as solid — instead of forcing
// opacity (renderer.md, "Alpha-tested geometry"). Clear, the query is the one it always was.
inline constexpr u32 k_shadow_alpha_masks = 8u;
// **Rays near, maps far** (renderer.md, "Rays near, maps far"; R102), set beside
// `k_shadow_cascades`: a surface nearer this view's eye than `ResolveParams::shadow_ray_distance`
// asks the ray query, one farther than that plus `shadow_ray_band` asks the maps, and across the
// band the two visibilities are blended by distance (`shadow_hybrid_weight`). The maps answer the
// light they follow and leave every other light lit, as they always did, so far from the eye the
// picture is the maps' and near it the rays'. Clear, the cascades shadow the whole picture.
inline constexpr u32 k_shadow_hybrid = 16u;
// **The shadow rays read the opacity micromaps two-state** (renderer.md, "Opacity micromaps"; R120
// stage 3), set beside `k_shadow_alpha_masks` only where the scene baked micromaps: the masked
// shadow query adds `RAY_FLAG_FORCE_OMM_2_STATE` (SPIR-V's ForceOpacityMicromap2StateEXT, 0x400),
// so an unknown micro-triangle takes its centre sample's answer in the traversal and never reaches
// the mask loop. The primary rays never carry it. Clear, the query is the one it always was.
inline constexpr u32 k_shadow_micromap_2state = 32u;
// **The water reflects the scene** (docs/subsystems/water.md, "Shading"; R129). Read only by the
// resolve's ray-traced water modules (`water_reflect.slang`), which trace one ray per water pixel
// along the view reflected off the wave normal against the frame's top-level structure and shade
// what it meets (`hit_shade.slang`); every other module never reads the bits, and clear, the water
// reflects the sky alone, as it did. The two bits beside it pick the hit's sun shadow: neither is
// one shadow ray at half rate (two pixels of every 2x2 block, `k_water_reflect_half_rate`), `full`
// one at every pixel, `unshadowed` none.
inline constexpr u32 k_shadow_water_reflect = 64u;
inline constexpr u32 k_shadow_water_reflect_full = 128u;
inline constexpr u32 k_shadow_water_reflect_unshadowed = 256u;
// **The sun's casters solid by region and by distance** (renderer.md, "The sun's masks by region
// and by distance"; R139). Set beside `k_shadow_alpha_masks`: the sun's shadow ray from a receiver
// at least `ResolveParams::sun_solid_distance` from this view's eye (`_far`), or at least
// `sun_solid_side_distance` from it in the side columns outside [`sun_solid_x0`, `sun_solid_x1`)
// (`_sides`), adds `RAY_FLAG_FORCE_OPAQUE` to its query, so the traversal commits a non-opaque
// candidate itself and no mask is sampled. The micromaps stay on for every ray: a micro-triangle
// the bake called transparent is culled before a ray's flags apply, and an unknown one still takes
// its two-state answer, so what turns solid is a masked triangle without a micromap (a shadow
// caster's, a fading pair's). The half pass and the water's reflected hits ask through the same
// function, so they follow the rule at their own receiver's distance and pixel; the array's lights
// never read the bits. Clear, every ray is the one it was.
inline constexpr u32 k_shadow_sun_solid_far = 512u;
inline constexpr u32 k_shadow_sun_solid_sides = 1024u;
// How far a reflection ray looks before it takes the sky, metres: the far shore of a lake a few
// kilometres across. The mirrored caster volume's reach (renderer's water_reflect.h) is the same.
inline constexpr f32 k_water_reflect_m = 4000.0f;
// **What is under the water is seen** (docs/subsystems/water.md, "What is under the water"; S86).
// Read only by the resolve's ray-traced water modules (`water_refract.slang`): in the volume tier
// one ray per water pixel along the refracted view, out to the ground the depth-map march found,
// against the frame's top-level structure; a hit nearer than the ground is shaded under the water
// in place of the ground. Clear, the volume tier draws the ground alone, as it did. Bit 12 rather
// than the next free one, which the sun's shadow query may take the same night (R139).
inline constexpr u32 k_shadow_water_refract = 1u << 12;
// **The wet ground's film off** (S99; water.md, "The shore"; `renderer.water.wet_film` false), a
// measurement switch: read only by the resolve's water modules, which then draw every wet ground
// pixel with its darkening and its damp roughness and no film — neither the film's roughness nor
// its reflection — so a check can tell what the film adds from what the saturation does. Clear,
// the film is drawn. Bit 16 rather than the next free one, which other rows may take the same
// night.
inline constexpr u32 k_shadow_wet_film_off = 1u << 16;
// **The channels' banks skipped** (S99; water.md, "The banks"; `renderer.water.banks`), a
// measurement switch: the resolve's water modules walk no bank record, so no channel wets the
// ground this frame. Clear, the banks are walked.
inline constexpr u32 k_shadow_wet_banks_off = 1u << 17;
// **No wet class** (R151; renderer.md, "The resolve by pixel class";
// `renderer.resolve.class_wet_plain`), a measurement switch read by `classify_pixel`
// (resolve_class.slang) alone: no pixel is classed wet, so under the split's `modules` the wet
// reach's ground is drawn by the module without water and the pixels that then differ from the
// picture are the ones the water module wets. Clear, the class is written. Bit 20, clear of the
// bits other rows may take.
inline constexpr u32 k_shadow_wet_class_off = 1u << 20;
// The refraction ray is traced only where the march's ground distance is at least this, metres:
// water a few centimetres deep hides nothing a ray would find.
inline constexpr f32 k_water_refract_min_m = 0.15f;
// A hit within this of the depth map's ground (metres, plus 0.5% of the eye's distance to the
// surface, which a coarse cut of the ground's mesh may stand off the map by) is the ground, and the
// ground stays the depth map's answer and the terrain material's colour.
inline constexpr f32 k_water_refract_ground_m = 0.08f;
// The light left of what lies past this many extinction lengths: 1 of 255 (ln 255).
inline constexpr f32 k_water_refract_extinctions = 5.5413f;
// **What stands in the water, whole to its waterline** (roadmap W369; water.md, "What is under the
// water"; `renderer.water.refract_objects`, on). The specialization constant
// water_refract.slang's `k_water_refract_objects` is: 1 where the switch is on, and then the ray is
// asked from `k_water_refract_objects_min_m` of path and its hit is the ground only by what it is
// (a terrain level's tile, a tile placed at its corner, a ground material, the scene's terrain
// mesh as `ResolveParams::water_ground_mesh` names it; a water surface is passed, its class asked
// before the ground mask), never by how high it stands over the depth map's ground. Unset, it is
// 0 and the two rules above stand, so a pipeline made without it is the one made before W369.
inline constexpr u32 k_spec_water_refract_objects = 369u;
// The refraction ray's shortest path with the switch on, metres: a centimetre of water over the
// ground hides nothing, a few centimetres can hide a stone's or a post's foot.
inline constexpr f32 k_water_refract_objects_min_m = 0.01f;
// **The least width a ray's hit samples its textures at** (roadmap W445; texture.md, "Stage 1: the
// bound, built", item 6; `renderer.textures.hit_floor`, off). The specialization constant
// hit_shade.slang's `k_hit_density_floor` is, read by every module that shades a hit (`shade_hit`,
// and the refraction's own): true makes a hit's width in UV no less than a sixteenth of its
// triangle's mean stretch. Unset, it is false and the test is dropped at the driver's compile.
inline constexpr u32 k_spec_hit_density_floor = 445u;
// **Which still water fades its top in from the waterline** (roadmap W373; water.md, "The shore";
// `renderer.water.shore_fade`, `baked`). The specialization constant water.slang's
// `k_water_shore_fade` is, declared by every water module of the resolve: `baked` (0, its default)
// fades a baked body's top over its `shore_m` and a live body's not at all, as before W373; `both`
// (1) fades a live body's too, from the state's waterline; `neither` (2) fades no still body's, its
// top whole past the last `k_channel_shore_depth` of depth as a live body's is; `mirror` (3, W375)
// keeps the level mirror of both kinds whole from the film's 2 mm of depth. Unset, it is 0, so
// a pipeline made without it is the one made before W373; set only off the default, on the water
// classes of a scene with water. (The wet ground's reach, R330, is the water modules' other
// constant: `k_spec_water_wet_reach`, 330, in wet_reach.h beside the table it reads.)
inline constexpr u32 k_spec_water_shore_fade = 373u;
inline constexpr u32 k_water_shore_fade_baked = 0u;
inline constexpr u32 k_water_shore_fade_both = 1u;
inline constexpr u32 k_water_shore_fade_neither = 2u;
inline constexpr u32 k_water_shore_fade_mirror = 3u;
// **What an eye under a body's surface sees** (roadmap W370; water.md, "An eye under the water";
// `renderer.water.underwater`, off). The specialization constant water_eye.slang's
// `k_water_underwater` is, declared by every water module of the resolve: 1 where the switch is on
// and the scene has water, and then a frame whose eye the host found in a body's water
// (`ResolveParams::eye_water_flags`) is drawn through it. Unset, it is 0 and the arm is dropped at
// the driver's compile, so a pipeline made without it is the one made before. Set on every class of
// the split resolve, since under water every pixel is the water's.
inline constexpr u32 k_spec_water_underwater = 370u;
// **The water's reflection in a pass of its own** (roadmap R380; resolve-in-passes.md, "The water's
// reflection in a pass"; `renderer.water.reflect_pass`, off). The specialization constant
// water_reflect.slang's `k_water_reflect_pass` is, declared by the ray-traced water modules: true
// makes a pipeline that reads what `water_reflect_pass.slang` left for the pixel and traces no
// reflection of the water's own. Unset, it is false, and a pipeline made without it is expected to
// be the one made before R380, which the driver's statistics have yet to show; set only with the
// switch on, on the water classes of a traced scene with water.
inline constexpr u32 k_spec_water_reflect_pass = 380u;
// The pass's compute workgroup, a side in pixels (water_reflect_pass.slang's `numthreads`).
inline constexpr u32 k_water_reflect_workgroup = 8u;
// What a plane's first float holds where the pixel's ray was not asked or met nothing: the resolve
// keeps its own sky there. Mirrored by water_reflect.slang.
inline constexpr f32 k_water_reflect_none = -1.0f;
// **A live body's flow, drawn** (roadmap R274; water-shading.md, "The flow's own surface";
// `renderer.water.live_detail`, off). The specialization constant water.slang's
// `k_water_live_detail` is: 1 where the switch is on, and then the resolve reads the momenta of the
// body's state (`WaterLiveGrid::state`'s second and third planes), draws ripples by them and takes
// what it draws out of the lobe. Unset, it is false, so a pipeline made without it is the one made
// before R274; set only with the switch on, on the water modules' pipelines of a scene with a live
// body, so with it on every grid that names a Manning's n must have those planes.
inline constexpr u32 k_spec_water_live_detail = 274u;
// **A live body's lobe by a flume's runs** (roadmap W365; water-shading.md, "The lobe by a
// flume's runs"; `renderer.water.live_flume_slope`, off). The specialization constant water.slang's
// `k_water_live_flume` is: 1 where the switch is on, and then the rms slope a flow gives its lobe
// is `water_live_flume_rms`'s and not R273's judgement. Unset, it is false, so a pipeline made
// without it is the one made before W365; set only with the switch on, on the water modules'
// pipelines of a scene with a live body.
inline constexpr u32 k_spec_water_live_flume = 365u;

// The maps' share of a hybrid pixel's visibility at `distance` from the eye: 0 nearer than
// `ray_distance` (the ray's answer alone), 1 past `ray_distance + band` (the maps' alone), linear
// between. The shader computes exactly this (`hybrid_weight` in visibility_resolve.slang); a band
// of 0 is a hard switch at the distance.
inline f32 shadow_hybrid_weight(f32 distance, f32 ray_distance, f32 band) noexcept {
  if (distance <= ray_distance) return 0.0f;
  if (!(band > 0.0f) || distance >= ray_distance + band) return 1.0f;
  return (distance - ray_distance) / band;
}

// ---- cascaded shadow maps (docs/plan/04-renderer.md §4.4, docs/subsystems/renderer.md) --------
//
// The baseline tier's sun shadow: depth maps rendered from the light by the same cull pass and the
// same rasterizers the visibility buffer uses, one per cascade, side by side in one depth atlas
// (`resolution` texels square each, cascade c at x = c * resolution), and read by the resolve with
// a filter. The CPU fits the cascades (renderer::fit_shadow_cascades); this is the block the
// resolve reads them through and the arithmetic both sides share.
inline constexpr u32 k_max_shadow_cascades = 4;

// The light's frame, shared by every cascade: `direction` points **towards** the light (the sun
// vector of ResolveParams), `right` and `up` span the plane across it. A cascade's texels are laid
// along `right` (columns) and `-up` (rows, because raster passes flip the viewport), and its depth
// along `direction`.
struct ShadowLight {
  Vec3 direction{0.0f, 1.0f, 0.0f};
  Vec3 right{1.0f, 0.0f, 0.0f};
  Vec3 up{0.0f, 0.0f, -1.0f};
};

inline ShadowLight shadow_light(Vec3 towards_light) noexcept {
  ShadowLight light;
  light.direction = normalize(towards_light);
  // Any vector across the direction will do; world up unless the sun is overhead, where it is
  // parallel, and then world x. The frame only has to be the same every frame, which it is for a
  // fixed sun, so the texel grid below does not rotate under a still light.
  const Vec3 reference =
      std::fabs(light.direction.y) < 0.99f ? Vec3{0.0f, 1.0f, 0.0f} : Vec3{1.0f, 0.0f, 0.0f};
  light.right = normalize(cross(reference, light.direction));
  light.up = cross(light.direction, light.right);
  return light;
}

// Moves `center` across the light so that its coordinates along `right` and `up` are whole
// multiples of `texel`. A cascade that moves with the camera then moves by whole texels, and a
// static caster lands on the same texels frame after frame instead of shimmering along its edges.
inline Vec3 shadow_snap(const ShadowLight& light, Vec3 center, f32 texel) noexcept {
  if (!(texel > 0.0f)) return center;
  const f32 x = dot(center, light.right);
  const f32 y = dot(center, light.up);
  const f32 sx = std::round(x / texel) * texel;
  const f32 sy = std::round(y / texel) * texel;
  return center + light.right * (sx - x) + light.up * (sy - y);
}

// Mirrors ShadowCascade in visibility_resolve.slang. 80 bytes.
struct ShadowCascade {
  // World to this cascade's clip space: x and y in [-1, 1] across its tile of the atlas, depth in
  // [0, 1] with **1 towards the light** (reversed, like every depth in this engine), w = 1.
  Mat4 view_proj;
  f32 texel_world = 0.0f;  // world units a texel spans, across the light
  f32 depth_range = 0.0f;  // world units from depth 0 to depth 1, along the light
  // Depth units the receiver's reference is moved towards the light before it is compared: the
  // constant half of the bias (the receiver-plane half is computed per texel in the shader).
  f32 bias = 0.0f;
  f32 pad = 0.0f;
};
static_assert(sizeof(ShadowCascade) == 80);

// The cascade that covers the receivers inside the sphere (`center`, `radius`) across the light.
// Its depth runs from `radius` beyond `center`, away from the light, to `towards` world units on
// the light's side of it — far enough to hold every caster between the light and those receivers,
// which is why a caster outside the camera's frustum still casts. `bias_texels` is the constant
// bias in texels of this cascade's own size, converted to depth units here.
inline ShadowCascade make_shadow_cascade(const ShadowLight& light, Vec3 center, f32 radius,
                                         f32 towards, u32 resolution, f32 bias_texels) noexcept {
  ShadowCascade out;
  const f32 inv_r = 1.0f / radius;
  const f32 z_lo = dot(light.direction, center) - radius;
  const f32 range = towards + radius;
  const f32 inv_range = 1.0f / range;
  Mat4 m;
  m.at(0, 0) = light.right.x * inv_r;
  m.at(0, 1) = light.right.y * inv_r;
  m.at(0, 2) = light.right.z * inv_r;
  m.at(0, 3) = -dot(light.right, center) * inv_r;
  m.at(1, 0) = light.up.x * inv_r;
  m.at(1, 1) = light.up.y * inv_r;
  m.at(1, 2) = light.up.z * inv_r;
  m.at(1, 3) = -dot(light.up, center) * inv_r;
  m.at(2, 0) = light.direction.x * inv_range;
  m.at(2, 1) = light.direction.y * inv_range;
  m.at(2, 2) = light.direction.z * inv_range;
  m.at(2, 3) = -z_lo * inv_range;
  m.at(3, 0) = 0.0f;
  m.at(3, 1) = 0.0f;
  m.at(3, 2) = 0.0f;
  m.at(3, 3) = 1.0f;
  out.view_proj = m;
  out.texel_world = 2.0f * radius / static_cast<f32>(resolution);
  out.depth_range = range;
  out.bias = bias_texels * out.texel_world * inv_range;
  return out;
}

// Mirrors ShadowMapParams in visibility_resolve.slang, read through `ResolveParams::shadow_maps`.
// 400 bytes.
struct ShadowMapParams {
  ShadowCascade cascades[k_max_shadow_cascades];
  // xyz: ShadowLight::right. w: how many lamps' maps the block right behind this one holds (R461;
  // `LampMapParams`, lamp_shadow_map.h), and 0, which every block before it wrote, for no block.
  Vec4 light_right{};
  Vec4 light_up{};     // xyz: ShadowLight::up
  Vec4 light_dir{};    // xyz: ShadowLight::direction, towards the light
  u32 cascade_count = 0;
  u32 resolution = 0;          // texels per cascade side; the atlas is count x resolution wide
  u32 texture = k_no_texture;  // bindless sampled image: the depth atlas
  u32 sampler = 0;             // bindless sampler: nearest, clamped
  // The receiver plane's depth slope, in world units along the light per world unit across it, is
  // clamped to this: near grazing the plane's prediction a few texels away means nothing.
  f32 max_slope = 0.0f;
  // The atlas's width in tiles, which is the cascade count it was **allocated** for. A frame may
  // use fewer cascades than that (renderer::fit_shadow_cascades ends early when one holds the
  // whole scene), and the resolve's texel addresses are fractions of the atlas's real width.
  u32 tiles = 0;
  // How far the lookup point leaves the surface along its geometric normal, in texels of the
  // cascade it is read from, at a grazing or back-facing surface; `(1 - n.l)` of it elsewhere.
  f32 normal_offset = 0.0f;
  // **Whose shadow the maps are**: 0 the sun (`ResolveParams::sun`), and i + 1 the directional
  // light i of the light array. It took the pad word, and its zero is the sun every map before it
  // was drawn from. A sky's night draws the maps from the moon, which is a directional light of the
  // array (docs/subsystems/renderer.md, "The moon"), so the moon is shadowed as the sun is.
  u32 light = 0;
};
static_assert(sizeof(ShadowMapParams) == 400);
static_assert(sizeof(ShadowMapParams) % 16 == 0, "the block is read as float4 rows on the GPU");

// ResolveMaterial's per-slot sampler words hold one bindless sampler slot in each 16-bit half;
// this value in a half means "the material's `sampler`", which is what a material that sets only
// `sampler` — every one written before the slots had samplers of their own — gets by default.
inline constexpr u32 k_same_sampler = 0xFFFFu;
inline constexpr u32 k_same_samplers = 0xFFFFFFFFu;  // both halves

// Mirrors ResolveMaterial in material.slang. 128 bytes. Every texture slot is a bindless sampled
// image read at `uv * uv_scale`, then through the material's UV transform when
// `k_material_uv_transform` is set, with a sampler of its own: `sampler` for the base colour, and
// the halves of `samplers_mr_normal` and `samplers_occlusion_emissive` for the others (either
// half `k_same_sampler` borrows `sampler`). The albedo and emissive textures are uploaded sRGB,
// so sampling returns linear colour; the metallic-roughness, normal and occlusion textures are
// data, not colour, and are uploaded UNORM.
//
// **One UV transform per material**, not one per slot: `KHR_texture_transform` is per texture
// reference and the container keeps it per slot, but a material whose slots transform differently
// is rare enough (every exporter the samples came from writes one mapping for all of a material's
// textures) that 24 bytes a slot on every material in every frame is not worth it. The renderer
// applies the base colour's — or the first textured slot's — and counts the materials whose other
// slots disagree (docs/subsystems/renderer.md, "Materials").
struct ResolveMaterial {
  Vec4 albedo{0.8f, 0.8f, 0.8f, 0.5f};  // rgb linear, w roughness
  Vec4 emissive{};                      // rgb linear factor, w metallic
  u32 albedo_texture = k_no_texture;    // multiplies albedo
  u32 sampler = 0;                      // bindless sampler slot of the base colour
  f32 uv_scale = 1.0f;
  u32 flags = 0;  // k_material_mipped | _normal_rg | _uv_transform | _ground_detail
  u32 metallic_roughness_texture = k_no_texture;  // glTF packing: G roughness, B metallic
  u32 normal_texture = k_no_texture;              // tangent space, UNORM, remapped to -1..1
  f32 normal_scale = 1.0f;                        // scales the map's xy before it is normalized
  u32 occlusion_texture = k_no_texture;           // R: occlusion of the indirect term
  u32 emissive_texture = k_no_texture;            // multiplies the emissive factor
  // glTF occlusionTexture.strength: occlusion = 1 + strength * (texel.r - 1).
  f32 occlusion_strength = 1.0f;
  u32 samplers_mr_normal = k_same_samplers;           // low half metallic-roughness, high normal
  u32 samplers_occlusion_emissive = k_same_samplers;  // low half occlusion, high emissive
  // The UV transform, read with k_material_uv_transform: u' = x u + y v + offset.x and
  // v' = z u + w v + offset.y (`set_uv_transform`, which zeroes `uv_offset.z` and `.w`).
  // **`uv_offset`'s other meanings**, each behind its bit, each with the one setter that writes it:
  //   alpha mask     z the cutoff, w the base colour factor's alpha      `set_alpha_mask`
  //   stochastic     z's bits the four means                             `set_stochastic`
  //   transmission   w the factor                                        `set_transmission`
  //   clear coat     w's bits its strength and roughness                 `set_clear_coat`
  //   detail map     w's bits, or a coated one's z's, its record's index `set_detail_map`
  //   terrain root   z's bits its record's table index                   `set_terrain_root`
  //   terrain layer  weight, porosity, rotation, mean height             `set_terrain_layer`
  //   water          amplitude, wavelength, chop, shore_m                `set_water_material`
  //   water, gusts   z's bits the gust word in the chop's place          `set_water_gusts`
  //   water, relief  x and y a channel's bed sigma and grain             `set_water_channel_relief`
  // and an entry that is no material's: a water body's depth map (`set_water_depth_map`: the map's
  // UV at the centre, the UV a metre, the depth's scale), a terrain record (its own fields). A
  // setter of another class leaves a water material as it is, and `set_water_material` starts the
  // entry again, so no word is read under another's bit. A word kept as bits is written and read
  // by a bit cast, never as a number.
  Vec4 uv_transform{1.0f, 0.0f, 0.0f, 1.0f};
  Vec4 uv_offset{};
  // **A dielectric's own reflectance** (R234; `set_dielectric_specular` below; brdf.slang, "a
  // dielectric's own reflectance"): rgb the dielectric's F0 less 0.04, w one less its F90, as
  // KHR_materials_ior and KHR_materials_specular define the two. Zero — every material that
  // declares neither, and every entry that is not a surface's (a terrain record, a water body's
  // waves and plunges) — is the 4 % and the 1 of the stand-in, drawn by the lines it always took.
  // The record grew from 112 bytes for it: no word of the 112 was free on every material.
  Vec4 specular{};
};
static_assert(sizeof(ResolveMaterial) == 128);
static_assert(sizeof(ResolveMaterial) % 16 == 0, "the table is read as float4 rows on the GPU");

// `KHR_texture_transform`'s matrix, T(offset) * R(rotation) * S(scale), into a material's two
// rows, with the flag that makes the shader read them. The rotation is the extension's: with
// c = cos(rotation) and s = sin(rotation),
//
//     u' =  c * scale.x * u + s * scale.y * v + offset.x
//     v' = -s * scale.x * u + c * scale.y * v + offset.y
//
// which turns the image counter-clockwise as it appears (v runs down it). An identity transform
// leaves the flag clear and the rows at the identity, so a material without one reads its UVs
// with no arithmetic at all.
inline void set_uv_transform(ResolveMaterial& material, Vec2 offset, f32 rotation,
                             Vec2 scale) noexcept;

// ResolveMaterial::flags, mirrored in material.slang. The first two are zero for a material whose
// textures were decoded from their sources and uploaded at one level, which is what keeps that
// picture the one it always was (docs/subsystems/texture.md, "In the renderer").
//
// `k_material_mipped`: the material's textures are the content build's mipmapped ones, sampled
// through a mipmapping sampler, and the resolve samples them with the UV derivatives it computes
// from the triangle (SampleGrad) instead of at level 0.
inline constexpr u32 k_material_mipped = 1u;
// `k_material_normal_rg`: the normal map stores x and y only (BC5, which reads blue as zero), so
// the shader reconstructs z = sqrt(1 - x^2 - y^2) before `normal_scale` is applied.
inline constexpr u32 k_material_normal_rg = 2u;
// `k_material_uv_transform`: the UVs go through `uv_transform` and `uv_offset` before any slot is
// sampled, and their derivatives through the transform's linear part.
inline constexpr u32 k_material_uv_transform = 4u;
// `k_material_ground_detail`: the material draws the ground's detail (ground_detail.h) when the
// frame hands over its block (`ResolveParams::ground_detail`), weighted by its sand share, which is
// the metallic-roughness map's **alpha** (1 without the map; glTF gives that alpha no meaning). A
// terrain's material, when its scene asks for the detail (docs/subsystems/renderer.md).
inline constexpr u32 k_material_ground_detail = 8u;
// `k_material_water`: the material is a water surface (docs/subsystems/water.md), shaded by the
// resolve's water branch (`water.slang`) instead of the BSDF: the sky reflected by Fresnel, the
// sun's glitter on a few waves, the bottom's colour by the depth the mesh's UV.y carries. Its
// numbers are packed by `set_water_material` (below) into slots a material with no textures and no
// UV transform never reads, so every other reader of the table — the path tracer, a debug view —
// sees a plain untextured dielectric of the shallow colour, which is what stage 1 drew.
inline constexpr u32 k_material_water = 16u;
// Optional native terrain layers (renderer.md, "Native authored terrain materials", "Ground
// materials by place"). **A terrain root is an ordinary material plus a flag and one index**: the
// root keeps every field a reader not gated on `k_material_terrain_layers` reads with its ordinary
// meaning (its own normal scale and occlusion strength, no UV transform), and names its
// `TerrainRecord` — a table entry of its own, below — by `terrain_record_index`, the one word it
// overloads, `uv_offset.z`, which only an alpha-tested material reads (a root never is; upload
// refuses one). The record holds what W68 bit-cast into the root until 2026-10-24 (the layers'
// range, the detail distances, the map frame) and the mask level's addressing, under names.
// Layer entries are named by the record, never by a cluster, and read only by
// `sample_terrain_material`, through the accessors below; `tools/lint.ps1` (`terrain-ungated`)
// holds every shader call of it behind the flag. No hot record grew for it (112 bytes then; 128
// since R234's `specular`, which a terrain record leaves as padding).
inline constexpr u32 k_material_terrain_layers = 512u;
inline constexpr u32 k_material_terrain_map = 1024u;
// A layer whose metallic-roughness map carries height detail in B (the palette's `height`).
inline constexpr u32 k_material_terrain_height = 2048u;
// A triplanar layer sampled stochastically (R96; renderer.md, "Stochastic sampling"): three tiles
// of a triangle lattice, each at its own offset, blended by the variance-preserving operator.
inline constexpr u32 k_material_terrain_stochastic = 4096u;
// The normal map carries a normal-variance chain (R97; texture.md, "Normal variance"): a BC4 image
// of 1 - |mean unit normal| per mip, in the bindless slot immediately after `normal_texture`, which
// widens the GGX roughness by what the footprint's normals no longer resolve.
inline constexpr u32 k_material_normal_variance = 8192u;
// A palette layer's **response** (R99; renderer.md, "Sand and snow"): what the substrate does
// beyond its maps, branched on once per layer in `terrain_material.slang`, never per texel. No
// response bit is a layer as W68 and W72 draw it. Snow: albedo from its grain (Kokhanovsky's
// asymptotic theory over Warren and Brandt's ice), a stated forward-lobe weight, glints at the
// footprint, and a thickness in the height blend. Sand: glints, and either wind (W42's ripples and
// grain, weighted by the layer's share) or, with `k_material_terrain_beach`, a beach (Lekner and
// Dorf's wet darkening, no ripples).
inline constexpr u32 k_material_terrain_snow = 16384u;
inline constexpr u32 k_material_terrain_sand = 32768u;
inline constexpr u32 k_material_terrain_beach = 65536u;
// A layer banded by the scene's formation (W85; renderer.md, "Formation bands"): its sampled colour
// times the bed's and the macro bed's tint, its roughness plus their offsets, box-filtered across
// the beds over the wider of the field's soft width and the pixel's footprint. Bit 18; read only
// where `TerrainRecord::formation` is not zero.
inline constexpr u32 k_material_terrain_formation = 262144u;

// TerrainRecord::flags: the terrain has a mask level (`mask` names its buffer).
inline constexpr u32 k_terrain_masked = 1u;

// **The terrain's record**, one material-table entry (128 bytes) no cluster names, mirrored in
// terrain_material.slang. The mask buffer is the page table — `mask_tiles_x * mask_tiles_z` words,
// a resident slot or `k_terrain_no_mask_tile` per tile from (`mask_tile_x0`, `mask_tile_z0`) —
// then the slots, `mask_words` words each in `scene_gen::GroundMasks`'s tile layout.
struct TerrainRecord {
  u32 first_layer = 0;  // absolute index of the first layer (the palette with masks)
  u32 layer_count = 0;
  f32 detail_near_m = 32.0f;  // triplanar detail fades to the layer's means over these distances
  f32 detail_far_m = 128.0f;
  i32 map_x0_mm = 0;  // the map frame's corner (`terrain_uv_frame`) and 1 / its side, f32 of f64
  i32 map_z0_mm = 0;
  f32 map_per_mm = 1.0f;
  u32 flags = 0;  // k_terrain_masked
  u64 mask = 0;   // device address of the mask buffer
  i32 mask_tile_x0 = 0;
  i32 mask_tile_z0 = 0;
  u32 mask_tiles_x = 0;
  u32 mask_tiles_z = 0;
  u32 mask_spacing_mm = 0;
  u32 mask_cells = 0;
  u32 mask_words = 0;  // per resident tile
  u32 mask_mips = 0;
  f32 wetness = 0.0f;       // the scene's, everywhere
  f32 height_blend = 0.0f;  // depth of the height blend; 0 linear
  // The scene's formation (W85; `FormationParams`, formation.h): the device address of its one
  // block, read by a layer with `k_material_terrain_formation`; zero is none. Two of the eight pad
  // words this record always had, so a scene without a formation uploads the bytes it did.
  u64 formation = 0;
  // Water standing in the ground's hollows (W409; `StandingWaterParams`, standing_water.h): the
  // device address of its buffer, zero for none. Two more of the pad words, so a scene that states
  // none uploads the bytes it did.
  u64 standing_water = 0;
  // Four pad words, and four more since the entry grew to 128 bytes (R234's `specular`), all zero.
  u32 pad[8] = {};
};
static_assert(sizeof(TerrainRecord) == sizeof(ResolveMaterial),
              "a terrain record is one material-table entry");
inline constexpr u32 k_terrain_no_mask_tile = 0xFFFFFFFFu;

// The root's one terrain word: its record's absolute table index. A water material is left as it
// is: its `uv_offset` is its own.
inline void set_terrain_root(ResolveMaterial& root, u32 record_index) noexcept {
  if ((root.flags & k_material_water) != 0) return;
  root.flags |= k_material_terrain_layers;
  root.uv_offset.z = std::bit_cast<f32>(record_index);
}
inline u32 terrain_record_index(const ResolveMaterial& root) noexcept {
  return std::bit_cast<u32>(root.uv_offset.z);
}
inline ResolveMaterial pack_terrain_record(const TerrainRecord& record) noexcept {
  return std::bit_cast<ResolveMaterial>(record);
}
// A layer entry's terrain fields, by name: its linear colour and roughness means (what far detail
// fades to), its authored weight, the substrate's porosity, and the triplanar repeat in whole
// millimetres. Its occlusion slot is its W68 coverage mask, not AO. A stochastic layer (R96) also
// carries its largest tile turn in radians and its height map's mean, which the variance-preserving
// blend is taken about; a tiled layer leaves both zero, as they always were.
//
// A layer's response (R99) rides in words a layer entry never reads otherwise: the emissive
// factor's rgb (a layer's sample has its emission discarded; `.w` stays the height map's factor)
// and, for snow, the occlusion strength (a layer's occlusion slot is its W68 coverage, read
// without it). A `Default` response writes none of them and sets no bit, so a palette without
// responses packs the table it packed, word for word.
enum class TerrainResponse : u32 { Default = 0, WindSand = 1, BeachSand = 2, Snow = 3 };
struct TerrainLayerFields {
  Vec3 mean_colour{1.0f, 1.0f, 1.0f};
  f32 mean_roughness = 1.0f;
  f32 weight = 1.0f;
  f32 porosity = 0.5f;
  f32 pitch_mm = 1000.0f;
  f32 rotation = 0.0f;  // radians, [0, pi]
  f32 mean_height = 0.0f;
  TerrainResponse response = TerrainResponse::Default;
  f32 glints = 0.0f;         // sand and snow: the fraction of 4 mm footprint cells holding a glint
  f32 grain_mm = 0.0f;       // snow: optical grain diameter
  f32 lobe = 0.0f;           // snow: the specular lobe's weight, in multiples of F0 = 0.04
  f32 thickness = 0.0f;      // snow: its height in the height blend (a layer without a map: 0.5)
  f32 wet_darkening = 0.0f;  // beach: the share of Lekner and Dorf's darkening at saturation
  // **The ground's relief** (R273, 2026-12-16; water-shading.md, "Thin live water on the ground"):
  // the depth of water, metres, that drowns the layer's grains, carried in the entry's
  // `specular.x`, a word no layer reads otherwise (R234's reflectance is the pixel's own
  // material's, which on a layered ground is the root). Read by thin live water's film as its knee,
  // only where `ResolveParams::water_live_flags` asks. 0, the default, writes nothing, so a palette
  // without it packs the table it packed.
  f32 relief_m = 0.0f;
};
inline void set_terrain_layer(ResolveMaterial& layer, const TerrainLayerFields& f) noexcept {
  if ((layer.flags & k_material_water) != 0) return;  // its words are the water's own
  if (f.relief_m > 0.0f) layer.specular = Vec4{f.relief_m, 0.0f, 0.0f, 0.0f};
  layer.uv_scale = f.pitch_mm;
  layer.uv_transform = Vec4{f.mean_colour.x, f.mean_colour.y, f.mean_colour.z, f.mean_roughness};
  layer.uv_offset = Vec4{f.weight, f.porosity, f.rotation, f.mean_height};
  layer.flags &= ~(k_material_terrain_snow | k_material_terrain_sand | k_material_terrain_beach);
  switch (f.response) {
    case TerrainResponse::Default: break;
    case TerrainResponse::WindSand:
      layer.flags |= k_material_terrain_sand;
      layer.emissive = Vec4{f.glints, 0.0f, 0.0f, layer.emissive.w};
      break;
    case TerrainResponse::BeachSand:
      layer.flags |= k_material_terrain_sand | k_material_terrain_beach;
      layer.emissive = Vec4{f.glints, f.wet_darkening, 0.0f, layer.emissive.w};
      break;
    case TerrainResponse::Snow:
      layer.flags |= k_material_terrain_snow;
      layer.emissive = Vec4{f.glints, f.grain_mm, f.lobe, layer.emissive.w};
      layer.occlusion_strength = f.thickness;
      break;
  }
}
// `k_material_alpha_mask`: an alpha-tested material (glTF `alphaMode` MASK; docs/subsystems/
// renderer.md, "Alpha-tested geometry"). Its clusters are drawn by the rasterizers' masked
// variants, which discard where the base colour's alpha times `uv_offset.w` is below `uv_offset.z`,
// are built non-opaque into the frame's acceleration structures so the ray loops test the same
// mask, and never go to the software rasterizer. Packed by `set_alpha_mask`, after any
// `set_uv_transform` (which clears those two words).
inline constexpr u32 k_material_alpha_mask = 32u;
// `k_material_stochastic` (R131): see `set_stochastic` below.
inline constexpr u32 k_material_stochastic = 131072u;

// **Foliage optics** (R164; renderer.md, "Foliage lit from both sides"; brdf.slang, "foliage"): the
// flags word's top byte. Bits 24..27 are the diffuse transmittance as a share of the diffuse
// reflectance, in fifteenths; bits 28..31 the share of the surface whose normals are a sphere's
// rather than the sheet's (a card of needles), in fifteenths. A material with the byte zero — every
// material that declares nothing — is shaded exactly as before; one with it takes light from behind
// its sheet, and its shadow rays leave from the side of its plane the light is on.
inline constexpr u32 k_material_foliage_shift = 24u;
inline constexpr u32 k_material_foliage_mask = 0xFF000000u;
// **A scene with no foliage pays nothing for it** (R177; renderer.md, "Foliage lit from both
// sides"): the specialization constant (pipeline.h, `Specialization`) material.slang's
// `k_scene_foliage` is, which a pipeline sets to 0 where no material of the scene has the byte
// above. Every foliage line of the resolve, its half pass, the water's reflected hits and the
// cache's bounce then drops out at the driver's compile. Unset, it is 1.
inline constexpr u32 k_spec_scene_foliage = 177u;
// **The cap on the lights' shadow rays, compiled in** (R213; renderer.md, "A cap on the shadow rays
// a pixel traces"): the specialization constant visibility_resolve.slang's `k_scene_light_cap` is,
// which a pipeline sets to 0 where the scene cannot light more lights than the cap; the capped walk
// and its ranking's registers then drop out at the driver's compile, and the resolve is R87's.
// Unset, it is 1.
inline constexpr u32 k_spec_scene_light_cap = 213u;
// **A scene with no declared reflectance pays nothing for it** (R234; gfx.md, "A dielectric's own
// reflectance"): the specialization constant material.slang's `k_scene_specular` is, which a
// pipeline sets to 0 where no material of the scene has a non-zero `specular` below. Every reader
// takes the field through `material_specular`, so the read of the record's last 16 bytes and every
// declared branch of brdf.slang drop out at the driver's compile. Unset, it is 1.
inline constexpr u32 k_spec_scene_specular = 234u;
// **The backlit sun as a quality tier** (R177; renderer.md, "Foliage lit from both sides", "The
// backlit sun's tier"): set, a foliage pixel whose sun is behind its sheet asks no shadow ray and
// takes the sun at the visibility the frame's world-space cache measured there (what the scene let
// through of the sky at the point, `scene_ambient` over the raw hemisphere, its luminance), as
// shipped shadow-mapped foliage takes its back light at the front's shadow term. Only where the
// frame reads a cache; anywhere else the pixel traces as the top tier does. Clear: the top tier.
inline constexpr u32 k_shadow_foliage_backlit_estimate = 1u << 22;
// **A smooth surface reflects the scene** (R71; renderer.md, "Reflections on smooth surfaces";
// surface_reflect.slang): set, a pixel of a material under `k_reflect_roughness_end` whose reflected
// share is over `k_reflect_min_share` traces one ray along its mirror direction and takes what it
// met in place of the ambient, wholly to `k_reflect_roughness_full` and faded linearly to the end.
// `_diagnostic` (a measurement switch) draws each traced pixel's share red where its ray met
// nothing and green where it met a surface, scaled past any exposure. Only the ray-traced modules
// read them, and only in a pipeline whose `k_spec_scene_reflect` is 1.
inline constexpr u32 k_shadow_surface_reflect = 1u << 23;
inline constexpr u32 k_shadow_surface_reflect_diagnostic = 1u << 24;
inline constexpr f32 k_reflect_roughness_full = 0.10f;
inline constexpr f32 k_reflect_roughness_end = 0.20f;
inline constexpr f32 k_reflect_min_share = 1.0f / 256.0f;
// The specialization constant surface_reflect.slang's `k_scene_reflect` is: 1 only where the scene
// has a material under `k_reflect_roughness_end` (`GpuScene::has_reflective_materials`), so every
// other scene's resolve has none of its lines. Unset, it is 0.
inline constexpr u32 k_spec_scene_reflect = 71u;
// **A material that may reflect** (R71, the mend: renderer.md, "Which pixels trace"): bit 19 of the
// flags word, a bit of the **surface class** — a material with none of the three class markers
// (not water, not a terrain root, no foliage byte), which is the only class that sets or reads it,
// so the foliage class may reuse it (the class table below). Set at upload where the roughness
// factor times **the least the material's roughness map can give** (`set_may_reflect`) is under
// `k_reflect_roughness_end`: an imported curtain wall is authored as a factor of 1 and a map of
// about 0.06, and the factor alone never traced it. A material with no roughness map passes 1, so
// the test is the factor's, as before the mend. The resolve's gate tests the bit, then the
// pixel's own roughness.
inline constexpr u32 k_material_may_reflect = 1u << 19;
inline constexpr bool material_surface_class(u32 flags) noexcept {
  return (flags & (k_material_water | k_material_terrain_layers | k_material_foliage_mask)) == 0u;
}
// `least_roughness` is the least the roughness map's G can give at the bound's level (1 without a
// map; 0 for a map whose bound is unknown, which keeps the variant rather than lose a reflection).
// `end`: the roughness under which a pixel may trace, the mirror's unless a load draws the glossy
// band past it (R456; glossy_reflect.h's `k_glossy_end`).
inline void set_may_reflect(ResolveMaterial& material, f32 least_roughness,
                            f32 end = k_reflect_roughness_end) noexcept {
  material.flags &= ~k_material_may_reflect;
  if (material_surface_class(material.flags) && material.albedo.w * least_roughness < end)
    material.flags |= k_material_may_reflect;
}
// Whether a material row may trace a reflection: the surface class with the bit.
inline bool material_reflects(const ResolveMaterial& material) noexcept {
  return material_surface_class(material.flags) && (material.flags & k_material_may_reflect) != 0u;
}
// **A material mapped by its surface's own facing** (R236; renderer.md, "A material mapped by its
// surface's facing"; material.slang, "projected"): bits 22 and 23 of the flags word, surface-class
// bits. Bit 22: every map is read on three planes by the surface's normal, blended at the turns,
// instead of at the mesh's UVs — on the planes of the mesh's own space, or with bit 23 too the
// world's, whose phase is found from the instance's cell in integers, never from an absolute
// position. `uv_scale` then holds the tile, metres a repeat, a whole number of millimetres. Set at
// upload by `set_projection`, which refuses (a reason, nothing changed) a material of another class
// and an alpha-tested one, whose mask the rasterizers test at its UVs.
inline constexpr u32 k_material_projected = 1u << 22;
inline constexpr u32 k_material_projected_world = 1u << 23;
// The specialization constant material.slang's `k_scene_projection` is: 0 where no material of the
// scene is projected (`GpuScene::has_projected_materials`), so every projected line folds out of
// the resolve, the half pass and the bounce at the driver's compile. Unset (the path tracer, the
// water's views), it is 1: the material decides.
inline constexpr u32 k_spec_scene_projection = 236u;
// `deforms`: an instance of the material's mesh deforms (skinned, morphed, or every instance under
// `--deform`), whose mesh-space corners are the pool's bent ones, so the mesh form's pattern would
// swim over the surface as it bends; the world form is the world's whichever way the surface moves.
inline const char* set_projection(ResolveMaterial& material, bool world, u32 tile_mm,
                                  bool deforms = false) noexcept {
  if (!material_surface_class(material.flags))
    return "a water, terrain-root or foliage material is drawn by its own class";
  if ((material.flags & k_material_alpha_mask) != 0)
    return "an alpha-tested material's mask is tested at its UVs by the rasterizers";
  if (tile_mm == 0u || tile_mm > 65535u) return "the tile is not 1 to 65535 millimetres";
  if (deforms && !world)
    return "an instance of the mesh deforms, and the mesh form's pattern would swim as it bends";
  material.flags |= k_material_projected | (world ? k_material_projected_world : 0u);
  material.uv_scale = static_cast<f32>(tile_mm) / 1000.0f;
  return nullptr;
}
inline bool material_projected(const ResolveMaterial& material) noexcept {
  return material_surface_class(material.flags) && (material.flags & k_material_projected) != 0u;
}
// The specialization constant material.slang's `k_scene_tint` is (R261; renderer.md, "An instance's
// tint"; cluster_cull.h, `k_band_tint_mask`): given, true, to the resolve's, the bounce's and the
// reference path tracer's pipelines where an instance of the scene declares a tint, and to no
// pipeline otherwise, so a scene with none compiles what it compiled. Unset, it is false.
inline constexpr u32 k_spec_scene_tint = 261u;
// The world form's phase on one axis: (cell x 64000) modulo the tile, in [0, tile), whole
// millimetres. **Operation for operation material.slang's `projection_phase_mm`**, the CPU's mirror
// that world_eye_tests.cpp holds the card's to, bit for bit, and both to the exact remainder: the
// cell's magnitude in unsigned arithmetic (two's complement, so the least cell's is 2^31), reduced
// by the tile, turned over for a negative cell, then times 64000 mod the tile, both factors under
// the tile, so the product fits 32 bits for any tile up to 65535.
inline constexpr u32 projection_phase_mm(i32 cell, u32 tile_mm) noexcept {
  const u32 magnitude = cell < 0 ? 0u - static_cast<u32>(cell) : static_cast<u32>(cell);
  const u32 m = magnitude % tile_mm;
  const u32 c = cell < 0 && m != 0u ? tile_mm - m : m;
  return (c * (64000u % tile_mm)) % tile_mm;
}
// **A pane that is seen through** (R235; renderer.md, "Glass seen through"; surface_reflect.slang):
// bit 20 of the flags word, a bit of the surface class as `k_material_may_reflect` is (the class
// table below), set by `set_transmission` where a material states `KHR_materials_transmission` at
// a factor over zero, the factor (clamped to 0..1) in `uv_offset.w`, a word only an alpha-tested
// material reads. An alpha-tested material is refused and drawn as it was (it keeps its mask: the
// two would share the word), and so is a material of another class. Call it after
// `set_uv_transform` and `set_alpha_mask`. Bit 21 is the row's as well, kept for the transmission
// map's stage (`transmissionTexture`, not read yet; renderer.md has what it needs).
inline constexpr u32 k_material_transmits = 1u << 20;
inline bool set_transmission(ResolveMaterial& material, f32 factor) noexcept {
  // Another class's bit 20 is its own (the water's shore): it is left as it is.
  if (!material_surface_class(material.flags)) return false;
  material.flags &= ~k_material_transmits;
  if ((material.flags & k_material_alpha_mask) != 0u) return false;
  if (!(factor > 0.0f)) return true;  // a NaN or nothing: an opaque material, as before
  material.flags |= k_material_transmits;
  material.uv_offset.w = factor < 1.0f ? factor : 1.0f;
  return true;
}
// Whether a material row is seen through, and how much of its diffuse becomes transmission.
inline bool material_transmits(const ResolveMaterial& material) noexcept {
  return material_surface_class(material.flags) && (material.flags & k_material_transmits) != 0u;
}
inline f32 material_transmission(const ResolveMaterial& material) noexcept {
  return material_transmits(material) ? material.uv_offset.w : 0.0f;
}
// The specialization constant surface_reflect.slang's `k_scene_transmit` is: 1 only where the scene
// has a material that is seen through (`GpuScene::has_transmitting_materials`), so every other
// scene's resolve has none of the through ray's lines. Unset, it is 0.
inline constexpr u32 k_spec_scene_transmit = 235u;
// The specialization constant material.slang's `k_transmit_share` is (R270; renderer.md, "A pane
// not seen through"): 1 only where the scene has a material that states a transmission and was
// loaded with `renderer.glass.share` on (`GpuScene::gives_transmitted_share`), and then such a
// material keeps 1 - t of its diffuse lobe wherever it is shaded, with or without a ray through
// it. Unset, it is 0 and every surface keeps the whole.
inline constexpr u32 k_spec_transmit_share = 270u;
// **A detail map** (R468; renderer.md, "A detail map"; detail_map.slang): bit 6 of the flags word, a
// bit of the surface class (the class table below). A second set of maps — a normal, a colour, a
// roughness, any of them — tiled over the material's own mapping at a scale of its own and faded by
// the pixel's footprint, whose lost slope widens the roughness. The material names its
// `DetailMapRecord`, a table entry no cluster names, by the absolute index in the bits of one word
// of `uv_offset` (`detail_map_word`, below).
inline constexpr u32 k_material_detail_map = 1u << 6;
// **A clear coat** (R469; gfx.md, "A clear coat"; brdf.slang, "a clear coat"): bit 7 of the flags
// word, a bit of the surface class (the class table below), set by `set_clear_coat` where a material
// states `KHR_materials_clearcoat` at a factor over zero. Its strength and its roughness, each 0 to
// 1, are in `uv_offset.w`'s bits: the strength in 65535ths in the low half, the roughness in 32511ths
// in the high half over 0x80, which keeps the word's exponent from being all zeros or all ones, so
// it is a normal finite float whatever it carries and no copy of the record may flush or quiet it.
// An alpha-tested material and one that is seen through hold numbers of their own in that word and
// are refused, as another class's material is: each is drawn as it was. Call it after
// `set_uv_transform`, `set_alpha_mask`, `set_foliage_optics` and `set_transmission`, and before
// `set_detail_map`: the coat says which word a detail map's index is in, so a material that has one
// already is refused whole. The answer is null, or the reason nothing changed.
inline constexpr u32 k_material_coat = 1u << 7;
inline constexpr u32 k_coat_roughness_base = 0x80u;
inline constexpr u32 k_coat_roughness_steps = 32511u;  // 0x7f7f less the base: under all ones
inline u32 pack_clear_coat(f32 factor, f32 roughness) noexcept {
  const auto unit = [](f32 v) { return v > 0.0f ? (v < 1.0f ? v : 1.0f) : 0.0f; };  // a NaN reads 0
  const u32 strength = static_cast<u32>(unit(factor) * 65535.0f + 0.5f);
  const u32 rough =
      static_cast<u32>(unit(roughness) * static_cast<f32>(k_coat_roughness_steps) + 0.5f);
  return strength | ((rough + k_coat_roughness_base) << 16u);
}
inline const char* set_clear_coat(ResolveMaterial& material, f32 factor, f32 roughness) noexcept {
  // Another class's bit 7 is its own (the water's open body): it is left as it is.
  if (!material_surface_class(material.flags))
    return "a water, terrain-root or foliage material is drawn by its own class";
  if ((material.flags & k_material_detail_map) != 0u)
    return "a detail map is laid after the coat, which says where its record's index is kept";
  material.flags &= ~k_material_coat;
  if ((material.flags & k_material_alpha_mask) != 0u)
    return "an alpha-tested material's factor alpha is in the coat's word";
  if ((material.flags & k_material_transmits) != 0u)
    return "a transmitting material's factor is in the coat's word";
  const u32 word = pack_clear_coat(factor, roughness);
  if ((word & 0xffffu) == 0u) return nullptr;  // no coat, or a NaN: the material it was
  material.flags |= k_material_coat;
  material.uv_offset.w = std::bit_cast<f32>(word);
  return nullptr;
}
inline bool material_coated(const ResolveMaterial& material) noexcept {
  return material_surface_class(material.flags) && (material.flags & k_material_coat) != 0u;
}
// What the shader reads back (material.slang, `material_coat`): x the strength, y the roughness.
inline Vec2 material_coat(const ResolveMaterial& material) noexcept {
  if (!material_coated(material)) return Vec2{0.0f, 0.0f};
  const u32 bits = std::bit_cast<u32>(material.uv_offset.w);
  return Vec2{static_cast<f32>(bits & 0xffffu) / 65535.0f,
              static_cast<f32>((bits >> 16u) - k_coat_roughness_base) /
                  static_cast<f32>(k_coat_roughness_steps)};
}
// The specialization constant material.slang's `k_scene_coat` is: given, true, to the resolve's, the
// bounce's and the reference path tracer's pipelines where the scene has a coated material
// (`GpuScene::has_coated_materials`), which it has only when loaded with
// `renderer.material.clear_coat` on, and to no pipeline otherwise. Unset, it is false.
inline constexpr u32 k_spec_scene_coat = 469u;
// The specialization constant detail_map.slang's `k_scene_detail_map` is: given, true, to the
// resolve's, the sun pass's and the reference path tracer's pipelines where the scene holds one
// (`renderer.material.detail_map` on and one declared), and to no pipeline otherwise, so a scene
// with none compiles what it compiled. The water's reflection pass takes it with the resolve's word
// and reads no detail. Unset, it is false.
inline constexpr u32 k_spec_scene_detail_map = 468u;
// The largest footprint the fade may end at, repeats of the detail a pixel: a pixel that covers a
// whole repeat has nothing of the pattern left to draw.
inline constexpr f32 k_detail_map_most_footprint = 1.0f;
// The levels past the first whose mean squared slope a record holds: a 4096-texel map's whole chain.
inline constexpr u32 k_detail_map_levels = 12;

// **A detail map's record**, one material-table entry (128 bytes) no cluster names, mirrored in
// detail_map.slang. The word at a material's `flags` (offset 44) is zero and stays zero: a reader
// that walked the table without asking which entries are materials would see one that asks nothing.
struct DetailMapRecord {
  u32 normal_texture = k_no_texture;     // BC5: x and y, z rebuilt
  u32 colour_texture = k_no_texture;     // sRGB, sampled linear
  u32 roughness_texture = k_no_texture;  // the roughness in G, as a metallic-roughness map's
  u32 sampler = 0;                       // repeating and trilinear, the three maps' one
  f32 repeats = 1.0f;        // of the detail in one repeat of the base mapping
  f32 normal_texels = 1.0f;  // each map's longer side, in texels
  f32 colour_texels = 1.0f;
  f32 roughness_texels = 1.0f;
  f32 fade_start = 0.0f;  // repeats of the detail a pixel: whole up to here ...
  f32 fade_end = 1.0f;    // ... and gone from here on, no map read
  f32 normal_scale = 1.0f;
  u32 zero = 0;             // a material's `flags`
  f32 slope_square = 0.0f;  // the normal map's mean squared slope, `normal_scale` in it
  f32 colour_strength = 1.0f;
  f32 roughness_strength = 1.0f;
  f32 pad0 = 0.0f;
  // rgb 1 / the colour's mean, w 1 / the roughness's; `detail_map_inverse_mean`, 0 for a black one.
  Vec4 inverse_mean{1.0f, 1.0f, 1.0f, 1.0f};
  // The mean squared slope of the normal map's levels 1 to 12, `normal_scale` in it; past the last
  // level the map has, that level's, which is what the sampler reads there.
  f32 level_square[k_detail_map_levels] = {};
};
static_assert(sizeof(DetailMapRecord) == sizeof(ResolveMaterial),
              "a detail map's record is one material-table entry");
static_assert(offsetof(DetailMapRecord, zero) == offsetof(ResolveMaterial, flags),
              "a record's word at a material's flags is the one kept zero");
inline ResolveMaterial pack_detail_map_record(const DetailMapRecord& record) noexcept {
  return std::bit_cast<ResolveMaterial>(record);
}
// **Where a material keeps its record's index**: the bits of `uv_offset.w`, or of `uv_offset.z` on
// a coated material, whose coat has the other (3 or 2, `Vec4`'s index). The one place the rule is
// written in C++; the shader's is detail_map.slang's `detail_map_record_index`.
inline usize detail_map_word(const ResolveMaterial& material) noexcept {
  return material_coated(material) ? 2u : 3u;
}
// Gives a material row the record at `record_index`. Null when it took it, else the reason, the row
// unchanged. Call it last, after `set_uv_transform`, `set_alpha_mask`, `set_projection`,
// `set_transmission`, `set_clear_coat` and `set_stochastic`: an alpha-tested material has both of
// the words above and a pane has `w`, so they are refused. A coat has `w` and a stochastic material
// `z`: either alone leaves the index the other, and only a material that is both is refused.
// `repeats` is the record's: the world form's mapping is known modulo one base tile alone
// (`projection_phase_mm`), so a detail that does not repeat a whole number of times in one would
// break at every cell's border.
inline const char* set_detail_map(ResolveMaterial& material, u32 record_index,
                                  f32 repeats) noexcept {
  if (!material_surface_class(material.flags))
    return "a water, terrain-root or foliage material is drawn by its own class";
  if ((material.flags & k_material_alpha_mask) != 0u)
    return "an alpha-tested material keeps its mask in the word the record's index takes";
  if (material_transmits(material))
    return "a pane that is seen through keeps its factor in the word the record's index takes";
  if (material_coated(material) && (material.flags & k_material_stochastic) != 0u)
    return "its clear coat and its stochastic means keep both words the record's index could take";
  if (!(repeats > 0.0f)) return "the detail repeats no time in the base mapping";
  if (material_projected(material) && (material.flags & k_material_projected_world) != 0u &&
      repeats != static_cast<f32>(static_cast<u32>(repeats)))
    return "a world-projected material's detail repeats a whole number of times in its tile";
  material.flags |= k_material_detail_map;
  material.uv_offset[detail_map_word(material)] = std::bit_cast<f32>(record_index);
  return nullptr;
}
// Whether a material row draws a detail map, and the table index of its record.
inline bool material_detail_map(const ResolveMaterial& material) noexcept {
  return material_surface_class(material.flags) && (material.flags & k_material_detail_map) != 0u;
}
inline u32 detail_map_record_index(const ResolveMaterial& material) noexcept {
  return std::bit_cast<u32>(material.uv_offset[detail_map_word(material)]);
}
// The squared slope of a detail normal map's texel at a strength of 1, `x` and `y` in -1..1:
// detail_map.slang's `detail_map_slope`, its floor on the rebuilt z included. The mean over a
// level's texels, times the strength's square, is the record's `slope_square` or `level_square`.
inline f64 detail_map_slope_square(f64 x, f64 y) noexcept {
  const f64 flat = x * x + y * y;
  const f64 z_square = 1.0 - flat;
  return flat / (z_square > 1.0 / 256.0 ? z_square : 1.0 / 256.0);
}
// 1 over a colour's or a roughness's mean, and 0 for a mean of a thousandth or less: such a channel
// is black, a factor over it says nothing, and the shader leaves the base's channel as it is.
inline f32 detail_map_inverse_mean(f32 mean) noexcept { return mean > 0.001f ? 1.0f / mean : 0.0f; }
// Set, a pixel of a material that is seen through gives up its diffuse share to what lies behind
// it, traced straight through the pane (`surface_through`); clear, it draws what it drew before
// R235. Only the ray-traced modules read it, and only in a pipeline whose `k_spec_scene_transmit`
// is 1. Bit 26 is the row's as well, kept for light through a pane for the shadow rays (the second
// half; renderer.md, "Glass seen through").
inline constexpr u32 k_shadow_surface_transmit = 1u << 25;
// **A reflection's far field** (R260; docs/experiments/reflection-reach.md, "The far field"): set,
// a smooth surface's reflection ray that met nothing of the frame's structures before it left the
// eye's shell (`ResolveParams::far_from_m` about the eye) goes on against the scene's far field,
// `far_word`'s top-level structure, from there; clear, it is the ray it was. Only the ray-traced
// modules read it, and only in a pipeline whose `k_spec_scene_reflect` is 1.
inline constexpr u32 k_shadow_surface_far = 1u << 27;
// `ResolveParams::far_word`: the far field's top-level structure's bindless slot in the low 24
// bits, and bit 31 set where a far hit's sun ray traces the far field (unset: the far hit is lit
// as if nothing stood beside it). That structure's origin is the corner of `ResolveParams::eye`'s
// cell and not the eye (R276): a ray against it moves its origin there (`far_field_origin`,
// scene.slang).
inline constexpr u32 k_far_word_slot = 0xffffffu;
inline constexpr u32 k_far_word_sun = 1u << 31;
// A share (0..1) as the four-bit code the byte holds: the nearest fifteenth; a NaN reads 0.
inline u32 foliage_code(f32 share) noexcept {
  const f32 clamped = share > 0.0f ? (share < 1.0f ? share : 1.0f) : 0.0f;
  return static_cast<u32>(clamped * 15.0f + 0.5f);
}
inline void set_foliage_optics(ResolveMaterial& material, f32 transmit, f32 spread) noexcept {
  material.flags = (material.flags & ~k_material_foliage_mask) |
                   (foliage_code(transmit) << k_material_foliage_shift) |
                   (foliage_code(spread) << (k_material_foliage_shift + 4u));
}
inline f32 foliage_transmit(const ResolveMaterial& material) noexcept {
  return static_cast<f32>((material.flags >> 24u) & 15u) / 15.0f;
}
inline f32 foliage_spread(const ResolveMaterial& material) noexcept {
  return static_cast<f32>(material.flags >> 28u) / 15.0f;
}

// **A dielectric's own reflectance** (R234; gfx.md, "A dielectric's own reflectance"): the
// material's `specular` from `KHR_materials_ior`'s `ior` and `KHR_materials_specular`'s
// `specularFactor` and `specularColorFactor`, as the two specifications define them:
//
//   F0  = min(((ior - 1) / (ior + 1))^2 * specularColor, 1) * specular,   F90 = specular
//
// with an `ior` of 0 the specular-glossiness compatibility mode, whose Fresnel term is 1. Taken in
// double precision and stored less the stand-in's, so the defaults (1.5, 1, white) store zero and
// a material that states them draws the bytes one that states nothing draws. The arguments are
// what the importer validated (assets.md, "Material extensions"); the clamps here only keep a
// record finite whatever it is handed.
inline void set_dielectric_specular(ResolveMaterial& material, f32 ior, f32 specular,
                                    Vec3 colour) noexcept {
  const auto unit = [](f32 v, f64 fallback) {
    return v >= 0.0f ? (v <= 1.0f ? static_cast<f64>(v) : 1.0) : (v < 0.0f ? 0.0 : fallback);
  };
  const auto positive = [](f32 v) {  // a NaN reads as white, a negative as black
    return v >= 0.0f ? static_cast<f64>(v) : (v < 0.0f ? 0.0 : 1.0);
  };
  // ior 1.5, and an ior out of the extension's range (below 1 but not 0, infinite, NaN). 1.5 is
  // not computed: (0.5 / 2.5)^2 in double is a rounding above the 0.04 the stand-in subtracts.
  f64 reflectance = 0.04;
  if (ior == 0.0f) {
    reflectance = 1.0;
  } else if (ior >= 1.0f && ior < 3.4e38f && ior != 1.5f) {
    const f64 n = static_cast<f64>(ior);
    reflectance = ((n - 1.0) / (n + 1.0)) * ((n - 1.0) / (n + 1.0));
  }
  const f64 weight = unit(specular, 1.0);
  const f64 tint[3] = {positive(colour.x), positive(colour.y), positive(colour.z)};
  f32 delta[3];
  for (u32 c = 0; c < 3; ++c) {
    const f64 f0 = reflectance * tint[c];
    delta[c] = static_cast<f32>((f0 < 1.0 ? f0 : 1.0) * weight - 0.04);
  }
  material.specular = Vec4{delta[0], delta[1], delta[2], static_cast<f32>(1.0 - weight)};
}

// Marks `material` alpha-tested at `cutoff` (0..1), with the base colour factor's alpha
// `factor_alpha`, which multiplies the texture's as glTF says. A water material is left as it is:
// it has no texture to test, and `uv_offset` is its own.
inline void set_alpha_mask(ResolveMaterial& material, f32 cutoff, f32 factor_alpha) noexcept {
  if ((material.flags & k_material_water) != 0) return;
  material.flags |= k_material_alpha_mask;
  // The cutoff takes the word a stochastic material's means are in (below): an alpha-tested
  // material is never stochastic, in either order of the two calls.
  material.flags &= ~k_material_stochastic;
  material.uv_offset.z = cutoff;
  material.uv_offset.w = factor_alpha;
}

// `k_material_stochastic` (R131; renderer.md, "Stochastic mesh materials"): a mesh material read
// at three tiles of the hex lattice in its own UV plane (`hex_lattice.slang`, the terrain's R96
// lattice and operator, shared), each tile its own offset, blended by the variance-preserving
// operator about the material's means, so a small tiled set over a large surface stops repeating.
// Every map — base colour, metallic-roughness, normal, occlusion, emissive — reads the same three
// places. The means ride in `uv_offset.z`'s bits: four bytes, the square roots of the linear mean
// colour's r, g, b and of the mean roughness, each factor included and clamped to 0..1 (the root
// spends the eight bits where a dark rock's colour is). That word is an alpha-tested material's
// cutoff, so an alpha-tested material is refused; so is a water material and a terrain root, whose
// `uv_offset` is theirs, and a coated material that already keeps its detail map's index there
// (`detail_map_word`). Call it after `set_uv_transform`, which clears the word, and before
// `set_detail_map`. (The bit is defined above `set_alpha_mask`, which clears it.)
inline u32 pack_stochastic_means(Vec3 mean_colour, f32 mean_roughness) noexcept {
  const auto byte = [](f32 v) -> u32 {
    const f32 clamped = v > 0.0f ? (v < 1.0f ? v : 1.0f) : 0.0f;  // a NaN reads 0
    return static_cast<u32>(std::sqrt(clamped) * 255.0f + 0.5f);
  };
  return byte(mean_colour.x) | (byte(mean_colour.y) << 8) | (byte(mean_colour.z) << 16) |
         (byte(mean_roughness) << 24);
}

// Marks `material` stochastic with its means, or refuses (false, nothing changed) an alpha-tested,
// water or terrain-root material, or a coated one with a detail map.
inline bool set_stochastic(ResolveMaterial& material, Vec3 mean_colour,
                           f32 mean_roughness) noexcept {
  if ((material.flags & (k_material_alpha_mask | k_material_water | k_material_terrain_layers)) !=
      0)
    return false;
  if (material_coated(material) && material_detail_map(material)) return false;
  material.flags |= k_material_stochastic;
  material.uv_offset.z = std::bit_cast<f32>(pack_stochastic_means(mean_colour, mean_roughness));
  return true;
}
// One water body's shading numbers (engine.scene.WaterBody, as the renderer's reader resolved
// them): what `set_water_material` packs and water.slang reads.
struct WaterShading {
  Vec3 shallow{0.30f, 0.55f, 0.50f};  // linear, over a shallow bottom
  Vec3 deep{0.010f, 0.045f, 0.060f};  // linear, where the bottom is gone
  f32 roughness = 0.08f;
  f32 depth_fade_m = 3.0f;
  f32 wave_amplitude_m = 0.02f;
  f32 wave_length_m = 2.5f;
  f32 chop = 0.5f;
  f32 shore_m = 2.0f;
  Vec2 direction{1.0f, 0.0f};  // the waves' main direction over (x, z), unit
  u32 seed = 1;
};

// `k_material_water_channel`: the water material is a **channel's** (docs/subsystems/water.md,
// "Channels"; roadmap S96): its mesh's UV.x is the flow phase — the travel time from the channel's
// head, seconds, wrapped every 8 s — not a distance from an outline, and the resolve's water branch
// draws ripples advected downstream at the speed the phase's gradient gives, roughness and foam
// rising with the Froude number, and white water on a stretch steeper than 45 degrees (a fall).
// The shore fades by depth, as an open body's does. A bit of its own (1 << 21, above every other
// material flag) so no other water bit changes meaning. The GPU scene sets it on a channel's water
// material after `set_water_material` (renderer::SceneWater::channel), as it does the open bit.
inline constexpr u32 k_material_water_channel = 1u << 21;

// `k_material_water_relief`: a channel drawn over **its bed's clasts**, the bed its scene names or
// the default one `water_channel_bed` (below) gives a channel that names none (docs/subsystems/
// water.md, "The surface over the clasts"; roadmap W172): the resolve draws the waves the flow
// stands over them, from the bed's relief and grain carried in `uv_offset.x` and `.y` (a body's
// amplitude and wavelength, which a channel's branch never reads). Bit 10 of the water class: the
// terrain class's map bit, which only a terrain root (512) is read for. Without it a channel draws
// a smooth bed's surface, which is what every channel drew before W172.
inline constexpr u32 k_material_water_relief = 1u << 10;
// Marks a channel's water material with its bed's relief (`bed_sigma_m`, the standard deviation of
// the bed's elevations, metres) and grain (`bed_grain_m`, the clasts' size, metres), or refuses
// (false, nothing changed) a material that is not a channel's water and a size that is not
// positive, so a bed with no relief leaves the material's bytes as they were. Which bed a channel
// has is `water_channel_bed`'s to say (below): call this with its answer, after
// `set_water_material` and the channel bit.
inline bool set_water_channel_relief(ResolveMaterial& material, f32 bed_sigma_m,
                                     f32 bed_grain_m) noexcept {
  constexpr u32 channel = k_material_water | k_material_water_channel;
  if ((material.flags & channel) != channel) return false;
  if (!(bed_sigma_m > 0.0f) || !(bed_grain_m > 0.0f)) return false;
  material.uv_offset.x = bed_sigma_m;
  material.uv_offset.y = bed_grain_m;
  material.flags |= k_material_water_relief;
  return true;
}
// **A channel's bed when its scene names none** (W172; water.md, "The surface over the clasts").
// A channel that names either number draws as named: both positive, its clasts; `bed_sigma_m` 0
// with a positive `bed_grain_m`, a bed of that grain lying flat — the way a scene says a smooth bed,
// drawn as before W172. A channel that names neither (both 0, the schema's defaults) takes the
// default bed when `k_water_channel_default_bed` is set: 3 cm of relief over a 10 cm grain, where
// twice the relief is about a stone's short axis for stones some 0.6 as thick as they are wide (the
// owner's choice of 2026-12-21, as the smooth bed's spelling is, and not a measurement: the page
// says what was and was not read for it). Unset, it draws as before (the owner, 2026-12-19: on once
// its cost is measured).
inline constexpr f32 k_water_channel_bed_sigma_m = 0.03f;
inline constexpr f32 k_water_channel_bed_grain_m = 0.1f;
inline constexpr bool k_water_channel_default_bed = false;
struct WaterChannelBed {
  f32 sigma_m = 0.0f;
  f32 grain_m = 0.0f;
};
inline WaterChannelBed water_channel_bed(f32 bed_sigma_m, f32 bed_grain_m,
                                         bool default_bed = k_water_channel_default_bed) noexcept {
  WaterChannelBed bed;
  if (bed_sigma_m > 0.0f || bed_grain_m > 0.0f) {
    bed.sigma_m = bed_sigma_m;
    bed.grain_m = bed_grain_m;
  } else if (default_bed) {
    bed.sigma_m = k_water_channel_bed_sigma_m;
    bed.grain_m = k_water_channel_bed_grain_m;
  }
  return bed;
}
// **The wave over the clasts held to a flume's table** (W387; water.md, "The surface over the
// clasts"; `renderer.water.channel_flume`, off). The specialization constant water.slang's
// `k_water_channel_flume` is, declared by every water module of the resolve and read only where a
// channel has clasts: 1 where the switch is on. Unset, it is false, and a pipeline made without it
// is the one made before W387.
inline constexpr u32 k_spec_water_channel_flume = 387u;

// `k_material_water_plunge`: the water body has **falls landing in it** (docs/subsystems/water.md,
// "The plunge"; roadmap S98): the entry after its next one — after the spectrum's
// `k_water_wave_entries` where it has `k_material_water_spectrum` — holds up to `k_water_plunges`
// `WaterPlunge` records, a radius of 0 ending the list, and the resolve's water branch draws a
// disc of white water at each (water.slang's `water_plunge_foam`). A bit of its own (1 << 22),
// above the channel's. The GPU scene sets it from `renderer::SceneWater::plunges`.
inline constexpr u32 k_material_water_plunge = 1u << 22;
// One fall's foot in a body (mirrored by water.slang's `WaterPlunge`): body-local x and z, the
// disc's radius (the fall's height over four; 0 ends the list) and the jet's speed there.
struct WaterPlunge {
  Vec2 at{};
  f32 radius_m = 0.0f;
  f32 speed_m_s = 0.0f;
};
static_assert(sizeof(WaterPlunge) == 16);
// How many one body keeps: one table entry of 16-byte rows. A body with more keeps the highest.
// Seven, which were the 112-byte entry's rows; the entry's eighth row since R234 stays zero, so the
// water's reading of the list is the one it was.
inline constexpr u32 k_water_plunges = 7;
static_assert(k_water_plunges * sizeof(WaterPlunge) <= sizeof(ResolveMaterial));
// The records into `entry` (the rest zero, so the list ends), and the flag on the water material;
// at most `k_water_plunges` of them, a record of no radius dropped. Returns how many were packed.
inline u32 set_water_plunges(ResolveMaterial& water, ResolveMaterial& entry,
                             const WaterPlunge* plunges, u32 count) noexcept {
  WaterPlunge rows[k_water_plunges] = {};
  u32 packed = 0;
  for (u32 i = 0; i < count && packed < k_water_plunges; ++i) {
    if (!(plunges[i].radius_m > 0.0f)) continue;
    rows[packed++] = plunges[i];
  }
  static_assert(sizeof(rows) <= sizeof(ResolveMaterial));
  std::memset(static_cast<void*>(&entry), 0, sizeof(entry));
  std::memcpy(static_cast<void*>(&entry), static_cast<const void*>(rows), sizeof(rows));
  if (packed > 0) water.flags |= k_material_water_plunge;
  return packed;
}

// `k_material_water_open`: the water material's body is **open** (docs/subsystems/water.md, "To
// the horizon"): its shore fades by depth — over the depth the waves calm in — rather than by the
// distance from the outline (UV.x), whose sides facing the sea are not a shore, and the resolve
// draws the same water past the outline as a plane at the level (`ResolveParams::water_open_*`).
// The GPU scene sets it on the body's water material after `set_water_material`.
inline constexpr u32 k_material_water_open = 128u;

// Water's numbers into a material (mirrored by water.slang's `water_of`):
//
//   albedo        shallow.rgb, roughness       (what every reader takes as the base colour)
//   emissive      0, metallic 0                (nothing glows, nothing is a metal)
//   uv_transform  deep.rgb, depth_fade_m       (read only with k_material_uv_transform, never set)
//   uv_offset     amplitude, wavelength, chop, or the gust word with `k_material_water_gusts`
//                 (`set_water_gusts`), shore_m
//   normal_scale, occlusion_strength           the direction's x and z (read only with their maps)
//   sampler                                    the seed (read only with a base colour texture)
//
// and `k_material_water` in `flags`. The textures stay `k_no_texture`, the UV scale 1 and the UV
// transform flag clear, so the UVs reach the branch as the mesh gave them: x the distance from the
// edge, y the depth, metres.
inline void set_water_material(ResolveMaterial& material, const WaterShading& water) noexcept {
  material = ResolveMaterial{};
  material.albedo = Vec4{water.shallow, water.roughness};
  material.emissive = Vec4{};
  material.uv_transform = Vec4{water.deep, water.depth_fade_m};
  material.uv_offset = Vec4{water.wave_amplitude_m, water.wave_length_m, water.chop, water.shore_m};
  material.normal_scale = water.direction.x;
  material.occlusion_strength = water.direction.y;
  material.sampler = water.seed;
  material.flags = k_material_water;
}

// `k_material_water_volume`: a water material drawn **translucent by volume** (the renderer's
// `water_quality` high; docs/subsystems/water.md, "Translucent by volume"): the entry right after
// it in the table is its optics (`set_water_optics`), and the resolve's water branch sees the
// bottom through the surface by them instead of fading a painted colour. Without it the branch is
// the one it was, which is the low tier. Bit 23 since 2026-11-09 (R141): it was 32, the alpha
// mask's bit, so every water body at the high tier was taken for an alpha-tested material.
inline constexpr u32 k_material_water_volume = 1u << 23;
// The optics' "no ground under the water": the bottom is the body's shallow colour.
inline constexpr u32 k_water_no_ground = 0xffffffffu;

// One water body's optics, as the renderer resolved them (engine.scene.WaterBody's `absorption`,
// `scattering`, `transmission` and `turbidity`, and the ground the terrain draws).
struct WaterOptics {
  Vec3 absorption{0.45f, 0.065f, 0.03f};  // per metre, linear RGB: clear fresh water's
  Vec3 scattering{0.03f, 0.035f, 0.04f};  // per metre: a little fine matter
  f32 transmission = 1.0f;                // the share of the bottom's light passed beyond those
  f32 turbidity = 0.0f;                   // suspended sediment: `k_water_silt_*` per unit
  // The ground's material (its index in the table) and the body's centre in that material's UV
  // frame, with the UV a metre: the bottom is read at centre + body-local (x, z) * per metre.
  u32 ground = k_water_no_ground;
  Vec2 ground_uv{};
  f32 ground_uv_per_m = 0.0f;
};

// What a unit of turbidity adds per metre: sediment that scatters the sand's light (more red than
// blue) and takes a little of it, most of all the blue — a silty pool turns towards ochre.
inline constexpr Vec3 k_water_silt_scatter{0.9f, 0.82f, 0.68f};
inline constexpr Vec3 k_water_silt_absorb{0.03f, 0.06f, 0.14f};

// The optics into the entry after the water material (mirrored by water.slang's `water_optics_of`):
//
//   albedo        extinction rgb (absorption + scattering, the turbidity's included), transmission
//   emissive      scattering rgb (the turbidity's included), 0
//   uv_transform  ground_uv, ground_uv_per_m, 0
//   sampler       ground
//
// and `k_material_water_volume` on the water material. No cluster names the optics' entry, so no
// reader takes it for a surface; its flags are 0 and its textures none.
inline void set_water_optics(ResolveMaterial& water, ResolveMaterial& optics,
                             const WaterOptics& o) noexcept {
  water.flags |= k_material_water_volume;
  const Vec3 scattering = o.scattering + k_water_silt_scatter * o.turbidity;
  const Vec3 extinction = o.absorption + k_water_silt_absorb * o.turbidity + scattering;
  optics = ResolveMaterial{};
  optics.albedo = Vec4{extinction, o.transmission};
  optics.emissive = Vec4{scattering, 0.0f};
  optics.uv_transform = Vec4{o.ground_uv.x, o.ground_uv.y, o.ground_uv_per_m, 0.0f};
  optics.sampler = o.ground;
}

// `k_material_water_depth_map`: the water material's body has a **depth map** (docs/subsystems/
// water.md, "The depth map"), carried by the entry right after the material — the same entry as
// the optics in the volume tier, and an entry of its own at the low tier — and the branch reads
// the bottom's depth from it, bilinearly, instead of the mesh's vertex depths (UV.y), whose rings
// and fan the eye otherwise sees in the bottom's colour. Without it the branch reads UV.y as it
// did before the map.
inline constexpr u32 k_material_water_depth_map = 64u;

// One body's depth map as the GPU scene uploaded it: an R8G8B8A8 UNORM image of `size` texels a
// side whose red is the high byte of a 16-bit depth over [0, depth_max] and green the low byte (a
// format every device filters bilinearly; decoding is linear in red and green, so filtering the
// two and recombining is filtering the depth), texel (i, j)'s centre at body-local
// (origin_m.x + i texel_m, origin_m.y + j texel_m).
struct WaterDepthFrame {
  u32 texture = k_no_texture;  // its bindless sampled image
  u32 sampler = 0;             // a linear sampler's bindless slot
  u32 size = 0;
  Vec2 origin_m{};
  f32 texel_m = 0.0f;
  f32 depth_max = 0.0f;
  // The signed map's bank (water.md, "The depth map", version 2): the 16 bits span
  // [-bank_max, depth_max], so the decoded depth is that less the bank. 0: a map clamped at zero.
  f32 bank_max = 0.0f;
};

// The map into the entry after the water material (mirrored by water.slang's
// `water_depth_map_of`), in slots the optics leave free, so it is written after `set_water_optics`
// where both are:
//
//   albedo_texture       the map
//   samplers_mr_normal   its sampler
//   uv_offset            the map's UV at the body's centre (u, v), the UV a metre, depth_max
//   uv_transform.w       half a texel of UV: the UV is clamped to [h, 1 - h], so the sampler's
//                        address mode is never asked (clamp-to-edge whatever it is)
//   emissive.w           bank_max: the decoded depth is (red, green) * (depth_max + bank_max) less
//                        bank_max (the optics' emissive.w is 0 and unread; S94)
//
// and `k_material_water_depth_map` on the water material. The UV frame is computed in double
// from the map's frame and is body-local: no world position is in it.
inline void set_water_depth_map(ResolveMaterial& water, ResolveMaterial& entry,
                                const WaterDepthFrame& map) noexcept {
  if (map.size < 2 || map.texture == k_no_texture || !(map.texel_m > 0.0f)) return;
  water.flags |= k_material_water_depth_map;
  const f64 n = static_cast<f64>(map.size);
  const f64 texel = static_cast<f64>(map.texel_m);
  entry.albedo_texture = map.texture;
  entry.samplers_mr_normal = map.sampler;
  entry.uv_offset = Vec4{static_cast<f32>((0.5 - static_cast<f64>(map.origin_m.x) / texel) / n),
                         static_cast<f32>((0.5 - static_cast<f64>(map.origin_m.y) / texel) / n),
                         static_cast<f32>(1.0 / (texel * n)), map.depth_max + map.bank_max};
  entry.uv_transform.w = static_cast<f32>(0.5 / n);
  entry.emissive.w = map.bank_max;
}

// `k_material_water_live`: the water material's body is **drawn from a live state** (docs/subsystems/
// water.md, "A body drawn from the live state"; roadmap W192, R265): the pool lifted its mesh to the
// state's surface, so the branch takes the depth under a pixel from that surface's height over the
// ground (the depth map's ground, or the vertex depth, lifted by the pixel's height over the level)
// and its normal from the surface's own (the pool's), with no sines, no spectrum and no shore, and
// fades to the wet bed as the depth goes to nothing. Bit 18 of the water class (granted 2026-11-27).
inline constexpr u32 k_material_water_live = 1u << 18;

// `k_material_water_shore`: the water material's body is drawn to **the shore where its level meets
// the ground** (docs/subsystems/water.md, "The shore"; roadmap S97). The fade from the bottom alone
// to reflecting is over `shore_m` of distance from where the depth map's depth is zero — the depth
// over the map's slope — rather than from the mesh's edge (UV.x), so an outline that overhangs the
// shore or falls short of it does not move the waterline; and a foam line runs `foam_m` in from it
// with the waves. Set only on a material with `k_material_water_depth_map`, since both read the
// map; the foam's reach is the next entry's `normal_scale`, a slot neither the optics nor the map
// uses. Without it the branch is the one it was, which the shading test's blocks hold.
inline constexpr u32 k_material_water_shore = 1u << 20;
inline void set_water_shore(ResolveMaterial& water, ResolveMaterial& entry, f32 foam_m) noexcept {
  if ((water.flags & k_material_water_depth_map) == 0) return;
  water.flags |= k_material_water_shore;
  entry.normal_scale = foam_m;
}

// **The flags word's classes** (R141; docs/subsystems/gfx.md, "The material flags word"). A bit
// means one thing to every reader only if it is a **common** bit: the readers that never look at a
// material's class — the cull pass and the rasterizers asking `material_is_masked`, the GPU
// scene's scan of the table, the stochastic and terrain gates — test common bits alone. A **class**
// bit means something only under its class's own bit (`k_material_water`, or a terrain entry read
// through `sample_terrain_material`), and two classes may reuse each other's class bits, but no
// class bit may be a common one: that is how the water's volume tier was an alpha-tested material
// (both 32) until 2026-11-09, unseen, since no reader of the mask asks the class.
//
//   common   0-5 (mipped, normal_rg, uv_transform, ground_detail, water, alpha_mask), 9 (terrain
//            root), 13 (normal_variance), 17 (stochastic), 24-31 (foliage optics, two codes)
//   terrain  10-12, 14-16, 18 (a layer's projection, height, stochastic tiles, response, formation)
//   water    6-8 (depth map, open, spectrum), 10 (a channel's clasts, W172), 11 (the ripples,
//            W338), 12 (the gusts over them, W338), 18 (live, R265), 20-23 (shore, channel,
//            plunge, volume)
//   surface  6 (a detail map, R468), 7 (a clear coat, R469), 19 (may reflect, R71), 20 (seen
//            through, R235; 21 kept for its map's stage), 22-23 (projected, in the world's space;
//            R236), on a material with no class marker: not water, no terrain root, no foliage byte
//            (`material_surface_class`)
//   free     none outside a class
//
// A new bit takes a free one and joins exactly one of the three masks below; the static_asserts
// refuse a class bit that is also common and two names for one bit within a class (the popcounts),
// and water.slang carries the same masks and refuses the same overlap at shader build time. The
// spectrum's bit is defined in water_spectrum.h, which asserts its place in the water mask.
inline constexpr u32 k_material_common_flags =
    k_material_mipped | k_material_normal_rg | k_material_uv_transform | k_material_ground_detail |
    k_material_water | k_material_alpha_mask | k_material_terrain_layers |
    k_material_normal_variance | k_material_stochastic | k_material_foliage_mask;
inline constexpr u32 k_material_terrain_flags =
    k_material_terrain_map | k_material_terrain_height | k_material_terrain_stochastic |
    k_material_terrain_snow | k_material_terrain_sand | k_material_terrain_beach |
    k_material_terrain_formation;
inline constexpr u32 k_material_water_spectrum_bit = 256u;  // water_spectrum.h's, asserted there
// **The table was drawn with the ripples** (W338 stage 1; water_spectrum.h, "ripples under a light
// wind"): the branch moves each band's envelope at the capillary-gravity relation's group speed
// over its crests', from the band's own k, where without it the speed is gravity's half.
inline constexpr u32 k_material_water_capillary = 1u << 11;
// **Cat's paws** (W338 stage 2; water_gust.h): the wind at a pixel is the body's times a gust field
// carried down the wind, and it sets the short ripples' share and the slope variance no band shows.
// Set only beside the spectrum's bit and the ripples'; the body's gust word is then `uv_offset.z`'s
// bits (`set_water_gusts`). Bit 12 of the water class: the terrain class's stochastic bit, which
// every reader asks of a terrain layer alone.
inline constexpr u32 k_material_water_gusts = 1u << 12;
inline constexpr u32 k_material_water_flags =
    k_material_water_depth_map | k_material_water_open | k_material_water_spectrum_bit |
    k_material_water_shore | k_material_water_channel | k_material_water_plunge |
    k_material_water_volume | k_material_water_live | k_material_water_relief |
    k_material_water_capillary | k_material_water_gusts;
static_assert(std::popcount(k_material_common_flags) == 17, "two common flags share a bit");
static_assert(std::popcount(k_material_terrain_flags) == 7, "two terrain flags share a bit");
static_assert(std::popcount(k_material_water_flags) == 11, "two water flags share a bit");
static_assert(k_material_water_live == (1u << 18), "live water's bit is 18 of the water class");
static_assert((k_material_terrain_flags & k_material_common_flags) == 0,
              "a terrain flag is a common flag's bit: readers that ask no class would misread it");
static_assert((k_material_water_flags & k_material_common_flags) == 0,
              "a water flag is a common flag's bit: readers that ask no class would misread it");
inline constexpr u32 k_material_surface_flags = k_material_may_reflect | k_material_transmits |
                                                k_material_projected | k_material_projected_world |
                                                k_material_coat | k_material_detail_map;
static_assert(std::popcount(k_material_surface_flags) == 6, "two surface flags share a bit");
static_assert((k_material_coat & (k_material_water_flags | k_material_terrain_flags)) ==
                  k_material_water_open,
              "R469's bit is the water class's open bit, and only that: the class tells them apart");
static_assert((k_material_detail_map & k_material_water_flags) == k_material_water_depth_map &&
                  (k_material_detail_map & k_material_terrain_flags) == 0,
              "R468's bit is the water class's depth map's, and no terrain layer's: the class tells "
              "the two apart");
// R235's bit by name rather than the mask's count, so another row's surface bits join the mask
// without editing these: bit 20, in the mask, apart from R71's bit 19, no common bit, the water
// class's shore (only the class tells them apart) and no terrain bit.
static_assert(k_material_transmits == (1u << 20) &&
                  (k_material_surface_flags & k_material_transmits) == k_material_transmits,
              "R235's surface bit is bit 20, in the surface mask");
static_assert((k_material_transmits & k_material_may_reflect) == 0,
              "R235's bit and R71's are two surface flags on one bit");
static_assert((k_material_transmits & k_material_common_flags) == 0,
              "R235's bit is a common flag's: readers that ask no class would misread it");
static_assert(
    (k_material_transmits & k_material_water_flags) == k_material_water_shore,
    "R235's bit is the water class's shore bit, and only that: the class tells them apart");
static_assert((k_material_transmits & k_material_terrain_flags) == 0,
              "R235's bit is a terrain layer's bit");
static_assert((k_material_surface_flags & k_material_common_flags) == 0,
              "a surface flag is a common flag's bit: readers that ask no class would misread it");

// **The wet band** (docs/subsystems/water.md, "The shore"): one water body's record in the array
// the resolve's water modules read through `ResolveParams::water_shores`. A pixel of terrain whose
// height above the body's level (its instance's place in the frame: the instance stands at the
// level, unrotated) is within [0, `wet_m`) and whose body-local (x, z) is within [`lo`, `hi`] is
// darkened as wet ground is — a pixel of a terrain's material, of a terrain tile, or of the scene's
// terrain mesh. The bounds are the body's depth map's square grown by the distance a
// 1:25 bank rises `wet_m` in, plus a metre, so the band is found where it is.
//
// **The swash** (roadmap S94; water.md, "The shore"; water_swash.h): a body with a wind (or an open
// one with a tide) also runs its waterline up the shore and back. The record carries the run-up
// `run_up_m` (Stockdon et al.'s R2 from the wind's wave over the foreshore `slope`), the `period_s`
// rounded onto the water's clock, the sand's `drain_s`, the open body's `tide_m`, the wave's
// significant `height_m` (the foam's strength), `foam_m` and `shore_m`, and the water material's
// index in the table (`material`), by which the water branch finds its body's record. A body with
// a map gets a record when it has a `wet_m` or a swash; `run_up_m` 0 and `tide_m` 0 is version 4's
// shore exactly (the static band, the foam line of the waves' phase). The bounds are grown by the
// distance a 1:25 bank rises the larger of `wet_m` and the highest the swash and the tide reach.
struct WaterShore {
  u32 instance = 0;
  f32 wet_m = 0.0f;
  Vec2 lo{};
  Vec2 hi{};
  // The scene's terrain mesh (its index in the mesh table), whose instance is ground whatever its
  // material's flags: the renderer's own terrain is one mesh with a plain material. 0xffffffff:
  // none, and only a terrain material or a terrain tile is ground.
  u32 terrain_mesh = 0xffffffffu;
  u32 material = 0xffffffffu;
  f32 run_up_m = 0.0f;
  f32 period_s = 0.0f;
  f32 drain_s = 20.0f;
  f32 slope = 0.1f;
  f32 tide_m = 0.0f;
  f32 height_m = 0.0f;
  f32 foam_m = 0.0f;
  f32 shore_m = 0.0f;
  // **A channel stretch's bank** (roadmap S99; water.md, "Channels"): a record whose `stretch_a.w`
  // is positive is one stretch of a channel, not a body — `stretch_a` and `stretch_b` its two
  // points (x, z, the water surface's height, the half width), local to the channel's instance,
  // `wet_m` its bank's capillary fringe (and a rapid's or a fall's spray band), `material`
  // 0xffffffff so no water pixel takes it for its body's, and no swash. A body's record leaves both
  // zero.
  Vec4 stretch_a{};
  Vec4 stretch_b{};
  // **The body's surface** (S100; water_swash.h, `WaterSurface`): the height function the pool
  // lifted its mesh by, whose gradient the branch shades it with and whose arrival field gives the
  // swash its phase. 0 for a body the pool does not lift (no wind and no tide), and for a channel
  // stretch: S94's and S99's record.
  u64 surface = 0;
  u32 pad0 = 0;
  u32 pad1 = 0;
};
static_assert(sizeof(WaterShore) == 112);

inline void set_uv_transform(ResolveMaterial& material, Vec2 offset, f32 rotation,
                             Vec2 scale) noexcept {
  // A water material is left as it is: both words are its own numbers (`set_water_material`).
  if ((material.flags & k_material_water) != 0) return;
  const bool identity = offset.x == 0.0f && offset.y == 0.0f && rotation == 0.0f &&
                        scale.x == 1.0f && scale.y == 1.0f;
  if (identity) {
    material.uv_transform = Vec4{1.0f, 0.0f, 0.0f, 1.0f};
    material.uv_offset = Vec4{};
    material.flags &= ~k_material_uv_transform;
    return;
  }
  const f32 c = std::cos(rotation);
  const f32 s = std::sin(rotation);
  material.uv_transform = Vec4{c * scale.x, s * scale.y, -s * scale.x, c * scale.y};
  material.uv_offset = Vec4{offset.x, offset.y, 0.0f, 0.0f};
  material.flags |= k_material_uv_transform;
}

inline constexpr f32 k_light_point = 0.0f;  // ResolveLight::direction_type.w
inline constexpr f32 k_light_spot = 1.0f;
// A light at infinity: `position_radius.xyz` is the direction **towards** it, and it arrives at
// every point with `color_intensity` and no falloff — the moon under a sky (renderer.md, "The
// moon"), which also dims it by the air along that direction. Its shadow ray runs to infinity.
inline constexpr f32 k_light_directional = 2.0f;

// One analytic light. Mirrors ResolveLight in visibility_resolve.slang. 64 bytes.
// The falloff is inverse square windowed to zero at the radius of influence (Karis), so a light
// contributes nothing beyond it and culling by radius cannot change the picture; a directional
// light (`k_light_directional`) has none.
struct ResolveLight {
  Vec4 position_radius{};  // xyz world position, w radius of influence
  Vec4 color_intensity{};  // rgb linear color, w radiant intensity scale
  Vec4 direction_type{};   // xyz spot direction (towards the lit surface), w k_light_point/_spot
  // x cos inner angle, y cos outer angle, z the emitter's radius: a shadow ray stops that far
  // short of the light, so the glass round a lamp does not shadow it (R86); w 0, or on a spot
  // with a photometric web (R389) `web_light_word`'s bits, and x and y then the cone that bounds
  // the web, which only a pipeline made without `k_spec_scene_webs` reads. `k_light_unshadowed` in
  // z's place is a light no shadow ray is asked toward (R464).
  Vec4 spot{};
};
static_assert(sizeof(ResolveLight) == 64);

// **A light that casts no shadow** (R464; renderer.md, "A lamp that casts no shadow"): `spot.z`
// below zero. A radius is never negative and such a light has no ray for one to stop, so the word
// was free and the struct is the size it was. material.slang's `light_casts` is the shaders' one
// test of it, and the resolve, a traced hit and the reference path tracer ask it before they ask a
// ray; the renderer reads it twice, to fit such a light no volume of casters and to give it no
// shadow map (R461, `lamp_map_candidate`). The shaders read the word only in a pipeline given this
// constant, true, which the renderer does where a lamp the frame lights is such a one; unset, every
// light casts, and the read drops out at the driver's compile.
// **A light with the word in a pipeline without the constant** has its shadow ray run a
// metre past it, which is a wrong picture: whoever writes the word sets the constant.
inline constexpr f32 k_light_unshadowed = -1.0f;
inline constexpr u32 k_spec_scene_unshadowed_lamps = 464u;

// **A lamp's photometric web** (R389; renderer.md, "A lamp's photometric web";
// assets/photometric.h): a spot whose `spot.w` is not zero reads its intensity each way from an
// image of the web — `k_web_rows` rows of γ from 0 to 180 degrees, `k_web_columns` columns of C
// from 0 wrapping, a half each, normalised by the peak its `color_intensity.w` carries — in place
// of the cone, in `light_sample` (material.slang, `light_web`), so every reader of a light follows
// it. The specialization constant material.slang's `k_scene_webs` is: unset it is 0 and the read
// drops out at the driver's compile, so a pipeline made without it is the one the tree made before
// R389; the resolve's and the bounce's pipelines take it from the diagnostic word's bit below
// (`resolve_diagnosed`), the path tracer's from the renderer.
inline constexpr u32 k_spec_scene_webs = 389u;
inline constexpr u32 k_web_columns = 128;  // mirrors assets::k_web_columns
inline constexpr u32 k_web_rows = 129;     // mirrors assets::k_web_rows
// The web's word, one u32 in `spot.w`'s bits: the image's bindless slot plus one in the low 16
// bits (so 0 is no web, and a slot past 65,534 has no word: the renderer refuses it), and the C0
// axis in the high 16 as its angle round the nadir from `web_axis_basis`'s first axis, in turns
// of 2^-16 (0.0055 degrees: at 35 m, 3 mm). An angle and not a vector, because the light has no
// other free word, and the axis is perpendicular to the nadir, so one angle is all of it.
inline constexpr u32 k_web_max_slot = 65534u;
inline f32 web_light_word(u32 slot, u32 angle_turns16) noexcept {
  return std::bit_cast<f32>(((slot + 1u) & 0xffffu) | (angle_turns16 << 16u));
}
// The basis the angle is measured in, the same arithmetic on both sides (material.slang's
// `web_axis_basis`, brdf_reference.h's): world +x made perpendicular to the nadir, or +z where
// the nadir lies within about 26 degrees of x; the second axis is nadir x first.
inline void web_axis_basis(Vec3 nadir, Vec3& e1, Vec3& e2) noexcept {
  const Vec3 ref = std::fabs(nadir.x) < 0.9f ? Vec3{1.0f, 0.0f, 0.0f} : Vec3{0.0f, 0.0f, 1.0f};
  const f32 along = ref.x * nadir.x + ref.y * nadir.y + ref.z * nadir.z;
  const Vec3 p{ref.x - nadir.x * along, ref.y - nadir.y * along, ref.z - nadir.z * along};
  const f32 len = std::sqrt(p.x * p.x + p.y * p.y + p.z * p.z);
  e1 = Vec3{p.x / len, p.y / len, p.z / len};
  e2 = Vec3{nadir.y * e1.z - nadir.z * e1.y, nadir.z * e1.x - nadir.x * e1.z,
            nadir.x * e1.y - nadir.y * e1.x};
}
// The C0 axis (unit, perpendicular to the unit nadir) as the word's angle, rounded to the
// nearest turn of 2^-16 and wrapped.
inline u32 web_axis_turns16(Vec3 nadir, Vec3 c0) noexcept {
  Vec3 e1, e2;
  web_axis_basis(nadir, e1, e2);
  const f64 x = static_cast<f64>(c0.x * e1.x + c0.y * e1.y + c0.z * e1.z);
  const f64 y = static_cast<f64>(c0.x * e2.x + c0.y * e2.y + c0.z * e2.z);
  constexpr f64 k_radians_a_turn = 6.283185307179586476925;
  f64 turns = std::atan2(y, x) / k_radians_a_turn;
  if (turns < 0.0) turns += 1.0;
  return static_cast<u32>(std::llround(turns * 65536.0)) & 0xffffu;
}

enum class ResolveMode : u32 {
  ClusterColors = 0,
  TriangleShade = 1,
  Depth = 2,
  Shaded = 3,
  Normals = 4,
  Uvs = 5,
  // The sun's shadow alone: white where it reaches the surface, black where it is blocked, mid
  // grey where the surface faces away and nothing is asked. What the shaded view's sun term would
  // have seen, as a picture that can be counted (renderer.md, "Shadows"). A ray answers black or
  // white; the cascaded maps answer the filtered fraction, grey levels across a penumbra.
  Shadow = 6,
  // The material's base colour after its texture, unlit, through the display transform: what the
  // texture filtering and mip selection alone put on a pixel, which is how the texture tests
  // measure them without the lights in the way (texture.md, "In the renderer").
  Albedo = 7,
  // The material's ambient occlusion — `1 + strength * (texel.r - 1)`, 1 where the material has
  // no map — as grey and **not** through the display transform, because it is data: a captured
  // byte is the occlusion times 255. What the resolve multiplies its indirect term by, and
  // nothing else (texture.md, "Occlusion").
  Occlusion = 8,
  // The ground's detail as data (ground_detail.h), on a material that carries it; black elsewhere.
  // R is the ripples' height over their amplitude and B the grain's coarse octave, each a function
  // of the point's world (x, z) alone, mapped from [-1, 1] to a byte; G is the share of the ripples
  // the pixel draws — its sand share, times the fade by the ground's slope, times the fade by its
  // footprint. What the seam tests compare against the CPU function of the same world position.
  GroundDetail = 9,
  // A test pattern in place of the scene: display.h's `display_ramp` — grey ramps from black to
  // white, across the darkest eighth, and past white — through the frame's own output encode and
  // dither, so an SDR, HDR10 or scRGB chain and the display behind it are seen with nothing
  // upstream of the encode (E39's "10-bit ramp"; renderer.md, "HDR output").
  Ramp = 10,
  // Ground sun-specular probe, linear data: R radiance luminance, G ground mask, B roughness.
  // Legacy disables R97 only, for a same-frame comparison with identical geometry and textures.
  SunSpecular = 11,
  SunSpecularLegacy = 12,
};

// The Panini projection of parameter d (docs/plan/04-renderer.md §4.6, experiment E9), as the
// resolve resamples it. A direction at azimuth `theta` from the view axis lands at image
// abscissa `x = (d + 1) * sin(theta) / (d + cos(theta))`; d = 0 is `tan(theta)`, the ordinary
// rectilinear projection, and larger d compresses the periphery instead of stretching it.
inline f32 panini_abscissa(f32 d, f32 theta) noexcept {
  return (d + 1.0f) * std::sin(theta) / (d + std::cos(theta));
}

// How much wider the rectilinear source has to be than the Panini picture it is resampled into,
// for the same horizontal field of view and no magnification anywhere. Both projections have unit
// angular scale on the view axis (d(x)/d(theta) = 1 at theta = 0), and rectilinear stretches the
// periphery harder than Panini does, so the worst case is the *centre* and the factor is simply
// the ratio of the two half-widths: `tan(theta_max) / panini_abscissa(d, theta_max)`.
inline f32 panini_oversample(f32 d, f32 half_fov_x) noexcept {
  const f32 panini = panini_abscissa(d, half_fov_x);
  return panini > 0.0f ? std::tan(half_fov_x) / panini : 1.0f;
}

// The ground's albedo when a scene says nothing about its ground: a neutral grey. Under the
// renderer's stand-in sun and sky (`renderer::frame_lighting`) a face turned straight down then
// receives about the light it did before the ground existed — 0.2 × 0.49 = 0.099 in luminance
// against the old lower endpoint's 0.15 × the sky's 0.68 = 0.102 — so a scene with no terrain
// changes the *hue* of its undersides (a neutral ground instead of a dim blue sky) far more than
// their brightness (docs/subsystems/renderer.md, "The sky above, the ground below").
inline constexpr f32 k_neutral_ground_albedo = 0.2f;

// **The resolve's split** (`ResolveParams::resolve_stop`; docs/subsystems/renderer.md, "Where the
// resolve's time goes"; roadmap R115). A measurement word, never a picture: the resolve is one
// pass, so a timer cannot divide it, and a frame drawn with the word set ends each pixel's work
// after the named stage and writes what it has. One frame per stage is then the pass's cost as a
// cumulative curve, stage on stage, in the order the shader does them. `None` is the picture, and
// it is the only value anything but a measurement sets. The word is read once per pixel and every
// test of it is uniform over the draw.
enum class ResolveStop : u32 {
  None = 0,  // everything, the water last: the picture
  // The visibility word and the pair table: the (instance, cluster) colour, empty pixels the
  // stand-in's flat sky.
  Decode = 1,
  Reconstruct = 2,  // + the triangle's corners and attributes at the pixel: the shading normal
  // + the material: its UV transform and derivatives, its textures, the normal map, the ground's
  // detail: the albedo.
  Material = 3,
  // + the BSDF: the sun, the lights and the ambient (a sky's light and its harmonics), every light
  // unshadowed, before the air.
  Lighting = 4,
  SunShadow = 5,     // + the sun's shadow query
  LightShadows = 6,  // + the lights' shadow queries
  // + the air between the eye and the surface, the exposure, and the physical sky behind an empty
  // pixel. What is left after it is the water: the open sea's plane and the water materials.
  Sky = 7,
};
inline constexpr u32 k_resolve_stops = 8;
// The stop word's counting bit (R115 stage 2; renderer.md, "Where the resolve's time goes"): with
// it, a pixel that asks the sun ray writes what the ray did instead of a colour — red the
// non-opaque candidates it met, green the masks it sampled (each clamped at 255), blue 255 where it
// reached the sun, 128 where it was blocked, 64 where the sun was not asked and 0 for an empty
// pixel — straight into the target's codes, for a capture to count. A measurement, never a picture.
inline constexpr u32 k_resolve_count_rays = 0x100u;

// Mirrors ResolveParams in visibility_resolve.slang. 752 bytes.
struct ResolveParams {
  Vec4 sky{};  // rgb shown for empty pixels, and the hemisphere ambient's upper half
  Vec4 sun{};  // xyz normalized direction towards the light, w intensity
  // rgb: the ground's albedo, linear. The hemisphere ambient's lower half is this ground lit by
  // `sun` and `sky` (brdf.slang, `brdf_ground_radiance`), so a surface turned towards the ground is
  // lit by it — a dune's slip face in shade by the sand around it. w is unused.
  Vec4 ground{k_neutral_ground_albedo, k_neutral_ground_albedo, k_neutral_ground_albedo, 0.0f};
  Vec4 camera{};              // xyz this view's eye in the frame's space (`eye`, below)
  Mat4 view_proj;             // the frame's space to clip space
  u64 visibility = 0;         // u64[width * height]
  u64 clusters = 0;           // geometry::ClusterDesc[]
  u64 mesh = 0;               // MeshDesc[] (cluster_cull.h): the positions and each mesh's grid
  u64 triangles = 0;          // u32[]: packed local indices
  u64 materials = 0;          // ResolveMaterial[]
  u64 cluster_materials = 0;  // u32[cluster_count]
  u64 attributes = 0;         // geometry::VertexAttributes[] parallel to vertices; 0 = flat shading
  u64 lights = 0;             // ResolveLight[light_count]
  u32 width = 0;
  u32 height = 0;
  u32 mode = static_cast<u32>(ResolveMode::Shaded);
  u32 light_count = 0;
  u64 instances = 0;       // InstanceDesc[] (cluster_cull.h)
  u64 visible = 0;         // u32x2[]: the cull pass's visible list; 0 reads {0, pair}
  u32 scene = k_no_scene;  // bindless slot of the top-level structure the shadow rays trace
  // k_shadow_sun | k_shadow_lights [| k_shadow_cascades [| k_shadow_hybrid]]; 0: no shadows
  u32 shadow_flags = 0;
  // How far a shadow ray leaves the surface along its geometric normal: `shadow_bias` world units
  // plus `shadow_bias_steps` (below) steps of the receiver's own 16-bit position grid, through its
  // instance's largest scale — `ray_offset` in material.slang, which the path tracer calls too.
  f32 shadow_bias = 0.0f;
  // This view's rectangle of the color target: the origin the shader takes off SV_Position, and
  // the extent of the picture. A rectilinear view's picture is exactly as big as the visibility
  // region it resolves, so the shader reads `out_width`/`out_height` **only when the view
  // resamples** and a caller that draws one rectilinear view leaves all four zero, as every caller
  // before multi-view did.
  u32 view_x = 0;
  u32 view_y = 0;
  u32 out_width = 0;
  u32 out_height = 0;
  // Panini resampling, off when `panini_x` is 0. `panini_x` is the picture's half-width in image
  // units, `source_x` the rectilinear source's (`tan` of half the horizontal field of view), and
  // the two are equal only at d = 0. The vertical scale needs no parameter: it cancels.
  f32 panini_d = 0.0f;
  f32 panini_x = 0.0f;
  f32 source_x = 0.0f;
  // 1: the pass cleared the color target to exactly `sky` before it drew, so a pixel the scene
  // does not cover already holds the value the shader would write. The shader then **discards**
  // that fragment instead of writing it, which at 11520x2160 is a 100 MB color write the frame
  // no longer makes; the picture is identical because the bytes under it already are. Zero is
  // the safe default and means "write the sky", which is what a caller that clears to something
  // else — `domain/gfx`'s resolve tests clear to black and read the sky back out of the
  // picture — needs. Whoever sets it owns the clear value beside it.
  u32 sky_is_clear = 0;
  // Steps of the receiver's own grid (`MeshDesc::quant`'s step times `InstanceDesc::scale_max`)
  // added to `shadow_bias`. The rebuilt surface is off that grid and the acceleration structures
  // hold the float positions, at most √3/2 of a step apart along any normal, so this is what keeps
  // a ray out of its own triangle; being the receiver's, it is 0.06 mm on a 4 m wall beside 7.8 cm
  // on a 5 km terrain. Zero adds nothing, which is what `domain/gfx`'s own tests draw with.
  f32 shadow_bias_steps = 0.0f;
  // One u32 per 32 x 32 tile of this view's visibility region, non-zero when the tile holds any
  // surface; 0 reads the visibility word for every pixel, as the pass always did. It is the Hi-Z
  // build's by-product (`hiz_build.slang`), so it costs nothing to produce and exists only while
  // two-pass occlusion culling is on — which is also the only time it is *valid*, because that
  // is when the last write to the visibility buffer is the pass-2 draw and the last Hi-Z build
  // follows it. A tile the mask calls empty is not read at all, and reading a 64-bit word per
  // empty pixel was the resolve's whole fixed cost.
  u64 coverage = 0;
  u32 coverage_pitch = 0;  // tiles per row: gfx::hiz_coverage_pitch(width)
  // Which of the sky's views this one is (`SkyParams::views`): how an uncovered pixel finds the
  // direction it looks along. Read only with `sky_params`; it took the pad word.
  u32 sky_view = 0;
  // The **deformed normal pool**: one octahedral `u32` per vertex of the frame's deformed-vertex
  // pool, parallel to it and written by the same pass, in exactly the packing
  // `geometry::VertexAttributes::normal_oct` uses — so the shader decodes it with the function it
  // already had. Zero, and every shading normal comes off the rest attribute stream as it always
  // has; that is what a frame with no morph channels passes, which is why every existing picture
  // is byte-identical. Read only for a pixel whose visible entry actually has a pool block, so a
  // rigid instance in a morphed scene is unaffected too (gfx.md, "What happens to the shading
  // normal").
  u64 normal_pool = 0;
  // **This view's pair-to-entry table** (`CullParams::pair_entries`). A pixel's id is the scene's
  // pair and triangle (docs/subsystems/gfx.md, "The tie rule"), and the entry the pair was drawn
  // as this frame is where a deformed instance's pool block is found, so the resolve reads this
  // only for a pixel of a deformed instance. 0 with a null `visible`, where the pair is the entry.
  u64 pair_entries = 0;
  // **The scene's pair table**: u32x2 {instance, cluster} per pair, the inverse of `pair_of`,
  // which is how a pixel's id is decoded in one load. 0 decodes through `pair_entries` and
  // `visible` instead, two dependent loads, which is what a caller without the table gets.
  u64 pairs = 0;
  // **The cascaded shadow maps** (`ShadowMapParams`), read when `shadow_flags` has
  // `k_shadow_cascades`: the sun's shadow query then filters the maps instead of tracing a ray.
  // It took the pad word that kept the block 16-byte aligned, so the size is unchanged, and it is
  // zero for every caller that does not draw maps.
  u64 shadow_maps = 0;
  // **The ground's detail** (`GroundDetailParams`, ground_detail.h), read for a material with
  // `k_material_ground_detail`: wind ripples and grain, a function of the pixel's world position
  // filtered by its footprint. Zero for every caller that does not draw it, and then no material
  // reads anything it did not read before.
  u64 ground_detail = 0;
  // **The sky** (`SkyParams`, sky.h; docs/subsystems/gfx.md, "The sky"): a physical atmosphere, a
  // sun and a moon placed by the scene's sky provider, and stars. With it an uncovered pixel draws
  // the sky along its direction, a surface takes the sun and the directional lights through the
  // air, its ambient from the sky's own hemisphere and the air between it and the eye, and the
  // whole is exposed by the frame's rule; `sky` and `sky_is_clear` are not read. Zero — every scene
  // that names no sky — reads exactly what the resolve read before. It took the last pad word, so
  // the block's size is unchanged.
  u64 sky_params = 0;
  // **The output encode's dither** (display.h, display.slang; ADR-0052): the colour target's code
  // steps, `display_steps(format)` — 255 at 8 bits, 1023 at 10 — by which the shaded pixels and the
  // sky's are dithered before the store, at the pixel's place in its view (so a surround's centre
  // view and a single view of that monitor draw the same noise). Zero is no dither: the encode
  // exactly as it was, which is what `domain/gfx`'s own tests and a data view draw with. The debug
  // and data modes (everything but Shaded, and the sky's stand-in clear) are never dithered.
  // **And the encode's codes** (2026-11-18): the word is `display_word` — those steps in its low
  // half, and in its high half the target's codes the encode rounds to itself (`display_stored`),
  // zero leaving the rounding to the store. The renderer fills both (`display_target_word`).
  u32 dither_steps = 0;
  // **The scene grid's UV frame**, millimetres from the world's origin: its corner on x and z, and
  // one over its side (the frame's UV units per millimetre, so the shader multiplies where it would
  // divide), the frame the terrain's maps are baked over (renderer.md, "The ground's tiles are
  // placed at their corners"). A `k_instance_uv_from_corner` instance — a world tile — carries UVs
  // measured from its own corner, and its material's lookup adds `terrain_uv_offset(instance,
  // ...)` (cluster_cull.h), the corner's place in this frame; nothing else reads these. They took
  // the three pad words behind `dither_steps` (2026-10-06), so the block is still 400 bytes.
  i32 terrain_uv_x0_mm = 0;
  i32 terrain_uv_z0_mm = 0;
  f32 terrain_uv_per_mm = 0.0f;
  // **The frame's origin** (`FrameEye`, cluster_cull.h; ADR-0053). Everything the resolve forms is
  // in the frame's space: a triangle is fetched into it, `camera` is this view's eye in it (zero
  // for every view the renderer draws), `view_proj` maps it to clip space, and a surface's
  // position - what a shadow ray leaves from and a light is reached from - is in it, so the
  // lights, the cascades' matrices and the frame's top-level structure are too. Zero is the
  // world's origin, which is what a test by the origin leaves it at.
  FrameEye eye;
  // **The output's display** (display.h, "HDR output"; E39): `DisplayEncoding` as a number — SDR
  // (0, the default: the encode exactly as it was), PQ into BT.2020 for an HDR10 target, or
  // scRGB's linear light for a half-float one — and paper white and the display's peak in nits,
  // which only the HDR encodings read. A new 16-byte row (2026-10-09): the block grew from 400 to
  // 416 bytes, because no pad word was left.
  u32 display_encoding = 0;
  f32 display_paper_white_nits = 0.0f;
  f32 display_peak_nits = 0.0f;
  // **The water's clock** (docs/subsystems/water.md, "The clock"): the frame's world time, game
  // seconds, reduced in double modulo `k_water_period_s`, which every wave's frequency is a whole
  // number of cycles of — so the waves are a function of the frame's time with no jump at the
  // wrap, and a replay draws the same water. Zero stands the waves still at their phase at time 0.
  // It took the block's last pad word (2026-10-17), so the size is unchanged.
  f32 water_time_s = 0.0f;
  // **The cross-fade's table** for the shadow rays (`MaskTables::fade`, renderer.md, "The
  // cross-fade"; R91): this view's, so a shadow ray keeps a fading caster's hit only where the
  // receiver's pixel's hash falls between that caster's splits — each pixel's ray meets one of the
  // two levels, as the picture does. 0 in a frame with no fade. A new 16-byte row: the block grew
  // from 416 to 432 bytes.
  u64 fade = 0;
  u64 fade_meshes = 0;  // MeshDesc[]: how a caster's entry becomes the pair the table is indexed by
  u64 hit_entries = 0;
  // **Rays near, maps far** (`k_shadow_hybrid`; renderer.md, "Rays near, maps far"): metres from
  // this view's eye within which the ray query answers, and the band past it over which the maps
  // take over. Read only with the flag; they took the pad word behind `hit_entries` (2026-10-26),
  // so the block is still 448 bytes.
  f32 shadow_ray_distance = 0.0f;
  f32 shadow_ray_band = 0.0f;
  // **The opaque shadow proxy** (renderer.md, "The opaque shadow proxy"; R109): one byte per
  // cluster, four to a u32, of the alpha coverage `alpha_coverage.slang` baked for every
  // alpha-tested cluster when the scene was made (0 for every other), `shadow_coverage_count`
  // clusters of it, and the byte (1–255) at or above which a masked candidate of a shadow ray is
  // solid without its mask lookup. Read only with `k_shadow_alpha_masks`; 0 is none, and the rays
  // test every mask exactly as before. A new 16-byte row: the block grew from 448 to 464 bytes.
  u64 shadow_coverage = 0;
  u32 shadow_coverage_count = 0;
  u32 shadow_opaque_coverage = 0;
  // **The open sea** (docs/subsystems/water.md, "To the horizon"; roadmap S93): the instance of the
  // scene's open water body and the index of its water material, or `k_no_water_open`. Read only
  // by the resolve's water modules (the plain ones declare the block without this row, so they are
  // the bytes they were): a shaded pixel whose ray meets the plane at that instance's level before
  // its surface — or that has no surface and looks down — is that body's water, shaded by the
  // branch at the plane's point. A new 16-byte row: the block grew from 464 to 480 bytes.
  u32 water_open_instance = 0xffffffffu;
  u32 water_open_material = 0;
  // **The resolve's split** (`ResolveStop`, above; R115): 0 draws the picture, and anything else is
  // a measurement. Every module declares it (the plain ones pad the open sea's two words in front
  // of it). It took the row's first pad word, so the block is still 480 bytes. Above
  // `k_resolve_sweep_shift` it carries R316's run-time word, which only a pipeline made with
  // `k_resolve_diagnose_sweep` reads (the stop and the counting bit are read masked).
  u32 resolve_stop = 0;
  // **A light too faint to test** (renderer.md, "A light too faint to test"; R115, after Ward's
  // adaptive shadow testing, 1991): with the lights' shadows traced, a light whose unshadowed
  // contribution to the pixel is at most this fraction of the pixel's luminance from the sun, the
  // ambient and the emission is added at the visibility the pixel's own sun ray found, and no ray
  // is traced for it. 0 traces every light, which is what a block a caller fills itself gets; the
  // renderer sets `renderer.shadow.light_tolerance` (2^-12). It took the row's last pad word, so
  // the block is still 480 bytes.
  f32 light_tolerance = 0.0f;
  // **A shading rate by region** (renderer.md, "A shading rate by region"; R126): the sun's ray
  // once per 2x2 block of this view's visibility region outside the full-rate columns
  // [`half_x0`, `half_x1`), where the block's four pixels share one pair. `half_sun` is the half
  // pass's answer per block (`k_half_sun_not_taken`, or the pair << 1 | blocked), written by
  // resolve_half_sun.slang from this same block and read by the resolve's sun query; 0 is none —
  // every pixel traces its own ray, as the resolve always did, and the two words are not read. Only
  // the ray-traced modules read the row. A new 16-byte row: the block grew from 480 to 496 bytes.
  // Under the sun pass (R283, `k_resolve_diagnose_sun_pass`) the view's blocks are followed by the
  // pass's mask, a bit a pixel (`sun_pass_words_per_row`), `half_rate_blocks` words in (R288): the
  // half pass keeps its columns beside it, and a view it leaves at full rate names [0, width).
  // Under the water's reflection pass (R380, `k_spec_water_reflect_pass`) the mask's words are
  // there whether or not the sun pass runs, and two planes of three f32 a pixel follow them
  // (`water_reflect_plane_words`); a view neither of the other two passes takes names [0, width).
  u64 half_sun = 0;
  u32 half_x0 = 0;
  u32 half_x1 = 0;
  // **Indirect light: the world-space cache** (gi_cache.h; renderer.md, "Indirect light: the
  // world-space cache"; R69 stage 1): the cache's cells (`GiCell[gi_count]`, `gi_count` a power of
  // two), its flags (`k_gi_read`: the resolve's ambient reads it; `k_gi_reset`: the fold clears
  // it), the frame's index for the stamps and the sample pass's rotation, the sample pass's pixel
  // stride, and the level rule's metres of cell per metre of distance. `gi_cells` 0 is no cache:
  // the ambient is the harmonics, to the bit, as before. Two new 16-byte rows: the block grew from
  // 496 to 528 bytes.
  u64 gi_cells = 0;
  u32 gi_flags = 0;
  u32 gi_frame = 0;
  u32 gi_count = 0;
  u32 gi_stride = 0;
  f32 gi_cell_scale = 0.0f;
  // Stage 2: the frame's ray budget over every view (`renderer.gi.rays_per_frame`); the sample
  // pass's young candidates take rays only while the frame's claims are under it.
  u32 gi_rays = 0;
  // **The wet band** (docs/subsystems/water.md, "The shore"; roadmap S97): the scene's water
  // bodies' `WaterShore` records and their count; 0 and 0 for none. Read only by the resolve's
  // water modules, which alone declare the row (a module reads the block through an address, so the
  // plain ones, whose declaration ends before it, are the bytes they were). A new 16-byte row: the
  // block grew from 528 to 544 bytes, after R69's two.
  u64 water_shores = 0;
  u32 water_shore_count = 0;
  // The tide's phase (S94; water.md, "The shore"): the frame's world time over the M2 period
  // (`gfx::k_water_m2_period_s`), its fraction in [0, 1), computed in double on the CPU, since the
  // water's clock wraps every 1,024 s. An open body with a `tide_m` stands at sin(2 pi phase) of
  // it.
  f32 water_tide_phase = 0.0f;
  // **The sun's casters solid by region and by distance** (`k_shadow_sun_solid_far`/`_sides`,
  // above; renderer.md, "The sun's masks by region and by distance"; R139): the receiver's
  // distance from this view's eye, metres, at or past which the sun's ray takes every caster as
  // opaque — anywhere in the view under `_far`, and in the side columns, outside [`sun_solid_x0`,
  // `sun_solid_x1`) of this view's visibility region, under `_sides` (0 there is solid outright).
  // Read only while the bits are set, so a block a caller fills itself is the bytes it was. A new
  // 16-byte row that every module declares (the plain ones pad the wet band's row in front of it):
  // the block grew from 544 to 560 bytes.
  f32 sun_solid_distance = 0.0f;
  f32 sun_solid_side_distance = 0.0f;
  u32 sun_solid_x0 = 0;
  u32 sun_solid_x1 = 0;
  // **The cache's samples round the eye** (gi_cache.h, `gi_shell_base`; renderer.md, "Indirect
  // light", "Stage 4"; R69 stage 4): the sample pass's directions over the sphere from this view's
  // eye, a frame (`renderer.gi.shell_rays`), the columns of their stratified grid
  // (`gfx::gi_shell_columns`), and the rays every view's shell takes out of the young half of
  // `gi_rays` (`gfx::gi_shell_ray_cost` summed over the views), which the young candidates' claims
  // then stop short of. 0 directions is no shell sample, and the pass is the one it was. Read only
  // by the sample pass. A new 16-byte row: the block grew from 560 to 576 bytes. Its last word
  // (stage 8, `gfx::gi_shell_word`; it was padding): the metres the eye's rays stop at and the
  // frames between a whole cell's samples.
  u32 gi_shell_rays = 0;
  u32 gi_shell_columns = 0;
  u32 gi_shell_cost = 0;
  u32 gi_shell_word = 0;
  // **The crowns' priors** (crown_prior.h; renderer.md, "Indirect light", "Stage 7"; R69 stage 7):
  // the table of `CrownPriorDesc` records, one a mesh of the scene, with their grids behind it,
  // and the meshes it covers; 0 and 0 for none, and foliage is then read as everything else is.
  // Read by the resolve's ambient, the reflections' and the cache's sample pass. A new 16-byte
  // row: the block grew from 576 to 592 bytes.
  u64 gi_crowns = 0;
  u32 gi_crown_count = 0;
  // **The white water's tier** (W139; water.md, "Shading"; docs/experiments/white-water.md):
  // `renderer.water.white_tier`, 0 the low tier's white (the Froude rule and W130's broken rule), 1
  // the top tier's (white where the air goes in, lit as a layer of bubbly water). Read only by the
  // resolve's water modules. It took the row's pad word, so the block's size is unchanged.
  u32 water_white_tier = 0;
  // **The imported streams** (roadmap G2; gfx.md, "The author's tangent frame"):
  // `geometry::VertexExtra[]` parallel to `attributes` — the asset's tangent, second UV set and
  // colour — or 0 when no mesh of the scene carries one, and the resolve then reads exactly what it
  // read. A new 16-byte row: the block grew from 592 to 608 bytes.
  u64 extra = 0;
  // How many vertices `extra` covers: the scene's own, so a terrain ring's slot vertices past them
  // read the record's defaults rather than past the buffer.
  u32 extra_vertices = 0;
  // **Lights by reach** (light_grid.h; renderer.md, "Lights by reach"; R87): bytes from `lights` to
  // the frame's `LightGrid` and its cells, which the caller writes behind the array, or 0 for none,
  // and every pixel then walks all `light_count` lights as it always did. The same picture either
  // way. It took the row's pad word, so the block's size is unchanged.
  u32 light_grid = 0;
  // **A cap on the lights' shadow rays** (renderer.md, "A cap on the shadow rays a pixel traces";
  // R213): with the lights' shadows traced, a pixel reached by more than `light_cap_rays & 0xff`
  // lights ranks them by their unshadowed irradiance there (ties to the lower index), traces them
  // in that order, and stops at that many rays or as soon as the irradiance of the lights it has
  // not traced is at most `light_cap_share` of what the traced lights were found to deliver; the
  // rest are added at the fill `(light_cap_rays >> 8) & 3` names (`k_light_cap_fill_*`). A pixel
  // that stops at the cap with its bound unmet adds one to the u32 at `light_cap_count` (0: not
  // counted). `light_cap_rays` 0 traces every light, the picture R87 drew. A new 16-byte row: the
  // block grew from 608 to 624 bytes. **Its upper half is R347's** (`k_hit_lamps_*`, below): the
  // first light a traced hit reads, whether its lamps are shadowed, and the frame's seed; read only
  // by a pipeline made with `k_resolve_diagnose_hit_lamps`, and the cap reads the low half masked.
  u64 light_cap_count = 0;
  u32 light_cap_rays = 0;
  f32 light_cap_share = 0.0f;
  // **A reflection's far field** (`k_shadow_surface_far`, above; R260): the far field's slot and
  // its sun bit (`k_far_word_*`); the eye's shell's radius, metres, past which along a reflection's
  // ray the far field answers (the frame's own shell, so the two fields meet with no gap); how far
  // along the ray from its pane the far field is traced at most; and the least distance from the
  // pane at which it may answer, so a pane far from the eye never meets the coarse copy of its own
  // facade. Read only with the bit. A new 16-byte row: the block grew from 624 to 640 bytes.
  u32 far_word = 0;
  f32 far_from_m = 0.0f;
  f32 far_reach_m = 0.0f;
  f32 far_self_m = 0.0f;
  // **The sun's contact shadow in the grass** (G249 candidate c; docs/experiments/
  // grass-shadows-g249.md): from a field-kind pixel (the caster policy's `{false, 1, true}`) or a
  // terrain layer's within `sward_contact_reach_m` of the eye, `sward_contact_steps` samples over
  // `sward_contact_m` towards the sun through this view's visibility buffer, and a sample behind a
  // field-kind surface by at most `sward_contact_thickness_m` takes the sun away. `sward_contact_m`
  // 0, the default, asks nothing. A new 16-byte row: the block grew from 640 to 656 bytes.
  f32 sward_contact_m = 0.0f;
  u32 sward_contact_steps = 0;
  f32 sward_contact_thickness_m = 0.0f;
  f32 sward_contact_reach_m = 0.0f;
  // **The canopy's own attenuation** (G250; canopy.h; docs/experiments/grass-shadows-g249.md, "12.
  // The canopy's own attenuation (G250)"): a field-kind pixel whose mesh carries a motion contract
  // takes the sun times the gap law for the leaf area above it, its share of the canopy from its
  // height in its blade (the motion record's arc fraction) and its patch's density share.
  // `sward_motion`: the scene's motion vertex stream (`GpuScene::flora_motion_address`, u32 a
  // scene-wide vertex), 0 for none; `canopy_lai_over_d`: Omega L / D(chi), 0, the default, is off
  // and multiplies nothing; `sward_motion_vertices`: how many records the stream holds, past which
  // a vertex reads as no contract (a vertex the load did not upload, never past the buffer). Chi is
  // `k_canopy_chi` on both sides (canopy.h, canopy.slang). A new 16-byte row at 656, laid before
  // R273's (batch 98's join) so that R273's row, which only the water modules declare, stays the
  // block's last: the block grew from 672 to 688 bytes.
  u64 sward_motion = 0;
  f32 canopy_lai_over_d = 0.0f;
  u32 sward_motion_vertices = 0;
  // **The sward vertex's own shade** (G245; sward_shade.h; docs/experiments/grass-kinds.md, "The
  // vertex's own shade"): `sward_shade`, the scene's section 41 records (`GpuScene::sward_shade`),
  // a u32 a vertex as the clusters name it (scene-wide, or its page pool's when the scene streams:
  // G313), 0 for none; `sward_shade_vertices`, how many, past which a vertex is neutral. Read by
  // every resolve module, and only by a pipeline made with `k_spec_sward_shade`, or with
  // `k_spec_sward_card_law`, which tells a card by them (G305). A new 16-byte row at 672, laid
  // before R273's as G250's is, so that the rows only the water modules declare stay the block's
  // last: the block grew from 704 to 720 bytes.
  u64 sward_shade = 0;
  u32 sward_shade_vertices = 0;
  // **The frame's point of the sun's and the moon's disc** (R455; sun_disc.h, `pack_sun_disc`), the
  // row's pad word until then: 0, the default, is the disc's middle. Read only by a pipeline made
  // with `k_spec_sun_disc`.
  u32 sun_disc_word = 0;
  // **Where this view's glossy block is** (R456; glossy_reflect.h; renderer.md, "Glossy reflections
  // between a mirror and a matte"): bytes from `lights` to the view's `gfx::GlossyFrame`, and 0,
  // the default, for none. Read only by a pipeline made with `k_spec_scene_glossy`. The other three
  // words are pad. A new 16-byte row at 688, which every module declares, so it is laid before
  // R273's as G245's is: the block grew from 720 to 736 bytes.
  u32 glossy_frame = 0;
  u32 glossy_pad0 = 0;
  u32 glossy_pad1 = 0;
  u32 glossy_pad2 = 0;
  // **Each mesh's own canopy, less the blades it draws where they cast** (G304; canopy.h,
  // `CanopyArea`; docs/experiments/grass-shadows-g249.md, "What the mend took"): `canopy_areas`, a
  // `CanopyArea` a mesh, 0 for none; `canopy_area_count`, the meshes it covers, past which a mesh
  // states none; `canopy_caster_m`, the radius inside which this frame's sun rays meet the drawn
  // blades (`TlasReferenceParams::field_caster_m`), 0 where no ray does (a rasterized picture's
  // chain leaves them out). All zero, the default, is G250's law as it was. A new 16-byte row at
  // 704, after R456's and before R273's for the reason G250's is: the block grew from 736 to 752
  // bytes.
  u64 canopy_areas = 0;
  u32 canopy_area_count = 0;
  f32 canopy_caster_m = 0.0f;
  // **Thin live water on the ground** (R273; water-shading.md, "Thin live water on the ground"):
  // this frame's copy of the scene's live bodies' `WaterLiveGrid` records (water_live_grid.h, its
  // last words the body's instance, its water material and the scene's terrain mesh) and their
  // count; 0 and 0 for none. Read only by the resolve's water modules under the diagnose word's
  // `k_resolve_diagnose_water_live`, and by the classify pass. A new 16-byte row: the block grew
  // from 656 to 672 bytes, and the row sits at 720 since G250's, G245's, R456's and G304's.
  // `water_live_flags` (the row's last word, its pad until 2026-12-16): `k_water_live_relief` where
  // the scene's terrain layers carry a relief (R273, behind `renderer.water.live_relief_mm`, off),
  // so a ground pixel's film takes its knee there; 0 reads no layer.
  u64 water_live = 0;
  u32 water_live_count = 0;
  u32 water_live_flags = 0;
  // **The eye under a body's surface** (W370; water.md, "An eye under the water";
  // renderer/water_eye.h): `k_eye_water_*` from the host's answer at the eye, and the body's level
  // less the eye's height, metres (above the eye positive). 0 is the eye dry, and the resolve draws
  // what it drew. Read only by the resolve's water modules, which alone declare the row, after
  // R273's. The third word is pad. A new 16-byte row: the block grew from 688 to 704 bytes.
  // The flags' word is full: bit 0 `k_eye_water_in`, bit 1 `k_eye_water_open`, and bits 2 to 31
  // (`k_eye_water_instance_shift`) the body's scene instance plus one, 0 where none is named, whose
  // optics water_eye.slang reads. Thirty bits name instances 0 to 1,073,741,822; past that the host
  // leaves them 0 (`eye_water_resolve`) and the frame is the one with the medium's switch off. A
  // loaded scene stays far under it: it holds at most 2^24 (instance, cluster) pairs.
  u32 eye_water_flags = 0;
  f32 eye_water_depth_m = 0.0f;
  u32 eye_water_pad0 = 0;
  // **The scene's own ground, for the traced refraction** (W369; water.md, "What is under the
  // water"): the scene's terrain mesh plus one, as `water_ground_word` makes it, and 0 for a scene
  // with no terrain. Plus one so that the zeros of a block nobody filled say "no ground", since
  // mesh 0 is a mesh like any other. `water_refract.slang` reads it to tell a refraction ray's hit
  // on the ground from a thing standing in the water, in every scene: a body with no shore record
  // and no live grid included, where nothing else names the terrain's mesh. Read only by the traced
  // water modules where `k_spec_water_refract_objects` is set, and by every water module where
  // `k_spec_water_underwater` is, to light the bed as a bed (water_eye.slang). The row's last word,
  // its pad until 2026-12-20; the block stayed the 704 bytes it was then.
  u32 water_ground_mesh = 0;
};
// `ResolveParams::water_ground_mesh` for a scene whose terrain mesh is `terrain_mesh`
// (`0xffffffff`: none): the mesh plus one, 0 for none.
inline constexpr u32 water_ground_word(u32 terrain_mesh) noexcept {
  return terrain_mesh == 0xffffffffu ? 0u : terrain_mesh + 1u;
}
inline constexpr u32 k_water_live_relief = 1u;
// `ResolveParams::eye_water_flags`: the eye stands in a body's water; that body is the open sea.
// With the first and not the second, the open sea's plane is never drawn (W370).
inline constexpr u32 k_eye_water_in = 1u;
inline constexpr u32 k_eye_water_open = 2u;
// Bits 2 to 31, the rest of the word: the body's scene instance plus one, 0 for a body the host did
// not name or whose instance is past 1,073,741,822, the last the thirty bits hold (the eye's medium
// is then not drawn; the open sea's rule above still holds). No bit of the word is left.
inline constexpr u32 k_eye_water_instance_shift = 2u;
// The most `ResolveParams::light_cap_rays` can name: the resolve's ranking is this many registers.
inline constexpr u32 k_max_light_cap_rays = 8;
// What the lights past the cap are added at (`ResolveParams::light_cap_rays` bits 8 and 9): the
// traced lights' visibility weighted by their irradiance (Ward's estimate from the pixel's own
// tests), unshadowed, or not at all. Each moves the pixel by at most the untraced lights' light.
inline constexpr u32 k_light_cap_fill_estimate = 0;
inline constexpr u32 k_light_cap_fill_unshadowed = 1;
inline constexpr u32 k_light_cap_fill_dark = 2;
inline constexpr u32 k_light_cap_fill_shift = 8;
// `ResolveParams::water_open_instance` when the scene has no open water.
inline constexpr u32 k_no_water_open = 0xffffffffu;
// The water's period, seconds (`ResolveParams::water_time_s`): long enough that no repeat is seen,
// short enough that a float holds a millisecond of it.
inline constexpr f64 k_water_period_s = 1024.0;
// The frame's world time as the water's clock.
inline f32 water_clock(f64 time_s) noexcept {
  const f64 t = std::fmod(time_s, k_water_period_s);
  return static_cast<f32>(t < 0.0 ? t + k_water_period_s : t);
}
static_assert(sizeof(ResolveParams) == 752);
static_assert(sizeof(ResolveParams) % 16 == 0, "the block is read as float4 rows on the GPU");
// R347's run-time word in `ResolveParams::light_cap_rays`' upper half (renderer.md, "What a traced
// hit is lit by"): bits 16 to 23 the first light of the array a hit reads (behind the stand-in's
// two orbiting point lights or a sky's moon: no hit was ever lit by them, and the row adds the
// scene's fires and lamps alone), bit 24 set while the hits are lit, bit 25 set when a hit traces
// one shadow ray toward one lamp, bits 26 to 31 the frame's index modulo 64, which seeds the lamp's
// choice with the params' own clocks (`water_time_s`, `gi_frame`). Zero where the pipeline lacks
// `k_resolve_diagnose_hit_lamps` or the tunable is off, and a hit then adds no lamp.
inline constexpr u32 k_hit_lamps_first_shift = 16u;
inline constexpr u32 k_hit_lamps_first_mask = 255u;
inline constexpr u32 k_hit_lamps_on = 1u << 24u;
inline constexpr u32 k_hit_lamps_shadowed = 1u << 25u;
inline constexpr u32 k_hit_lamps_frame_shift = 26u;
constexpr u32 hit_lamps_word(u32 first_light, bool shadowed, u64 frame_index) noexcept {
  return ((first_light & k_hit_lamps_first_mask) << k_hit_lamps_first_shift) | k_hit_lamps_on |
         (shadowed ? k_hit_lamps_shadowed : 0u) |
         (static_cast<u32>(frame_index & 63u) << k_hit_lamps_frame_shift);
}

// ---- the sun's masks by region and by distance (renderer.md; R139) -----------------------------
//
// A leaf's shadow is a pattern of sunflecks whose finest feature is the sun's penumbra: a caster h
// metres above its receiver blurs an edge over h times the sun's angular diameter (the solar disc,
// 9.3 mrad; Smith, Knapp and Reiners 1989), so under a crown ten metres up no sunfleck is sharper
// than 9 cm. A pixel at distance d from the eye covers d / proj_scale metres across, proj_scale
// the view's pixels per radian at its centre. Where the pixel is wider than `factor` penumbrae the
// pattern is finer than the picture can show, and the sun's ray may take its casters as opaque.

// The sun's angular diameter, radians: 0.533 degrees at the mean Earth-Sun distance (the solar
// radius 6.957e8 m over 1 au, 1.496e11 m, twice; IAU 2015 nominal values).
inline constexpr f32 k_sun_angular_diameter = 9.301e-3f;

// The receiver distance, metres, past which a pixel is `factor` sun penumbrae under a canopy
// `canopy_height_m` above it: factor * canopy_height_m * k_sun_angular_diameter * proj_scale.
// 0 for a factor or a height of 0 or less, which callers read as the rule switched off.
inline f32 sun_solid_distance(f32 factor, f32 canopy_height_m, f32 proj_scale) noexcept {
  if (!(factor > 0.0f) || !(canopy_height_m > 0.0f) || !(proj_scale > 0.0f)) return 0.0f;
  return factor * canopy_height_m * k_sun_angular_diameter * proj_scale;
}

// ---- a shading rate by region (renderer.md, "A shading rate by region"; R126) -------------------
//
// The half pass (resolve_half_sun.slang) asks the sun's ray once per 2x2 block of a view's
// visibility region in the half-rate columns, and only where the block's four pixels hold one pair
// — one (instance, cluster), so one material, since a pair's material is its cluster's index plus
// its instance's base; the resolve's sun query then takes the block's answer for a pixel of that
// pair instead of tracing. A silhouette, a mask's edge and a material's boundary are a second pair
// in the block, so they stay per pixel by construction. A shading rule that changes the picture in
// the regions it names — never an upscaler, and no image of the whole picture at a lower size.

// What the half pass writes for a block it did not take (`ResolveParams::half_sun`).
inline constexpr u32 k_half_sun_not_taken = 0xffffffffu;
// The half pass's workgroup: 8 x 8 blocks, a thread a block.
inline constexpr u32 k_half_sun_workgroup = 8;
// Above this width over height a frame is a surround, and its sides go to half rate by default.

// **The sun pass and the resolve's diagnostic mask** (R283; docs/experiments/resolve-in-passes.md):
// one specialization constant of the resolve's family. Bits 1, 2 and 4 are a measurement's
// (`renderer.resolve.diagnose`; a wrong picture by design): the sun's shadow rays, the lights' and
// every reflection, refraction and through ray taken out at the driver's compile, so its register
// count says what each consumer holds. Bit 8 is the sun pass (`renderer.shadow.sun_pass`): the
// resolve reads the pixel's own sun answer from the pass's mask (`ResolveParams::half_sun`, a bit a
// pixel in rows of `sun_pass_words_per_row` words) instead of tracing it. Bit 16 is set on the sun
// pass's own pipeline where the resolve shades water by the water's model: the pass skips water.
inline constexpr u32 k_spec_resolve_diagnose = 283u;
inline constexpr u32 k_resolve_diagnose_sun = 1u;
inline constexpr u32 k_resolve_diagnose_lights = 2u;
inline constexpr u32 k_resolve_diagnose_hits = 4u;
inline constexpr u32 k_resolve_diagnose_sun_pass = 8u;
inline constexpr u32 k_resolve_diagnose_pass_water = 16u;
// R287's rungs (docs/experiments/resolve-in-passes.md, "What holds the state"), measurement bits as
// the first three are: the material's layers out (no map, no layered ground, no ground detail, no
// projection), the lights loop's shading out, the water tier out (no water pixel, open sea or wet
// ground).
inline constexpr u32 k_resolve_diagnose_layers = 32u;
inline constexpr u32 k_resolve_diagnose_lights_loop = 64u;
inline constexpr u32 k_resolve_diagnose_water = 128u;
// R316's terms (docs/experiments/resolve-in-passes.md, "Each term timed out"), measurement bits
// as R287's: the layered ground alone (the root's own maps kept), foliage's optics, the bounce's
// read (the stand-in's hemisphere), the sky's terms in the main path.
inline constexpr u32 k_resolve_diagnose_ground = 8192u;
inline constexpr u32 k_resolve_diagnose_foliage = 16384u;
inline constexpr u32 k_resolve_diagnose_bounce = 32768u;
inline constexpr u32 k_resolve_diagnose_sky = 65536u;
// R319's split of the water tier (docs/experiments/resolve-in-passes.md, "The water tier split"),
// measurement bits as R316's; the three together draw the tier's own word's picture: the water's
// own pixels (a water material drawn as the plain modules draw it, and the open sea's test made
// but its pixel never shaded), the wet ground on a pixel that is not water, and the open sea's test
// on every pixel that is not water (in front of a surface, and on an empty pixel looking down).
inline constexpr u32 k_resolve_diagnose_water_pixels = 131072u;
inline constexpr u32 k_resolve_diagnose_wet = 262144u;
inline constexpr u32 k_resolve_diagnose_open_sea = 524288u;
// R325's split of the water's own reflection (docs/experiments/resolve-in-passes.md, "The water's
// own rays"), measurement bits as R319's, on a water pixel only (never the wet ground's film): the
// reflection's ray not traced, the sky standing where it would have met something; and the ray
// traced with what it met drawn as a constant grey, so its shading, its sun ray and its air are
// out.
inline constexpr u32 k_resolve_diagnose_water_reflect = 1048576u;
inline constexpr u32 k_resolve_diagnose_water_reflect_shade = 2097152u;
// R329's two halves of R325's shortcut (docs/experiments/resolve-in-passes.md, "The reflected
// hit's two halves"), measurement bits as R325's, on a water pixel's own reflected hit only: the
// hit's ambient the sky's harmonics alone (no bounce's cache, no crown's prior), and a ground hit's
// root material at the mesh's UV (no layers' blend, no shore's wet band). Bits 27 and 28 of this
// word, which the sweep's run-time word carries at 3 and 4 (`resolve_sweep_pack`).
inline constexpr u32 k_resolve_diagnose_water_reflect_ambient = 134217728u;
inline constexpr u32 k_resolve_diagnose_water_reflect_root = 268435456u;
// R330's count (resolve-in-passes.md, "The wet ground counted"), bit 29, a measurement bit of the
// pipeline's word that the sweep never carries, and the one measurement bit the word keeps where
// the resolve does not trace (`resolve_diagnose_word`): every pixel a water module shades writes
// what the wet ground's walk did there in place of a colour, for a capture to count. The codes, 0
// to 255 written straight into the target: red 128 where the pixel lies inside some shore record's
// box (a body's, or a channel stretch's square) plus the boxes it lies in up to 127; green 128
// where a record reaches it (a wetness, a film, foam or a sheet above zero) plus the swashes it
// asked up to 127; blue 1 for a ground pixel the walk asked plus the banks' tree records it tested
// up to 254. A pixel the walk did not ask as ground (water, sky, the open sea, a plant) is black.
inline constexpr u32 k_resolve_diagnose_wet_count = 536870912u;
inline constexpr u32 k_wet_count_inside = 128u;
inline constexpr u32 k_wet_count_reached = 128u;
inline constexpr u32 k_wet_count_ground = 1u;
inline constexpr u32 k_resolve_diagnose_measure =  // the measurement's bits
    7u | 32u | 64u | 128u | k_resolve_diagnose_ground | k_resolve_diagnose_foliage |
    k_resolve_diagnose_bounce | k_resolve_diagnose_sky | k_resolve_diagnose_water_pixels |
    k_resolve_diagnose_wet | k_resolve_diagnose_open_sea | k_resolve_diagnose_water_reflect |
    k_resolve_diagnose_water_reflect_shade | k_resolve_diagnose_water_reflect_ambient |
    k_resolve_diagnose_water_reflect_root | k_resolve_diagnose_wet_count;
// R316: **the measurement form**. A resolve pipeline made with this bit takes out, at run time,
// the measurement bits the frame's `ResolveParams::resolve_stop` carries above
// `k_resolve_sweep_shift` (`renderer.resolve.sweep`), so one load times every term against the
// word 0 under one program's registers. Without it the resolve reads none of those bits. R325
// moved the word down from bit 12 to bit 10 for its two bits, which bit 21 lands on bit 31.
inline constexpr u32 k_resolve_diagnose_sweep = 4096u;
inline constexpr u32 k_resolve_sweep_shift = 10u;
// R329: the run-time word had no bit left above bit 10 for R329's two (bit 21 lands on 31), so
// they ride it at bits 3 and 4, which no measurement bit holds (the sun pass's and its water bit,
// pipeline bits the sweep never carries), and the resolve moves them back up on reading
// (visibility_resolve.slang, `fs_resolve`).
inline constexpr u32 k_resolve_sweep_packed =
    k_resolve_diagnose_water_reflect_ambient | k_resolve_diagnose_water_reflect_root;
inline constexpr u32 k_resolve_sweep_pack_shift = 24u;
inline constexpr u32 k_resolve_sweep_carried =  // the measurement bits a sweep's word carries
    k_resolve_diagnose_measure & ~k_resolve_diagnose_wet_count;
constexpr u32 resolve_sweep_pack(u32 term) noexcept {
  return (term & ~k_resolve_sweep_packed) |
         ((term & k_resolve_sweep_packed) >> k_resolve_sweep_pack_shift);
}
static_assert(((k_resolve_sweep_packed >> k_resolve_sweep_pack_shift) &
               k_resolve_diagnose_measure) == 0u,
              "R329's two bits land where no measurement bit is");
static_assert((resolve_sweep_pack(k_resolve_sweep_carried) << k_resolve_sweep_shift) >>
                      k_resolve_sweep_shift ==
                  resolve_sweep_pack(k_resolve_sweep_carried),
              "the sweep's word fits above the stop word");
static_assert((k_resolve_diagnose_measure & k_resolve_diagnose_sweep) == 0u);
// **R325's shortcut** (`renderer.water.reflect_lite`, off; water_reflect.slang): bit 22 of this
// word, set where the resolve traces shadows, read by every ray-traced water module on the
// picture's path: a water pixel's reflected hit is shaded by fewer terms (the hemisphere's
// harmonics without the bounce's cache or a crown's prior, the ground's root material without the
// layers' blend or the shore's wet band). A wrong picture, the owner's to judge. A bit of the
// pipeline's key and not of the run-time word, so that with it off the driver folds its branches
// away and the pipeline is the one the tree compiles without it (resolve-in-passes.md, "The water's
// own rays"); on, it is a second pipeline from the same SPIR-V. Neither a measurement bit nor the
// sweep's: `renderer.resolve.diagnose` cannot set it.
// **R329: a half each.** Bit 22 is now the ambient half alone and bit 26 the root material half
// (`renderer.water.reflect_lite` `ambient` and `root`); R325's whole shortcut (`true`) sets both,
// and `k_resolve_diagnose_water_reflect_lite` names the two.
inline constexpr u32 k_resolve_diagnose_water_reflect_lite_ambient = 4194304u;
inline constexpr u32 k_resolve_diagnose_water_reflect_lite_root = 67108864u;
inline constexpr u32 k_resolve_diagnose_water_reflect_lite =
    k_resolve_diagnose_water_reflect_lite_ambient | k_resolve_diagnose_water_reflect_lite_root;
static_assert((k_resolve_diagnose_water_reflect_lite &
               (k_resolve_diagnose_measure | k_resolve_diagnose_sweep |
                k_resolve_diagnose_sun_pass | k_resolve_diagnose_pass_water | (15u << 8u))) == 0u);
// **R273's switch** (water-shading.md, "Thin live water on the ground"): bit 23 of this word, set
// on every resolve pipeline of a scene with a live body (`GpuScene::water_live_count`), read by the
// water modules: a ground pixel inside a live body's rectangle reads the state's depth, and a live
// body's own pixel takes its depth from the state. A bit of the pipeline's key, so that a scene
// with no live body compiles the pipelines it compiled before, the reading folded away by the
// driver; not a measurement bit, and neither the sweep's nor `renderer.resolve.diagnose`'s to set.
inline constexpr u32 k_resolve_diagnose_water_live = 8388608u;
static_assert((k_resolve_diagnose_water_live &
               (k_resolve_diagnose_measure | k_resolve_diagnose_sweep |
                k_resolve_diagnose_sun_pass | k_resolve_diagnose_pass_water |
                k_resolve_diagnose_water_reflect_lite | (15u << 8u))) == 0u);
// **R347: the lamps at a traced hit** (`renderer.lights.hits`, off; hit_shade.slang's `hit_lamps`;
// renderer.md, "What a traced hit is lit by"): bit 24 of this word, set where the resolve traces
// shadows, does not draw direct, and the scene's file names a fire or a lamp
// (`hit_lamps_compiled`), and read by the resolve's reflected hits and by the bounce's sample pass
// (whose pipeline takes this bit alone of the word): each hit walks the light grid at its own point
// and adds the lamps' direct light through `light_sample`. A bit of the pipeline's key, so off is
// the pipeline the tree compiles without it, and the run-time half (unshadowed or shadowed, the
// first light the hits read) rides `ResolveParams::light_cap_rays`' upper half
// (`k_hit_lamps_*`). Neither a measurement bit nor the sweep's.
inline constexpr u32 k_resolve_diagnose_hit_lamps = 16777216u;
static_assert((k_resolve_diagnose_hit_lamps &
               (k_resolve_diagnose_measure | k_resolve_diagnose_sweep |
                k_resolve_diagnose_sun_pass | k_resolve_diagnose_pass_water | (15u << 8u) |
                k_resolve_diagnose_water_reflect_lite | 8388608u)) == 0u,
              "R347's bit is its own: not R325's 22, not R273's 23");
// **R389: the lamps' photometric webs** (renderer.md, "A lamp's photometric web"): bit 25 of this
// word, set where the scene's file names a lamp with a profile (a prop's included) and its lights
// are not put out (`scene_light_bits`), whatever the shadows. It carries the fact into the
// pipeline's key — so the early compile predicts it from the file as it predicts R347's — and
// `resolve_diagnosed` turns it into `k_spec_scene_webs` for material.slang, which every reader of a
// light includes; no shader reads the bit in this word. Neither a measurement bit nor the sweep's.
inline constexpr u32 k_resolve_diagnose_webs = 33554432u;
static_assert((k_resolve_diagnose_webs &
               (k_resolve_diagnose_measure | k_resolve_diagnose_sweep |
                k_resolve_diagnose_sun_pass | k_resolve_diagnose_pass_water | (15u << 8u) |
                k_resolve_diagnose_water_reflect_lite | 8388608u | k_resolve_diagnose_hit_lamps)) ==
                  0u,
              "R389's bit is its own");
// **R384: the layered ground by its parts** (docs/experiments/resolve-build-up-ladder.md, "The
// layered ground by its parts"): a measurement (a wrong picture by design, set by
// `renderer.resolve.diagnose` where the resolve traces shadows) read only by the measurement module
// `visibility_resolve_rt_terrain_stochastic_parts` (terrain_material.slang, TERRAIN_PARTS_OUT),
// which a flight draws in its variant's place through a `--shaders` manifest: every module the
// engine draws is compiled without it. Bit 30 asks for the ground's parts, and a code in bits 17
// to 19 says which one a flight folds out: the mask's slots but the first (and W68's layers past
// the first), every map read of a layer (each at its means), the side planes of a layer's
// projection (the top plane alone), a stochastic layer's lattice tiles but the first, the
// projection and the tiles, or all four. The code rides the water's three measurement bits, whose
// only readers in the resolve stand under RESOLVE_WATER, and the parts module refuses RESOLVE_WATER
// (#error), so in the one module that reads the code those bits have no other meaning. One bit and
// a field rather than four bits, because bits 26 to 29 are R329's and R330's and 31 is G250's.
// The shader's copies are held to these (ground_parts_tests.cpp).
inline constexpr u32 k_resolve_diagnose_ground_parts = 1073741824u;  // bit 30
inline constexpr u32 k_resolve_diagnose_ground_part_shift = 17u;
inline constexpr u32 k_resolve_diagnose_ground_part_field = 7u
                                                            << k_resolve_diagnose_ground_part_shift;
inline constexpr u32 k_resolve_ground_part_blend = 1u;
inline constexpr u32 k_resolve_ground_part_detail = 2u;
inline constexpr u32 k_resolve_ground_part_projection = 3u;
inline constexpr u32 k_resolve_ground_part_tiles = 4u;
inline constexpr u32 k_resolve_ground_part_projection_tiles = 5u;
inline constexpr u32 k_resolve_ground_part_all = 6u;
// **R224's count** (docs/experiments/gi-cache-read.md, "R224: a pixel's read counted"): the field's
// last code takes no part out. The same module writes what the pixel's read of the bounce's cache
// did, its faces, levels, probes and hits, as the pixel's codes in place of its colour
// (gi_cache.slang; `gi_read_count_of`, gi_cache.h, reads them back). The field is full with it: the
// next measurement of the resolve needs a module or a word of its own.
inline constexpr u32 k_resolve_ground_part_read_count = 7u;
// The word a flight sets for one part's code (1 to 6), or for the count (7).
constexpr u32 resolve_diagnose_ground_word(u32 part) noexcept {
  return k_resolve_diagnose_ground_parts | (part << k_resolve_diagnose_ground_part_shift);
}
inline constexpr u32 k_resolve_diagnose_read_count =
    resolve_diagnose_ground_word(k_resolve_ground_part_read_count);
static_assert(k_resolve_diagnose_read_count == 1074659328u &&
                  k_resolve_diagnose_read_count ==
                      (k_resolve_diagnose_ground_parts | k_resolve_diagnose_ground_part_field),
              "R224's code is the whole field, so a test of every bit of its word is the code's");
static_assert(k_resolve_diagnose_ground_part_field ==
                  (k_resolve_diagnose_water_pixels | k_resolve_diagnose_wet |
                   k_resolve_diagnose_open_sea),
              "R384's code rides the water's three bits alone, which a water module reads");
static_assert((k_resolve_ground_part_all & ~7u) == 0u, "every code fits the field's three bits");
static_assert((k_resolve_diagnose_ground_parts &
               (k_resolve_diagnose_measure | k_resolve_diagnose_sweep |
                k_resolve_diagnose_sun_pass | k_resolve_diagnose_pass_water | (15u << 8u) |
                k_resolve_diagnose_water_reflect_lite | k_resolve_diagnose_water_live |
                k_resolve_diagnose_hit_lamps | k_resolve_diagnose_webs | (15u << 26u) |
                2147483648u)) == 0u,
              "R384's bit is its own: not R273's 23, R347's 24, R389's 25, R329's 26 to 28, "
              "R330's 29 or G250's 31");
// **G250: the canopy's own attenuation** (`renderer.sward.canopy_lai`, off; grass-shadows-g249.md,
// "12. The canopy's own attenuation (G250)"): bit 31, set where the leaf area is above 0 when the
// renderer is made, whatever the shadows, and read by `sward_canopy` in visibility_resolve.slang.
// The top bit because 23 is R273's, 26 to 28 R329's, 29 R330's and 30 R384's, and because
// `renderer.resolve.diagnose`'s range ends below it, so no one sets it by hand; it is never a
// measurement bit, so the sweep's run-time word and its packing never carry it, and every holder
// of the word on the way (the tunable's cast, `ScenePipelineFacts`, the early key,
// `Specialization`, the shader's `uint`) is unsigned 32-bit. A bit of the pipeline's key, as R325's
// is, and not a ninth constant (`Specialization` holds eight and the family sets eight; gfx.md,
// "Specialization constants"): off, the driver folds the term, its loads and the triangle it keeps
// live out, and the pipeline is the one the tree compiles without it. Neither a measurement bit nor
// the sweep's.
inline constexpr u32 k_resolve_diagnose_canopy = 2147483648u;
static_assert((k_resolve_diagnose_canopy &
               (k_resolve_diagnose_measure | k_resolve_diagnose_sweep |
                k_resolve_diagnose_sun_pass | k_resolve_diagnose_pass_water | (15u << 8u) |
                k_resolve_diagnose_water_reflect_lite | k_resolve_diagnose_water_live |
                k_resolve_diagnose_hit_lamps | k_resolve_diagnose_webs |
                k_resolve_diagnose_ground_parts)) == 0u,
              "G250's bit is its own: not R273's 23, R347's 24, R389's 25, R329's 26 to 28, "
              "R330's 29 or R384's 30");
// The terms the sweep steps through after the word 0, in order (R316's row): every ray, the sun's
// ray, the bounce's read, the layered ground, every material texture, the lights loop, foliage's
// optics, the sky's terms, the water tier; then R319's split of the tier: the water's own pixels,
// the wet ground, the open sea's test, the water's pixels with the sea's test (the test alone is
// the difference from the first), the water's pixels with every ray (the water's own rays are
// every ray's term less this word's), and the three parts together (the tier's picture); then
// R325's: the water's reflection not traced, the reflection's hit a constant (its trace is the
// first's term less this one's), and the water's pixels with the sun's ray (the water's two sun
// rays are the sun's term less this word's excess over the water's pixels'); then R329's two
// halves of R325's shortcut, the reflected hit's ambient without the cache and its ground's root
// material, each the hit's shading less what that half leaves out.
inline constexpr u32 k_resolve_sweep_terms[] = {
    k_resolve_diagnose_sun | k_resolve_diagnose_lights | k_resolve_diagnose_hits,
    k_resolve_diagnose_sun,
    k_resolve_diagnose_bounce,
    k_resolve_diagnose_ground,
    k_resolve_diagnose_layers,
    k_resolve_diagnose_lights_loop,
    k_resolve_diagnose_foliage,
    k_resolve_diagnose_sky,
    k_resolve_diagnose_water,
    k_resolve_diagnose_water_pixels,  // R319
    k_resolve_diagnose_wet,
    k_resolve_diagnose_open_sea,
    k_resolve_diagnose_water_pixels | k_resolve_diagnose_open_sea,
    k_resolve_diagnose_water_pixels | 7u,
    k_resolve_diagnose_water_pixels | k_resolve_diagnose_wet | k_resolve_diagnose_open_sea,
    k_resolve_diagnose_water_reflect,  // R325
    k_resolve_diagnose_water_reflect_shade,
    k_resolve_diagnose_water_pixels | k_resolve_diagnose_sun,
    k_resolve_diagnose_water_reflect_ambient,  // R329
    k_resolve_diagnose_water_reflect_root};
inline constexpr u32 k_resolve_sweep_term_count =
    static_cast<u32>(sizeof(k_resolve_sweep_terms) / sizeof(k_resolve_sweep_terms[0]));
// R287: bits 8 to 11 of the word hold a resolve class plus one on that class's own pipeline
// (`renderer.resolve.class_fold`): the facts the class exit proved are constants in it, and what
// the class cannot reach is dead at the compile. The same picture; never set by `resolve.diagnose`.
inline constexpr u32 k_resolve_diagnose_class_shift = 8u;
// The sun pass's workgroup: rows of 32 threads, a pixel a thread and a mask word a row.
inline constexpr u32 k_sun_pass_rows = 4;
constexpr u32 sun_pass_words_per_row(u32 width) noexcept { return (width + 31u) / 32u; }
constexpr u64 sun_pass_words(u32 width, u32 height) noexcept {
  return u64{sun_pass_words_per_row(width)} * height;
}
inline constexpr f32 k_half_rate_surround_aspect = 2.5f;
// The sides' default share of a surround frame's width at each side: its outer monitors.
inline constexpr f32 k_half_rate_surround_sides = 1.0f / 3.0f;
// The sun's solid sides (R139, `renderer.shadow.solid_sides`) where the half pass has no columns:
// their own share of the frame's width at each side, the same outer thirds, so the rule names one
// region on every frame and the two regions are the same columns wherever both are on.
inline constexpr f32 k_sun_solid_sides_share = k_half_rate_surround_sides;

// The share of the frame's width at each side that is half rate: `requested` in [0, 1/2] as it is,
// or, negative (`renderer.resolve.half_rate_sides`' default), a third for a frame wider than 2.5:1
// and none otherwise — so 4K, 16:9 and a 21:9 monitor change nothing unless asked.
inline f32 half_rate_sides(f32 requested, u32 frame_width, u32 frame_height) noexcept {
  if (requested < 0.0f) {
    return static_cast<f32>(frame_width) >
                   k_half_rate_surround_aspect * static_cast<f32>(frame_height)
               ? k_half_rate_surround_sides
               : 0.0f;
  }
  return requested > 0.5f ? 0.5f : requested;
}

// One view's full-rate columns of its visibility region, in its pixels, both even: a pixel is
// half rate where x < x0 or x >= x1. `columns` is the half-rate block columns — the half pass's
// dispatch is that wide — and 0 is a view the rule leaves at full rate, for which no pass is
// recorded.
struct HalfRateWindow {
  u32 x0 = 0;
  u32 x1 = 0;
  u32 columns = 0;
};

// The window of a view whose output rectangle starts at `view_x` and is `out_width` wide in a frame
// `frame_width` wide, resolving a visibility region `source_width` wide: the frame's sides —
// `sides` of its width at each edge — or, with `centre`, the whole frame, cut to the view and
// scaled into its source. A Panini view's source maps to its output nonlinearly; the window is
// scaled linearly, which moves its edges by a few columns and nothing else. The edges round
// outwards to whole blocks of the source, so a block is wholly at one rate.
inline HalfRateWindow half_rate_window(f32 sides, bool centre, u32 frame_width, u32 view_x,
                                       u32 out_width, u32 source_width) noexcept {
  HalfRateWindow w;
  const u32 blocks = (source_width + 1) / 2;
  if (centre) {
    w.columns = blocks;
    return w;
  }
  const f64 side = static_cast<f64>(sides) * static_cast<f64>(frame_width);
  // The full-rate band of the frame, [side, width - side), in this view's output pixels.
  auto clamp_out = [&](f64 x) {
    const f64 local = x - static_cast<f64>(view_x);
    const f64 right = static_cast<f64>(out_width);
    return local < 0.0 ? 0.0 : (local > right ? right : local);
  };
  const f64 a = clamp_out(side);
  const f64 b = clamp_out(static_cast<f64>(frame_width) - side);
  const f64 scale =
      out_width > 0 ? static_cast<f64>(source_width) / static_cast<f64>(out_width) : 1.0;
  u32 b0 = static_cast<u32>(a * scale / 2.0);  // floor: the full-rate band grows, never shrinks
  u32 b1 = static_cast<u32>(std::ceil(b * scale / 2.0));
  if (b1 > blocks) b1 = blocks;
  if (b0 > b1) b0 = b1;
  w.x0 = b0 * 2;
  w.x1 = b1 * 2;
  w.columns = b0 + (blocks - b1);
  return w;
}

// The half pass's words for a view's region: one u32 per 2x2 block.
inline u64 half_rate_blocks(u32 source_width, u32 source_height) noexcept {
  return u64{(source_width + 1) / 2} * ((source_height + 1) / 2);
}

// The water reflection pass's words for a view's region (R380): two planes, the water's top and the
// film on its bed, of three f32 a pixel. Whole floats and not a packed colour, so the resolve reads
// the very radiance it would have computed: 24 bytes a pixel, 190 MiB at 3840x2160.
inline u64 water_reflect_plane_words(u32 source_width, u32 source_height) noexcept {
  return u64{source_width} * source_height * 6;
}

}  // namespace engine::gfx

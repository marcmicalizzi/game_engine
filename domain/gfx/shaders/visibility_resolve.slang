// Fullscreen resolve of the 64-bit visibility buffer (docs/plan/04-renderer.md §4.3 step 4):
// the first material pass. A pixel's id is `pair << 8 | triangle`, the scene's pair (scene.slang,
// `pair_of`); the scene's pair table gives back its (instance, cluster) — and, for a deformed
// instance only, this view's pair-to-entry table the visible entry whose pool block holds its
// positions; the cluster and the triangle lead
// to the three vertices, whose positions come off the 16-bit grid of that instance's mesh — or,
// for a deformed instance, out of the frame's deformed-vertex pool (MeshDesc, load_position) —
// and go through the instance's world matrix, exactly as the
// rasterizer moved them. The barycentrics of the point where the ray through the pixel center
// meets that triangle (material.slang, `screen_barycentrics`: homogeneous, no divide by w, so a
// triangle reaching behind the camera is rebuilt as rightly as one in front of it) reconstruct
// the surface position and interpolate the per-vertex normal and UV (octahedral snorm16 normals,
// half-float UVs, from geometry::VertexAttributes; without attributes the triangle plane gives a
// flat normal), and
// normals go through the instance's cofactor matrix so a non-uniform scale stays perpendicular.
// The cluster's material index plus the instance's `material_base` selects albedo, roughness,
// metallic, and emissive, and up to three optional textures from the bindless set: albedo, a
// glTF metallic-roughness map (G roughness, B metallic) that multiplies both factors, and a
// tangent-space normal map that perturbs the shading normal in a frame solved from the hit
// triangle's own world-space positions and UVs. The shared BSDF (brdf.slang) then shades a
// directional sun, N analytic point and spot lights, and a hemisphere of sky above and lit
// ground below. Debug modes show cluster colors, triangle shading, depth, the interpolated normal
// before any map, or UVs.
// Empty pixels (value 0: depth 0 is the far plane and id 0 never occurs there) take the sky
// color.
//
// **The material layer is shared, not copied** (docs/plan/04-renderer.md §4.8): the structs, the
// triangle fetch and the attribute interpolation, the tangent frame, the texture reads, the light
// falloffs and the sky all live in `material.slang`, and the output encode — the display transform
// and its dither — in `display.slang`, which the reference path tracer includes too, and so does
// the reconstruction a rasterized pixel needs because it
// carries no barycentrics (`reconstruct_screen`), which the path tracer does not call. What is
// left in this file is the part that is the *resolve's*: the visibility-buffer decode, the calls
// into that reconstruction, the debug view modes, the Panini resample, and the shadow rays.
//
// Ray-traced shadows (docs/plan/04-renderer.md §4.4, "Shadows: RT for the sun and hero lights"):
// with RESOLVE_RAY_SHADOWS the fragment stage traces one terminate-on-first-hit ray per shadowing
// light, from the reconstructed surface point offset along the geometric normal, against the
// top-level structure in bindless slot `ResolveParams::scene`. That structure is the one the
// frame built from the same visible list the rasterizer drew from, so a pixel is shadowed by
// exactly the geometry the picture holds. Ambient and emissive are unaffected. The define exists
// because `g_scenes[]` is binding 3 of the bindless set, which a device without acceleration
// structures does not have: visibility_resolve_rt.slang is this file with the rays, and the
// plain module is what every other device draws with.
//
// Water (docs/subsystems/water.md, "Shading"): with RESOLVE_WATER a pixel whose material carries
// `k_material_water` is shaded by `water_pixel` (water.slang) in place of the BSDF. It is a second
// pair of modules — visibility_resolve_water.slang and visibility_resolve_rt_water.slang — rather
// than a branch every module carries, because a fragment shader's registers are allocated for its
// largest path whether or not a pixel takes it: the branch compiled into every resolve cost the
// ray-traced surround budgets 0.48 ms of resolve with no water on screen (2026-10-18). The renderer
// draws with the water module only when its scene has a water material (`GpuScene::has_water`),
// and the plain module compiles to the bytes it did before water existed.

#include "alpha_mask.slang"
#include "brdf.slang"
#include "canopy.slang"
#include "decal.slang"
#include "detail_map.slang"
#include "display.slang"
#include "ground_detail.slang"
#include "highlight_horizon.slang"
#include "highlight_occlusion.slang"
#include "material.slang"
#include "scene.slang"
#include "sky.slang"
#include "sun_disc.slang"
#include "sward_card.slang"
#include "sward_shade.slang"
#ifdef RESOLVE_WATER
#include "water.slang"
#endif

#ifdef RESOLVE_RAY_SHADOWS
[[vk::binding(3, 0)]] RaytracingAccelerationStructure g_scenes[];
#endif

// One resolve per view (docs/plan/04-renderer.md §4.6): the pass runs once for each view of a
// `renderer::ViewSet` with that view's viewport rectangle, so `SV_Position` is in the *target's*
// pixels and `view_x`/`view_y` take it back to a view-local pixel of that view's own region of
// the visibility buffer. A **Panini** view goes one step further: its region holds a wider
// rectilinear picture, and `panini_x`/`source_x`/`panini_d` map each output pixel back into it.
//
// Read through a device address; mirrors gfx::ResolveParams (752 bytes; a module without water ends
// at 720).
struct ResolveParams {
  float4 sky;     // rgb, shown for empty pixels and the hemisphere ambient's upper half
  float4 sun;     // xyz normalized direction towards the light, w intensity
  float4 ground;  // rgb the ground's albedo, the hemisphere ambient's lower half; w unused
  float4 camera;  // xyz this view's eye in the frame's space (ResolveParams::eye)
  column_major float4x4 view_proj;
  uint64_t visibility;         // uint64_t[width * height]
  uint64_t clusters;           // ClusterDesc[]
  uint64_t mesh;               // MeshDesc[]: the positions and each mesh's grid
  uint64_t triangles;          // uint[]: packed local indices
  uint64_t materials;          // ResolveMaterial[]
  uint64_t cluster_materials;  // uint[cluster_count]: material index per cluster
  uint64_t attributes;         // VertexAttributes[] parallel to vertices; 0 = flat shading
  uint64_t lights;             // ResolveLight[light_count]
  uint width;
  uint height;
  uint mode;  // 0 cluster colors, 1 with triangle shade, 2 depth, 3 shaded, 4 normals, 5 uvs,
              // 6 the sun's shadow alone, 7 the textured albedo unlit, 8 the ambient occlusion,
              // 9 the ground's detail as data
  uint light_count;
  uint64_t instances;  // InstanceDesc[]
  uint64_t visible;    // uint2[]: the cull pass's visible list; 0 reads {0, pair}
  uint scene;          // bindless slot of the top-level structure; 0xffffffff for none
  uint shadow_flags;   // bit 0 the sun casts, bit 1 the analytic lights cast
  float shadow_bias;   // world units along the geometric normal, off the surface (ray_offset)
  uint view_x;         // this view's rectangle of the color target
  uint view_y;
  uint out_width;
  uint out_height;
  float panini_d;      // Panini parameter; the resample is off when panini_x is 0
  float panini_x;      // the picture's half-width in image units
  float source_x;      // the rectilinear source's half-width, tan(half the horizontal fov)
  uint sky_is_clear;   // 1: the pass cleared the target to `sky`, so an empty pixel is discarded
  float shadow_bias_steps;  // plus this many steps of the receiver's own grid (ray_offset)
  uint64_t coverage;    // uint[] per 32x32 tile of this view's region; 0: no mask, read every word
  uint coverage_pitch;  // tiles per row of that mask
  uint sky_view;        // this view's index into SkyParams::views
  uint64_t normal_pool;  // deformed normals, parallel to the deformed-vertex pool; 0 for none
  uint64_t pair_entries;  // uint[pair_count]: this view's pair -> visible entry; 0: the pair is it
  uint64_t pairs;         // uint2[pair_count]: the scene's {instance, cluster} per pair; 0: none
  uint64_t shadow_maps;   // ShadowMapParams*, read with k_shadow_cascades; 0: none
  uint64_t ground_detail;  // GroundDetail*, read for a k_material_ground_detail material; 0: none
  uint64_t sky_params;     // SkyParams* (sky.slang): the physical sky; 0: the stand-in
  uint dither_steps;       // gfx::display_word: the dither's steps (0: none), the encode's codes
  // The scene grid's UV frame in millimetres (its corner on x and z, one over its side), which a world
  // tile's corner is placed in for its material's lookup (scene.slang, `terrain_uv_offset`).
  int terrain_uv_x0_mm;
  int terrain_uv_z0_mm;
  float terrain_uv_per_mm;
  // The frame's origin (scene.slang). `camera` is this view's eye in the frame's space, the
  // reconstruction's `from_eye` is measured from it, and a surface's `position` — what a shadow ray
  // leaves from and a light is reached from — is in that space, as the lights, the cascades and
  // the frame's top-level structure are.
  FrameEye eye;
  // The output's display (gfx::DisplayEncoding; display.slang, "HDR output"): SDR, PQ or scRGB,
  // and paper white and the peak in nits, which only the HDR encodings read.
  uint display_encoding;
  float display_paper_white_nits;
  float display_peak_nits;
  // The water's clock (water.slang): the frame's world time modulo k_water_period_s, seconds. Only
  // the water modules read it; the plain ones keep the word's old name, which is in the SPIR-V's
  // debug names, so that they are the bytes they were before the water (RESOLVE_WATER, above).
#ifdef RESOLVE_WATER
  float water_time_s;
#else
  uint display_pad;
#endif
  uint64_t fade;         // MaskTables::fade for the shadow rays (R91); 0 in a frame with no fade
  uint64_t fade_meshes;  // MeshDesc[], read with fade: a caster's entry to its scene pair
  uint64_t hit_entries;
  float shadow_ray_distance;  // k_shadow_hybrid: the ray query answers nearer the eye than this
  float shadow_ray_band;      // and the maps past this much farther, blended between
  // The opaque shadow proxy (R109): a byte of alpha coverage per cluster (alpha_coverage.slang),
  // `shadow_coverage_count` clusters of it, and the byte at or above which a masked candidate is
  // solid to a shadow ray without its mask; 0 for none.
  uint64_t shadow_coverage;
  uint shadow_coverage_count;
  uint shadow_opaque_coverage;
  // The open sea (gfx::ResolveParams::water_open_*; docs/subsystems/water.md, "To the horizon"):
  // the open body's instance (0xffffffff: none) and its water material's index. Only the water
  // modules name the two words; the plain ones pad them, for the split's word behind them.
#ifdef RESOLVE_WATER
  uint water_open_instance;
  uint water_open_material;
#else
  uint2 water_open_unread;
#endif
  // The resolve's split (gfx::ResolveStop; R115, renderer.md "Where the resolve's time goes"): 0
  // draws the picture; a measurement ends each pixel's work after that stage (`g_stop`, below).
  uint resolve_stop;
  // A light too faint to test (renderer.md; R115): the share of the pixel's other light at or below
  // which a traced light takes the sun query's answer instead of a ray; 0 traces every light.
  float light_tolerance;
  // A shading rate by region (gfx::ResolveParams::half_sun; renderer.md, "A shading rate by
  // region"; R126): the half pass's answer per 2x2 block outside the full-rate columns
  // [half_x0, half_x1), or 0 for none; under the sun pass the mask follows the blocks (R288,
  // `sun_pass_mask`). Only the ray-traced modules read it.
  uint64_t half_sun;
  uint half_x0;
  uint half_x1;
  // Indirect light: the world-space cache (gfx::ResolveParams::gi_cells; gi_cache.slang; R69).
  // 0 is none, and the ambient is the harmonics.
  uint64_t gi_cells;
  uint gi_flags;
  uint gi_frame;
  uint gi_count;
  uint gi_stride;
  float gi_cell_scale;
  uint gi_rays;  // the sample pass's ray budget (R69 stage 2)
  // The wet band (gfx::ResolveParams::water_shores; docs/subsystems/water.md, "The shore"): the
  // scene's water bodies' WaterShore records and their count. Only the water modules name the
  // row; the plain ones pad it, for R139's row behind it.
#ifdef RESOLVE_WATER
  uint64_t water_shores;
  uint water_shore_count;
  float water_tide_phase;  // S94: the M2 tide's phase, [0, 1)
#else
  uint4 water_shores_unread;
#endif
  // The sun's casters solid by region and by distance (gfx::ResolveParams::sun_solid_distance;
  // renderer.md, "The sun's masks by region and by distance"; R139): read only under the two bits.
  float sun_solid_distance;
  float sun_solid_side_distance;
  uint sun_solid_x0;
  uint sun_solid_x1;
  // The cache's samples round the eye (gfx::ResolveParams::gi_shell_rays; R69 stage 4): read only
  // by the sample pass (gi_update.slang).
  uint gi_shell_rays;
  uint gi_shell_columns;
  uint gi_shell_cost;  // every view's shell rays, out of the young half of gi_rays
  uint gi_shell_pad;
  // The crowns' priors (gfx::ResolveParams::gi_crowns; R69 stage 7): the table of `CrownPrior`
  // records, one a mesh, with their grids behind it, and how many meshes it covers; 0 for none.
  uint64_t gi_crowns;
  uint gi_crown_count;
  // The white water's tier (gfx::ResolveParams::water_white_tier; W139): 0 the low tier's, 1 the
  // top tier's (water.slang, `water_channel_white_top`).
  uint water_white_tier;
  // The imported streams (gfx::ResolveParams::extra; roadmap G2): VertexExtra[] parallel to the
  // attributes for its first `extra_vertices`, or 0 for none. A row of its own.
  uint64_t extra;
  uint extra_vertices;
  // Lights by reach (gfx::ResolveParams::light_grid; R87): bytes from `lights` to the frame's
  // gfx::LightGrid, or 0 for none, and every pixel walks the whole array.
  uint light_grid;
  // A cap on the lights' shadow rays (gfx::ResolveParams::light_cap_*; R213): the word the pixels
  // that hit the cap are counted into (0: not counted), the rays a pixel traces at most with the
  // untraced lights' fill in bits 8 and 9 (0: no cap), and the share of the traced lights' light
  // the untraced may be at most.
  uint64_t light_cap_count;
  uint light_cap_rays;
  float light_cap_share;
  // A reflection's far field (gfx::ResolveParams::far_*; R260): its slot and sun bit, the shell's
  // radius it answers past, its reach along the ray and the pane's own margin. A row of its own.
  uint far_word;
  float far_from_m;
  float far_reach_m;
  float far_self_m;
  // The sun's contact shadow in the grass (gfx::ResolveParams::sward_contact_*; G249): 0 m is off.
  float sward_contact_m;
  uint sward_contact_steps;
  float sward_contact_thickness_m;
  float sward_contact_reach_m;
  // The canopy's own attenuation (gfx::ResolveParams::sward_motion, canopy_*; G250): 0 is off.
  // Before R273's and W370's rows, which only the water modules declare and which stay the block's
  // last.
  uint64_t sward_motion;
  float canopy_lai_over_d;
  uint sward_motion_vertices;
  // The sward vertex's own shade (gfx::ResolveParams::sward_shade; G245): 0 is none. Before R273's
  // row for the reason G250's is.
  uint64_t sward_shade;
  uint sward_shade_vertices;
  // The frame's point of the sun's and the moon's disc (gfx::ResolveParams::sun_disc_word; R455).
  uint sun_disc_word;
  // Bytes from `lights` to the view's GlossyFrame (gfx::ResolveParams::glossy_frame; R456), 0 none.
  // Every module names the row, so it stands before R273's.
  uint glossy_frame;
  uint glossy_pad0;
  uint glossy_pad1;
  uint glossy_pad2;
  // Each mesh's own canopy (gfx::ResolveParams::canopy_areas; G304), gfx::CanopyArea as a float2:
  // x the whole canopy, y what the mesh leaves undrawn; 0 is no table. The radius: the sun rays'.
  uint64_t canopy_areas;
  uint canopy_area_count;
  float canopy_caster_m;
#ifdef RESOLVE_WATER
  // Thin live water on the ground (gfx::ResolveParams::water_live; R273): this frame's copy of the
  // live bodies' grids (water.slang, `WaterLiveRecord`) and their count. Only the water modules
  // name the row; it and W370's below are the block's last, so the plain ones end before them.
  // `water_live_flags`: `k_water_live_relief` where the terrain's layers carry a relief (R273,
  // 2026-12-16).
  uint64_t water_live;
  uint water_live_count;
  uint water_live_flags;
  // The eye under a body's surface (gfx::ResolveParams::eye_water_*; W370): `k_eye_water_*` and
  // the body's level less the eye's height; 0 the eye dry. After R273's, the water modules' alone.
  // Above the flags' two bits, the body's instance plus one (water_eye.slang).
  uint eye_water_flags;
  float eye_water_depth_m;
  uint eye_water_pad0;
  // The scene's terrain mesh plus one, 0 for none (gfx::ResolveParams::water_ground_mesh; W369):
  // the traced refraction's ground test (water_refract.slang).
  uint water_ground_mesh;
#endif
};
// gfx::k_max_light_cap_rays: the most `light_cap_rays` names, the ranking's registers (R213).
static const uint k_max_light_cap_rays = 8u;
// gfx::k_spec_scene_light_cap: false where the scene cannot light more lights than the cap, so the
// capped walk and its ranking's registers fold out at the driver's compile (R213).
[vk::constant_id(213)] const bool k_scene_light_cap = true;
// **The resolve's diagnostic mask, and the sun pass** (gfx::k_spec_resolve_diagnose; R283,
// docs/experiments/resolve-in-passes.md). One specialization constant, 0 in every pipeline unless
// `renderer.resolve.diagnose` or `renderer.shadow.sun_pass` sets it on the resolve's, so the driver
// removes what a set bit makes dead and the register count it reports is the module without it. The
// first three draw a wrong picture by design, for a measurement: every sun shadow ray lit, every
// light's shadow ray lit, every reflection, refraction and through ray meeting nothing. The fourth
// is the sun pass: the pixel's own sun query reads the pass's answer (resolve_half_sun.slang,
// `sun_pass_main`) where it traced a ray, and the picture is the same. The fifth is set on the sun
// pass's own pipeline alone: the resolve it feeds shades water by the water's model, which asks its
// own rays, so the pass asks none for a water pixel.
// R384's measurement module declares it before its includes, so the layered ground's parts
// (terrain_material.slang, TERRAIN_PARTS_OUT) can read it; every other module declares it here.
#ifndef RESOLVE_DIAGNOSE_DECLARED
[vk::constant_id(283)] const uint k_resolve_diagnose = 0u;
#endif
static const uint k_diagnose_sun = 1u;
static const uint k_diagnose_lights = 2u;
static const uint k_diagnose_hits = 4u;
static const uint k_diagnose_sun_pass = 8u;
static const uint k_diagnose_pass_water = 16u;
// R287's rungs (docs/experiments/resolve-in-passes.md, "What holds the state"), measurement bits
// like the first three: the material's layers out (no map, no layered ground, no ground detail, no
// projection: the material's constant albedo and roughness), the lights loop's shading out (the walk
// sees no light), the water tier out (no water pixel, open sea or wet ground: a water material draws
// as the plain modules draw it).
static const uint k_diagnose_layers = 32u;
static const uint k_diagnose_lights_loop = 64u;
static const uint k_diagnose_water = 128u;
// **A class's draw folded at the compile** (R287; gfx::k_resolve_diagnose_class_shift): bits 8 to 11
// hold a resolve class plus one on a class's own pipeline (`renderer.resolve.class_fold`), 0 on every
// other. Not a wrong picture: a lane of a class's draw that is not of the class has ended at the class
// exit or is a helper whose colour is never written, and the resolve takes no derivative of its
// neighbours (every gradient is the triangle's, material.slang), so the facts the exit proved may be
// taken as constants and what the class cannot reach is dead before the driver allocates.
static const uint k_diagnose_class_shift = 8u;
// R373: a class's own module (visibility_resolve_rt_terrain_stochastic_sky.slang and its three
// siblings) is this source with RESOLVE_FOLD_CLASS defined to the class plus one, so the fold is
// slangc's and the driver is handed the small module; without it the class is the constant's, as
// above. One answer either way: every fold below asks this function and nothing else.
uint resolve_class_folded() {
#ifdef RESOLVE_FOLD_CLASS
  return RESOLVE_FOLD_CLASS;
#else
  return (k_resolve_diagnose >> k_diagnose_class_shift) & 15u;
#endif
}
// R316's terms (docs/experiments/resolve-in-passes.md, "Each term timed out"), measurement bits like
// R287's, a wrong picture each: the layered ground alone (the root's own maps kept), foliage's
// optics, the bounce's read (the hemisphere stays the stand-in's), the sky's terms in the main path.
static const uint k_diagnose_ground = 8192u;
static const uint k_diagnose_foliage = 16384u;
static const uint k_diagnose_bounce = 32768u;
static const uint k_diagnose_sky = 65536u;
// R319's split of the water tier (gfx::k_resolve_diagnose_water_pixels and after), measurement
// bits like R316's, the three together the tier's picture: the water's own pixels (a water material
// by the plain path, the open sea tested and never shaded), the wet ground on a pixel that is not
// water, the open sea's test on every pixel that is not water.
static const uint k_diagnose_water_pixels = 131072u;
static const uint k_diagnose_wet = 262144u;
static const uint k_diagnose_open_sea = 524288u;
// R325's split of the water's own reflection (gfx::k_resolve_diagnose_water_reflect and after;
// water_reflect.slang), on a water pixel only: the reflection's ray not traced (the sky stands), and
// the ray traced with what it met shaded as a constant.
static const uint k_diagnose_water_reflect = 1048576u;
static const uint k_diagnose_water_reflect_shade = 2097152u;
// R329's two halves of R325's shortcut (gfx::k_resolve_diagnose_water_reflect_ambient, `_root`;
// water_reflect.slang): the reflected hit's ambient without the bounce's cache, and its ground's
// root material. The run-time word carries them at bits 3 and 4 (gfx::resolve_sweep_pack).
static const uint k_diagnose_water_reflect_ambient = 134217728u;
static const uint k_diagnose_water_reflect_root = 268435456u;
static const uint k_diagnose_sweep_packed = 24u;  // bits 3 and 4 of the run-time word
static const uint k_diagnose_sweep_pack_shift = 24u;
// **R330's count** (gfx::k_resolve_diagnose_wet_count; resolve-in-passes.md, "The wet ground
// counted"): a measurement of the pipeline's word alone, never the sweep's. Every pixel the water
// modules shade writes what the wet ground's walk did there (gfx::k_wet_count_*) instead of a
// colour: the record boxes it lies in, the swashes it asked, the banks' records it tested.
static const uint k_diagnose_wet_count = 536870912u;
bool wet_counting() { return (k_resolve_diagnose & k_diagnose_wet_count) != 0u; }
static bool g_wet_ground = false;
static uint g_wet_boxes = 0u;
static uint g_wet_swashes = 0u;
static uint g_wet_tests = 0u;
// **R273's switch** (gfx::k_resolve_diagnose_water_live): set on every resolve pipeline of a scene
// with a live body, so a scene with none folds the live readings away at the driver's compile and
// compiles the pipelines it did. Not a measurement bit.
static const uint k_diagnose_water_live = 8388608u;
bool resolve_water_live() { return (k_resolve_diagnose & k_diagnose_water_live) != 0u; }
// gfx::k_water_live_relief, a bit of `ResolveParams::water_live_flags` (R273, 2026-12-16).
static const uint k_water_live_relief = 1u;
// gfx::k_eye_water_in and k_eye_water_open, `ResolveParams::eye_water_flags`' bits (W370).
static const uint k_eye_water_in = 1u;
static const uint k_eye_water_open = 2u;
// **The measurement form** (R316; gfx::k_resolve_diagnose_sweep): a pipeline made with this bit
// also takes out, at run time, the terms of the word `ResolveParams::resolve_stop` carries above
// `gfx::k_resolve_sweep_shift` (`renderer.resolve.sweep`), so one load times every term against the
// word 0 under the registers the form holds. Without the bit every test below is the constant's
// alone and the driver folds the run-time half away with the rest.
static const uint k_diagnose_sweep = 4096u;
static const uint k_diagnose_sweep_shift = 10u;
// gfx::k_resolve_diagnose_canopy (G250): the canopy's own attenuation, a bit of the pipeline's key.
static const uint k_diagnose_canopy = 2147483648u;
// gfx::k_spec_sward_shade (G245): 0 reads no vertex's shade and the driver folds the read, its
// loads and what they change out; else where the occlusion's fade ends for an instance with no
// hand-off band of its own (sward_shade.slang, `sward_shade_fade_end`).
[vk::constant_id(245)] const uint k_sward_shade_fade = 0u;
// gfx::k_spec_sward_card_law (G305): 0 shades a sward's card as the plane it is and the driver
// folds the law, its test of a pixel and its reads out (sward_card.slang).
[vk::constant_id(305)] const uint k_sward_card_law = 0u;
// gfx::k_spec_highlight_occlusion (R458): 0 gives the indirect highlight the ambient at the normal
// times the occlusion map and the driver folds the rest out (highlight_occlusion.slang). 1 takes
// the ambient along the lobe, and 2 (R539) the sky and the ground by the share of the lobe on each
// side of the horizon (highlight_horizon.slang). Every test of it names the values it is for.
[vk::constant_id(458)] const uint k_highlight_occlusion = 0u;
// gfx::k_spec_sun_disc (R455): 0 aims every sun and moon ray at the disc's middle and the driver
// folds the sample, its read of the frame's word and its arithmetic out (`disc_aimed`).
[vk::constant_id(455)] const uint k_sun_disc = 0u;
static uint g_sweep = 0u;
bool diagnosed(uint bit) {
  if ((k_resolve_diagnose & bit) != 0u) return true;
  return (k_resolve_diagnose & k_diagnose_sweep) != 0u && (g_sweep & bit) != 0u;
}
bool resolve_water_tier() { return !diagnosed(k_diagnose_water); }
// A light's weight in the cap's ranking: its unshadowed irradiance at the point, its luminance there
// times its cosine to the normal, which no eye moves. `precise`, because the walks that rank, trace
// and add the rest each compute it and must agree on it to the bit.
float light_cap_weight(float3 radiance, float3 normal, float3 direction) {
  precise const float w = dot(radiance, float3(0.2126, 0.7152, 0.0722)) * abs(dot(normal, direction));
  return w;
}
// Its rank as one word: the weight's half-float bits (positive, so ordered as the weights are) over
// the index's complement, so a larger word is a heavier light and, between equal halves, the lower
// index. Never 0 for a light (an index is under 0xffff), which is the ranking's empty slot.
uint light_cap_key(float w, uint index) {
  return (f32tof16(min(w, 65504.0)) << 16) | (0xffffu - index);
}

// **The resolve's split** (gfx::ResolveStop; renderer.md, "Where the resolve's time goes"; R115).
// The pass is one draw, so its time is divided by frames that end each pixel's work after a named
// stage and write what they have: the stages below in the order the shader does them, the water
// last, after the air. `g_stop` is the word, read once per pixel by the entry point; 0 is the
// picture, and every test of it is uniform over the draw.
static const uint k_stop_decode = 1u;
static const uint k_stop_reconstruct = 2u;
static const uint k_stop_material = 3u;
static const uint k_stop_lighting = 4u;
static const uint k_stop_sun_shadow = 5u;
static const uint k_stop_light_shadows = 6u;
static const uint k_stop_sky = 7u;
static const uint k_stop_water = 8u;  // never a word: what only the picture (0) does
static uint g_stop = 0u;
// The word's counting bit (gfx::k_resolve_count_rays; R115 stage 2): a pixel that asks the sun ray
// writes what the ray did — its non-opaque candidates and the masks it sampled — instead of a
// colour. `g_count` is the bit, and the two counters are the sun ray's, which `shadow_ray_blocked`
// adds to only while `g_count_sun` says the ray it traces is the sun's.
static const uint k_stop_count = 0x100u;
static bool g_count = false;
static bool g_count_sun = false;
static uint g_sun_candidates = 0u;
static uint g_sun_masks = 0u;
// Whether this frame leaves `stage` out: it stops at a stage before it.
bool stop_skips(uint stage) { return g_stop != 0u && g_stop < stage; }

// The resolved pixel, for the cross-fade's hash in the shadow rays (fade_keeps): set once by the
// entry point, so the shading functions between need no new parameter.
static uint2 g_fade_pixel = uint2(0, 0);

// **A shading rate by region** (renderer.md, "A shading rate by region"; R126). The half pass
// (resolve_half_sun.slang) asked the sun's ray once for a 2x2 block of the half-rate columns whose
// four pixels hold one pair — at the block's top-left pixel, through this file's own
// `shadow_ray_blocked` — and wrote the pair << 1 | blocked, or `k_half_sun_not_taken`. While the
// resolve asks the sun's query for a pixel of that block and that pair, `g_sun_block` holds the
// block's answer (0 lit, 1 blocked) and `shadow_ray_blocked` returns it instead of tracing; any
// other pixel, and every other query (the lights', the water's), traces as it always did.
static const uint k_half_sun_not_taken = 0xffffffffu;
static const uint k_half_none = 2u;
static uint g_sun_block = k_half_none;

// The block's answer for `pixel` of `pair`, or k_half_none: no half pass, a full-rate column, a
// block not taken, or a block taken for another pair (a Panini view's output pixel reads a source
// pixel of some block, and the pair is checked there too).
uint half_sun_answer(ResolveParams* params, uint2 pixel, uint pair) {
  if (params->half_sun == 0 || (pixel.x >= params->half_x0 && pixel.x < params->half_x1)) {
    return k_half_none;
  }
  const uint word =
      ((uint*)params->half_sun)[(pixel.y >> 1) * ((params->width + 1u) >> 1) + (pixel.x >> 1)];
  if (word == k_half_sun_not_taken || (word >> 1) != pair) return k_half_none;
  return word & 1u;
}

// The output encode's target, gathered from the block (display.slang's `DisplayTarget`).
DisplayTarget display_target(ResolveParams* params) {
  DisplayTarget target;
  target.encoding = params->display_encoding;
  target.steps = display_word_steps(params->dither_steps);
  target.paper_white_nits = params->display_paper_white_nits;
  target.peak_nits = params->display_peak_nits;
  target.codes = display_word_codes(params->dither_steps);
  return target;
}

// Mirrors gfx::ShadowCascade (80 bytes): one cascade of the sun's depth atlas.
struct ShadowCascade {
  column_major float4x4 view_proj;  // world -> x, y in [-1, 1] over the tile; depth 1 towards the light
  float texel_world;                // world units a texel spans across the light
  float depth_range;                // world units from depth 0 to depth 1
  float bias;                       // depth units the reference moves towards the light
  float pad;
};

// Mirrors gfx::ShadowMapParams (400 bytes).
struct ShadowMapParams {
  ShadowCascade cascades[4];  // gfx::k_max_shadow_cascades
  float4 light_right;  // w: how many lamps' maps follow this block (R461), 0 for no block
  float4 light_up;
  float4 light_dir;  // towards the light
  uint cascade_count;
  uint resolution;  // texels per cascade side; cascade c is the atlas's columns c * resolution on
  uint texture;     // bindless slot of the depth atlas
  uint sampler;     // bindless slot of a nearest, clamped sampler
  float max_slope;  // the receiver plane's |depth slope| is clamped to this
  uint tiles;       // the atlas's width in cascades, as allocated (>= cascade_count)
  float normal_offset;  // texels along the geometric normal at grazing; (1 - n.l) of it elsewhere
  uint light;           // whose shadow: 0 the sun, i + 1 the directional light i of the array
};

struct ResolvePush {
  uint64_t params;
#ifdef RESOLVE_GI_STEP
  // gi_update.slang's two passes alone (gfx::GiStepPush; R69 stage 5): which of the frame's steps
  // this dispatch is — a frame after a load or a cut records several sample and fold pairs, the
  // pre-roll — added to `ResolveParams::gi_frame`, and the step's flags (`k_gi_step_*`). Every
  // other module's block is the eight bytes it was.
  uint gi_step;
  uint gi_step_flags;
#endif
};

[[vk::push_constant]] ConstantBuffer<ResolvePush> g_push;

static const uint k_no_scene = 0xffffffffu;
static const uint k_shadow_sun = 1u;
static const uint k_shadow_lights = 2u;
static const uint k_shadow_cascades = 4u;  // the sun's shadow is read from the cascaded maps
// The frame has alpha-tested materials (gfx::k_shadow_alpha_masks): a shadow ray tests their masks.
static const uint k_shadow_alpha_masks = 8u;
// Rays near the eye, the maps far from it (gfx::k_shadow_hybrid), beside k_shadow_cascades.
static const uint k_shadow_hybrid = 16u;
// The masked shadow query reads the micromaps two-state (gfx::k_shadow_micromap_2state, R120).
static const uint k_shadow_micromap_2state = 32u;
// The sun's casters solid past a distance, and in the side columns (gfx::k_shadow_sun_solid_far,
// _sides; R139).
static const uint k_shadow_sun_solid_far = 512u;
static const uint k_shadow_sun_solid_sides = 1024u;
// A backlit foliage sheet's sun from the cache's measure, no ray (gfx::k_shadow_foliage_backlit_
// estimate, R177).
static const uint k_shadow_foliage_backlit_estimate = 1u << 22;
// RAY_FLAG_FORCE_OMM_2_STATE, SPIR-V's ForceOpacityMicromap2StateEXT.
static const uint k_ray_flag_force_omm_2_state = 0x400u;

struct FullscreenOut {
  float4 position : SV_Position;
};

// What an **empty** pixel is. At the owner's 11520 x 2160 the pass is bandwidth-bound and the
// sky is most of a frame's pixels whenever the camera looks at any of it — the read of the
// visibility word cannot be avoided (it is how the pixel is known to be empty), but the color
// write can, because the pass clears the whole target to `sky` before it draws and so the bytes
// the shader would write are already there. `sky_is_clear` is the caller saying it cleared to
// exactly this value; the fragment is then killed and the ROP does nothing. A caller that
// cleared to something else leaves the flag at zero and the sky is written as it always was.
//
// **With a physical sky** (`sky_params`, sky.slang) the pixel is written, since no clear value is
// the sky along every direction: the direction through the pixel's centre in the view's own source
// — `source`, which for a Panini view is where the resample sends the output pixel — is looked up in
// the frame's sky-view table, and the sun's disc, the moon's and the stars are added through the air
// (`sky_background`), exposed by the frame's rule. The ray path's uncovered pixels are this too, and
// the reference tracer's primary misses the same function. Its output encode is the shaded pixels'
// (display.slang, `display_output`), dithered at the view's `pixel` — the stand-in's flat colour
// is not: it has no gradient to band, and it is the clear the pass already wrote.
float4 sky_pixel(ResolveParams* params, float2 source, uint2 pixel) {
  if (params->mode == 11 || params->mode == 12) return float4(0, 0, 0, 1);
  // The sun ray's counts (R115 stage 2): an empty pixel asks nothing.
  if (g_count) return float4(0, 0, 0, 1);
  // The split before the sky's stage: the stand-in's flat colour, written (R115).
  if (stop_skips(k_stop_sky)) return params->sky;
  if (params->sky_params == 0) {
    if (params->sky_is_clear != 0) discard;
    return params->sky;
  }
  SkyParams* sky = (SkyParams*)params->sky_params;
  const float2 ndc = float2(source.x / float(params->width) * 2.0 - 1.0,
                            1.0 - source.y / float(params->height) * 2.0);
  const float3 dir = sky_pixel_direction(sky, params->sky_view, ndc);
  const float3 radiance = sky_background(sky, dir, sky->views[params->sky_view].pixel.x);
  return float4(display_output(radiance * sky_exposure((SkyFrame*)sky->frame), sky->shoulder,
                               pixel, display_target(params)),
                1.0);
}

// The half pass (resolve_half_sun.slang) includes this file for its functions and has an entry
// point of its own; the resolve's two are left out of it.
#ifndef RESOLVE_HALF_PASS
[shader("vertex")]
FullscreenOut vs_fullscreen(uint vertex_id : SV_VertexID) {
  // One triangle covering the viewport: (-1,-1), (3,-1), (-1,3).
  FullscreenOut out;
  const float x = vertex_id == 1 ? 3.0 : -1.0;
  const float y = vertex_id == 2 ? 3.0 : -1.0;
  out.position = float4(x, y, 0.0, 1.0);
  return out;
}
#endif

// One color per (instance, cluster), so two instances of a mesh are told apart in the debug view.
float3 id_color(uint2 entry) {
  const uint h = entry.y * 2654435761u ^ entry.x * 2246822519u;
  return float3((h >> 0) & 255, (h >> 8) & 255, (h >> 16) & 255) / 255.0;
}

// The scene addresses this block reads a hit through, in the shape material.slang takes them.
SceneGeometry geometry_of(ResolveParams* params) {
  SceneGeometry geo;
  geo.clusters = params->clusters;
  geo.mesh = params->mesh;
  geo.triangles = params->triangles;
  geo.instances = params->instances;
  geo.attributes = params->attributes;
  geo.materials = params->materials;
  geo.cluster_materials = params->cluster_materials;
  geo.visible = params->visible;
  geo.normal_pool = params->normal_pool;
  geo.extra = params->extra;
  geo.extra_vertices = params->extra_vertices;
  geo.eye = params->eye;
  return geo;
}

// Where an output pixel of a Panini view reads its rectilinear source (docs/plan/04-renderer.md
// §4.6, experiment E9). The forward map of the Panini projection of parameter d takes a direction
// at azimuth theta and elevation phi from the view axis to
//
//     X = (d + 1) sin(theta) / (d + cos(theta)) = S sin(theta),   S = (d + 1) / (d + cos(theta))
//     Y = S tan(phi)
//
// and the rectilinear source puts the same direction at (tan(theta), tan(phi) / cos(theta)). This
// inverts the first equation — with k = X / (d + 1) it is sin(theta) - k cos(theta) = k d, whose
// solution is theta = atan(k) + asin(k d / sqrt(1 + k^2)) — and forward-maps the result. The
// vertical parameter cancels: the source's normalized y is ndc.y / (S cos(theta)), because the
// output's half-height and the source's are the same tan(fov_y / 2) at theta = 0 and the ratio of
// the two vertical scales is all that is left. At d = 0 the whole map is the identity to within
// the round trip through atan and tan, which is what the d = 0 test measures.
float2 panini_source_ndc(ResolveParams* params, float2 ndc) {
  const float d = params->panini_d;
  const float k = ndc.x * params->panini_x / (d + 1.0);
  const float root = sqrt(1.0 + k * k);
  const float theta = atan(k) + asin(clamp(k * d / root, -1.0, 1.0));
  const float cos_theta = cos(theta);
  const float s = (d + 1.0) / max(d + cos_theta, 1e-6);
  return float2(tan(theta) / params->source_x, ndc.y / max(s * cos_theta, 1e-6));
}

// `candidate_keeps` (alpha_mask.slang), counting the masks the sun's ray samples (`g_sun_masks`)
// for the stop word's counting bit (R115 stage 2).
bool candidate_keeps_counted(MaskTables tables, uint64_t clusters, uint64_t triangles,
                        InstanceDesc instance, uint cluster_index, uint primitive,
                        float2 barycentrics, uint pair, uint2 pixel) {
  if (tables.materials == 0) return true;
  const uint material = pair_material(tables, instance, cluster_index);
  if (!material_is_masked(tables, material)) return true;
  if (!ray_fade_keeps(tables, instance, pair, pixel)) return false;
  if (g_count_sun) ++g_sun_masks;
  ClusterDesc* all = (ClusterDesc*)clusters;
  const float2 uv = hit_uv(tables, triangles, all[cluster_index], primitive, barycentrics);
  return mask_keeps_level0(mask_material(tables, material), uv);
}

// **The sun's casters solid by region and by distance** (gfx::k_shadow_sun_solid_far/_sides;
// renderer.md, "The sun's masks by region and by distance"; R139): whether the sun's ray from
// `origin` takes every caster as opaque. The receiver's distance is its length from this view's
// eye, the frame's origin; the side columns are those of the pixel being shaded (`g_fade_pixel`,
// set by the entry point and the half pass alike). The thresholds are numbers the renderer worked
// out from the tunables and the view, so the test is two compares and no table. The caster's
// height is not known before the traversal, so the distance stands for a canopy of one height per
// scene (the renderer's `renderer.shadow.canopy_m`).
bool sun_casters_solid(ResolveParams* params, float3 origin) {
  const uint rule = params->shadow_flags & (k_shadow_sun_solid_far | k_shadow_sun_solid_sides);
  if (rule == 0u) return false;
  float threshold = (rule & k_shadow_sun_solid_far) != 0 ? params->sun_solid_distance : 1e30;
  if ((rule & k_shadow_sun_solid_sides) != 0 &&
      (g_fade_pixel.x < params->sun_solid_x0 || g_fade_pixel.x >= params->sun_solid_x1)) {
    threshold = min(threshold, params->sun_solid_side_distance);
  }
  const float3 d = origin - params->camera.xyz;
  return dot(d, d) >= threshold * threshold;
}

// Is anything between `origin` and a light `t_max` away in direction `direction`? One ray query
// with the terminate-on-first-hit flag, which is what a shadow ray wants: any hit ends the
// traversal and no hit shader runs. False without the shadow bit, without a scene, when the light
// is below the surface (the BSDF returns nothing there anyway), or when the bias has already
// eaten the whole distance to the light. Both queries trace with the caster bit alone
// (`k_ray_mask_caster`, R110), so an instance the caster policy leaves untraced — drawn by a
// traced picture, built into its structures — is never met by a shadow ray.
bool shadow_ray_blocked(ResolveParams* params, uint bit, float3 origin, float3 direction,
                        float t_max) {
#ifdef RESOLVE_RAY_SHADOWS
  if ((params->shadow_flags & bit) == 0 || params->scene == k_no_scene || t_max <= 0.0) {
    return false;
  }
#ifdef RESOLVE_GI_STEP
  // R450: the bounce's open-sky ray asks with either light's bit (gi_update.slang, `k_gi_traced`)
  // and is the sun's ray from here on. In the cache's modules alone: the resolve's have no test.
  if (bit == (k_shadow_sun | k_shadow_lights)) bit = k_shadow_sun;
#endif
  // R283's diagnostic mask (above): a consumer's rays taken away, lit, at the driver's compile.
  if (bit == k_shadow_sun && diagnosed(k_diagnose_sun)) return false;
  if (bit == k_shadow_lights && diagnosed(k_diagnose_lights)) return false;
  // The half pass's answer for this pixel's block (above): the same question, asked once a block.
  if (bit == k_shadow_sun && g_sun_block != k_half_none) return g_sun_block != 0u;
  const uint flags = RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH;
  RayDesc ray;
  ray.Origin = origin;
  ray.Direction = direction;
  ray.TMin = 0.0;
  ray.TMax = t_max;
  if ((params->shadow_flags & k_shadow_alpha_masks) != 0) {
    // **Alpha-tested casters** (renderer.md, "Alpha-tested geometry"): a masked pair is built
    // non-opaque, so the ray cannot force opacity. Each non-opaque candidate is decided here — a
    // masked pair by its mask at level 0, anything else non-opaque (a shadow caster) as solid — and
    // the first one kept ends the search. A candidate's geometry index is its visible entry (the
    // cluster path the renderer builds; its records carry it).
    MaskTables masks = no_mask_tables();
    masks.materials = params->materials;
    masks.cluster_materials = params->cluster_materials;
    masks.attributes = params->attributes;
    masks.fade = params->fade;
    // **Two-state micromaps** (R120 stage 3; renderer.md, "Opacity micromaps"): with the bit the
    // traversal decides an unknown micro-triangle by its centre sample (the bake's sub-state) and
    // only a triangle without a micromap reaches the loop below. The flag is a run-time operand,
    // set only where the scene baked micromaps on a device with the extension; the module does not
    // declare RayTracingOpacityMicromapEXT, which a device without it would refuse, and the
    // two-state test in alpha_mask_tests.cpp is what shows the driver honours the bit.
    // **Solid by region and by distance** (R139, above): the sun's ray past the receiver's
    // threshold forces its candidates opaque, so the loop below sees none and samples no mask. The
    // two-state bit stays beside it: the micromaps' transparent micro-triangles are culled before
    // the ray's flags apply and an unknown one keeps its centre's answer, so only a masked
    // triangle without a micromap turns solid.
    const uint masked_flags =
        RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH |
        ((params->shadow_flags & k_shadow_micromap_2state) != 0 ? k_ray_flag_force_omm_2_state
                                                                : 0u) |
        (bit == k_shadow_sun && sun_casters_solid(params, origin) ? RAY_FLAG_FORCE_OPAQUE : 0u);
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> masked;
    masked.TraceRayInline(g_scenes[params->scene], masked_flags,
                          k_ray_mask_caster, ray);
    while (masked.Proceed()) {
      if (masked.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE) continue;
      // A rigid form's static structure names the cluster within its mesh instead (renderer.md,
      // "Static structures for rigid forms"; scene.slang, `hit_pair`).
      bool is_static = false;
      const uint2 entry =
          hit_pair(params->visible, params->instances, params->mesh,
                   hit_visible_entry(params->hit_entries, params->instances, masked.CandidateGeometryIndex(), masked.CandidateInstanceID()), masked.CandidateInstanceID(), is_static);
      InstanceDesc* instances = (InstanceDesc*)params->instances;
      const InstanceDesc instance = instances[entry.x];
      // The pair, for the fade's table; read only in a frame with a fade.
      uint pair = 0u;
      if (params->fade != 0) {
        MeshDesc* meshes = (MeshDesc*)params->fade_meshes;
        pair = pair_of(instance, meshes[instance.mesh], entry.y);
      }
      // **The opaque shadow proxy** (renderer.md, "The opaque shadow proxy"; R109): a masked
      // cluster whose baked coverage is at or above the threshold is solid to a shadow ray — its
      // hit is kept without the material, the UVs or the mask, and the search ends there. Only
      // masked clusters carry a byte (anything else non-opaque is solid already), so a cluster
      // with none, or past the table, reads 0 and asks its mask as before. A fading pair still
      // keeps only the pixels its band gives it, as the mask's answer would.
      if (g_count_sun) ++g_sun_candidates;
      if (params->shadow_coverage != 0 && entry.y < params->shadow_coverage_count) {
        uint* coverage = (uint*)params->shadow_coverage;
        const uint byte = (coverage[entry.y >> 2] >> ((entry.y & 3u) * 8u)) & 0xffu;
        if (byte >= params->shadow_opaque_coverage) {
          if (ray_fade_keeps(masks, instance, pair, g_fade_pixel))
            masked.CommitNonOpaqueTriangleHit();
          continue;
        }
      }
      if (candidate_keeps_counted(masks, params->clusters, params->triangles, instance, entry.y,
                             masked.CandidatePrimitiveIndex(),
                             masked.CandidateTriangleBarycentrics(), pair, g_fade_pixel)) {
        masked.CommitNonOpaqueTriangleHit();
      }
    }
    return masked.CommittedStatus() != COMMITTED_NOTHING;
  }
  RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
  query.TraceRayInline(g_scenes[params->scene], flags, k_ray_mask_caster, ray);
  while (query.Proceed()) {
  }
  return query.CommittedStatus() != COMMITTED_NOTHING;
#else
  return false;
#endif
}

// ---- the cascaded shadow maps (docs/subsystems/renderer.md, "Shadows") --------------------------
//
// One 2x2 block of the filter: the four depths a gather returned, compared against the receiver's
// plane at each texel's centre. `z` is the reference at the block's first texel (lowest column,
// lowest row), and `dzdi`/`dzdj` are the plane's depth per texel along the columns and the rows.
// Vulkan's gather order is x = (i0, j1), y = (i1, j1), z = (i1, j0), w = (i0, j0). A texel is lit
// where its caster is no nearer the light than the plane (depth 1 is the light's side).
float shadow_block(float4 g, float z, float dzdi, float dzdj, float wx0, float wx1, float wy0,
                   float wy1) {
  return wx0 * wy0 * step(g.w, z) + wx1 * wy0 * step(g.z, z + dzdi) +
         wx0 * wy1 * step(g.x, z + dzdj) + wx1 * wy1 * step(g.y, z + dzdi + dzdj);
}

// The sun's visibility at `position` through the cascaded depth maps: 1 where it reaches the
// surface, 0 where casters nearer the light cover the whole filter, and the covered fraction in
// between. `geometric` is the triangle's own normal, turned towards the camera.
//
// **Which cascade:** the first whose tile holds the filter's whole footprint and whose depth range
// holds the point. The cascades are nested outwards from the camera, so the first that holds it is
// the finest; a point beyond the last is lit, because there is nothing known about it.
//
// **The filter** is 3x3 bilinear PCF: nine bilinear taps a texel apart, which is a 4x4 texel
// footprint with the separable weights (1 - f, 1, 1, f) / 3 along each axis, f the point's
// fraction of a texel. It is evaluated as four gathers rather than nine comparison samples so
// that every one of the sixteen texels can be compared against its own reference, which is what
// the bias needs.
//
// **The bias is the receiver's plane.** Each texel is compared against the depth the receiver's
// plane has at that texel's centre, read off the geometric normal in the light's frame — which is
// exactly the depth the rasterizer wrote there for the receiver's own triangle — so a flat surface
// never shadows itself at any angle and the kernel's width costs no extra bias. On top of it,
// `ShadowCascade::bias` (a constant in texels of the cascade) covers what is not planar: curvature
// across the footprint, a neighbouring triangle, and the float error between the reconstruction
// and the rasterizer. The slope is clamped at `max_slope`, which only a grazing surface reaches.
//
// **The normal offset is for what is not planar.** The point looked up leaves the surface along
// its geometric normal by `normal_offset` texels of the cascade times (1 - N.L): nothing on a
// surface facing the light, where the receiver's plane is exact, and the whole offset at grazing
// and beyond. Without it a low-poly curved surface shadows itself twice over: in every concave
// crease, where the neighbouring triangle rises above the receiver's plane inside the footprint,
// and along the terminator, where a triangle whose geometric normal just faces away from the sun
// still has a shading normal that faces it. It is kept small — three eighths of a texel by default
// (renderer::k_shadow_normal_offset_texels) — because a shadow ray leaves its surface by one step
// of the receiver's own grid and so sees a crease's self-shadow; a lookup lifted further than the
// footprint's own error lights what the rays shadow (F23: three texels, chosen when the rays left
// by a thousandth of the scene, lit 192–5,247 interior pixels a Khronos sample; docs/subsystems/
// renderer.md, "Cascaded shadow maps", has the counts). With no offset a back-facing surface is
// its own shadow.
float cascade_visibility(ShadowMapParams* maps, float3 position, float3 geometric) {
  const float n_d = dot(geometric, maps->light_dir.xyz);
  if (n_d <= 0.0 && maps->normal_offset <= 0.0) return 0.0;
  const float res = float(maps->resolution);
  const float2 atlas = float2(res * float(maps->tiles), res);
  const float inv_n = 1.0 / max(n_d, 1.0e-4);
  const float slope_r =
      clamp(-dot(geometric, maps->light_right.xyz) * inv_n, -maps->max_slope, maps->max_slope);
  const float slope_u =
      clamp(-dot(geometric, maps->light_up.xyz) * inv_n, -maps->max_slope, maps->max_slope);
  const float lift = maps->normal_offset * saturate(1.0 - n_d);
  for (uint c = 0; c < maps->cascade_count; ++c) {
    const ShadowCascade cascade = maps->cascades[c];
    const float3 lifted = position + geometric * (lift * cascade.texel_world);
    const float4 clip = mul(cascade.view_proj, float4(lifted, 1.0));
    if (clip.z < 0.0 || clip.z > 1.0) continue;
    // Texel-centre coordinates in the tile (texel k's centre is at k); rows run down the tile,
    // because the raster pass that drew it flips the viewport.
    const float2 t = float2((clip.x * 0.5 + 0.5) * res, (0.5 - clip.y * 0.5) * res) - 0.5;
    const float2 base = floor(t);
    if (base.x < 1.0 || base.y < 1.0 || base.x > res - 3.0 || base.y > res - 3.0) continue;
    const float2 f = t - base;
    // Depth per texel along the columns (the light's right) and the rows (its down).
    const float scale = cascade.texel_world / cascade.depth_range;
    const float dzdi = slope_r * scale;
    const float dzdj = -slope_u * scale;
    // The reference at the footprint's first texel, (base - 1, base - 1).
    const float z = clip.z + cascade.bias + dzdi * (base.x - 1.0 - t.x) +
                    dzdj * (base.y - 1.0 - t.y);
    // A gather at a texel corner returns the 2x2 texels around it: these four cover the 4x4.
    // The atlas and its sampler are the same for every pixel of the pass, so the indices are
    // uniform and need no NonUniformResourceIndex.
    const float x0 = float(c) * res + base.x;
    const uint tex = maps->texture;
    const uint smp = maps->sampler;
    const float4 g00 = g_textures[tex].Gather(g_samplers[smp], float2(x0, base.y) / atlas);
    const float4 g10 = g_textures[tex].Gather(g_samplers[smp], float2(x0 + 2.0, base.y) / atlas);
    const float4 g01 = g_textures[tex].Gather(g_samplers[smp], float2(x0, base.y + 2.0) / atlas);
    const float4 g11 =
        g_textures[tex].Gather(g_samplers[smp], float2(x0 + 2.0, base.y + 2.0) / atlas);
    float lit = shadow_block(g00, z, dzdi, dzdj, 1.0 - f.x, 1.0, 1.0 - f.y, 1.0);
    lit += shadow_block(g10, z + 2.0 * dzdi, dzdi, dzdj, 1.0, f.x, 1.0 - f.y, 1.0);
    lit += shadow_block(g01, z + 2.0 * dzdj, dzdi, dzdj, 1.0 - f.x, 1.0, 1.0, f.y);
    lit += shadow_block(g11, z + 2.0 * (dzdi + dzdj), dzdi, dzdj, 1.0, f.x, 1.0, f.y);
    return lit * (1.0 / 9.0);
  }
  return 1.0;
}
#ifndef RESOLVE_RAY_SHADOWS
#include "lamp_shadow_map.slang"  // R461: a spot lamp's own tile of the same atlas
#endif

// **The resolve's shadow query: one function, two implementations** (04 §4.4). How much of a
// light reaches the surface, from 0 (blocked) to 1 (lit). `k_shadow_cascades` in `shadow_flags`
// picks the cascaded maps, which shadow the sun alone and answer a fraction at a penumbra;
// otherwise it is the ray query, which answers 0 or 1 and so leaves every ray-traced picture
// exactly what it was. `position` and `geometric` are the reconstructed surface: the ray leaves
// it offset along the geometric normal by `offset` — `ray_offset`'s, `shadow_bias` plus
// `shadow_bias_steps` of the receiver's own grid — and the map is looked up at it unmoved.
//
// The cascades are drawn from one light, `ShadowMapParams::light`: the sun (0) — every map before a
// sky was, and the only one the lights array ever had — or, on a sky's night, the moon, a
// directional light of the array (`owner` is the light's index plus one, 0 for the sun). Any other
// light is lit, but for a spot lamp the frame drew a map of its own (R461; lamp_shadow_map.slang).
//
// **Rays near, maps far** (`k_shadow_hybrid` beside `k_shadow_cascades`; renderer.md, "Rays near,
// maps far"): the surface's distance from this view's eye picks the implementation — the ray
// nearer than `shadow_ray_distance`, the maps past it plus `shadow_ray_band`, and between them
// the two visibilities blended by distance, so a shadow crossing the band fades from one answer to
// the other rather than stepping as the camera moves. A pixel asks only what its weight needs: a
// near pixel traces and reads no map, a far one reads the maps and traces nothing, so near the eye
// the picture is the rays' to the byte and far from it the maps'.
float map_visibility(ResolveParams* params, uint owner, float3 position, float3 geometric) {
  if (params->shadow_maps == 0) return 1.0;
  ShadowMapParams* maps = (ShadowMapParams*)params->shadow_maps;
  if (maps->light != owner) {
#ifndef RESOLVE_RAY_SHADOWS
    // R461: a lamp's own map, where the frame drew it one; folded out without the constant.
    if (k_scene_lamp_maps)
      return lamp_map_visibility(params->shadow_maps, owner, position, geometric);
#endif
    return 1.0;
  }
  return cascade_visibility(maps, position, geometric);
}

// The maps' share at `position`: gfx::shadow_hybrid_weight, operation for operation.
float hybrid_weight(ResolveParams* params, float3 position) {
  const float d = length(position - params->camera.xyz);
  const float traced = params->shadow_ray_distance;
  const float band = params->shadow_ray_band;
  if (d <= traced) return 0.0;
  if (!(band > 0.0) || d >= traced + band) return 1.0;
  return (d - traced) / band;
}

// **Where a light's ray is aimed** (R455; sun_disc.slang; docs/experiments/sun-disc-shadows.md):
// `direction`, or with the constant and a frame's word the pixel's and the frame's point of the
// sun's disc (`owner` 0) or of the moon's lit part (a directional light of the array, which under a
// sky is the moon alone). A scene that names no sky has no disc and keeps the middle. Only the ray
// turns: the surface's offset, the side a leaf's ray leaves from, the shading and the maps take the
// light's own direction. The pixel is `g_fade_pixel`, which the half pass sets to its block's own,
// so a pixel's ray is one ray whichever pass asks it.
float3 disc_aimed(ResolveParams* params, uint owner, float3 direction) {
  if (k_sun_disc == 0u) return direction;
  const uint word = params->sun_disc_word;
  if (word == 0u || params->sky_params == 0) return direction;
  SkyParams* sky = (SkyParams*)params->sky_params;
  const float2 xi = sun_disc_xi(word, g_fade_pixel);
  const float share = sun_disc_share(word);
  if (owner == 0u) return sun_disc_direction(sky, direction, xi, share);
  ResolveLight* lights = (ResolveLight*)params->lights;
  if (lights[owner - 1u].direction_type.w < 1.5) return direction;
  return moon_disc_direction(sky, direction, xi, share);
}

// `given` (R283, the sun pass): the ray's answer is `given_blocked`, which the sun pass found for
// this pixel with this function's own origin and `shadow_ray_blocked`, so no ray is asked here; the
// maps and the blend are the same. Every caller passes `given` from the specialization constant, so
// a pipeline without the sun pass has the ray and one with it has none.
float shadow_visibility_given(ResolveParams* params, uint bit, uint owner, float3 position,
                              float3 geometric, float offset, float3 direction, float t_max,
                              bool given, bool given_blocked) {
  if ((params->shadow_flags & bit) == 0) return 1.0;
  float maps_share = 0.0;
  if ((params->shadow_flags & k_shadow_cascades) != 0) {
    maps_share = (params->shadow_flags & k_shadow_hybrid) != 0 ? hybrid_weight(params, position)
                                                               : 1.0;
    if (maps_share >= 1.0) return map_visibility(params, owner, position, geometric);
  }
  float ray = given_blocked ? 0.0 : 1.0;
  if (!given) {
    const float3 origin = position + geometric * offset;
    const float3 aimed = disc_aimed(params, owner, direction);
    ray = shadow_ray_blocked(params, bit, origin, aimed, t_max) ? 0.0 : 1.0;
  }
  if (maps_share <= 0.0) return ray;
  return lerp(ray, map_visibility(params, owner, position, geometric), maps_share);
}
float shadow_visibility(ResolveParams* params, uint bit, uint owner, float3 position,
                        float3 geometric, float offset, float3 direction, float t_max) {
  return shadow_visibility_given(params, bit, owner, position, geometric, offset, direction, t_max,
                                 false, false);
}

// **The sun pass's answer** for this view's `pixel` (R283; resolve_half_sun.slang, `sun_pass_main`):
// a bit a pixel, 1 where the sun's ray from the pixel's own surface is blocked, in rows of
// `(width + 31) / 32` words. R288: the mask lies behind the half pass's blocks in the view's one
// buffer at `ResolveParams::half_sun` — a word a 2x2 block first, then the mask — so a frame can
// hold both answers and the block's address and the row's layout are unchanged.
uint* sun_pass_mask(ResolveParams* params) {
  const uint blocks = ((params->width + 1u) >> 1) * ((params->height + 1u) >> 1);
  return (uint*)(params->half_sun + uint64_t(blocks) * 4u);
}
bool sun_pass_blocked(ResolveParams* params, uint2 pixel) {
  const uint pitch = (params->width + 31u) >> 5;
  const uint word = sun_pass_mask(params)[pixel.y * pitch + (pixel.x >> 5)];
  return ((word >> (pixel.x & 31u)) & 1u) != 0u;
}
// **Both answers in one buffer** (R288): the pixel's own sun answer under the sun pass. Where the
// half pass took this pixel's block for its pair, the block's — exactly where the resolve without
// the switch takes it (`half_sun_answer`), so a wide frame's side columns are the half pass's
// picture with the switch on or off — and the pass's bit everywhere else, which is every pixel the
// resolve would have traced itself; the pass asks no ray for a taken block's pixel. A view the half
// pass leaves at full rate names every column full rate (`half_x0` 0, `half_x1` its width), so
// there this is the bit alone.
bool sun_pass_said_blocked(ResolveParams* params, uint2 pixel, uint pair) {
  const uint block = half_sun_answer(params, pixel, pair);
  if (block != k_half_none) return block != 0u;
  return sun_pass_blocked(params, pixel);
}

// **The sun's contact shadow in the grass** (G249 candidate c; gfx::ResolveParams::sward_contact_*;
// docs/experiments/grass-shadows-g249.md). A receiver — a field-kind pixel (the caster policy's
// untraced at rest: the sward, the meadow's drifts and the other `{false, 1, true}` species) or a
// terrain layer's — within the reach of the eye marches towards the sun through this view's
// visibility buffer, and a sample that lies behind a field-kind surface by more than nothing and at
// most the thickness takes the sun away: the blades' own shadow on one another and on the ground,
// from the blades this frame drew, so it moves as they do, on every tier. The march starts a pixel's
// interleaved-gradient offset into its first step (Jimenez 2014). The projection is the renderer's
// infinite reversed one, so a depth word d is `near / d` metres and the thickness is metres of view
// depth at any range. **The receiver's own sheet is no occluder**: a hit whose point, on the
// sample's line of sight at the surface's depth, lies within the receiver's plane by one pixel's
// width there (or, for a field-kind receiver, a quarter of the thickness) is skipped, so a blade
// lit through itself and seen from its dark side keeps its sun, and its neighbours still shadow it.
float sward_contact(ResolveParams* params, InstanceDesc instance, uint material_flags,
                    float3 position, float3 geometric, uint2 pixel) {
  if (!(params->sward_contact_m > 0.0)) return 1.0;
  const uint field = k_instance_untraced | k_instance_shadow_rest;
  const bool field_receiver = (instance.flags & field) == field;
  // 512: k_material_terrain_layers, whose name only the terrain variant includes.
  if (!field_receiver && (material_flags & 512u) == 0) return 1.0;
  const float3 at = position - params->camera.xyz;
  if (dot(at, at) > params->sward_contact_reach_m * params->sward_contact_reach_m) return 1.0;
  const float near = mul(params->view_proj, float4(0.0, 0.0, 0.0, 1.0)).z;
  // A pixel's width in metres per metre of view depth: 2 / (height * P11), P11 the length of the
  // view-projection's second row (the view is a rotation; a jitter's term there is negligible).
  const float pixel_m = 2.0 / (float(params->height) * length(params->view_proj[1].xyz));
  const float sheet = field_receiver ? 0.25 * params->sward_contact_thickness_m : 0.0;
  const uint steps = max(params->sward_contact_steps, 1u);
  const float step = params->sward_contact_m / float(steps);
  const float jitter = frac(52.9829189 * frac(dot(float2(pixel), float2(0.06711056, 0.00583715))));
  uint64_t* visibility = (uint64_t*)params->visibility;
  InstanceDesc* instances = (InstanceDesc*)params->instances;
  for (uint i = 0; i < steps; ++i) {
    const float3 q = at + params->sun.xyz * (step * (float(i) + jitter));
    const float4 c = mul(params->view_proj, float4(q, 0.0));
    if (!(c.w > 1e-4)) break;
    const float2 p = float2((c.x / c.w * 0.5 + 0.5) * float(params->width),
                            (0.5 - c.y / c.w * 0.5) * float(params->height));
    if (!(p.x >= 0.0 && p.y >= 0.0 && p.x < float(params->width) && p.y < float(params->height)))
      break;
    const uint2 hit_px = uint2(p);
    if (all(hit_px == pixel)) continue;
    const uint64_t word = visibility[hit_px.y * params->width + hit_px.x];
    const float depth = asfloat(uint(word >> 32));
    if (word == 0 || !(depth > 0.0)) continue;
    const float surface = near / depth;
    const float gap = c.w - surface;
    if (!(gap > 0.0) || gap > params->sward_contact_thickness_m) continue;
    const uint pair = uint(word & 0xffffffffu) >> 8;
    const uint owner = params->pairs != 0
                           ? ((uint2*)params->pairs)[pair].x
                           : visible_entry(params->visible, entry_of_pair(params->pair_entries, pair)).x;
    if ((instances[owner].flags & field) != field) continue;
    const float3 hit = q * (surface / c.w);
    if (abs(dot(hit - at, geometric)) <= max(pixel_m * c.w, sheet)) continue;
    return 0.0;
  }
  return 1.0;
}

// **Whether the maps answer for the drawn blades here** (G304): the cascade `cascade_visibility`
// samples for this surface is one of the `nearest` an instance's caster policy casts into (0: every
// cascade). Its containment test, line for line — the lift, the depth range, the footprint's base —
// and no gather: the two are kept in step, or the law and the maps disagree in a band one footprint
// wide at the cascade's edge. No cascade holds the surface: nothing is drawn there, none.
bool canopy_blades_mapped(ShadowMapParams* maps, uint nearest, float3 position, float3 geometric) {
  const float res = float(maps->resolution);
  const float lift =
      maps->normal_offset * saturate(1.0 - dot(geometric, maps->light_dir.xyz));
  const uint cascades = nearest == 0u ? maps->cascade_count : min(nearest, maps->cascade_count);
  for (uint c = 0; c < cascades; ++c) {
    const ShadowCascade cascade = maps->cascades[c];
    const float3 lifted = position + geometric * (lift * cascade.texel_world);
    const float4 clip = mul(cascade.view_proj, float4(lifted, 1.0));
    if (clip.z < 0.0 || clip.z > 1.0) continue;
    const float2 t = float2((clip.x * 0.5 + 0.5) * res, (0.5 - clip.y * 0.5) * res) - 0.5;
    const float2 base = floor(t);
    if (base.x < 1.0 || base.y < 1.0 || base.x > res - 3.0 || base.y > res - 3.0) continue;
    return true;
  }
  return false;
}
// The share of this pixel's sun query in which its instance's drawn blades cast, 0 to 1: the split
// `shadow_visibility_given` makes, over where each implementation has the blades. The rays meet
// them inside `canopy_caster_m` of the instance's origin (`near_field_caster`, the top level's own
// test); the maps hold them in the cascades their policy names. `geometric`: the shadow query's.
float canopy_drawn_cast(ResolveParams* params, InstanceDesc instance, float3 position,
                        float3 geometric) {
  if ((params->shadow_flags & k_shadow_sun) == 0u) return 0.0;
  float maps_share = 0.0;
  if ((params->shadow_flags & k_shadow_cascades) != 0u) {
    maps_share = (params->shadow_flags & k_shadow_hybrid) != 0u ? hybrid_weight(params, position)
                                                                : 1.0;
  }
  float cast = 0.0;
  if (maps_share < 1.0 && near_field_caster(instance, params->canopy_caster_m,
                                            instance_from_eye(instance, params->eye))) {
    cast = 1.0 - maps_share;
  }
  if (maps_share > 0.0 && params->shadow_maps != 0) {
    ShadowMapParams* maps = (ShadowMapParams*)params->shadow_maps;
    // The instance flags hold n + 1 for the n nearest, 0 for every cascade; n = 0 casts into none.
    const uint policy = (instance.flags & k_instance_cascade_mask) >> k_instance_cascade_shift;
    if (maps->light == 0u && policy != 1u &&
        canopy_blades_mapped(maps, policy == 0u ? 0u : policy - 1u, position, geometric)) {
      cast += maps_share;
    }
  }
  return cast;
}
// The leaf area over Campbell's denominator this pixel's law takes (gfx::canopy_leaf_area,
// operation for operation): a mesh that states its canopy takes its own, less the blades it draws
// in the share of the sun query where they cast; one that states none, the scene's.
float canopy_leaf_area(ResolveParams* params, InstanceDesc instance, float3 position,
                       float3 geometric) {
  if (params->canopy_areas == 0 || instance.mesh >= params->canopy_area_count) {
    return params->canopy_lai_over_d;
  }
  const float2 area = ((float2*)params->canopy_areas)[instance.mesh];
  if (!(area.x > 0.0)) return params->canopy_lai_over_d;
  return area.x + (area.y - area.x) * canopy_drawn_cast(params, instance, position, geometric);
}
// **The canopy's own attenuation** (G250, G249 candidate a; gfx::ResolveParams::sward_motion and
// canopy_*; canopy.slang; docs/experiments/grass-shadows-g249.md, "12. The canopy's own attenuation
// (G250)"). A drawn sward carries 0.07 to 3.53 of its canopy's 1.5 to 4.0 leaf area (the kinds:
// grass-kinds.md, section 6), so the sun reaches most of their bases as it reaches no real
// sward's; beside the near casters the scene's one number is refused (`sward_canopy_lai`), and only
// a mesh that states its own drawn and whole leaf area takes the law (G304). A field-kind pixel
// (the caster policy's `{false, 1, true}`) whose mesh carries a motion contract takes the sun times
// the gap law for the leaf area above it: the canopy's, `canopy_leaf_area`'s, times its patch's
// density share where the point stands (`handoff_density_at`, G272 and G278), times the share of it
// above the point, `1 - h`, h the point's arc fraction along its blade (the motion record's high
// half, 0 at the root and 1 at the tip: leaf area spread evenly over the height, the page's
// stand-in), at the sun's elevation over the patch's own plane (its mesh's +y through the
// instance). A mesh whose three corners carry no record (a rigid field species: litter) asks
// nothing, nor does a pixel with the switch at 0: both return exactly 1, so the sun they multiply
// keeps its bytes. It reads the frame's posed triangle only for the point's place in the patch; the
// share above is the rest record's, which travels with the blade as it bends. `position` and
// `geometric` are the shadow query's, for where the drawn blades cast.
float sward_canopy(ResolveParams* params, InstanceDesc instance, TriangleFetch tri, float3 b,
                   float3 position, float3 geometric) {
  // gfx::k_resolve_diagnose_canopy: a pipeline made with the leaf area at 0 folds all of this out.
  if ((k_resolve_diagnose & k_diagnose_canopy) == 0u) return 1.0;
  if (params->sward_motion == 0) return 1.0;
  const uint field = k_instance_untraced | k_instance_shadow_rest;
  if ((instance.flags & field) != field) return 1.0;
  const float lai_over_d = canopy_leaf_area(params, instance, position, geometric);
  if (!(lai_over_d > 0.0)) return 1.0;
  // A vertex past the stream's records (one the load did not upload) reads as no contract.
  const uint last = max(tri.local[0], max(tri.local[1], tri.local[2]));
  if (last >= params->sward_motion_vertices) return 1.0;
  uint* motion = (uint*)params->sward_motion;
  const uint r0 = motion[tri.local[0]];
  const uint r1 = motion[tri.local[1]];
  const uint r2 = motion[tri.local[2]];
  if ((r0 | r1 | r2) == 0u) return 1.0;
  const float height =
      (b.x * float(r0 >> 16) + b.y * float(r1 >> 16) + b.z * float(r2 >> 16)) * (1.0 / 65535.0);
  const float3 in_mesh = b.x * tri.in_mesh[0] + b.y * tri.in_mesh[1] + b.z * tri.in_mesh[2];
  const float share = handoff_density_at(instance, in_mesh.xz);
  const float3 up =
      normalize(float3(instance.rows[0].y, instance.rows[1].y, instance.rows[2].y));
  return canopy_gap(lai_over_d * share, k_canopy_chi, dot(up, params->sun.xyz),
                    saturate(1.0 - height));
}

// **The sward vertex's own shade** (G245; sward_shade.slang; docs/experiments/grass-kinds.md, "The
// vertex's own shade"): what the pixel's triangle's three records say of its albedo and of the
// sky's share. Asked of every mesh by its vertices alone, so the record the asset carries decides;
// a vertex past the stream (a terrain ring's, a tile's mesh that came later) or of a mesh with no
// record is neutral. It reads the triangle's scene-wide vertices, which every rasterizer, the ray
// path and the drawn-only draw over it name through the one visibility word, and which a deformed
// instance keeps as it bends, so every tier reads the same three words. **The occlusion is gone
// where the instance's own hand-off band starts** (`InstanceDesc::band`, which the scene gave it:
// G136), whichever of the two forms it is, and at the constant's distance for an instance with no
// role, whose band says nothing of a distance (gfx::sward_shade_end_m is this choice on the CPU).
// A streamed scene's records are laid out by its page slots' vertices, which are the ones its
// triangles name (`GpuScene::sward_shade`, G313).
SwardShade sward_vertex_shade(ResolveParams* params, InstanceDesc instance, TriangleFetch tri,
                              float3 b, float distance_m) {
  if (k_sward_shade_fade == 0u || params->sward_shade == 0) return sward_shade_none();
  const uint last = max(tri.local[0], max(tri.local[1], tri.local[2]));
  if (last >= params->sward_shade_vertices) return sward_shade_none();
  uint* records = (uint*)params->sward_shade;
  const float end_m = (instance.flags & k_instance_handoff_mask) != 0u
                          ? handoff_from(instance)
                          : sward_shade_fade_end(k_sward_shade_fade);
  return sward_shade_at(records[tri.local[0]], records[tri.local[1]], records[tri.local[2]], b,
                        sward_shade_weight(end_m, distance_m));
}

// **Whether a pixel is a sward's card** (G305; sward_card.slang; docs/experiments/grass-sward.md,
// "The card's law (G305)"), from what its asset declares and never from what made it: an instance
// of the field kind (`sward_canopy`'s test) whose triangle carries a sward's vertex records, a
// corner at least away from the neutral one, under a material with a normal map, which in such a
// mesh is the picture of the blades the card stands for; a modelled blade has its own normals and
// none. The cards that page's "What is not told" lists stay the planes they were.
bool sward_card_pixel(ResolveParams* params, InstanceDesc instance, TriangleFetch tri,
                      ResolveMaterial material) {
  if (k_sward_card_law == 0u || params->sward_shade == 0) return false;
  if (material.normal_texture == k_no_texture) return false;
  const uint field = k_instance_untraced | k_instance_shadow_rest;
  if ((instance.flags & field) != field) return false;
  const uint last = max(tri.local[0], max(tri.local[1], tri.local[2]));
  if (last >= params->sward_shade_vertices) return false;
  uint* records = (uint*)params->sward_shade;
  return records[tri.local[0]] != k_sward_shade_neutral ||
         records[tri.local[1]] != k_sward_shade_neutral ||
         records[tri.local[2]] != k_sward_shade_neutral;
}

// The hemisphere ambient along `x` and along `-x` before the scene's cache scales it — the sky's
// harmonics, or the stand-in's two halves, as `fs_resolve` takes it for the shading normal — from
// one evaluation: the harmonics' even part (orders 0 and 2) is the same at `x` and `-x` and their
// odd part (order 1) changes sign, so `along` is even + odd and `against` even - odd, each clamped
// at zero as `sky_ambient` clamps, and equal to two calls of it but for the order of the sums. The
// stand-in is linear in the normal's height, its even part the halves' mean. Foliage (R164) asks
// its back and the view's two directions this way (brdf.slang, `brdf_foliage_ambient`): two
// evaluations where three calls were (R164-2).
// brdf.slang's foliage functions with the material's two shares read from its flags word at the
// call (material.slang, `material_foliage_transmit`/`_spread`), so `fs_resolve` holds no float of
// them across its stages (R164-2).
bool foliage_lights(ResolveMaterial material, BrdfSurface s, float3 light_dir) {
  return brdf_foliage_lights(s, light_dir, material_foliage_transmit(material),
                             material_foliage_spread(material));
}
// `brdf_foliage_direct` from the sheet's `direct` (`brdf_direct` at the same radiance, which every
// pixel has evaluated already) and foliage's diffuse beside it: one GGX lobe, not two.
float3 foliage_direct(ResolveMaterial material, BrdfSurface s, float3 light_dir, float3 radiance,
                      float3 direct) {
  const float spread = material_foliage_spread(material);
  return (1.0 - spread) * direct +
         brdf_foliage_diffuse_cos(s, light_dir, material_foliage_transmit(material), spread) *
             radiance;
}

void foliage_raw_ambient_pair(ResolveParams* params, SkyParams* sky, bool has_sky, float3 x,
                              out float3 along, out float3 against) {
  float3 even;
  float3 odd;
  if (has_sky) {
    SkyFrame* frame = (SkyFrame*)sky->frame;
    float basis[9];
    sky_sh_basis(x, basis);
    even = frame->sh[0].rgb * basis[0];
    for (uint i = 4; i < 9; ++i) even += frame->sh[i].rgb * basis[i];
    odd = frame->sh[1].rgb * basis[1] + frame->sh[2].rgb * basis[2] + frame->sh[3].rgb * basis[3];
  } else {
    const float3 sky_half = sky_radiance(params->sky.rgb);
    const float3 ground = ground_radiance(params->sky.rgb, params->ground.rgb, params->sun);
    even = 0.5 * (sky_half + ground);
    odd = 0.5 * (sky_half - ground) * x.y;
  }
  along = max(even + odd, float3(0.0));
  against = max(even - odd, float3(0.0));
}

// R458: the ambient along the indirect highlight's own lobe (highlight_occlusion.slang), scaled by
// what the scene let through at the normal: `ambient` over the hemisphere it was scaled from, which
// is evaluated again here for the reason foliage's is (R164-2).
float3 highlight_ambient(ResolveParams* params, SkyParams* sky, bool has_sky, BrdfSurface s,
                         float n_dot_v, float3 ambient) {
  const float3 lobe = highlight_direction(s.normal, s.view, n_dot_v, brdf_alpha(s.roughness));
  float3 raw_normal, raw_along, against;
  foliage_raw_ambient_pair(params, sky, has_sky, s.normal, raw_normal, against);
  foliage_raw_ambient_pair(params, sky, has_sky, lobe, raw_along, against);
  const float3 gain =
      select(raw_normal > float3(1e-9), ambient / max(raw_normal, float3(1e-9)), float3(1.0));
  return gain * raw_along;
}

// R539: the light the lobe itself gathers from a sky over a ground (highlight_horizon.slang),
// scaled by what the scene let through at the normal as the read above is. The sky is one radiance
// over the lobe, the frame's table along its direction, or at the horizon under one that looks
// down; the ground is the one radiance the ambient's lower half has. The frame's up is +y.
float3 highlight_horizon_ambient(ResolveParams* params, SkyParams* sky, bool has_sky, BrdfSurface s,
                                 float n_dot_v, float3 ambient) {
  const float alpha = brdf_alpha(s.roughness);
  const HighlightHorizonFrame frame =
      highlight_horizon_frame(s.normal, s.view, float3(0.0, 1.0, 0.0));
  const float share = highlight_horizon_share(frame, brdf_surface_f0(s), alpha);
  float3 over, under;
  if (has_sky) {
    const float3 lobe = highlight_direction(s.normal, s.view, n_dot_v, alpha);
    over = sky_environment(sky, (SkyFrame*)sky->frame, highlight_horizon_sky_direction(lobe));
    under = ((SkyFrame*)sky->frame)->ground.rgb;
  } else {
    over = sky_radiance(params->sky.rgb);
    under = ground_radiance(params->sky.rgb, params->ground.rgb, params->sun);
  }
  float3 raw_normal, against;
  foliage_raw_ambient_pair(params, sky, has_sky, s.normal, raw_normal, against);
  const float3 gain =
      select(raw_normal > float3(1e-9), ambient / max(raw_normal, float3(1e-9)), float3(1.0));
  return gain * lerp(under, over, share);
}

// **A water pixel** (water.slang; docs/subsystems/water.md, "Shading"): the waves' normal at the
// body-local point — the surface point less the instance's own place in the frame, so the waves
// belong to the body and not to the eye or the world (ADR-0053) — faded by this pixel's footprint
// (the reconstruction's own derivatives, as the ground's detail takes them); the sun as the opaque
// path takes it, through the same shadow query on the flat surface; the ambient of a level
// surface; the sky along the reflected view, or the stand-in's clear colour without a sky. What it
// returns is the surface's radiance, before the air between it and the eye. Only the water modules
// have it (RESOLVE_WATER, above).
#ifdef RESOLVE_WATER
// The reflection of the scene (R129; water_reflect.slang): the ray-traced water modules alone.
#ifdef RESOLVE_RAY_SHADOWS
#include "water_reflect.slang"
#include "water_refract.slang"  // S86: what is under the water
#endif
#ifdef RESOLVE_WATER_MARCH
#include "water_march.slang"  // R462: the untraced `_march` modules alone
#endif
#include "wet_reach.slang"  // R330: where the wet ground's walk can find anything
#include "water_ground.slang"  // R344: that walk, one function with the reference path tracer
#include "water_whitecaps.slang"  // W133: the open sea's white by the wind
// **What the scene lets through reaches under the water** (W161; water.md, "Translucent by
// volume"): every ambient term the water takes — the bed's light and the volume's scattered light
// coming down through the surface, the foam's, the white's — is the hemisphere `harmonics` scaled
// by the world-space cache's cells round the **surface point**, through the same `scene_ambient`
// the opaque ground beside it reads (renderer.md, "Indirect light: the world-space cache"). The
// surface point and not the bed's: the bed's light came in through the surface, so what the
// scene's structures let through is what reaches the surface, and the cells are filled from the
// frame's own pixels, among which the bed, behind the surface, is not. Where the frame reads no
// cache it returns `harmonics` to the bit, so the picture is the bytes it was.
float3 water_scene_ambient(ResolveParams* params, Surface s, float3 normal, float3 harmonics) {
  return scene_ambient(params->gi_cells, params->gi_flags, params->gi_count,
                       params->gi_cell_scale, params->eye, s.position,
                       length(s.position - params->camera.xyz), normal, harmonics,
                       scene_ambient_seed(g_fade_pixel, params->gi_frame, k_ambient_seed_water));
}

// **The film's mirror** (S99, W164; water.md, "One count of the top"): the light a film of water on
// the ground reflects along the mirrored view, the sky there (or the scene, where the module
// traces) by water's F0 at the film's roughness, the film lying on the ground's `normal`. One
// function for the filmed ground in air and the bared bottom inside a body's mesh, so the pixel and
// not only its bed is one at the mesh's edge; the film's way out (`wet_ground_top`) is taken at the
// same normal and cosine, what is not reflected being what is transmitted. The caller weights it
// by the film's share. Its two halves, the sky along the mirrored view and the film's Fresnel over
// what came back, are functions of their own so the volume tier can trace the mirror in the same
// written-out call as its top's reflection (R418, below).
float3 wet_film_sky(ResolveParams* params, SkyParams* sky, bool has_sky, float3 r) {
  float3 reflected = params->sky.rgb;
  if (has_sky) reflected = sky_environment(sky, (SkyFrame*)sky->frame, r);
  return reflected;
}
// The second half, `wet_film_weigh`, is water_ground.slang's.
float3 wet_film_mirror(ResolveParams* params, SkyParams* sky, bool has_sky, Surface s,
                       float3 normal, float3 view, float roughness, float ray_bias) {
  const float3 r = reflect(-view, normal);
  float3 reflected = wet_film_sky(params, sky, has_sky, r);
#ifdef RESOLVE_RAY_SHADOWS
  reflected = water_reflection(params, s, r, ray_bias, reflected, false);
#endif
  return wet_film_weigh(reflected, normal, view, roughness);
}

// **The volume tier** (`k_material_water_volume`; water.slang, "the volume tier"): what is under
// the surface, seen through it. The refracted view is marched against the body's depth map, the
// ground as a height field (`water_path_map`; water.md, "The depth map"), so it lands on the
// ground and not on the water mesh's triangles, whose rings and fan the eye saw in the bottom
// when it ran to the triangle's plane of its corners' depths — which is what a body with no map
// still does; the ground's colour there is the terrain
// material's, at the point's place in its UV frame, which the optics carry as the body's centre's
// UV and the UV a metre. The sun reaches the bottom refracted at the level surface, shadowed where
// that ray leaves the surface (the shadow query at the bottom itself would find the water's own
// surface over it, which casts as every surface does), and every position handed to a query is
// in the frame's space, from body-local metres plus the instance's own place: none is a world
// coordinate.
//
// `index` is the water material's place in the table (its optics are the entry after it), `slope`
// the bottom's slope over body-local (x, z) where there is no map, and `edge` what the shore fades
// by (`water_edge`). The open sea's plane (`open_water_pixel`) shades through it too.
float3 water_pixel_volume(ResolveParams* params, SceneGeometry geo, InstanceDesc instance,
                          uint index, float2 slope, float3 dp_dx, float3 dp_dy, Surface s,
                          float3 local, float3 n, float3 view, WaterParams w, float ray_bias,
                          float depth, bool has_map, WaterDepthMap map, float edge, float foam,
                          float bared_s = 0.0, float bared_film = 0.0) {
  // `bared_s` (S99): a pixel the swash's backwash or the falling tide has bared is the ground's own
  // material at its saturation (wet_ground.slang), not a fixed sand's; 0 for every other pixel.
  // `bared_film`: the film the clock leaves there, as the ground's own pixels beside it take it.
  //
  // **The water's top is counted once** (W164; water.md, "One count of the top"): a pixel with depth
  // is a bed under standing water, its albedo the ground's at a whole weight whatever its porosity,
  // and the top is the tier's (level, at the vertical) in the share `top` it draws one — the shore's
  // fade, `water_radiance_volume`'s — and in the rest a film's on the bed: the way out at the bed's
  // own normal in its albedo (`wet_ground_bed`), the way in by `water_volume`, and the film's mirror
  // (`wet_film_mirror`). A bared pixel is that rest whole: filmed ground in air, as beside the mesh.
  const bool under_water = depth > 0.0;
  const float top =
      under_water ? (w.shore > 0.0 ? clamp(edge / w.shore, 0.0, 1.0) : 1.0) : 0.0;
  const float wet_s = under_water ? 1.0 : bared_s;
  const float wet_film = under_water ? 1.0 : bared_film;
  ResolveMaterial* materials = (ResolveMaterial*)geo.materials;
  const WaterOptics o = water_optics_of(materials[index + 1]);
  WaterPath path;
  float3 n_b;
  if (has_map) {
    // The ground as a height field: the refracted view marched against the body's depth map.
    path = water_path_map(map, local.xz, n, view, depth, n_b);
  } else {
    path = water_path(n, view, depth, slope);
    n_b = normalize(float3(slope.x, 1.0, slope.y));
  }
  const float3 bottom = local + path.t * path.length;
  float3 albedo = w.shallow;
#ifdef RESOLVE_WATER_REFLECT_PASS
  // R380: the pass asks the bed for the film's mirror alone (its normal there, `n_b`), so not where
  // the tier's top is whole or the bed dry, which is where that mirror weighs nothing. The
  // resolve's line stands apart as it was, so the modules that trace nothing keep their source.
  if (top < 1.0 && wet_s > 0.0 && o.ground != k_water_no_ground) {
#else
  if (o.ground != k_water_no_ground) {
#endif
    const float2 uv = o.ground_uv + bottom.xz * o.ground_uv_per_m;
    albedo = water_ground_albedo(materials[o.ground], uv, dp_dx.xz * o.ground_uv_per_m,
                                 dp_dy.xz * o.ground_uv_per_m);
    bool layered = false;
#ifdef MATERIAL_TERRAIN
    if ((materials[o.ground].flags & k_material_terrain_layers) != 0) {
      float3 bottom_normal;
      const float3 point = bottom + instance_from_eye(instance, params->eye);
      const MaterialSample sampled = sample_terrain_material(
          geo, materials[o.ground], uv, dp_dx.xz * o.ground_uv_per_m,
          dp_dy.xz * o.ground_uv_per_m, point, n_b, dp_dx, dp_dy,
          length(point - params->camera.xyz), true, bottom_normal, true, wet_s, wet_film);
      albedo = sampled.albedo;
      n_b = bottom_normal;
      layered = true;
    }
#endif
    if (!layered) albedo = wet_ground_albedo(albedo, wet_s, 0.5, wet_film);
  } else {
    albedo = wet_ground_albedo(albedo, wet_s, 0.5, wet_film);
  }
  // The film on the bed: its share, and the view's cosine with the bed's normal.
  const float bed_film = wet_s > 0.0 ? wet_ground_film(wet_s, wet_film) : 0.0;
  const float cos_bed = max(dot(n_b, view), k_min_n_dot_v);
  if (under_water) {
    albedo = wet_ground_bed(albedo, top, cos_bed);
  } else if (wet_s > 0.0) {
    albedo = wet_ground_film_top(albedo, bed_film, cos_bed);
  }
#ifdef RESOLVE_WATER_REFLECT_PASS
  // R380: the two rays the loop below traces, by its own conditions, said and not traced; the rest
  // of the tier (the sun's queries, the ambient, the volume, the refraction) is the resolve's.
  if (top > 0.0) water_reflect_ask(s, ray_bias, 0u, water_reflected(n, view));
  if (bed_film * (1.0 - top) > 0.0) water_reflect_ask(s, ray_bias, 1u, reflect(-view, n_b));
  return float3(0.0);
#else
  SkyParams* sky = (SkyParams*)params->sky_params;
  const bool has_sky = params->sky_params != 0;
  float3 sun = float3(0.0);
  float sun_surface = 0.0;
  float sun_bottom = 0.0;
  if (dot(s.normal, params->sun.xyz) > 0.0) {
    sun = float3(params->sun.w);
    if (has_sky) sun = sky_light_at(sky, s.position, params->sun.xyz, sky->sun_illuminance.rgb);
    sun_surface = shadow_visibility(params, k_shadow_sun, 0u, s.position, s.geometric, ray_bias,
                                    params->sun.xyz, 1e30);
    float cos_l;
    const float3 l = water_sun_under(params->sun.xyz, cos_l);
    const float3 exit = bottom + l * (path.depth / cos_l);
    sun_bottom = shadow_visibility(params, k_shadow_sun, 0u,
                                   float3(exit.x, local.y, exit.z) +
                                       instance_from_eye(instance, params->eye),
                                   s.geometric, ray_bias, params->sun.xyz, 1e30);
    // In the shallows the bottom's shadow is the surface's: where the ray leaves the surface is a
    // few centimetres off, and at the waterline it is over the bank, under the sand, which would
    // shadow the shore's last centimetres in a dashed line along the mesh's edge.
    sun_bottom = lerp(sun_surface, sun_bottom, clamp(path.depth / k_water_calm_depth, 0.0, 1.0));
  }
  float3 ambient;
  float3 reflected;
  const float3 r = water_reflected(n, view);
  if (has_sky) {
    ambient = sky_ambient((SkyFrame*)sky->frame, s.normal);
    reflected = sky_environment(sky, (SkyFrame*)sky->frame, r);
  } else {
    const float3 ground = ground_radiance(params->sky.rgb, params->ground.rgb, params->sun);
    ambient = ambient_radiance(params->sky.rgb, ground, s.normal);
    reflected = params->sky.rgb;
  }
  ambient = water_scene_ambient(params, s, s.normal, ambient);  // W161
  // The film's mirror in the share the tier draws no top (W164; below).
  const float mirror = bed_film * (1.0 - top);
#ifdef RESOLVE_RAY_SHADOWS
  // R129: the scene, or the sky. Not traced where the water's top weighs nothing (W164, `top`), so
  // a bared pixel traces the film's mirror alone, as the filmed ground beside the mesh does, and a
  // pixel of the fade traces both. **The two are one written-out call** (R418,
  // resolve-rise-b94-b98.md): slangc writes every call to `water_reflection` out whole, its trace
  // and its hit's shading, and a second call site for the film's mirror made the module a seventh
  // larger, which every pixel of it paid, water or not. So the loop runs the top's ray (0) and the
  // mirror's (1), each where it weighs anything, through one copy, each ray and its fallback the
  // values the two calls were given: the same rays, the same bytes.
  const float3 film_r = reflect(-view, n_b);
  float3 film_reflected = float3(0.0);
  if (mirror > 0.0) film_reflected = wet_film_sky(params, sky, has_sky, film_r);
  if (k_water_reflect_pass) {
    // R380 (`renderer.water.reflect_pass`, off): both rays were asked by a pass before this one,
    // which left what they met; a constant of the pipeline, for the driver to fold to one branch.
    if (top > 0.0) reflected = water_reflect_read(params, 0u, reflected);
    if (mirror > 0.0) film_reflected = water_reflect_read(params, 1u, film_reflected);
  } else {
    const uint first_ray = top > 0.0 ? 0u : 1u;
    const uint end_ray = mirror > 0.0 ? 2u : 1u;
    [loop] for (uint which = first_ray; which < end_ray; ++which) {
      const bool own = which == 0u;
      const float3 met = water_reflection(params, s, own ? r : film_r, ray_bias,
                                          own ? reflected : film_reflected, own);
      if (own) {
        reflected = met;
      } else {
        film_reflected = met;
      }
    }
  }
#endif
#ifdef RESOLVE_WATER_MARCH
  // R462 (`renderer.water.march_steps`, off): the top's own reflection, where nothing is traced.
  if (top > 0.0) reflected = water_march_reflection(params, s, r, ray_bias, reflected);
#endif
  float3 under = water_volume(o, path, n_b, albedo, params->sun.xyz, sun, sun_surface,
                              sun_bottom, ambient, top);
#ifdef RESOLVE_RAY_SHADOWS
  // S86: what stands in the water, met by the refracted view before the ground (water_refract.slang).
  under = water_refraction(params, geo, o, path, s, local, has_map, map, sun, sun_surface, ambient,
                           ray_bias, under);
#endif
  // The tier's top, its reflection and its glitter, weigh `top` and nothing else, for every body:
  // `water_radiance_volume` reads its shore fade alone from `w.shore` and the coordinate's x, so it
  // is handed a shore of one and `top` as the distance. Its own fade would weigh a bared pixel at
  // its distance from the edge, and a body with no shore width whole, beside the film's mirror.
  WaterParams w_top = w;
  w_top.shore = 1.0;
  float3 radiance = water_radiance_volume(w_top, n, view, float2(top, s.uv.y), params->sun.xyz,
                                         sun * sun_surface, reflected, under);
  // The film's mirror in the share the tier draws no top (W164): whole on a bared bottom, as on the
  // filmed ground beside the mesh, and handing over to the water's own reflection as the shore's
  // fade does. A ray more on a pixel of the fade or a bared one, where the module traces (traced
  // above, in the top's loop, R418).
  if (mirror > 0.0) {
#ifdef RESOLVE_RAY_SHADOWS
    radiance += mirror * wet_film_weigh(film_reflected, n_b, view, k_wet_film_roughness);
#else
    radiance += mirror * wet_film_mirror(params, sky, has_sky, s, n_b, view,
                                         k_wet_film_roughness, ray_bias);
#endif
  }
  return water_foam_over(radiance, foam, sun * sun_surface, params->sun.xyz, ambient);
#endif  // RESOLVE_WATER_REFLECT_PASS
}

// The low tier's surface: the sun's glitter through the shadow query on the flat surface, the
// ambient of a level surface and the sky along the reflected view, over the bottom's colour faded
// by `depth`, the shore by `edge`.
float3 water_pixel_low(ResolveParams* params, Surface s, float3 n, float3 view, WaterParams w,
                       float ray_bias, float depth, float edge, float foam) {
#ifdef RESOLVE_WATER_REFLECT_PASS
  water_reflect_ask(s, ray_bias, 0u, water_reflected(n, view));  // R380, as the volume tier's
  return float3(0.0);
#else
  SkyParams* sky = (SkyParams*)params->sky_params;
  const bool has_sky = params->sky_params != 0;
  float3 sun = float3(0.0);
  if (dot(s.normal, params->sun.xyz) > 0.0) {
    const float lit = shadow_visibility(params, k_shadow_sun, 0u, s.position, s.geometric,
                                        ray_bias, params->sun.xyz, 1e30);
    if (lit > 0.0) {
      sun = float3(params->sun.w);
      if (has_sky) sun = sky_light_at(sky, s.position, params->sun.xyz, sky->sun_illuminance.rgb);
      sun *= lit;
    }
  }
  float3 ambient;
  float3 reflected;
  const float3 r = water_reflected(n, view);
  if (has_sky) {
    ambient = sky_ambient((SkyFrame*)sky->frame, s.normal);
    reflected = sky_environment(sky, (SkyFrame*)sky->frame, r);
  } else {
    const float3 ground = ground_radiance(params->sky.rgb, params->ground.rgb, params->sun);
    ambient = ambient_radiance(params->sky.rgb, ground, s.normal);
    reflected = params->sky.rgb;
  }
  ambient = water_scene_ambient(params, s, s.normal, ambient);  // W161
#ifdef RESOLVE_RAY_SHADOWS
  // R129: the scene, or the sky; under R380's switch as its pass found it
  if (k_water_reflect_pass) {
    reflected = water_reflect_read(params, 0u, reflected);
  } else {
    reflected = water_reflection(params, s, r, ray_bias, reflected, true);
  }
#endif
#ifdef RESOLVE_WATER_MARCH
  reflected = water_march_reflection(params, s, r, ray_bias, reflected);  // R462, as the volume's
#endif
  const float3 radiance =
      water_radiance(w, n, view, float2(edge, depth), params->sun.xyz, sun, ambient, reflected);
  return water_foam_over(radiance, foam, sun, params->sun.xyz, ambient);
#endif  // RESOLVE_WATER_REFLECT_PASS
}

// How far past its terminator the top tier's white is lit (W139; a wrap of the cosine, a choice).
static const float k_water_white_wrap = 0.35;

// **White water** (S96's foam, S98's plunge): an albedo of 0.8 (a choice: docs/experiments/
// flowing-water.md) times `shade`, lit as a diffuse surface of the plane `plane` (unit, facing out
// of the water) by the sun through the shadow query and by the sky's light.
float3 water_white_water(ResolveParams* params, Surface s, float3 plane, float ray_bias,
                         float shade, float wrap) {
  SkyParams* sky = (SkyParams*)params->sky_params;
  const bool has_sky = params->sky_params != 0;
  float3 sun = float3(0.0);
  const float n_dot_l = dot(plane, params->sun.xyz);
  if (n_dot_l > -wrap) {
    const float lit = shadow_visibility(params, k_shadow_sun, 0u, s.position, s.geometric,
                                        ray_bias, params->sun.xyz, 1e30);
    if (lit > 0.0) {
      sun = float3(params->sun.w);
      if (has_sky) sun = sky_light_at(sky, s.position, params->sun.xyz, sky->sun_illuminance.rgb);
      sun *= lit * ((n_dot_l + wrap) / (1.0 + wrap));
    }
  }
  float3 ambient;
  if (has_sky) {
    ambient = sky_ambient((SkyFrame*)sky->frame, plane);
  } else {
    const float3 ground = ground_radiance(params->sky.rgb, params->ground.rgb, params->sun);
    ambient = ambient_radiance(params->sky.rgb, ground, plane);
  }
  ambient = water_scene_ambient(params, s, plane, ambient);  // W161
  return (0.8 * shade) * (sun / k_brdf_pi + ambient);
}

// **A channel's pixel** (`k_material_water_channel`; water.slang, "channels"; water.md,
// "Channels"; roadmap S96): the flow from the triangle's three phases (UV.x), the ripples, the
// roughness and the foam from it (`water_channel_surface`), the water under them shaded by the
// tier's own path with the ripples' normal and the shore faded by depth, and the foam laid over it
// as a white diffuse surface lit by the sun (through the same shadow query) and the sky's light.
//
// **It shades nothing itself** (S108). What the flow makes of the surface is handed back to
// `water_pixel`, which shades it by the one call every water takes: until S108 this function made
// its own calls of the tier's surface path and of the white water, so the resolve's water modules
// held the volume tier — the ground's material under the water, two shadow queries, the
// reflection's and the refraction's traces — once more for channels alone, in a pipeline whose
// first compile is the longest wait of a cold load (water.md, "What a first load waits for").
// `bed`: the bed's relief and grain, metres, where the scene names its clasts (W172), else zero.
struct WaterChannelPixel {
  float3 normal;
  float3 plane;      // the surface's own plane, facing out of the water: its vertices' normals
  float roughness;
  float depth;
  bool has_map;
  float edge;        // what the shore fades by
  float2 slope;      // the bottom's slope under the pixel where there is no map (a nappe: its face's)
  float white;       // the white water's share, and its brightness
  float white_shade;
  // The white's own normal (W139: the top tier's relief over the plane; the plane below it).
  float3 white_normal;
};

WaterChannelPixel water_channel_pixel(ResolveParams* params, SceneGeometry geo, TriangleFetch tri,
                                      Surface s, WaterParams w, float3 local, float footprint,
                                      float depth, bool has_map, float2 bed) {
  VertexAttributes* attributes = (VertexAttributes*)geo.attributes;
  const float2 uv0 = decode_half2(attributes[tri.local[0]].uv_half2);
  const float2 uv1 = decode_half2(attributes[tri.local[1]].uv_half2);
  const float2 uv2 = decode_half2(attributes[tri.local[2]].uv_half2);
  const WaterChannelFlow f =
      water_channel_flow(tri.p[0], tri.p[1], tri.p[2], uv0.x, uv1.x, uv2.x);
  // **The solve, read** (S106): UV.y is the section's hydraulic depth, and on a fall less the
  // nappe's thickness, so a triangle with a negative corner is a fall's. A nappe is a piece of the
  // mesh of its own, so all three of its corners are negative and the pixel's thickness is the
  // interpolated one; a triangle the simplifier left with corners of both kinds takes the mean of
  // its negative ones. The depth under a reach's pixel is the map's (the level less the ground);
  // with no map it is the hydraulic depth; a fall's is its sheet's thickness, and its sheet is not
  // marched against the map, whose depths lie under the nappe's foot.
  const float3 falls = float3(max(-uv0.y, 0.0), max(-uv1.y, 0.0), max(-uv2.y, 0.0));
  const float fallen = float(uv0.y < 0.0) + float(uv1.y < 0.0) + float(uv2.y < 0.0);
  const float nappe = fallen > 2.5 ? max(-s.uv.y, 1e-4)
                                   : (fallen > 0.0 ? (falls.x + falls.y + falls.z) / fallen : 0.0);
  // **Off a nappe, the hydraulic depth and the section's Froude number from each corner** (W139;
  // water.slang, `water_channel_unpack`), interpolated by the pixel's own barycentrics, and the
  // solved level's fall along the flow from the vertices' normals (the sheet's tilt as the solve
  // wrote it at each vertex): one smooth field over the sheet, where the triangle's plane and its
  // phase gradient were one value a triangle (needs 128 and 139).
  float hydraulic = max(s.uv.y, 0.0);
  float section_froude = 0.0;
  float solved_slope = 0.0;
  if (fallen == 0.0) {
    const float3 e0 = tri.p[1] - tri.p[0];
    const float3 e1 = tri.p[2] - tri.p[0];
    const float3 e2 = s.position - tri.p[0];
    const float d00 = dot(e0, e0);
    const float d01 = dot(e0, e1);
    const float d11 = dot(e1, e1);
    const float d20 = dot(e2, e0);
    const float d21 = dot(e2, e1);
    const float den = d00 * d11 - d01 * d01;
    float3 b = float3(1.0 / 3.0);
    if (abs(den) > 1e-12) {
      b.y = clamp((d11 * d20 - d01 * d21) / den, 0.0, 1.0);
      b.z = clamp((d00 * d21 - d01 * d20) / den, 0.0, 1.0 - b.y);
      b.x = 1.0 - b.y - b.z;
    }
    const float2 c0 = water_channel_unpack(attributes[tri.local[0]].uv_half2 >> 16);
    const float2 c1 = water_channel_unpack(attributes[tri.local[1]].uv_half2 >> 16);
    const float2 c2 = water_channel_unpack(attributes[tri.local[2]].uv_half2 >> 16);
    hydraulic = max(b.x * c0.x + b.y * c1.x + b.z * c2.x, 0.0);
    section_froude = b.x * c0.y + b.y * c1.y + b.z * c2.y;
    const float3 up = s.normal.y < 0.0 ? -s.normal : s.normal;
    solved_slope = length(up.xz) / max(up.y, 0.05);
  }
  if (nappe > 0.0) {
    depth = nappe;
    has_map = false;
  } else if (!has_map) {
    depth = hydraulic;
  }
  // The surface's own plane, facing out of the water whichever side the eye is on: **its
  // vertices' normals, interpolated, for a reach as for a nappe** (W161; water.md, "What a vertex
  // carries"). A nappe's are the parabola's own and a reach's the solved level's (channel.cpp: the
  // level's fall along the heading, times the carry), so the sheet is one smooth field and no
  // lattice triangle is lit whole in the sun's glint, as each was by its own plane until W161. The
  // geometric normal is made to face the side `s.normal` faces, so the interpolated one already
  // faces out; every ray offset stays on `s.geometric`.
  const float3 plane = normalize(s.normal);
  const WaterChannelSurface c =
      water_channel_surface(f, local, plane, s.uv.x, params->water_time_s, footprint, depth,
                            hydraulic, nappe, w.roughness, section_froude, solved_slope, bed.x,
                            bed.y, params->water_white_tier, w.seed);
  WaterChannelPixel o;
  o.normal = c.normal;
  o.plane = plane;
  o.roughness = c.roughness;
  o.depth = depth;
  o.has_map = has_map;
  // **The shore fades over the last centimetres of water, not the last quarter metre** (S108). The
  // fade hides the line where the sheet meets its bank; taken over `k_water_calm_depth` it took
  // the sky's reflection off every stream shallower than that, and a brook 10 cm deep was a film
  // over its bed with no surface (the owner's "pale film"): 2 cm of water mirrors the sky as a
  // metre does. A nappe is thin everywhere and has no shore. **The fade belongs to the shore, not
  // to shallow water** (W130): fast water on a steep bed is a few centimetres deep across its whole
  // section, so the fade is taken over at most half the section's hydraulic depth, and the middle of
  // a stream of any depth mirrors the sky; a stream deeper than 6 cm fades as it did.
  const float shore_depth = min(k_channel_shore_depth, max(0.5 * hydraulic, k_channel_depth_min));
  o.edge = nappe > 0.0 ? w.shore : w.shore * clamp(depth / shore_depth, 0.0, 1.0);
  // Under a nappe the ground seen through the sheet is the face it falls down: lit as that face
  // (the sheet's own plane), not as level ground, which drew a bright window of rock in the air.
  o.slope = nappe > 0.0 ? plane.xz / max(plane.y, 0.12) : float2(0.0, 0.0);
  o.white = c.foam;
  o.white_shade = c.foam_shade;
  o.white_normal = any(c.foam_slope != float2(0.0, 0.0))
                       ? normalize(plane - float3(c.foam_slope.x, 0.0, c.foam_slope.y))
                       : plane;
  return o;
}

float3 water_pixel(ResolveParams* params, SceneGeometry geo, InstanceDesc instance,
                   uint visible_index, uint cluster, uint triangle, float2 source, Surface s,
                   float3 from_eye, ResolveMaterial material, float ray_bias) {
  WaterParams w = water_of(material);
  const TriangleFetch tri = fetch_triangle(geo, instance, visible_index, cluster, triangle);
  float3 dp_dx;
  float3 dp_dy;
  screen_position_gradients(tri, source, params->view_proj, params->camera.xyz, params->width,
                            params->height, dp_dx, dp_dy);
  const float footprint = max(length(dp_dx), length(dp_dy));
  const float3 local = s.position - instance_from_eye(instance, params->eye);
  const uint index = ((uint*)geo.cluster_materials)[cluster] + instance.material_base;
  // The depth under the pixel: the body's depth map where it has one (k_material_water_depth_map,
  // in the entry after the material), the mesh's interpolated vertex depth otherwise.
  float depth = s.uv.y;
  bool has_map = (material.flags & k_material_water_depth_map) != 0;
  WaterDepthMap map = {};
  // **A body drawn from a live state** (k_material_water_live; water.md, "A body drawn from the
  // live state"; R265): the pool stood the mesh on the state's surface, so the depth is that
  // surface's height over the ground — the map's ground or the vertex's, lifted by the pixel's own
  // height over the level (`WaterDepthMap::lift`, which every reader of the map then measures from).
  const bool live = (material.flags & k_material_water_live) != 0;
  if (has_map) {
    ResolveMaterial* materials = (ResolveMaterial*)geo.materials;
    map = water_depth_map_of(materials[index + 1]);
    if (live) map.lift = local.y;
    depth = water_depth_sample(map, local.xz);
  }
  if (live) depth = max(has_map ? depth : depth + local.y, 0.0);
  // **The state's own depth** (R273, R265's mend): where the frame names this body's grid, the depth
  // at the pixel is the state's, read as the ground's pixels beside it read it, in place of the
  // drawn ground's map lifted (no clip, no difference between the map's ground and the bed). **Its
  // normal is the same sample's** (R273, 2026-12-10): the slope of the water's surface from wet
  // cells only, which the ground's pixels beside it draw their sheet by, and not the mesh's
  // interpolated normal, which on a wet-to-dry triangle leans towards a dry vertex's level one.
  // Its lobe is widened by the flow (R273, 2026-12-16; water.slang, `water_live_dropped`), as the
  // ground's sheet beside it is, so running water is a blurred mirror and still water the body's.
  bool live_read = false;
  float2 live_slope = float2(0.0, 0.0);
  float live_dropped = 0.0;
  if (live && resolve_water_live()) {
    WaterLiveRecord* grids = (WaterLiveRecord*)params->water_live;
    for (uint k = 0; k < params->water_live_count; ++k) {
      if (grids[k].material != index) continue;
      const WaterLiveSample a = water_live_sample(grids[k], local.xz);
      if (a.inside) {
        depth = a.depth;
        live_slope = a.slope;
        // R274 (off): the flow's own ripples in the slope, and what they draw out of the lobe
        // (water_live_detail.slang), as the ground's pixels beside it take them.
        if (k_water_live_detail) {
          const WaterLiveFlow flow = water_live_flow(grids[k], local.xz);
          live_dropped = water_live_total(flow);
          live_slope += water_live_detail(flow, grids[k].cell_m, local.xz, params->water_time_s,
                                          footprint, live_dropped);
        } else {
          live_dropped = water_live_dropped(grids[k], a.depth, a.slope);
        }
        live_read = true;
      }
      break;
    }
  }
  // What the one call below is made with (S108): a body's from its waves, its shore and its swash,
  // a channel's from its flow (`water_channel_pixel`). `white` is white water laid over the result:
  // a channel's foam, a body's plunge.
  const float3 view = normalize(-from_eye);
  WaterShore swash = {};
  float3 n = float3(0.0, 1.0, 0.0);
  float edge = 0.0;
  float foam = 0.0;
  float bared_wet = -1.0;
  float bared_film = 1.0;  // the bared bottom's film: whole where it is wet and the clock says none
  float2 slope = float2(0.0, 0.0);
  float white = 0.0;
  float white_shade = 1.0;
  float white_wrap = 0.0;
  float3 white_plane = dot(s.geometric, s.normal) < 0.0 ? -s.geometric : s.geometric;
  if ((material.flags & k_material_water_channel) != 0 && geo.attributes != 0) {
    // The bed's clasts, where the scene names them (W172; water.slang, `water_channel_clast_relief`):
    // a channel's amplitude and wavelength slots carry its bed's relief and grain.
    const float2 bed = (material.flags & k_material_water_relief) != 0
                           ? float2(w.amplitude, w.wavelength) : float2(0.0, 0.0);
    const WaterChannelPixel c =
        water_channel_pixel(params, geo, tri, s, w, local, footprint, depth, has_map, bed);
    n = c.normal;
    w.roughness = c.roughness;
    depth = c.depth;
    has_map = c.has_map;
    edge = c.edge;
    slope = c.slope;
    white = c.white;
    white_shade = c.white_shade;
    white_plane = c.white_normal;
    // **The top tier's white is a layer of bubbly water** (W139): multiple scattering carries the
    // sun past the terminator of its lumps, so it is lit with a wrap and its far sides are not black.
    if (params->water_white_tier != 0u) white_wrap = k_water_white_wrap;
  } else if (live) {
    // The live body's surface is the state's (R265): its normal is the lifted mesh's own, the pool's
    // central differences interpolated (the sines, the spectrum, the shore and the swash are a still
    // body's, and none is read). The waterline is where the state's depth ends and not a line of the
    // mesh; a pixel with no depth left is the bed alone, wet. **Where the frame reads the film on
    // the ground** (R273) the surface fades in by the film's weight, whole at 2 mm
    // (`water_live_film`), since the ground's pixels beside it draw the same sheet by the same
    // weight (`water_live_wetness`) and the two are one surface, as the swash's sheet is (water.md,
    // "One sheet"); elsewhere a film fades to its wet bed over S108's last 3 cm
    // (`k_channel_shore_depth`: 2 cm of water mirrors the sky as a metre does).
    n = live_read ? water_sheet_normal(float3(0.0, 1.0, 0.0), live_slope, 1.0)
                  : (dot(s.normal, s.geometric) < 0.0 ? -s.normal : s.normal);
    // W373 `both` (`renderer.water.shore_fade`): the top fades in over the body's own `shore_m` as
    // a baked body's does, from the state's waterline: the state's depth over the drawn ground's
    // slope. The slope is the lifted map's own (`map.lift`), taken about the map's depth here,
    // `dm`, and scaled to the state's depth, so the centre and its neighbours are one surface's.
    // Where the state is wet and the lifted map is dry (`dm` 0) the top is nothing and the film's
    // mirror alone is drawn. The smaller of that and the film's weight, so the waterline's
    // millimetres stay the film's.
    const bool fade = k_water_shore_fade == 1u && has_map;
    if (!fade) w.shore = 1.0;
    if (live_dropped > 0.0) w.roughness = water_roughness(w.roughness, live_dropped);  // R273
    edge = resolve_water_live() ? water_live_film(depth)
                                : clamp(depth / k_channel_shore_depth, 0.0, 1.0);
    // A fall's plunge into the live water (W360; water.md, "The plunge"): the reader gives a grid
    // body every fall whose disc reaches its rectangle, so the state decides where it lands. The
    // disc is the still body's, faded with the film over its last 3 cm (`edge`, read here, before
    // W373's fade makes it the shore's), so a dry pixel draws none and white ends with the water.
    white = edge * water_plunge_foam(geo.materials, index, material.flags, local.xz,
                                     params->water_time_s, footprint, w.seed);
    if (fade) {
      const float dm = water_depth_sample(map, local.xz);
      const float d = dm > 0.0 ? water_shore_distance(map, local.xz, dm) * (depth / dm) : 0.0;
      edge = min(edge * w.shore, d);
    }
    // W375 `mirror`: the film's weight where the frame reads no film too, so one rule draws every
    // still body's top (the still arm's below); where it does read one, the edge above to the bit.
    if (k_water_shore_fade == 3u) edge = water_live_film(depth);
    if (!(depth > 0.0)) bared_wet = 1.0;
  } else {
  // The body's record of a wind or a tide (S94; water.md, "The shore"), found by its material, and
  // with it the body's surface (S100): a body whose mesh the pool lifted is shaded with the height
  // function's own gradient, so the normal is the surface's.
  bool swashing = false;
  if ((material.flags & k_material_water_shore) != 0 && has_map && params->water_shore_count != 0) {
    WaterShore* shores = (WaterShore*)params->water_shores;
    for (uint b = 0; b < params->water_shore_count; ++b) {
      if (water_shore_channel(shores[b])) break;  // the banks' tree (S99) holds no body
      if (shores[b].material != index) continue;
      swash = shores[b];
      swashing = water_swash_on(swash) || swash.tide_m > 0.0;
      break;
    }
  }
  float dropped = 0.0;
  // The surface's height over the body's level at the pixel: the mesh's, or for a lifted body the
  // height function's own away from the swash's band (water.slang, `water_surface_normal`).
  float surface_y = local.y;
  float bank_share = 0.0;  // the share of the swash's band at the pixel: 1 over the bank
  if (swash.surface != 0) {
    float wave_y = 0.0;
    float bank = 0.0;
    float outline = 1.0;
    n = water_surface_normal((WaterSurface*)swash.surface, local.xz, s.uv.x, params->water_time_s,
                             params->water_tide_phase, footprint,
                             water_gust_of(w, material.flags, local.xz, params->water_time_s,
                                           footprint),
                             dropped, wave_y, bank, outline);
    surface_y = lerp(wave_y, local.y, bank);
    bank_share = bank;
    // **An open body's mesh meets its plane as its surface does** (W190; water.slang,
    // `water_open_join`): where the lift fades to the flat sea past the outline, the shading fades
    // by the same weight to what `open_water_pixel` shades the plane by at this point.
    if ((material.flags & k_material_water_open) != 0 && outline < 1.0) {
      float plane_dropped = 0.0;
      const float3 plane = water_normal_of(w, material.flags, geo.materials, index, local.xz,
                                           params->water_time_s, footprint, depth, plane_dropped);
      const float surface_dropped = dropped;
      n = water_open_join(plane, plane_dropped, n, surface_dropped, outline, dropped);
    }
  } else {
    n = water_normal_of(w, material.flags, geo.materials, index, local.xz, params->water_time_s,
                        footprint, depth, dropped);
  }
  // The wavelets the pixel cannot hold: most come back at the pixel's own scale, the rest widen
  // the lobe (S100 stage B; water.slang, `water_micro_normal` and `water_roughness`).
  w.roughness = water_roughness(w.roughness, (1.0 - k_water_micro_share) * dropped);
  n = water_micro_normal(n, local.xz, params->water_time_s, footprint, dropped, w.direction);
  edge = water_edge(w, material.flags, s.uv.x, depth);
  // The shore where the level meets the ground (k_material_water_shore; water.md, "The shore"):
  // the fade over the distance from the map's waterline, not from the mesh's edge, and the foam
  // line along it. Only with the map, which the flag needs.
  // The swash (S94; water.md, "The shore"): with a record of a wind or a tide for this body, the
  // waterline is where the ground meets the front and the tide at this time, not the still level:
  // the depth near the shore follows them, a pixel whose ground the backwash or the falling tide
  // has bared is the bottom alone, darkened as the clock says it is wet, and the foam rides the
  // front. Without one, the shore is S97's.
  if ((material.flags & k_material_water_shore) != 0 && has_map) {
    if (swashing) {
      const float t = params->water_time_s;
      const float signed_depth = water_depth_signed(map, local.xz);
      float front = 0.0;
      bool uprush = false;
      WaterSwashPlace place = {};
      if (water_swash_on(swash)) {
        place = water_swash_place(swash, local.xz);
        front = water_swash_front(place, t, uprush);
      }
      // The level the swash stands on: the tide's, and the setup of the place's shore (S102,
      // second pass; 0 for a body with no surface).
      const float level = water_swash_tide(swash, params->water_tide_phase) + place.level;
      // A lifted body's ground is its field's, the one its mesh stands on (water.slang,
      // `WaterSwashPlace::ground`).
      const float hh =
          (swash.surface != 0 && water_swash_on(swash) ? place.ground : -signed_depth) - level;
      if (swash.surface != 0) {
        // The mesh stands where the pool lifted it (S100): the water here is the surface's height
        // over the ground, the waves', the bore's or the sheet's. **The sheet ends at the front,
        // per pixel** (S100 stage B): the mesh's sheet is its vertices', so where the pixel's own
        // front — with the lobes a mesh cannot carry — has not reached this ground, the pixel is
        // bared ground, as the ground's own pixels beside it are, and the waterline is the
        // front's and not a triangle's.
        depth = water_swash_on(swash) && hh > front ? 0.0 : max(surface_y + signed_depth, 0.0);
        // **Under its front the sheet is never thinner than the sheet is** (S102, second pass;
        // water.md, "One sheet"). The line above is the mesh's height over the depth map's ground,
        // and over the bank the mesh stands millimetres over a ground the map knows to
        // centimetres: where the map's ground stood over the mesh the depth was nothing, and a
        // pixel under its own front was drawn as bared — the bottom alone, with no surface — in a
        // band along the mesh's edge. The sheet's own thickness there is the pool's rule
        // (`water_sheet_surface`): half the front's height over the ground, to a quarter of the
        // run-up and 2 cm.
        if (water_swash_on(swash) && hh <= front) {
          const float sheet = min(0.5 * (front - hh), 0.25 * place.run_up + 0.02);
          depth = max(depth, bank_share * sheet);
        }
        // **Over the bank the mesh's water is the sheet's own surface** (W152; water.slang,
        // `water_sheet_surface`): its ripples and its lobe, as the ground's pixels under the same
        // sheet take them, so the mesh's edge inside the sheet stays one surface.
        if (water_swash_on(swash) && bank_share > 0.0) {
          const WaterWhiteSea sheet_sea = water_white_sea(swash);
          const float strength = water_foam_strength(
              sheet_sea.height_m * min(place.jitter, 1.0), sheet_sea.period_s, place.slope);
          const WaterSheetSurface sheet = water_sheet_surface(
              place, local.xz, hh, front, uprush, t, strength, footprint, 1.0);
          n = water_sheet_normal(n, sheet.slope, bank_share);
          w.roughness =
              lerp(w.roughness, water_sheet_roughness(sheet.smooth, sheet.dropped, w.roughness),
                   bank_share);
        }
      } else {
        // The shift fades out over the swash's own depth, so deep water is the depth it was.
        const float band = 1.5 * swash.run_up_m + swash.tide_m + k_water_calm_depth;
        const float weight = 1.0 - smoothstep(band, 2.0 * band, max(signed_depth, 0.0));
        depth = max(signed_depth + (level + front) * weight, 0.0);
      }
      edge = water_shore_distance(map, local.xz, depth);
      // A lifted body's water reflects to its very edge (S100 stage B): the fade over `shore_m`
      // hid a flat mesh's line against dry ground, and beside a film of wet sand, which mirrors
      // the sky, it drew the water's edge as a dark band with no sky in it. Fresnel alone decides.
      if (swash.surface != 0 && depth > 0.0) edge = max(edge, w.shore);
      // The foam of the waves that broke (S100 stage B; water.slang): over water the bores' — born
      // at each wave's break line, decaying behind it — and over the bank the sheet's.
      // W157-2: the two cross-faded over the still waterline (water.slang, `water_shore_foam`).
      foam = water_shore_foam(swash, place, local.xz, hh, t, footprint, params->water_white_tier);
      if (!(depth > 0.0)) {
        float film = 1.0;
        bared_wet = water_swash_on(swash) ? water_swash_wetness(swash, place, t, hh, film) : 1.0;
        bared_film = film;  // W164: the film the ground's own pixels beside it take
      }
    } else {
      edge = water_shore_distance(map, local.xz, depth);
      const float foam_m = ((ResolveMaterial*)geo.materials)[index + 1].normal_scale;
      foam = water_foam(w, foam_m, local.xz, edge, params->water_time_s, footprint);
    }
  }
  // W373 `neither` (`renderer.water.shore_fade`): a still body's top is whole wherever it has water
  // but its last `k_channel_shore_depth`, as a live body's is with no film read; the foam above kept
  // the distance. An open body's plane and a lifted body's sheet already reflect to their edge.
  if (k_water_shore_fade == 2u && (material.flags & k_material_water_open) == 0 &&
      swash.surface == 0)
    edge = w.shore * clamp(depth / k_channel_shore_depth, 0.0, 1.0);
  // W375 `mirror`: the level mirror whole from the film's 2 mm, a live body's own rule, so nothing
  // of the top fades by distance. The body needs no weight of its own: what is seen through the
  // water already thins in from nothing by the path's extinction (`water_volume`). The same bodies.
  if (k_water_shore_fade == 3u && (material.flags & k_material_water_open) == 0 &&
      swash.surface == 0) {
    w.shore = 1.0;
    edge = water_live_film(depth);
  }
  // W133 (`renderer.water.whitecaps`): the wind's own white offshore, over and beside the shore's.
  // By the map's still depth, as the plane past the outline takes it: a lifted body's `depth` has
  // each wave's height in it by now, and the white would come and go with them.
  if (k_water_whitecaps) {
    const float still = has_map ? water_depth_sample(map, local.xz) : depth;
    foam = 1.0 - (1.0 - foam) * (1.0 - water_whitecaps(geo.materials, index, material.flags,
                                                       local.xz, params->water_time_s, footprint,
                                                       still));
  }
  // A fall's plunge into this body (k_material_water_plunge; water.md, "The plunge"; S98).
  white = water_plunge_foam(geo.materials, index, material.flags, local.xz,
                            params->water_time_s, footprint, w.seed);
  // No map: the depth's slope over the triangle, d = d0 + g.(x - x0) through its three corners.
  if ((material.flags & k_material_water_volume) != 0 && !has_map && geo.attributes != 0) {
    VertexAttributes* attributes = (VertexAttributes*)geo.attributes;
    const float d0 = decode_half2(attributes[tri.local[0]].uv_half2).y;
    const float d1 = decode_half2(attributes[tri.local[1]].uv_half2).y - d0;
    const float d2 = decode_half2(attributes[tri.local[2]].uv_half2).y - d0;
    const float2 e1 = (tri.p[1] - tri.p[0]).xz;
    const float2 e2 = (tri.p[2] - tri.p[0]).xz;
    const float det = e1.x * e2.y - e1.y * e2.x;
    if (abs(det) > 1e-8) slope = float2(d1 * e2.y - d2 * e1.y, e1.x * d2 - e2.x * d1) / det;
  }
  }
  // W370: the eye is in this body's water (fs_resolve hands no other water here then), so the pixel
  // is its surface from below, at the normal the branches above found (water_eye.slang).
  if (water_eye_active(params))
    return water_eye_ceiling(params, normalize(from_eye), n, length(from_eye));
  // **One call shades every water** (S108): a body's and a channel's surface go through the same
  // tier, and the white water — a channel's foam, a body's plunge — is laid over the result as a
  // white diffuse surface lit by the sun and the sky. A pixel that is all white water asks the
  // tier nothing.
  float3 color = float3(0.0);
  if (white < 1.0) {
    if ((material.flags & k_material_water_volume) != 0) {
      // **A bed under any water is wet** (W161; water.md, "Translucent by volume"): wherever the
      // pixel has depth the bottom's material takes saturation 1 — Lekner and Dorf's darkening is
      // that of a surface under a layer of water, whatever the layer's depth — for a channel, a
      // windless body and a lifted body alike. S102's second pass wetted a lifted body's alone, so
      // a stream's bed was drawn as dry ground between banks drawn damp. A pixel with no depth is
      // the bared bottom at the swash's saturation and film, or dry; the water's top over either is
      // counted once (W164, `water_pixel_volume`).
      color = water_pixel_volume(params, geo, instance, index, slope, dp_dx, dp_dy, s, local, n,
                                 view, w, ray_bias, depth, has_map, map, edge, foam,
                                 max(bared_wet, 0.0), bared_film);
    } else {
      color = water_pixel_low(params, s, n, view, w, ray_bias, depth, edge, foam);
    }
  }
#ifndef RESOLVE_WATER_REFLECT_PASS  // R380: the white traces the sun and reflects nothing
  if (white > 0.0)
    color = lerp(color, water_white_water(params, s, white_plane, ray_bias, white_shade, white_wrap),
                 white);
#endif
  // The low tier draws the bottom as the body's shallow tint, so a bared pixel is that tint's
  // Lekner and Dorf darkening (S99: no longer a fixed sand's 0.35).
  if ((material.flags & k_material_water_volume) == 0 && bared_wet >= 0.0)
    color *= water_wet_darkening(w.shallow, bared_wet);
  return color;
}

// **The open sea past its body's outline** (docs/subsystems/water.md, "To the horizon"; roadmap
// S93). The body's water goes on past its polygon as a plane at its level, which no geometry
// draws: a shaded pixel whose ray meets that plane **before** the surface the visibility buffer
// holds there - or that holds none and looks down - is the sea, shaded by the branch above at the
// plane's point. So the sea reaches the horizon (the plane has no edge), its coast is wherever the
// drawn ground crosses the level, pixel by pixel, and it can neither crack nor double against the
// body's own mesh: a pixel of that mesh (any water material) never asks, and a pixel it does not
// cover is the same water at the same level. The waves are taken at the body-local point, the
// plane's point less the body's instance's place in the frame (`instance_from_eye`), exactly as the
// mesh's are, so they meet across the outline on the same phase. Drawn from above only: an eye at
// or below the level sees no plane.

// The ray through `source` (the view's pixel, in its visibility region), unit, in the frame's space
// from the view's eye: the line the two planes through the eye that clip x and clip y name at the
// pixel's NDC share, which needs no inverse of the projection. Pointing forwards (w grows).
float3 open_water_ray(ResolveParams* params, float2 source) {
  const float2 ndc = float2(source.x / float(params->width) * 2.0 - 1.0,
                            1.0 - source.y / float(params->height) * 2.0);
  const float4 r0 = params->view_proj[0];
  const float4 r1 = params->view_proj[1];
  const float4 r3 = params->view_proj[3];
  float3 d = cross((r0 - ndc.x * r3).xyz, (r1 - ndc.y * r3).xyz);
  if (dot(r3.xyz, d) < 0.0) d = -d;
  return normalize(d);
}

// Where the ray through `source` meets the plane at frame height `level` from the eye at `eye`:
// metres along it, or a negative number where it does not look down at the plane.
float open_water_distance(ResolveParams* params, float2 source, float3 eye, float level,
                          out float3 ray) {
  ray = open_water_ray(params, source);
  if (!(ray.y < -1e-6)) return -1.0;
  return (level - eye.y) / ray.y;
}

// The open sea at this pixel, or false. `has_surface` with `surface_distance` and `surface` (the
// point the buffer holds, in the frame's space) where the pixel holds a surface that is not water.
bool open_water_pixel(ResolveParams* params, float2 source, uint2 noise_pixel, bool has_surface,
                      float surface_distance, float3 surface, out float4 color) {
  color = float4(0.0, 0.0, 0.0, 1.0);
  if (params->water_open_instance == 0xffffffffu || params->mode != 3) return false;
  // W370: an eye in a closed body's water sees no other body's plane. Under a lake its bed below
  // the sea's level was drawn as the sea, a second surface with a shore lower than the eye.
  if ((params->eye_water_flags & (k_eye_water_in | k_eye_water_open)) == k_eye_water_in)
    return false;
  const SceneGeometry geo = geometry_of(params);
  const InstanceDesc instance = ((InstanceDesc*)params->instances)[params->water_open_instance];
  const float3 centre = instance_from_eye(instance, params->eye);
  const float3 eye = params->camera.xyz;
  if (!(eye.y > centre.y)) return false;
  float3 ray;
  const float t = open_water_distance(params, source, eye, centre.y, ray);
  if (!(t > 0.0) || (has_surface && !(t < surface_distance))) return false;
  if (diagnosed(k_diagnose_water_pixels)) return false;  // R319: tested, never shaded
  const float3 position = float3(eye.x + t * ray.x, centre.y, eye.z + t * ray.z);
  // The footprint: the plane's points through the next pixel across and down, as the mesh's
  // reconstruction takes its own; a neighbour that looks above the plane is a footprint as wide as
  // the distance, which calms every wave there.
  float3 ray_x;
  float3 ray_y;
  const float t_x = open_water_distance(params, source + float2(1.0, 0.0), eye, centre.y, ray_x);
  const float t_y = open_water_distance(params, source + float2(0.0, 1.0), eye, centre.y, ray_y);
  const float3 dp_dx = t_x > 0.0 ? eye + t_x * ray_x - position : float3(t, 0.0, 0.0);
  const float3 dp_dy = t_y > 0.0 ? eye + t_y * ray_y - position : float3(0.0, 0.0, t);
  const float footprint = max(length(dp_dx), length(dp_dy));
  const float3 local = float3(position.x - centre.x, 0.0, position.z - centre.z);
  ResolveMaterial* materials = (ResolveMaterial*)geo.materials;
  const uint index = params->water_open_material;
  const ResolveMaterial material = materials[index];
  WaterParams w = water_of(material);
  // The depth under the plane: the body's depth map within its square, as the mesh reads it, so the
  // shading is continuous across the outline; past it the level less the height of the surface the
  // pixel would otherwise show (the ground the ray meets under the water), or with none deep. The
  // two meet inside the square, in its outer half texel, which no mesh reaches (W190; water.slang,
  // `water_open_depth`): a ramp where that half texel spans pixels, the step it was where it does
  // not. Past the square nothing of the map is read.
  const bool has_map = (material.flags & k_material_water_depth_map) != 0;
  WaterDepthMap map = {};
  bool in_map = false;
  const float hit_depth = has_surface ? max(centre.y - surface.y, 0.0) : k_water_open_deep;
  float depth = hit_depth;
  if (has_map) {
    map = water_depth_map_of(materials[index + 1]);
    depth = water_open_depth(map, local.xz, hit_depth, in_map);
  }
  float dropped = 0.0;
  float3 n = water_normal_of(w, material.flags, geo.materials, index, local.xz,
                             params->water_time_s, footprint, depth, dropped);
  w.roughness = water_roughness(w.roughness, (1.0 - k_water_micro_share) * dropped);
  n = water_micro_normal(n, local.xz, params->water_time_s, footprint, dropped, w.direction);
  const float3 view = -ray;
  const float edge = water_edge(w, material.flags, 0.0, depth);
  // W133: the white the mesh's pixels take beside it, from the same record, point and depth.
  float foam = 0.0;
  if (k_water_whitecaps)
    foam = water_whitecaps(geo.materials, index, material.flags, local.xz, params->water_time_s,
                           footprint, depth);
  Surface s;
  s.position = position;
  s.normal = float3(0.0, 1.0, 0.0);
  s.geometric = float3(0.0, 1.0, 0.0);
  s.uv = float2(edge, depth);
  const float ray_bias = ray_offset(geo, instance, params->shadow_bias, params->shadow_bias_steps);
  float3 radiance;
  if ((material.flags & k_material_water_volume) != 0) {
    radiance = water_pixel_volume(params, geo, instance, index, float2(0.0, 0.0), dp_dx, dp_dy, s,
                                  local, n, view, w, ray_bias, depth, in_map, map, edge, foam);
  } else {
    radiance = water_pixel_low(params, s, n, view, w, ray_bias, depth, edge, foam);
  }
  // The air between the eye and the plane, the exposure and the output encode, as every surface.
  float knee = 1.0;
  if (params->sky_params != 0) {
    SkyParams* sky = (SkyParams*)params->sky_params;
    float3 inscatter = float3(0.0);
    float transmittance = 1.0;
    sky_aerial(sky, ray, t, inscatter, transmittance);
    radiance = (radiance * transmittance + inscatter) * sky_exposure((SkyFrame*)sky->frame);
    knee = sky->shoulder;
  }
  color = float4(display_output(radiance, knee, noise_pixel, display_target(params)), 1.0);
  return true;
}

// The ground's wetness at a point, `water_ground_wetness_of`, is water_ground.slang's (R344), which
// the reference path tracer reads as well. A shaded pixel's: the footprint from its kept triangle,
// when a swash asks.
WaterWetGround water_ground_wetness(ResolveParams* params, ResolveMaterial material,
                                    InstanceDesc instance, float3 position, TriangleFetch tri,
                                    ScreenBarycentrics at) {
  return water_ground_wetness_of(params, material, instance, position, -1.0, tri, at);
}

// A traced hit's (hit_shade.slang): the footprint it gives.
WaterWetGround water_ground_wetness(ResolveParams* params, ResolveMaterial material,
                                    InstanceDesc instance, float3 position, float footprint) {
  TriangleFetch none_tri = (TriangleFetch)0;
  ScreenBarycentrics none_at = (ScreenBarycentrics)0;
  return water_ground_wetness_of(params, material, instance, position, max(footprint, 0.0),
                                 none_tri, none_at);
}

#include "water_eye.slang"  // W370: what an eye under a body's surface sees

// An empty pixel: the open sea where its ray looks down at it, the sky otherwise; from under water
// (W370), the surface overhead or the water itself.
float4 empty_pixel(ResolveParams* params, float2 source, uint2 noise_pixel) {
  if (water_eye_active(params)) return water_eye_empty(params, source, noise_pixel);
  float4 sea;
  if (resolve_water_tier() && !diagnosed(k_diagnose_open_sea) &&  // R287's rung, R319's
      !stop_skips(k_stop_water) && open_water_pixel(params, source, noise_pixel, false, 0.0, float3(0.0), sea))
    return sea;
  return sky_pixel(params, source, noise_pixel);
}
#endif

// **A light's own way into a film** (W164; water.md, "One count of the top"): `surface` with its
// diffuse lobe given the film's share's way in at the light `l`'s own angle over the diffuse one the
// albedo holds (`wet_ground_film_light`), so the sun, the moon and a lamp each come in through the
// film at their own (1 - F(n.l)). The surface itself without a film, and in a module without the
// water stage. One Schlick a light on a filmed pixel; the BSDF is untouched.
BrdfSurface wet_lit(BrdfSurface surface, float film_light, float cos_view, float3 l) {
#ifdef RESOLVE_WATER
  if (film_light > 0.0)
    surface.diffuse_keep *= wet_ground_film_light(film_light, dot(surface.normal, l), cos_view);
#else
#ifdef MATERIAL_TERRAIN
  // W409: standing water is the one film of a module without the water stage.
  if (k_scene_standing_water && film_light > 0.0)
    surface.diffuse_keep *= wet_ground_film_light(film_light, dot(surface.normal, l), cos_view);
#endif
#endif
  return surface;
}

#ifdef MATERIAL_TERRAIN
// **What a puddle mirrors where no ray is traced** (W409; terrain.md, "Standing water"): the sky
// along the mirrored view, or the stand-in's two halves, which is what the mirror ray's own miss
// reads (surface_reflect.slang), so a pixel past the ray's reach in roughness or share meets the
// ones that trace.
float3 standing_water_sky(ResolveParams* params, SkyParams* sky, bool has_sky, BrdfSurface surface) {
  const float3 r = reflect(-surface.view, surface.normal);
  if (has_sky) return sky_environment(sky, (SkyFrame*)sky->frame, r);
  return environment_radiance(params->sky.rgb,
                              ground_radiance(params->sky.rgb, params->ground.rgb, params->sun), r);
}
#endif

#ifndef RESOLVE_HALF_PASS
#ifdef RESOLVE_RAY_SHADOWS
#include "surface_reflect.slang"  // R71: a smooth surface reflects the scene
#include "glossy_reflect.slang"   // R456: and one between a mirror and a matte
#endif
#include "resolve_class.slang"

// The depth test before the shader (R213; renderer.md, "A cap on the shadow rays a pixel traces"):
// the cap's count is a storage write, and a shader with one is otherwise depth-tested after it runs,
// so the resolve by class (R151, depth-equal) would shade every class's pixels in every class's draw
// and count them. Nothing drawn moves: the shader writes no depth and no pipeline of the resolve
// writes depth or uses stencil, so a discard below leaves the depth image as a late test would.
[earlydepthstencil]
[shader("fragment")]
float4 fs_resolve(FullscreenOut in) : SV_Target {
  ResolveParams* params = (ResolveParams*)g_push.params;
  // **A draw of one pixel class** (R151; resolve_class.slang; renderer.md, "The resolve by pixel
  // class"). Under `renderer.resolve.classes` the pass draws this triangle once per class, at the
  // class's depth, with a depth-equal test. The test rejects quads, not pixels: a quad it keeps
  // runs all four of its lanes, each down its own pixel's path, so a lane whose pixel cannot be
  // of the draw's class ends here. The one draw's triangle is at depth 0, which is no class's.
  if (in.position.z != 0.0) {
    const uint2 class_pixel = uint2(in.position.xy) - uint2(params->view_x, params->view_y);
    if (!resolve_class_may_draw(params, class_pixel, in.position.z)) {
      discard;
      return float4(0.0, 0.0, 0.0, 0.0);
    }
  }
  g_stop = params->resolve_stop & 0xffu;
  g_count = (params->resolve_stop & k_stop_count) != 0u;
  // R316: the run-time word, read only by the measurement form (above, `diagnosed`).
  if ((k_resolve_diagnose & k_diagnose_sweep) != 0u) {
    const uint word = params->resolve_stop >> k_diagnose_sweep_shift;
    g_sweep = (word & ~k_diagnose_sweep_packed) |
              ((word & k_diagnose_sweep_packed) << k_diagnose_sweep_pack_shift);  // R329
  }
  // SV_Position is in the target's pixels; this view's rectangle starts at (view_x, view_y).
  // Without a resample the picture's extent *is* the source's, so `out_width` and `out_height` are
  // read only where they can differ — which is why a caller that draws one rectilinear view fills
  // neither and gets what it always did.
  const uint2 out_pixel = uint2(in.position.xy) - uint2(params->view_x, params->view_y);
  // The output encode's dither is a function of the pixel's place in its view (display.slang): a
  // surround's centre view draws the noise a single view of the same monitor draws, and the
  // reference tracer, whose image is one view, the noise the resolve put there.
  const uint2 noise_pixel = out_pixel;
  const bool resample = params->panini_x > 0.0;
  const uint out_width = resample ? params->out_width : params->width;
  const uint out_height = resample ? params->out_height : params->height;
  // The ramp test pattern (gfx::ResolveMode::Ramp; display.slang's `display_ramp`): every pixel of
  // the view is the pattern through the frame's output encode and dither, whatever the scene put
  // there, so the encode is seen with nothing upstream of it (E39).
  if (params->mode == 10) {
    const float ramp = display_ramp(out_pixel, uint2(out_width, out_height));
    return float4(display_output(float3(ramp, ramp, ramp), 1.0, noise_pixel, display_target(params)),
                  1.0);
  }
  if (out_pixel.x >= out_width || out_pixel.y >= out_height) {
    return sky_pixel(params, float2(out_pixel) + 0.5, noise_pixel);
  }
  // Where in this view's visibility region the output pixel reads. Without a resample that is the
  // pixel's own centre; with one it is wherever the Panini map sends it, which is also the point
  // the barycentrics below are taken at, so the reconstruction stays sub-pixel accurate.
  float2 source = float2(out_pixel) + 0.5;
  if (resample) {
    const float2 ndc = float2((source.x / float(out_width)) * 2.0 - 1.0,
                              1.0 - (source.y / float(out_height)) * 2.0);
    const float2 src_ndc = panini_source_ndc(params, ndc);
    source = float2((src_ndc.x * 0.5 + 0.5) * float(params->width),
                    (0.5 - src_ndc.y * 0.5) * float(params->height));
    if (source.x < 0.0 || source.y < 0.0) return sky_pixel(params, source, noise_pixel);
  }
  const uint2 pixel = uint2(source);
  if (pixel.x >= params->width || pixel.y >= params->height) {
    return sky_pixel(params, source, noise_pixel);
  }
  g_fade_pixel = pixel;
  // R287: the sky class's own pipeline. Every pixel the exit kept holds no surface (an empty tile
  // or a word of 0), which is what the two returns below draw; nothing past them is compiled in.
  // The sky class enters the empty-tile return below rather than a return of its own: a second
  // copy of those returns inlined `empty_pixel`'s open sea a third time and grew every water
  // module by a ninth (R287's reading). `||` short-circuits in slangc unless told otherwise, so
  // the sky's draw reads no tile word, which a mask of zero would not have.
  const uint folded = resolve_class_folded();
  const bool sky_folded = folded == k_resolve_class_sky + 1u;
  // A whole 32x32 tile with nothing in it: the visibility word is not read at all, which is the
  // fixed cost the discard above could not touch. The mask is the Hi-Z build's by-product and is
  // exact — the pass that wrote it read every word of the tile — so a tile it calls empty holds
  // no surface and a tile it calls covered is resolved exactly as before. Zero means no mask.
  if (sky_folded || params->coverage != 0) {
    uint* tiles = (uint*)params->coverage;
    if (sky_folded || tiles[(pixel.y >> 5) * params->coverage_pitch + (pixel.x >> 5)] == 0) {
      // R287: a surface class's helper lane
      if (folded != 0u && !sky_folded) return float4(0, 0, 0, 0);
      if (wet_counting()) return float4(0, 0, 0, 1);  // R330
#ifdef TERRAIN_PARTS_OUT
      if (gi_counting()) return float4(0, 0, 0, 1);  // R224: no surface, no read
#endif
#ifdef RESOLVE_WATER
      if (g_count) return float4(0, 0, 0, 1);
      return empty_pixel(params, source, noise_pixel);
#else
      return sky_pixel(params, source, noise_pixel);
#endif
    }
  }
  uint64_t* visibility = (uint64_t*)params->visibility;
  const uint64_t value = visibility[pixel.y * params->width + pixel.x];
  if (value == 0 && folded != 0u) return float4(0, 0, 0, 0);  // R287: as above
  if (value == 0 && wet_counting()) return float4(0, 0, 0, 1);  // R330
#ifdef TERRAIN_PARTS_OUT
  if (value == 0 && gi_counting()) return float4(0, 0, 0, 1);  // R224
#endif
#ifdef RESOLVE_WATER
  if (value == 0 && g_count) return float4(0, 0, 0, 1);
  if (value == 0) return empty_pixel(params, source, noise_pixel);
#else
  if (value == 0) return sky_pixel(params, source, noise_pixel);
#endif
  const uint id = uint(value & 0xffffffffu);
  const float depth = asfloat(uint(value >> 32));
  // The id's pair is the scene's, and the scene's pair table gives its {instance, cluster} in one
  // load, as `visible[entry]` did when the id was the entry. The entry the pair was drawn as this
  // frame is a second, dependent load, so it is read only where it is needed: for a deformed
  // instance's pool block. Without the table both come from the frame's lists.
  const uint pair = id >> 8;
  uint2 entry;
  if (params->pairs != 0) {
    entry = ((uint2*)params->pairs)[pair];
  } else {
    entry = visible_entry(params->visible, entry_of_pair(params->pair_entries, pair));
  }
  switch (params->mode) {
    case 0: return float4(id_color(entry), 1.0);
    case 1:
      return float4(id_color(entry) * (0.7 + 0.3 * frac(float(id & 0xff) * 0.6180339887)), 1.0);
    case 2: return float4(depth, depth, depth, 1.0);
    default: break;
  }
  if (g_stop == k_stop_decode) return float4(id_color(entry), depth);
  const SceneGeometry geo = geometry_of(params);
  InstanceDesc* instances = (InstanceDesc*)params->instances;
  InstanceDesc instance = instances[entry.x];
  // R287: the rigid class is drawn from the rest pose, as the exit proved (no deform pool block).
  if (folded == k_resolve_class_rigid + 1u) instance.deform = k_invalid_deform;
  const uint visible_index =
      instance.deform == k_invalid_deform ? 0u : entry_of_pair(params->pair_entries, pair);
  // The point less the eye, from corners less the eye: what the view vector and the air's distance
  // are taken from, where a world position less the eye would carry the world's rounding.
  // The triangle and the pixel's barycentrics are kept for the material stage (R148; material.slang,
  // `reconstruct_screen_kept`): the UV's derivatives, the ground's footprint, the tangent frame and
  // the normal's variance below are arithmetic on these two, not a fetch and a projection each.
  float3 from_eye;
  TriangleFetch tri;
  ScreenBarycentrics at;
  const Surface s =
      reconstruct_screen_kept(geo, instance, visible_index, entry.y, id & 0xff, source,
                              params->view_proj, params->camera.xyz, params->width, params->height,
                              from_eye, tri, at);
  if (params->mode == 4) return float4(s.normal * 0.5 + 0.5, 1.0);
  if (g_stop == k_stop_reconstruct) {
    return float4(s.normal * 0.5 + 0.5 + s.geometric * 0.125, frac(s.uv.x + s.uv.y));
  }
  // A world tile's UVs are from its corner (gfx::k_instance_uv_from_corner): the corner's place in
  // the scene grid's UV frame puts them back in the frame its maps are baked over. A constant per
  // instance, so the derivatives below are the interpolated UVs' own.
  const float2 surface_uv =
      s.uv + terrain_uv_offset(instance, params->terrain_uv_x0_mm, params->terrain_uv_z0_mm,
                               params->terrain_uv_per_mm);
  if (params->mode == 5) return float4(frac(surface_uv), 0.0, 1.0);

  ResolveMaterial material = tinted_material_of(geo, instance, entry.y);  // R261
  // R287: a class's own pipeline takes the flags its exit proved (`classify_pixel_facts`'s order:
  // water first, then the layered ground, the alpha-tested, the deformed and the rest; the wet class
  // is any of the four that is not water), so every branch that asks them is decided at the compile.
  if (folded != 0u) {
#ifdef RESOLVE_WATER
    if (folded == k_resolve_class_water + 1u) {
      material.flags |= k_material_water;
    } else {
      material.flags &= ~k_material_water;
    }
#endif
    if (folded == k_resolve_class_ground + 1u) material.flags |= 512u;  // k_material_terrain_layers
    if (folded == k_resolve_class_rigid + 1u || folded == k_resolve_class_masked + 1u ||
        folded == k_resolve_class_deformed + 1u) {
      material.flags &= ~512u;
    }
    if (folded == k_resolve_class_masked + 1u) material.flags |= k_material_masked;
    if (folded == k_resolve_class_rigid + 1u || folded == k_resolve_class_deformed + 1u) {
      material.flags &= ~k_material_masked;
    }
  }
  // R287's rung: the material's layers out, a measurement's wrong picture.
  if (diagnosed(k_diagnose_layers)) {
    material.flags &= ~(512u | k_material_ground_detail | k_material_mipped | k_material_projected);
    // R468: a layer too. By its class: the bit is a water's depth map's.
    if (material_detail_map(material)) material.flags &= ~k_material_detail_map;
    material.albedo_texture = k_no_texture;
    material.metallic_roughness_texture = k_no_texture;
    material.normal_texture = k_no_texture;
    material.occlusion_texture = k_no_texture;
    material.emissive_texture = k_no_texture;
  }
  if (diagnosed(k_diagnose_ground)) material.flags &= ~512u;  // R316: the layered ground alone
#ifdef RESOLVE_WATER
  // W370: a frame seen through a body's water (water_eye.slang; false at compile with the switch
  // off). What stands over the level is behind the surface, and another water's sheet under it is
  // water in water: both are the pixel an empty one is.
  const bool eye_wet = water_eye_active(params);
  if (eye_wet) {
    const bool water_here = (material.flags & k_material_water) != 0;
    if (water_here ? entry.x != water_eye_instance(params) : water_eye_above(params, from_eye))
      return water_eye_empty(params, source, noise_pixel);
  }
  // The open sea in front of a surface that is not water (water.md, "To the horizon"): the ground
  // below the level, seen through the plane, is under the sea.
  if (!eye_wet && (material.flags & k_material_water) == 0 && resolve_water_tier() &&
      !diagnosed(k_diagnose_open_sea) && !stop_skips(k_stop_water) && !g_count &&
      !wet_counting()) {  // R319, R330
    float4 sea;
    if (open_water_pixel(params, source, noise_pixel, true, length(from_eye), s.position, sea))
      return sea;
  }
#endif
  if (params->mode == 12) material.flags &= ~k_material_normal_variance;
  // The material's UV transform (KHR_texture_transform) after the scale, and its linear part on
  // the derivatives: a brick texture authored to tile eight times reads eight tiles.
  const float2 uv = material_uv(material, surface_uv * material.uv_scale);
  // Mip selection (texture.md): a mipmapped material samples at the level its own triangle's UV
  // derivatives select, since the quad's derivatives straddle other triangles in this pass.
  float2 duv_dx = float2(0.0, 0.0);
  float2 duv_dy = float2(0.0, 0.0);
  if ((material.flags & k_material_mipped) != 0) {
    screen_uv_gradients_at(geo, tri, at, duv_dx, duv_dy);
    duv_dx = material_duv(material, duv_dx * material.uv_scale);
    duv_dy = material_duv(material, duv_dy * material.uv_scale);
  }
  // R236: a material projected by its surface's facing reads on three planes in place of the UVs
  // above, at the footprint of the pixel's own ray (material.slang, "projected").
  const bool projected = material_projected(material);
  Projection projection = projection_none();
  if (projected) {
    projection = project_surface(instance, material, tri, at.b, s.normal);
    projection_screen_gradients(projection, tri, at, material.uv_scale);
  }
  // The occlusion view (ResolveMode::Occlusion): the map's value as data, unencoded.
  if (params->mode == 8) {
    const float o = projected ? sample_occlusion_projected(material, projection)
                              : sample_occlusion(material, uv, duv_dx, duv_dy);
    return float4(o, o, o, 1.0);
  }
  // The wet ground (S99): the saturation the shore's records give this pixel, handed to the
  // ground's material before any light sees it (wet_ground.slang); 0 off every shore.
  bool wet_applied = false;
  float wet_s = 0.0;
  float wet_film = 0.0;
  float wet_foam = 0.0;
  // The share of the pixel under a lifted body's sheet, and that body's water material (S102,
  // second pass; water.slang, `water_sheet_over_ground`).
  float wet_sheet = 0.0;
  uint wet_body = 0u;
  // The sheet's surface (W152; water.slang, `water_sheet_surface`).
  float2 wet_sheet_slope = float2(0.0, 0.0);
  float wet_sheet_smooth = 1.0;
  float wet_sheet_dropped = 0.0;
  float wet_planed = 0.0;  // the bed the swash planes (W152-2): the wind's ripples drawn by 1 - it
#ifdef RESOLVE_WATER
  if ((material.flags & k_material_water) == 0 && resolve_water_tier() &&
      !diagnosed(k_diagnose_wet) && !g_count) {  // R319
    const WaterWetGround wet = water_ground_wetness(params, material, instance, s.position, tri, at);
    wet_s = wet.s;
    // `renderer.water.wet_film` false (a measurement switch): the darkening and the damp roughness
    // alone, no film (wet_ground.slang's negative film) and no sheet.
    const bool film_off = (params->shadow_flags & k_shadow_wet_film_off) != 0;
    wet_film = film_off ? -1.0 : wet.film;
    wet_foam = wet.foam;
    wet_sheet = film_off ? 0.0 : wet.sheet;
    wet_body = wet.body;
    wet_sheet_slope = wet.sheet_slope;
    wet_sheet_smooth = wet.sheet_smooth;
    wet_sheet_dropped = wet.sheet_dropped;
    wet_planed = wet.planed;
  }
  // W370: a ground under the eye's water is the volume tier's bed, wet whole (`water_eye_surface`),
  // where the shore's records say so and where they do not reach: a bed past every fringe, or a
  // body with no record. Given here so that a layered ground takes it at its own porosity.
  if (eye_wet && (material.flags & k_material_water) == 0 &&
      water_eye_is_ground(params, material.flags, instance)) {
    wet_s = 1.0;
    wet_film = 1.0;
  }
#endif
  // R330: the walk's count in place of the pixel's colour (gfx::k_wet_count_*), black for a pixel
  // the walk did not ask as ground: water, and every pixel of a module without water.
  if (wet_counting()) {
    if (!g_wet_ground) return float4(0.0, 0.0, 0.0, 1.0);
    const bool reached = wet_s > 0.0 || wet_film > 0.0 || wet_foam > 0.0 || wet_sheet > 0.0;
    const float r = float((g_wet_boxes > 0u ? 128u : 0u) + min(g_wet_boxes, 127u));
    const float g = float((reached ? 128u : 0u) + min(g_wet_swashes, 127u));
    const float b = float(1u + min(g_wet_tests, 254u));
    return float4(r / 255.0, g / 255.0, b / 255.0, 1.0);
  }
#ifdef MATERIAL_TERRAIN
  // A layered ground's material is `sample_terrain_material`'s whole: it reads the root's maps
  // itself, at the map's own UV. Until R148 the root was read here first, at the mesh's UV, for
  // every ground pixel, and the result thrown away (renderer.md, "What the resolve costs, term by
  // term"); now one or the other.
  MaterialSample sampled;
  float3 terrain_normal = s.normal;
  // W409: the puddle here (standing_water.slang). Zero, and folded out, without the scene's
  // constant.
  StandingWater pool = (StandingWater)0;
  if (k_scene_standing_water && (material.flags & k_material_terrain_layers) != 0) {
    pool = standing_water_at(geo, material, s.position);
    if ((params->shadow_flags & k_shadow_wet_film_off) != 0) wet_film = -1.0;
    standing_water_wet(pool, wet_s, wet_film);
    if (wet_film < 0.0) pool.cover = 0.0;  // darkened, and no film: `renderer.water.wet_film`
  }
  if ((material.flags & k_material_terrain_layers) != 0) {
    wet_applied = true;
    float3 dp_dx;
    float3 dp_dy;
    screen_position_gradients_at(tri, at, dp_dx, dp_dy);
    sampled = sample_terrain_material(geo, material, surface_uv, duv_dx, duv_dy, s.position,
                                      s.normal, dp_dx, dp_dy, length(from_eye), true, terrain_normal,
                                      params->mode != 12, wet_s, wet_film, s.geometric);
  } else {
    sampled = projected ? sample_material_projected(material, projection, true)
                        : sample_material_grad(material, uv, duv_dx, duv_dy);
  }
#else
  const MaterialSample sampled = projected ? sample_material_projected(material, projection, true)
                                           : sample_material_grad(material, uv, duv_dx, duv_dy);
#endif
  float3 albedo = sampled.albedo;
  // R244: the mesh's vertex colour, before the wetness and the ground's detail, which darken what
  // the surface is. White on a layered ground, whose mesh the engine makes with no colour.
  if (k_scene_vertex_color) albedo *= vertex_color_tint(geo, instance, tri, at.b);
  // G245: the vertex's own shade, its leaf's chlorophyll and age in the albedo every light shares
  // (and so in what a blade transmits) and its share of the sky below, on the indirect light alone.
  // Folded out without the constant.
  float vertex_sky = 1.0;
  if (k_sward_shade_fade != 0u) {
    const SwardShade shade = sward_vertex_shade(params, instance, tri, at.b, length(from_eye));
    albedo = sward_shade_albedo(albedo, shade.chlorophyll, shade.age);
    vertex_sky = shade.sky;
  }
  // R468: the material's detail map (detail_map.slang), its colour here, its normal and its
  // roughness where the base's are made below. The footprint is the base mapping's own; a base
  // read at level 0 has not asked for its derivatives, so they are asked for here. Without the
  // scene's constant none of it is compiled.
  const bool detail_mapped = material_detail_map(material);
  DetailMap detail_map = (DetailMap)0;
  if (detail_mapped) {
    float2 detail_dx = duv_dx;
    float2 detail_dy = duv_dy;
    if (!projected && (material.flags & k_material_mipped) == 0) {
      screen_uv_gradients_at(geo, tri, at, detail_dx, detail_dy);
      detail_dx = material_duv(material, detail_dx * material.uv_scale);
      detail_dy = material_duv(material, detail_dy * material.uv_scale);
    }
    detail_map = detail_map_at(geo, instance, material, tri, at.b, s.normal, projected, projection,
                               uv, detail_dx, detail_dy);
    albedo = detail_map_colour(detail_map, albedo);
  }
#ifdef MATERIAL_TERRAIN
  // W410: where the scene lays snow on things, the Albedo view is after it, below.
  if (params->mode == 7 && !k_scene_snow) return float4(display_encode(albedo), 1.0);
  float3 shading_normal = terrain_normal;
#else
  if (params->mode == 7) return float4(display_encode(albedo), 1.0);
  float3 shading_normal = s.normal;
#endif
  if (material.normal_texture != k_no_texture && projected) {
    shading_normal = apply_normal_map_projected(material, instance, projection, true, s.normal);
  } else if (material.normal_texture != k_no_texture) {
    float3 tangent;
    float3 bitangent;
    // The triangle the reconstruction kept (R148): until then this block fetched it a second time.
    if (tangent_frame(geo, instance, tri, at.b, s.normal, tangent, bitangent)) {
      shading_normal =
          apply_normal_map_grad(material, uv, duv_dx, duv_dy, s.normal, tangent, bitangent);
    }
  }
  if (detail_mapped) shading_normal = detail_map_normal(detail_map, shading_normal, s.normal);
  // A shading normal that ended up behind the surface — the far side of thin two-sided geometry,
  // whose vertex normals are the near side's — is turned to the camera's side, as the reference
  // path tracer turns it to the side its ray came from. It matters more since `brdf_eval` clamps
  // n.v instead of rejecting it (2026-09-25): a normal behind the surface would otherwise take
  // the lights on the far side of it through the surface. A normal merely leaning away from the
  // eye on the camera's side of its triangle is left alone; that is what the clamp is for.
  if (dot(shading_normal, s.geometric) < 0.0) shading_normal = -shading_normal;
  // **A sward's card takes the mean of the blades it stands for** (G305; sward_card.slang) in place
  // of its own plane and the normal baked onto it: from here its shading normal is the direction of
  // the mean of the blades' normals the eye sees, which the hemisphere and the cache are read
  // along.
  const bool card_law = k_sward_card_law != 0u && sward_card_pixel(params, instance, tri, material);
  SwardCard card = (SwardCard)0;
  if (card_law) {
    card = sward_card_of(
        normalize(float3(instance.rows[0].y, instance.rows[1].y, instance.rows[2].y)),
        normalize(-from_eye));
    shading_normal = card.normal;
  }
  // The ground's detail (ground_detail.slang): ripples in the shading normal, grain in the albedo
  // and the roughness, a function of the point's world (x, z) filtered by this pixel's footprint —
  // the reconstruction's own derivatives, from the triangle, as the UV's are. Only a material that
  // carries it, and only when the frame hands over its block; everything else reads what it read.
  float roughness = sampled.roughness;
  float metallic = sampled.metallic;
  // R468: the detail's own roughness and the slope its fade took from the normal, a part of the
  // material as the base's texels are, so before anything laid over it and the mesh's own spread.
  if (detail_mapped) roughness = detail_map_roughness(detail_map, roughness, params->mode != 12);
  bool filtered = sampled.normal_filter;
  float filter_share = 1.0;
  // **The scene's decals** (R467; decal.slang) over the surface's own material and under
  // everything that lies on the ground or wets it. Before the geometric filter below, which then
  // widens the blended lobe by the share of it that asks to be: a decal's roughness is filtered as
  // its own material's is, and its edge is no step in the filter. Not on water, whose colour is no
  // surface's, nor on a sward's card, which stands for blades. Folded out without the constant.
  if (k_scene_decals != 0u && !card_law && (material.flags & k_material_water) == 0u) {
    DecalFootprint footprint = decal_footprint_level0();
    screen_position_gradients_at(tri, at, footprint.dx, footprint.dy);
    DecalSurface decal = decal_surface(albedo, roughness, metallic, shading_normal, filtered);
    decals_blend(params->lights, params->materials, s.position,
                 dot(s.normal, s.geometric) < 0.0 ? -s.normal : s.normal, footprint, false, true,
                 decal);
    albedo = decal.albedo;
    roughness = decal.roughness;
    metallic = decal.metallic;
    shading_normal = decal_lit_side(decal.normal, s.geometric);
    filter_share = decal.normal_filter;
    filtered = filter_share > 0.0;
  }
  if (filtered) {
    const float alpha2 = screen_geometric_alpha2_at(geo, instance, tri, at);
    roughness = brdf_filter_roughness(roughness, 0.0,
                                      k_scene_decals != 0u ? filter_share * alpha2 : alpha2);
  }
  // The card law's leaves are spread already, so the spread of the baked normals does not widen the
  // lobe a second time: the blades' own roughness, but for a card with a roughness map, whose
  // texel comes back filtered and is taken as it is.
  if (card_law && material.metallic_roughness_texture == k_no_texture) {
    roughness = material.albedo.w;
  }
  const bool detailed =
      (material.flags & k_material_ground_detail) != 0 && params->ground_detail != 0;
  if (detailed) {
    float3 dp_dx;
    float3 dp_dy;
    screen_position_gradients_at(tri, at, dp_dx, dp_dy);
    // The point as the eye and the point less it, never their float sum: the detail takes it from
    // its frame's origin (gfx.md, "Far from the origin"), and 420 km out the sum has a 3.1 cm step.
    const GroundShading ground =
        ground_detail_shade(params->ground_detail, params->camera.xyz, from_eye, shading_normal,
                            dp_dx, dp_dy, sampled.detail_mask, albedo, roughness,
                            params->mode == 9, wet_planed);
    // The detail view (ResolveMode::GroundDetail): data, not colour — the ripples' height over
    // their amplitude and the grain's coarse octave, each a function of (x, z) alone and mapped
    // from [-1, 1], and the share of the ripples this pixel draws (sand, slope and footprint).
    if (params->mode == 9) {
      return float4(ground.ripple * 0.5 + 0.5, ground.weight * ground.fade,
                    ground.grain * 0.5 + 0.5, 1.0);
    }
    shading_normal = ground.normal;
    albedo = ground.albedo;
    roughness = ground.roughness;
  }
  if (params->mode == 9) return float4(0.0, 0.0, 0.0, 1.0);
#ifdef MATERIAL_TERRAIN
  // W409: the water's level surface, over the ground's own detail and before the film's top, whose
  // cosine is the level's.
  if (k_scene_standing_water)
    standing_water_lay(pool, standing_water_rings(geo, s.position, pool), shading_normal, roughness,
                       metallic);
#endif
  // A film's share and the view's cosine with its normal, for each direct light's way in (W164,
  // `wet_lit`): no film, a constant, in a module without the water stage.
  float film_light = 0.0;
  float film_cos_view = 1.0;
#ifdef RESOLVE_WATER
  // A ground with no layers (the renderer's own terrain, a ground-detail material) takes the same
  // response here, over the schema's default porosity, after its detail.
  if (!wet_applied && wet_s > 0.0) {
    albedo = wet_ground_albedo(albedo, wet_s, 0.5, wet_film);
    roughness = wet_ground_roughness(roughness, wet_s, wet_film);
  }
  // **The film's top, counted once** (W164; water.md, "One count of the top"): the film's share of
  // the albedo held the top's two transmissions hemispherically (Lekner and Dorf's factor). The
  // albedo every light shares now carries the way out at the view's cosine with the film's own
  // normal, the one its mirror is taken at below, and the diffuse way in, (1 - r_e); each direct
  // light's diffuse lobe takes its own way in at its own angle (`film_light`, `wet_lit`). So the
  // sheet's water, the bared bottom inside the mesh and the filmed ground meet. `wet_bed` keeps the
  // film's share without its top, for the sheet's water to light.
  float3 wet_bed = albedo;
  if (wet_s > 0.0) {
    film_light = wet_ground_film(wet_s, wet_film);
    film_cos_view = max(dot(shading_normal, normalize(-from_eye)), k_min_n_dot_v);
    wet_bed = wet_ground_untop(albedo, film_light);
    albedo = wet_ground_film_top(albedo, film_light, film_cos_view);
  }
#else
#ifdef MATERIAL_TERRAIN
  // W409: the same top for the one film a module without the water stage has.
  if (k_scene_standing_water && wet_s > 0.0) {
    film_light = wet_ground_film(wet_s, wet_film);
    film_cos_view = max(dot(shading_normal, normalize(-from_eye)), k_min_n_dot_v);
    albedo = wet_ground_film_top(albedo, film_light, film_cos_view);
  }
#endif
#endif
  // W408: a surface the rain or a waterline has wet, last of what the material gives.
  if (k_scene_wet) {
    WetSurface wet = wet_surface_of(geo, instance, entry.y, tri, at.b, s.position, albedo,
                                    roughness, metallic);
#ifdef RESOLVE_WATER
    // W370: from an eye in the water, what is under the level is lit as a refracted hit is.
    if (eye_wet) wet = wet_surface_under_water(wet, roughness);
#endif
    albedo = wet.albedo;
    roughness = wet.roughness;
  }
#ifdef MATERIAL_TERRAIN
  // Snow on things (W410; snow_cover.slang), over all the material, its detail and its wetness made,
  // and none where a body wets the surface. The Albedo view shows the ground's snow, so it waits for
  // this too.
  if (k_scene_snow) {
    if (!card_law) {
      float3 dp_dx;
      float3 dp_dy;
      screen_position_gradients_at(tri, at, dp_dx, dp_dy);
      SnowSurface laid;
      laid.albedo = albedo;
      laid.roughness = roughness;
      laid.metallic = metallic;
      laid.emissive = sampled.emissive;
      laid.normal = shading_normal;
      const float snow = snow_on_surface<k_snow_read_pixel>(
          geo, snow_material_row(geo, instance, entry.y), material.flags, 1.0 - saturate(wet_s),
          s.position, s.normal, s.geometric, dp_dx, dp_dy, length(from_eye), params->mode != 12,
          screen_geometric_alpha2_at(geo, instance, tri, at), laid);
      if (snow > 0.0) {
        albedo = laid.albedo;
        roughness = laid.roughness;
        metallic = laid.metallic;
        sampled.emissive = laid.emissive;
        shading_normal = laid.normal;
        film_light *= 1.0 - snow;
#ifdef RESOLVE_WATER
        wet_bed = lerp(wet_bed, albedo, snow);
#endif
        snow_fade_material(material, snow);
      }
    }
    if (params->mode == 7) return float4(display_encode(albedo), 1.0);
  }
#endif
  // Everything the material gave, so none of it is left out of the stage's time.
  if (g_stop == k_stop_material) {
    return float4(lerp(albedo, shading_normal * 0.5 + 0.5, 0.25) + sampled.emissive,
                  roughness * (1.0 - 0.5 * metallic));
  }
  BrdfSurface surface;
  surface.albedo = albedo;
  surface.normal = shading_normal;
  surface.view = normalize(-from_eye);
  surface.roughness = roughness;
  surface.metallic = metallic;
  surface.specular = material_specular(material);  // R234: zero but where the material declares its own
#ifdef MATERIAL_TERRAIN
  if (k_scene_standing_water) surface.specular = standing_water_specular(pool, surface.specular);
#endif
  surface.diffuse_keep = material_diffuse_keep(material);  // R270: 1 unless its switch is on
#ifdef RESOLVE_RAY_SHADOWS
  // R235: a pane seen through keeps 1 - t of its diffuse lobe (brdf.slang), which every light and
  // the ambient take; its albedo stays whole, which a metallic part's reflectance reads.
  const float transmission = surface_transmission(params, material);
  if (k_scene_transmit && transmission > 0.0)
    surface.diffuse_keep = brdf_transmitting_keep(transmission);
#endif
  // R469: a clear coat over the surface, which no other line builds; none in a pipeline without the
  // constant. Its lobe is widened by the pixel's footprint where the surface's is.
  float coat_alpha2 = 0.0;
  if (material_coated(material) && sampled.normal_filter)
    coat_alpha2 = screen_geometric_alpha2_at(geo, instance, tri, at);
  const BrdfCoat coat =
      material_coat(material, s.normal, s.geometric, surface.view, coat_alpha2);
  // **Foliage optics** (R164; brdf.slang, "foliage"; renderer.md, "Foliage lit from both sides"):
  // a material that declares them takes a light from behind its sheet (transmitted) and, for the
  // share of it whose normals are a sphere's, from any side; its shadow ray leaves from the side of
  // the plane the light is on (`ray_side`). Every other material reads the lines it always read.
  // The two shares are read from the flags word where they are used, never held in registers
  // across the stages between (R164-2: what a pixel that declares nothing would pay for).
  const bool foliage = material_is_foliage(material) && !diagnosed(k_diagnose_foliage);  // R316
  // The card law's transmission (G305): the material's, nothing where it declares no optics. A card
  // under the law asks every light, whichever side of its plane it is on: some of its blades face
  // it.
  const float3 card_share =
      card_law && foliage ? brdf_foliage_share(albedo, material_foliage_transmit(material))
                          : float3(0.0);

  // Shadows are `shadow_visibility`'s: a ray leaves the surface offset along the geometric normal
  // by `ray_offset` (so that the quantized position the resolve reconstructs cannot start it
  // inside the float positions the acceleration structure was built from — a gap the size of the
  // receiver's own grid, not of the scene), and the cascaded maps are read at the surface itself,
  // whose own triangle the rasterizer drew into them from the same 16-bit grid.
  const float ray_bias =
      ray_offset(geo, instance, params->shadow_bias, params->shadow_bias_steps);

  // The shadow view (ResolveMode::Shadow): the sun's shadow query and nothing else, in flat values
  // a test or a person can count. White where the sun reaches the surface, black where it is
  // blocked, and mid grey where the surface faces away from the sun, so nothing is asked. It asks
  // exactly the question the shaded view below asks, with the same normal and the same surface, so
  // a pixel that is black here is a pixel the sun term is missing from there. A ray answers 0 or 1;
  // the cascaded maps answer the filtered fraction, so their penumbra is grey between the two.
  if (params->mode == 6) {
    if (!card_law && (foliage ? !foliage_lights(material, surface, params->sun.xyz)
                              : dot(surface.normal, params->sun.xyz) <= 0.0)) {
      return float4(0.5, 0.5, 0.5, 1.0);
    }
    // The sun pass's answer (R283), or the half pass's block where it took this pixel's (R288),
    // read only by a pipeline made with it.
    const bool shadow_from_pass = (k_resolve_diagnose & k_diagnose_sun_pass) != 0u;
    bool shadow_pass_blocked = false;
    if (shadow_from_pass) shadow_pass_blocked = sun_pass_said_blocked(params, pixel, pair);
#ifdef RESOLVE_RAY_SHADOWS
    // The half pass asks a foliage block's ray from the light's side too (resolve_half_sun.slang),
    // so a sheet lit through itself takes its block's answer like any other pixel (R164-2).
    if (!shadow_from_pass) g_sun_block = half_sun_answer(params, pixel, pair);
#endif
    const float v = shadow_visibility_given(
                        params, k_shadow_sun, 0u, s.position,
                        foliage || card_law ? ray_side(s.geometric, params->sun.xyz) : s.geometric,
                        ray_bias, params->sun.xyz, 1e30, shadow_from_pass, shadow_pass_blocked) *
                    sward_contact(params, instance, material.flags, s.position, s.geometric,
                                  pixel) *  // G249
                    sward_canopy(params, instance, tri, at.b, s.position,  // G250, G304
                                 foliage || card_law ? ray_side(s.geometric, params->sun.xyz)
                                                     : s.geometric);
    return float4(v, v, v, 1.0);
  }

  // With a sky, the sun and every directional light arrive through the air above the point — its
  // transmittance towards them, nothing below the planet's horizon — and the sun with its own
  // illuminance rather than the stand-in's intensity (sky.slang, `sky_light_at`).
  SkyParams* sky = (SkyParams*)params->sky_params;
  const bool has_sky = params->sky_params != 0 && !diagnosed(k_diagnose_sky);  // R316

  // R97's measurement channel: sunlight specular alone before aerial scattering or display
  // encoding. Green identifies native ground, including shadowed ground with zero red.
  if (params->mode == 11 || params->mode == 12) {
    // 512: k_material_terrain_layers, whose name only the terrain variant includes.
    if ((material.flags & 512u) == 0) return float4(0, 0, 0, 1);
    BrdfSurface specular = surface;
    specular.albedo = float3(0);
    specular.metallic = 0;
    float3 radiance = float3(0);
    if (dot(surface.normal, params->sun.xyz) > 0.0) {
      const float visibility = shadow_visibility(params, k_shadow_sun, 0u, s.position,
          s.geometric, ray_bias, params->sun.xyz, 1e30);
      float3 sun = float3(params->sun.w);
      if (has_sky) sun = sky_light_at(sky, s.position, params->sun.xyz, sky->sun_illuminance.rgb);
      radiance = brdf_direct(specular, params->sun.xyz, sun * visibility);
    }
    return float4(dot(radiance, float3(0.2126, 0.7152, 0.0722)), 1, roughness, 1);
  }

  // The sun: one direction, one intensity, no falloff; a hit anywhere along the ray removes it,
  // and a filtered map removes the fraction it covers. A visibility of 1 multiplies nothing, so a
  // ray-traced or unshadowed pixel is the bytes it always was.
  float3 color = float3(0.0);
  // A water surface (k_material_water; water.slang, docs/subsystems/water.md) is shaded by its
  // own model in place of the BSDF; every other material takes the path below exactly as before.
  // The plain modules have no branch at all (RESOLVE_WATER, above), and draw a water material, as
  // every reader but this one does, as an untextured dielectric of its shallow colour.
#ifdef RESOLVE_WATER
  if (g_count && (material.flags & k_material_water) != 0) return float4(0.0, 0.0, 64.0 / 255.0, 1.0);
  if ((material.flags & k_material_water) != 0 && resolve_water_tier() &&
      !diagnosed(k_diagnose_water_pixels) && !stop_skips(k_stop_water)) {  // R319
    color = water_pixel(params, geo, instance, visible_index, entry.y, id & 0xff, source, s,
                        from_eye, material, ray_bias);
  } else if (eye_wet) {
    // W370: under the level, in the light the water lets down and over the eye's path in it.
    color = water_eye_surface(params, instance, material.flags, surface, sampled.emissive, wet_bed,
                              s, from_eye, ray_bias);
  } else
#endif
  {
    // What the pixel's own sun query found, for a light too faint to test (below): 1 where the sun
    // was not asked.
    float sun_visibility = 1.0;
    // **The backlit sun's tier** (R177; gfx::k_shadow_foliage_backlit_estimate; renderer.md,
    // "Foliage lit from both sides"): below the top tier a sheet whose sun is behind it asks no ray
    // here; its sun is held unshadowed and added once the cache's measure of the point is known.
    float3 backlit_sun = float3(0.0);
    if (foliage && !card_law && (params->shadow_flags & k_shadow_foliage_backlit_estimate) != 0u &&
        dot(surface.normal, params->sun.xyz) <= 0.0 && !g_count &&
        foliage_lights(material, surface, params->sun.xyz)) {
      float3 sun = float3(params->sun.w);
      if (has_sky) sun = sky_light_at(sky, s.position, params->sun.xyz, sky->sun_illuminance.rgb);
      backlit_sun = foliage_direct(material, surface, params->sun.xyz, sun,
                                   brdf_direct(surface, params->sun.xyz, sun));
    } else if (card_law || (foliage ? foliage_lights(material, surface, params->sun.xyz)
                                    : dot(surface.normal, params->sun.xyz) > 0.0)) {
      g_count_sun = g_count;
      // The sun pass's answer (R283, R288; above, the shadow view's), read only by a pipeline made
      // with it.
      const bool sun_from_pass = (k_resolve_diagnose & k_diagnose_sun_pass) != 0u;
      bool sun_pass_said = false;
      if (sun_from_pass) sun_pass_said = sun_pass_said_blocked(params, pixel, pair);
#ifdef RESOLVE_RAY_SHADOWS
      // The half pass's answer where this pixel's block was taken for its pair (R126), a foliage
      // block's asked from the light's side of its plane as this pixel's own ray would be.
      if (!sun_from_pass) g_sun_block = half_sun_answer(params, pixel, pair);
#endif
      const float v = stop_skips(k_stop_sun_shadow)
                          ? 1.0
                          : shadow_visibility_given(params, k_shadow_sun, 0u, s.position,
                                                    foliage || card_law
                                                        ? ray_side(s.geometric, params->sun.xyz)
                                                        : s.geometric,
                                                    ray_bias, params->sun.xyz, 1e30, sun_from_pass,
                                                    sun_pass_said) *
                                sward_contact(params, instance, material.flags, s.position,
                                              s.geometric, pixel) *
                                sward_canopy(params, instance, tri, at.b, s.position,  // G250, G304
                                             foliage || card_law
                                                 ? ray_side(s.geometric, params->sun.xyz)
                                                 : s.geometric);
      g_count_sun = false;
#ifdef RESOLVE_RAY_SHADOWS
      g_sun_block = k_half_none;  // the lights' queries trace their own rays
#endif
      // The sun ray's counts (gfx::k_resolve_count_rays): candidates, masks, and what it found.
      if (g_count) {
        return float4(float(min(g_sun_candidates, 255u)) / 255.0,
                      float(min(g_sun_masks, 255u)) / 255.0, v > 0.0 ? 1.0 : 128.0 / 255.0, 1.0);
      }
      sun_visibility = v;
      if (v > 0.0) {
        float3 sun = float3(params->sun.w);
        if (has_sky) sun = sky_light_at(sky, s.position, params->sun.xyz, sky->sun_illuminance.rgb);
        // Every pixel's sheet lobe, and foliage's diffuse added after it (R164-2).
        if (card_law) {
          color = sward_card_direct(card,
                                    wet_lit(surface, film_light, film_cos_view, params->sun.xyz),
                                    params->sun.xyz, sun * v, card_share);
        } else {
          color = brdf_direct(wet_lit(surface, film_light, film_cos_view, params->sun.xyz),
                              params->sun.xyz, sun * v);
          if (foliage) color = foliage_direct(material, surface, params->sun.xyz, sun * v, color);
          if (k_scene_coat && coat.weight > 0.0)
            color = brdf_coat_over(coat, surface, params->sun.xyz, sun * v, color);
        }
      }
    }
    if (g_count) return float4(0.0, 0.0, 64.0 / 255.0, 1.0);  // the sun was not asked
    // The hemisphere is the whole indirect term until the lighting passes exist: the sky above the
    // horizon and the ground below it — the scene's ground albedo under this frame's sun and sky,
    // `ground_radiance` — blended by how much of the normal's cosine lobe each half fills
    // (`ambient_radiance`, brdf.slang's `brdf_hemisphere_ambient`), so a face turned towards the
    // ground is lit by the ground: a dune's slip face in shade by the sand around it. The diffuse
    // albedo takes it, and the specular lobe takes the part of it `brdf_env_specular` says a lobe of
    // this roughness reflects at this view angle — which keeps metals, which have no diffuse lobe,
    // from going black, and keeps rough stone matte at grazing (it was bare Schlick at n.v until
    // 2026-09-25, a mirror's sheen at every roughness; brdf.slang has why). The path tracer picks
    // the same two halves up as the radiance an escaped ray carries (`environment_radiance`), which
    // is what makes the two comparable.
    // The material's ambient occlusion multiplies this term and nothing else — not the sun, not the
    // point lights, not the emission — because it stands in for the part of the hemisphere the
    // surface cannot see, which is exactly what this term assumes it sees all of. A material with no
    // map multiplies nothing.
    //
    // **With a sky** the hemisphere is the sky's own: the environment of the frame's sky-view table
    // above the horizon and the ground it lights below, projected on nine spherical harmonics once a
    // frame and convolved with the cosine lobe (`sky_ambient`), so a face towards the low sun's side
    // of the sky takes its glow and one towards the ground the sand the sun and the sky light.
    float3 ambient;
    if (has_sky) {
      ambient = sky_ambient((SkyFrame*)sky->frame, surface.normal);
    } else {
      const float3 ground = ground_radiance(params->sky.rgb, params->ground.rgb, params->sun);
      ambient = ambient_radiance(params->sky.rgb, ground, surface.normal);
    }
    // A card under the law takes it over its blades' faces, not along one normal (G305).
    if (card_law) {
      float3 along, against;
      foliage_raw_ambient_pair(params, sky, has_sky, card.normal, along, against);
      ambient = sward_card_ambient(card.facing, along, against);
    }
    // **What the scene lets through of it** (R69; renderer.md, "Indirect light: the world-space
    // cache"): where the frame reads the cache, the cells round this point scale that hemisphere
    // by what the frame's structures let through; anywhere else it is the hemisphere, to the bit.
    // Foliage reads its tree's own shade as a prior (stage 7): negative for anything else.
    // R316's term: with the bounce's read out, the hemisphere stays the stand-in's.
    if (!diagnosed(k_diagnose_bounce)) {
      float crown = -1.0;
      if ((material.flags & k_material_masked) != 0u) {
        crown = gi_crown_prior(params->gi_crowns, params->gi_crown_count, instance, params->eye,
                               s.position, card_law ? card.normal : s.normal);
      }
      // `<1>`: the resolve's own surface, the one R576's diagnosis takes terms from.
      ambient = scene_ambient_of<1>(params->gi_cells, params->gi_flags, params->gi_count,
                                    params->gi_cell_scale, params->eye, s.position,
                                    length(s.position - params->camera.xyz),
                                    card_law ? card.normal : s.normal, ambient,
                                    scene_ambient_seed(g_fade_pixel, params->gi_frame,
                                                       k_ambient_seed_surface),
                                    crown);
#ifdef TERRAIN_PARTS_OUT
      // R224: what the pixel's own read did, in place of its colour (gi_cache.slang). Here, before
      // a reflection's hit reads the cache through the same function.
      if (gi_counting()) return gi_count_codes();
#endif
    }
    const float n_dot_v = card_law ? card.n_dot_v : max(dot(surface.normal, surface.view), 0.0);
    // R458: the light the highlight takes: `ambient` itself with the switch off and on a card under
    // the law, whose lobe is its blades'; else the light along the lobe, times the share of it the
    // opening holds. Here, before R71's ray, whose fade ends in this light, so the pixel just past
    // the fade and the one just under it agree under a map too. The map is read again below.
    float3 along_lobe = ambient;
    if (k_highlight_occlusion == 1u && !card_law) {
      float open = vertex_sky;
      if (material.occlusion_texture != k_no_texture) {
        open *= projected ? sample_occlusion_projected(material, projection)
                          : sample_occlusion(material, uv, duv_dx, duv_dy);
      }
      along_lobe = highlight_ambient(params, sky, has_sky, surface, n_dot_v, ambient) *
                   highlight_open_share(n_dot_v, brdf_alpha(surface.roughness), open);
    }
    // R539: the light by the horizon in place of the light along the lobe. What a crease hides of
    // the lobe is the same share whatever light the rest of it meets.
    if (k_highlight_occlusion == 2u && !card_law) {
      float open = vertex_sky;
      if (material.occlusion_texture != k_no_texture) {
        open *= projected ? sample_occlusion_projected(material, projection)
                          : sample_occlusion(material, uv, duv_dx, duv_dy);
      }
      along_lobe = highlight_horizon_ambient(params, sky, has_sky, surface, n_dot_v, ambient) *
                   highlight_open_share(n_dot_v, brdf_alpha(surface.roughness), open);
    }
    float3 indirect;
#ifdef RESOLVE_RAY_SHADOWS
    bool traced = false;  // R71: a smooth surface's ray left, and its share is `traced_specular`
    float3 traced_specular = float3(0.0);
#endif
    if (card_law) {
      // The card's blades (G305): the hemisphere over the faces the eye sees, and through them the
      // one over the others, each scaled by what the scene lets through, as foliage's is below.
      float3 along, against;
      foliage_raw_ambient_pair(params, sky, has_sky, card.normal, along, against);
      const float3 front = sward_card_ambient(card.facing, along, against);
      const float3 gain =
          select(front > float3(1e-9), ambient / max(front, float3(1e-9)), float3(1.0));
      const float3 diffuse =
          ambient + card_share * gain * sward_card_ambient(-card.facing, along, against);
      indirect = diffuse * (brdf_env_albedo(surface, n_dot_v) * (1.0 - surface.metallic)) +
                 ambient * brdf_env_specular_of(surface, n_dot_v);
    } else if (foliage) {
      // Foliage's diffuse takes the hemisphere its sheet's back sees, through `transmit`, and its
      // sphere's share the n.v-weighted mean over a sphere's visible normals (brdf.slang,
      // `brdf_foliage_ambient`), each scaled by what the scene lets through, as the front's is.
      // The front's raw ambient is evaluated again here with the back's rather than kept across
      // `scene_ambient`, whose registers every pixel pays for (R164-2).
      // `brdf_foliage_ambient` is linear in its four directions, so it is taken in two halves,
      // the sheet's and the sphere's, each from one evaluation, and no more than one pair of
      // directions is held at a time (R164-2).
      const float3 transmit = brdf_foliage_share(albedo, material_foliage_transmit(material));
      const float spread = material_foliage_spread(material);
      float3 along, against;
      foliage_raw_ambient_pair(params, sky, has_sky, surface.normal, along, against);
      const float3 gain =
          select(along > float3(1e-9), ambient / max(along, float3(1e-9)), float3(1.0));
      float3 diffuse =
          brdf_foliage_ambient(ambient, gain * against, float3(0.0), float3(0.0), transmit, spread);
      foliage_raw_ambient_pair(params, sky, has_sky, surface.view, along, against);
      diffuse += brdf_foliage_ambient(float3(0.0), float3(0.0), gain * along, gain * against,
                                      transmit, spread);
      indirect = diffuse * (brdf_env_albedo(surface, n_dot_v) * (1.0 - surface.metallic)) +
                 ambient * brdf_env_specular_of(surface, n_dot_v);
      // The backlit sun's tier (R177, above): the sun through the sheet at the share of the sky the
      // cache measured reaching this point — what the scene let through of the front's hemisphere,
      // its luminance — in place of the ray, as shadow-mapped foliage takes its back light at the
      // front's shadow term (Crysis, GPU Gems 3 ch. 16). Zero wherever the pixel traced.
      if (any(backlit_sun > float3(0.0))) {
        sun_visibility = saturate(dot(gain, float3(0.2126, 0.7152, 0.0722)));
        color += backlit_sun * sun_visibility;
      }
    } else {
#ifdef RESOLVE_RAY_SHADOWS
      // A smooth surface's specular share takes the scene along its mirror direction in place of
      // the ambient (R71; surface_reflect.slang). Behind a specialization constant, so a scene with
      // no such material compiles the line below alone. The share and the diffuse weight are the
      // declared reflectance's where a material states one (R234; brdf.slang), as below.
      float3 reflected = ambient;
      const float3 share = brdf_env_specular_of(surface, n_dot_v);
      float left = 0.0;  // R456: the share a glossy pixel leaves the ambient
#ifdef MATERIAL_TERRAIN
      // **A puddle mirrors by the same ray** (W409; terrain.md, "Standing water"), leaving the
      // water's level and not the ground under it, with the sky along the mirrored view, not the
      // hemisphere, wherever none leaves. One call for both kinds of pixel, so the module holds one
      // ray. The pool's share is counted as traced either way: it is no part of the ambient that an
      // occlusion map darkens.
      const bool pooled = k_scene_standing_water && pool.cover > 0.0;
      Surface mirror_at = s;
      reflected = along_lobe;  // R458: the light the ray's own fade ends in, below
      if (pooled) {
        reflected = lerp(along_lobe, standing_water_sky(params, sky, has_sky, surface), pool.cover);
        mirror_at.position.y += pool.depth_m;
        mirror_at.geometric = float3(0.0, 1.0, 0.0);
      }
      if (k_scene_reflect && (pooled || surface_reflect_material(material))) {
        // R456's band is the other pixels': water is a mirror, and what a glossy pixel leaves goes
        // to the ambient, where a puddle's goes to the sky above.
        if (k_scene_glossy && !pooled) {
          reflected = glossy_reflection(params, mirror_at, surface, share, ray_bias, reflected, left,
                                        traced);
        } else {
          reflected =
              surface_reflection(params, mirror_at, surface, share, ray_bias, reflected, traced);
        }
      }
      if (pooled) traced = true;
#else
      if (k_scene_reflect && surface_reflect_material(material)) {
        // `along_lobe`, the light the highlight takes: `ambient` itself but under R458's switch.
        if (k_scene_glossy) {
          reflected =
              glossy_reflection(params, s, surface, share, ray_bias, along_lobe, left, traced);
        } else {
          reflected = surface_reflection(params, s, surface, share, ray_bias, along_lobe, traced);
        }
      }
#endif
      if (traced) {
        // The traced share is added after the occlusion map, which darkens what the ambient
        // brings and not what the ray saw (below).
        indirect = ambient * (brdf_env_albedo(surface, n_dot_v) * (1.0 - surface.metallic));
        traced_specular = reflected * share;
        // What a glossy pixel leaves the ambient (R456): the ambient under the map, or under R458's
        // switch the light along the lobe, which has the opening's share in it and goes past it, as
        // the pixel past the band takes it below.
        if (k_scene_glossy) {
          if (k_highlight_occlusion == 1u || k_highlight_occlusion == 2u) {
            traced_specular += along_lobe * share * left;
          } else {
            indirect += ambient * share * left;
          }
        }
      } else
#endif
      indirect = ambient * (brdf_env_albedo(surface, n_dot_v) * (1.0 - surface.metallic) +
                            brdf_env_specular_of(surface, n_dot_v));
#ifdef MATERIAL_TERRAIN
#ifndef RESOLVE_RAY_SHADOWS
      // W409: with no ray to trace, the puddle mirrors the sky in its share.
      if (k_scene_standing_water && pool.cover > 0.0)
        indirect += brdf_env_specular_of(surface, n_dot_v) * pool.cover *
                    (standing_water_sky(params, sky, has_sky, surface) - ambient);
#endif
#endif
    }
    float openness = 1.0;  // R458 reads what the two lines below multiplied by
    if (material.occlusion_texture != k_no_texture) {
      openness = projected ? sample_occlusion_projected(material, projection)
                           : sample_occlusion(material, uv, duv_dx, duv_dy);
      indirect *= openness;
    }
    // G245: the vertex's share of the sky, as a map's: the sky's light and the bounce's, never the
    // sun's, which the canopy's law and the casters take.
    if (k_sward_shade_fade != 0u) indirect *= vertex_sky;
    // R458: the highlight of `along_lobe` in place of the one the lines above darkened by the map
    // (highlight_occlusion.slang). Not on a card under the law, nor where a ray brought the
    // highlight (R71): its share, what its fade left to `along_lobe` included, is added below, and
    // the map never darkened what the ray saw. One exchange for both values, of each's own light.
    if ((k_highlight_occlusion == 1u || k_highlight_occlusion == 2u) && !card_law) {
#ifdef RESOLVE_RAY_SHADOWS
      if (!traced)
#endif
      {
        float3 highlight = along_lobe;
#ifdef MATERIAL_TERRAIN
#ifndef RESOLVE_RAY_SHADOWS
        // W409: a puddle's share has its mirror already (above), so there it is the ambient's own.
        if (k_scene_standing_water)
          highlight = lerp(along_lobe, ambient * (openness * vertex_sky), pool.cover);
#endif
#endif
        indirect = highlight_indirect(surface, n_dot_v, indirect, ambient, highlight,
                                      openness * vertex_sky);
      }
    }
    // R469: the coat's share of the ambient, and the rest under it, R458's highlight with it: the
    // coat takes the ambient the map and the vertex's sky left, so it goes after both. The coat
    // itself reflects the ambient, not a traced ray; what the surface under it traced keeps the
    // rest too.
    if (k_scene_coat && coat.weight > 0.0) {
      indirect = brdf_coat_ambient(coat, indirect, ambient * (openness * vertex_sky));
#ifdef RESOLVE_RAY_SHADOWS
      traced_specular *= 1.0 - coat.share;
#endif
    }
#ifdef RESOLVE_RAY_SHADOWS
    // R71: after the occlusion map. The constant first, so a pipeline without it drops the line and
    // the variable at the driver's first fold rather than after its value is propagated.
#ifdef MATERIAL_TERRAIN
    if ((k_scene_reflect || k_scene_standing_water) && traced) indirect += traced_specular;  // W409
#else
    if (k_scene_reflect && traced) indirect += traced_specular;
#endif
    // R235: what lies behind a pane seen through, in the share its surface does not reflect
    // (surface_reflect.slang, `surface_through`), after the occlusion map as the traced share is.
    if (k_scene_transmit && transmission > 0.0) {
      const float3 behind = hit_raw_ambient(params, sky, has_sky, -surface.normal);
      indirect += surface_through(params, s, surface, ray_bias, behind) *
                  brdf_transmitted_share(albedo, surface.metallic, transmission,
                                         brdf_env_specular_of(surface, n_dot_v));
    }
#endif
    // **A light too faint to test** (renderer.md; R115, after Ward, "Adaptive Shadow Testing for
    // Ray Tracing", 1991): with the lights' shadows traced, a light whose unshadowed contribution
    // here is at most `light_tolerance` of the rest of the pixel's light — the sun as its query
    // left it, the ambient and the emission — is not tested. It is added at the visibility the
    // pixel's own sun query found, Ward's estimate from the sources that were tested, so where the
    // two agree the pixel is the bytes it was and where they do not it moves by at most the
    // tolerance (2^-12, a thirty-sixth of a code step of either encode). In daylight that is the
    // moon, a millionth of the sun, and a fire past a few metres; at night they are the light, and
    // are traced. The rays leave nothing else out: the sum below keeps its order.
    const bool weigh = params->light_tolerance > 0.0 &&
                       (params->shadow_flags & (k_shadow_lights | k_shadow_cascades)) ==
                           k_shadow_lights;
    const float3 k_luma = float3(0.2126, 0.7152, 0.0722);
    float3 emitted = sampled.emissive;
    if (k_scene_coat && coat.weight > 0.0) emitted *= 1.0 - coat.share;  // R469: through the coat
    const float rest = params->light_tolerance * dot(color + indirect + emitted, k_luma);
    // The analytic lights: inverse square windowed to zero at the radius, spots by their cone, and
    // a shadow ray that stops short of the light itself; a directional light (the moon) has neither
    // falloff nor end. The cascaded maps shadow only the light they were drawn from.
    // **Only the lights that reach the point** (R87; renderer.md, "Lights by reach"): the leading
    // lights with no reach, then the point's cell of the frame's grid in the array's order, which
    // is every term the whole array adds here and in the same order (material.slang).
    ResolveLight* lights = (ResolveLight*)params->lights;
    // R287's rung: the lights loop's shading out, a measurement's wrong picture (the walk sees none).
    const bool lights_out = diagnosed(k_diagnose_lights_loop);
    const uint light_count = lights_out ? 0u : params->light_count;
    LightWalk walk = light_walk_begin(
        params->light_grid != 0 && !lights_out ? params->lights + uint64_t(params->light_grid)
                                               : uint64_t(0),
        light_count, s.position);
    // R459: the pixel's step over the surface, which a lamp's picture is filtered by; nothing else
    // reads it, and with no picture in the scene it is not worked out.
    float3 light_dp_dx = float3(0.0);
    float3 light_dp_dy = float3(0.0);
    if (k_scene_lamp_pictures) screen_position_gradients_at(tri, at, light_dp_dx, light_dp_dy);
    uint i;
    // **A cap on the shadow rays a pixel traces** (renderer.md; R213, after Ward's adaptive shadow
    // testing, 1991, with the pixel's own tests for his history): where more finite lights reach
    // the point than `cap`, those a ray could be asked for are ranked by their unshadowed irradiance
    // here — the light's luminance at the point times its cosine to the normal, which no eye moves —
    // with ties to the lower index, and the heaviest traced: `cap` of them, or fewer once what the
    // rest could add is at most `light_cap_share` of what they could. The rest are added at the
    // fill. The cap counts the finite lights: a directional one (a sky's moon, which leads the
    // array) is traced as below, every pixel. The ranking only decides; **the one walk below adds
    // every light**, capped or not, with the same tests in the same order and the same arithmetic,
    // so a pixel with nothing to cut — no more finite lights reach it than `cap`, or `cap` is 0 —
    // is R87's walk to the byte, and a cut depends on the lights that reach the point and their
    // weights alone, never on how many the light grid (or the whole array) listed there.
#ifdef RESOLVE_RAY_SHADOWS
    bool capped = false;  // a cut was made: the lights ranked under `cut` are added at the fill
    uint cut = 0u;        // the word of the last light traced; every heavier word is traced too
    bool met = true;      // the share was met within the cap
    uint directional = 0u;
    const uint cap = min(params->light_cap_rays & 0xffu, k_max_light_cap_rays);
    while (directional < light_count && lights[directional].direction_type.w >= 1.5)
      directional += 1u;
    // The ranking is entered only where the walk lists more lights than the cap could take (a cheap
    // count, which decides nothing drawn: a ranking that finds no more candidates than `cap` cuts
    // nothing, and the walk below is then the uncapped one).
    if (k_scene_light_cap && cap != 0u &&
        (params->shadow_flags & (k_shadow_lights | k_shadow_cascades)) == k_shadow_lights &&
        !stop_skips(k_stop_light_shadows) && light_walk_count(walk) > cap + directional) {
      // The candidates by the cheap weight alone, with no BSDF and no ray: a rank is one word, the
      // weight's half-float bits over the index's complement (`light_cap_key`), so the ranking is
      // `cap` registers and a tie goes to the lower index. A light facing away from the surface is
      // no candidate (the walk below adds it unshadowed, as it does every light's).
      LightWalk rank = walk;
      uint top[k_max_light_cap_rays];
      [unroll] for (uint j = 0; j < k_max_light_cap_rays; ++j)
        top[j] = 0u;
      float total_w = 0.0;
      uint candidates = 0u;
      while (light_walk_next(rank, i)) {
        if (i < directional) continue;  // traced as below, uncounted
        // R464: a light that casts no shadow asks no ray, so it takes none of the cap's.
        if (!light_casts(lights[i].spot.z)) continue;
        float3 light_dir;
        float3 radiance;
        float light_distance;
        if (!light_sample(lights[i], light_ask(params->lights, i, light_dp_dx, light_dp_dy),
                          s.position, light_dir, radiance, light_distance)) {
          continue;
        }
        if (!(card_law || (foliage ? foliage_lights(material, surface, light_dir)
                                   : dot(surface.normal, light_dir) > 0.0))) {
          continue;
        }
        const float w = light_cap_weight(radiance, surface.normal, light_dir);
        total_w += w;
        candidates += 1u;
        uint key = light_cap_key(w, i);
        [unroll] for (uint j = 0; j < k_max_light_cap_rays; ++j) {  // carried down past each it outranks
          if (j < cap && key > top[j]) {
            const uint held = top[j];
            top[j] = key;
            key = held;
          }
        }
      }
      // The cut, read off the ranking: the fewest of the heaviest whose weight leaves the rest at
      // most `light_cap_share` of theirs, `cap` at most; the ranked weights as their halves, which
      // is all the decision needs.
      capped = candidates > cap;
      if (capped) {
        float ranked_w = 0.0;
        met = false;
        [unroll] for (uint j = 0; j < k_max_light_cap_rays; ++j) {
          if (j < cap && !met) {
            ranked_w += f16tof32(top[j] >> 16);
            cut = top[j];
            met = total_w - ranked_w <= params->light_cap_share * ranked_w;
          }
        }
      }
    }
    float traced_w = 0.0;
    float found_w = 0.0;
    float3 untraced = float3(0.0);
    bool filled = false;
#endif
    // **The one walk** (R87's, and the cap's): every light, in the array's order.
    while (light_walk_next(walk, i)) {
      float3 light_dir;
      float3 radiance;
      float light_distance;
      if (!light_sample(lights[i], light_ask(params->lights, i, light_dp_dx, light_dp_dy),
                        s.position, light_dir, radiance, light_distance)) {
        continue;
      }
      if (has_sky && lights[i].direction_type.w >= 1.5) {
        radiance = sky_light_at(sky, s.position, light_dir, radiance);
      }
      // Every pixel's sheet lobe, and foliage's diffuse added after it (R164-2).
      float3 lit;
      if (card_law) {
        lit = sward_card_direct(card, wet_lit(surface, film_light, film_cos_view, light_dir),
                                light_dir, radiance, card_share);
      } else {
        lit = brdf_direct(wet_lit(surface, film_light, film_cos_view, light_dir), light_dir,
                          radiance);
        if (foliage) lit = foliage_direct(material, surface, light_dir, radiance, lit);
        if (k_scene_coat && coat.weight > 0.0)
          lit = brdf_coat_over(coat, surface, light_dir, radiance, lit);
      }
      float v = 1.0;
      // R464: a light that casts no shadow is added whole here, before the faint light's test,
      // whose borrowed answer is a shadow too. An untraced module asks nothing: no pipeline of it
      // is given the constant, and a map is asked for only by the light that has one.
      if (
#ifdef RESOLVE_RAY_SHADOWS
          light_casts(lights[i].spot.z) &&
#endif
          (card_law || (foliage ? foliage_lights(material, surface, light_dir)
                                : dot(surface.normal, light_dir) > 0.0)) &&
          !stop_skips(k_stop_light_shadows)) {
        if (weigh && max(lit.r, max(lit.g, lit.b)) <= rest) {
          v = sun_visibility;  // too faint to test, whether ranked or not
        } else {
#ifdef RESOLVE_RAY_SHADOWS
          // Under a cut, a finite light ranked below it is added at the fill, after the walk.
          float w = 0.0;
          const bool ranked = capped && i >= directional;
          if (ranked) {
            w = light_cap_weight(radiance, surface.normal, light_dir);
            if (light_cap_key(w, i) < cut) {
              untraced += lit;
              filled = true;
              continue;
            }
          }
#endif
          // The ray stops short of the light by the bias and by its emitter's radius
          // (`spot.z`: a lamp's globe, R86), so the glass round a light never shadows it.
          v = shadow_visibility(params, k_shadow_lights, i + 1u, s.position,
                                foliage || card_law ? ray_side(s.geometric, light_dir)
                                                    : s.geometric,
                                ray_bias, light_dir,
                                light_distance - ray_bias - lights[i].spot.z);
#ifdef RESOLVE_RAY_SHADOWS
          if (ranked) {
            traced_w += w;
            found_w += w * v;
          }
#endif
        }
        if (v <= 0.0) continue;
      }
      // A filtered map answers a fraction; a ray, or no shadow at all, answers 1 or 0, and a 1
      // multiplies nothing, so a picture drawn before the maps could follow a light is the same.
      if (v >= 1.0) {
        color += lit;
      } else if (card_law) {
        color += lit * v;  // the law is linear in the radiance
      } else {
        float3 shaded = brdf_direct(wet_lit(surface, film_light, film_cos_view, light_dir),
                                    light_dir, radiance * v);
        if (foliage) shaded = foliage_direct(material, surface, light_dir, radiance * v, shaded);
        if (k_scene_coat && coat.weight > 0.0)
          shaded = brdf_coat_over(coat, surface, light_dir, radiance * v, shaded);
        color += shaded;
      }
    }
#ifdef RESOLVE_RAY_SHADOWS
    if (capped) {
      // The untraced at the fill: the traced ones' visibility weighted by their irradiance (the
      // default), 1, or 0 — any of the three moves the pixel by at most their unshadowed light,
      // which the cut held to the share of the traced lights' wherever it was met before the cap.
      if (filled) {
        const uint fill = (params->light_cap_rays >> 8) & 3u;
        const float at = fill == 1u ? 1.0
                         : fill == 2u ? 0.0
                         : (traced_w > 0.0 ? found_w / traced_w : sun_visibility);
        color += untraced * at;
      }
      // A pixel that stopped at the cap with its bound unmet, counted once a wave by a lane that is
      // not a helper (a helper's atomic writes nothing).
      if (!met && params->light_cap_count != 0 && !IsHelperLane()) {
        const uint n = WaveActiveCountBits(true);
        if (WaveIsFirstLane()) InterlockedAdd(*(uint*)params->light_cap_count, n);
      }
    }
#endif
    color += indirect;
    // Emission — the factor times the emissive texture — is radiance the surface gives off, added
    // after the lighting and touched by no shadow and no occlusion.
    color += emitted;
#ifdef RESOLVE_WATER
    // The wet ground's film (S99; wet_ground.slang; water.md, "The swash"): the material took the
    // saturation before the lighting (darker, smoother); what a single-lobe hemisphere cannot give a
    // film is the sky along the mirrored view, so the film's share of the indirect specular is the
    // radiance there (R129's traced reflection where the module traces) by water's Fresnel, in
    // place of the cosine-weighted hemisphere's by the BSDF's. Then the swash's foam over the lit
    // pixel, as S94 laid it. The water stage's: a measurement that skips it skips this too.
    float film_w = wet_s > 0.0 ? wet_ground_film(wet_s, wet_film) : 0.0;
#ifdef MATERIAL_TERRAIN
    // W409: a puddle's share has its mirror already (above); what a shore's film adds is the rest.
    if (k_scene_standing_water) film_w = max(film_w - pool.cover, 0.0);
#endif
    // **Under a lifted body's sheet the ground is that body's thin water** (S102, second pass;
    // water.md, "One sheet"; water.slang, `water_sheet_over_ground`): what `water_pixel_volume`
    // draws at no depth, by the same two functions — the level surface's Fresnel and glitter at
    // the body's roughness, the sky or the traced scene along the level mirror, and under it this
    // ground's own wet albedo lit through the surface — in the sheet's share of the pixel, which
    // is whole under the front and drains with the film behind it. So the mesh's edge inside the
    // sheet is no edge: either side of it is the same function of the same place. The low tier's
    // water has no volume to match, and keeps the film below.
    bool sheeted = false;
    float3 foam_ambient = ambient;
    if (wet_sheet > 0.0) {
      ResolveMaterial* table = (ResolveMaterial*)geo.materials;
      const ResolveMaterial body = table[wet_body];
      if ((body.flags & k_material_water_volume) != 0) {
        sheeted = true;
        const float3 level = float3(0.0, 1.0, 0.0);
        // The sheet's own surface (W152): its ripples on the level surface, its lobe.
        const float3 sheet_n = water_sheet_normal(level, wet_sheet_slope, 1.0);
        const float3 r = water_reflected(sheet_n, surface.view);
        float3 sheet_ambient;
        float3 sheet_reflected;
        if (has_sky) {
          sheet_ambient = sky_ambient((SkyFrame*)sky->frame, level);
          sheet_reflected = sky_environment(sky, (SkyFrame*)sky->frame, r);
        } else {
          const float3 below = ground_radiance(params->sky.rgb, params->ground.rgb, params->sun);
          sheet_ambient = ambient_radiance(params->sky.rgb, below, level);
          sheet_reflected = params->sky.rgb;
        }
        // The level surface's ambient as the water's own takes it (W161, `water_scene_ambient`):
        // the sheet is that body's water at no depth, so it is the same term by the same rule.
        sheet_ambient = water_scene_ambient(params, s, level, sheet_ambient);
#ifdef RESOLVE_RAY_SHADOWS
        sheet_reflected = water_reflection(params, s, r, ray_bias, sheet_reflected, false);
#endif
        float3 sheet_sun = float3(0.0);
        if (params->sun.y > 0.0 && dot(surface.normal, params->sun.xyz) > 0.0) {
          sheet_sun = float3(params->sun.w);
          if (has_sky) {
            sheet_sun =
                sky_light_at(sky, s.position, params->sun.xyz, sky->sun_illuminance.rgb);
          }
        }
        WaterParams sheet_w = water_of(body);
        sheet_w.roughness =
            water_sheet_roughness(wet_sheet_smooth, wet_sheet_dropped, sheet_w.roughness);
        const float3 sheet = water_sheet_over_ground(
            sheet_w, water_optics_of(table[wet_body + 1u]), surface.view, sheet_n, surface.normal,
            wet_bed, params->sun.xyz, sheet_sun, sun_visibility, sheet_ambient, sheet_reflected);
        color = lerp(color, sheet, wet_sheet);
        foam_ambient = lerp(ambient, sheet_ambient, wet_sheet);
      }
    }
    if (!sheeted && film_w > 0.0) {
      const float3 mirrored = wet_film_mirror(params, sky, has_sky, s, surface.normal, surface.view,
                                              surface.roughness, ray_bias);
      const float3 lobe_spec = brdf_env_specular_of(surface, n_dot_v);
      // The highlight the film's mirror stands in place of: with the switch off, `ambient`'s.
      float3 held = ambient * lobe_spec;
      // R540: with it on, the one the pixel holds, whatever light `along_lobe` is: what
      // `highlight_indirect` put in, or what a ray brought (R71), under the coat's share (R469).
      if (k_highlight_occlusion == 1u || k_highlight_occlusion == 2u) {
        held = along_lobe * lobe_spec;
        if (k_scene_coat && coat.weight > 0.0) held *= 1.0 - coat.share;
#ifdef RESOLVE_RAY_SHADOWS
        // The coat's share is in it already. Not over a puddle (W409), whose mirror is in it too:
        // `film_w` left the puddle its share, so the film takes the ground's highlight alone.
#ifdef MATERIAL_TERRAIN
        if (!(k_scene_standing_water && pool.cover > 0.0))
#endif
        if (k_scene_reflect && traced) held = traced_specular;
#endif
      }
      color = max(color + film_w * (mirrored - held), float3(0.0));
    }
    if (wet_foam > 0.0) {
      float3 foam_light = foam_ambient;  // under a sheet, the level surface's, as the water's foam
      if (params->sun.y > 0.0) {
        float3 sun = float3(params->sun.w);
        if (has_sky) sun = sky_light_at(sky, s.position, params->sun.xyz, sky->sun_illuminance.rgb);
        foam_light += sun * (sun_visibility * params->sun.y / k_brdf_pi);
      }
      color = lerp(color, k_water_foam_albedo * foam_light, wet_foam);
    }
#endif
  }
  // The split before the sky's stage writes the radiance as it stands: no air, no exposure (R115).
  const bool air = has_sky && !stop_skips(k_stop_sky);
  if (air) {
    // The air between the eye and the surface: what it takes out of the surface's light on the way
    // and what it scatters in, out of the frame's aerial table, which is the sky-view table's
    // parameterization with a distance, so a surface at the table's far end is the sky beyond it.
    // Then the frame's exposure.
    const float3 to_surface = from_eye;
    const float distance = length(to_surface);
    float3 inscatter = float3(0.0);
    float transmittance = 1.0;
#ifdef RESOLVE_WATER
    // W370: no air between an eye in water and what it sees, only the water already counted.
    if (!eye_wet && distance > 0.0)
      sky_aerial(sky, to_surface / distance, distance, inscatter, transmittance);
#else
    if (distance > 0.0) sky_aerial(sky, to_surface / distance, distance, inscatter, transmittance);
#endif
    // R576's diagnosis (material.slang): what the air scatters in out, what it takes out kept.
    if (dark_room_out(k_dark_room_air)) inscatter = float3(0.0);
    color = color * transmittance + inscatter;
    color = color * sky_exposure((SkyFrame*)sky->frame);
  }
  // Exposed radiance to the target's code values — the display's curve from the sky's shoulder (a
  // scene without a sky has none: its knee is 1, the SDR picture's clip), then the transfer and
  // the dither by the target's steps: the one output encode, SDR or HDR (display.slang).
  float knee = 1.0;
  if (air) knee = sky->shoulder;  // never a read through the null block
  return float4(display_output(color, knee, noise_pixel, display_target(params)), 1.0);
}
#endif

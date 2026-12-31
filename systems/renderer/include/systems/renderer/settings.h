#pragma once

// What a frame is drawn with (docs/subsystems/renderer.md). `RenderSettings` is the whole knob
// set the renderer has: the rasterization path, the view mode, the culling switches, the
// lights, the deformation mode, and the ray tracing options. It is *what the caller asked for*;
// `resolve_settings` turns it into `ResolvedSettings`, *what this device and this scene can
// actually do*, in one place, so engine-view and engine-host make the same choices and log the
// same reasons. Every choice that a device or a scene can override is made there and nowhere
// else: a path that probes `DeviceFeatures` inside a frame would drift between the two hosts.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/gfx/cluster_cull.h>
#include <domain/gfx/device.h>
#include <domain/gfx/display.h>
#include <domain/gfx/gi_cache.h>
#include <domain/gfx/look.h>
#include <domain/gfx/visibility_resolve.h>
#include <systems/renderer/pair_account.h>

#include <optional>
#include <string>
#include <string_view>

namespace engine::renderer {

struct SceneData;

// How primary visibility is produced. `Direct` draws mesh shaders straight to color with a
// depth buffer and has no visibility buffer, so it has no id or depth capture either.
enum class RasterMode : u8 { Direct, Hardware, Software, Auto, Vertex, RayTrace };

// Whose scatter spreads a bright source's light over the picture (glare.h; R473): nothing's, or a
// camera lens's.
enum class Glare : u8 { Off, Lens };

// How the sun (and, traced, the point lights) cast shadows (docs/subsystems/renderer.md,
// "Shadows"). `RayTraced` is a ray query per light against the frame's own acceleration
// structures; `Cascaded` is the sun's cascaded shadow maps, drawn by the cull pass and the
// rasterizers from the light and filtered in the resolve. `Hybrid` is both, chosen per pixel by
// distance (renderer.md, "Rays near, maps far"; R102): the ray query nearer the eye than
// `RenderSettings::shadow_ray_distance_m`, the maps past it plus `shadow_ray_band_m`, the two
// blended across the band; asked for only, since on the forest it measured slower than the rays
// alone (renderer.md has the numbers). `Auto` is ray-traced wherever the device has ray queries
// and cluster acceleration structures, cascaded maps where it has not, and off on a path that can
// have neither (direct, sw, auto).
enum class ShadowMode : u8 { Auto, Off, RayTraced, Cascaded, Hybrid };

// **Rays near, maps far**: the hybrid's defaults (renderer.md, "Rays near, maps far", has the
// measurement they come from).
inline constexpr f32 k_default_shadow_ray_distance_m = 100.0f;
inline constexpr f32 k_default_shadow_ray_band_m = 20.0f;
// **The world error a cascade accepts, in its own texels** (R103; renderer.md, "Cascaded shadow
// maps"): `RenderSettings::shadow_texel_lod`'s threshold, `renderer.shadow.texel_error`. Half a
// texel is the constant half of the maps' depth bias (`k_shadow_bias_texels`), so a receiver the
// map holds coarser than the picture draws it stays inside the bias; a whole texel moved the
// forest's near dapple measurably (docs/experiments/cascade-budget-2026-10-26.md has the ladder).
// A terrain level never takes it (R132): its DAG error bounds its rest heights, not the field the
// pool draws, and its coarser clusters shadowed the v29 ground (renderer.md, "The ground takes the
// picture's cut in every cascade").
inline constexpr f32 k_shadow_texel_error_texels = 0.5f;
// The opaque shadow proxy's threshold (R109): the alpha coverage at or above which a cluster is
// solid to a shadow ray. 0 is off, and off is the default because no threshold bought the masks'
// cost without closing the sun flecks under the forest's canopy: 0.5 and above saved nothing, 0.3
// saved 13% of the expanded forest's resolve at 11520x2160 for 1.5 FLIP points mean, all of it in
// the flecks (docs/experiments/shadow-proxy-2026-10-28.md).
inline constexpr f32 k_shadow_opaque_coverage = 0.0f;
// The coverage error a cascade accepts, in its own texels (`renderer.shadow.texel_cover`): half the
// filter's 4 x 4-texel footprint. Measured, not derived: 1 and 2 texels moved the forest's picture
// alike, 5 by three times as much.
inline constexpr f32 k_shadow_texel_cover_texels = 2.0f;
// **Far casters at rest, per cascade** (R103; renderer.md, "Cascaded shadow maps"): a cascade past
// the nearest draws a deformed instance that is not a terrain level from its rest pose when its
// reach from that pose (`InstanceDesc::bounds_padding` times `scale_max`) is under this many of the
// cascade's texels, so the pose it leaves out moves its shadow by less than a texel.
inline constexpr f32 k_shadow_rest_texels = 1.0f;

// The cascaded shadow maps' defaults (docs/subsystems/renderer.md, "Shadows"). Four cascades of
// 2048 x 2048 texels, side by side in one D32 atlas: 64 MiB, and the cascades split the camera's
// depth logarithmically from the nearest geometry to the farthest (`fit_shadow_cascades`).
inline constexpr u32 k_default_shadow_cascades = 4;
inline constexpr u32 k_default_shadow_map = 2048;
inline constexpr u32 k_max_shadow_map = 4096;

// **How water is drawn** (docs/subsystems/water.md, "Translucent by volume"; roadmap S86). `Low`
// is the surface alone: the sky reflected, the sun's glitter and a bottom colour painted by the
// depth, exactly the picture before the tier existed. `High` sees through it: the view refracted
// to the ground under the water, the ground's own colour there, and the water's absorption and
// scattering along the way, by each body's optics. It is the default on every device: it costs
// only a scene with water, in the resolve's water modules, and there a few hundredths of a
// millisecond at 1080p (water.md has the measurement).
enum class WaterQuality : u8 { Low, High };

// **Indirect light** (`renderer.gi.mode`, read at load; R69, renderer.md "Indirect light: the
// world-space cache"): `Off` is the resolve's ambient as it always was, the sky's harmonics; `Sky`
// is the world-space cache fed by rays against the frame's structures, read in its place — the
// sky's visibility through the scene (stage 1a); `Bounce` gives a ray that hits the hit point's
// light — the sun on its albedo and the cache at its cell (stage 1b). Only where the shadows are
// traced.
enum class GiMode : u8 { Off, Sky, Bounce };

// **The motion pass's place in the frame** (`renderer.motion.place`, read at load; R343, R359;
// frame-waits-on-the-card.md §16): `BeforeLight`, today's, just after the sky's passes;
// `AfterLight`, after the indirect light's section (only where the bounce's cache runs);
// `AfterResolve`, after the resolve, just before the frame's registered passes. Every place draws
// the same bytes (scene_renderer.cpp, at the motion pass, has why); a diagnostic until the flights
// choose.
enum class MotionPlace : u8 { BeforeLight, AfterLight, AfterResolve };

// How many views the frame has and how they are laid out over the target (04 §4.6,
// systems/renderer/view_set.h). `Single` is one rectilinear view over the whole target and is
// what every existing caller gets. `Surround3` is three views with per-monitor off-axis frusta,
// the arrangement the project owner plays on. `Panini` is one wide view rendered rectilinear into
// an oversampled source and resampled in the resolve.
enum class ViewLayout : u8 { Single, Surround3, Panini };

// The deformed-vertex pool's default budget, in kibibytes: 8 MiB, or 699,050 vertices — more than
// twice the largest cut E25 measured (4,831 clusters at about 65 vertices each, 3.8 MB) and about
// seven times what a 1,024-fox crowd's cut actually deforms. It is a *budget* — `GpuScene` clamps
// it down to what a block per instance's whole mesh would have taken, so a scene of one character
// still allocates exactly what it always did and can never overflow — and `--deform-pool-mib`
// raises it for a frame whose cut is larger than anything measured here.
//
// Kibibytes rather than mebibytes because a *test* has to be able to ask for a pool too small for
// its own cut: overflow is a stated behaviour (the rest pose, counted) and a behaviour nothing
// exercises is a behaviour nobody knows works.
inline constexpr u32 k_default_deform_pool_kib = 8 * 1024;
inline constexpr u32 k_min_deform_pool_kib = 1;  // a pool of nothing is not a pool
// 16 bytes a mesh vertex: 4 MiB is a 260,000-vertex character, or twenty 13,000-vertex control
// meshes. It is a default and not a limit; `--static-shape-kib` moves it.
inline constexpr u32 k_default_static_shape_kib = 4 * 1024;

struct RenderSettings {
  RasterMode raster = RasterMode::Hardware;
  ShadowMode shadows = ShadowMode::Auto;
  // gfx::ResolveMode: cluster ids, triangle shading, depth, shaded, normals, uvs, the sun's shadow,
  // the textured albedo unlit, and the material's ambient occlusion as data.
  u32 view_mode = static_cast<u32>(gfx::ResolveMode::Shaded);
  f32 lod_px = 1.0f;  // screen-space error threshold for LOD selection
  // **The foliage LOD** (renderer.md, "The foliage threshold" and "The cross-fade"; R91): the
  // threshold a coverage error is held to, in pixels — a card stands for a bough once what it
  // changes at the pixel projects to this or less — and the cross-fade's half band, a fraction of
  // the threshold (0.1 fades a switch over the projected errors 0.9 to 1.1 times it, about 10% of
  // the distance). Negative is the tunables `renderer.lod.foliage_px`
  // (`geometry::k_default_foliage_px`) and `renderer.lod.fade` (0.1), which is what
  // `resolve_settings` leaves here. A scene with no coverage errors reads neither.
  f32 foliage_px = -1.0f;
  f32 lod_fade = -1.0f;
  f32 sw_px = 32.0f;      // Auto: clusters narrower than this go to the software rasterizer
  bool cull = true;       // GPU culling and LOD selection
  bool occlusion = true;  // two-pass occlusion culling against a Hi-Z
  bool cone = true;       // backface culling of clusters by their normal cones
  // The clusters the cone test keeps out of the picture still cast ray-traced shadows: the cull
  // pass hands them to the acceleration structures as a run of their own, at the picture's LOD
  // (docs/subsystems/renderer.md, "Shadows"). Off is the old behaviour, in which a card seen from
  // behind throws no shadow; it exists to measure what the casters cost and what they restore.
  bool shadow_casters = true;
  // With the casters on, a pair **outside the camera's frustum** from which a ray towards a
  // shadowed light can reach the view is a caster too: the cull pass tests what its frustum
  // rejects against each view's caster volumes (caster_volume.h), so an object that leaves the
  // picture keeps casting into it. `shadow_distance` bounds the volume along the light. Off is the
  // old behaviour — the camera's cut alone casts — for the test that the picture is unchanged and
  // to measure what the volumes cost; it has no flag.
  bool off_frustum_casters = true;
  // The cascaded shadow maps (`ShadowMode::Cascaded`): how many cascades (1..4), how many texels a
  // side each, and how far from the camera they reach — 0 is the far side of the scene's bounds.
  // They size the depth atlas, which is why they are here where a change forces a rebuild.
  u32 shadow_cascades = k_default_shadow_cascades;
  u32 shadow_map = k_default_shadow_map;
  f32 shadow_distance = 0.0f;
  // The cascades' light-view cull tests each pair against the cascade's box. Off draws every pair
  // of the camera's cut into every cascade, which must cast exactly the same shadow — the test of
  // "culling never changes the picture" for the maps; it is a switch for that test, not a mode.
  bool shadow_frustum = true;
  // Multiplies the LOD threshold of the cascades' cull only. 1 — the only value anything but a
  // measurement uses — draws each cascade from exactly the picture's cut; larger is a coarser cut
  // in the maps than in the picture, which is the question "should a shadow's LOD be the light's
  // own" asked in numbers (docs/subsystems/renderer.md, "Shadows", has the answer).
  f32 shadow_lod_scale = 1.0f;
  // **The cascades cut by their own texels** (R103; renderer.md, "Cascaded shadow maps"): each
  // cascade also accepts a transition whose world error is at most `k_shadow_texel_error_texels` of
  // its texels, so it draws the coarser of the picture's cut and its texels' cut. False draws every
  // cascade from the picture's cut alone, as before R103; the `renderer.shadow.texel_lod` tunable
  // (true by default) is the way back without a rebuild, and both have to be on.
  bool shadow_texel_lod = true;
  // Texels the cascaded maps' lookup leaves the surface along its geometric normal at a grazing
  // surface (gfx::ShadowMapParams::normal_offset); negative is k_shadow_normal_offset_texels.
  f32 shadow_normal_offset = -1.0f;
  // **Rays near, maps far** (`ShadowMode::Hybrid`): metres from the eye within which a surface's
  // shadow is the ray query's, and the band past it over which the cascades take over. The rays'
  // shadow casters end at their sum (the caster horizon, `ResolvedSettings::caster_horizon_m`),
  // since nothing past it is asked a ray. A negative distance or band is refused by both hosts.
  f32 shadow_ray_distance_m = k_default_shadow_ray_distance_m;
  f32 shadow_ray_band_m = k_default_shadow_ray_band_m;
  bool lights = true;  // the two point lights beside the sun
  // They orbit as the frame index advances (lighting.h); off, the default since 2026-09-27, they
  // stand where frame 0 puts them, so a time-lapse's sand is lit the same from frame to frame.
  bool orbit_lights = false;
  // **The scene's own point lights** (R239; renderer.md, "Lamps"): its fires' lights and its lamps,
  // the placed props' with them. Off, a fire still burns in the medium and lights nothing, and a
  // lamp is dark; `lights` is the stand-in's two alone. engine-view's `--no-lights` turns both off.
  bool scene_lights = true;
  // The sun, degrees (lighting.h, `sun_direction`); unset takes the `renderer.sun.*` tunables.
  // Not read with a sky, whose sun its provider places (sky.h).
  std::optional<f32> sun_azimuth_deg;
  std::optional<f32> sun_elevation_deg;
  // A sky's exposure for the whole run (renderer.md, "Exposure"; engine-view's `--exposure` and
  // `--exposure-ev100`): stops added to the rule's, and a fixed exposure value that overrides it.
  // A frame's `ExposureRequest` adds to both. Nothing without a sky.
  f32 exposure_ev = 0.0f;
  std::optional<f32> exposure_ev100;
  // **The dither at the output encode** (gfx/display.h, renderer.md "The output encode", ADR-0052):
  // triangular noise of one code step of the colour target — 1/255 at 8 bits, 1/1023 at 10 —
  // added to the encoded picture before its store, a function of the pixel alone, so a sky's
  // gradient is a grain instead of bands and the same frame is the same bytes. Off draws the
  // picture rounded, which is what a test that holds the lighting model to a CPU reference within
  // a code or two measures; nothing else turns it off. A float target is never dithered.
  bool dither = true;
  // **The HDR output's display** (E39; gfx/display.h, renderer.md "HDR output"): the peak an HDR
  // picture's curve rolls off towards and the paper white a diffuse white is shown at, nits. 0
  // takes the tunable (`renderer.display.peak_nits`, `renderer.display.paper_white_nits`), then
  // what the display reports — `display_peak_nits` (DXGI's MaxLuminance) and
  // `display_paper_white_nits` (Windows' SDR white level), which a presenting host fills for the
  // output its window is on — then 1000 and 200 (`display_levels`). Read by an HDR encoding only;
  // an SDR picture is the same whatever they say.
  f32 peak_nits = 0.0f;
  f32 paper_white_nits = 0.0f;
  f32 display_peak_nits = 0.0f;
  f32 display_paper_white_nits = 0.0f;
  f32 display_min_nits = 0.0f;  // the panel's black (DXGI's MinLuminance), for the metadata
  bool deform = false;          // every instance reads the per-frame deformed-vertex pool
  u32 deform_kind = gfx::k_deform_identity;
  f32 deform_amplitude = 0.02f;
  // **Sway the generated trees** (renderer.md, "The flora stage"): an instance of a mesh that
  // carries the motion contract becomes a deformed one whose wind and walker's push bend it. On by
  // default; the `renderer.flora.motion` tunable turns it off for a run as well (both must be on),
  // and a streamed scene draws its trees rigid.
  bool flora_motion = true;
  // The deformed-vertex pool's budget in kibibytes; 0 takes `k_default_deform_pool_kib`. It sizes
  // a scene buffer, which is why it lives here beside the other things that force a rebuild.
  u32 deform_pool_kib = 0;
  // The **static shape** stage's weights, one per morph channel of the scene, and the budget for
  // the per-instance caches that keep its result. Both size scene buffers, which is why they are
  // here rather than on a frame: a weights change is cheap (one dispatch over the mesh) but
  // adding a channel is not.
  //
  // An entry left at zero is a channel the static stage does not play. The array may be shorter
  // than the scene's channel array, in which case the rest are zero; a scene with no channels
  // ignores it entirely, which is what keeps every existing picture byte-identical.
  Vector<f32> morph_static_weights;
  // Kibibytes of `gfx::DeformCacheVertex` (16 bytes a mesh vertex) the scene may spend on static
  // shape caches, handed out in instance order until it runs out. An instance that gets none runs
  // its static stage every frame over the cut — the same answer for more work, which is the same
  // graceful degradation `k_no_pool_slot` gives the pool — and is counted, in the load's log and by
  // `GpuScene::static_uncached_instances`. `renderer.deform.shape_cache_policy=near` hands them to
  // the instances nearest the eye instead (R25). 0 takes the default.
  u32 static_shape_kib = 0;
  bool rt_templates = false;  // instantiate prebuilt cluster templates instead of rebuilding
  // The most device memory the per-frame cluster acceleration structures may take, in mebibytes;
  // 0 takes the `renderer.rt.budget_mib` tunable, and that tunable's own 0, its default, takes a
  // sixteenth of the device's memory, 512 to 4,096 MiB (`resolve_rt_budget`, R107; 1,024 on every
  // device until 2026-10-27). The structures are sized by
  // what the frames build and only ever reach this under a cut that large; past it a frame drops
  // whole instances' structures, shadow casters first (docs/subsystems/renderer.md, "The ray
  // tracing chain's memory"). It bounds a scene buffer, which is why it lives here.
  u32 rt_budget_mib = 0;
  // **A rigid distance form's ray tracing structures are built once** (docs/subsystems/renderer.md,
  // "Static structures for rigid forms"). With the chain on, a streamed world's rigid forms (ring 1
  // and beyond, `SceneData::form_rigid`) are drawn at their fixed cut — the form's frontier, at
  // every distance — so their cluster and bottom-level structures are built when the scene is made
  // and every instance of a form references its one structure; the frame builds only the rest. Off
  // (or the `renderer.rt.static_forms` tunable false) is the per-frame build of every pair, with
  // the forms cut by distance as without the chain. It changes what a rigid form draws, which is
  // why it lives here.
  bool rt_static_forms = true;
  // **The caster horizon** (docs/subsystems/renderer.md, "Shadows"; R94): with traced shadows, a
  // shadow caster — a cluster the cone test or the frustum kept out of the picture — farther from
  // the eye than `shadow_distance` is not built, and is counted (`Stats::horizon_casters`), the
  // cascades' rule for the rays. Without a `shadow_distance` it is not resolved on, and the
  // volumes alone bound the casters. Off (and the `renderer.rt.caster_horizon` tunable
  // false) keeps every caster the volumes reach — except under the hybrid, whose rays' casters
  // always end at `shadow_ray_distance_m + shadow_ray_band_m`
  // (`ResolvedSettings::caster_horizon_m`).
  bool rt_caster_horizon = false;
  // One upload per distinct image per scene (docs/subsystems/renderer.md, "One upload per distinct
  // image"): every (mesh, image) a material samples is keyed by its content — the `.tex` build key,
  // or the hash of the image's encoded bytes when it is decoded — and every mesh that samples the
  // same content shares one texture and one bindless slot. Off uploads each mesh's own copy, which
  // is what every build before 2026-09-25 did; it exists to measure what sharing saves and to hold
  // the picture to the same bytes, not as a mode. It decides what the scene's textures are, which
  // is why it lives here, where a change forces a rebuild.
  bool share_textures = true;
  // **The far forest** (renderer.md, "The far forest"; ADR-0059): a streamed world's own trees past
  // what its ring's tail draws, as their coarsest forms merged per world tile into prefix
  // instances. Read at the load (`authored_rules` copies it into `AuthoredStreaming::far_forest`),
  // so a change takes a reload. engine-view's `--far-forest on|off`.
  bool far_forest = true;
  // The water's tier (`WaterQuality`). It decides what the material table holds — the volume
  // tier's optics after each water material, `gfx::set_water_optics` — which is uploaded once a
  // scene, so it lives here, where a change rebuilds the scene; the resolve module is the same.
  WaterQuality water_quality = WaterQuality::High;

  // Game seconds per real second for the dune field's time-lapse (terrain_time.h,
  // docs/subsystems/renderer.md, "The dunes in time-lapse"); 0, the default, is the scene's own
  // `time` and nothing re-evaluated. It sizes nothing, but it is a question about the scene, and
  // both hosts read their questions from here.
  f64 time_rate = 0.0;
  // The rate may change while the scene is drawn (`TerrainMotion::set_rate`; engine-view's `,` and
  // `.` in an interactive window), so a dune terrain is drawn as terrain levels even at a
  // `time_rate` of zero: the motion has to exist, standing still, for a key to set it going. It
  // costs what a still terrain's levels cost — the pool's `renderer.terrain.pool_mib` floor, the
  // rest pose evaluated once at load, no cone test on the terrain — and draws the same picture
  // (the rest pose is the mesh's heights to the bit). Nothing else asks for it.
  bool time_rate_live = false;
  // The dune generator's ground near the camera at the terrain rings' finer grids, drawn beside the
  // scene's own (terrain_rings.h, docs/subsystems/renderer.md, "The rings in the scene"): an inner
  // ring at 50 cm and a middle one at a metre by default (`terrain.rings.*`), rebuilt round the
  // camera as it moves. Off by default: they are built at load, a few seconds on the erg, and hold
  // their slots on the device whether the camera is near the ground or not.
  bool terrain_rings = false;
  // The ground drawn from the world's tiles (terrain_tiles.h; docs/subsystems/renderer.md, "The
  // ground from the world's tiles"; ADR-0050): the dune generator's terrain as the world's tile
  // grid, streamed round the camera with no end, in place of the scene's grid. A scene asks for it
  // with its `world` block's `ground`; this asks for it on any dune terrain (engine-view's
  // `--terrain-tiles`), with the world's default rings where the scene has none. It takes the place
  // of the rings.
  bool terrain_tiles = false;
  // The far levels past the world tiles' outermost ring (terrain_tiles.h, renderer.md "Ground to
  // the horizon"): coarser ground out to where the air takes it, each level twice the spacing and
  // the reach of the one inside it. -1 takes `renderer.terrain.far_levels` (6: 78 km on the endless
  // desert, past the planet's horizon line from up to 1.9 km), 0 draws none — the ground ends at
  // the outermost ring, as it did. A host reads
  // it when it builds its tile set (engine-view's `--terrain-far`).
  i32 terrain_far_levels = -1;
  // Far-lattice error estimate at load (F20). Zero takes the same-named tunable (default zero,
  // today's ratio four). The source has no height-range mip: supply a measured scene envelope
  // B(s) <= terrain_far_error_per_m * s in metres. An explicit ratio overrides the error rule.
  f32 terrain_far_error_px = 0.0f;
  f32 terrain_far_error_per_m = 0.0f;
  u32 terrain_far_ratio = 0;

  // Geometry streaming (04 §4.3 step 3, §4.9). The scene's clusters are laid out in fixed-size
  // pages, the GPU holds a budgeted subset of them in a page pool, the cull pass draws whatever is
  // resident and asks for what it is missing, and the picture converges. These size the scene's
  // page pool and its staging ring, which is why they live here beside the view count rather than
  // in the frame: changing one means rebuilding the `GpuScene`.
  bool stream = false;
  // The residency manager's budget, over the page table's own byte counts
  // (`geometry::ClusterPageDesc::bytes`). Zero is every page: streaming with nothing to evict,
  // which is the configuration the "all resident equals today's cut" test renders.
  u64 page_budget_bytes = 0;
  // How many bytes of page payload one frame may copy into the pool. Zero is
  // `k_default_upload_budget`; a value under the largest page's payload is raised to it, because a
  // budget no page fits in would never converge.
  u32 upload_budget_bytes = 0;

  // Multi-view (04 §4.6). These size the scene's per-frame working set — the visible list, the
  // argument blocks, the flags, the acceleration structures all carry a slice per view — which is
  // why they live here, where a change forces a rebuild, and not in the frame.
  ViewLayout views = ViewLayout::Single;
  f32 side_yaw = 0.0f;        // surround3: radians the side monitors are turned inward
  f32 panini_d = 1.0f;        // panini: 0 is rectilinear, 1 the classic Pannini
  f32 peripheral_lod = 1.0f;  // LOD threshold multiplier outside the attention region

  // Whether two requests would build the same scene and the same pipelines. A host that keeps a
  // loaded scene across calls uses this to decide whether it may reuse the GPU side: the
  // deformed-vertex pool and the ray tracing chain are sized by these, and the resolve's
  // pipeline is chosen by them, so anything that differs means a rebuild.
  bool operator==(const RenderSettings&) const = default;
};

// **What samples a frame over time** (ADR-0064; renderer.md, "Sampling over time: the measurement
// rule"): the block every frame's statistics, every frame record and every summary carries, so a
// reader of a cost knows what the frame was. `provider` is `Off` for every frame until a provider
// is built (roadmap R158) and for every measurement; `inputs` says the frame was drawn at a
// sub-pixel offset and wrote its motion (`renderer.reconstruction.inputs`, R154), which costs the
// motion pass and is otherwise the native frame. The sizes are the views' rasterized extent and
// the target's.
// `Registered`: a provider found by name through the registration point (reconstruction.h, R159),
// whose name `Reconstruction::registered` carries.
enum class ReconstructionProvider : u8 { Off, Engine, Registered };
// What the engine's own accumulation does with the frames (`renderer.reconstruction.accumulation`;
// renderer.md, "Sampling over time: the accumulation"): nothing; the blend a session would run;
// or the plain mean of the frames since the last reset, the converged frame a test holds to a
// reference.
enum class Accumulation : u8 { Off, On, Mean };
const char* reconstruction_provider_name(ReconstructionProvider provider) noexcept;
struct Reconstruction {
  ReconstructionProvider provider = ReconstructionProvider::Off;
  const char* registered = nullptr;  // a `Registered` provider's name (the registry's own string)
  bool inputs = false;
  u32 internal_width = 0;
  u32 internal_height = 0;
  u32 output_width = 0;
  u32 output_height = 0;
  // **A native measurement**: no provider, and drawn at the output's size. Only such a frame's
  // times are a cost; any other frame's go under `reconstructed` in its record and its summary has
  // no `gpu_ms` (flythrough.h, `frame_record`).
  bool native() const noexcept {
    return provider == ReconstructionProvider::Off && internal_width == output_width &&
           internal_height == output_height;
  }
  bool operator==(const Reconstruction&) const = default;
};

// What the device and the scene made of a `RenderSettings`. The booleans are the frame's
// actual shape; `settings` is the request with the overrides applied (`raster` may have fallen
// back to the vertex path, `cull` may have been forced on, `rt_templates` may have been
// dropped), and it is what a summary reports, because reporting the request would be a lie.
struct ResolvedSettings {
  // Every field, the character array by its elements (R405: `settings_change` compares two whole,
  // so a field added here is one a swap holds equal by default).
  bool operator==(const ResolvedSettings&) const = default;
  PairAccount pairs;
  bool caster_index_fallback = false;
  RenderSettings settings;
  bool direct = false;       // raster == Direct
  bool vertex_path = false;  // raster == Vertex
  bool ray_path = false;     // raster == RayTrace
  bool shadows = false;      // the resolve traces shadow rays
  // The ray path's second look at a hit's distance (`renderer.trace.tie_scan`, R293; gfx.md, "The
  // tie rule"): false traces no second query, a wrong tie by design, for measurement only.
  bool trace_tie_scan = true;
  // The field kinds out of the ray path's primary structures (`renderer.trace.field_out`, R321;
  // frame-waits-on-the-card.md, "The walk without the sward"): a wrong picture by design.
  bool trace_field_out = false;
  // The ray path's drawn-only instances by the rasterizer (`renderer.trace.raster_drawn_only`,
  // R226; renderer.md, "Drawn-only instances by the rasterizer in a traced frame"): the switch, on
  // the ray path of a device with mesh shaders. A frame still decides for itself
  // (`SceneRenderer::drawn_only_frame`): the reference's frame is traced whole, and so is one
  // `drawn_only_refusal` names.
  bool trace_raster_drawn_only = false;
  // R298: the second look counted (`renderer.trace.tie_count`; primary-rays-second-look.md, "Where
  // a tie can exist"): every hit, the pixels the look changed, and of them those within one
  // cluster.
  bool trace_tie_count = false;
  // The frame draws the sun's cascaded shadow maps and the resolve filters them: `Cascaded`, or
  // `Auto` on a device without ray queries, on a path that rasterizes the picture into the
  // visibility buffer in one list per pass (hw, vertex). Together with `shadows` only in the
  // hybrid.
  bool csm = false;
  // **Rays near, maps far** (`ShadowMode::Hybrid` on a device that traces, on the hw and vertex
  // paths): `shadows` and `csm` both, and the resolve picks between them per pixel by its
  // distance from the eye (`gfx::k_shadow_hybrid`).
  bool hybrid = false;
  u32 shadow_cascades = 0;  // the cascades drawn, 1..4 with `csm`, else 0
  // The spot lamps that may have a map of their own beside the cascades (R461; renderer.md, "Lamps
  // in the maps"): `renderer.shadow.lamp_maps` with `csm` and without `hybrid`, whose resolve
  // traces a lamp's shadow; else 0, and 0 where the atlas would be wider than an image may be.
  u32 lamp_maps = 0;
  // The shadow maps' runs of the visible list: a cascade each, then a lamp each.
  u32 shadow_runs() const noexcept { return csm ? shadow_cascades + lamp_maps : 0u; }
  // The cascades are cut by their own texels as well as the picture's LOD (R103): `csm`, the
  // setting and the `renderer.shadow.texel_lod` tunable all on. `shadow_texel_error` is the world
  // error a cascade accepts, in its texels: `renderer.shadow.texel_error`, by default
  // `k_shadow_texel_error_texels`.
  bool shadow_texel_lod = false;
  f32 shadow_texel_error = 0.0f;
  f32 shadow_texel_cover = 0.0f;  // the coverage error's, `renderer.shadow.texel_cover`
  // **The opaque shadow proxy** (R109; renderer.md, "The opaque shadow proxy"): with ray-traced
  // shadows, an alpha-tested cluster whose baked coverage is at least this fraction is solid to a
  // shadow ray, without its mask. `renderer.shadow.opaque_coverage`, by default
  // `k_shadow_opaque_coverage`; 0 is off, and so is every frame without the rays.
  f32 shadow_opaque_coverage = 0.0f;
  // The scene bakes the proxy's coverage table: with the rays, when the threshold above is on or
  // the measurement sweep (`renderer.shadow.sweep`, R115 stage 2) may ask for the proxy.
  bool shadow_coverage_table = false;
  // **Opacity micromaps** (R120; renderer.md, "Opacity micromaps"): the scene bakes one for its
  // alpha-tested clusters at load and the chain's drawn alpha-tested records name it, so the
  // traversal decides a micro-triangle the mask would decide the same way everywhere on it and the
  // ray loops see only the rest. On where the frame builds the chain on a device with
  // VK_EXT_opacity_micromap beside the cluster extension, `renderer.shadow.micromaps` is on (on by
  // default since R120 batch 53, with the two-state shadow answer and level 6: the v25 walk's GPU
  // frame 41.3 to 34.2 ms at 11520×2160 for 715 MB, the device's chain budget scaled by the slot
  // growth so the capacity is unchanged, `rt_device_budget_mib`; read at load) and the opaque
  // shadow proxy is off (its solid
  // clusters would be opened again by the transparent micro-triangles). `micromap_level` is the
  // level cap (`renderer.rt.micromap_level`, at most the device's) and `micromap_budget_bytes` the
  // bake's budget (`renderer.rt.micromap_mib`), which lowers the cap a level at a time until the
  // bake fits.
  bool shadow_micromaps = false;
  // The shadow rays read the micromaps two-state (`renderer.shadow.micromap_2state`, R120 stage
  // 3): an unknown micro-triangle is its centre sample's answer in the traversal, so the mask loop
  // never runs for it; the primary rays keep the four states. Only beside `shadow_micromaps`.
  bool micromap_2state = false;
  u32 micromap_level = 0;
  u64 micromap_budget_bytes = 0;
  f32 micromap_texels = 0.0f;  // `renderer.rt.micromap_texels`: a micro-triangle's most texels
  u64 micromap_store_min = 0;  // `renderer.rt.micromap_store_min`: below it, bake and store none
  // **Indirect light: the world-space cache** (R69; renderer.md, "Indirect light: the world-space
  // cache"): the mode (`renderer.gi.mode`, `Off` without traced shadows), the cache's bytes
  // (`renderer.gi.cache_mib`, made once at load), the sample pass's rays a frame over every view
  // (`renderer.gi.rays_per_frame`) and the level rule's metres of cell per metre of distance
  // (`renderer.gi.cell_scale`).
  GiMode gi_mode = GiMode::Off;
  u64 gi_cache_bytes = 0;
  u64 gi_cache_pad_bytes = 0;  // `renderer.gi.cache_pad_mib`: a diagnostic pad before it (R331)
  MotionPlace motion_place = MotionPlace::BeforeLight;  // `renderer.motion.place` (R343, R359)
  u32 gi_rays_per_frame = 0;
  f32 gi_cell_scale = 0.0f;
  bool gi_log = false;           // `renderer.gi.log`: one log line a frame of the cache's counts
  bool gi_face_blend = false;    // `renderer.gi.face_blend`: the read blends faces near an edge
  u32 gi_confident = 1;          // `renderer.gi.confident`: samples a cell is read whole at
  u32 gi_evict_age = 0;          // `renderer.gi.evict_age`: a full bucket's stale cells, 0 never
  bool gi_young_rays = false;    // `renderer.gi.young_rays`: half the rays to young cells
  bool gi_hit_fallback = false;  // `renderer.gi.hit_fallback`: the sky under a hit's ladder
  f32 gi_far_lift = 0.0f;        // `renderer.gi.far_lift`: a coarse cell lifted to the harmonics
  bool gi_reveal = false;        // `renderer.gi.reveal`: a level taken by what its difference shows
  bool gi_spread = false;        // `renderer.gi.spread`: the read by its cells' measured spreads
  bool gi_memory = false;        // `renderer.gi.memory`: a cell's memory by its own spread
  bool gi_guide = false;        // `renderer.gi.guide`: samples drawn where a coarse cell's light is
  i32 gi_show_level = -1;       // `renderer.gi.show_level`: the read takes one level whole (-1: no)
  bool gi_crown_prior = false;  // `renderer.gi.crown_prior`: foliage through its crown's shade
  f32 gi_shell_m = 0.0f;        // `renderer.gi.shell_m`: the casters round the eye (stage 4)
  u32 gi_shell_rays = 0;        // `renderer.gi.shell_rays`: the samples round the eye (stage 4)
  u32 gi_shell_refresh = 1;     // `renderer.gi.shell_refresh`: a whole cell's bounce, frames apart
  // `renderer.gi.diagnose` (R431): the terms out of the sample pass (`gfx::k_gi_diagnose_*`), a
  // measurement and a wrong picture by design. 0 with the cache off. A swap that moves it makes
  // the renderer again, as every field here does.
  u32 gi_diagnose = 0;
  // `renderer.gi.hit_read_one` (R562): a bounce's hit reads the cache by one probe a level, drawn
  // at random, in place of the eight cells round it: cheaper, and biased. False, the default,
  // leaves the pipeline as it was.
  bool gi_hit_read_one = false;
  // `renderer.gi.resolve_read_one` (R585, gi_read_one.h): the resolve's own reads by the same one
  // probe. No bit of the word below: the resolve's pipelines carry a constant of their own. False
  // where nothing is traced, whatever was asked: there is no cache there and the modules, the
  // water's `_march` ones among them, do not hold the read; the log says it was refused.
  bool gi_resolve_read_one = false;
  // `renderer.gi.hit_two_levels` (R591): a bounce's hit reads two levels of the cache's ladder and
  // not four. False, the default, leaves the pipeline as it was. Until R591 it was the other half
  // of `gi_hit_fallback` off.
  bool gi_hit_two_levels = false;
  // The sample pipeline's constant (`gfx::k_spec_gi_sample_diagnose`): the terms, the hit's read
  // and the length of its ladder.
  u32 gi_sample_word() const noexcept {
    return gi_diagnose | (gi_hit_read_one ? gfx::k_gi_sample_read_one : 0u) |
           (gi_hit_two_levels ? gfx::k_gi_sample_two_levels : 0u);
  }
  // `renderer.gi.hit_sky_ray` (R586): a bounce's hit whose cells hold too little asks the sky by a
  // ray of its own, in place of the harmonics by the ray's length. True only where there are such
  // hits: under `GiMode::Bounce` with `gi_hit_fallback`.
  bool gi_hit_sky_ray = false;
  // `renderer.gi.hit_coarse_start` (R588): a bounce's hit reads the cache from a level its ray's
  // length allows, not from its own. True only under `GiMode::Bounce`.
  bool gi_hit_coarse_start = false;
  // **Sampling over time's inputs** (`renderer.reconstruction.inputs`, read at load; R154;
  // renderer.md, "Sampling over time: the inputs"): every frame is drawn at a sub-pixel offset,
  // the motion pass writes where each pixel's surface was last frame, and last frame's views,
  // visibility buffer and deformed positions are kept. False, the default, makes none of it: no
  // buffer, no pipeline, no pass, and the frame is the frame it always was to the byte. Never on
  // the direct path, which has no visibility buffer to read.
  bool reconstruction_inputs = false;
  // The inputs asked for by themselves or for a named provider, not only by the accumulation: what
  // is left of them where the accumulation falls to off (`accumulation_off`, R495).
  bool reconstruction_inputs_asked = false;
  // **White balance** (R391, R400; renderer.md, "White balance"): the run's
  // (`renderer.display.white` and `renderer.display.white_degree`, read at load) where the run
  // names one, `off` included, and the scene's (`Sky::white` and `white_degree`) where it does not.
  // `white_by_scene` is which: only a white the scene named is moved in play
  // (`SceneRenderer::move_white`). Off on the direct path, which has no frame passes to carry it.
  gfx::DisplayWhite white = gfx::DisplayWhite::Off;
  f32 white_degree = 1.0f;
  bool white_by_scene = false;
  // **Glare** (R473; renderer.md, "Glare"): the law the finished picture's light is spread by
  // (`renderer.display.glare`) and the lens's surfaces (`renderer.display.glare_surfaces`), both
  // read at load. Off on the direct path, which has no frame passes to carry it.
  Glare glare = Glare::Off;
  u32 glare_surfaces = 0;
  // **The edge filter** (`renderer.edge_filter`, off, read at load; R478; renderer.md, "The edge
  // filter"): the encode mixes the two sides of a silhouette's staircase, found in the visibility
  // buffer. Off on the direct path, which has neither, and wherever the picture is sampled over
  // time (`accumulation`, `reconstruction_provider`).
  bool edge_filter = false;
  // **The look** (R472; renderer.md, "The look"): whether the frame is encoded through the look's
  // curve in place of the per-channel shoulder, and its numbers. The scene's (`Sky::look`) under
  // `renderer.display.look`'s default, and the defaults of `gfx::LookNumbers` where the run asks for
  // one and the scene names none. Read at load. Off on the direct path, which has no linear image.
  // The numbers are meaningless, and the defaults, while `look` is false.
  bool look = false;
  gfx::LookNumbers look_numbers;
  // **The engine's own accumulation** (`renderer.reconstruction.accumulation`, read at load; R158;
  // renderer.md, "Sampling over time: the accumulation"): off by default, and then nothing of it
  // exists. On or mean it turns the inputs on, and the frame is a reconstructed one
  // (`Reconstruction::provider` is `Engine`). `reconstruction_phases` is the offsets a cycle holds
  // (`k_sample_phases` without the accumulation); the weight and the two clip widths are the
  // blend's (`renderer.reconstruction.weight`, `.clip_still`, `.clip_moving`). What is asked for:
  // where the device has no room, the renderer's own copy goes to off (accumulation_off.h, R495).
  Accumulation accumulation = Accumulation::Off;
  // R495: what the card's budget must have free beside the accumulation before it is made
  // (`renderer.reconstruction.accumulation_reserve_mib`; renderer.md, "The budget asked first").
  u64 accumulation_reserve_bytes = 0;
  u32 reconstruction_phases = 8;
  f32 accumulation_weight = 0.1f;
  f32 accumulation_clip_still = 0.0f;
  f32 accumulation_clip_moving = 0.0f;
  f32 accumulation_motion_match = 0.0f;  // `renderer.reconstruction.motion_match`, pixels
  // R158 leg 3: the history's read between texels (`renderer.reconstruction.history_filter`: 0
  // bilinear, 1 Catmull-Rom), a reactive (water) pixel's least share of the new frame
  // (`.reactive_weight`), and whether the cross-fade's threshold turns with the phase
  // (`.fade_turn`, only with the accumulation on).
  // R159: the provider `renderer.reconstruction.provider` names, other than the engine's own
  // (reconstruction.h); empty for none. Naming one turns the inputs on and the accumulation off.
  char reconstruction_provider[32] = {};
  u32 accumulation_filter = 1;
  f32 accumulation_reactive_weight = 0.25f;
  bool accumulation_fade_turn = false;
  // `renderer.reconstruction.layout_follow` (R194 leg 2): a layout change holds only the slots it
  // wrote to their depth; false: the whole frame, as before.
  bool accumulation_layout_follow = true;
  bool accumulation_census = false;  // `renderer.reconstruction.census` (R194 leg 2)
  // R272: what a pixel does whose light changed over a still surface (`renderer.reconstruction.
  // light_follow`: 0 nothing, 1 clipped as a moving pixel, 2 the history not taken) and the
  // witness's slack (`.light_margin`).
  u32 accumulation_light_follow = 0;
  f32 accumulation_light_margin = 0.25f;
  // R317: the light's second witness, from each pixel's own samples over time (`renderer.
  // reconstruction.light_moments`: the standard deviations a sample must stray; 0, off).
  f32 accumulation_light_moments = 0.0f;
  // R317 leg 2: draw the witnesses' still test on a terrain level's ground instead of the picture
  // (`renderer.reconstruction.witness_view`, a measurement; off).
  bool accumulation_witness_view = false;
  // R342: each view's first this many rows of workgroups timed as the zone `accumulate head`, the
  // rest as `accumulate` (`renderer.reconstruction.accumulate_head_rows`, a measurement; 0, off).
  u32 accumulation_head_rows = 0;
  // R162: the sun pass asks half its pixels a ray a frame and carries the rest from the frame
  // before (`renderer.shadow.sun_alternate`, off), where the sun pass and traced shadows are on and
  // the accumulation is `On`: never under `Mean`, the reference, nor with the second light witness.
  bool sun_alternate = false;
  bool gi_shell_clip = false;   // `renderer.gi.shell_clip`: the eye's rays stop at `gi_shell_m`
  bool gi_shell_first = false;  // `renderer.gi.shell_first`: the directions are the first threads
  u32 gi_preroll = 0;           // `renderer.gi.preroll`: steps before a cold frame's own (stage 5)
  f32 gi_cut_m = 0.0f;          // `renderer.gi.cut_m`: an eye that moved this far starts cold
  // `renderer.gi.tile_windows` (R561): a wave of the sample pass takes a block of windows.
  bool gi_tile_windows = false;
  // `renderer.gi.split` (R564): the sample pass traces and lists its hits, a second lights them.
  bool gi_split = false;
  // What stands behind the cache's guides: the split's lists of hits, or under `gi_hit_sky_ray`
  // alone the one head its rays are counted in (`gfx::GiHitListHeader`); nothing without either.
  bool gi_tail() const noexcept { return gi_split || gi_hit_sky_ray; }
  u64 gi_tail_bytes(u32 views) const noexcept {
    return gi_split         ? gfx::gi_hit_block_bytes(gi_rays_per_frame) * views
           : gi_hit_sky_ray ? sizeof(gfx::GiHitListHeader)
                            : 0u;
  }
  bool occlusion = false;  // two-pass occlusion culling runs
  bool rt_chain = false;   // the frame builds acceleration structures from its visible list
  // The cull pass keeps what its cone test rejects as shadow casters, in the visible list's run
  // `gfx::k_caster_run`, and the chain builds them beside the drawn clusters. True when shadows
  // are traced, the cone test is on, and the records are build records rather than template
  // instantiations (which cannot mark a caster non-opaque) — see `resolve_settings`.
  bool casters = false;
  // **The casters in structures of their own** (R140; renderer.md, "The casters in instances of
  // their own"): casters on and `renderer.rt.caster_instances`. The top level holds a second record
  // per instance slot for its casters, which the camera's rays leave out by its mask, and a
  // caster's record is built as a drawn one's, the micromap with it. A scene lays it out when it is
  // made (`GpuScene::rt_caster_records`); a frame uses it where both say so.
  bool caster_instances = false;
  // Rigid distance forms are drawn at their fixed cut and traced against structures built once
  // (`RenderSettings::rt_static_forms`): the chain, the cull pass's cut, the setting and the
  // `renderer.rt.static_forms` tunable, and build records rather than templates. A scene with no
  // rigid form is unchanged by it.
  bool static_forms = false;
  // **The instances whose structures are kept, out of the traced frame's lists**
  // (`renderer.cull.kept_unlisted`, off, read at load; R435; renderer.md, "A kept structure's
  // instance leaves the traced lists"): `ray_path`, `static_forms` and the switch. Such a renderer
  // draws no cascade (`csm` needs a path that rasterizes its picture), so every cull run it records
  // is a camera view's and its cull's pipelines carry the switch, with no word of a run's own.
  bool kept_unlisted = false;
  // The casters are bounded by the horizon (`RenderSettings::rt_caster_horizon`): casters on, the
  // setting or the `renderer.rt.caster_horizon` tunable, and a `shadow_distance` to bound them by;
  // or the hybrid with casters, whose rays end at `shadow_ray_distance_m + shadow_ray_band_m`.
  bool caster_horizon = false;
  // Metres from the eye past which no caster is built (`gfx::CullParams::caster_horizon`): the
  // hybrid's ray reach, or `shadow_distance` where that is nearer; 0 without `caster_horizon`.
  f32 caster_horizon_m = 0.0f;
  // The vertex path draws a culled cut with one indexed draw per run (cluster_vertex_indexed.slang)
  // rather than every cluster's triangle capacity: `vertex_path`, the cull pass on, and a device
  // with geometryShader, which the draw's SV_PrimitiveID needs, and fullDrawIndexUint32, which
  // its `slot << 8 | local` indices need past 65,536 clusters in a run.
  bool vertex_indexed = false;
  // The deformed-vertex pool pass runs. True when the settings deform every instance and also
  // when the scene has a skinned instance, which `settings.deform` alone does not say: skinning
  // is one of `deform.slang`'s kinds rather than a second pass, so a scene with a character in it
  // fills the pool whether or not anyone asked for `--deform`.
  bool deform_pass = false;
  // Whether the scene's generated trees sway (`RenderSettings::flora_motion`, the tunable, a mesh
  // with the motion contract, and no streaming); it turns `deform_pass` on with it.
  bool flora_motion = false;
  // The terrain is drawn as **terrain levels** (docs/subsystems/renderer.md, "The dunes in
  // time-lapse"): its instance is deformed, and the pool pass writes its heights blended between
  // two evaluated fields of the dune generator. True when the scene's terrain is the generator's
  // and the settings move it (`time_rate` above zero), may move it later (`time_rate_live`) or ask
  // for its rings; also true for still millimetre-capable terrain requested as tiles (ADR-0057).
  // It turns `deform_pass` on with it.
  bool terrain_levels = false;
  // The terrain rings are drawn as levels beside the scene's grid (`RenderSettings::terrain_rings`
  // on a scene with terrain levels, read whole): the host builds a `TerrainRingSet` and hands it
  // to `GpuScene::create` and `TerrainMotion::start`.
  bool terrain_rings = false;
  // The terrain is drawn from the world's tiles (`RenderSettings::terrain_tiles`, or the scene's
  // `world.ground`, on a scene with terrain levels, read whole): the host builds a `TerrainTileSet`
  // and hands it to `GpuScene::create` and `TerrainMotion::start`, and the world's ring hands it
  // the tiles it holds. Never together with `terrain_rings`.
  bool terrain_tiles = false;
  // Geometry pages stream on demand. True only when the caller asked *and* the scene carries a
  // page table *and* nothing else in the frame contradicts it — see `resolve_settings` for the
  // three things that do and why each one is a refusal rather than a silent half-measure.
  bool stream = false;
  // How many views the layout has. The `GpuScene` is created before the `SceneRenderer` and so
  // before the view set, and every per-frame buffer it owns is sized by this, so the count is
  // resolved here rather than read off a `ViewSet` that does not exist yet.
  u32 view_count = 1;
};

// Why a device cannot render at all with these settings. `Ok` is the only value that lets
// `GpuScene::create` and `SceneRenderer::create` run; engine-view turns `Unavailable` into its
// exit code 3 and engine-host into protocol error 1007.
enum class RenderAvailability : u8 {
  Ok,
  NoVisibilityBuffer,  // no 64-bit buffer atomics: nothing can write the visibility buffer
  // `--raster rt`, or an explicit `--shadows rt`, on a device without cluster acceleration
  // structures and ray queries. `ShadowMode::Auto` never gets here: it turns shadows off.
  NoAccelerationStructures
};

// Largest compact geometry index for eligible pairs in all views. Drawn and caster entries
// partition each view's pairs. The allocated capacity supplies the actual build limit;
// the hit-entry table restores the rasterizer's visible index.
u64 rt_max_geometry_index(u64 pair_count, u32 views, bool casters) noexcept;

// **The streamed trees' room follows the device** (renderer.md, "A commit past the tail's budget
// withholds its farthest tiles"; roadmap R137, 2026-11-07). The room — the deform records and
// their per-frame copies, the pose table's tail regions, the push state — was capped at 1,024 MiB
// on every card from R95 until R137; the owner's v34 walk at 3840x2160 on the 32 GB RTX 5090 was
// refused at a bound of 1.09-1.16 GB for fifty seconds, a bound that then counted every tree a
// commit moved as a new record. The rule is a sixteenth of the device-local heaps, the share the
// ray tracing chain's budget takes (`rt_device_budget_mib`), never under the old 1,024 MiB and
// never over 4,096: 2,025 MiB on the 32 GB RTX 5090, 1,536 on 24 GB, 1,024 on 16 GB and below.
// Like the chain's, it is a ceiling and not an allocation: the room grows only as far as the
// trees' records need, half as much again at a time. `renderer.flora.tail_budget_mib` not zero
// overrides it.
inline constexpr u32 k_flora_tail_device_share = 16;
inline constexpr u32 k_flora_tail_floor_mib = 1024;
inline constexpr u32 k_flora_tail_ceiling_mib = 4096;
u32 flora_tail_device_budget_mib(u64 device_local_bytes) noexcept;
struct FloraTailBudget {
  u32 mib = 0;
  bool device = true;  // the device's rule; false: the tunable named it
};
// The tunable's value when it is not zero, else the device's rule. Arithmetic only.
FloraTailBudget resolve_flora_tail_budget(u32 tunable_mib, u64 device_local_bytes) noexcept;

// Applies device and scene overrides in dependency order. GpuScene supplies the final pair
// account after terrain capacities are known; a preliminary call without it defers admission.
// Past the device's index bound, drop casters; capacity counts any remaining frame drops.
// Only the visibility prefix can refuse the scene. Every override is logged.
void resolve_settings(const RenderSettings& requested, const gfx::DeviceFeatures& features,
                      const SceneData* scene, ResolvedSettings& out,
                      const PairAccount* account = nullptr);

// **The display an HDR picture is drawn for** (E39; renderer.md, "HDR output"): the peak and paper
// white in nits, and where each came from — "setting" (the run's own: `--peak-nits`), "tunable"
// (`renderer.display.*` set non-zero), "display" (what the presenting host read from the display
// its window is on) or "default" (1000 and 200). The frame summary records both.
struct DisplayLevels {
  f32 peak_nits = 0.0f;
  f32 paper_white_nits = 0.0f;
  const char* peak_source = "default";
  const char* paper_white_source = "default";
};
DisplayLevels display_levels(const RenderSettings& settings);

// Whether a device can run the resolved settings at all. Presentation is deliberately not
// checked: that is the window's requirement, not the renderer's.
RenderAvailability check_availability(const ResolvedSettings& resolved,
                                      const gfx::DeviceFeatures& features) noexcept;
// The short phrase for a refusal ("has no 64-bit buffer atomics"), for a caller with no device.
const char* availability_message(RenderAvailability availability) noexcept;
// The refusal as a host prints it: the adapter's name and, for a ray-tracing refusal, the
// sentence the device's verdict carries (`gfx::ray_tracing_degradation`), which names exactly
// the extensions that are missing. engine-view's exit 3 and engine-host's error 1007 both say
// this, so what `engine-cli gpu.adapters` reported and what the refusal says cannot drift.
std::string unavailable_reason(RenderAvailability availability, const gfx::Device& device);

// Names as the command line and the protocol spell them, and the parsers for them. One spelling
// per concept, shared by engine-view's flags and engine-host's schema strings.
const char* raster_name(RasterMode mode) noexcept;
bool parse_raster_mode(std::string_view text, RasterMode& out) noexcept;
const char* shadow_name(ShadowMode mode) noexcept;
bool parse_shadow_mode(std::string_view text, ShadowMode& out) noexcept;
// "low" or "high" (`RenderSettings::water_quality`).
const char* water_quality_name(WaterQuality quality) noexcept;
bool parse_water_quality(std::string_view text, WaterQuality& out) noexcept;
// `renderer.shadow.opaque_rays` (false), a measurement switch: the shadow rays force every caster
// opaque, so the alpha-tested masks are not evaluated (renderer.md, "Rays near, maps far").
bool shadow_opaque_rays_tunable() noexcept;
// `renderer.trace.raster_drawn_only` (false; R226), declared beside its pass in
// src/scene_renderer_drawn_only.cpp: `resolve_settings` reads it into
// `ResolvedSettings::trace_raster_drawn_only`.
bool trace_raster_drawn_only_tunable() noexcept;
// Why a traced frame under that switch is traced whole all the same: it draws more than one view,
// which no case holds yet, or a blade near the eye is a caster through its drawn structure
// (`renderer.sward.caster_m` above 0, with no coarser cut in records of its own: G269's
// `renderer.sward.caster_error_m`, `coarse_casters`). Null where the frame may be drawn mixed.
const char* drawn_only_refusal(u32 views, f32 sward_caster_m, bool coarse_casters) noexcept;
// `renderer.resolve.stop_after` (none), a measurement switch: the `gfx::ResolveStop` the frame of
// that index draws its resolve to — the tunable's stage, or under `cycle` the frame index modulo
// `gfx::k_resolve_stops` — and 0, the picture, by default (R115; renderer.md, "Where the resolve's
// time goes").
u32 resolve_stop_tunable(u64 frame_index) noexcept;
// **The resolve by pixel class** (R151; renderer.md, "The resolve by pixel class"),
// `renderer.resolve.classes`: `off`, the one fullscreen draw; `draws`, a classify pass writes each
// pixel's class as depth and the resolve is drawn once per class, depth-equal, every class by the
// scene's own module; `modules`, the same with every class that cannot touch water drawn by the
// module that has none; `auto`, `draws` on a scene that holds alpha-tested materials (leaves: the
// classes that interleave at the pixel's scale, which is what the split returns) and `off` on
// every other (`resolve_class_mode_for`, resolve_classes.h). Read when the pipelines are made and
// once a frame. A renderer made under `off` builds none of the split's and draws exactly what it
// drew; one made under `draws` or `modules` builds the split's and **not the one draw's
// pipeline** (the same module twice in one batch is the driver compiling it twice), so it can be
// turned between those two frame by frame and `off` draws as `draws` there. The picture is the
// same bytes under `off` and `draws`, and under `modules` to what two modules' arithmetic can
// differ by (renderer.md).
//
// `cycle` is a measurement choice: the pipelines of every mode are made, and frame f draws by
// (f / `k_resolve_class_cycle_frames`) % 3 — off, draws, modules — so one flight of one process
// holds the three side by side under the same load, sixteen frames at a time (a forest flight is
// four minutes of load for seconds of frames, and four flights are four loads). A renderer made
// under it also follows the tunable frame by frame when a test sets it to one of the three.
enum class ResolveClassMode : u32 { Off = 0, Draws = 1, Modules = 2, Cycle = 3, Auto = 4 };
inline constexpr u64 k_resolve_class_cycle_frames = 16;
// What the pipelines are made for: the tunable as set.
ResolveClassMode resolve_classes_tunable() noexcept;
// What the frame of that index draws: the tunable, or under `cycle` its turn; never `Cycle`, and
// `Auto` until the caller asks the scene (`resolve_class_mode_for`).
ResolveClassMode resolve_classes_tunable(u64 frame_index) noexcept;
// R287: `renderer.resolve.class_fold` (false): each class's draw by a pipeline of its own, the
// class a constant of it (`gfx::k_resolve_diagnose_class_shift`); the same picture.
bool resolve_class_fold_tunable() noexcept;
// R373: `renderer.resolve.class_module` (false): under the fold, a class that has a module of its
// own (the class folded by slangc, `resolve_class_module_name`) is drawn by that module's pipeline.
bool resolve_class_module_tunable() noexcept;
// The split's measurement switches, never defaults (R151;
// docs/experiments/resolve-by-class-2026-11-12.md): `renderer.resolve.class_mask` (127, every
// class), the classes a frame draws — a class left out keeps the clear, so a flight under one bit
// is that class's draw alone; `renderer.resolve.class_census` (false), a capture logs how many
// pixels and 2x2 quads its frame gave each class; `renderer.resolve.class_wet_plain` (false), the
// wet class by the module without water, so the pixels that then differ from the picture are the
// ones the water module wets.
struct ResolveClassMeasure {
  u32 mask = 127;
  bool census = false;
  bool wet_plain = false;
};
ResolveClassMeasure resolve_class_measure_tunables() noexcept;
// **A shading rate by region** (R126; renderer.md, "A shading rate by region"): the share of the
// frame's width at each side whose sun ray is asked once per 2x2 block of one pair,
// `renderer.resolve.half_rate_sides` — negative, the default, for `gfx::half_rate_sides`' rule (a
// third at each side of a frame wider than 2.5:1, a surround; none otherwise) — and
// `renderer.resolve.half_rate_centre` (false), the centre at half rate too. A shading rule that
// changes the picture in the regions it names; 0 and false draw every pixel's own ray.
// Under `renderer.resolve.half_rate_sweep` (a measurement switch, off) frame f takes the sides'
// share (f / 8) % 3 — 0, the tunable as set, and a half — so a flight under
// `renderer.resolve.stop_after=cycle` measures every stage at each.
f32 half_rate_sides_tunable(u64 frame_index) noexcept;
inline constexpr u32 k_half_rate_sweeps = 3;
bool half_rate_centre_tunable() noexcept;
// R283 (docs/experiments/resolve-in-passes.md): `renderer.resolve.diagnose` (0), the measurement's
// bits of `gfx::k_spec_resolve_diagnose` the resolve's pipeline is made with, a wrong picture by
// design; and `renderer.shadow.sun_pass` (false), the sun's shadow ray in a pass of its own.
u32 resolve_diagnose_tunable() noexcept;
bool sun_pass_tunable() noexcept;
// R316 (docs/experiments/resolve-in-passes.md, "Each term timed out"): `renderer.resolve.sweep`
// (0), a measurement switch. Non-zero makes the resolve's pipeline the measurement form
// (`gfx::k_resolve_diagnose_sweep`); the word frame `frame_index` takes out at run time is 0 for
// the first n frames of every cycle and then each of `gfx::k_resolve_sweep_terms` for n frames
// (n > 0), or term -n on every frame (n < 0); 0 without the switch. The record's `resolve_sweep`.
bool resolve_sweep_tunable() noexcept;
u32 resolve_sweep_word(u64 frame_index) noexcept;
// `gfx::ResolveParams::resolve_stop` for frame `frame_index`: the stop stage
// (`resolve_stop_tunable`) with the sweep's word above `gfx::k_resolve_sweep_shift`.
u32 resolve_stop_word(u64 frame_index) noexcept;
// The word a renderer made with `resolved` now gives its resolve
// (`SceneRenderer::resolve_diagnose`): the two tunables' bits and R325's shortcut
// (`renderer.water.reflect_lite`, `gfx::k_resolve_diagnose_water_reflect_lite`) where the resolve
// traces shadows and does not draw direct, else 0 (the measurement form's bit wherever the sweep is
// on and it does not). A host names it in its report before the renderer exists (engine-view's
// `machine.resolve_diagnose`).
u32 resolve_diagnose_of(const ResolvedSettings& resolved) noexcept;
// `renderer.shadow.light_tolerance` (2^-12): `gfx::ResolveParams::light_tolerance`, the share of a
// pixel's other light below which a traced light is not tested for its shadow (R115; renderer.md,
// "A light too faint to test"). 0 traces every light.
f32 shadow_light_tolerance_tunable() noexcept;
// `renderer.shadow.light_rays` (8) and `renderer.shadow.light_cap_fill` (0) as
// `gfx::ResolveParams::light_cap_rays`, and `renderer.shadow.light_cap_share` (0.002) as
// `light_cap_share`: the cap on the lights' shadow rays a pixel traces (R213; renderer.md, "A cap
// on the shadow rays a pixel traces"). A rays count of 0 traces every light.
u32 shadow_light_cap_tunable() noexcept;
f32 shadow_light_cap_share_tunable() noexcept;
// Whether the resolve's pipelines are made with the capped walk compiled in
// (`gfx::k_spec_scene_light_cap`; R213): the cap is on and the scene can light more lights than it
// — its `fires` and `lamps` behind the array's two leading lights (the stand-in's pair, or a sky's
// moon), or any prop that carries a fire or a lamp, since a tail may place any number. Read when
// the pipelines are made: a scene that cannot exceed the cap draws R87's resolve, at its cost.
inline constexpr u64 k_light_cap_leading = 2;
bool shadow_light_cap_compiled(u64 fires, u64 lamps, bool props_light) noexcept;
// **R347: what a traced hit is lit by** (renderer.md, "What a traced hit is lit by"):
// `renderer.lights.hits` — off (the default), the bounce's and the reflection's hits lit by the sun
// and the cache alone, as before; unshadowed, every fire and lamp reaching the hit added through
// the resolve's own `light_sample`; shadowed, the same with one shadow ray a hit toward one lamp
// chosen by its unshadowed light there, weighted so the frames' mean is the shadowed sum.
enum class HitLamps : u8 { Off, Unshadowed, Shadowed };
HitLamps hit_lamps_tunable() noexcept;
// Whether the pipelines are made with `gfx::k_resolve_diagnose_hit_lamps`: the tunable is not off,
// the resolve traces shadows (`shadows` and not `direct`), and the scene's file names a fire or a
// lamp, or a prop carrying one. Read when the pipelines are made, as the light cap's; the early
// compile asks it with the same file, so the two agree.
bool hit_lamps_compiled(bool traced, u64 fires, u64 lamps, bool props_light) noexcept;
// `renderer.water.white_tier` (1): `gfx::ResolveParams::water_white_tier`, the white water's tier
// (W139; water.md, "Shading"): 0 the low tier's white, 1 the top tier's.
u32 water_white_tier_tunable() noexcept;
// `renderer.foliage.backlit_tier` (1): a backlit foliage sheet's sun (R177; renderer.md, "Foliage
// lit from both sides"): 1 the top tier's ray, 0 the cache's measure where the frame reads the
// cache (`gfx::k_shadow_foliage_backlit_estimate`).
u32 foliage_backlit_tier_tunable() noexcept;
// **The sun ray's rule for alpha-tested casters this frame** (R115 stage 2): the opaque proxy's
// threshold, whether every caster is forced solid, and the stop word's counting bit. From the
// tunables — `renderer.shadow.opaque_rays` and the resolved threshold — unless
// `renderer.shadow.sweep` (a measurement switch, off) steps through `k_shadow_sweeps` fixed rules,
// one for every `gfx::k_resolve_stops` frames: frame f takes rule (f / 8) % 6, so a flight under
// `renderer.resolve.stop_after=cycle` measures every stage of every rule (renderer.md, "Where the
// resolve's time goes"). The rules: 0 the frame as set, 1 every caster solid, 2-4 the proxy at 0.5,
// 0.3 and 0.2, 5 the frame as set with the counting bit.
struct ShadowRayRule {
  bool opaque = false;
  f32 opaque_coverage = 0.0f;
  bool count = false;
  // Which of the sweep's rules this is, 0 to `k_shadow_sweeps` - 1: 0 the frame as set, and 0
  // always without `renderer.shadow.sweep`. The frame record's `sun_ray_rule` (T70).
  u32 index = 0;
};
inline constexpr u32 k_shadow_sweeps = 6;
ShadowRayRule shadow_ray_rule(u64 frame_index, f32 opaque_coverage) noexcept;
// **The sun's casters solid by region and by distance** (R139; renderer.md, "The sun's masks by
// region and by distance"): the rule the frame of that index gives the sun's ray. `far_factor`
// (`renderer.shadow.solid_far`) is how many sun penumbrae under a canopy `canopy_m`
// (`renderer.shadow.canopy_m`) a pixel must cover before its ray takes the casters as opaque, 0
// for never; `side_m` (`renderer.shadow.solid_sides`) is the receiver distance past which the side
// columns' rays do — the same sides as `half_rate_sides_tunable`, 0 outright, negative never.
// Under `renderer.shadow.region_rule` (a measurement switch, `as_set` by default) the frame takes
// none, the sides alone, the distance alone or both, or under `cycle` frame f takes (f / 8) % 4 of
// those, so a flight under `renderer.resolve.stop_after=cycle` measures every stage of each.
struct SunRegionRule {
  f32 far_factor = 0.0f;
  f32 canopy_m = 0.0f;
  f32 side_m = -1.0f;
};
inline constexpr u32 k_sun_region_sweeps = 4;
SunRegionRule sun_region_rule(u64 frame_index) noexcept;
// `renderer.water.wet_film` (true; S99; water.md, "The shore"), a **measurement switch** read once
// a frame: false sets `gfx::k_shadow_wet_film_off`, and the wet ground draws its darkening and its
// damp roughness without the film, so the shore's checks can tell the film's light from the
// saturation's. Nothing a player would set.
bool water_wet_film_tunable() noexcept;
// `renderer.water.banks` (`on`; S99; water.md, "The banks"), a measurement switch read once a
// frame: whether the frame of that index walks the channels' banks — `off` never (sets
// `gfx::k_shadow_wet_banks_off`), `cycle` when (f / 8) % 2 is 0, so one flight measures the
// banks' cost against the same frames without them.
bool water_banks_tunable(u64 frame_index) noexcept;
// The two switches above as the bits the wet ground's readers take in their `shadow_flags`: 0 at the
// defaults. The resolve's block and the reference path tracer's take them from here (R344), so a
// measurement that turns one off turns it off in both pictures.
u32 wet_ground_flags(u64 frame_index) noexcept;
// `renderer.material.normal_filter` (true), read once per scene at its material upload: a built
// normal map's normal-variance chain is uploaded beside it and widens the GGX roughness by what the
// pixel's footprint no longer resolves (R97; renderer.md, "Normal filtering"). False uploads no
// chain and sets no flag, so every material draws exactly what it drew before R97.
bool normal_filter_tunable() noexcept;
// `renderer.shadow.rest_texels` (`k_shadow_rest_texels`): a cascade past the nearest draws a
// deformed instance at rest when its reach from the rest pose is under this many of its texels
// (R103; renderer.md, "Cascaded shadow maps"); 0 poses every cascade, as before R103.
f32 shadow_rest_texels_tunable() noexcept;
// `renderer.shadow.hybrid_fit` (false): under the hybrid, the cascades begin at the ray distance
// (`ShadowFit::begin_distance`; R103, renderer.md "Rays near, maps far").
bool shadow_hybrid_fit_tunable() noexcept;
// `renderer.shadow.cascade_volume` (true): a cascade's cull also drops a pair outside every view's
// frustum swept towards the light, widened by the texels its filter reads (R49; renderer.md,
// "Cascaded shadow maps"); false draws whatever the cascade's box holds, as before.
bool shadow_cascade_volume_tunable() noexcept;
// `renderer.shadow.sweep_ground` (false; read when a GPU scene is made): the sun's off-frustum
// sweep and the cascades' fit reach the ground drawn round the eye, not the load's bounds alone
// (R436; `swept_ground_m`, renderer.md "Ray-traced").
bool shadow_sweep_ground_tunable() noexcept;
// **The occlusion term of the LOD threshold** (R118; renderer.md, "Occlusion-aware LOD"): k, the
// `renderer.lod.occluded_scale` default — a wholly hidden transition's thresholds are multiplied by
// 1 + k — and the mip bias of the hidden share's footprint, `renderer.lod.occluded_bias`.
// 0, off: on the v25 walk it returned 0.2-1.0 ms of an 11.6 ms 1080p frame for 2-16 % of the pixels
// (docs/experiments/occlusion-lod-2026-11-02.md).
inline constexpr f32 k_lod_occluded_scale = 0.0f;
inline constexpr u32 k_lod_occluded_bias = 1u;
// k for this frame: the tunable, or under `renderer.lod.occluded_cycle` n the cycle 0, k/2, k of n
// frames each (frame f takes (f / n) % 3). Measurement aside, the tunable.
f32 lod_occluded_scale_tunable(u64 frame_index) noexcept;
// k or the debug counters on: a frame with no two-pass occlusion culling builds a Hi-Z for the
// term.
bool lod_occluded_active_tunable() noexcept;
u32 lod_occluded_bias_tunable() noexcept;
bool lod_occluded_histogram_tunable() noexcept;
// `renderer.lod.occluded_foliage_only` (true): the term moves the coverage threshold alone.
bool lod_occluded_foliage_only_tunable() noexcept;
// `renderer.cull.pair_table` (true since R173): a cull run over every pair reads a pair's instance
// from the pair table (W6) rather than search; off searches (renderer.md, "Where the table costs
// more than the search: a card at idle clocks").
bool cull_pair_table_tunable() noexcept;
// `renderer.pipelines.queue` (R402; scene_renderer.h, "The pipeline queue"): on since batch 100.
bool pipeline_queue_tunable() noexcept;
// `renderer.pipelines.swap` (R405; scene_renderer.h, "A settings change swapped at a frame's
// boundary"): on by default (the owner, 2026-12-19); off, a host rebuilds for a settings change.
bool pipeline_swap_tunable() noexcept;
// `renderer.pipelines.cache_by_list` (R381; scene_pipeline_cache.h): off by default; on, a host's
// device keeps a pipeline cache file a scene's pipeline list. Read where the device is made.
bool pipeline_cache_by_list_tunable() noexcept;
// `renderer.cull.instances` (true): every cull run tests each instance's sphere first and culls
// only the survivors' pairs, with no lookup (R16, R173; renderer.md, "The cull culls instances
// first"); off runs the pass over every pair, as before.
bool cull_instances_tunable() noexcept;
// `renderer.cull.nodes` (false until its pair is flown): with the instance pass on, every cull run
// first tests nodes of up to 64 slots of one block and runs the instance pass over the survivors'
// slots alone (R188 stage 1; renderer.md, "Nodes before instances").
bool cull_nodes_tunable() noexcept;
// `renderer.cull.node_guard` (on in debug builds): each frame with nodes checks every live
// instance's sphere is inside its node's and counts the ones that are not
// (`SceneRenderer::cull_node_guard`).
bool cull_node_guard_tunable() noexcept;
// `renderer.cull.census` (false): every cull run's node and instance passes are counted, copied out
// and summed (`SceneRenderer::cull_census`; R188 stage 0).
bool cull_census_tunable() noexcept;
// `renderer.cull.retest` (false): with occlusion's two passes, the second tests only what the first
// kept or rejected by the Hi-Z alone (R188 stage 2; docs/experiments/instance-hierarchy.md).
bool cull_retest_tunable() noexcept;
// What the frame actually shadows with, as a summary reports it: "rt", "csm", "hybrid", or "off".
const char* resolved_shadow_name(const ResolvedSettings& resolved) noexcept;
// "none", "identity", "wave", or "lattice" into `deform` and `deform_kind`.
const char* deform_name(const RenderSettings& settings) noexcept;
bool parse_deform_mode(std::string_view text, bool& deform, u32& kind) noexcept;
const char* view_mode_name(u32 mode) noexcept;
bool parse_view_mode(std::string_view text, u32& out) noexcept;
// "single", "surround3", or "panini".
const char* view_layout_name(ViewLayout layout) noexcept;
bool parse_view_layout(std::string_view text, ViewLayout& out) noexcept;

}  // namespace engine::renderer

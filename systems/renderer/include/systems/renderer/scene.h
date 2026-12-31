#pragma once

// The scene, before the GPU (docs/subsystems/renderer.md). `SceneDesc` is what a caller asks
// for — mesh files and instances of them — and `SceneData` is what loading one produces: one
// merged cluster LOD DAG, one `geometry::ClusterMeshPart` per mesh, the materials and images
// each mesh named, the instance table in GPU shape, and the bounding sphere the camera frames.
//
// Loading is where the derived-data cache lives (AGENTS.md, [geometry](geometry.md)): a
// `.clusters` container named outright is read as it is, a glTF is looked up in
// `<ddc>/clusters/<key>.clusters` and built into it on a miss, and the container either app
// writes is the one both read. The cost of a load is the import and the clustering, which is
// why engine-host keeps a `SceneData` across calls and rebuilds only the GPU side when the
// settings change.

#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/json/json_value.h>
#include <core/math/math.h>
#include <domain/assets/gltf.h>
#include <domain/assets/photometric.h>
#include <domain/content_build/class_reads.h>
#include <domain/geometry/cluster_file.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/geometry/cluster_pages.h>
#include <domain/gfx/cluster_cull.h>
#include <domain/gfx/visibility_resolve.h>
#include <domain/gfx/water_spectrum.h>
#include <domain/gfx/water_swash.h>
#include <domain/gfx/wind.h>
#include <domain/scene_gen/scene_gen.h>
#include <domain/scene_gen/seat.h>
#include <domain/texture/texture_file.h>
#include <foundation/content_class/content_class.h>
#include <systems/renderer/admission.h>
#include <systems/renderer/decals.h>
#include <systems/renderer/far_forest.h>
#include <systems/renderer/fire.h>
#include <systems/renderer/lamp_picture.h>
#include <systems/renderer/material_detail.h>
#include <systems/renderer/ring_forms.h>
#include <systems/renderer/terrain.h>
#include <systems/renderer/vertex_colors.h>

#include <memory>
#include <optional>
#include <schemas/provenance.h>
#include <span>
#include <string>
#include <string_view>

namespace engine::jobs {
class JobSystem;
}

namespace engine::renderer {

// The optional `"animation"` block of a scene file's instance, **carried and never interpreted**.
//
// Playing a clip belongs to `systems/animation`, which this module must not depend on — a
// renderer that knew about clips would put the tick inside the frame, and the whole point of the
// contract is that it is outside it. But a scene file is one file, and making the host parse it a
// second time to find the animation blocks would be two parsers over one grammar. So the renderer
// reads the block into these fields and hands them to whoever asked for the scene; only the app
// resolves `clip` against an `animation::Library`.
struct SceneAnimation {
  std::string clip;  // the clip's name; empty means the skin's first clip
  f32 speed = 1.0f;  // playback rate
  f32 phase = 0.0f;  // seconds added to the starting playhead, so a crowd is not in lockstep
  // A factor on the animation tier's rule (systems/animation/visibility.h; A44): above 1 an actor
  // conspicuous beyond its limbs' travel (a bird against the sky), below 1 one not worth its
  // pixels.
  f32 lod_bias = 1.0f;
  bool play = false;  // the block was present at all
};

// One instance of a scene as a file, a grid, or a caller describes it.
//
// **A skinned instance is one that names a joint count.** `joints` is how many bone matrices the
// caller will hand this instance every frame (`FrameDesc::joints`, `InstanceJoints`), and it is
// what makes the instance read the deformed-vertex pool in skinning mode; zero is a rigid
// instance and is what every caller before skinning got. `bounds_padding` is the caller's bound,
// in the mesh's own space, on how far skinning can move a vertex from its rest position — see
// `gfx::InstanceDesc::bounds_padding` and docs/subsystems/renderer.md, "Skinned instances", for
// why the renderer takes a number rather than computing one (it has no clips and no skeleton).
struct SceneInstance {
  u32 mesh = 0;
  Transform3 transform;
  u32 joints = 0;             // bone matrices this instance is skinned by; 0 is rigid
  f32 bounds_padding = 0.0f;  // mesh-space slack on every sphere the cull pass tests it by
  // **Its base lifted onto the ground** (G301; `scene_gen::Placement::lift`, which a placement
  // hands here): a vertical shear after the rotation and scale, a point raised by `lift.x()` times
  // its x offset and `lift.z()` times its z offset from the instance's origin. Zero for everything
  // but a sward patch on ground steeper than its tilt cap. Four bytes in what was the padding
  // before `animation`, so the struct is no larger (`place_scene_instance` draws it).
  scene_gen::GroundSlope lift{};
  // Braced, like every other member's default above it: a member of class type with no
  // initializer of its own makes every aggregate initialization that stops short of it a
  // -Wmissing-field-initializers error on Clang, and `SceneInstance{mesh, transform}` is the
  // spelling three call sites use.
  SceneAnimation animation{};  // the scene file's block, for the app; the renderer never reads it
  // **Where `transform` is measured from** (ADR-0053): the instance stands at
  // `origin + transform.position`, added in f64, so an instance can be placed anywhere in the world
  // while its rotation, scale and float32 offset stay local. **A producer with a world position
  // puts it here, whole, and leaves `transform.position` zero**: the scene file's reader does (its
  // `translation` is a `worldpos`, Instance version 3), and so does a placement generator's
  // placement (`expand_placements`, from `scene_gen::Placement::position`; 2026-10-06), and a
  // scene file's scatter (its centre a `worldpos` and each instance's offset from it added in f64,
  // Scatter version 2; 2026-10-07), so an instance reaches its cell without a float on the way.
  // Zero - the world's origin, the frame every producer used until world positions were f64 - only
  // for what still hands over a float32 world position in `transform.position`: `grid_instances`,
  // a few metres round the origin by construction.
  WorldPos origin{};
  // **Where a swaying instance's phase comes from** (renderer.md, "Streamed trees sway"): the
  // number its seed is hashed from, `key * 0x9e3779b9 + 0x632be5ab`. `k_motion_key_load` is its
  // place among the loaded instances, which is what every instance of a scene read whole has
  // always used; a streamed read gives an instance the place the whole read would have given it,
  // so the two draw the same sway (a kept landmark's by `load_scene`, a streamed tree's from its
  // `authored` id through `StreamedPlacements::motion_key_base`). A tail instance with neither
  // hashes where it stands, in millimetres: a function of the instance, never of when it came.
  u32 motion_key = ~0u;
  // **The hand-off role** (G136; renderer.md, "The hand-off by distance"):
  // `scene_gen::k_handoff_near` or `k_handoff_far` for a patch placed as both its forms, which the
  // renderer gives the band `renderer.flora.sward_near_m`/`sward_fade_m` say, or its mesh's own
  // (G246; `SceneMeshInfo::handoff`); 0, everything else.
  // Bits 2-6: the sward's density share (G272; `scene_gen::handoff_thinning`).
  u8 handoff = 0;
  // **It stands on the ground** (G201 stage 2; renderer.md, "A tree seated by its footprint"): a
  // file's `ground: true` instance, a grounded scatter's, every placement generator's. What the
  // load and the world's placements seat by its mesh's seat (`SourceMesh::seat`); false for
  // everything placed at a height of its own, which is never moved.
  bool grounded = false;
  // **Its raise** (C64; renderer.md, "Content classes at load"): 0 for none, else `n` for
  // `SceneDesc::raises[n - 1]`, the class a scene file's instance gives on top of its mesh's
  // (`Instance.content_classes`, version 4), which the load joins into the instance's decision. Two
  // bytes in what was the struct's padding, so an instance that raises nothing costs no more.
  // `k_instance_omitted` is the load's own mark between its decision and the instance table.
  u16 content_classes = 0;
  // The plane under its rim the seat fitted (`scene_gen::GroundSlope`, four bytes), kept for the
  // conformed foot (stage 3); zero for an instance that was not seated.
  scene_gen::GroundSlope slope{};
  // **How it collides** (W206; scene_collision.md, "How an instance collides"): 0 for its mesh's
  // proxy, else `n` for `SceneDesc::colliders[n - 1]`, a scene file's `Instance.collision`
  // (version 5), the first of its body's `parts` boxes (W220). Two bytes in what was the struct's
  // tail padding.
  u16 collider = 0;
};

inline constexpr u32 k_motion_key_load = ~0u;

// **One instance's tint** (R261; renderer.md, "An instance's tint"): a linear factor on its
// material's base colour factor, as the code its record carries (`gfx::pack_instance_tint`). Kept
// in a list beside the instances and not in `SceneInstance`, so an instance with none costs
// nothing. A list is sorted by `instance`, an entry an instance at most.
struct InstanceTint {
  u32 instance = 0;
  u32 tint = 0;
};
// The code `tints` has for `instance`, 0 for none: a binary search, for a load or a tail's commit.
u32 instance_tint_of(std::span<const InstanceTint> tints, u32 instance) noexcept;

// The world position `source` stands at once a fit's translation has gone through its rotation and
// scale: `origin + transform.position + (R S)(fit's translation)`, in f64. What `load_scene` and
// `make_instance` place an instance at.
WorldPos instance_translation(const SceneInstance& source, const Mat4& fit) noexcept;

// **An instance's record placed by its transform, its fit and its lift** (G301;
// docs/experiments/sward-on-steep-slopes.md): `gfx::set_instance_placement` of the transform times
// the fit at `instance_translation`, and with a lift the 3x3 sheared by `I + e_y (lift.x, 0,
// lift.z)^T`, the fit's offset raised with it, the scale bound widened by the shear's norm
// `(|l| + sqrt(|l|^2 + 4)) / 2` (the bound `still_lean_record` takes for its own shear) and the
// uniform-scale bit cleared, so the cull's spheres hold the sheared form and no cone is tested.
// With no lift it is `set_instance_placement`'s call, to the bit. What every place an instance
// record is made from a `SceneInstance` calls: the load, the tail, a move and the host's moved
// records (`render.*`).
void place_scene_instance(gfx::InstanceDesc& out, const SceneInstance& source,
                          const Mat4& fit) noexcept;
// The linear part and the translation `place_scene_instance` places the record by: transform
// times fit and `instance_translation`, sheared and raised by the lift when there is one. For a
// reader that needs the drawn placement without a record (the editor's selection box).
void lifted_placement(const SceneInstance& source, const Mat4& fit, Mat4& linear,
                      WorldPos& at) noexcept;

struct TerrainDesc;
struct SourceMesh;
struct SceneMeshInfo;
struct SceneLoadReport;
// **Seats the instances standing on the ground by their meshes' seats** (G201 stage 2; renderer.md,
// "A tree seated by its footprint"; scene_gen/seat.h): every `grounded` instance whose mesh's
// source carries a seat (`SourceMesh::seat`) and no fit is lowered, where its rim stands over
// ground falling faster than its skirt reaches, by `scene_gen::seat_on_ground` on `terrain` — the
// drawn ground, with every planned edit — its holes left out; its `slope` is set. What `load_scene`
// does after the meshes load and before the authored entry takes its instances, and what the
// world's placements do a tile at a time; counted into `report`. A ground is made only when there
// is an instance to seat. `sources` and `info` are by mesh (`info` may be empty). On `pool`,
// blocks of instances in parallel, each block its own: the same instances on any thread count.
void seat_scene_instances(const TerrainDesc& terrain, std::span<SceneInstance> instances,
                          std::span<const SourceMesh> sources, std::span<const SceneMeshInfo> info,
                          SceneLoadReport& report, jobs::JobSystem* pool = nullptr);

// Where one instance's bone matrices are in the frame's one contiguous span. Parallel to the
// scene's instances, and the whole of the renderer's side of the animation contract: the caller
// hands over one span and one of these per instance, and the renderer does the rest
// (docs/subsystems/animation.md, "The renderer contract").
struct InstanceJoints {
  u32 first = 0;  // index into FrameDesc::joints
  u32 count = 0;  // 0: this instance has no matrices this tick and draws its rest pose
};

// Which mesh an empty path builds — the scenes the engine can render with **no content at all**,
// which is what the renderer's own tests and a bring-up on a new machine start from. `heightfield`
// is the dunes-and-ridges grid engine-view has always drawn with no content at all.
// `shredded_atlas` is the other kind of scene the engine needs to be able to draw from nothing:
// `geometry::build_shredded_atlas_torus` with its probe texture, a mesh whose UV atlas is thousands
// of small islands, which is what an AI mesh generator and a photogrammetry scan produce and what
// broke LOD simplification until 2026-09-19 ([geometry](geometry.md), "The shredded atlas"). It is
// a procedural scene rather than a committed asset so that the corpus can guard the defect on a
// fresh clone and without a third-party model.
enum class Procedural : u8 { heightfield, shredded_atlas };

// How a mesh is scaled and placed in its own space before any instance transform
// (`engine.scene.Fit`). A fitted mesh occupies the same volume whichever file stands in for it —
// which is what lets a Khronos placeholder and the owner's 2-million-triangle landmark share one
// set of placements and one camera path, and the occlusion a path was laid out around hold for
// both.
struct MeshFit {
  f32 height = 0.0f;   // scale so the bounding box is this tall; 0 is no height fit
  f32 extent = 0.0f;   // or so its longest side is this long, when `height` is 0
  bool ground = true;  // bottom centre of the box to the origin; false centres the box there
  bool active() const noexcept { return height > 0.0f || extent > 0.0f; }
};

// **A water body's mesh** (docs/subsystems/water.md; renderer.md, "Materials"): the scene file's
// block as it gave it, for a host that wades in it (engine-view's walker asks the water capability
// for the depth at its feet from these), and the shading numbers the reader resolved from it — the
// colours with their defaults and the waves' direction, the ground's wind where the block follows
// it — which the GPU scene packs into the mesh's one material with `gfx::k_material_water`
// (`gfx::set_water_material`). A water mesh is not a collision surface: the walker stands on the
// ground under it (scene_collision leaves out every mesh that has this).
//
// `depth` is the body's **depth map** (docs/subsystems/water.md, "The depth map"), read from the
// file beside the mesh (`<stem>.depth` for `<stem>.glb`; the water capability's
// `depth_map_bytes`, whose layout the reader mirrors): the depth on a square grid over the body,
// texel (i, j) at body-local (origin.x + i texel_m, origin.y + j texel_m) and
// `texels[j * size + i] / 65535 * (depth_max + bank_max) - bank_max` metres deep — signed since
// version 2 (S94): the bank above the level is a negative depth, down to `-bank_max`; a version-1
// file reads with `bank_max` 0. The GPU scene uploads it for the water
// branch, which shades the bottom from it rather than from the mesh's vertex depths. `size` 0: no
// map beside the mesh, and the branch reads the vertex depths as it did before the map.
struct SceneWaterDepth {
  u32 size = 0;
  Vec2 origin{};
  f32 texel_m = 0.0f;
  f32 depth_max = 0.0f;
  f32 bank_max = 0.0f;
  // What the body's mesh resolves (the file's version 3; `water::DepthMap`): its vertices' spacing
  // along a ring and far from the outline, its rings' spacing at the outline, and the spacing's
  // growth per metre in from it. A file older than version 3: four texels, four texels and 0.
  f32 mesh_far_m = 0.0f;
  f32 mesh_near_m = 0.0f;
  f32 mesh_grade = 0.0f;
  Vector<u16> texels;
};
struct SceneWater {
  scene::WaterBody body;
  gfx::WaterShading shading;
  SceneWaterDepth depth{};
  // The wind the body's waves were made at, m/s: an open body's is the ground's where the body
  // follows it, else its own `wind_m_s`; a closed body's is its own `wind_m_s` (S94, S100); a body
  // that follows the scene's wind (`scene_wind`) the scene's, and 0 when the scene's is calm (W136,
  // W153). The one wind the shore's train is raised by (`water_swash_numbers`).
  f32 wind_m_s = 0.0f;
  // The fetch that wind's sea is grown over, metres (S100 stage B; water.md, "The spectrum"): an
  // open body's `fetch_km`; a closed body's the longest reach of its own water along its wind
  // (`gfx::water_fetch_field` over its depth map), no longer than `fetch_km`.
  f32 fetch_m = 0.0f;
  // The wind's waves from the spectrum (gfx::water_spectrum; water.md, "The spectrum"), made at
  // load from the wind and the fetch: `gfx::k_water_waves` of them for every body with a wind, or
  // none, and then the material's four sines.
  Vector<gfx::WaterWave> waves;
  // **Ripples under a light wind** (W338 stage 1; water.md, "Ripples under a light wind"): the
  // table above, and every redraw of it, takes the onset and the capillary-gravity bands
  // (`gfx::water_spectrum`'s `ripples`). The `renderer.water.ripples` tunable's value when the
  // scene was read; false, the default, is the table as before W338.
  bool ripples = false;
  // **Cat's paws** (W338 stage 2; water_gust.h): the body's short ripples and its slope variance
  // follow a gust field over its wind, pixel by pixel, and the table above holds those bands whole.
  // The `renderer.water.gusts` tunable's value when the scene was read, and never without
  // `ripples`; `gust_intensity` is the scene's turbulence intensity (`gfx::wind_turbulence`).
  bool gusts = false;
  f32 gust_intensity = 0.0f;
  // **Whitecaps and wind streaks** (W133; water.md, "Whitecaps and wind streaks"): the
  // `renderer.water.whitecaps` tunable's value when the scene was read. An open body with a table
  // then carries its whitecaps behind it (`water_whitecaps_on`); false, the default, nothing does.
  // `whitecaps_fresh` is `renderer.water.whitecaps_fresh`'s, read with it: all the cover as white as
  // fresh foam, in place of foam that thins as it ages (gfx::water_whitecaps_of).
  bool whitecaps = false;
  bool whitecaps_fresh = false;
  // **A live grid body's levels fitted to its state** (W241; live_fit.h): the mesh was built with
  // every level, its `finest_only` set aside, and the renderer writes their errors each frame.
  // `renderer.water.live_levels` when the scene was read, for a body whose shape is a grid; false,
  // the default, for every other: the mesh is its finest level and no pass is recorded.
  bool live_levels = false;
  // **The scene's wind** (gfx.md, "The water reads the wind"; W136): the body follows the scene's
  // wind
  // (`Sky.wind`; the body's `wind_follow`): its wind and direction are the scene's. A varying one's
  // `waves` above are its largest sea drawn on `grid`, which spans every state that wind raises
  // over `fetch_m` (invalid for a fixed wind); the GPU scene redraws the table on the same grid as
  // the sea state moves (`renderer/scene_wind.h`). `wind_max_height_m` is that largest sea. False:
  // the body's own wind, fixed at load.
  bool scene_wind = false;
  gfx::WaterWaveGrid grid{};
  f32 wind_max_height_m = 0.0f;
  // **The swell a scene names** (gfx.md, "A swell a scene names"; W136-3): an open body following
  // the scene's wind with no swell of its own takes the sky's, and its shore's first train is that
  // swell's largest state (height, period, direction: `swell_train_*`, which hold the body's own
  // swell when it names one, S102). `sea` is the wind and swell the body draws — the
  // scene's, or with no scene wind its own wind fixed beside the scene's swell — which the GPU
  // scene's redraw asks; kind none for a body that follows neither.
  bool scene_swell = false;
  gfx::WindDesc sea{};
  f32 swell_train_m = 0.0f;
  f32 swell_train_period_s = 0.0f;
  Vec2 swell_train_to{1.0f, 0.0f};
  // A channel of flowing water's (`engine.scene.WaterChannel`; water.md, "Channels"; S96): the
  // mesh's UV.x is the flow phase, and the GPU scene sets `gfx::k_material_water_channel` on its
  // material. `body` then holds the channel's name and optics under a body's names, and no shape.
  bool channel = false;
  // A channel's description as the scene gave it (A43): what a host's water at a point answers a
  // channel from (`water::channel_water_at`; apps.md, "What a module can ask the world"). Default
  // for a body.
  scene::WaterChannel channel_source{};
  // A body's **plunges** (water.md, "The plunge"; S98): the feet of the scene's channels' falls
  // that land in it — inside its depth map, within a metre of its level — body-local,
  // the highest falls first, at most `gfx::k_water_plunges` (the reader drops the rest and says
  // so). The GPU scene packs them after the body's material (`gfx::set_water_plunges`).
  Vector<gfx::WaterPlunge> plunges;
  // A channel's **banks** (water.md, "Channels"; S99): one `gfx::WaterShore` stretch record a
  // stretch, local to the channel's instance, its fringe by the bank's material and its spray band
  // by the stretch's regime (`channel_bank_records`). The GPU scene sets each record's instance and
  // terrain mesh and uploads them beside the bodies' shores. Empty for a body.
  Vector<gfx::WaterShore> banks;
};

// **What feeds a body's shore train** (water.md, "What feeds the train"; roadmap W153;
// docs/experiments/fetch-limited-waves.md): the wind the body's waves were made at
// (`SceneWater::wind_m_s`: its own, the ground's or the scene's, 0 when that is calm) over the
// fetch the reader found (an open body's `fetch_km`, a closed body's own reach along its wind), the
// wave that wind raises there (`gfx::swash_wave`: none under force 2's onset), the map's foreshore
// slope, Stockdon's run-up and an open body's tide; an open body's swell is its train instead
// (S102). A closed body is open to nothing larger, so a still, sheltered or windless one has no
// train at all. The shore's record and the body's surface (S100) both take them from here; a host
// whose wind changes during a session redraws from the GPU scene's `water_wind_frame`.
struct WaterSwashNumbers {
  f64 wind = 0.0;
  f64 fetch_m = 0.0;
  f64 slope = 0.0;
  gfx::SwashWave wave{};
  f64 run_up = 0.0;
  f32 tide = 0.0f;
  // S102: the train's direction over deep water; with a swell, the wind sea's peak wavenumber.
  Vec2 direction{1.0f, 0.0f};
  f64 wind_k0 = 0.0;
  gfx::SwashWave wind_wave{};  // with a swell: the wind's own wave, the second train (second pass)
};
WaterSwashNumbers water_swash_numbers(const SceneWater& water);

// **A body's height function** (S100; water_swash.h, `WaterSurface`; water.md, "The mesh"): the
// surface the GPU scene uploads and its field (`gfx::k_water_field_channels` floats a texel: the
// depth, the train's arrival, the flux's shares). Here since S113 (water_surf.cpp; until then the
// GPU scene's own), so a host's ears read the arrival the picture's waves are drawn from.
void water_surface_of(const SceneWater& water, const WaterSwashNumbers& n, gfx::WaterSurface& out,
                      Vector<f32>& field);

// **A body's wave table into its resolve material** (S93; W338 stage 1; water.md, "Ripples under a
// light wind"): when the body has a table (`gfx::k_water_waves` waves), the table into `entries`
// and the material's flags `gfx::k_material_water_spectrum`, with `gfx::k_material_water_capillary`
// where the table was drawn with the ripples (`SceneWater::ripples`), and with the gusts beside
// them (`SceneWater::gusts`, stage 2) the gust bit and the gust word in the chop's slot
// (`gfx::set_water_gusts`) — the resolve's half of the switches, written here so a case reads it
// with no device (the GPU scene's one caller). With `SceneWater::whitecaps`, an open body's record
// for its load's wind goes in after the waves (W133; gfx/water_whitecaps.h). False, with nothing
// written, for a body that draws its four sines.
bool water_material_spectrum(const SceneWater& water, gfx::ResolveMaterial& material,
                             gfx::ResolveMaterial (&entries)[gfx::k_water_wave_entries]);

// **Where a body's train breaks, for a host's ears** (S113; world_sound.md, "Running water and the
// surf"): one record a `cell_m` square of the depth map where **the field loses wave energy** — the
// flux its `kept` share gives up along the train's ray from each texel's upwind neighbours, which
// is where the group's waves break by the ratio the picture's white water is drawn by — and none
// where it loses nothing (behind a bar, a face whose kept share does not fall). `power_w_m` is the
// cell's loss over its width `length_m`, so a transect's records sum to the flux in less the flux
// out whatever the cell (the sea's deep-water flux, times `incident` squared, times the fall of
// `kept` squared). Body-local in x and z at the body's level, placed at the texel losing most, the
// shore's direction there (across the arrival's gradient), the breaking height (the wave there,
// at most 0.78 of the depth), the surf similarity over the texel's own foreshore slope, and the
// train's period and arrival there, so a crest stands there at the water's clock `arrival_s + n
// period_s` as the picture draws it. None for a body with no train.
struct SurfRecord {
  Vec2 at{};
  Vec2 along{1.0f, 0.0f};
  f32 length_m = 0.0f;
  f32 power_w_m = 0.0f;
  f32 height_m = 0.0f;
  f32 surf_similarity = 0.0f;
  f32 period_s = 0.0f;
  f32 arrival_s = 0.0f;
};
// The scan over a field already built (`water_surface_of`'s, as the GPU scene keeps it: one pass,
// no build), and the form that builds the field first (the water's own cases).
void water_surf_records(const SceneWater& water, const gfx::WaterSurface& surface,
                        std::span<const f32> field, f64 cell_m, Vector<SurfRecord>& out);
void water_surf_records(const SceneWater& water, f64 cell_m, Vector<SurfRecord>& out);
// A GPU scene's records for a host (`GpuScene::surf_table`): mesh m's are `count[m]` from
// `records[first[m]]`, body-local, scanned once a body mesh at the upload of a heard load
// (`SceneData::heard`), 16 m cells; both spans are empty, or one entry a mesh.
struct SurfTable {
  std::span<const SurfRecord> records;
  std::span<const u32> first;
  std::span<const u32> count;
  i64 scan_ns = 0;  // what the scans cost the upload
};
inline constexpr f64 k_surf_cell_m = 16.0;

// What a scene file said about one mesh besides its path: what to call it, which bytes it must
// be, where it came from, and how to fit it. Parallel to `SceneDesc::meshes`, or empty.
struct SceneMeshInfo {
  std::string name;
  u64 hash = 0;  // `assets::source_bytes_hash` the file must have; 0 is unchecked
  // "scene", "overlay" (a manifest's replacement), "prop", "terrain", or "water"
  const char* origin = "scene";
  MeshFit fit;
  // **The texels a metre this mesh's closest view resolves** (schema `Mesh.texel_density`; G14,
  // texture.md "Sized by the asset"): 0 takes the scene's (`SceneDesc::texel_density`), a negative
  // value caps none of its textures whatever the scene says.
  f32 texel_density = 0.0f;
  // **What its foliage sounds as, declared** (schema `Mesh.sound`; S112): `k_sound_undeclared`
  // when the file says nothing (a generated tree's species decides, else it is silent), otherwise
  // `scene::SoundCanopy`'s value; the needles' width in millimetres, 0 for the default.
  static constexpr u8 k_sound_undeclared = 0xff;
  u8 sound_canopy = k_sound_undeclared;
  f32 sound_needle_mm = 0.0f;
  // **How its materials place their texels, declared** (schema `Mesh.sampling`; T150): in order,
  // each a material index (-1 for all) and whether it is stochastic, applied over what the file
  // says once the mesh is loaded, so a later entry wins. Empty: as the file says.
  struct MaterialSampling {
    i32 material = -1;
    bool stochastic = true;
  };
  Vector<MaterialSampling> sampling;
  // **How its materials are projected by their surfaces' facing, declared** (schema
  // `Mesh.projection`; R236): in order, each a material index (-1 for all) and the projection's
  // section 33 bits (`geometry::material_sampling_projection`; 0 none), applied over what the file
  // says after `sampling`. Empty: as the file says.
  struct MaterialProjection {
    i32 material = -1;
    u32 bits = 0;
  };
  Vector<MaterialProjection> projection;
  // **How its materials hold the scene's snow, declared** (schema `Mesh.snow`; W410): in order, each
  // a material index (-1 for all), the share it keeps and the angle its snow slides at, where the
  // file gives one. Read where the ground lays its snow on things (snow_cover.h). Empty: as the
  // ground holds it.
  struct MaterialSnow {
    i32 material = -1;
    f32 hold = 1.0f;
    std::optional<f32> slide_deg;
  };
  Vector<MaterialSnow> snow;
  // **The detail maps laid over its materials, declared** (schema `Mesh.detail`; R468,
  // material_detail.h): in order, a later entry over an earlier one for the same material. Drawn
  // only with `renderer.material.detail_map` on when the scene is loaded. Empty: none.
  Vector<MaterialDetail> detail;
  // **How its instances cast, declared** (schema `Mesh.caster_policy`; T151): each field the file
  // left out is empty and keeps the mesh's species' policy, or a rigid tree's where it has none.
  // Read by `mesh_casters` (pair_account.h) alone; a distance form copies it with its source.
  struct CasterPolicy {
    std::optional<bool> untraced;
    std::optional<u32> cascades;  // the nearest `n`; gfx::k_max_shadow_cascades or more: every one
    std::optional<bool> rest_pose;
  };
  CasterPolicy caster_policy;
  // A water body's (`SceneWater`): set for a mesh the scene's `water` block made, and only then.
  std::optional<SceneWater> water{};
  // **Built at one level** (W226): its generator's `scene_gen::PlacementMesh::finest_only`, which
  // the load's cluster build of a glTF honours (`geometry::ClusterLodOptions::finest_only`).
  bool finest_only = false;
  // **Its own hand-off band, by size** (G246): its generator's `scene_gen::PlacementMesh::handoff`.
  // Every mesh made from this one (a ring's form, a proxy) copies it, so a form hands over where
  // its source does. Zero: the session's band (handoff_band.h).
  scene_gen::HandoffBand handoff;
  // **How wide its blades are drawn**, metres (G366): `scene_gen::PlacementMesh::leaf_width_m`, a
  // ring's form's its source's. What a field mesh's record carries (`flora_blade_width_word`).
  f32 leaf_width_m = 0.0f;
  // **How its materials take water, declared** (schema `Mesh.wetting`; W408): in order, each a
  // material index (-1 for all) and its open porosity, a kind's already looked up; a later entry
  // wins (`apply_mesh_wetting`, wet_surfaces.h). Empty: the mesh is drawn the same wet or dry.
  struct MaterialWetting {
    i32 material = -1;
    f32 porosity = 0.0f;
  };
  Vector<MaterialWetting> wetting;
};

// **The scene's word over a mesh's materials, the one rule** (T150; `SceneMeshInfo::sampling`):
// `asked` applied in order over `flags`, one word a material of the file's own with the file's
// `k_material_sampling_stochastic` in, the answer out — a later entry over an earlier one for the
// same material, -1 every material. The load and the early resolve's prediction both call it.
// False, with `error`, and `flags` untouched, for an entry naming a material below -1 or at or past
// `flags.size()`.
bool apply_mesh_sampling(const Vector<SceneMeshInfo::MaterialSampling>& asked, Vector<u32>& flags,
                         std::string& error);
// The same rule for `SceneMeshInfo::projection` (R236): the projection's bits of each material
// replaced by the entry's, in order, the stochastic bit left alone.
bool apply_mesh_projection(const Vector<SceneMeshInfo::MaterialProjection>& asked,
                           Vector<u32>& flags, std::string& error);

// A scene streamed tile by tile (schema `engine.scene.WorldRings`), **carried and never
// interpreted**, like `SceneAnimation`: the tile ring is the world capability's
// (docs/subsystems/world.md), which the renderer must not depend on, and the scene file is one file
// read by one parser. What the renderer does with it is only what its reader does differently —
// the placement entries become `StreamedPlacements` instead of instances — and what
// `SceneData::dynamic` says: that instances will come and go between frames
// (`GpuScene::set_dynamic_instances`).
struct WorldDesc {
  bool enabled = false;
  f32 tile_size = 32.0f;
  u32 ring_count = 0;  // 0: the capability's defaults
  f32 radius[7] = {};  // tiles, innermost first
  u8 ruins[7] = {};    // per ring: 0 blocks, 1 sections, 2 walls (`engine.scene.RingRuins`)
  f32 hysteresis = 0.15f;
  u32 simulated = 2;  // rings, innermost first, the simulation runs in
  // The terrain drawn from the world's tiles (`engine.scene.WorldRings.ground`; renderer.md, "The
  // ground from the world's tiles"), and each ring's cells a side (0: the rule). A scene asking for
  // it with no streamed placement entry is not dynamic: its instances do not come and go.
  bool ground = false;
  u32 ground_cells[7] = {};
};

// One placement entry of a streamed scene (a `ruins` entry, or one of `placements`), as the reader
// left it: the meshes its generator holds resident are in the scene (so the renderer has them
// before a tile asks), and none of its instances are. Everything the world's placements consumer
// needs to open the generator again and ask it for a tile exactly as the whole read would have
// expanded that tile (docs/subsystems/scene_gen.md) — the generator's name, the entry's
// parameters, what its paths resolve against — and which scene mesh each of the generator's
// resident meshes is.
struct StreamedPlacements {
  std::string generator;  // the placement generator's registered name
  JsonValue params;       // the entry's parameters, as the file gave them
  std::string dir;        // the scene file's directory
  std::string where;      // "scene.json: ruins 0", for a sentence
  // The generator's resident meshes (`scene_gen::PlacementGeneratorDesc::meshes`), in its order, as
  // scene meshes: a tile's placement of mesh `m` is an instance of scene mesh `meshes[m]`. A
  // placement of mesh `meshes.size() + k` names the k-th mesh its tile handed
  // (`scene_gen::Placements::meshes`), which is resident while a tile held names it and not before
  // (world.md, "A tile's meshes: residency by reference").
  Vector<u32> meshes;
  // The generator's `tile_meshes`: its tiles hand meshes, so the scene makes room for them.
  bool tile_meshes = false;
  bool tile_meshes_masked = false;    // and they may be alpha-tested (`tile_meshes_masked`)
  bool tile_meshes_specular = false;  // or declare a reflectance (`tile_meshes_specular`, R234)
  // The derived-data root the reader opened the entry with (`scene_gen::host_derived_root`, T119):
  // the host's, else the scene's own. Every consumer that opens the entry again (the world's
  // placements consumer, the collision) hands this one, so its plans and recipes are the whole
  // read's, never a root found from where the process was started.
  std::string ddc;
  // Whether the load keeps derived data (`SceneDesc::cache`, W459): handed on beside the root as
  // `scene_gen::Context::keep`, so an entry opened again leaves no file the read left out.
  bool keep = true;
  // For an entry whose placement ids name the whole read's instances (the `authored` entry's: its
  // place in the file's own list plus one), the loaded index of id 1: a placement of id `n` is
  // given `motion_key = motion_key_base + n - 1`, the key the whole read gives it. `~0u`: none.
  u32 motion_key_base = ~0u;
  // **Its placements are seated already** (G201 stage 2; renderer.md, "A tree seated by its
  // footprint"): the `authored` entry's, which the load seated, the instances standing on the
  // ground among them, before it handed them on. Every other entry's placements stand on the ground
  // and the world's placements seat them at activation, by the same function.
  bool seated = false;
  // **Its generator picks its own forms by ring** (the `authored` entry's: its resident meshes are
  // already each ring's distance form, `AuthoredForms`), so the load makes no ring forms of its
  // meshes (G197; ring_forms.h). Every other entry's resident meshes take the load's table.
  bool own_forms = false;
  // Finite entries can size the consumer's per-tile storage at load. The authored reader knows
  // the exact count in every tile; a distance form changes the mesh, never this count. Empty for
  // generators without a finite bound (their tile storage is pooled at its high-water mark).
  struct TileInstances {
    i32 x = 0;
    i32 z = 0;
    u32 count = 0;
  };
  Vector<TileInstances> tile_instances;
};

// A prop of a scene file (`engine.scene.Prop`): a mesh the load places nowhere, kept for a game
// module to place instances of between frames (docs/subsystems/apps.md, "The game contract"). The
// renderer's rule for instances that come and go is that the meshes stay and only the instances
// change, so a module's objects have to be meshes the scene loaded; this is how a scene says which.
// `mesh` is the scene mesh index the prop's file became.
//
// **How a placed prop stops a walker** (`engine.scene.Prop.collision`, version 3; roadmap P45;
// docs/subsystems/apps.md, "Props: the objects a game places"): by its own mesh — the LOD DAG cut
// at the walk's error, as every placement's proxy is (scene_collision.md, "Why this shape") — by
// a box the scene declares, or not at all. `half_extents` and `center` are metres in the prop's
// frame at scale 1, its origin where the module places it; the module's scale scales them.
//
// **A box turns, and a body is several** (`PropCollision` version 2, roadmap W220;
// scene_collision.md, "How an instance collides"): `turn` is the box's own rotation about its
// `center` in that frame (identity for a box written before), so a box's corners are `center` plus
// `turn` applied to plus and minus `half_extents`, then scaled. An instance's body of several boxes
// is a run of the scene's table (`SceneDesc::colliders`): the entry the instance names carries
// `parts`, the number of boxes, and the `parts - 1` entries after it are the rest, each `parts` 0
// and named by nothing. A prop's body, a `None` and a lone box are `parts` 1.
enum class PropShape : u8 { mesh = 0, box = 1, none = 2 };
struct PropCollider {
  PropShape shape = PropShape::mesh;
  Vec3 half_extents{};
  Vec3 center{};
  Quat turn{};
  u16 parts = 1;
};
// **A lamp's photometric web** (R389; fire.h's `read_lamp_web`; renderer.md, "A lamp's
// photometric web"): one fixture's file as a scene's lamps name it, read and resampled once
// however many lamps name it, and uploaded by the renderer as one image. `path` is the file as
// resolved against the scene's directory, which is what makes two names of one file one web.
struct LampWeb {
  std::string path;
  assets::WebImage image;
  f64 flux_lm = 0.0;    // the file's own flux, which a lamp's `flux_lm` scales to
  f64 cut_deg = 180.0;  // the γ past which the image is dark: the bounding cone's outer angle
};

struct SceneProp {
  std::string name;
  u32 mesh = 0;
  // The prop's `fire` (fire.h): every placed instance of it carries this fire, its position from
  // the instance's origin. Absent: none.
  std::optional<FireDesc> fire{};
  // The prop's `lamp` (fire.h, `read_lamp`): every placed instance of it carries this steady
  // lamp, its position from the instance's origin. Absent: none.
  std::optional<FireDesc> lamp{};
  PropCollider collider{};
};

// **A streamed world's own instances, a tile at a time** (renderer.md, "Authored instances per
// tile"; docs/subsystems/authored.md). When a world streams and the scene-generator registry has
// the placement generator "authored", `load_scene` hands the file's own instances over as that
// generator's entry — every rigid one whose mesh reaches no farther than `max_reach_m` from its
// origin — and gives each ring past the first a **distance form** of each such mesh: what it can
// draw from the nearest a camera can be to an origin on a tile of that ring
// (`geometry::extract_lod_form`), at this projection and these thresholds. The rest stay in the
// prefix: a skinned or morphed mesh, an instance with an animation block, a mesh reaching farther
// (the landmarks), and everything when the scene is paged.
// The world capability's default rings (`world::RingParams`; schema `engine.scene.WorldRings`:
// 1.5 tiles, 8 and 24), which a scene whose `world` block names none streams with. Mirrored here
// because the renderer may not depend on the capability; the world's placement tests hold the two
// equal.
inline constexpr u32 k_default_world_ring_count = 3;
inline constexpr f32 k_default_world_ring_radius[7] = {1.5f, 8.0f, 24.0f, 0.0f, 0.0f, 0.0f, 0.0f};
// The projection a form is cut for when the host names none: the default camera's (55 degrees) at
// 1080p, cot(27.5 degrees) * 540.
inline constexpr f32 k_default_form_proj_scale = 1037.33f;
struct AuthoredStreaming {
  bool enabled = true;
  // The projection the forms are cut for (`LodView::proj_scale`: cot(fov_y / 2) * height / 2). 0
  // is the default camera's at 1080p. A view with a larger one draws a form's frontier where the
  // full mesh would draw finer (geometry.md, "Distance forms").
  f32 proj_scale = 0.0f;
  f32 threshold_px = 1.0f;  // `RenderSettings::lod_threshold`
  f32 foliage_px = geometry::k_default_foliage_px;
  f32 fade = 0.1f;         // `RenderSettings::lod_fade`
  f32 max_reach_m = 0.0f;  // 0: the world's tile edge
  // **Which forms sway** (renderer.md, "Streamed trees sway"): a ring's form of a mesh with the
  // motion contract sways when the nearest an origin on that ring can be is under this many
  // metres, and is cut for the sway's padded spheres, so the cull's choice over it is the full
  // mesh's swaying; past it the form is cut and drawn rigid. Negative: `renderer.flora.sway_m`;
  // 0: every form rigid (`authored_rules` sets 0 when the trees do not sway at all).
  f32 sway_m = -1.0f;
  // **The instances a host moves — a game's actors — which stay in the prefix** (renderer.md,
  // "An actor is never streamed"), by their index in the whole read (`SceneDesc::instances`), in
  // any order. A game moves, plays and asks after an actor every tick, so its entity, its joints
  // and its row of the instance table must exist from the first frame to the last; a streamed
  // placement exists only while the ring holds its tile. The declarations are the scene file's and
  // are known before the load (engine-view's `keep_game_actors`).
  Vector<u32> keep;
  // **The far forest** (renderer.md, "The far forest"; far_forest.h): the streamed instances'
  // coarsest forms merged per world tile into prefix instances the renderer draws wherever the
  // ring's tail does not. Off for a host that does not ask (`RenderSettings::far_forest`, which
  // `authored_rules` copies here; engine-view's `--far-forest`, on by default).
  bool far_forest = false;
};

// The rules a host's session cuts its forms for: its projection (the views' height and vertical
// field of view; a surround's views are each as tall as the target) and its LOD thresholds, the
// foliage threshold and the fade resolved from their tunables as `resolve_settings` resolves them.
struct RenderSettings;
void authored_rules(const RenderSettings& settings, u32 height, f32 fov_y,
                    AuthoredStreaming& out) noexcept;

// What `load_scene` did with a streamed world's own instances, for a host's summary.
struct AuthoredStats {
  u32 streamed = 0;  // handed to the "authored" entry
  // Kept in the prefix: a host's actor (`AuthoredStreaming::keep`), deformed (skinned or morphed
  // mesh, or an animation block), reaching farther than `max_reach_m`, or every one because the
  // scene is paged. An actor is counted as an actor whatever else it is.
  u32 kept_actors = 0;
  u32 kept_deformed = 0;
  u32 kept_reach = 0;
  u32 kept_paged = 0;
  u32 forms = 0;          // distance-form meshes made
  u32 form_clusters = 0;  // their clusters, all rings
  u32 leaning_forms = 0;  // rigid forms of a swaying tree, which lean in a storm (W158)
  // Their motion parts before and after the pruning to the parts their vertices use (R95).
  u64 form_parts_before = 0;
  u64 form_parts_after = 0;
  // The pairs the streamed instances would hold whole, innermost form; and the largest one tile
  // holds in it, which is the least a tail must have room for (`SceneData::tail_floor_pairs`).
  u64 whole_pairs = 0;
};

// What to load: mesh files and instances of them, or one of the procedural scenes above.
// A mesh handed as its recipe (`scene_gen::PlacementMesh::recipe`; scene_gen.md, "A tile's
// meshes"): the bytes the mesh generator's file at `path` would hold, or the `.glb` there for a
// load that keeps nothing (W458). The load reads these instead of the file, so a solver's output
// is never written to be read back.
struct MeshRecipe {
  std::string path;
  std::string bytes;
};

// ---- leaves on hinges (S91; scene_collision.md, "What is drawn swings with what collides") ------
//
// **A leaf a mesh declares is drawn as an instance of its own mesh where its door is.** A building
// leaves its doors' and casements' leaves out of its own mesh, because they turn; a mesh whose
// generator names them (`assets::MeshGeneratorDesc::leaves`) gets one instance of each leaf's mesh
// beside every instance of it, standing at the angle the record declares — so a house nobody has
// touched draws what it drew when the leaf was in its mesh — and a host that turns a door moves
// that one instance (`SceneRenderer::move_instances`) on the ticks it turns and on no others.
// Nothing here names a generator: any mesh whose generator answers `leaves` gets this, and a mesh
// with none costs one null test at the read.

// The turn about +y at `mdeg` millidegrees, from the integer alone: reduced to (-180, 180] degrees
// in integers, the half angle's sine and cosine `core/math`'s deterministic ones, so the turn is
// the same bits on every compiler (what the collision's `door_rotation` is).
Quat hinge_turn(i32 mdeg) noexcept;
// The shut leaf's heading in its mesh's frame: the turn about +y that takes +x to the record's
// `shut`, by the half-angle identities (square roots alone, never an arc tangent).
Quat leaf_heading(const geometry::ClusterFileDoor& record) noexcept;
// The sense of a positive opening: +1 when the leaf opens by turning its +x toward -z (shut x swing
// points up), -1 otherwise — also the side its thickness lies on in its own frame.
i32 leaf_side(const geometry::ClusterFileDoor& record) noexcept;
// The record's declared angle as the integer a door turns by: `side * open_deg * 1000`, the angle
// held to 0..90 degrees as the collision's door holds it.
i32 leaf_declared_mdeg(const geometry::ClusterFileDoor& record) noexcept;

// One drawn leaf: its instance, the instance of the mesh that declares it, the leaf's index among
// that mesh's records (section 53's order, what the collision keys its door by), the leaf's mesh,
// the house's uniform scale and the angle the leaf is drawn at (`leaf_declared_mdeg`). In a
// `SceneDesc` the instances are the whole read's; in a `SceneData` the loaded ones.
struct SceneLeaf {
  u32 instance = 0;
  u32 house = 0;
  u32 leaf = 0;
  u32 mesh = 0;
  f32 scale = 1.0f;
  i32 angle_mdeg = 0;
};

// **A generator's placements hang their leaves** (a streamed tile's and a whole read's alike):
// for every handed mesh with a recipe whose generator answers `leaves`, each leaf's mesh is
// appended to `placed.meshes` and, for every placement of it — index `resident + k` names
// `placed.meshes[k]` — a placement of the leaf where its record stands it, after all the placements
// that were there, so the ones before keep their places. `hung`, when given, gets one entry a leaf
// placement (indices into `placed.instances`, its `mesh` the placement's own index, resident
// meshes counted). A leaf's mesh reaches `sqrt(w*w + h*h + t*t)` about its hinge, its box's far
// corner at any angle. False, with `error`, for a recipe its generator refuses.
bool hang_placement_leaves(scene_gen::Placements& placed, u32 resident, Vector<SceneLeaf>* hung,
                           std::string& error);
// Whether `hang_placement_leaves` hangs leaves for the placements of `mesh`, a tile's own: a
// recipe whose generator answers `leaves`. A tile's resident mesh hangs none. What the collision
// keys a streamed piece's doors on, so a door is made only where its leaf is drawn (S91).
bool placement_mesh_hangs_leaves(const scene_gen::PlacementMesh& mesh) noexcept;
// **A scene's instances hang their leaves** (what `read_scene_file` does last, before the
// terrain's mesh): every mesh of `desc` that is a generator's file or a handed recipe whose
// generator answers `leaves`, read once; each leaf's mesh appended (a recipe handed under the
// leaf's path, one mesh for every house that shares it) and one instance of it beside each instance
// of the house, into `desc.leaves`. A mesh the scene fits (`SceneMeshInfo::fit`) hangs none, since
// its records are in the unfitted frame; nor does an instance of the authored run a streamed world
// may stream, whose leaves would outstay it. False, with `error`, for a file that cannot be read.
struct SceneDesc;
bool hang_scene_leaves(SceneDesc& desc, std::string& error);

// **The wind field's plan as the load sized it** (W297; wind_places.h, `size_scene_wind_field`):
// its tiles' largest sector grid, the boxes and tiles it planned, and the hash of those boxes, so
// the field's first frame sizes nothing the load sized. Zero boxes: not sized (a scene made by
// hand, or no field).
struct WindFieldSized {
  u64 largest_sector_cells = 0;
  u32 boxes = 0;
  u32 tiles = 0;
  u64 boxes_hash = 0;  // `wind_boxes_hash` of the planned boxes
};

struct SceneDesc {
  // glTF, GLB, or .clusters. An empty path is the terrain where `terrain` is enabled and the
  // `procedural` mesh otherwise; the heightfield is a scene's one mesh, and the load refuses it
  // beside another (R592).
  Vector<std::string> meshes;
  // The recipes of the meshes above that were handed and not written (`MeshRecipe`), by path. A
  // whole read's placement entries fill it; empty for every scene whose meshes are all files.
  Vector<MeshRecipe> recipes;
  // Empty: one identity instance of mesh 0. With more than one mesh the load refuses an empty list
  // (W444), a `grid_instances` grid's too (copies of mesh 0), unless `streamed` holds entries,
  // whose tiles place the meshes. A scene file's reader names one a mesh itself
  // (`read_scene_file`).
  Vector<SceneInstance> instances;
  // **The sward's paint blocks** (G308 stage 2; docs/experiments/sward-brush-paint.md): a placement
  // entry's `scene_gen::Placements::blocks`, each naming its instance by its place in `instances`,
  // in that order. The load renames them by the loaded place (`SceneData::paint_blocks`).
  Vector<scene_gen::PaintBlock> paint_blocks;
  // **Its instances' tints** (R261), each naming its instance by its place in `instances`, in that
  // order; a list out of order, past the instances or naming one with a `handoff` is refused by the
  // load. Empty when none has one; not empty, the scene's pipelines read tints.
  Vector<InstanceTint> tints;
  // The leaves the read hung (`SceneLeaf`, the whole read's instances): one instance of each leaf's
  // mesh after every other instance and before the terrain's, beside each instance of a mesh that
  // declares one. Empty for a scene with none.
  Vector<SceneLeaf> leaves;
  // n: n x n copies of mesh 0, varied in rotation and scale, in place of `instances`. Above 1 it is
  // refused over a streamed world's own instances (`authored_count`), which other records name
  // (R544), and over any `tints`, which name them too (W457).
  u32 grid_instances = 0;
  Procedural procedural = Procedural::heightfield;  // which mesh an empty path builds
  // A still authored terrain drawn from tile levels needs only a small material/UV carrier,
  // independent of its heightfield's extent and resolution (ADR-0057).
  bool terrain_tiles = false;
  // What the LOD builder is told about every mesh of this scene: the per-cluster limits, the
  // attribute weights, and the seam rules (docs/subsystems/geometry.md, "What the simplifier is
  // given, and why"). It is **part of the derived-data cache key**, so a scene built with
  // non-default options addresses its own container and `engine-content build` with the matching
  // flags writes exactly that one — which is the property that makes a before-and-after
  // comparison a flag rather than two builds of the tree, and the reason this is one field for
  // every mesh instead of a special case for the procedural fixture.
  geometry::ClusterLodOptions lod;
  u32 heightfield_grid = 257;  // vertices a side, when a mesh path is empty
  std::string ddc;             // derived-data root; empty and `cache` looks one up
  // Whether the load keeps derived data: false reads none it could make itself and leaves no file
  // under any root; a plan an entry names by its key is still read, and refused by name when it is
  // not there (scene_gen.md, "The derived-data root", which names what does not follow it yet). Set
  // before the scene file is read, since the read's generators are told it
  // (`scene_gen::Context::keep`).
  bool cache = true;
  // R411: the early compile's worker forms the scene facts record's key (`start_early_resolve`
  // returned true), so `load_scene` reads no mesh file's identity for it and the host hands the
  // worker's path and undeclared facts over after the load (`hand_early_facts`, scene_facts.h).
  bool facts_from_early = false;
  // The material pack a generated mesh's parts fall back to (docs/subsystems/materials.md): a
  // directory holding `pack.json`. Empty and the repository's own, `<repo>/content/materials`, is
  // looked up (`materials::default_pack_dir`) whatever `ddc` and `cache` say — except in a test or
  // a bench, whose main switches that lookup off for itself and every process it starts, so a test
  // that wants a pack names one (T103). `SceneLoadReport::materials` says which was used.
  std::string materials;
  // The longest bone-matrix span the caller will hand a frame, which is what the per-frame joint
  // buffer is sized by. It is the caller's number because it comes from the animation capability's
  // pose pool, which the renderer does not know about; a frame handing over more than this is
  // clamped with one warning rather than overrunning the buffer. Zero means nothing is skinned.
  u32 max_joints = 0;
  // The joint count each copy of a `grid_instances` grid gets, since the grid is expanded here
  // rather than by the caller. The padding is not here: it is a length in the mesh's own space,
  // which nobody knows until the mesh is loaded, so a host sets it afterwards and calls
  // `update_scene_bounds`.
  u32 grid_joints = 0;
  // Keep the streaming page table (04 §4.3 step 3). A glTF and a `.clusters` container are laid
  // out in pages either way — the layout is part of the derived-data cache key — but the table
  // itself is dropped unless someone is going to stream from it, and the procedural heightfield is
  // not paged at all unless this is set. It is here rather than in `RenderSettings` because it
  // changes what *loading* produces, and a `SceneData` outlives a settings change in engine-host.
  bool stream = false;
  // The page byte target, for the **procedural heightfield only**. A glTF's and a container's
  // layout is fixed at `geometry::ClusterPagesOptions{}.page_bytes`, because the target is part of
  // `geometry::cluster_cache_key` and two targets would be two different containers; the
  // heightfield has no cache entry, so a caller that wants many small pages — a test, or a
  // measurement of what a budget does — may say so. Zero is the default target.
  u32 page_bytes = 0;
  // The workers of the pool the scene's read hands its placement generators, and of the load's
  // (renderer.md, "How many threads a load takes"): 0 the host's `renderer.load.workers`, whose own
  // 0, the default, is one per performance CPU, as `engine-content --jobs 0`. The result does not
  // depend on it — a test loads a scene at 1 and at 0 and requires the same tables.
  u32 load_jobs = 0;
  // **Measure each mesh's leaves for the world's sound** (`SceneData::mesh_leaves`, S112): only a
  // host that hears the world sets it (engine-view with `world_sound` and `--audio` not `off`), so
  // a load nobody listens to pays nothing for it. It must be asked here: the floats it reads are
  // let go inside `GpuScene::create`. Since S113 it also asks the GPU scene for its bodies' surf
  // records (`SceneData::heard`), which a load nobody listens to does not scan either.
  bool measure_leaves = false;
  // **The texels a metre the closest view of this scene's meshes resolves** (G14; texture.md,
  // "Sized by the asset"): a mesh whose built textures hold more than that at its largest instance
  // is given textures whose top levels are left out, and draws the same pixels wherever a sampler
  // reads the levels kept. Negative: `renderer.textures.texel_density` (0 by default: no cap, and
  // every texture keeps the key it has). A mesh's own `SceneMeshInfo::texel_density` wins. This
  // density caps only a mesh whose every placement the load knows: not one `streamed`, `props` or
  // `authored.keep` names, nor a procedural one, nor anything when `instances` is empty.
  f32 texel_density = -1.0f;
  // ---- what a scene file adds (schema `engine.scene.Scene`) ------------------------------------
  // Per mesh: a name, the hash its bytes must have, and a fit. Empty, or parallel to `meshes`.
  Vector<SceneMeshInfo> mesh_info;
  // The procedural terrain. When `enabled`, an empty mesh path builds it rather than the classic
  // heightfield, and it is cached in the derived-data root under a key over its fields.
  TerrainDesc terrain;
  std::string name;   // the scene file's own name
  u64 file_hash = 0;  // of the scene file's bytes; 0 for a scene no file described
  // The camera path the scene file names (`Scene.camera_path`), resolved against the file's own
  // directory; empty when it names none. Nothing here flies it: it is where a host that has no
  // path of its own starts a camera — engine-view's `--interactive` — read with `read_camera_path`
  // once the terrain it may stand on is known.
  std::string camera_path;
  // What the file's placement entries — its `ruins` and its `placements` — expanded into
  // `instances` (docs/subsystems/scene_gen.md): the things their generators made (buildings) and
  // the instances, for a host's summary. Zero for a scene with none.
  u32 placed_buildings = 0;
  u32 placed_instances = 0;
  // **The file's instances that do not stand on the ground** (T74; renderer.md, "Instances off the
  // ground"): those with `ground: false` whose base `y` is more than `k_off_ground_m` above
  // (`floating`) or below (`buried`) the terrain's surface at their x and z, counted at the read
  // with the largest offset of each (metres, 0 when none) and the first one's index. A count, not a
  // refusal: the author may mean it. Zero for a scene with no terrain. **One over a building is
  // not floating** (need 153 (f)): an instance more than the threshold up whose x and z a
  // placement entry's disc or polygon covers — a house's footprint, which it stands on a floor of
  // or hangs from a joist of — is counted in `instances_in_structures` instead. **One in a space
  // the scene declares under its terrain is not buried** (W323; terrain.md, "Spaces under the
  // ground"): it is counted in `instances_under_space` instead.
  u32 instances_floating = 0;
  u32 instances_in_structures = 0;
  u32 instances_buried = 0;
  u32 instances_under_space = 0;
  f64 floating_max_m = 0.0;
  f64 buried_max_m = 0.0;
  u32 floating_first = 0;
  u32 buried_first = 0;
  // A streamed world (`engine.scene.WorldRings`): enabled by the file's `world` block or by
  // `SceneFileOptions::world`, and then every placement entry is in `streamed` and none of its
  // instances in `instances`.
  WorldDesc world;
  Vector<StreamedPlacements> streamed;
  // The file's own `instances` and its `scatters`' expansions:
  // `instances[authored_first, authored_first + authored_count)`, the run a streamed world may hand
  // to the "authored" generator (`authored`).
  u32 authored_first = 0;
  u32 authored_count = 0;
  AuthoredStreaming authored;
  // The scene's sky (`engine.scene.Sky`; sky.h, ADR-0048): the entry as the file gave it, its
  // provider found in the registry when the file was read. Empty: the stand-in sky and sun, exactly
  // as before the field existed.
  std::optional<scene::Sky> sky;
  // How wet the rain has left its surfaces (`Sky.surface_wetness`; W408), [0, 1]. 0: dry. Its own
  // number and not the sky's, so a scene made in code needs no sky for it.
  f32 surface_wetness = 0.0f;
  // The scene's wind (`Sky.wind`; gfx.md, "The wind a scene names"; W136), read and checked: kind
  // none when the sky names none, and every reader draws what it drew.
  gfx::WindDesc wind{};
  // The scene's participating medium (`engine.scene.Medium`, the volumetrics capability's type):
  // the block as the file gave it, read by nothing here. Null: no medium.
  JsonValue medium;
  // The file's `props` (`engine.scene.Prop`): meshes appended after the file's own, in the file's
  // order, with no instance of any of them. Empty for a scene with none.
  Vector<SceneProp> props;
  // The file's `fires` (`engine.scene.Fire`, fire.h), at their world positions. Empty: none.
  Vector<FireDesc> fires;
  // The file's `lamps` (`engine.scene.Lamp`, fire.h's `read_lamp`), at their world positions, at
  // most `k_max_lamps`. Empty: none.
  Vector<FireDesc> lamps;
  // The photometric webs the file's lamps and its props' lamps name (R389), each once; a lamp's
  // `FireDesc::web` is its index here plus one. Empty: no lamp names a profile.
  Vector<LampWeb> lamp_webs;
  // The pictures those lamps throw (R459, lamp_picture.h), one a lamp that names one
  // (`FireDesc::picture` is its index here plus one), and the images the pictures name, each once,
  // read and probed but not yet built. Empty: no lamp names a picture.
  Vector<LampPictureDesc> lamp_pictures;
  Vector<LampSlide> lamp_slides;
  // The file's `decals` (`engine.scene.Decal`, decals.h; R467), in its order, which is the order
  // they lie in. Empty: none, and no pipeline, buffer or frame knows of them.
  Vector<DecalDesc> decals;
  // Where on the Earth the scene is (`engine.scene.Georeference`, W186; scene_gen's
  // georeference.h), its form checked and nothing in it read. Null: the file says nothing of it.
  std::optional<scene::Georeference> georeference;
  // The file's areas of live water (`engine.scene.LiveWater`, W191, W252; water_live.md, "A
  // scene's domain"), their form checked by the schema's read and nothing in them read here but a
  // `Live` area's `tier` and `start_body` when `SceneFileOptions::live_water` asks (R266): the host
  // that carries the capability makes them from this, so no host parses a scene's file a second
  // time for them (the forest's 165 MB file: 3.9 s of a load). Empty: the file has none.
  Vector<scene::LiveWater> live_water;
  // The baked body that live domain starts from, when the reader was told the host runs it live
  // (`SceneFileOptions::live_water`, R266): its description as the file gave it, for the start
  // state, with no mesh and no instance made of it. Null otherwise: every body is drawn.
  std::optional<scene::WaterBody> live_water_start;
  // Why the host cannot run that domain, when its answer to `SceneFileOptions::live_water_trial`
  // was no (W227): the start body is then drawn baked, as every other body is. Empty otherwise.
  std::string live_water_refused;
  // ---- content classes (C64; renderer.md, "Content classes at load") ---------------------------
  // **The policy the scene is made under** (ADR-0073 decision 5): every instance is decided on it
  // when it is admitted (`admit_instance`), before its mesh's geometry is read. `agent-default`
  // unless the caller names another; a host names the one its starter chose (C65).
  content_class::NamedPolicy view_policy = agent_default_view_policy();
  // The raises the file's instances give (`Instance.content_classes`), as the file gave them, by
  // name: `SceneInstance::content_classes` numbers them from 1. Read at the load, after the scene's
  // containers have taught it their categories' ladders. Empty for a scene that raises nothing.
  Vector<content::ContentClasses> raises;
  // The bodies the file's instances declare (`Instance.collision`, W206): `SceneInstance::collider`
  // numbers them from 1, one an instance that declares a box (every `None` shares one). Empty for
  // a scene whose instances all collide by their meshes, which is every scene before version 5.
  Vector<PropCollider> colliders;
};

// What `read_scene_file` may be told besides the path.
struct SceneFileOptions {
  // A landmark overlay manifest (`engine.scene.Overlay`): a local file mapping content hashes to
  // paths. A mesh whose `overlay` hash the manifest names is drawn from the manifest's file
  // instead, which the load then hashes and refuses if the bytes disagree. Empty: no overlay.
  std::string overlay;
  // Stream the scene through a world's tile ring even when the file has no `world` block (the
  // block's defaults then): engine-view `--world`. The same scene read without it is today's
  // whole read, which is what E35 compares a streamed world against.
  bool world = false;
  bool terrain_tiles = false;  // the request's terrain layout, before building a scene grid
  // The game time the ground stands at, in place of the file's `Terrain.time`: engine-view
  // `--ground-time`, `render.load`'s `ground_time_s` (request.h). The terrain mesh is built at it,
  // anything placed on the ground stands on it there, and a sky's one clock starts from it. A
  // file with no terrain is refused. Unset: the file's own time.
  std::optional<f64> ground_time_s;
  // In a streamed world, hand the file's own instances to the "authored" generator a tile at a
  // time (engine-view `--world-instances tiles`, the default) or keep them in the scene's prefix
  // (`whole`): `SceneDesc::authored.enabled`.
  bool world_instances = true;
  // **Read as far as the ground, and stop** (T121; tileset.md, "What a load refuses before it
  // builds"): the file, its terrain with the scene's edits and every entry's plan for it composed
  // in, the ground provider made over all of it (its set found or built, its masks' inputs and
  // early budget checked), the exclusion and the site built; then return with no mask level
  // cooked, no placement expanded, no instance placed and no water read. Its two readers ask the
  // ground a load composes by the same code: `engine-content masks check` (T121) and
  // `engine-content ground sample` (G201 stage 2; `SceneGround`, ground_sample.h).
  bool ground_only = false;
  // **The file's `water_channels` are not read** (W120): the caller is the cook that writes them
  // (`engine-content flow solve`), so a scene whose channels were cooked before W120 — which any
  // other reader refuses — still gives the cook its ground. The exclusion then holds no channel.
  bool without_water_channels = false;
  // **The host runs the file's live domain of water** (R266; water_live.md, "Beside baked water"):
  // only engine-view with the water_live capability says so. A live block's `start_body` is then
  // the domain's water at tick 0, so the water stage makes no mesh and no instance of that body and
  // keeps its description in `SceneDesc::live_water_start`. False, and with a baked tier: every
  // body is drawn as it always was.
  bool live_water = false;
  // **Whether the host can run that domain, asked before its body is claimed** (W227;
  // water_live.md, "Beside baked water"; ADR-0081 decision 12). With `live_water`, the water stage
  // asks `runs` once, for the first `Live` area, where the read would claim its start body (a body
  // of that name that is not a grid; the reader's one rule) because the file has a grid body to
  // draw it, before it decides the claim: no, with `why`, and the body is drawn baked and `why`
  // kept as `SceneDesc::live_water_refused`. The host's own answer (engine-view tries the domain's
  // step on its device), so the reader names no capability. Null: claimed as R266 left it.
  struct LiveWaterTrial {
    bool (*runs)(const void* context, const scene::LiveWater& area, std::string& why) = nullptr;
    const void* context = nullptr;
  };
  LiveWaterTrial live_water_trial;
  // **A ground mask region's outline from a live area's wet cells** (W224; water_live.md, "A mask
  // region over a live domain"). A region naming `live_water` takes as its outline the cells of
  // that area whose water at tick 0 has depth: `cells` is asked once a region, after the ground is
  // composed and before the read's own sampler is made (so the mask level and its key see the
  // cells), with the area as the file gives it, the file's water bodies (its start body's), and the
  // composed terrain and world, the masks taken out; it writes the cells, or false with `why`. The
  // host that carries the live water answers (engine-view makes the area's start state as its load
  // will), so the reader names no capability. Null: such a region refuses the read, naming it.
  // `seed` (W372): the region's `live_seed`, the point naming one connected piece of those cells,
  // or null for all of them.
  struct LiveWaterCells {
    bool (*cells)(const void* context, const scene::LiveWater& area,
                  std::span<const scene::WaterBody> bodies, const TerrainDesc& terrain,
                  const WorldDesc& world, const WorldPos* seed, scene::TerrainMaskCells& out,
                  std::string& why) = nullptr;
    const void* context = nullptr;
  };
  LiveWaterCells live_water_cells;
  // **The host looks at a mixed area live** (W335; docs/experiments/water-tile-bodies.md): only
  // engine-view with `water_live.mixed.look` on says so. A channel with a point inside an area
  // whose tier is `Mixed` then has no instance (its mesh and description stay, for the walker's and
  // a game module's queries), since the host draws that reach a tile at a time. False: drawn as
  // always.
  bool live_water_look = false;
};

// Reads a scene file (schema `engine.scene.Scene`): meshes with an optional name, content hash,
// overlay hash and fit; instances with a translation, rotation, yaw, scale and an optional height
// above the terrain; seeded scatters of instances; placement entries — ruined buildings over the
// terrain's tiles (`ruins`) and any generator by name (`placements`) — expanded through the
// scene-generator registry (docs/subsystems/scene_gen.md): ground first, then each entry in the
// file's order (the `ruins` before the `placements`), standing on the terrain, its meshes after the
// file's own and each generator's after the ones before it, and a name this executable does not
// carry refused with a sentence; and an optional terrain drawn by the ground provider it names. The
// oldest spelling —
// `{"meshes":[{"path":"..."}],"instances":[{"mesh":0,"translation":[x,y,z],"rotation":[x,y,z,w],
// "scale":[x,y,z]}]}` — is a valid scene of the same type and reads exactly as it always did.
// Mesh paths resolve against the file's own directory, so a scene file is movable as a unit; an
// empty instance list gives one identity instance of each of the file's own meshes, when it has no
// scatters, ruins or placements either. The terrain, when present, is the last mesh and has one
// identity instance, after the file's own.
bool read_scene_file(const std::string& path, SceneDesc& out, std::string& error);
bool read_scene_file(const std::string& path, const SceneFileOptions& options, SceneDesc& out,
                     std::string& error);

// The names of a scene file's `props`, in the file's order, and nothing else of the file read:
// one schema read of the file (the same grammar as `read_scene_file`'s), no generator opened and
// no mesh loaded. For a host that has to know a scene's props before it loads the scene —
// engine-view's game runner loads its module, whose `on_load` names props, before any device
// (apps.md, "--game"). `mesh` is left zero: the prop's index in the list is what a module gets.
bool read_scene_props(const std::string& path, Vector<SceneProp>& out, std::string& error);

// A 64-bit content hash as the scene format writes it: 16 lower-case hex digits.
std::string hash_hex(u64 hash);
bool parse_hash_hex(std::string_view text, u64& out) noexcept;

// One mesh of the scene as it arrived: the materials and images it named, and which primitive —
// and so which material — each of its clusters came from. The DAG itself has been moved into
// the scene's merged mesh by then.
struct SourceMesh {
  assets::MeshData data;  // materials and images; the positions are spent by now
  // The part index of every cluster of this mesh, in the order of its run of the merged cluster
  // array (`parts[m].first_cluster + i`): `load_scene` permutes it with the merge, which puts a
  // mesh's leaves first and so reorders every mesh that arrived in pages (renderer.md, "The
  // material map follows the merge").
  Vector<u32> part_of_cluster;
  // The coverage errors (geometry.md, "Two errors"; container section 39): empty, or one
  // `geometry::pack_lod_coverage` word per cluster, in the same order as `part_of_cluster` and
  // reordered with it. A generated tree with an impostor chain carries them.
  Vector<u32> lod_coverage;
  Vector<i32> part_material;  // the material of every part, -1 for none
  // Parallel to `data.materials`, or empty (every material plain): the container's
  // `ClusterFileMaterialSampling::flags` (`k_material_sampling_stochastic`, R131), which the upload
  // turns into `gfx::k_material_stochastic` (renderer.md, "Stochastic mesh materials"): a glTF's
  // `extras.sampling` and then the scene's `Mesh.sampling`. **These flags are the authority**;
  // `data.materials[k].stochastic` is kept equal to them (T150).
  Vector<u32> material_sampling_flags;
  // Parallel to `data.materials` or shorter, empty where the scene lays no detail map on this mesh
  // (R468): which of `SceneData::detail_maps` each material wears, ~0u for none.
  Vector<u32> material_detail;
  // How many of `data.materials` are the file's own (T150): a glTF's `materials`, which a cache
  // hit's container follows with the default the builders append for a primitive with none, so the
  // scene's `Mesh.sampling` is bounded by, and its -1 reaches, these and never that default. A
  // container named outright, or a generated one, owns all of its. `~0u`: all of them.
  u32 file_materials = ~0u;
  std::string image_dir;  // what the relative image paths are relative to
  std::string pack_root;  // where its pack's images stand on this host (G360); empty for none
  std::string path;       // the mesh as the scene named it (a form: its source's); for sentences
  // R263: whether its recipe was handed (`MeshRecipe`, by its path or its end), and `hash_bytes`
  // over the bytes of one handed by its exact path under a derived-data root, or 0.
  bool handed = false;
  u64 handed_hash = 0;
  u32 primitives = 0;          // glTF primitives merged into it; 0 from a container
  const char* cache = "none";  // "file", "hit", "miss", or "none"
  // The `.clusters` container this mesh's bytes are in: the file a `--mesh x.clusters` named, the
  // derived-data entry a glTF hit, or the one this load just wrote. Empty when there is none —
  // the procedural heightfield, or a glTF loaded with `--no-cache` — and that is exactly the
  // condition under which a streamed page has to come out of host memory instead of off disk
  // (`FilePageSource`, docs/subsystems/renderer.md).
  std::string container;
  // What these bytes are: `assets::source_mesh_hash` of the file for a glTF or GLB, the terrain's
  // `terrain_hash`, zero when nothing computed one (a container named outright, the classic
  // procedural scenes, a glTF loaded with no cache and no expected hash).
  u64 source_hash = 0;
  // Where each image's built texture is (`geometry::ClusterFileTexture`,
  // docs/subsystems/texture.md), parallel to `data.images` or empty: the container's own records,
  // or the ones this load wrote into the cache entry it made — with, after `load_scene`'s texture
  // pass, the key and source hash of every image named by path filled in from the load's one
  // identity of its file, so the upload finds a built texture by key and hashes no source
  // (renderer.md, "What the load reads"). Empty — every image decoded as
  // before — for a glTF loaded with no cache and for a container that records none.
  Vector<geometry::ClusterFileTexture> textures;
  // **Each image's cap** (G14; texture.md, "Sized by the asset"): parallel to `textures`, the
  // `texture::TextureBuildOptions::needed_side` the scene's density asks of it at this mesh's
  // largest instance, 0 for none; or empty, and nothing is capped. The load's texture pass takes
  // the largest need of every mesh that shares an image, a mesh asking none counting as the whole.
  Vector<u32> texture_caps;
  // **Each image's least density** (R172 stage 1; texture.md, "Levels resident by what the frame
  // samples"): parallel to `textures`, `texture::least_cluster_density` over every cluster of every
  // level, UV units a metre; empty when the bound does not manage this mesh's textures (it is open
  // as the cap's rule has it, or `renderer.textures.bound` is off). A tile's mesh has it too, with
  // the bound on (W170). Which density a triangle has is `texture_bound_density_rule`'s
  // (texture_hit_floor.h, W445). `texture_sphere` is the mesh-space sphere round its vertices (xyz
  // centre, w radius) the bound measures an observer's nearest approach to.
  Vector<f64> texture_least_density;
  Vec4 texture_sphere{};
  // The derived-data root those textures are looked up under; empty when the load reads no cache
  // (`SceneDesc::cache` off), and then the built textures are not used either.
  std::string texture_ddc;
  // **The embedded image bytes were let go** (W51-3; renderer.md, "The embedded image bytes go once
  // the textures are built"): every `data.images[i].bytes` is empty because every image a material
  // samples has its built `.tex`, and `container` holds the bytes for a reader that comes late
  // (`source_image_bytes`). False wherever the bytes are where they always were.
  bool image_bytes_released = false;
  // **A generated tree's motion contract** (flora.md, "Motion attributes"; renderer.md, "The flora
  // stage"): the container's sections 35 to 37 as `adopt_container` found them — the parts, one
  // record per vertex of this mesh's run of the merged vertex streams (`parts[m].first_vertex` on),
  // and the structural table — and the species the generator section names. All empty for every
  // mesh a generator did not make, which is what keeps them rigid.
  Vector<geometry::ClusterFileMotionPart> motion_parts;
  Vector<geometry::ClusterFileMotionVertex> motion_vertices;
  Vector<geometry::ClusterFileStructuralPart> structural_parts;
  // **The vertices' own shade** (G245; the container's section 41; grass-kinds.md, "The vertex's
  // own shade"): one record a vertex of this mesh's run, a form's remapped with its vertices. Empty
  // for a container without the section, and everywhere with both `renderer.sward.vertex_shade` and
  // `renderer.sward.card_law` (G305, which tells a card by them) off.
  Vector<geometry::ClusterFileSwardVertex> sward_vertices;
  // **A distance form's parts are the ones its vertices use** (renderer.md, "A form carries only
  // the parts it uses"; R95): `stream_authored` prunes a form's copy of the table to the parts its
  // motion records name and their ancestors, remapping the records, the parents and the structural
  // table's ids, and keeps here each kept part's id in its source, which the sway's phase is taken
  // from so the form sways as the full mesh does. Empty for a mesh that is its own source.
  Vector<u32> motion_part_ids;
  std::string species;
  // **The seat** (G201 stage 2; the container's section 42; renderer.md, "A tree seated by its
  // footprint"): a tree's foot, which the load and the world's placements seat an instance standing
  // on the ground by (`scene_gen::seat_on_ground`). A radius of zero for every other mesh; a
  // distance form keeps its source's.
  geometry::ClusterFileSeat seat{};
  // **The leaf area the mesh states** (G304; the container's section 59; geometry.md, "Leaf area"):
  // what it draws of the canopy it stands for. A canopy of zero for every mesh that states none; a
  // distance form keeps its source's, whose canopy it stands for at a lower level.
  geometry::ClusterFileLeafArea leaf_area{};
  // **The perches the mesh declares** (A43; the container's section 43, or the glTF's nodes;
  // apps.md, "What a module can ask the world"): mesh space, read by the collision's supports.
  // Empty for every mesh that declares none.
  Vector<geometry::ClusterFilePerch> perches;
  // **The leaves on hinges the mesh declares** (S91; the container's section 53; geometry.md,
  // "Doors"): mesh space, shut, with the way each swings, what a host places a door from. Empty for
  // every mesh that declares none.
  Vector<geometry::ClusterFileDoor> doors;
  // **The named parts** (G225; the container's sections 56 to 58, or the glTF's nodes on a miss;
  // assets.md, "Named parts"): the table, one part word a cluster of this mesh in its own order
  // (`geometry::k_no_named_part` for none), and the strings; what a pick names a pixel by
  // (`named_parts.h`). Empty for every mesh with fewer than two named nodes.
  Vector<geometry::ClusterFileNamedPart> named_parts;
  Vector<u32> cluster_named_part;
  Vector<u8> named_part_strings;
  // **The far form** (G198; the container's sections 44 to 48; renderer.md, "The far tile"): what a
  // far tile draws this mesh as, its parts' materials this mesh's parts. Empty for a container that
  // carries none, which a far tile bakes from the finest level instead (the same bytes).
  geometry::FarForm far_form;
  bool has_motion() const noexcept { return !motion_parts.empty() && !motion_vertices.empty(); }
};

// **An image's encoded bytes, wherever they are now** (W51-3): the ones `data.images[image]`
// carries, or — for a mesh whose bytes the load let go (`SourceMesh::image_bytes_released`) — the
// container's, read again into `storage` and checked against the record's source hash. An empty
// span with no error is an image that carries no bytes (named by path); an empty span with `error`
// set is one that could not be read back. For the readers after the load that still want pixels —
// a decode where the built textures cannot be used, the crowns' masks — never a frame's: each read
// is a file's resident sections.
std::span<const u8> source_image_bytes(const SourceMesh& mesh, u32 image, Vector<u8>& storage,
                                       std::string* error = nullptr);

// **The file an image of the mesh named by path is** (G360; materials.md, "A pack's image is named
// from its root"): a pack's under the material root this load reads, any other beside its source.
// Every reader of `data.images[i].uri` that wants the file asks here. Empty for an image with none.
std::string source_image_file(const SourceMesh& mesh, const assets::ImageRef& image);

// What `load_scene` read and did to have the scene's meshes and their textures (renderer.md, "What
// the load reads"; roadmap W75): the numbers a test holds a cooked load to — no source image read —
// and engine-view's summary prints as `load`.
struct SceneLoadReport {
  u32 meshes = 0;   // loaded by the per-mesh pass
  u32 threads = 0;  // the job system's workers it ran over, plus the calling thread
  // The material pack directory the load resolved (`SceneDesc::materials`, or the default lookup):
  // empty when there was none, so a run says which pack it drew with (T103).
  std::string materials;
  // The file's `ground: false` instances more than a metre above (`floating`) or below (`buried`)
  // the ground they stand over (`SceneDesc::instances_floating`); only counted, never refused.
  // Those over a building's footprint are `in_structures`, not floating; those in a declared space
  // under the ground are `under_space`, not buried (W323).
  u32 instances_floating = 0;
  u32 instances_in_structures = 0;
  u32 instances_buried = 0;
  u32 instances_under_space = 0;
  // **Seating by the footprint** (G201 stage 2; renderer.md, "A tree seated by its footprint"):
  // the loaded instances standing on the ground whose mesh has a seat (`seated`, each 17 ground
  // queries), the ones of those lowered because the rim stood over ground falling faster than the
  // skirt reaches, the most any went down, and the wall milliseconds it took.
  u32 seated = 0;
  u32 lowered = 0;
  f64 lowered_max_m = 0.0;
  f64 seat_ms = 0.0;
  // The leaves measured for the world's sound (`measure_mesh_leaves`, S112): the wall milliseconds
  // and the meshes found with leaves; 0 and 0 for a load nothing listens to.
  f64 leaves_ms = 0.0;
  u32 leaf_meshes = 0;
  // The texture pass: images the meshes' materials sample (`references`), the distinct built
  // textures they name (`textures`), of those the ones whose `.tex` was trusted from its header
  // and the ones built now, and the ones neither (the image could not be read or built; drawn
  // through the decode).
  u32 references = 0;
  u32 textures = 0;
  u32 trusted = 0;
  u32 built = 0;
  u32 unbuilt = 0;
  // Of `references`, those given a cap by the scene's density (G14; texture.md, "Sized by the
  // asset"): built with their top levels left out. Zero for a scene that states no density.
  u32 capped = 0;
  // Source images: answered by a material pack's index without a read, read and hashed (once
  // each), and every open of one this load made with the bytes it returned — zero for a scene
  // whose images are all embedded or a pack's and all built.
  u32 images_from_index = 0;
  u32 images_hashed = 0;
  u32 source_image_reads = 0;
  u64 source_image_bytes = 0;
  // The embedded image bytes let go after the pass (W51-3; `SourceMesh::image_bytes_released`):
  // the meshes, and the bytes, before any form copied them.
  u32 image_bytes_released_meshes = 0;
  u64 image_bytes_released = 0;
  // The pass's wall milliseconds: the per-mesh loads, and the texture pass after them.
  f64 meshes_ms = 0.0;
  f64 textures_ms = 0.0;
  // Jobs the load's pool ran on the submitting thread because its queues were full
  // (`jobs::JobSystemStats::inline_runs`): zero, because the load hands the pool one runner per
  // thread and never one job per mesh (renderer.md, "What the load reads"; T73).
  u64 inline_jobs = 0;
  // **What the policy substituted** (C64; renderer.md, "Content classes at load"): instances, per
  // category that decided it, by name, and apart from them the ones decided on a class that could
  // not be read (a sidecar that is not the reader's, a section that contradicts a ladder met
  // earlier). Empty and zero for a scene with nothing classified.
  Vector<SubstitutedCount> substituted;
  u32 unreadable_omitted = 0;
  u32 unreadable_proxied = 0;
  // The scene's grounds the policy refused (the terrain's heightfield and layer images; never a
  // box: a ground refused is left out whole), counted apart from the instances above.
  u32 grounds_omitted = 0;
  // The decals left out because the policy refused their prop (R467), counted apart as the grounds
  // are.
  u32 decals_omitted = 0;
  // Image sidecars probed for a class (one existence check per distinct image named by path of a
  // mesh some instance would draw), and of those the ones that declared one.
  u32 image_sidecars_probed = 0;
  u32 image_sidecars_found = 0;
  // **The class read before the meshes, by kind of read** (C72; renderer.md, "Content classes at
  // load"): the distinct paths it decided, its wall milliseconds (the `content classes` stage), and
  // for each kind how many reads were asked for, found a file, the bytes and the time; what its log
  // line prints.
  u32 class_paths = 0;
  f64 classes_ms = 0.0;
  content_build::ClassReads class_reads;
};

// **What a mesh built after the load is built with** (R142; renderer.md, "Meshes that come and
// go"): the load's own LOD options, derived-data root and material pack, carried on the loaded
// scene so every host that holds one — the world's placements consumer, the collision — builds a
// tile's mesh into the cache entry the whole read would have, and finds what the other built.
struct PlacementMeshOptions {
  geometry::ClusterLodOptions lod;
  std::string ddc;
  bool cache = true;
  std::string materials;
  // **Its textures too** (R147; texture.md, "Textures that arrive after the load"): the build also
  // runs the load's texture pass for the one mesh — every image its materials sample gets its
  // `.tex` key, trusted from its header or built now by the content build's own step — and reads
  // the ones the scene does not hold, so the admission has their bytes without a read on the
  // frame's thread. Off for a caller that wants the geometry alone (the collision).
  bool textures = false;
  // Whether the scene holds the texture of this build key now, asked from the building thread
  // before a `.tex` is read: true skips the read. Advisory — a texture let go between the build
  // and the admission is read again by the admitter (`read_placement_texture`). Null reads all.
  bool (*texture_resident)(void* context, u64 key) = nullptr;
  void* texture_context = nullptr;
  // **The policy the scene was loaded under** (C64), carried so that a mesh admitted after the load
  // is decided as the load's own were (`admit_instance`; the live re-decision, C67, is its caller).
  content_class::NamedPolicy view_policy = agent_default_view_policy();
};

// **A mesh's leaves** (S112; world_sound.md, "The wind in the trees and at the ears (S112)"):
// the one-sided area of its finest level's foliage — its clusters whose material is alpha-tested
// (the test `build_crown_priors` takes leaves by) or two-sided and translucent (a flora's leaves
// with no image) — and how high they stand in mesh space. A card's area, not its mask's: the masks
// are not decoded for it, so a card's cut-outs count as leaf. Any mesh may have it, whatever made
// it; a distance form takes its source's. **Where they are, too** (S112-2): the leaves' centroid by
// area in mesh space and the farthest leaf's horizontal distance from it, so a stand flattened into
// one mesh (a glTF's whole scene is one) is a source the size of the stand at its middle and not a
// point at the mesh's origin.
struct MeshLeaves {
  f32 area_m2 = 0.0f;
  f32 low_m = 0.0f;
  f32 high_m = 0.0f;
  f32 centre_x = 0.0f;  // mesh space, metres
  f32 centre_z = 0.0f;
  f32 extent_m = 0.0f;  // the farthest leaf vertex from the centre, horizontally
};

// A loaded scene: everything the GPU upload reads, and everything a summary reports.
struct SceneData {
  SceneLoadReport load;
  PlacementMeshOptions mesh_options;  // what a tile's mesh is built with, as the load built its own
  geometry::ClusterLodMesh lod;       // every mesh of the scene, merged
  Vector<geometry::ClusterMeshPart> parts;  // one per mesh: its clusters and its 16-bit grid
  // The scene's one page table, filled only under `SceneDesc::stream`: every mesh's pages, one
  // after another, with `parts[m].first_page`/`page_count` naming each mesh's run
  // (`geometry::merge_paged_cluster_meshes`). Empty means the scene is uploaded whole.
  geometry::ClusterPages pages;
  Vector<SourceMesh> sources;  // parallel to `parts`
  // The meshes' vertex colours (R244): empty with `renderer.material.vertex_color` off, on a
  // streamed scene, and where no mesh carries one.
  SceneVertexColors vertex_colors;
  // The detail maps its meshes' materials wear, each description once (R468): empty with
  // `renderer.material.detail_map` off and where no mesh declares one.
  Vector<SceneDetailMap> detail_maps;
  // One per instance, in order of `first_pair`, with `world`, `mesh`, `first_pair`,
  // `scale_max`, and the uniform-scale flag filled in. `material_base` and `deform` are the GPU
  // scene's to fill, because both depend on tables it lays out.
  Vector<gfx::InstanceDesc> instances;
  // **The sward's paint blocks** (G308 stage 2): `SceneDesc::paint_blocks` renamed by the loaded
  // instance each lays, in that order, which the GPU scene lays out as its paint pool
  // (`gfx::paint_pool_share`). Empty: no block, and no pool.
  Vector<scene_gen::PaintBlock> paint_blocks;
  // The scene declared a tint (R261, `SceneDesc::tints`), for an instance loaded or streamed: what
  // the resolve's, the bounce's and the reference's pipelines are made from.
  bool tinted = false;
  // **The streamed instances' tints** (R261), each by its place in the whole read, which its
  // placement carries as `SceneInstance::motion_key` in every ring and every block: what
  // `make_instance` finds a tail instance's by. A loaded instance's is in its record already.
  Vector<InstanceTint> tail_tints;
  // Bone matrices per instance, parallel to `instances`, or empty when nothing is skinned. It is
  // the *capacity* an instance was declared with, not what a frame hands over; the GPU scene reads
  // it to decide which instances get a skinning `gfx::DeformDesc`.
  Vector<u32> instance_joints;
  u32 skinned_instances = 0;  // how many entries of `instance_joints` are non-zero
  u32 max_joints = 0;         // SceneDesc::max_joints, carried through for the GPU scene
  WorldPos center{};          // the scene's bounding sphere: what the camera frames
  f32 radius = 10.0f;         // and what every distance, bias, and light reach scales with
  u32 pair_count = 0;         // the prefix sum the cull dispatch covers
  bool heightfield = false;   // the procedural scene: procedural materials and fixed bounds
  u32 mesh_primitives = 0;    // of the first mesh, as the summary reports it
  // **How each instance collides** (W206; scene_collision.md, "How an instance collides"): per
  // instance, parallel to `instances` and possibly shorter (an instance past its end collides by
  // its mesh), 0 for its mesh's proxy or `n` for `colliders[n - 1]`; both empty when no instance
  // declares a body. A streamed instance's is on its placement (`scene_gen::Placement::collider`),
  // numbered in the same table.
  Vector<u16> instance_colliders;
  Vector<PropCollider> colliders;
  const char* mesh_cache = "none";
  i64 build_ns = 0;  // import, weld, cluster, page, and merge
  // The ground's albedo, linear: the lower half of the resolve's hemisphere ambient is this ground
  // lit by the frame's sun and sky (`FrameLighting::ground`), so a surface turned towards the
  // ground is lit by it. `load_scene` makes it the mean of what the scene's terrain draws
  // (`terrain_ground_albedo`) and leaves the neutral grey without one.
  Vec3 ground_albedo{gfx::k_neutral_ground_albedo, gfx::k_neutral_ground_albedo,
                     gfx::k_neutral_ground_albedo};
  // Carried from the `SceneDesc`, for a host that has only the loaded scene: the terrain answers
  // a camera path's heights above the ground, and the rest names what a measurement measured.
  TerrainDesc terrain;
  // Which mesh the terrain built (the empty path that built it), `~0u` without one: what the GPU
  // scene makes a terrain level of when the terrain moves (renderer.md, "The dunes in time-lapse").
  u32 terrain_mesh = ~0u;
  Vector<SceneMeshInfo> mesh_info;
  // G246 (handoff_band.h): each mesh's own hand-off band under the load's projection, 0 for a mesh
  // that declares none. Empty when no mesh of the scene declares one.
  Vector<u32> handoff_bands;
  std::string name;
  u64 file_hash = 0;
  // Each mesh's fit (`MeshFit`) as the matrix every instance of it is placed through, identity for
  // a mesh with none. Kept because an instance added after the load (`make_instance`) is placed the
  // same way, and the float positions the fit was measured from may be gone by then.
  Vector<Mat4> mesh_fit;
  // **Instances come and go between frames.** A streamed world's (`WorldDesc`): `instances` is the
  // fixed prefix the load produced and the GPU scene takes a tail of more after it
  // (`GpuScene::set_dynamic_instances`). Carried with the world description and the streamed
  // placement entries for the capability that streams them.
  bool dynamic = false;
  WorldDesc world;
  Vector<StreamedPlacements> streamed;
  // Some streamed entry's tiles hand meshes (`StreamedPlacements::tile_meshes`): the GPU scene
  // makes the room they arrive into (renderer.md, "Meshes that come and go").
  bool tile_meshes = false;
  // ... and one of them says those meshes may be alpha-tested
  // (`scene_gen::PlacementGeneratorDesc::tile_meshes_masked`): the scene draws through the masked
  // pipelines from its first frame, since they are chosen when it is made (R147).
  bool tile_meshes_masked = false;
  // ... or declare their own reflectance (`tile_meshes_specular`, R234): the resolve keeps its
  // declared lines from the first frame, as the masked pipelines are kept.
  bool tile_meshes_specular = false;
  // **What a tile's mesh brought undeclared in a session before** (R378; scene_facts.h): the
  // facts record's `undeclared` bits (`k_scene_fact_*`), which a GPU scene with a mesh room makes
  // its pipelines for from its first frame, and the record's path, where it records what a tile
  // brings undeclared in this one (`GpuScene::undeclared_facts`). Set by `load_scene` for a scene
  // whose generators hand meshes (`read_undeclared_facts`); empty and zero otherwise.
  std::string facts_record;
  u32 undeclared_facts = 0;
  // A streamed world's own instances (`AuthoredStreaming`): what was streamed and what kept, and
  // the most pairs one tile of them holds in its innermost form — the least room a tail must have,
  // which `GpuScene::create` accounts with the prefix and the terrain rings' slots before anything
  // is made (renderer.md, "The pair accounting"). Zero for a scene that streams none.
  AuthoredStats authored;
  u32 tail_floor_pairs = 0;
  // Per mesh, the mesh it is a distance form of, or itself (empty: no forms).
  Vector<u32> form_source;
  // Per mesh, 1 for a distance form cut for a ring past `AuthoredStreaming::sway_m`, which a tail
  // instance draws rigid (empty: none).
  Vector<u8> form_rigid;
  // **A placement's form by ring** (G197; ring_forms.h): per scene mesh, what a streamed entry's
  // placement of it is drawn as in each ring — itself, a cut of its DAG for the ring's floor, a
  // form it offers, or nothing — which the world's placements consumer reads per placement. Its cut
  // forms are meshes of their own after the load's others, with `form_source` and `form_rigid` set
  // as an authored form's. Empty for a scene that streams no entry.
  RingFormTable ring_forms;
  // The far forest the load built (far_forest.h): one mesh and one prefix instance per world tile
  // with a far tree, which `SceneRenderer` hands off with the tail. Empty when the scene streams
  // none or the host did not ask (`AuthoredStreaming::far_forest`).
  FarForestData far_forest;
  // Per loaded instance, the key its sway's seed is hashed from (`SceneInstance::motion_key`, its
  // index when the source named none). Empty: every instance's index.
  Vector<u32> motion_keys;
  // **A still form keeps its swaying source's padding** (G204; sway_forms.h; renderer.md, "A
  // swaying mesh's form by ring"): per mesh, the slack its instances' spheres take, mesh units —
  // for a still cut of a swaying mesh the sway bound the cull pads the mesh's own instances by, so
  // its choice over the form is its choice over the mesh; zero for every other mesh. Added by
  // `make_instance`. Empty: no still form.
  Vector<f32> still_padding;
  // **A still form leans in a storm** (W154-2; renderer.md, "The far forest leans"): per mesh, a
  // still form's mean lean under a unit load (`SwayMeasure::lean`), zero for every other mesh, and
  // the strength over a record's mean its still rule was measured at (`SwayFormRules::wind`): it
  // leans by the load past that one. Sized as `still_padding`.
  Vector<f32> still_lean;
  f32 still_wind = 1.0f;
  // Per mesh, the strength its lean is counted from where it is not `still_wind` (W158): 0 for an
  // authored tree's rigid ring form, which no still rule chose and which leans by the swaying
  // tree's whole mean lean, so the two agree at the hand-over. Empty, or past its end:
  // `still_wind`.
  Vector<f32> still_from;
  // Per source mesh, its mean lean at each of k_flora_lean_curve_points loads, its parts held as
  // the pose holds them (flora_lean_curve): what a from-calm form and a far tile lean by. Empty:
  // none.
  Vector<f32> lean_curve;
  // Per loaded instance, the plane under its rim its seat fitted (`SceneInstance::slope`, G201
  // stage 2), four bytes each, kept for the conformed foot; zero for one not seated.
  Vector<scene_gen::GroundSlope> ground_slopes;
  // **The whole read's index to the loaded instance** (renderer.md, "The whole read's index"): per
  // instance of the whole read (`SceneDesc::instances`), its index among `instances`, or
  // `k_not_loaded` for one handed to the world's tail. Built once, by a load that streamed; empty
  // for a scene read whole, where the two are the same number. Read through `loaded_instance` and
  // the inverse through `read_instance`, never by hand: a host's handles — a game's actors, a scene
  // file's indices — are the whole read's.
  Vector<u32> loaded_of_read;
  // Carried from the `SceneDesc`: the sky the renderer draws (sky.h), or the stand-in without one.
  std::optional<scene::Sky> sky;
  f32 surface_wetness = 0.0f;  // carried from the `SceneDesc` (W408; wet_surfaces.h)
  // Carried from the `SceneDesc`: the scene's wind (gfx.md, "The wind a scene names"; W136), kind
  // none without one.
  gfx::WindDesc wind{};
  WindFieldSized wind_sized{};  // sized at the end of `load_scene` (W297)
  // **Each mesh's leaves, measured at the load** (S112; `measure_mesh_leaves`), what a host's sound
  // hears a crown by; empty entries for meshes with none. Kept through the release of the floats.
  Vector<MeshLeaves> mesh_leaves;
  // Carried from `SceneDesc::measure_leaves`: a host hears this scene, so the GPU scene keeps its
  // bodies' surf records (`GpuScene::surf_table`, S113: 52 ms on the forest staging's sea).
  bool heard = false;
  // Carried from the `SceneDesc`: the medium a frame pass draws (frame_pass.h;
  // systems/volumetrics), uninterpreted. Null: no medium.
  JsonValue medium;
  // Carried from the `SceneDesc`: the props a game module may place (`SceneProp`), each naming its
  // mesh among `parts`. The load placed none of them.
  Vector<SceneProp> props;
  // **The drawn leaves** (`SceneLeaf`, loaded instances; scene_collision.md, "What is drawn swings
  // with what collides"): what a host moves when a door turns, and what the collision leaves out
  // (a leaf is its door's box, never a static piece). A leaf whose house or own instance the load
  // did not keep is not here. Empty for a scene with none.
  Vector<SceneLeaf> leaves;
  // Carried from the `SceneDesc`: the scene's own fires and lamps (fire.h), lit by the renderer's
  // `FireSet`.
  Vector<FireDesc> fires;
  Vector<FireDesc> lamps;
  Vector<LampWeb> lamp_webs;  // R389: the webs they name, uploaded by `SceneRenderer::create`
  Vector<LampPictureDesc> lamp_pictures;  // R459: the pictures they throw
  Vector<LampSlide> lamp_slides;          // and those pictures' images, built; uploaded there too
  Vector<DecalDesc> decals;   // R467: carried from the `SceneDesc`, written by `SceneDecals`
  // Carried from the `SceneDesc`: where on the Earth the scene is (W186), for `render.scenes` and
  // tools; the picture never reads it.
  std::optional<scene::Georeference> georeference;
  // Carried from the `SceneDesc`: the scene's live domain of water (W191), for the host that
  // carries the capability; the renderer reads nothing of it.
  Vector<scene::LiveWater> live_water;
  std::optional<scene::WaterBody> live_water_start;  // `SceneDesc::live_water_start` (R266)
  std::string live_water_refused;                    // `SceneDesc::live_water_refused` (W227)
  // ---- what the scene was made under (C64; docs/content-classes.md, "What decided at
  // instantiation means") -----------------------------------------------------------------------
  // The policy it was loaded with (`SceneDesc::view_policy`), its game caps resolved against
  // `categories` when the load had learned every ladder its containers carry.
  content_class::NamedPolicy instantiated_under = agent_default_view_policy();
  // The categories its classes are indexed by: the engine's three and every game category the
  // scene's data brought, with its ladder (`Categories::learn`).
  content_class::Categories categories;
  // **Every distinct class it decided, with the outcome** (`content_class::DecisionTable`):
  // append-only, its length its generation, one entry (`none`, admitted) for a scene with nothing
  // classified. What a capture checks a caller's policy against (C66).
  content_class::DecisionTable decisions{content_class::agent_default()};
  // The join of every class it admitted: what a result says the scene holds.
  content_class::ContentClasses held;

  u32 cluster_count() const noexcept { return lod.mesh.clusters.size(); }
  u32 leaf_count() const noexcept {
    return lod.level_cluster_counts.empty() ? 0u : lod.level_cluster_counts[0];
  }
  // Whether any instance is skinned, which is what makes the GPU scene allocate the joint buffer
  // and upload the mesh's per-vertex binding stream.
  bool skinned() const noexcept { return skinned_instances > 0 && !lod.mesh.skin.empty(); }
  // A scene with morph channels is deformed whatever the flags say: the chain has to run for its
  // instances, exactly as it does for a skinned one.
  bool morphed() const noexcept { return !lod.mesh.morph_channels.empty(); }
  // Whether the scene can be streamed at all: a page table that covers its clusters.
  bool paged() const noexcept {
    return !pages.pages.empty() && pages.page_of_cluster.size() == cluster_count() &&
           pages.children.size() == cluster_count();
  }
};

// Loads every mesh of `desc`, merges them into one set of buffers, expands the instances, and
// computes the bounds. `error` says which mesh failed and why.
bool load_scene(const SceneDesc& desc, SceneData& out, std::string& error);

// False, and why in `error`, where a grid is asked for over instances a streamed world may take
// (R544): its copies of mesh 0 replace every placed instance, while the tail, the far forest and
// the map of the whole read name the file's own by their places. False too over a scene that tints
// an instance, streamed or not, for its tints name them the same way (W457). `load_scene` asks it
// of every caller; a host asks it first, to tell the caller's own mistake from a file that does not
// load.
bool check_instance_grid(const SceneDesc& desc, std::string& error);

// `SceneData::dynamic` from the description alone: a streamed world's instances come and go,
// unless all it streams is its ground. `load_scene` sets it with this, and the early resolve's
// prediction (early_pipelines.h) reads the scene file with the same function.
bool world_is_dynamic(const WorldDesc& world, bool streams_placements) noexcept;

// `SceneData::mesh_leaves` from the merged meshes' float positions (crown_priors.cpp): one pass
// over the finest level's alpha-tested triangles, a mesh a job on `pool` (null: in order on this
// thread; the result is the same). `load_scene` calls it last, and only when the desc asks for it
// (`SceneDesc::measure_leaves`); nothing when the floats are gone.
void measure_mesh_leaves(const SceneData& data, Vector<MeshLeaves>& out,
                         jobs::JobSystem* pool = nullptr);

// **Between the whole read's instances and the loaded ones** (`SceneData::loaded_of_read`). A
// streamed world keeps a prefix of the scene's instances and hands the rest to the tail, so a
// loaded instance's index is not the file's; these are the one way across. `loaded_instance` is
// `k_not_loaded` for an instance in the tail or past the whole read; `read_instance` is the whole
// read's index of a loaded one (the load gives every kept instance that place as its
// `motion_key`), the index itself for a scene read whole; `read_instance_count` is how many the
// whole read has, the loaded ones and the tail's.
inline constexpr u32 k_not_loaded = ~0u;
u32 loaded_instance(const SceneData& scene, u32 read) noexcept;
u32 read_instance(const SceneData& scene, u32 loaded) noexcept;
u32 read_instance_count(const SceneData& scene) noexcept;

// One instance in GPU shape, placed as `load_scene` places the instances it expands: the mesh's
// fit, then the instance's transform, at `first_pair` in the prefix sum. For an instance added
// after the load. False, with `error`, for a mesh the scene has not or a skinned instance (an
// instance that comes and goes is rigid: its joints would need a deform entry the GPU scene lays
// out once) or one `check_tail_tint` refuses. Its tint is `tail_tint_of`'s (R261).
bool make_instance(const SceneData& scene, const SceneInstance& source, u32 first_pair,
                   gfx::InstanceDesc& out, std::string* error = nullptr);
// The placement alone, through a fit the caller names: what `make_instance` does once it has
// checked the mesh, and what the GPU scene does for a mesh that arrived after the load (a tile's
// mesh, whose fit is the identity; renderer.md, "Meshes that come and go"). `tint` is its tint's
// code (R261), which an instance with a `handoff` has no room for.
void place_instance(const SceneInstance& source, const Mat4& fit, u32 first_pair,
                    gfx::InstanceDesc& out, u32 tint = 0);
// The code `scene.tail_tints` has for a tail instance, by its `motion_key`; 0 for none (R261).
u32 tail_tint_of(const SceneData& scene, const SceneInstance& source) noexcept;
// The record's hand-off role for `SceneInstance::handoff` and the band it carries (G136;
// `gfx::set_instance_handoff`, stamp 0): no role, and a zero band, for an instance with none. The
// byte's density share (G272, `scene_gen::handoff_thinning`) goes into the band's thinning bits,
// with a role or without.
void apply_handoff(gfx::InstanceDesc& out, u8 handoff, u32 band) noexcept;
// Whether `source` may have the tint `tail_tint_of` finds for it (R261): true with none, or
// false, with `error`, in a scene not `tinted`, whose pipelines read no tint, and beside a
// hand-off, whose bits it would take.
bool check_tail_tint(const SceneData& scene, const SceneInstance& source, std::string* error);

// Where the prefix sum ends after `instances`, starting at `first_pair`: `first_pair` plus each
// instance's mesh's clusters. False, with `error`, for a mesh the scene has not or a sum past
// `max_pairs` (the visibility id's 2^24, `k_max_pairs`, unless a caller keeps a budget of its own).
// No GPU: what `GpuScene::set_dynamic_instances` checks before it touches one, and what a caller
// can check before it asks.
bool pairs_after(const SceneData& scene, u32 first_pair, std::span<const SceneInstance> instances,
                 u32 max_pairs, u32& end_pair, std::string* error = nullptr);

// ---- a tile's mesh (R142; renderer.md, "Meshes that come and go") -------------------------------
//
// **A mesh that arrives with its tile, built** — everything the GPU scene admits and the collision
// builds a proxy from, and nothing of the device: its own DAG with offsets from zero and its
// clusters in the order a whole read's merge leaves them (leaves first), its materials and the map
// from cluster to material, and its reach on the ground. The same bytes a scene read whole holds
// for the same recipe, since both come from one cache entry.
// One built texture of a tile's mesh (R147): the image of `source.data.images` it is, its `.tex`
// build key — what the scene shares a texture by — and its bytes as the file holds them, or none
// when the scene said it holds the key (`PlacementMeshOptions::texture_resident`).
struct PlacementTexture {
  u32 image = 0;
  u64 key = 0;
  texture::TextureData data;
  // What the device copies for it: every level of the chain, and of the variance chain, each at
  // a 16-byte offset. Zero for one with no bytes.
  u64 staged_bytes() const noexcept;
};

struct PlacementMeshData {
  geometry::ClusterLodMesh lod;
  geometry::ClusterMeshPart part;  // of `lod`: every cluster, from zero
  SourceMesh source;
  f32 reach = 0.0f;  // `ground_radius` of the mesh as built
  // With `PlacementMeshOptions::textures`: one per image a material samples, **all or none** as
  // the load's own rule is (texture.md, "In the renderer") — empty, with `textures_why`, when any
  // of them has no built texture (no cache, an image that cannot be read or built), and the mesh
  // then draws its materials' constants.
  Vector<PlacementTexture> textures;
  std::string textures_why;
  // Host bytes of the streams a device upload copies, for a caller's accounting.
  u64 payload_bytes() const noexcept;
};

// What a host keeps one resident mesh per: over the generator `path` names and the recipe's bytes
// for a mesh handed as its recipe (so two tiles, or two paths, handing one recipe share one mesh),
// over the path and its expected hash for a file; and, only when it is set, over `finest_only`
// (W226: one source built at one level is another resident mesh).
u64 placement_mesh_identity(const scene_gen::PlacementMesh& mesh) noexcept;

// Builds or finds `mesh` exactly as the load does one of its own (`load_scene`'s per-mesh pass:
// the mesh generator registry for a recipe or a generator's file, the importer for a glTF, a
// container as it is; the derived-data cache under `options`). **No device and no scene**: it may
// run on any thread, and two threads asking for one recipe write the same bytes to the same cache
// entry. False, with a sentence naming the mesh, for a generator this executable does not carry, a
// recipe its generator refuses, or a mesh that deforms (skinned or morphed: a mesh that comes and
// goes is drawn rigid).
bool load_placement_mesh(const scene_gen::PlacementMesh& mesh, const PlacementMeshOptions& options,
                         PlacementMeshData& out, std::string& error);
// The `.tex` of `key` under `options`' derived-data root, read whole: what an admitter does for a
// texture the build skipped because the scene held it then and no longer does.
bool read_placement_texture(const PlacementMeshOptions& options, u64 key, texture::TextureData& out,
                            std::string* error = nullptr);

// **The ground before its cuts, for `scene_gen::Context::uncut_ground`** (scene_gen.md, "The
// formation and the ground before its cuts"): the terrain entry with its tile set's cuts removed,
// as a second provider made on the first ask and kept. `present()` only for a terrain that has
// cuts; every host that builds a `Context` hands `hook()` when it is. Thread-safe.
class UncutGround {
 public:
  explicit UncutGround(const TerrainDesc& terrain);
  ~UncutGround();
  ENGINE_NON_COPYABLE(UncutGround);
  bool present() const noexcept { return present_; }
  scene_gen::Context::UncutGround hook() noexcept;

 private:
  struct State;
  static bool get(void* context, scene_gen::Ground& out);
  bool present_ = false;
  std::unique_ptr<State> state_;
};

// Re-derives the scene's bounding sphere — what the camera frames and what every distance, bias
// and light reach scales with — from the instances as they stand. `load_scene` ends with it.
//
// It is public for one caller and one reason: a host that skins its instances only learns the
// mesh's own bounds *from* the load, and `gfx::InstanceDesc::bounds_padding` is a length in that
// same space, so it cannot be known before the mesh is. Such a host loads, computes the padding
// from `mesh_bounds` and its clips, writes it onto the instances, and calls this to put the
// camera back where the animated character actually is.
void update_scene_bounds(SceneData& out);

// The bounding sphere of a range of a mesh's clusters, in its own space; tighter than the box
// diagonal, which matters for elongated meshes.
void mesh_bounds(const geometry::ClusterLodMesh& lod, u32 first, u32 count, Vec3& center,
                 f32& radius);

// **How far a mesh reaches on the ground from its own origin**, metres at scale 1: the largest
// distance in x and z from the origin to any cluster sphere's edge of a range of its clusters. What
// a placement's footprint is — the circle a later placement entry keeps clear of (scene_gen.md,
// "Earlier placements"; ADR-0046 decision 4, as built) — measured the same way by the scene reader
// for a whole read and by the world's placements consumer for a streamed one.
f32 ground_radius(const geometry::ClusterLodMesh& lod, u32 first, u32 count) noexcept;

// The canonical vertex ids of mesh `mesh`'s cluster vertices, read-only: entry i is the id of
// `scene.lod.mesh.vertices[scene.parts[mesh].first_vertex + i]`, and
// `scene.parts[mesh].vertex_id_source` says what id space it is in. This is what a binding step
// looks a vertex up by — a file written beside the mesh names ids, never cluster indices, which the
// content build renumbers ([geometry](geometry.md), "Canonical vertex identity").
//
// **Host side only**: nothing uploads the ids, and they are not in a page's bytes, because no pass
// reads them yet. They are kept when a streamed scene releases its paged host streams, so the
// lookup does not depend on how the scene was loaded. Empty for a mesh that has no ids — the
// procedural scenes, a container built before cluster cache version 12 — and for an index past
// the scene's meshes.
std::span<const u32> mesh_vertex_ids(const SceneData& scene, u32 mesh) noexcept;

}  // namespace engine::renderer

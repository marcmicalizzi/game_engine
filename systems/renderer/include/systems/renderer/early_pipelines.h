#pragma once

// **The resolve's pipeline is started when the scene file has been read** (roadmap R205, second
// leg; docs/subsystems/renderer.md, "The resolve compiles from the scene file"; the measurements,
// docs/experiments/resolve-cold-compile.md).
//
// On a driver cache that has not met the binary's resolve — a player's first launch, every
// driver update, every install of a binary whose shaders changed — the forest's resolve pipeline
// is the driver compiling one function of 326,000 instructions for about five minutes, with the
// process's commit up by about 6 GiB while it does (W156). `SceneRenderer::create` used to ask for
// it after the scene's upload, so those minutes came after everything else the load did. The
// variant is a function of the settings and of a few scene flags a scene file names before any
// mesh is read, so a host starts it on a worker as soon as the file is read, and the renderer's own
// creation takes the result: it waits for the one compile and never starts a second.
//
//     EarlyPipelines early;   // outlives the renderer that takes from it
//     early.start(device, predict_resolve_variant(desc, early_resolved, color_format), manifest);
//     ... load_scene, GpuScene::create ...
//     SceneRenderer::Desc rd;  rd.early = &early;  renderer.create(device, scene, ..., rd);
//
// **A wrong guess costs a compile, never a picture.** The early compile and the renderer's creation
// share one key (`ResolveKey`): the module's name and its SPIR-V's hash, the colour format, every
// specialization constant with its value (R590) and the bindless set's clamped capacity
// (`GpuScene::bindless_config`). A renderer whose key differs — the content had a flag the file did
// not name, or a switch read when a pipeline is made was changed in between — makes its own
// pipeline as it always did, and the early one is destroyed untaken.

#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/json/json_value.h>
#include <domain/gfx/bindless.h>
#include <domain/gfx/device.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/rhi.h>
#include <domain/gfx/shader_library.h>
#include <domain/gfx/visibility_resolve.h>
#include <systems/renderer/scene.h>

#include <condition_variable>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>

namespace engine::renderer {

struct RenderSettings;
struct ResolvedSettings;
struct SceneFactsLookup;  // scene_facts.h (R378)

// What selects the resolve's pipeline: the module (`resolve_module`, scene_renderer.cpp) by the
// shadow rays and the scene's three material flags, the foliage specialization (R177) and the
// target's colour format.
struct ResolveVariant {
  bool shadows = false;     // `ResolvedSettings::shadows`: the module with the shadow rays
  bool water = false;       // a water material (`GpuScene::has_water`)
  bool terrain = false;     // a layered ground's material (`GpuScene::has_terrain_materials`)
  bool stochastic = false;  // a stochastic mesh material (`GpuScene::has_stochastic_materials`)
  bool foliage = false;     // a foliage material (`GpuScene::has_foliage_materials`)
  bool light_cap = false;   // the cap on the shadow rays compiled in (R213, `scene_light_cap`)
  bool specular = false;    // a declared reflectance (R234, `GpuScene::has_specular_materials`)
  // A smooth material (R71, `GpuScene::has_reflective_materials`): nothing in the scene file says
  // it, so it is the worker's (R263, `MeshDeclarations::reflect`): a mesh file's factor alone, or
  // what an earlier load recorded (`ReflectRecords`).
  bool reflect = false;
  // A material seen through (R235, GpuScene::has_transmitting_materials): from the mesh files,
  // read on the worker (MeshDeclarations::transmit); nothing in the scene file says it.
  bool transmit = false;
  // A material projected by its surface's facing (R236, `GpuScene::has_projected_materials`): the
  // scene's `Mesh.projection` over a mesh no file of which is read, and the files' own words on the
  // worker (`MeshDeclarations::projection`).
  bool projection = false;
  // R283: the diagnostic word (`resolve_diagnose_of`, which reads `direct` too).
  u32 diagnose = 0;
  gfx::Format color_format = gfx::Format::R8G8B8A8Unorm;
  bool tint = false;  // an instance declares a tint (R261, `SceneDesc::tints`): the file's to say
  bool unshadowed = false;  // R464: `SceneLightBits::unshadowed`, set where the resolve traces
  bool lamp_pictures = false;  // a lamp throws a picture (R459, `SceneLightBits::pictures`): the same
  // A surface the rain has wet (W408, `wet_surfaces_held`): the file's to say too. That a film makes
  // such a surface one that may reflect is not guessed, so a scene that reflects by its water alone
  // makes its resolve at creation.
  bool wet = false;
  // The terrain states puddles (W409, `standing_water_stated`): the file's to say too, and with it
  // the reflection's lines (`reflect` below in the key), since a puddle mirrors.
  bool standing_water = false;
  bool snow = false;  // the ground's snow lies on things (W410, `scene_snow_on`): the file's to say
  bool decals = false;  // the file lists a decal (R467, `SceneDesc::decals`)
  // A mesh declares a detail map (R468, `Mesh.detail`) and the switch is on. A guess where every one
  // of them is refused (an alpha-tested material, a coated one that is stochastic too, an image that
  // is not there).
  bool detail_map = false;
  bool operator==(const ResolveVariant&) const noexcept = default;
};

// The variant a scene file names, read from its description before any mesh is loaded, under the
// settings resolved without the scene (`resolve_settings` with no `SceneData`):
//   - water: a mesh the file's water blocks made (`SceneMeshInfo::water`);
//   - terrain: the file's terrain with a `materials` block;
//   - foliage: the GPU scene's own mesh-room rule (`GpuScene::wants_mesh_room`, with
//     `world_is_dynamic`), a pack role a recipe names whose set has foliage optics, or a handed
//     recipe whose generator declares its own (`assets::MeshGeneratorDesc::foliage`, R240); a mesh
//     file's, a generator's file among them, is the worker's to read (`MeshDeclarations::foliage`);
//   - stochastic: a recipe's `material.sampling` field naming `Stochastic`, a stochastic role a
//     recipe names, or — the one guess — a pack with a stochastic role where the file generates
//     meshes, since a generator that names no role takes the pack's defaults (R396: a generator
//     that declares its roles, `MeshGeneratorDesc::takes_role`, reaches those alone); and the
//     scene's `Mesh.sampling` (T150) over a mesh no file of which is read (`apply_mesh_sampling`
//     over plain materials). Over a mesh file, the scene's word is the worker's to apply, after its
//     read;
//   - light_cap: the file's fires, lamps and props (`shadow_light_cap_compiled`), which the load
//     keeps as they are, read as none under `RenderSettings::scene_lights` off (R361), as the
//     renderer reads them; the diagnostic word's hits' lamps (R347) by the same reading, and a lamp
//     that casts no shadow (R464, `unshadowed`);
//   - specular: a generator's `tile_meshes_specular` under the mesh room (R234). What the mesh
//     files' own materials declare is not read here: `EarlyPipelines`' worker reads the files
//     (`mesh_files_to_read`, `read_mesh_declarations`) before it compiles, so the load starts at
//     once and the reads overlap it.
// What only the load can say (renderer.md, "The resolve compiles from the scene file", lists the
// cases) is a wrong guess at worst, and a wrong guess is one more compile, never a wrong pipeline.
// Touches no file.
ResolveVariant predict_resolve_variant(const SceneDesc& desc, const ResolvedSettings& resolved,
                                       gfx::Format color_format);

// **What the renderer reads of the scene's lights** (R213, R347, R361): whether the shadow rays'
// cap is compiled into the resolve, and the diagnostic word's hits' lamps bit
// (`gfx::k_resolve_diagnose_hit_lamps`, or 0), from the lights the frame will load — the scene's
// fires, lamps and props, or none under `RenderSettings::scene_lights` off (`--no-lights`).
// `SceneRenderer::create` reads its loaded scene through the `SceneData` form and
// `predict_resolve_variant` the file through the `SceneDesc` one, with the same settings, so the
// early key agrees with the pipelines the renderer makes.
struct SceneLightBits {
  bool light_cap = false;
  u32 hit_lamps = 0;
  // R389: `gfx::k_resolve_diagnose_webs` where a lamp the frame will light names a profile (a
  // scene's or a prop's), or 0 — whatever the shadows, since an unshadowed lamp is webbed too.
  u32 webs = 0;
  // R464: a lamp the frame will light casts no shadow (`FireDesc::shadow` false, a scene's or a
  // prop's), whatever the shadows: the reference path tracer traces its own. The resolve's
  // pipelines take it only where they trace (`resolve_pipeline_choice`).
  bool unshadowed = false;
  // R459: a lamp the frame will light names a picture. A constant of its own and no bit of the
  // diagnostic word (`gfx::k_spec_scene_lamp_pictures`).
  bool pictures = false;
};
SceneLightBits scene_light_bits(const ResolvedSettings& resolved, const SceneDesc& desc) noexcept;
SceneLightBits scene_light_bits(const ResolvedSettings& resolved, const SceneData& data) noexcept;

// **What a mesh file's own materials declare that selects the resolve** (R234; renderer.md, "The
// resolve compiles from the scene file"). One field a fact; a fact added is a field here, its lines
// in `read_mesh_declarations`, and a term in the worker's `known` test: the same files, the same
// one loop, never a second pass.
struct MeshDeclarations {
  bool specular = false;    // a material packs a reflectance other than the stand-in's (R234)
  bool stochastic = false;  // a material the load samples stochastically (T150; the module)
  // A two-sided material with foliage optics (R240): a container's alpha word, a glTF's diffuse
  // transmission, a generator's own word (`assets::MeshGeneratorDesc::foliage`).
  bool foliage = false;
  bool projection = false;  // a material the load projects by its surface's facing (R236)
  bool transmit = false;    // a material seen through (R235): a transmission over 0, not masked
  // A material that may reflect (R263, `gfx::material_reflects`): a container's or a glTF's
  // material of the surface class whose roughness factor alone is under the reflection's end, with
  // no roughness map; a map's least is the load's to find, and the worker's from a record.
  bool reflect = false;
  // R383: what the scene's pipeline list reads beyond the resolve (`ScenePipelineFacts::masked`,
  // `morphed`): an alpha-tested material (a glTF's `alphaMode` "MASK", a container's alpha word
  // in mask mode) and morph targets (a glTF primitive's `targets`, a container's channels). Not
  // the resolve's key, so neither holds the worker's reads open (`read_declarations`); the
  // scene's facts record carries them (scene_facts.h).
  bool masked = false;
  bool morphed = false;
  bool operator==(const MeshDeclarations&) const noexcept = default;
};

// **What an earlier load found may reflect** (R263; renderer.md, "Reflections on smooth surfaces";
// docs/experiments/early-reflect-prediction.md). A roughness map's least is the load's to find
// (gpu_scene_textures.cpp), and a generated mesh's maps are its generator's, so the worker cannot
// know them; the load that finds a mesh one of whose materials may reflect records that mesh, and
// the next load's worker reads the record. One file a mesh, `<ddc>/early/reflect/<16 hex>.txt` (the
// hash of the mesh's path as the scene names it, normalized), holding the identity of the mesh
// file's bytes (`mesh_file_identity`) and nothing else, so two writers of one mesh write the same
// bytes. A record whose identity is not the file's now is not taken; a load with no derived-data
// root reads and writes none.
struct ReflectRecords {
  bool cache = false;  // `SceneDesc::cache`
  std::string ddc;  // `SceneDesc::ddc`; empty under `cache`: the root the load finds the same way
  // A handed recipe (`SceneDesc::recipes`) is no file the worker reads: its path's record hash and
  // its identity, `hash_bytes` over its bytes (`SourceMesh::handed_hash` at the load).
  Vector<std::pair<u64, u64>> handed;
};
// The scene's, as its load will read its derived data: lists the records' directory when the scene
// hands recipes, and hashes only a recipe a listed record names (none for a scene with no record).
ReflectRecords reflect_records_of(const SceneDesc& desc);
// `<ddc>/early/reflect/<16 hex>.txt` for a mesh path.
std::string reflect_record_path(const std::string& ddc, std::string_view mesh_path);
// The identity a record holds: the hash of what the worker reads of the file — a container's
// header (which holds the hash of every byte after it), a `.glb`'s head and JSON chunk, a `.gltf`
// or a generator's file whole. False for a file of no kind the worker reads, or one unreadable.
bool mesh_file_identity(const std::string& path, u64& identity);
// The load's half: the first mesh of `data`, in its order, one of whose material rows (the rows
// `table_material` marks, from `mesh_base[m]` to the next mesh's) may reflect, recorded under its
// derived-data root (`SourceMesh::texture_ddc`) unless the same record is there. A mesh the worker
// could never confirm is passed over for the next one: a recipe handed by its path's end (the
// worker matches handed recipes by their exact path), or a file of no kind it reads. Best effort:
// a record not written costs the next load its compile, never a picture.
void record_reflecting_mesh(const SceneData& data, const Vector<u32>& mesh_base,
                            const Vector<gfx::ResolveMaterial>& table,
                            const Vector<u8>& table_material);
// R378: the records under the root `records` names, by name, sorted (a listing, none read), and
// whether a listed one holds the identity of the file at `path` now: the worker's test for a mesh
// file, for a caller that takes the files' facts from elsewhere (`read_declarations_with_facts`).
Vector<u64> reflect_record_names(const ReflectRecords& records);
bool reflect_record_confirms(const ReflectRecords& records, const Vector<u64>& names,
                             const std::string& path);
// How many records the worker has read in this process (a listed one, for a mesh it reads).
u64 reflect_record_reads() noexcept;
// How many records the load has written in this process (an attempt, whether or not it landed):
// a record already holding the same bytes is never written again.
u64 reflect_record_writes() noexcept;

// One mesh file the worker reads, with the scene's word over its materials (T150): the mesh's
// `SceneMeshInfo::sampling`, applied in order over what the file asks, as the load applies it.
struct MeshFileToRead {
  std::string path;
  Vector<SceneMeshInfo::MaterialSampling> sampling;
  Vector<SceneMeshInfo::MaterialProjection>
      projection;  // R236: `SceneMeshInfo::projection`, after it
  // R263: a water body's mesh (`SceneMeshInfo::water`), whose one material the load makes the water
  // class, so nothing it says may reflect.
  bool water = false;
};

// Reads one mesh file only as far as its materials' declarations and ORs them into `out`: a
// `.gltf`'s JSON, a `.glb`'s JSON chunk, a `.clusters` container's sections 55 (the reflectance)
// and 33 (the sampling flags) with its material count, chosen by suffix without regard to case
// before the disk is touched, and a generator's file whose generator declares foliage, read whole
// for its word (R240; `foliage` also from a container's material records and a glTF's
// `KHR_materials_diffuse_transmission`). `stochastic` is the file's own ask — section 33's flag, or
// a glTF material's `extras.sampling` of "stochastic" in any case, as the import reads it (any
// other value is no request, and nothing refuses) — with `sampling` applied over it in order by
// `apply_mesh_sampling`; an entry the load would refuse declares nothing, and a file whose material
// count could not be learned has the scene's word applied over plain materials as many as its
// entries name plus one. True when the file was opened (what the startup trace counts). A file that
// is unreadable, truncated, of another container version, or whose lengths claim more than it holds
// declares nothing of its own, and nothing is allocated past its size: a wrong guess is one more
// compile. A fact `out` already holds true is not read for again (R240): a generator's file is not
// read once `foliage` is known, nor a container's material records, its section 55 once
// `specular` and `transmit` both are, its section 33 once `stochastic` and `projection` both are.
// `projection` (R236) is the scene's word on the projection, applied after `sampling` by
// `apply_mesh_projection`; `MeshDeclarations::projection` is any material projected at the end (a
// glTF's `extras.projection` of "mesh" or "world" in any case, a container's section 33 bit).
// `reflect` (R263) is a material's factor alone by `gfx::set_may_reflect`'s rule, from a
// container's material records (read while `foliage` or `reflect` is unknown) or a glTF's
// materials. `blades` is `sward_transmission_tunable()` (G237): on, a container's records are read
// through `geometry::flora_blade_transmission` with the kind its generator section names, as the
// load reads them, so a sward's blades are foliage exactly when the load makes them so.
bool read_mesh_declarations(const std::string& path, MeshDeclarations& out,
                            const Vector<SceneMeshInfo::MaterialSampling>& sampling = {},
                            const Vector<SceneMeshInfo::MaterialProjection>& projection = {},
                            bool blades = false);

// The files of `desc.meshes` the worker reads, each with its mesh's `sampling`: a `.gltf`, `.glb`
// or `.clusters` suffix in any case, or a generator's file (R263: any generator's, which a record
// may name; only one whose generator declares foliage is read for it, and the worker opens neither
// once foliage is known and no record names it), less the procedural empty path and every path
// `desc.recipes` hands as bytes. Touches no file.
Vector<MeshFileToRead> mesh_files_to_read(const SceneDesc& desc);

// **The worker's reads, as a function of their own** (so a case off any device counts them): the
// records listed once, a handed recipe's record, then `files` in order until every fact is known,
// from `declared` (what the scene file said). A water body's file (`MeshFileToRead::water`) says
// nothing of reflection, its own or through a record. `through` is whether the key takes the
// transmission at all, `surface_transmit_enabled()` or `transmit_share_enabled()` (R235, R270);
// `blades` `sward_transmission_tunable()` (G237).
struct DeclarationReads {
  MeshDeclarations declared;
  u32 opened = 0;              // files opened (`read_mesh_declarations` true)
  u32 listed = 0;              // records listed under the root
  std::string reflect_from;    // the mesh that said `reflect`, empty when none did
  std::string reflect_record;  // the record that said it (a path), empty for a factor or none
};
DeclarationReads read_declarations(const Vector<MeshFileToRead>& files,
                                   const ReflectRecords& records, MeshDeclarations declared,
                                   bool through, bool blades = false);

// How many files `read_mesh_declarations` has opened in this process: for the cases' counts.
u64 mesh_declaration_reads() noexcept;
// How many reads of a file's bytes (a range, or a whole file) it has made (R240): a fact already
// known true is never read for again, which the cases hold by this count.
u64 mesh_declaration_byte_reads() noexcept;

// The key the early compile and the renderer's creation share.
struct ResolveKey {
  std::string module;  // its name in the shader library
  u64 hash = 0;        // of its SPIR-V (`gfx::Shader::hash`): a `--shaders` manifest's bytes too
  gfx::Format color_format = gfx::Format::R8G8B8A8Unorm;
  bool foliage = false;
  bool light_cap = false;  // R213's specialization, which the file says exactly
  bool specular = false;   // R234's
  // The bindless set's capacity as the device clamped it: the pipeline layout is a function of it,
  // so a renderer whose scene's set has another shape never takes a pipeline made for this one.
  gfx::BindlessConfig layout;
  bool reflect = false;     // R71's specialization
  bool transmit = false;    // R235's
  bool pane_share = false;  // R270's (`gfx::k_spec_transmit_share`)
  bool projection = false;  // R236's
  u32 diagnose = 0;         // R283's word (`gfx::k_spec_resolve_diagnose`)
  bool wet_reach = false;   // R330's: the scene holds the table its pipeline reads
  bool water_reflect_pass = false;  // R380's: it reads the reflection a pass before it left
  // R244's: the scene holds vertex colours. The early compile does not guess it, so a coloured scene
  // under `renderer.material.vertex_color` makes its resolve at creation.
  bool vertex_color = false;
  bool tint = false;  // R261's (`gfx::k_spec_scene_tint`)
  bool whitecaps = false;           // W133's: an open body of the scene carries whitecaps
  // R469's (`gfx::k_spec_scene_coat`): not guessed either, so a scene with a clear coat under
  // `renderer.material.clear_coat` makes its resolve at creation.
  bool coat = false;
  bool unshadowed = false;  // R464's (`gfx::k_spec_scene_unshadowed_lamps`), only where it traces
  bool lamp_pictures = false;  // R459's (`gfx::k_spec_scene_lamp_pictures`)
  bool sun_disc = false;       // R455's (`gfx::k_spec_sun_disc`), only where it traces
  bool wet = false;                 // W408's (`gfx::k_spec_scene_wet`)
  bool standing_water = false;      // W409's (`gfx::k_spec_scene_standing_water`)
  bool snow = false;                // W410's (`gfx::k_spec_scene_snow`)
  bool decals = false;  // R467's (`gfx::k_spec_scene_decals`)
  bool detail_map = false;  // R468's (`gfx::k_spec_scene_detail_map`)
  // R576's mask (`gfx::k_spec_dark_room_terms`), a diagnosis's: 0 for every picture meant to be
  // looked at. Here so that a pipeline with a term out is never handed to a renderer without one.
  u32 dark_room = 0;
  // R590: every constant the pipeline is given, with its value. The facts above say which constants
  // the content asks for; a dozen more are switches read when a pipeline is chosen
  // (`resolve_pipeline_choice`), and one changed between the early compile and the renderer's
  // creation is another pipeline though every fact agrees. A switch added there is in the key with
  // no line of its own here.
  gfx::Specialization constants;
  bool operator==(const ResolveKey&) const noexcept = default;
};

// The constants that are not the same in `a` and `b`, by id ("constant 253, constant 458"): held by
// one alone, or by both with two values. Empty where they agree. For the line that says why an
// early pipeline was not taken.
std::string differing_constants(const gfx::Specialization& a, const gfx::Specialization& b);

// The worker is a `std::thread` of its own, not a job on the job system's pools: it is one
// blocking driver call that lasts minutes cold, which would hold a pool's worker (and whatever the
// load queued behind it) for all of them. It touches nothing the caller's thread writes.
class EarlyPipelines {
 public:
  struct Stats {
    bool started = false;     // a compile was started
    bool done = false;        // it finished (made or failed)
    bool ok = false;          // it made a pipeline
    bool taken = false;       // a renderer took it
    u32 mismatched = 0;       // renderers that asked with another key, and made their own
    bool read = false;        // the worker's mesh-file reads are done: key and module are final
    u32 mesh_files = 0;       // files it was handed to read (`mesh_files_to_read`)
    u32 mesh_files_read = 0;  // files it opened before every fact was known
    f64 seconds = 0.0;        // the compile's wall time, on its worker
    ResolveKey key;
    // Why nothing was started, or what the last mismatched key differed in ("module", "hash",
    // "format", "foliage", "constant 458", "layout"), or why the compile failed; empty otherwise.
    std::string reason;
    // R263: the record that said `reflect` (`DeclarationReads::reflect_record`), empty otherwise.
    // A renderer that asks with `reflect` false proves it wrong, and `take` removes it, so a record
    // made wrong by an input its identity does not cover misleads one load, never every later one.
    std::string reflect_record;
    // R378: what became of the scene's facts record (`scene_facts_state_name`: "off", "read",
    // "written", "unwritten") and its path. A record that was read, in a load whose key differs
    // in a mesh-file fact, is removed by `take`, as a wrong reflect record is.
    std::string facts = "off";
    std::string facts_record;
    // R411: the record's `undeclared` facts as the worker read them (0 when it wrote the record or
    // found none), handed to the load (`hand_early_facts`, scene_facts.h) so its thread forms no key
    // of its own; and the mesh files whose identity the worker read for the key and R263's records.
    u32 facts_undeclared = 0;
    u32 key_identities = 0;
  };

  EarlyPipelines() noexcept = default;
  ~EarlyPipelines();
  ENGINE_NON_COPYABLE(EarlyPipelines);

  // Starts the resolve's one-draw pipeline for `variant` on a worker thread, from the module the
  // renderer would load (the embedded SPIR-V, or `shader_manifest`'s, which it reads the same way,
  // `SceneRenderer::Desc::shader_manifest`), with the bindless set's layout. False with `error`
  // when nothing was started: the device cannot draw the variant, or `renderer.resolve.classes` is
  // not `off` (the split's pipelines are other keys, made at creation). Once per object.
  // `mesh_files` (`mesh_files_to_read`) are read on the worker before it compiles, and what they
  // declare joins the key (`specular`, `foliage`, and `stochastic`, which picks the module: the
  // worker takes it from the library after the reads); a refused start reads none of them.
  // `records` (`reflect_records_of`) is where the worker looks for what an earlier load found may
  // reflect (R263): listed once, a record read only for a mesh file it reads. `facts_lookup`
  // (R378, `scene_facts_lookup`), when given, is where the scene's facts record is: found, the
  // worker takes the mesh files' facts from it and parses none of `mesh_files` (it reads their
  // identities for the key, and R263's records for a listed one); not found, it reads
  // each once and writes it (`read_declarations_with_facts`, scene_facts.h). Copied: the caller's
  // may go.
  bool start(const gfx::Device& device, const ResolveVariant& variant,
             const std::string& shader_manifest, std::string* error = nullptr,
             Vector<MeshFileToRead> mesh_files = {}, ReflectRecords records = {},
             const SceneFactsLookup* facts_lookup = nullptr);

  // For `SceneRenderer`: whether a pipeline of `key` was started and not taken. Waits for the
  // worker's mesh-file reads (the key is not final before them), never for the compile.
  bool has(const ResolveKey& key) const;
  // Waits for the compile and hands its pipeline over (the caller owns it) when `key` is the one
  // started, then frees the early set and modules; false otherwise, and the caller makes its own.
  // Only another key is counted as a mismatch: nothing started, or taken already, is not one.
  bool take(const ResolveKey& key, gfx::PipelineHandle& out);

  // Waits for the worker and destroys a pipeline nobody took. The device must still be valid.
  void destroy() noexcept;

  Stats stats() const;
  // R411: `stats()` once the worker's mesh-file reads are done (at once when nothing was started),
  // so the facts record's path and its `undeclared` facts are final. Never waits for the compile.
  Stats stats_after_reads() const;

 private:
  void join() noexcept;
  // Under `mutex_`: until the worker's reads are done (at once when nothing was started).
  void wait_for_reads(std::unique_lock<std::mutex>& lock) const;

  const gfx::Device* device_ = nullptr;
  gfx::ShaderLibrary shaders_;
  // The default set's pipeline layout, which every `GpuScene`'s set is created identically to: a
  // pipeline made with it is used with the scene's (Vulkan's layout compatibility).
  gfx::BindlessSet bindless_;
  const gfx::Shader* module_ = nullptr;
  std::thread worker_;
  mutable std::mutex mutex_;
  mutable std::condition_variable read_cv_;  // `Stats::read`
  gfx::PipelineHandle pipeline_;
  std::string error_;
  Stats stats_;
};

// What both hosts call the moment the scene file is read: the settings resolved without the scene
// (`resolve_settings` with no `SceneData`), the variant the file names, and `start`. Never fails a
// load: what was not started is said in the log, and the renderer then makes its own. True when
// the worker was started with a derived-data root to find the scene's facts record under (R411):
// the worker then forms the record's key, and a load started after this call takes the record's
// path and `undeclared` facts from it (`SceneDesc::facts_from_early`, `hand_early_facts`) rather
// than reading every mesh file's identity a second time on its own thread.
bool start_early_resolve(EarlyPipelines& early, const gfx::Device& device, const SceneDesc& desc,
                         const RenderSettings& settings, gfx::Format color_format,
                         const std::string& shader_manifest);

// **The load's half handed over** (R411; scene_facts.h, `read_undeclared_facts`): where
// `desc.facts_from_early`, `load_scene` forms no facts key and the host calls this after the load
// and before the GPU scene is made. It waits for the worker's reads (never its compile) and takes
// the record's path and the `undeclared` facts the worker read, for a scene whose generators hand
// meshes (`data.tile_meshes`). So a load reads each mesh file's identity once, on the worker, and a
// record is still found only by every file's identity now: a file whose bytes changed is another
// key. False, leaving `data` as the load left it, when the desc was not handed or the scene hands
// no mesh.
bool hand_early_facts(const SceneDesc& desc, const EarlyPipelines& early, SceneData& data);

// Mesh files whose identity (`mesh_file_identity`) this process has read, on any thread: what
// `summary.load.early.identities_read` reports (R411), so a load is seen to read each once.
u64 mesh_identity_reads() noexcept;

// The load summary's `early` block, engine-view's and `render.load`'s alike (apps.md): `started`,
// `done`, `ok`, `taken`, `mismatched`, `seconds` (the compile's, on its worker; 0 until done),
// `shader` (the module started), `reason` (`Stats::reason`, when there is one), and since R378
// `facts` (`Stats::facts`) and `mesh_files_read` (`Stats::mesh_files_read`); since R411
// `key_identities` (`Stats::key_identities`, the worker's identity reads) and `identities_read`
// (`mesh_identity_reads`, the process's, every thread). A null `early` (a mesh or a procedural
// scene, which starts nothing) is `{"started": false}`.
JsonValue early_summary(const EarlyPipelines* early);

}  // namespace engine::renderer

#pragma once

// **A scene's facts, a derived node** (roadmap R378, the second stage of R374's design; ADR-0087
// decision 2; docs/experiments/pipelines-before-the-first-frame.md, section 2; renderer.md, "The
// scene's facts at the content build").
//
// What a scene's mesh files declare that keys its pipelines — a stochastic, projected, specular,
// seen-through or smooth material, foliage optics, a water body — is what the early compile's
// worker opens every mesh file for (`read_declarations`, early_pipelines.h). This record keeps the
// answer under the derived-data root, so a load that finds it parses no mesh file for its
// prediction. It still reads each file's identity for the key (below): a container's header, but a
// `.gltf` or a generator's file whole, on the worker, once a load since R411 (the load's thread
// takes the worker's answer, `hand_early_facts`); a lighter identity is still owed (R378):
//
//     <ddc>/scene-facts/<16 hex>.json
//
// keyed (`scene_facts_key`) by `k_scene_facts_version`, the scene file's bytes
// (`SceneDesc::file_hash`), the identity of every mesh file it names (`mesh_file_identity`: a
// container's header, a `.glb`'s head and JSON chunk, a `.gltf` or a generator's file whole), each
// handed recipe's bytes, the world's tile size and whether its own instances stream, and the
// blades' switch the files were read under (`sward_transmission_tunable`, G237), which changes what
// a container's records say of foliage.
//
// **What it holds and what it does not.** What the mesh files say, and which meshes are a water
// body's (`SceneMeshInfo::water`, the one bit from the scene file, kept per region). The facts
// the scene file itself names (its water blocks, its terrain's materials, its lights, its recipes
// and the pack's roles) are read from the file on every load as `predict_resolve_variant` always
// has, since they cost no mesh file. A fact is a bit (`k_scene_fact_*`), written as its name;
// the record is canonical JSON (`engine.scene_facts/1`: the object's keys sorted, integers,
// names and booleans only, no float and no path), so two writers of one key write the same bytes
// on every toolchain.
// The format is append-only: a field and a fact name a build does not know are ignored.
//
//   - `facts`: the union over every mesh file the worker would read. R263's reflect records are
//     never in it: the load writes one after this record is written and `take` removes a wrong
//     one, so they are read on every load beside it (`read_declarations_with_facts`).
//   - `resident`: the facts of meshes some instance outside a streamed world's own run places (the
//     prefix's), or of every mesh when the world does not stream its instances: what a streamed
//     world's start always needs (R402 reads it).
//   - `regions`: a streamed world's own instances (`SceneDesc::authored_first`, `authored_count`)
//     filed by region, a square of `region_tiles` world tiles a side, each region's facts the union
//     of the meshes its instances place; a region with no fact is not listed. The region of a tile
//     is `floor(tile / region_tiles)`, the tile the authored generator's (`authored::anchor_tile`).
//     What R402's live list is made from without opening a mesh file.
//   - `undeclared`: facts a tile's mesh brought at stream-in that the scene's pipelines were not
//     made for (`GpuScene::undeclared_facts`), recorded by the session that met them so the next
//     load makes them before its first frame. A content build of the same key keeps them.
//
// **Who writes it**: `engine-content facts <scene.json>`, and the early compile's worker when it
// found none (it then reads every mesh file once, a file at a time, and writes what it read); the
// GPU scene adds `undeclared` at its end (`record_undeclared_facts`). **Who reads it**: the worker
// (`EarlyPipelines::start` with a `SceneFactsLookup`), and the load's thread for its undeclared
// facts (`read_undeclared_facts`), which reads and never builds, so the worker is its one
// builder. **A wrong record misleads one load**: the renderer that asks the early compile for
// another key in any mesh-file fact removes it (`EarlyPipelines::take`), as a wrong reflect record
// is removed, and the next load reads the files and writes it again; the removal loses its
// `undeclared` facts, which the next session that meets them records again.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <systems/renderer/early_pipelines.h>
#include <systems/renderer/scene.h>

#include <string>
#include <string_view>
#include <utility>

namespace engine::renderer {

// Bumped when a record written before means something else now (a fact read by another rule, the
// region's side, the key's terms). Part of the key, so an old record is never found, not refused.
// Still 1 since R383 added `masked` and `morphed`: a record is read by its names, so one written
// before reads both as false, and nothing reads them yet; their first reader moves the version.
inline constexpr u32 k_scene_facts_version = 1;
// A region's side in world tiles (ADR-0087 decision 2: "a set of its tiles"). Part of the key
// through the version, and written into the record for whoever reads it.
inline constexpr u32 k_scene_facts_region_tiles = 4;

// One fact a bit, in the order of their names (so a record's lists are sorted by construction).
inline constexpr u32 k_scene_fact_foliage = 1u << 0;     // `MeshDeclarations::foliage`
inline constexpr u32 k_scene_fact_masked = 1u << 1;      // `MeshDeclarations::masked` (R383)
inline constexpr u32 k_scene_fact_morphed = 1u << 2;     // `MeshDeclarations::morphed` (R383)
inline constexpr u32 k_scene_fact_projection = 1u << 3;  // `MeshDeclarations::projection`
inline constexpr u32 k_scene_fact_reflect = 1u << 4;     // `MeshDeclarations::reflect`
inline constexpr u32 k_scene_fact_specular = 1u << 5;    // `MeshDeclarations::specular`
inline constexpr u32 k_scene_fact_stochastic = 1u << 6;  // `MeshDeclarations::stochastic`
inline constexpr u32 k_scene_fact_transmit = 1u << 7;    // as read, before the switch (R235)
inline constexpr u32 k_scene_fact_water = 1u << 8;       // a water body's (`SceneMeshInfo::water`)
inline constexpr u32 k_scene_fact_count = 9;
// R383: the facts the scene's pipeline list reads and the resolve does not. A region's word and
// the union carry them; a reader that keys a set of the resolve's pipelines by a word (R402's
// queue keys by the undeclared facts `admit_mesh` names, none of these) takes them out first, or a
// region that brings only these would ask for a set whose resolve is the load's. A generator's
// file and a tile's mesh are never read for `masked` (the upload decides, from
// `tile_meshes_masked` and the built materials): false here, and a wrong false makes the masked
// pipelines at the renderer's creation, as before R383, never draws with a wrong one.
inline constexpr u32 k_scene_fact_list_only = k_scene_fact_masked | k_scene_fact_morphed;
// A fact's name in the record, or null past the last.
const char* scene_fact_name(u32 bit_index) noexcept;

// `MeshDeclarations` as bits, and back (water has no field there and is left out).
u32 scene_fact_bits(const MeshDeclarations& declared) noexcept;
// ORs `bits` into `declared`; `transmit` only where `through` (`surface_transmit_enabled`), as the
// worker's reads are gated.
void apply_scene_fact_bits(u32 bits, bool through, MeshDeclarations& declared) noexcept;

struct SceneFactsRegion {
  i32 x = 0;  // the region's coordinates: `floor(tile / region_tiles)` on each axis
  i32 z = 0;
  u32 facts = 0;
  bool operator==(const SceneFactsRegion&) const noexcept = default;
};

struct SceneFactsRecord {
  bool blades = false;  // the switch the files were read under (also in the key)
  u32 meshes = 0;       // `SceneDesc::meshes.size()` when written: a load holds it to its own
  u32 facts = 0;        // the union
  u32 resident = 0;
  u32 undeclared = 0;
  u32 region_tiles = 0;              // 0: no region (the world does not stream its own instances)
  u64 tile_mm = 0;                   // the world's tile, in whole millimetres; 0 with no region
  Vector<SceneFactsRegion> regions;  // sorted by (x, z); only regions with a fact
  bool operator==(const SceneFactsRecord&) const noexcept = default;
};

// The record's bytes: canonical, compact JSON and a newline.
std::string scene_facts_json(const SceneFactsRecord& record);
// False with a sentence for text that is not an `engine.scene_facts/1` record; a field or a fact
// name it does not know is ignored.
bool parse_scene_facts(std::string_view text, SceneFactsRecord& out, std::string& error);

// `<ddc>/scene-facts/<key as 16 lower-case hex digits>.json`.
std::string scene_facts_path(std::string_view ddc, u64 key);

// What the key and the build need of a scene, formed from its description on the calling thread
// without touching a file (`scene_facts_input`), so a worker can take it.
struct SceneFactsInput {
  u64 scene = 0;                 // `SceneDesc::file_hash`
  Vector<std::string> meshes;    // `SceneDesc::meshes`, in order
  Vector<u64> recipes;           // each handed recipe's path and bytes, hashed, in order
  Vector<MeshFileToRead> files;  // `mesh_files_to_read`
  Vector<u32> file_mesh;         // each file's index in `meshes`
  Vector<u8> water;              // per mesh: 1 for a water body's (`SceneMeshInfo::water`)
  bool streams = false;          // the world streams its own instances (`authored.enabled`)
  u64 tile_mm = 0;               // `WorldDesc::tile_size` in whole millimetres when `streams`
  // (region, mesh) for every instance of the streamed run, sorted and unique: a region's key is
  // its x in the high word and z in the low, each as u32.
  Vector<std::pair<u64, u32>> placed;
  Vector<u8> resident;  // per mesh: 1 when an instance outside the streamed run places it
  bool regions = true;  // false: `placed` and `resident` were not formed (`with_regions` false)
};
// `with_regions` false skips the instances (O(instances)): enough for the key alone, which the
// load forms for its undeclared facts.
SceneFactsInput scene_facts_input(const SceneDesc& desc, bool with_regions = true);

// The key, from the identity of every mesh file `input` names; false for a mesh file of a kind the
// worker reads that cannot be read (no record is then read or written: the load says why itself).
bool scene_facts_key(const SceneFactsInput& input, bool blades, u64& out);

// Reads every mesh file of `input` once, a file at a time and each from nothing (so a file's facts
// are its own, for its regions), by the worker's own rules: `read_mesh_declarations` with the
// mesh's `sampling` and `projection`, a water body's file saying nothing of reflection; R263's
// records are not read (see `facts` above). Transmission is read as declared: the
// switch is applied when it is read (`apply_scene_fact_bits`). `opened` counts the files opened.
SceneFactsRecord build_scene_facts(const SceneFactsInput& input, bool blades,
                                   u32* opened = nullptr);

// Reads and parses the record at `path`, held to `meshes` (its mesh count). False when there is
// none, it does not parse, or it is another scene's.
bool read_scene_facts(const std::string& path, u32 meshes, SceneFactsRecord& out);
// Writes `record` at `path` whole or not at all (`io::write_file_atomic`), keeping the
// `undeclared` facts a record already there holds. False when nothing was written.
bool write_scene_facts(const std::string& path, const SceneFactsRecord& record);
// ORs `bits` into the `undeclared` facts of the record at `path` (the key is the record's
// identity, so its mesh count is not held again): false when there is no record to add them to
// (the next load reads the files and writes one) or it could not be written; true, writing
// nothing, when the record holds them already.
bool record_undeclared_facts(const std::string& path, u32 bits);
// Records read, and written, in this process: for the cases' counts.
u64 scene_facts_reads() noexcept;
u64 scene_facts_writes() noexcept;

// **What the early compile's worker is handed** (`EarlyPipelines::start`): the root its load reads
// derived data under (empty: no record is read or written), the scene's input, and whether the
// scene makes a mesh room (only a scene with one takes the record's `undeclared` facts, as only its
// GPU scene does: `GpuScene::create`).
struct SceneFactsLookup {
  std::string root;
  SceneFactsInput input;
  bool room = false;
};
// `start_early_resolve`'s: the root by the load's rule (`desc.ddc`, or the one above the
// executable; none without `desc.cache`), and the input. Touches no file.
SceneFactsLookup scene_facts_lookup(const SceneDesc& desc, bool room);

// What became of the record on the worker.
enum class SceneFactsState : u8 {
  off,        // no root, or a mesh file whose identity could not be read: the files read as before
  read,       // found and taken: no mesh file parsed (each file's identity read for the key)
  written,    // none found: every file read once, and the record written
  unwritten,  // none found, every file read, and the write failed (said in the log)
};
const char* scene_facts_state_name(SceneFactsState state) noexcept;

struct SceneFactsReads {
  DeclarationReads reads;  // what `read_declarations` returns: the facts and the files opened
  SceneFactsState state = SceneFactsState::off;
  std::string path;  // the record's, when there is a root and a key
  u32 undeclared = 0;  // R411: a record read's `undeclared` facts (0 when written or not read)
};
// **The worker's reads with a record** (off any device, for the cases): with `lookup.root` empty
// or no key, `read_declarations` as before. Otherwise the record at the key: found, its union (and
// its `undeclared` facts where `lookup.room`) ORed into `declared` and no mesh file parsed; not
// found, `build_scene_facts`, the record written, and its union taken the same way. Either way
// R263's records are read as `read_declarations` reads them: a handed recipe's, and a listed
// file's by its identity now, so a record the load wrote after this one was is never missed.
SceneFactsReads read_declarations_with_facts(const Vector<MeshFileToRead>& files,
                                             const ReflectRecords& records,
                                             MeshDeclarations declared, bool through, bool blades,
                                             const SceneFactsLookup& lookup);

// **The load's half** (`load_scene`, for a scene whose generators hand meshes with their tiles):
// the record of `desc` under `ddc` (empty: none), its `undeclared` facts into
// `data.undeclared_facts` and its path into `data.facts_record`, so the GPU scene makes the
// pipelines a tile needed in the session before (`GpuScene::create`) and records what a tile brings
// undeclared in this one. Runs on the load's thread while the early compile's worker may be
// writing the same record, so it reads each mesh file's identity for the key (an owed cost on a
// scene of many glTF files) and the record if it is there, and never builds one: with none yet,
// the path is kept for the worker's record and `undeclared_facts` is zero. False with no key.
bool read_undeclared_facts(const SceneDesc& desc, const std::string& ddc, SceneData& data);
// R411: where the early compile's worker formed the key, the host hands its answer over instead
// (`hand_early_facts`, early_pipelines.h), and the load's thread reads no identity.

}  // namespace engine::renderer

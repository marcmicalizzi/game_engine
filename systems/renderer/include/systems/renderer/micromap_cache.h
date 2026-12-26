#pragma once

// **The opacity micromaps' bake as a derived node, stored by what it is made of** (roadmap R207,
// R208; docs/subsystems/renderer.md, "The bake is read back"). A scene read whole bakes a micromap
// for every alpha-tested triangle at load (`GpuScene::bake_micromaps`, gfx/opacity_micromap.h):
// about 7 s on the forest staging. R207 stored the whole scene's bake under one key; R208 stores it
// **a part at a time** — a part is one mesh of the scene with its masked clusters — because in a
// streamed world what a load holds follows where it starts, and a key over the whole held set
// baked the whole scene again at every new starting place.
//
// **What a part is keyed by** (`micromap_part_key`): the *generation* — `k_micromap_cache_version`,
// the device as the driver states it (vendor, device, driver version, `pipelineCacheUUID`; the
// bake's bytes are one device's answer, opacity_micromap.h says why) and the bake shader's SPIR-V
// hash — then the level cap the bake used, the texel target, and per masked cluster of the part in
// order: its index within the part, its triangle count, its material as the bake reads it
// (`micromap_material_digest`: the texture's content and the sampler's description in place of
// slot numbers) and its triangles' UV words digested on the device
// (`gfx::micromap_item_digests`). Nothing about the load — which slot, which place in the list,
// which other meshes — is in it, so a part is found by any load that holds the same mesh.
//
// **Where they are kept**: `<ddc>/micromaps/<generation>/<pack>.omp`. A *pack* is what one load
// stored: the parts that load had to bake, in one file, their entries deduplicated across the pack
// as the bake deduplicated them (most sharing is between meshes: a forest's trees cut their cards
// from the same atlas regions, so a file a part would store those entries again per mesh, and open
// a file per mesh at every load). A load reads the header of every pack of its generation, reads
// **of those packs only the parts it holds** (R211: their indices, the entries those name and
// those entries' states), bakes the rest in one dispatch, stores them as a new pack, and builds
// one micromap from all of it (`assemble_micromaps`), entries shared by their exact bytes. A load
// with no store shares its bake's entries by the same rule before it builds them
// (`share_micromap_sections`, R212), so the micromap a load holds does not depend on whether it
// had a derived-data root.
//
// **A stored pack is never trusted without its keys**: its header records its generation and each
// part's key, and a content hash over itself, checked when it is read. The sections are hashed **a
// part and an entry at a time** (R211), so that a load can check what it read without reading the
// rest: every entry has the hash of its states, and every part, in the header, the hash of what its
// triangles name (`MicromapPackPart::content`: special indices and entries' hashes in order, never
// an entry's number, so a part's content is the same words in whatever pack holds it). Every index
// and triangle record read is held to the pack's own counts before anything is copied or uploaded,
// and a stored part is used only when its triangle count is the scene part's (a 64-bit key that
// collides over other content is a miss, never a read past the part). A pack that fails is not used
// and its parts are baked; it is removed at that load's store only when its bytes were read and
// refused for what they say (a pack that did not open or was replaced under the read is left), and
// never when this load stored it. Damage in a part no load asks for is found by the load that does.
//
// **A pack of the layout before is read as it was** (R211), so that nothing is baked again: R208's
// packs (`<pack>.omm`, `k_micromap_layout_whole`) hold the same bakes under the same keys, with one
// hash over the whole file. One that holds a part of the scene is read whole and checked whole, and
// then only the scene's parts of it are kept. What this binary writes is the new layout, under an
// extension of its own: a binary of the older layout lists `.omm` files alone, so it never refuses,
// and never removes as damaged, a pack it cannot read. A later layout takes another extension for
// the same reason.
//
// **What bounds the folder** (`prune_micromap_store`, at every store): the generations kept are the
// current one and the most recently used other (`k_micromap_generations_kept`: a driver rolled
// back, or a second card), by a `used` file each keyed load rewrites; every other generation's
// packs are removed. R207's whole-scene files are removed. Within a generation the bytes grow with
// the distinct parts the machine has loaded under it, as `<ddc>/clusters` grows with the meshes
// built. A temporary file a store that died left behind, in the current generation, the kept other
// or the root, is removed by the next store once it is a minute old (a younger one may be another
// process's store under way).
//
// **Packs that pile up are merged** (R211): the load that stores one more than
// `k_micromap_packs_max` merges the smallest of them (`plan_micromap_merge`,
// `merge_micromap_packs`) after its own micromap is built and before its first frame, so a scene
// whose parts lie in many packs reads one. A merge writes the merged pack beside the others and
// renames it in, as every store does, and **removes nothing**: the packs it took are then
// superseded — every part of theirs is in a pack before them in the store's order — and a later
// load reads their headers and no more. No load deletes them, because none can know that another
// process, which listed the folder before the merge, will not open one yet. A person can, who knows
// that nothing is loading: `remove_superseded_micromaps` (R432), which
// `engine-content micromaps prune` runs and nothing else calls.

#include <core/base/types.h>
#include <core/containers/hash_map.h>
#include <core/containers/vector.h>
#include <domain/gfx/opacity_micromap.h>
#include <domain/gfx/visibility_resolve.h>

#include <span>
#include <string>
#include <string_view>

namespace engine::renderer {

// Bumped when a bake stored before would be wrong: what the key covers, or the bake's rule (the
// shader's bytes are in the generation already, so a change to the shader alone does not need it).
// The bake's host-side rules — `gfx::bake_opacity_micromaps`' sort, dedup, special indices — are
// **not** in the key: a change there bumps this, and every scene bakes again. 2: R208's packs of
// parts. A file layout that can still be read is not a reason: it has a number of its own, below.
inline constexpr u32 k_micromap_cache_version = 2;
inline constexpr u32 k_micromap_file_magic = 0x4d4d4f45u;  // "EOMM", little-endian
// The word after the magic: how the pack is laid out. The older is R208's, one content hash over
// the whole file (its number was the cache version's, 2), read and never written; the other is
// R211's, hashed a part and an entry at a time.
inline constexpr u32 k_micromap_layout_whole = 2;
inline constexpr u32 k_micromap_layout_parts = 3;
// The generations a store keeps: the current one and the most recently used other.
inline constexpr u32 k_micromap_generations_kept = 2;
// A temporary file younger than this may be another process's store under way.
inline constexpr i64 k_micromap_temp_age_ms = 60'000;
// A publish whose rename is refused (a reader holding the pack there without sharing its
// deletion) tries this many times in all, this far apart, unless the pack there is its own (F30).
inline constexpr u32 k_micromap_publish_tries = 6;
inline constexpr u32 k_micromap_publish_wait_ms = 50;
// The packs that are not superseded a generation may hold before the load that stores another
// merges the smallest (R211). A choice, not a measurement, as the two below are.
inline constexpr u32 k_micromap_packs_max = 16;
// The most bytes of packs one merge takes, and so what it holds in memory: at most this read, at
// most this written, and the assembly's tables between. A pack larger than this is never merged.
inline constexpr u64 k_micromap_merge_bytes = u64{32} << 20;
// The fewest packs a merge takes. Where most packs are too large to merge, the count stays over the
// most, and without this every storing load would write the last merged pack again with one more in
// it.
inline constexpr u32 k_micromap_merge_least = 8;
// Two ranges of a pack this near each other are read as one: a read of its own costs more than the
// bytes between.
inline constexpr u64 k_micromap_read_gap = u64{64} << 10;
// The bytes of one part's record in a pack's header: key, triangle count, the wanted histogram,
// then (R211) the entries it is the first in the pack to name, their states' bytes, its content.
inline constexpr u32 k_micromap_part_record_bytes =
    8 + 4 + 4 * (gfx::k_micromap_max_level + 1) + 4 + 8 + 8;
// The same in the layout before: the key, the count and the histogram.
inline constexpr u32 k_micromap_whole_part_record_bytes =
    8 + 4 + 4 * (gfx::k_micromap_max_level + 1);
// The bytes of one entry's tables in a pack: its triangle record and its states' hash.
inline constexpr u32 k_micromap_entry_table_bytes = gfx::k_micromap_triangle_bytes + 8;
// A pack's header before its part records: the prefix (magic, version, generation, content hash,
// the header's length) and the counts (parts, triangles, entries, data bytes).
inline constexpr u32 k_micromap_pack_fixed_bytes = 28 + 20;

// The device, the bake shader and the version: what makes one machine's stored bakes its own.
u64 micromap_generation(const u8 device[28], u64 shader) noexcept;
// "<ddc_root>/micromaps/<generation as 16 lower-case hex digits>".
std::string micromap_generation_dir(std::string_view ddc_root, u64 generation);

// One masked material as the bake reads it: the record's words with every texture and sampler
// slot replaced by what is in it — the albedo texture's content identity (its `.tex` build key or
// its encoded bytes' hash, its form, the level it was uploaded from) and the sampler's packed
// description — so two loads that put the same texture in another slot key alike, and another
// texture in the same slot keys apart.
struct MicromapMaterialWords {
  gfx::ResolveMaterial record;
  u64 albedo_identity = 0;   // 0: no albedo texture
  u64 sampler_identity = 0;  // 0: the albedo is not sampled
};
u64 micromap_material_digest(const MicromapMaterialWords& material) noexcept;

// What a part is keyed by (the header's comment says why each is there). Per masked cluster of
// the part, in the part's order: its index within the part, its triangle count, its material's
// digest and its UV words' digest.
struct MicromapPartKeyInput {
  u64 generation = 0;
  u32 level_cap = 0;
  f32 target_texels = 0.0f;
  std::span<const u32> locals;
  std::span<const u32> triangle_counts;
  std::span<const u64> materials;
  std::span<const u64> digests;
};
u64 micromap_part_key(const MicromapPartKeyInput& in) noexcept;

// **Whether a scene's micromaps were baked or read back** (`GpuScene::micromap_cache`, the load
// summary's `load.micromaps`): `parts` the scene's masked parts, `read` and `baked` how many of
// them were read from a stored pack and how many baked, `packs_read` the packs they came from,
// `stored` whether this load wrote a pack (`stored_bytes`, `path`), `generation` the store's
// generation (0 when the scene's bake is not keyed: no derived-data root, below the floor, or a
// material whose texture's content is not known, said in `unkeyed`), `refused` why the first pack
// that was there was not used (`packs_refused` how many), `swept`, `pruned_packs` and
// `pruned_generations` what the store removed, `ms` the whole stage and `key_ms` its key's share.
// A load that baked with no store (R212) says what sharing its bake's entries by their bytes cost
// and found: `bake_entries` the entries the bake made (shared only by material index and UV
// words), the micromap's own being `MicromapStats::unique_entries`, and `share_hashed_bytes` the
// states it hashed to find them (each of the bake's entries once); both 0 on a keyed load.
//
// What the read cost (R211): `read_bytes` the bytes read of the packs' sections, over every cap
// tried; `whole_bytes` the lengths of the packs that hold a part of the scene, at every cap tried —
// what a read of whole packs would have read, so the two stand side by side in one load's report;
// `header_bytes` the headers of every pack listed; `held_bytes` the most the read's sections held
// in host memory at once (a pack of the older layout whole, while its parts are taken from it).
// `caps_from_headers` and `caps_from_tables` count the caps found over the budget with nothing
// baked: from the packs' headers alone, or from the indices and entry tables of the scene's parts
// (with no states read, but for a pack of the older layout, which is read whole to have them). And
// the folder: `superseded_packs` the listed packs whose every part another holds, of which the
// header alone is read, `merged_packs` how many this load merged into one of `merged_bytes`, in
// `merge_ms` (inside `ms`).
struct MicromapCacheReport {
  u32 parts = 0;
  u32 baked = 0;
  u32 read = 0;
  u32 packs = 0;
  u32 packs_read = 0;
  u32 packs_refused = 0;
  bool stored = false;
  u64 stored_bytes = 0;
  u64 read_bytes = 0;
  u64 generation = 0;
  u32 levels_dropped = 0;
  u32 swept = 0;
  u32 pruned_packs = 0;
  u32 pruned_generations = 0;
  f64 ms = 0.0;
  f64 key_ms = 0.0;
  u32 bake_entries = 0;
  u64 share_hashed_bytes = 0;
  u64 whole_bytes = 0;
  u64 header_bytes = 0;
  u64 held_bytes = 0;
  u32 caps_from_headers = 0;
  u32 caps_from_tables = 0;
  u32 superseded_packs = 0;
  u32 merged_packs = 0;
  u64 merged_bytes = 0;
  f64 merge_ms = 0.0;
  std::string path;
  std::string unkeyed;
  std::string refused;
  // `renderer.rt.micromap_capture` (a diagnostic for the tests, off by default): the micromap's
  // input as it was built, keyed or not — per masked triangle in the scene's order its index
  // (special or an entry), the entries' records and the states — so a case can compare two loads
  // triangle by triangle through each one's own index.
  Vector<i32> captured_indices;
  Vector<gfx::MicromapTriangle> captured_triangles;
  Vector<u32> captured_data;
};

// What `GpuScene::upload_materials` leaves for the bake: its parameters (the level cap, the budget
// and the texel target the settings resolved to, the store's floor), per masked cluster the part
// it belongs to and its index there, each material's digest (0 for one no masked cluster names),
// why there is no key, and the derived-data root the bake is stored under ("" stores nothing).
struct MicromapKeyState {
  u32 level = 0;
  u64 budget_bytes = 0;
  f32 texels = 0.0f;
  u64 store_min = 0;  // `renderer.rt.micromap_store_min`: masked triangles below which it bakes
  Vector<u32> parts;  // per masked cluster: {part, index within the part}
  Vector<u64> material_digests;
  std::string unkeyed;
  std::string root;
  MicromapCacheReport report;
};
// Fills `state.material_digests` and `state.root` from the scene's masked clusters (`list`:
// {cluster, material} pairs), its material table and what each bindless slot holds — `slots` a
// texture slot's content identity, `sampler_slots[i]` made from the description `sampler_keys[i]` —
// or says in `state.unkeyed` why the bake cannot be keyed (no root, or a slot whose content is not
// known).
void micromap_key_materials(MicromapKeyState& state, std::span<const u32> list,
                            std::span<const gfx::ResolveMaterial> table,
                            const HashMap<u32, u64>& slots, std::span<const u32> sampler_slots,
                            std::span<const u32> sampler_keys, std::string_view root);

// ---- a pack: the parts one load stored ------------------------------------------------------

struct MicromapPackPart {
  u64 key = 0;
  u32 triangle_count = 0;
  u32 wanted[gfx::k_micromap_max_level + 1] = {};
  // Written by the pack's writer from its sections, whatever a caller leaves here (R211). The
  // entries this part is the first in its pack to name, by their hashes, and their states' bytes:
  // summed over parts of one pack they never exceed what those parts assemble to, and over all of
  // its parts they are that, which is how a cap is found over the budget from headers alone. 0 from
  // a pack of the older layout, whose header does not say: a lower bound still.
  u32 own_entries = 0;
  u64 own_bytes = 0;
  // The hash of what the part's triangles name, in order: a special index, or an entry's
  // `micromap_entry_hash`. The same words whichever pack holds the part.
  u64 content = 0;
};
// An entry's states and level hashed: what the assembly proposes a sharing by, and what a pack
// stores beside each entry.
u64 micromap_entry_hash(const u32* states, u32 level) noexcept;
// A pack's sections as written or read: per part in order its triangles' indices (special or an
// entry of the pack), the pack's entries' triangle records and their states.
struct MicromapPackView {
  std::span<const MicromapPackPart> parts;
  std::span<const i32> indices;
  std::span<const gfx::MicromapTriangle> triangles;
  std::span<const u32> data;
};
// "<generation dir>/<hash of the parts' keys as 16 hex digits>.omp".
std::string micromap_pack_path(std::string_view ddc_root, u64 generation,
                               std::span<const MicromapPackPart> parts);
// The file's bytes before its sections: the prefix, the counts and the part records.
// Little-endian, every field written by itself (no struct is copied whole). The sections follow in
// this order: every part's indices, the entries' triangle records, the entries' hashes, the states.
std::string micromap_pack_header(u64 generation, const MicromapPackView& pack);
// Writes the header and the sections to a file of its own beside `path` and renames it over
// `path`, so a reader sees a whole file or none. A rename refused because `path` is held is a
// success when the pack there is this one (its generation, length and content hash), and is
// otherwise tried again `k_micromap_publish_tries` times in all (F30). False with the reason; a
// failed write leaves nothing, and neither does a success.
bool write_micromap_pack(const std::string& path, u64 generation, const MicromapPackView& pack,
                         std::string* error = nullptr);

// A pack's header as read: its parts and counts, or why it was refused (another magic, layout or
// generation, a header or a length its counts do not add up to). No section is read, so the header
// of a pack of the older layout is not yet held to its hash, which covers the sections too: the
// read of its parts does that, before any of them is used. `damaged` is set only when the bytes it
// read were refused for what they say; a pack that did not open or did not read is a miss for this
// load and is left alone (R208-L7: another process may be replacing it or a scanner holding it).
struct MicromapPackIndex {
  std::string path;
  u64 file_bytes = 0;
  u32 layout = 0;  // k_micromap_layout_parts or k_micromap_layout_whole
  u32 header_bytes = 0;
  u64 content_hash = 0;
  u32 triangle_count = 0;
  u32 entry_count = 0;
  u64 data_bytes = 0;
  Vector<MicromapPackPart> parts;
  std::string refused;
  bool damaged = false;
};
bool read_micromap_pack_index(const std::string& path, u64 generation, MicromapPackIndex& out);
// **Some of a pack's parts, read and checked** (R211), as a smaller pack: the parts asked for in
// the pack's order, and of its entries only those their triangles name, numbered again from 0 in
// the pack's order with their states laid out together. In two steps, so that a cap can be found
// over the budget before any states are read: the *tables* (the parts' indices, and the records and
// hashes of the entries they name) and then the *states*. `parts` names parts of `index` by
// number, ascending, each once. A pack of the older layout can only be checked whole: the first
// step reads all of it, refuses it for its content hash, an index or a record, and keeps the parts
// asked for with their states and the hashes the other layout stores; the second reads nothing.
//
// Checked: the header is the one `index` was read from, every index a special index or one of the
// pack's entries, every record a 4-state entry inside its states, every part's content its
// header's, every entry's states its hash's. False with the refusal and `out` empty; nothing is
// used from a pack that fails. `*damaged` is set as the index's is: true only when bytes were read
// and a check refused them for what they say, false when the file did not open, was replaced or
// changed length since its header was read, or a read failed.
struct MicromapPackData {
  Vector<MicromapPackPart> parts;
  Vector<u32> first_triangle;  // per part, its first index in `indices`
  Vector<i32> indices;
  Vector<gfx::MicromapTriangle> triangles;
  Vector<u32> data;
  // Between the two steps, per entry: its states' hash and their offset in the pack. Freed by the
  // second.
  Vector<u64> hashes;
  Vector<u32> stored_offsets;
  u64 read_bytes = 0;  // read of the pack's sections by both steps
  MicromapPackView view() const;
  // The states' bytes its entries take, read or not, and the sections' bytes in memory now.
  u64 states_bytes() const noexcept;
  u64 held_bytes() const noexcept;
};
bool read_micromap_part_tables(const MicromapPackIndex& index, std::span<const u32> parts,
                               MicromapPackData& out, std::string* refused,
                               bool* damaged = nullptr);
bool read_micromap_part_states(const MicromapPackIndex& index, MicromapPackData& out,
                               std::string* refused, bool* damaged = nullptr);
// Every part of it, both steps.
bool read_micromap_pack(const MicromapPackIndex& index, MicromapPackData& out, std::string* refused,
                        bool* damaged = nullptr);

// ---- one micromap from stored and baked parts ------------------------------------------------

// Where a run of the scene's masked triangles comes from: `count` of them from `first` of source
// `source`'s indices, and the run's histogram of the levels the texel target wanted.
struct MicromapRun {
  u32 source = 0;
  u32 first = 0;
  u32 count = 0;
  const u32* wanted = nullptr;  // k_micromap_max_level + 1 counts, or null
};
// **The assembly**: the runs in the scene's order, each triangle's entry shared with any earlier
// entry of the same level and the same states word for word (a 64-bit hash proposes, the words
// decide; `dedup_mismatches` counts proposals the words refused), entries numbered in the order
// the scene first names them — so the micromap is a function of the triangles' states alone, the
// same whether its parts were baked by this load or read. `entry_source`/`entry_index` say where
// each entry's states are; `stats` the scene's measures (the micro-triangles counted from the
// states; `micro_unknown_filter` is the bake's alone and stays 0 here), and `total_bytes` the
// figure the budget is held to (states, indices and records, as the bake's). False, with nothing
// assembled, when a run names a source there is not or reaches past its source's indices (R208-M2:
// the caller matches a stored part's triangle count to the scene's before it makes a run, and this
// is the bound that holds whatever a key says).
struct MicromapAssembly {
  Vector<i32> indices;
  Vector<gfx::MicromapTriangle> triangles;
  Vector<u32> entry_source;
  Vector<u32> entry_index;
  gfx::MicromapStats stats;
  u64 total_bytes = 0;
};
bool assemble_micromaps(std::span<const MicromapPackView> sources,
                        std::span<const MicromapRun> runs, MicromapAssembly& out);
// The runs as a pack's sections (`out`'s indices, records and states; the parts are the caller's
// to name): the assembly, its states laid out together. What a store writes and a merge does.
bool compact_micromaps(std::span<const MicromapPackView> sources, std::span<const MicromapRun> runs,
                       MicromapPackData& out);
// **The budget's rule**, the one place it is said: a micromap whose states, indices and records are
// `total` bytes is tried again a level down. No budget (0) and the last level (0) are never over.
constexpr bool micromap_over_budget(u64 total, u64 budget, u32 cap) noexcept {
  return budget != 0 && total > budget && cap > 0;
}
// Builds the scene's micromap from an assembly: the per-cluster table of `items` (the bake's own
// layout), the indices, the records and the states copied from the sources into the build's input.
bool restore_assembled_micromaps(const gfx::Device& device, u32 cluster_count,
                                 std::span<const u32> items, std::span<const u32> triangle_counts,
                                 std::span<const MicromapPackView> sources,
                                 const MicromapAssembly& assembly, gfx::OpacityMicromapSet& out,
                                 std::string* error);

// **A bake with no store, shared by its bytes** (R212). The bake shares an entry only between
// triangles of one material index and the same UV words; on streamed-forest, whose far tiles hold
// the same trees' cards under other material indices, its own entries held 92.9 MB resident where
// the same states shared by their bytes hold 5.8 MB. So a load that bakes without a derived-data
// root runs the bake's sections through the assembly a keyed load builds from — one source, one run
// of every masked triangle in the bake's order — and builds that: the micromap is the keyed load's,
// a function of the triangles' states alone, and the picture the same bytes (each triangle's states
// are the bake's; only which entry holds them changes). One pass in the triangles' order on one
// thread, so it depends on no thread count and no completion order.
//
// `source` is the bake's sections as the assembly's one source (spans into `sections`, valid as
// long as they are: the sink's call). The assembly's measures are the states'; what the states
// cannot say is the bake's and carried over — the texel target's histogram, `micro_unknown_filter`,
// the cap and how far the budget lowered it, `bake_ms` — and `dedup_mismatches` is the bake's and
// the sharing's together. `bake_entries` is the bake's own entry count, `hashed_bytes` the states
// the sharing hashed (each of the bake's entries that a triangle names, once; an entry that finds
// an earlier one with its hash is compared once more, so at most as many bytes again are read).
// False, with nothing assembled, when the bake's indices name an entry it does not hold.
struct MicromapShared {
  MicromapPackView source;
  MicromapAssembly assembly;
  u32 bake_entries = 0;
  u64 hashed_bytes = 0;
};
bool share_micromap_sections(const gfx::MicromapSections& sections, MicromapShared& out);

// ---- a generation's packs (R211) ----------------------------------------------------------------

// The packs of one generation by their headers, in **the store's order**: the most parts first,
// then the newer layout (which is read by its parts), then by path. `parts` is each part key's pack
// and place (pack << 32 | part), the first pack in that order that names it. `superseded` marks a
// pack every part of which is in packs before it: no load reads more of it than its header. Which
// of two packs that hold a part is read moves no byte of a micromap: the key names everything the
// bake read, so the two hold the same states.
struct MicromapStore {
  u64 generation = 0;
  Vector<MicromapPackIndex> packs;
  HashMap<u64, u64> parts;
  Vector<u8> superseded;  // per pack
  Vector<u8> refused;     // per pack: a read of it failed in this load
};
// Lists the generation's folder and reads every header, no section. A pack refused is counted in
// `report` and, when its bytes were what was refused, named in `damaged` for the next store.
void open_micromap_store(std::string_view ddc_root, u64 generation, MicromapStore& out,
                         MicromapCacheReport& report, Vector<std::string>& damaged);

// What a load wants of the store at one cap: its parts' keys and triangle counts, in its order.
struct MicromapWant {
  u64 key = 0;
  u32 triangles = 0;
};
inline constexpr u32 k_micromap_not_stored = 0xffffffffu;
// What it got: per want the pack of `packs` that holds it and its place there, or
// `k_micromap_not_stored` (bake it). `packs` hold the wanted parts and nothing else.
struct MicromapStoreRead {
  Vector<MicromapPackData> packs;
  Vector<u32> source;
  Vector<u32> part;
  bool over_budget = false;
};
// **The parts a load wants, and whether their cap can stand** (R211). `budget` is the bytes the
// whole scene's micromap may take, 0 when the cap stands whatever it takes. Before any states are
// read the wants found are held to it twice, each time by a figure the assembly can only exceed:
// the scene's indices and the most any one pack's headers say its wanted parts assemble to; then,
// from the tables, every distinct entry by its hash. Over by either, `over_budget` is set and
// nothing is held: the assembly would have been over too, so the cap a load lands on is the one it
// landed on when it read the states to find out. (A pack of the older layout says less in its
// header and has its states read with its tables; the figures stay lower bounds.) A figure within
// the budget proves nothing (parts not stored, a hash two entries share), and the assembly still
// decides.
void read_micromap_store(MicromapStore& store, std::span<const MicromapWant> wants, u64 budget,
                         MicromapStoreRead& out, MicromapCacheReport& report,
                         Vector<std::string>& damaged);

// **When packs are merged**: past `k_micromap_packs_max` packs that are not superseded, the
// smallest by file, taken while they are at most `k_micromap_merge_bytes` together. Empty when
// there are not so many, or fewer than `k_micromap_merge_least` fit. Whichever scenes stored them:
// a load reads parts, not packs.
void plan_micromap_merge(const MicromapStore& store, Vector<u32>& out);
struct MicromapMergeReport {
  u32 packs = 0;      // the packs merged
  u64 bytes = 0;      // the merged pack's file
  std::string path;
  std::string error;  // why nothing was merged, or why the first pack passed over was
};
// Reads `packs` whole, writes every distinct part of theirs as one pack and publishes it as any
// store does (a file of its own beside, then a rename). It removes nothing: the packs it took
// are superseded from then on. A pack that does not read is passed over, so that one damaged pack
// does not stop every merge after it. Two processes that merge the same packs write the same bytes
// under the same name. False, with nothing written, when fewer than two read or a part's content
// came out other than its source's.
bool merge_micromap_packs(std::string_view ddc_root, const MicromapStore& store,
                          std::span<const u32> packs, MicromapMergeReport& out);

// ---- the folder ---------------------------------------------------------------------------------

// What a store removed: temporary files a store that died left (`swept`: a minute old, in the
// current generation, the kept other and at the root, where R207's stores named theirs), packs that
// failed their read (`damaged`, given), every pack of a generation past the kept ones and R207's
// whole-scene files (`packs`), and the generations' folders emptied (`generations`: removed only
// when empty, never recursively, so a file another process put there after the listing stays).
struct MicromapPruneReport {
  u32 swept = 0;
  u32 packs = 0;
  u32 generations = 0;
};
void prune_micromap_store(std::string_view ddc_root, u64 generation,
                          std::span<const std::string> damaged, i64 now_unix_ms,
                          MicromapPruneReport& out);
// Rewrites `<generation dir>/used`, which the pruning orders generations by.
void touch_micromap_generation(std::string_view ddc_root, u64 generation);

// **The packs a merge left behind, removed by hand** (R432; docs/subsystems/renderer.md,
// "Superseded packs are removed by hand"). Not the pruning above, which every storing load runs and
// which goes by generations: this takes, in every generation's folder under `<ddc_root>/micromaps`,
// the packs `open_micromap_store` marks `superseded`, and no other file. No generation is the
// current one here (naming it takes the device and the shader), so each is judged by its own packs
// alone, and `used` is neither read nor written: which generations a store keeps does not move.
//
// The mark is made from headers, and a header can be sound over spoiled sections. So before a
// superseded pack goes, **every pack that holds one of its parts for the loads is read whole and
// checked**, once each and one in memory at a time; when one does not read, the superseded pack may
// be the only good copy, and both are left and named. Nothing goes by a file's time.
//
// No link is followed out of the root. The store's folder being one is refused, a generation's is
// left, and so is a pack's own file: its header is read, as every load reads it, but it holds
// nothing for a pack under this root, and it is not removed.
//
// The packs that stay keep their order and every part keeps its pack (a superseded pack is by
// definition the first holder of none), so a load after it finds what a load before it found.
struct MicromapPackNote {
  std::string pack;  // "<generation>/<file>", under the store's own folder
  u64 bytes = 0;     // the file's length, 0 when it was not read
  std::string why;   // why it was left; empty for a pack removed
};
struct MicromapSupersededReport {
  u32 generations = 0;               // the generations' folders looked in
  u32 kept = 0;                      // packs neither in `removed` nor in `left`: none superseded
  Vector<MicromapPackNote> removed;  // superseded and removed; with `dry_run`, what would be
  // Left as they were found, each with its reason: a pack that does not read; a superseded one
  // whose parts' other holder does not read or is a link, that is a link itself or that was not
  // removed; and a generation's folder that is a link or does not list.
  Vector<MicromapPackNote> left;
  u64 bytes = 0;   // of the packs in `removed`
  u32 failed = 0;  // of `left`, the superseded packs whose removal the system refused
};
// With `dry_run` nothing is written or removed. A root with no store in it is a report of zeros.
// False with the reason, and nothing touched, when `ddc_root` is no directory or its `micromaps` is
// a link or no directory.
bool remove_superseded_micromaps(std::string_view ddc_root, bool dry_run,
                                 MicromapSupersededReport& out, std::string* error = nullptr);

}  // namespace engine::renderer

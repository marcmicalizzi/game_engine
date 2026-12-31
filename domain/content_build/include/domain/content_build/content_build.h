#pragma once

// The content build as a library (docs/plan/07-content-pipeline.md §7.3,
// docs/subsystems/content_build.md): import a glTF or GLB file, validate it against §7.4's rules,
// repair its UV-degenerate islands, optionally repack its atlas, weld it, build one cluster LOD DAG
// per primitive on the job system's performance pool, merge them in primitive order, lay them out
// in streaming pages, and write the `.clusters` container with its materials, its images and the
// source's identity; and the same over a manifest of meshes, one job per mesh, skipping an entry
// whose output already records this source and these options.
//
// **Why it is a module and not two copies.** It used to be `apps/engine_content/main.cpp`, which
// was fine while one program ran it. engine-host's `content.build` (docs/subsystems/protocol.md)
// runs the same build in-process, and a build that two hosts run from two copies would not stay
// one build: the bytes a container holds, its cache key and its skip rule are all things the two
// must agree on byte for byte, which is exactly what `domain/geometry`'s cache rules exist to
// guarantee between engine-content and engine-view. It cannot live in `domain/geometry` or
// `domain/assets` themselves: the build calls `domain/atlas`, which depends on both, so the
// orchestration sits one step above all three, which is here. Everything a command line prints
// — the usage, the stderr lines, the order of a JSON line's keys — stays in engine-content; what
// both hosts need, the build and what it reports, is here.
//
// **The bytes do not depend on the thread count or the toolchain** (docs/subsystems/geometry.md,
// "The same bytes from every toolchain"): the per-primitive DAGs merge in primitive index order,
// never completion order, and a manifest's results are kept per entry and read in manifest order.

#include <core/base/types.h>
#include <core/containers/hash_map.h>
#include <core/containers/vector.h>
#include <core/jobs/job_system.h>
#include <core/json/json_value.h>
#include <domain/atlas/repack.h>
#include <domain/content_build/class_reads.h>
#include <domain/geometry/cluster_file.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/geometry/cluster_pages.h>
#include <domain/geometry/part_borders.h>
#include <domain/geometry/uv_repair.h>
#include <domain/geometry/zero_area_repair.h>
#include <domain/texture/texture_build.h>
#include <domain/texture/texture_file.h>
#include <foundation/content_class/content_class.h>

#include <span>
#include <string>
#include <string_view>

namespace engine::materials {
struct Pack;
}

namespace engine::content_build {

class ImageIdentities;

// ---- what a build is asked for -----------------------------------------------------------------

// The per-mesh knobs, which are also what the cache key is taken over, so that the key and the
// build agree by construction.
struct MeshOptions {
  u32 max_triangles = geometry::ClusterLodOptions{}.max_triangles;
  u32 max_vertices = geometry::ClusterLodOptions{}.max_vertices;
  // The streaming page target (docs/plan/04-renderer.md §4.3 step 3); 0 writes a container with
  // no page table. It is in the cache key because laying a mesh out in pages renumbers its
  // clusters, so two targets are two different containers.
  u32 page_bytes = geometry::ClusterPagesOptions{}.page_bytes;
  bool weld = true;
  // What the LOD simplifier is given beyond the positions (docs/subsystems/geometry.md, "What
  // the simplifier is given, and why"). They are options rather than fixed because the seam rule
  // is the difference between a mesh whose coarse levels paint the right part of the atlas and
  // one whose coarse levels do not, and the only honest way to say what it costs is to build both
  // containers and compare them — which is an option, not a rebuild.
  f32 normal_weight = geometry::ClusterLodOptions{}.normal_weight;
  f32 uv_weight = geometry::ClusterLodOptions{}.uv_weight;
  geometry::SeamRule uv_seams = geometry::ClusterLodOptions{}.uv_seams;
  geometry::SeamRule normal_seams = geometry::ClusterLodOptions{}.normal_seams;
  // `build --no-loose-islands`: the LOD builder before the loose-island rule (geometry.md, "Loose
  // islands: removed whole, the rest grown"), so what the rule does to an asset is a pair of
  // builds. On by default, as every import is (`geometry::imported_lod_options`), and in the key
  // (`geometry::cluster_cache_key`); a manifest never sets it off.
  bool loose_islands = true;
  // `build --part-borders`: the import with the borders its parts share held (G346; geometry.md,
  // "Part borders: locked where two parts meet"). Off by default, as every import is
  // (`geometry::k_import_part_borders`), and in the key only when it is on; a manifest cannot ask
  // for it. A generated mesh does not read it: a generator hands its own locks over.
  bool part_borders = geometry::k_import_part_borders;
  // `build --bound-closed-parts`: the import with its closed parts held to their groups' boxes
  // where the loose-island rule grows them (G351; geometry.md, "A closed part stays inside its
  // group's box"). Off by default, as every import is (`geometry::k_import_bound_closed_parts`),
  // and in the key only when it is on and `loose_islands` is; a manifest cannot ask for it. A
  // generated mesh does not read it.
  bool bound_closed_parts = geometry::k_import_bound_closed_parts;
  // `build --no-hold-borders`: build a glTF whose nodes ask for held borders (G348;
  // content_build.md, "Held borders") as if none did, so what holding them costs an asset is a
  // pair of builds. On by default, which changes nothing for a file that does not ask; off moves
  // the key (`build_key_of`). A generated mesh does not read it.
  bool hold_borders = true;
  // `build --generator-loose-islands`: **a measurement, and nothing that ships sets it.** A
  // generated mesh's decimated levels are built without the rule (geometry.md, "Generators: what
  // each would gain"); this builds them with it, under another key, so what the rule would do to
  // a generator is a pair of command lines before the generator takes it.
  bool generator_loose_islands = false;
  // `build --no-morph`: drop the source's morph targets before anything else sees them, so the
  // container is the one the same file would give with no channels — welded without the deltas in
  // the key, simplified without `morph_seams`, and with the seven morph sections empty. It exists
  // to answer "what does the morph stream cost this asset?" as a pair of builds, the way the seam
  // rules do; the recorded build key says it (see `build_key_of`), so a container built without
  // channels is never mistaken for the answer to a build that wanted them.
  bool morph = true;
  // `--atlas repack`: re-chart the mesh and rebake its textures before the weld
  // (docs/subsystems/atlas.md). `keep` is the source's atlas as it is, and the default until E10's
  // numbers say otherwise (docs/experiments/e10-generated-props.md, "Repack").
  bool repack = false;
  atlas::RepackOptions atlas;
  // The material pack a generated mesh's parts fall back to (docs/subsystems/materials.md): set by
  // the host, never by a manifest, and read only for a generated mesh, whose key it moves through
  // `assets::generated_mesh_build_key`. Null is no pack.
  const materials::Pack* materials = nullptr;
  // The categories a source's sidecar is read against (C62; docs/content-classes.md, "Where a class
  // is declared, and by whom"): the engine's three and a game's, from the categories file a
  // manifest names (`read_manifest`). Set by the host, never by an entry; null is the engine's
  // three alone, so a sidecar naming a game's category is refused. Not in the key itself: a class
  // is, by name (`read_source_classes`).
  const content_class::Categories* categories = nullptr;
};

// **The pack a host hands a generated mesh** (docs/subsystems/materials.md; T78): the repository's,
// `<repo>/content/materials` above `executable_dir` (`materials::default_pack_dir`), or null when
// there is none. Every host that builds a mesh or a manifest calls `attach_repository_pack`, so
// `engine-content build` and `build-all` and engine-host's `content.build` build a generated mesh
// with the same pack and the same key; until T78 this lived in engine-content alone and the
// protocol's build gave a palm none.
const materials::Pack* repository_pack(std::string_view executable_dir);
// `options.materials = repository_pack(executable_dir)` for a source that names a mesh generator
// (`assets::mesh_generator_of`), and nothing for any other — the pack is not even looked for — so a
// glTF's key and bytes never depend on a pack.
void attach_repository_pack(std::string_view source, std::string_view executable_dir,
                            MeshOptions& options);
// The pack a container already built is read with, by a command that is given the file alone
// (`engine-content info`, engine-host's `content` checks): the repository's when the container
// records a pack's image (`materials::is_pack_image`), else null, and then none is looked for.
const materials::Pack* pack_of_container(const geometry::ClusterFileData& data,
                                         std::string_view executable_dir);
// Image `image` of a container as a file: a pack's under `pack`'s root, any other beside the
// source the container records. Empty for an image that names none.
std::string container_image_file(const geometry::ClusterFileData& data, u32 image,
                                 const materials::Pack* pack);
// Whether image `image` of a container is a material pack's that no file answers here: no pack was
// found (`pack` null), its name leaves the pack's root, or the root holds no such file. A command
// that reads a container alone looks in the repository's pack and no other, so one built with
// another folder's says how many it could not find beside the sizes it could not take.
bool unresolved_pack_image(const geometry::ClusterFileData& data, u32 image,
                           const materials::Pack* pack);

// Every key a build records: `geometry::cluster_cache_key` over the source hash and the options,
// then moved by the three steps outside the geometry — `--no-morph`, `--no-hold-borders` and
// `--atlas repack` — each only when it is asked for, so that a container built before any of them
// existed is still the answer to the question it answered.
u64 build_key_of(u64 source_hash, const MeshOptions& options) noexcept;
geometry::ClusterLodOptions lod_options_of(const MeshOptions& options);
// The same for an **imported** mesh: with the loose-island rule as `options.loose_islands` has it
// (on unless `--no-loose-islands`), the borders its parts share held as `options.part_borders` has
// it (off unless `--part-borders`) and its closed parts bounded as `options.bound_closed_parts` has
// it (off unless `--bound-closed-parts`). `lod_options_of` leaves all three off, which is what a
// generated mesh is built and keyed with on every route (geometry.md, "Generators: what each would
// gain"); `build_key_of` and the import's build use this one.
geometry::ClusterLodOptions import_lod_options_of(const MeshOptions& options);
// **The share each alpha-tested primitive's mask keeps** (`ClusterLodOptions::mask_cover`;
// geometry.md, "Coverage errors for an imported alpha-tested part"): one entry a primitive of
// `mesh`, 0 for a primitive whose material is not `k_alpha_mask`. The base colour image is decoded
// once a material (its bytes, or its file under `image_dir`) and asked through the primitive's own
// UVs (`geometry::measure_mask_cover`); an image that cannot be read, or a transform with a
// rotation, counts the factor alone or the whole image's share. Every host that imports a mesh
// calls this at the same point, after the weld, because they build the same container under the
// same key.
void measure_mask_covers(const assets::MeshData& mesh, std::string_view image_dir,
                         Vector<f32>& out);
// The cluster format's own limits: 4..256 triangles and 1..255 vertices a cluster.
bool options_in_range(const MeshOptions& options);

// The spellings the command line and the manifest share: "none", "protect", "lock"; "keep",
// "repack"; "convert", "resample". False, with `out` untouched, for anything else.
bool read_seam_rule(std::string_view text, geometry::SeamRule& out);
bool read_atlas_mode(std::string_view text, bool& repack);
bool read_normal_map_mode(std::string_view text, atlas::NormalMapMode& out);

// ---- what a build can say about its input (docs/plan/07-content-pipeline.md §7.4) --------------
//
// Rules carry a stable id so that a diagnostic is machine-readable, which is what §7.3 asks of a
// build failure: an asset, a rule, a severity, and a sentence. An error stops the build at the
// first one; a warning is reported, and `strict` turns it into an error.

inline constexpr const char* k_rule_empty_primitive = "geometry.empty_primitive";
inline constexpr const char* k_rule_index_range = "geometry.index_range";
inline constexpr const char* k_rule_nan_position = "geometry.nan_position";
inline constexpr const char* k_rule_degenerate = "geometry.degenerate_triangle";
inline constexpr const char* k_rule_cluster_budget = "geometry.cluster_budget";
inline constexpr const char* k_rule_uv_range = "geometry.uv_range";
inline constexpr const char* k_rule_missing_image = "material.missing_image";
// Not a warning: a **repair**. The build fixes the fault itself, mechanically and the same way
// every time, and says so with the counts (docs/subsystems/geometry.md, "UV-degenerate triangles:
// the repair"). An asset that needed it is still one the pipeline can take unattended, which is
// the difference between this and a warning.
inline constexpr const char* k_rule_uv_degenerate = "geometry.uv_degenerate";
// The other repair, of the same kind: a triangle with three distinct corners whose positions span
// no area is dropped before the UV repair (docs/subsystems/geometry.md, "Zero-area triangles: the
// repair"). It used to be refused as `geometry.degenerate_triangle`, which now names only what
// the repair does not cover: a repeated index, or a primitive with no area left at all.
inline constexpr const char* k_rule_zero_area = "geometry.zero_area";
// The atlas step's failure (xatlas refused the mesh, or a rebaked image could not be encoded). A
// material it merely could not repack is not one: it keeps its own atlas and the report says why.
inline constexpr const char* k_rule_atlas_repack = "atlas.repack";
// A sidecar that cannot be read (C62): not JSON, a key given twice, a `content_classes` of the
// wrong shape or type, or a category neither the engine nor the game defines. **It refuses the
// source**, naming the sidecar and why: a class that cannot be read is never `none`.
inline constexpr const char* k_rule_content_class = "content.class";

// The visibility buffer packs `cluster << 8 | triangle` into 32 bits (AGENTS.md, ADR-0005), so a
// container with more clusters than this cannot be drawn whatever else is right about it.
inline constexpr u64 k_max_clusters = 1ull << 24;

struct Diagnostic {
  const char* rule = "";
  std::string message;
};

// ---- building one mesh -------------------------------------------------------------------------

// One image a mesh's materials sample, as the texture step needs it: which image, the options its
// slots ask for (`texture::options_for_roles`, packed), and where its bytes are — carried in the
// container, or in a file beside the source.
struct TextureSource {
  u32 image = 0;
  u32 options = 0;
  std::string file;  // the image file, resolved against the source's directory; empty if embedded
  Vector<u8> bytes;  // the embedded bytes; empty when `file` names them
  // Bytes the caller holds and outlives the step with — a loaded mesh's embedded image — read in
  // place of `bytes` when both `bytes` and `file` are empty, so a load builds without a copy.
  std::span<const u8> view;
  // Nonzero: `hash_bytes` over exactly the bytes above, which the caller already took (the
  // renderer's load, image_identities.h), so the step does not hash them again. Zero: the step
  // hashes them, as it always did.
  u64 source_hash = 0;
};

// The images of a container's records that have a texture to build, in image order. `dir` is what
// a path in the container is relative to: the source mesh's directory. `pack` is where an image
// recorded as a pack's stands (`materials::image_file`); null for a mesh with no pack.
void collect_texture_sources(const geometry::ClusterFileData& data, std::string_view dir,
                             const materials::Pack* pack, Vector<TextureSource>& out);

struct BuildResult {
  std::string path;
  bool cached = false;
  u64 source_hash = 0;
  u64 build_key = 0;
  u32 clusters = 0;
  u32 leaf_clusters = 0;
  u32 triangles = 0;
  u32 lod_levels = 0;
  u32 vertices = 0;
  u32 pages = 0;
  u32 page_bytes = 0;   // the target the layout was given, 0 when there is no page table
  f64 page_fill = 0.0;  // mean page bytes over the target
  u32 materials = 0;
  u32 images = 0;
  u32 embedded_images = 0;      // of those, how many the container carries the bytes of
  u32 deduplicated_images = 0;  // slots served by an earlier image's identical bytes
  u64 image_bytes = 0;          // what the distinct embedded images take in the container
  // Where the canonical vertex ids came from: "authored" when the source carried `_CANONICAL_ID`,
  // "position_weld" when the build derived them, "none" for a container with none.
  const char* vertex_id_source = "none";
  u64 bytes = 0;
  u64 hash = 0;
  f64 build_ms = 0.0;
  Vector<Diagnostic> warnings;
  // What the two repairs did, in the order they run; all zero when they had nothing to do.
  geometry::ZeroAreaRepairReport zero_area_repair;
  geometry::UvRepairReport uv_repair;
  // What the loose-island rule did, and the groups simplified to nothing with the rule or without
  // it (`emptied`), summed over the primitives; zero for a generated mesh, whose generator builds
  // its own levels.
  geometry::AggregateStats loose_islands;
  // How tightly the clusters hold their triangles (R546), of the whole mesh as it was written, a
  // generated one's too.
  geometry::ClusterShapes cluster_shapes;
  // The borders the import's parts share, held (G346): zero when it was not asked for, when none do
  // and for a generated mesh; and
  // the triangles no cut goes under (every cluster with no coarser version), which is what holding
  // borders can raise, for an import of any kind.
  geometry::PartBorderStats part_borders;
  u32 coarsest_triangles = 0;
  // The open borders the file asked to have held (G348), zero when no node asks and for a
  // generated mesh; and the nodes whose `hold_borders` was neither true nor false, ignored.
  geometry::OpenBorderStats held_borders;
  u32 hold_borders_ignored = 0;
  bool repacked = false;  // `--atlas repack` ran (whether or not it changed anything)
  atlas::RepackReport atlas;
  // The images the texture step builds for this mesh, from the records the container carries.
  Vector<TextureSource> texture_sources;
  // The source's own class as data (`content_class::classes_json`), null when nothing is
  // classified, so an unclassified build reports exactly what it reported before (C62).
  JsonValue content_classes;
};

// ---- the source's class (C62; docs/content-classes.md, "How it travels through derived data") ---

// What a source declares through its sidecar, read once by the host before the key is taken.
struct SourceClasses {
  content_class::ContentClasses classes;           // the asset's, materials joined in
  Vector<content_class::MaterialClass> materials;  // each material's own, by name
  u64 hash = 0;  // `content_class::class_hash`: zero when nothing is classified
  Vector<u8>
      record;  // `content_class::encode_classes`: section 54's bytes, empty when unclassified
};

// The categories a build reads against: `options.categories`, or the engine's three.
const content_class::Categories& categories_of(const MeshOptions& options);

// Reads `<stem>.provenance.json` beside `source` through the classes module's one reader
// (`content_class::read_sidecar_classes`); a source with no sidecar is `none` everywhere. For a
// generated mesh, the sets of the pack its key covers (`options.materials`) are joined in, every
// set's `pack.json` class, since the generator's output is the join of what it baked. False, with
// `error` (`k_rule_content_class`, naming the sidecar and why) and `out.classes` the unreadable
// class, when the sidecar cannot be read: the build refuses the source.
//
// The table is fixed here: a container host naming a category it does not hold, or one it holds
// under another ladder, refuses the source. A caller that keeps a table of its own teaches it first
// (`learn_source_hosts`); `reads`, when given, is what that teaching read, so nothing it read is
// read again here.
struct HostReads;
bool read_source_classes(const std::string& source, const MeshOptions& options, SourceClasses& out,
                         Diagnostic& error, const HostReads* reads = nullptr);

// **What a teaching round read, kept for the class read after it** (C64): each recipe's hosts as
// its generator's probe named them and each container host's section 54, by path. A path it does
// not hold (one met only after a refusal stopped the round) is read where it is asked for.
struct HostReads {
  struct Probe {
    bool ok = false;
    std::string why;
    Vector<std::string> hosts;
  };
  struct Record {
    bool ok = false;  // opened, and its section 54 (empty when it has none) read whole
    std::string why;
    Vector<u8> bytes;
  };
  HashMap<u64, u32> probe_of;  // a recipe's path's hash: its index in `probes`
  Vector<std::string> probe_paths;
  Vector<Probe> probes;
  HashMap<u64, u32> record_of;  // a container host's path's hash: its index in `records`
  Vector<std::string> record_paths;
  Vector<Record> records;
  // Where the reads made through this are counted by kind (C72; `class_reads.h`), or null. Written
  // through a const `HostReads` too: the class read counts what it reads.
  ClassReads* counts = nullptr;
  // **Probes made ahead** (C72; `probe_recipes_ahead`): a recipe's file read and its generator's
  // hash run under the probe's hooks, by its path and by whether its bytes were handed, so the
  // teaching round takes the answer it would have computed at that moment instead of computing it
  // there. Only the reads move: which probe the round keeps, and in what order, is the round's.
  struct Ahead {
    std::string path;
    bool handed = false;
    bool ok = false;
    std::string why;
    Vector<std::string> hosts;
  };
  HashMap<u64, u32> ahead_of;  // the path's hash, moved by `handed`: its index in `ahead`
  Vector<Ahead> ahead;
  // **The pack's sets' classes, read once a load** (C72; `keep_pack_classes`): what every recipe
  // over `pack` joins, read against a table of `category_count` categories that no longer grows.
  struct PackClasses {
    const materials::Pack* pack = nullptr;
    const content_class::Categories* categories = nullptr;
    u32 category_count = 0;
    bool ok = false;
    std::string why;
    content_class::ContentClasses classes;
  };
  bool pack_kept = false;
  PackClasses pack;
};

// What `probe_recipes_ahead` is asked for: a recipe's path, and its bytes when a caller hands them.
struct RecipeAsk {
  const std::string* path = nullptr;
  const std::string* handed = nullptr;
};

// **The teaching round's reads, made ahead and in parallel** (C72): every recipe of `asks` that a
// generator makes has its file read (or its handed bytes taken) and its generator's hash run under
// the class probe's hooks on `pool` (null: on the calling thread), each into its own slot of
// `reads.ahead`, and then, in waves, every recipe host those probes name that is not probed yet,
// to `k_host_depth`. Nothing is learned and nothing is kept for the round: `learn_source_hosts`
// then walks exactly as it would have, taking each answer from here, so what it learns, refuses
// and keeps does not depend on the thread count. Counted into `reads.counts` after the waves.
void probe_recipes_ahead(std::span<const RecipeAsk> asks, const MeshOptions& options,
                         HostReads& reads, jobs::JobSystem* pool);

// **The pack's sets' classes, once** (C72): `options.materials`'s sets read against
// `categories_of(options)` and kept in `reads.pack`, so a class read given `reads` joins them
// without reading `pack.json` again. Call it after the teaching rounds, when the table no longer
// grows; a read whose pack or table differs from the kept one reads its own.
void keep_pack_classes(const MeshOptions& options, HostReads& reads);

// **A teaching round** (C64): every container host `source`'s generator names, the whole chain to
// `k_host_depth`, in the order `read_source_classes` meets them, its section 54 learned into
// `learn` by `content_class::decode_classes`, whole or not at all, as a container a caller lists
// is. No sidecar and no pack is read, so a caller that teaches every source first reads every class
// against a finished table. False at the first host that cannot be probed, opened or learned (one
// whose ladder differs from one `learn` holds already): the class read refuses `source` there, by
// the same reads. A source no generator makes teaches nothing. `reads` keeps what was read.
// `handed`, when set, is the recipe's bytes as a caller holds them in place of a file (a scene's
// handed recipe): its hosts are named from those bytes, and a class read given `reads` takes them.
bool learn_source_hosts(const std::string& source, const MeshOptions& options,
                        content_class::Categories& learn, HostReads& reads,
                        const std::string* handed = nullptr);

// The key a source's container records and the cache addresses it by: `mesh_build_key`, moved by
// the class only when there is one (`content_class::classified_key`), so an unclassified source
// keeps the key, and the entry, it had before C62.
u64 classified_build_key(const std::string& path, u64 source_hash, const MeshOptions& options,
                         const SourceClasses& classes) noexcept;

// Imports, validates, clusters, and writes one mesh, always (the identity skip is the manifest's,
// `run_mesh_task` below). `pool` is where the per-primitive DAG builds run; null builds them one
// after another on the calling thread, which is what a manifest does because it already has one
// job per mesh in flight and nesting the two levels would only deepen the wait stack. Either way
// the merge walks the primitives in index order. `output`'s directory must exist.
//
// A **generated mesh** — a path naming a mesh generator, `<name>.<generator>.json`
// (`assets/mesh_generator.h`: a `.flora.json` palm, a `.rock.json` rock) — is built by its
// generator through the registry instead, which makes the whole container as the renderer's scene
// reader has it made; the import, the repairs, the weld and the atlas do not apply to it. A build
// without the generator's capability refuses it with the registry's sentence.
//
// `classes` is what `read_source_classes` read and `build_key` already holds
// (`classified_build_key`); its record becomes section 54. Null is a source with no class.
//
// `identities`, when given, is the table `source_hash_of` was given (G368): a generator hashes its
// images again for the identity it records, and takes them from there. The images it bakes are read
// either way.
bool build_one(const std::string& input, const std::string& output, const MeshOptions& options,
               bool strict, jobs::JobSystem* pool, u64 source_hash, u64 build_key, BuildResult& out,
               Diagnostic& error, const SourceClasses* classes = nullptr,
               ImageIdentities* identities = nullptr);

// A mesh source's identity: `assets::source_mesh_hash` for a glTF, the generator's hash of what
// the file says (canonicalized) for a generated mesh, which takes in the bytes of a material
// pack's images where the generator bakes them. `options` are the ones the mesh is then built
// with: the pack read here is `options.materials`, the build's own, so the generator builds under
// the identity hashed (G363; content_build.md, "A generated mesh is not a derived step"). False,
// with a sentence, when the source, or an image its hash takes in, cannot be read.
//
// `identities`, when given, is a table of images already hashed (image_identities.h), which those
// images are asked of: the hash is the same number, and an image the table knows is not read again
// (G368). Null reads each one.
bool source_hash_of(const std::string& path, const MeshOptions& options, u64& out,
                    std::string* message, ImageIdentities* identities = nullptr);

// The build key a mesh's container records and the cache addresses it by: `build_key_of`'s for a
// glTF; for a generated mesh the scene reader's, `cluster_cache_key(source hash, LOD options, no
// weld, page target)`, so `build`, `build-all` and the renderer share one entry.
u64 mesh_build_key(const std::string& path, u64 source_hash, const MeshOptions& options) noexcept;

// The job system a build runs on. `worker_count` is `--jobs`; 0 leaves the system its own
// default, one worker per performance CPU. The efficiency pool is asked for one worker because
// nothing here uses it.
jobs::JobSystemConfig job_config(u32 worker_count);

// What a build did beyond its counts, as JSON: the `repairs` array (one row per rule that fired,
// empty when none did, so a reader tells "nothing to repair" from "an older build" by the key) and
// the `atlas` object (`{"mode":"keep"}`, or for a repack its options, the charts, the atlas per
// material and every rebaked image with how far it is from its source on the surface).
JsonValue repairs_json(const BuildResult& result);
JsonValue atlas_json(const BuildResult& result, const MeshOptions& options);

// ---- the texture step (docs/subsystems/texture.md) ---------------------------------------------
//
// Every image a mesh's materials sample is a derived node of its own: built into
// `<ddc>/textures/<key>.tex`, block-compressed and mipmapped, keyed by the image's own bytes and
// the options its slots ask for. A host runs the step after the containers are settled, and only
// when it has a derived-data root to put textures in.

// A missing image file is the validation warning `material.missing_image` again, not a new
// failure: the mesh built, and that texture draws as it always did without its file.
inline constexpr const char* k_rule_texture_missing = "material.missing_image";
inline constexpr const char* k_rule_texture_build = "texture.build";
// An image the decoder cannot read (a WebP or KTX2 source, a truncated PNG) or the builder cannot
// take (a side past 16,384) is a warning of its own: the mesh still builds and the image draws as
// it did before textures were built, which for an unreadable one is not at all. A write that
// fails is `texture.build` and fails the command.
inline constexpr const char* k_rule_texture_unreadable = "texture.unreadable";

enum class TextureState : u8 { Built, Skipped, Shared, Missing, Failed, Unreadable };

const char* texture_state_name(TextureState state) noexcept;

// One texture of the step, in the order the step met it.
struct TextureResult {
  u32 mesh = 0;  // the manifest entry (0 for `build`) that first asked for it
  u32 image = 0;
  TextureState state = TextureState::Failed;
  std::string path;
  std::string error;
  u64 source_hash = 0;
  u64 key = 0;
  u64 source_bytes = 0;
  u64 bytes = 0;  // of the .tex, built or found
  texture::TextureFormat format = texture::TextureFormat::rgba8;
  texture::ColorSpace color_space = texture::ColorSpace::linear;
  u32 width = 0;
  u32 height = 0;
  u32 levels = 0;
  f64 build_ms = 0.0;
  texture::TextureBuildReport report;
  // The image's own class as data, null when it has none (C62).
  JsonValue content_classes;
};

// The texture step over `sources` (with `mesh_of`, the manifest entry each came from), into
// `ddc`. Two passes:
//
//   1. In order, on the calling thread: read each source's bytes, hash them, and take the key —
//      a function of the bytes and the options, never of a path or a timestamp, so a repainted
//      file is a new key and an entry already built under a key is a hit however it got there.
//      A key met earlier in the step is `shared` (two slots or two meshes naming identical bytes
//      with identical options cost one build); an entry whose recorded identity matches is
//      `skipped`.
//   2. Every texture left, one job each on the performance pool, and each of those spreads its
//      mip rows and block rows over the same pool — a nested wait helps rather than blocks — so a
//      mesh of fifteen textures keeps every worker busy through the serial parts of each (the
//      decode above all), and one large texture still uses them all.
//
// Every job writes its own slot and its own file, so neither the files nor `out`'s order depends
// on which finished first.
//
// **An image named by path is read with its sidecar** (C62; texture.md, "Content classes"): its
// class, through the classes module's reader against `categories` (null: the engine's three),
// moves its key only when it is classified and becomes the texture's section 6. A sidecar that
// cannot be read fails that texture (`content.class` in its error), which fails the command, as a
// write that fails does. An embedded image has no sidecar: its class is the container's.
void run_texture_step(std::span<const TextureSource* const> sources, std::span<const u32> mesh_of,
                      const std::string& ddc, jobs::JobSystem& pool, Vector<TextureResult>& out,
                      const content_class::Categories* categories = nullptr);

// The step's totals and rows as a build's `textures` object, over the results of `mesh` or of every
// mesh (`~0`). `enabled` false says why nothing was built, so an empty object is never mistaken
// for a mesh with no textures.
JsonValue textures_json(const Vector<TextureResult>& results, u32 mesh, bool enabled, bool detail);

// The texture sources of a container already on disk and up to date, which a manifest skipped:
// its resident sections hold the records, the carried bytes and the paths, so the mesh is not
// rebuilt to find out which images it samples. A container that cannot be opened contributes
// nothing and says so in the log. `pack` is the host's own, the entry's `MeshOptions::materials`:
// the container may have been built where the pack stood somewhere else.
void texture_sources_of_container(const std::string& path, const std::string& source,
                                  const materials::Pack* pack, Vector<TextureSource>& out);

// ---- many meshes, once each --------------------------------------------------------------------

struct ManifestEntry {
  std::string source;  // resolved against the manifest's directory
  std::string output;  // likewise; empty means "the derived-data cache"
  MeshOptions options;
};

// Reads `{"meshes":[{"source","output","options"}]}` and resolves every path against the
// manifest's own directory, so a manifest is movable as a unit and says the same thing from any
// working directory. `defaults` is what an entry's `options` does not say. False, with a sentence
// naming the manifest and the entry, on the first problem. A manifest with no "meshes" array is
// refused unless it has one of `other_arrays` — a derived step's array (below) — in which case it
// has no meshes.
//
// **A manifest names its game's categories** (C62): an optional top-level `"categories"`, a path
// resolved like the entries', read into `categories` (`Categories::add_json`), and every entry's
// `options.categories` set to it, so the build is given a game's categories by its content and a
// host gains no flag. A manifest that names one when `categories` is null, or one that cannot be
// read, is refused: a category nobody can order cannot be capped. `categories` must outlive the
// entries.
bool read_manifest(const std::string& path, const MeshOptions& defaults, Vector<ManifestEntry>& out,
                   std::string& error, std::span<const char* const> other_arrays = {},
                   content_class::Categories* categories = nullptr);

enum class TaskState : u8 { Built, Skipped, Failed };

// One mesh in flight. Everything a job writes lives here, and a caller walks its tasks in order
// afterwards, so neither the output files nor anything reported about them depends on which job
// finished first.
struct MeshTask {
  const ManifestEntry* entry = nullptr;
  const std::string* ddc = nullptr;  // the cache root, for an entry with no output
  bool strict = false;
  // Rebuild even when the container already at the output records this source and these options.
  // engine-content's `build-all` never sets it; the protocol's `content.build` does when asked.
  bool force = false;
  // The per-primitive builds' pool; null builds them in sequence (see `build_one`).
  jobs::JobSystem* pool = nullptr;
  // The run's table of the images its recipes' hashes take in (G368): `run_mesh_tasks` sets it for
  // the length of the run where the caller left it null. Null in a task run on its own: a table for
  // that task alone.
  ImageIdentities* images = nullptr;
  TaskState state = TaskState::Failed;
  BuildResult result;
  Diagnostic error;
};

// One task, as a job function (`data` is the `MeshTask`). It hashes the source, computes the build
// key, and **skips the entry when the container already at the output records that same source
// hash and that same key** — which is what the container's `source_hash` section is for, and why a
// container that records none (an older build, or one engine-view wrote before T78) is rebuilt
// rather than trusted. An incremental build never decides from a timestamp.
void run_mesh_task(void* data);

// Every task as one job on the performance pool, waited for. Leave each task's own `pool` null, so
// the per-primitive builds inside a task run in sequence: the manifest is the coarser level and
// already fills the pool.
//
// **An image the run's recipes hash is read for its hash once** (G368; content_build.md, "One hash
// per image, and a pack's from its manifest"): the tasks share one `ImageIdentities`, which the
// first to ask fills and the others wait for. It holds hashes of files and nothing of a task, so no
// result depends on which task asked first; it lives as long as the call and keeps no pack index.
void run_mesh_tasks(std::span<MeshTask> tasks, jobs::JobSystem& pool);

// ---- derived steps a capability supplies (ADR-0027, "a derived content-build step") -------------
//
// A capability whose content is worth precomputing — the audio capability's `.clip`, a clip
// decoded once into the mix format (docs/subsystems/audio.md, "Built clips") — attaches here as a
// table of functions rather than by being linked into this module: this module is not a
// capability and must build, and build the same meshes, with every capability switched off, and a
// capability is declared after it. So the capability registers its step here from its own source
// (`DerivedStepRegistrar`, below), a host that links the capability has the step and one that does
// not has none, and the build runs it over the manifest's entries for it with the rules meshes get:
// the key a function of the source's bytes and never of a path or a timestamp, an output that
// records this source and this key skipped, one job per entry, and results read in manifest order.

struct DerivedStep {
  const char* name = "";            // the step, as a build line names it: "audio"
  const char* manifest_array = "";  // the manifest array of its entries: "clips"
  // Whether `engine-content build <path>` runs this step on `path` (by its extension).
  bool (*accepts)(std::string_view path) = nullptr;
  // The build key over a source's hash — `hash_bytes` over its bytes as read, the convention every
  // derived node starts from — the options and the step's own version constant.
  u64 (*build_key)(u64 source_hash) = nullptr;
  // Where the output of a key lives under a derived-data root.
  std::string (*cache_path)(std::string_view ddc, u64 key) = nullptr;
  // What an output on disk records it was built from. False for none, or one it cannot read.
  bool (*identity)(const std::string& output, u64& source_hash, u64& build_key) = nullptr;
  // Builds the source's bytes into `output`, recording `source_hash` and `build_key` in it, and
  // says what it built in `report` (an object whose keys go into the build line). False, with
  // `error`, when the source is not one it can build or the output cannot be written.
  bool (*build)(std::span<const u8> source, u64 source_hash, u64 build_key,
                const std::string& output, JsonValue& report, std::string& error) = nullptr;
};

// Every derived step this executable carries: the descriptors themselves, constant-initialized in
// their capabilities' sources and never copied. Filled before `main` by `DerivedStepRegistrar`s,
// read from `main` on.
class DerivedStepRegistry {
 public:
  DerivedStepRegistry() = default;
  DerivedStepRegistry(const DerivedStepRegistry&) = delete;
  DerivedStepRegistry& operator=(const DerivedStepRegistry&) = delete;

  static DerivedStepRegistry& global();

  // False, and nothing changes, for a step with no name, no array or a function missing, for the
  // array "meshes", and for a second step under a name or an array another holds: which of two
  // built a manifest's entries would depend on link order. The same descriptor again is true.
  bool add(const DerivedStep& step) noexcept;
  // Sorted by name: the same list whatever order the registrars ran in.
  std::span<const DerivedStep* const> steps() const noexcept {
    return {steps_.data(), steps_.size()};
  }

 private:
  Vector<const DerivedStep*> steps_;
};

// The steps of `DerivedStepRegistry::global()`, in the order a host asks them whether they take a
// source and answers a manifest's outputs in.
std::span<const DerivedStep* const> derived_steps() noexcept;

// A capability's registration, at namespace scope in its own source beside the step it adds:
//
//   constexpr content_build::DerivedStep k_clip_step{.name = "audio", ...};
//   const content_build::DerivedStepRegistrar k_clip_step_registrar{k_clip_step};
//
// A module holding one is `WHOLE_ARCHIVE`, or the linker drops the object nothing references and
// the registration with it. A step the registry refuses stops the program with a message.
struct DerivedStepRegistrar {
  explicit DerivedStepRegistrar(const DerivedStep& step) noexcept;
};

// An array of a manifest that no step of this build reads.
inline constexpr const char* k_rule_step_not_built = "derived.step_not_built";

// A warning for each top-level array of `manifest` that has entries and that nothing here builds:
// not "meshes", and no registered step's `manifest_array`. It is how a host says that a manifest
// asks for a capability this build lacks, or spells an array wrongly, rather than pass the entries
// over in silence. In the order the parsed document holds its keys; none for a file that is not a
// JSON object, which `read_manifest` refuses with its own sentence.
Vector<Diagnostic> unbuilt_step_arrays(const std::string& manifest);

// A derived step's build failed: the source was not one it takes, or the output was not written.
inline constexpr const char* k_rule_derived_build = "derived.build";
// A source that could not be read (a mesh's own failure of the same kind says the same).
inline constexpr const char* k_rule_source_unreadable = "source.unreadable";

struct DerivedEntry {
  std::string source;  // resolved against the manifest's directory
  std::string output;  // likewise; empty means "the derived-data cache"
};

// The step's array of `{"source","output"}` from a manifest, resolved as meshes are; an absent
// array is no entries. False, with a sentence naming the manifest and the entry, on a problem.
bool read_derived_entries(const std::string& manifest, const DerivedStep& step,
                          Vector<DerivedEntry>& out, std::string& error);

// One derived output in flight; everything a job writes lives here.
struct DerivedTask {
  const DerivedStep* step = nullptr;
  const DerivedEntry* entry = nullptr;
  const std::string* ddc = nullptr;  // the cache root, for an entry with no output
  bool force = false;                // build even when the output is already the answer
  TaskState state = TaskState::Failed;
  std::string path;  // the output
  u64 source_hash = 0;
  u64 build_key = 0;
  u64 source_bytes = 0;
  u64 bytes = 0;  // of the output
  f64 build_ms = 0.0;
  JsonValue report = JsonValue::object();  // the step's own account of what it built
  Diagnostic error;
};

// One task, as a job function (`data` is the `DerivedTask`): reads the source, hashes it, takes the
// key, and skips the entry when the output already records that source and that key (a zero key is
// never a match); otherwise builds it. A cache output's directory is made; a named one's must
// exist.
void run_derived_task(void* data);
// Every task as one job on the performance pool, waited for.
void run_derived_tasks(std::span<DerivedTask> tasks, jobs::JobSystem& pool);

}  // namespace engine::content_build

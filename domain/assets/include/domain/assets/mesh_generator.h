#pragma once

// Mesh generators (docs/subsystems/assets.md, "Generated meshes"; docs/subsystems/flora.md): the
// registry a scene reader finds a generated mesh's builder in, by the name its file gives.
//
// **Why a registry, and why here.** A scene's mesh table names glTF files and containers, and a
// generator's file beside them — `content/flora/date-palm.flora.json` — is a mesh too: parameters
// a capability's solver turns into one, built through the derived-data cache exactly as a glTF is
// (flora.md, "In a scene"). The renderer's scene reader is not a capability and may not link one
// (ADR-0027), so a generator registers a constant-initialized descriptor from its own source, a
// host links the capabilities its configuration has, and the reader finds the descriptor here by
// the name in the file's name. It is the scene-generator registry's pattern (ADR-0046) for a
// third thing a scene names, one level down: `scene_gen` makes instances of meshes, this makes a
// mesh. It lives in `assets` because that is where every other source of a mesh is — the glTF
// importer — and because the generators (the flora capability) sit just above it.
//
// **The name is in the file's name.** `<anything>.<name>.json` is generator `<name>`'s file:
// `date-palm.flora.json` is "flora"'s. Nothing else about the path is read, and a path with no
// second extension before `.json` names no generator. A build without the generator refuses such a
// path with a sentence naming it and the capability it belongs to (`unknown`), never by reading it
// as a glTF.
//
// **One build, two hosts.** `build` makes the whole container, so engine-content (which links the
// capability and calls it) and the renderer (which finds it here) write the same bytes under the
// same key, and either finds what the other built.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/geometry/cluster_file.h>
#include <domain/geometry/cluster_lod.h>

#include <span>
#include <string>
#include <string_view>

namespace engine {
class JsonValue;
}
namespace engine::materials {
struct Pack;
}

namespace engine::assets {

// What a host hands a generator besides the file's bytes: the material pack whose roles a recipe
// that names no set for a part falls back to (domain/materials, docs/subsystems/materials.md), or
// none. The host finds the pack — `<repo>/content/materials`, or a directory it was told — and
// reads it, so a generator stays a function of what it is given.
struct MeshGeneratorHosts;
struct MeshGeneratorInputs {
  const materials::Pack* materials = nullptr;
  // How a generator whose file names another mesh — a vine's or a cover's host
  // (docs/subsystems/cover.md) — reaches it; null where the host offers none, and such a
  // generator then refuses with a sentence. Every other generator ignores it.
  const MeshGeneratorHosts* hosts = nullptr;
};

// **A mesh another generated mesh grows over** (docs/subsystems/cover.md, "The host"): what a vine
// or a cover solver reads of its host — every triangle at full detail in the host's own mesh
// space, each with what its surface is — and nothing it would have to know the host's format for.
// A container's is its finest DAG level (`host_mesh_of`), a glTF's its flattened import; the host
// itself is never edited, and the dependant's mesh is placed with it (the same instance transform).
struct GeneratorHostMesh {
  Vector<Vec3> positions;  // the host's vertices: a container's cluster-ordered `Vertices`
  Vector<u32> indices;     // three per triangle
  // Per triangle: its material's roughness, 0 (polished) to 1, which is what says whether a root
  // climber's rootlets hold (cover.md, "The vine").
  Vector<f32> roughness;
  // Per triangle: 1 where a climber may hold — all of a rigid mesh; of a generated tree, only the
  // triangles of the parts that stay colliders (its trunk, its load-bearing limbs; flora.md, "The
  // structural table"), so a vine never grows over a leaf card.
  Vector<u8> holds;
  // The host's source hash (a generator's canonical parameters, a glTF's bytes, a container's
  // recorded source), which a dependant's own source hash covers so a changed host is a new key.
  u64 identity = 0;
};

// The host's side of the seam: a context and two functions, so `assets` holds no file reader and
// the dependant names its host by the path its file wrote, relative to that file.
struct MeshGeneratorHosts {
  void* context = nullptr;
  // The host's identity alone (`GeneratorHostMesh::identity`), cheaply: what a source hash needs.
  bool (*identify)(void* context, std::string_view path, u64& out, std::string& error) = nullptr;
  // The host's triangles. False, with a sentence, for a path that names no mesh this host reads.
  bool (*load)(void* context, std::string_view path, GeneratorHostMesh& out,
               std::string& error) = nullptr;
  // Material image bytes, by the name a container records (`materials::image_file`): a pack's under
  // the pack's root, any other beside the recipe.
  // Generators hash these same bytes before building baked representations.
  bool (*read_image)(void* context, std::string_view path, Vector<u8>& out,
                     std::string& error) = nullptr;
  // `hash_bytes` over those same bytes, without them where the host already knows it — a load's
  // table of its images, a material pack's index (content_build/image_identities.h, roadmap W75).
  // A generator that only hashes an image asks this first and falls back to `read_image`; the two
  // must agree, so a source hash is the same number whichever the host answered.
  bool (*hash_image)(void* context, std::string_view path, u64& out, std::string& error) = nullptr;
};

// A container's finest level as a host (`GeneratorHostMesh`): its leaf clusters' triangles over
// its cluster-ordered vertices, each triangle's roughness its cluster material's, and `holds` from
// its motion contract and structural table where it carries them (a corner of part 0 or of a part
// flagged load-bearing or a collider holds; a triangle holds when all three do), else every
// triangle. `identity` is the container's recorded source hash, or its build key, or zero.
void host_mesh_of(const geometry::ClusterFileData& container, GeneratorHostMesh& out);

// The key a generated mesh's container is addressed by, which every host computes the same way:
// `geometry::cluster_cache_key(source_hash, lod, false, page_bytes)` — no weld, since a generator's
// vertices are shared where it means them — combined with the pack's key when the inputs carry a
// pack with roles, so a mesh built with a pack's defaults and one built without never share an
// entry, and a build with no pack keys exactly as it did before packs existed. `lod.part_borders`
// is an import's (G346) and no generator reads it, so it does not move the key: a scene loaded with
// it finds the generated meshes the content build wrote.
u64 generated_mesh_build_key(u64 source_hash, const MeshGeneratorInputs& inputs,
                             const geometry::ClusterLodOptions& lod, u32 page_bytes) noexcept;

// **A leaf a file's mesh hangs on a hinge, as a mesh of its own** (S91; scene_collision.md, "What
// is drawn swings with what collides"): the record the file's built container holds for it in
// section 53 (mesh space, shut, with the angle the file stands it at), and the leaf's own mesh — a
// path beside the file's and the recipe it is built from — whose frame is the door's: the hinge's
// foot at the origin, the free edge along +x shut, turned about +y to open.
struct GeneratedLeaf {
  geometry::ClusterFileDoor record;
  std::string path;
  std::string recipe;
};

struct MeshGeneratorDesc {
  // The generator, as its files' names give it: "flora".
  const char* name = "";
  // The source hash of a file's bytes: over what it says — canonicalized, so two files that say
  // the same thing share a key — and the generator's version. It is what
  // `geometry::cluster_cache_key` takes, as a glTF's `source_mesh_hash` is. False, with a
  // sentence, for bytes that are not a file this generator reads.
  bool (*source_hash)(std::span<const u8> bytes, u64& out, std::string& error) = nullptr;
  // Builds the container for a file's bytes and the host's inputs under these LOD options and this
  // page target (0: no page table), recording the source hash, `generated_mesh_build_key` as the
  // build key, and what made it (`ClusterFileData::generator`). `source_path` is left to the
  // caller; image paths a recipe names are relative to it, a pack's to the pack's root and marked
  // so (`materials::k_pack_image_prefix`). False, with a sentence, when the file or its parameters
  // are refused.
  bool (*build)(std::span<const u8> bytes, const MeshGeneratorInputs& inputs,
                const geometry::ClusterLodOptions& lod, u32 page_bytes,
                geometry::ClusterFileData& out, std::string& error) = nullptr;
  // Optional: the source hash of a file whose mesh depends on another's (a vine's on its host):
  // over what `source_hash` covers **and** the host's identity through `inputs.hosts`, so a changed
  // host is a new key and never a stale vine. A host calls `generated_source_hash`, which takes
  // this when it is set and `source_hash` otherwise; `source_hash` alone answers without a host.
  bool (*source_hash_with)(std::span<const u8> bytes, const MeshGeneratorInputs& inputs, u64& out,
                           std::string& error) = nullptr;
  // Optional (S91): **the leaves the file's mesh hangs as meshes of their own**, into `out` in
  // section 53's order (cleared first; empty for a file that hangs none), `path` the file's own
  // name, which each leaf's is made beside. A host draws each leaf as an instance of its mesh where
  // its record puts it, so the file's own mesh leaves the leaf out and a door can turn it. Null for
  // a generator whose meshes hang none.
  bool (*leaves)(std::span<const u8> bytes, std::string_view path, Vector<GeneratedLeaf>& out,
                 std::string& error) = nullptr;
  // **Whether a file of this generator can name a container host**: a mesh its hash or its build
  // asks `MeshGeneratorHosts::identify` or `load` for (C72; renderer.md, "Content classes at
  // load"). A generator with a host-aware hash that never asks for one — flora's, which takes the
  // pack's images and nothing else — says `false`, and the class read at a load then reads none of
  // its recipes, since the answer, no host, is known without them. The default is `true`: nothing
  // is skipped unless its generator says so. A generator with no `source_hash_with` names none
  // whatever this says (`generator_names_hosts`). Checked where it matters, never trusted: a host
  // that hashes or builds such a recipe refuses it when it asks for a host anyway
  // (`content_build::GeneratorHosts`), so no mesh is built over a host whose class was not read.
  bool names_hosts = true;
  // Optional (R240): **whether a file's mesh carries foliage optics of its own** — a two-sided
  // material that transmits or spreads (`Material::transmission`, `normal_spread`), before any
  // pack's set is applied over it — read from the file alone, parsed once by the caller (which also
  // reads the pack's roles the file names), without building. What the early compile of the
  // resolve asks of a generated mesh (renderer.md, "The resolve compiles from the scene file"), so
  // a scene of generated trees starts the variant its load will draw. Null: none of its own,
  // whatever the file says.
  bool (*foliage)(const JsonValue& file) = nullptr;
  // Optional (R396): **whether a file of this generator's may take the pack's set `role`** —
  // true for every role a build of any of its files can look up (`materials::resolve_set`), read
  // from the role's name alone, without the file. What the early compile of the resolve asks before
  // it guesses that a generated mesh reaches the pack's stochastic roles (renderer.md, "The resolve
  // compiles from the scene file"), so a scene of trees beside a pack whose stochastic roles are a
  // rock's starts the module its load draws. Null: any role, the guess as it was.
  bool (*takes_role)(std::string_view role) = nullptr;
};

// Whether a file of `desc`'s can name a container host: a host-aware hash, not declared hostless.
constexpr bool generator_names_hosts(const MeshGeneratorDesc& desc) noexcept {
  return desc.source_hash_with != nullptr && desc.names_hosts;
}

// The source hash a host keys a generated mesh by: `desc.source_hash_with` with the inputs where
// the generator has it, `desc.source_hash` otherwise.
bool generated_source_hash(const MeshGeneratorDesc& desc, std::span<const u8> bytes,
                           const MeshGeneratorInputs& inputs, u64& out, std::string& error);

// The generator a path names: "flora" for ".../date-palm.flora.json"; empty for any other path.
std::string_view mesh_generator_of(std::string_view path) noexcept;

// Every generator this executable carries: the descriptors themselves, constant-initialized in
// their capabilities' sources and never copied. Filled before `main` by registrars.
class MeshGeneratorRegistry {
 public:
  MeshGeneratorRegistry() = default;
  MeshGeneratorRegistry(const MeshGeneratorRegistry&) = delete;
  MeshGeneratorRegistry& operator=(const MeshGeneratorRegistry&) = delete;

  static MeshGeneratorRegistry& global();

  // False, and nothing changes, for an incomplete descriptor or a second one under a name another
  // holds; the same descriptor again is true (a library linked into two images registers twice).
  bool add(const MeshGeneratorDesc& desc) noexcept;
  const MeshGeneratorDesc* find(std::string_view name) const noexcept;
  // The names, sorted: the same list whatever order the registrars ran in.
  Vector<std::string_view> names() const;
  // The sentence a reader refuses `path`, which names generator `name`, with: the generator, the
  // capability switch it comes with (`ENGINE_WITH_<NAME>`), and the generators this build has.
  std::string unknown(std::string_view path, std::string_view name) const;

 private:
  Vector<const MeshGeneratorDesc*> generators_;
};

// A capability's registration, at namespace scope beside the descriptor it adds:
//
//   constexpr assets::MeshGeneratorDesc k_flora{.name = "flora", .source_hash = ..., .build = ...};
//   const assets::MeshGeneratorRegistrar k_flora_registrar{k_flora};
//
// A module holding one is `WHOLE_ARCHIVE`, or the linker drops the object nothing references and
// the registration with it. A second descriptor under one name stops the program with a message.
struct MeshGeneratorRegistrar {
  explicit MeshGeneratorRegistrar(const MeshGeneratorDesc& desc) noexcept;
};

}  // namespace engine::assets

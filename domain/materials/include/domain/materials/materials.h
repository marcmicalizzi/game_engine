#pragma once

// Material sets and material packs (docs/subsystems/materials.md): the one place a generated
// mesh's tiled PBR set is described, checked, looked up by role in a pack, and written into the
// container the mesh is built into. The tree solver (domain/flora) and the rock solver
// (domain/rocks) both link it, so a bark and a granite reach the renderer by the same code.
//
// **A set** is five images — base colour, a tangent-space normal map (OpenGL, +Y), roughness,
// metallic and height, each a greyscale or colour PNG — and the surface its one repeat covers,
// `tile_m`. A recipe names one per part in its material block, with paths relative to the recipe;
// a **pack** holds the defaults, one set per **role** (`palm/bark`, `rock/granite`), in
// `content/materials/` beside the repository's derived-data cache, its images named from that root
// (`pack:<path>`, below) wherever the root stands. A part takes the recipe's set when the recipe
// names an image for it, else the pack's set for its role, else none, and draws the flat colour it
// always drew.
//
// **What the container records.** A set's base colour goes in the base-colour slot with a white
// factor; its roughness, alone, in the metallic-roughness slot — glTF reads roughness from G, and a
// greyscale image decodes to G = the grey — with a roughness factor of 1 and a **metallic factor of
// 0**, so the B channel the grey also fills reads as no metal: bark, leaves and stone are not
// metal, and packing a metallic channel at build time would need image io the solvers do not have.
// The normal map goes in the normal slot with the set's `normal_scale`. A stochastic set (R131)
// sets `geometry::k_material_sampling_stochastic` in the material's sampling record, which the
// renderer reads as `gfx::k_material_stochastic`. Metallic and height are
// carried in the pack and the recipe and read by nothing yet. For a part whose UVs are in metres,
// every sampled slot gets a texture transform of scale `1 / tile_m`; a part whose UVs are already
// in repeats, or are a whole card per image, gets none.
//
// No io except `pack_at`, which reads a pack's `pack.json` once per process; everything else is a
// function of its arguments, so a solver stays one.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/geometry/cluster_file.h>

#include <string>
#include <string_view>

namespace engine::materials {

// The format word a `pack.json` carries; a pack with another is refused.
inline constexpr const char* k_pack_format = "engine.materials.pack/1";

// The range a set's repeat and normal strength must be in (the schemas say the same).
inline constexpr f32 k_tile_min_m = 0.05f;
inline constexpr f32 k_tile_max_m = 20.0f;
inline constexpr f32 k_normal_scale_max = 4.0f;

// **How a pack's image is named** (G360; materials.md, "A pack's image is named from its root"):
// this prefix and the file's path from the material root, `/` between its names, as the manifest
// spells it (`pack:palm/bark/base_color.png`, `pack:generated/sand/dune/normal.png`). It is what a
// container records, so a built mesh holds no place of the machine that built it. No plain path is
// taken for one: Windows allows no `:` in a name, a URI none in a relative reference's first
// segment, and a glTF whose image is spelled so all the same is recorded behind `./`.
inline constexpr std::string_view k_pack_image_prefix = "pack:";

// Whether an image is named as a pack's.
bool is_pack_image(std::string_view recorded) noexcept;
// Whether it is one `image_file` can find: a pack's image whose path stays under the material root,
// by the rule the manifest's own files are held to (relative, no `..`, no `:`, no empty name).
bool stays_in_pack(std::string_view recorded) noexcept;

// **The file a recorded image is**, the one rule every reader resolves by: a pack's image under
// `pack_root`, the host's own material root (`Pack::root`), any other as a path beside its source,
// `source_dir` (itself when absolute or `source_dir` is empty). A pack's image with no root to
// stand under, or one that would leave it, is returned as recorded: a file that is not there, which
// every reader already answers for. Pure.
std::string image_file(std::string_view recorded, std::string_view source_dir,
                       std::string_view pack_root);

// One set: the five image paths (empty for an image the set does not have) and its repeat. A
// recipe's paths are relative to the recipe; a pack's are named from its root
// (`k_pack_image_prefix`), and `image_file` is the file either is.
struct MaterialSet {
  std::string base_color;
  std::string normal;
  std::string roughness;
  std::string metallic;
  std::string height;
  f32 tile_m = 1.0f;
  f32 normal_scale = 1.0f;
  // How its texels are placed (R131): false repeats the set every `tile_m`; true reads it at three
  // tiles of the hex lattice in the UV plane, blended so its mean and variance hold and no repeat
  // shows (renderer.md, "Stochastic mesh materials"). A pack role's `sampling` key, a rock
  // recipe's `material.sampling`.
  bool stochastic = false;
  // **Foliage optics** (R164; renderer.md, "Foliage lit from both sides"): what a two-sided
  // surface does with light from its far side. `transmission` is the diffuse transmittance as a
  // share of the reflectance (0 to 1: a broadleaf's about 0.8 in the green, a needle's a fraction);
  // `normal_spread` the share of the surface whose normals are a sphere's rather than the card's (0
  // a leaf's sheet, 1 a tuft of needles all round a twig). A pack role's `transmission` and
  // `normal_spread` keys; both 0, every set before them, is a sheet that transmits nothing.
  f32 transmission = 0.0f;
  f32 normal_spread = 0.0f;
};

// True when the set names any image — the test of whether a recipe's block for a part replaces the
// pack's default for it.
bool names_images(const MaterialSet& set) noexcept;

// The set's numbers in range: `tile_m` 0.05 to 20 m, `normal_scale` 0 to 4. False with a sentence
// naming `field` (the recipe's spelling of the block) otherwise. A NaN fails.
bool set_in_range(const MaterialSet& set, std::string_view field, std::string& error);

// How a part's UVs are laid out, which decides its sampling transform.
enum class UvLayout : u8 {
  metres,   // u and v in metres of surface: the set's repeat is a transform of 1 / tile_m
  repeats,  // already in whole repeats of the set (a rock's charts): no transform
  card,     // one image per card, whole (a leaf, a needle spray): no transform
};

// Writes `set` into material `material` of `data`: the images appended to `image_paths` (an image
// already there is shared, not repeated) with an empty `images` entry beside each, the slots, the
// factors above and, for `UvLayout::metres`, the transform; a `UvLayout::card` set's base colour
// makes the material alpha-tested at 0.5 (a card is a cutout: the image's alpha is the leaf's
// outline; renderer.md, "Alpha-tested geometry"). `data.materials` and `data.material_sampling`
// must hold `material`. A set that names no image changes nothing.
void apply_set(const MaterialSet& set, UvLayout layout, geometry::ClusterFileData& data,
               u32 material);

// ---- packs
// ---------------------------------------------------------------------------------------

struct PackRole {
  std::string role;  // "palm/bark"
  MaterialSet set;   // images named from the pack's root
};

// A pack as read: where it is, its name and version, its roles sorted by name, and the hash a
// generated mesh's build key takes over it (`pack_key`).
struct Pack {
  std::string root;  // the material root its images are named from: what `image_file` takes
  std::string dir;   // where its manifest is: `root`, or the generated sets' folder under it
  std::string name;
  std::string version;
  Vector<PackRole> roles;
  u64 hash = 0;  // over the manifest's text, never over a place
};

// Parses a `pack.json`'s text for the pack in the folder `within` of the material root `root`
// (empty: the root itself): `format`, `name`, `version` and `roles`, each role's `maps`
// (`base_color`, `normal`, `roughness`, `metallic`, `height`, each `{"file": ...}` relative to the
// manifest's folder, recorded as `pack:<within>/<file>`), `tile_m`, `normal_scale` (1 when absent),
// `sampling` ("tiled", the default, or "stochastic"; R131) and `normal_convention`, which must be
// "opengl". A role that is malformed refuses the whole pack: a pack is fetched and verified as a
// unit. `hash` is over the text, and over `within` where there is one, because those are what the
// recorded names come from: a pack changed is a new key, a pack moved is the same one (G360). It
// does not cover the images' bytes (materials.md, "What the key does not notice"). Pure.
bool parse_pack(std::string_view text, std::string_view root, Pack& out, std::string& error,
                std::string_view within = {});

// Where, inside a pack's directory, the generated sets' own pack lives (`engine-content matgen`
// writes it; docs/subsystems/matgen.md, "The default").
inline constexpr const char* k_generated_pack_dir = "generated";

// `primary` with every role it lacks taken from `fallback`, both under one material root: its
// root, directory, name and version are `primary`'s, its roles sorted, and its hash over both, so
// a build key moves when either does. Pure.
Pack merge_packs(const Pack& primary, const Pack& fallback);

// The pack in `dir`, read once per process and kept: `dir/pack.json`, with the generated sets'
// pack in `dir/generated/pack.json` behind it (`merge_packs`: a role the first has is the first's)
// — or that one alone where `dir` has no manifest of its own. Null for an empty `dir`, a directory
// with neither, or manifests that do not parse — said once, in the log. Thread-safe.
const Pack* pack_at(std::string_view dir);

// The repository's pack directory: `<repo>/content/materials` beside `<repo>/ddc`, the root
// `geometry::find_ddc_root(start)` finds; empty when there is no repository above `start`. Where a
// default pack is *written* (`engine-content matgen`); a reader asks `default_pack_dir`.
std::string repository_pack_dir(std::string_view start);

// The process switch every test and bench sets for itself and its children (tests/support):
// `ENGINE_DEFAULT_MATERIALS=0` and the default lookup answers none, so no test reads the machine's
// pack (materials.md, "Where the hosts find it"). Any other value, or none, leaves it on.
inline constexpr const char* k_default_materials_env = "ENGINE_DEFAULT_MATERIALS";

// **The one default lookup every host makes** when no pack is named: `repository_pack_dir(start)`,
// or empty when `k_default_materials_env` is `0`. It does not depend on a derived-data root having
// been named, found or kept: the pack is the repository's, the cache is the caller's.
std::string default_pack_dir(std::string_view start);

// The material root a pack's images stand under, what `image_file` takes; empty for no pack.
std::string_view root_of(const Pack* pack) noexcept;

// The set a pack has for `role`, or null (a null pack has none).
const MaterialSet* find_role(const Pack* pack, std::string_view role) noexcept;

// What a build key over a generated mesh takes for the pack it was built with: its hash, or 0 for
// no pack or a pack with no roles, which leaves the key what it was before packs existed.
u64 pack_key(const Pack* pack) noexcept;

// The set a part samples: the recipe's when it names an image, else the pack's for `role`, else
// null — and then one log line naming the role, once per role per process, so a scene of a hundred
// palms says once that there is no `palm/skirt` (no pack, or a pack without it). `from_pack` says
// which of the first two it was.
const MaterialSet* resolve_set(const MaterialSet* recipe, const Pack* pack, std::string_view role,
                               bool* from_pack = nullptr);

}  // namespace engine::materials

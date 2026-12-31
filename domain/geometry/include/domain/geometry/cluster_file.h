#pragma once

// The binary cluster container, `.clusters` (docs/plan/07-content-pipeline.md §7.3,
// docs/plan/04-renderer.md §4.3): one `ClusterLodMesh` plus the per-cluster material map, the
// materials themselves, the paths of the images they name, and the encoded bytes of the images
// the source embedded rather than named. It is what `engine-content build` writes into the
// derived-data cache and what the renderer loads instead of importing glTF and clustering at
// startup, and it is the first step toward fixed-size streaming pages.
//
// **A container is self-sufficient for drawing, or says exactly what else it needs**: an image
// with a path names a file beside the source mesh, and every other image travels inside. That is
// the property the renderer rests on — what it draws from a container has to be what it draws
// from the source — and it is checked end to end rather than assumed (docs/subsystems/apps.md).
//
// Layout, little-endian, no pointers, every payload an array of one fixed-size element that the
// reader and the writer copy with memcpy:
//
//   header     32 bytes: magic "CLST", version, flags, section_count, total_bytes, content_hash
//   sections   section_count records of { kind, element_size, element_count, offset }
//   payloads   at 16-byte aligned offsets from the start of the file, writer's order
//
// The section kinds are fixed and append-only: a new kind takes the next free value, an old one
// is never renumbered or reused, and a reader **skips a kind it does not know**, so a file
// written by a newer build still loads as long as the sections this build requires are there.
// Removing a kind that readers require, or changing an element's layout, is a version bump.
//
// `content_hash` (core/hash `hash_bytes`) covers every byte after the header, so it pins the
// section table as well as the payloads. `cluster_file_hash` computes the same value from a
// `ClusterFileData` in memory: that is the identity a content-addressed cache stores the built
// mesh under, and the reader checks it on load.

#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/math.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/geometry/cluster_pages.h>
#include <domain/geometry/far_form.h>
#include <domain/geometry/material_sampling.h>
#include <foundation/io/vfs.h>

#include <span>
#include <string>
#include <string_view>

namespace engine::geometry {

inline constexpr u32 k_cluster_file_version = 1;
inline constexpr u32 k_cluster_file_alignment = 16;  // every payload offset is a multiple

// Fixed, append-only section kinds. Unknown values are skipped on read.
enum class ClusterSection : u32 {
  Clusters = 1,            // ClusterDesc, one per cluster
  Lod = 2,                 // ClusterLodDesc, parallel to Clusters
  Vertices = 3,            // Vec3, cluster-ordered positions
  Attributes = 4,          // VertexAttributes, parallel to Vertices
  Triangles = 5,           // u32, one packed triangle each
  VertexSource = 6,        // u32, source vertex index, parallel to Vertices
  LevelClusterCounts = 7,  // u32, clusters per DAG level
  ClusterMaterial = 8,     // u32, material index, one per cluster
  Materials = 9,           // ClusterFileMaterial
  ImagePaths = 10,         // u32, byte offsets into Strings, one per image
  Strings = 11,            // u8, NUL-terminated strings back to back
  Scalars = 12,            // exactly one ClusterFileScalars
  // 13 is reserved for per-cluster quantized positions and their origin and scale, which the
  // writer emits once ClusterMesh carries them.
  Quantized = 13,
  SourcePath = 14,  // u8, one NUL-terminated string: the source mesh this was built from
  // u64, two of them: the identity of what this container was built from. [0] is the source
  // mesh's content hash (`assets::source_mesh_hash`), [1] the build key over that hash and the
  // build options (`cluster_cache_key`). Both are zero in a file written before the section
  // existed and in one built from bytes with no source behind them, which is how an incremental
  // build knows to rebuild the entry rather than trust it.
  SourceHash = 15,
  // The streaming page table (`cluster_pages.h`): `ClusterPageDesc` per page, and the flat list
  // of child pages the descriptors index. Only these two are stored — `page_of_cluster` and
  // `children` are derived from the page ranges and the DAG by `rebuild_cluster_page_index` on
  // read, which costs one sort over the clusters and saves eight bytes a cluster on disk. A file
  // without them (an older build, or one built with `--page-bytes 0`) reads with an empty page
  // table, and a caller that wants one calls `build_cluster_pages`.
  Pages = 16,
  PageChildren = 17,
  // u32: [0] is the byte target the layout was given. It is not derivable from the table — the
  // largest page is a lower bound and nothing more, and for a mesh that fits in one page it is
  // the page's own size, which would report a fill of 1.0 whatever the target was. A file
  // without the section falls back to that lower bound.
  PageScalars = 18,
  // The optional per-vertex skin bindings of a skinned mesh (`geometry::SkinBinding`, eight
  // bytes, parallel to `Vertices`) and, because the mesh's own palette width is not derivable
  // from them, one `u32` saying how many joints they index. They are two sections rather than a
  // field in `Scalars` because that record's eight words are all spoken for (the four counts and
  // the four floats of the 16-bit grid), and growing it would change the layout of an element
  // every existing container carries. Both are written even when the mesh is unskinned — empty
  // and zero — so a container's section list does not depend on what it holds, and a file
  // without either reads as an unskinned mesh rather than as a failure.
  Skin = 19,
  SkinScalars = 20,
  // The images the source **embedded**, carried in full so that a container draws the picture its
  // source draws with nothing beside it. 21 is one `ClusterFileImage` per image, parallel to
  // `ImagePaths`, naming a range of 22, which holds the encoded files — PNG or JPEG bytes exactly
  // as they were found, never decoded — back to back and **deduplicated by content hash**, since
  // an exporter that packs occlusion, roughness, and metallic into one texture names the same
  // bytes from several slots. An image that came from a file of its own keeps its path and
  // carries no bytes; both sections are written even when there are none, so a container's
  // section list does not depend on what it holds, and a file without them reads with no bytes at
  // all, which is what every container built before them is.
  Images = 21,
  ImageBytes = 22,
  // The morph stream (`cluster.h`, "morph channels"). Six sections, because the stream is six
  // arrays of five different element sizes and the format's rule is one fixed-size element per
  // section — the alternative, one blob with offsets inside it, would put a second layout inside
  // the one the section table already describes.
  //
  //   23 MorphChannels       `MorphChannel`, 16 bytes, one per channel
  //   24 MorphNames          u8, the channels' names as NUL-terminated strings back to back,
  //                          in channel order. A separate section rather than offsets into
  //                          `Strings` so that a build which carries no images still writes its
  //                          channel names, and so that nothing has to renumber when either grows.
  //   25 MorphClusterSlices  u32, `clusters + 1` of them: the CSR into 26
  //   26 MorphSlices         `MorphSlice`, 12 bytes
  //   27 MorphIndices        u8, the cluster-local vertex of each delta, padded to a multiple of 4
  //   28 MorphDeltas         i16, three per delta then three more per delta for the normals when
  //                          the mesh has them, so this one section holds both arrays back to
  //                          back: the second half is present exactly when its element count is
  //                          twice the first's, which `MorphScalars` says.
  //   29 MorphScalars        u32, two of them: the delta count, and 1 when normal deltas follow
  //                          the position deltas in 28.
  //
  // All seven are written even for a mesh with no channels — empty, and zero — so a container's
  // section list says what the format is and not what this mesh happened to have, and a file from
  // before they existed reads as a mesh with no morph channels rather than as a failure.
  MorphChannels = 23,
  MorphNames = 24,
  MorphClusterSlices = 25,
  MorphSlices = 26,
  MorphIndices = 27,
  MorphDeltas = 28,
  MorphScalars = 29,
  // The canonical vertex ids (`cluster.h`, "canonical vertex identity"): 30 is one `u32` per
  // cluster vertex, parallel to `Vertices`, and 31 is `u32` words saying what they are — [0] the
  // `VertexIdSource`, which carries the derivation rule in its value, so a file written beside the
  // mesh can tell whether it names vertices in this id space. Two sections for the reason `Skin`
  // and `SkinScalars` are two: the format's rule is one fixed-size element per section, and the ids
  // are a per-vertex stream a page's slice of is one run of, while the words are not. A reader
  // takes the words it knows and ignores any a newer build appended. Both are written for every
  // mesh — empty and `none` when it has no ids — and a file from before they existed reads as a
  // mesh with no ids.
  VertexIds = 30,
  VertexIdScalars = 31,
  // The built texture of every image (docs/subsystems/texture.md): one `ClusterFileTexture` per
  // image, parallel to `ImagePaths`, naming the derived-data entry the content build writes the
  // image's block-compressed, mipmapped texture to (`<ddc>/textures/<key>.tex`), so that the
  // renderer finds it from this file alone. Written for every mesh — empty when it has no images —
  // and a file without it reads with no records, which draws every image through the decode it
  // always did.
  Textures = 32,
  // How every material's slots read their images (`material_sampling.h`): one
  // `ClusterFileMaterialSampling` per material, parallel to `Materials` — each slot's glTF sampler
  // (wrap s and t, the three filters) and `KHR_texture_transform`, and the occlusion strength. A
  // section of its own rather than words in the material record, because that record's 64 bytes
  // are all spoken for and it is a GPU record whose layout every existing container carries.
  // Written for every mesh — empty when it has no materials — and a file without it reads with no
  // records, which `cluster_material_sampling` answers with the glTF defaults: repeat in both
  // directions, linear filtering throughout, no transform, strength 1.
  MaterialSampling = 33,
  // What made a generated mesh (`assets/mesh_generator.h`; docs/subsystems/flora.md): u8, three
  // NUL-terminated strings back to back — the generator ("flora"), what it made ("date_palm"), and
  // the parameters it made it from as canonical JSON — so `engine-content info` says what a palm's
  // container is a palm of. **Written only by a generator**, unlike the sections above: a glTF's
  // container is the same bytes it was before the section existed, so no cache entry, golden
  // table or `k_cluster_cache_version` moves for it, and a reader that does not know the kind
  // skips it.
  Generator = 34,
  // The motion contract of a generated tree (docs/subsystems/flora.md, "Motion attributes"): what
  // a deform stage that sways it reads. 35 is one `ClusterFileMotionPart` per **part** — the trunk,
  // each frond or branch — with its pivot, rest direction, length and parent; 36 is one
  // `ClusterFileMotionVertex` per cluster vertex, parallel to `Vertices` like `Skin`, naming the
  // vertex's part and its bend weight. Two kinds because the format's rule is one fixed-size
  // element per section, and these are a per-mesh table and a per-vertex stream (the stream is
  // paged with the vertices, the table is resident). **Written only when a generator emits them**,
  // like 34: every other container is the bytes it was, and a file without them is a rigid mesh —
  // which is also what a mesh whose weights are all zero draws.
  MotionParts = 35,
  MotionVertices = 36,
  // The structural table of a generated tree (docs/subsystems/flora.md, "The structural table"):
  // one `ClusterFileStructuralPart` per part of section 35 that a structure may need to know the
  // thickness of — its id, its radius at its base and at its tip, and flags (load-bearing,
  // straight) — so a solver that builds platforms, bridges and ramps on a tree can anchor to it
  // without reading the mesh. A table of its own rather than more bytes in the motion record,
  // because that record is a deform stage's and its 32 bytes are every tree's; resident like 35.
  // **Written only when a species emits it**, like 34 to 36: every other container is the bytes
  // it was.
  StructuralParts = 37,
  // The impostor chain of a generated tree (docs/subsystems/flora.md, "The impostor chain"; R89):
  // one `ClusterFileImpostor` per authored level above the finest leaves, rising — what each stands
  // for (a branch-group level or the whole-tree star), the material that draws it and its baked
  // atlas (the material's two images), its tile layout, and the error it switches at with the two
  // terms it was taken from. The renderer needs none of it to draw (the levels are clusters, the
  // atlases images); it is what `engine-content info` and a reader of the chain report. **Written
  // only when a species emits a chain**, like 34 to 37, so every other container is the bytes it
  // was.
  Impostors = 38,
  // A foliage mesh's coverage errors (geometry.md, "Two errors"; R91): one u32 per cluster, the own
  // and the parent transition's coverage error as two half floats (`pack_lod_coverage`), parallel
  // to `ClusterMaterial` and reordered with it. **Written only when a generator emits one** (a tree
  // with an impostor chain), so every other container is the bytes it was; a reader without it
  // draws the mesh by its geometric errors alone. Resident.
  LodCoverage = 39,
  // The cover mask a cover solver wrote over its host (docs/subsystems/cover.md, "The mask"; G78):
  // one `u32` per **host** vertex — the host container's cluster-ordered `Vertices`, or a glTF
  // host's flattened ones — packing four unorm8 coverages, moss in bits 0..7, lichen 8..15, algae
  // 16..23 and fungus 24..31. It lives in the **companion's** container, never the host's, so the
  // host stays the bytes it was; it is what the blended cover layer (roadmap R90) will read through
  // the attribute path. **Written only by the cover generator**, like 34 to 38.
  CoverMask = 40,
  // G90: ao, thickness, hue, age as four u8 unorms, parallel to Vertices.
  SwardVertex = 41,
  // **A tree's seat** (G201 stage 2; docs/experiments/tree-base-on-slopes.md, "Seating"; flora.md,
  // "The seat"): exactly one `ClusterFileSeat`, what a host seats an instance of the mesh by on the
  // ground under it — the farthest its stem's foot reaches from the origin across the level plane,
  // the collar ring's height, and the skirt's bottom (stage 1's). **Written only by a generator
  // whose mesh stands on the ground** (the flora's trees, a standing deadwood remain), like 34 to
  // 41, so every other container is the bytes it was; a reader without it seats nothing. Resident.
  Seat = 42,
  // **The perches a mesh declares** (A43; geometry.md, "Perches"; apps.md, "What a module can ask
  // the world"): one `ClusterFilePerch` per place the asset says a small animal may stand or land —
  // a glTF node named `perch...` or carrying `extras.perch` (assets.md, "Perches"), or a
  // generator's own — in the mesh's space. The first of a game module's supports, before a tree's
  // limbs and the top of a mesh's bounds. **Written only when a mesh declares one**, like 34 to 42,
  // so every other container is the bytes it was. Resident.
  Perches = 43,
  // **The far form of a rigid mesh** (G198; far_form.h; geometry.md, "The far form"): what the mesh
  // draws as once its radius projects under 128 pixels — its finest level with the pieces a level's
  // error covers left out and the rest simplified to it, a few levels of rising error. 44 is
  // exactly one `FarFormHeader`; 45 one `FarFormLevel` a level; 46 one `FarFormPart` a (level,
  // material); 47 the `FarFormVertex` the levels share; 48 their `u32` indices. Five kinds because
  // the format's rule is one fixed-size element per section. **Written only when the data carries
  // one**
  // (`ensure_far_form`, a rigid mesh: no skin, no morph, no motion contract, no impostor chain),
  // like 34 to 43, and no content build bakes one by default (it is baked on first offer); a reader
  // without them has no far form, and a host that wants one bakes it from the finest level, the
  // same bytes. Resident.
  FarForm = 44,
  FarFormLevels = 45,
  FarFormParts = 46,
  FarFormVertices = 47,
  FarFormIndices = 48,
  // **What an imported glTF says beyond the metallic-roughness core** (roadmap G2; assets.md,
  // "Tangents, a second UV set and vertex colours", "Lights and cameras"). 49 the `VertexExtra` per
  // vertex (tangent, second UV, colour), parallel to `Vertices`; 50 a `ClusterFileUv1Slots` per
  // material, the images its slots read through the second UV set; 51 the file's punctual lights
  // and 52 its cameras, as `ClusterFileLight` and `ClusterFileCamera` in the mesh's space. **Each
  // is written only when the source has one**, so every other container keeps its bytes. 49 is not
  // in a streamed read (no page uploads it yet); 50 to 52 are resident.
  VertexExtra = 49,
  MaterialUv1 = 50,
  Lights = 51,
  Cameras = 52,
  // **The leaves a mesh declares** (S91; geometry.md, "Doors"; structures.md, "Leaves and
  // mullions"): one
  // `ClusterFileDoor` per leaf that turns on a hinge — a door's, a casement's — in the mesh's
  // space, where its description put it, so that a cached build and a fresh one hand a host the
  // same doors. **Written only when a mesh declares one**, like 34 to 52, so every other container
  // is the bytes it was. Resident.
  Doors = 53,
  // **The source's own content class** (C62; docs/content-classes.md, "How it travels through
  // derived data"; ADR-0073 decision 3): u8, `content_class::encode_classes`'s record — every
  // category it names with its ladder by name, the asset's levels, each classified material's,
  // by material name. The form is `foundation/content_class`'s, and this file keeps the bytes and
  // nothing else, so the containers and the load read one form through one module. It covers
  // what the cache key covers (the source's sidecar, and so the images embedded in the source),
  // never an external image's, a pack set's or a record's class. **Written only when some level
  // is above `none`**, so every unclassified container is the bytes it was; a reader that does
  // not know the kind skips it, which is the limit an engine built before C64 has. Resident.
  ContentClasses = 54,
  // **A dielectric's own reflectance** (R234; geometry.md, "A material's own reflectance";
  // assets.md, "Material extensions"): one `ClusterFileMaterialSpecular` per material, parallel to
  // `Materials` — what `KHR_materials_ior` and `KHR_materials_specular` stated, validated, and which
  // of the two the source stated. A section of its own because the material record's 64 bytes are
  // all spoken for. **Written only when some material states either**, or a transmission (R235) or
  // a clear coat (R469), like 49 to 54, so every other container is the bytes it was; a reader
  // without it draws every material at the extensions' defaults, which is what a material that
  // states neither is. Resident.
  MaterialSpecular = 55,
  // **The named parts of an imported glTF** (G225; geometry.md, "Named parts"; assets.md, "Named
  // parts"): what a picked pixel, a census and an edit name a node of the file by. 56 is one
  // `ClusterFileNamedPart` per part — the glTF node, its name and its `extras` as offsets into 58,
  // and the finest triangles it brought; 57 one `u32` per cluster, parallel to `ClusterMaterial`
  // and reordered with it, the part that cluster's triangles are (`k_no_named_part` for a cluster
  // of no named node); 58 the names and extras as NUL-terminated strings back to back. A cluster
  // is one part's at every level because the builders build one DAG a primitive and a primitive is
  // one node's, so the map needs no triangle-level record. **Written only when the source has two
  // named nodes or more that carry geometry**, all three together, so every other container is the
  // bytes it was. Resident.
  NamedParts = 56,
  ClusterNamedPart = 57,
  NamedPartStrings = 58,
  // **What a stand of leaves draws of its canopy** (G304; geometry.md, "Leaf area"): exactly one
  // `ClusterFileLeafArea`, the leaf area index of the canopy the mesh stands for and of the leaves
  // it draws. A light law that dims a canopy's base by the whole canopy needs both where the drawn
  // leaves cast shadows of their own, or their area is counted twice. A statement about the mesh
  // and not about its maker: a scanned or modelled stand may carry it. **Written only when the
  // canopy is above zero**, so every other container is the bytes it was; a reader without it takes
  // the scene's one number. Resident.
  LeafArea = 59,
  // **Which materials ask for masks from the mesh's own shape** (G335; geometry.md, "Shape
  // masks"): one `ClusterFileMaterialShape` per material, parallel to `Materials` — whether it
  // asks, and the radii and rays it asks with. The masks themselves are not here: they are a
  // derived node of their own beside the container (`shape_masks.h`), keyed by the container's
  // content hash, which this section is part of. **Written only when some material asks**, so every
  // other container is the bytes it was. Resident.
  MaterialShape = 60,
};

// One past the highest kind this build knows, which is how wide a by-kind table has to be.
inline constexpr u32 k_cluster_section_kinds = static_cast<u32>(ClusterSection::MaterialShape) + 1;

// Names the kinds this build knows, "unknown" for anything else; for diagnostics and for
// `engine-content info`.
const char* cluster_section_name(u32 kind) noexcept;

// The file header, memcpy'd in and out. 32 bytes.
struct ClusterFileHeader {
  char magic[4] = {'C', 'L', 'S', 'T'};
  u32 version = k_cluster_file_version;
  u32 flags = 0;
  u32 section_count = 0;
  u64 total_bytes = 0;
  u64 content_hash = 0;  // of every byte after the header
};

// One section record. 24 bytes.
struct ClusterFileSection {
  u32 kind = 0;  // a ClusterSection value
  u32 element_size = 0;
  u64 element_count = 0;
  u64 offset = 0;  // from the start of the file, a multiple of k_cluster_file_alignment
};

// The counts that are not arrays, as one single-element section so the table stays uniform.
struct ClusterFileScalars {
  u32 group_count = 0;
  u32 leaf_triangle_count = 0;
  u32 source_vertex_count = 0;
  u32 source_triangle_count = 0;
  u32 pad[4] = {0, 0, 0, 0};  // the quantization origin and step, as float bits
};

// The alpha word, `ClusterFileMaterial::alpha` (what was pad[7]): the glTF alpha mode in bits
// 0..1 (0 opaque, 1 mask, 2 blend, matching assets::k_alpha_*), "double sided" in bit 2, and the
// alpha cutoff as a unorm16 in bits 16..31 — a cutoff is compared against an 8-bit alpha
// channel, so 1/65535 of precision is more than the comparison can see, and packing it here is
// what keeps the record at 64 bytes. A zero word is opaque, single sided, cutoff 0, which is
// what a file written before the word existed reads.
u32 encode_alpha_word(u8 alpha_mode, bool double_sided, f32 alpha_cutoff) noexcept;
u8 alpha_word_mode(u32 word) noexcept;
bool alpha_word_double_sided(u32 word) noexcept;
f32 alpha_word_cutoff(u32 word) noexcept;
// **Foliage optics** (R164; renderer.md, "Foliage lit from both sides") in the word's bits 4..7 and
// 8..11: a two-sided material's diffuse transmittance as a share of its reflectance, and the share
// of its surface whose normals are a sphere's rather than the sheet's (a card of needles), each in
// fifteenths, the codes `gfx::set_foliage_optics` packs. Zero, which every older file holds, is a
// sheet that transmits nothing. `alpha_word_with_foliage` replaces the two codes and keeps the
// rest.
u32 alpha_word_with_foliage(u32 word, f32 transmit, f32 spread) noexcept;
f32 alpha_word_transmit(u32 word) noexcept;
f32 alpha_word_spread(u32 word) noexcept;

// The image slots that live in the record's padding are **one-based** — 0 is "no image", and
// slot n names image n - 1 — because a file written before they existed has zeros there and
// zero has to mean none. The two original slots keep their -1 convention; these convert.
inline u32 encode_optional_image(i32 index) noexcept {
  return index < 0 ? 0u : static_cast<u32>(index) + 1u;
}
inline i32 decode_optional_image(u32 slot) noexcept {
  return slot == 0 ? -1 : static_cast<i32>(slot - 1u);
}

// A material as the GPU wants it: 64 bytes, one cache line's half, indexed per cluster.
//
// The first 32 bytes are the original record and never move. The second 32 were `u32 pad[8]`
// and are now named, one field per word, so that **every one of them reads as "none" or "off"
// when it is zero** — which is exactly what an older file, whose padding was zero, gives:
//
//   pad[0]  metallic_roughness_image  one-based slot, 0 = none
//   pad[1]  occlusion_image           one-based slot, 0 = none
//   pad[2]  emissive_image            one-based slot, 0 = none
//   pad[3]  emissive.x                f32 bits
//   pad[4]  emissive.y
//   pad[5]  emissive.z
//   pad[6]  normal_scale              f32 bits; 0 leaves the normal map with nothing to do
//   pad[7]  alpha                     see encode_alpha_word above
//
// `base_color_image` and `normal_image` index ClusterFileData::image_paths, or are -1.
struct ClusterFileMaterial {
  Vec4 base_color{1.0f, 1.0f, 1.0f, 1.0f};
  f32 metallic = 1.0f;
  f32 roughness = 1.0f;
  i32 base_color_image = -1;
  i32 normal_image = -1;
  u32 metallic_roughness_image = 0;  // glTF packing: G roughness, B metallic
  u32 occlusion_image = 0;           // R ambient occlusion
  u32 emissive_image = 0;
  Vec3 emissive{0.0f, 0.0f, 0.0f};
  f32 normal_scale = 1.0f;
  u32 alpha = 0;
};

// Where one image's encoded bytes are, as the `Images` section records it. 24 bytes.
//
// `hash` is `core/hash`'s `hash_bytes` over those bytes. It is the dedup key the writer matches
// on (and then confirms with a comparison, because a 64-bit collision that swapped two textures
// would be invisible), and it is deliberately the *content* hash of the encoded file rather than
// an index: when the derived-data cache grows texture derivatives of its own (plan 07 §7.3), the
// entry for this image is addressed by exactly this number, and a container already says what to
// ask for.
//
// A zero `bytes` is an image the container does not carry — an external file, named by
// `image_paths[i]` — which is also what an all-zero record means, so a reader needs no flag.
struct ClusterFileImage {
  u64 hash = 0;
  u64 offset = 0;  // into the ImageBytes payload
  u32 bytes = 0;   // 0: no bytes here; the image is the file image_paths[i] names
  // A **one-based** byte offset into `Strings` of a NUL-terminated media type ("image/png"), 0
  // meaning the source did not say — one-based for the same reason the record's image slots are:
  // zero is what a file written before the field existed carries, so zero has to mean none.
  u32 mime = 0;
};

// Where one image's **built** texture is, as the `Textures` section records it. 24 bytes.
//
// The content build turns every image a material samples into a `.tex` (domain/texture) addressed
// by `texture::texture_cache_key(source hash, options)`. This record is what the renderer needs to
// find that entry from the container alone: the options the image is built with (a function of
// the material slots that name it, `texture::options_for_roles`) and, for an image whose bytes
// this container carries, the source hash and the key themselves.
//
// **An image named by path records no hash and no key**, deliberately. The container is addressed
// by the glTF's bytes and its buffers (`assets::source_mesh_hash`), not by the image files beside
// it — which is why a texture can be repainted without rebuilding the mesh — so a key taken over a
// file's bytes at build time would go stale under the same container key, and a container that
// said so would be a function of something its key does not cover. A reader hashes the file and
// takes the key from the recorded options instead. Zero `options` is an image no material slot
// names, for which nothing is built.
struct ClusterFileTexture {
  u64 key = 0;          // the texture's cache key; 0 for an image named by path, or none wanted
  u64 source_hash = 0;  // hash_bytes over the embedded bytes the key was taken over; 0 likewise
  u32 options = 0;      // texture::pack_texture_options, or 0: no slot samples this image
  u32 roles = 0;        // texture::k_role_*: which material slots name the image
};

// One part of a generated tree, as section 35 records it (flora.md, "Motion attributes"). 32
// bytes, mesh space. A part is what bends as one: the trunk, a frond, a branch. Its `pivot` is
// where it meets its parent (the trunk's is its base), `direction` the unit direction it leaves
// the pivot in at rest, `length` its arc length root to tip, and `parent` the part it hangs from,
// `k_motion_no_parent` for the root. Parents come before their children, so a pass over the table
// in order meets every parent first.
inline constexpr u32 k_motion_no_parent = 0xFFFFFFFFu;
struct ClusterFileMotionPart {
  Vec3 pivot;
  Vec3 direction;
  f32 length = 0.0f;
  u32 parent = k_motion_no_parent;
};

// One vertex's place in the motion contract, as section 36 records it: its part, and its bend
// weight as a 16-bit unorm — 0 at the part's root, 65535 at its tip, by arc length along the
// part. 4 bytes, parallel to `Vertices`.
struct ClusterFileMotionVertex {
  u16 part = 0;
  u16 weight = 0;
};

struct ClusterFileSwardVertex {
  u8 ao = 255;
  u8 thickness = 128;
  u8 hue = 128;
  u8 age = 0;
};
static_assert(sizeof(ClusterFileSwardVertex) == 4);

// **A tree's seat**, as section 42 records it (G201 stage 2; flora.md, "The seat"). 12 bytes, the
// mesh's own metres. `radius_m` is the farthest point of the stem's foot ring (every stem's, for a
// clump) from the origin across the level plane: the circle a host samples the ground on, in fixed
// world directions, whatever the instance's yaw. `rim_y_m` is the foot ring's lowest point, a few
// centimetres over the origin; `skirt_y_m` the skirt's bottom (stage 1's), below it: negative, and
// how far under the origin the stem reaches. A record whose radius is not positive is no seat.
struct ClusterFileSeat {
  f32 radius_m = 0.0f;
  f32 rim_y_m = 0.0f;
  f32 skirt_y_m = 0.0f;
};

// **A stand's leaf area**, as section 59 records it (G304). 4 bytes, both in hundredths of a leaf
// area index: one-sided leaf area over the ground the mesh stands on, square metres a square metre.
// `canopy_centi` is the canopy the mesh stands for, `drawn_centi` what its finest form's own leaves
// come to. Two numbers and not their difference, because a law takes the first where the drawn
// leaves cast nothing and the second off it where they do. Drawn may pass canopy (a dense form of a
// thin stand): then nothing is left undrawn. A canopy of zero is no record. A u16 holds 655.35,
// where the grassland survey the light law cites ends at 5.0 (`renderer.sward.canopy_lai`).
struct ClusterFileLeafArea {
  u16 drawn_centi = 0;
  u16 canopy_centi = 0;
};

// The record of a drawn and a canopy leaf area index, rounded to hundredths and held to the u16;
// a canopy that is not above zero is no record.
inline ClusterFileLeafArea make_leaf_area(f64 drawn, f64 canopy) noexcept {
  const auto centi = [](f64 lai) noexcept {
    if (!(lai > 0.0)) return u16{0};
    return static_cast<u16>(lai < 655.0 ? lai * 100.0 + 0.5 : 65500.0);
  };
  const u16 whole = centi(canopy);
  return whole == 0 ? ClusterFileLeafArea{} : ClusterFileLeafArea{centi(drawn), whole};
}

// **A perch**, as section 43 records it (A43; geometry.md, "Perches"). 32 bytes, the mesh's own
// space: where a small animal may stand (`position`, on the surface), which way is up there (`up`,
// unit), and how large a foot it holds (`size_m`: about the diameter of the branch or the width of
// the ledge). `flags` is zero, the next field's place. A record whose size is not positive, or
// whose `up` is not unit within 1e-3, is refused by the reader.
struct ClusterFilePerch {
  Vec3 position{};
  Vec3 up{0.0f, 1.0f, 0.0f};
  f32 size_m = 0.0f;
  u32 flags = 0;
};

// **A leaf on a hinge**, as section 53 records it (S91; geometry.md, "Doors"). 48 bytes, the mesh's
// own space, metres. `pivot` is the hinge line's foot, on the face of the frame the leaf opens
// toward; `shut` the unit direction, on the ground, from the hinge to the free edge with the leaf
// shut; `swing` the unit direction it turns toward (perpendicular to `shut`: a quarter turn open,
// the leaf points along it). At an angle `a` from shut the leaf runs along
// `cos a * shut + sin a * swing` and its thickness lies behind its face along
// `sin a * shut - cos a * swing`. `width_m`, `height_m` and `thickness_m` are the leaf's own,
// `opening` the index of the opening in the description that declared it, `open_deg` the angle
// the description stands it at (0 to 180), and `flags` `k_door_flag_*`. A record whose sizes are
// not positive and finite or past `k_door_max_size_m`, whose directions are not unit and
// perpendicular within 1e-3, or whose angle is out of range is refused by the reader.
inline constexpr u16 k_door_flag_door = 1u << 0;  // a door's leaf; without it, a casement's
// The largest width, height or thickness a leaf may have: 12 m, so a leaf's far edge
// (`sqrt(w*w + t*t)` from its hinge) is within the 17 m a host's swing test assumes when it tries
// the arc every degree (scene_collision.md, "Doors"), and a host's box is never infinite.
inline constexpr f32 k_door_max_size_m = 12.0f;
// The most records section 53 may hold: 512, two leaves (a pair) for each of the 256 openings a
// building's description may declare, and a host makes a box and a body a record (geometry.md,
// "Doors").
inline constexpr u32 k_door_max_records = 512;
// The farthest a file that declares doors may hold its position grid from the mesh's origin, on
// any axis, at either corner: 131072 m (2^17). A float has 24 bits and a hinge needs about a
// centimetre, so past 2^17 m a float cannot place one, and a pivot bounded by a grid any larger
// could stand a world away from the house that declares it (geometry.md, "Doors").
inline constexpr f32 k_door_max_reach_m = 131072.0f;
inline constexpr u16 k_door_flag_paired = 1u << 1;  // one of a pair hung in one opening
struct ClusterFileDoor {
  Vec3 pivot{};
  f32 shut_x = 1.0f, shut_z = 0.0f;
  f32 swing_x = 0.0f, swing_z = 1.0f;
  f32 width_m = 0.0f;
  f32 height_m = 0.0f;
  f32 thickness_m = 0.0f;
  u32 opening = 0;
  i16 open_deg = 0;
  u16 flags = 0;
};

// The images a material's slots read through the **second** UV set (`TEXCOORD_1`), as section 50
// records them (G2). 24 bytes, parallel to `Materials`, indexed by `k_slot_*`, each one-based like
// `ClusterFileMaterial`'s optional slots (0: this slot reads no image through the second set). A
// slot named here is **absent** from the material's own record, which is the first set's: a reader
// that does not know the section draws the material as it drew before the second set was read,
// without the map, rather than with the map on the wrong UVs.
struct ClusterFileUv1Slots {
  u32 images[5] = {0, 0, 0, 0, 0};
  u32 flags = 0;
};

// What a material states of its own reflectance, as section 55 records it (R234). 24 bytes,
// parallel to `Materials`. `extensions` holds `assets::k_ext_ior` and `k_ext_specular` (bits 1 and
// 2) for whichever the source stated; the numbers are the importer's, validated
// (`assets::Material::ior`, `specular`, `specular_color`), and a material that stated neither holds
// the extensions' defaults — 1.5, 1 and white — which draw what it always drew.
//
// **R235 adds 8 bytes, written only where they say something**: `transmission` is
// `KHR_materials_transmission`'s factor (0..1, validated by the importer; `extensions` then holds
// `k_material_specular_transmission`, `assets::k_ext_transmission`'s bit 4), and **R469's
// `clear_coat`** is `KHR_materials_clearcoat`'s two factors (`pack_clear_coat`; `extensions` then
// holds `k_material_specular_clear_coat`, `assets::k_ext_clearcoat`'s bit 3), zero in every record
// without one — the word R235 wrote as zero and kept for the transmission map's stage, which will
// need another. The section is written when any material states its own reflectance, a transmission
// or a coat of strength over zero, in **32-byte records only when some material of the file states
// one of the last two**, and in the 24-byte records it always had otherwise (the first 24 bytes of
// each), so a file whose materials state neither is the bytes it was under the key it had — the
// source hash takes its tags (`KHRTRAN1`, `KHRCOAT1`; assets.md, "Material extensions") exactly
// when the records grow. A reader takes either size; a 24-byte record reads as no transmission and
// no coat.
struct ClusterFileMaterialSpecular {
  u32 extensions = 0;
  f32 ior = 1.5f;
  f32 specular = 1.0f;
  Vec3 color{1.0f, 1.0f, 1.0f};
  f32 transmission = 0.0f;
  u32 clear_coat = 0;  // pack_clear_coat's
};
// The record's size with no transmission and no coat stated, as written before R235 and since by
// every file whose materials state neither.
inline constexpr u32 k_material_specular_record_v1 = 24;
inline constexpr u32 k_material_specular_clear_coat = 1u << 3;    // assets::k_ext_clearcoat
inline constexpr u32 k_material_specular_transmission = 1u << 4;  // assets::k_ext_transmission
// A coat's strength (low half) and roughness (high half), each 0..1 in 65535ths; a NaN packs as 0.
inline constexpr u32 pack_clear_coat(f32 factor, f32 roughness) noexcept {
  const f32 f = factor > 0.0f ? (factor < 1.0f ? factor : 1.0f) : 0.0f;
  const f32 r = roughness > 0.0f ? (roughness < 1.0f ? roughness : 1.0f) : 0.0f;
  return static_cast<u32>(f * 65535.0f + 0.5f) | (static_cast<u32>(r * 65535.0f + 0.5f) << 16u);
}
inline constexpr f32 clear_coat_factor(u32 word) noexcept {
  return static_cast<f32>(word & 0xffffu) / 65535.0f;
}
inline constexpr f32 clear_coat_roughness(u32 word) noexcept {
  return static_cast<f32>(word >> 16u) / 65535.0f;
}

// What a material asks of its mesh's shape (`ClusterSection::MaterialShape`; G335). 16 bytes,
// parallel to `Materials`. `flags` is `k_material_shape_asks` or 0; a material that does not ask
// holds zeros. The radii are metres in the mesh's own space, the lengths the masks are measured
// over (shape_masks.h has the definitions), and `rays` the size of the openness's fixed set of
// directions over the whole sphere, half of which are above any one face. A reader refuses an ask
// outside the ranges: the radii decide how much of a mesh a point walks.
struct ClusterFileMaterialShape {
  u32 flags = 0;
  f32 curvature_radius_m = 0.0f;
  f32 openness_radius_m = 0.0f;
  u32 rays = 0;
};
inline constexpr u32 k_material_shape_asks = 1u;
inline constexpr f32 k_shape_radius_min_m = 0.001f;
inline constexpr f32 k_shape_radius_max_m = 10.0f;
inline constexpr u32 k_shape_rays_min = 8;
inline constexpr u32 k_shape_rays_max = 1024;
// What a material that says only that it asks gets: the bevel of a worn edge, the cover's own
// crevice radius (`CoverGrowth::crevice_radius_m`), and twice the cover's rays, a vertex being read
// by itself where the cover smooths its mask. Choices, not measurements (geometry.md).
inline constexpr f32 k_shape_curvature_radius_m = 0.02f;
inline constexpr f32 k_shape_openness_radius_m = 0.6f;
inline constexpr u32 k_shape_rays = 64;
// Whether a record is one a build can solve: it does not ask, or asks within the ranges above.
bool material_shape_valid(const ClusterFileMaterialShape& shape) noexcept;

// A punctual light the glTF declares (`KHR_lights_punctual`), as section 51 records it (G2). 80
// bytes. In the mesh's space, like the positions: `position` the node's world translation,
// `direction` its world -z normalized (where a spot or directional light points). `type` is
// `k_light_*`; `color` linear RGB; `intensity` the file's own number in its own units (candela for
// a point or spot light, lux for a directional one, as the extension defines them); `range` 0 for
// none; the cone angles in radians (a spot light's only). `name` is the light's name, NUL-padded
// and cut at 23 bytes (the field holds 24; a camera's holds 32).
inline constexpr u32 k_light_directional = 0;
inline constexpr u32 k_light_point = 1;
inline constexpr u32 k_light_spot = 2;
struct ClusterFileLight {
  Vec3 position{};
  u32 type = k_light_point;
  Vec3 direction{0.0f, 0.0f, -1.0f};
  f32 range = 0.0f;
  Vec3 color{1.0f, 1.0f, 1.0f};
  f32 intensity = 1.0f;
  f32 inner_cone = 0.0f;
  f32 outer_cone = 0.0f;
  char name[24] = {};
};

// A camera the glTF declares, as section 52 records it (G2). 80 bytes. `position` and `rotation`
// (a unit quaternion, x y z w) are the node's world placement in the mesh's space, the camera
// looking down its -z with +y up as glTF defines it. `type` is `k_camera_*`: a perspective one
// has `yfov` (radians) and `aspect` (0 where the file leaves it to the viewport), an orthographic
// one `xmag` and `ymag` in the same two places. `zfar` 0 is an infinite projection.
inline constexpr u32 k_camera_perspective = 0;
inline constexpr u32 k_camera_orthographic = 1;
struct ClusterFileCamera {
  Vec3 position{};
  u32 type = k_camera_perspective;
  Vec4 rotation{0.0f, 0.0f, 0.0f, 1.0f};
  f32 yfov_or_xmag = 0.0f;
  f32 aspect_or_ymag = 0.0f;
  f32 znear = 0.0f;
  f32 zfar = 0.0f;
  char name[32] = {};
};

// One part's thickness, as section 37 records it (flora.md, "The structural table"). 16 bytes.
// `part` is the part's id in section 35, the records in ascending id and so parents first; the
// part's axis is the segment from its `pivot` along its `direction` for its `length`, and its
// radius is linear from `base_radius` at the pivot to `tip_radius` at the far end — exactly for a
// part flagged `k_structural_straight`, and as its rest tangent's segment for one that curves.
inline constexpr u32 k_structural_load_bearing = 1u;  // trunk or major limb: a structure may hang
                                                      // from it; its base radius is at least the
                                                      // species' declared minimum
inline constexpr u32 k_structural_straight = 2u;      // its axis is the segment, to the millimetre
inline constexpr u32 k_structural_collider = 4u;      // stops a walker though nothing hangs from
                                                      // it: a shrub's stout stem (flora.md,
                                                      // "The shrub")
inline constexpr u32 k_structural_foliage = 8u;       // carries leaves or needles: a walker's push
                                                      // reaches it as far as its leaves stand
                                                      // out, not its wood alone (flora.md, "The
                                                      // structural table"; A45)
inline constexpr u32 k_structural_full_sway = 16u;    // load-bearing yet it sways as its class
                                                      // does: carrying load is not being held still
                                                      // (flora.md, "The structural table"; A45)
struct ClusterFileStructuralPart {
  u32 part = 0;
  f32 base_radius = 0.0f;
  f32 tip_radius = 0.0f;
  u32 flags = 0;
};

// One authored level of a tree's impostor chain (section 38). `kind` is 1 for a branch-group level
// (one card a sub-tree merged `merge` orders up its twigs) and 2 for the whole-tree star;
// `material` draws it, its base colour and normal images the atlas of `columns` x `rows` tiles of
// `tile_px`; `groups` its cards (planes); `error` the mesh-space error its clusters carry, the
// larger of `parallax` (the farthest the geometry a card stands for lies from the card) and `texel`
// (half a baked texel on the largest card).
struct ClusterFileImpostor {
  u32 kind = 0;
  u32 merge = 0;
  u32 material = 0;
  u32 groups = 0;
  u32 tile_px = 0;
  u32 columns = 0;
  u32 rows = 0;
  f32 error = 0.0f;
  f32 parallax = 0.0f;
  f32 texel = 0.0f;
  // R91: the level's **coverage error** (metres; what drawing it instead of the finer form changes
  // at the pixel, the cut's foliage term) and the measured difference it was taken from (0..1: the
  // silhouette's and the colour's over a ring of views; flora.md, "The coverage bake"). Zero in a
  // container written before them, which carries no coverage section either.
  f32 coverage = 0.0f;
  f32 difference = 0.0f;
};

// **A named part** (G225), as section 56 records it: a node of the source that carries geometry
// and has a name. 16 bytes. `name` and `extras` are byte offsets into section 58; `extras` is
// `k_no_named_part_extras` for a node whose file states none, and otherwise the node's `extras` as
// the file's own JSON text, kept and never interpreted. `triangles` is what its primitives brought
// to the finest level.
struct ClusterFileNamedPart {
  u32 node = 0;
  u32 name = 0;
  u32 extras = ~u32{0};
  u32 triangles = 0;
};
inline constexpr u32 k_no_named_part = ~u32{0};         // section 57: a cluster of no named node
inline constexpr u32 k_no_named_part_extras = ~u32{0};  // section 56: a node with no `extras`
// A part's name and extras out of section 58 (empty for an offset past it or none).
std::string_view named_part_string(std::span<const u8> strings, u32 offset) noexcept;

static_assert(sizeof(ClusterFileNamedPart) == 16, "a cluster file named part is 16 bytes");
static_assert(sizeof(ClusterFileHeader) == 32, "the cluster file header is 32 bytes on the wire");
static_assert(sizeof(ClusterFileMotionPart) == 32, "a cluster file motion part is 32 bytes");
static_assert(sizeof(ClusterFileMotionVertex) == 4, "a cluster file motion vertex is 4 bytes");
static_assert(sizeof(ClusterFileStructuralPart) == 16,
              "a cluster file structural part is 16 bytes");
static_assert(sizeof(ClusterFileImpostor) == 48, "a cluster file impostor record is 48 bytes");
static_assert(sizeof(ClusterFilePerch) == 32, "a cluster file perch is 32 bytes");
static_assert(sizeof(ClusterFileDoor) == 48, "a cluster file door is 48 bytes");
static_assert(sizeof(ClusterFileUv1Slots) == 24, "a material's second-UV slots are 24 bytes");
static_assert(sizeof(ClusterFileMaterialSpecular) == 32,
              "a material's reflectance record is 32 bytes");
static_assert(sizeof(ClusterFileMaterialShape) == 16, "a material's shape record is 16 bytes");
static_assert(static_cast<u32>(ClusterSection::MaterialShape) >
                  static_cast<u32>(ClusterSection::NamedPartStrings),
              "the kinds are append-only, and k_cluster_section_kinds counts from the highest");
static_assert(sizeof(ClusterFileLight) == 80, "a cluster file light is 80 bytes");
static_assert(sizeof(ClusterFileCamera) == 80, "a cluster file camera is 80 bytes");
static_assert(sizeof(ClusterFileSection) == 24, "a cluster file section record is 24 bytes");
static_assert(sizeof(ClusterFileScalars) == 32, "the cluster file scalars section is 32 bytes");
static_assert(sizeof(ClusterFileMaterial) == 64, "ClusterFileMaterial is a 64-byte GPU record");
static_assert(sizeof(ClusterFileImage) == 24, "a cluster file image record is 24 bytes");
static_assert(sizeof(ClusterFileTexture) == 24, "a cluster file texture record is 24 bytes");

// One image's bytes as a caller holds them: the encoded file (PNG or JPEG, undecoded) and the
// media type the source stated, if it stated one. `bytes` is empty for an image that lives in a
// file of its own, which `ClusterFileData::image_paths` names.
struct ClusterImage {
  std::string mime_type;
  Vector<u8> bytes;
};

// Everything one file holds. `cluster_material` is empty or one entry per cluster; the image
// paths are as the source named them (relative to the source file), and an image the source
// embedded has an empty path and its bytes in `images` instead. One of a material pack is
// `pack:<path>`, under whatever folder the reading host's pack is in and never beside the source
// (`materials::image_file`).
//
// `images` is empty or parallel to `image_paths`: entry *i* carries image *i*'s encoded bytes
// when the source embedded them, and is empty when the image is the file `image_paths[i]` names.
// **That is what makes a container self-sufficient for drawing**: a GLB keeps its textures inside
// itself, so a container that recorded only their (empty) paths drew untextured, and the same
// mesh looked different depending on whether it came from the source or from the cache. It is
// empty for every container written before the sections existed, which draws exactly as it did.
//
// `source_path` is the mesh this was built from, exactly as it was given to the builder, so a
// reader resolves those relative image paths against its directory. It is empty in a file
// written before the section existed and in one built from bytes with no file behind them; a
// reader with nothing to fall back on resolves the image paths against the container's own
// directory instead.
//
// `source_hash` and `build_key` are that source's identity: the hash of its bytes
// (`assets::source_mesh_hash`) and `cluster_cache_key` over it and the build options. They are
// what an incremental build compares against before deciding a container is up to date, and
// they are zero when nothing recorded them.
struct ClusterFileData {
  ClusterLodMesh mesh;
  // The streaming page table over `mesh`, empty in a container built without one. When it is
  // there, the mesh's clusters are in page order — coarse to fine, group by group — rather than
  // in the builders' leaves-first order.
  ClusterPages pages;
  Vector<u32> cluster_material;
  Vector<ClusterFileMaterial> materials;
  Vector<std::string> image_paths;
  Vector<ClusterImage> images;  // empty, or parallel to image_paths
  // Empty, or parallel to image_paths: where each image's built texture is (`ClusterFileTexture`).
  // Empty in a container written before cache version 14, which draws every image by decoding it.
  Vector<ClusterFileTexture> textures;
  // Empty, or parallel to materials: how each material's slots read their images. Empty in a
  // container written before cache version 15; `cluster_material_sampling` reads either.
  Vector<ClusterFileMaterialSampling> material_sampling;
  std::string source_path;
  u64 source_hash = 0;
  u64 build_key = 0;
  // What generated the mesh (section 34), all three empty for a mesh that was imported: the
  // generator, what it made, and the canonical JSON of the parameters it made it from.
  std::string generator;
  std::string generator_kind;
  std::string generator_params;
  // The motion contract (sections 35 and 36), both empty for a rigid mesh: the parts table, and
  // empty or one record per entry of `mesh.mesh.vertices`. Written only when `motion_parts` is
  // not empty, so a mesh without them is the bytes it was before the sections existed.
  Vector<ClusterFileMotionPart> motion_parts;
  Vector<ClusterFileMotionVertex> motion_vertices;
  // The structural table (section 37), empty for a mesh whose generator emits none; every record
  // names a part of `motion_parts`. Written only when not empty.
  Vector<ClusterFileStructuralPart> structural_parts;
  // The impostor chain (section 38), empty for a mesh whose generator builds none; every record
  // names one of `materials`. Written only when not empty.
  Vector<ClusterFileImpostor> impostors;
  // The coverage errors (section 39): empty, or one `pack_lod_coverage` word per cluster, parallel
  // to `cluster_material`. Written only when not empty.
  Vector<u32> lod_coverage;
  // The cover mask (section 40), empty for every mesh but a cover's companion; one packed word per
  // host vertex. Written only when not empty.
  Vector<u32> cover_mask;
  Vector<ClusterFileSwardVertex> sward_vertices;
  // The seat (section 42): a radius of zero for every mesh that does not stand on the ground.
  // Written only when the radius is positive.
  ClusterFileSeat seat{};
  bool has_seat() const noexcept { return seat.radius_m > 0.0f; }
  // The leaf area the mesh states (section 59, G304): a canopy of zero for every mesh that states
  // none. Written only when the canopy is above zero.
  ClusterFileLeafArea leaf_area{};
  bool has_leaf_area() const noexcept { return leaf_area.canopy_centi != 0; }
  // The perches the mesh declares (section 43), in the mesh's space; empty for most. Written only
  // when not empty.
  Vector<ClusterFilePerch> perches;
  // The far form (sections 44 to 48): empty for a mesh whose build baked none. Written only when
  // not empty.
  FarForm far_form;
  // An imported glTF's second-UV slots (section 50, empty or parallel to `materials`), lights (51)
  // and cameras (52); each written only when not empty (G2). The per-vertex tangent, second-UV and
  // colour records are `mesh.mesh.extra` (section 49).
  Vector<ClusterFileUv1Slots> material_uv1;
  // Section 55 (R234): each material's stated reflectance, parallel to `materials`; empty when no
  // material states KHR_materials_ior or KHR_materials_specular.
  Vector<ClusterFileMaterialSpecular> material_specular;
  // What each material asks of the mesh's shape (`ClusterSection::MaterialShape`, G335), parallel
  // to `materials`; empty when none asks. An importer or a generator fills it alike.
  Vector<ClusterFileMaterialShape> material_shape;
  Vector<ClusterFileLight> lights;
  Vector<ClusterFileCamera> cameras;
  // The leaves the mesh declares (section 53, S91), in the mesh's space; empty for most. Written
  // only when not empty.
  Vector<ClusterFileDoor> doors;
  // The source's own class (section 54), `content_class::encode_classes`'s bytes: empty for every
  // source that is not classified, and written only when not empty (C62).
  Vector<u8> content_classes;
  // The named parts (sections 56 to 58, G225): the table, empty or one part per entry of
  // `named_parts` for each cluster (`k_no_named_part` for none), and the strings the table's
  // offsets name. All three empty for a source with fewer than two named nodes, and written only
  // when `named_parts` is not empty.
  Vector<ClusterFileNamedPart> named_parts;
  Vector<u32> cluster_named_part;
  Vector<u8> named_part_strings;
};

// Part `part`'s name and extras (empty for none), and cluster `cluster`'s part
// (`k_no_named_part` for a cluster of no named node and for a container with none).
std::string_view named_part_name(const ClusterFileData& data, u32 part) noexcept;
std::string_view named_part_extras(const ClusterFileData& data, u32 part) noexcept;
u32 named_part_of_cluster(const ClusterFileData& data, u32 cluster) noexcept;

// Whether a container's mesh is one a far form is baked for (G198; geometry.md, "The far form"): a
// rigid mesh — no skin, no morph channels, no motion contract (it sways) and no impostor chain (it
// has a far form of its own) — with finest triangles. Measured from the data, never asked of the
// generator that made it.
bool far_form_applies(const ClusterFileData& data) noexcept;
// Bakes `data.far_form` when it applies and is empty; true when the data then has one. A failed
// bake leaves it empty and says why in `error`.
bool ensure_far_form(ClusterFileData& data, std::string* error = nullptr);

// Material `material`'s sampling record, or the default one (repeat, linear, no transform,
// occlusion strength 1) when the container carries none — which is what every container written
// before section 33 is, and what glTF says a texture with no sampler and no transform reads as.
inline ClusterFileMaterialSampling cluster_material_sampling(const ClusterFileData& data,
                                                             u32 material) noexcept {
  return material < data.material_sampling.size() ? data.material_sampling[material]
                                                  : ClusterFileMaterialSampling{};
}

// Writes the file through io::publish_file, so a reader sees the old bytes or the new ones and
// never a mix, and a file there that someone holds and that is already these bytes is a success
// (F33); one of other bytes is retried, up to 160 ms short waits first, on the calling thread.
// Parent directories are not created. Returns false and fills `error`.
bool write_cluster_file(std::string_view path, const ClusterFileData& data,
                        std::string* error = nullptr);

// Reads a file written by `write_cluster_file`. `out` is replaced, and left empty on failure:
// an unreadable file, a truncated one, the wrong magic or version, a section that runs past the
// end, a content hash that does not match, a missing required section, or inconsistent counts.
bool read_cluster_file(std::string_view path, ClusterFileData& out, std::string* error = nullptr);

// The same from bytes already in memory (a mapping, a cache entry, a download).
bool read_cluster_file_memory(std::span<const u8> bytes, ClusterFileData& out,
                              std::string* error = nullptr);

// The content hash the writer stores in the header, computed without writing anything.
u64 cluster_file_hash(const ClusterFileData& data);

// What the images of a container come to, for whoever reports on one. The dedup is the writer's,
// so these are the numbers the file has (or would have): `distinct` blobs take `bytes`, and
// `deduplicated` image slots are served by an earlier slot's bytes. Reading a container back and
// summarizing it gives what building it gave, because identical bytes hash the same either way.
struct ClusterImageSummary {
  u32 count = 0;         // images the container names at all
  u32 embedded = 0;      // of those, how many carry their bytes here
  u32 distinct = 0;      // distinct blobs among them
  u32 deduplicated = 0;  // embedded - distinct
  u64 bytes = 0;         // what the distinct blobs take
};
ClusterImageSummary summarize_cluster_images(const ClusterFileData& data);

// ---- the container as a random-access file (docs/plan/04-renderer.md §4.9) --------------------
//
// `read_cluster_file` answers "give me this mesh" and costs the whole file in host memory.
// Streaming needs the other half of that question: the small **always-resident** tables now, and
// the big per-page streams left on disk to be fetched a page at a time. This is that reader.
//
// What makes it possible is the format itself: a section is an array of one fixed-size element at
// a 16-byte aligned offset, and `build_cluster_pages` has already reordered the vertex,
// attribute, quantized and triangle streams so that **a page's slice of each is one contiguous
// run** ("Pages and streaming" in docs/subsystems/geometry.md). So a page's payload is three or
// four ranged reads of one file and not a gather, which is why `range()` is all a streamer needs
// on top of `io::FileHandle`.
//
// **What `open` does not check, and why.** The header, the section table, and every section's
// extent are validated exactly as a full read validates them, so nothing `range()` reports can
// fall outside the file. The header's **content hash is not** checked, because it covers every
// byte after the header and checking it means reading the file — which is the cost this reader
// exists to avoid. `header_hash()` hands the stored value to a caller that wants to compare it
// against a full read it made for other reasons, which is what the renderer does: its load reads
// the container once, hash and all, and opens this beside it to go on fetching pages after the
// merged streams have been released.
//
// Filling `resident` reads only the resident sections, by range. One of them is not small: the
// embedded image payload is the whole of a GLB's textures, and it is here because a container is
// a complete answer to "draw this mesh" and the textures are uploaded whole. That stops being
// true when the derived-data cache grows texture derivatives ([07 §7.3]).
class ClusterFileReader {
 public:
  ClusterFileReader() noexcept = default;
  ~ClusterFileReader() = default;
  ENGINE_NON_COPYABLE(ClusterFileReader);
  ClusterFileReader(ClusterFileReader&&) noexcept = default;
  ClusterFileReader& operator=(ClusterFileReader&&) noexcept = default;

  // Opens the container and reads its header and section table. `resident`, when given, is
  // replaced with everything **but** the paged streams: the cluster and LOD descriptors, the
  // level counts, the scalars and the 16-bit grid, the page table, the per-cluster material map,
  // the materials, the image paths, records and strings, the source path and the source identity.
  // `mesh.vertices`, `mesh.quantized`, `mesh.attributes`, `mesh.triangles`, `mesh.vertex_source`,
  // `mesh.skin` and `mesh.vertex_ids` come back **empty** however long they are in the file (the
  // ids' source does not: it is one word); `range()` is how to reach them. Returns false with
  // `error` and leaves the reader closed.
  bool open(std::string_view path, ClusterFileData* resident = nullptr,
            std::string* error = nullptr);
  void close() noexcept;
  bool valid() const noexcept { return file_.valid(); }

  const io::FileHandle& file() const noexcept { return file_; }
  const std::string& path() const noexcept { return file_.path(); }
  u64 header_hash() const noexcept { return content_hash_; }
  // How many elements of `kind` the container holds; zero for a kind it does not carry, which is
  // what an older container's page table or image records are.
  u64 element_count(ClusterSection kind) const noexcept;

  // The byte range of elements [first, first + count) of `kind`, for `io::FileHandle::read_at`.
  // False — leaving the outputs zero — when the container has no such section, when its elements
  // are not `element_size` bytes, or when the run runs past the section's end, so a caller may
  // ask about a section an older container does not carry and get an answer rather than a fault.
  // A `count` of zero is true with zero bytes: an empty run is a read a caller can skip.
  bool range(ClusterSection kind, u32 element_size, u64 first, u64 count, u64& offset,
             u64& bytes) const noexcept;

 private:
  io::FileHandle file_;
  u64 content_hash_ = 0;
  Vector<ClusterFileSection> sections_;        // as the file lists them, validated
  u32 by_kind_[k_cluster_section_kinds] = {};  // index into `sections_` plus one; 0 is absent
};

// Just the `SourceHash` section of a container, without rebuilding the mesh from it: the header,
// the section table, and the content hash are checked exactly as a full read checks them, and
// then the two words are taken out. Both are zero for a container that recorded no identity, so
// an incremental build treats such a file as stale rather than as a hit. Returns false, with
// `error`, when the file cannot be read or is not a container.
bool read_cluster_file_identity(std::string_view path, u64& source_hash, u64& build_key,
                                std::string* error = nullptr);

// ---- the derived-data cache (docs/plan/07-content-pipeline.md §7.3) -------------------------
//
// A mesh built from a source file is stored under a hash of everything that went into it, so a
// second build finds the answer instead of repeating the work, and a changed source, a changed
// build option, or a changed builder misses. The rules live here because `engine-content` and
// `engine-view` must agree on them byte for byte: what one writes, the other finds.

// Bumped whenever the builder or the container changes in a way that makes an old cache entry
// wrong. It is not the file format version: a cache miss is cheap, a wrong mesh is not.
// 3: the clusters of a cached container are laid out in streaming pages, which renumbers them.
// 4: a skinned source now carries a per-vertex `SkinBinding` stream, and the weld key includes
//    it, so an entry built before this is both missing the stream and welded differently.
// 5: 4 was the format's half of that and not the builders'. `weld_vertices` took the bindings as
//    an optional fourth stream, but neither `engine-content build` nor `engine-view --mesh`
//    passed them, so every container built at 4 from a skinned source was welded *without* the
//    binding in the key — two coincident vertices with different weights silently became one,
//    which is the defect that stream exists to prevent. Both builders pass it now, so an entry
//    built at 4 is wrong for a skinned mesh and merely re-keyed for a rigid one.
// 6: a container carries the bytes of the images its source embedded (sections 21 and 22). An
//    entry built at 5 from a GLB has none of them, so it draws that mesh untextured while the
//    glTF beside it draws it textured — the same mesh, two pictures, depending on whether the
//    cache was warm. Such an entry is not merely missing a section: it is the wrong answer.
// 7: the LOD simplifier is given the normals and the UVs as weighted attributes and is told
//    where the atlas seams are (`ClusterLodOptions::normal_weight`/`uv_weight`/`uv_seams`,
//    geometry.md "What the simplifier is given, and why"). Every entry built at 6 or earlier was
//    simplified in meshoptimizer's *permissive* mode with no attribute metric and no seam tags,
//    so on a fragmented atlas its coarse levels interpolate the texture across unrelated islands.
//    Such an entry is not missing anything the reader can add: its triangles are the wrong ones.
// 8: a source's morph targets become a per-vertex channel stream (sections 23..29), the weld key
//    includes a vertex's morph deltas, and `ClusterLodOptions::morph_seams` tags the pairs the
//    weld kept apart so permissive simplification does not merge them back. An entry built at 7
//    from a source with morph targets carries none of the stream *and* was welded without the
//    deltas in the key, which merged two coincident vertices that move differently — the same
//    class of defect version 5 fixed for skin weights.
// 9: normal cones are refit to the triangles as floats **and on the 16-bit grid** with
//    `k_cone_margin` of slack (geometry.md, "Normal cones"). An entry built at 8 carries
//    meshoptimizer's cutoff and apex, tight around its own float normals: a grid triangle the
//    rasterizers draw can sit outside that cone, and on a GCC or clang build at x86-64-v3 a
//    degenerate triangle's FMA residue may have widened it. Its cones are the wrong ones.
// 10: both builders repair UV-degenerate triangles before the weld (`uv_repair.h`, geometry.md
//    "UV-degenerate triangles: the repair"): a triangle whose UVs enclose no area is refolded into
//    the neighbouring island, or dropped when it is also thinner than a grid step. An entry built
//    at 9 from a source with such a triangle keeps an atlas island of zero texels that no LOD
//    level can sample, and its vertex and index streams differ from what a build makes now. A
//    source with none builds the same bytes as before and merely moves to a new cache path.
// 11: 8 was, like 4, the format's half and not the builders'. `weld_vertices` took the morph
//    channels as an optional stream, but neither `engine-content build` nor `engine-view --mesh`
//    passed them, so the weld renumbered every vertex while the channels kept the old numbers:
//    on any source whose weld moved a vertex — dropping an unreferenced one, merging a duplicate,
//    or only renumbering by first use, which is most indexed files — the deltas landed on
//    whichever vertex took the old number, and a delta whose old number was past the welded count
//    was dropped. MorphStressTest had its deltas wrong on 1,124 of its 1,528 vertices. Both
//    builders now call `assets::weld_vertices`, which hands the weld every stream `MeshData` owns,
//    so an entry built at 10 from a source with morph targets is the wrong mesh; a source without
//    any builds the same bytes and moves to a new cache path.
// 12: every mesh carries a canonical vertex id per cluster vertex (sections 30 and 31), from the
//    source's `_CANONICAL_ID` attribute or derived from a position weld of the source, and the
//    weld keys on it. An entry built at 11 has no ids at all, so a sidecar that names vertices
//    cannot be resolved against it; and one built from a source with authored ids was welded
//    without them, merging two coincident vertices the author named apart. A source without
//    authored ids welds exactly as before — a derived id is a function of the position — so its
//    geometry sections are byte-identical and only the two new sections differ.
// 13: the content build computes what its source says on every toolchain (ADR-0035; geometry.md
//    "The same bytes from every toolchain"): meshoptimizer, the builders and the import are
//    compiled without floating-point contraction, and the cone refit calls no C library function.
//    An entry built at 12 by GCC or Clang at x86-64-v3 is a different DAG from the one MSVC or any
//    v2 build makes from the same source — Suzanne 87 clusters where MSVC builds 88 — under the
//    same key, so a shared cache or a copied container handed one machine another's mesh. An
//    entry MSVC or a v2 build made at 12 is byte-identical to what a build makes now (checked on
//    eleven sources) and merely moves to a new cache path.
// 14: a container records, per image, where its built texture is (section 32, `Textures`;
//    docs/subsystems/texture.md). An entry built at 13 has no records, so the renderer would draw
//    it by decoding every image forever, and `engine-content build-all` would skip it forever
//    because its identity still matched. Its geometry sections are byte-identical to what a build
//    makes now; only the new section and the identity differ.
// 15: a container records how every material slot samples its image (section 33,
//    `material_sampling`: the glTF sampler's wraps and filters, `KHR_texture_transform`, the
//    occlusion strength), and each image's texture record asks for the mip chain to be filtered
//    with the edges its samplers wrap with (texture.md, "The mip chain"). An entry built at 14 has
//    neither: the renderer would draw it with repeat and linear filtering whatever the source
//    said, with no transform — a brick texture authored to tile at a scale of eight draws once —
//    and its records name textures whose mips were filtered with clamped edges. Its geometry
//    sections are byte-identical to what a build makes now; the new section, the texture records
//    and the identity differ.
// 16: both builders drop zero-area triangles before the UV repair (`zero_area_repair.h`,
//    geometry.md "Zero-area triangles: the repair"): a triangle with three distinct corners whose
//    positions span no area. `engine-content build` refused such a source outright, so it has no
//    container at 15; but the renderer's glTF path drew it, and an entry it built at 15 keeps the
//    triangle — its index stream and DAG differ from what either builder makes now under the same
//    key. A source with none builds the same bytes as before and merely moves to a new cache path.
// (2026-11-15, T147: the loose-island rule moved no version. `ClusterLodOptions::loose_islands`
//    is in the key when it is on, and every import sets it, so an imported mesh's entry from
//    before the rule is simply never read again; a mesh built without it keeps its key.)
// (2026-11-25, R234: section 55, a material's stated reflectance, moved no version either. A glTF
//    stating KHR_materials_ior or KHR_materials_specular takes a tag in its source hash
//    (`assets::source_mesh_hash`, "KHRSPEC1"), so its entry from before, which has no records and
//    would draw every dielectric at 4 %, is rebuilt; every other file keeps its key.)
// (2026-12-25, G346: holding the borders an import's parts share moved no version, as T147 moved
//    none. `ClusterLodOptions::part_borders` is in the key when it is on, and it is off unless it
//    is asked for, so an import that does not ask keeps its key, its entry and its bytes.)
// (2026-12-25, G348: nor did holding the open borders a file asks for. Such a file takes a tag in
//    `assets::source_mesh_hash`, "G348HOLD", so its entry from before is rebuilt; every other
//    file keeps its key and its bytes.)
// (2026-12-27, G351: a closed part held to its group's box moved no version either.
//    `ClusterLodOptions::bound_closed_parts` is in the key when it is on, beside the loose-island
//    rule it bounds, and it is off unless it is asked for, so an import that does not ask keeps its
//    key, its entry and its bytes.)
// (2026-12-27, G355: a grown island kept inside its source's box moved no version. The rule's own
//    constant in the key moved, from "loose02" to "loose03", so every mesh built with the rule,
//    which is every import, is rebuilt once, to the same bytes where no part had left the box; a
//    mesh built without it keeps its key.)
// 17: a group whose simplification came back empty is kept, terminal (2026-12-27, G353; geometry.md
//    "A group simplified to nothing"). An entry built at 16 from a mesh with such a group gives it a
//    parent error and nothing above it, so past that error it is drawn by nothing, and never where
//    it is alone on a page of a streamed mesh. Which meshes have one is known only by building
//    them, so no tag in a source hash can name them. A mesh with none builds the same bytes as
//    before and merely moves to a new cache path.
inline constexpr u32 k_cluster_cache_version = 17;

// The cache key: the source's content hash (`assets::source_mesh_hash`) mixed with the build
// options and the version above. `page_bytes` is the streaming page target the container was
// laid out with, 0 for a container with no page table — it is here because paging renumbers the
// clusters, so two page sizes are two different containers and an entry built with one is not
// the answer to a question that asked for the other.
u64 cluster_cache_key(u64 source_hash, const ClusterLodOptions& options, bool weld,
                      u32 page_bytes) noexcept;

// "<ddc_root>/clusters/<hash as 16 lower-case hex digits>.clusters".
std::string cluster_cache_path(std::string_view ddc_root, u64 hash);

// The repository's derived-data root: walks up from `start` (an executable's directory, say)
// to the first directory that holds an `AGENTS.md` and returns "<that>/ddc". Empty when there
// is no such directory, which is how a caller knows to ask for one explicitly.
std::string find_ddc_root(std::string_view start);

}  // namespace engine::geometry

#pragma once

// glTF 2.0 import (docs/plan/07-content-pipeline.md section 7.2): the interchange format every
// DCC tool and generator writes, turned into the plain mesh the cluster builders take.
//
// One file becomes one `MeshData`. The default scene (or scene 0) is traversed recursively,
// every primitive of every node's mesh is appended to a single vertex and index space with the
// node's world transform baked into the positions (and the inverse transpose into the normals),
// and each primitive keeps a range into `indices` plus its material. That is exactly the shape
// `geometry::build_clusters` and `geometry::build_cluster_lod` want: positions, indices, and an
// `AttributeSource` over the normals and UVs, which `attribute_source` below hands over.
//
// A **skinned** primitive is the one exception to the flattening, and it has to be: a skinned
// mesh's vertices are placed by its joints, so baking the mesh node's transform into them would
// apply the placement twice. Such a primitive keeps its positions and normals in **bind space**
// exactly as the accessors hold them, and the node transform that was not applied is recorded on
// the skin instead (`Skin::node_transform`). The per-vertex influences arrive as
// `geometry::SkinBinding`s in `MeshData::skin_bindings`, the joint hierarchy as `MeshData::nodes`,
// and the animation curves as `MeshData::animations`, all of which `domain/anim` turns into a
// `Skeleton`, a `Pose`, and a `Clip`.
//
// **Morph targets** arrive as `MeshData::morph`, one `geometry::MorphChannelSource` per (mesh,
// target) pair, with the POSITION and NORMAL deltas of every primitive of that mesh appended in
// the flattened vertex space; TANGENT deltas are ignored (the deform pass moves no tangent; a
// morphed vertex keeps its rest tangent). Default weights come from the node's `weights` if it has
// them and the mesh's otherwise, and an animation's `weights` channels arrive as `k_path_weights`
// curves whose `components` is the target count.
//
// **Canonical vertex ids** arrive as `MeshData::vertex_ids`, one `u32` per vertex, from the custom
// attribute `k_canonical_id_attribute` when the file carries it and from the base's own rule
// (`geometry::position_weld_ids`) when it does not; `MeshData::vertex_id_source` says which. They
// are what lets a file written beside the mesh name its vertices after the content build
// (docs/plan/07-content-pipeline.md §7.11), and the weld keys on them.
//
// **Tangents, a second UV set, vertex colours, more than four influences, the material extensions,
// lights and cameras** are read too (G2): see `MeshData` and `Material`.
//
// What this module deliberately does not do: decode image pixels (the bytes or the URI are
// handed on for foundation/image and the texture pipeline), touch the GPU, *evaluate* animations,
// skins or morphs (the curves and the deltas are read, never applied), or split the merged mesh
// back into parts. Draco and meshopt-compressed buffer views are not decoded either (the tree
// vendors no decoder), so such files fail to load with a sentence that says so.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/math.h>
#include <domain/geometry/cluster.h>
#include <domain/geometry/cluster_file.h>
#include <domain/geometry/material_sampling.h>
#include <domain/geometry/part_borders.h>
#include <domain/geometry/uv_repair.h>
#include <domain/geometry/zero_area_repair.h>

#include <span>
#include <string>
#include <string_view>

namespace engine::assets {

// The glTF vertex attribute an authoring tool writes a vertex's **canonical id** into: the name of
// the point of the base mesh this vertex stands for, shared by every duplicate of that point (the
// two sides of a UV seam, a hard edge, a skin-weight split) and different for two points that
// merely touch. The name is **reserved** by this engine; glTF requires an application's own
// attributes to start with an underscore, which is why it does.
//
// The accessor is SCALAR, with one id per vertex of the primitive, and one of: UNSIGNED_BYTE,
// UNSIGNED_SHORT or UNSIGNED_INT, not normalized — the glTF 2.0 core reserves UNSIGNED_INT for
// indices, but an id space past 65,536 needs it, and the importer takes it; or FLOAT holding whole
// numbers from 0 to 2^24, which is what a DCC tool that exports integer attributes as floats
// writes and is exact over that range. `geometry::k_no_vertex_id` (0xFFFFFFFF) is the statement
// "this vertex has no id", and a file may make it per vertex: a UNSIGNED_INT 0xFFFFFFFF or a FLOAT
// exactly -1 reads as `k_no_vertex_id` (G130: the authoring tools write -1 on every vertex that is
// not a point of the base, and accepting the reserved value confuses nothing). Such a vertex welds
// with nothing by id, exactly as a vertex of a primitive with no attribute. A signed or normalized
// type, another shape, a sparse accessor, a fraction, any other negative number or a count that
// differs from POSITION's fails the load with a sentence. In a file where
// some primitives carry it and some do not, the vertices of those that do not get
// `k_no_vertex_id`, and the mesh's ids are still `authored`.
inline constexpr const char k_canonical_id_attribute[] = "_CANONICAL_ID";

// glTF `alphaMode`, as the one byte `Material::alpha_mode` and the cluster container store it.
inline constexpr u8 k_alpha_opaque = 0;  // alpha is ignored
inline constexpr u8 k_alpha_mask = 1;    // alpha < alpha_cutoff is not drawn
inline constexpr u8 k_alpha_blend = 2;   // alpha weighs the surface against what is behind it

// The material extensions a file may state, as `Material::extensions` records which it did (G2;
// assets.md, "Material extensions"). Emissive strength is folded into `emissive`; the IOR and the
// specular factors are drawn (R234: the dielectric's own F0 and F90, brdf.slang), and so is the
// transmission factor (R235: a thin-walled pane seen through, under the traced tiers) and the clear
// coat's two factors (R469: a second lobe over the surface), each behind a renderer switch that is
// off by default; the others are read into `Material`'s fields and not drawn, because the engine's
// BSDF has no term for them (no volume, no sheen).
inline constexpr u32 k_ext_emissive_strength = 1u << 0;
inline constexpr u32 k_ext_ior = 1u << 1;
inline constexpr u32 k_ext_specular = 1u << 2;
inline constexpr u32 k_ext_clearcoat = 1u << 3;
inline constexpr u32 k_ext_transmission = 1u << 4;
inline constexpr u32 k_ext_volume = 1u << 5;
inline constexpr u32 k_ext_sheen = 1u << 6;
inline constexpr u32 k_ext_diffuse_transmission = 1u << 7;
// KHR_materials_specular's `specularTexture` or `specularColorTexture` (R234): the factors are
// drawn, these two are not read, and the import says so.
inline constexpr u32 k_ext_specular_textures = 1u << 8;
// KHR_materials_transmission's `transmissionTexture` (R235): the factor is drawn (a thin-walled
// pane seen through, renderer.md "Glass seen through"), the map is not read yet, and the import
// says so.
inline constexpr u32 k_ext_transmission_texture = 1u << 9;
// KHR_materials_clearcoat's `clearcoatTexture`, `clearcoatRoughnessTexture` or
// `clearcoatNormalTexture` (R469): the two factors are drawn, the three maps are not read, and the
// import says so.
inline constexpr u32 k_ext_clearcoat_textures = 1u << 10;
// The extensions above the engine reads into a record but does not draw.
inline constexpr u32 k_ext_not_drawn = k_ext_clearcoat_textures | k_ext_transmission_texture |
                                       k_ext_volume | k_ext_sheen | k_ext_specular_textures;

// Metallic-roughness material parameters. Texture slots are indices into MeshData::images, or
// -1 when the material has no such texture. A slot's texture reads TEXCOORD_0 there; one that
// reads **TEXCOORD_1** — by the reference's `texCoord` or by its `KHR_texture_transform`'s — is
// -1 there and its image is in `uv1_images[slot]` instead (G2), so every reader that knows one UV
// set keeps drawing the material as it did, without that map. Any other set is refused (-1 in
// both). Factors default to the glTF defaults.
//
// `sampling[slot]` (indexed by `geometry::k_slot_*`) is how that slot reads its image: the glTF
// sampler of the texture it names (wrap s and t, the filters; the glTF defaults, repeat and
// linear, for a texture with no sampler) and the reference's `KHR_texture_transform` (the
// identity when it has none). It is kept for a slot with no image too, at the defaults, so the
// array is always whole.
struct Material {
  std::string name;
  Vec4 base_color{1.0f, 1.0f, 1.0f, 1.0f};
  Vec3 emissive{0.0f, 0.0f, 0.0f};
  f32 metallic = 1.0f;
  f32 roughness = 1.0f;
  f32 normal_scale = 1.0f;  // normalTexture.scale: how far the map tilts the normal
  f32 alpha_cutoff = 0.5f;  // alphaCutoff, meaningful for k_alpha_mask
  i32 base_color_image = -1;
  i32 metallic_roughness_image = -1;  // glTF packing: G roughness, B metallic
  i32 normal_image = -1;              // tangent space, UNORM, xyz remapped to -1..1
  i32 occlusion_image = -1;           // R ambient occlusion
  i32 emissive_image = -1;
  // occlusionTexture.strength: occlusion = 1 + strength * (texel - 1); 1 where there is no map.
  f32 occlusion_strength = 1.0f;
  geometry::TextureSlotSampling sampling[geometry::k_material_slots];
  u8 alpha_mode = k_alpha_opaque;
  bool double_sided = false;
  // **How it places its texels** (T150; renderer.md, "Stochastic mesh materials"): the material's
  // `extras.sampling`, `"stochastic"` or `"tiled"` (the default, and what a material without the
  // key reads as) — the word a pack role's `sampling` key uses, in any case. Any other value is
  // ignored with a log line (`extras` is every tool's namespace, so nothing in it refuses a file).
  // Written as `geometry::k_material_sampling_stochastic` in the container's sampling record
  // (`cluster_file_material_sampling`); a container read back sets it from that flag.
  bool stochastic = false;  // in the padding after double_sided: the record keeps its size
  // **Foliage optics** (R164; renderer.md, "Foliage lit from both sides"), read on a double-sided
  // material only: the diffuse transmittance as a share of the reflectance, from
  // `KHR_materials_diffuse_transmission` (its factor t moves t of the diffuse into transmission:
  // the base colour factor is multiplied by 1 - t and the share is t / (1 - t), at most 1, so the
  // two never sum past the base colour; its colour factor and textures are not read), and the
  // share of normals that are a sphere's (no glTF field; an engine material set's `normal_spread`).
  f32 transmission = 0.0f;
  f32 normal_spread = 0.0f;
  // The images slots read through TEXCOORD_1, by `geometry::k_slot_*`, -1 for none (G2); such a
  // slot's sampling is `sampling[slot]` like any other's.
  i32 uv1_images[geometry::k_material_slots] = {-1, -1, -1, -1, -1};
  // Which `k_ext_*` the file stated for this material, and what the ones the BSDF does not draw
  // said (G2): read so a later BSDF has them and so the import can say what it left out.
  // `emissive_strength` is already folded into `emissive`.
  u32 extensions = 0;
  f32 emissive_strength = 1.0f;
  // KHR_materials_ior and KHR_materials_specular (R234; drawn, brdf.slang): the index of
  // refraction (1 or more, or 0 for the specular-glossiness mode; anything else reads as 1.5), and
  // the specular factor (0..1) and colour factor (0 or more per channel), validated as read. Their
  // two textures are not read (assets.md, "Material extensions").
  f32 ior = 1.5f;
  f32 specular = 1.0f;
  Vec3 specular_color{1.0f, 1.0f, 1.0f};
  // KHR_materials_clearcoat (R469): the coat's strength and its roughness, each 0..1, validated as
  // read; its three textures are not read.
  f32 clearcoat = 0.0f;
  f32 clearcoat_roughness = 0.0f;
  f32 transmission_factor = 0.0f;  // KHR_materials_transmission, not the foliage share above
  f32 thickness = 0.0f;            // KHR_materials_volume
  // **A projection by the surface's facing** (R236; assets.md, "A projection an imported material
  // asks for"): section 33's projection bits (`geometry::k_material_sampling_projected`, `_world`,
  // the tile in millimetres), 0 for none — from the material's `extras.projection` ("mesh" or
  // "world" in any case; "none" or no key asks nothing) and `extras.projection_tile_m` (metres a
  // repeat, rounded to whole millimetres, 0.001 to 65.535; 1 when absent). A value the engine does
  // not read is ignored with a log line, never refused. In the tail padding: the record keeps its
  // size.
  u32 projection = 0;
  // **Masks from the mesh's own shape** (G335; assets.md, "Masks an imported material asks for"):
  // the container's record as the material's `extras.shape_masks` asks for it, `true` for the
  // engine's defaults or an object naming any of `curvature_radius_m`, `openness_radius_m` and
  // `rays`; all zero for a material that does not ask. A value the engine does not read is ignored
  // with a log line, never refused.
  geometry::ClusterFileMaterialShape shape;
};

// An image referenced by a material, undecoded. `bytes` holds the encoded file for images that
// came from a GLB buffer view or a base64 data URI; `uri` names the file for external images,
// relative to the glTF file's directory. Decoding is foundation/image's job.
struct ImageRef {
  std::string name;
  std::string uri;
  std::string mime_type;  // "image/png", "image/jpeg"; empty when the file does not say
  Vector<u8> bytes;
};

// One glTF primitive as a range of MeshData::indices. `material` indexes MeshData::materials,
// or is -1 when the primitive has none; `skin` indexes MeshData::skins, or is -1 when the
// primitive's node had no skin — which is also what says whether its vertices were left in bind
// space or flattened to world space.
struct Primitive {
  u32 first_index = 0;
  u32 index_count = 0;
  i32 material = -1;
  i32 skin = -1;
  // Its node's `extras.hold_borders` is `true` or 1 (G348; docs/subsystems/content_build.md, "Held
  // borders"): the open borders of this primitive are held at every level (`open_border_locks`).
  bool hold_borders = false;
};

// **A named part** (G225; assets.md, "Named parts"): a node of the default scene that has a name
// and a mesh with triangles. `node` is its index in the file, `extras` its `extras` exactly as the
// file wrote them (the JSON text, never interpreted; empty when the node states none), and the
// triangles that are its are its primitives, `primitive_count` of them from `first_primitive` in
// MeshData::primitives — a run, because the walk appends one node's primitives together and no
// repair adds or removes a primitive.
struct NamedPart {
  std::string name;
  std::string extras;
  u32 node = 0;
  u32 first_primitive = 0;
  u32 primitive_count = 0;
};

// One node of the file's hierarchy, kept only when the file has skins or animations: a skeleton
// is a node subtree, and an animation channel names a node. `parent` is -1 for a root, and a
// node's parent always comes before it, so a single forward pass composes model transforms.
// `local` is the node's own TRS (the matrix form is decomposed), which is the bind pose for a
// joint, since glTF stores the bind pose as the nodes' own transforms.
struct Node {
  std::string name;
  Transform3 local;
  i32 parent = -1;
};

// A glTF skin: the joint palette a mesh's `SkinBinding` indices name, in the file's own order.
// `joints[i]` is an index into MeshData::nodes, and `inverse_bind[i]` takes a point from model
// space into joint i's space at bind, which is what turns a joint's animated model transform
// into a skinning matrix. glTF lets `inverseBindMatrices` be absent, in which case it is the
// identity for every joint; this fills the identity in rather than leaving the array short.
struct Skin {
  std::string name;
  Vector<i32> joints;         // into MeshData::nodes
  Vector<Mat4> inverse_bind;  // parallel to `joints`
  i32 skeleton_root = -1;     // the skin's `skeleton` node, or -1 when the file does not say
  // The world transform of the node that instanced this skin. glTF says a skinned mesh ignores
  // it — the joints place the vertices — so the importer does not bake it into the positions.
  // It is recorded because it is the only place the information survives, and a tool that wants
  // to plant a character where its author put it needs it.
  Mat4 node_transform = Mat4::identity();
};

// Animation sampler interpolation, as `AnimationSampler::interpolation` stores it.
inline constexpr u8 k_interp_linear = 0;  // lerp; slerp for a rotation
inline constexpr u8 k_interp_step = 1;    // hold the previous key
inline constexpr u8 k_interp_cubic = 2;   // CUBICSPLINE: in-tangent, value, out-tangent per key

// What an animation channel drives, as `AnimationChannel::path` stores it.
inline constexpr u8 k_path_translation = 0;
inline constexpr u8 k_path_rotation = 1;
inline constexpr u8 k_path_scale = 2;
// glTF's `weights` path: one float per morph target of the channel's node's mesh, per key. The
// channel's `morph_channel` says which of `MeshData::morph` the first of those floats drives.
inline constexpr u8 k_path_weights = 3;

// One keyframe curve. `times` is seconds, strictly increasing; `values` holds `components` floats
// per key for LINEAR and STEP (3 for a translation or a scale, 4 for a rotation quaternion, and
// **one per morph target** for a `weights` curve) and three times that for CUBICSPLINE, which
// stores in-tangent, value, and out-tangent per key.
struct AnimationSampler {
  Vector<f32> times;
  Vector<f32> values;
  u8 interpolation = k_interp_linear;
  u8 components = 3;
};

struct AnimationChannel {
  i32 node = -1;  // into MeshData::nodes
  u32 sampler = 0;
  u8 path = k_path_translation;
  // For `k_path_weights` only: the entry of `MeshData::morph` that the sampler's first value per
  // key drives, the rest following in order. It is not derivable from `node`, because the flatten
  // merges every mesh of the scene into one channel array and a node names a glTF mesh.
  u32 morph_channel = 0;
};

struct Animation {
  std::string name;
  Vector<AnimationSampler> samplers;
  Vector<AnimationChannel> channels;
  f32 duration = 0.0f;  // the largest keyframe time of any of its samplers
};

// Every primitive of the scene merged into one vertex and index space: world space for a rigid
// primitive, **bind space** for a skinned one. `normals` and `uvs` are either empty (no primitive
// had that attribute) or the same length as `positions`; a primitive that lacks an attribute the
// file has elsewhere contributes zeros.
struct MeshData {
  Vector<Vec3> positions;
  Vector<Vec3> normals;
  Vector<Vec2> uvs;
  // **What a file may say about its vertices beyond the normal and the first UV set** (G2;
  // assets.md, "Tangents, a second UV set and vertex colours"), each empty unless some primitive
  // carried it and then parallel to `positions`, a primitive without it contributing the "none"
  // value: `tangents` from TANGENT (xyz through the node's linear part and renormalized, w the
  // handedness, flipped under a mirroring node; w = 0 and xyz zero for none), `uvs1` from
  // TEXCOORD_1 (zero for none), `colors` from COLOR_0 as linear RGBA (VEC3 gets alpha 1; white for
  // none).
  Vector<Vec4> tangents;
  Vector<Vec2> uvs1;
  Vector<Vec4> colors;
  // Per-vertex skin influences, empty unless the file has a skinned primitive, and otherwise the
  // same length as `positions`. A rigid primitive in a file that also has skinned ones contributes
  // the default binding (all weight on joint 0), which is what keeps the stream parallel.
  Vector<geometry::SkinBinding> skin_bindings;
  // Morph channels over the same vertex space, empty unless the file has morph targets. One
  // channel per (glTF mesh, target index) pair: within one mesh, target k of every primitive is
  // the same channel driven by the same weight, and two *different* meshes have unrelated targets
  // even where they share a name, so the flatten cannot merge them. The name is
  // `mesh.extras.targetNames[k]` when the file says, and "mesh.k" when it does not.
  //
  // A delta is kept only when it survives the format's own 16-bit quantization — a component of
  // at least half the channel's step — so the sparsity is a property of the data and not a
  // second lossy knob on top of the one `geometry` already documents.
  Vector<geometry::MorphChannelSource> morph;
  // The canonical id of every vertex, parallel to `positions`, and where the ids came from:
  // `authored` when any primitive carried `k_canonical_id_attribute`, `position_weld` otherwise —
  // the id is then the index of the vertex's position among the distinct positions of **every**
  // vertex this import produced, sorted (`geometry::position_weld_ids`), so the two sides of a UV
  // seam share one. Computed here, over the mesh exactly as imported, and never again: the UV
  // repair moves no position and the weld carries the stream, so a later step cannot give a vertex
  // a different name than the source did.
  Vector<u32> vertex_ids;
  geometry::VertexIdSource vertex_id_source = geometry::VertexIdSource::none;
  Vector<u32> indices;
  Vector<Primitive> primitives;
  Vector<Material> materials;
  Vector<ImageRef> images;
  // The node hierarchy, the skins, and the animation curves, all empty unless the file has a
  // skin or an animation: a static mesh imports exactly as it did before these existed, down to
  // the allocations. `skins` and `animations` index `nodes`.
  Vector<Node> nodes;
  Vector<Skin> skins;
  Vector<Animation> animations;
  // **The perches the file declares** (A43; assets.md, "Perches"): every node of the default scene
  // whose name begins with `perch` or whose `extras` has a `perch` member, as the place a small
  // animal may stand — the node's world translation, its world +y (normalized) for up, and
  // `extras.perch.size_m` for the foot it holds (`k_default_perch_size_m` without one). In the
  // flattened mesh's space, like the positions; empty for a file with none, which imports as it
  // always did. The content build writes them into the container's section 43.
  Vector<geometry::ClusterFilePerch> perches;
  // **The lights and cameras the default scene's nodes carry** (G2; assets.md, "Lights and
  // cameras"): `KHR_lights_punctual` lights and glTF cameras at their nodes' world placement, in
  // the flattened mesh's space like the perches; empty for a file with none. The content build
  // writes them into the container's sections 51 and 52.
  Vector<geometry::ClusterFileLight> lights;
  Vector<geometry::ClusterFileCamera> cameras;
  // **The named parts** (G225; assets.md, "Named parts"), in the order the walk meets them: empty
  // unless two nodes or more of the default scene carry geometry and a name, since one is the mesh
  // itself, which a scene already names. The content build writes them as sections 56 to 58.
  Vector<NamedPart> parts;
  // **More than four influences** (G2; assets.md, "The influences"): a vertex with JOINTS_1 and
  // WEIGHTS_1 keeps its four heaviest joints, renormalized, and this says what that cost: how many
  // vertices had more than four non-zero weights, and the largest and the summed share of weight
  // dropped (the bound on how far skinning with four moves a vertex from skinning with all eight,
  // as a fraction of the spread of the dropped joints' displacements). Zero for every other file.
  u32 influences_over_four = 0;
  f32 influence_dropped_max = 0.0f;
  f64 influence_dropped_sum = 0.0;
  // Nodes of the file with a mesh whose `extras.hold_borders` is neither `true` nor `false`, nor 1
  // nor 0 (G348; content_build.md, "Held borders"): said in the log, ignored, and counted here for
  // a build's summary.
  u32 hold_borders_ignored = 0;
};
// A perch whose node says no size: a songbird's to a crow's branch, metres.
inline constexpr f32 k_default_perch_size_m = 0.05f;

// Loads a .gltf (external or embedded buffers) or .glb file. External buffers and images are
// resolved relative to the file's directory through foundation/io. `out` is replaced, and left
// empty on failure. Returns false and fills `error` (when not null) on any failure: an
// unreadable file, invalid JSON or GLB framing, a primitive that is not triangles, a missing
// POSITION attribute, an attribute of the wrong shape, or an index out of range.
bool load_gltf(std::string_view path, MeshData& out, std::string* error = nullptr);

// The same from bytes already in memory (either form; the GLB magic selects). `base_dir` is the
// directory external buffer and image URIs are resolved against; pass an empty view to refuse
// external references.
bool load_gltf_memory(std::span<const u8> bytes, std::string_view base_dir, MeshData& out,
                      std::string* error = nullptr);

// The identity of a source mesh, for a content-addressed cache of what is built from it
// (docs/plan/07-content-pipeline.md §7.3): the file's own bytes hashed with `core/hash`, mixed
// with the bytes of every external buffer a `.gltf` names in `buffers[].uri`. A `.glb` carries
// its buffer inside, and a data URI is already part of the text, so neither adds anything. An
// external buffer that cannot be read contributes its length as zero rather than failing: the
// load that follows reports it properly, and the hash still changed with the glTF that names
// it. **External** images are deliberately not hashed: a container stores their paths and the
// renderer reads those files every time, so a repainted texture shows up without a rebuild. An
// image the file *embeds* needs no special case and gets none — it is part of the file's own
// bytes, so the hash already covers it, which is what keeps the cache key sound now that a
// container carries those bytes (`geometry::ClusterSection::Images`). Returns false and fills
// `error` when the mesh file itself cannot be read or parsed.
//
// The value is the derived data's key, and it is the bytes' hash with a tag folded in for every
// importer change that reads some files differently (BLEND read as MASK, a transmission, G2's
// streams), so an entry built before the change is rebuilt and every other file keeps its key.
// What a scene pins (`renderer::SceneMesh::hash`) is the bytes and nothing else, so a file whose
// bytes did not move still matches its pin after an importer change: that is `source_bytes_hash`,
// the same value before any tag. The four-argument form gives both from one read, and, when
// `materials` is given, the file's own material count from the same parse (T150: what a scene's
// `Mesh.sampling` is bounded by on a cache hit, whose container may hold one default more).
bool source_mesh_hash(std::string_view path, u64& out, std::string* error = nullptr);
bool source_mesh_hash(std::string_view path, u64& out, u64& bytes_out, std::string* error = nullptr,
                      u32* materials = nullptr);
bool source_bytes_hash(std::string_view path, u64& out, std::string* error = nullptr);

// Spans over the mesh's normals, UVs, skin bindings, morph channels and canonical vertex ids for
// geometry::build_clusters and geometry::build_cluster_lod. Absent attributes stay empty, which is
// what the builders expect: they compute smooth normals, leave UVs at zero, and build an unskinned
// mesh with no ids. The joint count is the widest skin of the file, which is the palette a merged
// mesh's indices live in.
geometry::AttributeSource attribute_source(const MeshData& mesh) noexcept;

// The content build's zero-area repair (`geometry::repair_zero_area_triangles`) over an imported
// mesh: one run per primitive, every primitive whatever its material, and the primitive ranges
// rewritten as triangles are dropped (a primitive is never emptied). Both builders of a cluster
// container call it — `engine-content build` and the renderer's glTF path behind `engine-view
// --mesh` — **after loading and before the UV repair**, because they share derived-data cache
// entries and have to produce the same bytes, and because a triangle with no area is not one the
// UV repair should have to fold. Returns false with a sentence only for a mesh the importer would
// never produce (primitives out of order or overlapping, an index out of range); the mesh is then
// unchanged.
bool repair_zero_area_triangles(MeshData& mesh, geometry::ZeroAreaRepairReport& report,
                                std::string* error = nullptr);

// The content build's UV repair (`geometry::repair_uv_degenerate_triangles`) over an imported
// mesh: one run per primitive, a run's UVs counted as sampled when its material names any image,
// and the primitive ranges rewritten when a triangle is dropped. Both builders of a cluster
// container call it — `engine-content build` and the renderer's glTF path behind `engine-view
// --mesh` — **after loading and before the weld**, because they share derived-data cache entries
// and have to produce the same bytes; the weld that follows is what merges a refolded corner into
// the neighbouring island's vertex. Returns false with a sentence only for a mesh the importer
// would never produce (primitives out of order or overlapping); the mesh is then unchanged.
bool repair_uv_degenerate_triangles(MeshData& mesh, geometry::UvRepairReport& report,
                                    std::string* error = nullptr);

// The weld both builders of a cluster container run, after the UV repair and before clustering:
// `geometry::weld_vertices` over **every per-vertex stream the mesh owns** — positions, normals,
// UVs, skin bindings, morph channels and canonical vertex ids. Two vertices merge only when they
// agree on all of them, so two coincident vertices whose deltas differ stay two vertices (a morph
// seam stays a seam) and so do two the author gave different ids;
// the streams are compacted, the indices rewritten in place (primitive ranges do not move),
// unreferenced vertices dropped, and every morph channel's vertex list renumbered to match.
// Returns the new vertex count.
//
// Why one function over the struct rather than each caller spelling out the streams: a stream the
// weld is not handed is not merely left unwelded, it is left **in the old numbering** while
// everything else moves. Until cluster cache version 11 both builders called
// `geometry::weld_vertices` themselves with the skin bindings and without the morph channels, so
// on a mesh whose weld renumbered a vertex its deltas landed on whichever vertex took the old
// number, and a delta whose old number was past the welded count was dropped (docs/subsystems/
// geometry.md, "Morph channels"). The skin bindings had gone missing from both call sites the
// same way one release earlier. A stream `MeshData` gains is added here, once, and both builders
// have it.
u32 weld_vertices(MeshData& mesh);

// **The borders the primitives of an import share** (G346; docs/subsystems/geometry.md, "Part
// borders: locked where two parts meet"): `geometry::lock_part_borders` over the whole mesh, one
// part a primitive, with the alpha-tested ones left out unless their node asked for held borders.
// Both builders call it after the weld and before the first primitive is built, when
// `ClusterLodOptions::part_borders` is set, and build each primitive with `part_attribute_source`,
// because they share cache entries and have to produce the same bytes. `locked` is empty when no
// two primitives share a border.
void part_border_locks(const MeshData& mesh, Vector<u8>& locked, geometry::PartBorderStats& stats);

// **The open borders a file asked to have held** (G348; docs/subsystems/geometry.md, "A module's
// open borders, held when its file asks"): `geometry::lock_open_borders` over the same parts, for
// the primitives with `Primitive::hold_borders`. Both builders call it right after
// `part_border_locks`, always, and it adds to the same `locked`; a mesh in which nothing asks is
// left after one look at each primitive.
void open_border_locks(const MeshData& mesh, Vector<u8>& locked, geometry::OpenBorderStats& stats);

// `source` (the mesh's `attribute_source`) as one primitive is built with it: with the locks, or
// without them for an alpha-tested primitive, whose cards are coarsened as loose islands and would
// stay whole at every level if they were held — which is what one whose node asked for held
// borders gets.
geometry::AttributeSource part_attribute_source(const MeshData& mesh, const Primitive& primitive,
                                                const geometry::AttributeSource& source,
                                                const Vector<u8>& locked) noexcept;

// **One material record, and the import's other container sections, written one way** (G2): both
// builders of a cluster container — `engine-content build` and the renderer's glTF path — call
// these, because they share derived-data cache entries and must write the same bytes, and the
// material conversion had already been written out twice. `cluster_file_material` is the 64-byte
// record of section 9; `write_import_sections` fills what an import adds beyond the materials and
// images — the second-UV slots (section 50, one record per entry of `data.materials`, the default
// material a caller appended included, and nothing when no material reads the second set), the
// lights (51) and the cameras (52), and the stated reflectances (55, R234; likewise one per entry,
// and nothing when no material states KHR_materials_ior or _specular), and what the materials ask
// of the mesh's shape (`MaterialShape`, G335; the same rule) — after the caller has filled
// `data.materials`.
geometry::ClusterFileMaterial cluster_file_material(const Material& material) noexcept;
// Its section 33 record: the slots' sampling, the occlusion strength, and in `flags` the request
// for stochastic sampling (`Material::stochastic`, T150), zero when it asks for nothing.
geometry::ClusterFileMaterialSampling cluster_file_material_sampling(
    const Material& material) noexcept;
void write_import_sections(const MeshData& mesh, geometry::ClusterFileData& data);
// Sections 56 to 58 (G225): the named parts, each cluster's part through `primitive_of_cluster`
// (the primitive each cluster of `data.mesh` was built from, in the clusters' final order, as both
// builders keep it), and each part's finest triangles from the primitives as they are now (after
// the repairs). Nothing for a mesh with no parts, so its container is the bytes it was.
void write_named_parts(const MeshData& mesh, std::span<const u32> primitive_of_cluster,
                       geometry::ClusterFileData& data);
// A material's section-55 record (R234), and the reverse: the record's numbers and its two bits of
// `Material::extensions` back onto a material, which is how a container's material is drawn as its
// source's.
geometry::ClusterFileMaterialSpecular cluster_file_specular(const Material& material) noexcept;
void set_material_specular(Material& material,
                           const geometry::ClusterFileMaterialSpecular& record) noexcept;

// **The alpha word's five constants, one way** (R207-M1): the record's alpha word keeps the mode,
// the sidedness, the cutoff as a unorm16 and the foliage optics in fifteenths, so a material read
// back from a container is not the import's floats (a cutoff of 0.5 reads 0.50000763). The writer
// (`cluster_file_material`), the reader (a container's materials) and the renderer's glTF miss
// path all go through these, so a load that built the container and every later load that read it
// shade, and key the opacity micromaps' bake, with the same constants: a miss draws what a hit
// draws (renderer.md, "The bake is read back"). `round_trip_alpha_word` is
// `set_alpha_word(m, alpha_word(m))`; it is idempotent.
u32 alpha_word(const Material& material) noexcept;
void set_alpha_word(Material& material, u32 word) noexcept;
void round_trip_alpha_word(Material& material) noexcept;

}  // namespace engine::assets

#pragma once

// Cluster-level acceleration structures (VK_NV_cluster_acceleration_structure), experiment E2
// of docs/plan/04-renderer.md §4.4: the ray tracing geometry is built from the same clusters
// the rasterizer selected, so the two never disagree on LOD. One cluster acceleration structure
// (CLAS) per cluster is built in bulk from a device array of per-cluster records whose count may
// itself live on the device (the frame's GPU-selected cut), a cluster bottom-level structure
// references them, and the standard top-level structure of acceleration.h instances that. Each
// cluster's base geometry index is its cluster id, so a hit's GeometryIndex names the cluster
// and PrimitiveIndex the triangle without the vendor cluster-id intrinsic, and
// ray_visibility.slang traces both paths unchanged. NVIDIA only:
// DeviceFeatures::cluster_acceleration_structure; acceleration.h is the fallback.
//
//     ClusterSetLimits limits{max_clusters, ...};
//     ClusterSet set;           create_cluster_set(device, limits, set);
//     ClusterBlas blas;         create_cluster_blas(device, max_clusters, blas);
//     ...write ClusterBuildInput records for the cut into a buffer with k_build_input_usage...
//     build_cluster_set(cb, set, infos_address, count_or_0, scratch);
//     acceleration_build_barrier(cb, ACCELERATION_STRUCTURE_BUILD, ACCELERATION_STRUCTURE_READ);
//     build_cluster_blas(cb, blas, set.addresses.address, cluster_count, scratch);
//     ...blas.address is the structure's device address for the TLAS instance record...
//
// Per frame from the GPU's own cut: clas_records.slang turns the cull pass's visible list into
// the CLAS records, the record count, and the bottom-level record, then build_cluster_set with
// the count's address and build_cluster_blas_indirect follow with no CPU round trip.

#include <core/base/types.h>
#include <domain/gfx/acceleration.h>
#include <domain/gfx/cluster_cull.h>

#include <span>
#include <string>

namespace engine::gfx {

// What the device allows per cluster and how big the arrays may get. `instantiate` sizes a
// ClusterSet for instantiating cluster templates rather than building clusters from scratch;
// everything downstream (the addresses array, the cluster bottom-level build, the top-level
// structure) is the same either way.
struct ClusterSetLimits {
  u32 max_clusters = 0;                 // records per build
  u32 max_triangles_per_cluster = 124;  // at most ClusterAsProperties::max_triangles_per_cluster
  u32 max_vertices_per_cluster = 64;
  // The largest cluster id used as a geometry index: at most ClusterAsProperties::
  // max_geometry_index (the same number as DeviceFeatures::cluster_max_geometry_index), which a
  // set's size query and creation refuse to pass. It bounds what a set can *name*, not how many
  // structures it holds, so a scene can exceed it where no frame's cut is large.
  u32 max_geometry_index = 0;
  bool instantiate = false;  // the set holds instantiated templates, not rebuilt clusters
  // The build may take opacity micromaps (R120): VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_CLUSTER_
  // OPACITY_MICROMAPS_BIT_NV on its input, which VUID-10881 asks of any build whose records name a
  // micromap array. A set, a cache or a template set built with it is sized with it too.
  bool opacity_micromaps = false;
  // The most triangles and vertices one build's clusters hold **together**, or 0 for every cluster
  // at its own most (`max_clusters` times the two above), which is what every set here is created
  // with. **Naming smaller totals buys nothing on the RTX 5090's driver** (R143 asked, because a
  // forest's clusters hold a quarter of the triangles a set reserves for: `cluster set: what a set
  // reserves does not follow its totals` prints 6,144 bytes a cluster, 8,832 with micromaps, at a
  // half and a quarter of either total as at the whole), and a build that passed them would be
  // undefined; so nothing here names them, and the test is there to say when a driver starts to
  // (docs/experiments/rt-small-instances-2026-11-10.md).
  u32 max_total_triangles = 0;
  u32 max_total_vertices = 0;
};

struct ClusterAsProperties {
  u32 max_vertices_per_cluster = 0;
  u32 max_triangles_per_cluster = 0;
  u32 max_geometry_index = 0;
  u32 cluster_alignment = 0;
  u32 scratch_alignment = 0;
  u32 bottom_level_alignment = 0;
  u32 template_alignment = 0;
  // VkPhysicalDeviceOpacityMicromapPropertiesEXT, 0 without the extension (opacity_micromap.h).
  u32 max_opacity_2state_level = 0;
  u32 max_opacity_4state_level = 0;
};
bool cluster_as_properties(const Device& device, ClusterAsProperties& out) noexcept;

// One cluster for the CLAS build: float3 positions (stride 12) and tightly packed 8-bit local
// indices, three per triangle (pack_cluster_indices() produces them from the cluster format).
struct ClusterBuildInput {
  u32 cluster_id = 0;      // reported as the cluster's ClusterID and used as its geometry index
  u32 triangle_count = 0;  // at most 256
  u32 vertex_count = 0;    // at most 256
  DeviceAddress vertices = 0;
  DeviceAddress indices = 0;  // u8[3 * triangle_count]
  // Every cluster the picture draws is opaque. A **shadow caster** — a cluster the cone test kept
  // out of the picture but not out of the shadows (ClusterRecordParams) — is not, so a primary ray
  // that culls non-opaque geometry passes through it and a shadow ray that forces opacity stops.
  bool opaque = true;
  // **An opacity micromap** (opacity_micromap.h; R120): the micromap's address and this cluster's
  // first entry of the scene's index buffer (i32 a triangle, special indices negative). Zero for
  // none, and then the record is byte for byte what it was before micromaps.
  DeviceAddress omm_array = 0;
  DeviceAddress omm_indices = 0;
};
inline constexpr u64 k_cluster_build_record_bytes = 64;  // one triangle-cluster build record
// Appends three bytes per packed cluster triangle (i0 | i1 << 8 | i2 << 16).
void pack_cluster_indices(std::span<const u32> packed, Vector<u8>& out);
// Writes the device records the build consumes, k_cluster_build_record_bytes each.
void write_cluster_build_records(std::span<const ClusterBuildInput> clusters, void* out) noexcept;

// What a set of `limits` costs before anything is allocated: the driver's worst-case storage for
// `limits.max_clusters` structures (with the alignment slack `create_cluster_set` adds), and the
// scratch one build of them needs. The storage is linear in the cluster count — a cluster of
// `max_triangles_per_cluster` triangles and `max_vertices_per_cluster` vertices is what every
// structure is reserved for, 6,144 bytes for 124 and 64 on the RTX 5090 at driver 610 — which is
// what lets a caller turn a byte budget into a cluster count (docs/subsystems/renderer.md, "The
// ray tracing chain's memory"). False — and nothing to budget with — for limits the device refuses
// (`limits_fit`) and for a driver answer of zero bytes, which is how a driver refuses a size query.
struct ClusterBuildSizes {
  u64 data_bytes = 0;
  u64 scratch_bytes = 0;
};
bool cluster_set_build_sizes(const Device& device, const ClusterSetLimits& limits,
                             ClusterBuildSizes& out) noexcept;

// Storage for up to max_clusters CLAS built in one command (implicit destinations): the packed
// structures, the resulting address of each, and its size.
struct ClusterSet {
  BufferResource data;       // every CLAS, packed by the driver
  BufferResource addresses;  // u64[max_clusters], written by the build; host visible
  BufferResource sizes;      // u32[max_clusters], written by the build; host visible
  u64 build_scratch_bytes = 0;
  u32 max_clusters = 0;
  ClusterSetLimits limits;
  u32 alignment = 0;
};
bool create_cluster_set(const Device& device, const ClusterSetLimits& limits, ClusterSet& out,
                        std::string* error = nullptr);
// Builds one CLAS per record: `records` holds ClusterBuildInput records (see
// write_cluster_build_records) and `count` is a device address of a u32 count, or 0 to build
// limits.max_clusters records.
void build_cluster_set(CommandList commands, const ClusterSet& set, DeviceAddress records,
                       DeviceAddress count, const BufferResource& scratch);

// **A set in chunks** (docs/subsystems/renderer.md, "The frame's set stands in chunks"; R152). An
// implicit build writes into one buffer, so a set that is one build is one allocation, and changing
// how many structures it holds makes all of it again: 3.1 GB at the RTX 5090's default budget, held
// beside the old one until the frames in flight have let go of it, which a card the scene already
// fills has no room for. A set whose storage is several buffers, each built by a command of its
// own, grows by the buffers it lacks and shrinks by the ones it gives up. These are the two halves
// `create_cluster_set` makes together: the storage one build writes into (`out.data`, with the
// limits, the alignment and the scratch that build needs), and the address and size arrays builds
// report into (`out.addresses`, `out.sizes`) — one pair of arrays for all the chunks, so the
// bottom-level build still reads one array of addresses in record order.
bool create_cluster_storage(const Device& device, const ClusterSetLimits& limits, ClusterSet& out,
                            std::string* error = nullptr);
bool create_cluster_outputs(const Device& device, u32 max_clusters, ClusterSet& out,
                            std::string* error = nullptr);
// `build_cluster_set` for one chunk: `storage`'s clusters from `records` (the chunk's first
// record), their addresses and sizes into `outputs` from its entry `first` on. `count` as there:
// the device address of this chunk's u32 count (clas_chunks.slang writes them), or 0 for all of it.
void build_cluster_chunk(CommandList commands, const ClusterSet& storage, const ClusterSet& outputs,
                         u32 first, DeviceAddress records, DeviceAddress count,
                         const BufferResource& scratch);
// clas_chunks.slang's push block: what each chunk's build reads as its count, from the frame's
// one built count. Chunk k holds records [k * chunk_clusters, (k + 1) * chunk_clusters) of the
// first `capacity`, so its count is what of the built records falls in that range. One workgroup,
// a thread a chunk.
struct ClusterChunkParams {
  u64 record_count = 0;  // u32: the frame's built count (ClusterRecordParams::record_count, word 0)
  u64 counts = 0;        // u32[chunks] out
  u32 chunks = 0;        // at most k_cluster_chunks_workgroup
  u32 chunk_clusters = 0;  // a whole chunk's clusters; the last chunk may hold fewer
  u32 capacity = 0;        // every chunk's clusters together
  u32 pad = 0;
};
static_assert(sizeof(ClusterChunkParams) == 32);
inline constexpr u32 k_cluster_chunks_workgroup = 64;  // numthreads in clas_chunks.slang

// **Clusters built where the caller says** (explicit destinations): one CLAS per record, each into
// the address at the same index of `destinations` (u64 each), which the caller has made room for —
// `structure_bytes` from `cluster_explicit_sizes` at the device's `cluster_alignment`. It is what a
// cache of structures that outlive the frame needs (docs/subsystems/renderer.md, "The resident
// cluster structure cache"): a slot is a fixed piece of one buffer, so a structure built this frame
// is still there, at the same address, for every later frame's bottom-level build to reference.
// `structure_bytes` is the driver's most for one cluster of `limits` (6,144 bytes for 124 triangles
// and 64 vertices on the RTX 5090 at driver 610 — what an implicit build reserves for each too),
// `scratch_bytes` what one build of `limits.max_clusters` of them needs, both with the alignment
// slack the build adds. False for limits the device refuses or a driver answer of zero.
struct ClusterExplicitSizes {
  u64 structure_bytes = 0;
  u64 scratch_bytes = 0;
  u32 alignment = 0;  // ClusterAsProperties::cluster_alignment: where a destination may start
};
bool cluster_explicit_sizes(const Device& device, const ClusterSetLimits& limits,
                            ClusterExplicitSizes& out) noexcept;
// `count` is a device address of a u32 count (or 0 for `limits.max_clusters`); `records` and
// `destinations` hold `limits.max_clusters` entries; `alignment` is `ClusterExplicitSizes::
// alignment`. Never `limits.instantiate`.
void build_cluster_set_explicit(CommandList commands, const ClusterSetLimits& limits,
                                DeviceAddress records, DeviceAddress count,
                                DeviceAddress destinations, const BufferResource& scratch,
                                u32 alignment);
// The same command for a set created with `limits.instantiate`: `records` holds instantiate
// records (k_cluster_instantiate_record_bytes each, see write_cluster_instantiate_records or
// clas_records.slang's `instantiate` variant), each naming a template and the positions to
// instantiate it with. The addresses and sizes the build writes are read exactly as a rebuild's.
void instantiate_cluster_templates(CommandList commands, const ClusterSet& set,
                                   DeviceAddress records, DeviceAddress count,
                                   const BufferResource& scratch);
// **A set built once, at the size its structures are** (docs/subsystems/renderer.md, "Static
// structures for rigid forms"; R143). `create_cluster_set` reserves the driver's most for every
// cluster — 6,144 bytes for 124 triangles and 64 vertices on the RTX 5090, 8,832 where the build
// allows opacity micromaps — which a set that is rebuilt every frame has to, since the next frame's
// clusters are not known; a set built once and kept is known exactly. This does what
// `create_packed_cluster_templates` does for templates, in three blocking submissions: the build in
// COMPUTE_SIZES mode writes each structure's size, the host packs them back to back at the
// device's cluster alignment, and the build runs again in EXPLICIT_DESTINATIONS mode into one
// buffer of exactly that sum. `records` are `limits.max_clusters` cluster build records
// (`write_cluster_build_records`) in a buffer the build can read; `out.addresses` then holds each
// structure's address and `out.sizes` its size, as after `build_cluster_set`, and `out.data` is the
// packed storage. The scratch is allocated and freed inside. Never `limits.instantiate`.
bool create_packed_cluster_set(const Device& device, const ClusterSetLimits& limits,
                               DeviceAddress records, ClusterSet& out,
                               std::string* error = nullptr);
void destroy_cluster_set(const Device& device, ClusterSet& set) noexcept;

// Cluster templates (docs/plan/04-renderer.md §4.3, experiment E25): a template is built once
// per cluster from the bind-pose topology and instantiated per frame from deformed positions,
// which is what makes a deforming mesh's ray tracing geometry cheaper than rebuilding it. The
// positions given at build time are a reference pose the builder lays the structure out from,
// not the ones traced against; an instantiation supplies those, so the rest pose is what to hand
// a template. Build it with cluster id and base geometry index **zero**, because an instantiate
// record's offsets are added to the template's own.
struct ClusterTemplateSet {
  BufferResource data;       // every template, packed by the driver
  BufferResource addresses;  // u64[max_clusters], written by the build; host visible
  BufferResource sizes;      // u32[max_clusters], written by the build; host visible
  u64 build_scratch_bytes = 0;
  u32 max_clusters = 0;
  ClusterSetLimits limits;
  u32 alignment = 0;
};
bool create_cluster_templates(const Device& device, const ClusterSetLimits& limits,
                              ClusterTemplateSet& out, std::string* error = nullptr);
// Builds one template per record; `records` holds k_cluster_template_record_bytes each (see
// write_cluster_template_records) and `count` is a device address of a u32 count, or 0 for
// limits.max_clusters.
void build_cluster_templates(CommandList commands, const ClusterTemplateSet& set,
                             DeviceAddress records, DeviceAddress count,
                             const BufferResource& scratch);
// **Templates at the size they are, not the size they could be.** `create_cluster_templates`
// reserves the driver's worst case for every template, which for a scene is one worst-case
// template per cluster of every mesh — about 2.2 KB each on the RTX 5090 at driver 610, where the
// desert overlook's templates occupy 504–532 bytes once built — so a quarter of the storage is used
// and the rest is reserved for triangles no cluster has. This does the whole job at load, in
// three blocking submissions: the build in COMPUTE_SIZES mode writes each template's size, the
// host packs them back to back at the device's template alignment, and the build runs again in
// EXPLICIT_DESTINATIONS mode into one buffer of exactly that sum. `records` are
// `limits.max_clusters` template build records in a buffer the build can read; `out.addresses`
// then holds each template's address and `out.sizes` its size, as after `build_cluster_templates`.
// The scratch it needs is allocated and freed inside, because nothing per frame shares it.
bool create_packed_cluster_templates(const Device& device, const ClusterSetLimits& limits,
                                     DeviceAddress records, ClusterTemplateSet& out,
                                     std::string* error = nullptr);
void destroy_cluster_templates(const Device& device, ClusterTemplateSet& set) noexcept;

// The 72-byte template build record: the 64-byte cluster build record followed by one more
// address, the instantiation bounding-box limit (0 for none).
inline constexpr u64 k_cluster_template_record_bytes = 72;
void write_cluster_template_records(std::span<const ClusterBuildInput> clusters,
                                    void* out) noexcept;

// One instantiation of a template: the offsets are added to the template's own cluster id and
// base geometry index, so a template built with zeros reports exactly these.
struct ClusterInstantiateInput {
  u32 cluster_id = 0;
  u32 geometry_index = 0;
  DeviceAddress cluster_template = 0;
  DeviceAddress vertices = 0;  // float3, stride 12
};
// The 32-byte instantiate record as clas_records.slang writes it, in order: u32 clusterIdOffset;
// u32 geometryIndexOffset in 24 bits; u64 clusterTemplateAddress; then the vertex buffer as a
// u64 address and a u64 stride.
inline constexpr u64 k_cluster_instantiate_record_bytes = 32;
void write_cluster_instantiate_records(std::span<const ClusterInstantiateInput> clusters,
                                       void* out) noexcept;

// The 64-byte CLAS build record as a shader writes it (clas_records.slang mirrors this), in
// order: u32 cluster_id; u32 cluster_flags; u32 counts, which packs triangle_count, then
// vertex_count << 9, position_truncate << 18, and index_type << 24; u32 geometry, the base
// geometry index in 24 bits with the geometry flags << 29 (4 = opaque); u32 strides0, the index
// stride (1) with the vertex stride (12) << 16; u32 strides1, the geometry-index stride with the
// opacity-micromap index stride << 16 (0, and 4 with a micromap); then five u64 addresses:
// index_buffer, vertex_buffer, geometry_buffer, omm_array, omm_indices.
inline constexpr u32 k_cluster_index_type_8bit = 1;   // ..._INDEX_FORMAT_8BIT_NV
inline constexpr u32 k_cluster_geometry_opaque = 4;   // ..._GEOMETRY_OPAQUE_BIT_NV
inline constexpr u32 k_cluster_index_type_32bit = 4;  // ..._INDEX_FORMAT_32BIT_NV: micromap indices

// The 16-byte record of a cluster bottom-level build: u32 reference count, u32 stride (8), u64
// address of the CLAS address array. A GPU-driven cut writes it from a shader.
inline constexpr u64 k_cluster_blas_record_bytes = 16;

// Push constants of clas_records.slang, shared by its three entry points (64 threads a group).
// A scene builds one cluster bottom-level structure per instance, so the CLAS records of an
// instance have to end up next to each other, while the cull pass's visible list is in whatever
// order its atomics produced. Three small passes sort that out without a CPU round trip:
//
//   `records_main`  one thread per visible entry: bucket the entry into its instance's slice of
//                   `slots` (a pair-indexed scratch array) and count it into `instance_counts`.
//                   A drawn entry takes the next slot from the **bottom** of the slice
//                   (instance.first_pair * views + a per-instance atomic), a shadow caster the next
//                   from the **top** (the slice's last slot minus a second atomic), so the two
//                   never mix and the emit pass can tell them apart. Sparse: an instance's slice is
//                   as long as its mesh, times the number of views whose cuts accumulate here.
//   `ranges_count_main`, then `ranges_main`   a device-wide scan over the instances, a group of
//                   256 threads a block of `k_cluster_ranges_block`: the first sums each block, the
//                   second has each group sum the block sums for the totals and its own block's
//                   offset, decide what the set's `capacity` can hold (below), and write the prefix
//                   sum of what it holds into each instance's dense record base, the total into
//                   `record_count`, and one 16-byte bottom-level record per instance pointing at
//                   that instance's run of CLAS addresses. Both dispatch
//                   `cluster_ranges_groups(instance_count)` groups. A frame past its capacity takes
//                   the rule below as five more passes — `keep_cut_main` and `keep_fine_main` (one
//                   workgroup each: the cut's two levels), `keep_ties_main`,
//                   `ranges_kept_count_main` and `ranges_kept_main` — dispatched indirectly from
//                   `cluster_ranges_drop_args` and `cluster_ranges_kept_args` in `instance_counts`,
//                   which a frame that fits leaves empty, so they are recorded on every frame. With
//                   a cache, the `_cached_` entry points of the ranges, the kept passes and the
//                   emit pass
//                   (`ClusterRecordParams::cache`).
//   `emit_main`     one thread per pair slot: move the kept entries down to the dense `records`
//                   array — an instance's drawn clusters first, then its casters — and write the
//                   64-byte CLAS build record there. A record's base geometry index is the entry's
//                   **visible index**, so a hit's GeometryIndex leads to the same pair the
//                   rasterizer drew.
//
// **The set is sized by the frame, not by the scene** (docs/subsystems/renderer.md, "The ray
// tracing chain's memory"). `capacity` is how many structures the set was created for, which the
// renderer keeps a step above what recent frames built; a frame that wants more than it holds
// keeps what fits and drops the rest **whole instances at a time, the smallest on screen first**:
// each instance has a keep key from its placement and the eye (`rt_keep_key`, rt_keep.h), its drawn
// and caster items take it with their kind placed in it, and each capacity — the frame's own and
// the cache's references — is spent as a prefix of the keys, equal keys kept or dropped together
// (`rt_keep` is the rule on the CPU; renderer.md, "Past the capacity, by size on screen"). An
// instance whose drawn item is dropped loses its casters too. Whole instances because a partial one
// would keep whichever clusters the atomics happened to bucket first, which is not the same twice;
// casters last because a caster only adds a shadow of a surface facing away from the camera,
// while a drawn cluster that loses its structure loses its shadow and, under the ray path, its
// place in the picture. `record_count` then holds four words: what was built (the count the CLAS
// build reads), what the frame wanted, how many instances lost their drawn clusters (and with
// them everything), and how many kept those but lost their casters.
//
// `instance_counts` is three words an instance: the drawn entries, the casters (both counted by
// `records_main`, and must be zeroed before it; `ranges_main` rewrites each to what was kept, 0 or
// all of it), and the dense record base; then the ranges' scratch — block sums, the drop words and
// the order's sequence past the capacity (`k_cluster_ranges_block`; `cluster_instance_count_words`
// is the whole). The buffer is read as indirect dispatch arguments too. A deformed
// instance's record points at the frame's deformed-vertex pool (`MeshDesc::deform_pool`) rather
// than `vertices`, and with the instantiate mode the emit pass writes instantiate records naming
// each cluster's template
// (`MeshDesc::templates`) instead of build records.
//
// **More than one view** ([04 §4.6](docs/plan/04-renderer.md)): the RT geometry of a
// `renderer::ViewSet` is the union of the views' cuts under one top-level structure, so
// `records_main` covers every view's run of the visible list and the counts accumulate. The view
// count is what makes the bucketing fit: every instance's slice of `slots` is that many times its
// mesh's cluster count, because in the worst case every view draws every cluster of it. Mirrors
// RecordParams in the shader.
//
// **Shadow casters** (docs/subsystems/geometry.md, "Normal cones"). With `caster_count` set, the
// cull pass has also appended the pairs its cone test alone rejected to the visible list's run
// `k_caster_run`, and `records_main` covers that run of every view as well: a caster is built into
// its instance's structure like any drawn cluster, with its visible index as its geometry index,
// but **without the opaque flag**. The shadow rays trace with `RAY_FLAG_FORCE_OPAQUE` and so hit
// it; the primary rays of the ray path and the reference trace with `RAY_FLAG_CULL_NON_OPAQUE`
// and so do not, which keeps the traced picture the rasterized one word for word. A drawn pair
// and a caster are the same pair only in different views, so the drawn entries and the casters of
// one instance together never outgrow its slice. The templates variant cannot mark a record (the
// flags are the template's), so the renderer never asks for casters in that mode.
//
// 128 bytes, the largest push block the renderer allows — which is why `instance_first` is not a
// field of its own (it is the last third of `instance_counts`), and why the view count and the
// instantiate flag share `mode`: the word that freed is `capacity`.
struct ClusterRecordParams {
  u64 clusters = 0;       // geometry::ClusterDesc[]
  u64 vertices = 0;       // float3[]: cluster-ordered rest positions
  u64 indices8 = 0;       // u8[]: pack_cluster_indices of every cluster, in triangle order
  u64 instances = 0;      // gfx::InstanceDesc[instance_count]
  u64 meshes = 0;         // gfx::MeshDesc[]: cluster counts, the deformed-vertex pool, templates
  u64 visible = 0;        // u32x2[]: the visible list, {instance, cluster} per entry
  u64 visible_count = 0;  // u32: the cull pass's count word
  u64 slots = 0;          // u32[views * pair_count]: visible index per pair slot (records_main out)
  // u32[cluster_instance_count_words(instance_count)]: drawn and caster counts per instance
  // (records_main out; zeroed first; ranges_main rewrites them to what was kept), then each
  // instance's dense record base, then the ranges' block sums.
  u64 instance_counts = 0;
  // u32: view 0's count of shadow casters, view v's `k_draw_args_bytes` further on; the casters
  // themselves are run `k_caster_run` of the visible list. 0: there is no caster run.
  u64 caster_count = 0;
  u64 records = 0;  // build or instantiate records out, the matching stride each
  // u32[k_cluster_record_count_words] out: built (what the build reads as `count`), wanted,
  // instances that lost their drawn clusters, instances that lost their casters, then the cache's
  // words (k_cluster_record_count_words).
  u64 record_count = 0;
  u64 blas_records = 0;    // k_cluster_blas_record_bytes per instance (ranges_main out)
  u64 clas_addresses = 0;  // ClusterSet::addresses.address
  u32 instance_count = 0;
  // The scene's pair count: `emit_main` covers `views * pair_count` slots, and one visible run's
  // count is clamped to it. The clamp used to be the CLAS set's capacity, which is the same bound
  // for one view and the wrong one for several: a run is filled by one atomic over a dispatch of
  // `pair_count` threads and cannot exceed it, while the set holds `views` runs.
  u32 pair_count = 0;
  // The low 16 bits: how many views' cuts accumulate into this set (see above). Bit 16: write
  // k_cluster_instantiate_record_bytes records from templates instead of build records. Bit 17 is
  // free (it asked for the drop order's scan until R174). Bit 18
  // (`k_cluster_records_untraced_drawn`): a traced-primary frame, whose records build an untraced
  // instance's drawn entries. Bits 19 (`k_cluster_records_drawn_first`), 20 and 21
  // (`k_cluster_records_structures_capped`): below.
  u32 mode = 1;
  u32 capacity = 0;  // the structures the set holds: ranges_main keeps no more (see above)
  // **Alpha-tested materials** (renderer.md, "Alpha-tested geometry"): the scene's material table
  // and material per cluster (`MaskTables`' first two words), or 0 in a frame with none. A pair
  // whose material is masked is built without the opaque flag, drawn or caster, so the ray loops
  // test its mask. Past 128 bytes, which only this pass's devices (every one with the cluster
  // extension has 256 bytes of push constants) are asked to take.
  u64 mask_materials = 0;
  u64 mask_cluster_materials = 0;
  // **The keep block** (renderer.md, "Past the capacity, by size on screen"; R174): a
  // `ClusterKeepTables` (rt_keep.h) — the eye, the meshes' spheres, the keep keys, the histograms
  // and the cut words — which the ranges read when a frame wants more than `capacity`. Each
  // capacity is then spent as a prefix of the instances' keep keys, as `rt_keep` does on the CPU.
  // Read only past the capacity; 0 is allowed for a caller whose frames always fit.
  u64 keep = 0;
  // Optional compact geometry indices: emit writes the original visible entry at the record's
  // dense index. Zero preserves the direct visible-index records used by low-level callers.
  u64 hit_entries = 0;
  // **The resident cluster structure cache** (docs/subsystems/renderer.md, "The resident cluster
  // structure cache"; R101): a `ClusterCacheTables` block, or 0 for none — every record is then
  // built this frame, as before, and the records are the bytes they always were. With one, a
  // **cached** instance — rigid (`InstanceDesc::deform` invalid), traced, not a static form, and of
  // a mesh the block's `bases` names — builds nothing per frame: its clusters' structures are built
  // once, the first frame any instance draws them, into the cache's slots, and its bottom-level
  // structure references them (`ClusterCacheTables::references`). `frame` stamps the slots a frame
  // draws, which is what the least-recently-drawn eviction reads.
  u64 cache = 0;
  u32 frame = 0;
  // The cross-fade table's stride between views, in pairs (`omm_fade` below); 0 without a table, or
  // where the views share one, as every traced frame's do.
  u32 fade_stride = 0;
  // **Opacity micromaps** (opacity_micromap.h, `MicromapTables`; R120): the scene's micromap, its
  // index buffer and each cluster's first index, or 0 for none — every record is then the bytes it
  // was. With one, a **drawn alpha-tested** pair's record (and the cache's alpha-tested form) names
  // the micromap; a caster's never does, since a primary ray would commit its opaque
  // micro-triangles where the caster must be passed through. Its sets are built with
  // `ClusterSetLimits:: opacity_micromaps`. 192 bytes: the push block every cluster device takes is
  // 256.
  u64 omm = 0;
  // **The cross-fade** (renderer.md, "The cross-fade"): the frame's fade table, view 0's block, or
  // 0 in a frame with no fade. A pair inside a fade band in any view keeps only the pixels its band
  // gives it, which the ray loops decide by the pixel and a micromap's opaque micro-triangle would
  // not: its record names no micromap, and a cached one takes the fourth form, alpha-tested
  // without.
  u64 omm_fade = 0;
  // **The far field at rest** (renderer.md, "The far field at rest"; flora_motion.h; R152): the
  // frame's `FloraFieldFrame`, or 0 for no rule. With the cache, a field instance whose every root
  // is past the block's rest distance is a cached instance this frame — the pool gave it no block,
  // so it is drawn at its rest pose, the pose the cache's structures are built in — whether or not
  // it is untraced: its drawn entries reference its mesh's slots and the frame builds none of
  // them. Its casters are the cache's caster form, where its species casts at all.
  u64 field = 0;
  // **The visible list's run length** (W51-5; renderer.md, "The visible list's runs are sized by
  // the frame"): the entries one run holds, which `records_main` reads each view's run and the
  // caster run by. 0 is `pair_count`, which is what every run held until the runs were sized by the
  // frame and what a caller that sets nothing keeps; `emit_main`'s pair slots stay by `pair_count`.
  // 208 bytes.
  u32 run_length = 0;
  // **The casters' bottom-level records' place** (R140; `k_cluster_records_caster_instances`):
  // instance i's casters' record is `blas_records[caster_offset + i]`, the scene's instance slots
  // past the drawn ones, so that it never lands on a slot not yet live. Read only with the bit.
  u32 caster_offset = 0;
};
static_assert(sizeof(ClusterRecordParams) == 208);

// **The resident cluster structure cache's tables** (docs/subsystems/renderer.md, "The resident
// cluster structure cache"; R101), one device block the records passes read through
// `ClusterRecordParams::cache`. A **key** is a cluster of a cached mesh in one of three forms —
// drawn opaque, drawn alpha-tested (non-opaque, so the ray loops test its mask), and shadow caster
// (non-opaque, and named as one) — `(bases[mesh] + cluster within the mesh) * 3 + form`; `keys`
// holds each key's **slot**, or `k_cluster_cache_empty`. A slot is `slot_stride` bytes of one
// buffer at `slot_base + slot * slot_stride`, the driver's most for one cluster, so a structure
// built into it stays at that address until it is evicted. Slot 0 is a structure with no active
// triangle (every vertex's x NaN), which a reference the cache had no room for points at.
//
// A cached structure's cluster id and base geometry index are **not** a visible entry: they are
// the cluster's index within its mesh with `k_cluster_cache_geometry` set, and
// `k_cluster_cache_caster` for the caster form, so a hit names its pair as a static form's does —
// `{instance, mesh.first_cluster + index}` — and says by itself whether it was a caster
// (`hit_visible_entry` and `hit_pair` in shaders/scene.slang). The frame's own dense indices stay
// under `k_cluster_cache_geometry`, which bounds the per-frame capacity while a cache exists.
//
// The emit pass (`emit_cached_main`) addresses a resident key's references itself and lists the
// rest as pending; then three passes run between it and the builds, each dispatched indirectly from
// `args`, which the emit pass grows, so a pass with nothing to do dispatches no thread (R106):
// `cache_scan_main` lists the free slots and counts the occupied ones by how many frames ago they
// were drawn, and `cache_evict_main` frees the least recently drawn — never one this frame drew —
// until this frame's misses fit (each of its groups works the threshold out from the scan's
// histogram), both over the slots and only on a frame with a miss; `cache_assign_main` gives every
// miss a slot and writes its build record and destination. The misses are then built with explicit
// destinations (`build_cluster_set_explicit`), before the frame's own builds; on a frame with none
// its count is 0.
//
// **A miss the cache has no slot for is built in the frame's own set** (R114; renderer.md, "The
// resident cluster structure cache"): one past every free and evictable slot — only when the
// frame's own new clusters outnumber every slot it did not draw — gets the record the cache would
// have built, named as the cache names it, appended to the frame's records past what the ranges
// kept (`cache_assign_main` raises the frame's count, word 0, and its wanted, word 1, by them, so
// the capacity policy grows for them too); its key holds `k_cluster_cache_frame` and the record's
// index. `cache_references_main` runs **after** the frame's own build, so it reads that record's
// address from the frame's `clas_addresses`. Only a miss neither has room for — the frame's set
// full too — takes slot 0, the inactive structure, and draws nothing that frame (counted, word 11):
// the picture never depends on the cache, only on the frame's budget, as everything else in it
// does.
struct ClusterCacheTables {
  u64 bases = 0;      // u32 per mesh: its first cluster's key / 3, or ~0: not cached
  u64 keys = 0;       // u32 per key: its slot, or one of the k_cluster_cache_* marks
  u64 owners = 0;     // u32 per slot: the key it holds, or k_cluster_cache_empty (free)
  u64 stamps = 0;     // u32 per slot: the last frame that drew it
  u64 free_list = 0;  // u32 per slot: this frame's free slots, scan then eviction order
  // k_cluster_cache_miss_bytes per reference (a miss is a pending reference's key, claimed once):
  // key, cluster, geometry word, 0
  u64 misses = 0;
  u64 miss_records = 0;       // k_cluster_build_record_bytes per slot: the misses' builds
  u64 miss_destinations = 0;  // u64 per slot: each miss's slot address
  u64 references = 0;         // u64 per reference: the frame's cached instances' CLAS addresses
  u64 reference_keys = 0;     // u32 per reference: the key each one is
  u64 scratch = 0;            // u32[k_cluster_cache_scratch_words]: the passes' counters
  u64 slot_base = 0;          // slot 0's address
  // u32[k_cluster_cache_args_words], an indirect buffer: the four passes' dispatches (x, y, z each;
  // k_cluster_cache_args_*), then how many references are pending
  u64 args = 0;
  u32 slot_stride = 0;
  u32 slot_count = 0;  // slot 0 included
  u32 mesh_count = 0;
  u32 reference_capacity = 0;
  // **Two slot classes** (renderer.md, "The cache's slots by size"; R268), or 0 for one, the cache
  // before R268. In the block `ClusterRecordParams::cache` names, `other` is the small class's
  // block and `small_most` the most triangles a cluster of that class holds; in the small block,
  // `other` is the first and `class_index` 1. Each block has its own slots (at its own stride, its
  // own slot 0 the inactive structure), owners, stamps, free list, misses, records, destinations,
  // reference keys, scratch and args; `bases`, `keys` and `references` are one table both name. A
  // key's class is its cluster's triangle count, so a key's slot is always its class's.
  u64 other = 0;
  u32 small_most = 0;
  u32 class_index = 0;
};
static_assert(sizeof(ClusterCacheTables) == 136);
inline constexpr u32 k_cluster_cache_empty = 0xffffffffu;
inline constexpr u32 k_cluster_cache_claim = 0xfffffffeu;     // a miss this frame, not yet a slot
inline constexpr u32 k_cluster_cache_overflow = 0xfffffffdu;  // a miss nothing had room for
// A key's value with this bit and under the marks: built this frame in the frame's own set, at the
// record its low bits name (R114). A slot is always under it (`renderer.rt.cache_slots` stops at
// 2^31 - 1).
inline constexpr u32 k_cluster_cache_frame = 0x80000000u;
inline constexpr u32 k_cluster_cache_miss_bytes = 16;          // a miss's entry in `misses`
inline constexpr u32 k_cluster_cache_forms = 4;                // keys per cluster
inline constexpr u32 k_cluster_cache_geometry = 1u << 23;      // a cached structure's index bit
inline constexpr u32 k_cluster_cache_caster = 1u << 22;        // ... and its caster form's
inline constexpr u32 k_cluster_cache_max_clusters = 1u << 22;  // a cached mesh's most clusters
inline constexpr u32 k_cluster_cache_ages = 64;                // the eviction's age histogram
// free count, the drawn misses and the caster misses (R264: the emit pass lists them from the two
// ends of the misses' list, so among this frame's misses every drawn one is offered a slot and
// then the frame's room before any caster's; a resident caster keeps its slot), taken, then
// the histogram — cleared every frame by the ranges' first pass — and then the slots occupied,
// which a frame with no miss leaves as it was,
// and the frame's own records before the misses it builds (R114: the slot scan copies word 0 of the
// record count there, which `cache_assign_main` then raises)
inline constexpr u32 k_cluster_cache_scratch_drawn = 1;
inline constexpr u32 k_cluster_cache_scratch_casters = 2;
inline constexpr u32 k_cluster_cache_scratch_occupied = 4 + k_cluster_cache_ages;
inline constexpr u32 k_cluster_cache_scratch_built = k_cluster_cache_scratch_occupied + 1;
// R268: a block's own claims this frame (cleared by the ranges' first pass; with one class the
// record count's word 6) and the misses it gave slots, which its explicit build reads as its count
// when the cache has two classes (with one, the record count's word 7, which is the same number).
inline constexpr u32 k_cluster_cache_scratch_claimed = k_cluster_cache_scratch_built + 1;
inline constexpr u32 k_cluster_cache_scratch_assigned = k_cluster_cache_scratch_built + 2;
inline constexpr u32 k_cluster_cache_scratch_words = k_cluster_cache_scratch_built + 3;
inline constexpr u32 k_cluster_cache_workgroup = 64;
// The args block's words: the slot scan's, the eviction's, the misses' and the pending references'
// dispatches, three words each, then the pending references' count (R106: a pass with nothing to do
// dispatches no thread).
inline constexpr u32 k_cluster_cache_args_scan = 0;
inline constexpr u32 k_cluster_cache_args_evict = 3;
inline constexpr u32 k_cluster_cache_args_assign = 6;
inline constexpr u32 k_cluster_cache_args_references = 9;
inline constexpr u32 k_cluster_cache_args_pending = 12;
inline constexpr u32 k_cluster_cache_args_words = 13;
// `tlas_references.slang`'s push block: each instance's bottom-level address, which the frame's
// implicit-destination build of a `ClusterBlasSet` decided (`ClusterBlasSet::addresses`), written
// into the reference field — the last eight bytes — of its `k_instance_record_bytes` top-level
// record, one thread an instance. A dispatch rather than a copy of `count` eight-byte regions,
// which the driver encodes region by region on the CPU: 47,849 of them a frame took 3 ms to record
// on the endless desert, and every frame-thread spike past 8 ms with them
// (docs/experiments/frame-thread-spikes-2026-10-04.md).
//
// **And each record's transform** (ADR-0053): the instance's 3x4 with its translation measured from
// the frame's eye, `instance_from_eye` (shaders/scene.slang) - the same bits the rasterizers place
// the instance at, written on the GPU every frame so that nothing is rewritten on the CPU when the
// eye moves. 80 bytes, not the 24 it was: the instance table's address and the eye.
//
// **And a static structure's address** (docs/subsystems/renderer.md, "Static structures for rigid
// forms"): an instance flagged `k_instance_static_rt` takes its mesh's entry of `static_addresses`
// — the bottom-level structure built once for that rigid form — instead of what this frame's build
// decided, which for such an instance is an empty structure. 88 bytes.
//
// **And the bottom-level build over the instances that drew something** (docs/subsystems/
// renderer.md, "The bottom-level build is over what the frame drew"; R143). The ranges write one
// bottom-level record per instance *slot*, and the build's cost is the records it is handed, empty
// or not — about 10 ns each on the RTX 5090, 2.17 ms a frame on the forest proof of concept's
// 219,166 slots, of which a frame draws a tenth. With `blas_slots` set, the module's second entry
// point, `blas_compact_main` (one thread an instance, before the build), copies every record that
// references anything to the next place of `blas_dense`, counts them in `blas_count` — the count
// the build then reads from the device — and writes the place into the instance's word of
// `blas_slots`, `k_cluster_blas_none` for an instance with nothing; `tlas_references_main` then
// reads `addresses[blas_slots[i]]`. The places are an atomic's, so their order is not the frame's
// function; nothing reads it but this pair, and the top-level records stay in instance order. With
// `blas_slots` zero — a caller that builds over every instance — `addresses` is per instance, as
// before. 128 bytes.
struct TlasReferenceParams {
  u64 addresses = 0;  // u64[count], or with `blas_slots` u64 per compacted record
  u64 records = 0;    // top-level instance records, k_instance_record_bytes each
  u32 count = 0;
  // **The casters' own records** (R140; renderer.md, "The casters in instances of their own"):
  // with the ranges cutting each instance's bottom-level record in two
  // (`k_cluster_records_caster_instances`), the first casters' record — the scene's instance slots,
  // at least `count`, and `ClusterRecordParams::caster_offset`. Record `caster_records + i` of the
  // bottom-level records, places and top-level records is then instance i's casters: a copy of
  // record i's transform, custom index and flags with the casters' structure and the mask
  // `instance_ray_mask(flags) & k_ray_mask_caster` (0 where record i's is 0). Both passes cover
  // `caster_records + count` threads, a record between `count` and `caster_records` (a slot not
  // live) written inactive, and the top-level build is over as many records. Zero: one record an
  // instance, as before.
  u32 caster_records = 0;
  u64 instances = 0;         // InstanceDesc[count], the scene's, in record order
  FrameEye eye;              // the frame's origin
  u64 static_addresses = 0;  // u64 per mesh: its static structure, or 0; 0 for no static forms
  u64 blas_records = 0;      // k_cluster_blas_record_bytes per instance, as the ranges wrote them
  u64 blas_dense = 0;        // the same records, only those with a reference, out
  u64 blas_slots = 0;        // u32 per instance: its record's place in `blas_dense`, or none
  u64 blas_count = 0;        // u32: the records in `blas_dense`, zero before the dispatch
  // **Field-kind blades as casters near the eye** (G249 candidate d; renderer.md, "The caster
  // policy"): metres. An instance the caster policy leaves untraced and casting its rest pose (the
  // fourteen `{false, 1, true}` species of flora_species.h: the sward and the meadow, the forest's
  // litter, the wetland's and the water's plants, the alpine mats) whose origin is nearer the eye
  // than this takes every mask bit, caster included, so the lights' rays (the bounce's too) meet
  // the clusters the ray path built this frame from their pool blocks, and the shadow moves with
  // them. Only drawn clusters: none outside the view. 0 (the default): the mask is
  // `instance_ray_mask`'s, as before. 128 bytes with the flags, the push constants' guaranteed
  // room: a further field moves the block behind an address.
  f32 field_caster_m = 0.0f;
  u32 field_caster_flags = 0;  // k_field_caster_*; 0 writes the masks it always wrote
};
// TlasReferenceParams::field_caster_flags (G268; docs/experiments/grass-shadows-g249.md, "8. What
// the sward's shadows cost"): **the near blades cast for the sun only**. Every record that carries
// the caster bit carries `k_ray_mask_bounce` too, every other record loses it, and a field-kind
// caster inside `field_caster_m` takes every bit but it, so the frame's bounce rays (which trace
// that bit alone with `k_gi_step_bounce_mask`) meet exactly what they met with the radius 0.
inline constexpr u32 k_field_caster_sun_only = 1u;
// And (G269, the same page, section 9) **their own records at a coarser cut**: a field-kind
// instance inside `field_caster_m` keeps the drawn record's mask it has with the radius 0, and its
// caster record — the cut the cull kept for it, `CullParams::raster` z and w — takes the caster
// bit alone, so the lights' rays meet that cut and not the picture's. Set only beside the cull's
// two words and with the casters in records of their own (R140).
inline constexpr u32 k_field_caster_coarse = 2u;
static_assert(sizeof(TlasReferenceParams) == 128);
inline constexpr u32 k_cluster_blas_none = 0xffffffffu;
inline constexpr u32 k_tlas_references_workgroup = 64;
inline constexpr u32 k_cluster_records_workgroup = 64;
inline constexpr u32 k_cluster_records_instantiate = 1u << 16;  // ClusterRecordParams::mode
// ClusterRecordParams::mode: **a traced-primary frame** (R110; renderer.md, "The caster policy").
// An instance flagged `k_instance_untraced` is left out of the records — no slot, no count — in a
// frame without this bit, which is every frame whose picture is rasterized; with it, the
// instance's **drawn** entries are bucketed, counted and built as any instance's are, so the ray
// path's primary rays meet it where the rasterizers draw it, while a caster entry of it (which the
// cull does not write in any case) never is. No light's ray meets it either way: its top-level
// record's mask has no caster bit (`instance_ray_mask`, cluster_cull.h).
inline constexpr u32 k_cluster_records_untraced_drawn = 1u << 18;
// ClusterRecordParams::mode: **past the capacity, every drawn structure before any caster** (R143;
// renderer.md, "What a frame past its capacity keeps"). The kind is then the keep key's top bit
// (`rt_keep_item_key`): every instance's drawn clusters are spent before any caster, largest on
// screen first, then the casters. Without it the drawn go before the casters at one size, which is
// right where the structures are the shadows only: a near tree's far side shadows more pixels than
// a far tree does. Where they are the picture (a traced-primary frame), a dropped drawn instance is
// a hole in it and a dropped caster a shadow's far side. The renderer sets it with the ray path.
inline constexpr u32 k_cluster_records_drawn_first = 1u << 19;
// ClusterRecordParams::mode: **the casters in structures of their own** (R140; renderer.md, "The
// casters in instances of their own"). The ranges write an instance's drawn run as bottom-level
// record i and its casters' run as record `caster_offset + i` (`blas_records` is then twice the
// slots long), and the emit pass builds a caster's record as a drawn one's — opaque where its
// material is, with the drawn record's micromap where it is masked — since the camera's rays never
// enter a caster's top-level record (`k_ray_mask_camera`). Without it a caster shares its
// instance's structure, non-opaque and without a micromap, as before.
inline constexpr u32 k_cluster_records_caster_instances = 1u << 20;
// ClusterRecordParams::mode: **the bottom-level structures are a capacity too** (R439; renderer.md,
// "The bottom-level set by what frames built"). The set is made for
// `ClusterKeepTables::structure_capacity` structures, which may be fewer than the frame wants: the
// ranges count what it wants (`k_cluster_record_count_blas_wanted`) and past it cut by a third
// prefix of the same keys (`RtKeepStructures`), into histograms of
// `k_rt_keep_histogram_bytes_capped`. Without it the set must hold a structure for every record.
inline constexpr u32 k_cluster_records_structures_capped = 1u << 21;
// The ranges' scan (clas_records.slang, `ranges_count_main` and `ranges_main`, and past the
// capacity `keep_cut_main`, `keep_ties_main`, `keep_fine_main`, `ranges_kept_count_main` and
// `ranges_kept_main`): a block of 1,024 instances to a group of 256 threads, four contiguous
// instances a thread. `instance_counts` holds, past its three thirds, per group of the scan
// (`cluster_ranges_groups`) two words of block sums and two of kept block sums, then eight drop
// words — the cut passes' indirect dispatch, the ties' and kept passes', and the state — then the
// keep keys, two words an instance (`cluster_ranges_keys_offset`). `cluster_ranges_drop_args` and
// `cluster_ranges_kept_args` are the two dispatches' byte offsets in it.
inline constexpr u32 k_cluster_ranges_workgroup = 256;
inline constexpr u32 k_cluster_ranges_block = 1024;
constexpr u32 cluster_ranges_groups(u32 instance_count) noexcept {
  const u32 blocks = (instance_count + k_cluster_ranges_block - 1) / k_cluster_ranges_block;
  return blocks > 0 ? blocks : 1u;
}
constexpr u64 cluster_ranges_drop_args(u32 instance_count) noexcept {
  return (u64{instance_count} * 3 + u64{4} * cluster_ranges_groups(instance_count)) * 4;
}
constexpr u64 cluster_ranges_kept_args(u32 instance_count) noexcept {
  return cluster_ranges_drop_args(instance_count) + 12;
}
constexpr u64 cluster_ranges_keys_offset(u32 instance_count) noexcept {
  return cluster_ranges_drop_args(instance_count) + 32;
}
constexpr u64 cluster_instance_count_words(u32 instance_count) noexcept {
  return u64{instance_count} * 5 + u64{4} * cluster_ranges_groups(instance_count) + 8;
}
// `record_count`'s words: 0 built (what the frame's own CLAS build reads as its count), 1 wanted, 2
// instances that lost their drawn clusters, 3 instances that lost their casters; with a cache, 4
// cached references kept, 5 cached references wanted, 6 misses (keys claimed this frame), 7 misses
// built into the cache (what its explicit build reads as its count), 8 misses the cache had no
// room for — built in the frame's own set since R114, and counted in words 0 and 1 — 9 slots
// evicted, 10 slots occupied after the frame, 11 of word 8's the frame's set had no room for
// either, which drew nothing that frame; and 12 (`k_cluster_record_count_blas`, R143) the
// bottom-level structures the frame builds — the instances that reference anything — which the
// ranges' first dispatch clears and `blas_compact_main` (tlas_references.slang) counts; and 13
// (`k_cluster_record_count_blas_wanted`, R439) those it wants, whatever it kept, 0 in a frame whose
// structures are not capped.
inline constexpr u32 k_cluster_record_count_blas = 12;
inline constexpr u32 k_cluster_record_count_blas_wanted = 13;
inline constexpr u32 k_cluster_record_count_words = 14;
constexpr u32 cluster_records_mode(u32 views, bool instantiate, bool untraced_drawn = false,
                                   bool drawn_first = false,
                                   bool caster_instances = false) noexcept {
  return (views & 0xffffu) | (instantiate ? k_cluster_records_instantiate : 0u) |
         (untraced_drawn ? k_cluster_records_untraced_drawn : 0u) |
         (drawn_first ? k_cluster_records_drawn_first : 0u) |
         (caster_instances ? k_cluster_records_caster_instances : 0u);
}

// Every instance's cluster bottom-level structure, built by **one** command into one buffer
// (implicit destinations), with each structure's address written to `addresses` by the build.
//
// It replaces a `ClusterBlas` per instance, and for two reasons. The memory: a structure with an
// explicit destination has to be reserved for everything it could ever hold, which for a scene is
// every cluster of its mesh in every view — the sum over the instances is `views * pairs`, the
// scene again — while one implicit build over `max_clusters` references in total is reserved for
// what a frame builds. And the time: one command in place of one per instance, each waiting on the
// last because they shared a scratch buffer, which was most of the ray tracing chain's
// milliseconds on a scene of 90 instances. The price is that an address is known only on the
// device after the build, so the top-level instance records take their `blas` field from
// `addresses` by a copy on the GPU rather than being written once on the host.
struct ClusterBlasSet {
  BufferResource data;       // every structure, packed by the driver
  BufferResource addresses;  // u64[max_structures], written by the build; storage, transfer source
  u64 build_scratch_bytes = 0;
  u32 max_structures = 0;  // bottom-level structures per build (one per scene instance)
  u32 max_clusters = 0;    // CLAS references over all of them
  u32 max_clusters_per_structure = 0;
  u32 alignment = 0;
  // The structures may reference CLAS that carry opacity micromaps (R120): the bottom-level build's
  // input says ALLOW_CLUSTER_OPACITY_MICROMAPS too, in the size query and in every build, exactly
  // as the cluster builds' inputs do (ClusterSetLimits::opacity_micromaps).
  bool opacity_micromaps = false;
};
bool cluster_blas_set_build_sizes(const Device& device, u32 max_structures, u32 max_clusters,
                                  u32 max_clusters_per_structure, ClusterBuildSizes& out,
                                  bool opacity_micromaps = false) noexcept;
bool create_cluster_blas_set(const Device& device, u32 max_structures, u32 max_clusters,
                             u32 max_clusters_per_structure, ClusterBlasSet& out,
                             std::string* error = nullptr, bool opacity_micromaps = false);
// Builds one structure per 16-byte record at `records` (k_cluster_blas_record_bytes each, as
// clas_records.slang's `ranges_main` writes them); `count` is a device address of a u32 count, or
// 0 for `max_structures`. The records' reference counts must sum to at most `max_clusters` and
// none may exceed `max_clusters_per_structure`.
void build_cluster_blas_set(CommandList commands, const ClusterBlasSet& set, DeviceAddress records,
                            DeviceAddress count, const BufferResource& scratch);
void destroy_cluster_blas_set(const Device& device, ClusterBlasSet& set) noexcept;

// A bottom-level structure over CLAS references (the addresses a ClusterSet build wrote). Built
// to an explicit destination, so its address is known when it is created and a top-level
// instance record can be written once.
struct ClusterBlas {
  BufferResource data;
  BufferResource record;       // k_cluster_blas_record_bytes; host visible
  BufferResource destination;  // u64: the explicit destination the build is told to use
  DeviceAddress address = 0;   // where the structure lives after any build (TlasInstance::blas)
  u64 build_scratch_bytes = 0;
  u32 max_clusters = 0;
  u32 alignment = 0;
  bool opacity_micromaps = false;  // as ClusterBlasSet::opacity_micromaps
};
bool create_cluster_blas(const Device& device, u32 max_clusters, ClusterBlas& out,
                         std::string* error = nullptr, bool opacity_micromaps = false);
// Writes the record on the host (`references`: a u64 array of CLAS addresses; `count` how
// many) and records the build.
void build_cluster_blas(CommandList commands, const ClusterBlas& blas, DeviceAddress references,
                        u32 count, const BufferResource& scratch);
// Records the build with whatever the record holds: for a record a shader wrote on the GPU.
// `record_address` overrides `blas.record`, which is how a scene keeps one contiguous array of
// bottom-level records for its instances (one shader dispatch writes them all) while every
// instance still has its own structure.
void build_cluster_blas_indirect(CommandList commands, const ClusterBlas& blas,
                                 const BufferResource& scratch, DeviceAddress record_address = 0);
void destroy_cluster_blas(const Device& device, ClusterBlas& blas) noexcept;

}  // namespace engine::gfx

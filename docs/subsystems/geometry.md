# geometry (domain)

G90 appends `ClusterSection::SwardVertex = 41`: `ClusterFileSwardVertex` is four bytes in order
ao, thickness, hue, age, all unorm8, parallel to cluster vertices. It is absent on other meshes,
paged with vertices, and validated for stride/count on full read. Unknown readers skip it.
`ClusterFileData::sward_vertices` holds it; external-stream form callers remap it using
`LodFormMap::vertices`, exactly as motion. No other section number is reserved by the sward.

**Purpose.** The cluster geometry format and its builder (docs/plan/04-renderer.md §4.3, ADR-0005). The cluster is the universal unit of rasterization, streaming, and acceleration-structure construction, so its layout is a contract shared by the content build, the mesh-shader and software-raster paths, the residency manager, and the acceleration-structure builder. This module owns that layout and the CPU-side builder over meshoptimizer. It also owns the **Loop limit-surface operator** a deformable region's render surface follows its cage through, and the **surface binding** that carries render vertices on it ([below](#limit-surfaces-and-surface-bindings)): both are geometry over a triangle mesh with no simulation in them, and the binding record is the same kind of per-vertex stream the skin binding is.

**Format (v1).** `ClusterDesc` (48 bytes, GPU-mirrored): vertex and triangle offsets and counts, a bounding sphere, and a normal cone for backface culling in meshoptimizer's form (an apex as three floats and one `u32` packing the axis as three snorm8 and the cutoff as a snorm8; `encode_cone`/`decode_cone`, `NormalCone`), **fit by `quantize_positions` to the triangles as floats and on the grid, with `k_cone_margin` of slack** ([Normal cones](#normal-cones-fit-to-what-is-drawn)). A cluster is entirely backfacing when `dot(normalize(cone_apex - camera), axis) >= cutoff`, which `cluster_backfacing` evaluates on the packed values exactly as the GPU pass does; a cutoff of 1 (`k_cone_none`) marks a cluster that is never culled, either because its normals spread too far or because the mesh is two-sided (`normal_cones = false` in either builder's options). Winding is the convention: counter-clockwise seen from outside is the front, the same rule the rasterizer uses. `ClusterMesh` holds the descriptors, cluster-ordered vertex positions (source vertices shared between clusters are duplicated, and `vertex_source` remembers where each came from), a parallel `VertexAttributes` stream (8 bytes per vertex: an octahedral normal in two snorm16, a UV in two half floats; `encode_normal_oct`/`decode_normal_oct`, `encode_half2`/`decode_half2`), and one packed `u32` per triangle holding three 8-bit local indices. Beside them, host side only, `vertex_ids` names every vertex by the point of the canonical base it stands for ([Canonical vertex identity](#canonical-vertex-identity)), which is the name a file written beside the mesh uses because `vertex_source` does not survive a rebuild.

**Quantized positions.** Positions also exist on one 16-bit grid per mesh: `quantized` (three `u16` per vertex, cluster-ordered, parallel to `vertices`) with `quant_origin` at the AABB minimum of `vertices` and `quant_scale` = the largest AABB extent / 65535, so q = round((p − origin) / step) clamped to 0..65535 per axis and a degenerate mesh keeps step 1. `quantize_positions` fills all three; every builder calls it last, so a merged mesh gets one grid over all of its parts rather than one grid per part. `dequantize_position` is the CPU reference for the shaders' `load_position`, and `validate_clusters` checks every vertex is within half a step and the floats' rounding ("What the grid check allows", next; a 20-unit terrain quantizes to a 3.05e-4 step, a unit mesh to 1.53e-5, a thousand-unit mesh to 0.0153). **Six bytes of position per vertex instead of twelve** on the GPU: the mesh-shader, vertex, and software rasterizers and the material resolve all read this stream (`gfx::MeshDesc`), so the float `vertices` are uploaded only where the acceleration structure builders need them. The stream is padded with one zero to an even `u16` count so a shader may read the last triple as two whole 32-bit words. Welded meshes stay crack-free: every cluster's copy of a shared source vertex quantizes the same float position on the same mesh-wide grid, so the copies land on the same integer triple and a seam's two sides move by exactly the same amount. Both builders take an optional `AttributeSource` (normals and UVs indexed like the source positions); missing normals are computed area-weighted from the faces (`compute_vertex_normals`), missing UVs are zero, and `fill_cluster_attributes` maps them through `vertex_source`, which also gives every LOD level its attributes because clusterlod keeps original vertices. Limits: at most 255 vertices and 512 triangles per cluster by the format; the builder default is 64 vertices and 124 triangles, which fits one mesh-shader workgroup.

**What the grid check allows** (G354, 2026-12-27; `grid_error_bound`, `cluster.cpp`). A coordinate
`p` that did not move comes back as `r`, off by half a step `s` from the rounding to an integer `q`,
and by what 32-bit floats round away. Each operation is off by at most `u` = 2^-24 of its result.
On the way there are three, `p - origin`, `1 / s` and their product, which together put `p`'s place
on the grid out by at most `3u / (1 - 3u)` of `|p - origin|`; `std::round` is exact, and the clamp
moves nothing, since that place never rounds past 65535. On the way back are two, `q * s` and the
sum with the origin. So

    |r - p| <= s / 2 + |p - origin| * 3u / (1 - 3u) + u * q * s + u * |r|

taken for each coordinate from its own numbers, and compared in double so the check rounds nothing of
its own; a coordinate that is not finite is refused outright. It was a fixed 1e-6 m past the half
step, which refused large meshes that were right: of coordinates at whole 64ths of a metre, 4 of
4,961 over 77.5 m, by up to 3.8e-6 m past the half step. The slack is widest at the end farthest
from the grid's origin. For a mesh that starts at zero it is five `u` of the extent there, and what
is refused is a coordinate farther from its grid point than:

| Extent | Half a step | Slack | Refused past | Before |
|---|---|---|---|---|
| 1 m | 7.63e-6 m | 2.98e-7 m | 7.93e-6 m | 8.63e-6 m |
| 77.5 m | 5.91e-4 m | 2.31e-5 m | 6.14e-4 m | 5.92e-4 m |
| 1,000 m | 7.63e-3 m | 2.98e-4 m | 7.93e-3 m | 7.63e-3 m |

So it is tighter than it was up to about 3.4 m and wider past that, never by more than a twenty-fifth
of the half step. **A mesh far from its own zero is allowed more, because its floats are coarser**:
1 m long at 999 m, the last sum alone rounds by up to 6e-5 m, eight times the half step. Such a mesh
has lost that much before any grid is made, and the remedy is to build it about its own origin.

**Builder.** `weld_vertices` comes first when the source is an exported file: it merges vertices whose position, normal, UV, skin binding, morph deltas, and canonical id are identical and drops unreferenced ones (meshoptimizer's multi-stream remap), because exporters write unindexed or seam-split meshes and the 64-vertex cluster limit then caps clusters at 21 triangles with no shared edges for the LOD builder to collapse (Suzanne: 11,808 vertices become 2,012 and 188 leaf clusters become 42; the SciFiHelmet: 70,074 become 14,085). Vertices that differ in any attribute stay apart, so seams keep their normals and UVs. It renumbers every vertex by first use in the index buffer, so **every per-vertex stream has to go through it** or be left in the old numbering; both builders therefore reach it through `assets::weld_vertices(MeshData&)`, which hands it everything the imported mesh owns ([assets](assets.md#the-weld), and "The builders' half, which was missing" under "Morph channels" below for what happened while they did not). `build_clusters` runs `meshopt_buildMeshlets`, `meshopt_optimizeMeshlet`, and `meshopt_computeMeshletBounds`, then lays the result out in the format above; the LOD builder computes the same meshlet bounds on each cluster's local indices because clusterlod's own bounds carry no cone. `validate_clusters` checks the invariants tests rely on: ranges and limits, every source triangle present exactly once (by sorted corner triple), every vertex inside its cluster's sphere, and every non-degenerate face normal inside its cluster's cone (within the half-angle whose sine is the cutoff, with slack for the snorm8 packing).

**LOD DAG.** `build_cluster_lod` (`cluster_lod.h`) runs meshoptimizer's reference cluster LOD builder (`demo/clusterlod.h`: clusterize, partition clusters into groups, simplify each group, repeat until one cluster remains) and lays every level out in the shared format, level 0 first. **What it hands that builder is the subject of its own section below** ("What the simplifier is given, and why"): the positions, the UVs as a weighted attribute, and a tag on every vertex that sits on an atlas seam — and deliberately not the normals, which cost between 28% and four times the triangles for nothing this defect cares about. Each cluster carries a `ClusterLodDesc` (48 bytes, GPU-mirrored) with two spheres and two errors: `own` is the bound of the group the cluster was simplified from (error 0 for original geometry) and `parent` the bound of its own group's simplified output (infinite when the group could not be simplified further). A view-dependent cut is one test per cluster with no hierarchy traversal: render when the projected own error is at or under the threshold and the projected parent error is over it. Errors are monotonic along every DAG path, so exactly one cluster per path passes for any threshold and the cut is crack-free by construction. `lod_selects`, `select_lod`, and `projected_error` are the CPU reference for the GPU pass in `domain/gfx/shaders/cluster_cull.slang` (error / max(distance - radius, znear) * cot(fov/2) * height / 2, in pixels). A 129×129 heightfield (32,768 triangles) becomes 727 clusters in 10 levels (341 leaves down to 1) in about 200 ms; engine-view's 257×257 terrain (131,072 triangles) takes 860 ms for 2,898 clusters in 12 levels. `merge_cluster_lod` joins DAGs built over parts of one mesh into one (streams concatenated, offsets and group indices shifted, level counts added, every level-0 cluster first) and reports which part each cluster came from; engine-view builds one DAG per glTF primitive so that every cluster has a single material, at the price of clustering and simplifying each material's triangles on their own. **Parts that must meet: `AttributeSource::locked`.** Parts built apart simplify their own borders, and two parts that share a border then disagree about it at every coarse level — a crack. A non-zero entry of `locked` is a vertex the simplifier never moves (`meshopt_SimplifyVertex_Lock`), and a caller cannot leave the spreading to the builder: a lock reaches the other vertices at its position only from the first of them by index, so a caller that marks every vertex at a position two parts share, every copy of it, gets parts that meet exactly at every level. The price is that a part's coarsest level keeps its locked border. The terrain rings are the first user: a ring is built in 128-cell chunks on the job pool and merged ([terrain](terrain.md#rings) has the numbers). Empty locks nothing and costs nothing; it is an attribute of the source, not an option, so it is no part of `cluster_cache_key`. An import's builders set it under an option that is ([part borders](#part-borders-locked-where-two-parts-meet)).

**A scene's meshes: one set of buffers, a grid each.** `merge_cluster_meshes` joins DAGs built over *separate meshes* into the one set of buffers a scene draws from, and differs from `merge_cluster_lod` in the two ways a scene needs. Each mesh **keeps its own 16-bit grid**: `quantized` is concatenated untouched (three `u16` at the merged vertex index, the whole stream padded to an even count once at the end) and `ClusterMeshPart` reports the origin and step to decode that mesh's vertices with, because quantizing a scene on one grid would spend the 16 bits on the distance between meshes rather than on each mesh's own detail — a 2 cm avocado beside a 20 m terrain would quantize to the terrain's step. And every mesh's clusters stay **contiguous**, so `{first_cluster, cluster_count}` names them and an instance reaches a cluster as `first_cluster + local`; within a mesh the level-0 clusters still come first, so a direct draw of the leaves is still the first `leaf_cluster_count` of them. **That reorders a mesh**, whenever its leaves were not already first — and a mesh laid out in pages, which is every mesh read from a `.clusters` container, has them last — so a caller's own per-cluster arrays have to be reordered with it: the optional `source_of_cluster` receives, for every merged cluster, the index it had in its own mesh, and mesh *m*'s run of it is what `permute_cluster_array` takes. The renderer's material map is such an array and was not reordered until 2026-09-24, which drew every multi-material mesh of every multi-mesh scene with other clusters' materials ([renderer](renderer.md#invariants), [the write-up](../experiments/first-interactive-session-2026-09-24.md)); `cluster_lod_tests.cpp` checks that every merged cluster is the one its entry names, that a paged mesh moves under `leaves_first` and nothing moves under `keep`, and that a per-cluster array permuted by the run lines up with the merge. `out.quant_origin`/`quant_scale` are the first mesh's, so a one-mesh merge behaves as before and `dequantize_position` on the merged mesh is only correct for that mesh. `gfx::MeshDesc` mirrors a `ClusterMeshPart` on the GPU.

**Cluster file.** `cluster_file.h` is the `.clusters` container `engine-content build` writes and the renderer loads instead of importing glTF and clustering at startup (docs/plan/07-content-pipeline.md §7.3): one `ClusterLodMesh`, a material index per cluster, the materials as a 64-byte GPU-shaped record (`ClusterFileMaterial`), the image paths those slots name, as the source gave them, or `pack:<path>` for a material pack's image, which stands under the reading host's pack and not beside the source ([materials](materials.md#a-packs-image-is-named-from-its-root), G360), the encoded bytes of the images the source embedded rather than named ("Embedded images" below), and the source mesh those paths are relative to. The layout is a 32-byte header — magic `CLST`, version, flags, section count, total bytes, content hash — then a table of `{kind, element_size, element_count, offset}` records, then the payloads, each at a 16-byte aligned offset from the start of the file. Little-endian, no pointers, every section an array of one fixed-size element that the reader and the writer move with `memcpy`, so a mapped file is already the bytes the GPU wants. The kinds (1 clusters, 2 lod, 3 vertices, 4 attributes, 5 triangles, 6 vertex_source, 7 level_cluster_counts, 8 cluster_material, 9 materials, 10 image_paths, 11 strings, 12 scalars, 13 quantized positions as `u16` triples, with the grid origin and step in the scalars record, 14 source_path, one NUL-terminated string naming the mesh the container was built from as it was given to the builder, 15 source_hash, two `u64` holding that source's content hash (`assets::source_mesh_hash`) and the build key over it and the options (`cluster_cache_key`)) are fixed and append-only, and **a reader skips a section whose kind it does not know**, so a file written by a newer build still loads as long as the sections this build requires are present; removing a required kind or changing an element's layout is a version bump. Everything that can be wrong is refused with its own message and leaves the output empty: a truncated file, the wrong magic, an unsupported version, a section that runs past the end, a content hash that does not match, a missing required section, or counts that do not agree — and, since T187, **a cluster whose vertex or triangle run reaches past its stream, or a triangle naming a vertex its cluster does not hold**, checked once at load before anything indexes by them (requantizing an older file included), because the hash is not cryptographic, a client names a container to `render.load`, and the same offsets become device addresses; the paged reader checks the runs against its section table's lengths and holds the per-vertex streams' lengths to the vertex count (`hostile_cluster_file_tests.cpp`). The paged reader carries no triangles, so **a page's triangles are checked as they land** (T194, `check_page_triangles` in `cluster_pages.h`: every cluster's runs inside its page's, every triangle's three locals below its cluster's vertex count, at the cost of the page's triangles once), and the renderer's streamer refuses a page that fails by name and never stages it ("cluster pages hostile: a landed page whose triangle leaves its cluster is refused"). The hash (`core/hash`'s `hash_bytes`) covers every byte after the header, so it pins the section table as well as the payloads, and `cluster_file_hash` computes the same value from a `ClusterFileData` in memory: that is the identity the derived-data cache addresses a built mesh by. Writes go through `io::publish_file` ([io](io.md#writing-a-file)), so a reader sees the old bytes or the new ones and never a mix; a rename refused because the file there is held is a success when that file already holds these bytes, and is otherwise tried again after waits of 5, 5, 10, 20, 40 and 80 ms before it fails. Suzanne is 199 KB (88 clusters in 7 levels), the FlightHelmet 5.3 MB (2,348 clusters in 10 levels). The source path is what tells a reader where an image *file* is: it resolves the relative image paths against `parent_path(source_path)`, and against the container's own directory when the file does not say (an older file, or a mesh built from bytes with no file behind them). An image the source did not put in a file of its own travels inside the container instead, which is what makes one drawable on its own ("Embedded images" below). The source *identity* is what makes an incremental build possible: `ClusterFileData::source_hash` and `build_key` are the two words of section 15, and `read_cluster_file_identity(path, ...)` reads them — the header, the section table, and the content hash checked exactly as a full read checks them, and then the sixteen bytes — without rebuilding the mesh. Both are zero in a container that recorded none, which an incremental build reads as "rebuild it" rather than as a hit: `engine-content build-all` skips an entry only when both match what it computes from the source now ([apps](apps.md)).

**Sections 35 and 36: a generated tree's motion contract** ([flora](flora.md#motion-attributes)). 35 `motion_parts` is one `ClusterFileMotionPart` (32 bytes: pivot, rest direction, length, parent, `k_motion_no_parent` for the root) per part that bends as one — a trunk, a frond, a branch — and 36 `motion_vertices` one `ClusterFileMotionVertex` (4 bytes: the part, and the bend weight as a 16-bit unorm) per cluster vertex, parallel to `Vertices` and paged with it as `Skin` is, while the table is resident. They are two kinds because the format's rule is one fixed-size element per section. Like 34 they are **written only when a generator emits them** (`ClusterFileData::motion_parts` not empty), so every imported mesh's container is the bytes it was and no cache version moved; a file without them is a rigid mesh. A reader refuses a stream whose length is not the vertex count or that names a part the table does not have. The renderer reads neither yet: they are what the trees' deform stage will read.

**Section 37: a generated tree's structural table** ([flora](flora.md#the-structural-table)). 37 `structural_parts` is one `ClusterFileStructuralPart` (16 bytes: the part's id in 35, its radius at its base and at its tip, and flags — `k_structural_load_bearing`, `k_structural_straight`, and since 2026-10-21 `k_structural_collider` (4: a part that stops a walker though nothing hangs from it, a shrub's stout stem; [flora](flora.md#the-shrub)), a new bit in the same word, so no record changed size and every older table reads the same) per part, in id order, resident: what a structure solver that builds platforms and bridges on a tree reads to know how thick a trunk or a limb is and which parts carry a structure. A table of its own rather than more bytes in the motion record, because that record is a deform stage's and every tree's. Like 34 to 36 it is **written only when a species emits it** (the second batch of flora species do; the palm, the broadleaf and the conifer do not), so every other container is the bytes it was; a reader refuses a record naming a part 35 does not have, or out of order.

**The material record.** `ClusterFileMaterial` is 64 bytes and stays 64 bytes: the first 32 are the original record — base color, metallic, roughness, and the base-color and normal image slots, indices into `image_paths` or −1 — and never move. The second 32 were `u32 pad[8]` and are now named one field per word, in order: `metallic_roughness_image` (pad[0]), `occlusion_image` (pad[1]), `emissive_image` (pad[2]), the emissive factor's three floats (pad[3..5]), `normal_scale` (pad[6]), and the packed `alpha` word (pad[7]: the alpha mode in bits 0..1, double-sidedness in bit 2, and the alpha cutoff as a unorm16 in bits 16..31, which is far finer than the 8-bit alpha it is compared against and is what keeps the record at 64 bytes; since R164 bits 4..11 hold a two-sided material's foliage optics, a transmittance share and a share of sphere normals in fifteenths, `alpha_word_with_foliage`, `alpha_word_transmit`, `alpha_word_spread`, zero in every older file and every material that is no foliage: [renderer](renderer.md#foliage-lit-from-both-sides)). Every one of those words **reads as "none" or "off" when it is zero**, which is exactly what a file written before they existed gives: that is why the three new image slots are **one-based**, 0 meaning no image and slot *n* naming image *n* − 1 (`encode_optional_image`, `decode_optional_image`, and `encode_alpha_word` with `alpha_word_mode`, `alpha_word_double_sided`, `alpha_word_cutoff` convert). Old containers therefore still load and simply carry no metallic-roughness, occlusion, or emissive texture — but they are also wrong in the sense the derived-data cache cares about, so `k_cluster_cache_version` went to 2 and an entry built before that lost the cache and was rebuilt (the constant has moved on since; `cluster_file.h` keeps its history, one comment line per bump, beside the current value).

**Derived-data cache.** The same header declares where a built mesh lives and what addresses it, because `engine-content` and `engine-view` have to agree byte for byte: what one writes, the other finds. `cluster_cache_key(source_hash, options, weld)` mixes the source's content hash (`assets::source_mesh_hash`: the glTF's own bytes plus the bytes of every external buffer its `buffers[].uri` names) with the per-cluster limits, the cone and ray-tracing switches, welding, and `k_cluster_cache_version`, which is bumped whenever a builder change would make an old entry wrong. It names nothing about the machine that built the entry, and does not need to: the build's output is the same from every compiler and instruction set ([below](#the-same-bytes-from-every-toolchain); version 13 is the one that made that true). `cluster_cache_path(ddc_root, key)` is `<ddc_root>/clusters/<key as 16 lower-case hex digits>.clusters`, and `find_ddc_root(start)` walks up from a directory — an executable's, in practice — to the first one holding an `AGENTS.md` and returns `<that>/ddc`, empty when there is none. Derived data is rebuildable and git-ignored ([07 §7.3](../plan/07-content-pipeline.md)); nothing under `ddc/` is ever committed.

**The limit the builder cannot fix, and the part of it the content build now repairs.** The seam rule stops a collapse crossing an island edge; it cannot make an island survive being smaller than a triangle. Both machine-generated characters have an island whose UV area rounds to **zero** texels of a 4,096 atlas (six triangles on one, a single triangle on the other), and once a level's triangles are larger than an island, the island's texture is unreachable however the collapse is chosen — the geometry simply has nowhere to put those UVs. For a genuinely fragmented atlas that is a **texture-space** problem with texture-space fixes: repack the atlas with fewer, larger islands, or bake per-level textures in the content pipeline ([07 §7.4](../plan/07-content-pipeline.md#74-validation-rules-automatic), where the fragmentation validator belongs). The first of those exists now, on request: `engine-content build --atlas repack` ("Fragmented atlases: the content build's own", below, and [atlas](atlas.md)). But an island **under one texel** is not texture: nothing of it can be sampled as itself at any mip, so folding it into the island beside it loses nothing, and both builders now do that before the weld ("UV-degenerate triangles: the repair" below). `engine-content stats` reports the numbers that say how close a mesh is to the wall — `islands`, `seam_fraction`, `smallest_island_texels_4096` and its triangle count — counted over **atlas points** (a position and a stored UV), so a hard edge inside an island does not split it.

**Not yet.** Quantized positions for the acceleration structure builders (`gfx/acceleration.h`, `gfx/cluster_acceleration.h` and engine-view's `--raster rt` still read the float `vertices`, which is why both streams are kept; the builders take a vertex format, so this is a format change, not a shader change), per-cluster grids finer than the mesh-wide one, tangents, the per-level BVH clusterlod can build over groups (the flat cut is one thread per cluster, which is fine until scenes reach millions of clusters), the GPU half of streaming (pages are built and stored — see "Pages and streaming" below — but the feedback buffer and the GPU residency manager are not), and precomputed cluster-AS inputs.

**Public API.** `domain/geometry/cluster.h`: `ClusterDesc`, `k_cone_none`, `k_cone_margin`, `k_cone_margin_cos`, `k_cone_margin_sin`, `NormalCone`, `encode_cone`, `decode_cone`, `cluster_backfacing`, `VertexAttributes`, `SkinBinding`, `k_max_skin_joints`, `make_skin_binding`, `MorphChannel`, `MorphSlice`, `MorphChannelSource`, `VertexIdSource`, `k_no_vertex_id`, `vertex_id_source_name`, `position_weld_ids`, `AttributeSource` (with `vertex_ids`, `vertex_id_source` and `locked`), `ClusterBuildOptions`, `ClusterMesh`, `weld_vertices`, `morph_vertex_keys`, `build_clusters`, `fill_cluster_attributes`, `fill_cluster_morph`, `pad_morph_streams`, `append_cluster_morph`, `morph_delta_at`, `validate_morph_stream`, `morph_bounds_padding`, `compute_vertex_normals`, `encode_normal_oct`, `decode_normal_oct`, `encode_half2`, `decode_half2`, `f32_to_f16`, `f16_to_f32`, `quantize_positions`, `dequantize_position`, `validate_clusters`. `domain/geometry/limit_surface.h`: `CsrMatrix` (`rows`, `nonzeros`, `max_row_width`, `bytes`), `apply`, `k_loop_max_level`, `LoopParentKind`, `LoopParent`, `LoopSurfaceOptions`, `LoopLimitSurface`, `build_loop_limit_surface`, `limit_normals`. `domain/geometry/surface_binding.h`: `SurfaceBinding` (10 bytes, pinned by the size table), `k_surface_binding_max_triangles`, `surface_binding_can_represent`, `binding_weight`, `binding_barycentrics`, `binding_normal_offset`, `SurfaceBindOptions`, `SurfaceBindReport`, `bind_to_surface`, `validate_surface_bindings`, `surface_displacement`, `apply_binding`. `domain/geometry/cluster_lod.h`: `ClusterLodDesc`, `SeamRule`, `ClusterLodOptions` (including `id_seams`, `up`, `refuse_folds`, `loose_islands`, `part_borders` and `bound_closed_parts`), `imported_lod_options`, `FoldGuardStats`, `AggregateStats`, `ClusterLodMesh` (including `fold_guard` and `aggregate`), `k_lod_cover_bitmap`, `LodCutCover`, `measure_lod_cover`, `build_cluster_lod`, `ClusterLodLevel`, `build_cluster_lod_levels`, `authored_lod_sphere`, `widen_lod_spheres`, `ClusterLodHierarchyLevel`, `build_cluster_lod_hierarchy`, `k_lod_no_coverage`, `k_default_foliage_px`, `pack_lod_coverage`, `lod_coverage_own`, `lod_coverage_parent`, `lod_fade_split`, `merge_cluster_lod`, `ClusterMeshPart` (including `vertex_id_source`), `merge_cluster_meshes`, `LodView` (with `foliage_px` and `fade`), `projected_error`, `lod_selects` (with or without a coverage word), `select_lod` (likewise), `select_lod_raw`, `validate_cluster_lod`, `k_fold_facing`, `LodFoldLevel`, `count_lod_folds`, `AttributeErrorOptions`, `AttributeError`, `measure_lod_attribute_error`. `domain/geometry/stress_mesh.h`: `ShreddedAtlasOptions`, `ShreddedAtlasMesh`, `build_shredded_atlas_torus`, `build_atlas_probe_texture`, `MorphFixtureOptions`, `MorphFixtureMesh`, `build_morph_sphere`, `morph_fixture_position`, `morph_fixture_normal`. `domain/geometry/uv_repair.h`: `k_uv_degenerate_texels`, `UvRepairRange`, `UvRepairOptions`, `UvRepairReport`, `repair_uv_degenerate_triangles`, `uv_area_texels`, `stored_uv_area_texels`. `domain/geometry/zero_area_repair.h`: `ZeroAreaRepairRange`, `ZeroAreaRepairReport`, `spans_zero_area`, `repair_zero_area_triangles`. `domain/geometry/part_borders.h`: `PartBorderRange`, `PartBorderStats`, `lock_part_borders`, `OpenBorderStats`, `lock_open_borders`. `domain/geometry/cluster_file.h`: `k_cluster_file_version`, `k_cluster_file_alignment`, `ClusterSection`, `cluster_section_name`, `ClusterFileHeader`, `ClusterFileSection`, `ClusterFileScalars`, `ClusterFileMaterial`, `encode_alpha_word`, `alpha_word_mode`, `alpha_word_double_sided`, `alpha_word_cutoff`, `encode_optional_image`, `decode_optional_image`, `ClusterFileImage`, `ClusterFileTexture`, `k_motion_no_parent`, `ClusterFileMotionPart`, `ClusterFileMotionVertex`, `k_structural_load_bearing`, `k_structural_straight`, `ClusterFileStructuralPart`, `ClusterImage`, `ClusterFileData` (with `textures`, `material_sampling`, the generator section's `generator`, `generator_kind`, `generator_params`, the motion contract's `motion_parts` and `motion_vertices`, the structural table's `structural_parts`, the chain's `impostors` and section 39's `lod_coverage`, section 40's `cover_mask` (a cover companion's per-vertex mask, written only by the cover generator: [cover](cover.md))), `cluster_material_sampling`, `write_cluster_file`, `read_cluster_file`, `read_cluster_file_memory`, `read_cluster_file_identity`, `cluster_file_hash`, `ClusterImageSummary`, `summarize_cluster_images`, `k_cluster_section_kinds`, `ClusterFileReader` (`open`, `close`, `valid`, `file`, `path`, `header_hash`, `element_count`, `range`). `domain/geometry/material_sampling.h` ("How a material samples its images" below): `k_slot_base_color`, `k_slot_metallic_roughness`, `k_slot_normal`, `k_slot_occlusion`, `k_slot_emissive`, `k_material_slots`, `TextureWrap`, `TextureFilter`, `TextureSampler`, `TextureTransform`, `TextureSlotSampling`, `pack_texture_sampler`, `unpack_texture_sampler`, `texture_wrap_name`, `ClusterFileSlotSampling`, `ClusterFileMaterialSampling`, `encode_material_sampling`, `decode_material_sampling`.

**Depends on.** `base`, `containers`, `math`, `hash` (the container's content hash), `io` (atomic writes and reads); meshoptimizer v1.2 (MIT, third_party/LICENSES.md).

**Testing.** `tools/dev.ps1 test -Filter geometry`: grids at the default and at tight limits, a single triangle, rejected inputs, packing helpers, the size tables; attribute encoders round-trip normals to 2e-4 and UVs to a thousandth, computed normals of a flat grid, and attributes following `vertex_source` in both builders; cone packing round-trips with the cutoff rounded up, a 2,208-triangle sphere gives 80% of its clusters a cone, a camera at four radii finds 20% to 60% of them backfacing (never one facing it, always one on the far side), the center sees the back of nearly all of them, cones switch off, and a cone pointed inward fails validation; a unit sphere quantized on a 0.0153 step (a triangle a thousand units away stretches the grid) turns grid normals up to 0.19 rad from the float ones, and from 96 cameras no cluster the cone test culls holds a grid triangle facing the camera (with meshoptimizer's cones, one did); on a tilted plane, a triangle with two coincident corners and a float sliver collinear to rounding neither fail validation nor widen a cone past 3/127 (meshoptimizer's own was 99/127); welding folds an unindexed grid's 384 corners back to its 81 vertices with every corner still on its position, keeps a corner with a different normal apart, and drops an unreferenced vertex; quantization gives a unit grid a 1.53e-5 step and a 3.05e-5 one to a sphere, both within half a step everywhere, the same grid a thousand units across a 0.0153 step, an even `u16` count no larger than 3 per vertex plus one, identical integer triples for every copy of a shared vertex, and a degenerate mesh the identity grid; for the DAG, a terrain that validates (level 0 covers the source exactly once, own error never exceeds parent error, raw cuts are never empty and never grow with the threshold), each level smaller than the last, view-dependent cuts that coarsen with distance (full detail up close, a fraction of the triangles far away), the RT configuration, rejected input, and two terrains merged into one mesh that validates against the shifted source indices, keeps its leaves first, names each cluster's part, cuts to the union of the parts' cuts, and carries one grid coarser than either part's over the whole thing. For the container, a terrain DAG wrapped with two materials and three images — one named by a path, two embedded with the same bytes — is written, read back, and compared array by array (and the result revalidated), one material filling all eight of the record's formerly padding words and the other leaving them zero as an older file does, so the round trip covers both the new fields and the reading of a file that has none of them, reading the same bytes from memory gives what reading the file gives, the header's hash is the one `cluster_file_hash` computes, every payload offset is 16-byte aligned and inside the file, a section of an unknown kind inserted by the test is skipped, the source identity round-trips through `read_cluster_file_identity` as well as through a full read and comes back zero (rather than as a failure) from a file whose identity section this build would not recognize, and a truncated file, a wrong magic, an unsupported version, a section moved past the end, a flipped payload byte, and a required section renamed away each fail with their own sentence and an empty result. The size table pins the header, the section record, the scalars, `ClusterFileMaterial`, `ClusterFileImage`, and `ClusterFileTexture`, which are the format itself. The gfx mesh-shader and cull tests consume the format on the GPU, and `tools/dev.ps1 test -Filter engine_content` builds a container end to end. The cache-key test also pins the **build options that decide which triangles survive**: the two attribute weights and all three seam rules move the key, because a container built with one set of them is not the answer to a question that asked for another; so does a heightfield's `up`, and `refuse_folds` with it, while `refuse_folds` without an `up` leaves the key as it was.

**Testing (the same bytes from every toolchain).** `determinism_tests.cpp`: the margin's cosine and sine constants agree with the C library to an ulp; and an exact fixture — no C library call and no float arithmetic that could round differently anywhere made it — built through the ids, the weld, the LOD builder, the pages and the container, raster and ray-tracing, matches a committed table of section hashes ([The same bytes from every toolchain](#the-same-bytes-from-every-toolchain) has what it covers, what a failure means, and when the table may be replaced).

**Testing (morph).** `morph_tests.cpp`: the fixture is deterministic to the bit on two builds, its face rig's deltas are under a quarter of a dense table, and its wide-`falloff` form touches every vertex; the quantization's worst error over 2,210 deltas is an eighth of the position grid's own (the table above is this test's `MESSAGE` output); the weld gains exactly `morph_seam_vertices` vertices when the morph key is supplied and no more, and the channels it remaps come back sorted, deduplicated and in range, and still build and validate; and where the deltas **land**: a strip of four quads written as a triangle soup after one unreferenced vertex, with one channel its coincident copies agree on and one they disagree on across the middle, welds to 12 vertices (the agreeing copies merged, the disagreeing ones kept apart, the unreferenced one dropped), and all 48 (cluster vertex, source vertex, channel) triples through the LOD builder carry the unwelded source's delta — while the same strip welded without the channels, as both builders did before cache version 11, gets 24 of them wrong, which is the fixture proving it can see the defect; every cluster of a 369-cluster nine-level DAG carries its source vertex's deltas with 56 clusters touched by nothing at all and a directory far smaller than clusters times channels; `merge_cluster_lod` doubles the slices and the deltas of two identical parts and keeps the per-cluster slice counts as a multiset (the deltas cannot be re-looked-up there, because the merge shifts each part's `vertex_source` into its own range of a doubled source — the test says so rather than asserting something weaker and calling it the same check); `merge_cluster_meshes` concatenates two different rigs and the second mesh's slices never name the first's channels; `build_cluster_pages` keeps every cluster's slice count and its deltas, and the page bytes go up by exactly the stream; the container round-trips every one of the seven sections field by field and a mesh with no channels writes them empty and reads back with none; and five broken meshes each fail `validate_clusters` with their own sentence. `morph_bounds_padding` is checked both for its arithmetic and for actually bounding the fixture at a set of played weights.

**Testing (the atlas seam).** `atlas_seam_tests.cpp`: the fixture is a torus of 288 islands in a 17×17 atlas with 4,608 of its 7,200 vertices on a seam, every vertex within 1e-4 of the torus, every UV inside the unit square, and the same bytes on a second build; the probe texture's adjacent slots differ by more than 60 of 255, far more than the within-slot gradient. Then the measurement itself: the finest cut against itself is 0.0008 texels and 0.04° at worst (the half-float floor, and nothing else), two runs agree to the bit, and an empty cut, an out-of-range cluster and a mesh with no attributes each fail with their own sentence. Then the defect and the fix, at a matched triangle budget — the numbers in "What the simplifier is given" above are this test's `MESSAGE` output, and the assertions are that a position-only build puts more than 10% of the surface over the tolerance with a worst sample past 500 texels, while the attribute-aware build keeps every sample under 120 (half an atlas slot: it cannot have left its island), under 3% over the tolerance, and a mean at least ten times smaller. And the cost ordering: `lock` reaches a coarser cut that is strictly larger than `protect`'s in strictly fewer levels. The weight table above is a **skipped** case in the same file, `cluster lod: what the attribute weights cost` — kept as code so the default can be re-taken rather than re-argued, skipped because it builds ten DAGs and asserts nothing the defaults do not already assert; run it with `-ns -s`.

**Performance notes.** The builder is a content-build step, not a frame-loop one; the exceptions are the limit operator's matvec and the binding transfer, which are per-frame work with their own bench (`engine_geometry_bench`, rows in [Limit surfaces and surface bindings](#limit-surfaces-and-surface-bindings)). The GPU reads `ClusterDesc`, the packed triangle words, and the quantized positions directly through device addresses; the 16-bit grid halves position bandwidth and footprint (6 bytes a vertex instead of 12) at a cost of under two thousandths of a pixel at 320×240 on a 20-unit terrain. Deriving canonical vertex ids for a mesh with none (`position_weld_ids`, [Canonical vertex identity](#canonical-vertex-identity)) is one sort per import: `geometry.vertex_ids.position_weld` takes **7.5 ms for 65,536 vertices and 146 ms for 1,048,576** (140 ns a vertex; `msvc-release`, i9-10980XE, 2026-09-23, after a 300 s `--wait-quiet` that never came — 13–15% of the CPU in other processes and another agent's GPU suite holding the lock, so upper bounds). At that rate the 539,596-triangle character of "What the simplifier is given", which builds in 2.2 s, pays 40 ms for its ids if its exporter indexed it (296,304 vertices) and about 230 ms if it did not (1.6 million corners), since the ids are derived before the weld; a radix sort over the 96-bit key is the obvious speed-up if a measurement ever asks for one.

## The same bytes from every toolchain

**The rule.** A container is a function of its source and its options — **not of the compiler, the instruction set or the C library that built the tool**. That is what makes the derived-data cache key honest: `cluster_cache_key` names the source's bytes, the options and `k_cluster_cache_version`, and nothing about the machine, so a container one machine writes and another reads — a shared cache, the package-tests zip, a container copied beside its source, harness numbers compared across machines — has to be the mesh the reader would have built. Until 2026-09-24 it was not, and nothing said so.

**What was wrong, and where.** Two agents noticed on 2026-09-24 that the desktop and the Pascal server build different LOD DAGs for what reads as the same terrain (the gfx cull test's 184 clusters against 181, the occlusion test's 726 against 728, E1's heightfield 46,628 against 46,639). The bisection ([the experiment](../experiments/content-build-determinism.md)) found **two separate causes**, and neither was the one the numbers suggested:

- **The tests' terrain is not the same input on the two machines.** It is made at run time with `std::sin` and `std::cos`, and MSVC's C library and glibc do not agree on the last bit of every one of those floats. From the same *bytes* — the 65×65 and 129×129 terrains MSVC made, dumped and loaded on Linux — the server builds MSVC's 184 and 727 clusters exactly, where from its own it builds 181 and 728. So the counts above are the C library, not the builder; every glibc build without contraction gets the same other input, and every build is self-consistent. The builder is not asked to fix an input, and nothing here does ([Follow-ups](../experiments/content-build-determinism.md#follow-ups) has the fixtures).
- **At x86-64-v3, GCC and Clang built a different mesh from the same bytes.** Eleven sources (the two terrains as glTF files, nine Khronos samples), `engine-content build` on each toolchain and `engine-content info`'s per-section hashes compared: MSVC 14.51 (v3, debug and release), GCC 13 at v2 and GCC 14 on the v2 server agree **byte for byte on every section of all eleven**; GCC 13 at v3 and Clang 18 at v3 each build a third and a fourth DAG (Suzanne 88, 87 and 87 clusters; SciFiHelmet 596, 598 and 593; the Corset 450, 443 and 447). A probe that hashed every stage of the LOD build on identical input placed it **inside meshoptimizer**: `meshopt_generatePositionRemap` and `meshopt_partitionClusters` agree everywhere, while the clusterizer's vertex order (`meshopt_buildMeshletsFlex`, on an exact heightfield), the sphere fit (`meshopt_computeClusterBounds`) and the simplifier's collapses and errors (`meshopt_simplifyWithAttributes`) do not. The cause is **floating-point contraction**: GCC fuses `a*b + c` into one rounding by default, Clang within one expression, both only where FMA exists, and MSVC's `/fp:precise` never. GCC 13 at v3 with `-ffp-contract=off` builds MSVC's bytes on all eleven.

**What the build does about it.** Three things, and the second is the one that was learned the hard way.

1. **No contraction anywhere in the tree** (`cmake/EngineFpContraction.cmake`, [ADR-0035](../adr/0035-no-floating-point-contraction.md)): `-ffp-contract=off` for every GCC and Clang target, third-party libraries included, before anything is fetched or added — the CPU baseline's placement and for the same reason. MSVC needs nothing.
2. **Not per module, because per module leaks.** The first version turned contraction off for meshoptimizer, `assets`, `atlas` and this module's builder sources only, and it passed both golden tests on every toolchain — as it still does after the end-to-end fixture was given a distinct, oblique normal at each of its 16,641 vertices, so the tests do not see this hole; the eleven-source comparison did — while on `linux-clang-debug` three of the eleven sources (FlightHelmet, Lantern, the Corset) still built containers that differed, in `attributes`: five normal components of FlightHelmet's 144,735 cluster vertices and one of the Lantern's, each a single snorm16 step apart. `core/math` is header-only, so `dot(Vec3, Vec3)` is a weak definition in every object that uses it; at `-O0` nothing is inlined, and the linker keeps the first copy it meets. In `engine-content` that was `main.cpp`'s, compiled with contraction and holding two `vfmadd` instructions, while `gltf.cpp` — the caller, compiled without — had a copy of its own that lost. Any function the optimizer declines to inline at `-O2` is the same hole. With the flag on every target the same build agrees on all eleven. The rule that has no such hole is that nothing in a binary that can run the content build contracts, and every binary can (`engine-view` builds on a cache miss).
3. **No C library call in a decision.** meshoptimizer's kernels call nothing but `sqrtf`, which IEEE requires to be correctly rounded. The cone refit called `std::acos`, `std::cos` and `std::sin`, whose last bit is the platform's; it now tracks the widest normal as the smallest **cosine** and adds `k_cone_margin` by the angle-sum identities over `k_cone_margin_cos`/`k_cone_margin_sin`, the correctly rounded constants written out in `cluster.h` (checked against the library to an ulp). On the eleven sources it builds the same cones to the byte as the library version did. Every sort in the builders is already a total order, and no hash map's iteration order reaches a container. **A lint holds the third** (`libm` in `tools/lint.ps1`, roadmap T248), because a golden does not: it records the bytes the toolchains agree on and cannot show that no library call is there (W215 put `std::pow` and `std::log` back into the wind field's build and its golden did not move on MSVC). In the engine code of this module, `domain/texture`, `domain/wind_field`, `domain/fracture` (roadmap T466) and `domain/atlas` (roadmap G7; not xatlas, G328) — their tests and benches make inputs and references, and are not read — a call of `sin`, `cos`, `tan`, their inverses and hyperbolics, `atan2`, `pow`, `exp`, `exp2`, `expm1`, `log`, `log2`, `log10`, `log1p`, `hypot`, `cbrt`, `erf`, `tgamma` or `lgamma`, bare, `std::` or `::`, with or without its `f` or `l`, is refused; `engine::det` (`<core/math/deterministic.h>`, fdlibm's ports) and `sqrt` are the way through, and a use that decides no byte carries `// engine-lint: allow-libm <reason>`, the reason required. The reviewed ones: `measure_lod_attribute_error`'s grid size and angles (a measurement for `engine-content stats` and the tests), `check_cone`'s two (the validator, with half the margin as slack), the binding deviation's angle (a report), the texture report's PSNR, `atlas`'s rebake error's angle (a report), and `stress_mesh.cpp` whole (fixture sources made at run time, below). One file is on the rule's Pending list, reported on every run and not failing it: `limit_surface.cpp`, whose seven calls make the Loop limit operator's masks, a build output. Moving them to `engine::det` was measured first (`limit_mask_libm_tests.cpp` enumerates every valence to 65,536, the fans to 1,024): on MSVC 63,695 of 1,901,054 mask values differ from the C library's, by up to 7 ulp, 166 of them at valences up to 64, so the move changes built bytes and needs a cache version and the pins retaken (roadmap T370). A Pending entry whose file the rule finds nothing in any more is refused, so the list only shrinks. A wrapper elsewhere that calls the library (`core/math`'s `slerp`, `quat_from_axis_angle`, `perspective`) is not seen by the rule; no builder calls one.

**What it costs** ([the experiment](../experiments/content-build-determinism.md#what-it-costs) has the tables and the machine's state). On MSVC, nothing: it never contracted, and its binaries are the same code. On GCC 13 at x86-64-v3 the content build is **about 12% slower**: the six 1.8–2.0 M-triangle Tripo landmarks take 59.0 s instead of 52.7 s (fastest of two rounds each, `--jobs 1`), and forty E10 props 26.7 s instead of 24.1 s — which is where MSVC already was (56.6 s and 22.1 s on the same files, unchanged by this). The alternative was a toolchain identity in the cache key, which costs every cross-machine cache hit instead of a tenth of a Linux v3 build, and is not even a stable identity — GCC contracts at `-O2` and not at `-O0`, so a debug and a release build of one compiler would have needed different keys. The flag also costs GCC's per-frame float kernels at v3 what fusion gave them — about a tenth for the limit surface and the binding, a tenth to a third for anim's skeleton kernels, and up to three fifths for `core/math`'s quaternion-to-matrix and inverse rows — while leaving most of them faster than MSVC's build of the same code ([ADR-0035](../adr/0035-no-floating-point-contraction.md) has the rows and the way to take fusion back where it matters).

**What is not covered.** Inputs made at run time with the C library: the gfx and renderer tests' terrains, and the renderer's procedural heightfield, are different inputs on MSVC and glibc and will stay so until they are made without `std::sin`. The atlas repack (`--atlas repack`, [atlas](atlas.md#determinism)) is compiled without contraction like everything else and had an unstable sort fixed on the way, but xatlas calls `acosf`, `sinf`, `cosf` and `atan2f` (roadmap G328), and three E10 props repacked on MSVC and GCC still differ — two only in the UVs' low bits and the images, one throughout — so a repacked container is not yet the same bytes everywhere. And the GPU is not a toolchain this rule reaches: the cull pass's own arithmetic is what `k_cone_margin` is for.

**The test.** `determinism_tests.cpp` builds a fixture whose every coordinate is an exact binary fraction made with integer arithmetic — a 65×65 heightfield of integer bumps in two UV islands with a seam of doubled vertices, one morph channel of exact deltas, no normals so the builder computes them, derived vertex ids — through the ids, the weld, the LOD builder, the pages and the container, for the raster and the ray-tracing configurations, and compares the hash of every section with a table committed in the test: 180 clusters in 8 levels and 2 pages, and 266 in 8 and 3. The table was taken on MSVC and is reproduced by GCC 13 and Clang 18 at v3 in the container and GCC 14 at v2 on the server. `apps/engine_content/tests/determinism_tests.cpp` does the same end to end through a GLB with a transformed node ([apps](apps.md)); GCC's `engine-content` from before the change fails it in thirteen sections. What neither fixture catches is the narrow linker leak above, which is why the flag is tree-wide rather than trusted to a test: it closes that hole by construction. **A failure is a bug until shown otherwise**: the table is right on MSVC, where nothing contracts, and on every v2 build, where nothing can, so a v3 build that disagrees has something contracting or calling the library. Only a deliberate change to the builder, its defaults or the format replaces the table — together with a bump of `k_cluster_cache_version` — and the failure message prints the replacement in the form the source wants.

## Normal cones: fit to what is drawn

**What a cone promises.** A cluster the cone test culls — `dot(normalize(apex - camera), axis) >= cutoff` — has every triangle facing away from the camera. That rests on two facts about the stored cone, and only two: every triangle normal lies within `asin(cutoff)` of the axis, and the apex lies behind every triangle's plane. Then the direction from the camera to the apex is within `90° - asin(cutoff)` of the axis, hence within 90° of every normal, and the camera is behind every plane.

**Why meshoptimizer's cone was not enough**, three ways, each measured:

1. **It has no margin by construction.** Its cutoff is tight around the normals *its* float arithmetic computed, its apex sits exactly on the plane of the extremal triangle, and the snorm8 round-up adds anywhere between 0 and 1/127.
2. **It is fit to the floats, and the rasterizers draw the grid.** On a coarse grid (a unit sphere beside a triangle a thousand units away, a 0.0153 step) the grid turns triangle normals up to 0.19 rad from the float ones. With meshoptimizer's cones, one of 888 culls from 96 cameras dropped a grid triangle that faced the camera.
3. **It trusts one copy of the arithmetic.** With FMA contraction — GCC and clang at x86-64-v3, never MSVC's `/fp:precise`, never a v2 build (and since [ADR-0035](../adr/0035-no-floating-point-contraction.md) no build of this tree at all; the GPU's arithmetic is still not the builder's, which is what the margin keeps covering) — `a*b - c*d` with `a*b == c*d` is not zero but the rounding error of the product. A triangle with two coincident corners (a UV sphere's pole) has `e1 == e2`, so every component of its cross product is `x*y - x*y`, and fused it comes out 8.6e-12 long on a unit sphere, pointing wherever the residue says. meshoptimizer's residue happened to fall inside its cone; the old validator's own residue was shorter than `normalize`'s epsilon, came back as the zero vector, passed the absolute `|n|² <= 1e-24` degenerate test, and failed the `morph_tests.cpp` LOD case on all four v3 Linux presets while MSVC and every v2 build passed ([local Linux builds](../ci/local-linux.md#what-the-first-v3-runs-found)). The same effect with no FMA at all: on MSVC, a sliver on a tilted plane whose third corner is collinear up to rounding widened meshoptimizer's cone for a flat cluster to 99/127.

**What the builder does now.** `quantize_positions` refits every cone — it owns the grid, so a new grid always means new cones — in double precision, over **both** representations of every triangle: the float one the ray tracers build and the grid one the rasterizers read.

- A triangle **thinner than one grid step** (its height over its longest edge) is left out, in either representation. The grid is the precision positions reach the rasterizers at, so its facing is whatever rounding made it — to the rasterizers and to every float normal, whose residue on a unit mesh is a hundred times thinner still — and it covers a pixel only at a zoom where a grid step does. Coincident corners are caught before any arithmetic.
- The **axis** is meshoptimizer's or the mean of the normals that count, whichever needs the narrower cone, because meshoptimizer centres its axis on every normal it computed, residues included.
- The **cutoff** is `sin(widest + k_cone_margin) * max(1, |axis|)`, rounded up to 1/127: the GPU normalizes the axis after the world transform and `cluster_backfacing` does not, and the factor makes either reading safe.
- The **apex** is `C - axis * t` with `t` large enough that every plane has it `k_cone_margin` × distance behind, plus the half-ulps of storing it as three floats and of the shader dequantizing a grid corner in f32.
- A cone that would be wider than meshoptimizer's own limit (cos 0.1) becomes `k_cone_none`, and so does a cluster with no triangle left.

**`k_cone_margin` is 1e-3 rad** (`cluster.h`). It is the room a normal computed some other way has to move: another compiler or baseline, the GPU, and — the largest term — a world transform the cull pass treats as uniform although its scales differ by up to 1e-4 (`gfx::set_instance_transform`, whose comment points back here), which turns a normal against the axis by that much. Rounding is 1e-6 and below. It costs 0.06° of culling.

**The validator checks the promise, not the builder.** `validate_clusters` recomputes both representations of every triangle and requires each normal to sit at least half the margin inside the packed cone and each plane to have the apex at least half the margin behind it — half, so the check says "the margin is there" without depending on the builder's arithmetic to the last bit. The error names the cluster, the triangle, the representation and the two numbers.

**What it cost.** Nothing measurable on real content. `engine-view --mesh <sample> --no-cache --no-occlusion` at its default view (1280×720, every sample at its leaf level there), counting the visible (instance, cluster) pairs with cones on and off, with the refit and with it switched off in an otherwise identical build: SciFiHelmet 230 of 232, BoomBox 42 of 47, Corset 103 of 103, Suzanne 39 of 42 and Fox 8 of 8 are identical either way, and FlightHelmet culls **one more** with the refit (334 of 343 against 335), because the mean normal sometimes makes a narrower axis than meshoptimizer's. These are counts, so the shared machine does not move them. The synthetic cases: the sphere at the default grid keeps all 24 cones and the same 10 of 24 clusters backfacing from the test's camera, and the coarse-grid sphere keeps all 24 cones and culls 849 times over the 96 cameras where meshoptimizer's cones culled 888 (−4.4%), the difference being exactly the room its grid needs. `k_cluster_cache_version` went to 9: an older entry's cones are the wrong ones.

**What it does not cover.** A triangle thinner than a grid step, by design. A world transform whose scales differ by more than 1e-4, which the cull pass does not cone-test at all. And a **deformed** instance, which it does not cone-test either, for the reason below.

**A deformed instance is never cone-tested.** Its triangles are not the ones the cone was fit to: a skinned, morphed or `--deform` instance draws every position out of the frame's deformed-vertex pool, and a skinned limb turns its normals by far more than any margin. Until 2026-09-23 `cluster_cull.slang` checked only the uniform-scale flag before applying the rest-pose cone, so a joint that turned far enough brought round a cluster whose cone still said it faced away, and the pass cut a hole in the character where it faced the viewer. The renderer's bent-bar tests could not see it — they compare two paddings with cones on in both. The pass now also requires `InstanceDesc::deform == k_invalid_deform`. It asks the instance rather than whether this frame gave the entry a pool block, because the pool is allocated from the cull pass's own output. An entry that the budget refused, or an instance handed no matrices this frame, draws its rest pose and could have kept the test. That is a few clusters of culling given up for a rule that needs no second look.

Three fixes were weighed. The numbers that decided between them come from `engine-view --mesh <sample> --orbit 22 --shadows off --no-vsync --frames 240` at 1920×1080 in `msvc-debug` on the RTX 5090, with `--animate --anim-lod off` or at rest, one instance or `--grid-instances 10`, cones on and `--no-cone`, on the unfixed build and the fixed one, each configuration run twice:

- **(a) Skip the test for deformed instances: chosen, because on both skinned samples it costs nothing.** The visible pairs are identical with cones on and off in all sixteen configurations, before the fix and after it: the Fox draws 8 pairs alone and 332 in the animated grid (336 at rest), and RiggedFigure 6 and 313 (322 at rest). The GPU times agree within the run-to-run spread. For the animated grid of 100, the frame's total is 0.102–0.107 ms either way and the pool pass 0.026–0.028 ms. The reason is the mesh, not the camera: **not one cluster of either character has a usable cone** (0 of the Fox's 19 at every LOD level, 0 of RiggedFigure's 12). A coarse character's cluster wraps a limb, and its normals spread past meshoptimizer's limit. The runs shared the machine with other tenants: 6–33% of the CPU, the GPU 3–31% busy, and 8.6–9.3 GB of the card in use, almost all of it by others. So the times are upper bounds. The pair counts are counts, and the shared machine does not move them.
- **(b) Transform the cone by a per-cluster bone: rejected on correctness first and value second.** A cone moved by one bone's matrix is exact only for a cluster whose every vertex is bound wholly to that bone, under a joint matrix that is a similarity, with no morph channel touching the cluster. A "dominant bone" is not enough. A vertex goes to `Σ w_k M_k p`, and where the weights vary across a triangle, the bones' translations enter its edges without cancelling. The deformed normal then depends on how far apart the bones have moved, not on any one bone's rotation, and no rotation of the rest cone bounds it. The wrong culls would land exactly where a joint bends. Restricted to rigidly bound clusters, (b) has nothing to work on in the samples: **0 of the Fox's 19 clusters and 0 of RiggedFigure's 12 are bound wholly to one joint**, and none has a cone anyway. Its upside is capped by that fraction times what cones buy on rigid content: 0 to 11% of the visible pairs on the rigid Khronos samples at their default view (BoomBox's 5 of 47 is the most, above), and 0 to 5% of the LOD cut at a 1 px threshold ([gfx](gfx.md)). Its costs would be an append-only section kind, a `k_cluster_cache_version` bump, the per-frame deform table's address in `CullParams`, and two dependent 48-byte reads (a `DeformDesc` and a `JointMatrix`) for every deformed pair. (b) should be reopened only for a dense character whose rigidly bound, coned clusters are a measurable share of its cut. The renderer test below would keep that version honest too, because it asserts the picture and not the rule.
- **(c) Refit the cones every frame from the pool: rejected, because it costs at least twenty times what it could save.** The design is also circular. The pool is suballocated from the cull pass's visible list, so a refit would need a deform pass over every candidate pair *before* the cull, then a cone fit over every cluster's triangles. The pool pass alone costs 0.0096–0.0104 ms for one character's 6–8 clusters and 0.026–0.028 ms for the grid of 100. The whole hardware rasterization is 0.0034 ms for one character and 0.0046 ms for the grid. Even BoomBox's 11% best case would save 0.0004–0.0005 ms against 0.0096–0.028 ms spent, before counting the fit itself.

The case that proves it is `renderer: a turned joint's clusters are not culled by their rest-pose cones` ([renderer](renderer.md#testing)). It uses a closed sphere bound wholly to a head joint, turned 150°, beside a rigid copy. A CPU witness first shows that the case is real: 8 of the skinned ball's 24 leaf clusters are culled by their rest-pose cones, and 6 of those face the camera once turned. On the unfixed shader, the cones-on and cones-off frames differed in 1,676 id words and 751 depths of 2,639 covered pixels, identically in all four paths that read the cull output: mesh shader, vertex path, software rasterizer and ray path. With the fix, 0 words and 0 depths differ in each path. The rigid ball still loses 7 back-facing clusters to the test, which takes the frame from 48 visible pairs to 41.

### Facing away from the camera is not facing away from a light: shadow casters

**The defect.** The cone test answers a question about the *camera*. The ray-traced shadows trace the acceleration structures the frame builds from the cull pass's output ([renderer](renderer.md#shadows)), so until 2026-09-24 a cluster that faced away from the camera also stopped casting. The first statement of the problem said that a closed convex caster loses nothing, because its camera-facing half still stops the ray. **That is true only when the camera looks along the light.** A shadow ray crosses a closed caster twice. Both crossings can lie on faces the camera cannot see: with the light and the camera both above and on different sides, a ray that enters a floating box by its bottom and leaves by its lit side crosses only those. So the loss is not only for thin and single-sided geometry. It happens wherever a ray's every crossing is a coned cluster facing away from the camera.

**The fixture** is `renderer: a cluster the cone test drops from the picture still casts its shadow` (`systems/renderer/tests/shadow_caster_tests.cpp`). A caster stands between the renderer's fixed sun and a ground plane. The camera is on the dark side and above. The meshes are the LOD builder's leaves made into roots, because a flat face simplifies with zero error, and a built DAG would draw its root: one cluster over every face, with no cone. The frame is 320×240, with the sun only. The count is the shadowed ground pixels in the resolve's shadow view (`--view shadow`), over the pixels that are ground in both pictures:

| caster | clusters culled | cones off | cones on, casters dropped | cones on, casters kept |
|---|---|---|---|---|
| card (single-sided) | 2 of 2 | 521 | **0** (all 521 lost) | 521, 0 differ |
| slab (0.06 thick) | 1 of 5 | 562 | 562 | 562, 0 differ |
| cube (floating, closed, convex) | 3 of 9 | 1,246 | **1,133** (113 lost) | 1,246, 0 differ |
| L (post and foot, concave) | 2 of 10 | 1,247 | 1,247 | 1,247, 0 differ |

The slab and the L keep their shadows from this camera. Their bottoms are too thin, or too joined to the faces the camera sees, to be clusters with a cone of their own, so every ray still crosses a cluster that is drawn. The cube's bottom and lit face are coned clusters, and 9% of its shadow goes. The ray path draws the card identically with and without casters in its structures (0 id words differ), and gets its 521 shadowed pixels back.

**Realistic views.** The Khronos samples were measured by `renderer: shadow casters on the Khronos samples`, a case that is skipped by default and kept so the decision can be re-taken. Each sample was drawn alone, and again standing on a ground six radii wide. There were 16 views: 8 yaws of the engine-view orbit at its pitch and at 0.12 rad. The frames were 1280×720, `msvc-release`, on the RTX 5090, with the GPU 0% busy and 7,981 MiB held by others before the run. The two cones-on frames were compared. They have the same ids, so every pixel that differs is a shadow. "Shaded" counts all three lights and "sun" the sun alone:

| sample | casters / drawn pairs, 16 views | alone: sun / shaded px lost | on a ground: sun / shaded px lost |
|---|---|---|---|
| SciFiHelmet | 73 / 3,751 | 3 / 19 | **8,743 / 13,537** (4,012 and 4,627 px of sun shadow in the two side views at yaw 315°) |
| BoomBox | 81 / 698 | 0 / 3 | **1,327 / 107,225** (60,689 px of a point light's shadow in one view) |
| Avocado | 5 / 123 | 0 / 0 | 0 / **9,320** |
| Suzanne | 33 / 639 | 0 / 0 | 51 / 51 |
| FlightHelmet | 93 / 5,216 | 0 / 0 | 5 / 5 |
| FlightHelmet 3×3 grid | 2 / 8,393 | 0 / 0 | — |
| Corset, Lantern | 1 and 0 | 0 / 0 | 0 / 0 |
| Fox, RiggedFigure | 0 | 0 / 0 | 0 / 0 |

A sample's shadow on *itself* is almost never lost. A self-shadowing ray leaves a surface the camera sees and crosses the model's near side on the way. The **shadow a model throws onto something else** is lost, and it is lost in the side views, where the camera stands about 90° round from the sun (its azimuth is 48°) and the model's far side and its underside are both out of sight. That is the everyday case of a prop on a floor. With the casters kept, every view of every sample matches cones-off exactly: 0 pixels differ. The skinned samples have no casters, because neither has a cluster with a usable cone. Animated, they are deformed instances, which are never cone-tested at all. The grid's helmets are far enough away that their cut is coarse clusters with wide cones, so the cones cull almost nothing there.

**Three remedies were weighed.** The costs come from the same harness, timed at each sample's view with the most casters. Each configuration was warmed up, then timed for 240 frames twice, forwards and backwards. The runs held the machine's GPU lock.

- **(a) Keep what the cone test rejects as shadow casters: chosen.** The cull pass builds them into the frame's structures, non-opaque, in a run no rasterizer reads (`CullParams::casters`, [gfx](gfx.md)). The picture, its visible pairs and its raster cost do not change. The shadows then match cones-off exactly. Extra work comes to the casters' clusters in the chain and a bucketing dispatch over twice the threads. At the default cut the casters are 0 to 19% of the cut (Suzanne 8 of its 42 pairs in one view, BoomBox 7 of 47, FlightHelmet 13 of 369), and the chain's time moved inside its run-to-run spread (FlightHelmet: 0.1625–0.1631 ms without casters, 0.1639–0.1645 ms with). The heaviest case measured is the FlightHelmet at the finest cut (`lod_px` 0): 1,028 drawn pairs and 74 casters. There the chain goes from 0.2591–0.2599 ms to 0.2700–0.2703 ms, **+0.011 ms, or 0.14 µs a caster**, and the frame from 0.316 to 0.328 ms. The cull pass is unchanged at 0.010 ms.
- **(b) Skip the cone test whenever shadows are traced: rejected.** It restores the same shadows and builds the same extra clusters (the chain was 0.2726 ms in the same finest-cut view). It also rasterizes those clusters, which was only 0.0007 ms there (0.0094 against 0.0100 ms). What decided against it is that the rasterizers draw both windings. A single-sided open surface seen from behind, like the fixture's card, would then **appear in the picture whenever shadows are on and vanish when they are off**. A picture that depends on the shadow setting, and differs between the RT tier and the baseline tier, is a worse defect than the one it fixes.
- **(c) Accept and document: rejected.** It costs nothing, but it leaves BoomBox without 60,689 pixels of a light's shadow on the floor in an ordinary view.

**The shadow's LOD stays the picture's.** A caster is rejected by the cone and by nothing else. The pass tests it exactly as a drawn pair after the cone: the frustum came before it, and the cut, the page residency and the Hi-Z come after it (the Hi-Z never runs with shadows). So a caster is a cluster of the **same cut** at the same level, never a finer one. Under streaming, a caster marks its page used and asks for missing children like any other pair, because the shadow reads that page. The records pass gives a caster its visible index as its geometry index, exactly as for a drawn cluster, and with casters on the cluster acceleration structures accept geometry indices up to the end of the third run, which a cluster record holds in 24 bits. (Until 2026-09-24 the visibility id carried the visible index and put that same bound on the list; it carries the scene's pair now, so the id bounds the pairs and the record bounds the list.)

**What it did not cover, and what covers it now.** A caster **outside the camera frustum** cast nothing until 2026-10-18 — the bigger version of the same trade: a tree behind the camera threw no shadow into the view. The frustum test comes before the cone test; a pair it rejects is now tested against the view's frustum swept towards the light and kept as a caster when inside it ([renderer](../subsystems/renderer.md#ray-traced), roadmap R54), so the cone's casters and the frustum's are one run. **`--rt-templates`** keeps no casters, because an instantiated cluster takes its geometry flags from its template, which is opaque, and a primary ray could not then pass through it. Templates are for deforming meshes, which are never cone-tested, so what this gives up is a rigid instance's casters in a frame that asked for templates. A frame that traces **no shadows** builds no casters, including `--raster rt --shadows off`, because no shadow ray reads them.

## What the simplifier is given, and why

**The defect, first, because the fix only makes sense against it.** Until 2026-09-19 `build_cluster_lod` filled meshoptimizer's `clodMesh` with five fields — the indices, the vertex count, and the positions — and left the other five at zero: `vertex_attributes`, `attribute_weights`, `attribute_count`, `attribute_protect_mask`, `vertex_lock`. That is not a neutral default. `clodDefaultConfig` sets `simplify_permissive = true`, and permissive simplification is defined by `meshoptimizer.h` as *"allow collapses across attribute discontinuities, except for vertices that are tagged with `meshopt_SimplifyVertex_Protect` in `vertex_lock`"* — clusterlod's own header even says "make sure to use `attribute_protect_mask` if this is set!". So the builder was running in the one mode that needs to be told where the seams are, and telling it nothing. Two things followed from that, and they compound:

- **No attribute term in the error metric at all.** With `attribute_count == 0` the simplifier's quadrics are positions only (`rankEdgeCollapses` adds the attribute quadric only when there are attributes), so a collapse that leaves the silhouette untouched and destroys the texture coordinates scores as free.
- **No topological barrier either.** clusterlod builds its connectivity from `meshopt_generatePositionRemap`, a **position-only** remap — which is right and necessary, or nothing at a seam could ever collapse and a seam-split export would not simplify at all. Permissive mode then downgrades every `Kind_Seam` vertex to `Kind_Complex` unless it is tagged, and a `Complex` vertex's wedges merge freely. So the two sides of an atlas island edge became one vertex whenever the cost in *position* was low, which on a smooth surface is always.

The failure is therefore a function of **how fragmented the atlas is**, which is exactly why it was not found earlier: the Khronos samples have a handful of large clean islands, a collapse across one of their edges is rare and lands somewhere nearby in the atlas, and every picture test the project had compared the engine against *itself at the same LOD*. On a machine-generated character (539,596 triangles, one material, an atlas of thousands of small islands) it is the first thing a viewer sees: at the default threshold the black clothing is covered in skin-coloured fragments and the skin and hair in black ones, because a simplified triangle interpolates its UVs from one island's corner to another's.

**What it is given now.** Five floats per source vertex — the normal, then the first UV set — with weights, and a per-vertex tag array:

| `ClusterLodOptions` field | What it does |
|---|---|
| `uv_weight` (0.5) | the attribute weight `meshopt_simplifyWithAttributes` takes for the two UV floats. meshoptimizer normalizes the positions of the subset it is simplifying by that subset's own extent and multiplies each attribute by its weight, so a weight of *w* makes one unit of attribute error worth *w* times **the group's own size** of geometric error. That is scale-free, which is what makes one default right for a 2 cm prop and a 20 m terrain. |
| `normal_weight` (**0**) | the same for the three normal floats, and **off by default** — see "What the weights are worth" below, which is the one place a measurement changed the answer. |
| `uv_seams` (`protect`) | tags every vertex that shares a position with another vertex but disagrees about the UV, so permissive mode leaves it a seam vertex: a collapse may slide **along** an island edge, never **across** it. **This is the fix**; the weights are not. |
| `normal_seams` (`none`) | the same for a hard shading edge. Off by default; see below. |
| `skin_seams` (`protect`) | the same for a vertex whose skin binding differs from its position-twin's. Free on a rigid mesh, which has no such pairs. |
| `morph_seams` (`protect`) | the same for a vertex whose morph deltas differ from its twin's ("Morph channels" below). |
| `id_seams` (`protect`) | the same for a vertex whose canonical id differs from its twin's: two points of the base the author named apart ([Canonical vertex identity](#canonical-vertex-identity), which has the measurement). Free on every mesh without authored ids. |

The tags go in `clodMesh::vertex_lock` rather than through `attribute_protect_mask`, which would do the same job: one code path then serves all three attributes and all three rules, and it does not depend on how clusterlod indexes the attribute array. `SeamRule::lock` writes `meshopt_SimplifyVertex_Lock` instead, which pins the vertex outright.

**A discontinuity is defined as the weld defines it.** `weld_vertices` keys on position, normal, UV, skin binding, morph deltas and canonical id together, so after welding two vertices at one position necessarily disagree about one of them; the builder asks `meshopt_generatePositionRemap` the same question and compares the three attributes to find out *which*. Exact float comparison, deliberately: a well-behaved exporter writes bit-identical values for a duplicate that is not a seam, and a tolerance here would be a second, invisible weld.

**What the weights are worth, which is not what was assumed.** The obvious design — the one meshoptimizer's own cluster-LOD sample uses and the one this change started with — is normals and UVs both weighted at 0.5. Measured, that is wrong for this engine, and the measurement is the most useful thing in this section. Holding the seam rule at `protect` and sweeping the weights, cutting at 1080p and one pixel:

| `normal_weight` | heightfield at 30 units | at 120 units | shredded torus at 6 units | worst UV error |
|---|---|---|---|---|
| 0 | 16,367 tri | 2,041 tri | 4,602 tri | 8.0 texels |
| 0.05 | 16,369 | 2,040 | 4,602 | 8.0 |
| 0.1 | 21,010 | 2,038 | 4,602 | 8.0 |
| 0.25 | **32,768** (all of it) | 4,084 | 4,602 | 8.0 |
| 0.5 | **32,768** | 8,177 | 4,602 | 8.0 |

Two things fall out of that table. **The atlas column does not move at all** — the cut and the UV error are identical at every weight, so the weights contribute *nothing* to the defect this change exists for; `uv_seams = protect` does the whole job. And **the normal weight is expensive**: at 0.5 a 129×129 heightfield draws every one of its triangles where it used to draw half, and four times as many at four times the distance, because a normal delta is an absolute number that does not shrink as the group does while the position error does. It is therefore off by default. What it buys is shading accuracy, and the LOD threshold buys that more cheaply and with a knob the viewer already has; leaving it on would silently redefine what `--lod 1` means for every scene, every corpus threshold and every measurement in these pages.

The UV weight stays at 0.5 because it is **free** on everything measured: on a sane parametrization the UV is locally affine in the position, so the term is nearly redundant with the position term and bites only where a collapse *shears* the texture — which is the one thing a position metric genuinely cannot see. `uv_weight = 0` and every seam rule at `none` reproduces the position-only build exactly, which is how the "before" column of every table here is produced.

**The error the cut uses does not need a second term, and that is worth knowing.** The obvious worry is that `ClusterLodDesc::own_error`/`parent_error` bound the surface and not the picture, so a seam-safe build would still switch LOD where the silhouette allows rather than where the texture does. It does not arise: `meshopt_simplifyEdge` computes `result_error` from the same collapse cost it ranks by, and that cost already includes the attribute quadric when attributes are supplied. clusterlod stores that number as the group's `bounds.error`, which is what becomes our two errors. **So supplying the attributes moves the LOD transition as well as the triangles** — a group whose simplification cost UV accuracy now reports a larger error and is refined sooner, in exactly the units `lod_selects` and `cluster_cull.slang` already project. Nothing in the cut, the GPU pass, or the page layout changed. (The corollary is that `normal_weight`/`uv_weight` are part of `cluster_cache_key`: two weights are two different meshes *and* two different error fields.)

**Why `protect` and not `lock`, measured.** On the shredded-atlas fixture below (9,216 triangles, 288 islands in a 17×17 atlas), holding everything else fixed:

| `uv_seams` | clusters | DAG levels | triangles at the coarsest cut |
|---|---|---|---|
| `none` | 309 | 9 | 34 |
| `protect` | 293 | 8 | 66 |
| `lock` | 263 | 3 | 2,700 |

`lock` is not a stricter version of `protect`; it is a different outcome. Pinning the island borders leaves the simplifier nothing to collapse after two rounds, so the DAG stops at three levels and the mesh never gets coarser than 2,700 triangles — 41× what `protect` reaches — while the *total* cluster count goes **down**, because the cheap levels were never built. That is the trap in reading a cluster total as a cost: a rule that gets stuck sooner produces fewer clusters and a worse mesh. `protect` costs one level and about a doubling of the coarsest cut, which is the real price of the fix and is small.

`normal_seams` is `none` for a related reason: merging the two sides of a hard edge changes the shading by a bounded amount that a viewer reads as "smoother", and on a mechanical model those edges are also where the *silhouette* is, so the position metric already resists it. A UV discontinuity is not a bounded change but a change of **address** — the two sides index unrelated parts of the atlas — and no weight can price it, because the error it causes is not proportional to the distance between the two UVs. That asymmetry is the whole reason one of these is a weight and the other is a rule, and it is why the rule is on by default and the weight is not.

**The skin binding is a third kind of discontinuity, and it is a rule and not a weight.** `weld_vertices` deliberately keeps two coincident vertices with different bone weights apart ("Skinned meshes" below), because merging them would hand one surface the other's deformation. Permissive simplification would have undone that care at the first LOD level, silently, so `skin_seams` defaults to `protect` and tags exactly those pairs. It costs nothing on a rigid mesh, which has no such pairs at all.

What the binding is deliberately **not** is an attribute in the error metric, and the reasoning is worth keeping because it is not the obvious answer. A joint *index* is categorical — the distance between joint 5 and joint 6 is not a number — so a quadric over one is meaningless. The four *weights* are continuous and could be weighted, at the price of a nine-float attribute record instead of five, but on a well-authored skin they vary smoothly with position and the term would be largely redundant with the position term that is already there. And the case that would justify the cost does not arise: clusterlod keeps **original** vertices, so a coarse cluster's vertex always carries an authored binding rather than one a simplifier invented — the same property that makes skinning crack-free. What is left is a collapse between two *different* positions whose bindings differ a lot, an elbow vertex collapsing into a forearm one; that deforms slightly wrongly at a coarse level, it is bounded by the geometric error the cut is already chosen by, and whether it is worth a metric term is a measurement nobody has taken. It is recorded as a follow-up rather than assumed either way.

**The measurement the fix is judged by.** `measure_lod_attribute_error` (`cluster_lod.h`) is the CPU metric, and it needs no GPU, so it is the gate rather than the corroboration: sample the level-0 surface, find the closest point on the triangles of a cut, interpolate both meshes' **stored** attributes there, and report how far apart they are in texels of a 4,096 atlas and in degrees. Stored rather than source, because that is what the resolve interpolates; the floor of the measurement is therefore the format's own half-float UV, about two texels of 4,096 near the top of the range, which is why the default tolerance is eight. Sampling is a fixed stride over the level-0 triangles capped at `max_samples`, so the result is a function of the mesh alone and two runs agree to the bit. The search is a uniform grid in CSR form walked in shells, and the shell walk is exact rather than approximate: after searching every cell within *r* of the sample's own cell, nothing outside can be nearer than *r* cells.

On the fixture, at a matched budget of about a fifth of the source triangles:

| build | cut | UV error mean | p99 | max | samples over 8 texels | normals, mean |
|---|---|---|---|---|---|---|
| positions only (before) | 42 clusters, 2,298 triangles | 263 texels | 2,747 | 4,449 | **30.7%** | 0.61° |
| attributes + protected seams | 40 clusters, 1,836 triangles | 2.6 texels | 8.0 | 10.1 | **1.0%** | 0.50° |

The maximum is the number that says "never crossed an island": an atlas slot is about 240 texels of 4,096 here, so a worst sample of 10 texels cannot have left the island it belongs to, while a worst sample of 4,449 has crossed most of the atlas. The residual 1.0% is samples between 8 and 10 texels — ordinary simplification, measured against a deliberately tight tolerance.

**On real models, and what they cost.** `msvc-release`, an RTX 5090 shared with other work (the harness recorded 15–18% of the CPU and 8–13% of the GPU in other processes, so the times are upper bounds and the picture numbers are unaffected), every figure taken twice. The two machine-generated characters are the project owner's local reproducers and nothing derived from them is committed; the Khronos models are `content/samples`. `before` is `--uv-seams none --uv-weight 0`, which reproduces the old builder exactly, and both builds go through `engine-content build` and `engine-view --mesh <container>` so the comparison is a pair of command lines rather than a pair of builds of the engine.

| Model | islands | seam vertices | clusters | levels | container | build |
|---|---|---|---|---|---|---|
| Meshy character, 539,596 tri | 697 | 51,618 of 296,304 (17.4%) | 12,699 → 13,137 (+3.4%) | 14 → 13 | 35.51 → 36.38 MB (+2.5%) | 4.88 → 2.20 s |
| the same remeshed and rigged, 224,783 tri | 501 | 53,436 of 142,400 (37.5%) | 6,006 → 6,335 (+5.5%) | 13 → 12 | 22.89 → 23.71 MB (+3.6%) | 0.82 → 0.92 s |
| FlightHelmet, 94,722 tri | 239 | 15,226 of 55,392 (27.5%) | 2,348 → 2,356 (+0.3%) | 10 → 10 | 5.299 → 5.336 MB (+0.7%) | 0.14 → 0.12 s |
| Suzanne, 3,936 tri | 3 | **0** | 88 → 88 | 7 → 7 | 199,280 → 199,504 B | 0.023 → 0.032 s |

And the picture, at 640×960 with each mesh's coarse cut (`--lod 1`) against **its own leaves**:

| Model | before | after | seams only (`--uv-weight 0`) |
|---|---|---|---|
| Meshy character, orbit 14 | 356 pairs, 0.0241 FLIP, 29.6 dB | 510 pairs, **0.0115**, **38.1 dB** | 524 pairs, 0.0111, 38.5 dB |
| Meshy rigged, orbit 14 | 280 pairs, 0.0223, 28.6 dB | 690 pairs, **0.0083**, **39.7 dB** | 694 pairs, 0.0082, 39.9 dB |
| FlightHelmet, orbit 22 | 387 pairs, 0.0174, 34.0 dB | 393 pairs, 0.0173, 34.1 dB | 394 pairs, 0.0174, 34.1 dB |
| Suzanne, orbit 6 | at its leaves already; nothing to measure | | |

Four things are worth reading out of that.

**The finest picture is untouched.** On all four models the before and after builds' leaf-level captures are **byte-identical** (FLIP 0, SSIM 1, null PSNR), which is the assertion that the change moved coarse levels and nothing else.

**The extra clusters are not why it is better.** At `--lod 1` the seam-aware build of the Meshy character draws 510 pairs against 356 — the attribute error is in the stored error, so the same threshold now buys more geometry. Given the *same* geometry it is still better, and by a lot: the position-only build at **569** pairs (more than the fix uses) reaches only **32.3 dB / 0.0160 FLIP**, and the rigged model's at **774** pairs only **35.4 dB / 0.0076**. Both are 4–6 dB behind a seam-aware build with **fewer** triangles. That is the clearest statement of the defect there is: it is not a resolution problem, it is the wrong part of the texture on the right surface, and no triangle budget buys the right one back.

**The weights are not the fix, again.** `--uv-weight 0` with the seam rule on matches the full default to within 0.4 dB on every model — the same result the fixture gave, now on 540,000 triangles of real content.

**And it holds in a pose.** The rigged character was also measured through `engine-view --mesh <glb> --animate`, which builds through the derived-data cache and so picks its entry by the same options — bind pose (`--frames 4`) and one frame of its clip (`--frames 20`), against each build's own leaves:

| | before | after |
|---|---|---|
| bind pose | 280 pairs, 0.0223 FLIP, 28.6 dB | 690 pairs, 0.0083, 39.7 dB |
| posed, frame 20 | 192 pairs, 0.0084, 32.1 dB | 790 pairs, **0.0030**, **40.7 dB** |

The leaf-level pictures are byte-identical in **both** poses (FLIP 0, SSIM 1), which is the assertion that matters for skinning: protecting a skin-weight split changes what the *coarse* levels are and changes the deformation of the finest surface not at all. It also says that the defect is not a rest-pose artefact — a running character carries the same smears through the clip, because they are in the mesh and not in the pose.

**A mesh with no seams pays nothing and gains nothing.** Suzanne's atlas is three large islands with **zero** seam vertices, so the rule tags nothing; its DAG, its cluster count and its container are the same to a few hundred bytes. The FlightHelmet, which has seams but large well-separated islands per material, is likewise unchanged in the picture — the fix is only visible where the atlas is actually fragmented, which is exactly the claim.

## Heightfield levels never fold

(2026-10-11, the roadmap's F17.) **A terrain level is a single-valued surface over the ground**, so none of its triangles may face away from up and no two of them may lie over each other seen from above. Until this date the LOD builder did not know that, and the erg's coarse clusters held triangles **folded over their neighbours**: the traced-shadow specks a single view of the erg's far ground drew were rays leaving the lower sheet of a fold and meeting the triangle turned over it, half a metre up at most, in the receiver's own cluster ([the shards page](../experiments/shadow-shards-2026-10-09.md#2026-10-11-where-the-folds-are-made-f17)).

**Which step made them.** `count_lod_folds` (below) on the erg's cached scene grid — the census tile, 4097² vertices, 33.5 M triangles, 741,591 clusters in 20 levels — counted **757 triangles facing down in the builder's floats**, none at levels 0 and 1, from 19 at level 2 to a peak of 181 at level 5 and on up to level 13, and **6,649 on the 16-bit grid**, from 1,803 at level 1. Rebuilt through the guarded loop with `refuse_folds` off — which reproduced the cached container **section for section, byte for byte** — the build said which simplification each fold came from: **383 groups' regular edge-collapse results** turned a triangle over in the floats, and **the sloppy fallback never ran** (no group got stuck short of half). So there are two steps, and neither is a seam rule or the terrain's stitching:

- **The regular simplifier.** meshoptimizer refuses a collapse that turns a triangle by more than about 75 degrees **relative to the triangle as it is**, so two collapses of 60 degrees each turn a sloped triangle past square; on a heightfield's coarse levels, where triangles are long and the dunes' slip faces steep, they do. This is the fold every path draws.
- **Quantization.** A coarse level holds lattice slivers — a triangle tens of metres long whose shadow is centimetres wide — and snapping its corners to the 16-bit grid (9.4 cm a step on the erg's 6 km grid) by up to half a step each turns some of them over. These are drawn only where the terrain is drawn off the grid: a terrain with no rings, tiles or time-lapse, and a cluster the deformed-vertex pool had no room for. A terrain level drawn through the pool is placed on its lattice from the rest position and takes the field's heights (`deform.slang`'s terrain stage), so it draws the floats, and the census's specks — all under `--terrain-rings` — were the simplifier's folds.

**The guard** is `ClusterLodOptions::up`. With it set, `build_cluster_lod` runs `build_heightfield_lod` — clusterlod's `clodBuild` line for line — in which every group's simplification is held to it (`simplify_heightfield`): a result in which any triangle is **turned over** (its shadow on the plane across `up` has negative signed area, computed in double) **as the simplifier made it or as the grid will draw it** is refused. The grid is known before the first level: it is `quantize_positions`' over the vertices the triangles name, which every level shares because clusterlod keeps source vertices, and the guard snaps a corner with the same arithmetic. A refused regular result is simplified again with the folded triangles' corners locked, and every vertex of the group's triangles that touch them, so no collapse can move into or out of them; again with the new folds' corners added, up to `k_fold_rounds` (8) times, after which the group would be left unsimplified and end its chain there — coarse geometry kept finer, never a fold kept. A sloppy result that turns one over is dropped for the regular result. The locks touch only the group's own vertices (a vertex two groups share is on their border and locked already) and clusterlod's `lockBoundary` clears them when the next level starts. A group whose own input faces away somewhere is not a piece of a heightfield and is built as upstream builds it.

**Why there, and not after.** A fold is a collapse the builder accepted; refusing it is the only place the level above can still be built right, with a correct error for the cut. Moving a snapped vertex afterwards would break the rule that the builders fill the grid last and that a mesh has one grid; dropping the folded triangle would open a hole; and a larger ray offset leaves real shadows behind ([the shards page](../experiments/shadow-shards-2026-10-09.md#the-candidates)).

**What it costs.** On the erg's grid 5,332 of 45,459 groups had a result refused (12%), 5,918 simplifications ran again, none was left unsimplified, and the sloppy fallback still never ran. The DAG has 741,526 clusters against 741,591 in the same 20 levels, and every level's triangle count is within 0.01% of what it was (level 2 8,371,635 against 8,371,551, level 6 520,978 against 520,936): a refused collapse is made elsewhere in the same group, so a coarser level is less coarse by a few dozen triangles in millions. The build is slower by the checks — every triangle of every group's input and result tested on the floats and snapped — and the second simplifications: the engine-view run that built and cached the grid took 236 s against 198 s, once per machine, and a ring's chunks and the world's tiles pay the same share when they are rebuilt (along the endless desert's path, 7,198 tile rebuilds took no visibly longer). The cuts are the same size: along the frame budgets' paths the median pairs drawn are 1,836, 4,087 and 9,400 against 1,839, 4,083 and 9,395 (the erg walk at 1080p and in a surround, the endless desert's surround; [the shards page](../experiments/shadow-shards-2026-10-09.md#the-cut-sizes-and-the-three-budgets) has the budgets).

**What it does not change.** A mesh without `up` goes through `clodBuild` itself, byte for byte, and keeps its cache key (`up` is mixed into `cluster_cache_key` only when it is set, with `refuse_folds`, so a terrain entry built before the guard is never read for a guarded build and `k_cluster_cache_version` did not move). A heightfield the guard refuses nothing in builds the same bytes with `up` and without: the guard's test holds that on a gentle tile, and the count-only build of the erg's grid held it on 33.5 M triangles. Every decision is made in double from the float positions with no C library call but `std::round` and a square root, both correctly rounded, so the toolchain rule holds ([The same bytes from every toolchain](#the-same-bytes-from-every-toolchain)).

**An up direction is a terrain builder's to set**, and only theirs: the scene's grid (`load_terrain`), a ring's chunks (`TerrainRingSet`) and the world's tiles and far levels (`TerrainTileSet`) set +y; nothing else does, because a mesh with overhangs is not a heightfield. When meshoptimizer is updated, `build_heightfield_lod` and `simplify_regular` are the two functions to compare with upstream's again, and the byte-for-byte test is what catches a drift.

**The census.** `count_lod_folds(mesh, up, on_grid, levels)` counts per DAG level the clusters, the triangles, the triangles **upside down** (normal more than `k_fold_facing` past square to `up`, 90.06°: a skirt faces exactly sideways and is not counted, and the census's folds were 105° to 166° from the ground they covered) and the triangles **overlapping** another of their own cluster seen along `up` (a separating-axis test in double; a shared edge or corner is not an overlap, and a triangle on edge overlaps nothing), on the floats or on the grid. `engine-content folds <file.clusters>` prints it for a container ([apps](apps.md)).

**Testing.** `heightfield_fold_tests.cpp` (`-Filter geometry`): a 129×129 tile of the erg's kind made in integers — a slip-faced dune whose crest bends, waves across it and a grain of noise — built plain folds (38 triangles upside down and 153 overlapping in the floats, 43 and 171 on the grid, none at level 0), the count-only build is the plain build byte for byte and blames the regular simplifier (the sloppy fallback never runs), and the guarded build validates with zero of either at every level on both, 22 results refused and 25 simplifications again, 721 clusters against 725 in the same 10 levels; the same dunes a sixteenth as tall, which nothing folds, build the same bytes guarded; and a hand-made cluster with one triangle folded over its neighbour and a skirt under an edge counts one upside down and two overlapping on both, the skirt neither.

## Loose islands: removed whole, the rest grown

Roadmap T147 (2026-11-15). **A mesh of parts that share no vertex cannot be coarsened by collapsing
edges**: a leaf card has no interior to collapse into, and a pile of separate stones, the rivets on
a plate and the needles of a bought conifer are the same case. The static-asset world's bought
trees ([the page](../experiments/static-asset-world.md#bought-foliage)) stood bare a few metres
away at the default threshold for it, and the cause is not the one first read off the code.

**The fault, proven** (`aggregate_lod_tests.cpp`, a crown of 2,400 square cards of 4 to 8 cm in a
3 m ball, two triangles and four vertices of its own each, built with
`ClusterLodOptions::loose_islands` off, which is the builder before this section byte for byte):

- **The sloppy fallback never runs.** All 19 groups of the crown keep the *regular* simplifier's
  result. Every vertex of a card is on an open border, and meshoptimizer collapses a border vertex
  along its border: a card's two triangles become one, and the one becomes none.
- **Its error is about half of what it removed.** The collapse's cost is the quadric of the
  border edges it slid along, so a card that is gone is reported as a vertex that moved about half
  the card's width. Over every cut of the DAG the widest card no longer drawn is 2.1 times the
  error the cut admits to.
- **And the area goes to nothing.** That is the larger half of the fault, and no error fixes it:
  an honest error only moves the distance at which the cards go. At 1080p the crown draws all
  4,800 triangles at 30 m and **18 triangles, 0.6 % of its area and 0.7 % of its silhouette, at
  100 m**, where a card is still a pixel wide and the crown 28 pixels across. A real tree's leaves
  are smaller than the fixture's (a bought conifer's needles are millimetre quads), so the same
  thing happens to it at a few metres.

**What is published about it.** Three sources, read before the design:

- *Aggregate detail is not element detail.* Cook, Halstead, Planck and Ryu, "Stochastic
  Simplification of Aggregate Detail" (ACM Transactions on Graphics 26(3), SIGGRAPH 2007, DOI
  10.1145/1276377.1276476): surface simplification works on the detail of one element and not on
  the detail that comes from the number of elements; for that, a scene is rendered by "randomly
  selecting a subset of the geometric elements and altering those elements statistically to
  preserve the overall appearance of the scene". The paper's own pages would not load when this
  was written (Pixar's library redirects), so only its abstract is quoted and no constant is taken
  from it; that keeping a share λ of equal elements and holding their covered area means giving
  each survivor 1/λ of its area is arithmetic, not a citation.
- *Nanite's answer for foliage is to give the lost area to what remains.* Unreal Engine's
  documentation ("Working with Nanite-Enabled Content", 5.9) calls this case **aggregate
  geometry**, "geometry that has many disjointed parts that become a volume in the distance, such
  as hair, leaves on trees, and grass", which "breaks Nanite's level of detail and occlusion
  culling techniques", and gives the setting **Preserve Area**: it "will redistribute that lost
  area to the remaining triangles by dilating out the open boundary edges", and "dilation for
  symmetric shapes like leaves has the same effect as scaling them up". The Nanite talk itself
  (Karis, Stubbe and Wihlidal, SIGGRAPH 2021) is a file too large to fetch here and nothing is
  quoted from it.
- *meshoptimizer's own error for a removed component is its size.* The sloppy simplifier's
  result error is, per grid cell, the quadric error of the vertex it kept against the planes of
  the triangles it merged (`meshopt_simplifySloppy`, `fillCellQuadrics`): for a flat card
  collapsed into one of its own corners, zero. The library's README (v1.2) says of it only that it
  "doesn't follow the topology of the original mesh" and "can collapse internal details that are
  too small to matter", and defines no error for it. Its *pruning* (`meshopt_SimplifyPrune`,
  `meshopt_simplifyPrune`) is the one place it removes an isolated component on purpose, and
  there "the `target_error` argument controls the cutoff of component radius": a component may go
  when its radius is under the error, and the result error is raised to the largest radius
  removed (`pruneComponents`). clusterlod (v1.2) does not pass that flag.

**The rule** (`ClusterLodOptions::loose_islands`; `simplify_loose` and `coarsen_by_islands` in
`cluster_lod.cpp`; **on for every imported mesh** through `imported_lod_options`, which the
content build and the renderer's import both use, and off for a caller that does not ask: see
"Generators" below). An **island** of a group is a connected part of its
triangles, joined through shared positions (clusterlod's position remap, so a UV seam does not
split one). It is **free** when none of its vertices is locked: nothing outside the group shares a
position with it and no caller pinned it. For every group that is not a heightfield's:

1. The regular simplifier runs, as upstream runs it.
2. **If the group holds two or more free islands and the result is stuck short of the target, or
   keeps under three quarters of the free islands' area** (`k_island_area_kept`: collapsing a
   connected surface keeps its area to a few per cent; halving a card's triangles halves the
   card), the group is **coarsened by islands** instead. The free islands are ordered along a
   Morton curve of their centres and paired; of each pair the smaller in area is **removed whole**
   and the other **grown** until it has the area of both ("A long island is thickened", below,
   has how), so the group's triangles halve and the pair's covered area is what it was, where the
   survivor has the room: one that would leave the source's box is moved, or grown along the axes
   that are free, and where that is not enough it is cut short and counted, or the pair is left
   ("A grown island stays inside its source", below). The level's error is the **covered size of the
   largest island removed** ("What the eye loses when an island goes", below; until the second leg
   it was the island's extent) or, if larger,
   the farthest a grown corner moved; islands that are not free pass through untouched. A survivor
   that is a closed part can be held to a box ("A closed part stays inside its group's box",
   below). If that removes too little to count as a level (upstream's stuck threshold, 0.85)
   nothing is changed and the build goes on as upstream does.
3. Otherwise the regular result stands, or the sloppy one where upstream takes it, and **its
   error is raised to the covered size of every island it removed whole**, free or not.
4. **A regular result gives every shrunk leaf its area back** (`restore_island_area`; Nanite's
   Preserve Area, above), as far as the source's box has room for it (below, again). Collapsing an
   island with an open border can only cut its outline's corners, so each level leaves a leaf a
   little smaller, and over a DAG's levels a crown thins by a third without any one level losing a
   quarter: the first build of this rule, without this step, kept the island tree 88 % of its area
   at 10 m and 74 % at 100 m. So every free island
   with an open border (an edge of one triangle) that is small against its group (a quarter of
   the group's radius at most, `k_island_part_of_group`: a ground plane or a banner is an open
   island too, and scaling one about its centre would move everything on it) is grown about its
   own centre to the area it had, plus its share by area of what the group's islands of that kind
   lost whole; the level's error is raised to the farthest a corner moved. With it the same tree
   keeps 100 % at 10 m and 98 % at 100 m, for half again the triangles at 10 m (401,435 against
   251,838): the growth is a displacement, the error admits to it, and the level is taken later.
   Two things the second leg added to this step, both from the island tree's wood:
   - **An island of a group of many is a part of an aggregate whatever its size**
     (`k_aggregate_islands`, 8 free islands). A level's survivors are grown, so a crown's coarse
     groups hold a few dozen cards a good part of the group across; held to the quarter alone
     they stopped being given their area back, and every regular level above took up to a quarter
     of it (the fir sapling kept 71.6 % of its area at 100 m, and 99.1 % with this).
   - **An island the result gutted is removed whole** (`k_island_gutted`: under half its area
     left). What is left of it is a sliver, and growing a sliver back to the island's area throws
     its corners across the group: in 533 of the island tree's 586 opaque regular groups the
     growth, not the simplifier, set the level's error, up to 71 cm in a tree 3.4 m tall, where
     the simplifier's own was 4 cm. Its triangles are dropped, its area goes to the islands that
     kept theirs, and the level admits to its covered size as for any island removed whole.

A grown island's corners are **new vertices**: positions no source vertex has, the first time a
level of the DAG is not a subset of the source's vertices. Each stands for the corner it was copied
from: `ClusterMesh::vertex_source` names that source vertex, so its normal, UV, skin binding,
morph deltas and canonical id are the corner's own, its seam tags and its position class (two
wedges of one point stay one point) go with it, and `fill_cluster_attributes` and every stream
read through `vertex_source` need no change. What no longer holds is
`vertices[v] == positions[vertex_source[v]]` above level 0 of a mesh that grew an island; nothing
in the tree read it, level 0 is the source exactly, and a heightfield never grows one. Errors grow
with the islands — a level's survivors are √2 wider than the level below's, so the next removal is
√2 dearer — which is what keeps the cut's triangles proportional to the pixels the crown covers
rather than to its leaves.

### What the eye loses when an island goes

(T147's second leg, 2026-11-15.) The first leg's error for a removed island was its **extent**,
the diameter of the sphere about it, and that is the right size of a compact island and far too
large a one for a long thin island: a twig 30 cm long and 6 mm thick could not go until 30 cm was
a pixel, when what the picture loses with it is a line a fiftieth of a pixel wide. The bought
trees paid for it (129,687 triangles at 100 m) and a generator's wood would have (the birch,
below). The error is now the island's **covered size**: the side of the square whose area is the
most of a screen the island can cover.

**The derivation.** A cut drawn at an error of one pixel promises that nothing in the picture is
wrong by more than a pixel. For a vertex that moved, that is a distance. For an island that is no
longer drawn, what is wrong is the pixels it covered, and their number is its projected area: an
island whose projected area is under one pixel changes the picture by less than one pixel's worth
of coverage however that area is spread, a dot or a hair fifty pixels long and a fiftieth wide.
So the length to project is the square root of the area the island can cover, and seen from any
direction an island covers no more than

- **its own area, and half of it when it is closed.** A flat card seen face on covers its area and
  nothing covers more. Of a closed surface, what faces the eye and what faces away project to the
  same area (the projections of a closed surface's faces sum to nothing), each is at most the sum
  of the two halved, and what faces away is hidden; so a closed island covers at most half its
  area. (The mean over all directions is half of that again for a convex one, a quarter of its
  surface: Cauchy's surface area formula, proved by Cauchy for the plane and for space in 1841
  and 1850; Tsukerman and Veomett, "A Simple Proof of Cauchy's Surface Area Formula",
  arXiv:1604.05815, state it as Theorem 1. The builder takes the bound, not the mean: an error
  is what a cut admits to from wherever it is seen.) An island is *open* when an edge of it
  belongs to one triangle only.
- **its length times its width.** It lies inside the cylinder about the line through its centre
  and its farthest corner, twice its radius long and twice the farthest any corner lies from that
  line across, and the cylinder's shadow is that rectangle to within its caps.

`island_covered_size` is the square root of the smaller, computed in double from the float
positions with no library call but the square root. For a square card it is the card's side
(where the extent was its diagonal); for a closed stone a little under its width (an octahedron
of radius r: r √(2√3) = 1.86 r against 2 r); for the twig above, 4.2 cm against 30.

**What is published, and what could not be read.** That an element is pruned by the screen it
covers and not by its length is how the offline source works: in Pixar's patent on the method of
Cook et al. (US 7,973,789 B2, "Dynamic model generation methods and apparatus", read through a
summarising fetch) pruning starts at the distance at which an element's shape can no longer be
made out, usually when it is about a pixel in size; the share kept falls from there as
u = z^(−log_h 2) (h the distance at which half are pruned; the form is as the fetch gave it and
no constant here is taken from it); and the survivors' area is scaled by 1/u, in one dimension
or in two. meshoptimizer says the same of triangles in clusterlod's
optional edge limit ("we prefer using min edge length to reduce the number of triangles <1px
thick, but need some stopgap for thin and long triangles like wires"). **Not read, a second
time**: the body of the paper itself (Pixar's library redirects, and the ACM, Semantic Scholar,
ResearchGate and archive copies refused the fetch) and the Nanite talk's slides (too large a
file); nothing on this page is taken from either. Remolar et al. ("Geometric Simplification of
Foliage", Eurographics 2002) and Zhang and Blaise (2003) replace two leaves by one of the pair's
area, chosen by distance and planarity; only their abstracts were reached, and the pairing here
(Morton neighbours) takes nothing from them.

**What it costs in honesty.** By the extent, a cut at one pixel was missing nothing wider than a
pixel; by the covered size it is missing nothing that covered a pixel, and a needle ten pixels
long and a twentieth of one wide may be gone. Its area is not: the neighbour took it.

### A long island is thickened

Growing an island about its centre in every direction, as the first leg did, moves a corner by
(√ratio − 1) of the island's radius: a twig 40 cm long given half again its area reaches 4.5 cm
past both its ends, and that displacement, not what was removed, became the level's error.
`grow_least` gives the island its area **the way that moves its corners least**: in every
direction by √ratio, or **across its own length alone** by the ratio, which moves a corner
(ratio − 1) of its half width. A leaf takes the first; a twig, a needle or a blade of grass the
second, until it is less than about two and a half times as long as it is wide. That is what the
published practice does with such elements: Unreal Engine's Preserve Area dilates open boundary
edges, which for a leaf "has the same effect as scaling them up" and for a ribbon such as a grass
blade thickens it ("Working with Nanite-Enabled Content", 5.9), and the patent above scales an
element in one dimension or in two (its figures show a leaf widened and a leaf scaled both
ways). The island's length is the line from its area-weighted centre to its farthest corner,
so the rule reads a quad's diagonal for its length, which is within the quad's own width of it.

### A closed part stays inside its group's box

**The fault** (G351, found on a streamed town, 2026-12-26). A house of separate walls, beams and
boards is loose islands, and nothing bounded their growth: its coarsest levels reached metres
outside the house. A cut chosen by distance never shows it, the level's error being metres too; a
far forest tile, which takes the coarsest form, draws it. And the error was too small: a level's is
the larger of the last one's and its own step, while an island's steps go one way and add up (by
arithmetic, equal boards four times as long as wide pass the stored error at the fourth doubling,
and by a fifth at the sixth).

**The rule is off by default and asked for** (`ClusterLodOptions::bound_closed_parts`):
`engine-content build --bound-closed-parts`, `MeshOptions` for a host that builds through the
library, `SceneDesc::lod` for the renderer's own import, and one constant for all three,
`k_import_bound_closed_parts`. It is off because it changes what a mesh with closed parts draws, and
would build every import again to do it; it comes on by default only on the owner's word, after
pictures. Not asked for, this rule changes no byte of a build, and the source is never asked which
of its parts are closed. Beyond a branch it pays one thing, by reading: the record of how an island
grows (`Growth`), one an island of a group while the group is coarsened or
given its area back, was 192 bytes with the box in it where it had been 64, and is 256 with what
the next section adds (G355). It bounds the loose-island rule and does nothing without it. The part
borders (below) are asked for apart from it, and the two may be asked for together.

**What it does, by the kind of part**, read from the triangles alone:

- **A part of the source is closed when every edge of it joins at least two triangles whose third
  corners are not all one point** (`find_closed_parts`: triangles joined where their positions are
  exactly equal, over one primitive, before the first level; the edges counting-sorted by their
  smaller position, so it is linear and reads no hash). A box is closed whether or not hard edges
  split its vertices. One open edge anywhere makes the whole part open: a box with a face missing or
  in another material, a side that meets its neighbour in a T-junction, a tube without caps, a wall
  that is one sheet, and a sheet with both faces modelled, whose edges join a triangle to itself
  turned over. The source is asked because a level can flatten a box into a sheet; every vertex names
  its source's.
- **A closed island grows inside the box of its group's own triangles** (`hold_in_box`), as far as
  that lies in the source's: a crown's cards may have left it (G355, below). `grow_least`
  says how; then along each axis it is moved back in by the least that will do, or, where it is
  longer than the box, squeezed onto it. The squeeze is what a clad wall needs: its group's box is
  as thick as one board, so a board can grow along the wall and no thicker. A survivor left with
  under three quarters of the pair's area is not grown and its pair stays, both drawn. A group whose
  pairs are all left goes on to the sloppy simplifier where the regular one is stuck, and that one
  can return nothing for parts already at their fewest triangles (G353), an ending the bound makes
  likelier than it is by default. A level's group lies in the box of the level below it, so **a mesh
  whose parts are all closed never leaves its own box, at any level**.
- **Its moves are added up** (`VertexPool::moved`), each measured between the two float positions,
  the move back into the box included, and a level that grew it admits to at least the largest
  sum. A later level's error is never under an earlier one's, so every level's error is at least
  the distance of each such vertex from the corner it stands for. A regular level never gives a
  closed part its area back (step 4 above), though a level may have opened it: the sloppy simplifier
  keeps one of two triangles that name the same three corners the same way round, so a flat part
  whose two faces are wound alike comes out a sheet with one. A part wound one way all over keeps
  two triangles on every edge, so this is for parts whose pieces are wound differently.
- **An open island is as it was**: the same growth and the same error, no group's box and no sum (the
  source's box bounds it, asked or not, but for a crown's cards: G355, below), and a mesh
  with no closed part is the same bytes (the test holds a crown's and the needles'). In a group that
  holds both kinds the open ones feel their neighbours: a pair left alone leaves its open part drawn
  where it was removed before, the group's one error counts the closed parts' sums, and a group that
  leaves too many pairs goes on as step 2 says, open parts and all.

**For a mesh whose parts are open it does nothing**, and the five real buildings measured
(2026-12-27) are open by this test, which is not to say that each is an open shell: a T-junction or
a face in another material is enough. Four have 125, 198, 386 and 115 parts and not one closed. Three
of those are town houses of 5,458 to 21,631 triangles and 10 to 13 materials: none closed in its own
primitive, none when the primitives are joined by position, none with positions merged to a
millimetre, and every level with the rule has the triangles, errors and reach it has without it. The
fifth, a church's roofs, 55,353 triangles, has 6 closed parts of 1,662, and as many clusters and the
same coarsest cut with the rule as without. What keeps these four inside themselves is not this rule
but G355's (the table in the next section). `--no-loose-islands` does too, and its coarsest cuts are
363, 473, 406 and 373 triangles. Finding out that a part is open costs little where it is asked for:
19 to 119 ms summed over the parts of three of these files, 2.5 to 6 % of their builds (a debug build
beside other work, three runs each, so an upper bound).

What it does not do. **The sum covers moves and not area**: a squeezed survivor may cover up to a
quarter less than its pair did, again at every level that squeezes it, so down to 0.75 to the power
of those levels, and no error counts that. At the cut that draws the least area, the clad wall of the
tests keeps 0.719 of its source's with its boards bounded and 0.788 without, so the box costs it
0.07; the house of boxes keeps 0.263 with and 0.264 without, a loss that is the regular
simplifier's, which makes 10 of its 11 groups, and not the box's. The sum covers the vertices' own
moves and not a simplifier's: a level that collapses edges after one that grew keeps the larger
of the two errors, as every mesh's levels do. A building of single sheets is open and
still grows, bounded by its source's box alone (G355), and so does an unlocked piece of a box cut
between two materials, each primitive being read alone; a sheet whose two faces are cut along
different diagonals reads as closed. One mesh holding several buildings is held to each group's box,
which may span the gap between two. A closed part beside grown open ones is held to a box those have
widened, inside the source's. A removed part is still scored by what it covered and not by how far
away the rest is. A far forest tile still stores an error of 0 for the form it takes. **Left for a
later stage of the row: a tighter bound on the growth of open parts** than the source's box, which
keeps a wall inside its house and not inside its own side of it, and the sum for open islands, whose
errors have the same fault and would move every bought tree; `open_short`, below, counts the groups
it would touch. With it go the measured cost in triangles of a real building and a pile, and
pictures of both.

A build's summary always has `loose_islands`, `part_borders`, `held_borders` and
`coarsest_triangles`, whatever was asked. Five counts inside `loose_islands` come only with
`--bound-closed-parts`: `closed_parts` and `open_parts` of the source, `closed_grown` of
`islands_grown`, `closed_left`, the pairs left for want of room in every group the rule was tried
on, and `open_short`, the groups whose error is under the sum of the moves of an open part's corner.
A build that was not asked adds up no moves. `emptied`, `outside`, `outside_farthest_m`,
`pairs_left`, `cut_short` and `area_lost_m2` are there whatever was asked: the next two sections.

### A grown island stays inside its source

**The fault** (G355, reported of an imported ground tile, 2026-12-27). A grown island's corners are
the only positions a build makes that its source does not have, and nothing held them to the source.
The corners move with the part's *extent* while what it has to gain is *area*, so a thin outline
hundreds of metres across moved by hundreds of metres to gain a little, and by more at each level
that grew it again. A cut chosen by distance hardly shows it, since the level's error is as large.
Two things read every level at once and do show it: the mesh's one 16-bit position grid is fitted to
every vertex of every level, so the far corners widen the grid's step for the source's own vertices
too; and the instance pass's sphere covers every cluster, so the instance is culled less often.

**The rule** (`fit_in_source`), for every island a level grows, by a pairing or to give it back what
a regular level trimmed. The box is that of the vertices the source's triangles name, read once
before the first level; a primitive of an import is a source of its own. `grow_least` says how the
island grows, as before, and where every corner lands inside the box nothing more is done.
Otherwise:

1. **Where it would be longer than the box along an axis it is stretched instead**, about the same
   centre, by a scale of its own on each axis of the mesh. No axis takes more than fits it, 1 where
   the part spans the box already, and all take one common factor up to that: the one at which the
   part's triangles, measured, have the area it was to have. **That factor is never more than the
   ratio of the area it was to have to its own** ("No more than the area asks", below). The area
   rises with the factor, so it is found by halving the range from 1 to the widest stretch allowed,
   40 times whatever the part (`k_stretch_steps`), to a 2^40th of that range. An axis the part is
   thinner on than one step of the 16-bit grid is left alone (`k_stretch_flat`). No part is shrunk.
2. **It is moved back inside**, whole, by the least that will do on each axis; the last rounding
   alone is held to the box's sides. A part that had the room keeps its shape.
3. **The level's error takes the farthest that a corner of it moved**, measured, the move back
   included, where an island that fits counts for what `grow_least` says.
4. **A pair whose survivor could have under three quarters of the area of both is not made**
   (`k_island_area_kept`, the closed part's measure, above): both stay drawn, and the group goes on
   as it does there. The growth is fitted before the other part is removed, so nothing is undone.
   Where so few pairs are left that the level would keep over 0.85 of the group's triangles, the
   rule makes no level at all and the whole group goes to the regular simplifier, or the sloppy one,
   which thins every part of it, those of the refused pairs too. A regular level's giving back has
   no pair to leave: the area is gone, and the part takes what fits.

**Why each axis for itself.** The axis with no room is most often the thin one: boards all as thick
as their wall, pavers on a flat tile, pickets of one height. With one scale for the whole part, as
this was first written, none of those could grow at all, and a level of them drew half the area. A
board now grows along its wall and a picket along its fence.

**No more than the area asks.** A part widened along one free axis of its own plane gains area in
proportion to the factor, so the ratio of the two areas is all such a part needs (a billionth is
allowed over it, `k_stretch_slack`, for the rounding). Along an axis of slight relief the area
hardly answers the factor: a sheet that spans the box on two axes and is a little uneven on the
third would have had its unevenness raised to the box's own height for a sliver of area. With the
bound relief grows by at most that ratio a level, which in a pairing is 2 or less, the survivor being
the larger, and the part is short of the rest: rule 4 refuses the pair of such a sheet wherever the
other part is more than about a third of it. The same goes for a part whose one free axis is askew to
its plane.

**Loose cards are left alone** (`scattered_cards`): a group of nothing but loose cards that face
every way, a crown's leaves, is not fitted to any box, in a pairing or in a giving back, and builds
the bytes it built before the rule. Three reasons. A crown's coarse cut is what a far forest looks
like, and that look is not changed by a rule about buildings: the tests' crown, fitted, kept 0.83 of
its silhouette at its coarsest cut, where unfitted the count reads 1.07 (its least at any cut is
0.96). The silhouette test counts what is covered outside the source's outline in a cut's favour,
which is how it passes 1, so it flatters and is no measure to tune a fit by. And a crown's cards
stand for a volume of leaves, whose area and silhouette are what is to hold, and not each card's
place. What marks such a group is read from its triangles alone: at least eight islands
(`k_aggregate_islands`), every one free, with an open edge, no closed part's and near enough flat
(`k_card_flat`: two equal halves folded by up to 45 degrees), and facings that fill a volume. That
last is 27 times the determinant of the area-weighted mean of *n n*ᵀ over the group, 1 where the
cards face every way alike and 0 where all the facings lie in one plane, and has to be 0.25
(`k_cards_scatter`). Having many free open islands does not mark one: a building's boards and
panels have them too, and with that alone 443 to 2,545 vertices of the four buildings below were
outside again. Nor does it do to ask it of each part: on the church's roofs flat pieces that face
every way stand among others in 13 groups, up to 88 % of a group, and with those let go 189 vertices
were outside.

**Its limits.** One island that is not a card, a twig, a closed card, a leaf bent further or a card
cut between two groups, and the whole group is fitted; so are sprays that lie within some 45 degrees
of level and upright cards that lean less than 20. The other way, thin single-sided panels on a
hipped roof of 28 degrees or more, where eight or more fill a group with nothing among them, are
taken for cards and may leave the box, as every part could before this rule; `loose_islands.outside`
counts them. Whether they should is decided with an honest measure of a crown's outline and a fit of
a whole set of cards at once, which are owed (G361).

So no vertex a build makes is outside the source, exactly, but for such cards, and without them the
grid of a mesh is the one its source alone would have. **The price is area, and it is counted**: a
part given less than the whole is one of `cut_short`, and what it is short of goes to `area_lost_m2`.
A pairing gives it three quarters or more; a regular level's giving back has no such floor. A part
that spans the box on every axis keeps its own vertices, and what it was to have is all short. No
error says any of it. And **shape**: a stretched part is not the part scaled, and where one axis
alone is free it takes the whole of the growth, up to the ratio of the areas; the error admits to the
move. A closed part held to its group's box (above) is inside this one already, and is never fitted.
For a part that is open, or closed in a build that did not ask for that rule, this is the one bound
there is: a house's walls still grow past each other, and no longer past the house. The figures the
section above gives for builds that did not ask are from before this rule.

**Its normals turn with it** (`turn_normals`): a flat part oblique to the axes is turned by a
stretch, the leaning board of the tests by 10.2 degrees in one pairing, and by more at each level
that stretches it again. A vertex keeps the product of its stretches, and the normal it takes from
its source vertex is divided by them, axis by axis. Three kinds are left as they were: an asset's own
tangents, which turn only a normal map's detail; the normals the simplifier weighs a later collapse
by, which are never drawn; and those of a closed part squeezed onto its group's box (above), a rule
that is off unless asked for.

**What moves.** An island that fits takes the same operations in the same order, so a mesh with no
corner outside has the bytes it had. Which meshes those are is known only by building them, so the
rule's own constant in the cache key moved ("loose02" to "loose03") and `k_cluster_cache_version` did
not: every import is rebuilt once. A generated mesh never runs the rule and keeps its key, unless a
build asks for it with `--generator-loose-islands`.

**The statistic.** `measure_lod_reach` counts the vertices of every level that lie outside the box
of the finest one, by an exact compare, and the farthest such distance in metres.
`engine-content build` prints them as `loose_islands.outside` and
`loose_islands.outside_farthest_m`: each primitive against its own box, the count summed and the
distance the largest, in primitive order, so the thread count has no part in them. They are kept in
no container and need none: a container's level 0 is its source, so `engine-content stats` prints
the same two keys for any container already built, against the box of the whole mesh, which is what
the grid ought to span. A mesh of several primitives can so count fewer in `stats` than in `build`.
A vertex is counted once for each cluster that names it. In `build` a generated mesh reads 0, its
generator building its own levels; in `stats` it reads what its authored levels do, impostor cards
among them, which no island rule made. An import built with the rule reads 0 in `build` unless it has
a crown's loose cards; one built before it reads in `stats` how far it had gone.

Beside them `build` prints what the box cost: `pairs_left`, the pairs not made for want of room, in
every group the rule was tried on; `cut_short`, the parts given less than their area; and
`area_lost_m2`, what those are short of. They are summed over the groups of every level and the
primitives in their order, a group whose result was then refused among them, so they say how often
and how much and are not the area a cut lacks. A part that spans the box on every axis gets no new
corner and is in `cut_short` alone. No container keeps them, so `stats` has none.

**What it did to four real buildings** (2026-12-28, MSVC, a debug build): three town houses and a
church's roofs, 5,458 to 55,353 triangles, built with the rule on and no other option, before and
after. *Grid* is the step of the mesh's one position grid; *coarsest* the triangles no cut goes under.

| | outside before | farthest | after | grid, mm | coarsest | pairs left | cut short | area lost |
|---|---|---|---|---|---|---|---|---|
| house of 5,458 | 1,154 | 4.14 m | 0 | 0.294 to 0.175 | 297 to 281 | 5 | 3 | 1.4 m² |
| house of 10,127 | 2,115 | 1.71 m | 0 | 0.299 to 0.290 | 405 to 429 | 1 | 3 | 0.9 m² |
| house of 21,631 | 4,294 | 9.85 m | 0 | 0.374 to 0.298 | 387 to 483 | 1 | 2 | 0.8 m² |
| church roofs | 1,927 | 5.69 m | 0 | 0.974 to 0.884 | 377 to 356 | 0 | 4 | 2.8 m² |

Their cuts at 3 to 1,000 m draw the area they drew to within a quarter of a hundredth of the source's,
and the root pages stay at one. The builds took 2 to 6 % more time and one 3 % less, beside other work.

**Why two coarsest forms grew.** Mostly where a level happened to end: a part's levels stop where one
cluster is left, whatever is in it, and another pairing moves where that falls. Of the third house's
96 triangles 24 are of the one pair the box refused, and of the second's 24, 10; with rule 4 out the
two are 459 and 419.

**What it costs a pile.** The tests' 1,200 loose stones are closed, so they are fitted, and at their
worst cut keep 89 % of their silhouette where they kept 99, with all of their area: the last few,
moved back inside the box, overlap, and part of the 99 was covered outside the pile's own outline.

**What is not established** (2026-12-28): whether a real imported tree's groups are the loose cards
that are left alone, or hold enough else to be fitted; what any of it looks like.

### A group simplified to nothing

A simplification can come back with no triangle at all (G353). The sloppy simplifier does it to equal
parts already at their fewest triangles: it merges what shares a cell of a grid, every part survives
a given grid or none does, and where each grid that keeps them keeps more than the target it returns
nothing.

**The group is kept, terminal, as one whose simplification is refused for being too large is**: its
clusters take the parent error `k_lod_terminal_error` and are drawn at every cut (below a mesh's
authored levels, up to the first of them), its coverage error is terminal, no level is made from it,
and in an import's part that holds its borders its vertices are locked for the levels its neighbours
go on to. An empty result is under any size limit, so until
2026-12-27 it was accepted: the group's clusters took a finite parent error and nothing stood above
them. The group was drawn up to that error and by nothing past it, and in a mesh streamed by pages,
alone on its page, not at any distance: a page is held where a group on it is terminal and asked for
by a group's coarser version, and such a group was neither ("Pages and streaming"). Keeping it costs
its own triangles at every distance, as it does for any group that cannot be simplified, and in a mesh
with no authored levels two things follow. In a mesh streamed by pages its page is a root, held in
memory from the start: a full group is about 21 clusters of at most 1,488 bytes, 31 KB, so four or
more share a page of 128 KiB, and *E* kept groups hold about *E*/4 pages more (a skinned mesh's, three
to a page). And its triangles, up to about 2,600, are in the mesh's coarsest cut, which the far forest
holds to `renderer.far_forest.max_triangles` (512 by default): a mesh they take over it is left out of
the far tiles whole, and its instances are counted in `skipped_heavy`. Neither is measured on real
content yet (2026-12-27). The other ending weighed, a stand-in of stated error, would make a shape
nothing has asked for. A mesh in which no group comes back empty takes the path it took and builds
the bytes it built.
`emptied_groups_tests.cpp` holds it with no device, on a row of studs the sloppy simplifier can only
empty: the cuts of a ladder of thresholds, and the page of a streamed mesh.

**The count.** `AggregateStats::emptied` is the groups that came back empty, whichever simplifier ran,
in every build: with the loose-island rule or without it, and of a heightfield too, whose other
counts there are zero. `engine-content build` prints it as `loose_islands.emptied`, summed over the
primitives in their order and 0 for a generated mesh, whose generator builds its own levels, and logs
one line naming the mesh where it is over 0, which counts these groups and not those refused for
being too large (`content_build`'s `emptied_groups_tests.cpp`). A container does not hold it, so
`info` and `stats`, which read one, cannot say it.

**The cache.** An entry built at 16 from a mesh with such a group has the hole, so
`k_cluster_cache_version` went to **17**. Which meshes have one is known only by building them, so
every mesh's key moves, a generated one's among them, and each is built again once; one with no such
group comes back with its bytes but for section 15, the key. A test that pins a whole container pins
that section with it.

### What a cluster holds

**Why it is measured** (R546, 2026-12-27). A ray tests the triangles of every cluster whose box it
enters, so a cluster whose box is mostly empty costs a frame that traces its primaries and shadows
time that no count of clusters or triangles shows. An import makes such clusters in two ways, and
both are only visible in the clusters themselves:

- **One cluster holds parts that do not touch.** The clusterizer grows a cluster over adjacent
  triangles, and where they run out it takes the nearest ones there are, joined or not. Several small
  pieces written as one primitive can so share clusters, with the gaps between them inside the boxes.
- **A flat part lies oblique to its mesh's axes.** The boxes are along the axes of the mesh, so a wall
  whose turn was baked into its positions has a deeper box than the same wall turned by its instance.

**The two figures**, by `measure_cluster_shapes`, each cluster by itself:

- **`spread`**: the surface area of the axis-aligned box of the cluster's triangles over the
  triangles' summed area. A flat patch that fills a rectangle in an axis plane reads 2, whatever its
  size. A flat patch reads more where it does not fill that rectangle, lies off the axes or has a
  gap in it: a lone right triangle in an axis plane reads 4, a wall twice as wide as tall reads 3.54
  turned 16.11 degrees about the vertical, and two squares of 1 m with 3 m between them read 5. So
  an ordinary flat cluster, whose edge is ragged, reads over 2 with nothing wrong with it. A folded
  or a closed shape can read under 2: a closed box along the axes reads 1. It is a shape's figure
  and not a cost: how much a given spread costs a ray is not established. A cluster whose triangles
  have no area is counted in `degenerate` and has no spread. So is a cluster with a position that is
  not a finite number, which no import makes but a container handed to `stats` can hold; it is left
  out of the pieces' figures too, since its corners cannot be put in order.
- **`pieces`**: the connected parts among the cluster's triangles, two triangles being connected when
  they share a corner's **exact position**. Not its source vertex: a hard edge or a seam splits
  vertices that stand at one point, and a merged file's pieces share none, so by vertex a cube would
  be six pieces. Two parts that touch at a corner read as one. A cluster can hold two pieces of one
  sound part, its triangles having been divided so; the figure is read against another form of the
  same mesh, not alone.

`engine-content build` and `engine-content stats` print both as `cluster_shape`, the same figures
from one function: `level_0` for the finest level and `all_levels` for every level, each with
`clusters`, `degenerate`, `many_pieces` (the clusters of more than one piece), and `spread` and
`pieces` as `median` (the upper middle), `p95` and `worst`. A cluster's level is its own record's and
not its place in the file; a caster rung is in neither set, no picture drawing it. The object is not
under `clusters`, which is a count in both summaries. Nothing of it is kept in a container: it is
found from the clusters, in a fixed order and in doubles, so any container already built can be asked,
no byte of one moves and no key does. `cluster_spread_tests.cpp` holds the figures to clusters written
out by hand.

**What is not established**: the figures of any real import, and whether either of the two ways costs
a frame anything (roadmap R546).

### Coverage errors for an imported alpha-tested part

The forest's own cards go by a **coverage error** held to the foliage threshold ("Two errors",
below): what drawing the coarser form changes at the pixel, where a leaf is judged by its
coverage and not by where each of its points is. An imported leaf card had no such error, so it
was held to one pixel like a wall. Now **every primitive whose material is `MASK` is built with
`ClusterLodOptions::mask_cover`** — the share of it its mask keeps, measured by
`geometry::measure_mask_cover` from the base colour's own alpha through the primitive's own UVs
(the material's test at the centroids of each triangle's 16 equal sub-triangles, weighted by the
triangle's area, the crown prior's sampling; rounded to a 256th and held to at least a 16th) —
and the build then fills a coverage word for every cluster of that part (container section 39,
which until now only a generator wrote):

- a level made **by islands** carries the covered size of the largest island it removed **times
  the square root of the mask's share** (a card whose mask is half empty covered half of what its
  quad does) or, if larger, the farthest a grown corner moved;
- a **regular** level carries its geometric error (what a vertex moved, what a restored island's
  corner moved), with any island it removed whole counted the same way;
- a group's coverage error is merged up the DAG exactly as its geometric error is (the larger of
  its clusters' and its own), so **both rise along every path** and the cut is one cluster a
  path; a terminal group carries none, and a part that is not alpha-tested carries none at all
  (`k_lod_no_coverage` after `merge_cluster_lod`), which is the one-threshold rule bit for bit.

The mask moves no geometry: a part built with a mask cover and without has the same clusters,
vertices and geometric errors (the test holds the bytes), and a mesh with no `MASK` material
writes no section 39. What it changes is the cut: a transition of a masked part is acceptable
when its coverage error projects under `renderer.lod.foliage_px` (5 px by default), so a leaf
goes at about a fifth of the distance the geometric threshold held it to, **and its neighbour has
been grown to cover it**, which is what makes that honest: the forest's cards are held to the
same threshold for the same reason, and its wetland cards carry their parallax, a displacement,
in the same word (`max(parallax, feature × difference)`). The island tree's 714,744 leaf
triangles (its mask keeps 85 % of them: the leaves are cut close) draw 148 at 100 m.

**What it does not cover.** Opaque parts: a bought tree's twigs are opaque tubes, and they are
held to one pixel of covered size, which is why the island tree still draws 21,345 triangles of
wood at 100 m beside those 148 of leaf. `BLEND` materials (drawn opaque; the static world's page
has that row). A mask that changed while the glTF's bytes did not: the cache key is the
source's hash and the measure is not in it.

**Why grow and not refuse.** Refusing to coarsen a group that would lose area keeps every leaf at
every distance: a 2 million triangle tree is 2 million triangles at a kilometre. Growing is what
both the offline source and the shipping one do, and it is exact where it matters: once a card is
a pixel wide the picture is the cards' covered area and not their places.

**What it reads, and what it leaves alone.** Triangles and positions, and for the coverage word
alone the one number the importer measured from the part's mask: no generator, and no material
in any decision about a triangle. A group that is one connected surface has at most one island
and is built exactly as before, error included. A heightfield (`up`) is never read for islands.
An opaque pile gets what a crown gets: the test's 1,200 separate octahedra lose no stone whose
covered size is over the cut's error and keep all of their area and 89 % of their silhouette at every
cut, held to their source's box as they are ("A grown island stays inside its source", above; the
test asks for 85).

**What moved.** Every imported mesh's cache key, and no version: `cluster_cache_key` mixes the
rule in when it is on, as it mixes a heightfield's `up`, so an entry an import made before the
rule is never read again (one rebuild per imported mesh per machine) and a mesh built without the
rule keeps the key and the bytes it had. The constant names the rule as it stands, so the second
leg's errors moved it again (the first leg's entries were never on `main`). An imported mesh
whose every group holds one connected surface builds the same sections under its new key:
`determinism_tests.cpp`'s table did not move in either leg, and the test builds the
shredded-atlas torus (288 UV islands, one surface by position) with the rule and without to the
same bytes. The word for the closed parts' boxes (above) and the one for the borders
([below](#part-borders-locked-where-two-parts-meet)) are each mixed in only for a build that asks,
so neither moves a key of its own accord.

**Generators: what each would gain.** `build_cluster_lod` is one function for an import and for
every generator that calls it, and the first build of this rule had it on for all of them. It is
off for them (`content_build`'s generator routes build and key without it), and with the error a
covered size the measurement still says to leave it off. `engine-content build
--generator-loose-islands` is that measurement and nothing that ships sets it; at 1080p, the
triangles a container draws without the rule and with it:

| generator | 10 m | 30 m | 100 m | 300 m |
|---|---|---|---|---|
| `birch-single` (49,997 triangles; its wood is loose tubes) | 44,411, 44,411 | 7,779, 18,223 | 5,805, 13,863 | 804, 3,817 |
| `fern-arching` (1,778; two levels) | 1,442, 1,442 | the same | the same | the same |
| `spruce-young` (4,082; spray cards over a star) | 3,285, 3,285 | 32, 32 | 32, 32 | 32, 32 |

With the first leg's extent the birch drew 18,223 at 100 m and 13,555 at 300 m; by covered size
it is 13,863 and 3,817, and still two and a half to five times what it draws without the rule.
The difference is not waste the rule adds: without it the birch's twigs are collapsed away for
half their width of error and their area goes to nothing, which is the defect, and the solver was
shaped against it (its leaf cards and its star carry the crown, and its bark hands over to
them). **So no generator gains triangles from the rule, and the proposal is that none takes it
as it stands**: a tree's decimated wood under an authored chain is the one case where shedding
twigs early is meant; the fern and the spray-card conifer do not reach it at all (their levels
are authored). The generators the first leg's whole-tree run showed it changing (cover, deadwood,
litter, wetland, channels) are loose opaque parts with no authored chain above them, and they are
where it would be worth measuring next, each against its own pins.

**On a bought tree** ([the static world's page](../experiments/static-asset-world.md#bought-foliage)
has the table by distance). Poly Haven's island tree (1,072,213 triangles: 27,298 of trunk,
714,744 of masked leaf, 330,171 of opaque twigs) and fir sapling (433,021), built without the
rule: 2,527 of 2,529 and 1,480 of 1,481 groups keep the regular result and the sloppy fallback
runs in 2 and in 1, the same as the fixture; at 1080p the fir keeps 8 % of its area at 3 m and
the tree 21 % at 30 m. With the rule as the first leg left it: 99.7 % at 3 m and 99.4 % at 30 m,
and 129,687 and 23,689 triangles at 100 m. As it stands: 417 and 623 groups coarsened by islands
(30,466 and 45,550 islands removed and as many grown), **21,700 and 190 triangles at 100 m, 5,402
and 190 at 300 m**, the area never under 93.5 % and 99.1 % and the silhouette 100 % from 3 m to a
kilometre, and the builds 5.4 s and 2.1 s. Of the tree's 21,700 at 100 m, 148 are leaf, 207
trunk and 21,345 the opaque twigs.

**The measurement.** `measure_lod_cover` gives a cut's triangles, drawn area and the pixels its
silhouette fills in three orthographic views; `engine-content cuts <file.clusters>` prints them
for the default thresholds (the foliage one included, for a container with section 39) from 3 m
to 1 km at 1080p and 2160p, with each row's triangles and area **by material**
(`materials`), its three views' shares (`silhouette_views`; the row's `silhouette_share` is the
least of the views the finest level shows anything in), and per material and level the clusters,
the triangles and the median and largest error their parents stand at (`levels_by_material`:
where errors climb faster than triangles fall, which is how the twigs' growth was found).
`engine-content build --no-loose-islands` is the builder before the rule, so what the rule does
to an asset is a pair of command lines. On the fixture, at 1080p (the builder before the rule,
then with it; opaque, so by the geometric threshold):

| distance | triangles | area | silhouette |
|---|---|---|---|
| 30 m | 4,800 → 4,800 | 100 % → 100 % | 100 % → 100 % |
| 100 m | 18 → 1,496 | 0.6 % → 100.0 % | 0.7 % → 101.0 % |
| 300 m | 18 → 150 | 0.6 % → 100.0 % | 0.7 % → 100.9 % |

(By the first leg's extent the last two were 4,224 and 300: a square card's side is its diagonal
over √2, which is one level.) Over every cut of the DAG the area never falls under 100.0 % and
the silhouette never under 96 % (fewer, larger cards of the same area overlap as often as many
small ones: a Boolean model's covered share depends on the area alone), and no card whose covered
size is over a cut's error is missing from it. With a mask that keeps a quarter of each card and
the foliage threshold, the same crown draws 20 triangles at 100 m with all of its area.

**Why a generated tree's star reads 0 % at a kilometre.** `cuts` printed a silhouette of 0 % for
the birch's star on every build. The star is vertical cards: seen along x and z it fills 350 %
of the pixels the leaves do, and seen from above it is edge on and fills none. The number was the
least of the three views and is right about that view; `silhouette_views` now says which.

**Testing.** `aggregate_lod_tests.cpp` (`-Filter geometry`): the crown above with the rule (every
cut: no lost card whose covered size is over the cut's error, at least 95 % of the area, at least
85 % of the silhouette, and a coarsest cut under an eighth of the triangles) and without it (the
defect: cards 1.48 times the error in covered size lost, where the bound is the first leg's 1.5
over √2, under 5 % of the area and the silhouette left, every group
through the regular simplifier and none through the sloppy one); the shredded-atlas torus built
with the rule and without to the same bytes, with nothing removed, grown or raised; the pile
of stones; 3,000 needles 20 cm by 2 mm (no lost needle's covered size over a cut's error, all of
the area at every cut, a thirty-second of the triangles at an error of half a needle's length
where the extent drew every one, and no vertex of that cut farther out than a needle's half
length and the width it gained: thickened, not lengthened); the crown with a mask cover of a
quarter (the same clusters, vertices and geometric errors as without; a coverage word a cluster
whose own never exceeds its parent's and whose parent's never exceeds the geometric error; half
the geometric error where a card was removed; a tenth of the triangles at 100 m under the foliage
threshold with 95 % of the area; and the words carried through `merge_cluster_lod` beside a part
that has none); the crown and the needles held to one hash of their bytes each, whether or not the
build was asked to bound closed parts, of which they have none; the crown over a floor of closed
tiles, whose cards pass the mesh's box and whose tiles do not; the crown with its cards folded by 29
degrees, a crown still, and by 90, which is not; and
`measure_mask_cover` on a quad over a half-opaque mask, through a transform, with no UVs, with no
image, and with a mask that keeps nothing. `loose_cards_tests.cpp` holds what counts as a crown's
loose cards from both sides, on one group each: eight cards and seven, one with a corner locked,
facings at 0.254 and 0.246, folds of 43.6 and 46.4 degrees, what a regular level gives back, and
closed plates a level has opened, no cards where closed parts are bounded; and closed parts beside
cards that left the box stay in it. `closed_parts_tests.cpp`, which asks for
the bound but where it says otherwise: which parts are closed (a box welded, split and one triangle
short, a card with one face and with two, boxes that touch and that do not); the house and the wall
below held to a hash of their bytes each way, where the build that is not asked counts no part; a
house of 402 boxes and a clad wall of 1,536 boards, no vertex of any level outside the source's box,
exactly, and none farther from the corner it stands for than its level's error, the wall's boards
having moved over two metres; 64 slabs whose pairs keep a hair under three quarters of their area,
every one left alone and counted, and a hair over, grown; 32 thin plates with no room to grow, each
with its two faces wound alike, which the sloppy simplifier opens into sheets and a regular level
then trims, none of them grown back; such plates beside open sheets, a level losing the narrow
plates and giving the sheets none of their area; and cards and tetrahedra in one group, whose first
level keeps both in the source's box. The key takes the word only when it is asked for and there is
a loose-island rule (`cluster_file_tests.cpp`, `content_build_tests.cpp`), `determinism_tests.cpp`
builds its fixture a third time asked for, where only the key's row is its own, and a wall in parts
with a part of closed boards is built and loaded each way with and without the held borders
(`part_borders_tests.cpp` in `content_build`, `part_borders_load_tests.cpp`): each option does what
it does alone.

## Part borders: locked where two parts meet

**The fault** (G346, 2026-12-25). An import is one DAG a glTF primitive, so that a cluster has one
material. Each side of a border between two materials was then simplified on its own, and each takes
its own level, so a wall cut into several materials showed slots along the cuts from the distance at
which its first level changed.

**The rule is off by default and asked for** (`ClusterLodOptions::part_borders`): `engine-content
build --part-borders` sets it for a mesh, whose container a scene then names, and a host that loads a
glTF itself sets it in `SceneDesc::lod`. Nothing sets it today, no manifest and no scene can say it,
and its default is one constant, `k_import_part_borders`. It is off for what it does to the far
forest (below), and is to come on by default with R537's later stage, which draws such a mesh past
the last ring, on the owner's word.

**What it does.** Before the first part is built, `lock_part_borders` reads the whole mesh and locks
every position at which **two or more parts end an open edge**, an edge one triangle of its part uses.
Every vertex at the position is marked, whichever part's. A locked vertex never collapses, so on a
closed surface each part draws all of a shared border at every level, and any level of one part meets
any level of the next (the limit below says where a piece can still go). What takes part:

- A part is a primitive. Two primitives of one material that share a border are held as well.
- An alpha-tested (`MASK`) primitive neither gives a border nor takes a lock: its cards are coarsened
  as loose islands, and a held card would stay whole at every distance.
- Positions are compared exactly. Borders a rounding apart are two borders and are not held, and
  where one part has a vertex along the other's longer edge only the ends both have are held.
- Two closed solids that touch have no open edge and lock nothing.
- A sheet modelled with both its faces in one part uses every edge of its border twice, so it has no
  open edge either and nothing on it is locked.

**A known limit: an open border no other part shares is not held.** The rim of an open-backed box
standing on a wall is one. Its border costs the simplifier more to move but may move, and the
loose-island rule may remove the box or grow it, exactly as before; `part_borders_tests.cpp` states
what is left of such boxes at every level. A border another *mesh* meets is the same case, and is
held when its file asks ([below](#a-modules-open-borders-held-when-its-file-asks)).
**So a piece that hangs on one shared edge**, the rest of its border open and shared with nothing (a
flap, a single triangle), can still vanish and take its side of that edge with it: the two ends are
held, the corners beyond them are not. On a wall that is closed all round it cannot happen, because
the triangle beyond a border edge takes the edge over when its own collapses.

**Inside a part: what a finished group draws is held too** (2026-12-26). A group the simplifier
cannot thin is output terminal and drawn at every coarser level. The builder locks what two groups
of one depth share, and a finished group is in none of the later depths, so its neighbours were free
to move the border they share with it: a crack inside one part. It is upstream's behaviour and rare
while everything thins; with its border held, a narrow strip or a reveal is the group that does not,
and a closed slab in three materials was open at some of its cuts. So a part that takes an import's
lock (`AttributeSource::locked_by_import`) and has a locked vertex keeps every point its terminal
groups draw locked at every later depth. Everything else is built as upstream builds it and keeps the
weakness and its bytes until it asks (G350): the generators that hand over locks of their own, the
world's terrain tiles, the rim of a terrain hole, an import built with the rule off and one no two of
whose parts share a border, a mesh of a single part among them, where no node of the file asks for
its open borders either (below).

**The key and the bytes.** The option enters `cluster_cache_key` only when it is set, so with it off
it moves no key or bytes, no cached import is built again for it, and `k_cluster_cache_version`
stayed 16; a terrain's key and a generated mesh's never take it. An import built with it has a key of
its own: one with a shared border has other coarse levels, and one with none is the container it was
but for section 15, the key. `engine-content build` and the renderer's glTF path both call
`assets::part_border_locks` and `part_attribute_source` at the same point, because they share cache
entries.

**The price** is that a coarsest cut keeps every shared border's finest edges, so an import with many
materials, or with finely divided borders, stops thinning sooner. `build`'s summary gives the
positions held (`part_borders`) and the triangles no cut goes under (`coarsest_triangles`), and G347
is the row that would let a border thin. Measured on one made-up house (`content_tests.cpp`,
2026-12-26): 44,128 triangles on an eighth-of-a-unit lattice in thirteen materials, plaster, corner
stones, a course and three rings round every opening, 5,416 positions held. Its coarsest cut is
11,250 triangles, where the same house with its borders free goes down to 492; what is held for
the finished groups (above) adds nothing to it. **So up to about two triangles stay for every held
position, at every distance**, and the cost follows the count of positions the parts share: 1.98 a
position on that house. A coarser lattice holds fewer positions and keeps a larger share of its mesh.
Three real town houses of 5,458 to 21,631 triangles and 10 to 13 materials (2026-12-27) hold 85, 289
and 342 positions and end at 308, 797 and 934 triangles where they end at 297, 405 and 387 with their
borders free: 0.13, 1.36 and 1.60 a position. (Taken before grown parts were held to the source's
box, which moved the last three to 281, 429 and 483.)

**The far forest takes no mesh over its limit, and this is why the rule is off.** It draws a streamed
instance past the last ring by its coarsest cut, and a mesh whose coarsest cut is over
`renderer.far_forest.max_triangles` (512 by default) draws nothing there and is counted in
`skipped_heavy` ([renderer](renderer.md#the-far-forest)). At two triangles a position about 256 held
positions reach that limit by themselves. All three real houses above fit it with their borders free,
and two of the three do not with them held.

**Testing.** `part_borders_tests.cpp`, over `tests/support/part_border_wall.h`: a wall in two and
three materials, its borders straight and stepped, its vertices shared and doubled. Every border edge
of the finest level is in every cut of its part, and in both of any group and its coarser version, on
the 16-bit grid; the same walls unlocked fail that, as does a lock on the last copy of each vertex. A
closed slab in three materials with narrow strips has, at every own error of the merged mesh, the
reverse of every edge it draws, which is what finds a crack inside a part, and has not where the
finished groups are not held. The content build's file of the same name has the thread counts, the
one-part identity, the masked part and the slab's bytes; the renderer's `part_borders_load_tests.cpp`
that a load's container is the build's, with the rule off and on; and `determinism_tests.cpp` both
containers of one fixture, the one with the rule off being the bytes from before it.

### A module's open borders, held when its file asks

**The fault** (G348, 2026-12-25). Two placed copies of one mesh, laid end to end, met at the finest
level and no longer met at a coarser one: the surface below showed through the joint. The joint is an
open border of the mesh, so each level moved it, and each copy is drawn at a level of its own. The
build never sees the neighbour, so nothing above holds it.

**The rule.** A node of the glTF says `"extras": {"hold_borders": true}`
([how it is read](content_build.md#held-borders)), and `lock_open_borders` then locks, for every
primitive the node places, both ends of every **open edge of the file**: an edge between two distinct
positions that exactly one triangle uses, counted over all the primitives. The marks join the shared
borders' in the one lock the build has (`AttributeSource::locked`), every vertex at a held position
marked. So:

- Every level draws the module's outline as the finest does, and two copies whose ends hold the same
  points meet at any pair of levels.
- A border between two of the file's own primitives is not open, whatever their materials, and
  neither is a UV or normal seam: edges are compared by position. The first is held only where
  `--part-borders` asks (above); **this word needs no option**, and holds the outline either way.
- An alpha-tested primitive takes no lock and closes no edge, so a wall's end with a card standing on
  it is still held. One whose own node asks is a part like any other, and its cards then stay whole.
- An edge three triangles use is not open. A closed mesh, and a sheet with its back face under it,
  have no open edge: the word holds nothing there, and the log line says `edges` 0.

**Why the author asks.** A mesh cannot say whether something meets its outline, and holding one that
nothing meets costs triangles for no picture. The engine keys nothing on what the mesh is.

**What the author owes.** Both ends hold the same points, vertex for vertex, and the copies stand
apart by a length their floats carry exactly (whole metres, or 1/1024 m).

**The limit: a joint is drawn to a step of the grid, but along one axis.** Copies of one mesh share
its 16-bit grid, whose 65,535 steps span the mesh's largest extent. So copies laid end to end along
**that** axis meet in the same points. Laid across a shorter one, the far border stands between two
steps and is drawn up to half a step off the next copy's: 0.23 mm for a mesh 30 m long laid side by
side. The rasterizers and the resolve draw the grid; the traced structures hold the floats and meet
exactly. Two different meshes keep the same
authored points and draw each to its own grid, whose step is the mesh's largest extent over 65,535:
0.15 mm for 10 m, 0.46 mm for 30 m, 0.61 mm for 40 m. On each axis the two are apart by up to half a
step of each, 0.53 mm between a 30 m module and a 40 m one. `open_borders_tests.cpp` pins a pair at
the profile's second point: 16/65,535 of a unit apart. A grid two meshes share is a later row (G349).

**The key and the bytes.** A file that asks takes a tag in its source hash; every other file keeps its
key and its bytes, and `k_cluster_cache_version` stayed 16. A file that asks and has nothing open
builds the bytes it built. `--no-hold-borders` builds as if no node asked, under a key of its own.

**The price.** No cut goes under what the held outline needs: a piece whose triangles are joined edge
to edge, with `n` vertices on its outline, keeps at least `n - 2` triangles. The edges are read after
the [zero-area repair](#zero-area-triangles-the-repair), so an edge beside a sliver it took away can
count as open: that is triangles held for nothing, never a gap. The worst case is a file of many
small open pieces, cards or shingles of one or two triangles, which then never thins at all; the word
belongs on modules whose edges are met. The test module, 9,216 triangles in two materials with 290
vertices held, ends at 287 triangles where it ended at 141. `build`'s summary has `held_borders`
(`parts` that asked, `edges`, `vertices`, and `ignored`, the nodes whose value was not one) beside
`coarsest_triangles`. Not measured on a real module (2026-12-27). A [far form](#the-far-form) holds
what the roots hold, so it keeps the outline too.

**Testing.** `open_borders_tests.cpp`, over `tests/support/open_border_module.h`, a strip whose two
ends are one profile: what is open, on hand-made sheets; the outline whole at every cut, in one
material and two, and the same strip unasked failing that; two copies end to end under one view that
draws them at different cuts; the closed strip's identical bytes; and the two grids. The same file name
in the content build has the counts, the threads, the flag and a value of the wrong kind, `gltf G348`
in assets the reading and the key, and `part_borders_load_tests.cpp` the renderer's load. The joints
themselves, end to end and side by side over a floor, are the renderer's `open_borders_gpu_tests.cpp`,
which needs a card.

## A mesh built at one level

`ClusterLodOptions::finest_only` (W226, 2026-11-30) builds the source's clusters and nothing above them: the first pass groups them as it always does, and every group is output as a group whose simplification was refused is — terminal, its parent error `k_lod_terminal_error`, unsimplified — so the loop ends after one pass and `select_lod` takes every leaf at any threshold. It is for a mesh whose coarse levels' errors would not say what they lose: a rest pose another pass moves (the water's grid body, [scene_gen](scene_gen.md#a-mesh-drawn-at-its-finest-level)). It is a smaller mesh than the full build and not the full build with its parents' errors raised, so it keeps none of the coarse levels' bytes. The cache key mixes it in only when it is set, so every other build keeps its key, and `k_cluster_cache_version` did not move. `cluster_lod_tests.cpp`, "a mesh built at one level draws its leaves at any threshold", and `cluster_file_tests.cpp`'s key case hold it.

## Authored levels

Roadmap R89 (2026-10-21). Decimation is the right coarse form of a connected surface and the
wrong one of a crown of loose leaf cards: the simplifier collapses a spray along its twig, but
it cannot turn a thousand leaves into the one baked card that stands for them. So a caller that
knows a better coarse form hands it over as **levels above the finest**
(`build_cluster_lod_levels`, `ClusterLodLevel`: triangles over the same positions and the
mesh-space error each stands at), and the flora builder is the first ([flora](flora.md#the-impostor-chain)).

**How a level joins the DAG.** The finest is decimated exactly as `build_cluster_lod` does, and
the decimated chain is **cut at the first level's error**: a cluster whose own error is at or past
it is dropped (it was coarser than the level that replaces it), and a survivor whose parent error is
at or past it, or terminal, is re-parented to the level. Level *k*'s clusters carry own error
*e_k* and parent error *e_{k+1}* (terminal for the last). Every one of those transitions carries
**one sphere** — centred on the box of every level's vertices and every survivor's own sphere, as
large as the farthest of them, computed in double and rounded outward — so a level switches whole,
and because the sphere encloses every sphere below it and the errors rise, the projected error is
monotonic along every path and the cut is still exactly one cluster per path for any view.
`lod_selects` and the cull pass need no change: an authored level is a group like any other, with an
honest error. The cost is that a big mesh switches level as a whole, from the near side of its
sphere; a per-region sphere would switch the far half of a 115 m crown sooner, and is not built.

**The hand-over between parts.** An empty level, allowed last only, says "nothing of this part
draws past this error": a tree's bark hands over to the impostor its leaves part carries. The two
parts' transitions at that error then have to carry the same sphere, so `authored_lod_sphere`
finds the sphere a part's transitions carry (grown to hold another's) and `widen_lod_spheres`
gives both the union, refusing a sphere that does not hold one it replaces — a smaller one would let
the projected error fall along a path and draw two forms or none.

**What holds.** With no levels the build is `build_cluster_lod`'s, byte for byte (the cap the
decimated chain is cut at is FLT_MAX, which no own error reaches; the determinism pins and
`authored_levels_tests.cpp` hold it). On a 65 × 65 heightfield with a 9 × 9 level at 0.5 m and a
quad at 2 m, the cut at 1080p is the plain build's up to 1 % inside 484 m from the sphere's centre,
the 128-triangle level whole 1 % past it, and the quad past 1,887 m — the formula *d* = *e* ·
`proj_scale` / threshold + *r*, and not nearer. A tree's chain records its levels in container **section 38** (`ClusterFileImpostor`, 48 bytes a level: what it stands for, its material and atlas, its error and the parallax and texel terms it came from), written only when a generator emits one, so every other container is the bytes it was. A cover's companion ([cover](cover.md#the-mask)) records its host's **cover mask** in **section 40** (`cover_mask`: one `u32` a host vertex, four unorm8 coverages — moss, lichen, algae, fungus from the low byte — in the host container's vertex order), likewise written only by its generator; it is what the blended cover layer (roadmap R90) will read.

### An authored hierarchy: one sphere a sub-tree

Roadmap R91 (2026-10-21). One sphere for every authored transition switches a 115 m crown whole, from its near side. A caller that knows how its coarse forms **nest** hands the nesting over instead (`build_cluster_lod_hierarchy`, `ClusterLodHierarchyLevel`): each level's triangles are partitioned into **elements** (a card; the star is one), every element names its parent element in the next level, and every finest triangle its element of the first. The builder groups **top-down** — the last level's elements in their order, cut into consecutive runs of at most one cluster's worth (`max_vertices`, `max_triangles`); then each group's children in their parents' order, cut the same way and never across their parent's group; the finest triangles of each first-level group are clustered on their own, over that group's vertices alone (handing the meshlet builder the whole vertex array per group made the ancient tree's build half an hour). A group's clusters share one transition — the level's error and **the group's sphere**, enclosing every vertex it stands for and its child groups' spheres — and its children's parent transition is that same one. So the projected error rises along every path and **the cut is still one cluster on every path for any view**: what a cluster replaces is exactly its sub-tree, which the flora builder can say because it owns both the leaves and the cards. No decimation runs under the cards (a leaf cluster's own error is 0 and its parent is its card group); the DAG's groups, in clusterlod's sense, are the runs that share a parent group. `authored_levels_tests.cpp` builds a 16 × 16 field of leaf quads in three nested card levels and checks, over 144 views, thresholds and fades, that every leaf is drawn exactly once, that the fade's splits tile [0, 1) for every leaf, and that some view draws leaves near and cards far.

### A rung the picture never draws

Roadmap G274 (2026-12-16). A part may carry clusters that no picture draws and only the near field's caster cut casts: a sward's fewer, wider ribbons built for the sun's rays ([flora](flora.md), "The near sward's caster rung"). The flora build makes the part with `ClusterLodOptions::finest_only` (one level, every group terminal, nothing simplified) and `make_caster_rung` gives every cluster its own error and **a negative parent error**, minus the error of the chain's level above it (the cards'). A negative error projects to a negative length, which every threshold accepts, so `lod_selects`, the cull pass, a cascade's texel cut and the streaming cut all find the parent acceptable and never draw the cluster with no change of theirs: the cut over the rest of the mesh is the one it was, one cluster on every path. One reader is told: `validate_cluster_lod`, which a host runs on content (`content.lod`), takes a cluster `lod_caster_only` names as level 0 with 0 < own error < −parent error < the terminal error, and holds it to nothing else. `lod_caster_only` is the sign test; only the cull pass's near-field caster cut reads it (renderer, `renderer.sward.caster_error_m`), and casts the rung where the world error it accepts lies in [own, −parent). With LOD selection off every cluster of a mesh draws, the rung's too, as every level of every chain does there. The clusters count as level 0 (`ClusterMeshPart::leaf_cluster_count` includes them). `authored_levels_tests.cpp` holds the marking, its refusals, a cut that never selects one from half a metre to a kilometre (100 m among them, where a positive parent error would select it), and the validator on both sides.

### Two errors: the geometric and the coverage

A transition may also carry a **coverage error** (R91; what drawing the coarser form changes at the pixel for foliage — [flora](flora.md#the-impostor-chain) measures it), a length that projects like the geometric one and is held to its own threshold, `LodView::foliage_px` (the renderer's `renderer.lod.foliage_px`). The CPU formula (`lod_selects(lod, view, coverage)`) and the GPU's (`cluster_cull.slang`, `transition_acceptable`) are the same two comparisons and no division:

    acceptable(t) = proj(t.sphere, t.error) <= threshold_px  ||  proj(t.sphere, t.coverage) <= foliage_px
    draw c        = acceptable(c.own) && !acceptable(c.parent)
    proj(s, e)    = e / max(|s.centre - camera| - s.radius, znear) * proj_scale

A cluster carries its own and its parent transition's coverage as two half floats in one word (`pack_lod_coverage`; container **section 39**, `lod_coverage`, written only when a generator emits it and reordered with `cluster_material`), and a cluster with none reads +inf (`k_lod_no_coverage`), which projects to the terminal error and is never acceptable by it — so a mesh without coverage takes the one-threshold test **bit for bit**. Both errors rise along every path of a mesh that has them (the flora builder keeps the coverage rising level by level, and the bark's transitions all take the star's coverage, which its hand-over meets), so acceptance is monotonic and the cut stays one cluster a path. The cull test (`cull_tests.cpp`) holds the GPU's survivors to `lod_selects` with coverage cluster for cluster.

**The cross-fade's split** (`lod_fade_split`, `fade_split` in the shader; renderer.md, "The cross-fade"): with a fade f > 0 and a coverage error on the transition, ρ = min(proj_g / threshold_px, proj_c / foliage_px) and split = clamp((ρ − (1 − f)) / 2f, 0, 1); a cluster draws the pixels whose stable hash h ∈ [0, 1) has split(own) ≤ h < split(parent). Splits are monotonic along a path, so of every path exactly one cluster keeps each pixel; with f = 0 the splits are 0 or 1 by `acceptable` and the rule is the cut's. An opaque cluster of a fading mesh takes a step at ρ ≤ 1 − f instead (`step_shift`), so it stays until its masked replacement is whole: a transition from masked into opaque would open holes across the band, and no builder makes one.
**A factor per transition (R118).** `lod_selects(lod, view, coverage, own_scale, parent_scale)` multiplies both thresholds of the cluster's own transition by `own_scale` and both of its parent's by `parent_scale` (`lod_view_scaled`); the renderer's cull pass takes each from the transition's sphere's hidden share in the Hi-Z (`lod_occluded_scale`: `1 + k h`; [renderer](renderer.md#occlusion-aware-lod)). Any factor that is a function of the transition alone keeps the cut free of holes, because the two clusters that test a transition still agree; it is not always monotone up the DAG, so two levels may overlap where a parent's sphere is more hidden than its child's. Scales of 1 are the rule above bit for bit, and the two older overloads are that call.

## Distance forms

Roadmap W47 (2026-10-24). A cluster DAG answers "which clusters at this distance", but a scene's
pairs are every cluster of every instance whatever the distance, so a forest of fifteen thousand
trees of 1,000–12,000 clusters each is past the visibility id's 2^24 pairs before the first frame,
however few of them a far tree draws. A streamed world can do better because its rings bound the
camera's distance to every instance on a tile ([world](world.md#an-authored-world)): a tile in
ring *r* is at least ring *r* − 1's radius from the observer. So `extract_lod_form` cuts a mesh to
**what it can draw from a camera at least a distance away** — a mesh of its own, whose pairs are
only those clusters.

**The rule** (`LodFormCut`: an origin, the distance, the projection and the two thresholds and the
fade). A transition is *acceptable outright from the cut* when, from every camera at least that far
from the origin, it projects to at most (1 − fade) of its threshold — geometric against
`threshold_px` or coverage against `foliage_px`, as `transition_acceptable` takes either — with the
camera's worst case the distance minus the sphere's offset from the origin minus its radius, so a
crown's far spheres count for what they reach. The form keeps every cluster whose *parent*
transition is not acceptable outright: a dropped cluster's parent (or something coarser) always
draws instead from that far, so nothing it drops is ever selected. A kept cluster whose *own*
transition is acceptable outright is the form's **frontier**; its own error and own coverage become
0 and its level 0, so the form draws it from nearer too and is never empty. Errors rise and spheres
enclose along every path, so what is kept is the top of the DAG and the frontier is one cluster on
every path. Every other field of every kept cluster — both spheres, the parent error and coverage,
the cone, the vertices, the attributes, the triangles, and the 16-bit grid with its origin and
step — is the source's bit for bit.

**What holds** (`lod_forms_tests.cpp`, on authored_levels_tests.cpp's heightfield with two authored
levels and a coverage word a tenth of each error): a cut at zero is the mesh; at 20, 60, 250 and
2,000 m, with no fade and with R91's 0.1, 144 cameras round the origin at the cut's distance and
beyond, level and raised, at the cut's projection and at half of it, select **the same clusters**
from the form as from the mesh, with the same parent fade splits; nearer than the cut the form
still selects a cut; far enough only the root level is left (the authored quad); a skinned mesh and
a coverage stream of the wrong length are refused with a sentence. **What the guarantee does not
cover**: a view with a larger projection than the cut's (a taller window, a narrower field of view)
or a smaller threshold wants finer clusters than the form kept, and draws the form's frontier
instead — coarser, never a hole. The renderer builds its forms for the session's own projection
([renderer](renderer.md#authored-instances-per-tile)), so it is a window resized after the scene is
read, or a capture at another size, that sees it.

## The far form

Roadmap G198 (2026-11-13; `far_form.h`, the container's sections 44 to 48). The owner, after a
walk: "rocks need impostors at distance". A distance form keeps the top of a mesh's DAG, and a DAG
built without the loose-island rule, as every generated mesh's is, **coarsens what is connected and
seldom removes a piece**: a talus patch is a bed and a hundred loose stones and blocks, each a
closed piece that the simplifier can shrink to a few triangles and no further, so a far ring of the
forest's talus kept most of every patch's clusters (the measurement is on
[rocks](rocks.md#a-deposit-past-the-first-ring)), and every kept cluster is a pair and a share
of the mesh room whether or not it draws. The far form is the mesh as it can be drawn from far
enough that a piece of it is under a pixel: **made from the mesh alone**, for any rigid mesh — an
imported boulder and a generated talus alike — and carried in its container, so no generator is
asked what its far form is.

**The bake** (`bake_far_form`, from the finest level and the cluster-to-material map):

1. The finest level's triangles, welded by source vertex.
2. Its **pieces**: vertices joined by a triangle or standing at the same point (a seam's two
   copies), by union-find with the smaller root winning, so the pieces are a function of the
   vertices' order. Each piece's extent is its box's diagonal.
3. The mesh's centre (its box's) and radius (the farthest vertex), and `e_0 = radius / 128`
   (`k_far_form_radius_px`). Level *k* of three is held to `e_k = e_0 · 2^k`.
4. For each level: every piece whose extent is at most `e_k` is left out — a stone that small is
   under a pixel wherever the level draws, and leaving it out moves the surface by at most its
   extent — and the rest is simplified, one material at a time, by meshoptimizer's simplifier with
   the open border locked (`meshopt_SimplifyLockBorder`), so two meshes that met edge to edge — a
   patch and the next, cut by a tile — still meet. It is **permissive**, as the DAG's own
   simplification is ([What the simplifier is given, and why](#what-the-simplifier-is-given-and-why)):
   a collapse may cross a hard shading edge, a vertex two materials share is locked and one whose
   point holds two UVs is protected. Holding every attribute seam instead left a deposit's faceted
   stones — split at every edge — almost whole: the forest's tile came to 154,000 triangles, more
   than the DAG's own cut at 96 m (80,000); permissive, 61,700. Each level is simplified **from the one before
   it** (the first from the finest), so a level costs the triangles of the one before and not the
   mesh's; the errors of its steps add (`simplify_m` is their sum), and each step's target is what
   is left of `e_k` after the steps before it.
5. The vertices some level names, in the order the levels first name them, and the levels' indices
   into them.

### The far form meets its neighbour

G198's second pass (2026-11-13; `k_far_form_version` 2). The first captures of the far tiles showed
dark lines on the talus 100 to 130 m out, evenly spaced up the slope, and from 300 m the band read as
paving. The normals channel put them on the pieces' cuts, and the cause was the bake: a deposit's
piece is a **closed** mesh (its top, a buried underside and walls round it), so it has no open border
for `meshopt_SimplifyLockBorder` to hold, and its build locks the cut instead
(`AttributeSource::locked`; [rocks](rocks.md#the-coarse-forms-keep-the-patchs-border)). The first
bake did not know the locks, so each piece's far form pulled its top off the line it shares with its
neighbour its own way, the tops parted and the walls showed between them — G143's fault again, one
level down. Measured on the forest tile's 15 pieces (`deposits far: what the DAG's own distance form
keeps …`): of 59,307 points of the pieces' locked bed rectangles over the three levels, **50,932 were
no longer vertices** of the level; with the rule below, none.

**The rule: what the mesh's own DAG never moved stays where it is.** A lock is never collapsed, so
every vertex the build locked is still a vertex of the DAG's **roots**, the clusters with no coarser
version (`parent_error` is `k_lod_terminal_error`). The container does not record the locks, but the
roots do, so the bake locks every finest vertex at a point a root holds. It is measured from the mesh
alone, as the rest of the far form is: an import built with `--part-borders` has roots that hold the
borders its parts share ([part borders](#part-borders-locked-where-two-parts-meet)), and any other
locked nothing and its roots are only its coarsest form. One in many materials pays for it: no
far form of it draws less than its held borders ask, and the roots of a made-up house in thirteen
materials are 11,250 of its 44,128 triangles where they are 492 with the borders free (2026-12-28;
its cuts were measured, not its far form, and no real import was). It locks more than the builder
did — each
part's coarsest vertices — which alone cost the forest tile 15 % more triangles at level 0 (61,738 to
70,842). A neighbour's point is never moved, so two far forms meet wherever their near forms did.

**Welded by its bytes, in an order of the surface alone.** The finest level is welded by source
vertex, and the first bake then took its vertices and triangles in cluster order. A DAG built in a
load and the same DAG read back from its container lay their clusters out differently (leaves
first), and the simplifier's result follows its input's order: the imported scene's cold and warm
loads offered far forms two clusters apart ([renderer](renderer.md#what-path-1-costs-a-load)). The
bake now sorts the vertices by their bytes — position, normal and UV words — with one vertex where
every byte is the same, rotates each triangle to start at its smallest vertex with its winding kept,
and sorts the triangles by material and corners, so the far form is a function of the surface and
not of how its clusters were laid out. The weld by bytes also joins copies the source numbering kept
apart (a deposit piece's bed has them), so the simplifier sees one surface where it saw strips: with
both rules the forest tile's levels are **42,876, 35,854 and 31,358 triangles** (the first pass:
61,738, 41,488 and 35,882) with every cut point kept, and its far tile **1,430 clusters, 3.6 MiB of
the room** (2,261 and 5.7 MiB). The bake is 3.2 s against the pieces' 12.8 s of build in debug, beside
other agents' builds. **The lesson for any consumer that simplifies
a mesh again**: honour what its builder locked, and where the container does not carry it, its
DAG's roots do.

Each level records what it was held to (`error_m`), what the simplifier reported (`simplify_m`) and
the largest piece it left out (`dropped_m`); the larger of the last two is its **honest error**, at
most `error_m`. `far_form_distance` turns it into the nearest a camera may stand for the level to be
within a threshold under a projection — so a level stands in once **the mesh's radius projects under
128 pixels times its step** (a 16 m patch, radius about 11 m, from about 90 m at 1080p and the
default camera), and a consumer that knows its own projection says where, instead of trusting a
constant. Why 128: a ring past the first of a streamed world (a 64 m tile at 1.5 tiles) starts
96 m out, and the forest's deposit pieces are 8 to 16 m across.

**Which meshes get one** (`far_form_applies`): a rigid mesh with finest triangles — no skin, no
morph channels, no motion contract (it sways, and its far form would not), no impostor chain (a tree
has a far form of its own, [flora](flora.md#the-impostor-chain)). Measured from the data, never
asked. A container that carries none is baked from its finest level by whoever wants it, **the
same bytes**: the bake reads nothing the container does not hold.

**Baked on first offer, not by every build.** Measured on one forest-density deposit tile (15
pieces, msvc-debug, 2026-11-13): the bake is 1.86 s against the pieces' 8.82 s of build, 21 %, and
adds 11 % to their containers' bytes (29.9 to 33.2 MB). That is too much to put on every rigid
mesh's content build for the meshes a scene places far, so no build bakes it: the far tile bakes
what its members carry none of and keeps **its own** result in the derived-data cache
([renderer](renderer.md#the-far-tile)), and the load bakes what it offers the rings' rule. A scene
that places nothing far pays nothing, and no cache version moved: every entry is the bytes it was.
Sections 44 to 48 are the format a container carries the far form in when a tool writes one
(`ensure_far_form`; path 1's cached levels, [renderer](renderer.md#what-path-1-costs-a-load), are the
one writer so far). 43 is another row's (A43's perches), handed over first; this row moved its five
kinds up one.

**The record.** 44 is one `FarFormHeader` (48 bytes: the version, the level count, the finest
triangles, the pieces, the centre, the radius, the 128), 45 one `FarFormLevel` a level (32), 46 one
`FarFormPart` a (level, material) (16: a run of 48 and the container's material), 47 the shared
`FarFormVertex` (20: a position and the two GPU attribute words as the mesh carries them), 48 the
`u32` indices. All five are written only when the far form is not empty, and all five are resident.
The size table pins the four records.

**Determinism.** meshoptimizer's simplifier (the DAG's own; contraction off tree-wide), integer
union-find and sorts on integer keys, one thread: the same bytes from every toolchain and any thread
count (`far_form_tests.cpp` pins the fixture's hash, `deposits_far_tests.cpp` the forest tile's 15
far forms'). The fixture's first pin was taken over a relief made with `std::sin` and `std::cos`, and
Clang's container did not reproduce it: the C library's last bit differs between MSVC's and glibc's,
so the fixture's positions moved, not the bake. The relief is now two parabolas a period, arithmetic
alone (`wave` in the test). The deposit tile's pins (rocks' and the world's) stand on a massif
written with `std::sin` and `std::cos` too and did reproduce on Clang; if a toolchain ever does not,
that massif is the first suspect, not the bake.

**What it is not.** Not an impostor: a baked card or a star of planes stands in for foliage, where a
pixel is coverage and colour, and a camera-facing quad has no shader here
([renderer](renderer.md#impostors-are-masked-clusters)); a rock is opaque and seen from above on a
slope, where a star of planes reads as crossed cards and casts their shadow, and every piece of a
talus is a different mesh, so a per-mesh atlas would not be shared. A far form keeps the near
form's own triangles, materials and UVs, so it casts what the near form casts within its error and
shades with the same textures, and the hand-over moves no colour. Its consumer merges many of them
into one mesh per tile ([renderer](renderer.md#the-far-tile)).

## UV-degenerate triangles: the repair

**What it repairs.** E10 ([experiment](../experiments/e10-generated-props.md)) found that the commonest atlas failure on generated props is not fragmentation but a single island of **no area** in an otherwise sound atlas: eight of twenty Meshy props, all four of Tripo's island failures, and both TRELLIS.2 samples failed the harness's one-texel check on one to a few triangles, in atlases whose median island was hundreds to tens of thousands of texels. Nothing about such an island needs a texture pipeline. It covers less than a texel, so nothing in it can be sampled as itself at any mip, and no seam-respecting simplification can coarsen it; folding it into the island beside it loses nothing and needs no repack and no rebake. `geometry::repair_uv_degenerate_triangles` (`uv_repair.h`) does that, and both builders run it through `assets::repair_uv_degenerate_triangles` **after the load and before the weld** — `engine-content build` and the renderer's glTF path behind `engine-view --mesh`, which share cache entries and must build the same bytes.

**The rule.**

1. A triangle is **UV-degenerate** when the **atlas island** it belongs to covers less than `k_uv_degenerate_texels` — **one texel of a 4,096 atlas** — with the area measured on the UVs **as the container stores them** (`stored_uv_area_texels`: each UV rounded to a half float first). One texel is the line under which an island cannot be sampled as itself, and it is the E10 harness's island check.
2. A UV-degenerate triangle that is also **thinner than one step of the mesh's 16-bit position grid** (its height over its longest edge; the same grid `quantize_positions` will put the mesh on, and the same test the cone refit uses to ignore a triangle) is **dropped**: it covers no pixel at any zoom the grid resolves. A run's last triangle is never dropped.
3. Every other UV-degenerate triangle is **refolded** into the island it borders: each corner takes the UV — and the **normal** — that the island has at the corner's position, and a corner the island does not reach takes the point of the shared edge nearest to it (the triangle's UV collapses onto that edge). The island chosen is the one reaching most of the triangle's corners, then the larger, then the lower id; a corner an earlier fold already gave to an island decides it, because a second island would make the triangle's UVs span the atlas. An island of several triangles folds in **from its border**, one ring per sweep, the best-supported triangles first.
4. A triangle with no sound island beside it (a floating part), or whose corners already belong to two islands, is left alone and counted as **unrepaired**.

Only runs whose material names an image are looked at (UVs nothing samples are nobody's business), a neighbour is only looked for inside the same run (two primitives are two materials and two atlases), and a run whose islands *by index* are all at least a texel is skipped after one pass over its triangles — index islands are never larger than atlas islands, so that test cannot miss one — which is every run of a clean mesh.

**Why the island and not the triangle, measured.** The first reading of E10 was "a triangle whose three UVs coincide", and the first rule written was a per-triangle floor on UV area (1e-5 texels). On the twenty Meshy sources it caught **nothing**: exactly one of their 29 million triangles has zero UV area in the file, inside a sound island, while twelve of them had an island of zero texels in the container. The zeros were the container's: UVs are stored as half floats (`VertexAttributes`), whose step between 0.5 and 1 is **two texels** of a 4,096 atlas (one texel between 0.25 and 0.5), so an island under a texel stores as a point — or, off the half grid, as two texels (the test pins both). And a per-triangle threshold high enough to catch those islands would flag millions of legitimate triangles of a dense mesh: the 7.5-million-triangle barrel cactus has 4.7 million triangles under a texel of UV area, every one of them inside a sound island. The defect is a property of the island.

**Why atlas points, before the weld, and why the normal travels.** Islands and neighbours are decided on **atlas vertices**: a position and a UV together, which is what the weld and the LOD builder's `uv_seams` rule key a seam on. So the answer is the same whether the source was indexed or not, and the repair decides no merge itself: a refolded corner comes out bit-identical to the island's vertex in position, UV and normal, and the one weld that follows merges the two (whenever the skin binding — the one weld key the repair does not touch — agrees too). The normal has to travel because the corner is meant to *become* the island's vertex. Meshy's triangle remesh splits its normals along **every** chart border it cuts — on E10's pass-2 tin cup all 22,862 seam pairs differ in normal as well as UV, against none of pass 1's 12,339 — and a corner that took only the UV there stayed an island of its own by index: in the first build of this repair, 14 of pass 2's 20 props kept a zero-texel island after hundreds of successful folds each. The triangle is sub-texel; taking the island's normal at a point it shares with the island keeps the shading continuous and costs nothing visible.

**The measurement had the same blind spot, and was fixed with it.** `engine-content stats` counted islands over welded vertex indices, and the weld keys on the normal, so a hard edge *inside* a UV island split it by index into "islands" that sampling and the LOD builder never see (with `normal_seams` off, a normal crease is not even a simplification barrier). It now joins source vertices that share a position and a stored UV before the union-find, so it counts **atlas islands**. On a mesh whose seams all share normals — every pass-1 Meshy prop — nothing moves; where a generator splits normals inside islands it does: Tripo's basalt slab from 832 islands to 66, its tin cup from 180 to 96, Meshy's remeshed signpost from 2,221 to 718 (median island 95 to 7,767 texels). The test is a card folded along a crease with one UV island across it: two pieces by index, one island.

**What it did on real content** (`engine-content build` then `stats`, `msvc-release`; counts, so the shared machine does not move them):

| set | assets | repaired | islands folded | triangles | dropped | unrepaired | island check before → after |
|---|---|---|---|---|---|---|---|
| Meshy pass 1 (no remesh) | 20 | 12 | 789 | 10,856 | 6 | 83 | 8 → **20** of 20 |
| Meshy pass 2 (remeshed) | 20 | 19 | 16,040 | 18,134 | 5 | 46 | 1 → **19** of 20 |
| Tripo (owner, same budgets) | 20 | 4 | 7 | 10 | 0 | 0 | 16 → **20** of 20 |
| TRELLIS.2 samples | 2 | 2 | 81 | 155 | 0 | 0 | 0 → **2** of 2 |

The pass-1 folds include the four atlases E10 called *fragmented* (the barrel cactus alone folds 621 islands, 10,069 triangles), so the repair lifts them over the line too — which says the check is a floor and not a quality measure: a fragmented atlas that clears it is still fragmented (median island 191 texels), and E10 reports it as such. The one remaining failure is the remeshed tin cup, whose last sub-texel island is among its five unrepaired triangles.

**What it changes, and what it does not.** A folded island's texture becomes its neighbour's at the shared edge — for something under a texel, the only texture it could ever show. The picture at the finest LOD moves only where such an island was (the E10 harness re-measures FLIP after the repair). An island's area is measured on stored UVs but atlas vertices are keyed on the float UVs, so an island the repair counts as sub-texel can already be joined to a neighbour in `stats` when two float UVs round to one half: such triangles are counted as unrepaired and pass anyway. It is not a fragmentation repair, and it does not look at islands of a texel or more however many there are.

**The cache.** A source with a sub-texel island builds different vertex and index streams, so `k_cluster_cache_version` went to **10**; a source with none builds the same bytes and moves to a new cache path. (It went to 11 for the builders' morph weld under "Morph channels", to 12 for the canonical vertex ids, and is 13 now, for [the same bytes from every toolchain](#the-same-bytes-from-every-toolchain).)

**Testing.** `uv_repair_tests.cpp` (`tools/dev.ps1 test -Filter geometry`) over a flat grid whose UVs are its positions, so the right answer at every position is the position itself: stored areas zero a third-of-a-texel triangle on the half grid and inflate one off it, and a tiny triangle *inside* the island moves nothing, byte for byte; a one-triangle island whose UVs coincide and whose normal is tilted takes the grid's UVs and normal at all three corners and the weld then merges it into the grid; a third-of-a-texel island folds the same way and a five-texel one is left alone; a triangle hanging off the border takes the edge's UVs at two corners and the projection onto that edge at the third; a four-triangle fan around a new centre vertex folds from its border, the centre put on the first triangle's edge; a sliver thinner than the grid is dropped and the next run moves down three indices; an isolated island is counted unrepaired, an untextured run and a UV fold inside a sound island are left alone, and malformed input is refused with the mesh unchanged. `domain/assets/tests/uv_repair_tests.cpp` checks the adapter: only the textured primitive is repaired, ranges follow a dropped triangle, and primitives listed out of index order get their own ranges back. `apps/engine_content/tests/content_tests.cpp` builds a cube with one face's UVs on a point and checks the `repairs` row, the `repair:` line, the empty array of a clean cube, and `build-all`'s row; and the folded card for the island count.

## Zero-area triangles: the repair

**What it repairs.** E10's quad ("smart mesh") pass over Tripo ([experiment](../experiments/e10-generated-props.md#quad-smart-mesh-exports)) had seven of ten exports refused at import with `geometry.degenerate_triangle`, each on a triangle whose three distinct corner indices sit on one line or at one point, in a mesh of about ten thousand sound triangles — what a quad remesher leaves when it splits a quad through a corner lying on the opposite edge. Such a triangle covers no pixel at any zoom, has no normal, no UV area and no part in any LOD level or cone, so refusing the asset for it made a mechanical fault a person's job. `geometry::repair_zero_area_triangles` (`zero_area_repair.h`) drops it, and both builders run it through `assets::repair_zero_area_triangles` **after the load and validation and before the UV repair** — `engine-content build` and the renderer's glTF path behind `engine-view --mesh`, which share cache entries and must build the same bytes. It is the sibling of the UV repair above: the same placement, the same shape (a geometry function over runs of the index buffer, an adapter over `MeshData` that rewrites the primitives' ranges, a report the build prints as a `repair:` line and a `repairs` row), and, like it, no off switch: a fault fixed the same way every time is not an option.

**The rule.**

1. A triangle is **zero-area** when its three corner indices differ and `cross(p1 − p0, p2 − p0)` is **exactly** the zero vector in f32 (`spans_zero_area`). That is the importer's own test, operation for operation, so the repair covers exactly the class the validation used to refuse for area, and **nothing the importer accepted moves a byte**. The report counts the triangles found, split into **collinear** (three distinct positions on one line) and **coincident** (two or three corners at one position under distinct indices).
2. It is **dropped** from the index buffer. Vertices are never touched — every per-vertex stream keeps its length and values — and a vertex only a dropped triangle used is left for the weld to drop. Runs keep their order and move down.
3. A run's **last** triangle is never dropped, so a primitive is never emptied; it is counted as **unrepaired**, and `engine-content build` refuses a primitive that has no area left at all with `geometry.degenerate_triangle`.
4. A triangle that **repeats an index** is not this repair's: it is an indexing fault, not geometry. It is counted (`repeated`) and left; `engine-content build` still refuses it with `geometry.degenerate_triangle`, naming the triangle as the source numbers it, and the diagnostic now says that the zero-area repair ran first and how many triangles it found and removed — so whoever reads it knows this one is a different fault.

Every primitive is a run, textured or not (a triangle with no area is nobody's geometry), and a clean mesh costs one pass over its triangles and no copy.

**Why exact zero, and not an area threshold.** There were two candidates: zero in the source floats, or an area under a fraction of the bounds squared. A relative floor would reach triangles that import, build and draw today — every sliver of a dense mesh under it — and change the bytes of every mesh that has one, for no failure it fixes: the cone refit already ignores a triangle thinner than a grid step, and the rasterizers draw from the grid anyway. Exact zero is the class that was failing, and nothing else. It is also a subset of the UV repair's own drop line (a triangle thinner than one step of the 16-bit grid), so anything this repair drops, that one would have dropped had its island been sub-texel: the two read as one rule family, the precedent G17 set by measuring on what the container stores rather than inventing a tolerance. And it is deterministic on every toolchain: with floating-point contraction off tree-wide ([ADR-0035](../adr/0035-no-floating-point-contraction.md)) each product rounds on its own, so `x·y − x·y` is exactly zero for coincident corners and the collinear case depends on nothing the compiler chooses.

**The diagnostic it replaced.** `geometry.degenerate_triangle` used to say "indices a b c span no area" for the first such triangle and stop. It now names only what the repair does not cover (a repeated index, a primitive with no area), and the repair itself reports as **`geometry.zero_area`**: a `repair:` line on stderr — `repair: geometry.zero_area: <source>: N triangles whose three distinct corners span no area (C collinear, K with coincident corners): D dropped, U unrepaired` — and a `repairs` row (`rule`, `triangles`, `collinear`, `coincident`, `dropped`, `unrepaired`), ahead of the UV repair's row because it runs first. Neither counts as a warning, and `--strict` refuses neither. `engine-view --mesh` logs `zero-area repair` at info.

**The cache.** `engine-content build` refused such a source, so it had no container at 15; the renderer's glTF path drew it, and an entry it built keeps the triangle, so `k_cluster_cache_version` went to **16** (a source with none builds the same bytes and moves to a new cache path). No pinned fixture holds a zero-area triangle: `determinism_tests.cpp` in `domain/geometry` is unchanged, and engine-content's moved only row 15, the identity section that carries the version.

**What it did on real content** — the ten Tripo smart-mesh exports of 2026-10-09 ([E10](../experiments/e10-generated-props.md#quad-smart-mesh-exports)): see the experiment for the per-asset counts and what the seven that now import measured.

**Testing.** `zero_area_repair_tests.cpp` (`-Filter geometry`): the test is the importer's (coincident corners in each of the three places, an exactly representable collinear triple, a sliver of 1e-6 that is not zero, −0 against +0); two runs holding a collinear and a coincident triangle among sound ones — the counts, the survivors' indices in order, each run's new range, every position untouched, and a second pass that finds nothing; a run of nothing but zero-area triangles keeping its last (unrepaired) beside a run whose repeated-index triangle is left where it was; indices outside every run carried over, and a clean mesh keeping its very buffer; malformed input refused with the mesh unchanged. `domain/assets/tests/zero_area_repair_tests.cpp`: the adapter repairs a textured and an untextured primitive alike, each keeps its material and gets its own range back (listed out of index order too), every per-vertex stream keeps its length and values, and the weld then drops the four orphaned vertices. `apps/engine_content/tests/content_tests.cpp`: a cube with one face's second triangle collinear and another's coincident builds with 10 triangles, a `geometry.zero_area` row and its `repair:` line, and the same row on `build-all`'s entry; a cube with a repeated index is refused as `geometry.degenerate_triangle` naming the source's primitive, triangle and indices, with the sentence saying what the repair found and removed; and a cube whose one-face primitive is flat is refused naming that primitive, the repair having kept one of its two triangles rather than empty it. `tools/e10-harness.Tests.ps1`: the report's "repaired (zero-area / UV)" column.

## Fragmented atlases: the content build's own

The seam rule ("What the simplifier is given, and why") makes a source's atlas decide how far its LOD can collapse, and the UV repair (above) deliberately does nothing about fragmentation. E10 found that the generators that fragment — Meshy's triangle remesh and TRELLIS.2, with 60–70% of their vertices on a seam — are the ones whose coarse cut stays at or near the finest ([experiment](../experiments/e10-generated-props.md)). The fix is in texture space and lives in its own module, `domain/atlas` ([atlas](atlas.md)), which `engine-content build --atlas repack` runs **between the UV repair and the weld**: it re-charts each textured material itself (charts cut by xatlas on a simplified proxy of the surface and parameterized per piece by least-squares conformal maps on the real triangles), packs one atlas per material, and rebakes every texture into it — colour in linear light, data as stored, and a tangent-space normal map **converted** through object space into the new triangles' tangent frames, since the frame the resolve builds (`material.slang`'s `tangent_frame`) follows the UVs. What this module is handed afterwards is an ordinary imported mesh with fewer and larger islands: the weld merges what the new atlas made one point, the seam rule protects the new borders as it protected the old ones, and nothing in the builder changed.

Two things that module does are for this one's sake. The new UVs are rounded to half floats before anything is baked against them, because `VertexAttributes` stores them that way. And no piece of a new chart is left under one texel of a 4,096 atlas unless it is a floating speck of geometry, so the new atlas meets the island rule the UV repair holds a source to (atlas.md rule 8). What the step measured on E10's sets, and which meshes it declines because their charts would fold, are in [atlas](atlas.md#what-it-measured) and [the experiment](../experiments/e10-generated-props.md#repack-the-pipelines-own-atlas). `--atlas keep` is the default and changes no build key, so `k_cluster_cache_version` did not move for it.

## The shredded atlas

`stress_mesh.h` builds the fixture "What the simplifier is given, and why" is measured on, and it is **engine code rather than a test helper** for one reason: the same generator has to be reachable from this module's unit tests, from the renderer's procedural scene, and from the versioned scene corpus CI runs, which cannot share a `tests/support` header. It also has to exist at all, because the model that exposed the defect is the project owner's and may not be committed.

`build_shredded_atlas_torus` is a torus — no poles, every quad the same size, and a parametrization periodic in both directions, so the wrap is itself a seam for free — cut into islands of `island_side × island_side` quads. Each island gets its own copy of its `(side+1)²` vertices, computed from the *global* parameter so that the two sides of an island edge land on bit-identical positions and normals and differ only in UV, which is what a well-behaved exporter writes and what the weld keys on. The islands are shuffled into the slots of a square atlas with a seeded Fisher-Yates, deliberately rather than laid out in order: neighbouring islands in neighbouring slots would make a cross-island collapse land somewhere that still looks almost right. `island_side = 1` makes every quad its own island, which no simplifier can do anything with at all; `4` leaves an island's interior weldable and only its border a seam, which is what a real fragmented atlas looks like.

`build_atlas_probe_texture` is the other half: one saturated hue per atlas slot, with a gentle gradient inside the slot so that an error small enough to stay in its island still reads as a shade. A UV a collapse dragged into another island therefore reads a completely different colour, which is what makes a picture comparison measure this defect and not the shading.

Both are deterministic functions of their options — no hashing order, no thread order, no `<random>` distribution (whose results are not specified to agree between standard libraries), so the fixture is the same mesh on every machine.

**The morph fixture lives beside it**, for the same reason and with the same rule. `build_morph_sphere` is a UV sphere with Gaussian channels along its normal, and one generator gives the two shapes the deform chain has to be right on: a **face-like rig** (several channels at a small `falloff`, each touching a few percent of the vertices, which is what the sparse layout is designed for and the case where most clusters are touched by nothing) and a **morphing sphere** (one channel wide enough to reach every vertex, which is where reconstructing a normal from the deformed positions and interpolating a delta normal disagree most, because the curvature changes everywhere). Its normal deltas are the analytic normal of the displaced surface minus the rest one, so a test comparing delta normals against the truth *has* a truth rather than comparing the code with itself. `split_seam` makes the wrap column's deltas differ from column 0's, which is the authored discontinuity the weld key and `morph_seams` exist for; the wrap column is computed at **u = 0** rather than at u = 1 so its position is bit-identical to its twin's, because `cos(2 pi)` in single precision is not `cos(0)` and two positions differing in the last bit are two positions to every weld in the tree — which would make the fixture's seam a position seam instead of the pure attribute seam it is meant to be. `morph_fixture_position`/`_normal` are the float answer at a set of weights, so the stored stream is measured against the source rather than against another copy of the same arithmetic.

## Pages and streaming

`cluster_pages.h` is [04 §4.3](../plan/04-renderer.md#43-geometry) step 3 and [§4.9](../plan/04-renderer.md#49-streaming-and-residency) on the CPU: the clusters of one mesh laid out in fixed-size **pages** so a viewer can hold part of a mesh and still draw all of it, plus the selection rule and the residency model that go with pages. The GPU half — the cull pass writing requested pages to a feedback buffer, a GPU-side residency manager, the actual I/O — is not here yet.

**The layout rule.** `build_cluster_pages(mesh, options, out, error, source_of_cluster)` **renumbers** the mesh so that a page is a contiguous range of clusters, and it orders the pages so that a viewer holding the first *n* has a complete, if coarse, picture of the whole mesh rather than a detailed picture of a sixth of it. The order is:

1. every group with **no coarser version** — the root, and every group the simplifier got stuck on or simplified to nothing (`parent_error == k_lod_terminal_error`) — coarsest level first;
2. everything else, coarsest level first;
3. by group index within a level, which is there only to make the result a function of the input.

The first block is the mesh's **minimum resident set**: nothing can stand in for it, so those are the pages the residency manager pins, and a viewer that has them can draw the mesh. Splitting it out is not an optimization but a correctness fix: a DAG has one root per part that simplified all the way down *plus one per stuck group*, those extra roots sit at middling levels, and with a plain level ordering they land in the middle of the page array — so "the first *n* pages are a picture" was false for every mesh with a patch the simplifier could not merge, and pinning one of them stranded every page above it (the FlightHelmet could not be brought under a 25% budget at all, because its pinned mid-array page held six ancestors hostage). It does not disturb the property everything else rests on — a cluster's children are always later in the array — because a group that produced parents was necessarily simplified, so a cluster's children are never a terminal group.

Within a level the clusters are packed **group by group** — a group being the siblings a LOD cut refines into together, which share one parent error and therefore enter and leave a cut as one — so a camera move touches as few pages as it can. A group is split across pages only when it does not fit in a page at all; the page grows instead and is flagged `k_page_oversized`, because splitting a group would turn one page request into two for every cut that crosses it. Bytes are counted over exactly what the GPU streams for a cluster: `ClusterDesc` + `ClusterLodDesc` (96 bytes), six bytes of quantized position and eight of attributes per vertex, and four bytes per packed triangle — about 1.5 KB for a full 64-vertex, 124-triangle cluster, so a 128 KB page holds roughly 88 of them. The float `vertices` are not in the count and not in a page: only the acceleration-structure builders read those.

**Finding a cluster's children.** The format does not store clusterlod's `refined` index, so the only way back from a cluster to the group it refines into is the bound: every member of group *g* carries *g*'s simplified bound as `parent`/`parent_error`, and every cluster produced by simplifying *g* carries the same bits as `own`/`own_error`, so a sorted table of group bounds matches them exactly. The catch, and it is worth knowing before it costs an afternoon: when a simplification step costs **no error at all** — a flat panel, a piece of glass — clusterlod carries the group's bound and error through to the next level unchanged, so the bound alone is ambiguous between a group and the one above it. The key is therefore the level *and* the bound: a cluster at level L is always produced from a group at level L − 1, because each round of the builder partitions only the clusters the round before it made. Without the level in the key the FlightHelmet matched a cluster at level 2 against a 518-cluster range spanning three levels, and `validate_cluster_pages` caught it as "children that are not after it".

Renumbering means the permutation has to reach everything that names a cluster, and it does: the cluster and LOD descriptors, the vertex, attribute, quantized-position and triangle streams (reordered so a page's ranges are contiguous there too, with the offsets rewritten), and the group indices, which are renumbered into page order as well. A caller with per-cluster arrays of its own — a material per cluster, `part_of_cluster` from `merge_cluster_lod` — asks for `source_of_cluster` and runs `permute_cluster_array` over them. The layout is a function of the input alone (counting sorts and one total order over group bounds, no hash iteration and no thread order), so two builds of one mesh give the same bytes. The builder takes **one mesh's DAG**, before `merge_cluster_meshes` joins several into a scene: the renumbering is over the whole cluster array, and running it on a merged scene would break the per-mesh contiguity `ClusterMeshPart` promises.

One consequence is worth knowing before it surprises someone: a paged mesh no longer has its **level-0 clusters first**. They are last, because they are the finest. The clusters of a level are still contiguous, so a direct draw of the leaves is still one range — it just no longer starts at zero, which is why `engine-view --no-cull` (whose direct draw is `vkCmdDrawMeshTasksEXT(leaf_count)` over clusters 0..n) turns culling back on for a paged mesh rather than drawing the wrong end of the array. Nothing else cares: the cull pass tests every cluster on its own.

**The drawing rule.** `select_lod_streaming` is `select_lod` with pages that may be missing:

> draw c ⟺ c's group is resident **and** its projected parent error is over the threshold **and** (its projected own error is at or under the threshold **or** the pages holding its children are not all resident).

The last clause is the fallback: a cluster that wanted to refine and could not is drawn instead of the finer clusters it would have been replaced by, and it appends the pages it is missing to `page_requests` (sorted and free of repeats, so coarse first, which is also priority order because a coarser page completes more of the picture). With everything resident the rule is `select_lod` exactly, cluster for cluster and in the same order; the test asserts that at four distances.

**Why it is safe, and the invariant that makes it so.** Both residency tests are over a whole **group**, not over the cluster: the parent that would be drawn instead takes the same decision over the same group as the children that would replace it, so the two can never disagree and no surface is drawn twice at a page boundary. That alone is not enough, and finding out why cost an afternoon: the per-cluster test cannot see a *grandparent* that is missing. Evict a page in the middle of the DAG and its clusters stop drawing, their parents draw in their place — and the clusters two levels down go on drawing the same surface underneath them, because from where they stand everything they can test is resident. The fix is an invariant on residency rather than another term in the rule: **a page is resident only while the pages holding its clusters' parents are.** Requests keep one end of it, since a request only ever comes from a cluster that is being drawn and therefore from a resident parent; eviction keeps the other, by only ever taking a page that no resident page names as a child. The coarse-to-fine order is what makes that check cheap — a cluster's children are always in a later page, so "nothing under it is resident" is a scan of one short list. With the invariant, `descend(group) = resident(group) and error(group) > threshold` is monotone along every path of the DAG, exactly one cluster per path is drawn, and the cut is crack-free by the same argument the resident case rests on.

**The residency model.** `PageResidencyManager` is the CPU reference of [§4.9](../plan/04-renderer.md#49-streaming-and-residency) for one mesh: a budget in bytes, a request queue (`request`/`admit`, deduplicated, served in request order, which is ancestor-before-child because of where requests come from), `touch` to mark a page used this frame, and `evict_to_budget`. Eviction is least-recently-used by frame, ties broken by page index so a run is reproducible, restricted to the pages that may go at all: not a `k_page_root` page, and not a page with a resident child. `k_page_root` marks a page holding a group with **no coarser version**, which the layout keeps at the front; those pages are resident from `reset` and never evicted, because evicting one would leave a hole no fallback can fill. **A budget below them is not honoured** — Suzanne's whole mesh is one root page, so a 25% budget holds 111 KB anyway — and that is the right answer: the alternative is a mesh that cannot be drawn. Together the two restrictions make eviction peel the DAG from the fine end inward, which is also what one wants: the fine pages are the bulk of the bytes and the first thing a camera pulling back stops needing. **And not a held page** (R520): whoever reads a page's bytes from somewhere slower than memory calls `hold(page, true)` when the read begins and `hold(page, false)` when it ends, however it ends, because a page being read is drawn by nothing and would otherwise be the first to go, before its bytes had landed. `touch` in its place is not enough, since a tie goes to the lowest page index. The resident bytes may then stand over the budget by the held pages and the parents they keep; the bound is the caller's, by how many it reads at once ([renderer](renderer.md#geometry-streaming-the-gpu-half-of-pages-and-residency)). The scan-per-eviction is `O(pages)`; the GPU manager will keep a heap, but the model is called once a frame over hundreds of pages and the clarity is worth more here.

**What it costs on the sample meshes** (`engine-content stats`, 128 KB pages, a camera flying from 50 mesh radii to 0.5 in 32 steps at 1080p and one pixel of error, under a budget of a quarter of the page bytes). The **FlightHelmet** (2,348 clusters, 10 levels, 170 groups) fills 25 pages at 91% and 2.85 MB of page bytes; one page is pinned. The whole outer half of the fly-in — from 50 radii down to about 10 — draws out of **that one page**: 7 to 38 clusters and 319 to 2,618 triangles, nothing requested. The last six steps are where streaming happens: 2 pages at 8.5 radii, 5 at 5.3, 7 at 3.7, 11 at 2.1, and 17 at half a radius for the full 960-cluster, 80,422-triangle cut. Under the 747 KB budget the viewer holds 6 pages (687 KB), draws 281 of those 960 clusters at the closest step, and has 8 pages outstanding — the honest picture of a budget a third of the working set: it lags rather than cracks. **Suzanne** (88 clusters, 7 levels) is 113,528 bytes, one page, no children, nothing to stream: the sweep requests nothing at any distance and the cut runs from 3 clusters and 245 triangles at 50 radii to all 42 leaves and 3,936 triangles from 3.7 radii in.

**A scene of paged meshes.** `merge_paged_cluster_meshes` is what `merge_cluster_meshes` is for geometry, for page tables: it joins meshes that have each been laid out in pages into one scene's buffers **and** one scene's page table, and `parts_out[m].first_page`/`page_count` name mesh *m*'s run of it. Concatenation is all it is — cluster, vertex and triangle ranges shifted by the merged bases, child-page entries and `page_of_cluster` by the pages before this mesh, `children` by the clusters before it — but two things about it are not obvious and cost a debugging session each if they are got wrong.

The first is **order**. `merge_cluster_meshes` reorders each mesh's clusters so its level-0 clusters come first, which is the scene convention that makes a direct draw of the leaves one range. A paged mesh is ordered the other way round — coarse first, leaves last, because that is what makes a page a contiguous run of clusters — so pulling its leaves to the front would leave every one of its pages naming clusters that are no longer beside each other, and the page table would describe a mesh that no longer exists. The merge therefore takes a `ClusterOrder`, and the paged merge passes `keep`. `ClusterMeshPart` gained `first_leaf_cluster` to say where the leaves actually are: zero for a mesh merged the default way, `cluster_count - leaf_cluster_count` for a paged one, so a caller that wants the leaves has one rule for both instead of a convention that is true half the time.

The second is **what gets pinned**. The residency manager pins every page flagged `k_page_root` — a page holding a group nothing coarser can replace — and *not* page 0, which happens to be such a page in a single mesh and is the wrong rule for a scene. Each mesh contributes at least one root page, and its root pages are the front of *its* run, not of the array; a scene that pinned page 0 alone would hold mesh 0's coarsest page and be unable to draw mesh 1 at all. The flag is on the page, so the manager needs no special case, but `validate_cluster_pages` does: the two invariants that are about a *mesh* rather than about the array — the pinned pages being a prefix, and levels never rising from one page to the next — are checked per mesh by the overload that takes the `ClusterMeshPart` array, because mesh 1's coarsest page necessarily follows mesh 0's finest. Everything else (the pages tiling the clusters, the vertices and the triangles; the byte target; children finer and later; child-page runs ascending and unique) holds over the whole scene unchanged, and nothing links two meshes, so a page's children are always in the mesh the page belongs to. `select_lod_streaming` and the manager need no scene-specific code at all: groups are renumbered per mesh by the merge, so a group is still one run of clusters, and the cut of a scene is exactly the union of its meshes' cuts with the cluster and page indices shifted — which is what the test asserts, at three distances and with everything resident, with the pinned pages alone, and with one leaf page of the second mesh missing. Every mesh must have been laid out with the same `page_bytes_target`, because the merged table carries one and two targets in one scene would make every fill ratio and every oversized flag mean something different from page to page.

**Request priority.** [§4.9](../plan/04-renderer.md#49-streaming-and-residency) asks for priority = f(screen contribution, distance to observer, time since request) with a starvation guard for the current view. `PageResidencyManager::request` takes a `PageRequest` — a page, the projected diameter in pixels of the requesting cluster's bounding sphere (`screen_pixels`, which is `projected_error`'s projection applied to the sphere's own size rather than to an error, so the two are in the same units and the same view), and the distance from the observer to the near side of that sphere — and the queue is served most urgent first, in this order:

1. a request that has waited more than `starvation_frames()` frames, oldest first;
2. the largest screen contribution;
3. the smallest distance to the observer;
4. the smallest page index.

Rules 2 and 3 are what the page is worth *now*: screen size is the term that decides, and distance settles the one thing screen size cannot, which is that a small near cluster and a large far one project to the same size and the near one is the one an observer moving at all will still want next frame. Rule 4 makes the order total, so a run is reproducible — and it also means a queue of requests that carry no view (`request(u32)`, whose priority is "nothing known") is served in page order, which is coarse first, which is exactly what the manager did before priorities existed. `select_lod_streaming` has an overload that fills the priorities in from the cluster that made each request, keeping the best of them for a page several clusters ask for, because the page is worth what the cluster that would show most of it says it is.

Rule 1, the guard, is a **step rather than a slope**, and that is the decision worth recording. A smooth "time since request" term reads well in a formula and is unimplementable behind a heap: it changes every queued page's key every frame, so the ordering the heap was built under is stale the moment the frame advances, and re-keying the whole queue every frame costs more than the queue is worth. A step costs one drain of a FIFO that is already in request order. It is also the honest statement of the requirement — not "old requests count for a little more" but "nothing waits longer than N frames", which is what a viewer parked in front of a small distant detail needs. The default N is 16, about a quarter of a second at 60 Hz: long enough that the guard does not fight the screen order under any normal load, short enough that nothing a viewer is looking at stays missing for longer than a glance. The requests themselves do not age: a page's score is what the clusters that asked for it said, kept at the best of them, so a re-request may only ever move a page up the queue and never down.

The queue is an indexed binary max-heap — `heap_` of page indices, `heap_at_` giving every queued page its slot — so a re-request with a better priority and the guard's promotion are one sift of one entry instead of a rebuild, and `admit` is a pop. Every array is sized once in `reset` and the heap keeps its capacity across a drain, so requesting and admitting in a steady state allocates nothing. The eviction side is still the linear scan it was: it runs once a frame over hundreds of pages, and unlike the request queue it has no key that a caller can improve.

**The container read by range, which is what makes a page's payload come off disk.** `read_cluster_file` answers "give me this mesh" and costs the whole file in host memory — which is why a streamed scene's pages came out of a `SceneData` rather than out of the file, and why streaming saved device memory and not host memory ([renderer](renderer.md#geometry-streaming-the-gpu-half-of-pages-and-residency)). `ClusterFileReader` is the other half of the question. `open` reads the header and the section table (a few hundred bytes, two ranged reads) and, when a caller asks for it, the **resident** sections: the cluster and LOD descriptors, the level counts, the scalars and the 16-bit grid, the page table, the material map, the materials, the image paths, records and bytes, the source path and the source identity. `mesh.vertices`, `mesh.quantized`, `mesh.attributes`, `mesh.triangles`, `mesh.vertex_source` and `mesh.skin` come back **empty** however long they are in the file, and `range(kind, element_size, first, count, ...)` says where any run of any section is, for `io::FileHandle::read_at` ([io](io.md#ranged-reads-a-file-open-addressed-by-offset)).

What makes that work at all is the layout rule above: `build_cluster_pages` reordered the vertex, attribute, quantized and triangle streams so that **a page's slice of each is one contiguous run**, so a page's payload is three or four ranged reads of one file rather than a gather. The test is the statement: for every page of the fixture, the four ranges are read off disk and compared byte for byte against what a full read holds at the same indices.

Two decisions in it are worth recording. The resident decode is done by **rewriting the resident sections as a container of their own** and handing that to `read_cluster_file_memory`, rather than by copying the decode: a second reader of one format would be two sets of checks, two sets of messages, and a drift nobody would notice until a container loaded one way and not the other, and the test holds the resident result to the full read field by field for the same reason. The paged sections are listed in that rewritten container with **zero elements** rather than left out, because "present and empty" and "absent" mean different things to the decoder — an absent `Quantized` section means "requantize this mesh", which on an empty mesh would throw the 16-bit grid away, and an absent `Vertices` section is a file it refuses outright. And the one thing `open` does **not** check is the header's content hash: it covers every byte after the header, and checking it means reading the file, which is the cost the reader exists to avoid. `header_hash()` hands the stored value over instead, which is what the renderer compares against the full read its load already made.

**In the container.** Three more append-only section kinds carry the table: **16 `pages`** (`ClusterPageDesc` per page), **17 `page_children`** (the flat `u32` child-page list), and **18 `page_scalars`** (one `u32`, the byte target the layout was given). `page_of_cluster` and `children` are *not* stored: they are rebuilt on read by `rebuild_cluster_page_index`, which costs one sort over the clusters and keeps eight bytes a cluster off disk. The target is stored, because it cannot be derived — the largest page is a lower bound on it, and for a mesh that fits in one page it is that page's own size, so a fill ratio computed from it would read 1.0 whatever the target was. A container written before the sections existed, or one built with `--page-bytes 0`, reads with an empty page table rather than as a failure, exactly as the source path and the source identity do; the caller builds one with `build_cluster_pages` if it wants one. All three sections are written even when there is no table, so a container's section list does not depend on how it was built. Because a paged container's clusters are *renumbered*, the page target is part of `cluster_cache_key` and `k_cluster_cache_version` went to 3: two page sizes are two different containers, and every cache entry built before that was stale rather than merely missing a section.

**What moved to the GPU, and what stayed.** The GPU half of §4.9 is built ([renderer](renderer.md#geometry-streaming-the-gpu-half-of-pages-and-residency)), and the split it settled on is worth recording here, because it decides what this module's data is *for*. **`select_lod_streaming`'s rule moved**: `cluster_cull.slang` runs it per (instance, cluster) pair against a residency word array, and a gfx test holds the two to the same cut and the same request set on random ancestor-closed residencies. What the shader needs from this module travels with the scene and is never itself paged — `page_of_cluster`, the per-cluster `ClusterChildren`, and `ClusterPageDesc` — which is 12 bytes a cluster and 48 a page against the ~1.5 KB a cluster a page carries. **`PageResidencyManager` stayed on the CPU**, unchanged in shape: the renderer feeds it the GPU's requests and used-bits one frame slot late and drives `admit`/`evict_to_budget` from them, so the priority heap, the starvation guard and the ancestor-closed eviction are this module's code running beside a frame rather than a second implementation.

One thing the GPU cannot reproduce and does not try to: the CPU coalesces several clusters' requests for one page into the *best* of their priorities, and the shader's per-page mask lets the first lane write its own. The manager takes the best of everything it is told over successive frames, so the two converge; the shader's alternative was two more atomics per losing lane.

`drop` is the one addition the GPU half needed. A request is made by a cluster that is being drawn, so it arrives with a resident parent — but the queue is not served in the frame it was filled in, and a parent evicted while its request waits turns that request **stale**: admitting it would put fine geometry back under a hole, which is the grandparent case the ancestor-closed invariant exists to prevent. The manager cannot tell on its own (it knows a page's children, not which of a page's parents a request came through), so it offers the removal and the caller decides. It showed up as one page in sixty under a budget tight enough to evict every frame, which is the kind of defect that only a residency test with real eviction pressure finds.

**Public API.** `domain/geometry/cluster_pages.h`: `k_page_root`, `k_page_oversized`, `ClusterPageDesc` (48 bytes, GPU-mirrorable, pinned by the size table), `ClusterChildren`, `ClusterPages`, `ClusterPagesOptions`, `cluster_page_bytes`, `build_cluster_pages`, `partition_cluster_pages` (the page each cluster would be in, from the descriptors alone, for a scene loaded whole: W430), `permute_cluster_array`, `rebuild_cluster_page_index`, `validate_cluster_pages` (one mesh, or a scene with its `ClusterMeshPart` array), `merge_paged_cluster_meshes`, `PageResidency`, `select_lod_streaming` (plain page requests, or `PageRequest`s carrying their priority), `k_unknown_distance`, `PageRequest` (12 bytes, pinned by the size table), `screen_pixels`, `sphere_distance`, `PageResidencyManager` (including `drop`, which takes a stale request out of the queue without admitting it, and `hold`, which keeps a page from eviction while it is read). `cluster_lod.h` gained `ClusterOrder` and `ClusterMeshPart::first_leaf_cluster`/`first_page`/`page_count` for the paged merge.

**Testing (pages).** `tools/dev.ps1 test -Filter geometry`, `cluster_pages_tests.cpp`: a 32,768-triangle terrain (727 clusters, 49 groups) lays out in 8 pages of 128 KB at 91% fill with no oversized page, the pages tiling the clusters, the vertices and the triangles with every group in one page, the pinned pages a prefix, every level no coarser than the one before it and every cluster's children after it; the permutation leaving the multiset of triangles-as-position-triples untouched, `validate_cluster_lod` still passing against the source indices, every cluster's bounds, errors and level unchanged, group membership the same partition renumbered, `select_lod` giving the same cut modulo the renumbering at three distances, and a second run giving the same pages and the same permutation byte for byte; a 2 KB target making oversized pages rather than split groups; `select_lod_streaming` equal to `select_lod` with everything resident; a missing leaf page falling back to the parents, asking for exactly that page, and still covering the surface exactly once (the coverage check walks the DAG from its roots and asserts that every live cluster is drawn or refined, which catches a hole and a double-draw alike); the same with nothing but the root pages resident; and the manager admitting in request order, evicting the least recently used page that has nothing under it, and peeling everything but the `k_page_root` pages away under a budget of zero. For a **scene**, two terrains laid out in 16 KB pages and merged: the page invariants hold over the merged table per mesh, every page descriptor is its mesh's own with every index shifted (including the child-page entries, which never leave the mesh), a paged part's leaves are its last clusters and `first_leaf_cluster` says so, the streaming cut of the scene is the union of the two meshes' cuts at three distances with everything resident, with the pinned pages alone and with one leaf page of the second mesh missing, both meshes' first pages are pinned from `reset`, a budget of zero peels both meshes down to their own root pages and no further, what is left still draws clusters of *both* meshes, and two page targets in one scene are refused. For **priority**, four requests queued in the reverse of the order they should be served in come out big-near, big-far, small-far, then the one with no view behind it; the same four in any order give the same answer and a worse repeat of a queued request does not move it while a better one does; plain `request(u32)` calls come out in page order; and a small far request that would otherwise be starved for good by a big near one every frame is served on exactly the frame its age reaches the bound, never when the bound is set beyond the run, and on the same frame when the run is repeated. `select_lod_streaming`'s two overloads give the same cut and the same pages, the priorities are the view's (pulling the camera back shrinks every one of them), and `screen_pixels` is checked against `projected_error` on twice the radius. `cluster_file_tests.cpp` writes the fixture DAG in 64 KB pages and reads it back: the descriptors and the child list array by array, the two per-cluster tables rebuilt to what the builder had, the page table and the DAG both revalidating, the coarsest level first in the container, a mesh with no page table writing both sections empty and reading back with none, and a file whose `pages` kind this build does not recognize loading as a container with no pages.


## Skinned meshes: the binding stream

Skinning is the first real consumer of the deformed-vertex pool ([04 §4.3](../plan/04-renderer.md#43-geometry), [gfx](gfx.md)), and what it needs from this module is one more per-vertex stream that survives every transformation a cluster mesh goes through. `SkinBinding` (`cluster.h`, **8 bytes**, GPU-mirrored, pinned by the size table) is four `u8` joint indices and four `u8` weights **summing to exactly 255**, cluster-ordered like `VertexAttributes`. `ClusterMesh::skin` is empty or parallel to `vertices`, and `skin_joint_count` is the width of the palette the indices name.

**Why those eight bytes.** Four influences is what every exporter writes and what a mesh-shader workgroup can afford to load beside the positions and the attributes. A `u8` joint index caps a skin at `k_max_skin_joints` = 256, which is more than a humanoid with fingers and toes; a character that wants more is split into several skinned meshes, which is how it would be streamed anyway, and the glTF importer refuses a larger skin rather than wrapping the index. The weights are quantized to a **fixed sum** rather than renormalized on the GPU for two reasons: the shader's four multiply-adds then need no divide, and — the one that matters — every copy of a surface point gets *bitwise identical* weights, which is what the crack rule asks of a deformer's inputs. `make_skin_binding` does the quantization, putting the rounding error on the largest influence, where there is always room for it (with four influences the biggest quantizes to at least 64, and the correction is at most ±2).

It is a **separate optional stream** rather than two more words in `VertexAttributes` because the overwhelming majority of a scene's vertices are rigid, and eight bytes a vertex on all of them is page budget spent on nothing. `cluster_page_bytes` counts the stream only when the mesh carries it, so a skinned cluster is about 14 bytes a vertex heavier than a rigid one and a 128 KB page holds correspondingly fewer of them — which is the honest number, since a cluster whose bindings are not resident cannot be deformed.

**Skinning cannot crack, and the pipeline is why.** The binding reaches a built cluster the same way a normal does — through `vertex_source`, in `fill_cluster_attributes` — so every copy of a source vertex, in every cluster and on every LOD level, carries the same four joints and the same four weights. Coarse levels are safe for the same reason quantization is: clusterlod keeps *original* vertices, so a simplified cluster's vertex is a source vertex with its authored binding, never a binding a simplifier interpolated. Contrast the `wave` deformer of [E25](../experiments/e25-deformed-clusters.md), which reads a *normal* — a quantity welded duplicates disagree about and a simplifier recomputes — and tears the surface open. The remaining way to crack a skinned mesh is to author two coincident vertices with different weights, and that is exactly what the weld preserves rather than papers over.

**The weld key includes the binding.** `weld_vertices` takes an optional `Vector<SkinBinding>*` and adds it as a fourth stream to meshoptimizer's multi-stream remap, so two duplicates that agree on position, normal, and UV but disagree on weights **stay two vertices**. Merging them would silently hand one surface the other's deformation, and since the weld runs before clustering there would be no later point at which the loss could be noticed. The cost is a handful of extra vertices on meshes whose exporter split weights at a seam; the alternative is a defect nobody can see until the character moves.

That was the format's half of it, and for one release it was the *only* half: the parameter existed and neither builder passed it. `engine-content build` and `engine-view --mesh` both do now, and they have to agree byte for byte because they share cache entries — so `k_cluster_cache_version` is **5**, and every container built at 4 from a skinned source was welded without the binding in the key and is rebuilt. A rigid mesh's container is unchanged; only its cache path moved. The lesson is the general one: a parameter that every caller leaves at its default is not a feature, and a version constant bumped for the format is not a version constant bumped for the builders.

**Through the merges and the page layout.** `merge_cluster_lod` and `merge_cluster_meshes` concatenate `skin` exactly as they concatenate `attributes`, and take the merged `skin_joint_count` as the widest of the parts. For the parts of one mesh that is the mesh's own palette; for the separate meshes of a scene it is only the bound `validate_clusters` needs, because each mesh's bindings index *its own* skeleton and a renderer reaches the right bone matrices through the instance's deform record, never through the merged mesh. `build_cluster_pages` permutes the stream with the vertices it belongs to, so a page's bindings are one contiguous run of the stream the way its positions are.

**A merge is skinned when any of its inputs is** (roadmap S87). Both merges used to decide from their *first* input alone, so a scene listing a rigid palm before a character merged with no stream at all, and the renderer's load then refused the character ("an instance is skinned, but its mesh carries no skin binding stream") — the mixed scene the test game authored, a shoreline and palms before an 18-joint character, could not load. Now an input without bindings contributes the default record, `SkinBinding{}` (joint 0, weight 255), for each of its vertices, and the palette width is still the widest. That record is padding and nothing more, which is why it is joint 0 rather than a bound to some per-part root: in `merge_cluster_meshes` a rigid mesh's instances name no joints, so their deform record (when they have one at all) carries no skinning stage, the pool never reads those bindings and no pose can reach the vertices; in `merge_cluster_lod` an unskinned primitive of a skinned glTF mesh follows joint 0, which in a parent-first palette is the skin's root. A merge of rigid inputs only still carries no stream, so a rigid scene pays nothing. `cluster_lod_tests.cpp` ("a rigid part first keeps a later part's skin stream in both merges") holds both merges to it: the stream whole, the skinned run the skinned mesh's own, the rigid run the default, the rigid mesh's positions and grid exactly what it had alone.

**Validation.** `validate_clusters` checks that the stream is present or absent as a whole, that every binding's weights sum to 255, and that a joint carrying weight is inside `skin_joint_count`; a palette declared with no stream, or a stream with no palette, fails too. The fixed sum is an invariant of whoever built the mesh, not something the GPU is asked to repair, so a stream that has lost it is a bug rather than a rounding artifact.

**In the container.** Two more append-only section kinds: **19 `skin`** (`SkinBinding` per vertex, parallel to `vertices`) and **20 `skin_scalars`** (one `u32`, the palette width). The width needs a section of its own because `ClusterFileScalars`' eight words are all spoken for — four counts and the four floats of the 16-bit grid — and growing that record would change the layout of an element every existing container already carries. Both sections are written even for an unskinned mesh, empty and zero, so a container's section list does not depend on what it holds; a file with neither reads as an unskinned mesh, and a file with bindings but no width is refused, because a palette nothing can be checked against is worse than no palette at all. A container written before the sections existed is not merely missing them — its *weld* predates the binding being part of the key — so `k_cluster_cache_version` is **4** and every earlier entry is rebuilt.

**Testing (skin).** `cluster_tests.cpp`: `make_skin_binding` normalizes an unnormalized triple to 255 with the rounding on the largest influence, gives a single influence the whole 255, and binds a vertex with no weight rigidly to its first joint; a two-joint grid's bindings follow `vertex_source` vertex for vertex and validate, while a bumped weight, an out-of-palette joint, and a short stream each fail with their own sentence; an unskinned build carries no stream at all; and the unindexed grid welds back to 81 vertices with matching bindings but to 82 when one corner's weights differ. `cluster_lod_tests.cpp` checks the bindings of every *coarse* cluster against the source vertex's, which is the crack-freedom argument as an assertion, and carries the stream through both merges. `cluster_pages_tests.cpp` measures the eight extra bytes a vertex and checks that the permutation keeps every vertex with its own binding. `cluster_file_tests.cpp` round-trips a skinned container, reads one whose `skin` kind this build does not know as an unskinned mesh, and refuses one that kept the bindings but lost the width.


## Morph channels: the second per-vertex deformation stream

A **morph channel** is a named per-vertex displacement of the rest mesh played at a weight. Two
consumers want them and they want different things from them: facial and corrective animation
drives a handful of channels per frame from an animation clip, and **parametric characters** bake a
weighted set of shape channels once into a body that is then skinned like any other mesh. Both go
through the same stream and the same deform stages ([gfx](gfx.md), "The deform chain"); this page
is the format's half.

**The format is sparse and cluster-ordered, and both halves of that are forced by the GPU pass.**

*Sparse*, because a channel touches a region — a brow, a jaw, one seam — and a character carries
dozens. Fifty channels over a 300,000-vertex character is 1.8 GB stored densely and a few megabytes
stored as "the vertices this one moves". So `MorphChannelSource` (the builders' input) and
`ClusterMesh`'s stream both hold only the affected vertices.

*Cluster-ordered*, because the question the deform pass asks is never "where are channel k's
deltas" but "which channels touch **this visible cluster**, and where are their deltas" — one
workgroup runs per cluster of the cut and must read nothing else. The directory is therefore a CSR
keyed by cluster:

| `ClusterMesh` field | What |
|---|---|
| `morph_channels` | `MorphChannel`, **16 bytes**, GPU-mirrored: the two quantization scales, the channel's largest displacement, and the source's default weight. |
| `morph_names` | one name per channel, host side only — a shader has no use for a name, and putting one in the record would make it variable-length. |
| `morph_cluster_slices` | `clusters + 1` `u32`: cluster *c*'s slices are `[slices[c], slices[c+1])`. A cluster no channel touches costs **four bytes**. |
| `morph_slices` | `MorphSlice`, 12 bytes: `{channel, first_delta, delta_count}`, ascending by channel within a cluster, with the delta runs contiguous and in slice order. |
| `morph_indices` | one `u8` cluster-**local** vertex index per delta (a cluster holds at most 255 vertices), padded to a multiple of four. |
| `morph_deltas` / `morph_normal_deltas` | three `i16` per delta each, padded to an even count like `quantized`. The normal array is either empty or exactly parallel; a channel that moves no normals writes zeros into it. |

`morph_delta_count` says how many deltas the three arrays really hold, because they are padded and
their lengths cannot.

**The quantization, and why 16 bits is not a compromise here.** A delta is `i16 * scale`, and the
scale is **the channel's own** largest absolute component over 32767 — its own extent, not the
mesh's. That is what makes it free rather than merely cheap, and the argument is one line: the
position the delta is added to is *already* on a 16-bit grid over the whole mesh's extent
(`quantize_positions`), so a channel whose displacement is a fraction *f* of the mesh is stored on
a grid *1/f* times finer than the position it modifies. Measured on the fixture below — a
two-unit sphere whose largest channel displacement is 0.0797 units:

| | mesh position grid | morph delta grid |
|---|---|---|
| step | 3.05e-5 | 2.4e-6 (largest channel) |
| worst error over 2,210 deltas | 1.53e-5 (half a step) | **1.86e-6** |
| mean error | — | 9.06e-7 |

The worst morph error is **an eighth of the position grid's own worst error**, so a morphed vertex
is no less accurate than a rest one and the whole question is settled by the mesh's grid, where it
already was. Normal deltas quantize the same way against their own scale and come back within
1e-3 of a unit vector's component, which is finer than the octahedral snorm16 the attribute stream
stores a normal in. The alternative worth naming: float deltas cost twice the bytes for an
accuracy no reader can use, and 8-bit deltas would be *coarser* than the position grid on any
channel that moves more than 1/256 of the mesh, which is most of them.

**The weld key sees a vertex's deltas, and the interning is what makes that affordable.** Two
vertices identical in position, normal, UV and skin binding but different in *any* channel are
different vertices — merging them hands one surface the other's displacement, which is the skin
rule word for word ("Skinned meshes" above). The obvious implementation, a dense per-vertex row of
every channel's delta as a weld stream, is megabytes a vertex-pass on a character and is exactly
what the sparse layout exists to avoid. Instead `morph_vertex_keys` gives every source vertex a
32-bit **id**: its quantized deltas, in channel order, interned through a hash map that compares
bytes on a collision. Equal ids mean bit-identical delta tuples, so there is no false-merge
probability to reason about; the walk is over the sparse data, so it costs the deltas and not the
vertices; and a vertex no channel touches gets id 0 without being visited at all. The id is then
one more four-byte stream of meshoptimizer's multi-stream remap, beside the position, normal, UV
and binding ones. `weld_vertices` also **remaps the channels themselves**, rewriting each one's
vertex list to the new numbering, re-sorting, dropping entries for vertices the weld removed, and
deduplicating — exact, because two vertices only merged if their tuples were identical.

**The builders' half, which was missing.** From cache version 8 to 10 that was all true of
`weld_vertices` and of nothing that called it: `engine-content build` and the renderer's glTF path
each called it themselves with the skin bindings and **without the channels** — the skin binding's
story ("Skinned meshes" above) a second time, and worse for it. A stream the weld is not handed is
not merely left unwelded; it stays in the **old numbering** while every other stream moves. The weld
numbers vertices by first use in the index buffer and drops the unreferenced ones, so on most
indexed files it renumbers without merging anything, the channels then named whichever vertex took
each old number, and `fill_cluster_morph` skipped without a word any entry whose old number was past
the welded count. Measured on the four Khronos samples with the builders' old call, following every
cluster vertex back to the glTF vertices it stands for (`domain/assets/tests/weld_tests.cpp`):

| Model | vertices, source → welded | source vertices whose copies carry a wrong delta | (copy, channel) comparisons wrong, of which lost | worst error |
|---|---|---|---|---|
| AnimatedMorphCube | 24 → 24 | 10 of 24 | 14 of 48, 6 lost | 1.99, the channel's whole largest delta |
| MorphPrimitivesTest | 30 → 25 | 14 of 30 | 20 of 40, 9 lost | 0.20, the whole delta |
| MorphStressTest | 1,528 → 1,528 | **1,124 of 1,528** | 2,725 of 29,728, 741 lost | 1.00, the whole delta |
| SimpleMorph | 3 → 3 | 0 | 0 of 6 | — |

On screen it is quieter than those numbers: `engine-view --mesh MorphStressTest.glb --morph "Key 1=1"`
drew the moved block stretched upward, as its target says, but with a diagonal shading crease across
its face and a notched silhouette — 43.6 dB and a mean FLIP of 0.0028 (worst pixel 0.41) against the
fixed build at 640×480, all of it on that block. Plausible at a glance, which is how "stretches its
first block upward exactly as its target does" passed ([apps](apps.md#the-morph-samples-end-to-end)).

**Why nothing caught it** is the part worth keeping. Every test of the stream either built from an
unwelded source — the fixture cases here, and the gfx chain's harness on these same four files, whose
"within the position grid's step of the glTF" claim is true of the path it runs — or welded with the
channels passed by hand, as the weld tests above do. The apps counted deltas (4 on the content
test's cube, 2,253 on MorphStressTest), and a misplaced delta counts the same as a placed one. And
the cube could not have shown it even with a placement check: the importer gives every primitive
its own copy of the cube's 24 vertices, the weld drops the copies a primitive does not use, and
every surviving vertex's new number happened to be the old number of a dropped copy of the same
corner, carrying the same delta. Written with its faces indexed last to first it does show it.

**The fix is structural rather than a third argument remembered.** Both builders call
`assets::weld_vertices(MeshData&)`, which hands the weld every per-vertex stream the imported mesh
owns ([assets](assets.md#the-weld)), so the next stream is added in one place and neither caller
chooses. `k_cluster_cache_version` went to **11**: an entry built at 10 from a source with morph targets
is the wrong mesh. With the channels in the key the four samples weld to the same vertex counts as
without them, so "the weld split nothing" ([apps](apps.md#the-morph-samples-end-to-end)) is now a
measurement rather than a weld that never saw the deltas; their clusters, bounds, triangles and
16-bit grids are byte-identical to the version-10 containers, and only the morph stream moved.
MorphStressTest now stores **2,202** deltas where it stored 2,253 — a delta is stored once per
cluster copy of its vertex, and 2,202 is what the source's own vertices come to — in 30,242 bytes
rather than 30,917.

**`morph_seams` is `protect`, and the argument is the skin one with a sharper consequence.**
`ClusterLodOptions::morph_seams` tags every vertex whose morph id differs from its position twin's,
so permissive simplification cannot merge the wedges the weld deliberately kept apart. Skipping it
would undo the weld at the first LOD level; and where a merged skin wedge is a wrong deformation,
a merged morph wedge is a **hole** — the two sides of the seam are told to go to different places
the moment the channel plays. It uses the same interned ids the weld keyed on, so "these two
vertices carry different deltas" means exactly the same thing in both places. It costs nothing on a
mesh with no channels (there are no such pairs) and nothing on one whose coincident vertices agree.
It is in `cluster_cache_key` with the other three seam rules.

**Through the pipeline, and the one property everything else rests on.** The stream reaches a built
cluster through `vertex_source` exactly as a normal, a UV and a skin binding do
(`fill_cluster_morph`), so every copy of a source vertex — in every cluster, on every LOD level —
carries bitwise the same deltas, which is the crack argument. A channel's **scale is computed from
the whole source channel** and not from the vertices a given part happens to hold: that is what lets
`merge_cluster_lod` concatenate the parts of one mesh with no requantization, since every part
quantized channel *k* on the same grid, and it is checked rather than assumed (two parts that
disagree about a scale are refused). `merge_cluster_meshes` concatenates *different* meshes'
channel sets and records each mesh's run on `ClusterMeshPart::first_morph_channel`/
`morph_channel_count`, the same split the skin palette gets and for the same reason: an instance
reaches its own weights through its deform record, never through the merged mesh.
`build_cluster_pages` permutes the stream with the clusters it is keyed by — `append_cluster_morph`
is the one routine all three of them call, in the output's cluster order — so a page's slices and
deltas come out as one contiguous run of each array, like its positions.

**In the page budget.** `cluster_page_bytes` counts a cluster's own share: four bytes of directory,
twelve per slice, and one plus six (plus six more with normal deltas) per delta. On the face-rig
fixture that is +85% on a cluster the channels reach, which is the honest number — a cluster whose
deltas are not resident cannot be morphed — and **exactly zero** on a mesh with no channels, which
is why every rigid page in the corpus is the size it was.

**In the container.** Seven more append-only kinds, 23 to 29: `morph_channels`, `morph_names` (the
names NUL-terminated back to back, a section of their own rather than offsets into `strings` so a
build with no images still writes them), `morph_cluster_slices`, `morph_slices`, `morph_indices`,
`morph_deltas` (the position deltas then, when there are any, the normal deltas, back to back in
one section, since they are the same element and the same length), and `morph_scalars` (the delta
count, and whether normal deltas follow). All seven are written even for a mesh with no channels,
so a container's section list says what the format is rather than what this mesh happened to have,
and a file from before they existed reads as a mesh with no channels. `k_cluster_cache_version` went
to **8** for them: an entry built at 7 from a source with morph targets carries none of the stream
*and* was welded without the deltas in the key — which, as "The builders' half" above says, stayed
true of every entry the builders wrote until version **11**.

**On real files.** The numbers above are the fixture's; the four Khronos morph samples `tools/fetch-samples.ps1` now fetches are the first files through the stream, and they agree with it ([apps](apps.md), "The morph samples, end to end", has the table). MorphStressTest — eight channels over two primitives, each touching 7–8% of the cluster vertices — stores 2,202 deltas in **8.1 bytes a cluster vertex**, 9.6% of its container, against the 96 a dense eight-channel table would take (2,253, 8.3 and 9.8% before cache version 11, when the builders put deltas on the wrong vertices — "The builders' half" above). With the deltas in the weld key the four weld to exactly the vertex counts they weld to without them (their coincident vertices never disagree about a delta), so the stream cost them nothing in vertex count. The two shapes the fixture never had both come through: MorphPrimitivesTest's targets carry **no NORMAL deltas**, so its stream has no normal array and the normal pool carries its rest normals; SimpleMorph has **no normals at all**, so the builder's computed ones are what the chain starts from. And the accuracy claim holds on content nobody here authored: the static stage lands every vertex of every model inside the position grid's own step of the glTF's float answer ([gfx](gfx.md), "The chain on the Khronos samples") — on the unwelded import that harness builds from, which is why it could not see the builders' misplacement; `domain/assets/tests/weld_tests.cpp` now holds the welded path to the same source, delta by delta.
**Not streamed, and that is a decision.** The whole morph stream is in `ClusterFileReader`'s
*resident* list, deltas included, because the renderer **refuses to stream a morphed mesh** and
says so ([renderer](renderer.md)). Paging it needs the slice directory's indices patched per page
the way `ClusterDesc`'s vertex offsets are, which is the same work and belongs with it rather than
half-done.

**The bound a renderer culls by.** `morph_bounds_padding(mesh, weights)` is the sum over channels
of |weight| × `MorphChannel::max_displacement`, which goes into `gfx::InstanceDesc::bounds_padding`
beside skinning's ([renderer](renderer.md), "Skinned instances"). It is the triangle inequality and
nothing cleverer, deliberately: the channels of a face move the same region in the same direction
as often as not, so a bound that assumed cancellation would be wrong on exactly the content this
exists for. A tighter bound is possible and is a follow-up — the largest displacement *per cluster*
rather than per channel would shrink it by the ratio of the channel's region to the mesh, at the
cost of a per-(cluster, channel) float the directory would have to carry.

**A second source of displacement is coming, and this stream is only the first.**
[ADR-0032](../adr/0032-characters-are-parameter-vectors.md) is the architecture this serves, and
two of its rules land here: a cluster DAG is built **once per base and once per module, never per
character**, which is what makes a morph channel the right unit rather than a mesh per character;
and the stream is **optional per mesh the way the skin stream is**, which is what keeps every
rigid mesh's bytes and every rigid picture exactly what they were. The characters
it is for are two-level: a low-resolution canonical **control mesh** (about 13k vertices) carries
the shape channels, the skin weights and the cage, and a dense detail surface (hundreds of
thousands to millions of triangles, from a sculpt, a scan or a generator) is bound to it, each
dense vertex following a few control vertices with weights — the same transfer ADR-0026 plans for
soft tissue. Under that scheme a dense character's morph data is a function of the **control
mesh's** size and not the render mesh's, which is the whole point of it. What the render mesh would
then carry is a per-vertex binding stream of a few indices and weights — the same record shape as
`SkinBinding`, and the same shape a cage binding needs — plus the control mesh's own channel
deltas, and the displacement of a render vertex is the weighted sum of its control vertices'.
Nothing above has to change for that: the per-cluster directory is specific to *this* source, and
a binding stream needs no directory at all (it is per vertex, like the skin binding, and travels
through `vertex_source` the same way), so the two are alternative sources under one stage rather
than a layout that has to be redesigned. The stage's contract in gfx.md is written as "a rest-space
displacement source evaluated per render vertex" for exactly that reason, and the bound above,
being per channel, is the same number either way.

## Perches

**Section 43, `Perches`** (roadmap A43): one `ClusterFilePerch` (32 bytes: `position`, `up`, `size_m`, a zero `flags` word for the next field) per place the mesh says a small animal may stand or land, in the mesh's space — what a glTF's `perch` nodes become ([assets](assets.md#perches)) or a generator emits by filling `ClusterFileData::perches`. It is a game module's first source of supports, before a tree's structural table and the top of a mesh's bounds ([apps](apps.md#what-a-module-can-ask-the-world)); the renderer keeps it as `SourceMesh::perches` and the collision reads it from there ([scene_collision](scene_collision.md#what-a-module-can-ask)). **Written only when a mesh declares one**, like 34 to 42, so every other container is the bytes it was and no golden or cache key moves; resident. The reader refuses a record whose size is not positive, whose `up` is not unit within 0.2 %, or whose point is not finite. **The cache version did not move** (`k_cluster_cache_version`): a container cooked before the section, from a source that declared a perch, carries none until rebuilt (`--no-cache` once, or its entry removed); it stayed because no source in the tree declared one and a bump recooks every mesh of every world.

## Doors

**Section 53, `Doors`** (roadmap S91): one `ClusterFileDoor` (48 bytes) per leaf the mesh hangs on a hinge — a door's, a casement's, a shutter's — in the mesh's space, metres. `pivot` is the hinge line's foot on the face of the frame the leaf opens toward; `shut_x/shut_z` the unit direction on the ground from the hinge to the free edge with the leaf shut; `swing_x/swing_z` the unit direction it turns toward, perpendicular to it; then the leaf's `width_m`, `height_m` and `thickness_m`, the `opening` of the description that declared it, the angle `open_deg` the description stands it at (0 to 180), and `flags` (`k_door_flag_door` for a door's leaf, else a window's; `k_door_flag_paired` for one of two in an opening). At an angle `a` from shut the leaf runs along `cos a * shut + sin a * swing` and its thickness lies behind its face along `sin a * shut - cos a * swing`, so a host turns a box about the pivot by the angle alone and needs no arc tangent to place it. **The reader refuses a record** whose sizes are not positive and finite or past `k_door_max_size_m` (**12 m** each, width, height and thickness), whose directions are not unit and perpendicular within 1e-3, whose angle is out of 0 to 180, or whose pivot is not finite (2026-11-20; `cluster file: a door whose size is not finite or past the ceiling is refused`). **It also refuses a pivot off its mesh, and a section past `k_door_max_records`** (2026-11-20): a pivot must lie within the mesh's bounds grown by `k_door_max_size_m` on every side, the bounds being the box of the mesh's 16-bit grid (`quant_origin` and 65535 steps of `quant_scale` along each axis, which holds every vertex and is read from the scalars for a paged file as for a whole one, so the test needs no vertex); and the section may hold at most **512** records. **That box is held before any door is read** (2026-11-21): the reader refuses the file, door or none, whose grid has an origin or a scale that is not finite, a negative scale, or a far corner (65535 steps on) past the float range, whether the grid is the file's own or made from its vertices. Every writer's grid passes (`quantize_positions` takes the vertices' box and a scale of 1 for a flat one), and until then nothing held it, so an infinite scale made the box hold every finite pivot (`cluster file: a grid that is not finite or has a negative scale is refused`). That closed only the scale that is not finite: a finite huge one still let a hinge at 1e7 m read (a scale of 200 is a box of 1.3e7 m). **A file that declares doors holds its grid within a hinge's reach** (2026-11-21): the door check refuses one whose grid box reaches past `k_door_max_reach_m`, 131072 m (2^17), from the mesh's origin on any axis at either corner, as it refuses a pivot off the box, because a float has 24 bits and a hinge needs about a centimetre, which past 2^17 m a float cannot place (`cluster file: a grid past a hinge's reach is refused for a file with doors`, which also reads a door on a grid just inside it). A file with no door records is untouched. No writer comes near it: `quantize_positions` fits the grid to the vertices' box, and the structures' builder makes a building's box, at most four storeys (`structures::k_max_storeys`) on its plan, far inside it. A hinge is a point on the house's own frame, so one 12 m past its walls is already no hinge of it, and one at 1e7 m stood a host's door a world away, past the `WorldCell` an instance can name. The count is `geometry`'s own constant, since a module this low names nothing of the structures capability above it: 512 is two leaves, a pair, for each of the 256 openings a building's description may declare (`structures::k_max_openings`), which is everything the tree's one writer can write, and a host makes a box and a body a record. `cluster file: a door whose pivot is off its mesh, or one record too many, is refused` refuses pivots at 1e7 m on each axis and a section of 513, and reads one of 512; at every face of the grown box, both sides of each axis, it refuses a pivot 12.5 m past the grid and reads one 11.5 m past it, so a looser bound or one missing its margin on the far side fails it; the structures' own container case writes the example cot and reads it back with every record. A stricter reader again, not a format change: no section renumbered, no version moved. The ceiling is what a host already assumes: the collision tries a door's swing against the walker every degree, which is enough for a leaf's far edge out to 17 m from its hinge (`k_door_sweep_mdeg`, [scene_collision](scene_collision.md#doors)), and a leaf's far edge is `sqrt(w*w + t*t)` from it, under 17 m for any two sizes up to 12 m; and a box built from the sizes is never infinite, nor a depth `leaf_depth` takes from it NaN. Until then the reader checked `> 0` alone, so an imported container with a width of `+inf` or 1e30 handed the physics backend an infinite box. A stricter reader, not a format change: no section moved and no version did.

**Why a section and not the triangles.** A door is a thing that moves, and the collision and the picture both have to know where its hinge is and which way it swings; read back out of the mesh, that is a guess at which boxes of timber are one leaf. The record is the description's own statement, written by the generator that read the description ([structures](structures.md#leaves-and-mullions), `door_records`), so a cached build and a fresh one hand a host the same doors, and **any** mesh may declare one: an imported asset's writer may fill `ClusterFileData::doors` (no glTF convention reads into it yet; a node named like a perch is the obvious next one), and the reader keeps its records whatever wrote them. **That is not yet a door**: a host makes one only where the leaf is hung, and today a leaf is hung only where the mesh's path names a generator answering `leaves` ([scene_collision](scene_collision.md#doors)), so an imported asset's section 53 is read, kept and makes no door. That is short of the engine's rule, that a feature keys on a property any asset can declare and never on what generated it; roadmap S116 closes it, hanging the leaf from the container's own section 53 on every load path. A mesh with none writes no section, so every other container is the bytes it was. Resident; the renderer keeps it as `SourceMesh::doors` on every load of a container (`adopt_container`), a tile's mesh included, which is where a host will place its doors from. The reader refuses a record whose sizes are not positive, whose directions are not unit and perpendicular within 0.2 % and 1e-3, whose angle is out of 0 to 180, or whose pivot is not finite or off its mesh, and a section of more than 512: a host turns a kinematic box by these numbers, and a bad one would sweep the box through a wall.

**The cache.** `k_cluster_cache_version` did not move: a structure whose description hangs a leaf takes a tag in its source hash (`"DOORS053"`, `structures::source_hash`), so its entry built before the section, which hands over no doors, is rebuilt, and every other mesh keeps its key.

## What an imported glTF says beyond the core

**Sections 49 to 52** (G2; what each holds and why is [assets](assets.md#what-g2-reads)), each **written only when the source said it**, so every other container is the bytes it was and `k_cluster_cache_version` stays (a glTF stating any of it takes a tag in its source hash). **49, `VertexExtra`**: 12 bytes a vertex, parallel to `Vertices`: `encode_tangent` (the direction octahedral in two snorm16, the handedness in the lowest bit of the first, zero for none), the second UV in two halves, linear RGBA in four unorm8. It travels `vertex_source` like the ids, the weld keys on its source streams, `merge_cluster_lod` carries it across one mesh's parts, **a scene's merge (`merge_cluster_meshes`) drops it**, and the page layout moves it but does not count it, since no streamed page uploads it yet (nor does a streamed read). **50** the images a material's slots read through `TEXCOORD_1` (`ClusterFileUv1Slots`), absent from its own record; **51** and **52** the file's lights and cameras (`ClusterFileLight`, `ClusterFileCamera`, 80 bytes each), resident. Nothing in the renderer reads 50 to 52 yet. **Why a scene's merge drops 49** (review finding A3): the stream is parallel to the vertices, so a merge that kept it padded every vertex of every other mesh with a "none" record, and one imported prop with tangents in the forest's 116 million vertices cost 1.4 GB at load (twice that while the array grew) for data nothing reads after the merge. Keeping it per mesh instead (a run of a compact array named on `ClusterMeshPart`) would break the rule `validate_clusters` holds a mesh's `extra` to, empty or parallel; the load takes the colours out before the merge's meshes go (R244, off; [assets](assets.md#what-g2-reads)). `cluster_lod_tests.cpp` ("one mesh's imported extra stream does not make a scene's vertices pay") bounds a scene's extra bytes by the prop's own vertices.

## A material's own reflectance

**Section 55, `MaterialSpecular`** (R234, 2026-11-25; R235, 2026-11-27): one `ClusterFileMaterialSpecular` (24 bytes, or 32 since R235 where some material of the file states a transmission: the last 8 are `transmission`, `KHR_materials_transmission`'s factor with `k_material_specular_transmission`, `assets::k_ext_transmission`'s bit, in `extensions`, and a word that was reserved, zero, until R469 (2026-12-24) put a clear coat's strength and roughness in it, 16 bits each (`pack_clear_coat`), with `k_material_specular_clear_coat` in `extensions`: a coat of strength over zero makes the records 32 bytes as a transmission does; a file whose materials state neither is written in the 24-byte records it always had, so its bytes and its key do not move, and the reader takes either size, a 24-byte record as no transmission; the section is written when a material states a reflectance, a transmission or a coat) per material, parallel to `Materials` — the IOR, the specular factor and the specular colour factor a material stated through `KHR_materials_ior` and `KHR_materials_specular`, as the importer validated them, and which of the two it stated (`assets::k_ext_ior`, `k_ext_specular`). A section of its own because the 64-byte material record is all spoken for; **written only when some material states either** (`assets::write_import_sections`, one record per entry then, a material that stated neither and a default the caller appended holding the extensions' defaults, 1.5, 1 and white), so every other container is the bytes it was and no golden moves. The reader checks the record size and that there is one per material, and a container without the section draws every material at the defaults, which is what a material that states neither is. Resident. `k_cluster_cache_version` did not move: a glTF stating either takes a tag in its source hash (`"KHRSPEC1"`), so its entry from before, which has no records and would draw at 4 %, is rebuilt. The renderer puts the record back on the material (`assets::set_material_specular`) and the material's table entry takes it from there ([gfx](gfx.md), "A dielectric's own reflectance"). **R469's coat moved no golden hash and needed no new `k_cluster_cache_version`** (`msvc-debug`, 2026-12-25): both `determinism_tests.cpp`, here and in `apps/engine_content`, hold the bytes, and "gltf R469: KHR_materials_clearcoat round-trips through the container" holds the tag, `"KHRCOAT1"`, and a file with no coat. The coat took the record's last spare word, so a row that wants another number for a material (a detail map, R468; a transmission's map) adds a section.

## Named parts

**Sections 56 to 58** (G225; what a part is, the forms weighed and why this one, [assets](assets.md#named-parts)): **56, `NamedParts`**, one `ClusterFileNamedPart` (16 bytes: the glTF `node`, `name` and `extras` as byte offsets into 58 — `extras` `k_no_named_part_extras` for a node with none — and the finest `triangles` its primitives brought); **57, `ClusterNamedPart`**, one `u32` a cluster, parallel to `ClusterMaterial` and permuted with it by the page layout, the cluster's part or `k_no_named_part`; **58, `NamedPartStrings`**, NUL-terminated names and extras back to back. A cluster's part is exact at every level because the builders build one DAG a primitive and `merge_cluster_lod` never merges two, so no triangle-level record is needed. **Written only when the source has two named nodes or more**, all three together, so every other container is the bytes it was; resident. The reader takes the three together or none, and refuses a map that is not one word a cluster, a word naming a part past the table and a name or extras offset outside 58 and a section 58 that does not end in a NUL (one compare a part: an offset inside a section that ends in a NUL names a terminated string). `k_cluster_cache_version` did not move: a glTF with parts takes a tag in its source hash (`"G225PART"`).

## A mesh as a surface

`mesh_surface.h` (G335) is a triangle mesh as something to ask questions of: coincident vertices welded, face and welded normals, a median-split BVH for the closest point (`SurfaceBvh::closest`) and for a blocked segment (`occluded`), and the openness below. It was the cover capability's host (G78). It moved here with its second reader, the shape masks, because the masks are a build step every configuration must have and `cover` is a capability a build may leave out: a module that always builds may not link one ([ADR-0027](../adr/0027-additive-capabilities.md)), while `cover` already links `geometry`. `cover` keeps what is its own, which triangles hold a climber and their roughness, over it ([cover](cover.md#the-host)).

**The order of its operations is part of its contract.** The vine's, the nurse log's and the covers' committed hashes are computed through it, so the move kept every operation where it was, and a change here that moves one of those pins is a change of the cover's look, to be made as one.

### Openness

`openness_at(bvh, directions, origin, normal, radius, ground_y)` is the cosine-weighted share of the hemisphere about `normal` that nothing hides within `radius` metres: 1 is open, 0 the bottom of a deep crevice. The directions are a Fibonacci lattice on the whole sphere (`openness_directions`), the same for every point of every mesh, so there is no random number and no seed. A level ground hides as the mesh does; `k_no_ground`, the default, is none. The cover asks it at a triangle's centre with its site's ground, the masks at a vertex with none.

## Shape masks

Where a mesh is convex, hollow and sheltered, a value a vertex, so wear, dirt or snow can be placed on any mesh without a painter (G335, first stage; `shape_masks.h`). Built, and its cases run without a card, on MSVC in debug on 2026-12-26; GCC and Clang have still to give the same words. Nothing reads the masks yet.

**What each is**, in the mesh's own space and metres, with r the curvature radius and R the openness radius:

| Mask | Definition | Range |
|---|---|---|
| turn T | Σ over the edges e joined to the vertex inside the ball of radius r about it: β(e) · length of e in the ball / 2r, β the signed dihedral turn, positive where the surface folds away from its outside | radians |
| convexity | T/π, clamped | 0 to 1 |
| concavity | −T/π, clamped | 0 to 1 |
| openness | the openness above within R, with no ground, averaged over the triangles at the vertex by their corner angles | 0 to 1 |

Each is one byte, the value times 255 to the nearest, in one word a vertex: convexity in bits 0 to 7, concavity 8 to 15, openness 16 to 23, zero above. A vertex no material asks for holds "flat and open" (`k_shape_mask_neutral`).

- **The radii are metres, so the answer is the shape's and not the mesh's cut.** An edge between coplanar triangles turns by nothing, so cutting a flat face finer adds nothing to T, exactly. Openness moves a little with the cut, because a vertex's rays leave from R/20 into each triangle at it (never past half way to the triangle's middle): a wall that meets the triangle at the vertex would otherwise lie in the rays' own plane.
- **What does not turn**: a border, an edge of three triangles or more, and two triangles wound against each other have no one outside to turn about. They count zero, the walk stops there, and the step reports how many there were (`not_turning`). A sheet folded flat on itself turns by π with no defined sign.
- **On a smooth sphere of radius S, convexity is r/S**, since a ball about a point of a sphere cuts a cap of area πr² whatever S is; on a long cylinder it is half that while r is small against S.
- **A ball that holds the whole mesh gains no more edges while 2r still grows**, so the turn falls again: a 1 m cube's T is 3π/r there, convexity 1 to r = 3 m and less after. A radius is the size of the feature to find, not of the mesh.
- **An instance's scale is not seen**: the masks are the mesh's, so an instance drawn twice as large has its radii doubled too.

**Worked by hand** (`shape_mask_tests.cpp` holds each). A ball small enough to meet only the named edges:

| Place | T | Mask |
|---|---|---|
| a cube's edge | one edge of π/2 through the whole ball: (π/2)(2r)/2r = π/2 | convexity 0.5 |
| a cube's corner | three edges of π/2, each half in: 3(π/2)r/2r = 3π/4 | convexity 0.75 |
| a cube's face | 0 | both 0; openness 1 everywhere on the cube |
| a stair's nosing | as a cube's edge | convexity 0.5, openness 1 |
| a stair's inner corner | −π/2 | concavity 0.5; openness 1/2, each face losing the half of its hemisphere behind the other |
| the inner corner where it comes out at the stair's side | two convex edges and one hollow, each half in: π/4 | convexity 0.25 |

The turns are held to 10⁻⁵ rad, the f32 arctangent's error. The inner corner's openness is held to 0.06, because the rays are a lattice and leave from R/20 into the face, so the flattest pass the wall by: the same sum worked separately, outside the engine, gives 0.466, 0.516, 0.522 and 0.522 at 32, 64, 128 and 256 rays.

**Asking.** A material asks through section `MaterialShape`, one `ClusterFileMaterialShape` (16 bytes: flags, the two radii, the rays) a material, written only when some material asks, so every other container is the bytes it was and `k_cluster_cache_version` did not move. A glTF material asks in its `extras` ([assets](assets.md#masks-an-imported-material-asks-for)); a generator asks by filling `ClusterFileData::material_shape`, and none does yet: one that starts must move its own source hash. The reader refuses a record outside the ranges (radii 0.001 to 10 m, 8 to 1,024 rays) and a count that is not the materials'.

**The derived node.** `<ddc>/shape/<key>.shape`: a 40-byte header and four bytes a container vertex, in the vertices' order, so a page's masks are one run as its vertices are. The key is the container's content hash, which covers the mesh and the asks with their settings, and `k_shape_mask_version`. It is a file beside the container and not a section in it because it is solved from the finished container, and because a change to the solve must not rebuild geometry. A coarser level's vertex takes the finest level's answer at its place. The step is `content_build::run_shape_mask_step` ([content build](content_build.md)); a container that asks for nothing costs one read of its header and section table, and only where the build has a derived-data root.

**The same bytes from every toolchain and thread count.** The solve is f64 `+ - * /` and `sqrt`, the deterministic sines and `portable_atan2`, no C library call that decides a byte. The points are the distinct (ask, place) pairs in the order of their positions; each is solved from the mesh alone into its own slot, so how they are divided between threads cannot be seen. The committed hash of the stair's words is taken over that order, which no cluster builder decides.

**Not grounded.** The measures are definitions, and the hand-worked values check that the code computes them, not that wear or dirt follows them. The default radii (0.02 m, and the cover's own crevice radius of 0.6 m) and 64 rays are choices with no source behind them. The stage that places something by a mask owes the research for how that thing gathers, and the radii that follow from it.

**Owed.** The build's time and bytes a triangle: `engine-content build <mesh> <out> --ddc <dir>` on a quiet machine prints `build_ms`, `points`, `triangles` and `bytes` for a mesh that asks. The time grows with the triangles inside r and with the rays, so a dense mesh with a wide radius is the case to measure. An imported statue against hand-worked values: no statue is in a clean checkout, so the committed L-shaped building of `content/test-scenes/turned-boxes` stands in for an imported mesh.

**Later stages**: the masks a texel where a mesh has an atlas; upload and a reader in a material (R21's second material, W410's snow); the step in engine-host's `content.build` and in the renderer's own cold build, which today only write the ask.

**Public API.** `mesh_surface.h`: `P3`, `MeshSurface`, `make_mesh_surface`, `SurfaceHit`, `SurfaceBvh`, `openness_directions`, `openness_lift`, `openness_at`, `k_no_ground`. `shape_masks.h`: `ShapeMask`, `pack_shape_mask`, `unpack_shape_mask`, `ShapeEdges`, `build_shape_edges`, `solve_shape_turn`, `shape_openness`, `ShapeMaskPlan`, `shape_masks_asked`, `plan_shape_masks`, `solve_shape_masks`, `gather_shape_masks`, `shape_mask_key`, `shape_mask_path`, `write_shape_masks`, `read_shape_masks`.

## Leaf area

**Section 59, `LeafArea`** (G304): one `ClusterFileLeafArea` (4 bytes: `drawn_centi`, `canopy_centi`, both hundredths of a leaf area index, one-sided leaf area over the ground the mesh stands on), what a stand of leaves draws of the canopy it stands for. A sward draws a few of its canopy's leaves (0.19 of 4.0 for red fescue, 3.53 of 4.0 for tall fescue), so a light law that dims the canopy's base by the whole canopy counts the drawn ones twice wherever they cast shadows of their own; with the two numbers it takes the whole canopy where they do not and the undrawn rest where they do ([grass shadows, section 12](../experiments/grass-shadows-g249.md#12-the-canopys-own-attenuation-g250)). It is a statement about the mesh, not its maker: the sward's cook writes it where its recipe asks ([flora](flora.md), "The patch's own leaf area"), and a stand modelled or scanned may state its own through `ClusterFileData::leaf_area` (`make_leaf_area` rounds and holds it). Stating it is not enough to be lit by it: the law asks two things more of the mesh, the caster policy of a field kind, which comes with its species, and a motion contract (section 36), whose records say how high in its blade a point stands. Two numbers and not their difference, since the law needs the first alone wherever nothing drawn casts. **Written only when the canopy is above zero**, so every other container is the bytes it was; resident; the renderer keeps it as `SourceMesh::leaf_area`, which a distance form copies. The reader refuses a section that is not one 4-byte record, and a record with no canopy. `engine-content info` prints it as `leaf_area`. No cache version moved: the one maker that writes it has it in its key. Tests: `cluster file: a leaf area round-trips, and a mesh stating none writes no section`, `cluster file: a leaf area is held to its u16 and never wraps`, `sward: a recipe's leaf area is recorded only where asked, and moves no other byte`.

## Content classes

**Section 54, `ContentClasses`** (C62; [content classes](../content-classes.md#how-it-travels-through-derived-data), ADR-0073 decision 3): the source's own class, as `content_class::encode_classes` records it ([content_class](content_class.md#what-derived-data-carries-c62)): every category it names with its ladder by name, the asset's levels and each classified material's, by name. u8 elements, resident, and `ClusterFileData::content_classes` holds the bytes; this module keeps them and reads nothing in them, so the record has one form, the classes module's, at the build and at the load. 53, the one before it, is a structure's door leaves (S91, above); the two were numbered apart so that neither line renumbered the other.

- **Written only when some level is above `none`**: the record is empty then and the writer leaves the section out, so every container built today, and every unclassified one built later, is the bytes it was. No golden hash, determinism pin or `k_cluster_cache_version` moves, and `determinism_tests.cpp` keeps its table.
- **What each carries resident**: an unclassified container carries nothing (no section, no record, no byte read at load). A classified one carries one section per mesh, never per instance or per tile: the `fixture_glow: bright` cube's record is 111 bytes (the form's name, one category with its three-level ladder, one pair, no material), a 24-byte section record and padding to 16. A load needs it before an instance of the mesh is admitted (C64), so it is resident, and it is read with the header's section table the load reads anyway.
- **What it covers is what the key covers**: the source's sidecar (`<stem>.provenance.json`), which covers the images embedded in the source. An external image's class is its `.tex`'s ([texture](texture.md#content-classes)) and is joined at load, since an image named by path is outside this key on purpose.
- **The key**: the content build moves the container's build key by `content_class::classified_key(key, class_hash)` only when the class hash is not zero, after every other step has moved it ([content build](content_build.md)), so an unclassified source keeps its key and a classified one has its own, and the identity an incremental build compares (`read_cluster_file_identity`) holds it: a source whose sidecar gains a class is rebuilt into a new entry.
- Test "cluster file: content classes are section 54, written only when classified": the plain fixture's hash unchanged with the field empty; the bytes round-trip; the section's name. **Built 2026-11-18** in `msvc-debug`, its tests passing with no device and every existing determinism pin unchanged.

## Embedded images: the container carries them

**A container is self-sufficient for drawing, or says precisely what else it needs.** That is the property the renderer rests on — [apps](apps.md) promises that a mesh drawn from its `.clusters` container is the picture its glTF draws — and until 2026-09-18 it was false for every GLB. A `.glb` keeps its textures inside itself as buffer views, so those images have no path; the container recorded the paths and nothing else, and the renderer's loader handed the GPU upload an `assets::ImageRef` with neither bytes nor a URI, which it skipped with `texture skipped … "image has neither bytes nor a uri"`. The mesh therefore drew **textured from the source and untextured from the cache**, so the first run of `engine-view --mesh Lantern.glb` and every run after it disagreed — PSNR 26.0, FLIP mean 0.0189 with a worst pixel of 0.97 — and the reference-compare corpus caught it as a `thin-geometry` number that alternated between runs ([renderer](renderer.md#reference-renderer)).

**Two more append-only section kinds carry them.** **21 `images`** is one `ClusterFileImage` per image, *parallel to `image_paths`*; **22 `image_bytes`** is a flat `u8` payload holding the encoded files — PNG or JPEG bytes exactly as they were found, never decoded — back to back. The record is 24 bytes: the content hash of the bytes (`core/hash`'s `hash_bytes`), their offset and length in the payload, and a **one-based** byte offset into `strings` for the media type. Zero length means "this image is the file `image_paths[i]` names", zero mime means "the source did not say", so an all-zero record is an external image and a record from a build that did not fill a field reads as none — the same rule the material record's one-based image slots follow, and for the same reason. Both sections are written even when a mesh has no images, so a container's section list says what the format is rather than what this mesh happened to have, and a container written before they existed reads with `ClusterFileData::images` empty and draws exactly what it drew.

**Identical bytes are stored once.** An exporter that packs occlusion, roughness, and metallic into one texture names it from several material slots, and a glTF may point two `images` entries at one buffer view. The writer keeps one copy: it hashes each image, looks for an earlier blob with the same hash *and* length, and confirms with a `memcmp` before sharing the range — a 64-bit collision that quietly swapped two textures would be invisible in the picture, and the comparison costs one pass over bytes that are in cache anyway. `summarize_cluster_images` runs the same rule over a `ClusterFileData`, so what a build reports and what a reader reports of the file that build wrote are the same numbers.

**Why the bytes and not a reference, and what the long-term form is.** Three shapes were on the table.

- *Carry the encoded bytes* — this one. A container is then a complete answer to "draw this mesh", the derived-data cache stays a true cache (delete it and nothing is lost; keep it and nothing else has to be present), and it is one section pair and no new concepts.
- *Record a reference into the source* — the image's index in the glTF, resolved at load against the recorded `source_path` and checked against the recorded `source_hash`. It keeps containers small, and it was rejected: it makes **drawing** depend on the source file still being there and still being unchanged, which is exactly the coupling a derived container exists to remove — a container copied to another machine, or built from a source that has since moved, would go back to drawing untextured. It is also not obviously cheaper: getting at one buffer view means reading and parsing the whole 9.5 MB GLB again.
- *Decoded or GPU-ready texture derivatives in the DDC, keyed by image content hash* — where [07 §7.3](../plan/07-content-pipeline.md#73-content-build-the-derived-data-graph) is going, and **the long-term form**. It is what the engine actually wants: BC7/BC5 blocks in a KTX2 container with mips, built once and uploaded without a decode. It needs a texture pipeline that does not exist yet (`foundation/image` decodes to 8-bit RGBA and says so under "Not yet"), and inventing a second derived format and a second cache inside a correctness fix would have been the wrong order.

The step taken does not block the step after it, deliberately: the record's identity is the **content hash of the encoded image**, not an index or a path, so when texture derivatives arrive a container already says exactly which cache entry each of its images is. At that point the bytes become a fallback for an image nothing has built a derivative of yet, or drop out of the container entirely — either way, the reader changes and the format does not have to. (They arrived on 2026-09-24, keyed by exactly that hash, and the bytes stayed as the fallback: "Built textures" below.)

**What it costs**, `engine-content build` on the samples, before and after (`msvc-debug`, the same source files):

| Model | Container before | After | Images | Embedded | Image bytes |
|---|---|---|---|---|---|
| `Lantern/Lantern.glb` | 360,964 | 9,690,467 | 4 | 4 | 9,329,347 |
| `BoomBox/BoomBox.glb` | 326,964 | 10,731,717 | 4 | 4 | 10,404,597 |
| `Corset/Corset.glb` | 990,340 | 13,818,058 | 3 | 3 | 12,827,578 |
| `Avocado/Avocado.glb` | 33,748 | 8,118,790 | 3 | 3 | 8,084,902 |
| `FlightHelmet/FlightHelmet.gltf` | 5,298,676 | 5,299,104 | 15 | 0 | 0 |

A GLB's container grows by its textures, which is the honest price of the guarantee and is what a source-sized container should cost: the Lantern's 9.3 MB of PNG *is* the Lantern. The FlightHelmet, whose fifteen images are files beside the glTF, pays 428 bytes for fifteen empty records and keeps resolving its paths against the source directory. This is also the number the texture pipeline improves rather than the geometry: BC7 with mips is smaller than the PNGs and uploads without a decode.

Because a container built at cache version 5 from a GLB is not merely missing a section but is **the wrong answer** for that mesh, `k_cluster_cache_version` went to **6** and every such entry was rebuilt. It went to **7** next, for the same kind of reason on the geometry side: an entry built at 6 or earlier was simplified with no attribute metric and no seam tags ("What the simplifier is given, and why" above), so on a fragmented atlas its coarse levels interpolate the texture across unrelated islands. That is not a missing section a reader can work around — the triangles themselves are the wrong ones.

**Testing (images).** `cluster_file_tests.cpp`: the fixture now carries three image slots — one named by a path with no bytes, and two embedded with the *same* bytes — so the round trip covers both forms and the dedup. The two embedded slots come back byte for byte with their media type, the `image_bytes` payload is one copy rather than two, the two records point at the same offset, the record's hash is `hash_bytes` over those bytes, and `summarize_cluster_images` reports 3 images, 2 embedded, 1 distinct, 1 deduplicated both from what was written and from what was read back. A container whose `images` kind this build does not know reads with its paths and no bytes, which is the older container exactly; a record array shorter than the path array is refused with its own sentence rather than silently dropping a texture; and a record whose bytes run past the payload is named as such. `engine-content` builds the cube fixture and checks that the container carries the GLB's PNG — the same length the summary reports, starting with the PNG signature — while the fixture whose texture is an external file reports zero embedded bytes and keeps its path. The picture itself is pinned end to end in `engine-view`'s test ([apps](apps.md)).

## Built textures: where each image's texture is

**The derivative arrived on 2026-09-24** ([texture](texture.md)), and it took the step the
paragraph above prepared for: every image a material samples is built into a block-compressed,
mipmapped `.tex` at `<ddc>/textures/<key>.tex`, keyed by the content hash of the image's encoded
bytes and its build options, and a container now says where each one is.

**Section kind 32, `textures`**, is one `ClusterFileTexture` per image, parallel to `image_paths`
and to `images`, and written for every mesh (empty when it has no images), so a container's
section list is still the format's. The record is 24 bytes: the texture's cache key, the source hash
the key was taken over, the packed build options (`texture::pack_texture_options`, never zero for an
image a slot names; zero means no slot does and nothing is built) and the roles — which material
slots name the image. The records are **not this module's to interpret**: it stores and checks them
(24-byte elements, one per image path, or the file is refused with its own sentence), and
`domain/texture`'s `fill_cluster_texture_records` fills them. The streaming reader's resident read
carries them, because the texture upload reads them at load.

**An image named by path records its options and no key.** The container's own key covers the glTF
and its buffers (`assets::source_mesh_hash`), not the images beside it — which is what lets a
texture be repainted without rebuilding the mesh — so a key taken over a file's bytes when the
container was built would go stale under the same container key, and the container would be a
function of something its key does not cover. Readers hash the file as it is and take the key from
the recorded options. An image the container carries records both, and they are what the renderer
looks for.

**The cache.** `k_cluster_cache_version` went to **14**: an entry built at 13 has no records, so the
renderer would draw it by decoding its images forever and `engine-content build-all` would skip it
forever, its identity still matching. Its geometry sections are byte-identical to what a build makes
now, so the two determinism tables moved in exactly the rows that say so: the section list grew by
row 32 (empty, `hash_bytes` of nothing), which moves each fixture's content hash, and
`apps/engine_content`'s row 15 carries the new build key.

**Testing (textures).** `cluster_file_tests.cpp`: three records — a file's with options and no key,
two embedded ones with a key — round-trip field by field through a full read and through the
streaming reader's resident read; the section is 24-byte elements, one per image; a file whose
`textures` kind this build would not recognize reads with no records and all its paths; and records
that disagree with the paths about how many images there are are refused.

## How a material samples its images

**Why it is here.** Until cache version 15 a container said which image each material slot names
and nothing about how the slot reads it, so the renderer clamped everything, sampled it linearly,
and a brick texture authored to tile eight times across a 10 m wall drew once, stretched — the
ruined-wall kits of [07 §7.7](../plan/07-content-pipeline.md#77-ml-asset-generation-novelty-content)
could not be built. glTF says it in two places: the **sampler** is on the texture (`wrapS`, `wrapT`,
`magFilter`, `minFilter`), and `KHR_texture_transform` is on the **reference** to it (offset,
rotation, scale, per slot), so one image can tile three times as a base colour and be clamped as an
occlusion map in the same material.

**`material_sampling.h`** keeps them in the form the engine reads: `TextureSampler` (a
`TextureWrap` — repeat, mirrored repeat, clamp to edge — for s and t, and a `TextureFilter` —
linear or nearest — for magnification, minification and the blend between levels),
`TextureTransform` (offset, rotation, scale; `identity()`), and `TextureSlotSampling`, the two
together for one slot, indexed by `k_slot_base_color`, `k_slot_metallic_roughness`,
`k_slot_normal`, `k_slot_occlusion`, `k_slot_emissive`. The types are this module's rather than
`assets`' because the container carries them and `assets` depends on `geometry`. **Zero is the glTF
default**: `pack_texture_sampler` puts the sampler in one word (bits 0–1 wrap s, 2–3 wrap t, 4, 5
and 6 nearest magnification, minification and mip), and the default — repeat both ways, linear
throughout — packs to 0; `unpack_texture_sampler` refuses a wrap value or a bit it does not know and
leaves the default. glTF's `NEAREST` and `LINEAR` minification filters ask for no mip chain; the
engine does not do that (the content build always makes the chain, and level 0 alone aliases), so
they read with a linear blend between levels, as an undefined filter does.

**Section kind 34, `generator`**, is what made a generated mesh ([flora](flora.md#the-build); the mesh-generator registry, [assets](assets.md#generated-meshes)): three NUL-terminated strings back to back — the generator (`flora`), what it made (`date_palm`) and the canonical JSON of the parameters it made it from — in `ClusterFileData::generator`, `generator_kind` and `generator_params`, which `engine-content info` prints as `generator`. **Unlike every section before it, it is written only when there is something to say**: an imported mesh's container is the same bytes it was before the section existed, so no golden table, cache entry or `k_cluster_cache_version` moved for it. A section that does not hold three strings is refused; a file without it reads with all three empty; the streaming reader's resident read carries it.

**Section kind 33, `material_sampling`**, is one `ClusterFileMaterialSampling` per material,
parallel to `materials`: five 24-byte slot records (the sampler word, then the transform's five
floats) and the occlusion strength — glTF's `occlusionTexture.strength`, for which the 64-byte
material record has no word left — in 128 bytes. A section of its own rather than a change to
`ClusterFileMaterial`, which is a GPU record every container carries and whose layout is therefore
the format's. It is written for every mesh, empty when there are no materials; records that disagree
with the materials about how many there are are refused with their own sentence; the streaming
reader's resident read carries it. **A container without it reads with no records**, and
`cluster_material_sampling(data, material)` answers every slot of it with the glTF defaults — repeat,
linear, no transform, strength 1 — which is what glTF says a texture with no sampler and no
transform reads as. `encode_material_sampling` and `decode_material_sampling` convert, and the
decoder gives a slot whose word it cannot read the default sampler rather than failing the material:
a newer build's bits are its own business. Both of the apps' container writers
(`engine-content build` and engine-view's own cache writer) write it from `assets::Material` with
the same call, because they share cache entries byte for byte.

**The images' records follow the samplers.** `texture::fill_cluster_texture_records` reads section
33 to decide what the mip filter reads past each image's edges — the wrap every slot naming the image
agrees on, clamp where they disagree ([texture](texture.md#the-mip-chain)) — and that goes into
the record's options, so section 32's bytes moved too for every image whose samplers repeat, which
is every image of a glTF that names no sampler.

**The cache.** `k_cluster_cache_version` went to **15**: an entry built at 14 carries no sampling
records, so the renderer would draw it with the defaults whatever the source said — a clamped decal
repeating, a tiling texture transformed by nothing — and its texture records name textures whose
mips were filtered with clamped edges. Its geometry sections are byte-identical to what a build
makes now. The determinism tables moved in exactly the rows that say so: this module's fixture
gained one non-default record, so row 33 is new and pins the record's bytes, and the two content
hashes moved with the section table; `apps/engine_content`'s fixture moved row 15 (the build key over
the new version) and gained row 33 (its materials' default records). No other row moved.

**Testing (sampling).** `cluster_file_tests.cpp`: a mirrored, clamped, nearest base colour with every
transform field set and a normal map with a transform of its own round-trip through a full read and
the resident read; the default record's sampler words are zero; the section is 128-byte elements,
one per material; a file whose kind 33 this build would not recognize reads with no records and
every slot at the defaults; records that disagree with the materials are refused; all 72
combinations of the sampler word round-trip, and a wrap value of 3 or an unknown bit is refused and
decodes to the default. `domain/assets/tests/sampler_tests.cpp` takes the same records from a glTF
through the container and back ([assets](assets.md)).

## Texture coordinates in metres: what a half float holds

**Measured and proposed, not changed** (R236 stage A, 2026-11-27; the Toronto proof of concept's gap G-T11). A vertex's UV reaches the card as two IEEE binary16 halves (`VertexAttributes::uv_half2`, written by the builders, read by `decode_half2` in every reader). A half has ten bits of mantissa, so its step doubles with every power of two of the value, and a coordinate in metres loses precision with its distance from the origin of the mesh's UVs:

| UV magnitude | step | worst rounding |
|---|---|---|
| 1 to 2 | 0.98 mm | 0.49 mm |
| 8 to 16 | 7.8 mm | 3.9 mm |
| 32 to 64 | 31 mm | 16 mm |
| 128 to 256 | 0.125 m | 62 mm |
| 256 to 512 (the top of a 300 m tower) | 0.25 m | 0.125 m |
| 2048 to 4096 | 2 m | 1 m |
| past 65 504 | infinity | |

The table is the format's arithmetic (a step is 2^(e-10) for a value in [2^e, 2^(e+1))), not a sample. At the top of a 300 m tower a coordinate in metres is off by up to an eighth of a metre, 4 % of a 3 m limestone tile, different at each vertex: the pattern swims across a face. It does not show in the Toronto stills because shared vertices round alike (the session measured a uniform stretch of 0.05 %), but it rules out coordinates in metres on any large mesh.

The options, with what each costs:

1. **Keep the halves** and keep authored coordinates in repeats from a local origin. Free; it is what every asset in the tree does. A city's facades no longer need coordinates in metres at all: the projection by the surface's facing ([renderer](renderer.md#a-material-mapped-by-its-surfaces-facing)) computes its coordinates from the positions, which are on the mesh's 16-bit grid (0.23 mm a step over 15 m, 4.6 mm over 300 m), and stores none.
2. **A 16-bit grid per mesh, as positions have** (`quantize_positions`): the UVs as two unorm16 over the mesh's own UV bounds, the origin and the step in `gfx::MeshDesc`. The same four bytes a vertex; the error is the mesh's UV range over 65 535, the same everywhere on it — 2.3 mm at worst over a 300 m range — instead of growing towards one end. It costs a section (kinds are append-only: the next free kind, or the attribute record redefined, which bumps `k_cluster_cache_version` and rebuilds every container in every derived-data root, the forest staging's included), 16 bytes a mesh in a GPU-mirrored struct with its size table, one multiply-add a component in every reader of a UV (the resolve, its gradients, the tangent frame, the traced hit, the water's view, the bounce, the path tracer, the alpha-tested rasterizers, the micromap bake), and a merge that keeps one grid per mesh as positions do (`merge_cluster_meshes`).
3. **Halves from an origin per cluster**: a cluster's UVs span a few metres, so a half's step there is millimetres. Eight bytes a cluster (`ClusterDesc` is GPU-mirrored and pinned), a second origin in every reader, and simplification that merges clusters must re-origin their UVs.
4. **Floats**: eight bytes a vertex instead of four, on the stream every pixel reads.

**Recommendation**: option 1 now — the projection takes the city's case away from stored coordinates — and option 2, the grid per mesh, the first time an asset that must carry authored coordinates over a large extent is measured needing it, in one change with its version bump, flown by the coordinator on the staging. No format moves in this stage.
## Canonical vertex identity

**Why a vertex needs a name.** The character system binds a dense render surface to a coarse control cage and will ship authoring sidecars beside a base mesh — bindings, region membership, corrective residuals — and every one of them names vertices. Until cluster cache version 12 the only name a built vertex had was `vertex_source`: the index the weld gave it. That index changes whenever the weld's input does (a re-export that reorders the file, a UV repair that folds two corners together, a stream added to the weld key), and after a merge it is not even one number — each part's is shifted into its own range of a doubled source. The torso reviews' conclusion was that an id stream in the weld key is needed before any sidecar survives the content build ([07 §7.11](../plan/07-content-pipeline.md#711-characters), "identity has to survive the weld"). This is that stream.

**What an id names: the control level.** An id names the **point of the canonical base** a vertex stands for. The two sides of a UV seam, a hard shading edge, and a skin or morph split are one point and carry one id; two points of the base that merely touch — closed lips, a module's boundary loop against the body's — are two and carry two. Bindings live one level finer, on the refined vertices of the base's limit surface ([below](#limit-surfaces-and-surface-bindings)), and a refined name is a different kind of name: it is a function of control names through the refinement rule, which is why the plan makes that rule part of the base's contract. This stream is the control half; the refined half waits for the limit-surface pass.

**Where the ids come from.** `ClusterMesh::vertex_ids` (one `u32` per cluster vertex, parallel to `vertices`) and `vertex_id_source`, filled from `AttributeSource::vertex_ids` through `vertex_source` like every other per-vertex stream. The importer ([assets](assets.md#canonical-vertex-ids)) fills the source, in this order of preference:

1. **Authored** (`VertexIdSource::authored`): the glTF attribute `_CANONICAL_ID` on the primitive. A primitive without it in a file where others carry it gets `k_no_vertex_id` (0xFFFFFFFF, reserved) on each of its vertices, which to the weld is "no identity": those vertices merge on their other attributes exactly as before ids existed, and never into a named one.
2. **Derived** (`VertexIdSource::position_weld`): the base's own rule for a mesh nobody named, `position_weld_ids`. **The id is the index of the vertex's position in a position weld of the source**, where the weld's output is ordered by the positions themselves: lexicographically by x, then y, then z, numerically, with −0 and +0 one position. So every duplicate at one position — the two sides of a UV seam, a per-face split — shares an id, the ids are dense (0 to the number of distinct positions minus one), and they are a function of the **set** of positions alone: the same mesh with its vertices in another order gets the same id at every position, which is what lets a sidecar written against one export survive a re-export that only reordered it. It runs at import, over every vertex the import produced and before the UV repair or the weld, so an id is a function of the source and nothing else. Sorted rather than hashed, so nothing depends on a table's iteration order.

The derivation rule is part of the `VertexIdSource` value — `position_weld` means rule 1 — so a change to the rule takes a new value and a file keyed on the old ids is told rather than silently wrong. What the derived rule cannot do is survive an edit to the base's own mesh: moving, adding or removing a vertex re-ranks every position after it. A base whose sidecars must outlive its own edits authors its ids; the derived rule is what a mesh gets when nobody did.

**The weld keys on the id**, as one more four-byte stream of meshoptimizer's multi-stream remap beside the position, normal, UV, binding and morph key: two vertices with different ids never merge, and equal ids with equal attributes merge as before — an id permits a merge the other streams agree on, it never forces one. `weld_vertices` compacts the stream with the others, so every welded vertex carries the id of every source vertex it stands for; `assets::weld_vertices` hands it over, which is the one call both builders make ([assets](assets.md#the-weld)). **A derived id never splits anything**, because it is a function of the position the weld already keys on — and that is measured rather than argued: all thirteen Khronos samples built at version 11 and at version 12 have **byte-identical geometry sections**; the only sections that differ are 15 (the build key, which carries the version), 30 and 31.

**Through the pipeline.** The stream reaches every cluster copy of a vertex, on every LOD level, through `vertex_source` (`fill_cluster_attributes`), and `validate_clusters` checks the contract itself: the stream is parallel to the vertices, its source is named, and **every copy of one source vertex carries one id**. `merge_cluster_lod` joins the parts of one mesh, which share one id space, so it concatenates the streams unchanged and refuses parts that disagree about the source. `merge_cluster_meshes` joins separate meshes, which have separate id spaces, so it concatenates the streams, fills a mesh that has none with `k_no_vertex_id`, and records each mesh's source on `ClusterMeshPart::vertex_id_source` — the same split the skin palette and the morph channels get, for the same reason. `build_cluster_pages` permutes the stream with its vertices, so a page's ids are one contiguous run of it; they are **not** counted in `cluster_page_bytes`, because nothing on the GPU reads them, so a mesh's page layout is the same with the stream as without it.

**The LOD builder does not merge them back: `id_seams`.** Permissive simplification would undo the weld's care at the first coarse level for ids exactly as for skin weights and morph deltas, so `ClusterLodOptions::id_seams` (default `protect`, part of `cluster_cache_key`) tags every vertex whose id differs from its position twin's. It is free on every mesh without authored ids — no two coincident vertices ever disagree about a derived id — and on a mesh with them it is measured (`vertex_id_tests.cpp`, its `MESSAGE` lines; a grid on a gentle height field with its middle column split, the two copies identical but for their ids, counting triangles on any level that use one side's copy with a corner on the other side):

| Split | Split vertices | `id_seams = protect` | `none` |
|---|---|---|---|
| border to border, 65 × 65 (flat) | 65 | 185 clusters, **0** crossing | 181 clusters, 0 crossing |
| a slit closed at both ends, 65 × 65 | 31 | 181 clusters, **0** crossing | 181 clusters, 12 crossing |
| a slit closed at both ends, 129 × 129 | 63 | 726 clusters, **5** crossing | 723 clusters, 27 crossing |

The clean seam does not cross either way: meshoptimizer routes a collapse's wedges along the seam's edge loops (`getComplexTarget`) whether or not the vertices are tagged. The slit — closed lips — is where it matters, because an untagged split vertex is `Kind_Complex` to permissive simplification and a collapse near the slit's end hands one lip's triangles the other lip's vertex. `protect` is **not absolute** at a slit's end: on the larger grid a manifold vertex beside the end may still collapse onto one lip's copy, which no tag on the copies can prevent (`kCanCollapse[Manifold][*]` is all ones: a manifold vertex may collapse onto any kind), and 5 of 27 crossings remain. A stronger rule on the split vertices (`lock`) would not reach it either, since the vertex that moves is not one of them. Tagging the vertices around a split's ends is the next step if a real base shows it, and it is recorded as a follow-up rather than assumed.

**In the container.** Two more append-only kinds, the next free numbers: **30 `vertex_ids`** (one `u32` per cluster vertex, parallel to `vertices`) and **31 `vertex_id_scalars`** (`u32` words: [0] the `VertexIdSource`; a reader takes the words it knows and ignores any a newer build appends). Two sections for the reason `skin` and `skin_scalars` are two: one fixed-size element per section, and the ids are a per-vertex stream a page's slice of is one run of while the word is not. Both are written for every mesh, empty and `none` when it has no ids. A file from before they existed reads as a mesh with no ids; ids with no source are refused, the way bindings with no palette are; a source value this build does not know — a later rule — is kept as the number it is, so a caller sees it is not the id space it expects. `ClusterFileReader` treats 30 as a paged stream (a resident read leaves it empty, `range()` reaches it) and 31 as resident. **`k_cluster_cache_version` is 12**: an entry built at 11 has no ids, so nothing written beside the mesh can be resolved against it, and one built from a source with authored ids was welded without them.

**What it costs.** Four bytes a cluster vertex, in the container and in a loaded mesh, and nothing on the GPU. `engine-content build` on the samples, version 11 against 12 (`msvc-debug`, the source named by an absolute path; bytes do not depend on the preset):

| Model | Cluster vertices | Container, version 11 | Version 12 | Growth |
|---|---|---|---|---|
| `FlightHelmet/FlightHelmet.gltf` | 144,735 | 5,336,552 | 5,915,556 | +10.8% |
| `SciFiHelmet/SciFiHelmet.gltf` | 36,652 | 1,347,048 | 1,493,716 | +10.9% |
| `Suzanne/Suzanne.gltf` | 5,283 | 199,736 | 220,932 | +10.6% |
| `MorphStressTest/MorphStressTest.glb` | 3,716 | 347,208 | 362,132 | +4.3% |
| `Fox/Fox.glb` | 1,045 | 74,008 | 78,260 | +5.7% |
| `RiggedFigure/RiggedFigure.glb` | 707 | 31,112 | 34,004 | +9.3% |
| `Lantern/Lantern.glb` | 10,084 | 9,691,800 | 9,732,196 | +0.4% |

About a tenth of a rigid, untextured container — the stream is a third the size of the float positions it sits beside — and next to nothing on a GLB whose container is its textures. The derivation is a sort of one 16-byte key per imported vertex, paid once per import: `geometry.vertex_ids.position_weld` in `engine_geometry_bench`, whose numbers are in the performance notes at the top of this page.

**What the samples say** (`engine-content stats`, the `identity` object — [apps](apps.md)). None of the Khronos files carries an authored id, so each is named by the position weld. A source vertex here is a distinct `vertex_source` entry, as `referenced_source_vertices` counts them, so a vertex two primitives share counts once per primitive:

| Model | Source vertices | Distinct ids | Sharing an id | Duplicates | Most on one id |
|---|---|---|---|---|---|
| Fox (skinned) | 434 | 290 | 262 | 144 | 6 |
| RiggedFigure (skinned) | 365 | 130 | 364 | 235 | 7 |
| AnimatedMorphCube | 24 | 8 | 24 | 16 | 3 |
| MorphPrimitivesTest | 30 | 25 | 10 | 5 | 2 |
| MorphStressTest | 1,528 | 1,224 | 568 | 304 | 3 |
| SimpleMorph | 3 | 3 | 0 | 0 | 1 |
| Suzanne | 2,012 | 2,012 | 0 | 0 | 1 |
| FlightHelmet | 55,392 | 47,561 | 15,356 | 7,831 | 5 |
| SciFiHelmet | 14,085 | 11,879 | 4,218 | 2,206 | 5 |

"Sharing" is an atlas number in its own right: with derived ids it counts every vertex a seam of any kind duplicated. On the Fox it is exactly the 262 `seam_vertices` the atlas statistic reports, because every duplicate there is a UV seam; on RiggedFigure, which is flat-shaded, it is nearly every vertex (364 of 365), because the per-face normals split every corner. MorphPrimitivesTest's two primitives share five points, which is its 10 and 5.

**Not yet.** No GPU side: nothing uploads the ids and no pass reads them, and the renderer exposes them on the host only (`renderer::mesh_vertex_ids`, [renderer](renderer.md)). No refinement-level ids: a binding names a refined vertex of the limit surface, and that name waits for the limit-surface pass that makes the refinement a content-build step. No sidecar format and no binding step that looks a vertex up by id — this is what they will stand on. `ids_at_several_positions` is a report, not a validator rule yet: an authored id at two positions is suspicious and is the first thing to look at, but whether it is an error is a character-validator decision ([09 §9.7](../plan/09-testing-profiling.md#97-character-validators)). And a derived id does not survive an edit to the base's own mesh, by design.

**Testing (vertex ids).** `vertex_id_tests.cpp` (`tools/dev.ps1 test -Filter geometry`): the rule names seven positions by rank with −0 as +0, the same 17 × 17 grid in a permuted order gets the same id at every position, and the ids are dense; a split grid written as a triangle soup welds to 81 vertices without the stream (the defect) and to 81 + 9 with it, every welded vertex carrying its corners' id and no id on two vertices, while a weld keyed on **derived** ids gives the same vertices and the same indices as one without; `build_clusters` gives every cluster copy its source's id and the validator refuses two copies that disagree, a short stream, ids with no source and a source with no ids; the LOD builder keeps the clean seam and the slits as the table above says, with every level's copies carrying their source's id, and a DAG built with derived ids is the DAG built with none; and `merge_cluster_lod`, `build_cluster_pages` and `merge_cluster_meshes` move each id with its vertex, paging's byte counts are the same with the stream and without, a scene of a mesh with ids and one without fills the second with `k_no_vertex_id` and names each part's source, and two parts disagreeing about the source are refused. `cluster_file_tests.cpp`: every container fixture carries derived ids and round-trips them; authored sparse ids round-trip with their source; both kinds renamed away read as a mesh with no ids; the scalars renamed away is refused; a source value of 3 is kept and named "unknown"; a stream one short is refused; a mesh with no ids writes both sections empty; the resident read leaves the stream empty but keeps its source; every page's slice of section 30 reads back by range; and `id_seams` moves the cache key. The glTF half and the Khronos samples are [assets](assets.md#canonical-vertex-ids)'.

## Limit surfaces and surface bindings

**What it is.** A deformable region's render surface does not follow its cage's triangles; it follows the cage's **Loop limit surface**, evaluated at a dense refinement, and every render vertex rides on that dense surface through a 10-byte **surface binding**. `build_loop_limit_surface` (`limit_surface.h`) takes a triangle control mesh's topology — no positions — and a level L from 0 to 4, and returns the level-L refinement (its triangles, and parent maps from each refined triangle to its control triangle and from each refined vertex to the control vertex, edge or face it came from) and the **limit operator**: a `CsrMatrix` of `u32` row offsets, `u32` columns and `f32` weights whose rows are refined vertices and whose columns are control vertices, mapping control positions to the limit positions of the refined vertices, with two **tangent operators** beside it. `apply` is the per-frame matvec. `bind_to_surface` (nearest points), `bind_from_records` (authored footpoints) and `apply_binding` (`surface_binding.h`) are the record's operations, each under one of three named footpoint-normal modes, and `surface_displacement` is the matvec a frame feeds the transfer: the operator applied to the nodes' displacement from the reference, never to the state.

**Why.** [05 §5.16](../plan/05-simulation.md#516-characters-at-run-time)'s 2026-09-23 addendum, item 3, and [07 §7.11](../plan/07-content-pipeline.md#711-characters)'s binding paragraph, from the neutral torso studies: resampling the cage's facets puts a crease at every cage edge (render edges crossing a cage edge had three to eleven times the median dihedral of those that did not), and cubic PN patches shade smoothly but jump 19° in geometric normal at patch edges and depend on vertex normals, which are not linear in the nodes, so their volume bias moves with the state. The plan therefore asks for an interpolant **linear in the nodes and G1** — a subdivision limit — evaluated **once** into a per-region sparse matrix, so that the per-frame cost is a small matvec and the per-vertex record stays a triangle, a point in it, an offset and a weight. Linearity is what makes the matrix possible at all: every limit point is a fixed combination of the control points, so the content-build step is composing stencils, and any state is one `apply` away.

**The rules, and the evidence they are the authoring side's.** The engine and the authoring tools must compute *the same surface to the float*, or a binding authored on one means something else on the other. So the masks, the numbering and the triangle order are the authoring side's exactly — the round-two engine response's §1.2 and the `loop_reference.py` the Blender side ran:

| | Rule |
|---|---|
| interior edge point | 3/8 (a + b) + 1/8 (c + d), c and d the vertices opposite the edge |
| boundary edge point | 1/2 (a + b) |
| interior vertex of valence n | (1 − nβ) v + β Σ nᵢ, β = (5/8 − (3/8 + ¼ cos(2π/n))²) / n, Loop's own |
| boundary vertex | ¾ v + ⅛ (l + r), l and r its boundary neighbours (Hoppe et al. 1994) |
| corner (tagged by the caller) | v, at every level and in the limit (Hoppe's corner rule) |
| limit, interior | (k v + Σ nᵢ) / (k + n), k = 3 / (8β) |
| limit, boundary | (l + 4 v + r) / 6: the uniform cubic B-spline of the boundary polygon |

An edge next to a boundary keeps the interior edge mask, as the reference does. A level keeps the previous level's vertices at their indices and appends one vertex per edge in lexicographic order of (min, max); a triangle (a, b, c) becomes (a, ab, ca), (b, bc, ab), (c, ca, bc), (ab, bc, ca). **Checked once, entry for entry**, against the matrices the authoring side exported for the neutral fixture's 121-node, 216-triangle top surface (converted from the packet to JSON in a scratchpad with Blender's Python — a one-off, because `tools/` has no Python and the packet is not the repository's): at levels 1, 2 and 3 the refined triangles are identical, the triangle parents are identical, every row has the same columns, and the weights agree to 4.0e-8 (9.1e-8 relative), which is the f32 rounding of the reference's doubles. The fixture's face list is a formula — a centre, five rings of 24, a fan and four strips (`ringed_disk_faces` in `tests/limit_fixtures.h`) — and was checked to be the packet's face list in the packet's order, so the tests generate it rather than carry data from outside the repository.

| Level | Refined vertices | Triangles | Nonzeros | Widest row | Mean row | Bytes (u32 offsets, u32 columns, f32 weights) |
|---|---:|---:|---:|---:|---:|---:|
| 1 | 457 | 864 | 4,177 | 27 | 9.14 | 35,248 |
| 2 | 1,777 | 3,456 | 19,393 | 28 | 10.91 | 162,256 |
| 3 | 7,009 | 13,824 | 83,233 | 28 | 11.88 | 693,904 |

The rows are **not** bounded by 12, the first estimate: the valence-24 pole's neighbourhood reaches 28, so the rows are variable-length and nothing assumes a width. The authoring side's 527,438-byte figure for level 3 assumed `u16` columns; the first cut keeps `u32` as it was asked for, and since the cage limit is 800 nodes ([ADR-0029](../adr/0029-deformable-volume-budgets.md)) `u16` would always do — a quarter of the bytes, to take when a measurement asks for it.

**How the operator is composed.** Level 0 is the identity; each step's rows are the previous level's rows combined by the vertex and edge rules; the limit rows combine the level-L rows by the limit masks. Every combination runs through a dense accumulator the width of the control mesh with its touched columns listed, in the stencil's own order, in double, and emits its columns ascending, so the result is the same on every run. The rows are rounded to f32 **once**, at the end, and each row's rounding residual goes on its largest entry, so a position row sums to 1 and a tangent row to 0 within 1e-7. Position weights are all positive, so nothing cancels and no entry is dropped; a tangent row drops what cancelled below 1e-10 of its largest entry, which f32 could not have represented beside it anyway. The input must be an oriented 2-manifold, boundaries allowed: an edge on three triangles, an edge two triangles wind the same way, a vertex joining two fans, a repeated corner and an index out of range are each refused with their own sentence, and a vertex nothing uses stays where it is. The masks' cosines and sines (Loop's beta, the eigenvector masks, the boundary tangent's cotangent) are still the C library's, so the operator is the platform's in its last bits until T370 moves them to `engine::det` ([the same bytes from every toolchain](#the-same-bytes-from-every-toolchain)).

**Normals are emitted as two tangent operators, and the binding does not use them.** A limit normal is a normalized cross product, which is not linear in the nodes, so what the build emits is what *is* linear: `tangent_u` and `tangent_v`, whose cross product (`limit_normals`) is the exact limit normal at each refined vertex. At an interior vertex they are Loop's eigenvector masks Σ cos(2πi/n) pᵢ and Σ sin(2πi/n) pᵢ over the counter-clockwise one-ring. At a boundary vertex with k faces, its ring p₀ … p_k counter-clockwise from one boundary neighbour to the other, the along-boundary tangent is p₀ − p_k (eigenvalue ½, the B-spline's), and the cross-boundary one had to be **derived for these rules**, since they are Hoppe's vertex rules with the standard edge mask next to the boundary. On the local subdivision matrix over (v, p₀ … p_k), the interior neighbours' columns force a left eigenvector of the form a v + b (p₀ + p_k) + Σᵢ₌₁ᵏ⁻¹ sin(iθ) pᵢ, θ = π/k, with eigenvalue 3/8 + ¼ cos θ, and the columns of p₀ and of v then give

> b = (3 cot(θ/2) + sin θ (2 cos θ − 3)) / ((2 cos θ − 5)(2 cos θ + 1)), a = b (2 cos θ − 1) − sin θ

— proportional to −2v − (p₀ + p₃) + 2(p₁ + p₂) for the regular k = 3, and p₁ − v for k = 2 — while a single face (k = 1) has p₀ + p₁ − 2v with eigenvalue ¼. The tests check every mask for k = 1 to 7 is an eigenvector of the rules *as implemented*: one level finer, each tangent is exactly its eigenvalue times the coarser one. Exact normals cost two more matvecs of about the operator's width and a normalization a vertex (the `geometry.limit.normals.fixture` row below). Since 2026-09-24 they are what the binding's offsets are transported along — **the footpoint normal is the limit normal interpolated at the footpoint** (below, "The footpoint normal") — and they also serve validation, since the plan's "normal deviation from the limit surface" row needs the limit normal as its reference, and a dense surface drawn on its own. On a neutral dome on the fixture's topology (80 mm high over the 70 × 86 mm footprint) at level 3, the triangle normals are within 4.8° of their corners' limit normals.

**Where "G1" stops.** Loop's limit is tangent-plane continuous at every interior vertex, including the valence-24 pole, where it is flat — a known weakness of high valences, and a cage change rather than a binding one. At a boundary vertex with k faces these rules' cross-boundary eigenvalues are 3/8 + ¼ cos(mπ/k) for m = 1 … k − 1, beside the boundary curve's ½, and the tangent plane is spanned by the first cross eigenvector and the curve's tangent only while the *second* stays below ½: it does for k ≤ 5, ties at k = 6 (where ½ becomes a defective eigenvalue) and exceeds it beyond, and there the surface is not G1 — the reason later schemes, Biermann, Levin and Zorin 2000 among them, changed the boundary rules. Refinement only ever adds regular boundary vertices (k = 3), so this is a property of the **control** boundary, which `LoopLimitSurface::max_boundary_faces` reports; the fixture's rim is regular everywhere. The rules stay as they are because the authoring side's are these, and a control boundary vertex with six or more faces is a content fault a validator should name.

**The binding record.** `SurfaceBinding` is the plan's proposed 10 bytes, five `u16` and no padding: the refined triangle, two barycentric weights in 1/65535 (the third is what they leave), an IEEE half-float **normal offset** in the positions' units, and a blend **weight** in 1/65535. The `u16` triangle caps a region's refined surface at 65,536 triangles — 1,024 control triangles at level 3, 4,096 at level 2. The fixture's 13,824 fit; **an 800-node cage's whole closed surface at level 3 (102,400) does not**, and `surface_binding_can_represent` is the check: `bind_to_surface` refuses rather than wrapping, because the no-hidden-limits rule ([11 §11.6](../plan/11-performance-principles.md#116-no-hidden-limits)) has no wider record to fall back to yet. `validate_surface_bindings` is the load-time check of records that came from outside. The record does not say which footpoint normal its offset is along: that is one **mode** per record set, carried by the set's owner (a tissue definition's binding, [tissue](tissue.md)), and every operation below takes it.

### The footpoint normal: three modes, one agreed rule

The offset h transports along a **footpoint normal**, and until 2026-09-24 the engine and the authoring side used different ones without either saying so: the engine the footpoint triangle's facet normal, the authoring side (since study016) the normalized barycentric interpolation of the dense surface's area-weighted vertex normals, and the plan a third, the limit surface's normal interpolated at the footpoint. On study019 the first two differ by up to 5.65° at the reference and 0.163 mm in the supine picture. So the rule is now one of three named **`NormalMode`s**, spelled as the round-five closure agreed them and never substituted for one another:

| Mode | The footpoint normal |
|---|---|
| `triangle` | the footpoint triangle's own unit normal: piecewise constant, so two vertices with one offset either side of a refined edge part by h times the change of that edge's dihedral |
| `interpolated-vertex-area-weighted` | normalize Σ bₖ nₖ, nₖ the unit sum of the cross products of the refined triangles around corner k: study019's, kept so its records mean what they meant |
| `limit-interpolated` | normalize Σ bₖ nₖ, nₖ the corner's unit **limit** normal: **the plan's rule** (05 §5.16, 2026-09-23 addendum item 3) |

**The limit-interpolated rule, exactly as agreed with the authoring side** (coordinator, 2026-09-24): evaluate the tangent operators Tu and Tv at the dense vertices; normalize each tangent; a vertex is degenerate when either tangent is zero or not finite, or when the cross product of the unit tangents has a norm — a dimensionless sine — of at most `k_normal_degenerate_sine` (1e-6); a valid vertex normal is that cross product normalized; interpolate the corners' unit normals barycentrically at the footpoint and renormalize, the footpoint normal being degenerate at an interpolated length of at most `k_normal_interpolated_length` (1e-6). Orientation is the winding's — the side counter-clockwise faces — and never a flip toward a camera; every threshold is dimensionless, so a uniformly scaled cage binds and moves the same way (the tests check it bit for bit at power-of-two scales). A tangent is judged by the same words at a state — zero or not finite, and nothing shorter counts as zero — and every length the rule takes is scale-robust: where a squared length would leave f32's range (a tangent under about 1e-19 of its unit, or over 1e19), the vectors are first scaled by the power of two that brings them into it, which is exact, so the decision and the direction are the same at every scale and, inside the range, the same bits as without it. Both are since 2026-09-24 ("The expansion measured a short state as no state", below).

**Degeneracy is two different things, and the rule treats them differently.** At the **reference**, a degenerate normal is **invalid**: it is not invented, it is reported — `BindingFrame::invalid_normals`, `SurfaceBindReport::invalid_normals` — and a tissue validator turns that into an error naming the vertex. At a **state**, a degenerate normal **falls back to its reference**: a vertex whose tangents collapse keeps its reference vertex normal (`BindingFrame::fallback_normals`), and a footpoint whose interpolation cancels keeps its reference footpoint normal, so the offset is carried rigidly rather than dropped. The historical modes get the same two rules, with a threshold relative to the reference length because their vectors have units (`k_normal_degenerate_ratio`, 1e-6): a facet in `triangle` mode, an area-weighted vertex sum. **A collapsed footpoint triangle is not a degenerate interpolated normal**: in the interpolated modes its corners keep their other incident triangles, or their tangents, and the normal turns as it should (the authoring side's isolated-collapse fixture: facet normal zero, smooth footpoint normal +z); only `triangle` mode falls back there. The tests exercise each case on its own: an exact face collapse with valid neighbours, a tangent collapse, an interpolation that cancels, and invalid reference tangents.

**`evaluate_binding_frame`** evaluates what one state needs besides the records: the reference surface, the displacement, and for the interpolated modes the reference unit normals and their change, per refined vertex. `footpoint_normal` and `footpoint_normal_change` give one record's reference normal and its change exactly as the transfer computes them, which is what the volume report's projection diagnostic and `engine-content limit-dump` read.

**`bind_to_surface`** finds each render vertex's nearest point on the refined surface at the reference state — a median-split BVH over the triangles, the closest point on a triangle in double (Ericson's Voronoi regions), ties to the lower triangle index so the answer is a function of the input and not of the tree — and records the triangle, the barycentrics and the signed offset h = (p − q) · N along the **mode's** footpoint normal. In `triangle` mode the nearest point on a triangle's interior makes p − q parallel to N, and the record reconstructs the vertex; in the interpolated modes N is not the facet's normal, so the part of p − q across it — the **tangential residual**, `SurfaceBindReport::max_tangential_residual` — is not carried (120 µm for points 3 mm off the test dome; 3.93 mm on study019's authored footpoints, which were chart-regularized), and a rigid motion carries such a vertex to within (R − I) times its residual rather than exactly. The residual is the authoring side's too ("measured, not transported"). A binder that solves for the point whose interpolated normal passes through the vertex is a later feature.

**`bind_from_records`** is how an authored binding enters the engine: it packs the authoring side's own footpoints — triangle, barycentrics, weight and, when given, the offset — rather than searching for nearest points, because a nearest-point binder has no chart regularization and reproduces the reversed images the authoring side's regularization removed (8 on study019's first seed). An authored offset is kept and compared with the one measured along the mode's normal (`max_offset_disagreement`); barycentrics must be a point of the triangle (finite, none below −1e-6, summing to one within 1e-5) and are renormalized; a zero-weight footpoint is packed too, inert, so a re-export keeps it.

**`check_binding_images`** is the image-orientation row the plan names: a render triangle whose corners are all bound maps to the triangle of their footpoints on the refined surface at the reference, and a reversed image — normal against the render triangle's — is named. Its deviation is the angle between the two normals: p50 7.3°, p95 14.5°, max 45.2° over study019's 986 fully weighted triangles of one side, none reversed.

**What both binders report.** They **report**, rather than refuse, a vertex whose footpoint lies on the surface's boundary (a boundary edge or vertex: the vertex is beyond the surface, and its offset is not along the line to its footpoint), one whose |h| exceeds a caller's limit and one whose reference footpoint normal is invalid, and they measure what the packing costs: `max_quantization_error` is the distance between the exact footpoint plus offset and what the record decodes to. On the dome, 400 vertices up to 3 mm off the surface decode to within 0.95 µm, nearly all of it the half float's 2⁻¹¹ relative step (a barycentric step is 0.04 µm at the level-3 pitch); on study019's active offsets (up to 12.4 mm) 3.69 µm; at the 66 mm largest residual the authoring side measured, the half float's step is 61 µm and its rounding up to 30 µm. A half float is a relative step only down to 6.1e-5 of the positions' unit and an absolute one below, so an offset should be stored in a unit near the region's size — metres for a body. `bind_to_surface` does not search for a vertex of weight 0 at all.

**`apply_binding`** is the displacement transfer

> out = base + w · ( D(f) + h · (N(state)(f) − N(ref)(f)) ),   D = L (x_state − x_ref)

with L the limit operator, x the cage's nodes, S_ref = L x_ref the refined surface at the paired reference observation, D its displacement (`surface_displacement`: the nodes subtracted first, then one `apply`), f the footpoint, and N the footpoint normal of the record set's mode. `BindingTerms` selects the whole transfer, the displacement alone (the offsets taken as zero) or the offset term alone (the displacement taken as zero, the normal's change kept): the volume report's decomposition, from the transfer's own code rather than an imitation of it. The mode and the terms are template parameters of the vertex loop, chosen once outside it. It moves the observed base by the surface's **change** and never puts the region's surface in its place, so the reference state gives back the base — bit for bit, as the next paragraph explains — whatever the binding's error, and the offset transports as h times the *change* of the normal — the declared linearization 07 §7.11 asks for, never an absolute offset along the current normal. What the tests pin: a weight of 0 is a **select** of the base's own bits, not an arithmetic identity, so the torso outside a region and a seam two modules share are the base bitwise whatever the cage does and whichever module runs first; at weight 1 a 40° turn and a 37 cm move of the cage carry bound vertices rigidly to 0.08 µm on the surface and 0.56 µm at 0.5 to 3 mm off it in `triangle` mode (`msvc-debug`) — within twice the record's own quantization, as the algebra says (the error is (R − I) times the reconstruction error) — and to 91 µm in the interpolated modes, where the nearest-point binder's tangential residual (up to 120 µm there) is the reconstruction error; with zero offsets a midpoint state gives the midpoint output to 0.006 µm even with every node pushed at random by up to 15 mm. The offset term is not linear, and is second order in how far the normals turn: 2 mm offsets on smooth sag states (30 mm at the centre, nothing at the rim) leave the midpoint 65 µm from the average at p95 and 160 µm at worst, the same order as the authoring side's 0.114 / 0.229 mm on its own states. The half-float offset is decoded without a branch (a shift and one multiply by 2¹¹², Giesen's form), exact on every finite half. In `triangle` mode the reference triangle's cross product, its change and the state's own facet (for the degeneracy test) are recomputed per vertex; in the interpolated modes the per-vertex normals and their change are a per-frame field over the refined vertices (`evaluate_binding_frame`, or `limit_normal_changes` and `area_weighted_normal_changes` for a pass that keeps its own buffers), and the vertex loop interpolates three of each. `out` may be the base itself.

**Why the transfer is written in the displacement form, and must stay so.** "The base at the reference" is only bitwise if every change the transfer computes is *exactly* zero when the nodes have not moved, and a difference of two evaluations is not, once a compiler may fuse a multiply into the subtraction after it. Until 2026-09-24 the transfer took the surface at the state, S_state = L x_state, and subtracted two footpoint normals, n(S_state) − n(S_ref), each a cross product times 1/|c|. At the reference the two are the same bits, and the difference was zero on MSVC (no contraction under /fp:precise), on Clang (its default, -ffp-contract=on, fuses only within one source expression, and the product and the difference were in different inlined functions) and on the v2 server (no FMA at all). GCC 13 at x86-64-v3 contracts across inlined code by default for C++ (-ffp-contract=fast; the ISO-mode default of *off* applies to C only), and it fused one normal's final multiply into the subtraction (`vfmsub132ps` in the object code): fma(c, 1/|c|, −round(c · 1/|c|)) is that product's rounding error, up to 2⁻²⁵ of a unit vector, and h times it — about 1e-10 m at a 4 mm offset — moved one vertex in 300 at rest, a coordinate small enough for that to be over half its ulp (`linux-gcc-release`, "at the reference state every vertex is its base", 299 == 300, from 728ea9a). The authoring side reproduces the transfer algebraically to 6.7e-16 m, and the validator row "base bitwise where the weight is zero and at the reference" depends on the engine meaning it, so the fix is in the construction, not the comparison. **Nothing the transfer computes is a difference of two evaluations; every change is a product with the displacement.** The nodes are subtracted before the operator: x − x is +0, and every product in L · 0 has a zero factor. The normal's change is expanded, with c the reference's cross product of edges e, g the edges' displacements, dc = e₁ × g₂ + g₁ × e₂ + g₁ × g₂ and dq = dc · (2c + dc) = |c + dc|² − |c|²:

> n(c + dc) − n(c) = dc / |c + dc| + c · ( −dq (1/|c + dc|) / (|c| (|c| + |c + dc|)) )

At the reference every term has an exact zero factor, and a multiply or fused multiply-add with a zero factor is exact. So the term is zero however a compiler contracts it, and also on the GPU, where this transfer is headed (the pass over the deformed-vertex pool), where `rsqrt` is not correctly rounded and nothing can be kept from inlining. That last point is why this was chosen over the other fix considered, evaluating both normals through one function the compiler may not inline so that both sides round alike. The expansion is exact in the reals and no intermediate is more than quadratic in |c|. Its one cost is relative accuracy where a footpoint triangle is squashed, since dc then nearly cancels c: the normal's rounding grows as the area ratio, about 6e-7 rad at a tenth of the area — and past a point it has no accuracy left at all, which is why, since 2026-09-24, a state under a quarter of its reference's length takes the direct difference instead ("The expansion measured a short state as no state", below). Two selects finish the guarantee. An offset of zero skips the normal term rather than multiplying it by zero, and a zero step leaves the base's own bits, since IEEE −0 + 0 is +0 and a mirrored mesh's midline is −0. A footpoint triangle collapsed to nothing now keeps its reference normal, the limit of a uniform shrink; the first form took its normal as zero. A side effect worth having: S_ref may be stored rather than evaluated, built by another compiler or on another machine, because nothing subtracts a fresh evaluation from it. Put the old normal difference back and GCC 13 at x86-64-v3 changes all 2,000 sensitive vertices of the test below on both of its surfaces. **Do not "simplify" it back.**

**Every normalization is written this way, not only the facet's** (2026-09-24, with the three modes). The expansion is `unit_normal_change(c, dc, …)`, and the interpolated modes chain it: in `limit-interpolated` each unit tangent's change, the unit tangents' cross product's change and the vertex normal's change are each one, and the footpoint's interpolation of the vertex normals is another; in `interpolated-vertex-area-weighted` the vertex sum's change is the sum of its triangles' dc, and the interpolation is again one. So every change on the way from the nodes to the footpoint normal is a product with the displacement — or, for a state shorter than a quarter of its reference, the direct difference of the next paragraph, which a select makes exactly zero at the reference just the same — and ADR-0035 turning contraction off tree-wide is a second guarantee rather than the only one. **One lesson cost a test run to learn: judge degeneracy on the state vector itself, never on the expansion's |c + dc|.** Near a collapse, dc nearly cancels c and the expansion's |c|² + dq keeps about 1e-7 of |c|² as rounding noise, which reads as a live state; a triangle whose three corners met exactly was called live and given a direction made of noise. The degeneracy tests therefore look at the state directly — the state's own corners for a facet, the state's own sums for an area-weighted vertex, the state's own tangents and their unit cross product for a limit vertex, the interpolation m + dm for a footpoint — and those are, at the reference, the reference's own bits (r + 0 is r), so the test's answer there is the reference's validity and the change is still the expansion's exact zero.

**The expansion measured a short state as no state, and kept the reference normal for it silently** (found 2026-09-24 by the D8 comparison: the authoring side's audit of the `triangle`-mode dump, and the standalone function cases below). Judging the state directly was only half of that lesson. The expansion still *measured* the state, as |c|² + dq, and in f32 that sum keeps about 1e-7 of |c|² as rounding: a state vector shorter than about 3e-4 of its reference came out of it with length zero, and a somewhat longer one with a length of the wrong size. The direct verdict called such a state live — it is above every threshold, and not a fallback — and `unit_change` then returned zero change for it, the reference normal, reported as valid, with no fallback listed. Three witnesses: the audit's scalar counterexample, c = (0, 0, 1) and dc = (0, −1e-5, −1), whose |c|² + dq is 1 + (1e-10 − 1) = 0 in f32; the function cases' unit tangents at a sine of 2e-6, whose normal kept its reference 90° from the right one; and record 35 of the isolated face collapse in `triangle` mode, a facet at 5.5e-5 of its reference's area, whose normal came out 0.45 long and moved its bound vertex 1.0 mm. **So the state's length is now always the directly evaluated one, and so is its direction when it is short.** `unit_change` takes the state vector each caller already evaluated for its verdict (the state's own corners, tangents, sums or interpolation). A zero dc returns zero by a select, so the reference is the base bitwise on every compiler and GPU as before; a state that is not live returns zero and the caller lists the fallback; a live state keeps the expansion while it is at least a quarter of the reference's length, where the expansion's rounding (which grows as |c| / |s|) is at most about four times a direct evaluation's, and below a quarter the change is n(s) − n(c) from the direct state. Nothing returns a silent zero any more. The quarter is also why the fix moved so little (next section): every state the first exchange compared keeps its bits except the handful in the isolated collapse that fall under it. **Two related rules the agreed wording (D10) settles, and the engine now follows.** A state tangent is degenerate only when it is zero or not finite: the engine had also called one zero at 1e-6 of its reference length, a cutoff the rule does not have, and a tangent that shrinks a millionfold but keeps a direction still has a normal. And every length is taken scale-robustly (the first paragraph of this section): an unscaled squared norm underflowed for a tangent under about 1e-19 of its unit, calling a nonzero tangent zero, and overflowed above 1e19. The historical modes keep their relative test at 1e-6 of the reference's length — the agreed legacy extension, which the authoring side's audit of those modes applies too — now compared on the reference's power-of-two scale. Do not put the expanded length back into a decision or a normalization.

### The conformance exchange: `engine-content limit-dump`

The engine and the authoring tools must compute the same surface, the same normals and the same transfer, and that is a fact only once both sides' numbers sit side by side. `engine-content limit-dump <control.json> --level <n> --out <dump.json> [--mode <m>]` ([apps](apps.md)) is the exchange: the authoring side writes a control mesh — positions, triangles, optionally named states and authored footpoints with offsets, weights and base positions — and its own evaluation; the dump is the engine's: the L, Tu and Tv operators in compressed rows with f32 weights as the build composes them, the refined triangles, and at the reference and every state the limit positions, the vertex normals under the agreed rule with the invalid and fallback vertices, and for the footpoints their normals, their fallbacks, and the bound positions **both through the 10-byte records and without them**, so that operator rounding, coordinate rounding and record packing can be told apart. It reads the authoring side's `astra.normal_conformance.input.v1` as written (and anything with the same fields), reports the input's rounding to f32, and writes deterministic bytes. It is a debugging exchange and not part of the `.tissue` format.

**The first exchange, 2026-09-24**, on the authoring side's `fable-normal-conformance-2026-09-24` packet: study019's 121-node, 216-face top sheet at level 3 with its 1,345 authored footpoints and four states (supine, a rigid motion, every node collapsed to one point, an isolated face collapse), against the authoring side's independent f64 reference evaluated on the same f32-exact coordinates:

| | Engine against the authoring reference |
|---|---|
| refined triangles | identical, 13,824 |
| L | 83,233 nonzeros each; entries within 4.0e-8 (f32 rounding of f64 weights) |
| Tu, Tv | within 1.2e-8 and 1.8e-8; 78,406 and 73,798 nonzeros against 83,209 and 83,641, the engine dropping what cancelled below 1e-10 of a row's largest entry |
| limit positions | within 2.3e-7 m in every state |
| vertex normals | within 0.0013° in every state, but one vertex (2451) at 0.0172° in the isolated face collapse — first read as the expansion's accuracy falling as a vector shrinks, but it is 0.0171° with the expansion out of the way ("What the fix changed", below), so it is the operator's and the positions' f32 rounding near the collapse |
| footpoint normals | within 0.0010° |
| bound positions without the records | within 0.23 µm |
| bound positions through the records | within 9.8 µm (the collapse of every node to a point, where the whole surface moves), 5.0 µm (the rigid motion), 0.70 µm (supine): the u16 barycentrics and the half-float offset |
| fallbacks | all 7,009 vertices in the tangent collapse, none elsewhere, no footpoint fallback anywhere: the same masks |

The authoring side's own numbers for the mode comparison — true limit against study019's historical area-weighted normals, 1.18° at the reference and 0.022 mm in the supine picture — are reproduced by the tissue validators on the converted study019 to four digits ([tissue](tissue.md#study019-converted-and-validated)).

**The standalone cases: `engine-content normal-cases`.** A surface exercises a threshold only if a vertex happens to sit on it, so the D8 comparison is completed by the rule's edge cases on their own: the authoring side's `astra.normal_conformance.function_cases.v1` — unit tangents either side of the sine threshold, a zero tangent, an interpolation that cancels, a dense face collapsed exactly, and NaN and infinite tangents the runner builds — each evaluated through the engine's own functions, the state path (`limit_normal_changes`, `footpoint_normal_change`, which is where fallbacks happen) as the verdict and the reference path (`limit_reference_normals`, `footpoint_normal`) beside it, against the case's expectation: validity exactly, a valid normal of unit length, and the direction within 2^-18 rad widened by the rule's own conditioning near a threshold ([apps](apps.md#engine-content-normal-cases-the-edge-cases-one-by-one) has the schema and why that tolerance). **A mismatch means the two implementations disagree about a definition or one of them departs from the agreed one** — never a reason to adjust either side to the case: it is written down, the command still exits 0, and it is settled by agreeing the definition (this page's rule paragraph, or an ADR) and then fixing whichever side departs. The first run found one, and it was the engine's: `tangents[1]`, unit tangents at a sine of 2e-6, came back valid with its reference normal 90° from the expected +z and no fallback, the defect "The expansion measured a short state as no state" describes, which the authoring side's audit of the `triangle`-mode dump found at the same time from the other end (record 35, a normal 0.45 long). With the fix, all nine of the file's cases match and the rule path agrees on its eight. The case file and the engine agree on every definition the cases pin. Three places where the engine's rule and the authoring side's *code* differ, which the cases do not reach and which are recorded here so that nobody rediscovers them: the authoring side's facet test is a sine on unit edges (`face_normals`), the engine's `triangle` mode a length relative to the reference facet at a state and exactly zero at the reference (the legacy extension both sides' audits apply); the authoring side's historical area-weighted interpolation is invalid only at length zero, the engine's at 1e-6, the agreed rule's threshold; and each side's arithmetic is its own (f64 there, f32 here), which the tolerance's conditioning term is for.

**What the fix changed in the exchange's dumps.** The three dumps were made again from the same control set and compared field by field with the ones the authoring side audited (a build of this tree before the fix reproduces those byte for byte): in all three modes the reference, supine, rigid and collapsed-tangents states are byte-identical in every field, and so are the operators, the refined triangles and the records' report; every fallback and invalid mask is unchanged everywhere. Sorted the way the fix separates them: **(a) live states whose normal was corrected** — the normal changes, no fallback — are the 40 below, all in the isolated face collapse; **(b) states degenerate on their direct length that now fall back** where the old code returned no change or a wrong vector: **none**, in any mode or state. That is by construction: the liveness verdict was already the direct state's before the fix, so no decision moved; only the D10 tangent rule could move one, and only from a fallback to live, and none did. Only the isolated face collapse moved. Its 39 vertex normals whose chain passes under a quarter of the reference's length (the same 39 in all three dumps, whose vertex fields are always the limit rule's) moved by at most 0.00020°, the worst from a length 2.8e-5 short of one to within 5e-8 of it; against the authoring side's f64 reference they are neither better nor worse in aggregate (22 closer, 17 farther, the state's largest disagreement 0.01719° before and 0.01708° after, at vertex 2451), so these are the expansion's rounding, not an error the audit could see. And footpoint 35, the only record on refined triangle 6, moved: by 4.0e-5° (limit-interpolated; its bound position through the records by 7 nm), by 0.0023° (area-weighted; 45 nm), and in `triangle` mode from a normal 0.4518 long to a unit one, 0.64° in direction and **1.01 mm** in bound position. That last normal still points about 176° from the authoring side's, and that is not a defect of either: the facet is collinear in exact arithmetic, its f32 corners keep 5.5e-5 of the reference's area, and a one-ulp move of one corner (1.2e-7 m at z = 1.2 m) changes its cross product by twice its size, so its orientation is decided by position rounding — the packet's README says as much of the control-space collapse. The engine's own two position sets disagree about it too: the transfer's corners, S_ref + L (x_state − x_ref), give (0.753, −0.657, −0.047), while `normal-cases` on the dumped L x_state corners gives (−0.767, 0.629, 0.127), 0.007° from the audit's f64 facet normal on those positions. The integer dense-face case is the exact check, and it matches.

**The half-float decoder was wrong for denormals, and this work found it.** `f16_to_f32` (under `decode_half2`) decoded every half denormal — magnitudes below 6.1e-5 — at twice its value, an off-by-one in the renormalized exponent, until 2026-09-23; the GPU's `f16tof32` never did. The binding's decoder test walks all 65,536 halves against it and failed on exactly the 2,046 denormals. Fixed in the same change, so the CPU readers of stored UVs (`engine-content`'s atlas statistics, the LOD builder's seam measurement, the UV repair's stored areas) now agree with the shaders below 6.1e-5 as well, and every existing geometry and content test passes unchanged.

**What it costs a frame**, `engine_geometry_bench` in `msvc-release` on the i9-10980XE, 2026-09-23. These are **upper bounds**: after a 420 s `--wait-quiet` the machine was still busy — other processes used 15% at the start and 30% at the end of the run, and another agent held the GPU lock for a TRELLIS job, which this CPU-only bench does not touch but the harness records.

| Row | Median | Per unit | What it is |
|---|---:|---:|---|
| `geometry.limit.apply.fixture` | 57.9 µs | 0.70 ns a nonzero | the fixture's level-3 operator, 7,009 × 121, 83,233 nonzeros |
| `geometry.limit.apply.fixture.one_sum` | 102.8 µs | 1.24 ns a nonzero | the same product through the first kernel, in the same run |
| `geometry.limit.apply.cage800` | 409.7 µs | 0.71 ns a nonzero | an 800-node closed surface (a 40 × 20 torus) at level 3: 51,200 rows, 576,800 nonzeros |
| `geometry.limit.normals.fixture` | 144.4 µs | | both tangent operators (152,204 nonzeros) and 7,009 normalizations |
| `geometry.binding.apply/914` | 37.6 µs | 41 ns a vertex | the transfer for one side of the fixture's footprint, in the displacement form, under the limit-interpolated normal (below the table) |
| `geometry.binding.apply/8192` | 335.5 µs | 41 ns a vertex | the same at a whole region's render density |
| `geometry.binding.apply.triangle/914` | 45.9 µs | 50 ns a vertex | the same 914 under the footpoint triangle's own normal |
| `geometry.binding.field.limit` | 780.7 µs | | the limit mode's per-frame normal field over the 7,009 refined vertices: the two tangent matvecs of the displacement and each vertex's unit tangents, cross and normal change |
| `geometry.binding.field.area` | 351.6 µs | | the area-weighted mode's field: each refined triangle's cross-product change, summed to its corners |
| `geometry.limit.build.fixture` | 11.6 ms | | building the level-3 operator, a content-build cost |

**The binding rows, and what the modes cost.** Measured 2026-09-24 after the three normal modes, two runs of the five rows that agree to 0.5% — **upper bounds**: another agent held the GPU lock through both and other processes used 19% to 39% of the CPU, so the harness warned and they are not costs. Under the limit rule the transfer itself is 41 ns a vertex and reads the normal change a footpoint needs from the per-vertex field, so the per-frame cost is the field plus the transfer — about 0.8 ms plus 37.6 µs for one side of the fixture on the CPU, most of it the field over all 7,009 refined vertices rather than the 914 the skin needs, which is the case for the deformed-vertex pool's GPU pass (one thread a refined vertex) over a CPU loop. The triangle mode needs no field and pays for it per footpoint, 50 ns a vertex. Earlier the same day, before the modes and on a quiet machine (15 repeats of each build run alternately twice, other processes at most 5.7% of the CPU, the GPU at most 3% busy, no GPU lock), the triangle-normal transfer measured 28.2 µs and 250.0 µs (31 ns a vertex) in its first form and 32.4 µs and 289.7 µs (35 ns) in the displacement form: exactness at the reference costs about 4 ns a vertex, two cross products and a dot product. How much of the 35-to-50 ns since is the busy machine and how much the modes' liveness checks is for a quiet re-take to say. A per-triangle cache of the reference's c and |c| would buy some of it back.

**`apply`'s shape is that measurement's.** The first kernel kept one running sum a row, so a row of twelve entries was twelve dependent additions whatever the core's width — the `one_sum` row. Four partial sums a row (entry e into sum e mod 4, added pairwise at the end) and the cage copied once a call into 16-byte (x, y, z, 0) lanes on the stack, so an entry is one aligned 128-bit load, a broadcast weight, a multiply and an add, take the same product to 0.70 ns a nonzero, 1.8× faster in the same run. The copy is 16 bytes a node and holds 1,024 of them, past the 800-node cage limit; a wider matrix takes a scalar loop that sums in the same order, and a test checks both paths against a double-precision evaluation. One side of the fixture then costs about 90 µs of CPU a frame, the matvec and its 914 vertices' transfer together; the per-frame home for both is a pass over the deformed-vertex pool, which this is the reference for, and the level-3 matrix is 694 KB to upload once.

**Testing (limit surfaces and bindings).** `limit_surface_tests.cpp` and `surface_binding_tests.cpp` (`tools/dev.ps1 test -Filter geometry`), over the fixture's ringed disk, a regular sheet, a closed torus and half-disk fans of 1 to 7 faces, all generated. The fixture's operator has the authoring side's counts at levels 1 to 3 (the table above), its first refined triangles are the numbering rule's, and the pole's row is its closed-form mask; every position row at every level 0 to 4 is strictly positive and sums to 1 within 1e-7, and every tangent row sums to 0; a transformed unit-box cage gives the transformed limit positions to 2.4e-7; `apply` matches a double-precision evaluation of its own weights to 1e-6 both in lanes (a 144-node sheet) and past them (1,089 nodes, the scalar path); a cage laid in a tilted plane stays in it to 1.7e-7, with the plane's normal to 1.9e-6 rad; on a regular sheet with a cubic height field, 3,249 interior vertices reproduce the quartic box spline's closed form — x and y exactly (1.2e-7), the height as f + (h²/6)(f_xx + f_xy + f_yy) to 1.3e-7, the normal to 7.5e-7 rad — computed from the box spline's moments and not from the masks; the 192 refined rim vertices of a jittered fixture are the closed uniform cubic B-spline of its 24 rim nodes at parameter i/8 to 1.1e-8, evaluated from the B-spline's own basis, and no rim row reaches an interior node; the tangent masks are eigenvectors of the rules for k = 1 to 7 and the interior normals keep their direction under refinement to 5.2e-7 rad; limit normals face the way the triangles wind; the parent maps count 121, 2,352 and 4,536 vertex, edge and face parents at level 3, with every refined triangle's corners inside its control triangle; a tagged corner is exactly its control position at every level; two builds agree to the bit; and every refusal names itself. For the binding: the record is 10 bytes with exact ends, both half decoders agree on every half and every finite half round-trips; placed vertices come back with their triangle, barycentrics and offset; zero weight is the base bit for bit; the rigid motion, the seam in either order, linearity and the reference state are as above; the displacement of an unmoved cage is exactly zero, and at the reference 2,000 vertices up to 4 mm either side of the dome under weights in (0, 1] (a seventh of them exactly 1), some with a −0 coordinate, come back bit for bit, and so does a base of signed zeros, denormals and 1e-30, on which any change at all would show, both through a separate output and in place, on the fixture and on a copy turned 73° about a skew axis so that no normal has a zero component; from that same reference a 35° turn of the cage at weight one carries 500 vertices over the convex top to within 1.0 and 1.1 µm of rigid, inside twice the record's quantization (after any change to the transfer, run the geometry tests on `linux-gcc-release` as well: `pwsh tools/linux-build.ps1 -Preset linux-gcc-release -Test -Filter geometry`, since that is the one CI preset whose compiler contracts across inlined code, and the only one the first form failed on); boundary footpoints and offsets over a limit are reported exactly; a 66,048-triangle surface, a weight outside [0, 1], an index out of range and an offset no half float holds are refused; and two binds agree to the bit. **Every one of those runs under each of the three normal modes**, and the modes have tests of their own: the three spellings parse and nothing else does (not the C++ names, not the authoring side's `normalized_limit_vertex_interpolation`); `unit_normal_change` is exactly zero for a zero change of either sign and matches the difference of two normals in double to 2e-6 otherwise; a footpoint triangle collapsed to a point with valid neighbours keeps its reference normal in `triangle` mode and turns, to half a nanometre of a double-precision evaluation, in the area-weighted one; a limit vertex whose v tangent turns parallel to u, and one whose u tangent falls to zero, keep their reference normals while a rotated frame's changes by the difference of the two limit normals, and zero, parallel and non-finite reference tangents are invalid and listed; an interpolation whose corners' state normals sum to nothing keeps the reference footpoint normal, and at the reference a cancelling interpolation or an invalid corner is invalid, not invented; a region scaled by 1,024 or by ¼ binds to the same footpoints bit for bit and moves exactly the scaled amount; the displacement-only and offset-only transfers add up to the whole within 1e-7 m; `bind_from_records` fed the nearest binder's own footpoints gives its records back, keeps authored offsets and reports how far they are, and refuses a triangle out of range, barycentrics that are not a point, a negative barycentric, a weight past one and a count that does not match, naming the vertex; swapping two corners' footpoints reverses that triangle's image; and **the conformance comparison** — one record set with fixed footpoints and offsets transferred under all three modes — reports on the test dome 3.33° and 0.059 mm between triangle and area-weighted, 0.84° and 0.0092 mm between limit and area-weighted, 3.27° and 0.059 mm between limit and triangle. **Short states, since 2026-09-24**: the audit's scalar counterexample gives −y to 1e-6; 4,000 random states from 10^-6.2 to 1 of their reference's length, turned any way, give their own direction to 2e-6 (9.8e-7 on `msvc-debug`) or, at or under the threshold, exactly no change, and the random unit-change comparison above no longer skips the states under a fifth of their reference's length it used to; each family — a facet, an area-weighted sum, a limit vertex, an interpolation — turns to its own normal at 2^-17 of its threshold quantity and falls back, listed, at 2^-21, and the transfer carries a fallen-back facet's offset rigidly and a live one's along the turned normal; a limit tangent 2^-24 of its reference's length still turns its vertex (D10); and a facet at 2^±40 (cross products at 2^±80) and tangents and plain vectors at 2^±80 give the decisions and the bits they give at scale one, and at 1e-3 and 1e3 the same decisions and directions. `engine-content normal-cases` has its own end-to-end test ([apps](apps.md#engine-content-normal-cases-the-edge-cases-one-by-one)).

**Not yet.** The operator and the bindings are not a container section or a content-build step yet (a region's derived-data entry is the obvious home, keyed by the cage topology, the level and the rules' version; the tissue definition's `.tissue` container carries the authored records, [tissue](tissue.md)); the matvec, the normal fields and the transfer are CPU reference code, not yet a pass over the deformed-vertex pool; a binder that solves for the footpoint whose interpolated normal passes through the vertex, so that the interpolated modes carry no tangential residual; Catmull–Clark for a quad cage, which the plan names and whose numbering and operator shape carry over; a wider binding record for a surface over 65,536 triangles, and the 12-byte variant with a region id; a per-triangle cache of the reference normals; and refined-level vertex names for a binding to use — the control-level stream the weld carries exists ([Canonical vertex identity](#canonical-vertex-identity)), and a refined name is a function of it through this page's refinement rule once the operator is a content-build step (07 §7.11).

### Flora species catalogue (G86)

G107 appends five stable shrub IDs (`beaked_hazel`, `bearberry`, `blackberry`,
`red_osier_dogwood`, `big_sagebrush`) with per-kind source budgets and the inherited shrub
motion/caster policy. The catalogue's `profile` flag means the `Tree` recipe family;
these use flora's separate `ShrubGrowth` recipe, so their flag is false. The catalogue remains
available with flora disabled. See [shrub rules](flora.md#the-shrub).

G92 adds `roots` as an explicitly rigid (`FloraMotionKind::none`) generated asset.
It uses the normal caster policy, allocates no wind poses and carries a flagless
structural row so it does not become a trunk collider; see [surface roots](flora.md#exposed-structural-roots-g92).

`geometry/flora_species.h` is the cold, constexpr catalogue for species identifiers carried by
flora-generated geometry. It owns names, profile budgets and the four motion compliance classes;
it is available when the optional flora solver is absent, like the persisted motion-part contract.
Growth rules and green wood mechanics remain in flora. Compile-time checks reject duplicate names,
missing motion values and incomplete profile coverage; renderer ingestion rejects unknown species.
No persisted struct layout or frame-loop allocation changes.

G87 raises the reference source ceilings for ash to 400,000 triangles and elm/walnut to
1,000,000, retaining independent blades/leaflets and crown coverage at their reference sizes.
The source solver still reports actual cost and reduces detail for an explicit smaller budget;
these catalogue ceilings do not change the runtime LOD policy.

**A motion kind and a caster policy per species** (R95, 2026-10-25). A row also says how the
species moves — `FloraMotionKind::parts` (posed per part on the CPU, the trees) or `field` (posed
by the renderer's pool pass from the wind at the vertex, no CPU state: the sward) — and how it
casts, `FloraCasterPolicy {traced, cascades, rest_pose}`: in the ray tracing chain at all, how
many of the sun's nearest cascades it is drawn into (`k_flora_all_cascades` for every one), and
whether a cascade draws it from its rest pose. The defaults are a tree's, `parts` and
`{true, all, false}`, so only the rows that differ name them; `sward` is `field` and
`{false, 1, true}`, the owner's policy in [grass-sward.md](../experiments/grass-sward.md#confirmed-wire-contract-owner-2026-10-25).
A third kind, `none`, is a contract that never moves: the `cover` row (the cover capability's
moss and lichen mats, whose part 0 is a geometry-less root only so collision leaves them out) has
zero compliance, and the renderer draws such a mesh rigid without the "a tree drawn rigid"
warning that every cover mesh, its ring forms included, raised on the POC's v12 scene. The cover's
vines (`ivy`) still have no row: no measured ivy stiffness was found (a search for *Hedera* petiole
mechanics turned up broad-leaf analogies only), so they stay refused and warned about until one is.
The compile-time check refuses a `field` species that casts into every cascade: grass bent once
per cascade would pay the pool pass for every blade in every map. Both structs are pinned in the
size table (3 and 56 bytes) and neither reaches the GPU; the renderer turns the policy into
`InstanceDesc` flag bits per mesh ([renderer](renderer.md#the-caster-policy)), and nothing but
the catalogue names a species.

G103 adds the shared catalogue kind `litter`: rigid, zero compliance, untraced and nearest-cascade only. Its structural flags govern collision, including part zero. See [litter](litter.md).
G113 appends basswood, black_cherry and sycamore to the flora catalogue without changing existing
IDs, hot struct sizes or motion/caster defaults. Their shared growth profiles and source budgets
are grounded in [tree species expansion](../experiments/tree-species-expansion.md).
The flora catalogue appends [wetland plants](wetland.md): emergents use field motion, floating leaves use none; all use one rest-pose cascade and no traced shadows. Old IDs retain their values.
